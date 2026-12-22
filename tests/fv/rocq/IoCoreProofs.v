(* Machine-checked proofs for Phase 1 core I/O invariants:
   dyn_iobuf consume/compact, vectored sendmsg w_queued advance, and dyn_pool IO non-starvation. *)
From Stdlib Require Import ZArith List Bool Arith Lia.
From FV Require Import IoCoreModel.
Import ListNotations.
Open Scope Z_scope.

(* --- dyn_iobuf consume & compact theorems --- *)

Theorem iobuf_consume_valid : forall rpos len cap n r' l',
  (rpos <= len)%nat ->
  (len <= cap)%nat ->
  iobuf_consume rpos len n = (r', l') ->
  (r' <= l')%nat /\ (l' <= cap)%nat /\ (l' - r' = (len - rpos) - n)%nat.
Proof.
  intros rpos len cap n r' l' Hrl Hlc Heq.
  unfold iobuf_consume in Heq.
  destruct (Nat.leb_spec (len - rpos)%nat n) as [Hle | Hgt];
    inversion Heq; subst; lia.
Qed.

Theorem iobuf_consume_preserves_unread : forall b rpos len n r' l',
  (rpos <= len)%nat ->
  (len <= length b)%nat ->
  iobuf_consume rpos len n = (r', l') ->
  iobuf_unread b r' l' = skipn n (iobuf_unread b rpos len).
Proof.
  intros b rpos len n r' l' Hrl Hlb Heq.
  unfold iobuf_consume in Heq.
  unfold iobuf_unread.
  destruct (Nat.leb_spec (len - rpos)%nat n) as [Hle | Hgt];
    inversion Heq; subst r' l'.
  - cbn. symmetry. apply skipn_all2.
    rewrite length_firstn, length_skipn. lia.
  - rewrite skipn_firstn_comm, skipn_skipn.
    replace (len - (rpos + n))%nat with (len - rpos - n)%nat by lia.
    replace (n + rpos)%nat with (rpos + n)%nat by lia.
    reflexivity.
Qed.

Theorem iobuf_compact_preserves_unread_len : forall rpos len cap r' l' moved,
  (rpos <= len)%nat ->
  (len <= cap)%nat ->
  iobuf_compact rpos len cap = (r', l', moved) ->
  (r' <= l')%nat /\ (l' <= cap)%nat /\ (l' - r' = len - rpos)%nat.
Proof.
  intros rpos len cap r' l' moved Hrl Hlc Heq.
  unfold iobuf_compact in Heq.
  destruct (Nat.eqb_spec rpos 0%nat) as [Hr0 | Hrnz].
  - inversion Heq; subst; lia.
  - destruct (Nat.leb_spec len rpos) as [Hlr | Hrl'].
    + inversion Heq; subst; lia.
    + destruct (Nat.ltb_spec rpos (Nat.div cap 2%nat)) as [Hlt | Hge];
        inversion Heq; subst; lia.
Qed.

Theorem iobuf_compact_preserves_unread : forall b rpos len cap r' l' moved,
  (rpos <= len)%nat ->
  (len <= length b)%nat ->
  iobuf_compact rpos len cap = (r', l', moved) ->
  iobuf_unread (iobuf_compact_buf b rpos len cap) r' l' = iobuf_unread b rpos len.
Proof.
  intros b rpos len cap r' l' moved Hrl Hlb Heq.
  unfold iobuf_compact_buf. rewrite Heq.
  unfold iobuf_compact in Heq.
  destruct (Nat.eqb_spec rpos 0%nat) as [Hr0 | Hrnz].
  - inversion Heq; subst. reflexivity.
  - destruct (Nat.leb_spec len rpos) as [Hlr | Hrl'].
    + inversion Heq; subst. unfold iobuf_unread.
      replace (len - rpos)%nat with 0%nat by lia. reflexivity.
    + destruct (Nat.ltb_spec rpos (Nat.div cap 2%nat)) as [Hlt | Hge];
        inversion Heq; subst.
      * reflexivity.
      * unfold iobuf_unread.
        replace (len - rpos - 0)%nat with (len - rpos)%nat by lia.
        cbn [skipn].
        rewrite firstn_app.
        rewrite length_firstn, length_skipn.
        replace (Init.Nat.min (len - rpos) (length b - rpos)) with (len - rpos)%nat by lia.
        rewrite Nat.sub_diag. cbn [firstn].
        rewrite app_nil_r, firstn_firstn, Nat.min_id.
        reflexivity.
Qed.

(* --- w_queued & vectored sendmsg partial-advance theorems --- *)

Theorem wq_advance_conserves_bytes : forall q n,
  Forall (fun x => 0 <= x) q ->
  0 <= n <= wq_total q ->
  wq_total (fst (wq_advance q n)) = wq_total q - n.
Proof.
  induction q as [| h t IH]; intros n Hnn Hbounds.
  - cbn in Hbounds.
    assert (Hn0 : n = 0) by lia. subst n.
    reflexivity.
  - inversion Hnn as [| ? ? Hh Ht]; subst.
    cbn [wq_total] in Hbounds |- *.
    unfold wq_advance; fold wq_advance.
    destruct (Z.leb_spec n 0) as [Hn_le0 | Hn_gt0].
    + assert (Hn0 : n = 0) by lia. subst n.
      cbn [fst wq_total]. lia.
    + destruct (Z.ltb_spec n h) as [Hn_lt | Hn_ge].
      * cbn [fst wq_total]. lia.
      * specialize (IH (n - h) Ht ltac:(lia)).
        destruct (wq_advance t (n - h)) as [q' cbs] eqn:Hrec.
        cbn [fst] in IH |- *.
        lia.
Qed.

Theorem wq_advance_no_premature_cb : forall q n,
  0 <= n < hd 0 q ->
  snd (wq_advance q n) = 0%nat.
Proof.
  intros q n Hn.
  destruct q as [| h t].
  - cbn [hd] in Hn. lia.
  - cbn [hd] in Hn.
    unfold wq_advance; fold wq_advance.
    destruct (Z.leb_spec n 0) as [Hn_le0 | Hn_gt0].
    + reflexivity.
    + replace (n <? h) with true by (symmetry; apply Z.ltb_lt; lia).
      reflexivity.
Qed.

Theorem wq_advance_full_node_cb : forall h t,
  h > 0 ->
  wq_advance (h :: t) h = (t, 1%nat).
Proof.
  intros h t Hh.
  unfold wq_advance; fold wq_advance.
  replace (h <=? 0) with false by (symmetry; apply Z.leb_gt; lia).
  replace (h <? h) with false by (symmetry; apply Z.ltb_ge; lia).
  replace (h - h) with 0 by lia.
  destruct t as [| h' t']; reflexivity.
Qed.

(* --- dyn_pool IO non-starvation theorem --- *)

Theorem pool_elastic_unblocks_starved_io : forall stalled_ns block_ns n_elastic max_elastic,
  stalled_ns >= block_ns ->
  n_elastic < max_elastic ->
  pool_should_spawn_elastic true stalled_ns block_ns n_elastic max_elastic = true.
Proof.
  intros stalled_ns block_ns n_elastic max_elastic Hstalled Hcap.
  unfold pool_should_spawn_elastic.
  replace (block_ns <=? stalled_ns) with true by (symmetry; apply Z.leb_le; lia).
  replace (n_elastic <? max_elastic) with true by (symmetry; apply Z.ltb_lt; lia).
  reflexivity.
Qed.
