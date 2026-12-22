(* For every width w and every size_t input: the saturating helpers compute min(exact, DYN_SAT_MAX). *)
From Stdlib Require Import ZArith Bool Lia.
From FV Require Import CInt SatModel.
Open Scope Z_scope.

Definition sz (w x : Z) : Prop := 0 <= x < 2 ^ w.

Lemma pow_ge4 : forall w, 2 <= w -> 4 <= 2 ^ w.
Proof. intros w H. change 4 with (2 ^ 2). apply Z.pow_le_mono_r; lia. Qed.

Lemma sat_max_bounds : forall w, 2 <= w -> 1 <= sat_max w /\ 2 * sat_max w < 2 ^ w /\ 2 ^ w <= 2 * sat_max w + 2.
Proof.
  intros w H. pose proof (pow_ge4 w H). unfold sat_max, size_max.
  pose proof (Z.div_mod (2 ^ w - 1) 2). pose proof (Z.mod_pos_bound (2 ^ w - 1) 2). lia.
Qed.

Lemma sat_clip : forall w x, 2 <= w -> 0 <= x ->
  (if (2 ^ w <=? x) || (sat_max w <? uwrap w x) then sat_max w else uwrap w x) = Z.min x (sat_max w).
Proof.
  intros w x Hw Hx. pose proof (sat_max_bounds w Hw). unfold uwrap.
  destruct (Z.leb_spec (2 ^ w) x) as [Hbig | Hsmall]; cbn [orb].
  - lia.
  - rewrite Z.mod_small by lia. destruct (Z.ltb_spec (sat_max w) x); lia.
Qed.

Theorem sat_mul_exact : forall w a b, 2 <= w -> sz w a -> sz w b -> sat_mul w a b = Z.min (a * b) (sat_max w).
Proof. intros w a b Hw [Ha _] [Hb _]. unfold sat_mul. apply sat_clip; [assumption | nia]. Qed.

Theorem sat_add_exact : forall w a b, 2 <= w -> sz w a -> sz w b -> sat_add w a b = Z.min (a + b) (sat_max w).
Proof. intros w a b Hw [Ha _] [Hb _]. unfold sat_add. apply sat_clip; [assumption | lia]. Qed.

Lemma min_sz : forall w x, 2 <= w -> 0 <= x -> sz w (Z.min x (sat_max w)).
Proof. intros w x Hw Hx. pose proof (sat_max_bounds w Hw). unfold sz. lia. Qed.

Theorem sat_mul3_exact : forall w a b c, 2 <= w -> sz w a -> sz w b -> sz w c ->
  sat_mul3 w a b c = Z.min (a * b * c) (sat_max w).
Proof.
  intros w a b c Hw Ha Hb Hc. unfold sat_mul3. pose proof (sat_max_bounds w Hw).
  destruct Ha as [Ha Ha'], Hb as [Hb Hb'].
  rewrite (sat_mul_exact w a b) by (unfold sz; lia).
  rewrite sat_mul_exact; [| assumption | apply min_sz; [assumption | nia] | assumption].
  destruct Hc as [Hc _]. destruct (Z.le_gt_cases (a * b) (sat_max w)).
  - rewrite (Z.min_l (a * b)) by assumption. reflexivity.
  - rewrite (Z.min_r (a * b)) by lia. destruct (Z.eq_dec c 0) as [-> | Hc0]; [lia |].
    rewrite !Z.min_r by nia. reflexivity.
Qed.

Theorem sat_mla_exact : forall w a b c, 2 <= w -> sz w a -> sz w b -> sz w c ->
  sat_mla w a b c = Z.min (a * b + c) (sat_max w).
Proof.
  intros w a b c Hw Ha Hb Hc. unfold sat_mla. pose proof (sat_max_bounds w Hw).
  rewrite (sat_mul_exact w a b) by assumption. destruct Ha as [Ha _], Hb as [Hb _].
  rewrite sat_add_exact; [| assumption | apply min_sz; [assumption | nia] | assumption].
  destruct Hc as [Hc _]. lia.
Qed.

(* A result below DYN_SAT_MAX is the exact product: no allocation is ever smaller than asked. *)
Theorem sat_mul_below_max_is_exact : forall w a b, 2 <= w -> sz w a -> sz w b ->
  sat_mul w a b < sat_max w -> sat_mul w a b = a * b.
Proof. intros w a b Hw Ha Hb. rewrite sat_mul_exact by assumption. lia. Qed.

Theorem sat_mul_monotone : forall w a a' b b', 2 <= w -> sz w a -> sz w a' -> sz w b -> sz w b' ->
  a <= a' -> b <= b' -> sat_mul w a b <= sat_mul w a' b'.
Proof.
  intros w a a' b b' Hw Ha Ha' Hb Hb' H1 H2. rewrite !sat_mul_exact by assumption.
  unfold sz in *. apply Z.min_le_compat_r. nia.
Qed.

Theorem sat_add_monotone : forall w a a' b b', 2 <= w -> sz w a -> sz w a' -> sz w b -> sz w b' ->
  a <= a' -> b <= b' -> sat_add w a b <= sat_add w a' b'.
Proof. intros w a a' b b' Hw Ha Ha' Hb Hb' H1 H2. rewrite !sat_add_exact by assumption. lia. Qed.

Lemma double_exact : forall w n, 2 <= w -> 0 <= n <= sat_max w -> sat_mul w n 2 = Z.min (n * 2) (sat_max w).
Proof.
  intros w n Hw Hn. pose proof (sat_max_bounds w Hw). pose proof (pow_ge4 w Hw).
  apply sat_mul_exact; unfold sz; lia.
Qed.

Lemma grow_loop_spec : forall w need, 2 <= w -> forall (fuel : nat) n,
  1 <= n <= sat_max w -> sat_max w <= n * 2 ^ Z.of_nat fuel ->
  exists k, 0 <= k /\ grow_loop fuel w n need = Z.min (n * 2 ^ k) (sat_max w)
    /\ Z.min need (sat_max w) <= grow_loop fuel w n need
    /\ (forall j, 0 <= j < k -> n * 2 ^ j < need /\ n * 2 ^ j < sat_max w).
Proof.
  intros w need Hw fuel. induction fuel as [| f IH]; intros n Hn Hfuel.
  - cbn [grow_loop]. change (2 ^ Z.of_nat 0) with 1 in Hfuel. exists 0. rewrite Z.pow_0_r. repeat split; lia.
  - cbn [grow_loop]. destruct (Z.ltb_spec n need) as [Hneed | Hneed]; cbn [andb].
    + destruct (Z.ltb_spec n (sat_max w)) as [Hmax | Hmax].
      * rewrite double_exact by lia.
        rewrite Nat2Z.inj_succ, Z.pow_succ_r in Hfuel by lia.
        assert (Hpos : 1 <= 2 ^ Z.of_nat f).
        { change 1 with (2 ^ 0). apply Z.pow_le_mono_r; lia. }
        destruct (IH (Z.min (n * 2) (sat_max w))) as (k & Hk & Heq & Hge & Hlt); [lia | |].
        { destruct (Z.le_gt_cases (n * 2) (sat_max w)).
          - rewrite (Z.min_l (n * 2)) by assumption. lia.
          - rewrite Z.min_r by lia. nia. }
        exists (k + 1). split; [lia |]. split; [| split].
        -- rewrite Heq. rewrite Z.pow_add_r, Z.pow_1_r by lia.
           assert (1 <= 2 ^ k). { change 1 with (2 ^ 0). apply Z.pow_le_mono_r; lia. }
           destruct (Z.le_gt_cases (n * 2) (sat_max w)).
           ++ rewrite (Z.min_l (n * 2)) by assumption. f_equal. ring.
           ++ rewrite (Z.min_r (n * 2)) by lia. rewrite !Z.min_r by nia. reflexivity.
        -- assumption.
        -- intros j Hj. destruct (Z.eq_dec j 0) as [-> | Hj0].
           { rewrite Z.pow_0_r. lia. }
           assert (Hsplit : n * 2 ^ j = (n * 2) * 2 ^ (j - 1)).
           { replace j with (1 + (j - 1)) at 1 by lia. rewrite Z.pow_add_r, Z.pow_1_r by lia. ring. }
           destruct (Hlt (j - 1)) as [H1 H2]; [lia |].
           assert (1 <= 2 ^ (j - 1)). { change 1 with (2 ^ 0). apply Z.pow_le_mono_r; lia. }
           destruct (Z.le_gt_cases (n * 2) (sat_max w)).
           ++ rewrite (Z.min_l (n * 2)) in H1, H2 by assumption. lia.
           ++ rewrite Z.min_r in H2 by lia. nia.
      * exists 0. rewrite Z.pow_0_r. repeat split; lia.
    + exists 0. rewrite Z.pow_0_r. repeat split; lia.
Qed.

Lemma grow_start_range : forall w cap first, 2 <= w -> sz w cap -> sz w first -> 1 <= grow_start w cap first <= sat_max w.
Proof.
  intros w cap first Hw [Hc Hc'] [Hf _]. pose proof (sat_max_bounds w Hw). pose proof (pow_ge4 w Hw).
  unfold grow_start. destruct (Z.eqb_spec cap 0) as [E | E]; cbn [negb].
  - destruct (Z.eqb_spec first 0); cbn [negb]; [lia |]. destruct (Z.ltb_spec first (sat_max w)); lia.
  - rewrite sat_mul_exact; unfold sz; lia.
Qed.

(* The result is the first term of start, 2 start, 4 start, ... that holds need, clipped to DYN_SAT_MAX. *)
Theorem sat_grow_spec : forall w cap need first, 2 <= w -> sz w cap -> sz w first ->
  let s := grow_start w cap first in
  let r := sat_grow w cap need first in
  exists k, 0 <= k /\ r = Z.min (s * 2 ^ k) (sat_max w) /\ Z.min need (sat_max w) <= r
    /\ (forall j, 0 <= j < k -> s * 2 ^ j < need /\ s * 2 ^ j < sat_max w).
Proof.
  intros w cap need first Hw Hc Hf s r. unfold r, sat_grow. fold s.
  pose proof (grow_start_range w cap first Hw Hc Hf) as Hs. fold s in Hs.
  apply grow_loop_spec; [assumption | assumption |].
  rewrite Z2Nat.id by lia. pose proof (sat_max_bounds w Hw). assert (0 < 2 ^ w) by (apply Z.pow_pos_nonneg; lia). nia.
Qed.

Theorem sat_grow_range : forall w cap need first, 2 <= w -> sz w cap -> sz w first ->
  grow_start w cap first <= sat_grow w cap need first <= sat_max w.
Proof.
  intros w cap need first Hw Hc Hf.
  destruct (sat_grow_spec w cap need first Hw Hc Hf) as (k & Hk & Heq & _ & _).
  pose proof (grow_start_range w cap first Hw Hc Hf). rewrite Heq.
  assert (1 <= 2 ^ k). { change 1 with (2 ^ 0). apply Z.pow_le_mono_r; lia. } nia.
Qed.

(* No runaway over-allocation: above the start value the result stays below twice the need. *)
Theorem sat_grow_no_overshoot : forall w cap need first, 2 <= w -> sz w cap -> sz w first ->
  grow_start w cap first < sat_grow w cap need first -> sat_grow w cap need first < 2 * need.
Proof.
  intros w cap need first Hw Hc Hf Hgt.
  destruct (sat_grow_spec w cap need first Hw Hc Hf) as (k & Hk & Heq & _ & Hlt).
  pose proof (grow_start_range w cap first Hw Hc Hf).
  destruct (Z.eq_dec k 0) as [-> | Hk0].
  - rewrite Z.pow_0_r in Heq. lia.
  - destruct (Hlt (k - 1)) as [H1 _]; [lia |].
    replace k with (1 + (k - 1)) in Heq by lia. rewrite Z.pow_add_r, Z.pow_1_r in Heq by lia. nia.
Qed.

Theorem sat_grow_monotone : forall w cap need need' first, 2 <= w -> sz w cap -> sz w first ->
  need <= need' -> sat_grow w cap need first <= sat_grow w cap need' first.
Proof.
  intros w cap need need' first Hw Hc Hf Hn.
  destruct (sat_grow_spec w cap need first Hw Hc Hf) as (k & Hk & Heq & _ & Hlt).
  destruct (sat_grow_spec w cap need' first Hw Hc Hf) as (k' & Hk' & Heq' & Hge' & _).
  pose proof (grow_start_range w cap first Hw Hc Hf).
  destruct (Z.le_gt_cases k k') as [Hle | Hgt].
  - rewrite Heq, Heq'. apply Z.min_le_compat_r. apply Z.mul_le_mono_nonneg_l; [lia |]. apply Z.pow_le_mono_r; lia.
  - destruct (Hlt k') as [H1 H2]; [lia |]. lia.
Qed.

Theorem snp_adv_exact : forall w o cap r, 32 <= w -> sz w o -> sz w cap -> - 2 ^ 31 <= r < 2 ^ 31 ->
  let room := Z.max (cap - 1) 0 in
  snp_adv w o cap r = if r <? 0 then Z.min o room else Z.min (o + r) room.
Proof.
  intros w o cap r Hw [Ho Ho'] [Hc Hc'] Hr room. unfold snp_adv.
  assert (Hpow : 2 ^ 32 <= 2 ^ w) by (apply Z.pow_le_mono_r; lia).
  assert (Hroom : (if negb (cap =? 0) then uwrap w (cap - 1) else 0) = room).
  { unfold room, uwrap. destruct (Z.eqb_spec cap 0); cbn [negb]; [lia |]. rewrite Z.mod_small; lia. }
  rewrite Hroom. assert (0 <= room < 2 ^ w) by (unfold room; lia).
  destruct (Z.leb_spec room o); cbn [orb].
  - destruct (Z.ltb_spec r 0); destruct (Z.ltb_spec o room); lia.
  - destruct (Z.ltb_spec r 0).
    + destruct (Z.ltb_spec o room); lia.
    + change (2 ^ 31) with 2147483648 in Hr. change (2 ^ 32) with 4294967296 in Hpow.
      unfold uwrap. rewrite (Z.mod_small (room - o)) by lia. rewrite (Z.mod_small r) by lia.
      destruct (Z.ltb_spec (room - o) r); [lia |]. rewrite Z.mod_small by lia. lia.
Qed.

(* The offset always leaves the terminator byte: it is a valid index of the buffer. *)
Theorem snp_adv_in_bounds : forall w o cap r, 32 <= w -> sz w o -> sz w cap -> - 2 ^ 31 <= r < 2 ^ 31 ->
  0 < cap -> 0 <= snp_adv w o cap r < cap.
Proof.
  intros w o cap r Hw Ho Hc Hr Hpos. rewrite snp_adv_exact by assumption. unfold sz in *.
  destruct (Z.ltb_spec r 0); lia.
Qed.
