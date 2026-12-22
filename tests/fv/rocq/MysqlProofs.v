(* Machine-checked proofs for MySQL wire codec, packet splitting, and NULL bitmap
   (src/core/mysqlk/mysqlk-wire.c). *)
From Stdlib Require Import ZArith List Bool Lia.
From FV Require Import MysqlModel.
Import ListNotations.
Open Scope Z_scope.

(* --- Little-endian encoding/decoding helpers --- *)

Lemma encode_le_length : forall n v,
  length (encode_le n v) = n.
Proof.
  induction n as [|k IH]; intro v; simpl; [reflexivity | f_equal; apply IH].
Qed.

Lemma encode_le_byte_range : forall n v b,
  In b (encode_le n v) -> 0 <= b <= 255.
Proof.
  induction n as [|k IH]; intros v b Hin; simpl in Hin.
  - contradiction.
  - destruct Hin as [<- | Hin].
    + pose proof (Z.mod_pos_bound v 256 ltac:(lia)). lia.
    + exact (IH (v / 256) b Hin).
Qed.

Lemma decode_le_encode_le : forall n v,
  0 <= v < 256 ^ Z.of_nat n ->
  decode_le (encode_le n v) = v.
Proof.
  induction n as [|k IH]; intros v [Hlo Hhi]; cbn [encode_le decode_le].
  - change (256 ^ 0) with 1 in Hhi. lia.
  - rewrite Nat2Z.inj_succ, Z.pow_succ_r in Hhi by lia.
    assert (Hdiv : 0 <= v / 256 < 256 ^ Z.of_nat k).
    { split.
      - apply Z.div_pos; lia.
      - apply Z.div_lt_upper_bound; lia. }
    rewrite (IH (v / 256) Hdiv).
    pose proof (Z.div_mod v 256 ltac:(lia)).
    lia.
Qed.

(* --- Length-encoded integer theorems --- *)

Theorem lenenc_roundtrip : forall v rest,
  0 <= v < 2 ^ 64 ->
  mysql_lenenc_decode (mysql_lenenc_encode v ++ rest) =
  Some (v, length (mysql_lenenc_encode v)).
Proof.
  intros v rest [Hlo Hhi].
  unfold mysql_lenenc_encode.
  destruct (Z.ltb_spec v 251) as [H1 | H1].
  - simpl.
    replace ((0 <=? v) && (v <? 251)) with true.
    + reflexivity.
    + symmetry. apply andb_true_intro. split; [apply Z.leb_le | apply Z.ltb_lt]; lia.
  - destruct (Z.ltb_spec v 65536) as [H2 | H2].
    + cbn [app encode_le length].
      unfold mysql_lenenc_decode.
      change ((0 <=? 252) && (252 <? 251)) with false.
      change (252 =? 252) with true.
      cbn iota. f_equal. f_equal.
      exact (decode_le_encode_le 2 v ltac:(change (256 ^ Z.of_nat 2) with 65536; lia)).
    + destruct (Z.ltb_spec v 16777216) as [H3 | H3].
      * cbn [app encode_le length].
        unfold mysql_lenenc_decode.
        change ((0 <=? 253) && (253 <? 251)) with false.
        change (253 =? 252) with false.
        change (253 =? 253) with true.
        cbn iota. f_equal. f_equal.
        exact (decode_le_encode_le 3 v ltac:(change (256 ^ Z.of_nat 3) with 16777216; lia)).
      * cbn [app encode_le length].
        unfold mysql_lenenc_decode.
        change ((0 <=? 254) && (254 <? 251)) with false.
        change (254 =? 252) with false.
        change (254 =? 253) with false.
        change (254 =? 254) with true.
        cbn iota. f_equal. f_equal.
        exact (decode_le_encode_le 8 v ltac:(change (256 ^ Z.of_nat 8) with (2 ^ 64); lia)).
Qed.

Theorem lenenc_canonical_len : forall v,
  0 <= v < 2 ^ 64 ->
  (v < 251 -> length (mysql_lenenc_encode v) = 1%nat) /\
  (251 <= v < 65536 -> length (mysql_lenenc_encode v) = 3%nat) /\
  (65536 <= v < 16777216 -> length (mysql_lenenc_encode v) = 4%nat) /\
  (16777216 <= v < 2 ^ 64 -> length (mysql_lenenc_encode v) = 9%nat) /\
  (forall b, In b (mysql_lenenc_encode v) -> 0 <= b <= 255).
Proof.
  intros v [Hlo Hhi].
  unfold mysql_lenenc_encode.
  split; [| split; [| split; [| split]]].
  - intro H. rewrite (proj2 (Z.ltb_lt v 251) H). reflexivity.
  - intros [H1 H2].
    rewrite (proj2 (Z.ltb_ge v 251) H1).
    rewrite (proj2 (Z.ltb_lt v 65536) H2).
    reflexivity.
  - intros [H1 H2].
    rewrite (proj2 (Z.ltb_ge v 251) ltac:(lia)).
    rewrite (proj2 (Z.ltb_ge v 65536) H1).
    rewrite (proj2 (Z.ltb_lt v 16777216) H2).
    reflexivity.
  - intros [H1 H2].
    rewrite (proj2 (Z.ltb_ge v 251) ltac:(lia)).
    rewrite (proj2 (Z.ltb_ge v 65536) ltac:(lia)).
    rewrite (proj2 (Z.ltb_ge v 16777216) H1).
    reflexivity.
  - intros byte Hin.
    destruct (Z.ltb_spec v 251) as [H1 | H1].
    + simpl in Hin. destruct Hin as [<- | []]. lia.
    + destruct (Z.ltb_spec v 65536) as [H2 | H2].
      * cbn [In] in Hin. destruct Hin as [<- | Hin]; [lia | eapply encode_le_byte_range; exact Hin].
      * destruct (Z.ltb_spec v 16777216) as [H3 | H3].
        -- cbn [In] in Hin. destruct Hin as [<- | Hin]; [lia | eapply encode_le_byte_range; exact Hin].
        -- cbn [In] in Hin. destruct Hin as [<- | Hin]; [lia | eapply encode_le_byte_range; exact Hin].
Qed.

Theorem lenenc_injective : forall v1 v2,
  0 <= v1 < 2 ^ 64 ->
  0 <= v2 < 2 ^ 64 ->
  mysql_lenenc_encode v1 = mysql_lenenc_encode v2 ->
  v1 = v2.
Proof.
  intros v1 v2 Hv1 Hv2 Heq.
  pose proof (lenenc_roundtrip v1 [] Hv1) as Hr1.
  pose proof (lenenc_roundtrip v2 [] Hv2) as Hr2.
  rewrite app_nil_r in Hr1, Hr2.
  rewrite Heq in Hr1.
  rewrite Hr1 in Hr2.
  congruence.
Qed.

(* --- Packet splitting and reassembly theorems --- *)

Lemma sum_Z_app : forall xs ys,
  sum_Z (xs ++ ys) = sum_Z xs + sum_Z ys.
Proof.
  induction xs as [|x xs IH]; intro ys; simpl; [lia | rewrite IH; lia].
Qed.

Lemma sum_Z_repeat : forall x k,
  sum_Z (repeat x k) = Z.of_nat k * x.
Proof.
  intros x k. induction k as [|k IH]; cbn [repeat sum_Z].
  - lia.
  - rewrite Nat2Z.inj_succ, IH. lia.
Qed.

Lemma last_app_singleton : forall (A : Type) (xs : list A) (x d : A),
  last (xs ++ [x]) d = x.
Proof.
  intros A xs x d. induction xs as [|a xs IH]; simpl.
  - reflexivity.
  - destruct xs as [|b xs'] eqn:Hxs; simpl; [reflexivity | exact IH].
Qed.

Lemma removelast_app_singleton : forall (A : Type) (xs : list A) (x : A),
  removelast (xs ++ [x]) = xs.
Proof.
  intros A xs x. induction xs as [|a xs IH]; simpl.
  - reflexivity.
  - destruct xs as [|b xs'] eqn:Hxs; simpl; [reflexivity | f_equal; exact IH].
Qed.

Theorem pkt_split_sum_and_term : forall n,
  0 <= n ->
  let chunks := mysql_pkt_split_sizes n in
  sum_Z chunks = n /\
  chunks <> [] /\
  (forall c, In c chunks -> 0 <= c <= mysql_max_pkt_payload) /\
  (forall c, In c (removelast chunks) -> c = mysql_max_pkt_payload) /\
  last chunks 0 < mysql_max_pkt_payload.
Proof.
  intros n Hn.
  unfold mysql_pkt_split_sizes.
  rewrite (proj2 (Z.ltb_ge n 0) Hn).
  set (M := mysql_max_pkt_payload).
  assert (HM : 0 < M) by (unfold M, mysql_max_pkt_payload; lia).
  pose proof (Z.div_mod n M ltac:(lia)) as Hdm.
  pose proof (Z.mod_pos_bound n M HM) as Hmod.
  assert (Hdiv : 0 <= n / M) by (apply Z.div_pos; lia).
  split; [| split; [| split; [| split]]].
  - rewrite sum_Z_app, sum_Z_repeat, Z2Nat.id by lia.
    cbn [sum_Z]. lia.
  - intro Hnil.
    apply app_eq_nil in Hnil. destruct Hnil as [_ Hnil]. discriminate.
  - intros c Hin.
    apply in_app_or in Hin. destruct Hin as [Hrep | Hlast].
    + apply repeat_spec in Hrep. subst c. lia.
    + simpl in Hlast. destruct Hlast as [<- | []]. lia.
  - intros c Hin.
    rewrite removelast_app_singleton in Hin.
    apply repeat_spec in Hin. exact Hin.
  - rewrite last_app_singleton. lia.
Qed.

Lemma pkt_reasm_repeat : forall k r,
  0 <= r < mysql_max_pkt_payload ->
  mysql_pkt_reasm_len (repeat mysql_max_pkt_payload k ++ [r]) =
  Some (Z.of_nat k * mysql_max_pkt_payload + r).
Proof.
  induction k as [|k IH]; intros r Hr; cbn [repeat app mysql_pkt_reasm_len].
  - replace ((0 <=? r) && (r <? mysql_max_pkt_payload)) with true.
    + f_equal.
    + symmetry. apply andb_true_intro. split; [apply Z.leb_le | apply Z.ltb_lt]; lia.
  - destruct (repeat mysql_max_pkt_payload k ++ [r]) as [|h t] eqn:Hcons.
    + apply app_eq_nil in Hcons. destruct Hcons as [_ Hnil]. discriminate.
    + change (mysql_max_pkt_payload =? mysql_max_pkt_payload) with true.
      rewrite <- Hcons.
      rewrite (IH r Hr).
      f_equal. rewrite Nat2Z.inj_succ. lia.
Qed.

Theorem pkt_split_reasm_roundtrip : forall n,
  0 <= n ->
  mysql_pkt_reasm_len (mysql_pkt_split_sizes n) = Some n.
Proof.
  intros n Hn.
  unfold mysql_pkt_split_sizes.
  rewrite (proj2 (Z.ltb_ge n 0) Hn).
  assert (HM : 0 < mysql_max_pkt_payload) by (unfold mysql_max_pkt_payload; lia).
  pose proof (Z.mod_pos_bound n mysql_max_pkt_payload HM) as Hmod.
  pose proof (Z.div_mod n mysql_max_pkt_payload ltac:(lia)) as Hdm.
  assert (Hdiv : 0 <= n / mysql_max_pkt_payload) by (apply Z.div_pos; lia).
  rewrite pkt_reasm_repeat by exact Hmod.
  rewrite Z2Nat.id by lia.
  f_equal. lia.
Qed.

(* --- Binary-row NULL bitmap theorems --- *)

Theorem null_bitmap_bounds : forall col ncols,
  0 <= col < ncols ->
  0 <= mysql_null_bit_byte col < mysql_null_bitmap_len ncols /\
  1 <= mysql_null_bit_mask col <= 128.
Proof.
  intros col ncols [Hlo Hhi].
  unfold mysql_null_bit_byte, mysql_null_bitmap_len, mysql_null_bit_mask.
  split.
  - split.
    + apply Z.div_pos; lia.
    + assert (H1 : col + 2 <= ncols + 1) by lia.
      assert (H2 : (col + 2) / 8 <= (ncols + 1) / 8) by (apply Z.div_le_mono; lia).
      assert (H3 : (ncols + 9) / 8 = (ncols + 1) / 8 + 1).
      { replace (ncols + 9) with ((ncols + 1) + 1 * 8) by lia.
        rewrite Z.div_add; lia. }
      lia.
  - pose proof (Z.mod_pos_bound (col + 2) 8 ltac:(lia)) as [Hm0 Hm8].
    set (m := (col + 2) mod 8) in *.
    assert (Hpow : 2 ^ 0 <= 2 ^ m <= 2 ^ 7).
    { split; apply Z.pow_le_mono_r; lia. }
    change (2 ^ 0) with 1 in Hpow.
    change (2 ^ 7) with 128 in Hpow.
    exact Hpow.
Qed.

Theorem null_bitmap_distinct : forall c1 c2 ncols,
  0 <= c1 < c2 ->
  c2 < ncols ->
  (mysql_null_bit_byte c1, mysql_null_bit_mask c1) <>
  (mysql_null_bit_byte c2, mysql_null_bit_mask c2).
Proof.
  intros c1 c2 ncols [Hc1 Hlt] _ Heq.
  injection Heq as Hbyte Hmask.
  unfold mysql_null_bit_byte in Hbyte.
  unfold mysql_null_bit_mask in Hmask.
  pose proof (Z.mod_pos_bound (c1 + 2) 8 ltac:(lia)) as Hm1.
  pose proof (Z.mod_pos_bound (c2 + 2) 8 ltac:(lia)) as Hm2.
  assert (Hmod : (c1 + 2) mod 8 = (c2 + 2) mod 8).
  { apply (Z.pow_inj_r 2 ((c1 + 2) mod 8) ((c2 + 2) mod 8)); lia. }
  pose proof (Z.div_mod (c1 + 2) 8 ltac:(lia)) as Hd1.
  pose proof (Z.div_mod (c2 + 2) 8 ltac:(lia)) as Hd2.
  lia.
Qed.
