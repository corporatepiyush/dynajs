// tests/nlp/gen-hf-fixtures.js -- regenerates tests/nlp/fixtures/hf-synth-cases.json and hf-real-cases.json (committed reference outputs for tests/nlp/test_nlp_hf.js).
//
//     node tests/nlp/gen-hf-fixtures.js            (needs node >= 26: its String.prototype.normalize / toLowerCase / \p{..} run Unicode 17.0.0, as dyna:nlp)
//
// Provenance: the reference below is an independent JavaScript transcription of the HuggingFace tokenizers 0.21.0 sources read on 2026-12-01
// (normalizers/bert.rs, pre_tokenizers/bert.rs + metaspace.rs, models/wordpiece/mod.rs, models/unigram/model.rs encode_optimized + tokenize); it shares no code with src/core/textk.
// Offsets are UTF-16 code unit offsets of the input string. Normalization and lowercasing use node's engine, i.e. a third implementation.
// The real-model file (hf-real-cases.json) is built from the cached files listed in tests/nlp/test_nlp_hf.js (sha256 pinned) under DYNA_UGC/hf (default ./.agent-work/ugc/hf); they are never committed.
// Known deviation of every reference here: HuggingFace's unicode_categories crate has older Unicode data for the control-character test than this reference (Unicode 17).
"use strict";
const fs = require("node:fs");
const crypto = require("node:crypto");
const path = require("node:path");

const UGC = process.env.DYNA_UGC || path.join(process.cwd(), ".agent-work/ugc");
const HF = path.join(UGC, "hf");
const sha = (b) => crypto.createHash("sha256").update(b).digest("hex");

let seed = 0x9e3779b9;
function rnd(n) {
    seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0;
    return seed % n;
}
const pick = (a) => a[rnd(a.length)];

const isWs = (c) => c === "\t" || c === "\n" || c === "\r" || /^\p{White_Space}$/u.test(c);
const isControl = (c) => c !== "\t" && c !== "\n" && c !== "\r" && /^\p{C}$/u.test(c);
const isPunct = (c) => /^[!-/:-@[-`{-~]$/.test(c) || /^\p{P}$/u.test(c);
const isChinese = (c) => {
    const x = c.codePointAt(0);
    return (x >= 0x4e00 && x <= 0x9fff) || (x >= 0x3400 && x <= 0x4dbf) || (x >= 0x20000 && x <= 0x2a6df) || (x >= 0x2a700 && x <= 0x2b73f) ||
        (x >= 0x2b740 && x <= 0x2b81f) || (x >= 0x2b920 && x <= 0x2ceaf) || (x >= 0xf900 && x <= 0xfaff) || (x >= 0x2f800 && x <= 0x2fa1f);
};

function items(text) {
    const out = [];
    let i = 0;
    for (const ch of text) {
        out.push({ ch, s: i, e: i + ch.length });
        i += ch.length;
    }
    return out;
}

function bertNormalize(text, o) {
    let it = items(text);
    if (o.clean) it = it.filter((x) => !(x.ch === "\0" || x.ch === "�" || isControl(x.ch))).map((x) => ({ ...x, ch: isWs(x.ch) ? " " : x.ch }));
    if (o.chinese) it = it.flatMap((x) => isChinese(x.ch) ? [{ ...x, ch: " " }, x, { ...x, ch: " " }] : [x]);
    if (o.strip) {
        const whole = it.map((x) => x.ch).join("").normalize("NFD").replace(/\p{Mn}/gu, "");
        it = it.flatMap((x) => [...x.ch.normalize("NFD")].filter((c) => !/^\p{Mn}$/u.test(c)).map((c) => ({ ...x, ch: c })));
        if (it.map((x) => x.ch).join("") !== whole) throw new Error("corpus has a mark that needs cross-character reordering: " + JSON.stringify(text));
    }
    if (o.lower) it = it.flatMap((x) => [...x.ch.toLowerCase()].map((c) => ({ ...x, ch: c })));
    return it;
}

function bertWords(it) {
    const words = [];
    let cur = [];
    const flush = () => { if (cur.length) words.push(cur); cur = []; };
    for (const x of it) {
        if (isWs(x.ch)) flush();
        else if (isPunct(x.ch)) { flush(); words.push([x]); }
        else cur.push(x);
    }
    flush();
    return words;
}

function wordpiece(word, vocab, unk, prefix, maxChars) {
    const chars = word.map((x) => x.ch);
    const whole = [word[0].s, word[word.length - 1].e];
    if (chars.length > maxChars) return [[vocab.get(unk), ...whole]];
    const out = [];
    let start = 0;
    while (start < chars.length) {
        let end = chars.length, hit = null;
        while (start < end) {
            let sub = chars.slice(start, end).join("");
            if (start > 0) sub = prefix + sub;
            if (vocab.has(sub)) { hit = [vocab.get(sub), word[start].s, word[end - 1].e]; break; }
            end--;
        }
        if (!hit) return [[vocab.get(unk), ...whole]];
        out.push(hit);
        start = end;
    }
    return out;
}

function bertEncode(spec, text) {
    const vocab = new Map(Object.entries(spec.model.vocab));
    const nz = spec.normalizer;
    const strip = nz.strip_accents === null ? nz.lowercase : nz.strip_accents;
    const it = bertNormalize(text, { clean: nz.clean_text, chinese: nz.handle_chinese_chars, strip, lower: nz.lowercase });
    const toks = [];
    for (const w of bertWords(it)) toks.push(...wordpiece(w, vocab, spec.model.unk_token, spec.model.continuing_subword_prefix, spec.model.max_input_chars_per_word));
    return toks;
}

function metaspacePieces(it, scheme) {
    const pieces = [];
    let cur = [];
    const flush = () => { if (cur.length) pieces.push(cur); cur = []; };
    for (const x of it) { if (isWs(x.ch)) flush(); else cur.push(x); }
    flush();
    const out = [];
    for (const [pi, p] of pieces.entries()) {
        let q = p.map((x) => (x.ch === " " ? { ...x, ch: "▁" } : x));
        if (scheme === "always" || (scheme === "first" && p[0].s === 0 && pi === 0)) {
            if (q[0].ch !== "▁") q = [{ ...q[0], ch: "▁" }, ...q];
        }
        let cur2 = [];
        for (const x of q) {
            if (x.ch === "▁" && cur2.length) { out.push(cur2); cur2 = []; }
            cur2.push(x);
        }
        if (cur2.length) out.push(cur2);
    }
    return out;
}

const uniCache = new WeakMap();
function uniInfo(spec) {
    let c = uniCache.get(spec);
    if (!c) {
        const vocab = spec.model.vocab;
        const tokenToId = new Map();
        vocab.forEach(([t], i) => tokenToId.set(t, i));
        let minScore = Infinity, maxLen = 0;
        for (const v of vocab) { if (v[1] < minScore) minScore = v[1]; maxLen = Math.max(maxLen, Buffer.byteLength(v[0])); }
        c = { tokenToId, minScore, maxLen };
        uniCache.set(spec, c);
    }
    return c;
}

function unigramPiece(spec, piece) {
    const vocab = spec.model.vocab;
    const { tokenToId, minScore, maxLen } = uniInfo(spec);
    const unkScore = minScore - 10;
    const unk = spec.model.unk_id;
    const bytes = Buffer.from(piece.map((x) => x.ch).join(""));
    const charStart = [];
    let b = 0;
    for (const x of piece) { charStart.push(b); b += Buffer.byteLength(x.ch); }
    charStart.push(b);
    const size = bytes.length;
    const best = Array.from({ length: size + 1 }, () => ({ id: 0, score: 0, starts: null }));
    const isStart = new Set(charStart);
    let pos = 0;
    const trieMatches = (from) => {
        const res = [];
        const ci0 = charStart.indexOf(from);
        for (let ci = ci0; ci < piece.length; ci++) {
            const len = charStart[ci + 1] - from;
            if (len > maxLen) break;
            const str = piece.slice(ci0, ci + 1).map((x) => x.ch).join("");
            if (tokenToId.has(str)) res.push([len, tokenToId.get(str)]);
        }
        return res;
    };
    while (pos < size) {
        const ci = charStart.indexOf(pos);
        const mblen = charStart[ci + 1] - pos;
        const here = best[pos].score;
        let single = false;
        for (const [len, id] of trieMatches(pos)) {
            const target = best[pos + len];
            const cand = vocab[id][1] + here;
            if (target.starts === null || cand > target.score) { target.score = cand; target.starts = pos; target.id = id; }
            if (len === mblen) single = true;
        }
        if (!single) {
            const target = best[pos + mblen];
            const cand = unkScore + here;
            if (target.starts === null || cand > target.score) { target.score = cand; target.starts = pos; target.id = unk; }
        }
        pos += mblen;
    }
    const strs = [];
    let endsAt = size, run = [];
    while (endsAt > 0) {
        const node = best[endsAt];
        if (spec.model.unk_id !== null && node.id === unk) run.push([node.starts, endsAt]);
        else {
            if (run.length) { strs.push([run[run.length - 1][0], run[0][1]]); run = []; }
            strs.push([node.starts, endsAt]);
        }
        endsAt = node.starts;
    }
    if (run.length) strs.push([run[run.length - 1][0], run[0][1]]);
    strs.reverse();
    const out = [];
    for (const [s, e] of strs) {
        const str = bytes.subarray(s, e).toString();
        const ci0 = charStart.indexOf(s), ci1 = charStart.indexOf(e);
        const os = piece[ci0].s, oe = piece[ci1 - 1].e;
        if (tokenToId.has(str)) { out.push([tokenToId.get(str), os, oe]); continue; }
        if (spec.model.byte_fallback) {
            const ids = [...bytes.subarray(s, e)].map((x) => tokenToId.get("<0x" + x.toString(16).toUpperCase().padStart(2, "0") + ">"));
            if (ids.every((x) => x !== undefined)) { for (const id of ids) out.push([id, os, oe]); continue; }
        }
        out.push([unk, os, oe]);
    }
    return out;
}

function unigramEncode(spec, text, normalizerForm, scheme) {
    let it = items(text);
    if (normalizerForm) {
        const whole = text.normalize(normalizerForm);
        const per = it.flatMap((x) => [...x.ch.normalize(normalizerForm)].map((c) => ({ ...x, ch: c })));
        if (per.map((x) => x.ch).join("") !== whole) return null;
        it = per;
    }
    const toks = [];
    for (const p of metaspacePieces(it, scheme)) toks.push(...unigramPiece(spec, p));
    return toks;
}

function post(spec, toks, add) {
    if (!add) return toks;
    const pre = [], suf = [];
    const single = spec.post_processor.single;
    let seen = false;
    for (const e of single) {
        if (e.Sequence) seen = true;
        else (seen ? suf : pre).push([spec.post_processor.special_tokens[e.SpecialToken.id].ids[0], 0, 0]);
    }
    return [...pre, ...toks, ...suf];
}

const corpusWords = ["\u9fff", "\u3400", "\u4dbf", "\u{20000}", "\u{2a6df}", "\u{2b920}", "\u{2ceaf}", "\u{2f800}", "\u{2fa1f}", "\uf900", "\ufaff", "\u00a1", "\u00a7", "\u3001", "\u3002", "\u2026", "\u2014", "\u00ab", "\u00bb", "\u201c", "\u201d", "\uff08", "\uff09", "\u061f", "a\u0085b", "x\u0080y\u009fz", "a\u007fb", "hello", "world", "Hello", "WORLD", "unaffable", "tokenization", "café", "naïve", "ÉCOLE", "Straße", "İstanbul", "ǅ", "ﬁne", "x²", "Å", "é", "ậ",
    "北京", "東京都", "한국어", "ㅎㅏㄴ", "😀", "👍🏽", "don't", "it's", "3.14", "a-b_c", "foo.bar", " ", "　", "​", "﻿", "\u0000", "\u0007", "\u0085", "ǆ",
    "supercalifragilisticexpialidocious", "a".repeat(120), "ÀÉÎÕÜ", "ǈ", "ʼn", "ΑΣ", "ς", "ı", "I", "i̇", "Ὀ", "ῼ", "ﷲ", "😀", "x́̂̃y"];
const seps = [" ", " ", " ", "  ", "\n", "\t", ",", ", ", ". ", "!", "?", " - ", "(", ")", " ", ""];
function sentence() {
    const n = 1 + rnd(8);
    let s = "";
    for (let i = 0; i < n; i++) s += pick(corpusWords) + pick(seps);
    return s;
}

function jsonStr(o) { return JSON.stringify(o); }

function makeBert(extraVocab) {
    const vocab = {};
    let id = 0;
    for (const t of ["[PAD]", "[UNK]", "[CLS]", "[SEP]", "[MASK]"]) vocab[t] = id++;
    for (const c of "abcdefghijklmnopqrstuvwxyz0123456789") { vocab[c] = id++; vocab["##" + c] = id++; }
    for (const c of ".,!?-_()'\"[]<>:;/\\") vocab[c] = id++;
    for (const t of ["hello", "world", "un", "##aff", "##able", "token", "##ization", "cafe", "naive", "ecole", "strasse", "istanbul", "北", "京", "東", "都", "ㅎ", "ㅏ", "ㄴ", "##ㅏ", "##ㄴ", "don", "'", "##s", "the", "##ed", "##ing", "i", "##̇", "ε", "σ", "ς", "α", "supercal", "##ifrag"])
        if (!(t in vocab)) vocab[t] = id++;
    for (const t of extraVocab || []) if (!(t in vocab)) vocab[t] = id++;
    return {
        version: "1.0",
        added_tokens: [0, 1, 2, 3, 4].map((i) => ({ id: i, content: ["[PAD]", "[UNK]", "[CLS]", "[SEP]", "[MASK]"][i], single_word: false, lstrip: false, rstrip: false, normalized: false, special: true })),
        normalizer: { type: "BertNormalizer", clean_text: true, handle_chinese_chars: true, strip_accents: null, lowercase: true },
        pre_tokenizer: { type: "BertPreTokenizer" },
        post_processor: { type: "TemplateProcessing", single: [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { SpecialToken: { id: "[SEP]", type_id: 0 } }],
            pair: [], special_tokens: { "[CLS]": { id: "[CLS]", ids: [2], tokens: ["[CLS]"] }, "[SEP]": { id: "[SEP]", ids: [3], tokens: ["[SEP]"] } } },
        decoder: { type: "WordPiece", prefix: "##", cleanup: true },
        model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab },
    };
}

function makeUni(opts) {
    const vocab = [["<s>", 0], ["<pad>", 0], ["</s>", 0], ["<unk>", 0]];
    const seen = new Set(vocab.map((v) => v[0]));
    const add = (t, s) => { if (!seen.has(t)) { seen.add(t); vocab.push([t, s]); } };
    for (const c of "abcdefghijklmnopqrstuvwxyz,.!?'-") add(c, -(4 + rnd(40)) / 4);
    add("▁", -2);
    for (const w of ["hello", "world", "the", "token", "un", "able", "ing", "ed", "fine", "cafe", "caf", "é", "北京", "京", "東", "한", "국", "어", "😀", "ß", "ss", "straße", "stra", "x", "²", "2", "3", ".14", "don", "'t", "it", "'s", "foo", "bar", "ab", "bc", "abc"]) {
        add(w, -(2 + rnd(30)) / 4);
        add("▁" + w, -(1 + rnd(30)) / 4);
    }
    if (opts.byteFallback) for (let b = 0; b < 256; b++) add("<0x" + b.toString(16).toUpperCase().padStart(2, "0") + ">", -9);
    return {
        version: "1.0",
        added_tokens: [0, 1, 2, 3].map((i) => ({ id: i, content: vocab[i][0], single_word: false, lstrip: false, rstrip: false, normalized: false, special: true })),
        normalizer: opts.normalizer,
        pre_tokenizer: { type: "Sequence", pretokenizers: [{ type: "WhitespaceSplit" }, { type: "Metaspace", replacement: "▁", prepend_scheme: opts.scheme, split: true }] },
        post_processor: { type: "TemplateProcessing", single: [{ SpecialToken: { id: "<s>", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { SpecialToken: { id: "</s>", type_id: 0 } }],
            pair: [], special_tokens: { "<s>": { id: "<s>", ids: [0], tokens: ["<s>"] }, "</s>": { id: "</s>", ids: [2], tokens: ["</s>"] } } },
        decoder: { type: "Metaspace", replacement: "▁", prepend_scheme: opts.scheme, split: true },
        model: { type: "Unigram", unk_id: 3, byte_fallback: !!opts.byteFallback, vocab },
    };
}

function cases(spec, kind, n, extra) {
    const out = [];
    const seenText = new Set();
    for (let i = 0; i < n * 3 && out.length < n; i++) {
        const text = i < (extra || []).length ? extra[i] : sentence();
        if (seenText.has(text)) continue;
        seenText.add(text);
        let toks;
        try {
            if (kind === "bert") toks = bertEncode(spec, text);
            else toks = unigramEncode(spec, text, kind.nf, kind.scheme);
        } catch (e) {
            if (process.env.DEBUG_FIX) console.error(e);
            continue;
        }
        if (toks === null) continue;
        toks = post(spec, toks, true);
        out.push({ text, ids: toks.map((t) => t[0]), offsets: toks.flatMap((t) => [t[1], t[2]]) });
    }
    return out;
}

const synth = {
    header: "reference outputs of tests/nlp/gen-hf-fixtures.js (independent JS transcription of HuggingFace tokenizers 0.21.0 BertNormalizer, BertPreTokenizer, WordPiece, Metaspace, Unigram), node " + process.version + ", Unicode " + process.versions.unicode,
    tokenizers: {},
    cases: {},
};
const bert = makeBert();
synth.tokenizers.bert = bert;
synth.cases.bert = cases(bert, "bert", 160, ["Hello, WORLD!", "unaffable café", "  ", "", "\u0000x\u0007y", "北京 東京都", "İstanbul", "ǅ ﬁne x²", "a".repeat(101), "é ậ"]);
const uniA = makeUni({ normalizer: { type: "NFKC" }, scheme: "always" });
synth.tokenizers.uniNfkc = uniA;
synth.cases.uniNfkc = cases(uniA, { nf: "NFKC", scheme: "always" }, 120, ["hello world", " hello  world ", "ﬁne x²", "straße", "café é", "a​b"]);
const uniB = makeUni({ normalizer: null, scheme: "first", byteFallback: true });
synth.tokenizers.uniBytes = uniB;
synth.cases.uniBytes = cases(uniB, { nf: null, scheme: "first" }, 120, ["hello world", "😀 é ß 北", "ÿĀ", " a  b "]);
fs.mkdirSync(path.join(__dirname, "fixtures"), { recursive: true });
fs.writeFileSync(path.join(__dirname, "fixtures/hf-synth-cases.json"), jsonStr(synth) + "\n");

const real = { header: "reference outputs for the cached real files (never committed); the test skips with a counted message when a file is absent or its sha256 differs", files: {} };
function realFile(name) {
    const f = path.join(HF, name);
    if (!fs.existsSync(f)) return null;
    const b = fs.readFileSync(f);
    return { sha256: sha(b), spec: JSON.parse(b.toString()) };
}
const rb = realFile("bert-base-uncased.tokenizer.json");
if (rb) {
    real.files["bert-base-uncased"] = { sha256: rb.sha256, cases: cases(rb.spec, "bert", 220, [
        "Hello, how are you?", "The quick brown fox jumps over the lazy dog.", "unaffable", "tokenization of antidisestablishmentarianism", "I'm Alex's naïve café — 北京 and 東京!",
        "😀 emoji", "ÉCOLE Straße İstanbul", "x²+y²=z²", "  leading and trailing  ", "a".repeat(150), "한국어 텍스트", "ﬁne ǅ", "tab\tseparated\nlines" ]) };
}
const rx = realFile("xlm-roberta-base.tokenizer.json");
if (rx) {
    const spec = JSON.parse(JSON.stringify(rx.spec));
    spec.normalizer = { type: "NFKC" };
    real.files["xlm-roberta-base"] = { sha256: rx.sha256, note: "normalizer replaced by NFKC (Precompiled is unsupported); the pieces, scores, Metaspace and the post-processor are the file's",
        cases: cases(spec, { nf: "NFKC", scheme: "always" }, 150, ["Hello world", "The quick brown fox jumps over the lazy dog.", "unaffable", "tokenization", "I'm Alex's naïve café — 北京 and 東京!", "😀 emoji", "ÉCOLE Straße", "한국어 텍스트", "  a  b  "]) };
}
fs.writeFileSync(path.join(__dirname, "fixtures/hf-real-cases.json"), jsonStr(real) + "\n");
console.log("synthetic", Object.fromEntries(Object.entries(synth.cases).map(([k, v]) => [k, v.length])), "real", Object.fromEntries(Object.entries(real.files).map(([k, v]) => [k, v.cases.length])));

const normPool = ["a", "e", "o", "A", "Z", " ", "\n", "À", "Å", "é", "ñ", "ẛ", "Ạ", "Å", "Ω", "̀", "́", "̈́", "·", "क़", "יִ",
    "̀", "́", "̂", "̃", "̈", "̊", "̖", "̣", "̧", "̨", "ͅ", "ְ", "ִ", "ً", "ٌ", "゙", "゚", "\u{1d165}", "\u{1d16d}", "\u{1d16e}",
    "େ", "ା", "ୖ", "ে", "া", "ৗ", "ெ", "ா", "ௗ", "ᄀ", "ᅡ", "ᆧ", "ᆨ", "ᄒ", "ᅵ", "ᇂ", "가", "각", "힣", "히",
    "ㄱ", "ｱ", "ﾞ", "ﬁ", "①", "™", "㎒", "\u{1d400}", "\u{1d7ce}", "\u{2f800}", "\u{f900}", "塚", "\u{1f600}", "\u{10400}", "�", " ", " ", "Ḋ", "ḋ",
    "Ḍ", "ḍ", "ṩ", "ṣ", "̇", "ᬅ", "ᬵ", "ᬻ", "ᬺ", "ཱི", "ཱ", "ི", "ཱུ", "ཱྀ", "ྀ", "\ud800", "\udc00", "\ud83d"];
const normCases = [];
for (let i = 0; i < 700; i++) {
    const n = rnd(26);
    let s = "";
    for (let k = 0; k < n; k++) s += rnd(10) === 0 ? String.fromCharCode(0x300 + rnd(0x70)) : pick(normPool);
    const o = {};
    for (const f of ["NFC", "NFD", "NFKC", "NFKD"]) o[f] = s.normalize(f);
    normCases.push({ s, ...o });
}
for (const s of ["a" + "̖̣́̂̕".repeat(30), "각가", "가ᆧ", "ཱཱཱིིུ", "x́".repeat(50)]) {
    const o = {};
    for (const f of ["NFC", "NFD", "NFKC", "NFKD"]) o[f] = s.normalize(f);
    normCases.push({ s, ...o });
}
fs.writeFileSync(path.join(__dirname, "fixtures/norm-cases.json"), jsonStr({ header: "String.prototype.normalize of node " + process.version + " (Unicode " + process.versions.unicode + "); lone surrogates are JSON \\u escapes; generated by tests/nlp/gen-hf-fixtures.js", cases: normCases }) + "\n");
console.log("norm cases", normCases.length);
