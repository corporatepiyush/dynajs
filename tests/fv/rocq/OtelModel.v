(* Executable pure Rocq model of OpenTelemetry W3C traceparent codec,
   TraceIdRatio deterministic sampler, and explicit histogram bucket search
   (src/core/otelk/otelk-wire.c). *)
From Stdlib Require Import ZArith List Bool Arith.
Import ListNotations.
Open Scope Z_scope.

(* --- W3C Trace Context Level 1 traceparent --- *)

Definition otel_hex_nibble (n : Z) : Z :=
  if n <? 10 then 48 + n else 87 + n.

Definition otel_hex_byte (b : Z) : list Z :=
  [otel_hex_nibble ((b / 16) mod 16); otel_hex_nibble (b mod 16)].

Definition otel_parse_hex_nibble (c : Z) : option Z :=
  if (48 <=? c) && (c <=? 57) then Some (c - 48)
  else if (97 <=? c) && (c <=? 102) then Some (c - 87)
  else None.

Definition otel_parse_hex_byte (hi lo : Z) : option Z :=
  match otel_parse_hex_nibble hi, otel_parse_hex_nibble lo with
  | Some h, Some l => Some (h * 16 + l)
  | _, _ => None
  end.

Fixpoint otel_hex_bytes (bs : list Z) : list Z :=
  match bs with
  | [] => []
  | b :: rest => otel_hex_byte b ++ otel_hex_bytes rest
  end.

Fixpoint otel_parse_hex_bytes (n : nat) (cs : list Z) : option (list Z) :=
  match n with
  | O => Some []
  | S k =>
    match cs with
    | hi :: lo :: rest =>
      match otel_parse_hex_byte hi lo, otel_parse_hex_bytes k rest with
      | Some b, Some bs => Some (b :: bs)
      | _, _ => None
      end
    | _ => None
    end
  end.

Definition otel_all_zero (bs : list Z) : bool :=
  forallb (fun b => b =? 0) bs.

Definition otel_format_traceparent (ver : Z) (tid sid : list Z) (flags : Z) : list Z :=
  otel_hex_byte ver ++ [45] ++ otel_hex_bytes tid ++ [45] ++
  otel_hex_bytes sid ++ [45] ++ otel_hex_byte flags.

Definition otel_byte_at_is (bs : list Z) (idx : nat) (c : Z) : bool :=
  match nth_error bs idx with
  | Some x => x =? c
  | None => false
  end.

Definition otel_parse_traceparent (bs : list Z) : option (Z * list Z * list Z * Z) :=
  let n := length bs in
  if (n <? 55)%nat then None
  else if negb (otel_byte_at_is bs 2 45 && otel_byte_at_is bs 35 45 && otel_byte_at_is bs 52 45) then None
  else
    match nth_error bs 0, nth_error bs 1 with
    | Some v0, Some v1 =>
      match otel_parse_hex_byte v0 v1 with
      | None => None
      | Some ver =>
        if ver =? 255 then None
        else if (ver =? 0) && negb (Nat.eqb n 55) then None
        else if (55 <? n)%nat && negb (otel_byte_at_is bs 55 45) then None
        else
          match otel_parse_hex_bytes 16 (skipn 3 bs),
                otel_parse_hex_bytes 8 (skipn 36 bs),
                nth_error bs 53, nth_error bs 54 with
          | Some tid, Some sid, Some f0, Some f1 =>
            if otel_all_zero tid || otel_all_zero sid then None
            else
              match otel_parse_hex_byte f0 f1 with
              | Some flags => Some (ver, tid, sid, flags)
              | None => None
              end
          | _, _, _, _ => None
          end
      end
    | _, _ => None
    end.

(* --- Deterministic TraceIdRatio Sampler (lower 56 bits of big-endian trace_id) --- *)

Definition otel_trace_low56 (tid : list Z) : Z :=
  nth 9 tid 0 * 2 ^ 48 +
  nth 10 tid 0 * 2 ^ 40 +
  nth 11 tid 0 * 2 ^ 32 +
  nth 12 tid 0 * 2 ^ 24 +
  nth 13 tid 0 * 2 ^ 16 +
  nth 14 tid 0 * 2 ^ 8 +
  nth 15 tid 0.

Definition otel_sample_thresh (tid : list Z) (thresh : Z) : bool :=
  if thresh <=? 0 then false
  else if (2 ^ 56) <=? thresh then true
  else otel_trace_low56 tid <? thresh.

(* --- Explicit Histogram Bucket Search --- *)

Fixpoint otel_hist_bucket (val : Z) (bounds : list Z) : nat :=
  match bounds with
  | [] => O
  | b :: rest => if val <=? b then O else S (otel_hist_bucket val rest)
  end.
