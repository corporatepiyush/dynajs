(* Executable pure Rocq model of Phase 1 core I/O invariants:
   - dyn_iobuf lazy compaction & unread-slice preservation (src/dyna-io.c)
   - w_queued & vectored sendmsg partial-advance accounting (src/dyna-aio.c)
   - dyn_pool elastic worker IO non-starvation predicate (src/core/dyn-pool.c) *)
From Stdlib Require Import ZArith List Bool Arith.
Import ListNotations.
Open Scope Z_scope.

(* --- dyn_iobuf lazy compaction & consume --- *)

Definition iobuf_unread (b : list Z) (rpos len : nat) : list Z :=
  firstn (len - rpos)%nat (skipn rpos b).

Definition iobuf_consume (rpos len n : nat) : nat * nat :=
  if Nat.leb (len - rpos)%nat n then (0%nat, 0%nat)
  else ((rpos + n)%nat, len).

Definition iobuf_compact (rpos len cap : nat) : nat * nat * bool :=
  if Nat.eqb rpos 0%nat then (0%nat, len, false)
  else if Nat.leb len rpos then (0%nat, 0%nat, false)
  else if Nat.ltb rpos (Nat.div cap 2%nat) then (rpos, len, false)
  else (0%nat, (len - rpos)%nat, true).

Definition iobuf_compact_buf (b : list Z) (rpos len cap : nat) : list Z :=
  match iobuf_compact rpos len cap with
  | (_, _, true) => iobuf_unread b rpos len ++ skipn (len - rpos)%nat b
  | (_, _, false) => b
  end.

(* --- w_queued & vectored sendmsg partial-advance accounting --- *)

Fixpoint wq_total (q : list Z) : Z :=
  match q with
  | [] => 0
  | h :: t => h + wq_total t
  end.

Fixpoint wq_advance (q : list Z) (n : Z) : list Z * nat :=
  if n <=? 0 then (q, 0%nat)
  else
    match q with
    | [] => ([], 0%nat)
    | h :: t =>
      if n <? h then ((h - n) :: t, 0%nat)
      else
        let '(q', cbs) := wq_advance t (n - h) in
        (q', S cbs)
    end.

(* --- dyn_pool IO non-starvation elastic spawn predicate --- *)

Definition pool_should_spawn_elastic (io_pending : bool) (stalled_ns block_ns : Z)
    (n_elastic max_elastic : Z) : bool :=
  io_pending && (block_ns <=? stalled_ns) && (n_elastic <? max_elastic).
