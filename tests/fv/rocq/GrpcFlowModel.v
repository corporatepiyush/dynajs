(* Executable pure Rocq model of Phase 4 gRPC transport invariants:
   - HTTP/2 connection and stream flow-control conservation & deadlock-freedom (src/modules/grpc/grpc-transport.c)
   - CVE-2023-44487 Rapid Reset 10-bucket sliding window accounting (grpc_conn_record_rst) *)
From Stdlib Require Import ZArith List Bool Arith.
Import ListNotations.
Open Scope Z_scope.

(* --- Constants matching src/modules/grpc/grpc-internal.h --- *)

Definition GRPC_CONN_RECV_WINDOW : Z := 1048576.
Definition GRPC_STREAM_RECV_WINDOW : Z := 524288.
Definition GRPC_CONN_HALF : Z := 524288.
Definition GRPC_STREAM_HALF : Z := 262144.

Definition GRPC_RST_WINDOW_SEC : Z := 10.
Definition GRPC_RST_MAX_PER_WINDOW : Z := 100.

(* --- Generic list helpers --- *)

Fixpoint update_nth {A : Type} (i : nat) (x : A) (l : list A) : list A :=
  match i, l with
  | O, _ :: t => x :: t
  | S i', h :: t => h :: update_nth i' x t
  | _, [] => []
  end.

Fixpoint remove_nth {A : Type} (i : nat) (l : list A) : list A :=
  match i, l with
  | O, _ :: t => t
  | S i', h :: t => h :: remove_nth i' t
  | _, [] => []
  end.

Fixpoint zlist_sum (l : list Z) : Z :=
  match l with
  | [] => 0
  | h :: t => h + zlist_sum t
  end.

(* --- Part 1: HTTP/2 Flow-Control State & Transitions --- *)

Record StreamState : Type := mkStream {
  st_recv_win : Z;
  st_recv_unacked : Z;
  st_rx_held : Z;
  st_lpm_unreleased : Z;
  st_msgs_bytes : Z;
  st_msgs_nonempty : bool;
}.

Record ConnState : Type := mkConn {
  c_recv_win : Z;
  c_recv_unacked : Z;
  c_streams : list StreamState;
}.

Definition init_stream : StreamState :=
  mkStream GRPC_STREAM_RECV_WINDOW 0 0 0 0 false.

Definition init_conn : ConnState :=
  mkConn GRPC_CONN_RECV_WINDOW 0 [].

Fixpoint sum_rx_held (ss : list StreamState) : Z :=
  match ss with
  | [] => 0
  | st :: rest => st_rx_held st + sum_rx_held rest
  end.

(* Mirrors grpc_conn_credit_rx: returns (recv_conn_win', recv_conn_unacked', conn_wu_emitted). *)
Definition conn_credit_rx (win unacked bytes : Z) : Z * Z * Z :=
  if bytes <=? 0 then (win, unacked, 0)
  else
    let u := unacked + bytes in
    if GRPC_CONN_HALF <=? u then (win + u, 0, u)
    else (win, u, 0).

(* Mirrors grpc_stream_release_rx on an open stream:
   returns (cwin', cunacked', st', stream_wu_emitted). *)
Definition stream_release_rx_raw (cwin cunacked : Z) (st : StreamState) (bytes : Z)
    : Z * Z * StreamState * Z :=
  if (bytes <=? 0) || (st_rx_held st <=? 0) then
    (cwin, cunacked, st, 0)
  else
    let rel := Z.min bytes (st_rx_held st) in
    let '(cwin', cunacked', _) := conn_credit_rx cwin cunacked rel in
    let su := st_recv_unacked st + rel in
    if GRPC_STREAM_HALF <=? su then
      let st' := mkStream (st_recv_win st + su) 0 (st_rx_held st - rel)
                          (st_lpm_unreleased st) (st_msgs_bytes st) (st_msgs_nonempty st) in
      (cwin', cunacked', st', su)
    else
      let st' := mkStream (st_recv_win st) su (st_rx_held st - rel)
                          (st_lpm_unreleased st) (st_msgs_bytes st) (st_msgs_nonempty st) in
      (cwin', cunacked', st', 0).

(* Open a new stream on the connection. *)
Definition add_stream (c : ConnState) : ConnState :=
  mkConn (c_recv_win c) (c_recv_unacked c) (c_streams c ++ [init_stream]).

(* Mirrors grpc_conn_handle_data for an open stream with frame length flen and payload dlen. *)
Definition on_data (c : ConnState) (idx : nat) (flen dlen : Z) : ConnState :=
  match nth_error (c_streams c) idx with
  | None => c
  | Some st =>
      if (0 <=? dlen) && (dlen <=? flen) && (flen <=? c_recv_win c) && (flen <=? st_recv_win st) then
        let cwin1 := c_recv_win c - flen in
        let st1 := mkStream (st_recv_win st - flen) (st_recv_unacked st) (st_rx_held st + flen)
                            (st_lpm_unreleased st) (st_msgs_bytes st) (st_msgs_nonempty st) in
        if dlen <? flen then
          let '(cwin2, cun2, st2, _) :=
            stream_release_rx_raw cwin1 (c_recv_unacked c) st1 (flen - dlen) in
          let st3 := mkStream (st_recv_win st2) (st_recv_unacked st2) (st_rx_held st2)
                              (st_lpm_unreleased st2 + dlen) (st_msgs_bytes st2) (st_msgs_nonempty st2) in
          mkConn cwin2 cun2 (update_nth idx st3 (c_streams c))
        else
          let st3 := mkStream (st_recv_win st1) (st_recv_unacked st1) (st_rx_held st1)
                              (st_lpm_unreleased st1 + dlen) (st_msgs_bytes st1) (st_msgs_nonempty st1) in
          mkConn cwin1 (c_recv_unacked c) (update_nth idx st3 (c_streams c))
      else c
  end.

(* Mirrors grpc_conn_handle_data for unknown/closed stream or pure connection-level credit. *)
Definition on_padding_or_closed_data (c : ConnState) (flen : Z) : ConnState :=
  if (0 <=? flen) && (flen <=? c_recv_win c) then
    let '(cwin', cun', _) := conn_credit_rx (c_recv_win c - flen) (c_recv_unacked c) flen in
    mkConn cwin' cun' (c_streams c)
  else c.

(* Mirrors LPM message completion queued into st->msgs (no waiting iterator). *)
Definition complete_msg (c : ConnState) (idx : nat) (wire_len : Z) : ConnState :=
  match nth_error (c_streams c) idx with
  | None => c
  | Some st =>
      if 0 <=? wire_len then
        let take := Z.min wire_len (st_lpm_unreleased st) in
        let st' := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                            (st_lpm_unreleased st - take) (st_msgs_bytes st + take) true in
        mkConn (c_recv_win c) (c_recv_unacked c) (update_nth idx st' (c_streams c))
      else c
  end.

(* Mirrors LPM message completion delivered directly to a waiter (or unary message). *)
Definition deliver_waiter (c : ConnState) (idx : nat) (wire_len : Z) : ConnState :=
  match nth_error (c_streams c) idx with
  | None => c
  | Some st =>
      if 0 <=? wire_len then
        let take := Z.min wire_len (st_lpm_unreleased st) in
        let st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                            (st_lpm_unreleased st - take) (st_msgs_bytes st) (st_msgs_nonempty st) in
        let '(cwin', cun', st2, _) :=
          stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 take in
        mkConn cwin' cun' (update_nth idx st2 (c_streams c))
      else c
  end.

(* Mirrors grpc_stream_iter_next including the post-drain lpm_unreleased release.
   Returns (c', total_stream_wu_emitted). *)
Definition drain_next_with_wu (c : ConnState) (idx : nat) (item_wire_len : Z) (next_nonempty : bool)
    : ConnState * Z :=
  match nth_error (c_streams c) idx with
  | None => (c, 0)
  | Some st =>
      if st_msgs_nonempty st
         && (0 <=? item_wire_len)
         && (item_wire_len <=? st_msgs_bytes st)
         && (next_nonempty || (item_wire_len =? st_msgs_bytes st)) then
        let st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                            (st_lpm_unreleased st) (st_msgs_bytes st - item_wire_len) next_nonempty in
        let '(cwin1, cun1, st2, wu1) :=
          stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 item_wire_len in
        if negb (st_msgs_nonempty st2)
           && (0 <? st_lpm_unreleased st2)
           && (GRPC_STREAM_HALF <=? st_recv_unacked st2 + st_lpm_unreleased st2) then
          let rel := st_lpm_unreleased st2 in
          let st3 := mkStream (st_recv_win st2) (st_recv_unacked st2) (st_rx_held st2)
                              0 (st_msgs_bytes st2) (st_msgs_nonempty st2) in
          let '(cwin2, cun2, st4, wu2) := stream_release_rx_raw cwin1 cun1 st3 rel in
          (mkConn cwin2 cun2 (update_nth idx st4 (c_streams c)), wu1 + wu2)
        else
          (mkConn cwin1 cun1 (update_nth idx st2 (c_streams c)), wu1)
      else (c, 0)
  end.

Definition drain_next (c : ConnState) (idx : nat) (item_wire_len : Z) (next_nonempty : bool) : ConnState :=
  fst (drain_next_with_wu c idx item_wire_len next_nonempty).

(* Mirrors the post-LPM-loop large partial message release in grpc_conn_handle_data. *)
Definition lpm_large_release_with_wu (c : ConnState) (idx : nat) : ConnState * Z :=
  match nth_error (c_streams c) idx with
  | None => (c, 0)
  | Some st =>
      if negb (st_msgs_nonempty st)
         && (0 <? st_lpm_unreleased st)
         && (GRPC_STREAM_HALF <=? st_recv_unacked st + st_lpm_unreleased st) then
        let rel := st_lpm_unreleased st in
        let st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                            0 (st_msgs_bytes st) (st_msgs_nonempty st) in
        let '(cwin1, cun1, st2, wu) :=
          stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 rel in
        (mkConn cwin1 cun1 (update_nth idx st2 (c_streams c)), wu)
      else (c, 0)
  end.

Definition lpm_large_release (c : ConnState) (idx : nat) : ConnState :=
  fst (lpm_large_release_with_wu c idx).

(* Mirrors grpc_conn_detach_stream: credits st->rx_held_bytes back to connection and removes stream. *)
Definition detach_stream (c : ConnState) (idx : nat) : ConnState :=
  match nth_error (c_streams c) idx with
  | None => c
  | Some st =>
      let '(cwin', cun', _) := conn_credit_rx (c_recv_win c) (c_recv_unacked c) (st_rx_held st) in
      mkConn cwin' cun' (remove_nth idx (c_streams c))
  end.

(* Unified action type for multi-step trace induction. *)
Inductive FlowAction : Type :=
| ActAddStream
| ActOnData (idx : nat) (flen dlen : Z)
| ActPaddingOrClosed (flen : Z)
| ActCompleteMsg (idx : nat) (wire_len : Z)
| ActDeliverWaiter (idx : nat) (wire_len : Z)
| ActDrainNext (idx : nat) (item_wire_len : Z) (next_nonempty : bool)
| ActLpmLargeRelease (idx : nat)
| ActDetachStream (idx : nat).

Definition flow_step (c : ConnState) (a : FlowAction) : ConnState :=
  match a with
  | ActAddStream => add_stream c
  | ActOnData idx flen dlen => on_data c idx flen dlen
  | ActPaddingOrClosed flen => on_padding_or_closed_data c flen
  | ActCompleteMsg idx wire_len => complete_msg c idx wire_len
  | ActDeliverWaiter idx wire_len => deliver_waiter c idx wire_len
  | ActDrainNext idx item_wire_len next_nonempty => drain_next c idx item_wire_len next_nonempty
  | ActLpmLargeRelease idx => lpm_large_release c idx
  | ActDetachStream idx => detach_stream c idx
  end.

Fixpoint flow_trace (c : ConnState) (trace : list FlowAction) : ConnState :=
  match trace with
  | [] => c
  | a :: rest => flow_trace (flow_step c a) rest
  end.

(* Flat tuple helper for clean OCaml extraction & C differential testing of drain_next. *)
Definition grpc_drain_next_step (cwin cun swin sun sheld slpm smsgs : Z)
    (item_wire_len : Z) (next_nonempty : bool)
    : Z * Z * Z * Z * Z * Z * Z * Z :=
  let st := mkStream swin sun sheld slpm smsgs true in
  let c := mkConn cwin cun [st] in
  let '(c', wu) := drain_next_with_wu c 0%nat item_wire_len next_nonempty in
  match c_streams c' with
  | st' :: _ =>
      (c_recv_win c', c_recv_unacked c',
       st_recv_win st', st_recv_unacked st', st_rx_held st',
       st_lpm_unreleased st', st_msgs_bytes st', wu)
  | [] => (cwin, cun, swin, sun, sheld, slpm, smsgs, 0)
  end.

(* --- Part 2: CVE-2023-44487 Rapid Reset 10-Bucket Sliding Window --- *)

Record RstState : Type := mkRst {
  rst_buckets : list Z;
  rst_total : Z;
  rst_last_sec : Z;
}.

Definition init_rst : RstState :=
  mkRst (repeat 0 10%nat) 0 0.

Definition rst_evict_one (buckets : list Z) (total : Z) (idx : nat) : list Z * Z :=
  let v := nth idx buckets 0 in
  (update_nth idx 0 buckets, total - v).

Fixpoint rst_evict_steps (buckets : list Z) (total : Z) (base_sec : Z) (k : nat) : list Z * Z :=
  match k with
  | O => (buckets, total)
  | S k' =>
      let '(b1, t1) := rst_evict_steps buckets total base_sec k' in
      let idx := Z.to_nat ((base_sec + Z.of_nat (S k')) mod GRPC_RST_WINDOW_SEC) in
      rst_evict_one b1 t1 idx
  end.

Definition rst_inc_bucket (buckets : list Z) (idx : nat) : list Z :=
  update_nth idx (nth idx buckets 0 + 1) buckets.

(* Mirrors grpc_conn_record_rst(c, now_ms) with now_sec = now_ms / 1000. *)
Definition grpc_conn_record_rst (st : RstState) (now_sec : Z) : RstState * bool :=
  let '(b1, t1, last1) :=
    if rst_total st =? 0 then
      (rst_buckets st, 0, now_sec)
    else if rst_last_sec st <? now_sec then
      let diff := now_sec - rst_last_sec st in
      if GRPC_RST_WINDOW_SEC <=? diff then
        (repeat 0 10%nat, 0, now_sec)
      else
        let '(b', t') :=
          rst_evict_steps (rst_buckets st) (rst_total st) (rst_last_sec st) (Z.to_nat diff) in
        (b', t', now_sec)
    else
      (rst_buckets st, rst_total st, rst_last_sec st)
  in
  let cur := Z.to_nat (now_sec mod GRPC_RST_WINDOW_SEC) in
  let b2 := rst_inc_bucket b1 cur in
  let t2 := t1 + 1 in
  (mkRst b2 t2 last1, GRPC_RST_MAX_PER_WINDOW <? t2).

Fixpoint grpc_conn_record_rst_trace (st : RstState) (secs : list Z) : RstState * bool :=
  match secs with
  | [] => (st, false)
  | s :: rest =>
      let '(st1, ex) := grpc_conn_record_rst st s in
      match rest with
      | [] => (st1, ex)
      | _ => grpc_conn_record_rst_trace st1 rest
      end
  end.

(* Flat tuple helper for clean OCaml extraction & C differential testing of grpc_conn_record_rst. *)
Definition grpc_rst_step_flat (buckets : list Z) (total last_sec now_sec : Z)
    : list Z * Z * Z * bool :=
  let '(st', ex) := grpc_conn_record_rst (mkRst buckets total last_sec) now_sec in
  (rst_buckets st', rst_total st', rst_last_sec st', ex).
