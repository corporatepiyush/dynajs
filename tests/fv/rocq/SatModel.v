(* src/core/dyn-sat.h, operation by operation; w is the width of size_t. *)
From Stdlib Require Import ZArith Bool.
From FV Require Import CInt.
Open Scope Z_scope.

Definition size_max (w : Z) : Z := 2 ^ w - 1.
Definition sat_max (w : Z) : Z := size_max w / 2.

(* dyn_sat_mul: __builtin_mul_overflow(a, b, &r) || r > DYN_SAT_MAX ? DYN_SAT_MAX : r *)
Definition sat_mul (w a b : Z) : Z :=
  let r := uwrap w (a * b) in
  if (2 ^ w <=? a * b) || (sat_max w <? r) then sat_max w else r.

Definition sat_add (w a b : Z) : Z :=
  let r := uwrap w (a + b) in
  if (2 ^ w <=? a + b) || (sat_max w <? r) then sat_max w else r.

Definition sat_mul3 (w a b c : Z) : Z := sat_mul w (sat_mul w a b) c.
Definition sat_mla (w a b c : Z) : Z := sat_add w (sat_mul w a b) c.

(* dyn_sat_grow: n = cap ? mul(cap, 2) : first ? min(first, MAX) : 1 *)
Definition grow_start (w cap first : Z) : Z :=
  if negb (cap =? 0) then sat_mul w cap 2
  else if negb (first =? 0) then (if first <? sat_max w then first else sat_max w)
  else 1.

Fixpoint grow_loop (fuel : nat) (w n need : Z) : Z :=
  match fuel with
  | O => n
  | S f => if (n <? need) && (n <? sat_max w) then grow_loop f w (sat_mul w n 2) need else n
  end.

(* w doublings are enough from any n >= 1: theorem sat_grow_spec *)
Definition sat_grow (w cap need first : Z) : Z :=
  grow_loop (Z.to_nat w) w (grow_start w cap first) need.

(* dyn_snp_adv: o, cap are size_t, r is int *)
Definition snp_adv (w o cap r : Z) : Z :=
  let room := if negb (cap =? 0) then uwrap w (cap - 1) else 0 in
  if (room <=? o) || (r <? 0) then (if o <? room then o else room)
  else if uwrap w (room - o) <? uwrap w r then room else uwrap w (o + uwrap w r).
