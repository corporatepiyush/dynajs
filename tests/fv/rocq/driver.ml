(* Reads the vectors the C harness printed and checks each against the extracted model. Trusted: this file. *)
open Model

let rec pos_of (x : int64) : positive =
  if x = 1L then XH
  else
    let rest = pos_of (Int64.shift_right_logical x 1) in
    if Int64.logand x 1L = 0L then XO rest else XI rest

(* u reads the bits as unsigned, s as two's complement *)
let zu (x : int64) : z = if x = 0L then Z0 else Zpos (pos_of x)
let zs (x : int64) : z =
  if x = 0L then Z0 else if Int64.compare x 0L > 0 then Zpos (pos_of x) else Zneg (pos_of (Int64.neg x))

let rec i64_pos = function
  | XH -> 1L
  | XO p -> Int64.shift_left (i64_pos p) 1
  | XI p -> Int64.logor (Int64.shift_left (i64_pos p) 1) 1L
let i64 = function Z0 -> 0L | Zpos p -> i64_pos p | Zneg p -> Int64.neg (i64_pos p)

let u (s : string) : z = zu (Int64.of_string ("0u" ^ s))
let s (s : string) : z = zs (Int64.of_string s)
let w64 = u "64"

let rec nat_of_int n = if n <= 0 then O else S (nat_of_int (n - 1))

let parse_zlist (str : string) : z list =
  if str = "-" then []
  else List.map u (String.split_on_char ',' str)

let parse_szlist (str : string) : z list =
  if str = "-" then []
  else List.map s (String.split_on_char ',' str)

let kind (jitter : string) (delay : z option) =
  let j = float_of_string jitter in
  if not (j > 0.0) then JNone
  else if j >= 1.0 then JFull
  else match delay with
    | Some d -> JFrac (zs (Int64.of_float (Int64.to_float (i64 d) *. j)))
    | None -> JNone

(* true: the model gives the value C printed *)
let check (f : string list) : bool =
  match f with
  | [ "mul"; a; b; r ] -> sat_mul w64 (u a) (u b) = u r
  | [ "add"; a; b; r ] -> sat_add w64 (u a) (u b) = u r
  | [ "mul3"; a; b; c; r ] -> sat_mul3 w64 (u a) (u b) (u c) = u r
  | [ "mla"; a; b; c; r ] -> sat_mla w64 (u a) (u b) (u c) = u r
  | [ "grow"; cap; need; first; r ] -> sat_grow w64 (u cap) (u need) (u first) = u r
  | [ "snp"; o; cap; r; res ] -> snp_adv w64 (u o) (u cap) (s r) = u res
  | [ "smpp"; base; mx; attempt; jit; r ] -> smpp_backoff (u base) (u mx) (u attempt) (u jit) = u r
  | [ "jq"; attempt; base; mx; jitter; rnd; r ] ->
    let k = kind jitter (jq_delay (s attempt) (s base) (s mx)) in
    jq_backoff (s attempt) (s base) (s mx) k (u rnd) = Some (s r)
  | [ "refill"; t; burst; rate; last; now; r ] -> tb_refill (s burst) (u rate) (u last) (u now) (s t) = Some (s r)
  | [ "take"; burst; cost; t; ok; after ] -> tb_take (s burst) (s cost) (s t) = Some (ok = "1", s after)
  | [ "mlenenc_enc"; v; bytes ] -> mysql_lenenc_encode (u v) = parse_zlist bytes
  | [ "mlenenc_dec"; bytes; ok; v; consumed ] ->
    let got = mysql_lenenc_decode (parse_zlist bytes) in
    if ok = "1" then got = Some (u v, nat_of_int (int_of_string consumed)) else got = None
  | [ "mpkt_split"; total; chunks ] -> mysql_pkt_split_sizes (u total) = parse_zlist chunks
  | [ "mnull_bm"; ncols; col; bmlen; byte_idx; mask ] ->
    mysql_null_bitmap_len (u ncols) = u bmlen
    && mysql_null_bit_byte (u col) = u byte_idx
    && mysql_null_bit_mask (u col) = u mask
  | [ "glpm_enc"; comp; payload; out ] ->
    grpc_lpm_encode (u comp) (parse_zlist payload) = parse_zlist out
  | [ "glpm_dec"; bytes; max_msg; ok; comp; payload; consumed ] ->
    let got = grpc_lpm_decode (parse_zlist bytes) (u max_msg) in
    if ok = "1" then got = Some ((u comp, parse_zlist payload), nat_of_int (int_of_string consumed))
    else got = None
  | [ "gh2_hdr_enc"; len; ftype; flags; sid; out ] ->
    grpc_h2_hdr_encode (u len) (u ftype) (u flags) (u sid) = parse_zlist out
  | [ "gh2_hdr_dec"; bytes; ok; len; ftype; flags; sid ] ->
    let got = grpc_h2_hdr_decode (parse_zlist bytes) in
    if ok = "1" then got = Some (((u len, u ftype), u flags), u sid) else got = None
  | [ "gh2_win"; win; inc; ok; after ] ->
    let got = grpc_h2_window_add (s win) (u inc) in
    if ok = "1" then got = Some (s after) else got = None
  | [ "ghpack_enc"; mask; bits; v; out ] ->
    grpc_hpack_int_encode (u mask) (u bits) (u v) = parse_zlist out
  | [ "ghpack_dec"; bytes; bits; ok; v; consumed ] ->
    let got = grpc_hpack_int_decode (parse_zlist bytes) (u bits) in
    if ok = "1" then got = Some (u v, nat_of_int (int_of_string consumed)) else got = None
  | [ "gto_enc"; ms; v; unit_ch ] ->
    grpc_timeout_encode_ms (u ms) = (u v, u unit_ch)
  | [ "gto_dec"; v; unit_ch; ok; ns ] ->
    let got = grpc_timeout_decode_ns (u v) (u unit_ch) in
    if ok = "1" then got = Some (u ns) else got = None
  | [ "col_align8"; n; r ] ->
    arrow_align8 (u n) = u r
  | [ "col_bm_bytes"; n; bytes ] ->
    arrow_bitmap_bytes (u n) = u bytes
  | [ "col_bm"; n; i; bytes; byte_idx; mask ] ->
    arrow_bitmap_bytes (u n) = u bytes
    && arrow_bitmap_byte (u i) = u byte_idx
    && arrow_bitmap_mask (u i) = u mask
  | [ "col_zz_enc"; v; r ] ->
    pq_zigzag_enc64 (s v) = u r
  | [ "col_zz_dec"; x; r ] ->
    pq_zigzag_dec64 (u x) = s r
  | [ "col_varint_enc"; x; out ] ->
    pq_varint_enc (u x) = parse_zlist out
  | [ "col_varint_dec"; bytes; ok; x; consumed ] ->
    let got = pq_varint_dec (parse_zlist bytes) in
    if ok = "1" then got = Some (u x, nat_of_int (int_of_string consumed)) else got = None
  | [ "mqtt_vbi_enc"; v; out ] ->
    mqtt_vbi_encode (u v) = parse_zlist out
  | [ "mqtt_vbi_dec"; bytes; ok; v; consumed ] ->
    let got = mqtt_vbi_decode (parse_zlist bytes) in
    if ok = "1" then got = Some (u v, nat_of_int (int_of_string consumed)) else got = None
  | [ "mqtt_match"; filter; topic; matched ] ->
    mqtt_topic_match (parse_zlist filter) (parse_zlist topic) = (matched = "1")
  | [ "nats_match"; pat; subj; matched ] ->
    nats_subject_match (parse_zlist pat) (parse_zlist subj) = (matched = "1")
  | [ "otel_tp_fmt"; ver; tid; sid; flags; out ] ->
    otel_format_traceparent (u ver) (parse_zlist tid) (parse_zlist sid) (u flags) = parse_zlist out
  | [ "otel_tp_parse"; bytes; ok; ver; tid; sid; flags ] ->
    let got = otel_parse_traceparent (parse_zlist bytes) in
    if ok = "1" then
      got = Some (((u ver, parse_zlist tid), parse_zlist sid), u flags)
    else got = None
  | [ "otel_sample"; tid; thresh; sampled ] ->
    otel_sample_thresh (parse_zlist tid) (u thresh) = (sampled = "1")
  | [ "otel_hist"; val_s; bounds; bucket ] ->
    otel_hist_bucket (s val_s) (parse_szlist bounds) = nat_of_int (int_of_string bucket)
  | [ "iobuf_consume"; rpos; len; n; r'; l' ] ->
    iobuf_consume (nat_of_int (int_of_string rpos)) (nat_of_int (int_of_string len)) (nat_of_int (int_of_string n))
    = (nat_of_int (int_of_string r'), nat_of_int (int_of_string l'))
  | [ "iobuf_compact"; rpos; len; cap; r'; l'; moved ] ->
    iobuf_compact (nat_of_int (int_of_string rpos)) (nat_of_int (int_of_string len)) (nat_of_int (int_of_string cap))
    = ((nat_of_int (int_of_string r'), nat_of_int (int_of_string l')), moved = "1")
  | [ "wq_advance"; q_csv; n; rem_csv; cbs ] ->
    wq_advance (parse_zlist q_csv) (u n) = (parse_zlist rem_csv, nat_of_int (int_of_string cbs))
  | [ "gflow_credit"; win; un; bytes; win'; un'; wu ] ->
    conn_credit_rx (u win) (u un) (u bytes) = ((u win', u un'), u wu)
  | [ "gflow_drain"; cwin; cun; swin; sun; sheld; slpm; smsgs; item; next_ne;
      cwin'; cun'; swin'; sun'; sheld'; slpm'; smsgs'; wu ] ->
    grpc_drain_next_step (u cwin) (u cun) (u swin) (u sun) (u sheld) (u slpm) (u smsgs)
      (u item) (next_ne = "1")
    = (((((((u cwin', u cun'), u swin'), u sun'), u sheld'), u slpm'), u smsgs'), u wu)
  | [ "gflow_rst"; b_csv; tot; last_s; now_s; b'_csv; tot'; last'; ex ] ->
    grpc_rst_step_flat (parse_zlist b_csv) (u tot) (u last_s) (u now_s)
    = (((parse_zlist b'_csv, u tot'), u last'), ex = "1")
  | _ -> failwith ("bad vector: " ^ String.concat " " f)

let ops = [ "mul"; "add"; "mul3"; "mla"; "grow"; "snp"; "smpp"; "jq"; "refill"; "take";
            "mlenenc_enc"; "mlenenc_dec"; "mpkt_split"; "mnull_bm";
            "glpm_enc"; "glpm_dec"; "gh2_hdr_enc"; "gh2_hdr_dec"; "gh2_win";
            "ghpack_enc"; "ghpack_dec"; "gto_enc"; "gto_dec";
            "col_align8"; "col_bm_bytes"; "col_bm";
            "col_zz_enc"; "col_zz_dec"; "col_varint_enc"; "col_varint_dec";
            "mqtt_vbi_enc"; "mqtt_vbi_dec"; "mqtt_match"; "nats_match";
            "otel_tp_fmt"; "otel_tp_parse"; "otel_sample"; "otel_hist";
            "iobuf_consume"; "iobuf_compact"; "wq_advance";
            "gflow_credit"; "gflow_drain"; "gflow_rst" ]

let () =
  let count = Hashtbl.create 16 and bad = Hashtbl.create 16 in
  let get h k = try Hashtbl.find h k with Not_found -> 0 in
  let total = ref 0 and wrong = ref 0 and ended = ref false in
  let ic = open_in Sys.argv.(1) in
  (try
     while true do
       let line = input_line ic in
       match String.split_on_char ' ' line with
       | [ "end"; n ] -> ended := int_of_string n = !total
       | (op :: _) as f ->
         incr total;
         Hashtbl.replace count op (get count op + 1);
         if not (check f) then begin
           incr wrong;
           Hashtbl.replace bad op (get bad op + 1);
           if get bad op <= 3 then Printf.printf "MISMATCH %s\n" line
         end
       | [] -> ()
     done
   with End_of_file -> close_in ic);
  List.iter (fun op -> Printf.printf "op %s vectors %d mismatches %d\n" op (get count op) (get bad op)) ops;
  let empty = List.exists (fun op -> get count op = 0) ops in
  Printf.printf "differential: %d vectors, %d mismatches\n" !total !wrong;
  if not !ended || empty then (print_endline "INCOMPLETE vector file"; exit 2);
  exit (if !wrong = 0 then 0 else 1)
