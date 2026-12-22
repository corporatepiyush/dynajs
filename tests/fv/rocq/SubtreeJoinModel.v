(* Preorder interval nesting and stack/merge-join model for dyn_ast_subtrees_join (src/core/ds/ds-ast.c). *)
From Stdlib Require Import Arith List Bool.
Import ListNotations.

Definition is_anc (end_of : nat -> nat) (a b : nat) : Prop :=
  a < b /\ b < end_of a.

Definition well_nested (end_of : nat -> nat) : Prop :=
  (forall i, i < end_of i) /\
  (forall a b, a < b -> b < end_of a -> end_of b <= end_of a).

(* Stack stored top-first: [stk[sp-1]; stk[sp-2]; ...; stk[0]]. *)
Fixpoint pop_ended (end_of : nat -> nat) (pos : nat) (stk : list nat) : list nat :=
  match stk with
  | [] => []
  | x :: xs => if end_of x <=? pos then pop_ended end_of pos xs else x :: xs
  end.

Definition push_outer (end_of : nat -> nat) (a : nat) (stk : list nat) : list nat :=
  a :: pop_ended end_of a stk.

Definition direct_outer (stk : list nat) : option nat :=
  match stk with
  | [] => None
  | x :: _ => Some x
  end.

Inductive stk_nested (end_of : nat -> nat) : list nat -> Prop :=
| sn_nil : stk_nested end_of []
| sn_single : forall x, stk_nested end_of [x]
| sn_cons : forall x y xs,
    y < x ->
    end_of x <= end_of y ->
    stk_nested end_of (y :: xs) ->
    stk_nested end_of (x :: y :: xs).
