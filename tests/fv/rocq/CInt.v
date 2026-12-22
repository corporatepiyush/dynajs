(* C integer semantics used by every model: unsigned arithmetic wraps, signed overflow is undefined. *)
From Stdlib Require Import ZArith Bool.
Open Scope Z_scope.

(* Value of an unsigned w-bit operation whose mathematical result is x. *)
Definition uwrap (w x : Z) : Z := x mod 2 ^ w.

(* Signed w-bit operation: None is undefined behaviour. *)
Definition schk (w x : Z) : option Z :=
  if (- 2 ^ (w - 1) <=? x) && (x <? 2 ^ (w - 1)) then Some x else None.

(* Unsigned to signed conversion: two's complement, as GCC and clang define it. *)
Definition swrap (w x : Z) : Z := (x + 2 ^ (w - 1)) mod 2 ^ w - 2 ^ (w - 1).
