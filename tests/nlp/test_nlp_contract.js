// timeout: 600
// flags: --test-hooks
// covers: contract dyna:nlp.* -- cases derived from the d.ts only, against independent models
// ORACLE: every encoding path agrees with encode; decode, normalize and sketches follow their documented identities.
import * as N from "dyna:nlp";
import { check, rnd, done, err, rej } from "../lib/contract.js";
const { Tokenizer } = N;
const te = new TextEncoder();
const ATOMS = ["a", "b", "c", "ab", "bc", " ", "  ", "\n", "\t", "1", "23", ".", ",", "'s", "é", "é", "日", "한", "각", "ﬁ", "Å", "Å", "İ", "😀", "👨‍👩‍👧", "​", "̀", "̖", "ͅ", "؀", "\u0000", "[CLS]", "[X]", "▁", "##", "ǅ", "Σ", "ẞ", "�", "ヴ", "ﾞ"];
const text = (m = 24) => { let s = ""; for (let i = rnd(m); i > 0; i--) s += ATOMS[rnd(ATOMS.length)]; return s; };
const arr = (x) => Array.from(x);

for (let i = 0; i < 4000; i++) {
    const s = text(30) + (rnd(8) ? "" : String.fromCharCode(0x300 + rnd(0x2000)) + String.fromCharCode(rnd(0xD7FF)));
    for (const form of ["NFC", "NFD", "NFKC", "NFKD"]) {
        const a = N.UnicodeNormalize(s, form), b = s.normalize(form);
        check("UnicodeNormalize agrees with String.prototype.normalize " + form, a === b, JSON.stringify(s) + " -> " + JSON.stringify(a) + " want " + JSON.stringify(b));
        check("UnicodeNormalize bytes agrees " + form, new TextDecoder().decode(N.UnicodeNormalize(te.encode(s), form)) === a, JSON.stringify(s));
    }
}

let tik = "";
for (let i = 0; i < 256; i++) tik += btoa(String.fromCharCode(i)) + " " + i + "\n";
["ab", "bc", "abc", "  ", "1", "23"].forEach((w, i) => { if (w.length > 1) tik += btoa(w) + " " + (256 + i) + "\n"; });
const special = { "<|e|>": 300 };
const HF = (model, normalizer, pre, extra) => ({ added_tokens: [{ id: 90, content: "[CLS]", special: true }, { id: 91, content: "[X]", lstrip: true, rstrip: true }], normalizer, pre_tokenizer: pre, model, ...extra });
const WPV = { "[UNK]": 0, a: 1, b: 2, c: 3, ab: 4, "##b": 5, "##c": 6, "##a": 7, é: 8, "日": 9, ",": 10, ".": 11 };
const bytes = {}; for (let i = 0; i < 256; i++) bytes["<0x" + i.toString(16).toUpperCase().padStart(2, "0") + ">"] = 100 + i;
const tmpl = { type: "TemplateProcessing", single: [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }], pair: [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { Sequence: { id: "B", type_id: 1 } }],
    special_tokens: { "[CLS]": { id: "[CLS]", ids: [90], tokens: ["[CLS]"] } } };
const pad = { strategy: "BatchLongest", direction: "Right", pad_id: 0, pad_type_id: 0, pad_token: "[UNK]" };
const WP = { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 20, vocab: WPV };
const NORMS = [null, { type: "BertNormalizer", clean_text: true, handle_chinese_chars: true, strip_accents: null, lowercase: true }, { type: "NFKC" }, { type: "Lowercase" }, { type: "Replace", pattern: { String: "a" }, content: "bbbb" }, { type: "Replace", pattern: { String: "a" }, content: "" },
    { type: "Strip", strip_left: true, strip_right: true }, { type: "Prepend", prepend: "▁" }, { type: "Sequence", normalizers: [{ type: "NFD" }, { type: "StripAccents" }, { type: "Lowercase" }] }];
const PRES = [null, { type: "WhitespaceSplit" }, { type: "BertPreTokenizer" }, { type: "Whitespace" }, { type: "Metaspace", replacement: "▁", prepend_scheme: "always" }, { type: "ByteLevel", add_prefix_space: true, use_regex: true, trim_offsets: true }, { type: "Digits", individual_digits: false }, { type: "Punctuation" },
    { type: "Split", pattern: { String: " " }, behavior: "MergedWithNext", invert: false }];
const MODELS = [WP,
    { type: "BPE", byte_fallback: true, vocab: { a: 1, b: 2, ab: 3, ...bytes }, merges: ["a b"] },
    { type: "BPE", byte_fallback: true, unk_token: "u", continuing_subword_prefix: "##", end_of_word_suffix: "</w>", fuse_unk: true, vocab: { u: 0, a: 1, "##b": 2, "##ab": 3, ...bytes }, merges: [] },
    { type: "BPE", unk_token: "u", end_of_word_suffix: "</w>", vocab: { u: 0, a: 1, "b</w>": 2, "ab</w>": 3 }, merges: [] },
    { type: "Unigram", unk_id: 0, byte_fallback: true, vocab: [["<unk>", 0], ["a", -2], ["b", -3], ["ab", -4], ["▁", -1], ...Object.keys(bytes).map((k) => [k, -9])] }];
const toks = [["tiktoken", Tokenizer.fromTiktoken(te.encode(tik), { special })]];
const rejected = new Set();
for (let m = 0; m < MODELS.length; m++) for (let n = 0; n < NORMS.length; n++) for (let p = 0; p < PRES.length; p++) {
    const spec = HF(MODELS[m], NORMS[n], PRES[p], { post_processor: (m + n + p) % 2 ? tmpl : null, padding: (m + p) % 3 ? null : pad });
    try { toks.push(["hf m" + m + " n" + n + " p" + p, Tokenizer.fromJSON(te.encode(JSON.stringify(spec)))]); } catch (e) { rejected.add(e.name + ": " + e.message); }
}
console.log("tokenizers built " + toks.length + "; rejected kinds: " + [...rejected].slice(0, 5).join(" | "));
for (const [tag, tok] of toks) {
    const hf = tag !== "tiktoken", kind = hf ? tag.split(" ")[1] : "tik";
    const inputs = ["", " ", "a", "[X]", " [X] ", ...Array.from({ length: hf ? 25 : 600 }, () => text())];
    let all;
    try { all = inputs.map((s) => arr(tok.encode(s))); } catch (e) { check("encode throws " + kind, false, tag + " " + e.message); continue; }
    for (let i = 0; i < inputs.length; i++) {
        const s = inputs[i], want = all[i];
        try {
            check("encode of bytes equals string " + kind, arr(tok.encode(te.encode(s))).join() === want.join(), tag + " " + JSON.stringify(s));
            const c = tok.count(s);
            if (!hf) check("count equals length", c === want.length, JSON.stringify(s));
            else {
                const f = tok.encodeFull(s);
                check("encodeFull ids equal encode " + kind, arr(f.ids).join() === want.join(), tag + " " + JSON.stringify(s));
                check("encodeFull arrays have one length " + kind, f.offsets.length === 2 * f.ids.length && f.typeIds.length === f.ids.length && f.specialMask.length === f.ids.length && f.attentionMask.length === f.ids.length, tag);
                for (let k = 0; k < f.ids.length; k++) check("offsets inside the string " + kind, f.offsets[2 * k] <= f.offsets[2 * k + 1] && f.offsets[2 * k + 1] <= s.length, tag + " " + JSON.stringify(s) + " " + f.offsets[2 * k] + "," + f.offsets[2 * k + 1] + " len " + s.length);
                check("count equals length without padding " + kind, c === arr(tok.encode(s, { padding: false })).length, tag + " " + JSON.stringify(s) + " " + c);
                const max = 1 + rnd(6), t = tok.encode(s, { maxLength: max, padding: false });
                check("maxLength bounds the ids " + kind, t.length <= Math.max(max, 1), tag + " max " + max + " got " + t.length);
                check("padTo reaches the length " + kind, tok.encode(s, { padTo: 40 }).length === Math.max(40, want.length), tag);
                const p = text(8);
                try {
                    const pf = tok.encodeFull(s, { pair: p });
                    for (let k = 0; k < pf.ids.length; k++) { const lim = pf.typeIds[k] ? p.length : Math.max(s.length, p.length); check("pair offsets inside a string " + kind, pf.offsets[2 * k + 1] <= lim, tag + " " + JSON.stringify([s, p])); }
                } catch (e) { check("pair error is TypeError or RangeError " + kind, e instanceof TypeError || e instanceof RangeError, tag + " " + e.message); }
            }
            const out = new Uint32Array(want.length + 64), r = tok.encodeInto(out, s);
            check("encodeInto equals encode " + kind, arr(out.subarray(0, r.written)).join() === want.join(), tag + " " + JSON.stringify(s) + " " + r.written + "/" + want.length);
            const d = tok.decode(want), db = tok.decodeBytes(want);
            check("decode matches decodeBytes " + kind, new TextDecoder().decode(db) === d, tag);
            if (!hf && !s.includes("[X]") && !s.includes("�")) check("decode inverts encode", d === new TextDecoder().decode(te.encode(s)), JSON.stringify(s) + " -> " + JSON.stringify(d));
        } catch (e) { check("call throws " + kind, e instanceof RangeError && /not in the vocabulary|disallowed/.test(e.message), tag + " " + JSON.stringify(s) + " " + e.name + ": " + e.message); }
    }
    if (!hf) for (const s of inputs.slice(0, 200)) {
        let got = [], rest = s;
        const buf = new Uint32Array(1 + rnd(5));
        for (let guard = 0; guard < 500 && rest.length; guard++) { const r = tok.encodeInto(buf, rest); if (!r.read) break; got.push(...buf.subarray(0, r.written)); rest = rest.slice(r.read); }
        if (!rest.length) check("resumed encodeInto equals encode", got.join() === arr(tok.encode(s)).join(), JSON.stringify(s));
    }
    try {
        const unpadded = hf ? { padding: false } : undefined;
        const batch = tok.encodeBatch(inputs, unpadded);
        const bi = batch.findIndex((x, i) => arr(x).join() !== all[i].join()); check("encodeBatch equals encode " + kind, bi < 0, tag + " " + JSON.stringify(inputs[bi]) + " batch " + (bi >= 0 && arr(batch[bi])) + " encode " + (bi >= 0 && all[bi]));
        check("encodeOffload equals encode " + kind, arr(await tok.encodeOffload(inputs.at(-1))).join() === all.at(-1).join(), tag);
        check("encodeBatchOffload equals encode " + kind, (await tok.encodeBatchOffload(inputs, unpadded)).every((x, i) => arr(x).join() === all[i].join()), tag);
        if (hf) {
            const m = tok.encodeBatchFull(inputs, { offsets: true }), m2 = await tok.encodeBatchFullOffload(inputs, { offsets: true });
            check("encodeBatchFull and Offload agree " + kind, m.length === m2.length && arr(m.ids).join() === arr(m2.ids).join() && arr(m.offsets).join() === arr(m2.offsets).join() && arr(m.lengths).join() === arr(m2.lengths).join(), tag);
            for (let i = 0; i < inputs.length; i++) {
                const one = arr(tok.encode(inputs[i], { padding: false })), n = m.lengths[i];
                const row = arr(m.ids.subarray(i * m.length, (i + 1) * m.length));
                const live = row.filter((_, k) => m.attentionMask[i * m.length + k]);
                check("encodeBatchFull row equals encode " + kind, n === one.length && live.join() === one.join(), tag + " " + JSON.stringify(inputs[i]) + " lengths " + n + " vs " + one.length);
            }
        }
    } catch (e) { check("batch call throws " + kind, false, tag + " " + e.name + ": " + e.message); }
}

const BAD = [null, true, false, 0, 1, -1, 1.5, 4294967296, 1e308, "", "x", [], [1], [[]], {}, { type: "x" }, [null]];
const paths = (o, p, out) => { if (o && typeof o === "object") for (const k of Object.keys(o)) { out.push([...p, k]); if (!/vocab/.test(k) || rnd(4) === 0) paths(o[k], [...p, k], out); } return out; };
const seeds = [HF(WP, NORMS[1], PRES[2], { post_processor: tmpl, padding: pad, truncation: { max_length: 8, stride: 0, strategy: "LongestFirst", direction: "Right" }, decoder: { type: "WordPiece", prefix: "##", cleanup: true } }),
    HF(MODELS[2], NORMS[4], PRES[4], { decoder: { type: "Metaspace", replacement: "▁", prepend_scheme: "always" } }), HF(MODELS[4], NORMS[7], PRES[5], { post_processor: { type: "RobertaProcessing", sep: ["[CLS]", 90], cls: ["[CLS]", 90] }, decoder: { type: "ByteLevel" } })];
let loaded = 0;
for (let i = 0; i < 6000; i++) {
    const spec = structuredClone(seeds[i % seeds.length]), all = paths(spec, [], []);
    for (let e = rnd(3); e >= 0; e--) {
        const p = all[rnd(all.length)];
        let o = spec; for (const k of p.slice(0, -1)) o = o?.[k];
        if (!o || typeof o !== "object") continue;
        const k = p.at(-1);
        if (rnd(4) === 0) delete o[k]; else o[k] = structuredClone(BAD[rnd(BAD.length)]);
    }
    let tok;
    try { tok = Tokenizer.fromJSON(te.encode(JSON.stringify(spec))); } catch (e) { check("fromJSON error class", e instanceof SyntaxError || e instanceof TypeError || e instanceof RangeError, e.name + ": " + e.message); continue; }
    loaded++;
    for (const s of ["", "ab abc é 日 [X] 12.", text()]) {
        for (const f of [() => tok.encodeFull(s), () => tok.encodeFull(s, { pair: "ab" }), () => tok.decode(tok.encode(s)), () => tok.encodeBatchFull([s, s])]) {
            const e = err(f);
            check("mutated tokenizer error class", !e || e instanceof SyntaxError || e instanceof TypeError || e instanceof RangeError, e && e.name + ": " + e.message);
        }
    }
}
console.log("mutated specs loaded " + loaded);

const feats = [{}, { feature: "char", size: 4 }, { size: 16, seed: 1n << 63n }, { size: 1, seed: 7 }];
const docs = ["", " ", "a", ...Array.from({ length: 150 }, () => text(60))];
for (const o of feats) {
    const mh = N.MinHashBatch(docs, o), sh = N.SimHashBatch(docs, o);
    check("MinHashBatchOffload equals batch", arr(await N.MinHashBatchOffload(docs, o)).join() === arr(mh).join());
    check("SimHashBatchOffload equals batch", arr(await N.SimHashBatchOffload(docs, o)).join() === arr(sh).join());
    docs.forEach((s, i) => {
        check("MinHash equals batch row", arr(N.MinHash(s, o)).join() === arr(mh.subarray(i * 128, i * 128 + 128)).join(), JSON.stringify(s));
        check("SimHash equals batch element", N.SimHash(s, o) === sh[i], JSON.stringify(s));
        check("features ignore case of ASCII and NFKC form", N.SimHash(s.normalize("NFKC"), o) === N.SimHash(s, o), JSON.stringify(s));
    });
}
for (let it = 0; it < 300; it++) {
    const h = BigUint64Array.from({ length: rnd(700) }, () => BigInt(rnd(1000)) * 0x9E3779B97F4A7C15n);
    const w = Int32Array.from(h, () => rnd(9) - 4);
    for (const weights of [undefined, w]) {
        let want = 0n;
        for (let b = 0n; b < 64n; b++) { let s = 0; h.forEach((x, i) => (s += ((x >> b) & 1n ? 1 : -1) * (weights ? weights[i] : 1))); if (s > 0) want |= 1n << b; }
        check("SimHashOfHashes equals the d.ts definition", N.SimHashOfHashes(h, weights) === want, h.length);
    }
    const shuffled = BigUint64Array.from([...h, ...h.slice(0, 40)].sort(() => rnd(3) - 1));
    check("MinHashOfHashes ignores order and repeats", arr(N.MinHashOfHashes(h)).join() === arr(N.MinHashOfHashes(shuffled)).join(), h.length);
}
done("nlp black box");
