(* Executable pure Rocq model of Arrow alignment and validity bitmaps
   (src/core/arrowk/arrowk-table.c) and Parquet Thrift Compact zigzag,
   ULEB128 varint, and row-group ceiling count (src/core/parquetk/parquetk-thrift.c). *)
From Stdlib Require Import ZArith List Bool.
Import ListNotations.
Open Scope Z_scope.

(* --- Arrow alignment & validity bitmap (src/core/arrowk/arrowk-table.c) --- *)

Definition arrow_align8 (n : Z) : Z :=
  ((n + 7) / 8) * 8.

Definition arrow_bitmap_bytes (n : Z) : Z :=
  (n + 7) / 8.

Definition arrow_bitmap_byte (i : Z) : Z :=
  i / 8.

Definition arrow_bitmap_mask (i : Z) : Z :=
  2 ^ (i mod 8).

(* --- Parquet Thrift Compact ZigZag & ULEB128 varint (src/core/parquetk/parquetk-thrift.c) --- *)

Definition pq_zigzag_enc64 (v : Z) : Z :=
  if v <? 0 then -2 * v - 1 else 2 * v.

Definition pq_zigzag_dec64 (u : Z) : Z :=
  if (u mod 2) =? 0 then u / 2 else -(u / 2) - 1.

Fixpoint pq_varint_enc_go (fuel : nat) (u : Z) : list Z :=
  match fuel with
  | O => [u mod 128]
  | S k =>
    if u <? 128 then [u]
    else (128 + (u mod 128)) :: pq_varint_enc_go k (u / 128)
  end.

Definition pq_varint_enc (u : Z) : list Z :=
  pq_varint_enc_go 9%nat u.

Fixpoint pq_varint_dec_go (bs : list Z) (acc : Z) (shift : Z) (consumed : nat)
  : option (Z * nat) :=
  match bs with
  | [] => None
  | b :: rest =>
    if (64 <=? shift) || ((shift =? 63) && (1 <? b)) then None
    else
      let chunk := b mod 128 in
      let acc' := acc + chunk * (2 ^ shift) in
      let consumed' := S consumed in
      if b <? 128 then Some (acc', consumed')
      else pq_varint_dec_go rest acc' (shift + 7) consumed'
  end.

Definition pq_varint_dec (bs : list Z) : option (Z * nat) :=
  pq_varint_dec_go bs 0 0 0%nat.

(* --- Parquet row-group ceiling count --- *)

Definition pq_rg_count (nrows rg_size : Z) : Z :=
  if nrows <=? 0 then 0 else (nrows - 1) / rg_size + 1.
