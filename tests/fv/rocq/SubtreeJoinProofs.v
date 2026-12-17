(* Machine-checked soundness and completeness proofs for dyn_ast_subtrees_join. *)
From Stdlib Require Import Arith List Bool Lia.
From FV Require Import SubtreeJoinModel.
Import ListNotations.

Lemma is_anc_irrefl : forall end_of a, ~ is_anc end_of a a.
Proof.
  intros end_of a [H1 _]. lia.
Qed.

Lemma is_anc_asym : forall end_of a b,
  is_anc end_of a b -> ~ is_anc end_of b a.
Proof.
  intros end_of a b [H1 _] [H2 _]. lia.
Qed.

Theorem is_anc_trans : forall end_of a b c,
  well_nested end_of ->
  is_anc end_of a b ->
  is_anc end_of b c ->
  is_anc end_of a c.
Proof.
  intros end_of a b c [_ Hnest] [Hab Hbe] [Hbc Hce].
  specialize (Hnest a b Hab Hbe).
  split; lia.
Qed.

Lemma stk_nested_tail : forall end_of x xs,
  stk_nested end_of (x :: xs) -> stk_nested end_of xs.
Proof.
  intros end_of x xs H. inversion H; subst; auto. constructor.
Qed.

Lemma stk_nested_bounds : forall end_of x xs a,
  stk_nested end_of (x :: xs) ->
  In a (x :: xs) ->
  a <= x /\ end_of x <= end_of a.
Proof.
  intros end_of x xs.
  induction xs as [|y ys IH] in x |- *.
  - intros a _ [-> | []]. lia.
  - intros a Hn [-> | Hin].
    + lia.
    + inversion Hn; subst.
      destruct (IH y a H4 Hin) as [Hle1 Hle2].
      lia.
Qed.

Theorem pop_ended_preserves_nested : forall end_of pos stk,
  stk_nested end_of stk ->
  stk_nested end_of (pop_ended end_of pos stk).
Proof.
  intros end_of pos stk H.
  induction stk as [|x xs IH].
  - simpl. constructor.
  - simpl. destruct (end_of x <=? pos).
    + apply IH. eapply stk_nested_tail; eauto.
    + exact H.
Qed.

Theorem pop_ended_iff : forall end_of pos stk a,
  stk_nested end_of stk ->
  In a (pop_ended end_of pos stk) <-> (In a stk /\ pos < end_of a).
Proof.
  intros end_of pos stk a Hn.
  induction stk as [|x xs IH].
  - simpl. split; [intros [] | intros [[] _]].
  - simpl. destruct (Nat.leb_spec (end_of x) pos) as [Hle | Hgt].
    + rewrite IH by (eapply stk_nested_tail; eauto).
      split.
      * intros [Hin Hpos]. split; [right; exact Hin | exact Hpos].
      * intros [[-> | Hin] Hpos]; [lia | split; assumption].
    + split.
      * intros Hin. split; [exact Hin | ].
        destruct (stk_nested_bounds end_of x xs a Hn Hin) as [_ Hle2].
        lia.
      * intros [Hin _]. exact Hin.
Qed.

Theorem push_outer_preserves_nested : forall end_of a stk,
  well_nested end_of ->
  stk_nested end_of stk ->
  (forall x, In x stk -> x < a) ->
  stk_nested end_of (push_outer end_of a stk).
Proof.
  intros end_of a stk [_ Hnest] Hn Hlt.
  unfold push_outer.
  remember (pop_ended end_of a stk) as stk' eqn:Heq.
  destruct stk' as [|y ys].
  - constructor.
  - assert (Hyin : In y (pop_ended end_of a stk)) by (rewrite <- Heq; left; reflexivity).
    apply pop_ended_iff in Hyin; [| exact Hn].
    destruct Hyin as [Hystk Hya].
    assert (Hylt : y < a) by (apply Hlt; exact Hystk).
    assert (Hnested' : stk_nested end_of (y :: ys)).
    { rewrite Heq. apply pop_ended_preserves_nested. exact Hn. }
    constructor; [exact Hylt | apply Hnest; assumption | exact Hnested'].
Qed.

Theorem direct_outer_is_nearest : forall end_of stk top a,
  stk_nested end_of stk ->
  direct_outer stk = Some top ->
  In a stk ->
  a <= top.
Proof.
  intros end_of stk top a Hn Htop Hin.
  destruct stk as [|x xs]; simpl in Htop; try discriminate.
  injection Htop as ->.
  destruct (stk_nested_bounds end_of top xs a Hn Hin) as [Hle _].
  exact Hle.
Qed.

Theorem join_step_sound_complete : forall end_of b stk a,
  stk_nested end_of stk ->
  (forall x, In x stk -> x < b) ->
  In a (pop_ended end_of b stk) <-> (In a stk /\ is_anc end_of a b).
Proof.
  intros end_of b stk a Hn Hlt.
  rewrite pop_ended_iff by exact Hn.
  unfold is_anc.
  split.
  - intros [Hin Hgt]. split; [exact Hin | split; [apply Hlt; exact Hin | exact Hgt]].
  - intros [Hin [_ Hgt]]. split; [exact Hin | exact Hgt].
Qed.
