(* Machine-checked proofs for MQTT Variable Byte Integers, MQTT topic wildcard matching,
   and NATS subject wildcard matching. *)
From Stdlib Require Import ZArith List Bool Lia.
From FV Require Import PubSubModel.
Import ListNotations.
Open Scope Z_scope.

(* --- MQTT VBI roundtrip & injectivity theorems --- *)

Lemma mqtt_vbi_enc_go_len : forall fuel v,
  (1 <= length (mqtt_vbi_enc_go fuel v) <= S fuel)%nat.
Proof.
  induction fuel as [|k IH]; intros v.
  - cbn. lia.
  - cbn [mqtt_vbi_enc_go].
    destruct (v <? 128).
    + cbn. lia.
    + cbn [length]. specialize (IH (v / 128)). lia.
Qed.

Lemma mqtt_vbi_enc_go_bytes : forall fuel v b,
  0 <= v ->
  In b (mqtt_vbi_enc_go fuel v) ->
  0 <= b <= 255.
Proof.
  induction fuel as [|k IH]; intros v b Hv Hin.
  - cbn in Hin. destruct Hin as [<- | []].
    pose proof (Z.mod_pos_bound v 128 ltac:(lia)). lia.
  - cbn [mqtt_vbi_enc_go] in Hin.
    destruct (Z.ltb_spec v 128) as [Hlt | Hge].
    + cbn in Hin. destruct Hin as [<- | []]. lia.
    + cbn [In] in Hin. destruct Hin as [<- | Htail].
      * pose proof (Z.mod_pos_bound v 128 ltac:(lia)). lia.
      * apply IH with (v := v / 128); [apply Z.div_pos; lia | exact Htail].
Qed.

Lemma mqtt_vbi_dec_enc_go : forall fuel v rest acc shift idx,
  0 <= v < 128 ^ Z.of_nat (S fuel) ->
  ((idx > 0)%nat -> 0 < v) ->
  0 <= acc ->
  0 <= shift ->
  (idx + S fuel <= 4)%nat ->
  mqtt_vbi_dec_go (mqtt_vbi_enc_go fuel v ++ rest) acc shift idx =
  Some (acc + v * 2 ^ shift, (idx + length (mqtt_vbi_enc_go fuel v))%nat).
Proof.
  induction fuel as [|k IH]; intros v rest acc shift idx Hv Hnz Hacc Hsh Hidx.
  - cbn [mqtt_vbi_enc_go app length mqtt_vbi_dec_go].
    change (128 ^ Z.of_nat 1) with 128 in Hv.
    rewrite (Z.mod_small v 128) by lia.
    replace (4 <=? Z.of_nat idx) with false by (symmetry; apply Z.leb_gt; lia).
    rewrite (Z.mod_small v 128) by lia.
    replace (v <? 128) with true by (symmetry; apply Z.ltb_lt; lia).
    assert (Hnc : ((0 <? Z.of_nat idx) && (v =? 0)) = false).
    { destruct (Z.ltb_spec 0 (Z.of_nat idx)) as [Hgt | Hle].
      - cbn. apply Z.eqb_neq.
        assert (Hnz' : 0 < v) by (apply Hnz; lia). lia.
      - reflexivity. }
    rewrite Hnc.
    f_equal. f_equal. lia.
  - cbn [mqtt_vbi_enc_go].
    destruct (Z.ltb_spec v 128) as [Hlt | Hge].
    + cbn [app length mqtt_vbi_dec_go].
      replace (4 <=? Z.of_nat idx) with false by (symmetry; apply Z.leb_gt; lia).
      rewrite (Z.mod_small v 128) by lia.
      replace (v <? 128) with true by (symmetry; apply Z.ltb_lt; lia).
      assert (Hnc : ((0 <? Z.of_nat idx) && (v =? 0)) = false).
      { destruct (Z.ltb_spec 0 (Z.of_nat idx)) as [Hgt | Hle].
        - cbn. apply Z.eqb_neq.
          assert (Hnz' : 0 < v) by (apply Hnz; lia). lia.
        - reflexivity. }
      rewrite Hnc.
      f_equal. f_equal. lia.
    + cbn [app length mqtt_vbi_dec_go].
      replace (4 <=? Z.of_nat idx) with false by (symmetry; apply Z.leb_gt; lia).
      pose proof (Z.mod_pos_bound v 128 ltac:(lia)) as Hmod.
      pose proof (Z.div_mod v 128 ltac:(lia)) as Hdm.
      assert (Hchunk : (128 + v mod 128) mod 128 = v mod 128).
      { replace (128 + v mod 128) with (v mod 128 + 1 * 128) by lia.
        rewrite Z.mod_add by lia. apply Z.mod_small; lia. }
      rewrite Hchunk.
      replace (128 + v mod 128 <? 128) with false by (symmetry; apply Z.ltb_ge; lia).
      assert (Hpow_pos : 0 < 2 ^ shift) by (apply Z.pow_pos_nonneg; lia).
      assert (Hpow_step : 2 ^ (shift + 7) = 128 * 2 ^ shift).
      { rewrite Z.pow_add_r by lia. change (2 ^ 7) with 128. lia. }
      assert (Hv' : 0 <= v / 128 < 128 ^ Z.of_nat (S k)).
      { rewrite Nat2Z.inj_succ, Z.pow_succ_r in Hv by lia.
        split; [apply Z.div_pos | apply Z.div_lt_upper_bound]; lia. }
      assert (Hv'_pos : 0 < v / 128).
      { assert (Hdiv_ge : 1 <= v / 128).
        { apply Z.div_le_lower_bound; lia. }
        lia. }
      assert (Hacc' : 0 <= acc + v mod 128 * 2 ^ shift) by nia.
      assert (Heq_acc : acc + v mod 128 * 2 ^ shift + v / 128 * 2 ^ (shift + 7) = acc + v * 2 ^ shift).
      { rewrite Hpow_step. nia. }
      rewrite IH; try lia.
      rewrite Heq_acc. f_equal. f_equal. lia.
Qed.

Theorem mqtt_vbi_roundtrip : forall v rest,
  0 <= v <= 268435455 ->
  mqtt_vbi_decode (mqtt_vbi_encode v ++ rest) = Some (v, length (mqtt_vbi_encode v)) /\
  (1 <= length (mqtt_vbi_encode v) <= 4)%nat /\
  (forall b, In b (mqtt_vbi_encode v) -> 0 <= b <= 255).
Proof.
  intros v rest [Hv0 Hvhi].
  unfold mqtt_vbi_encode, mqtt_vbi_decode.
  split; [| split].
  - assert (Hv_range : 0 <= v < 128 ^ Z.of_nat 4).
    { change (128 ^ Z.of_nat 4) with 268435456. lia. }
    rewrite (mqtt_vbi_dec_enc_go 3%nat v rest 0 0 0%nat Hv_range ltac:(lia) ltac:(lia) ltac:(lia) ltac:(lia)).
    change (2 ^ 0) with 1.
    f_equal. f_equal; lia.
  - apply mqtt_vbi_enc_go_len.
  - intros b Hin. exact (mqtt_vbi_enc_go_bytes 3%nat v b Hv0 Hin).
Qed.

Theorem mqtt_vbi_injective : forall v1 v2,
  0 <= v1 <= 268435455 ->
  0 <= v2 <= 268435455 ->
  mqtt_vbi_encode v1 = mqtt_vbi_encode v2 ->
  v1 = v2.
Proof.
  intros v1 v2 Hv1 Hv2 Heq.
  destruct (mqtt_vbi_roundtrip v1 [] Hv1) as [H1 _].
  destruct (mqtt_vbi_roundtrip v2 [] Hv2) as [H2 _].
  rewrite app_nil_r in H1, H2.
  rewrite Heq in H1.
  rewrite H2 in H1.
  congruence.
Qed.

(* --- MQTT topic wildcard matching theorems --- *)

Theorem mqtt_sys_topic_excluded : forall trest frest,
  mqtt_topic_match [35] (36 :: trest) = false /\
  mqtt_topic_match (43 :: frest) (36 :: trest) = false.
Proof.
  intros trest frest.
  split; reflexivity.
Qed.

Theorem mqtt_hash_matches_non_sys : forall c trest,
  c <> 36 ->
  mqtt_topic_name_valid (c :: trest) = true ->
  mqtt_topic_match [35] (c :: trest) = true.
Proof.
  intros c trest Hne Hvalid.
  unfold mqtt_topic_match.
  replace (c =? 36) with false by (symmetry; apply Z.eqb_neq; exact Hne).
  cbn [andb mqtt_topic_filter_valid split_char mqtt_filter_levels_valid zlist_eqb].
  rewrite Hvalid.
  reflexivity.
Qed.

(* --- NATS subject wildcard matching theorems --- *)

Theorem nats_gt_matches_nonempty : forall t rest,
  nats_subject_match_tokens [[62]] (t :: rest) = true /\
  nats_subject_match_tokens [[62]] [] = false.
Proof.
  intros t rest.
  split; reflexivity.
Qed.

Theorem nats_star_matches_single : forall tok t1 t2 rest,
  nats_subject_match_tokens [[42]] [tok] = true /\
  nats_subject_match_tokens [[42]] (t1 :: t2 :: rest) = false.
Proof.
  intros tok t1 t2 rest.
  split; reflexivity.
Qed.

Lemma zlist_eqb_refl : forall xs,
  zlist_eqb xs xs = true.
Proof.
  induction xs as [|x xs IH].
  - reflexivity.
  - cbn. rewrite Z.eqb_refl. exact IH.
Qed.

Theorem nats_literal_refl : forall st,
  nats_subject_match_tokens st st = true.
Proof.
  induction st as [|t rest IH].
  - reflexivity.
  - destruct rest as [|t2 rest2].
    + cbn [nats_subject_match_tokens].
      destruct (zlist_eqb t [62]); [reflexivity |].
      rewrite zlist_eqb_refl. apply orb_true_r.
    + cbn [nats_subject_match_tokens].
      destruct (zlist_eqb t [42]); [exact IH |].
      rewrite zlist_eqb_refl.
      exact IH.
Qed.
