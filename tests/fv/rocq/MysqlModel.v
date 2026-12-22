(* Executable pure Rocq model of MySQL wire framing, length-encoded integers,
   and binary-row NULL bitmaps (src/core/mysqlk/mysqlk-wire.c). *)
From Stdlib Require Import ZArith List Bool.
Import ListNotations.
Open Scope Z_scope.

Definition mysql_max_pkt_payload : Z := 16777215.

(* Little-endian encoding of the low n bytes of v. *)
Fixpoint encode_le (n : nat) (v : Z) : list Z :=
  match n with
  | O => []
  | S k => (v mod 256) :: encode_le k (v / 256)
  end.

(* Little-endian decoding of a byte list. *)
Fixpoint decode_le (bs : list Z) : Z :=
  match bs with
  | [] => 0
  | b :: rest => b + 256 * decode_le rest
  end.

(* Matches mysqlk_buf_put_lenenc_int in src/core/mysqlk/mysqlk-wire.c. *)
Definition mysql_lenenc_encode (v : Z) : list Z :=
  if v <? 251 then [v]
  else if v <? 65536 then 252 :: encode_le 2 v
  else if v <? 16777216 then 253 :: encode_le 3 v
  else 254 :: encode_le 8 v.

(* Matches mysqlk_read_lenenc_int in src/core/mysqlk/mysqlk-wire.c:
   rejects empty buffers, 0xfb (251), 0xff (255), out-of-byte-range lead bytes,
   and truncated multi-byte payloads. *)
Definition mysql_lenenc_decode (bs : list Z) : option (Z * nat) :=
  match bs with
  | [] => None
  | b :: rest =>
    if (0 <=? b) && (b <? 251) then Some (b, 1%nat)
    else if b =? 252 then
      match rest with
      | b0 :: b1 :: _ => Some (decode_le [b0; b1], 3%nat)
      | _ => None
      end
    else if b =? 253 then
      match rest with
      | b0 :: b1 :: b2 :: _ => Some (decode_le [b0; b1; b2], 4%nat)
      | _ => None
      end
    else if b =? 254 then
      match rest with
      | b0 :: b1 :: b2 :: b3 :: b4 :: b5 :: b6 :: b7 :: _ =>
          Some (decode_le [b0; b1; b2; b3; b4; b5; b6; b7], 9%nat)
      | _ => None
      end
    else None
  end.

(* Matches mysqlk_pkt_write chunking in src/core/mysqlk/mysqlk-wire.c:
   splits payload into 0xffffff chunks followed by one terminating < 0xffffff chunk
   (including 0xffffff -> [0xffffff; 0]). *)
Definition mysql_pkt_split_sizes (total_len : Z) : list Z :=
  if total_len <? 0 then []
  else repeat mysql_max_pkt_payload (Z.to_nat (total_len / mysql_max_pkt_payload))
       ++ [total_len mod mysql_max_pkt_payload].

(* Matches mysqlk_reasm_feed termination and total-length accumulation:
   non-final chunks must equal 0xffffff and the final chunk must be in [0, 0xffffff). *)
Fixpoint mysql_pkt_reasm_len (chunks : list Z) : option Z :=
  match chunks with
  | [] => None
  | [c] =>
    if (0 <=? c) && (c <? mysql_max_pkt_payload) then Some c else None
  | c :: rest =>
    if c =? mysql_max_pkt_payload then
      match mysql_pkt_reasm_len rest with
      | Some acc => Some (c + acc)
      | None => None
      end
    else None
  end.

(* Sum of a list of Z values. *)
Fixpoint sum_Z (xs : list Z) : Z :=
  match xs with
  | [] => 0
  | x :: rest => x + sum_Z rest
  end.

(* Matches mysqlk_decode_bin_row NULL bitmap geometry (offset 2 bits). *)
Definition mysql_null_bitmap_len (ncols : Z) : Z :=
  (ncols + 9) / 8.

Definition mysql_null_bit_byte (col : Z) : Z :=
  (col + 2) / 8.

Definition mysql_null_bit_mask (col : Z) : Z :=
  2 ^ ((col + 2) mod 8).

Definition mysql_null_is_set (bitmap : list Z) (col : Z) : bool :=
  let idx := Z.to_nat (mysql_null_bit_byte col) in
  let b := nth idx bitmap 0 in
  negb (Z.land b (mysql_null_bit_mask col) =? 0).

Fixpoint list_set_nth (xs : list Z) (idx : nat) (v : Z) : list Z :=
  match xs, idx with
  | [], _ => []
  | _ :: tl, O => v :: tl
  | hd :: tl, S k => hd :: list_set_nth tl k v
  end.

Definition mysql_null_set (bitmap : list Z) (col : Z) : list Z :=
  let idx := Z.to_nat (mysql_null_bit_byte col) in
  let b := nth idx bitmap 0 in
  list_set_nth bitmap idx (Z.lor b (mysql_null_bit_mask col)).
