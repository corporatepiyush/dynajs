// covers: contract dyna:nlp.Tokenizer.fromJSON -- rule 18: hostile valueOf/toString/getters and Proxies in options and texts, NUL bytes, limit edges (0, max, max+1), detached views,
// re-entrancy, close from inside a getter, hostile batches. Templates: tests/api/test_api_length_conversion.js, test_nlp_hostile.js (the tiktoken twin of this file).
// Oracle: a hostile call throws exactly the sentinel (or the documented TypeError/RangeError) and the tokenizer still encodes the same ids afterwards.
// Forced allocation failure and the one-shot interrupt are in test_nlp_isweep.c (the json cases); GC and close with jobs in flight are in test_nlp_hf_async.js.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";

const t = suite("nlp-hf-hostile");
const SENT = new Error("sentinel");
const te = new TextEncoder();
const spec = () => ({
    added_tokens: [{ id: 0, content: "[PAD]", special: true }, { id: 1, content: "[UNK]", special: true }, { id: 2, content: "[CLS]", special: true }, { id: 3, content: "[SEP]", special: true }],
    normalizer: { type: "BertNormalizer", clean_text: true, handle_chinese_chars: true, strip_accents: null, lowercase: true },
    pre_tokenizer: { type: "BertPreTokenizer" },
    post_processor: { type: "TemplateProcessing", single: [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { SpecialToken: { id: "[SEP]", type_id: 0 } }], pair: [],
        special_tokens: { "[CLS]": { id: "[CLS]", ids: [2], tokens: ["[CLS]"] }, "[SEP]": { id: "[SEP]", ids: [3], tokens: ["[SEP]"] } } },
    decoder: { type: "WordPiece", prefix: "##", cleanup: true },
    model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab: { "[PAD]": 0, "[UNK]": 1, "[CLS]": 2, "[SEP]": 3, a: 4, b: 5, "##b": 6, ab: 7 } },
});
const mk = () => Tokenizer.fromJSON(te.encode(JSON.stringify(spec())));
const WANT = Array.from(mk().encode("ab b"));
const same = (a, tok) => a.deep(Array.from(tok.encode("ab b")), WANT, "the tokenizer still works after the hostile call");
const raises = (fn) => { try { fn(); return "returned"; } catch (e) { return e; } };

t.test("hostile option getters and coercions: the sentinel comes back, state is intact", (a) => {
    const tok = mk();
    for (const key of ["addSpecialTokens", "maxLength", "truncateSide", "padTo", "padSide"]) {
        const o = {};
        Object.defineProperty(o, key, { enumerable: true, get() { throw SENT; } });
        for (const call of [() => tok.encode("a", o), () => tok.count("a", o), () => tok.encodeFull("a", o), () => tok.encodeInto(new Uint32Array(8), "a", o)])
            a.eq(raises(call), SENT, key);
        a.eq(raises(() => tok.encodeBatch(["a"], o)), SENT, key + " in a batch");
    }
    for (const key of ["maxLength", "padTo"]) {
        a.eq(raises(() => tok.encode("a", { [key]: { valueOf() { throw SENT; } } })), SENT, key + " valueOf");
        a.eq(raises(() => tok.encode("a", { [key]: { toString() { throw SENT; } } })), SENT, key + " toString");
        a.eq(raises(() => tok.encode("a", { [key]: Symbol("x") })).constructor, TypeError, key + " Symbol");
        a.eq(raises(() => tok.encode("a", { [key]: 10n })).constructor, TypeError, key + " BigInt");
    }
    a.eq(raises(() => tok.encode("a", { addSpecialTokens: { valueOf() { throw SENT; } } })), "returned", "a boolean option is a truthiness test: no coercion hook runs");
    a.eq(raises(() => tok.encode("a", new Proxy({}, { ownKeys() { throw SENT; } }))), SENT, "ownKeys trap");
    a.eq(raises(() => tok.encode("a", new Proxy({ maxLength: 4 }, { get() { throw SENT; } }))), SENT, "get trap");
    a.eq(raises(() => tok.decode([4], { get skipSpecialTokens() { throw SENT; } })), SENT);
    same(a, tok);
});

t.test("byte_fallback with affixes: ids keep one per byte, offsets stay inside the text", (a) => {
    const suf = "x".repeat(300);
    for (const affix of [{ end_of_word_suffix: suf }, { continuing_subword_prefix: suf }]) {
        const tok = Tokenizer.fromJSON(te.encode(JSON.stringify({ model: { type: "BPE", byte_fallback: true, ...affix, vocab: { a: 0, "<0x62>": 1, "<0x78>": 2 }, merges: [] },
            pre_tokenizer: { type: "Metaspace", replacement: "\u2581", prepend_scheme: "never" } })));
        const text = affix.end_of_word_suffix ? "b" : "ab";
        const r = tok.encodeFull(text);
        a.eq(r.ids.length, affix.end_of_word_suffix ? 301 : 302, "one id per byte of prefix, character and suffix");
        let bad = 0;
        for (let i = 0; i < r.ids.length; i++) if (!(r.offsets[2 * i] < r.offsets[2 * i + 1] && r.offsets[2 * i + 1] <= text.length)) bad++;
        a.eq(bad, 0, "offsets outside the text");
    }
});

t.test("added token flags must be booleans", (a) => {
    for (const key of ["special", "lstrip", "rstrip", "single_word", "normalized"]) {
        for (const bad of [1, "yes", [], {}]) {
            const s = spec();
            s.added_tokens[0][key] = bad;
            const e = raises(() => Tokenizer.fromJSON(te.encode(JSON.stringify(s))));
            a.ok(e instanceof Error && /added token flag/.test(e.message), key + " " + JSON.stringify(bad) + " -> " + e);
        }
    }
    const s = spec();
    s.added_tokens[0].normalized = true;
    const e = raises(() => Tokenizer.fromJSON(te.encode(JSON.stringify(s))));
    a.ok(/normalizer is not supported \(/.test(e.message), e.message);
});

t.test("limit edges: 0, 1, max, max + 1, fractions, NaN", (a) => {
    const tok = mk();
    for (const key of ["maxLength", "padTo"]) {
        for (const bad of [0, -1, 2 ** 24 + 1, 2 ** 31, 2 ** 53, Infinity, -Infinity, NaN]) {
            const e = raises(() => tok.encode("a", { [key]: bad }));
            a.ok(e instanceof RangeError, key + " " + bad + " -> " + e);
        }
        a.deep(Array.from(tok.encode("a", { [key]: 1 })), key === "maxLength" ? [2, 3] : [2, 4, 3]);
        a.deep(Array.from(tok.encode("a", { [key]: 3.9 })), key === "maxLength" ? [2, 4, 3] : [2, 4, 3], "a fraction truncates");
        a.deep(Array.from(tok.encode("a", { [key]: "3" })), [2, 4, 3], "a numeric string is coerced like any number option");
    }
    a.eq(tok.encode("a", { padTo: 2 ** 24 }).length, 2 ** 24, "padTo at the maximum is honoured");
    a.eq(tok.count("a", { padTo: 2 ** 24 }), 2 ** 24);
    for (const bad of ["up", "", "LEFT", 1, null, {}]) {
        a.ok(raises(() => tok.encode("a", { truncateSide: bad })) instanceof Error, "truncateSide " + JSON.stringify(bad));
        a.ok(raises(() => tok.encode("a", { padSide: bad })) instanceof Error, "padSide " + JSON.stringify(bad));
    }
    a.throws(() => tok.encode("a", { padding: "longest" }), TypeError, "padding is a batch option");
    a.throws(() => tok.encodeBatch(["a"], { padding: "shortest" }), RangeError);
    a.throws(() => tok.encodeBatch(["a"], { padding: 1 }), TypeError);
    a.throws(() => tok.encode("a", 5), TypeError);
    a.throws(() => tok.encode("a", "x"), TypeError);
    a.throws(() => tok.encode("a", { unknownKey: 1 }), TypeError);
    same(a, tok);
});

t.test("texts are never coerced; NUL bytes and invalid UTF-8", (a) => {
    const tok = mk();
    let calls = 0;
    const evil = { toString() { calls++; return "a"; }, valueOf() { calls++; return "a"; }, [Symbol.toPrimitive]() { calls++; return "a"; } };
    for (const fn of [() => tok.encode(evil), () => tok.count(evil), () => tok.encodeFull(evil), () => tok.encodeInto(new Uint32Array(4), evil), () => tok.encode(new String("a")), () => tok.encode(["a"]), () => tok.encode(null), () => tok.encode(1n)])
        a.ok(raises(fn) instanceof TypeError, "TypeError");
    a.eq(calls, 0, "no coercion hook ran");
    a.deep(Array.from(tok.encode("a\u0000b")), [2, 7, 3], "a NUL is cleaned away by BertNormalizer, so a and b join into the word ab");
    a.deep(Array.from(tok.encode(te.encode("a\u0000b"))), Array.from(tok.encode("a\u0000b")));
    a.throws(() => tok.encode(Uint8Array.of(0xc3, 0x28)), RangeError);
    a.throws(() => tok.encode(Uint8Array.of(0xed, 0xa0, 0x80)), RangeError, "an encoded surrogate");
    a.throws(() => tok.encode(Uint8Array.of(0xf5, 0x80, 0x80, 0x80)), RangeError);
    a.deep(Array.from(tok.encode("\ud800")), Array.from(tok.encode("�")), "a lone surrogate string is U+FFFD");
    a.throws(() => Tokenizer.fromJSON("x\u0000y.json"), TypeError, "NUL in a path");
    a.throws(() => Tokenizer.fromJSON(Uint8Array.from([...te.encode('{"a":"'), 0, ...te.encode('"}')])), SyntaxError, "a raw NUL inside a JSON string");
    same(a, tok);
});

t.test("re-entrancy and close from inside a getter", (a) => {
    const tok = mk();
    const re = { get maxLength() { tok.encode("ab"); tok.count("b"); tok.encodeFull("a"); return 6; } };
    a.deep(Array.from(tok.encode("ab b", re)), WANT, "a re-entrant call inside a getter");
    for (const call of [(o) => tok.encode("ab", o), (o) => tok.count("ab", o), (o) => tok.encodeFull("ab", o), (o) => tok.encodeBatch(["ab"], o), (o) => tok.encodeInto(new Uint32Array(8), "ab", o), (o) => tok.encodeOffload("ab", o), (o) => tok.decode([4], o)]) {
        const closer = { get addSpecialTokens() { tok.close(); return true; }, get skipSpecialTokens() { tok.close(); return true; } };
        let r;
        try { r = call(closer); } catch (e) { r = e; }
        if (r instanceof Promise) r.catch(() => {});
        a.ok(r instanceof TypeError || r instanceof Promise, "closing from inside a running method is refused: " + r);
        a.eq(tok.closed, false);
    }
    same(a, tok);
    tok.close();
    for (const m of ["encode", "count", "encodeFull", "decode", "decodeBytes"]) a.throws(() => tok[m]([4]), TypeError, m + " after close");
    a.throws(() => tok.vocabSize, TypeError);
    tok.close();
});

t.test("hostile batches: arrays, Proxies, mutation while reading, huge lengths", (a) => {
    const tok = mk();
    a.eq(raises(() => tok.encodeBatch(new Proxy(["a"], { get(tg, k) { if (k === "length") throw SENT; return tg[k]; } }))), SENT);
    a.eq(raises(() => tok.encodeBatch(new Proxy(["a"], { get(tg, k) { if (k === "0") throw SENT; return tg[k]; } }))), SENT);
    a.eq(raises(() => tok.encodeBatch(new Proxy(["a"], { get(tg, k) { return k === "length" ? { valueOf() { throw SENT; } } : tg[k]; } }))), SENT);
    a.throws(() => tok.encodeBatch(new Proxy([], { get(tg, k) { return k === "length" ? 2 ** 53 : tg[k]; } })), RangeError);
    a.throws(() => tok.encodeBatch([{ toString() { throw SENT; } }]), TypeError);
    a.throws(() => tok.encodeBatch("ab"), TypeError);
    a.throws(() => tok.encodeBatch(null), TypeError);
    a.throws(() => tok.encodeBatch(), TypeError);
    const mutating = [];
    Object.defineProperty(mutating, 0, { get() { mutating.length = 0; return "ab"; }, enumerable: true });
    mutating.length = 3;
    a.throws(() => tok.encodeBatch(mutating), TypeError, "later elements read as undefined");
    a.deep(tok.encodeBatch(["ab", Uint8Array.of(97), new Uint8ClampedArray([98])]).map((x) => Array.from(x)), [[2, 7, 3], [2, 4, 3], [2, 5, 3]]);
    a.deep(tok.encodeBatch([]), []);
    same(a, tok);
});

t.test("views: detached, aliased and shared buffers as text and as out", (a) => {
    const tok = mk();
    const buf = new ArrayBuffer(16);
    const u8 = new Uint8Array(buf);
    u8.set(te.encode("ab"));
    const view = u8.subarray(0, 2);
    a.deep(Array.from(tok.encode(view)), [2, 7, 3]);
    a.deep(Array.from(tok.encode(new DataView(buf, 0, 2))), [2, 7, 3]);
    a.deep(Array.from(tok.encode(buf.slice(0, 2))), [2, 7, 3]);
    const out = new Uint32Array(buf, 0, 4);
    out.fill(0);
    new Uint8Array(buf).set(te.encode("ab b"));
    const r = tok.encodeInto(new Uint32Array(buf, 0, 4), new Uint8Array(buf, 0, 4));
    a.deep({ ...r }, { read: 4, written: 4 }, "text aliased with out");
    a.deep(Array.from(new Uint32Array(buf, 0, 4)), [2, 7, 5, 3], "the text is read before the ids are written");
    a.throws(() => tok.encodeInto(new Uint32Array(0), "a"), RangeError);
    a.throws(() => tok.encodeInto(new Uint8Array(8), "a"), TypeError);
    a.throws(() => tok.encodeInto(null, "a"), TypeError);
    if (typeof SharedArrayBuffer !== "undefined") a.deep(Array.from(tok.encode(new Uint8Array(new SharedArrayBuffer(2)))), Array.from(tok.encode("\u0000\u0000")), "a SharedArrayBuffer view is read");
    if (ArrayBuffer.prototype.transfer) {
        const ab = new ArrayBuffer(8);
        const v = new Uint8Array(ab);
        ab.transfer();
        a.throws(() => tok.encode(v), TypeError, "a detached view");
        a.throws(() => tok.encodeInto(new Uint32Array(ab), "a"), TypeError);
    }
    same(a, tok);
});

t.test("construction: the constructor is private, sources are validated, fromJSON never mutates its argument", (a) => {
    a.throws(() => new Tokenizer(), TypeError);
    a.throws(() => Tokenizer.fromJSON(), TypeError);
    a.throws(() => Tokenizer.fromJSON(null), TypeError);
    a.throws(() => Tokenizer.fromJSON({}), TypeError);
    a.throws(() => Tokenizer.fromJSON(new Uint16Array(4)), TypeError);
    const bytes = te.encode(JSON.stringify(spec()));
    const copy = bytes.slice();
    const tok = Tokenizer.fromJSON(bytes);
    a.deep(Array.from(bytes), Array.from(copy), "the source bytes are untouched");
    bytes.fill(0x20);
    a.deep(Array.from(tok.encode("ab b")), WANT, "the tokenizer owns its data after load");
    const hostile = { get length() { throw SENT; } };
    a.ok(raises(() => Tokenizer.fromJSON(hostile)) instanceof TypeError);
    a.eq(Object.getPrototypeOf(tok), Tokenizer.prototype);
    a.deep(Object.keys(tok.specialTokens), ["[PAD]", "[UNK]", "[CLS]", "[SEP]"]);
    a.ne(tok.specialTokens, tok.specialTokens, "a fresh object on every read");
});

await t.run();
