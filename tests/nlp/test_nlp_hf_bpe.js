// covers: contract dyna:nlp.Tokenizer.fromJSON -- BPE tokenizer.json (ByteLevel), the Precompiled normalizer of xlm-roberta-base, pair encoding with typeIds, decode of ids from 2^24, chunked long texts
// Oracles: published GPT-2 vectors ("Hello world" -> [15496, 995], the quick brown fox sentence -> [464, 2068, 7586, 21831, 18045, 625, 262, 16931, 3290]) on the real gpt2 tokenizer.json (owner-approved download,
// cached under .agent-work/ugc/hf (DYNA_UGC), sha256 pinned; the cases skip loudly and are counted when it is absent); an independent plain-JS GPT-2 encoder (OpenAI encoder.py: bytes_to_unicode,
// the engine's RegExp for the split, merge ranks from the file's merges, merge of every occurrence of the best pair) over repository text; xlm-roberta-base "Hello world" -> [0, 35378, 8999, 2] and a plain-JS
// model of spm_precompiled (double array walk, shortest key, per-character on text without combining marks) feeding the same file without its normalizer; the property that a text cut before a space encodes as the
// concatenation (this is what the 16 KiB chunking of long texts relies on).
// Mutants killed: ByteLevel mapping, merge rank order, prefix-space handling, charsmap shortest key and NUL stop, typeIds of pairs, UTF-16 offsets of the second sequence, id range of decode.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import * as file from "dyna:file";
import { SHA256Hex } from "dyna:hash";
import { UGC, Rng, corpusFiles } from "../lib/nlp-ref.js";

const t = suite("nlp-hf-bpe");
const te = new TextEncoder();
const td = new TextDecoder();
const arr = (x) => Array.from(x);
const load = (spec) => Tokenizer.fromJSON(te.encode(JSON.stringify(spec)));
const REAL = {
    gpt2: { file: "gpt2.tokenizer.json", sha: "8414cab924d8b9b33013f0d221c5862f365ee9be39c5c2bfae8a5a9e970478a6", rev: "607a30d783dfa663caf39e06633721c8d4cfcd7e" },
    xlmr: { file: "xlm-roberta-base.tokenizer.json", sha: "a898ea75433890f6610f4e470b8ebeb0c21dce5c8dd61f892eb09eb5919d2e2c", rev: "e73636d4f797dec63c3081bb6ed5c7b0bb3f2089" },
};
function realBytes(a, name) {
    let b;
    try { b = file.readFile(UGC + "/hf/" + REAL[name].file, { bytes: true }); } catch (e) { a.skip("missing " + UGC + "/hf/" + REAL[name].file + " (huggingface.co, owner-approved 12-01)"); }
    a.eq(SHA256Hex(b), REAL[name].sha, name + " sha256");
    return b;
}

function bytesToUnicode() {
    const bs = [];
    for (let i = 33; i <= 126; i++) bs.push(i);
    for (let i = 161; i <= 172; i++) bs.push(i);
    for (let i = 174; i <= 255; i++) bs.push(i);
    const cs = bs.slice();
    let n = 0;
    for (let b = 0; b < 256; b++) if (!bs.includes(b)) { bs.push(b); cs.push(256 + n); n++; }
    const m = new Map();
    for (let i = 0; i < bs.length; i++) m.set(bs[i], String.fromCodePoint(cs[i]));
    return m;
}

function gpt2Reference(spec) {
    const vocab = new Map(Object.entries(spec.model.vocab));
    const rank = new Map();
    spec.model.merges.forEach((m, i) => rank.set(m, i));
    const b2u = bytesToUnicode();
    const re = /'s|'t|'re|'ve|'m|'ll|'d| ?\p{L}+| ?\p{N}+| ?[^\s\p{L}\p{N}]+|\s+(?!\S)|\s+/gu;
    const cache = new Map();
    const bpe = (token) => {
        if (cache.has(token)) return cache.get(token);
        let word = Array.from(token);
        for (;;) {
            let best = null, bi = Infinity;
            for (let i = 0; i + 1 < word.length; i++) {
                const r = rank.get(word[i] + " " + word[i + 1]);
                if (r !== undefined && r < bi) { bi = r; best = [word[i], word[i + 1]]; }
            }
            if (!best) break;
            const nw = [];
            for (let i = 0; i < word.length;) {
                if (i + 1 < word.length && word[i] === best[0] && word[i + 1] === best[1]) { nw.push(best[0] + best[1]); i += 2; } else { nw.push(word[i]); i++; }
            }
            word = nw;
        }
        cache.set(token, word);
        return word;
    };
    return (text) => {
        const ids = [];
        for (const m of text.matchAll(re)) {
            const token = Array.from(te.encode(m[0])).map((b) => b2u.get(b)).join("");
            for (const p of bpe(token)) ids.push(vocab.get(p));
        }
        return ids;
    };
}

t.test("gpt2: published vectors, an independent JS encoder over repository text, decode, specials", (a) => {
    const bytes = realBytes(a, "gpt2");
    const tok = Tokenizer.fromJSON(bytes);
    a.eq(tok.model, "bpe");
    a.eq(tok.vocabSize, 50257);
    a.deep(arr(tok.encode("Hello world")), [15496, 995]);
    a.deep(arr(tok.encode("The quick brown fox jumps over the lazy dog")), [464, 2068, 7586, 21831, 18045, 625, 262, 16931, 3290]);
    a.deep(tok.specialTokens, { "<|endoftext|>": 50256 });
    a.deep(arr(tok.encode("<|endoftext|>")), [50256]);
    a.eq(tok.decode(tok.encode("Hello, world!  It's 2024 é日本")), "Hello, world!  It's 2024 é日本");
    a.eq(tok.decode(new Uint32Array([15496, 50256, 995]), { skipSpecialTokens: true }), "Hello world");
    a.eq(tok.decode(new Uint32Array([15496, 50256, 995]), { skipSpecialTokens: false }), "Hello<|endoftext|> world");
    a.eq(tok.decode(new Uint32Array([15496, 50256, 995])), "Hello world", "specials are skipped by default");
    const spec = JSON.parse(td.decode(bytes));
    const ref = gpt2Reference(spec);
    const text = corpusFiles(150000);
    const want = ref(text);
    const got = arr(tok.encode(text));
    let bad = -1;
    for (let i = 0; i < want.length && bad < 0; i++) if (want[i] !== got[i]) bad = i;
    a.eq(bad, -1, "first differing token");
    a.eq(got.length, want.length, "token count over " + text.length + " characters");
    const rng = new Rng(7);
    const alphabet = ["a", "b", " ", "  ", "\n", "1", "'s", "'ll", "é", "日", "\u{1F600}", "!", "...", "\t", "x", "The", " "];
    for (let i = 0; i < 300; i++) {
        let s = "";
        for (let k = rng.below(12); k >= 0; k--) s += rng.pick(alphabet);
        const g = arr(tok.encode(s)), w = ref(s);
        if (g.join() !== w.join()) { a.eq(g.join(), w.join(), "random text " + JSON.stringify(s)); break; }
    }
    const full = tok.encodeFull("Hello  world", { addSpecialTokens: false });
    a.deep(arr(full.ids), [15496, 220, 995]);
    a.deep(arr(full.offsets), [0, 5, 5, 6, 6, 12]);
    a.deep(arr(full.typeIds), [0, 0, 0]);
});

t.test("gpt2: a long text cut before a space encodes as the concatenation (chunked encode)", (a) => {
    const bytes = realBytes(a, "gpt2");
    const tok = Tokenizer.fromJSON(bytes);
    const text = corpusFiles(0);
    a.ok(text.length > 40000, "corpus length " + text.length);
    const rng = new Rng(11);
    for (let i = 0; i < 6; i++) {
        let cut = rng.below(text.length - 2) + 1;
        while (cut < text.length && !(text[cut] === " " && text[cut - 1] !== " " && text[cut - 1] !== "\n" && text[cut - 1] !== "\t")) cut++;
        if (cut >= text.length) continue;
        const whole = arr(tok.encode(text));
        const left = arr(tok.encode(text.slice(0, cut))), right = arr(tok.encode(text.slice(cut)));
        a.eq(whole.length, left.length + right.length, "cut at " + cut);
        a.ok(whole.join() === left.concat(right).join(), "ids equal at cut " + cut);
        const f = tok.encodeFull(text);
        a.eq(f.offsets[f.offsets.length - 1], text.length, "the last offset is the end of the text");
    }
});

t.test("xlm-roberta-base as shipped: Precompiled normalizer, published vector, a JS model of the charsmap", (a) => {
    const bytes = realBytes(a, "xlmr");
    const tok = Tokenizer.fromJSON(bytes);
    a.eq(tok.model, "unigram");
    a.deep(arr(tok.encode("Hello world")), [0, 35378, 8999, 2]);
    const spec = JSON.parse(td.decode(bytes));
    const raw = Uint8Array.from(atob(spec.normalizer.precompiled_charsmap), (c) => c.charCodeAt(0));
    const dv = new DataView(raw.buffer);
    const units = dv.getUint32(0, true) / 4;
    const U = new Uint32Array(units);
    for (let i = 0; i < units; i++) U[i] = dv.getUint32(4 + 4 * i, true);
    const norm = raw.subarray(4 + 4 * units);
    const transform = (bytesIn) => {
        let pos = 0;
        pos ^= (U[0] >>> 10) << ((U[0] & 0x200) >>> 6);
        for (const c of bytesIn) {
            if (c === 0) return null;
            pos ^= c;
            if (pos >= units) return null;
            const u = U[pos];
            if (((u & 0x800000ff) >>> 0) !== c) return null;
            pos ^= (u >>> 10) << ((u & 0x200) >>> 6);
            if ((u >>> 8) & 1) {
                if (pos >= units) return null;
                let i = U[pos] & 0x7fffffff, e = i;
                while (e < norm.length && norm[e] !== 0) e++;
                return norm.subarray(i, e);
            }
        }
        return null;
    };
    const model = (text) => {
        const out = [];
        for (const ch of text) {
            const r = transform(te.encode(ch));
            out.push(r ? td.decode(r) : ch);
        }
        return out.join("");
    };
    const plain = JSON.parse(JSON.stringify(spec));
    delete plain.normalizer;
    const bare = load(plain);
    const rng = new Rng(3);
    const alphabet = ["a", "B", " ", "\n", "\t", " ", "é", "ﬁ", "①", "™", "1", "½", "Ａ", "　", "​", "\u0000", "­", "…", "ẞ", "Å", "日", "\u{1F600}", "Ǆ", "Å"];
    let checked = 0;
    for (let i = 0; i < 400; i++) {
        let s = "";
        for (let k = rng.below(10); k >= 0; k--) s += rng.pick(alphabet);
        if (/\p{M}/u.test(s)) continue;
        const want = arr(bare.encode(model(s)));
        const got = arr(tok.encode(s));
        if (want.join() !== got.join()) { a.deep(got, want, "text " + JSON.stringify(s) + " normalized " + JSON.stringify(model(s))); break; }
        checked++;
    }
    a.ok(checked > 300, "checked " + checked + " texts");
    a.deep(arr(tok.encode("① ﬁ")), arr(bare.encode("1 fi")));
});

t.test("xlm-roberta-base: a long text encodes as the concatenation of its parts cut before a space", (a) => {
    const bytes = realBytes(a, "xlmr");
    const tok = Tokenizer.fromJSON(bytes);
    const text = corpusFiles(0);
    let cut = Math.floor(text.length / 2);
    while (cut < text.length && !(text[cut] === " " && text[cut - 1] !== " ")) cut++;
    const o = { addSpecialTokens: false };
    const whole = tok.encodeFull(text, o), l = tok.encodeFull(text.slice(0, cut), o), r = tok.encodeFull(text.slice(cut), o);
    a.eq(whole.ids.length, l.ids.length + r.ids.length);
    a.ok(whole.ids.join() === arr(l.ids).concat(arr(r.ids)).join(), "ids");
    const shifted = arr(r.offsets).map((x) => x + cut);
    a.ok(arr(whole.offsets).slice(l.offsets.length).join() === shifted.join(), "offsets of the right part are shifted by the cut");
});

const mini = (extra) => ({
    added_tokens: [{ id: 0, content: "[PAD]", special: true }, { id: 1, content: "[UNK]", special: true }, { id: 2, content: "[CLS]", special: true }, { id: 3, content: "[SEP]", special: true }],
    normalizer: null,
    pre_tokenizer: { type: "WhitespaceSplit" },
    post_processor: { type: "TemplateProcessing", single: [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { SpecialToken: { id: "[SEP]", type_id: 0 } }],
        pair: [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { SpecialToken: { id: "[SEP]", type_id: 0 } }, { Sequence: { id: "B", type_id: 1 } }, { SpecialToken: { id: "[SEP]", type_id: 1 } }],
        special_tokens: { "[CLS]": { id: "[CLS]", ids: [2], tokens: ["[CLS]"] }, "[SEP]": { id: "[SEP]", ids: [3], tokens: ["[SEP]"] } } },
    model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab: { "[PAD]": 0, "[UNK]": 1, "[CLS]": 2, "[SEP]": 3, a: 4, b: 5, c: 6, ab: 7, "##c": 8, "\u{1F600}": 9 } },
    ...extra,
});

t.test("pairs: typeIds, offsets of both sequences in UTF-16 units, truncation, options", async (a) => {
    const tok = load(mini({}));
    const f = tok.encodeFull("\u{1F600} ab", { pair: "c \u{1F600}" });
    a.deep(arr(f.ids), [2, 9, 7, 3, 6, 9, 3]);
    a.deep(arr(f.typeIds), [0, 0, 0, 0, 1, 1, 1]);
    a.deep(arr(f.offsets), [0, 0, 0, 2, 3, 5, 0, 0, 0, 1, 2, 4, 0, 0]);
    a.deep(arr(f.specialMask), [1, 0, 0, 1, 0, 0, 1]);
    a.deep(arr(tok.encode("ab", { pair: "c", addSpecialTokens: false })), [7, 6]);
    a.eq(tok.count("ab", { pair: "c" }), 5);
    const out = new Uint32Array(8);
    const r = tok.encodeInto(out, "ab", { pair: "c" });
    a.deep([r.read, r.written], [3, 5]);
    a.deep(arr(out.subarray(0, 5)), [2, 7, 3, 6, 3]);
    a.deep(arr(tok.encode("a b", { pair: "c", maxLength: 5 })), [2, 4, 3, 6, 3]);
    a.deep(arr(tok.encode("a b c", { pair: "a", maxLength: 6 })), [2, 4, 5, 3, 4, 3]);
    a.deep(arr(tok.encodeFull("a", { pair: new Uint8Array([99]) }).offsets), [0, 0, 0, 1, 0, 0, 0, 1, 0, 0]);
    a.deep(arr(tok.encodeFull("\u{1F600} ab", { pair: te.encode("\u{1F600} c") }).offsets), [0, 0, 0, 2, 3, 5, 0, 0, 0, 4, 5, 6, 0, 0], "a string and a byte view: UTF-16 units for the first, bytes for the second");
    a.throws(() => tok.encode("a", { pair: 5 }), TypeError);
    a.throws(() => tok.encodeBatch(["a"], { pair: "b" }), TypeError);
    await a.rejects(tok.encodeOffload("a", { pair: "b" }), TypeError);
    a.throws(() => load(mini({ post_processor: { type: "TemplateProcessing", single: [{ Sequence: { id: "A", type_id: 0 } }], special_tokens: {} } })).encode("a", { pair: "b" }), TypeError);
    a.throws(() => tok.encode("a", { pair: { toString() { throw new Error("hostile"); } } }), Error);
    let touched = 0;
    a.throws(() => tok.encode("a", { get pair() { touched++; throw new Error("getter"); } }), Error);
    a.eq(touched, 1);
    const tr = load(mini({ truncation: { max_length: 5, strategy: "OnlyFirst", stride: 0, direction: "Right" } }));
    a.deep(arr(tr.encode("a b c", { pair: "a" })), [2, 4, 3, 4, 3]);
    a.throws(() => tr.encode("a", { pair: "a b c ab" }), RangeError);
    a.deep(arr(load(mini({})).encodeFull("a", { pair: "b" }).typeIds), [0, 0, 0, 1, 1]);
});

t.test("BPE from tokenizer.json: merges as ranks, byte fallback, dropout and unknown merges are named errors, ids from 2^24 decode", (a) => {
    const spec = {
        model: { type: "BPE", unk_token: null, vocab: { a: 0, b: 1, ab: 2, "<0x41>": 3, big: 20000000 }, merges: ["a b"], byte_fallback: true, fuse_unk: false },
        pre_tokenizer: { type: "WhitespaceSplit" },
    };
    const tok = load(spec);
    a.eq(tok.model, "bpe");
    a.deep(arr(tok.encode("ab A ba")), [2, 3, 1, 0]);
    a.eq(tok.vocabSize, 20000001);
    a.eq(tok.decode([20000000]), "big");
    a.eq(tok.decode(new Uint32Array([20000000, 2])), "big ab", "no decoder: tokens joined by a space");
    a.throws(() => tok.decode([4294967296]), RangeError);
    a.throws(() => tok.decode([-1]), RangeError);
    const withIgnore = load({ ...spec, model: { ...spec.model, ignore_merges: true, vocab: { ...spec.model.vocab, ba: 9 } } });
    a.deep(arr(withIgnore.encode("ba")), [9]);
    for (const [mut, re, cls] of [
        [(s) => { s.model.dropout = 0.2; }, /unsupported BPE dropout/, TypeError],
        [(s) => { s.model.merges = ["a z"]; }, /merge token is not in the vocabulary/, SyntaxError],
        [(s) => { s.model.merges = ["a  b"]; }, /BPE merge is malformed/, SyntaxError],
        [(s) => { s.model.merges = "x"; }, /BPE merges is not an array/, SyntaxError],
        [(s) => { s.model.vocab.a = -2; }, /BPE vocab id/, SyntaxError],
        [(s) => { s.pre_tokenizer = { type: "Split", pattern: { Regex: "a+b" }, behavior: "Isolated", invert: false }; }, /unsupported Split regex/, TypeError],
        [(s) => { s.normalizer = { type: "Replace", pattern: { Regex: "\\s+" }, content: " " }; }, /unsupported Replace regex/, TypeError],
        [(s) => { s.decoder = { type: "Fuse" }; }, /unsupported decoder Fuse/, TypeError],
    ]) {
        const s = JSON.parse(JSON.stringify(spec));
        mut(s);
        const e = a.throws(() => load(s), cls);
        a.match(String(e && e.message), re);
    }
    const arrayMerges = load({ ...spec, model: { ...spec.model, merges: [["a", "b"]] } });
    a.deep(arr(arrayMerges.encode("ab")), [2]);
    a.deep(arr(load({ ...spec, model: { ...spec.model, vocab: { ...spec.model.vocab, "[UNK]": 7 }, unk_token: "[UNK]", byte_fallback: false } }).encode("a z")), [0, 7]);
    a.deep(arr(load({ ...spec, model: { ...spec.model, byte_fallback: false } }).encode("z")), [], "an unknown character without an unk token produces no token (as tokenizers)");
});
await t.run();
