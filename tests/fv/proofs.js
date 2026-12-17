const IMAP_SRCS = ["src/core/imapk/imapk-data.c", "src/core/imapk/imapk-parse.c", "src/core/mailk/mailk-line.c", "src/modules/imap/imap-set.c"];
const DS_SRCS = ["src/core/ds/ds-range-set.c"];
const IMAPK_SRCS = ["src/core/imapk/imapk-utf7.c", "src/core/imapk/imapk-parse.c", "src/core/mailk/mailk-line.c"];
const KER = "FV_KERNEL=\"core/dyn-persist.c\"";
const SLOT_STUB = {
    file: "src/core/dyn-persist.c",
    old: "static int pf_slot_ok(const uint8_t* h, uint32_t slot_size, uint32_t idx)\n{",
    new: "int fv_slot_stub(const uint8_t* h, uint32_t slot_size, uint32_t idx);\nstatic int pf_slot_ok(const uint8_t* h, uint32_t slot_size, uint32_t idx)\n{\n    return fv_slot_stub(h, slot_size, idx);\n}\n\nstatic int pf_slot_ok_real(const uint8_t* h, uint32_t slot_size, uint32_t idx)\n{",
};
const NR_BOUND_UNUSED = { file: "src/modules/imap/imap-set.c", old: "    rg = (imapk_range_t*)malloc(nr * sizeof *rg);", new: "    __CPROVER_assume(nr <= 3);\n    rg = (imapk_range_t*)malloc(nr * sizeof *rg);" };
const ARENA = ["FV_ARENA", "malloc=fv_malloc", "free=fv_free"];
const P = (name, harness, fn, unwind, srcs = [], define = []) => ({ name, harness, fn, unwind, srcs, define });
export const PROOFS = [
    P("imap_set.parse", "tests/fv/imap_set/imap_set.c", "h_parse", 8, IMAP_SRCS),
    P("imap_set.parse_cap", "tests/fv/imap_set/imap_set.c", "h_parse_cap", 10, IMAP_SRCS),
    P("imap_set.num_edge9", "tests/fv/imap_set/imap_set.c", "h_num_edge", 11, IMAP_SRCS, ["ND=9"]),
    P("imap_set.num_edge10a", "tests/fv/imap_set/imap_set.c", "h_num_edge", 12, IMAP_SRCS, ["ND=10", "PFX=6"]),
    P("imap_set.num_edge10b", "tests/fv/imap_set/imap_set.c", "h_num_edge", 12, IMAP_SRCS, ["ND=10", "PFX=8"]),
    P("imap_set.num_edge11", "tests/fv/imap_set/imap_set.c", "h_num_edge", 13, IMAP_SRCS, ["ND=11"]),
    P("imap_set.has", "tests/fv/imap_set/imap_set.c", "h_has", 4, IMAP_SRCS),
    P("imap_set.expand_edge", "tests/fv/imap_set/imap_set.c", "h_expand_edge", 12, IMAP_SRCS, ARENA),
    { ...P("imap_set.expand_a", "tests/fv/imap_set/imap_set.c", "h_expand", 8, IMAP_SRCS, [...ARENA, 'TPL="#:#"']) },
    { ...P("imap_set.expand_b", "tests/fv/imap_set/imap_set.c", "h_expand", 8, IMAP_SRCS, [...ARENA, 'TPL="#,#"']) },
    { ...P("imap_set.expand_c", "tests/fv/imap_set/imap_set.c", "h_expand", 10, IMAP_SRCS, [...ARENA, 'TPL="#:#,#"']) },
    P("imap_set.append1", "tests/fv/imap_set/imap_set.c", "h_append", 8, IMAP_SRCS, ["KK=1"]),
    P("imap_set.append2", "tests/fv/imap_set/imap_set.c", "h_append", 8, IMAP_SRCS, ["KK=2"]),
    P("codec.uvarint_round", "tests/fv/codec/codec.c", "h_uvarint_round", 12, ["src/core/dyn-codec.c"]),
    P("codec.varint_round", "tests/fv/codec/codec.c", "h_varint_round", 12, ["src/core/dyn-codec.c"]),
    P("codec.uvarint_read", "tests/fv/codec/codec.c", "h_uvarint_read", 13, ["src/core/dyn-codec.c"]),
    P("codec.b64_round", "tests/fv/codec/codec.c", "h_b64_round", 10, ["src/core/dyn-codec.c"]),
    P("codec.b64_decode", "tests/fv/codec/codec.c", "h_b64_decode", 10, ["src/core/dyn-codec.c"]),
    P("utf.utf8_len", "tests/fv/utf/utf.c", "h_utf8_len", 8, IMAPK_SRCS),
    P("utf.utf8_validate", "tests/fv/utf/utf.c", "h_utf8_validate", 8, IMAPK_SRCS),
    P("utf.utf8_next", "tests/fv/utf/utf.c", "h_utf8_next", 8, IMAPK_SRCS),
    ...[[0, 6, 6], [1, 6, 6], [2, 6, 6], [3, 6, 6], [4, 9, 9]].map(([c0, ud, d]) => ({ ...P(`utf.mutf7_round_${c0}`, "tests/fv/utf/utf.c", "h_mutf7_round", 6, IMAPK_SRCS, ["NCP=1", `C0=${c0}`]), ob: 13, unwindset: `h_mutf7_round.0:9,imapk_mutf7_decode.0:${d},imapk_mutf7_decode.1:${d},mailk_utf8_len.0:5` })),
    { ...P("utf.mutf7_decode4", "tests/fv/utf/utf.c", "h_mutf7_decode", 6, IMAPK_SRCS, ["ND=4"]), ob: 13 },
    { ...P("utf.mutf7_decode5r", "tests/fv/utf/utf.c", "h_mutf7_decode", 6, IMAPK_SRCS, ["ND=5", "RESTRICT=1"]), ob: 13 },
    P("rset.ops2", "tests/fv/rset/rset.c", "h_ops", 5, DS_SRCS, ["OPS=2", "CELLS=3"]),
    P("rset.ops3", "tests/fv/rset/rset.c", "h_ops", 6, DS_SRCS, ["OPS=3", "CELLS=3"]),
    P("rset.queries", "tests/fv/rset/rset.c", "h_queries", 7, DS_SRCS, ["CELLS=3"]),
    P("rset.complement", "tests/fv/rset/rset.c", "h_complement", 6, DS_SRCS, ["CELLS=3", "ADDS=1"]),
    P("persist.slot_ok0", "tests/fv/persist/persist.c", "h_slot_ok", 170, [], [KER, "NS=0"]),
    P("persist.slot_ok2", "tests/fv/persist/persist.c", "h_slot_ok", 250, [], [KER, "NS=2"]),
    P("persist.encode_ok0", "tests/fv/persist/persist.c", "h_encode_ok", 170, [], [KER, "NS=0"]),
    P("persist.encode_ok2", "tests/fv/persist/persist.c", "h_encode_ok", 250, [], [KER, "NS=2"]),
    { ...P("persist.parse256n1", "tests/fv/persist/persist.c", "h_parse", 10, [], [KER, "NSV=1", "ELEM=8"]), patch: [SLOT_STUB], unwindset: "h_parse.0:577,dyn_crc32c.0:61,pf_parse.0:62,pf_parse.1:4,pf_parse.2:10,pf_parse.3:4" },
    { ...P("persist.parse256n1e3", "tests/fv/persist/persist.c", "h_parse", 10, [], [KER, "NSV=1", "ELEM=3"]), patch: [SLOT_STUB], unwindset: "h_parse.0:577,dyn_crc32c.0:61,pf_parse.0:62,pf_parse.1:4,pf_parse.2:10,pf_parse.3:4" },
    { ...P("persist.parse192", "tests/fv/persist/persist.c", "h_parse", 10, [], [KER, "SLOT=192u", "NSV=0"]), patch: [SLOT_STUB], unwindset: "h_parse.0:449,dyn_crc32c.0:61,pf_parse.0:62,pf_parse.1:4,pf_parse.2:10,pf_parse.3:4" },
];
const M = (id, proof, file, old, nw) => ({ id, proof, file, old, new: nw });
const DATA = "src/core/imapk/imapk-data.c", ISET = "src/modules/imap/imap-set.c", COD = "src/core/dyn-codec.c", SCAL = "src/core/simdk/simdk-scalar.c";
const MAIL = "src/core/mailk/mailk-line.c", U7 = "src/core/imapk/imapk-utf7.c", STEP = "src/core/dyn-utf8step.h", RS = "src/core/ds/ds-range-set.c", PER = "src/core/dyn-persist.c";
export const MUTANTS = [
    M("imap_u32_max_plus1", "imap_set.num_edge10b", DATA, "x > 4294967295u", "x > 4294967296u"),
    M("imap_leading_zero", "imap_set.num_edge9", DATA, "s[i] < '1' || s[i] > '9'", "s[i] < '0' || s[i] > '9'"),
    M("imap_has_wrong_bound", "imap_set.has", DATA, "(b < a && b <= x && x <= a)", "(b < a && b < x && x <= a)"),
    M("imap_expand_cap_off_by_one", "imap_set.expand_a", ISET, "if (total > cap) {", "if (total >= cap) {"),
    M("imap_append_cap_off_by_one", "imap_set.append2", ISET, "*n > cap - k", "*n >= cap - k"),
    M("imap_parse_cap_count", "imap_set.parse_cap", DATA, "if (cnt < cap) {", "if (cnt <= cap) {"),
    M("codec_uvarint_overflow_byte", "codec.uvarint_read", COD, "i == DYN_CODEC_VARINT_MAX - 1 && b > 1", "i == DYN_CODEC_VARINT_MAX - 1 && b > 2"),
    M("codec_zigzag_shift", "codec.varint_round", COD, "(uint64_t)x << 1;", "(uint64_t)x << 2;"),
    M("codec_b64_alphabet_entry", "codec.b64_round", SCAL, "0123456789+/\";", "0123456789+-\";"),
    M("codec_b64_encode_mask", "codec.b64_round", SCAL, "dst[o++] = E[(x >> 12) & 0x3F];\n        dst[o++] = E[(x >> 6) & 0x3F];\n        dst[o++] = E[x & 0x3F];\n    }\n    if (n - i == 1)", "dst[o++] = E[(x >> 12) & 0x3E];\n        dst[o++] = E[(x >> 6) & 0x3F];\n        dst[o++] = E[x & 0x3F];\n    }\n    if (n - i == 1)"),
    M("utf8_overlong_lead", "utf.utf8_len", MAIL, "p[0] >= 0xC2 && p[0] <= 0xDF", "p[0] >= 0xC0 && p[0] <= 0xDF"),
    M("utf8_surrogate_upper", "utf.utf8_len", MAIL, "cp >= 0xD800 && cp <= 0xDFFF", "cp >= 0xD800 && cp <= 0xDFFE"),
    M("utf8_step_surrogate_range", "utf.utf8_next", STEP, "hi = 0x9F;", "hi = 0xA0;"),
    M("utf8_validate_overlong3", "utf.utf8_validate", SCAL, "        if (len == 3 && cp < 0x800)\n            return i;\n        if (len == 4 && cp < 0x10000)\n            return i;\n        if (cp > 0x10FFFF)", "        if (len == 3 && cp < 0x7FF)\n            return i;\n        if (len == 4 && cp < 0x10000)\n            return i;\n        if (cp > 0x10FFFF)"),
    M("mutf7_surrogate_shift", "utf.mutf7_round_4", U7, "(cp - 0x10000) >> 10)", "(cp - 0x10000) >> 11)"),
    M("mutf7_amp_escape", "utf.mutf7_round_0", U7, "if (cp == '&')", "if (cp == '%')"),
    M("mutf7_b64_table", "utf.mutf7_round_3", U7, "0123456789+,\";", "0123456789+/\";"),
    M("mutf7_decode_accepts_ascii", "utf.mutf7_decode5r", U7, "else if (!un || (un >= 0x20 && un <= 0x7e))", "else if (!un)"),
    M("rset_add_touching", "rset.ops2", RS, "DS_RS(s, j)->lo <= merged.hi", "DS_RS(s, j)->lo < merged.hi"),
    M("rset_remove_tail", "rset.ops2", RS, "if (DS_RS(s, j - 1)->hi > hi) {", "if (DS_RS(s, j - 1)->hi >= hi) {"),
    M("rset_contains_open_start", "rset.ops2", RS, "return i < s->g.len && DS_RS(s, i)->lo <= x;", "return i < s->g.len && DS_RS(s, i)->lo < x;"),
    M("persist_crc_short", "persist.slot_ok2", PER, "got = dyn_crc32c(cp, hlen);", "got = dyn_crc32c(cp, hlen - 1);"),
    M("persist_tie_newest", "persist.parse192", PER, "ld64(h + so + 56) > best_gen", "ld64(h + so + 56) >= best_gen"),
    M("persist_base_end_unchecked", "persist.parse192", PER, "|| out->base_end > out->file_size)", ")"),
    M("persist_slot_index_unchecked", "persist.encode_ok0", PER, "|| ld32(h + 132) != idx)", ")"),
    M("persist_section_len_bound", "persist.parse256n1", PER, "len > out->file_size - off ||", "len > out->file_size - off + 1 ||"),
];
export const TLA = [
    { name: "persist_ab" },
    { name: "io_pool" },
    { name: "EventSource" },
    { name: "SQLiteAsync" },
    { name: "MCPSession" },
    { name: "Fixpoint" },
    { name: "BundleFormat" },
    { name: "TarStream" },
];
const TM = (id, spec, old, nw) => ({ id, spec, old, new: nw });
export const TLA_MUTANTS = [
    TM("tla_persist_header_before_data", "persist_ab", 'pc\' = "sync1"', 'pc\' = "wslot"'),
    TM("tla_persist_overwrite_current", "persist_ab", "slotVol' = [idx |-> 1 - cur, gen |-> Gen]", "slotVol' = [idx |-> cur, gen |-> Gen]"),
    TM("tla_persist_recover_oldest", "persist_ab", "sl[i].gen > sl[k].gen \\/", "sl[i].gen < sl[k].gen \\/"),
    TM("tla_pool_lost_wakeup", "io_pool", 'IF parkWord # we[w] THEN "leave" ELSE "parked"', '"parked"'),
    TM("tla_pool_stop_no_wake", "io_pool", 'wpc\' = [w \\in Workers |-> IF wpc[w] = "parked" THEN "leave" ELSE wpc[w]]', "wpc' = wpc"),
    TM("tla_pool_double_take", "io_pool", "/\\ queue' = Tail(queue)", "/\\ queue' = queue"),
    TM("tla_tar_zero_after_meta", "TarStream", "IF hasMeta THEN", "IF FALSE THEN"),
    TM("tla_tar_trunc_accept", "TarStream", "/\\ state' = \"ERROR\"\n    /\\ activeEntry' = FALSE\n    /\\ bodyDone' = TRUE\n    /\\ UNCHANGED <<hdrLen, curSize, rem, padRem, hdrValid, hasMeta, emitted>>", "/\\ state' = \"EOF\"\n    /\\ activeEntry' = FALSE\n    /\\ bodyDone' = TRUE\n    /\\ UNCHANGED <<hdrLen, curSize, rem, padRem, hdrValid, hasMeta, emitted>>"),
    TM("tla_tar_skip_pad", "TarStream", "/\\ bodyDone' = TRUE\n                  /\\ state' = IF padRem > 0 THEN \"PAD\" ELSE \"HEADER\"", "/\\ bodyDone' = TRUE\n                  /\\ state' = \"HEADER\""),
];

// Rocq mutants (tools/fv.js --rocq --mutants). at = where the run must turn red; "diff" means the C was faulted and must mismatch.
const RM = (id, at, f, old, nw) => ({ id, at, file: f, old, new: nw });
const AP = (id, at, f, append) => ({ id, at, file: f, append });
const SATH = "src/core/dyn-sat.h", TBH = "src/core/dyn-tokbucket.h", SMPP = "src/core/smppk/smppk-win.c", JQ = "src/core/jobqk/jobqk-store.c";
export const ROCQ_MUTANTS = [
    RM("rq_model_mul_bound", "compile:SatProofs.v", "SatModel.v", "let r := uwrap w (a * b) in\n  if (2 ^ w <=? a * b) || (sat_max w <? r)", "let r := uwrap w (a * b) in\n  if (2 ^ w <=? a * b) || (sat_max w + 1 <? r)"),
    RM("rq_model_grow_first", "compile:SatProofs.v", "SatModel.v", "(if first <? sat_max w then first else sat_max w)", "first"),
    RM("rq_model_snp_room", "compile:SatProofs.v", "SatModel.v", "<? uwrap w r then room", "<? uwrap w r then cap"),
    RM("rq_model_smpp_double", "compile:BackoffProofs.v", "BackoffModel.v", "(if max / 2 <? d then max else u64 (d * 2)) max", "(u64 (d * 2)) max"),
    RM("rq_model_smpp_wrap", "compile:BackoffProofs.v", "BackoffModel.v", "u64 (u64 (h + u64 ((h / 1000) * j)) + u64 ((h mod 1000) * j) / 1000).", "u64 (h + u64 (h * j) / 1000)."),
    RM("rq_model_jq_double", "compile:BackoffProofs.v", "BackoffModel.v", "if max / 2 <? d then Some max", "if max <? d then Some max"),
    RM("rq_model_tb_cap", "compile:BucketProofs.v", "BucketModel.v", "+ 2) in", "+ 0) in"),
    RM("rq_model_tb_take", "compile:BucketProofs.v", "BucketModel.v", "if tokens <? c then", "if tokens + 1 <? c then"),
    RM("rq_claim_rate", "compile:BucketProofs.v", "BucketProofs.v", "got <= burst + rate * (last s' - last s).", "got <= rate * (last s' - last s)."),
    AP("rq_guard_admitted", "scan", "SatProofs.v", "\nTheorem fv_bad : 0 = 1.\nAdmitted.\n"),
    AP("rq_guard_axiom", "scan", "SatProofs.v", "\nAxiom fv_ax : False.\n"),
    AP("rq_guard_parameter", "scan", "BucketModel.v", "\nParameter fv_p : nat.\n"),
    AP("rq_guard_hypothesis", "scan", "SatProofs.v", "\nHypothesis fv_h : False.\n"),
    AP("rq_guard_stdlib_axiom", "audit", "SatProofs.v", "\nFrom Stdlib Require Import Classical.\nTheorem fv_lem : forall P : Prop, P \\/ ~ P.\nProof. exact classic. Qed.\n"),
    RM("rq_c_mul_bound", "diff", SATH, "__builtin_mul_overflow(a, b, &r) || r > DYN_SAT_MAX ?", "__builtin_mul_overflow(a, b, &r) || r > DYN_SAT_MAX + 1 ?"),
    RM("rq_c_add_bound", "diff", SATH, "__builtin_add_overflow(a, b, &r) || r > DYN_SAT_MAX ?", "__builtin_add_overflow(a, b, &r) || r > DYN_SAT_MAX + 1 ?"),
    RM("rq_c_grow_first", "diff", SATH, "first < DYN_SAT_MAX ? first : DYN_SAT_MAX;", "first;"),
    RM("rq_c_grow_short", "diff", SATH, "while (n < need && n < DYN_SAT_MAX)", "while (n + 1 < need && n < DYN_SAT_MAX)"),
    RM("rq_c_snp_room", "diff", SATH, "(size_t)r > room - o ? room", "(size_t)r > room - o + 1 ? room"),
    RM("rq_c_smpp_wrap", "diff", SMPP, "return h + h / 1000u * j + h % 1000u * j / 1000u;", "return h + h * j / 1000u;"),
    RM("rq_c_smpp_count", "diff", SMPP, "i < attempt && d < max_ms", "i <= attempt && d < max_ms"),
    RM("rq_c_jq_count", "diff", JQ, "i < attempt && d < max;", "i <= attempt && d < max;"),
    RM("rq_c_jq_span", "diff", JQ, "rnd % ((uint64_t)span + 1)", "rnd % ((uint64_t)span | 1)"),
    RM("rq_c_tb_cap", "diff", TBH, "(uint64_t)(burst / rate) + 2;", "(uint64_t)(burst / rate) + 0;"),
    RM("rq_c_tb_clamp", "diff", TBH, "if (tokens > burst)", "if (tokens > burst + 1)"),
    RM("rq_c_tb_take", "diff", TBH, "*tokens < cost * DYN_TB_SCALE)", "*tokens <= cost * DYN_TB_SCALE)"),
];
