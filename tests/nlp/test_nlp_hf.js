// covers: contract dyna:nlp.Tokenizer.fromJSON -- WordPiece and Unigram tokenizer.json: normalizers, pre-tokenizers, post-processors, decoders, added tokens, truncation, padding, offsets
// Oracles: tests/nlp/fixtures/hf-synth-cases.json (400 cases over three synthetic files) and hf-real-cases.json (370 cases over the cached real files), both produced by the independent
// JavaScript transcription of HuggingFace tokenizers 0.21 in tests/nlp/gen-hf-fixtures.js run on node 26 (Unicode 17); published vectors: bert-base-uncased "Hello, how are you?" ->
// [101, 7592, 1010, 2129, 2024, 2017, 1029, 102] and xlm-roberta-base "Hello world" -> [0, 35378, 8999, 2]. The real files are the owner-approved downloads of 12-01, cached under
// .agent-work/ugc/hf (DYNA_UGC), sha256 pinned below; their cases skip loudly and are counted when a file is absent. The xlm-roberta-base file carries a Precompiled normalizer
// (supported since the BPE slice, see test_nlp_hf_bpe.js): the 150 reference cases here run with the normalizer replaced by NFKC.
// Mutants killed: Metaspace prefix and split, unk fusion, tie direction, first-scheme, pad side, truncation room, offsets of added specials, WordPiece cleanup, lstrip/rstrip/single_word,
// count using the file's padding, padding false ignored, truncation false ignored, side flags not passed.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import * as file from "dyna:file";
import { SHA256Hex } from "dyna:hash";
import { UGC } from "../lib/nlp-ref.js";

const t = suite("nlp-hf");
const te = new TextEncoder();
const fx = (n) => JSON.parse(new TextDecoder().decode(file.readFile("tests/nlp/fixtures/" + n, { bytes: true })));
const synth = fx("hf-synth-cases.json");
const real = fx("hf-real-cases.json");
const load = (spec) => Tokenizer.fromJSON(te.encode(JSON.stringify(spec)));
const arr = (x) => Array.from(x);
const REAL = {
    "bert-base-uncased": { file: "bert-base-uncased.tokenizer.json", sha: "ce64fce797c24f68df90b40a3f74f579b336a493db14bd583fd520ea0d8c9a98", rev: "86b5e0934494bd15c9632b12f734a8a67f723594" },
    "xlm-roberta-base": { file: "xlm-roberta-base.tokenizer.json", sha: "a898ea75433890f6610f4e470b8ebeb0c21dce5c8dd61f892eb09eb5919d2e2c", rev: "e73636d4f797dec63c3081bb6ed5c7b0bb3f2089" },
};
function realBytes(a, name) {
    let b;
    try { b = file.readFile(UGC + "/hf/" + REAL[name].file, { bytes: true }); } catch (e) { a.skip("missing " + UGC + "/hf/" + REAL[name].file + " (huggingface.co " + name + " at " + REAL[name].rev + ", owner-approved 12-01)"); }
    a.eq(SHA256Hex(b), REAL[name].sha, name + " sha256");
    return b;
}

function runCases(a, tok, cases, label) {
    let bad = 0;
    for (const c of cases) {
        const f = tok.encodeFull(c.text);
        if (!a.deep(arr(f.ids), c.ids, label + " ids of " + JSON.stringify(c.text)) || !a.deep(arr(f.offsets), c.offsets, label + " offsets of " + JSON.stringify(c.text))) { if (++bad > 5) return; continue; }
        a.deep(arr(tok.encode(c.text)), c.ids, label + " encode == encodeFull.ids");
        a.eq(tok.count(c.text), c.ids.length, label + " count");
    }
}

t.test("synthetic BertNormalizer + WordPiece, 160 reference cases", (a) => {
    const tok = load(synth.tokenizers.bert);
    a.eq(tok.model, "wordpiece");
    a.eq(tok.pattern, null);
    a.eq(tok.vocabSize, Math.max(...Object.values(synth.tokenizers.bert.model.vocab)) + 1);
    runCases(a, tok, synth.cases.bert, "bert");
});

t.test("synthetic Unigram + NFKC + Metaspace(always), 120 reference cases", (a) => {
    const tok = load(synth.tokenizers.uniNfkc);
    a.eq(tok.model, "unigram");
    runCases(a, tok, synth.cases.uniNfkc, "uniNfkc");
});

t.test("synthetic Unigram + Metaspace(first) + byte fallback, 120 reference cases", (a) => {
    const tok = load(synth.tokenizers.uniBytes);
    runCases(a, tok, synth.cases.uniBytes, "uniBytes");
});

t.test("bert-base-uncased: published vector and 220 reference cases", (a) => {
    const bytes = realBytes(a, "bert-base-uncased");
    const tok = Tokenizer.fromJSON(bytes);
    a.deep(arr(tok.encode("Hello, how are you?")), [101, 7592, 1010, 2129, 2024, 2017, 1029, 102]);
    a.eq(tok.vocabSize, 30522);
    a.deep(tok.specialTokens, { "[PAD]": 0, "[UNK]": 100, "[CLS]": 101, "[SEP]": 102, "[MASK]": 103 });
    a.eq(tok.decode(tok.encode("Hello, how are you?")), "hello, how are you?");
    runCases(a, tok, real.files["bert-base-uncased"].cases, "real bert");
    a.eq(real.files["bert-base-uncased"].sha256, REAL["bert-base-uncased"].sha, "the fixtures were made from this file");
});

t.test("xlm-roberta-base: as shipped (Precompiled) and with NFKC the pieces match 150 reference cases", (a) => {
    const bytes = realBytes(a, "xlm-roberta-base");
    a.deep(arr(Tokenizer.fromJSON(bytes).encode("Hello world")), [0, 35378, 8999, 2]);
    const spec = JSON.parse(new TextDecoder().decode(bytes));
    spec.normalizer = { type: "NFKC" };
    const tok = load(spec);
    a.deep(arr(tok.encode("Hello world")), [0, 35378, 8999, 2]);
    a.eq(tok.decode(tok.encode("Hello world")), "Hello world");
    a.eq(tok.vocabSize, 250002);
    runCases(a, tok, real.files["xlm-roberta-base"].cases, "real xlmr");
    a.eq(real.files["xlm-roberta-base"].sha256, REAL["xlm-roberta-base"].sha, "the fixtures were made from this file");
});

const mini = (extra) => ({
    added_tokens: [{ id: 0, content: "[PAD]", special: true }, { id: 1, content: "[UNK]", special: true }, { id: 2, content: "[CLS]", special: true }, { id: 3, content: "[SEP]", special: true }, ...(extra.added || [])],
    normalizer: { type: "BertNormalizer", clean_text: true, handle_chinese_chars: true, strip_accents: null, lowercase: true },
    pre_tokenizer: { type: "BertPreTokenizer" },
    post_processor: { type: "TemplateProcessing", single: [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { SpecialToken: { id: "[SEP]", type_id: 0 } }], pair: [],
        special_tokens: { "[CLS]": { id: "[CLS]", ids: [2], tokens: ["[CLS]"] }, "[SEP]": { id: "[SEP]", ids: [3], tokens: ["[SEP]"] } } },
    decoder: { type: "WordPiece", prefix: "##", cleanup: true },
    truncation: extra.truncation === undefined ? null : extra.truncation,
    padding: extra.padding === undefined ? null : extra.padding,
    model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab: { "[PAD]": 0, "[UNK]": 1, "[CLS]": 2, "[SEP]": 3, a: 4, b: 5, c: 6, ",": 7, ab: 8, "##c": 9, ...(extra.vocab || {}) } },
});

t.test("options: addSpecialTokens, maxLength, truncateSide, padTo, padSide", (a) => {
    const tok = load(mini({}));
    a.deep(arr(tok.encode("a b c")), [2, 4, 5, 6, 3]);
    a.deep(arr(tok.encode("a b c", { addSpecialTokens: false })), [4, 5, 6]);
    a.deep(arr(tok.encode("a b c", { maxLength: 4 })), [2, 4, 5, 3], "maxLength counts the two specials");
    a.deep(arr(tok.encode("a b c", { maxLength: 4, truncateSide: "left" })), [2, 5, 6, 3]);
    a.deep(arr(tok.encode("a b c", { maxLength: 1 })), [2, 3], "below the specials: only the specials remain");
    a.deep(arr(tok.encode("a", { padTo: 5 })), [2, 4, 3, 0, 0]);
    a.deep(arr(tok.encode("a", { padTo: 5, padSide: "left" })), [0, 0, 2, 4, 3]);
    a.deep(arr(tok.encode("a b c", { padTo: 2 })), [2, 4, 5, 6, 3], "padTo never truncates");
    const f = tok.encodeFull("a", { padTo: 5 });
    a.deep(arr(f.attentionMask), [1, 1, 1, 0, 0]);
    a.deep(arr(f.specialMask), [1, 0, 1, 1, 1]);
    a.deep(arr(f.offsets), [0, 0, 0, 1, 0, 0, 0, 0, 0, 0]);
    a.eq(tok.count("a b c", { maxLength: 4, padTo: 6 }), 6);
    a.deep(arr(tok.encode("")), [2, 3]);
});

t.test("file truncation and padding sections are the defaults", (a) => {
    const tok = load(mini({ truncation: { direction: "Right", max_length: 4, strategy: "LongestFirst", stride: 0 }, padding: { strategy: { Fixed: 6 }, direction: "Left", pad_to_multiple_of: null, pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" } }));
    a.deep(arr(tok.encode("a b c")), [0, 0, 2, 4, 5, 3], "file truncation 4, then padded to 6 on the left");
    const tok2 = load(mini({ truncation: { direction: "Right", max_length: 4, strategy: "LongestFirst", stride: 0 }, padding: { strategy: { Fixed: 6 }, direction: "Left", pad_to_multiple_of: null, pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" } }));
    a.deep(arr(tok2.encode("a")), [0, 0, 0, 2, 4, 3]);
    a.deep(arr(tok2.encode("a b c", { maxLength: 5 })), [0, 2, 4, 5, 6, 3], "an option overrides the file truncation (room for 3 ids), padding to 6 on the left stays");
});

const fixed = (extra = {}) => mini({ truncation: { direction: "Right", max_length: 4, strategy: "LongestFirst", stride: 0 }, padding: { strategy: { Fixed: 6 }, direction: "Right", pad_to_multiple_of: null, pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" }, ...extra });

t.test("truncation: false and padding: false ignore the file's sections; longest replaces a Fixed padding", async (a) => {
    const tok = load(fixed());
    a.deep(arr(tok.encode("a b c")), [2, 4, 5, 3, 0, 0]);
    a.deep(arr(tok.encode("a b c", { padding: false })), [2, 4, 5, 3]);
    a.deep(arr(tok.encode("a b c", { truncation: false })), [2, 4, 5, 6, 3, 0]);
    a.deep(arr(tok.encode("a b c", { truncation: false, padding: false })), [2, 4, 5, 6, 3]);
    a.deep(arr(tok.encodeFull("a", { padding: false }).attentionMask), [1, 1, 1]);
    const out = new Uint32Array(3);
    a.eq(tok.encodeInto(out, "a", { padding: false }).written, 3);
    a.deep(tok.encodeBatch(["a", "a b"], { padding: "longest" }).map(arr), [[2, 4, 3, 0], [2, 4, 5, 3]], "longest replaces Fixed 6");
    a.deep(tok.encodeBatch(["a", "a b"], { padding: false }).map(arr), [[2, 4, 3], [2, 4, 5, 3]]);
    a.deep(tok.encodeBatch(["a", "a b"]).map(arr), [[2, 4, 3, 0, 0, 0], [2, 4, 5, 3, 0, 0]], "the file's Fixed padding stays the default");
    a.deep(tok.encodeBatch(["a", "a b"], { padding: "longest", padSide: "left" }).map(arr), [[0, 2, 4, 3], [2, 4, 5, 3]]);
    a.deep((await tok.encodeBatchOffload(["a", "a b"], { padding: "longest" })).map(arr), [[2, 4, 3, 0], [2, 4, 5, 3]]);
    a.deep((await tok.encodeBatchOffload(["a", "a b"], { padding: false })).map(arr), [[2, 4, 3], [2, 4, 5, 3]]);
    a.deep(arr(await tok.encodeOffload("a b c", { truncation: false, padding: false })), [2, 4, 5, 6, 3]);
    const longest = load(mini({ padding: { strategy: "BatchLongest", direction: "Right", pad_to_multiple_of: null, pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" } }));
    a.deep(longest.encodeBatch(["a", "a b"], { padding: false }).map(arr), [[2, 4, 3], [2, 4, 5, 3]], "false also turns a file's BatchLongest off");
});

t.test("count ignores the file's padding and truncation unless padTo or maxLength is passed", (a) => {
    const tok = load(fixed());
    a.eq(tok.count("a"), 3);
    a.eq(tok.count("a b c a b c"), 8);
    a.eq(tok.count("a b c a b c", { maxLength: 5 }), 5);
    a.eq(tok.count("a", { padTo: 9 }), 9);
    a.eq(tok.count("a", { maxLength: 100 }), 3);
});

t.test("truncateSide and padSide default to the file's direction and apply on their own", (a) => {
    const tok = load(mini({ truncation: { direction: "Left", max_length: 4, strategy: "LongestFirst", stride: 0 }, padding: { strategy: { Fixed: 6 }, direction: "Left", pad_to_multiple_of: null, pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" } }));
    a.deep(arr(tok.encode("a b c")), [0, 0, 2, 5, 6, 3]);
    a.deep(arr(tok.encode("a b c", { maxLength: 4 })), [0, 0, 2, 5, 6, 3], "maxLength keeps the file's truncation side");
    a.deep(arr(tok.encode("a b c", { truncateSide: "right" })), [0, 0, 2, 4, 5, 3], "truncateSide without maxLength");
    a.deep(arr(tok.encode("a", { padTo: 5 })), [0, 0, 2, 4, 3], "padTo keeps the file's padding side");
    a.deep(arr(tok.encode("a", { padSide: "right" })), [2, 4, 3, 0, 0, 0], "padSide without padTo");
});

t.test("pairs: LongestFirst gives the odd id to the longer sequence, to the second on a tie; room 0 empties both under every strategy", (a) => {
    const pairPost = (strategy, max) => mini({ truncation: { direction: "Right", max_length: max, strategy, stride: 0 }, pair: true });
    const spec = (strategy, max) => {
        const m = pairPost(strategy, max);
        m.post_processor.pair = [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { SpecialToken: { id: "[SEP]", type_id: 0 } }, { Sequence: { id: "B", type_id: 1 } }, { SpecialToken: { id: "[SEP]", type_id: 1 } }];
        return m;
    };
    const tok = load(spec("LongestFirst", 6));
    a.deep(arr(tok.encode("a a a", { pair: "b b b" })), [2, 4, 3, 5, 5, 3], "tie: the second keeps 2 of 3");
    a.deep(arr(tok.encode("a a a", { pair: "b b b b" })), [2, 4, 3, 5, 5, 3], "B longer: B keeps 2");
    a.deep(arr(tok.encode("a a a a", { pair: "b b b" })), [2, 4, 4, 3, 5, 3], "A longer: A keeps 2");
    for (const strategy of ["LongestFirst", "OnlyFirst", "OnlySecond"]) {
        const z = load(spec(strategy, 3));
        a.deep(arr(z.encode("a", { pair: "b" })), [2, 3, 3], strategy + " room 0");
    }
    a.deep(arr(load(spec("OnlySecond", 2)).encode("a")), [2, 3], "OnlySecond, single, room 0: no error");
    a.throws(() => load(spec("OnlySecond", 3)).encode("a b"), RangeError, "OnlySecond without a pair and room 1");
});

t.test("truncation and padding values are validated; hostile getters and proxies", (a) => {
    const tok = load(fixed());
    for (const bad of [true, 0, 1, null, "false", "", {}, new Boolean(false), NaN]) {
        a.throws(() => tok.encode("a", { truncation: bad }), TypeError, "truncation " + String(bad));
        a.throws(() => tok.encodeBatch(["a"], { truncation: bad }), TypeError, "batch truncation " + String(bad));
    }
    for (const bad of [true, 0, null, {}, new Boolean(false)]) {
        a.throws(() => tok.encode("a", { padding: bad }), TypeError, "padding " + String(bad));
        a.throws(() => tok.encodeBatch(["a"], { padding: bad }), TypeError, "batch padding " + String(bad));
    }
    a.throws(() => tok.encode("a", { padding: "longest" }), TypeError, "longest is for batches");
    a.throws(() => tok.encodeBatch(["a"], { padding: "longest\0" }), RangeError, "NUL after the word");
    a.throws(() => tok.encodeBatch(["a"], { padding: "max_length" }), RangeError);
    a.throws(() => tok.encode("a", { truncation: false, maxLength: 4 }), TypeError);
    a.throws(() => tok.encode("a", { padding: false, padTo: 4 }), TypeError);
    const boom = new Error("boom");
    for (const key of ["truncation", "padding"])
        for (const call of [(o) => tok.encode("a", o), (o) => tok.count("a", o), (o) => tok.encodeFull("a", o), (o) => tok.encodeBatch(["a"], o)]) {
            let hit = null;
            try { call({ get [key]() { throw boom; } }); } catch (e) { hit = e; }
            a.ok(hit === boom, "getter " + key);
            hit = null;
            try { call(new Proxy({ [key]: false }, { get(target, k) { if (k === key) throw boom; return target[k]; } })); } catch (e) { hit = e; }
            a.ok(hit === boom, "proxy " + key);
        }
    const re = { get truncation() { tok.encode("a b"); return false; }, get padding() { tok.count("a"); return false; } };
    a.deep(arr(tok.encode("a b c", re)), [2, 4, 5, 6, 3], "re-entrant getters");
});

t.test("encodeBatch: padding longest uses the file's pad id and direction", (a) => {
    const tok = load(mini({ padding: { strategy: "BatchLongest", direction: "Right", pad_to_multiple_of: null, pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" } }));
    a.deep(tok.encodeBatch(["a", "a b c", ""]).map(arr), [[2, 4, 3, 0, 0], [2, 4, 5, 6, 3], [2, 3, 0, 0, 0]], "BatchLongest from the file");
    a.deep(tok.encodeBatch(["a", "a b"], { padSide: "left" }).map(arr), [[0, 2, 4, 3], [2, 4, 5, 3]]);
    a.deep(tok.encodeBatch(["a", "a b"], { padTo: 6, padSide: "right" }).map(arr), [[2, 4, 3, 0, 0, 0], [2, 4, 5, 3, 0, 0]]);
    const plain = load(mini({}));
    a.throws(() => plain.encodeBatch(["a"], { padding: "longest" }), TypeError, "no padding section: nothing names the pad id");
    a.deep(plain.encodeBatch(["a", "a b"]).map(arr), [[2, 4, 3], [2, 4, 5, 3]]);
    a.deep(plain.encodeBatch([]).map(arr), []);
});

t.test("decode and decodeBytes: WordPiece cleanup, specials, errors", (a) => {
    const tok = load(mini({ vocab: { "##s": 10, "'": 11, t: 12, do: 13, not: 14, ".": 15, "?": 16 } }));
    const ids = [2, 4, 5, 7, 6, 15, 3];
    a.eq(tok.decode(ids), "a b, c.");
    a.eq(tok.decode(ids, { skipSpecialTokens: false }), "[CLS] a b, c. [SEP]");
    a.deep(arr(tok.decodeBytes([4, 5], { skipSpecialTokens: true })), arr(te.encode("a b")));
    a.eq(tok.decode([8, 10]), "abs", "## joins");
    a.eq(tok.decode([13, 14]), "do not");
    a.eq(tok.decode([4, 11, 12]), "a ' t", "the WordPiece decoder only closes \" ' \" inside one token");
    a.eq(tok.decode([]), "");
    a.throws(() => tok.decode([4, 9999]), RangeError);
    a.throws(() => tok.decode([-1]), RangeError);
    a.throws(() => tok.decode("abc"), TypeError);
    a.throws(() => tok.decode([4], { nope: true }), TypeError);
    a.eq(tok.decode(new Uint32Array([4, 5])), "a b");
});

t.test("added tokens: leftmost longest, lstrip, rstrip, single_word, specialTokens", (a) => {
    const tok = load(mini({ vocab: { x: 20 }, added: [
        { id: 30, content: "<m>", special: true, lstrip: true }, { id: 31, content: "<s>", special: true, rstrip: true }, { id: 32, content: "ab", special: false, single_word: true },
        { id: 33, content: "<m><m>", special: false }] }));
    a.deep(tok.specialTokens, { "[PAD]": 0, "[UNK]": 1, "[CLS]": 2, "[SEP]": 3, "<m>": 30, "<s>": 31, ab: 32, "<m><m>": 33 });
    a.deep(arr(tok.encode("a   <m>b", { addSpecialTokens: false })), [4, 30, 5]);
    a.deep(arr(tok.encodeFull("a   <m>b", { addSpecialTokens: false }).offsets), [0, 1, 1, 7, 7, 8], "lstrip takes the spaces into the token's span");
    a.deep(arr(tok.encode("<s>   b", { addSpecialTokens: false })), [31, 5]);
    a.deep(arr(tok.encodeFull("<s>   b", { addSpecialTokens: false }).offsets), [0, 6, 6, 7]);
    a.deep(arr(tok.encode("ab, ab", { addSpecialTokens: false })), [32, 7, 32]);
    a.deep(arr(tok.encode("abab", { addSpecialTokens: false })), [1], "single_word does not fire inside a word; WordPiece: ab then ##ab (absent): [UNK]");
    a.deep(arr(tok.encode("<m><m>", { addSpecialTokens: false })), [33]);
    a.deep(arr(tok.encode("<m>", { addSpecialTokens: false })), [30]);
    a.deep(arr(tok.encodeFull("[CLS]a[SEP]", { addSpecialTokens: false }).specialMask), [1, 0, 1]);
});

t.test("Lowercase and StripAccents are the HuggingFace ones: StripAccents drops marks without decomposing", (a) => {
    const spec = (nz) => ({ ...mini({ vocab: { "\u00e9": 20, e: 21, "e\u0301": 22 } }), normalizer: nz });
    const idsOf = (nz, s) => arr(load(spec(nz)).encode(s, { addSpecialTokens: false }));
    a.deep(idsOf({ type: "StripAccents" }, "\u00e9"), [20], "a precomposed e-acute is not a mark, it stays");
    a.deep(idsOf({ type: "StripAccents" }, "e\u0301"), [21], "a combining acute is dropped");
    a.deep(idsOf({ type: "Sequence", normalizers: [{ type: "NFD" }, { type: "StripAccents" }] }, "\u00e9"), [21], "NFD first, then marks go");
    a.deep(idsOf({ type: "Lowercase" }, "E\u0301"), [22], "Lowercase alone does not strip: e + acute stays two code points (the decomposed vocabulary token)");
    a.deep(idsOf({ type: "Lowercase" }, "\u00c9"), [20], "per-code-point lowercase of E-acute");
    a.deep(idsOf({ type: "NFC" }, "e\u0301"), [20], "NFC composes");
});

t.test("Metaspace schemes, split, and the legacy add_prefix_space keys", (a) => {
    const uni = (pt) => ({
        normalizer: null, pre_tokenizer: pt, post_processor: null, decoder: { type: "Metaspace", replacement: "▁", prepend_scheme: "always", split: true },
        model: { type: "Unigram", unk_id: 0, byte_fallback: false, vocab: [["<unk>", 0], ["▁", -1], ["a", -2], ["b", -2], ["▁a", -1.5], ["▁b", -1.5]] },
    });
    const ids = (pt, s) => arr(load(uni(pt)).encode(s));
    a.deep(ids({ type: "Metaspace", replacement: "▁", prepend_scheme: "always", split: true }, "a b"), [4, 5]);
    a.deep(ids({ type: "Metaspace", replacement: "▁", add_prefix_space: true, str_rep: "▁" }, "a b"), [4, 5], "legacy keys: add_prefix_space true");
    a.deep(ids({ type: "Metaspace", replacement: "▁", add_prefix_space: false }, "a b"), [2, 5], "add_prefix_space false: no marker on the first word");
    a.deep(ids({ type: "Metaspace", replacement: "▁", prepend_scheme: "never", split: true }, "a b"), [2, 5]);
    a.deep(ids({ type: "Metaspace", replacement: "▁", prepend_scheme: "first", split: true }, "a b"), [4, 5], "first: the first piece gets the marker, a space-separated one has it already");
    a.deep(ids({ type: "Metaspace", replacement: "▁", prepend_scheme: "first", split: true }, " a"), [4], " a is replaced to the marker: no second marker");
    a.deep(ids({ type: "Metaspace", replacement: "\u2581", prepend_scheme: "always", split: false }, "a b"), [4, 5], "split false: one piece _a_b, the model still finds _a and _b");
    a.deep(ids({ type: "Sequence", pretokenizers: [{ type: "WhitespaceSplit" }, { type: "Metaspace", replacement: "▁", prepend_scheme: "always", split: true }] }, "  a   b "), [4, 5]);
    a.throws(() => load(uni({ type: "Metaspace", replacement: "▁", add_prefix_space: false, prepend_scheme: "always" })), SyntaxError, "contradicting keys");
});

t.test("unsupported and malformed files are named errors", (a) => {
    const base = () => mini({});
    const named = (mut, re, cls) => {
        const s = base();
        mut(s);
        const e = a.throws(() => load(s), cls || TypeError);
        a.match(String(e && e.message), re);
    };
    named((s) => { s.normalizer = { type: "Precompiled", precompiled_charsmap: "AA==" }; }, /Precompiled charsmap is malformed/, SyntaxError);
    named((s) => { s.normalizer = { type: "Sequence", normalizers: [{ type: "NFC" }, { type: "Nmt" }] }; }, /unsupported normalizer Nmt/);
    named((s) => { s.pre_tokenizer = { type: "Whitespace" }; }, /unsupported pre_tokenizer Whitespace/);
    named((s) => { s.pre_tokenizer = { type: "Split", pattern: { Regex: "x+y" }, behavior: "Isolated", invert: false }; }, /unsupported Split regex/);
    named((s) => { s.model = { type: "WordLevel", vocab: {} }; }, /unsupported model WordLevel/);
    named((s) => { s.decoder = { type: "Sequence", decoders: [] }; }, /unsupported decoder Sequence/);
    named((s) => { s.post_processor = { type: "Sequence", processors: [] }; }, /unsupported post_processor Sequence/);
    named((s) => { s.truncation = { max_length: 8, stride: 2, strategy: "LongestFirst", direction: "Right" }; }, /stride/, SyntaxError);
    named((s) => { s.added_tokens.push({ id: 9, content: "zz", normalized: true }); }, /normalized=true/, SyntaxError);
    named((s) => { s.model.vocab.q = -3; }, /WordPiece vocab id/, SyntaxError);
    named((s) => { delete s.model; }, /model is missing/, SyntaxError);
    for (const bad of ["", "{", "[]", "null", "{\"model\":", "{\"a\":1,}", "\u0000"]) a.throws(() => Tokenizer.fromJSON(te.encode(bad)), SyntaxError, JSON.stringify(bad));
    a.throws(() => Tokenizer.fromJSON(new Uint8Array([0x7b, 0x22, 0xc3, 0x22, 0x7d])), RangeError, "invalid UTF-8");
    a.throws(() => Tokenizer.fromJSON("/nonexistent/dir/t.json"), Error);
    a.throws(() => Tokenizer.fromJSON(""), TypeError);
    a.throws(() => Tokenizer.fromJSON(5), TypeError);
    a.throws(() => Tokenizer.fromJSON(te.encode("[".repeat(65) + "]".repeat(65))), RangeError, "depth 65");
    a.throws(() => Tokenizer.fromJSON(te.encode("{}"), { x: 1 }), TypeError, "options take no keys");
});

t.test("a path loads the same file as its bytes; the kinds do not mix", (a) => {
    const spec = JSON.stringify(mini({}));
    const dir = file.makeTempDir ? file.makeTempDir("nlphf") : null;
    if (dir) {
        const p = dir + "/t.json";
        file.writeFile(p, spec);
        a.deep(arr(Tokenizer.fromJSON(p).encode("a b")), [2, 4, 5, 3]);
        file.remove(p);
        file.remove(dir);
    }
    const tok = load(mini({}));
    a.throws(() => tok.encode("a", { allowedSpecial: "all" }), TypeError, "tiktoken options are unknown keys here");
    const tk = Tokenizer.fromTiktoken(te.encode(Array.from({ length: 256 }, (_, i) => btoa(String.fromCharCode(i)) + " " + i).join("\n") + "\n"));
    a.eq(tk.model, "bpe");
    a.throws(() => tk.encodeFull("a"), TypeError);
    a.throws(() => tk.encode("a", { maxLength: 3 }), TypeError, "JSON options are unknown keys on a tiktoken tokenizer");
    tok.close();
    a.eq(tok.closed, true);
    a.throws(() => tok.encode("a"), TypeError);
});

t.test("encodeInto on a fromJSON tokenizer: all ids or a RangeError that writes nothing", (a) => {
    const tok = load(mini({}));
    const out = new Uint32Array(8).fill(77);
    a.deep({ ...tok.encodeInto(out, "a b c") }, { read: 5, written: 5 });
    a.deep(arr(out), [2, 4, 5, 6, 3, 77, 77, 77]);
    const small = new Uint32Array(3).fill(77);
    a.throws(() => tok.encodeInto(small, "a b c"), RangeError);
    a.deep(arr(small), [77, 77, 77], "nothing written on failure");
    a.deep({ ...tok.encodeInto(new Uint32Array(4), "\u{1F600}a") }, { read: 3, written: 3 }, "read counts UTF-16 units of a string");
    a.deep({ ...tok.encodeInto(new Uint32Array(4), te.encode("\u{1F600}a")) }, { read: 5, written: 3 }, "and bytes of a byte view");
});

t.test("offsets: UTF-16 units for strings, bytes for byte views", (a) => {
    const tok = load(mini({ vocab: { "\u{1F600}": 40 } }));
    const s = "a \u{1F600} b";
    a.deep(arr(tok.encodeFull(s, { addSpecialTokens: false }).offsets), [0, 1, 2, 4, 5, 6]);
    a.deep(arr(tok.encodeFull(te.encode(s), { addSpecialTokens: false }).offsets), [0, 1, 2, 6, 7, 8]);
    a.deep(arr(tok.encodeFull("", { addSpecialTokens: false }).offsets), []);
});

await t.run();
