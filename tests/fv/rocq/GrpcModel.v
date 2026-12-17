(* Executable pure Rocq model of gRPC LPM framing, HTTP/2 frame headers and
   flow-control window updates, RFC 7541 HPACK integer codec, and grpc-timeout
   (src/core/grpck/grpck-wire.c, grpck-h2.c, grpck-hpack.c). *)
From Stdlib Require Import ZArith List Bool.
Import ListNotations.
Open Scope Z_scope.

Definition grpc_u24_max : Z := 16777215.
Definition grpc_u32_max : Z := 4294967295.
Definition grpc_h2_max_window : Z := 2147483647.
Definition grpc_u64_max : Z := 18446744073709551615.

(* Big-endian 24-bit and 32-bit helpers. *)
Definition encode_u24be (v : Z) : list Z :=
  [(v / 65536) mod 256; (v / 256) mod 256; v mod 256].

Definition decode_u24be (b0 b1 b2 : Z) : Z :=
  b0 * 65536 + b1 * 256 + b2.

Definition encode_u32be (v : Z) : list Z :=
  [(v / 16777216) mod 256; (v / 65536) mod 256; (v / 256) mod 256; v mod 256].

Definition decode_u32be (b0 b1 b2 b3 : Z) : Z :=
  b0 * 16777216 + b1 * 65536 + b2 * 256 + b3.

(* --- 5-byte LPM framing (src/core/grpck/grpck-wire.c) --- *)

Definition grpc_lpm_encode (comp : Z) (payload : list Z) : list Z :=
  comp :: encode_u32be (Z.of_nat (length payload)) ++ payload.

Definition grpc_lpm_decode (bs : list Z) (max_msg : Z) : option (Z * list Z * nat) :=
  match bs with
  | comp :: b0 :: b1 :: b2 :: b3 :: rest =>
    if (0 <=? comp) && (comp <=? 1) then
      let mlen := decode_u32be b0 b1 b2 b3 in
      if (0 <? max_msg) && (max_msg <? mlen) then None
      else if Z.of_nat (length rest) <? mlen then None
      else
        let n := Z.to_nat mlen in
        Some (comp, firstn n rest, (5 + n)%nat)
    else None
  | _ => None
  end.

(* --- HTTP/2 9-byte frame header (src/core/grpck/grpck-h2.c) --- *)

Definition grpc_h2_hdr_encode (len ftype flags sid : Z) : list Z :=
  encode_u24be len ++ [ftype mod 256; flags mod 256] ++ encode_u32be (sid mod 2147483648).

Definition grpc_h2_hdr_decode (bs : list Z) : option (Z * Z * Z * Z) :=
  match bs with
  | l0 :: l1 :: l2 :: ftype :: flags :: s0 :: s1 :: s2 :: s3 :: _ =>
    Some (decode_u24be l0 l1 l2, ftype, flags, decode_u32be s0 s1 s2 s3 mod 2147483648)
  | _ => None
  end.

(* --- HTTP/2 flow-control window update (src/core/grpck/grpck-h2.c) --- *)

Definition grpc_h2_window_add (win inc : Z) : option Z :=
  if (inc <=? 0) || (grpc_h2_max_window <? inc) then None
  else if grpc_h2_max_window <? win + inc then None
  else Some (win + inc).

(* --- RFC 7541 HPACK integer codec (src/core/grpck/grpck-hpack.c) --- *)

Fixpoint hpack_varint_enc_go (fuel : nat) (v : Z) : list Z :=
  match fuel with
  | O => [v mod 128]
  | S k =>
    if v <? 128 then [v]
    else (128 + (v mod 128)) :: hpack_varint_enc_go k (v / 128)
  end.

Definition grpc_hpack_int_encode (prefix_mask prefix_bits val : Z) : list Z :=
  if (prefix_bits <? 1) || (8 <? prefix_bits) then []
  else
    let pow2 := 2 ^ prefix_bits in
    let max_prefix := pow2 - 1 in
    let high_mask := ((prefix_mask mod 256) / pow2) * pow2 in
    if val <? max_prefix then [high_mask + val]
    else (high_mask + max_prefix) :: hpack_varint_enc_go 10%nat (val - max_prefix).

Fixpoint hpack_varint_dec_go (bs : list Z) (acc : Z) (shift : Z) (consumed : nat)
  : option (Z * nat) :=
  match bs with
  | [] => None
  | b :: rest =>
    let chunk := b mod 128 in
    if (64 <=? shift) || ((shift =? 63) && (1 <? chunk)) then None
    else
      let add := chunk * (2 ^ shift) in
      if grpc_u64_max - acc <? add then None
      else
        let acc' := acc + add in
        let consumed' := S consumed in
        if b <? 128 then Some (acc', consumed')
        else hpack_varint_dec_go rest acc' (shift + 7) consumed'
  end.

Definition grpc_hpack_int_decode (bs : list Z) (prefix_bits : Z) : option (Z * nat) :=
  if (prefix_bits <? 1) || (8 <? prefix_bits) then None
  else
    match bs with
    | [] => None
    | b :: rest =>
      let pow2 := 2 ^ prefix_bits in
      let max_prefix := pow2 - 1 in
      let v := b mod pow2 in
      if v <? max_prefix then Some (v, 1%nat)
      else hpack_varint_dec_go rest v 0 1%nat
    end.

(* --- grpc-timeout decode/encode (src/core/grpck/grpck-wire.c) --- *)

Definition grpc_ch_n : Z := 110. (* 'n' *)
Definition grpc_ch_u : Z := 117. (* 'u' *)
Definition grpc_ch_m : Z := 109. (* 'm' *)
Definition grpc_ch_S : Z := 83.  (* 'S' *)
Definition grpc_ch_M : Z := 77.  (* 'M' *)
Definition grpc_ch_H : Z := 72.  (* 'H' *)

Definition grpc_timeout_mult (unit_ch : Z) : option Z :=
  if unit_ch =? grpc_ch_n then Some 1
  else if unit_ch =? grpc_ch_u then Some 1000
  else if unit_ch =? grpc_ch_m then Some 1000000
  else if unit_ch =? grpc_ch_S then Some 1000000000
  else if unit_ch =? grpc_ch_M then Some 60000000000
  else if unit_ch =? grpc_ch_H then Some 3600000000000
  else None.

Definition grpc_timeout_decode_ns (val : Z) (unit_ch : Z) : option Z :=
  if (val <? 0) || (99999999 <? val) then None
  else
    match grpc_timeout_mult unit_ch with
    | None => None
    | Some mult =>
      if grpc_u64_max / mult <? val then Some grpc_u64_max
      else Some (val * mult)
    end.

Definition grpc_timeout_encode_ms (ms : Z) : Z * Z :=
  if ms <=? 99999999 then (ms, grpc_ch_m)
  else if ms / 1000 <=? 99999999 then (ms / 1000, grpc_ch_S)
  else if ms / 60000 <=? 99999999 then (ms / 60000, grpc_ch_M)
  else
    let h := ms / 3600000 in
    (if 99999999 <? h then 99999999 else h, grpc_ch_H).
