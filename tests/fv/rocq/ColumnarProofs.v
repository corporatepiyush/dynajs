(* Machine-checked proofs for Arrow alignment & validity bitmaps,
   Parquet Thrift Compact ZigZag & ULEB128 varint, and Parquet row-group count. *)
From Stdlib Require Import ZArith List Bool Lia.
From FV Require Import ColumnarModel.
Import ListNotations.
Open Scope Z_scope.

(* --- Arrow alignment & validity bitmap theorems --- *)

Theorem arrow_align8_spec : forall n,
  0 <= n ->
  n <= arrow_align8 n < n + 8 /\
  arrow_align8 n mod 8 = 0 /\
  arrow_align8 (arrow_align8 n) = arrow_align8 n.
Proof.
  intros n Hn.
  unfold arrow_align8.
  pose proof (Z.div_mod (n + 7) 8 ltac:(lia)) as Hdm.
  pose proof (Z.mod_pos_bound (n + 7) 8 ltac:(lia)) as Hmod.
  split; [lia |].
  split.
  - apply Z.mod_mul; lia.
  - rewrite Z.add_comm, Z.div_add by lia.
    change (7 / 8) with 0.
    lia.
Qed.

Theorem arrow_bitmap_bounds : forall i n,
  0 <= i < n ->
  0 <= arrow_bitmap_byte i < arrow_bitmap_bytes n /\
  1 <= arrow_bitmap_mask i <= 128.
Proof.
  intros i n [Hi Hin].
  unfold arrow_bitmap_byte, arrow_bitmap_bytes, arrow_bitmap_mask.
  pose proof (Z.div_mod i 8 ltac:(lia)) as Hdmi.
  pose proof (Z.mod_pos_bound i 8 ltac:(lia)) as Hmodi.
  pose proof (Z.div_mod (n + 7) 8 ltac:(lia)) as Hdmn.
  pose proof (Z.mod_pos_bound (n + 7) 8 ltac:(lia)) as Hmodn.
  split; [lia |].
  split.
  - change 1 with (2 ^ 0). apply Z.pow_le_mono_r; lia.
  - change 128 with (2 ^ 7). apply Z.pow_le_mono_r; lia.
Qed.

Theorem arrow_bitmap_distinct : forall i1 i2 n,
  0 <= i1 < i2 ->
  i2 < n ->
  (arrow_bitmap_byte i1, arrow_bitmap_mask i1) <>
  (arrow_bitmap_byte i2, arrow_bitmap_mask i2).
Proof.
  intros i1 i2 n [H0 H12] H2n Heq.
  unfold arrow_bitmap_byte, arrow_bitmap_mask in Heq.
  injection Heq as Hdiv Hpow.
  pose proof (Z.mod_pos_bound i1 8 ltac:(lia)) as Hm1.
  pose proof (Z.mod_pos_bound i2 8 ltac:(lia)) as Hm2.
  assert (Hmod : i1 mod 8 = i2 mod 8).
  { apply Z.pow_inj_r with (a := 2); lia. }
  pose proof (Z.div_mod i1 8 ltac:(lia)).
  pose proof (Z.div_mod i2 8 ltac:(lia)).
  lia.
Qed.

(* --- Parquet ZigZag roundtrip theorems --- *)

Theorem pq_zigzag_roundtrip_enc_dec : forall v,
  -(2 ^ 63) <= v < 2 ^ 63 ->
  0 <= pq_zigzag_enc64 v < 2 ^ 64 /\
  pq_zigzag_dec64 (pq_zigzag_enc64 v) = v.
Proof.
  intros v [Hlo Hhi].
  change (2 ^ 63) with 9223372036854775808 in Hlo, Hhi.
  change (2 ^ 64) with 18446744073709551616.
  unfold pq_zigzag_enc64, pq_zigzag_dec64.
  destruct (Z.ltb_spec v 0) as [Hneg | Hpos].
  - split; [lia |].
    replace (-2 * v - 1) with (1 + (-v - 1) * 2) by lia.
    rewrite Z.mod_add by lia.
    change (1 mod 2) with 1.
    change (1 =? 0) with false.
    rewrite Z.div_add by lia.
    change (1 / 2) with 0.
    lia.
  - split; [lia |].
    replace (2 * v) with (v * 2) by lia.
    rewrite Z.mod_mul by lia.
    change (0 =? 0) with true.
    rewrite Z.div_mul by lia.
    reflexivity.
Qed.

Theorem pq_zigzag_roundtrip_dec_enc : forall u,
  0 <= u < 2 ^ 64 ->
  -(2 ^ 63) <= pq_zigzag_dec64 u < 2 ^ 63 /\
  pq_zigzag_enc64 (pq_zigzag_dec64 u) = u.
Proof.
  intros u [Hlo Hhi].
  change (2 ^ 64) with 18446744073709551616 in Hhi.
  change (2 ^ 63) with 9223372036854775808.
  unfold pq_zigzag_dec64, pq_zigzag_enc64.
  pose proof (Z.div_mod u 2 ltac:(lia)) as Hdm.
  pose proof (Z.mod_pos_bound u 2 ltac:(lia)) as Hmod.
  destruct (Z.eqb_spec (u mod 2) 0) as [Hev | Hodd].
  - split; [lia |].
    destruct (Z.ltb_spec (u / 2) 0); lia.
  - split; [lia |].
    destruct (Z.ltb_spec (-(u / 2) - 1) 0); lia.
Qed.

(* --- Parquet ULEB128 varint roundtrip theorem --- *)

Lemma pq_varint_enc_go_len : forall fuel u,
  (1 <= length (pq_varint_enc_go fuel u) <= S fuel)%nat.
Proof.
  induction fuel as [|k IH]; intros u.
  - cbn. lia.
  - cbn [pq_varint_enc_go].
    destruct (u <? 128).
    + cbn. lia.
    + cbn [length]. specialize (IH (u / 128)). lia.
Qed.

Lemma pq_varint_enc_go_bytes : forall fuel u b,
  0 <= u ->
  In b (pq_varint_enc_go fuel u) ->
  0 <= b <= 255.
Proof.
  induction fuel as [|k IH]; intros u b Hu Hin.
  - cbn in Hin. destruct Hin as [<- | []].
    pose proof (Z.mod_pos_bound u 128 ltac:(lia)). lia.
  - cbn [pq_varint_enc_go] in Hin.
    destruct (Z.ltb_spec u 128) as [Hlt | Hge].
    + cbn in Hin. destruct Hin as [<- | []]. lia.
    + cbn [In] in Hin. destruct Hin as [<- | Htail].
      * pose proof (Z.mod_pos_bound u 128 ltac:(lia)). lia.
      * apply IH with (u := u / 128); [apply Z.div_pos; lia | exact Htail].
Qed.

Lemma pq_varint_dec_enc_go : forall fuel u rest acc shift consumed,
  0 <= u < 128 ^ Z.of_nat (S fuel) ->
  0 <= acc ->
  0 <= shift <= 63 ->
  acc + u * 2 ^ shift < 2 ^ 64 ->
  pq_varint_dec_go (pq_varint_enc_go fuel u ++ rest) acc shift consumed =
  Some (acc + u * 2 ^ shift, (consumed + length (pq_varint_enc_go fuel u))%nat).
Proof.
  induction fuel as [|k IH]; intros u rest acc shift consumed Hu Hacc Hsh Hbound.
  - cbn [pq_varint_enc_go app length pq_varint_dec_go].
    change (128 ^ Z.of_nat 1) with 128 in Hu.
    rewrite (Z.mod_small u 128) by lia.
    assert (Hsh_ok : ((64 <=? shift) || ((shift =? 63) && (1 <? u))) = false).
    { destruct (Z.eqb_spec shift 63) as [-> | Hne].
      - change (64 <=? 63) with false. simpl.
        apply Z.ltb_ge.
        change (2 ^ 63) with 9223372036854775808 in Hbound.
        change (2 ^ 64) with 18446744073709551616 in Hbound.
        lia.
      - replace (64 <=? shift) with false by (symmetry; apply Z.leb_gt; lia).
        reflexivity. }
    rewrite Hsh_ok.
    rewrite (Z.mod_small u 128) by lia.
    replace (u <? 128) with true by (symmetry; apply Z.ltb_lt; lia).
    f_equal. f_equal. lia.
  - cbn [pq_varint_enc_go].
    destruct (Z.ltb_spec u 128) as [Hlt | Hge].
    + cbn [app length pq_varint_dec_go].
      assert (Hsh_ok : ((64 <=? shift) || ((shift =? 63) && (1 <? u))) = false).
      { destruct (Z.eqb_spec shift 63) as [-> | Hne].
        - change (64 <=? 63) with false. simpl.
          apply Z.ltb_ge.
          change (2 ^ 63) with 9223372036854775808 in Hbound.
          change (2 ^ 64) with 18446744073709551616 in Hbound.
          lia.
        - replace (64 <=? shift) with false by (symmetry; apply Z.leb_gt; lia).
          reflexivity. }
      rewrite Hsh_ok.
      rewrite (Z.mod_small u 128) by lia.
      replace (u <? 128) with true by (symmetry; apply Z.ltb_lt; lia).
      f_equal. f_equal. lia.
    + cbn [app length pq_varint_dec_go].
      assert (Hpow_pos : 0 < 2 ^ shift) by (apply Z.pow_pos_nonneg; lia).
      assert (Hsh_lt : shift <= 56).
      { destruct (Z_le_gt_dec shift 56) as [Hle | Hgt]; [exact Hle |].
        assert (H257 : 2 ^ 57 <= 2 ^ shift) by (apply Z.pow_le_mono_r; lia).
        change (2 ^ 57) with 144115188075855872 in H257.
        assert (Hbig : 128 * 2 ^ 57 <= u * 2 ^ shift).
        { transitivity (128 * 2 ^ shift); nia. }
        change (128 * 144115188075855872) with 18446744073709551616 in Hbig.
        change (2 ^ 64) with 18446744073709551616 in Hbound.
        lia. }
      pose proof (Z.mod_pos_bound u 128 ltac:(lia)) as Hmod.
      pose proof (Z.div_mod u 128 ltac:(lia)) as Hdm.
      replace ((64 <=? shift) || ((shift =? 63) && (1 <? 128 + u mod 128))) with false.
      2:{ replace (64 <=? shift) with false by (symmetry; apply Z.leb_gt; lia).
          replace (shift =? 63) with false by (symmetry; apply Z.eqb_neq; lia).
          reflexivity. }
      assert (Hchunk : (128 + u mod 128) mod 128 = u mod 128).
      { replace (128 + u mod 128) with (u mod 128 + 1 * 128) by lia.
        rewrite Z.mod_add by lia. apply Z.mod_small; lia. }
      rewrite Hchunk.
      replace (128 + u mod 128 <? 128) with false by (symmetry; apply Z.ltb_ge; lia).
      assert (Hpow_step : 2 ^ (shift + 7) = 128 * 2 ^ shift).
      { rewrite Z.pow_add_r by lia. change (2 ^ 7) with 128. lia. }
      assert (Hu' : 0 <= u / 128 < 128 ^ Z.of_nat (S k)).
      { rewrite Nat2Z.inj_succ, Z.pow_succ_r in Hu by lia.
        split; [apply Z.div_pos | apply Z.div_lt_upper_bound]; lia. }
      assert (Hacc' : 0 <= acc + u mod 128 * 2 ^ shift) by nia.
      assert (Heq_acc : acc + u mod 128 * 2 ^ shift + u / 128 * 2 ^ (shift + 7) = acc + u * 2 ^ shift).
      { rewrite Hpow_step. nia. }
      rewrite IH; try lia.
      rewrite Heq_acc. f_equal. f_equal. lia.
Qed.

Theorem pq_varint_roundtrip : forall u rest,
  0 <= u < 2 ^ 64 ->
  pq_varint_dec (pq_varint_enc u ++ rest) = Some (u, length (pq_varint_enc u)) /\
  (1 <= length (pq_varint_enc u) <= 10)%nat /\
  (forall b, In b (pq_varint_enc u) -> 0 <= b <= 255).
Proof.
  intros u rest [Hu0 Huhi].
  unfold pq_varint_enc, pq_varint_dec.
  split; [| split].
  - assert (Hu_range : 0 <= u < 128 ^ Z.of_nat 10).
    { change (128 ^ Z.of_nat 10) with 1180591620717411303424.
      change (2 ^ 64) with 18446744073709551616 in Huhi. lia. }
    assert (Hbound : 0 + u * 2 ^ 0 < 2 ^ 64).
    { change (2 ^ 0) with 1. lia. }
    rewrite (pq_varint_dec_enc_go 9%nat u rest 0 0 0%nat Hu_range ltac:(lia) ltac:(lia) Hbound).
    change (2 ^ 0) with 1.
    f_equal. f_equal; lia.
  - apply pq_varint_enc_go_len.
  - intros b Hin. exact (pq_varint_enc_go_bytes 9%nat u b Hu0 Hin).
Qed.

(* --- Parquet row-group ceiling count theorem --- *)

Theorem pq_rg_count_spec : forall nrows rg_size,
  nrows > 0 ->
  rg_size > 0 ->
  (pq_rg_count nrows rg_size - 1) * rg_size < nrows <=
  pq_rg_count nrows rg_size * rg_size.
Proof.
  intros nrows rg_size Hn Hr.
  unfold pq_rg_count.
  replace (nrows <=? 0) with false by (symmetry; apply Z.leb_gt; lia).
  pose proof (Z.div_mod (nrows - 1) rg_size ltac:(lia)) as Hdm.
  pose proof (Z.mod_pos_bound (nrows - 1) rg_size ltac:(lia)) as Hmod.
  nia.
Qed.
