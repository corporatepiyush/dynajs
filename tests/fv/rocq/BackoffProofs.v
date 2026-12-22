(* For all C inputs: both loops compute min(start * 2^k, max) with no overflow, and jitter stays in bounds. *)
From Stdlib Require Import ZArith Bool Lia.
From FV Require Import CInt BackoffModel.
Open Scope Z_scope.

Definition u64_t (x : Z) : Prop := 0 <= x < 2 ^ 64.
Definition u32_t (x : Z) : Prop := 0 <= x < 2 ^ 32.
Definition i64_t (x : Z) : Prop := - 2 ^ 63 <= x < 2 ^ 63.

Lemma u64_small : forall x, 0 <= x < 2 ^ 64 -> u64 x = x.
Proof. intros x H. unfold u64, uwrap. apply Z.mod_small. exact H. Qed.

Lemma schk_in : forall x, - 2 ^ 63 <= x < 2 ^ 63 -> schk 64 x = Some x.
Proof.
  intros x H. unfold schk. change (64 - 1) with 63.
  destruct (Z.leb_spec (- 2 ^ 63) x); destruct (Z.ltb_spec x (2 ^ 63)); cbn [andb]; try reflexivity; lia.
Qed.

Lemma pow2_ge1 : forall k, 0 <= k -> 1 <= 2 ^ k.
Proof. intros k Hk. change 1 with (2 ^ 0). apply Z.pow_le_mono_r; lia. Qed.

(* One doubling, as the loop writes it, is min(2d, max). *)
Lemma step_min : forall d max, 0 <= d -> 0 <= max -> (if max / 2 <? d then max else 2 * d) = Z.min (2 * d) max.
Proof.
  intros d max Hd Hm. pose proof (Z.div_mod max 2). pose proof (Z.mod_pos_bound max 2).
  destruct (Z.ltb_spec (max / 2) d); lia.
Qed.

Lemma min_pow_step : forall d max n, 0 <= d -> 0 <= max -> 0 <= n ->
  Z.min (Z.min (2 * d) max * 2 ^ n) max = Z.min (d * 2 ^ (n + 1)) max.
Proof.
  intros d max n Hd Hm Hn. rewrite Z.pow_add_r, Z.pow_1_r by lia. pose proof (pow2_ge1 n Hn).
  destruct (Z.le_gt_cases (2 * d) max).
  - rewrite (Z.min_l (2 * d)) by assumption. f_equal. ring.
  - rewrite (Z.min_r (2 * d)) by lia. rewrite !Z.min_r by nia. reflexivity.
Qed.

Lemma smpp_loop_spec : forall max, 0 <= max < 2 ^ 64 -> forall (fuel : nat) i attempt d,
  0 <= d < 2 ^ 64 -> i <= attempt -> (d = 0 \/ max <= d * 2 ^ Z.of_nat fuel) ->
  (let r := smpp_loop fuel i attempt d max in if max <? r then max else r) = Z.min (d * 2 ^ (attempt - i)) max.
Proof.
  intros max Hmax fuel. induction fuel as [| f IH]; intros i a d Hd Hia Hfuel; cbv zeta; cbn [smpp_loop].
  - change (2 ^ Z.of_nat 0) with 1 in Hfuel. pose proof (pow2_ge1 (a - i)).
    destruct (Z.ltb_spec max d); [rewrite Z.min_r by nia; reflexivity |].
    destruct Hfuel as [-> | Hf]; [lia |]. assert (d = max) by lia. subst d. rewrite Z.min_r by nia. reflexivity.
  - destruct (Z.ltb_spec i a) as [Hi | Hi]; cbn [andb].
    + destruct (Z.ltb_spec d max) as [Hdm | Hdm].
      * assert (Hnext : (if max / 2 <? d then max else u64 (d * 2)) = Z.min (2 * d) max).
        { rewrite <- step_min by lia. destruct (Z.ltb_spec (max / 2) d); [reflexivity |].
          pose proof (Z.div_mod max 2). pose proof (Z.mod_pos_bound max 2). rewrite u64_small by lia. lia. }
        rewrite Hnext. cbv zeta in IH. rewrite IH.
        -- replace (a - i) with ((a - (i + 1)) + 1) by lia. apply min_pow_step; lia.
        -- lia.
        -- lia.
        -- rewrite Nat2Z.inj_succ, Z.pow_succ_r in Hfuel by lia.
           destruct Hfuel as [-> | Hf]; [left; lia |]. right.
           pose proof (pow2_ge1 (Z.of_nat f)). destruct (Z.le_gt_cases (2 * d) max).
           ++ rewrite (Z.min_l (2 * d)) by assumption. lia.
           ++ rewrite (Z.min_r (2 * d)) by lia. nia.
      * pose proof (pow2_ge1 (a - i)). destruct (Z.ltb_spec max d).
        -- rewrite Z.min_r by nia. reflexivity.
        -- assert (d = max) by lia. subst d. rewrite Z.min_r by nia. reflexivity.
    + assert (a = i) by lia. subst a. rewrite Z.sub_diag, Z.pow_0_r, Z.mul_1_r.
      destruct (Z.ltb_spec max d); lia.
Qed.

(* The delay is exactly min(base * 2^attempt, max) for every base, max and attempt. *)
Theorem smpp_delay_exact : forall base max attempt, u64_t base -> u64_t max -> u32_t attempt ->
  smpp_delay base max attempt = Z.min (base * 2 ^ attempt) max.
Proof.
  intros base max a Hb Hm Ha. unfold smpp_delay, u64_t, u32_t in *.
  pose proof (smpp_loop_spec max Hm 65 0 a base Hb) as H. cbv zeta in H. rewrite H.
  - rewrite Z.sub_0_r. reflexivity.
  - lia.
  - destruct (Z.eq_dec base 0); [left; assumption | right].
    change (Z.of_nat 65) with 65. change (2 ^ 65) with 36893488147419103232.
    change (2 ^ 64) with 18446744073709551616 in Hm. nia.
Qed.

(* The split product equals floor(h * j / 1000) and no intermediate reaches 2^64. *)
Theorem smpp_backoff_exact : forall base max attempt jitter,
  u64_t base -> u64_t max -> u32_t attempt -> u32_t jitter ->
  let h := Z.min (base * 2 ^ attempt) max / 2 in
  smpp_backoff base max attempt jitter = h + h * (jitter mod 1001) / 1000.
Proof.
  intros base max a jit Hb Hm Ha Hj h. unfold smpp_backoff. rewrite smpp_delay_exact by assumption. fold h.
  set (k := jit mod 1001). assert (Hk : 0 <= k <= 1000) by (unfold k; pose proof (Z.mod_pos_bound jit 1001); lia).
  assert (Hh : 0 <= h /\ 2 * h < 2 ^ 64).
  { unfold h, u64_t in *. assert (0 <= base * 2 ^ a). { apply Z.mul_nonneg_nonneg; [lia | apply Z.pow_nonneg; lia]. }
    pose proof (Z.div_mod (Z.min (base * 2 ^ a) max) 2). pose proof (Z.mod_pos_bound (Z.min (base * 2 ^ a) max) 2). lia. }
  pose proof (Z.div_mod h 1000 ltac:(lia)) as Hdm. pose proof (Z.mod_pos_bound h 1000 ltac:(lia)) as Hmod.
  set (q := h / 1000) in *. set (m := h mod 1000) in *.
  assert (Hq : 0 <= q) by (unfold q; apply Z.div_pos; lia).
  assert (Hsplit : h * k / 1000 = q * k + m * k / 1000).
  { replace (h * k) with (m * k + (q * k) * 1000) by (rewrite Hdm; ring).
    rewrite Z.div_add by lia. ring. }
  assert (Hmk : 0 <= m * k / 1000 <= k).
  { split; [apply Z.div_pos; nia |]. apply Z.div_le_upper_bound; nia. }
  assert (Hqk : 0 <= q * k <= 1000 * q) by nia.
  assert (Htot : h * k / 1000 <= h).
  { apply Z.div_le_upper_bound; nia. }
  change (2 ^ 64) with 18446744073709551616 in Hh.
  rewrite (u64_small (q * k)) by (change (2 ^ 64) with 18446744073709551616; lia).
  rewrite (u64_small (h + q * k)) by (change (2 ^ 64) with 18446744073709551616; lia).
  rewrite (u64_small (m * k)) by (change (2 ^ 64) with 18446744073709551616; nia).
  rewrite u64_small by (change (2 ^ 64) with 18446744073709551616; lia).
  lia.
Qed.

(* Jitter only moves the delay inside [d/2, d], and never above max. *)
Theorem smpp_backoff_bounds : forall base max attempt jitter,
  u64_t base -> u64_t max -> u32_t attempt -> u32_t jitter ->
  let d := Z.min (base * 2 ^ attempt) max in
  d / 2 <= smpp_backoff base max attempt jitter <= d /\ smpp_backoff base max attempt jitter <= max.
Proof.
  intros base max a jit Hb Hm Ha Hj d. rewrite smpp_backoff_exact by assumption. fold d. cbv zeta.
  assert (0 <= d). { unfold d, u64_t in *. assert (0 <= base * 2 ^ a). { apply Z.mul_nonneg_nonneg; [lia | apply Z.pow_nonneg; lia]. } lia. }
  assert (Hk : 0 <= jit mod 1001 <= 1000) by (pose proof (Z.mod_pos_bound jit 1001); lia).
  assert (0 <= d / 2) by (apply Z.div_pos; lia).
  assert (0 <= d / 2 * (jit mod 1001) / 1000) by (apply Z.div_pos; nia).
  assert (d / 2 * (jit mod 1001) / 1000 <= d / 2) by (apply Z.div_le_upper_bound; nia).
  pose proof (Z.div_mod d 2). pose proof (Z.mod_pos_bound d 2).
  assert (d <= max) by (unfold d; lia). lia.
Qed.

Theorem smpp_backoff_monotone : forall base base' max max' attempt attempt' jitter jitter',
  u64_t base -> u64_t base' -> u64_t max -> u64_t max' -> u32_t attempt -> u32_t attempt' -> u32_t jitter -> u32_t jitter' ->
  base <= base' -> max <= max' -> attempt <= attempt' -> jitter mod 1001 <= jitter' mod 1001 ->
  smpp_backoff base max attempt jitter <= smpp_backoff base' max' attempt' jitter'.
Proof.
  intros b b' m m' a a' j j' Hb Hb' Hm Hm' Ha Ha' Hj Hj' H1 H2 H3 H4.
  rewrite !smpp_backoff_exact by assumption. cbv zeta. unfold u64_t, u32_t in *.
  assert (Hpow : 2 ^ a <= 2 ^ a') by (apply Z.pow_le_mono_r; lia).
  assert (Hpos : 0 <= 2 ^ a) by (apply Z.pow_nonneg; lia).
  assert (Hd : 0 <= Z.min (b * 2 ^ a) m <= Z.min (b' * 2 ^ a') m').
  { split; [assert (0 <= b * 2 ^ a) by (apply Z.mul_nonneg_nonneg; lia); lia |].
    apply Z.min_le_compat; [| assumption]. apply Z.mul_le_mono_nonneg; lia. }
  set (d := Z.min (b * 2 ^ a) m) in *. set (d' := Z.min (b' * 2 ^ a') m') in *.
  assert (Hh : 0 <= d / 2 <= d' / 2). { split; [apply Z.div_pos; lia | apply Z.div_le_mono; lia]. }
  pose proof (Z.mod_pos_bound j 1001). pose proof (Z.mod_pos_bound j' 1001).
  apply Z.add_le_mono; [lia |]. apply Z.div_le_mono; [lia |]. apply Z.mul_le_mono_nonneg; lia.
Qed.

Lemma jq_loop_spec : forall max, 1 <= max < 2 ^ 63 -> forall (fuel : nat) i attempt d,
  1 <= d <= max -> max <= d * 2 ^ Z.of_nat fuel ->
  jq_loop fuel i attempt d max = Some (Z.min (d * 2 ^ (Z.max attempt i - i)) max).
Proof.
  intros max Hmax fuel. induction fuel as [| f IH]; intros i a d Hd Hfuel; cbn [jq_loop].
  - change (2 ^ Z.of_nat 0) with 1 in Hfuel. assert (d = max) by lia. subst d.
    pose proof (pow2_ge1 (Z.max a i - i)). rewrite Z.min_r by nia. reflexivity.
  - destruct (Z.ltb_spec i a) as [Hi | Hi]; cbn [andb].
    + destruct (Z.ltb_spec d max) as [Hdm | Hdm].
      * assert (Hnext : (if max / 2 <? d then Some max else schk 64 (d * 2)) = Some (Z.min (2 * d) max)).
        { rewrite <- step_min by lia. destruct (Z.ltb_spec (max / 2) d); [reflexivity |].
          pose proof (Z.div_mod max 2). pose proof (Z.mod_pos_bound max 2). rewrite schk_in by lia. f_equal. lia. }
        rewrite Hnext. rewrite IH.
        -- f_equal. replace (Z.max a i - i) with ((Z.max a (i + 1) - (i + 1)) + 1) by lia. apply min_pow_step; lia.
        -- lia.
        -- rewrite Nat2Z.inj_succ, Z.pow_succ_r in Hfuel by lia.
           pose proof (pow2_ge1 (Z.of_nat f)). destruct (Z.le_gt_cases (2 * d) max).
           ++ rewrite (Z.min_l (2 * d)) by assumption. lia.
           ++ rewrite (Z.min_r (2 * d)) by lia. nia.
      * assert (d = max) by lia. subst d. pose proof (pow2_ge1 (Z.max a i - i)). rewrite Z.min_r by nia. reflexivity.
    + rewrite Z.max_r by lia. rewrite Z.sub_diag, Z.pow_0_r, Z.mul_1_r. rewrite Z.min_l by lia. reflexivity.
Qed.

(* No signed overflow for any int64 inputs, and the delay is min(min(base, max) * 2^(attempt-1), max). *)
Theorem jq_delay_exact : forall attempt base max, i64_t attempt -> i64_t base -> i64_t max ->
  jq_delay attempt base max =
  Some (if (base <=? 0) || (max <=? 0) then 0 else Z.min (Z.min base max * 2 ^ (Z.max attempt 1 - 1)) max).
Proof.
  intros a b m Ha Hb Hm. unfold jq_delay, i64_t in *.
  destruct (Z.leb_spec b 0) as [Hb0 | Hb0]; [reflexivity |].
  destruct (Z.leb_spec m 0) as [Hm0 | Hm0]; cbn [orb]; [reflexivity |].
  assert (Hmin : (if b <? m then b else m) = Z.min b m) by (destruct (Z.ltb_spec b m); lia).
  rewrite Hmin. apply jq_loop_spec; [lia | lia |].
  change (Z.of_nat 64) with 64. change (2 ^ 64) with 18446744073709551616. change (2 ^ 63) with 9223372036854775808 in Hm. nia.
Qed.

Lemma jq_delay_range : forall attempt base max d, i64_t attempt -> i64_t base -> i64_t max ->
  0 < base -> 0 < max -> jq_delay attempt base max = Some d -> 1 <= d <= max.
Proof.
  intros a b m d Ha Hb Hm Hb0 Hm0 H. rewrite jq_delay_exact in H by assumption.
  destruct (Z.leb_spec b 0); [lia |]. destruct (Z.leb_spec m 0); [lia |]. cbn [orb] in H. injection H as <-.
  pose proof (pow2_ge1 (Z.max a 1 - 1)). split; [| lia]. apply Z.min_glb; [| lia].
  assert (1 <= Z.min b m) by lia. nia.
Qed.

Definition span_of (d : Z) (k : jitter_kind) : Z :=
  match k with JNone => 0 | JFull => d | JFrac s => s end.

(* Given 0 <= span <= d (the float product is not proved here): no UB, and d - span <= result <= d. *)
Theorem jq_jitter_bounds : forall d k rnd, 0 <= d < 2 ^ 63 -> 0 <= span_of d k <= d -> u64_t rnd ->
  exists v, jq_jitter d k rnd = Some v /\ v = d - rnd mod (span_of d k + 1) /\ d - span_of d k <= v <= d.
Proof.
  intros d k rnd Hd Hs Hr. unfold jq_jitter, u64_t in *.
  assert (Hgen : forall s, 0 <= s <= d ->
    (if u64 (u64 s + 1) =? 0 then None else schk 64 (d - swrap 64 (rnd mod u64 (u64 s + 1))))
    = Some (d - rnd mod (s + 1))).
  { intros s Hsr. change (2 ^ 63) with 9223372036854775808 in Hd. change (2 ^ 64) with 18446744073709551616 in Hr.
    rewrite (u64_small s) by (change (2 ^ 64) with 18446744073709551616; lia).
    rewrite u64_small by (change (2 ^ 64) with 18446744073709551616; lia).
    destruct (Z.eqb_spec (s + 1) 0); [lia |].
    pose proof (Z.mod_pos_bound rnd (s + 1) ltac:(lia)) as Hm.
    assert (Hsw : swrap 64 (rnd mod (s + 1)) = rnd mod (s + 1)).
    { unfold swrap. change (64 - 1) with 63. change (2 ^ 63) with 9223372036854775808.
      change (2 ^ 64) with 18446744073709551616. rewrite Z.mod_small by lia. lia. }
    rewrite Hsw. apply schk_in. change (2 ^ 63) with 9223372036854775808. lia. }
  destruct k as [| | s]; cbn [span_of] in *.
  - exists d. rewrite Z.mod_1_r. repeat split; lia.
  - rewrite Hgen by lia. eexists. split; [reflexivity |]. split; [reflexivity |].
    pose proof (Z.mod_pos_bound rnd (d + 1) ltac:(lia)). lia.
  - rewrite Hgen by lia. eexists. split; [reflexivity |]. split; [reflexivity |].
    pose proof (Z.mod_pos_bound rnd (s + 1) ltac:(lia)). lia.
Qed.

(* The whole function: defined (no UB) and within [0, max] for every input. *)
Theorem jq_backoff_safe : forall attempt base max k rnd, i64_t attempt -> i64_t base -> i64_t max -> u64_t rnd ->
  (forall d, jq_delay attempt base max = Some d -> 0 <= span_of d k <= d) ->
  exists v, jq_backoff attempt base max k rnd = Some v /\ 0 <= v /\ (0 < base -> 0 < max -> v <= max).
Proof.
  intros a b m k rnd Ha Hb Hm Hr Hspan. unfold jq_backoff.
  destruct (Z.leb_spec b 0) as [Hb0 | Hb0]; [exists 0; repeat split; lia |].
  destruct (Z.leb_spec m 0) as [Hm0 | Hm0]; cbn [orb]; [exists 0; repeat split; lia |].
  pose proof (jq_delay_exact a b m Ha Hb Hm) as He.
  destruct (jq_delay a b m) as [d |] eqn:E; [| discriminate].
  pose proof (jq_delay_range a b m d Ha Hb Hm Hb0 Hm0 E) as Hd.
  destruct (jq_jitter_bounds d k rnd) as (v & Hv & _ & Hvr); [unfold i64_t in Hm; lia | apply Hspan; reflexivity | assumption |].
  exists v. specialize (Hspan d eq_refl). repeat split; [assumption | lia | lia].
Qed.

Theorem jq_delay_monotone : forall attempt attempt' base max d d',
  i64_t attempt -> i64_t attempt' -> i64_t base -> i64_t max -> attempt <= attempt' ->
  jq_delay attempt base max = Some d -> jq_delay attempt' base max = Some d' -> d <= d'.
Proof.
  intros a a' b m d d' Ha Ha' Hb Hm Hle H H'. rewrite jq_delay_exact in H, H' by assumption.
  injection H as <-. injection H' as <-.
  destruct (Z.leb_spec b 0); [cbn [orb]; lia |]. destruct (Z.leb_spec m 0); cbn [orb]; [lia |].
  apply Z.min_le_compat_r. apply Z.mul_le_mono_nonneg_l; [lia |]. apply Z.pow_le_mono_r; lia.
Qed.
