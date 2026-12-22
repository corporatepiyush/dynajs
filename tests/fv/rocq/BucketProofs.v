(* Token bucket, for every configuration up to burst 2^61 and every call sequence: no overflow, exact refill, rate bound. *)
From Stdlib Require Import ZArith Bool List Lia.
From FV Require Import CInt BucketModel.
Import ListNotations.
Open Scope Z_scope.

(* The module uses 1000 <= burst <= 10^12 thousandths and 1 <= rate <= 10^9. *)
Definition config (burst rate : Z) : Prop := 0 <= burst <= 2 ^ 61 /\ 0 < rate < 2 ^ 32.
Definition time (t : Z) : Prop := 0 <= t < 2 ^ 64.
Definition valid (burst : Z) (s : slot) : Prop := 0 <= tokens s <= burst /\ time (last s).
Definition call_ok (c : Z * Z) : Prop := time (fst c) /\ 0 <= snd c < 2 ^ 63.

Lemma schk_in : forall x, - 2 ^ 63 <= x < 2 ^ 63 -> schk 64 x = Some x.
Proof.
  intros x H. unfold schk. change (64 - 1) with 63.
  destruct (Z.leb_spec (- 2 ^ 63) x); destruct (Z.ltb_spec x (2 ^ 63)); cbn [andb]; try reflexivity; lia.
Qed.

Ltac pows :=
  change (2 ^ 61) with 2305843009213693952 in *;
  change (2 ^ 32) with 4294967296 in *;
  change (2 ^ 63) with 9223372036854775808 in *;
  change (2 ^ 64) with 18446744073709551616 in *.

(* The cap_ms shortcut and the clamp together are exactly min(burst, tokens + elapsed * rate). *)
Theorem tb_refill_exact : forall burst rate last now t, config burst rate -> time last -> time now -> 0 <= t <= burst ->
  tb_refill burst rate last now t = Some (if last <? now then Z.min burst (t + (now - last) * rate) else t).
Proof.
  intros b r l n t [Hb Hr] Hl Hn Ht. unfold tb_refill, time in *.
  destruct (Z.ltb_spec l n) as [Hlt | Hge]; [| reflexivity]. pows.
  rewrite Z.quot_div_nonneg by lia.
  pose proof (Z.div_mod b r ltac:(lia)) as Hdm. pose proof (Z.mod_pos_bound b r ltac:(lia)) as Hmod.
  assert (Hq : 0 <= b / r <= b). { split; [apply Z.div_pos; lia |]. apply Z.div_le_upper_bound; nia. }
  unfold u64, uwrap. pows. set (q := b / r) in *.
  rewrite (Z.mod_small q) by lia. rewrite (Z.mod_small (q + 2)) by lia.
  rewrite (Z.mod_small (n - l)) by lia. rewrite (Z.mod_small r) by lia.
  set (dt := n - l) in *.
  destruct (Z.leb_spec (q + 2) dt) as [Hcap | Hcap].
  - rewrite schk_in by (pows; lia). f_equal.
    assert (b < dt * r) by nia. destruct (Z.ltb_spec b (t + b)); lia.
  - assert (Hprod : 0 <= dt * r <= b + r) by (unfold dt in *; nia).
    rewrite (Z.mod_small (dt * r)) by lia.
    assert (Hsw : swrap 64 (dt * r) = dt * r).
    { unfold swrap. change (64 - 1) with 63. pows. rewrite Z.mod_small by lia. lia. }
    rewrite Hsw. rewrite schk_in by (pows; lia). f_equal. destruct (Z.ltb_spec b (t + dt * r)); lia.
Qed.

(* Any cost up to INT64_MAX: admitted exactly when the bucket holds it, and then exactly that much leaves. *)
Theorem tb_take_exact : forall burst rate cost t, config burst rate -> 0 <= cost < 2 ^ 63 -> 0 <= t <= burst ->
  tb_take burst cost t = Some (if cost * 1000 <=? t then (true, t - cost * 1000) else (false, t)).
Proof.
  intros b r c t [Hb _] Hc Ht. unfold tb_take. pows.
  rewrite Z.quot_div_nonneg by lia.
  pose proof (Z.div_mod b 1000 ltac:(lia)). pose proof (Z.mod_pos_bound b 1000 ltac:(lia)).
  destruct (Z.ltb_spec (b / 1000) c) as [Hbig | Hsmall].
  - destruct (Z.leb_spec (c * 1000) t); [lia | reflexivity].
  - rewrite schk_in by (pows; lia).
    destruct (Z.ltb_spec t (c * 1000)); destruct (Z.leb_spec (c * 1000) t); try lia; [reflexivity |].
    rewrite schk_in by (pows; lia). reflexivity.
Qed.

Theorem tb_refill_monotone : forall burst rate last now now' t t', config burst rate -> time last -> time now -> time now' ->
  0 <= t <= t' -> t' <= burst -> now <= now' ->
  forall a a', tb_refill burst rate last now t = Some a -> tb_refill burst rate last now' t' = Some a' ->
  t <= a /\ a <= a' /\ a' <= burst.
Proof.
  intros b r l n n' t t' Hc Hl Hn Hn' Ht Ht' Hnn a a' H H'.
  rewrite tb_refill_exact in H, H' by (assumption || lia). injection H as <-. injection H' as <-.
  destruct Hc as [_ Hr]. destruct (Z.ltb_spec l n); destruct (Z.ltb_spec l n'); try lia; nia.
Qed.

Theorem tb_step_exact : forall burst rate s now cost, config burst rate -> valid burst s -> call_ok (now, cost) ->
  let t := if last s <? now then Z.min burst (tokens s + (now - last s) * rate) else tokens s in
  tb_step burst rate s now cost =
  Some (if cost * 1000 <=? t then (true, Slot (t - cost * 1000) now) else (false, Slot t now)).
Proof.
  intros b r s n c Hcfg [Hv Hl] [Hn Hc] t. cbn [fst snd] in *. unfold tb_step.
  rewrite tb_refill_exact by assumption. fold t.
  assert (Ht : 0 <= t <= b).
  { unfold t. destruct Hcfg as [_ Hr]. destruct (Z.ltb_spec (last s) n); [nia | lia]. }
  rewrite (tb_take_exact b r) by assumption. destruct (Z.leb_spec (c * 1000) t); reflexivity.
Qed.

(* Invariant: from a valid slot no call sequence overflows, and the bucket stays in [0, burst]. *)
Theorem tb_run_safe : forall burst rate calls s, config burst rate -> valid burst s -> Forall call_ok calls ->
  exists got s', tb_run burst rate s calls = Some (got, s') /\ valid burst s' /\ 0 <= got.
Proof.
  intros b r calls. induction calls as [| [n c] rest IH]; intros s Hcfg Hv Hall; cbn [tb_run].
  - exists 0, s. repeat split; try apply Hv; lia.
  - inversion Hall as [| x xs Hcall Hrest]; subst. rewrite tb_step_exact by assumption. cbv zeta.
    set (t := if last s <? n then Z.min b (tokens s + (n - last s) * r) else tokens s).
    assert (Ht : 0 <= t <= b).
    { unfold t. destruct Hv as [Hv _]. destruct Hcfg as [_ Hr]. destruct (Z.ltb_spec (last s) n); [nia | lia]. }
    destruct Hcall as [Hn Hc]. cbn [fst snd] in Hn, Hc.
    destruct (Z.leb_spec (c * 1000) t) as [Hok | Hno].
    + destruct (IH (Slot (t - c * 1000) n) Hcfg) as (got & s' & Hrun & Hv' & Hgot);
        [split; [cbn [tokens]; lia | exact Hn] | assumption |].
      rewrite Hrun. eexists _, _. split; [reflexivity |]. split; [assumption | lia].
    + destruct (IH (Slot t n) Hcfg) as (got & s' & Hrun & Hv' & Hgot); [split; [exact Ht | exact Hn] | assumption |].
      rewrite Hrun. eexists _, _. split; [reflexivity |]. split; [assumption | lia].
Qed.

(* Times never go backwards, starting from the slot's stamp. *)
Fixpoint monotone_from (t : Z) (calls : list (Z * Z)) : Prop :=
  match calls with
  | [] => True
  | (now, _) :: rest => t <= now /\ monotone_from now rest
  end.

Lemma tb_run_conservation : forall burst rate calls s got s', config burst rate -> valid burst s -> Forall call_ok calls ->
  monotone_from (last s) calls -> tb_run burst rate s calls = Some (got, s') ->
  got + tokens s' <= tokens s + rate * (last s' - last s) /\ last s <= last s' /\ valid burst s'.
Proof.
  intros b r calls. induction calls as [| [n c] rest IH]; intros s got s' Hcfg Hv Hall Hmono Hrun.
  - cbn [tb_run] in Hrun. injection Hrun as <- <-. repeat split; try apply Hv; lia.
  - cbn [tb_run] in Hrun. inversion Hall as [| x xs Hcall Hrest]; subst.
    cbn [monotone_from] in Hmono. destruct Hmono as [Hle Hmono].
    rewrite tb_step_exact in Hrun by assumption. cbv zeta in Hrun.
    set (t := if last s <? n then Z.min b (tokens s + (n - last s) * r) else tokens s) in *.
    assert (Ht : 0 <= t <= b).
    { unfold t. destruct Hv as [Hv _]. destruct Hcfg as [_ Hr]. destruct (Z.ltb_spec (last s) n); [nia | lia]. }
    assert (Hgain : t <= tokens s + r * (n - last s)).
    { unfold t. destruct Hcfg as [_ Hr]. destruct (Z.ltb_spec (last s) n); [lia |]. assert (n = last s) by lia. subst n. lia. }
    destruct Hcall as [Hn Hc]. cbn [fst snd] in Hn, Hc.
    destruct (Z.leb_spec (c * 1000) t) as [Hok | Hno].
    + destruct (tb_run b r (Slot (t - c * 1000) n) rest) as [[g s''] |] eqn:E; [| discriminate].
      injection Hrun as <- <-.
      destruct (IH (Slot (t - c * 1000) n) g s'' Hcfg) as (H1 & H2 & H3);
        [split; [cbn [tokens]; lia | exact Hn] | assumption | cbn [last]; assumption | assumption |].
      cbn [tokens last] in H1, H2. repeat split; try apply H3; lia.
    + destruct (tb_run b r (Slot t n) rest) as [[g s''] |] eqn:E; [| discriminate].
      injection Hrun as <- <-.
      destruct (IH (Slot t n) g s'' Hcfg) as (H1 & H2 & H3);
        [split; [exact Ht | exact Hn] | assumption | cbn [last]; assumption | assumption |].
      cbn [tokens last] in H1, H2. repeat split; try apply H3; lia.
Qed.

(* Rate bound: over any call sequence in [t0, t1] one slot admits at most burst + rate * (t1 - t0). *)
Theorem tb_rate_bound : forall burst rate calls s got s', config burst rate -> valid burst s -> Forall call_ok calls ->
  monotone_from (last s) calls -> tb_run burst rate s calls = Some (got, s') ->
  got <= burst + rate * (last s' - last s).
Proof.
  intros b r calls s got s' Hcfg Hv Hall Hmono Hrun.
  destruct (tb_run_conservation b r calls s got s' Hcfg Hv Hall Hmono Hrun) as (H1 & _ & H3).
  destruct Hv as [Hv _], H3 as [H3 _]. lia.
Qed.

(* No starvation: once enough time has passed, a cost that fits the burst is admitted. *)
Theorem tb_admits_after_wait : forall burst rate s now cost, config burst rate -> valid burst s -> call_ok (now, cost) ->
  cost * 1000 <= burst -> last s <= now -> cost * 1000 <= tokens s + (now - last s) * rate ->
  exists s', tb_step burst rate s now cost = Some (true, s').
Proof.
  intros b r s n c Hcfg Hv Hcall Hfit Hle Henough. rewrite tb_step_exact by assumption. cbv zeta.
  set (t := if last s <? n then Z.min b (tokens s + (n - last s) * r) else tokens s).
  assert (Ht : c * 1000 <= t).
  { unfold t. destruct (Z.ltb_spec (last s) n); [lia |]. assert (n = last s) by lia. subst n. lia. }
  destruct (Z.leb_spec (c * 1000) t); [| lia]. eexists. reflexivity.
Qed.

(* The monotone clock is necessary: a clock that steps back admits twice the burst in zero net time. *)
Theorem tb_rate_bound_needs_monotone_clock : exists burst rate s calls got s',
  config burst rate /\ valid burst s /\ Forall call_ok calls /\
  tb_run burst rate s calls = Some (got, s') /\ burst + rate * (last s' - last s) < got.
Proof.
  exists 1000, 1, (Slot 1000 10000), [(10000, 1); (0, 0); (10000, 1)], 2000, (Slot 0 10000).
  split; [unfold config; lia |]. split; [unfold valid, time; cbn [tokens last]; lia |].
  split; [repeat constructor; cbn [fst snd]; lia |].
  split; [vm_compute; reflexivity | cbn [last]; lia].
Qed.
