(* src/core/dyn-tokbucket.h, the arithmetic of dyna:net RateLimiter. Tokens are in thousandths. *)
From Stdlib Require Import ZArith Bool List.
From FV Require Import CInt.
Import ListNotations.
Open Scope Z_scope.

Definition u64 (x : Z) : Z := uwrap 64 x.

(* dyn_tb_refill: burst, tokens int64; rate uint32; last, now uint64. None is signed overflow. *)
Definition tb_refill (burst rate last now tokens : Z) : option Z :=
  if last <? now then
    let cap_ms := u64 (u64 (Z.quot burst rate) + 2) in
    let dt := u64 (now - last) in
    let add := if cap_ms <=? dt then burst else swrap 64 (u64 (dt * u64 rate)) in
    match schk 64 (tokens + add) with
    | Some t => Some (if burst <? t then burst else t)
    | None => None
    end
  else Some tokens.

(* dyn_tb_take: cost > burst / 1000 || *tokens < cost * 1000 denies; C division truncates. *)
Definition tb_take (burst cost tokens : Z) : option (bool * Z) :=
  if Z.quot burst 1000 <? cost then Some (false, tokens)
  else match schk 64 (cost * 1000) with
       | Some c => if tokens <? c then Some (false, tokens)
                   else match schk 64 (tokens - c) with
                        | Some t => Some (true, t)
                        | None => None
                        end
       | None => None
       end.

(* One live slot of the table: rl_slot (refill, stamp) followed by the take of allow(). *)
Record slot : Type := Slot { tokens : Z; last : Z }.

Definition tb_step (burst rate : Z) (s : slot) (now cost : Z) : option (bool * slot) :=
  match tb_refill burst rate (last s) now (tokens s) with
  | Some t => match tb_take burst cost t with
              | Some (ok, t') => Some (ok, Slot t' now)
              | None => None
              end
  | None => None
  end.

(* A call sequence on one slot; the result is the total admitted, in thousandths, and the final slot. *)
Fixpoint tb_run (burst rate : Z) (s : slot) (calls : list (Z * Z)) : option (Z * slot) :=
  match calls with
  | [] => Some (0, s)
  | (now, cost) :: rest =>
    match tb_step burst rate s now cost with
    | Some (ok, s') => match tb_run burst rate s' rest with
                       | Some (got, s'') => Some ((if ok then cost * 1000 else 0) + got, s'')
                       | None => None
                       end
    | None => None
    end
  end.
