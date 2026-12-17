(* Executable pure Rocq model of MQTT Variable Byte Integers & topic wildcard matching
   (src/core/mqttk/mqttk-wire.c) and NATS subject wildcard matching
   (src/core/natsk/natsk-wire.c). *)
From Stdlib Require Import ZArith List Bool.
Import ListNotations.
Open Scope Z_scope.

(* --- MQTT Variable Byte Integer (0..268435455, 1..4 bytes) --- *)

Fixpoint mqtt_vbi_enc_go (fuel : nat) (v : Z) : list Z :=
  match fuel with
  | O => [v mod 128]
  | S k =>
    if v <? 128 then [v]
    else (128 + (v mod 128)) :: mqtt_vbi_enc_go k (v / 128)
  end.

Definition mqtt_vbi_encode (v : Z) : list Z :=
  mqtt_vbi_enc_go 3%nat v.

Fixpoint mqtt_vbi_dec_go (bs : list Z) (acc : Z) (shift : Z) (idx : nat)
  : option (Z * nat) :=
  match bs with
  | [] => None
  | b :: rest =>
    if 4 <=? Z.of_nat idx then None
    else
      let chunk := b mod 128 in
      let acc' := acc + chunk * (2 ^ shift) in
      let consumed' := S idx in
      if b <? 128 then
        if (0 <? Z.of_nat idx) && (b =? 0) then None
        else Some (acc', consumed')
      else
        mqtt_vbi_dec_go rest acc' (shift + 7) consumed'
  end.

Definition mqtt_vbi_decode (bs : list Z) : option (Z * nat) :=
  mqtt_vbi_dec_go bs 0 0 0%nat.

(* --- Shared byte-list helpers --- *)

Fixpoint zlist_eqb (a b : list Z) : bool :=
  match a, b with
  | [], [] => true
  | x :: xs, y :: ys => (x =? y) && zlist_eqb xs ys
  | _, _ => false
  end.

Fixpoint split_char (sep : Z) (s : list Z) : list (list Z) :=
  match s with
  | [] => [[]]
  | c :: rest =>
    if c =? sep then [] :: split_char sep rest
    else
      match split_char sep rest with
      | [] => [[c]]
      | hd :: tl => (c :: hd) :: tl
      end
  end.

(* --- MQTT Topic Wildcard Matching (MQTT section 4.7) --- *)

Definition mqtt_topic_name_valid (s : list Z) : bool :=
  match s with
  | [] => false
  | _ :: _ =>
    (Z.of_nat (length s) <=? 65535) &&
    forallb (fun c => negb ((c =? 0) || (c =? 43) || (c =? 35))) s
  end.

Fixpoint mqtt_filter_levels_valid (lvls : list (list Z)) : bool :=
  match lvls with
  | [] => true
  | [lvl] =>
    zlist_eqb lvl [35] || zlist_eqb lvl [43] ||
    forallb (fun c => negb ((c =? 0) || (c =? 43) || (c =? 35))) lvl
  | lvl :: rest =>
    (zlist_eqb lvl [43] ||
     forallb (fun c => negb ((c =? 0) || (c =? 43) || (c =? 35))) lvl) &&
    mqtt_filter_levels_valid rest
  end.

Definition mqtt_topic_filter_valid (s : list Z) : bool :=
  match s with
  | [] => false
  | _ :: _ =>
    (Z.of_nat (length s) <=? 65535) &&
    mqtt_filter_levels_valid (split_char 47 s)
  end.

Fixpoint mqtt_topic_match_levels (fl tl : list (list Z)) : bool :=
  match fl with
  | [] =>
    match tl with
    | [] => true
    | _ :: _ => false
    end
  | f :: frest =>
    if zlist_eqb f [35] then true
    else
      match tl with
      | [] => false
      | t :: trest =>
        if zlist_eqb f [43] then mqtt_topic_match_levels frest trest
        else if zlist_eqb f t then mqtt_topic_match_levels frest trest
        else false
      end
  end.

Definition mqtt_topic_match (filter topic : list Z) : bool :=
  match filter, topic with
  | [], _ => false
  | _, [] => false
  | f0 :: _, t0 :: _ =>
    if (t0 =? 36) && ((f0 =? 35) || (f0 =? 43)) then false
    else if mqtt_topic_filter_valid filter && mqtt_topic_name_valid topic then
      mqtt_topic_match_levels (split_char 47 filter) (split_char 47 topic)
    else false
  end.

(* --- NATS Subject Wildcard Matching --- *)

Definition nats_is_ws_or_nul (c : Z) : bool :=
  (c =? 0) || (c =? 32) || (c =? 9) || (c =? 13) || (c =? 10) || (c =? 11) || (c =? 12).

Definition nats_tok_literal_valid (tok : list Z) : bool :=
  match tok with
  | [] => false
  | _ :: _ =>
    forallb (fun c => negb (nats_is_ws_or_nul c || (c =? 42) || (c =? 62))) tok
  end.

Fixpoint nats_pattern_tokens_valid (toks : list (list Z)) : bool :=
  match toks with
  | [] => false
  | [tok] =>
    zlist_eqb tok [62] || zlist_eqb tok [42] || nats_tok_literal_valid tok
  | tok :: rest =>
    (zlist_eqb tok [42] || nats_tok_literal_valid tok) &&
    nats_pattern_tokens_valid rest
  end.

Definition nats_subject_valid (s : list Z) : bool :=
  match s with
  | [] => false
  | _ :: _ => forallb nats_tok_literal_valid (split_char 46 s)
  end.

Definition nats_pattern_valid (s : list Z) : bool :=
  match s with
  | [] => false
  | _ :: _ => nats_pattern_tokens_valid (split_char 46 s)
  end.

Fixpoint nats_subject_match_tokens (pt st : list (list Z)) : bool :=
  match pt, st with
  | [], [] => true
  | [], _ :: _ => false
  | _ :: _, [] => false
  | [p], _ :: _ =>
    if zlist_eqb p [62] then true
    else
      match st with
      | [s] => zlist_eqb p [42] || zlist_eqb p s
      | _ => false
      end
  | p :: prest, s :: srest =>
    if zlist_eqb p [42] then nats_subject_match_tokens prest srest
    else if zlist_eqb p s then nats_subject_match_tokens prest srest
    else false
  end.

Definition nats_subject_match (pat subj : list Z) : bool :=
  if nats_pattern_valid pat && nats_subject_valid subj then
    nats_subject_match_tokens (split_char 46 pat) (split_char 46 subj)
  else false.
