(* Integer backoff kernels: smppk_backoff (src/core/smppk/smppk-win.c) and jq_backoff_ms (src/core/jobqk/jobqk-store.c). *)
From Stdlib Require Import ZArith Bool.
From FV Require Import CInt.
Open Scope Z_scope.

Definition u64 (x : Z) : Z := uwrap 64 x.

(* for (i = 0; i < attempt && d < max; i++) d = d > max / 2 ? max : d * 2; *)
Fixpoint smpp_loop (fuel : nat) (i attempt d max : Z) : Z :=
  match fuel with
  | O => d
  | S f => if (i <? attempt) && (d <? max)
           then smpp_loop f (i + 1) attempt (if max / 2 <? d then max else u64 (d * 2)) max
           else d
  end.

(* 65 steps decide the loop for every input; with base 0 the C only spins on d = 0. *)
Definition smpp_delay (base max attempt : Z) : Z :=
  let d := smpp_loop 65 0 attempt base max in
  if max <? d then max else d.

(* h = d / 2, j = jitter % 1001u; return h + h / 1000u * j + h % 1000u * j / 1000u; *)
Definition smpp_backoff (base max attempt jitter : Z) : Z :=
  let h := smpp_delay base max attempt / 2 in
  let j := jitter mod 1001 in
  u64 (u64 (h + u64 ((h / 1000) * j)) + u64 ((h mod 1000) * j) / 1000).

(* for (i = 1; i < attempt && d < max; i++) d = d > max / 2 ? max : d * 2; on int64_t *)
Fixpoint jq_loop (fuel : nat) (i attempt d max : Z) : option Z :=
  match fuel with
  | O => Some d
  | S f => if (i <? attempt) && (d <? max)
           then match (if max / 2 <? d then Some max else schk 64 (d * 2)) with
                | Some d' => jq_loop f (i + 1) attempt d' max
                | None => None
                end
           else Some d
  end.

Definition jq_delay (attempt base max : Z) : option Z :=
  if (base <=? 0) || (max <=? 0) then Some 0
  else jq_loop 64 1 attempt (if base <? max then base else max) max.

(* The double comparisons are decided outside: not (jitter > 0), jitter >= 1, or (int64_t)((double)d * jitter). *)
Inductive jitter_kind : Type :=
| JNone
| JFull
| JFrac (span : Z).

(* return d - (int64_t)(rnd % ((uint64_t)span + 1)); *)
Definition jq_jitter (d : Z) (k : jitter_kind) (rnd : Z) : option Z :=
  match k with
  | JNone => Some d
  | _ =>
    let span := match k with JFrac s => s | _ => d end in
    let m := u64 (u64 span + 1) in
    if m =? 0 then None else schk 64 (d - swrap 64 (rnd mod m))
  end.

Definition jq_backoff (attempt base max : Z) (k : jitter_kind) (rnd : Z) : option Z :=
  if (base <=? 0) || (max <=? 0) then Some 0
  else match jq_delay attempt base max with
       | Some d => jq_jitter d k rnd
       | None => None
       end.
