(* Machine-checked proofs for OpenTelemetry W3C traceparent codec,
   TraceIdRatio deterministic sampler, and explicit histogram bucket search. *)
From Stdlib Require Import ZArith List Bool Arith Lia.
From FV Require Import OtelModel.
Import ListNotations.
Open Scope Z_scope.

(* --- Hex byte codec lemmas --- *)

Lemma otel_hex_nibble_roundtrip : forall n,
  0 <= n < 16 ->
  otel_parse_hex_nibble (otel_hex_nibble n) = Some n.
Proof.
  intros n Hn.
  unfold otel_hex_nibble, otel_parse_hex_nibble.
  destruct (Z.ltb_spec n 10) as [Hlt | Hge].
  - replace (48 <=? 48 + n) with true by (symmetry; apply Z.leb_le; lia).
    replace (48 + n <=? 57) with true by (symmetry; apply Z.leb_le; lia).
    cbn [andb]. f_equal. lia.
  - replace (48 <=? 87 + n) with true by (symmetry; apply Z.leb_le; lia).
    replace (87 + n <=? 57) with false by (symmetry; apply Z.leb_gt; lia).
    replace (97 <=? 87 + n) with true by (symmetry; apply Z.leb_le; lia).
    replace (87 + n <=? 102) with true by (symmetry; apply Z.leb_le; lia).
    cbn [andb]. f_equal. lia.
Qed.

Lemma otel_hex_byte_roundtrip : forall b,
  0 <= b <= 255 ->
  otel_parse_hex_byte (otel_hex_nibble ((b / 16) mod 16)) (otel_hex_nibble (b mod 16)) = Some b.
Proof.
  intros b Hb.
  unfold otel_parse_hex_byte.
  pose proof (Z.div_mod b 16 ltac:(lia)) as Hdm.
  pose proof (Z.mod_pos_bound b 16 ltac:(lia)) as Hmod.
  assert (Hdiv : 0 <= b / 16 < 16).
  { split; [apply Z.div_pos | apply Z.div_lt_upper_bound]; lia. }
  rewrite (Z.mod_small (b / 16) 16 Hdiv).
  rewrite otel_hex_nibble_roundtrip by lia.
  rewrite otel_hex_nibble_roundtrip by lia.
  f_equal. lia.
Qed.

Lemma otel_hex_bytes_length : forall bs,
  length (otel_hex_bytes bs) = (2 * length bs)%nat.
Proof.
  induction bs as [|b rest IH].
  - reflexivity.
  - cbn [otel_hex_bytes otel_hex_byte app length]. lia.
Qed.

Lemma otel_parse_hex_bytes_roundtrip : forall bs tail,
  (forall b, In b bs -> 0 <= b <= 255) ->
  otel_parse_hex_bytes (length bs) (otel_hex_bytes bs ++ tail) = Some bs.
Proof.
  induction bs as [|b rest IH]; intros tail Hbounds.
  - reflexivity.
  - cbn [length otel_hex_bytes otel_hex_byte app otel_parse_hex_bytes].
    rewrite otel_hex_byte_roundtrip by (apply Hbounds; left; reflexivity).
    rewrite IH by (intros x Hx; apply Hbounds; right; exact Hx).
    reflexivity.
Qed.

Lemma nth_error_app_exact : forall (A : Type) (l1 l2 : list A) (n : nat),
  length l1 = n ->
  nth_error (l1 ++ l2) n = nth_error l2 0.
Proof.
  intros A l1 l2 n Hlen.
  rewrite nth_error_app2 by lia.
  rewrite Hlen, Nat.sub_diag.
  reflexivity.
Qed.

Lemma skipn_app_exact : forall (A : Type) (l1 l2 : list A) (n : nat),
  length l1 = n ->
  skipn n (l1 ++ l2) = l2.
Proof.
  intros A l1 l2 n Hlen.
  subst n.
  rewrite skipn_app, Nat.sub_diag, skipn_all.
  reflexivity.
Qed.

(* --- W3C traceparent theorems --- *)

Theorem otel_traceparent_roundtrip : forall ver tid sid flags,
  0 <= ver <= 254 ->
  length tid = 16%nat ->
  (forall b, In b tid -> 0 <= b <= 255) ->
  otel_all_zero tid = false ->
  length sid = 8%nat ->
  (forall b, In b sid -> 0 <= b <= 255) ->
  otel_all_zero sid = false ->
  0 <= flags <= 255 ->
  length (otel_format_traceparent ver tid sid flags) = 55%nat /\
  otel_parse_traceparent (otel_format_traceparent ver tid sid flags) = Some (ver, tid, sid, flags).
Proof.
  intros ver tid sid flags Hver Htid_len Htid_b Htid_nz Hsid_len Hsid_b Hsid_nz Hflags.
  set (fmt := otel_format_traceparent ver tid sid flags).
  assert (Hlen_tid_hex : length (otel_hex_bytes tid) = 32%nat).
  { rewrite otel_hex_bytes_length, Htid_len. reflexivity. }
  assert (Hlen_sid_hex : length (otel_hex_bytes sid) = 16%nat).
  { rewrite otel_hex_bytes_length, Hsid_len. reflexivity. }
  assert (Hfmt_len : length fmt = 55%nat).
  { unfold fmt, otel_format_traceparent.
    repeat rewrite length_app.
    rewrite Hlen_tid_hex, Hlen_sid_hex.
    cbn [otel_hex_byte length]. lia. }
  split; [exact Hfmt_len |].
  unfold otel_parse_traceparent.
  rewrite Hfmt_len.
  change ((55 <? 55)%nat) with false.
  change (Nat.eqb 55 55) with true.
  assert (H0 : nth_error fmt 0 = Some (otel_hex_nibble ((ver / 16) mod 16))).
  { unfold fmt, otel_format_traceparent, otel_hex_byte. reflexivity. }
  assert (H1 : nth_error fmt 1 = Some (otel_hex_nibble (ver mod 16))).
  { unfold fmt, otel_format_traceparent, otel_hex_byte. reflexivity. }
  assert (H2 : nth_error fmt 2 = Some 45).
  { unfold fmt, otel_format_traceparent, otel_hex_byte. reflexivity. }
  assert (H35 : nth_error fmt 35 = Some 45).
  { unfold fmt, otel_format_traceparent.
    replace (otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++
             otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags)
      with ((otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid) ++
            ([45] ++ otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags))
      by (repeat rewrite <- app_assoc; reflexivity).
    rewrite (nth_error_app_exact _ _ _ 35%nat).
    - reflexivity.
    - repeat rewrite length_app. rewrite Hlen_tid_hex. cbn [otel_hex_byte length]. lia. }
  assert (H52 : nth_error fmt 52 = Some 45).
  { unfold fmt, otel_format_traceparent.
    replace (otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++
             otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags)
      with ((otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++ otel_hex_bytes sid) ++
            ([45] ++ otel_hex_byte flags))
      by (repeat rewrite <- app_assoc; reflexivity).
    rewrite (nth_error_app_exact _ _ _ 52%nat).
    - reflexivity.
    - repeat rewrite length_app. rewrite Hlen_tid_hex, Hlen_sid_hex. cbn [otel_hex_byte length]. lia. }
  assert (H53 : nth_error fmt 53 = Some (otel_hex_nibble ((flags / 16) mod 16))).
  { unfold fmt, otel_format_traceparent.
    replace (otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++
             otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags)
      with ((otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++ otel_hex_bytes sid ++ [45]) ++
            otel_hex_byte flags)
      by (repeat rewrite <- app_assoc; reflexivity).
    rewrite (nth_error_app_exact _ _ _ 53%nat).
    - reflexivity.
    - repeat rewrite length_app. rewrite Hlen_tid_hex, Hlen_sid_hex. cbn [otel_hex_byte length]. lia. }
  assert (H54 : nth_error fmt 54 = Some (otel_hex_nibble (flags mod 16))).
  { unfold fmt, otel_format_traceparent.
    replace (otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++
             otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags)
      with ((otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++ otel_hex_bytes sid ++ [45] ++
             [otel_hex_nibble ((flags / 16) mod 16)]) ++
            [otel_hex_nibble (flags mod 16)])
      by (unfold otel_hex_byte; repeat rewrite <- app_assoc; reflexivity).
    rewrite (nth_error_app_exact _ _ _ 54%nat).
    - reflexivity.
    - repeat rewrite length_app. rewrite Hlen_tid_hex, Hlen_sid_hex. cbn [otel_hex_byte length]. lia. }
  assert (Hskip3 : skipn 3 fmt = otel_hex_bytes tid ++ [45] ++ otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags).
  { unfold fmt, otel_format_traceparent, otel_hex_byte. reflexivity. }
  assert (Hskip36 : skipn 36 fmt = otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags).
  { unfold fmt, otel_format_traceparent.
    replace (otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++
             otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags)
      with ((otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45]) ++
            (otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags))
      by (repeat rewrite <- app_assoc; reflexivity).
    apply skipn_app_exact.
    repeat rewrite length_app. rewrite Hlen_tid_hex. cbn [otel_hex_byte length]. lia. }
  unfold otel_byte_at_is.
  rewrite H2, H35, H52, H0, H1.
  cbn [andb negb Z.eqb].
  rewrite otel_hex_byte_roundtrip by lia.
  replace (ver =? 255) with false by (symmetry; apply Z.eqb_neq; lia).
  rewrite andb_false_r.
  rewrite Hskip3, Hskip36, H53, H54.
  rewrite <- Htid_len at 1.
  rewrite otel_parse_hex_bytes_roundtrip by exact Htid_b.
  rewrite <- Hsid_len at 1.
  rewrite otel_parse_hex_bytes_roundtrip by exact Hsid_b.
  rewrite Htid_nz, Hsid_nz.
  cbn [orb].
  rewrite otel_hex_byte_roundtrip by lia.
  reflexivity.
Qed.

Theorem otel_traceparent_rejects_ff : forall rest,
  otel_parse_traceparent (102 :: 102 :: rest) = None.
Proof.
  intros rest.
  unfold otel_parse_traceparent.
  destruct (Nat.ltb (length (102 :: 102 :: rest)) 55); [reflexivity |].
  destruct (negb (otel_byte_at_is (102 :: 102 :: rest) 2 45 &&
                  otel_byte_at_is (102 :: 102 :: rest) 35 45 &&
                  otel_byte_at_is (102 :: 102 :: rest) 52 45)); [reflexivity |].
  reflexivity.
Qed.

(* --- TraceIdRatio sampler theorems --- *)

Theorem otel_sample_monotone : forall tid t1 t2,
  t1 <= t2 ->
  otel_sample_thresh tid t1 = true ->
  otel_sample_thresh tid t2 = true.
Proof.
  intros tid t1 t2 Hle H1.
  unfold otel_sample_thresh in *.
  destruct (Z.leb_spec t1 0) as [Ht1_le0 | Ht1_gt0].
  - discriminate H1.
  - replace (t2 <=? 0) with false by (symmetry; apply Z.leb_gt; lia).
    destruct (Z.leb_spec (2 ^ 56) t1) as [Ht1_hi | Ht1_lo].
    + replace (2 ^ 56 <=? t2) with true by (symmetry; apply Z.leb_le; lia).
      reflexivity.
    + destruct (Z.leb_spec (2 ^ 56) t2) as [Ht2_hi | Ht2_lo].
      * reflexivity.
      * apply Z.ltb_lt in H1.
        apply Z.ltb_lt. lia.
Qed.

Theorem otel_sample_extremes : forall tid,
  otel_sample_thresh tid 0 = false /\
  otel_sample_thresh tid (2 ^ 56) = true.
Proof.
  intros tid.
  unfold otel_sample_thresh.
  split; reflexivity.
Qed.

(* --- Explicit histogram bucket search theorem --- *)

Theorem otel_hist_bucket_spec : forall val bounds,
  let b := otel_hist_bucket val bounds in
  (b <= length bounds)%nat /\
  ((b < length bounds)%nat -> val <= nth b bounds 0) /\
  (forall j, (j < b)%nat -> nth j bounds 0 < val).
Proof.
  intros val bounds.
  induction bounds as [|x rest IH].
  - cbn. repeat split; intros; lia.
  - cbn [otel_hist_bucket length].
    destruct (Z.leb_spec val x) as [Hle | Hgt].
    + repeat split.
      * lia.
      * intros _. exact Hle.
      * intros j Hj. lia.
    + destruct IH as [IHlen [IHub IHlb]].
      repeat split.
      * lia.
      * intros Hlt. cbn [nth]. apply IHub. lia.
      * intros j Hj.
        destruct j as [|j'].
        -- cbn [nth]. lia.
        -- cbn [nth]. apply IHlb. lia.
Qed.
