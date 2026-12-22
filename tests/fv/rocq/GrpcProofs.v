(* Machine-checked proofs for gRPC LPM framing, HTTP/2 frame header and
   flow-control window updates, RFC 7541 HPACK integers, and grpc-timeout. *)
From Stdlib Require Import ZArith List Bool Lia.
From FV Require Import GrpcModel.
Import ListNotations.
Open Scope Z_scope.

(* --- Big-endian 24-bit and 32-bit helpers --- *)

Lemma decode_encode_u24be : forall v,
  0 <= v < 2 ^ 24 ->
  decode_u24be ((v / 65536) mod 256) ((v / 256) mod 256) (v mod 256) = v.
Proof.
  intros v [Hlo Hhi].
  unfold decode_u24be.
  change (2 ^ 24) with 16777216 in Hhi.
  assert (H0 : v = 256 * (v / 256) + v mod 256) by (apply Z.div_mod; lia).
  assert (H1 : v / 256 = 256 * ((v / 256) / 256) + (v / 256) mod 256) by (apply Z.div_mod; lia).
  rewrite Z.div_div in H1 by lia.
  change (256 * 256) with 65536 in H1.
  assert (H2 : 0 <= v / 65536 < 256).
  { split; [apply Z.div_pos | apply Z.div_lt_upper_bound]; lia. }
  rewrite Z.mod_small by lia.
  lia.
Qed.

Lemma decode_encode_u32be : forall v,
  0 <= v < 2 ^ 32 ->
  decode_u32be ((v / 16777216) mod 256) ((v / 65536) mod 256) ((v / 256) mod 256) (v mod 256) = v.
Proof.
  intros v [Hlo Hhi].
  unfold decode_u32be.
  change (2 ^ 32) with 4294967296 in Hhi.
  assert (H0 : v = 256 * (v / 256) + v mod 256) by (apply Z.div_mod; lia).
  assert (H1 : v / 256 = 256 * ((v / 256) / 256) + (v / 256) mod 256) by (apply Z.div_mod; lia).
  rewrite Z.div_div in H1 by lia.
  change (256 * 256) with 65536 in H1.
  assert (H2 : v / 65536 = 256 * ((v / 65536) / 256) + (v / 65536) mod 256) by (apply Z.div_mod; lia).
  rewrite Z.div_div in H2 by lia.
  change (65536 * 256) with 16777216 in H2.
  assert (H3 : 0 <= v / 16777216 < 256).
  { split; [apply Z.div_pos | apply Z.div_lt_upper_bound]; lia. }
  rewrite Z.mod_small by lia.
  lia.
Qed.

Lemma encode_u24be_range : forall v b,
  In b (encode_u24be v) -> 0 <= b <= 255.
Proof.
  intros v b Hin. unfold encode_u24be in Hin. simpl in Hin.
  destruct Hin as [<- | [<- | [<- | []]]];
  pose proof (Z.mod_pos_bound (v / 65536) 256 ltac:(lia));
  pose proof (Z.mod_pos_bound (v / 256) 256 ltac:(lia));
  pose proof (Z.mod_pos_bound v 256 ltac:(lia)); lia.
Qed.

Lemma encode_u32be_range : forall v b,
  In b (encode_u32be v) -> 0 <= b <= 255.
Proof.
  intros v b Hin. unfold encode_u32be in Hin. simpl in Hin.
  destruct Hin as [<- | [<- | [<- | [<- | []]]]];
  pose proof (Z.mod_pos_bound (v / 16777216) 256 ltac:(lia));
  pose proof (Z.mod_pos_bound (v / 65536) 256 ltac:(lia));
  pose proof (Z.mod_pos_bound (v / 256) 256 ltac:(lia));
  pose proof (Z.mod_pos_bound v 256 ltac:(lia)); lia.
Qed.

(* --- 5-byte LPM framing theorems --- *)

Theorem grpc_lpm_roundtrip : forall comp payload rest max_msg,
  (comp = 0 \/ comp = 1) ->
  Z.of_nat (length payload) <= max_msg <= 2 ^ 32 - 1 ->
  grpc_lpm_decode (grpc_lpm_encode comp payload ++ rest) max_msg =
  Some (comp, payload, (5 + length payload)%nat).
Proof.
  intros comp payload rest max_msg Hcomp [Hle Hmax].
  unfold grpc_lpm_encode, encode_u32be, grpc_lpm_decode.
  cbn [app].
  replace ((0 <=? comp) && (comp <=? 1)) with true.
  - rewrite decode_encode_u32be by lia.
    replace ((0 <? max_msg) && (max_msg <? Z.of_nat (length payload))) with false.
    + rewrite length_app.
      replace (Z.of_nat (length payload + length rest) <? Z.of_nat (length payload)) with false.
      * rewrite Nat2Z.id, firstn_app, Nat.sub_diag, firstn_O, app_nil_r, firstn_all.
        reflexivity.
      * symmetry. apply Z.ltb_ge. lia.
    + symmetry. apply andb_false_iff. right. apply Z.ltb_ge. lia.
  - symmetry. apply andb_true_intro. split; [apply Z.leb_le | apply Z.leb_le]; lia.
Qed.

Theorem grpc_lpm_rejects_bad_comp : forall comp rest max_msg,
  comp > 1 ->
  grpc_lpm_decode (comp :: rest) max_msg = None.
Proof.
  intros comp rest max_msg Hcomp.
  unfold grpc_lpm_decode.
  destruct rest as [|b0 [|b1 [|b2 [|b3 tl]]]]; try reflexivity.
  replace ((0 <=? comp) && (comp <=? 1)) with false.
  - reflexivity.
  - symmetry. apply andb_false_iff. right. apply Z.leb_gt. lia.
Qed.

(* --- HTTP/2 9-byte frame header theorem --- *)

Theorem grpc_h2_hdr_roundtrip : forall len ftype flags sid rest,
  0 <= len < 2 ^ 24 ->
  0 <= ftype < 256 ->
  0 <= flags < 256 ->
  0 <= sid < 2 ^ 31 ->
  grpc_h2_hdr_decode (grpc_h2_hdr_encode len ftype flags sid ++ rest) =
  Some (len, ftype, flags, sid) /\
  length (grpc_h2_hdr_encode len ftype flags sid) = 9%nat /\
  (forall b, In b (grpc_h2_hdr_encode len ftype flags sid) -> 0 <= b <= 255).
Proof.
  intros len ftype flags sid rest Hlen Htype Hflags Hsid.
  change (2 ^ 31) with 2147483648 in Hsid.
  unfold grpc_h2_hdr_encode.
  split; [| split].
  - unfold encode_u24be, encode_u32be, grpc_h2_hdr_decode.
    cbn [app].
    rewrite decode_encode_u24be by exact Hlen.
    rewrite (Z.mod_small ftype 256) by lia.
    rewrite (Z.mod_small flags 256) by lia.
    rewrite (Z.mod_small sid 2147483648) by lia.
    rewrite decode_encode_u32be by (change (2 ^ 32) with 4294967296; lia).
    rewrite (Z.mod_small sid 2147483648) by lia.
    reflexivity.
  - unfold encode_u24be, encode_u32be. reflexivity.
  - intros b Hin.
    apply in_app_or in Hin. destruct Hin as [H1 | H2].
    + exact (encode_u24be_range len b H1).
    + apply in_app_or in H2. destruct H2 as [H2 | H3].
      * simpl in H2. destruct H2 as [<- | [<- | []]];
        pose proof (Z.mod_pos_bound ftype 256 ltac:(lia));
        pose proof (Z.mod_pos_bound flags 256 ltac:(lia)); lia.
      * exact (encode_u32be_range (sid mod 2147483648) b H3).
Qed.

(* --- HTTP/2 flow-control window update theorem --- *)

Theorem grpc_h2_window_add_safe : forall win inc w',
  grpc_h2_window_add win inc = Some w' ->
  inc > 0 /\ w' <= 2 ^ 31 - 1 /\ w' = win + inc.
Proof.
  intros win inc w' H.
  unfold grpc_h2_window_add, grpc_h2_max_window in H.
  destruct (inc <=? 0) eqn:Hle; [discriminate |].
  destruct (2147483647 <? inc) eqn:Hhi; [discriminate |].
  destruct (2147483647 <? win + inc) eqn:Hov; [discriminate |].
  injection H as <-.
  apply Z.leb_gt in Hle.
  apply Z.ltb_ge in Hov.
  change (2 ^ 31 - 1) with 2147483647.
  lia.
Qed.

(* --- RFC 7541 HPACK integer roundtrip theorem --- *)

Lemma hpack_varint_roundtrip : forall fuel v rest acc shift consumed,
  0 <= v < 128 ^ Z.of_nat (S fuel) ->
  0 <= acc ->
  0 <= shift <= 63 ->
  acc + v * 2 ^ shift <= grpc_u64_max ->
  hpack_varint_dec_go (hpack_varint_enc_go fuel v ++ rest) acc shift consumed =
  Some (acc + v * 2 ^ shift, (consumed + length (hpack_varint_enc_go fuel v))%nat).
Proof.
  induction fuel as [|k IH]; intros v rest acc shift consumed Hv Hacc Hsh Hbound.
  - cbn [hpack_varint_enc_go app length hpack_varint_dec_go].
    change (128 ^ Z.of_nat 1) with 128 in Hv.
    rewrite (Z.mod_small v 128) by lia.
    rewrite (Z.mod_small v 128) by lia.
    assert (Hsh_ok : ((64 <=? shift) || ((shift =? 63) && (1 <? v))) = false).
    { destruct (Z.eqb_spec shift 63) as [-> | Hne].
      - change (64 <=? 63) with false. simpl.
        apply Z.ltb_ge.
        unfold grpc_u64_max in Hbound.
        change (2 ^ 63) with 9223372036854775808 in Hbound.
        lia.
      - replace (64 <=? shift) with false by (symmetry; apply Z.leb_gt; lia).
        reflexivity. }
    rewrite Hsh_ok.
    replace (grpc_u64_max - acc <? v * 2 ^ shift) with false by (symmetry; apply Z.ltb_ge; lia).
    replace (v <? 128) with true by (symmetry; apply Z.ltb_lt; lia).
    f_equal. f_equal. lia.
  - cbn [hpack_varint_enc_go].
    destruct (Z.ltb_spec v 128) as [Hlt | Hge].
    + cbn [app length hpack_varint_dec_go].
      rewrite Z.mod_small by lia.
      assert (Hsh_ok : ((64 <=? shift) || ((shift =? 63) && (1 <? v))) = false).
      { destruct (Z.eqb_spec shift 63) as [-> | Hne].
        - change (64 <=? 63) with false. simpl.
          apply Z.ltb_ge.
          unfold grpc_u64_max in Hbound.
          change (2 ^ 63) with 9223372036854775808 in Hbound.
          lia.
        - replace (64 <=? shift) with false by (symmetry; apply Z.leb_gt; lia).
          reflexivity. }
      rewrite Hsh_ok.
      replace (grpc_u64_max - acc <? v * 2 ^ shift) with false by (symmetry; apply Z.ltb_ge; lia).
      replace (v <? 128) with true by (symmetry; apply Z.ltb_lt; lia).
      f_equal. f_equal. lia.
    + cbn [app length hpack_varint_dec_go].
      assert (Hpow_pos : 0 < 2 ^ shift) by (apply Z.pow_pos_nonneg; lia).
      assert (Hsh_lt : shift <= 56).
      { destruct (Z_le_gt_dec shift 56) as [Hle | Hgt]; [exact Hle |].
        assert (H257 : 2 ^ 57 <= 2 ^ shift) by (apply Z.pow_le_mono_r; lia).
        change (2 ^ 57) with 144115188075855872 in H257.
        assert (Hbig : 128 * 2 ^ 57 <= v * 2 ^ shift).
        { transitivity (128 * 2 ^ shift); [nia | nia]. }
        change (128 * 144115188075855872) with 18446744073709551616 in Hbig.
        unfold grpc_u64_max in Hbound. lia. }
      pose proof (Z.mod_pos_bound v 128 ltac:(lia)) as Hmod.
      pose proof (Z.div_mod v 128 ltac:(lia)) as Hdm.
      assert (Hchunk : (128 + v mod 128) mod 128 = v mod 128).
      { replace (128 + v mod 128) with (v mod 128 + 1 * 128) by lia.
        rewrite Z.mod_add by lia. apply Z.mod_small; lia. }
      rewrite Hchunk.
      replace ((64 <=? shift) || ((shift =? 63) && (1 <? v mod 128))) with false.
      2:{ replace (64 <=? shift) with false by (symmetry; apply Z.leb_gt; lia).
          replace (shift =? 63) with false by (symmetry; apply Z.eqb_neq; lia).
          reflexivity. }
      assert (Hadd_le : v mod 128 * 2 ^ shift <= v * 2 ^ shift) by nia.
      replace (grpc_u64_max - acc <? v mod 128 * 2 ^ shift) with false by (symmetry; apply Z.ltb_ge; lia).
      replace (128 + v mod 128 <? 128) with false by (symmetry; apply Z.ltb_ge; lia).
      assert (Hpow_step : 2 ^ (shift + 7) = 128 * 2 ^ shift).
      { rewrite Z.pow_add_r by lia. change (2 ^ 7) with 128. lia. }
      assert (Hv' : 0 <= v / 128 < 128 ^ Z.of_nat (S k)).
      { rewrite Nat2Z.inj_succ, Z.pow_succ_r in Hv by lia.
        split; [apply Z.div_pos | apply Z.div_lt_upper_bound]; lia. }
      assert (Hacc' : 0 <= acc + v mod 128 * 2 ^ shift) by nia.
      assert (Heq_acc : acc + v mod 128 * 2 ^ shift + v / 128 * 2 ^ (shift + 7) = acc + v * 2 ^ shift).
      { rewrite Hpow_step. nia. }
      rewrite IH; try lia.
      rewrite Heq_acc. f_equal. f_equal. lia.
Qed.

Theorem grpc_hpack_int_roundtrip : forall prefix_bits val rest,
  1 <= prefix_bits <= 8 ->
  0 <= val < 2 ^ 32 ->
  grpc_hpack_int_decode (grpc_hpack_int_encode 0 prefix_bits val ++ rest) prefix_bits =
  Some (val, length (grpc_hpack_int_encode 0 prefix_bits val)).
Proof.
  intros prefix_bits val rest [Hp1 Hp8] [Hv0 Hvhi].
  unfold grpc_hpack_int_encode, grpc_hpack_int_decode.
  replace ((prefix_bits <? 1) || (8 <? prefix_bits)) with false.
  2:{ replace (prefix_bits <? 1) with false by (symmetry; apply Z.ltb_ge; lia).
      replace (8 <? prefix_bits) with false by (symmetry; apply Z.ltb_ge; lia).
      reflexivity. }
  assert (Hpow : 2 <= 2 ^ prefix_bits <= 256).
  { split.
    - change 2 with (2 ^ 1). apply Z.pow_le_mono_r; lia.
    - change 256 with (2 ^ 8). apply Z.pow_le_mono_r; lia. }
  change (0 mod 256) with 0.
  rewrite Z.div_0_l by lia.
  rewrite Z.mul_0_l, !Z.add_0_l.
  destruct (Z.ltb_spec val (2 ^ prefix_bits - 1)) as [Hlt | Hge].
  - cbn [app length].
    rewrite Z.mod_small by lia.
    rewrite (proj2 (Z.ltb_lt val (2 ^ prefix_bits - 1)) Hlt).
    reflexivity.
  - cbn [app length].
    rewrite Z.mod_small by lia.
    rewrite Z.ltb_irrefl.
    assert (Hv_range : 0 <= val - (2 ^ prefix_bits - 1) < 128 ^ Z.of_nat 11).
    { change (128 ^ Z.of_nat 11) with 151115727451828646838272.
      change (2 ^ 32) with 4294967296 in Hvhi. lia. }
    assert (Hbound : (2 ^ prefix_bits - 1) + (val - (2 ^ prefix_bits - 1)) * 2 ^ 0 <= grpc_u64_max).
    { change (2 ^ 0) with 1. unfold grpc_u64_max.
      change (2 ^ 32) with 4294967296 in Hvhi. lia. }
    rewrite (hpack_varint_roundtrip 10%nat (val - (2 ^ prefix_bits - 1)) rest (2 ^ prefix_bits - 1) 0 1%nat Hv_range ltac:(lia) ltac:(lia) Hbound).
    change (2 ^ 0) with 1.
    f_equal. f_equal; lia.
Qed.

(* --- grpc-timeout bounds theorem --- *)

Theorem grpc_timeout_encode_bounds : forall ms v u,
  0 <= ms ->
  grpc_timeout_encode_ms ms = (v, u) ->
  0 <= v <= 99999999 /\ (u = grpc_ch_m \/ u = grpc_ch_S \/ u = grpc_ch_M \/ u = grpc_ch_H).
Proof.
  intros ms v u Hms Heq.
  unfold grpc_timeout_encode_ms in Heq.
  destruct (Z.leb_spec ms 99999999) as [H1 | H1].
  - injection Heq as <- <-. split; [lia | left; reflexivity].
  - destruct (Z.leb_spec (ms / 1000) 99999999) as [H2 | H2].
    + injection Heq as <- <-.
      assert (0 <= ms / 1000) by (apply Z.div_pos; lia).
      split; [lia | right; left; reflexivity].
    + destruct (Z.leb_spec (ms / 60000) 99999999) as [H3 | H3].
      * injection Heq as <- <-.
        assert (0 <= ms / 60000) by (apply Z.div_pos; lia).
        split; [lia | right; right; left; reflexivity].
      * destruct (Z.ltb_spec 99999999 (ms / 3600000)) as [H4 | H4];
        injection Heq as <- <-.
        -- split; [lia | right; right; right; reflexivity].
        -- assert (0 <= ms / 3600000) by (apply Z.div_pos; lia).
           split; [lia | right; right; right; reflexivity].
Qed.
