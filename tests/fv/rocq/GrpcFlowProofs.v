(* Machine-checked proofs for Phase 4 gRPC transport invariants:
   - HTTP/2 connection and stream flow-control conservation & deadlock-freedom
   - CVE-2023-44487 Rapid Reset 10-bucket sliding window sum, non-underflow, and exact threshold *)
From Stdlib Require Import ZArith List Bool Arith Lia.
From FV Require Import GrpcFlowModel.
Import ListNotations.
Open Scope Z_scope.

(* --- Generic list helper lemmas --- *)

Lemma length_update_nth : forall (A : Type) (l : list A) (i : nat) (x : A),
  length (update_nth i x l) = length l.
Proof.
  induction l as [| h t IH]; intros [| i'] x; cbn; auto.
Qed.

Lemma nth_error_update_nth_eq : forall (A : Type) (l : list A) (i : nat) (x y : A),
  nth_error l i = Some y ->
  nth_error (update_nth i x l) i = Some x.
Proof.
  induction l as [| h t IH]; intros [| i'] x y H; cbn in *; try discriminate; auto.
  eapply IH; eauto.
Qed.

Lemma Forall_nth_error : forall (A : Type) (P : A -> Prop) (l : list A) (i : nat) (x : A),
  Forall P l ->
  nth_error l i = Some x ->
  P x.
Proof.
  intros A P l. induction l as [| h t IH]; intros [| i'] x HF H; cbn in *; try discriminate.
  - inversion HF; subst. inversion H; subst. exact H2.
  - inversion HF; subst. eapply IH; eauto.
Qed.

Lemma Forall_update_nth : forall (A : Type) (P : A -> Prop) (l : list A) (i : nat) (x : A),
  Forall P l ->
  P x ->
  Forall P (update_nth i x l).
Proof.
  intros A P l. induction l as [| h t IH]; intros [| i'] x HF Hx; cbn; auto.
  - inversion HF; subst. constructor; auto.
  - inversion HF; subst. constructor; auto.
Qed.

Lemma Forall_remove_nth : forall (A : Type) (P : A -> Prop) (l : list A) (i : nat),
  Forall P l ->
  Forall P (remove_nth i l).
Proof.
  intros A P l. induction l as [| h t IH]; intros [| i'] HF; cbn; auto.
  - inversion HF; subst; auto.
  - inversion HF; subst. constructor; auto.
Qed.

Lemma length_remove_nth : forall (A : Type) (l : list A) (i : nat) (x : A),
  nth_error l i = Some x ->
  length (remove_nth i l) = pred (length l).
Proof.
  induction l as [| h t IH]; intros [| i'] x H; cbn in *; try discriminate.
  - reflexivity.
  - destruct t as [| h' t']; cbn in *.
    + destruct i'; discriminate.
    + f_equal. eapply IH; eauto.
Qed.

Lemma sum_rx_held_app : forall l1 l2,
  sum_rx_held (l1 ++ l2) = sum_rx_held l1 + sum_rx_held l2.
Proof.
  induction l1 as [| h t IH]; intros l2; cbn; [lia | rewrite IH; lia].
Qed.

Lemma sum_rx_held_update : forall ss i st st',
  nth_error ss i = Some st ->
  sum_rx_held (update_nth i st' ss) = sum_rx_held ss - st_rx_held st + st_rx_held st'.
Proof.
  induction ss as [| h t IH]; intros [| i'] st st' H; cbn in *; try discriminate.
  - inversion H; subst. lia.
  - specialize (IH i' st st' H). lia.
Qed.

Lemma sum_rx_held_remove : forall ss i st,
  nth_error ss i = Some st ->
  sum_rx_held (remove_nth i ss) = sum_rx_held ss - st_rx_held st.
Proof.
  induction ss as [| h t IH]; intros [| i'] st H; cbn in *; try discriminate.
  - inversion H; subst. lia.
  - specialize (IH i' st H). lia.
Qed.

Lemma zlist_sum_repeat_zero : forall n,
  zlist_sum (repeat 0 n) = 0.
Proof.
  induction n as [| n' IH]; cbn; lia.
Qed.

Lemma Forall_repeat_zero : forall n,
  Forall (fun x => 0 <= x) (repeat 0 n).
Proof.
  induction n as [| n' IH]; cbn; constructor; lia || auto.
Qed.

Lemma zlist_sum_update_nth : forall l i v,
  (i < length l)%nat ->
  zlist_sum (update_nth i v l) = zlist_sum l - nth i l 0 + v.
Proof.
  induction l as [| h t IH]; intros [| i'] v Hlt; cbn in *; try lia.
  specialize (IH i' v ltac:(lia)). lia.
Qed.

Lemma nth_nonneg_le_zlist_sum : forall l i,
  Forall (fun x => 0 <= x) l ->
  0 <= nth i l 0 /\ nth i l 0 <= zlist_sum l.
Proof.
  induction l as [| h t IH]; intros [| i'] HF; cbn in *.
  - lia.
  - lia.
  - inversion HF; subst.
    assert (Htsum : 0 <= zlist_sum t).
    { clear IH HF H1. induction t as [| a b IHb]; cbn; [lia | inversion H2 as [| ? ? Ha Hb]; subst; specialize (IHb Hb); lia]. }
    lia.
  - inversion HF; subst.
    specialize (IH i' H2). lia.
Qed.

(* --- Part 1: HTTP/2 Flow-Control Invariants & Theorems --- *)

Definition StreamInv (st : StreamState) : Prop :=
  0 <= st_recv_win st /\
  0 <= st_recv_unacked st /\
  0 <= st_lpm_unreleased st /\
  0 <= st_msgs_bytes st /\
  st_rx_held st = st_lpm_unreleased st + st_msgs_bytes st /\
  st_recv_win st + st_recv_unacked st + st_rx_held st = GRPC_STREAM_RECV_WINDOW /\
  (st_msgs_nonempty st = false -> st_msgs_bytes st = 0).

Definition ConnInv (c : ConnState) : Prop :=
  0 <= c_recv_win c /\
  0 <= c_recv_unacked c /\
  Forall StreamInv (c_streams c) /\
  c_recv_win c + c_recv_unacked c + sum_rx_held (c_streams c) = GRPC_CONN_RECV_WINDOW.

Lemma conn_credit_rx_spec : forall win unacked bytes win' unacked' wu,
  0 <= win ->
  0 <= unacked ->
  0 <= bytes ->
  conn_credit_rx win unacked bytes = (win', unacked', wu) ->
  0 <= win' /\ 0 <= unacked' /\ 0 <= wu /\
  win' + unacked' = win + unacked + bytes /\
  (bytes > 0 /\ unacked + bytes >= GRPC_CONN_HALF -> wu = unacked + bytes /\ unacked' = 0 /\ win' = win + unacked + bytes).
Proof.
  intros win unacked bytes win' unacked' wu Hw Hu Hb Heq.
  unfold conn_credit_rx in Heq.
  destruct (Z.leb_spec bytes 0) as [Hb0 | Hbpos].
  - inversion Heq; subst. repeat split; try lia.
  - destruct (Z.leb_spec GRPC_CONN_HALF (unacked + bytes)) as [Hge | Hlt];
      inversion Heq; subst; repeat split; try lia.
Qed.

Lemma stream_release_rx_raw_spec : forall cwin cunacked st bytes cwin' cunacked' st' wu,
  0 <= cwin ->
  0 <= cunacked ->
  0 <= st_recv_win st ->
  0 <= st_recv_unacked st ->
  0 <= st_rx_held st ->
  0 <= bytes ->
  stream_release_rx_raw cwin cunacked st bytes = (cwin', cunacked', st', wu) ->
  let rel := Z.min bytes (st_rx_held st) in
  0 <= cwin' /\ 0 <= cunacked' /\
  0 <= st_recv_win st' /\ 0 <= st_recv_unacked st' /\ 0 <= st_rx_held st' /\
  0 <= wu /\
  st_rx_held st' = st_rx_held st - rel /\
  st_lpm_unreleased st' = st_lpm_unreleased st /\
  st_msgs_bytes st' = st_msgs_bytes st /\
  st_msgs_nonempty st' = st_msgs_nonempty st /\
  cwin' + cunacked' = cwin + cunacked + rel /\
  st_recv_win st' + st_recv_unacked st' + st_rx_held st' =
    st_recv_win st + st_recv_unacked st + st_rx_held st /\
  (rel > 0 /\ st_recv_unacked st + rel >= GRPC_STREAM_HALF ->
     wu = st_recv_unacked st + rel /\ st_recv_unacked st' = 0 /\
     st_recv_win st' = st_recv_win st + st_recv_unacked st + rel) /\
  (rel > 0 /\ st_recv_unacked st + rel < GRPC_STREAM_HALF ->
     wu = 0 /\ st_recv_unacked st' = st_recv_unacked st + rel /\
     st_recv_win st' = st_recv_win st).
Proof.
  intros cwin cunacked st bytes cwin' cunacked' st' wu Hcw Hcu Hsw Hsu Hsh Hb Heq.
  unfold stream_release_rx_raw in Heq.
  destruct (Z.leb_spec bytes 0) as [Hb0 | Hbpos];
  destruct (Z.leb_spec (st_rx_held st) 0) as [Hsh0 | Hshpos];
    cbn [orb] in Heq.
  - inversion Heq; subst. repeat split; try lia.
  - inversion Heq; subst. repeat split; try lia.
  - inversion Heq; subst. repeat split; try lia.
  - destruct (conn_credit_rx cwin cunacked (Z.min bytes (st_rx_held st)))
      as [[cwin1 cun1] cwu1] eqn:Hcc.
    pose proof (conn_credit_rx_spec cwin cunacked (Z.min bytes (st_rx_held st))
      cwin1 cun1 cwu1 Hcw Hcu ltac:(lia) Hcc) as [Hcw1 [Hcu1 [_ [Hcsum _]]]].
    destruct (Z.leb_spec GRPC_STREAM_HALF (st_recv_unacked st + Z.min bytes (st_rx_held st)))
      as [Hge | Hlt];
      inversion Heq; subst; cbn; repeat split; try lia.
Qed.

Theorem init_conn_inv : ConnInv init_conn.
Proof.
  unfold ConnInv, init_conn, GRPC_CONN_RECV_WINDOW.
  cbn. repeat split; try lia. constructor.
Qed.

Theorem add_stream_preserves_inv : forall c,
  ConnInv c ->
  ConnInv (add_stream c).
Proof.
  intros c [Hcw [Hcu [Hfs Hsum]]].
  unfold ConnInv, add_stream. cbn.
  repeat split; try lia.
  - apply Forall_app. split; [exact Hfs |].
    constructor; [| constructor].
    unfold StreamInv, init_stream, GRPC_STREAM_RECV_WINDOW.
    cbn. repeat split; try lia.
  - rewrite sum_rx_held_app. cbn. lia.
Qed.

Theorem on_data_preserves_inv : forall c idx flen dlen,
  ConnInv c ->
  ConnInv (on_data c idx flen dlen).
Proof.
  intros c idx flen dlen Hinv.
  pose proof Hinv as [Hcw [Hcu [Hfs Hsum]]].
  unfold on_data.
  destruct (nth_error (c_streams c) idx) as [st |] eqn:Hnth; [| exact Hinv].
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as Hst.
  destruct Hst as [Hsw [Hsu [Hlpm [Hmb [Hheld [Hswin Hempty]]]]]].
  destruct (Z.leb_spec 0 dlen) as [Hd0 | Hdneg];
  destruct (Z.leb_spec dlen flen) as [Hdf | Hdfgt];
  destruct (Z.leb_spec flen (c_recv_win c)) as [Hfcw | Hfcwgt];
  destruct (Z.leb_spec flen (st_recv_win st)) as [Hfsw | Hfswgt];
    cbn [andb]; try exact Hinv.
  destruct (Z.ltb_spec dlen flen) as [Hpad | Hnopad].
  - set (st1 := mkStream (st_recv_win st - flen) (st_recv_unacked st) (st_rx_held st + flen)
                         (st_lpm_unreleased st) (st_msgs_bytes st) (st_msgs_nonempty st)).
    destruct (stream_release_rx_raw (c_recv_win c - flen) (c_recv_unacked c) st1 (flen - dlen))
      as [[[cwin2 cun2] st2] wu2] eqn:Hrel.
    pose proof (stream_release_rx_raw_spec (c_recv_win c - flen) (c_recv_unacked c) st1 (flen - dlen)
      cwin2 cun2 st2 wu2 ltac:(lia) Hcu ltac:(cbn; lia) ltac:(cbn; lia) ltac:(cbn; lia) ltac:(lia) Hrel)
      as Hspec.
    cbn in Hspec.
    destruct Hspec as [Hcw2 [Hcu2 [Hsw2 [Hsu2 [Hsh2 [_ [Hsh2eq [Hlpm2 [Hmb2 [Hne2 [Hcsum2 [Hssum2 _]]]]]]]]]]]].
    assert (Hmin : Z.min (flen - dlen) (st_rx_held st + flen) = flen - dlen) by lia.
    rewrite Hmin in Hsh2eq, Hcsum2.
    set (st3 := mkStream (st_recv_win st2) (st_recv_unacked st2) (st_rx_held st2)
                         (st_lpm_unreleased st2 + dlen) (st_msgs_bytes st2) (st_msgs_nonempty st2)).
    unfold ConnInv. cbn. repeat split; try lia.
    + apply Forall_update_nth; [exact Hfs |].
      unfold StreamInv, st3. cbn. repeat split; try lia.
      intros Hne. rewrite Hne2 in Hne. rewrite Hmb2. auto.
    + rewrite (sum_rx_held_update _ _ _ _ Hnth). cbn. lia.
  - set (st3 := mkStream (st_recv_win st - flen) (st_recv_unacked st) (st_rx_held st + flen)
                         (st_lpm_unreleased st + dlen) (st_msgs_bytes st) (st_msgs_nonempty st)).
    unfold ConnInv. cbn. repeat split; try lia.
    + apply Forall_update_nth; [exact Hfs |].
      unfold StreamInv, st3. cbn. repeat split; try lia; exact Hempty.
    + rewrite (sum_rx_held_update _ _ _ _ Hnth). cbn. lia.
Qed.

Theorem on_padding_or_closed_data_preserves_inv : forall c flen,
  ConnInv c ->
  ConnInv (on_padding_or_closed_data c flen).
Proof.
  intros c flen Hinv.
  pose proof Hinv as [Hcw [Hcu [Hfs Hsum]]].
  unfold on_padding_or_closed_data.
  destruct (Z.leb_spec 0 flen) as [Hf0 | Hfneg];
  destruct (Z.leb_spec flen (c_recv_win c)) as [Hfcw | Hfcwgt];
    cbn [andb]; try exact Hinv.
  destruct (conn_credit_rx (c_recv_win c - flen) (c_recv_unacked c) flen)
    as [[cwin' cun'] wu'] eqn:Hcc.
  pose proof (conn_credit_rx_spec (c_recv_win c - flen) (c_recv_unacked c) flen
    cwin' cun' wu' ltac:(lia) Hcu Hf0 Hcc) as [Hcw' [Hcu' [_ [Hcsum _]]]].
  unfold ConnInv. cbn. repeat split; try lia; exact Hfs.
Qed.

Theorem complete_msg_preserves_inv : forall c idx wire_len,
  ConnInv c ->
  ConnInv (complete_msg c idx wire_len).
Proof.
  intros c idx wire_len Hinv.
  pose proof Hinv as [Hcw [Hcu [Hfs Hsum]]].
  unfold complete_msg.
  destruct (nth_error (c_streams c) idx) as [st |] eqn:Hnth; [| exact Hinv].
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as Hst.
  destruct Hst as [Hsw [Hsu [Hlpm [Hmb [Hheld [Hswin Hempty]]]]]].
  destruct (Z.leb_spec 0 wire_len) as [Hw0 | Hwneg]; [| exact Hinv].
  unfold ConnInv. cbn. repeat split; try lia.
  - apply Forall_update_nth; [exact Hfs |].
    unfold StreamInv. cbn. repeat split; try lia.
  - rewrite (sum_rx_held_update _ _ _ _ Hnth). cbn. lia.
Qed.

Theorem deliver_waiter_preserves_inv : forall c idx wire_len,
  ConnInv c ->
  ConnInv (deliver_waiter c idx wire_len).
Proof.
  intros c idx wire_len Hinv.
  pose proof Hinv as [Hcw [Hcu [Hfs Hsum]]].
  unfold deliver_waiter.
  destruct (nth_error (c_streams c) idx) as [st |] eqn:Hnth; [| exact Hinv].
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as Hst.
  destruct Hst as [Hsw [Hsu [Hlpm [Hmb [Hheld [Hswin Hempty]]]]]].
  destruct (Z.leb_spec 0 wire_len) as [Hw0 | Hwneg]; [| exact Hinv].
  set (take := Z.min wire_len (st_lpm_unreleased st)).
  set (st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                       (st_lpm_unreleased st - take) (st_msgs_bytes st) (st_msgs_nonempty st)).
  destruct (stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 take)
    as [[[cwin' cun'] st2] wu'] eqn:Hrel.
  pose proof (stream_release_rx_raw_spec (c_recv_win c) (c_recv_unacked c) st1 take
    cwin' cun' st2 wu' Hcw Hcu Hsw Hsu ltac:(cbn; lia) ltac:(unfold take; lia) Hrel) as Hspec.
  cbn in Hspec.
  destruct Hspec as [Hcw' [Hcu' [Hsw' [Hsu' [Hsh' [_ [Hsh'eq [Hlpm' [Hmb' [Hne' [Hcsum' [Hssum' _]]]]]]]]]]]].
  assert (Hmin : Z.min take (st_rx_held st) = take) by (unfold take; lia).
  rewrite Hmin in Hsh'eq, Hcsum'.
  unfold ConnInv. cbn. repeat split; try lia.
  - apply Forall_update_nth; [exact Hfs |].
    unfold StreamInv. repeat split; try lia.
    intros Hne. rewrite Hne' in Hne. rewrite Hmb'. auto.
  - rewrite (sum_rx_held_update _ _ _ _ Hnth). lia.
Qed.

Theorem drain_next_preserves_inv : forall c idx item_wire_len next_nonempty,
  ConnInv c ->
  ConnInv (drain_next c idx item_wire_len next_nonempty).
Proof.
  intros c idx item_wire_len next_nonempty Hinv.
  pose proof Hinv as [Hcw [Hcu [Hfs Hsum]]].
  unfold drain_next, drain_next_with_wu.
  destruct (nth_error (c_streams c) idx) as [st |] eqn:Hnth; [| cbn; exact Hinv].
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as Hst.
  destruct Hst as [Hsw [Hsu [Hlpm [Hmb [Hheld [Hswin Hempty]]]]]].
  destruct (st_msgs_nonempty st) eqn:Hne0;
  destruct (Z.leb_spec 0 item_wire_len) as [Hi0 | Hineg];
  destruct (Z.leb_spec item_wire_len (st_msgs_bytes st)) as [Himb | Himbg];
  destruct next_nonempty eqn:Hnext;
    cbn [andb orb fst]; try exact Hinv.
  - (* next_nonempty = true: step 2 does not trigger *)
    set (st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                         (st_lpm_unreleased st) (st_msgs_bytes st - item_wire_len) true).
    destruct (stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 item_wire_len)
      as [[[cwin1 cun1] st2] wu1] eqn:Hrel1.
    pose proof (stream_release_rx_raw_spec (c_recv_win c) (c_recv_unacked c) st1 item_wire_len
      cwin1 cun1 st2 wu1 Hcw Hcu Hsw Hsu ltac:(cbn; lia) Hi0 Hrel1) as Hspec1.
    cbn in Hspec1.
    destruct Hspec1 as [Hcw1 [Hcu1 [Hsw1 [Hsu1 [Hsh1 [_ [Hsh1eq [Hlpm1 [Hmb1 [Hne1 [Hcsum1 [Hssum1 _]]]]]]]]]]]].
    rewrite Hne1. cbn [negb andb fst].
    assert (Hmin1 : Z.min item_wire_len (st_rx_held st) = item_wire_len) by lia.
    rewrite Hmin1 in Hsh1eq, Hcsum1.
    unfold ConnInv. cbn. repeat split; try lia.
    + apply Forall_update_nth; [exact Hfs |].
      unfold StreamInv. repeat split; try lia.
      intros Hx; rewrite Hne1 in Hx; discriminate.
    + rewrite (sum_rx_held_update _ _ _ _ Hnth). lia.
  - (* next_nonempty = false: requires item_wire_len = st_msgs_bytes st *)
    destruct (Z.eqb_spec item_wire_len (st_msgs_bytes st)) as [Hieq | Hineq];
      cbn [andb fst]; [| exact Hinv].
    set (st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                         (st_lpm_unreleased st) (st_msgs_bytes st - item_wire_len) false).
    destruct (stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 item_wire_len)
      as [[[cwin1 cun1] st2] wu1] eqn:Hrel1.
    pose proof (stream_release_rx_raw_spec (c_recv_win c) (c_recv_unacked c) st1 item_wire_len
      cwin1 cun1 st2 wu1 Hcw Hcu Hsw Hsu ltac:(cbn; lia) Hi0 Hrel1) as Hspec1.
    cbn in Hspec1.
    destruct Hspec1 as [Hcw1 [Hcu1 [Hsw1 [Hsu1 [Hsh1 [_ [Hsh1eq [Hlpm1 [Hmb1 [Hne1 [Hcsum1 [Hssum1 _]]]]]]]]]]]].
    rewrite Hne1. cbn [negb andb].
    assert (Hmin1 : Z.min item_wire_len (st_rx_held st) = item_wire_len) by lia.
    rewrite Hmin1 in Hsh1eq, Hcsum1.
    destruct (Z.ltb_spec 0 (st_lpm_unreleased st2)) as [Hlpmpos | Hlpm0];
    destruct (Z.leb_spec GRPC_STREAM_HALF (st_recv_unacked st2 + st_lpm_unreleased st2)) as [Hge | Hlt];
      cbn [andb fst].
    + (* Step 2 triggers: release st_lpm_unreleased st2 *)
      set (st3 := mkStream (st_recv_win st2) (st_recv_unacked st2) (st_rx_held st2)
                           0 (st_msgs_bytes st2) false).
      destruct (stream_release_rx_raw cwin1 cun1 st3 (st_lpm_unreleased st2))
        as [[[cwin2 cun2] st4] wu2] eqn:Hrel2.
      pose proof (stream_release_rx_raw_spec cwin1 cun1 st3 (st_lpm_unreleased st2)
        cwin2 cun2 st4 wu2 Hcw1 Hcu1 Hsw1 Hsu1 ltac:(cbn; lia) ltac:(lia) Hrel2) as Hspec2.
      cbn in Hspec2.
      destruct Hspec2 as [Hcw2 [Hcu2 [Hsw2 [Hsu2 [Hsh2 [_ [Hsh2eq [Hlpm2 [Hmb2 [Hne2 [Hcsum2 [Hssum2 _]]]]]]]]]]]].
      assert (Hmin2 : Z.min (st_lpm_unreleased st2) (st_rx_held st2) = st_lpm_unreleased st2) by lia.
      rewrite Hmin2 in Hsh2eq, Hcsum2.
      unfold ConnInv. cbn. repeat split; try lia.
      * apply Forall_update_nth; [exact Hfs |].
        unfold StreamInv. repeat split; try lia.
      * rewrite (sum_rx_held_update _ _ _ _ Hnth). lia.
    + unfold ConnInv. cbn. repeat split; try lia.
      * apply Forall_update_nth; [exact Hfs |].
        unfold StreamInv. repeat split; try lia.
      * rewrite (sum_rx_held_update _ _ _ _ Hnth). lia.
    + unfold ConnInv. cbn. repeat split; try lia.
      * apply Forall_update_nth; [exact Hfs |].
        unfold StreamInv. repeat split; try lia.
      * rewrite (sum_rx_held_update _ _ _ _ Hnth). lia.
    + unfold ConnInv. cbn. repeat split; try lia.
      * apply Forall_update_nth; [exact Hfs |].
        unfold StreamInv. repeat split; try lia.
      * rewrite (sum_rx_held_update _ _ _ _ Hnth). lia.
Qed.

Theorem lpm_large_release_preserves_inv : forall c idx,
  ConnInv c ->
  ConnInv (lpm_large_release c idx).
Proof.
  intros c idx Hinv.
  pose proof Hinv as [Hcw [Hcu [Hfs Hsum]]].
  unfold lpm_large_release, lpm_large_release_with_wu.
  destruct (nth_error (c_streams c) idx) as [st |] eqn:Hnth; [| cbn; exact Hinv].
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as Hst.
  destruct Hst as [Hsw [Hsu [Hlpm [Hmb [Hheld [Hswin Hempty]]]]]].
  destruct (st_msgs_nonempty st) eqn:Hne;
  destruct (Z.ltb_spec 0 (st_lpm_unreleased st)) as [Hlpmpos | Hlpm0];
  destruct (Z.leb_spec GRPC_STREAM_HALF (st_recv_unacked st + st_lpm_unreleased st)) as [Hge | Hlt];
    cbn [negb andb fst]; try exact Hinv.
  set (st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                       0 (st_msgs_bytes st) false).
  destruct (stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 (st_lpm_unreleased st))
    as [[[cwin1 cun1] st2] wu1] eqn:Hrel.
  pose proof (stream_release_rx_raw_spec (c_recv_win c) (c_recv_unacked c) st1 (st_lpm_unreleased st)
    cwin1 cun1 st2 wu1 Hcw Hcu Hsw Hsu ltac:(cbn; lia) ltac:(lia) Hrel) as Hspec.
  cbn in Hspec.
  destruct Hspec as [Hcw1 [Hcu1 [Hsw1 [Hsu1 [Hsh1 [_ [Hsh1eq [Hlpm1 [Hmb1 [Hne1 [Hcsum1 [Hssum1 _]]]]]]]]]]]].
  assert (Hmin : Z.min (st_lpm_unreleased st) (st_rx_held st) = st_lpm_unreleased st) by lia.
  rewrite Hmin in Hsh1eq, Hcsum1.
  unfold ConnInv. cbn. repeat split; try lia.
  - apply Forall_update_nth; [exact Hfs |].
    unfold StreamInv. repeat split; try lia.
  - rewrite (sum_rx_held_update _ _ _ _ Hnth). lia.
Qed.

Theorem detach_stream_preserves_inv : forall c idx,
  ConnInv c ->
  ConnInv (detach_stream c idx).
Proof.
  intros c idx Hinv.
  pose proof Hinv as [Hcw [Hcu [Hfs Hsum]]].
  unfold detach_stream.
  destruct (nth_error (c_streams c) idx) as [st |] eqn:Hnth; [| exact Hinv].
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as Hst.
  destruct Hst as [Hsw [Hsu [Hlpm [Hmb [Hheld [Hswin Hempty]]]]]].
  destruct (conn_credit_rx (c_recv_win c) (c_recv_unacked c) (st_rx_held st))
    as [[cwin' cun'] wu'] eqn:Hcc.
  pose proof (conn_credit_rx_spec (c_recv_win c) (c_recv_unacked c) (st_rx_held st)
    cwin' cun' wu' Hcw Hcu ltac:(lia) Hcc) as [Hcw' [Hcu' [_ [Hcsum _]]]].
  unfold ConnInv. cbn. repeat split; try lia.
  - apply Forall_remove_nth; exact Hfs.
  - rewrite (sum_rx_held_remove _ _ _ Hnth). lia.
Qed.

Theorem flow_step_preserves_inv : forall c a,
  ConnInv c ->
  ConnInv (flow_step c a).
Proof.
  intros c a Hinv.
  destruct a.
  - apply add_stream_preserves_inv; exact Hinv.
  - apply on_data_preserves_inv; exact Hinv.
  - apply on_padding_or_closed_data_preserves_inv; exact Hinv.
  - apply complete_msg_preserves_inv; exact Hinv.
  - apply deliver_waiter_preserves_inv; exact Hinv.
  - apply drain_next_preserves_inv; exact Hinv.
  - apply lpm_large_release_preserves_inv; exact Hinv.
  - apply detach_stream_preserves_inv; exact Hinv.
Qed.

(* Global inductive invariant across arbitrary sequences of transitions from init_conn:
   - Connection window conservation: c_recv_win + c_recv_unacked + sum_rx_held == GRPC_CONN_RECV_WINDOW
   - Stream byte accounting: st_rx_held == st_lpm_unreleased + st_msgs_bytes
   - Stream window conservation: st_recv_win + st_recv_unacked + st_rx_held == GRPC_STREAM_RECV_WINDOW *)
Theorem flow_trace_preserves_inv : forall trace c,
  ConnInv c ->
  ConnInv (flow_trace c trace).
Proof.
  induction trace as [| a rest IH]; intros c Hinv; cbn.
  - exact Hinv.
  - apply IH. apply flow_step_preserves_inv. exact Hinv.
Qed.

Corollary flow_trace_global_conservation : forall trace,
  let c := flow_trace init_conn trace in
  c_recv_win c + c_recv_unacked c + sum_rx_held (c_streams c) = GRPC_CONN_RECV_WINDOW /\
  Forall (fun st =>
    st_rx_held st = st_lpm_unreleased st + st_msgs_bytes st /\
    st_recv_win st + st_recv_unacked st + st_rx_held st = GRPC_STREAM_RECV_WINDOW) (c_streams c).
Proof.
  intros trace.
  pose proof (flow_trace_preserves_inv trace init_conn init_conn_inv) as [_ [_ [Hfs Hsum]]].
  split; [exact Hsum |].
  eapply Forall_impl; [| exact Hfs].
  intros st [_ [_ [_ [_ [Hheld [Hswin _]]]]]]. split; assumption.
Qed.

(* Partial-message deadlock freedom:
   Whenever msgs becomes empty (next_nonempty = false, item_wire_len = st_msgs_bytes st)
   and lpm_unreleased > 0 with recv_unacked + item_wire_len + lpm_unreleased >= GRPC_STREAM_RECV_WINDOW / 2,
   drain_next emits a stream WINDOW_UPDATE (>= GRPC_STREAM_RECV_WINDOW / 2)
   restoring st_recv_win >= GRPC_STREAM_RECV_WINDOW / 2. *)
Theorem drain_next_deadlock_freedom : forall c idx st c' wu,
  ConnInv c ->
  nth_error (c_streams c) idx = Some st ->
  st_msgs_nonempty st = true ->
  st_lpm_unreleased st > 0 ->
  st_recv_unacked st + st_msgs_bytes st + st_lpm_unreleased st >= GRPC_STREAM_RECV_WINDOW / 2 ->
  drain_next_with_wu c idx (st_msgs_bytes st) false = (c', wu) ->
  wu >= GRPC_STREAM_RECV_WINDOW / 2 /\
  exists st', nth_error (c_streams c') idx = Some st' /\
              st_recv_win st' >= GRPC_STREAM_RECV_WINDOW / 2.
Proof.
  intros c idx st c' wu [Hcw [Hcu [Hfs Hsum]]] Hnth Hne Hlpmpos Hthresh Heq.
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as Hst.
  destruct Hst as [Hsw [Hsu [Hlpm [Hmb [Hheld [Hswin Hempty]]]]]].
  assert (Hhalf : GRPC_STREAM_RECV_WINDOW / 2 = GRPC_STREAM_HALF) by reflexivity.
  rewrite Hhalf in Hthresh |- *.
  unfold drain_next_with_wu in Heq.
  rewrite Hnth, Hne in Heq.
  replace (0 <=? st_msgs_bytes st) with true in Heq by (symmetry; apply Z.leb_le; lia).
  replace (st_msgs_bytes st <=? st_msgs_bytes st) with true in Heq by (symmetry; apply Z.leb_le; lia).
  replace (st_msgs_bytes st =? st_msgs_bytes st) with true in Heq by (symmetry; apply Z.eqb_refl).
  cbn [andb orb] in Heq.
  set (st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                       (st_lpm_unreleased st) (st_msgs_bytes st - st_msgs_bytes st) false).
  destruct (stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 (st_msgs_bytes st))
    as [[[cwin1 cun1] st2] wu1] eqn:Hrel1.
  change (mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                   (st_lpm_unreleased st) (st_msgs_bytes st - st_msgs_bytes st) false) with st1 in Heq.
  rewrite Hrel1 in Heq.
  pose proof (stream_release_rx_raw_spec (c_recv_win c) (c_recv_unacked c) st1 (st_msgs_bytes st)
    cwin1 cun1 st2 wu1 Hcw Hcu Hsw Hsu ltac:(cbn; lia) Hmb Hrel1) as Hspec1.
  cbn in Hspec1.
  destruct Hspec1 as [Hcw1 [Hcu1 [Hsw1 [Hsu1 [Hsh1 [Hwu1nn [Hsh1eq [Hlpm1 [Hmb1 [Hne1 [Hcsum1 [Hssum1 [Hwu1_hi Hwu1_lo]]]]]]]]]]]]].
  rewrite Hne1 in Heq. cbn [negb andb] in Heq.
  replace (0 <? st_lpm_unreleased st2) with true in Heq by (symmetry; apply Z.ltb_lt; lia).
  cbn [andb] in Heq.
  assert (Hmin1 : Z.min (st_msgs_bytes st) (st_rx_held st) = st_msgs_bytes st) by lia.
  rewrite Hmin1 in Hsh1eq, Hcsum1, Hwu1_hi, Hwu1_lo.
  destruct (Z.leb_spec GRPC_STREAM_HALF (st_recv_unacked st2 + st_lpm_unreleased st2)) as [Hge2 | Hlt2].
  - (* Step 2 triggers and emits WINDOW_UPDATE *)
    set (st3 := mkStream (st_recv_win st2) (st_recv_unacked st2) (st_rx_held st2)
                         0 (st_msgs_bytes st2) false).
    destruct (stream_release_rx_raw cwin1 cun1 st3 (st_lpm_unreleased st2))
      as [[[cwin2 cun2] st4] wu2] eqn:Hrel2.
    change (mkStream (st_recv_win st2) (st_recv_unacked st2) (st_rx_held st2)
                     0 (st_msgs_bytes st2) false) with st3 in Heq.
    rewrite Hrel2 in Heq.
    pose proof (stream_release_rx_raw_spec cwin1 cun1 st3 (st_lpm_unreleased st2)
      cwin2 cun2 st4 wu2 Hcw1 Hcu1 Hsw1 Hsu1 ltac:(cbn; lia) ltac:(lia) Hrel2) as Hspec2.
    cbn in Hspec2.
    destruct Hspec2 as [Hcw2 [Hcu2 [Hsw2 [Hsu2 [Hsh2 [Hwu2nn [Hsh2eq [Hlpm2 [Hmb2 [Hne2 [Hcsum2 [Hssum2 [Hwu2_hi _]]]]]]]]]]]]].
    assert (Hmin2 : Z.min (st_lpm_unreleased st2) (st_rx_held st2) = st_lpm_unreleased st2) by lia.
    rewrite Hmin2 in Hwu2_hi.
    destruct (Hwu2_hi ltac:(lia)) as [Hwu2eq [Hsu2_0 Hsw2eq]].
    inversion Heq; subst c' wu.
    split; [lia |].
    exists st4. cbn. split; [eapply nth_error_update_nth_eq; exact Hnth | lia].
  - (* Step 2 did not trigger: then Step 1 MUST have already emitted a WINDOW_UPDATE! *)
    assert (Hmb_pos : st_msgs_bytes st > 0).
    { destruct (Z.eq_dec (st_msgs_bytes st) 0) as [Hz | Hnz].
      - unfold stream_release_rx_raw in Hrel1. rewrite Hz in Hrel1.
        cbn in Hrel1. inversion Hrel1; subst. cbn in Hlt2. lia.
      - lia. }
    assert (Hstep1_ge : st_recv_unacked st + st_msgs_bytes st >= GRPC_STREAM_HALF).
    { destruct (Z_lt_ge_dec (st_recv_unacked st + st_msgs_bytes st) GRPC_STREAM_HALF) as [Hlt1 | Hge1].
      - destruct (Hwu1_lo ltac:(lia)) as [_ [Hsu2eq _]]. lia.
      - exact Hge1. }
    destruct (Hwu1_hi ltac:(lia)) as [Hwu1eq [_ Hsw2eq]].
    inversion Heq; subst c' wu.
    split; [lia |].
    exists st2. cbn. split; [eapply nth_error_update_nth_eq; exact Hnth | lia].
Qed.

Theorem drain_next_deadlock_freedom_post_drain : forall c idx st c' wu,
  ConnInv c ->
  nth_error (c_streams c) idx = Some st ->
  st_msgs_nonempty st = true ->
  st_lpm_unreleased st > 0 ->
  st_recv_unacked st + st_lpm_unreleased st >= GRPC_STREAM_RECV_WINDOW / 2 ->
  drain_next_with_wu c idx (st_msgs_bytes st) false = (c', wu) ->
  wu >= GRPC_STREAM_RECV_WINDOW / 2 /\
  exists st', nth_error (c_streams c') idx = Some st' /\
              st_recv_win st' >= GRPC_STREAM_RECV_WINDOW / 2.
Proof.
  intros c idx st c' wu Hinv Hnth Hne Hlpm Hge Heq.
  assert (Hmb : 0 <= st_msgs_bytes st).
  { destruct Hinv as [_ [_ [Hfs _]]].
    pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as [_ [_ [_ [Hmb _]]]]. exact Hmb. }
  eapply drain_next_deadlock_freedom; eauto. lia.
Qed.

Theorem lpm_large_release_deadlock_freedom : forall c idx st c' wu,
  ConnInv c ->
  nth_error (c_streams c) idx = Some st ->
  st_msgs_nonempty st = false ->
  st_lpm_unreleased st > 0 ->
  st_recv_unacked st + st_lpm_unreleased st >= GRPC_STREAM_RECV_WINDOW / 2 ->
  lpm_large_release_with_wu c idx = (c', wu) ->
  wu >= GRPC_STREAM_RECV_WINDOW / 2 /\
  exists st', nth_error (c_streams c') idx = Some st' /\
              st_recv_win st' >= GRPC_STREAM_RECV_WINDOW / 2.
Proof.
  intros c idx st c' wu [Hcw [Hcu [Hfs Hsum]]] Hnth Hne Hlpmpos Hthresh Heq.
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as Hst.
  destruct Hst as [Hsw [Hsu [Hlpm [Hmb [Hheld [Hswin Hempty]]]]]].
  assert (Hhalf : GRPC_STREAM_RECV_WINDOW / 2 = GRPC_STREAM_HALF) by reflexivity.
  rewrite Hhalf in Hthresh |- *.
  unfold lpm_large_release_with_wu in Heq.
  rewrite Hnth, Hne in Heq. cbn [negb andb] in Heq.
  replace (0 <? st_lpm_unreleased st) with true in Heq by (symmetry; apply Z.ltb_lt; lia).
  replace (GRPC_STREAM_HALF <=? st_recv_unacked st + st_lpm_unreleased st) with true in Heq
    by (symmetry; apply Z.leb_le; lia).
  cbn [andb] in Heq.
  set (st1 := mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                       0 (st_msgs_bytes st) false).
  destruct (stream_release_rx_raw (c_recv_win c) (c_recv_unacked c) st1 (st_lpm_unreleased st))
    as [[[cwin1 cun1] st2] wu1] eqn:Hrel.
  change (mkStream (st_recv_win st) (st_recv_unacked st) (st_rx_held st)
                   0 (st_msgs_bytes st) false) with st1 in Heq.
  rewrite Hrel in Heq.
  pose proof (stream_release_rx_raw_spec (c_recv_win c) (c_recv_unacked c) st1 (st_lpm_unreleased st)
    cwin1 cun1 st2 wu1 Hcw Hcu Hsw Hsu ltac:(cbn; lia) ltac:(lia) Hrel) as Hspec.
  cbn in Hspec.
  destruct Hspec as [_ [_ [_ [_ [_ [_ [_ [_ [_ [_ [_ [_ [Hwu_hi _]]]]]]]]]]]]].
  assert (Hmin : Z.min (st_lpm_unreleased st) (st_rx_held st) = st_lpm_unreleased st) by lia.
  rewrite Hmin in Hwu_hi.
  destruct (Hwu_hi ltac:(lia)) as [Hwu1eq [_ Hsw2eq]].
  inversion Heq; subst c' wu.
  split; [lia |].
  exists st2. cbn. split; [eapply nth_error_update_nth_eq; exact Hnth | lia].
Qed.

(* Stream detach non-starvation:
   detach_stream credits st.rx_held_bytes back to the connection window,
   removes st from c_streams, and maintains connection conservation. *)
Theorem detach_stream_non_starvation : forall c idx st,
  ConnInv c ->
  nth_error (c_streams c) idx = Some st ->
  let c' := detach_stream c idx in
  ConnInv c' /\
  c_streams c' = remove_nth idx (c_streams c) /\
  length (c_streams c') = pred (length (c_streams c)) /\
  c_recv_win c' + c_recv_unacked c' = c_recv_win c + c_recv_unacked c + st_rx_held st.
Proof.
  intros c idx st Hinv Hnth.
  pose proof (detach_stream_preserves_inv c idx Hinv) as Hinv'.
  destruct Hinv as [Hcw [Hcu [Hfs Hsum]]].
  pose proof (Forall_nth_error _ _ _ _ _ Hfs Hnth) as [_ [_ [Hlpm [Hmb [Hheld _]]]]].
  unfold detach_stream in *.
  rewrite Hnth in *.
  destruct (conn_credit_rx (c_recv_win c) (c_recv_unacked c) (st_rx_held st))
    as [[cwin' cun'] wu'] eqn:Hcc.
  pose proof (conn_credit_rx_spec (c_recv_win c) (c_recv_unacked c) (st_rx_held st)
    cwin' cun' wu' Hcw Hcu ltac:(lia) Hcc) as [_ [_ [_ [Hcsum _]]]].
  cbn. split; [exact Hinv' |].
  split; [reflexivity |].
  split; [eapply length_remove_nth; eauto | exact Hcsum].
Qed.

(* --- Part 2: CVE-2023-44487 Rapid Reset 10-Bucket Sliding Window Proofs --- *)

Definition RstInv (st : RstState) : Prop :=
  length (rst_buckets st) = 10%nat /\
  Forall (fun x => 0 <= x) (rst_buckets st) /\
  rst_total st = zlist_sum (rst_buckets st) /\
  0 <= rst_total st /\
  0 <= rst_last_sec st.

Theorem init_rst_inv : RstInv init_rst.
Proof.
  unfold RstInv, init_rst. cbn.
  repeat split; try lia.
  repeat (constructor; try lia).
Qed.

Lemma rst_evict_one_preserves : forall buckets total idx b' t',
  length buckets = 10%nat ->
  Forall (fun x => 0 <= x) buckets ->
  total = zlist_sum buckets ->
  (idx < 10)%nat ->
  rst_evict_one buckets total idx = (b', t') ->
  length b' = 10%nat /\
  Forall (fun x => 0 <= x) b' /\
  t' = zlist_sum b' /\
  0 <= t'.
Proof.
  intros buckets total idx b' t' Hlen Hnn Hsum Hidx Heq.
  unfold rst_evict_one in Heq.
  inversion Heq; subst b' t'.
  pose proof (nth_nonneg_le_zlist_sum buckets idx Hnn) as [Hnth_nn Hnth_le].
  rewrite (zlist_sum_update_nth buckets idx 0 ltac:(lia)).
  repeat split; try lia.
  - rewrite length_update_nth. exact Hlen.
  - apply Forall_update_nth; [exact Hnn | lia].
Qed.

Lemma rst_evict_steps_preserves : forall k buckets total base_sec b' t',
  length buckets = 10%nat ->
  Forall (fun x => 0 <= x) buckets ->
  total = zlist_sum buckets ->
  rst_evict_steps buckets total base_sec k = (b', t') ->
  length b' = 10%nat /\
  Forall (fun x => 0 <= x) b' /\
  t' = zlist_sum b' /\
  0 <= t'.
Proof.
  induction k as [| k' IH]; intros buckets total base_sec b' t' Hlen Hnn Hsum Heq; cbn [rst_evict_steps] in Heq.
  - inversion Heq; subst b' t'.
    assert (Hnn_sum : 0 <= zlist_sum buckets).
    { clear -Hnn. induction buckets as [| h t IHt]; cbn; [lia | inversion Hnn as [| ? ? Hh Ht]; subst; specialize (IHt Ht); lia]. }
    repeat split; lia || assumption.
  - destruct (rst_evict_steps buckets total base_sec k') as [b1 t1] eqn:Hrec.
    destruct (IH buckets total base_sec b1 t1 Hlen Hnn Hsum Hrec) as [Hlen1 [Hnn1 [Hsum1 Ht1]]].
    assert (Hmod : 0 <= (base_sec + Z.of_nat (S k')) mod GRPC_RST_WINDOW_SEC < 10).
    { apply Z.mod_pos_bound. unfold GRPC_RST_WINDOW_SEC. lia. }
    eapply rst_evict_one_preserves with (buckets := b1) (total := t1); try exact Heq; auto; lia.
Qed.

Lemma rst_inc_bucket_preserves : forall buckets idx,
  length buckets = 10%nat ->
  Forall (fun x => 0 <= x) buckets ->
  (idx < 10)%nat ->
  length (rst_inc_bucket buckets idx) = 10%nat /\
  Forall (fun x => 0 <= x) (rst_inc_bucket buckets idx) /\
  zlist_sum (rst_inc_bucket buckets idx) = zlist_sum buckets + 1.
Proof.
  intros buckets idx Hlen Hnn Hidx.
  unfold rst_inc_bucket.
  pose proof (nth_nonneg_le_zlist_sum buckets idx Hnn) as [Hnth_nn _].
  repeat split.
  - rewrite length_update_nth. exact Hlen.
  - apply Forall_update_nth; [exact Hnn | lia].
  - rewrite (zlist_sum_update_nth buckets idx (nth idx buckets 0 + 1) ltac:(lia)). lia.
Qed.

(* Sum invariant & no underflow across arbitrary monotonic (and non-monotonic) timestamp jumps:
   diff = 0, 0 < diff < 10, diff >= 10, and rst_total = 0 initialization. *)
Theorem grpc_conn_record_rst_preserves_inv : forall st now_sec st' exceeded,
  RstInv st ->
  0 <= now_sec ->
  grpc_conn_record_rst st now_sec = (st', exceeded) ->
  RstInv st'.
Proof.
  intros st now_sec st' exceeded [Hlen [Hnn [Hsum [Htot Hlast]]]] Hnow Heq.
  unfold grpc_conn_record_rst in Heq.
  cbv zeta in Heq.
  assert (Hcur_mod : 0 <= now_sec mod GRPC_RST_WINDOW_SEC < 10).
  { apply Z.mod_pos_bound. unfold GRPC_RST_WINDOW_SEC. lia. }
  assert (Hcur_lt : (Z.to_nat (now_sec mod GRPC_RST_WINDOW_SEC) < 10)%nat) by lia.
  revert Heq.
  destruct (rst_total st =? 0) eqn:Htot0.
  - (* rst_total = 0 *)
    intros Heq.
    apply Z.eqb_eq in Htot0.
    inversion Heq; subst st' exceeded.
    destruct (rst_inc_bucket_preserves (rst_buckets st)
      (Z.to_nat (now_sec mod GRPC_RST_WINDOW_SEC)) Hlen Hnn Hcur_lt)
      as [Hlen2 [Hnn2 Hsum2]].
    unfold RstInv. cbn [rst_buckets rst_total rst_last_sec].
    repeat split; try exact Hlen2; try exact Hnn2; try lia.
  - destruct (rst_last_sec st <? now_sec) eqn:Hadv.
    + destruct (GRPC_RST_WINDOW_SEC <=? now_sec - rst_last_sec st) eqn:Hfull.
      * (* diff >= 10: full clear *)
        intros Heq.
        inversion Heq; subst st' exceeded.
        destruct (rst_inc_bucket_preserves (repeat 0 10%nat)
          (Z.to_nat (now_sec mod GRPC_RST_WINDOW_SEC))
          (repeat_length 0 10%nat) (Forall_repeat_zero 10%nat) Hcur_lt)
          as [Hlen2 [Hnn2 Hsum2]].
        rewrite zlist_sum_repeat_zero in Hsum2.
        cbn [repeat] in Hlen2, Hnn2, Hsum2.
        unfold RstInv. cbn [rst_buckets rst_total rst_last_sec].
        repeat split; try exact Hlen2; try exact Hnn2; try lia.
      * (* 0 < diff < 10: ring advance subtracting evicted buckets *)
        destruct (rst_evict_steps (rst_buckets st) (rst_total st) (rst_last_sec st)
          (Z.to_nat (now_sec - rst_last_sec st))) as [b1 t1] eqn:Hev.
        intros Heq.
        destruct (rst_evict_steps_preserves _ _ _ _ _ _ Hlen Hnn Hsum Hev)
          as [Hlen1 [Hnn1 [Hsum1 Ht1]]].
        inversion Heq; subst st' exceeded.
        destruct (rst_inc_bucket_preserves b1
          (Z.to_nat (now_sec mod GRPC_RST_WINDOW_SEC)) Hlen1 Hnn1 Hcur_lt)
          as [Hlen2 [Hnn2 Hsum2]].
        unfold RstInv. cbn [rst_buckets rst_total rst_last_sec].
        repeat split; try exact Hlen2; try exact Hnn2; try lia.
    + (* diff == 0 (or non-advancing clock) *)
      intros Heq.
      inversion Heq; subst st' exceeded.
      destruct (rst_inc_bucket_preserves (rst_buckets st)
        (Z.to_nat (now_sec mod GRPC_RST_WINDOW_SEC)) Hlen Hnn Hcur_lt)
        as [Hlen2 [Hnn2 Hsum2]].
      unfold RstInv. cbn [rst_buckets rst_total rst_last_sec].
      repeat split; try exact Hlen2; try exact Hnn2; try lia.
Qed.

(* Exact threshold trigger: exceeded = true iff rst_total > 100. *)
Theorem grpc_conn_record_rst_exact_threshold : forall st now_sec st' exceeded,
  grpc_conn_record_rst st now_sec = (st', exceeded) ->
  (exceeded = true <-> rst_total st' > GRPC_RST_MAX_PER_WINDOW).
Proof.
  intros st now_sec st' exceeded Heq.
  unfold grpc_conn_record_rst in Heq.
  cbv zeta in Heq.
  revert Heq.
  destruct (rst_total st =? 0).
  - intros Heq. inversion Heq; subst st' exceeded. cbn [rst_total].
    rewrite Z.ltb_lt. lia.
  - destruct (rst_last_sec st <? now_sec).
    + destruct (GRPC_RST_WINDOW_SEC <=? now_sec - rst_last_sec st).
      * intros Heq. inversion Heq; subst st' exceeded. cbn [rst_total].
        rewrite Z.ltb_lt. lia.
      * destruct (rst_evict_steps (rst_buckets st) (rst_total st) (rst_last_sec st)
          (Z.to_nat (now_sec - rst_last_sec st))) as [b1 t1].
        intros Heq. inversion Heq; subst st' exceeded. cbn [rst_total].
        rewrite Z.ltb_lt. lia.
    + intros Heq. inversion Heq; subst st' exceeded. cbn [rst_total].
      rewrite Z.ltb_lt. lia.
Qed.

Theorem grpc_conn_record_rst_trace_preserves_inv : forall secs st st' exceeded,
  RstInv st ->
  Forall (fun s => 0 <= s) secs ->
  grpc_conn_record_rst_trace st secs = (st', exceeded) ->
  RstInv st'.
Proof.
  induction secs as [| s rest IH]; intros st st' exceeded Hinv Hnn Heq; cbn in Heq.
  - inversion Heq; subst st' exceeded. exact Hinv.
  - inversion Hnn as [| ? ? Hs Hrest]; subst.
    destruct (grpc_conn_record_rst st s) as [st1 ex1] eqn:Hstep.
    pose proof (grpc_conn_record_rst_preserves_inv st s st1 ex1 Hinv Hs Hstep) as Hinv1.
    destruct rest as [| s2 rest2].
    + inversion Heq; subst st' exceeded. exact Hinv1.
    + eapply IH; eauto.
Qed.
