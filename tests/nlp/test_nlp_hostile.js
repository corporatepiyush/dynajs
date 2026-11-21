// covers: contract dyna:nlp.Tokenizer -- rule 18: hostile valueOf/toString/getters and Proxies, NUL bytes, limit edges, detached and aliased buffers, close mid-call
// Templates: tests/api/test_api_length_conversion.js (a sentinel must come back unchanged), tests/api/test_api_tostring_abrupt.js (no coercion of a text argument).
// Oracle: every hostile call throws exactly the sentinel (or the documented TypeError/RangeError) and the tokenizer still encodes the same ids afterwards.
// Forced allocation failure and the one-shot interrupt are in test_nlp_isweep.c; GC with jobs in flight is in test_nlp_async.js.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import { tinyVocab } from "../lib/nlp-ref.js";

const t = suite("nlp-hostile");
const SENT = new Error("sentinel");
const mk = () => Tokenizer.fromTiktoken(tinyVocab(["ab", "bc", "abc"]), { special: { "<|e|>": 400, "<|f|>": 401 } });
const same = (a, tok, want) => a.deep(Array.from(tok.encode("abcabc")), want, "the tokenizer still works after the hostile call");
const WANT = (() => Array.from(mk().encode("abcabc")))();

t.test("hostile option getters: the sentinel comes back, state is intact", (a) => {
    const tok = mk();
    for (const key of ["allowedSpecial", "disallowedSpecial"]) {
        const o = {};
        Object.defineProperty(o, key, { enumerable: true, get() { throw SENT; } });
        for (const call of [() => tok.encode("a", o), () => tok.count("a", o), () => tok.encodeInto(new Uint32Array(4), "a", o), () => tok.encodeBatch(["a"], o)]) {
            let got;
            try { call(); got = "returned"; } catch (e) { got = e; }
            a.eq(got, SENT, key);
        }
    }
    same(a, tok, WANT);
});

t.test("a getter that re-enters or closes the tokenizer cannot corrupt the call", (a) => {
    const tok = mk();
    const re = { get allowedSpecial() { tok.encode("abc"); tok.count("zzz"); return ["<|e|>"]; } };
    a.deep(Array.from(tok.encode("a<|e|>", re)), Array.from(tok.encode("a<|e|>", { allowedSpecial: ["<|e|>"] })), "re-entrant encode inside a getter");
    const closer = { get allowedSpecial() { tok.close(); return "all"; } };
    a.throws(() => tok.encode("abc", closer), TypeError, "closing from inside a running method is refused");
    a.eq(tok.closed, false);
    same(a, tok, WANT);
    const tok2 = mk();
    const batch = ["ab", { toString() { throw SENT; } }];
    a.throws(() => tok2.encodeBatch(batch), TypeError, "a non-string element is a TypeError, not coerced");
    const mutating = [];
    Object.defineProperty(mutating, 0, { get() { mutating.length = 0; return "abc"; }, enumerable: true });
    mutating.length = 3;
    a.throws(() => tok2.encodeBatch(mutating), TypeError, "later elements read as undefined");
});

t.test("text arguments are never coerced", (a) => {
    const tok = mk();
    let calls = 0;
    const evil = { toString() { calls++; return "abc"; }, valueOf() { calls++; return "abc"; }, [Symbol.toPrimitive]() { calls++; return "abc"; } };
    for (const fn of [() => tok.encode(evil), () => tok.count(evil), () => tok.encodeInto(new Uint32Array(4), evil), () => tok.encode(new String("abc")), () => tok.encode(["a", "b"]), () => tok.encode(null), () => tok.encode(1n), () => tok.encode(Symbol("x"))]) {
        try { fn(); a.ok(false, "no throw"); } catch (e) { a.ok(e instanceof TypeError, "TypeError, got " + e); }
    }
    a.eq(calls, 0, "no toString, valueOf or Symbol.toPrimitive ran");
});

t.test("the Async methods reject instead of throwing", async (a) => {
    const tok = mk();
    let calls = 0;
    const evil = { toString() { calls++; return "abc"; } };
    await a.rejects(tok.encodeOffload(evil), TypeError);
    await a.rejects(tok.encodeOffload(Uint8Array.of(0xff)), RangeError);
    await a.rejects(tok.encodeOffload("<|e|>"), RangeError);
    await a.rejects(tok.encodeOffload("a", { allowedSpecial: "some" }), TypeError);
    await a.rejects(tok.encodeBatchOffload([evil]), TypeError);
    await a.rejects(tok.encodeBatchOffload(5), TypeError);
    await a.rejects(tok.encodeBatchOffload(["a", Uint8Array.of(0xc3)]), RangeError);
    for (const m of ["encodeOffload", "encodeBatchOffload"]) {
        await a.rejects(Tokenizer.prototype[m].call({}, "a"), TypeError, m + " on a foreign this");
        await a.rejects(Tokenizer.prototype[m].call(null, "a"), TypeError, m + " on null");
    }
    const lenThrows = new Proxy(["a"], { get(tg, k) { if (k === "length") throw SENT; return tg[k]; } });
    try { await tok.encodeBatchOffload(lenThrows); a.ok(false, "no rejection"); } catch (e) { a.eq(e, SENT, "the sentinel rejects"); }
    a.eq(calls, 0);
    a.deep(Array.from(await tok.encodeOffload("abcabc")), WANT);
});

t.test("Proxies as option arrays, id arrays and special maps", (a) => {
    const tok = mk();
    const lenThrows = new Proxy(["<|e|>"], { get(tg, k) { if (k === "length") throw SENT; return tg[k]; } });
    const lenValueOf = new Proxy(["<|e|>"], { get(tg, k) { return k === "length" ? { valueOf() { throw SENT; } } : tg[k]; } });
    const elemThrows = new Proxy(["<|e|>"], { get(tg, k) { if (k === "0") throw SENT; return tg[k]; } });
    for (const p of [lenThrows, lenValueOf, elemThrows]) {
        for (const key of ["allowedSpecial", "disallowedSpecial"]) {
            try { tok.encode("a", { [key]: p }); a.ok(false, "no throw"); } catch (e) { a.eq(e, SENT, key); }
        }
        try { tok.decode(p); a.ok(false, "no throw"); } catch (e) { a.eq(e, SENT, "decode ids"); }
    }
    const hugeLen = new Proxy([], { get(tg, k) { return k === "length" ? 2 ** 53 : tg[k]; } });
    a.throws(() => tok.decode(hugeLen), RangeError, "length 2^53");
    a.throws(() => tok.encode("a", { allowedSpecial: hugeLen }), RangeError);
    a.throws(() => tok.encodeBatch(hugeLen), RangeError);
    const keys = new Proxy({ "<|x|>": 500 }, { ownKeys() { throw SENT; } });
    try { Tokenizer.fromTiktoken(tinyVocab([]), { special: keys }); a.ok(false, "no throw"); } catch (e) { a.eq(e, SENT, "ownKeys trap"); }
    const val = new Proxy({ "<|x|>": 500 }, { get(tg, k) { if (k === "<|x|>") throw SENT; return tg[k]; } });
    try { Tokenizer.fromTiktoken(tinyVocab([]), { special: val }); a.ok(false, "no throw"); } catch (e) { a.eq(e, SENT, "value getter"); }
    const hv = { get special() { throw SENT; } };
    try { Tokenizer.fromTiktoken(tinyVocab([]), hv); a.ok(false, "no throw"); } catch (e) { a.eq(e, SENT, "special getter"); }
    same(a, tok, WANT);
});

t.test("id arrays: types, edges and hostile elements", (a) => {
    const tok = mk();
    a.eq(tok.decode([97, 98]), "ab");
    a.eq(tok.decode(new Uint32Array(0)), "");
    a.eq(tok.decode(Float64Array.of(97)), "a", "any typed array of integers works as an array-like");
    a.eq(tok.decode({ length: 1, 0: 97 }), "a", "an array-like object");
    a.throws(() => tok.decode([-1]), RangeError);
    a.throws(() => tok.decode([1.5]), RangeError);
    a.throws(() => tok.decode([NaN]), RangeError);
    a.throws(() => tok.decode([Infinity]), RangeError);
    a.throws(() => tok.decode([2 ** 24]), RangeError, "2^24 (max + 1)");
    a.throws(() => tok.decode([2 ** 24 - 1]), RangeError, "2^24-1 is in range but not in the vocabulary");
    a.throws(() => tok.decode([404]), RangeError, "an id that is not a token");
    a.throws(() => tok.decode(["97"]), TypeError);
    a.throws(() => tok.decode([{ valueOf() { return 97; } }]), TypeError, "no valueOf on an element");
    a.throws(() => tok.decode(97), TypeError);
    a.throws(() => tok.decode(), TypeError);
    a.throws(() => tok.decode(null), TypeError);
    a.throws(() => tok.decode([97, 98, 999999]), /index 2/);
    const e1 = { length: 2, get 0() { return 97; }, get 1() { throw SENT; } };
    try { tok.decode(e1); a.ok(false, "no throw"); } catch (e) { a.eq(e, SENT); }
    const ab = new ArrayBuffer(16), u = new Uint32Array(ab);
    ab.transfer();
    a.throws(() => tok.decode(u), TypeError, "a detached Uint32Array");
    a.deep(Array.from(tok.decodeBytes([97, 98, 400])), [97, 98, 60, 124, 101, 124, 62]);
    const bytes = (...b) => tok.decode(b);
    a.eq(bytes(0xff, 0xfe), "\ufffd\ufffd", "Python errors=replace: one U+FFFD per invalid byte");
    a.eq(bytes(0xf0, 0x9f), "\ufffd", "a truncated sequence is one U+FFFD");
    a.eq(bytes(0xed, 0xa0, 0x80), "\ufffd\ufffd\ufffd", "an encoded surrogate never reaches the string");
    a.eq(bytes(0x61, 0x80, 0x62), "a\ufffdb", "the byte after a stray continuation byte is kept");
    a.eq(bytes(0xf4, 0x90, 0x80, 0x80), "\ufffd\ufffd\ufffd\ufffd");
    a.eq(bytes(0xe2, 0x82, 0x41), "\ufffdA");
});

t.test("encodeInto: output and text buffers", (a) => {
    const tok = mk();
    a.throws(() => tok.encodeInto([], "a"), TypeError);
    a.throws(() => tok.encodeInto(new Int32Array(4), "a"), TypeError, "Int32Array is not Uint32Array");
    a.throws(() => tok.encodeInto(new Uint8Array(16), "a"), TypeError);
    a.throws(() => tok.encodeInto(undefined, "a"), TypeError);
    const ab = new ArrayBuffer(32), out = new Uint32Array(ab);
    ab.transfer();
    a.throws(() => tok.encodeInto(out, "a"), TypeError, "detached output");
    const buf = new ArrayBuffer(64);
    const u32 = new Uint32Array(buf, 0, 8), u8 = new Uint8Array(buf, 0, 12);
    u8.set(new TextEncoder().encode("abcabcabcabc"));
    const r = tok.encodeInto(u32, u8);
    a.deep({ ...r }, { read: 12, written: 4 }, "text and output share one ArrayBuffer");
    a.deep(Array.from(u32.subarray(0, 4)), Array.from(tok.encode("abcabcabcabc")), "the text was read before it was overwritten");
    const wide = new Uint32Array(new SharedArrayBuffer(32));
    a.deep({ ...tok.encodeInto(wide, "abc") }, { read: 3, written: 1 }, "a shared buffer output");
    const frozen = Object.freeze(new Uint32Array(0));
    a.deep({ ...tok.encodeInto(frozen, "a") }, { read: 0, written: 0 });
});

t.test("NUL bytes, surrogates and large text", (a) => {
    const tok = mk();
    a.deep(Array.from(tok.encode("a\0b\0")), [97, 0, 98, 0]);
    a.eq(tok.decode(tok.encode("a\0b")), "a\0b");
    a.deep(Array.from(tok.encode("\ud800")), Array.from(tok.encode("�")), "lone high surrogate");
    a.deep(Array.from(tok.encode("\udc00x")), Array.from(tok.encode("�x")), "lone low surrogate");
    a.deep(Array.from(tok.encode("😀")), Array.from(tok.encode("\u{1F600}")), "a valid pair");
    a.throws(() => tok.encode(Uint8Array.of(0xed, 0xa0, 0x80)), RangeError, "an encoded surrogate in bytes");
    a.throws(() => tok.encode(Uint8Array.of(0xc0, 0x80)), RangeError, "overlong NUL");
    a.throws(() => tok.encode(Uint8Array.of(0xf4, 0x90, 0x80, 0x80)), RangeError, "above U+10FFFF");
    a.deep(Array.from(tok.encode(Uint8Array.of(0xf4, 0x8f, 0xbf, 0xbf))), Array.from(tok.encode("\u{10ffff}")), "U+10FFFF");
    const big = "abc ".repeat(1 << 20);
    a.eq(tok.count(big), tok.encode(big).length);
});

t.test("the class surface", (a) => {
    a.throws(() => new Tokenizer(), TypeError);
    const tok = mk();
    for (const m of ["encode", "count", "encodeInto", "encodeBatch", "decode", "decodeBytes"]) {
        a.throws(() => Tokenizer.prototype[m].call({}), TypeError, m + " on a foreign this");
        a.throws(() => Tokenizer.prototype[m].call(null), TypeError, m + " on null");
    }
    for (const g of ["vocabSize", "pattern", "specialTokens", "closed"]) a.throws(() => Object.getOwnPropertyDescriptor(Tokenizer.prototype, g).get.call({}), TypeError, g);
    class Sub extends Tokenizer {}
    a.ok(tok instanceof Tokenizer);
    a.ok(Object.getOwnPropertyNames(Tokenizer).includes("fromTiktoken") && Object.getOwnPropertyNames(Tokenizer).includes("encoding"));
    a.throws(() => Tokenizer.encoding("cl100k_base"), TypeError, "options.vocab is required");
    a.throws(() => Tokenizer.encoding("cl100k_base", { vocab: tinyVocab([]), extra: 1 }), TypeError, "strict option bag");
    a.throws(() => Tokenizer.encoding(5, { vocab: tinyVocab([]) }), TypeError);
    const e = a.throws(() => Tokenizer.encoding("cl100k_base", { vocab: tinyVocab([]) }), RangeError, "a vocabulary that is not the published file is refused by its sha256");
    a.match(String(e && e.message), /sha256 differs/);
    tok.close();
    tok.close();
    a.eq(tok.closed, true);
    for (const m of ["encode", "count", "decode"]) a.throws(() => tok[m]("a"), TypeError, m + " after close");
    void Sub;
    const s = mk();
    s[Symbol.dispose]();
    a.eq(s.closed, true);
});

t.test("a worker writing a SharedArrayBuffer during sync calls cannot corrupt memory", (a) => {
    let src = "";
    for (let i = 0; i < 256; i++) src += btoa(String.fromCharCode(i)) + " " + i + "\n";
    src += btoa("a".repeat(4000)) + " 256\n";
    const tok = Tokenizer.fromTiktoken(new TextEncoder().encode(src));
    const bytes = new SharedArrayBuffer(4096), idsBuf = new SharedArrayBuffer(4096 * 4), flag = new SharedArrayBuffer(4);
    const text = new Uint8Array(bytes), ids = new Uint32Array(idsBuf), f = new Int32Array(flag);
    text.fill(97);
    const w = new Worker("tests/nlp/shared_writer_worker.js");
    w.postMessage({ bytes, ids: idsBuf, flag });
    const t0 = Date.now();
    while (Atomics.load(f, 0) === 0 && Date.now() - t0 < 5000);
    a.eq(Atomics.load(f, 0), 1, "the writer started");
    const t1 = Date.now();
    let calls = 0;
    while (Date.now() - t1 < 1500) {
        try { tok.encode(text); } catch (e) { if (!(e instanceof RangeError)) throw e; }
        tok.decodeBytes(ids);
        calls++;
    }
    Atomics.store(f, 0, 2);
    w.onmessage = null;
    a.ok(calls > 0, "calls ran against the writer");
});

await t.run();
