// covers: contract dyna:nlp.Tokenizer.encodeBatchFull contract dyna:nlp.Tokenizer.encodeBatchFullOffload c:src/modules/nlp/nlp-batch.c c:src/core/textk/textk-batch.c -- padded batch matrices equal row-by-row encodeFull, padded here
// flags: --test-hooks
// Oracle: every row of a batch is rebuilt in JavaScript from encodeFull with padding: false (the single-text path, which does not share code with the matrix writer) and padded by the
// model below; hand vectors pin ids, type ids, masks and UTF-16 offsets. MiniLM's tokenizer.json is used when cached under DYNA_UGC.
// encodeBatchFullOffload and the split over cpus are held to the same model and to the synchronous call; inputs are overwritten, closed and collected while a batch is in flight.
// Mutants killed: byte rows borrowed instead of copied, offload UTF-8 unchecked, one row's offsets not converted, a non-ASCII string's offsets left in bytes, padding "longest" ignored, offsets of sequence B not converted to UTF-16, pair order swapped, offsets option ignored, padding false accepted.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import * as file from "dyna:file";
import { parStats } from "dyna:sys";
import { UGC } from "../lib/nlp-ref.js";

const t = suite("nlp-batch");
const te = new TextEncoder();
const arr = (x) => Array.from(x);

const VOCAB = ["[PAD]", "[UNK]", "[CLS]", "[SEP]", "[MASK]", "a", "b", "c", "ab", "##b", "##c", "né", "北", "京", "𝔸", ",", ".", "d", "##d", "x"];
const WORDS = ["a", "b", "c", "ab", "abc", "abd", "né", "北京", "𝔸", ",", ".", "d", "x", "zz", "[MASK]", "né,", "a\u0000b"];
const id = (s) => VOCAB.indexOf(s);
const special = (s) => ({ SpecialToken: { id: s, type_id: 0 } });
const seq = (s, type) => ({ Sequence: { id: s, type_id: type } });

function spec({ truncation = null, padding = null, pairTemplate = true, post = undefined } = {}) {
    const vocab = {};
    VOCAB.forEach((w, i) => { vocab[w] = i; });
    const template = {
        type: "TemplateProcessing",
        single: [special("[CLS]"), seq("A", 0), special("[SEP]")],
        pair: pairTemplate ? [special("[CLS]"), seq("A", 0), special("[SEP]"), seq("B", 1), { SpecialToken: { id: "[SEP]", type_id: 1 } }] : [],
        special_tokens: { "[CLS]": { id: "[CLS]", ids: [id("[CLS]")], tokens: ["[CLS]"] }, "[SEP]": { id: "[SEP]", ids: [id("[SEP]")], tokens: ["[SEP]"] } },
    };
    return {
        truncation, padding,
        added_tokens: [{ id: id("[MASK]"), content: "[MASK]", special: true }],
        normalizer: null,
        pre_tokenizer: { type: "BertPreTokenizer" },
        post_processor: post === undefined ? template : post,
        model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab },
    };
}
const load = (o) => Tokenizer.fromJSON(te.encode(JSON.stringify(spec(o))));
const FIXED = (n, direction = "Right", type = 0) => ({ strategy: { Fixed: n }, direction, pad_id: id("[PAD]"), pad_type_id: type, pad_token: "[PAD]" });
const TRUNC = (n, strategy = "LongestFirst", direction = "Right") => ({ max_length: n, strategy, stride: 0, direction });
const ROBERTA = { type: "RobertaProcessing", sep: ["[SEP]", id("[SEP]")], cls: ["[CLS]", id("[CLS]")], trim_offsets: true, add_prefix_space: true };

let seed = 12345;
const rnd = (n) => { seed = (seed * 48271) % 2147483647; return seed % n; };
const text = (max) => { const w = []; for (let i = rnd(max + 1); i > 0; i--) w.push(WORDS[rnd(WORDS.length)]); return w.join(" "); };
const asInput = (s) => (rnd(5) === 0 ? te.encode(s) : s);
const rows = (n, max, pairs) => Array.from({ length: n }, () => (pairs && rnd(2) ? [asInput(text(max)), asInput(text(max))] : asInput(text(max))));

function model(tok, file_, inputs, opts) {
    const one = {};
    for (const k of ["addSpecialTokens", "maxLength", "truncateSide", "truncation"]) if (opts[k] !== undefined) one[k] = opts[k];
    one.padding = false;
    const enc = inputs.map((x) => (Array.isArray(x) ? tok.encodeFull(x[0], { ...one, pair: x[1] }) : tok.encodeFull(x, one)));
    const target = opts.padTo ?? (opts.padding === "longest" || !file_.padding ? 0 : file_.padding.strategy.Fixed ?? 0);
    const length = Math.max(target, 0, ...enc.map((e) => e.ids.length));
    const left = (opts.padSide ?? (file_.padding?.direction === "Left" ? "left" : "right")) === "left";
    const pad = file_.padding ? file_.padding.pad_id : 0, type = file_.padding ? file_.padding.pad_type_id : 0;
    const m = { rows: inputs.length, length, ids: [], attentionMask: [], typeIds: [], lengths: [], offsets: [], specialMask: [] };
    for (const e of enc) {
        const n = e.ids.length, k = length - n;
        const row = (core, fill) => (left ? [...Array(k).fill(fill), ...core] : [...core, ...Array(k).fill(fill)]);
        m.ids.push(...row(arr(e.ids), pad));
        m.attentionMask.push(...row(Array(n).fill(1), 0));
        m.typeIds.push(...row(arr(e.typeIds), type));
        m.specialMask.push(...row(arr(e.specialMask), 1));
        const off = arr(e.offsets), zero = Array(2 * k).fill(0);
        m.offsets.push(...(left ? [...zero, ...off] : [...off, ...zero]));
        m.lengths.push(n);
    }
    return m;
}

function check(a, got, want, offsets, label) {
    if (!a.eq(got.rows, want.rows, label + " rows") || !a.eq(got.length, want.length, label + " length")) return false;
    const keys = ["ids", "attentionMask", "typeIds", "lengths", ...(offsets ? ["offsets", "specialMask"] : [])];
    for (const k of keys) if (!a.deep(arr(got[k]), want[k], label + " " + k)) return false;
    a.eq(got.offsets === undefined, !offsets, label + " offsets only when asked");
    a.eq(got.specialMask === undefined, !offsets, label + " specialMask only when asked");
    return true;
}

t.test("hand vectors: padding, pair type ids, masks, UTF-16 offsets of both sequences", (a) => {
    const tok = load({});
    const b = tok.encodeBatchFull(["né b", ["𝔸 c", "𝔸 né"], ""], { offsets: true });
    a.eq(b.rows, 3);
    a.eq(b.length, 7);
    a.eq(Object.getPrototypeOf(b.ids), Uint32Array.prototype);
    a.eq(Object.getPrototypeOf(b.attentionMask), Uint8Array.prototype);
    a.eq(Object.getPrototypeOf(b.typeIds), Uint8Array.prototype);
    a.eq(Object.getPrototypeOf(b.lengths), Uint32Array.prototype);
    a.deep(arr(b.ids), [2, 11, 6, 3, 0, 0, 0, 2, 14, 7, 3, 14, 11, 3, 2, 3, 0, 0, 0, 0, 0]);
    a.deep(arr(b.attentionMask), [1, 1, 1, 1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0]);
    a.deep(arr(b.typeIds), [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0]);
    a.deep(arr(b.lengths), [4, 7, 2]);
    a.deep(arr(b.specialMask), [1, 0, 0, 1, 1, 1, 1, 1, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1]);
    a.deep(arr(b.offsets.subarray(0, 14)), [0, 0, 0, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0]);
    a.deep(arr(b.offsets.subarray(14, 28)), [0, 0, 0, 2, 3, 4, 0, 0, 0, 2, 3, 5, 0, 0]);
    const u = tok.encodeBatchFull([te.encode("né b")], { offsets: true });
    a.deep(arr(u.offsets), [0, 0, 0, 3, 4, 5, 0, 0], "bytes for a Uint8Array");
    const left = tok.encodeBatchFull(["a", "a b c"], { padSide: "left" });
    a.deep(arr(left.ids), [0, 0, 2, 5, 3, 2, 5, 6, 7, 3]);
    a.deep(arr(left.attentionMask), [0, 0, 1, 1, 1, 1, 1, 1, 1, 1]);
});

t.test("matrix equals row-by-row encodeFull over templates, truncation, padding and options", (a) => {
    const files = [
        {}, { truncation: TRUNC(8) }, { truncation: TRUNC(9, "LongestFirst", "Left"), padding: FIXED(12) }, { padding: FIXED(6, "Left", 1) },
        { truncation: TRUNC(10), padding: FIXED(10, "Right", 1) }, { post: null }, { post: ROBERTA }, { post: ROBERTA, padding: FIXED(5) }, { padding: { ...FIXED(4), strategy: "BatchLongest" } },
    ];
    const optionSets = [
        {}, { offsets: true }, { addSpecialTokens: false, offsets: true }, { maxLength: 7 }, { maxLength: 6, truncateSide: "left", offsets: true }, { truncation: false, offsets: true },
        { padTo: 3 }, { padTo: 40, padSide: "left", offsets: true }, { padding: "longest" }, { padding: "longest", padSide: "right", addSpecialTokens: false }, { padding: "longest", padTo: 9, offsets: true },
    ];
    let cases = 0;
    for (let f = 0; f < files.length; f++) {
        const sp = spec(files[f]), tok = load(files[f]);
        for (let o = 0; o < optionSets.length; o++) {
            const opts = optionSets[o];
            for (let r = 0; r < 3; r++) {
                const input = rows(1 + rnd(6), r === 2 ? 14 : 5, true);
                let want;
                try { want = model(tok, sp, input, opts); } catch (e) { a.throws(() => tok.encodeBatchFull(input, opts), e.constructor, "file " + f + " options " + o); continue; }
                if (!check(a, tok.encodeBatchFull(input, opts), want, !!opts.offsets, "file " + f + " options " + o + " " + JSON.stringify(input))) return;
                cases++;
            }
        }
    }
    a.ok(cases > 250, "most combinations encode: " + cases);
});

t.test("shapes: no rows, empty rows, padTo under the longest row, a two-byte Uint8Array is a text", (a) => {
    const tok = load({});
    const none = tok.encodeBatchFull([], { offsets: true });
    a.deep([none.rows, none.length, none.ids.length, none.attentionMask.length, none.lengths.length, none.offsets.length], [0, 0, 0, 0, 0, 0]);
    const fixed = load({ padding: FIXED(5) }).encodeBatchFull([]);
    a.deep([fixed.rows, fixed.length, fixed.ids.length], [0, 5, 0]);
    const empty = tok.encodeBatchFull(["", ["", ""]], { addSpecialTokens: false });
    a.deep([empty.rows, empty.length, empty.ids.length, arr(empty.lengths).join()], [2, 0, 0, "0,0"]);
    const small = tok.encodeBatchFull(["a b c", "a"], { padTo: 2 });
    a.deep([small.length, arr(small.lengths).join()], [5, "5,3"], "padTo never truncates");
    const two = tok.encodeBatchFull([Uint8Array.of(97, 98)]);
    a.deep([two.rows, arr(two.ids).join()], [1, "2,8,3"]);
    const nul = tok.encodeBatchFull(["a\u0000b", te.encode("a\u0000b")]);
    a.deep(arr(nul.ids.subarray(0, nul.length)), arr(tok.encode("a\u0000b")));
    a.deep(arr(nul.ids.subarray(nul.length)), arr(tok.encode("a\u0000b")));
});

t.test("errors: arguments, options, limits and the failing input index", (a) => {
    const tok = load({});
    const raises = (fn, cls, re) => { try { fn(); } catch (e) { a.ok(e instanceof cls, String(e)); if (re) a.ok(re.test(e.message), e.message); return; } a.ok(false, "no throw: " + fn); };
    let bytes = "";
    for (let i = 0; i < 256; i++) bytes += btoa(String.fromCharCode(i)) + " " + i + "\n";
    raises(() => Tokenizer.fromTiktoken(te.encode(bytes)).encodeBatchFull(["a"]), TypeError, /fromJSON/);
    for (const bad of [undefined, null, 5, "ab"]) raises(() => tok.encodeBatchFull(bad), TypeError);
    for (const bad of [5, null, undefined, {}, new Uint16Array(2)]) raises(() => tok.encodeBatchFull(["a", bad]), TypeError);
    for (const bad of [[], ["a"], ["a", "b", "c"]]) raises(() => tok.encodeBatchFull(["a", bad]), TypeError, /input 1: a pair/);
    for (const bad of [["a", 5], [null, "a"], ["a", ["b"]], [, "a"]]) raises(() => tok.encodeBatchFull([bad]), TypeError);
    raises(() => tok.encodeBatchFull([te.encode("a"), Uint8Array.of(0xff)]), RangeError);
    raises(() => tok.encodeBatchFull([["a", Uint8Array.of(0xc0)]]), RangeError);
    for (const o of [{ pair: "a" }, { nope: 1 }, { returnTensors: true }]) raises(() => tok.encodeBatchFull(["a"], o), TypeError);
    for (const o of [{ padding: false }, { padding: true }, { padding: 1 }, { truncation: true }, { truncation: false, maxLength: 4 }, 5, null]) raises(() => tok.encodeBatchFull(["a"], o), TypeError);
    for (const o of [{ padding: "max_length" }, { padTo: 0 }, { padTo: 2 ** 24 + 1 }, { maxLength: 0 }, { padSide: "up" }, { truncateSide: "up" }]) raises(() => tok.encodeBatchFull(["a"], o), RangeError);
    for (const f of [() => tok.encode("a", { offsets: true }), () => tok.encodeBatch(["a"], { offsets: true }), () => tok.count("a", { offsets: false })]) raises(f, TypeError);
    raises(() => tok.encodeBatchFull(Array(17).fill("a"), { padTo: 2 ** 24 }), RangeError, /2\^28/);
    raises(() => tok.encodeBatchFull({ length: 2 ** 24 + 1 }), RangeError, /2\^24/);
    raises(() => load({ pairTemplate: false }).encodeBatchFull(["a", ["a", "b"]]), TypeError, /input 1: .*pair template/);
    const only = load({ truncation: TRUNC(6, "OnlySecond") });
    raises(() => only.encodeBatchFull(["a", ["a b c d x", "a"]]), RangeError, /input 1: truncation/);
    a.eq(only.encodeBatchFull([["a", "a b c d x"]]).length, 6);
    a.eq(tok.encodeBatchFull(["a"]).length, 3, "the tokenizer still works");
});

t.test("hostile: getters, proxies, prototype setters, close and detach while the elements are read", (a) => {
    const SENT = new Error("sentinel");
    const log = [];
    const sent = (fn) => { let got = null; try { fn(); } catch (e) { got = e; } a.ok(got === SENT, "the getter error propagates: " + got); };
    const tok = load({});
    const pair = [];
    Object.defineProperty(pair, 0, { get() { log.push("a"); return "a"; } });
    Object.defineProperty(pair, 1, { get() { log.push("b"); if (typeof gc === "function") gc(); return "b c"; } });
    pair.length = 2;
    const inputs = ["a", pair, "x"];
    Object.defineProperty(inputs, 2, { get() { log.push("x"); return "x"; } });
    const b = tok.encodeBatchFull(inputs);
    a.deep(log, ["a", "b", "x"], "elements in order, once each");
    a.deep(arr(b.ids.subarray(b.length, 2 * b.length)), [2, 5, 3, 6, 7, 3]);
    a.throws(() => tok.encodeBatchFull([{ [Symbol.toPrimitive]() { return "a"; } }]), TypeError);
    a.throws(() => tok.encodeBatchFull([new String("a")]), TypeError);
    const lenThrows = new Proxy(["a", "b"], { get(o, k) { if (k === "length") throw SENT; return o[k]; } });
    sent(() => tok.encodeBatchFull([lenThrows]));
    sent(() => tok.encodeBatchFull(lenThrows));
    const elThrows = new Proxy(["a", "b"], { get(o, k) { if (k === "1") throw SENT; return o[k]; } });
    sent(() => tok.encodeBatchFull([elThrows]));
    a.deep(arr(tok.encodeBatchFull(new Proxy([new Proxy(["a", "b"], {})], {})).ids), [2, 5, 3, 6, 3]);
    const rev = Proxy.revocable(["a", "b"], {});
    rev.revoke();
    a.throws(() => tok.encodeBatchFull([rev.proxy]), TypeError);
    sent(() => tok.encodeBatchFull(["a"], { get offsets() { throw SENT; } }));
    const growing = ["a", null, "b", "c"];
    const mutator = ["a", "b"];
    Object.defineProperty(mutator, 1, { get() { growing.length = 2; for (let i = 0; i < 5000; i++) growing.push("x"); growing[2] = "d"; growing[3] = "d"; return "b"; } });
    growing[1] = mutator;
    const grown = tok.encodeBatchFull(growing, { addSpecialTokens: false });
    a.deep([grown.rows, grown.length, arr(grown.ids).join()], [4, 2, "5,0,5,6,17,0,17,0"], "a pair getter reallocates the input array: the later rows are read from the new storage");
    Object.defineProperty(Object.prototype, "ids", { configurable: true, set() { throw SENT; } });
    Object.defineProperty(Object.prototype, "pair", { configurable: true, get() { throw SENT; } });
    try { a.eq(tok.encodeBatchFull(["a"], {}).ids.length, 3, "result fields are defined, and no pair option is read"); } finally { delete Object.prototype.ids; delete Object.prototype.pair; }
    if (ArrayBuffer.prototype.transfer) {
        const ab = new ArrayBuffer(1);
        const view = new Uint8Array(ab);
        view[0] = 97;
        const later = ["a", "a"];
        later[0] = view;
        Object.defineProperty(later, 1, { get() { ab.transfer(); return "b"; } });
        a.throws(() => tok.encodeBatchFull(later), TypeError, "detached by a later element: refused, never read");
    }
    const closing = load({});
    const killer = ["a", "b"];
    Object.defineProperty(killer, 1, { get() { closing.close(); return "b"; } });
    a.throws(() => closing.encodeBatchFull(killer), TypeError, "close() while the method runs is refused");
    a.eq(closing.encodeBatchFull(["a"]).length, 3, "and the tokenizer stays open");
    closing.close();
    a.throws(() => closing.encodeBatchFull(["a"]), TypeError);
});

t.test("MiniLM tokenizer.json: pairs at maxLength 32 and padding longest equal encodeFull", (a) => {
    let bytes;
    try { bytes = file.readFile(UGC + "/minilm/tokenizer.json", { bytes: true }); } catch (e) { a.skip("missing " + UGC + "/minilm/tokenizer.json"); }
    const tok = Tokenizer.fromJSON(bytes);
    const q = "what is a vector database?";
    const docs = ["A vector database stores embeddings.", "Café naïve 北京 𝔸 " + "retrieval ".repeat(60), ""];
    const b = tok.encodeBatchFull(docs.map((d) => [q, d]), { maxLength: 32, padding: "longest", offsets: true });
    a.eq(b.length, 32);
    docs.forEach((d, i) => {
        const f = tok.encodeFull(q, { pair: d, maxLength: 32, padding: false });
        const row = (x, w = 1) => arr(x.subarray(i * b.length * w, i * b.length * w + b.lengths[i] * w));
        a.deep(row(b.ids), arr(f.ids), "ids " + i);
        a.deep(row(b.typeIds), arr(f.typeIds), "typeIds " + i);
        a.deep(row(b.offsets, 2), arr(f.offsets), "offsets " + i);
        a.deep(row(b.specialMask), arr(f.specialMask), "specialMask " + i);
    });
    a.eq(tok.encodeBatchFull(["hello"]).length, 128, "the file's Fixed length is the default");
});

const KEYS = ["ids", "attentionMask", "typeIds", "lengths", "offsets", "specialMask"];
const same = (x, y) => (x === undefined || y === undefined ? x === y : x.length === y.length && x.every((v, i) => v === y[i]));
const equal = (a, got, want, label) => {
    a.eq(got.rows + "x" + got.length, want.rows + "x" + want.length, label + " shape");
    for (const k of KEYS) a.ok(same(got[k], want[k]), label + " " + k);
};
const rejects = async (a, p, cls, re) => {
    a.ok(p instanceof Promise, "a promise, never a synchronous throw");
    try { await p; } catch (e) { a.ok(e instanceof cls, String(e)); if (re) a.ok(re.test(e.message), e.message); return; }
    a.ok(false, "no rejection");
};
const many = (n, salt) => Array.from({ length: n }, (_, i) => {
    const s = "a b c ab né 北京 𝔸 , . d x ".repeat(1 + ((i + salt) % 4)) + "abd ".repeat(i % 5);
    if (i % 7 === 3) return [s, te.encode("c abc " + s)];
    return i % 3 === 0 ? te.encode(s) : s;
});

t.test("offload equals the synchronous call over files and options", async (a) => {
    const files = [{}, { truncation: TRUNC(8) }, { truncation: TRUNC(10), padding: FIXED(10, "Left", 1) }, { post: ROBERTA, padding: FIXED(5) }, { post: null }];
    const optionSets = [{}, { offsets: true }, { maxLength: 7, offsets: true }, { padTo: 40, padSide: "left" }, { padding: "longest", addSpecialTokens: false, offsets: true }];
    for (let f = 0; f < files.length; f++) {
        const tok = load(files[f]);
        for (const opts of optionSets) {
            for (const input of [[], [""], rows(5, 8, true), many(300, f)]) {
                const want = tok.encodeBatchFull(input, opts);
                const p = tok.encodeBatchFullOffload(input, opts);
                a.ok(p instanceof Promise);
                equal(a, await p, want, "file " + f + " " + JSON.stringify(opts) + " rows " + input.length);
            }
        }
    }
});

t.test("rows split over cpus equal row-by-row encodeFull, and the lowest failing row is named", async (a) => {
    const sp = spec({ truncation: TRUNC(12) }), tok = load({ truncation: TRUNC(12) });
    const input = many(3000, 1);
    for (const opts of [{ offsets: true }, { padding: "longest", padSide: "left" }]) {
        const before = parStats().spawned;
        const got = tok.encodeBatchFull(input, opts);
        a.ok(parStats().budget === 0 || parStats().spawned > before, "the batch ran on helper threads");
        check(a, got, model(tok, sp, input, opts), !!opts.offsets, "3000 rows");
        equal(a, await tok.encodeBatchFullOffload(input, opts), got, "3000 rows offload");
    }
    const only = load({ truncation: TRUNC(6, "OnlySecond") });
    for (let r = 0; r < 20; r++) {
        const bad = Array(2000).fill("a b");
        const first = 5 + rnd(1900), second = first + 1 + rnd(1999 - first);
        bad[first] = ["a b c d x", "a"];
        bad[second] = ["a b c d x", "a"];
        const re = new RegExp("input " + first + ": truncation");
        try { only.encodeBatchFull(bad); a.ok(false, "no throw"); } catch (e) { if (!a.ok(re.test(e.message), first + " " + second + " " + e.message)) return; }
        await rejects(a, only.encodeBatchFullOffload(bad), RangeError, re);
    }
    const utf = Array.from({ length: 2000 }, () => te.encode("a b"));
    utf[1500] = Uint8Array.of(97, 0xff);
    utf[1700] = Uint8Array.of(0xc0);
    await rejects(a, tok.encodeBatchFullOffload(utf), RangeError, /bad byte at offset 1\)/);
    a.throws(() => tok.encodeBatchFull(utf), RangeError);
});

t.test("offload errors reject: arguments, options, hostile getters, limits, kind of tokenizer", async (a) => {
    const tok = load({});
    const SENT = new Error("sentinel");
    for (const bad of [undefined, null, 5, "ab"]) await rejects(a, tok.encodeBatchFullOffload(bad), TypeError);
    for (const bad of [["a", 5], ["a", ["b"]], ["a", [1, "a"]], [{ toString() { return "a"; } }]]) await rejects(a, tok.encodeBatchFullOffload(bad), TypeError);
    await rejects(a, tok.encodeBatchFullOffload([Uint8Array.of(0xff)]), RangeError, /bad byte at offset 0/);
    await rejects(a, tok.encodeBatchFullOffload([["a", Uint8Array.of(97, 0xc0)]]), RangeError, /bad byte at offset 1/);
    await rejects(a, tok.encodeBatchFullOffload(["a"], { padding: false }), TypeError);
    await rejects(a, tok.encodeBatchFullOffload(["a"], { padTo: 0 }), RangeError);
    await rejects(a, tok.encodeBatchFullOffload(Array(17).fill("a"), { padTo: 2 ** 24 }), RangeError, /2\^28/);
    await rejects(a, tok.encodeBatchFullOffload({ length: 2 ** 24 + 1 }), RangeError, /2\^24/);
    for (const f of [
        () => tok.encodeBatchFullOffload(["a"], { get offsets() { throw SENT; } }),
        () => tok.encodeBatchFullOffload(new Proxy(["a", "b"], { get(o, k) { if (k === "1") throw SENT; return o[k]; } })),
        () => tok.encodeBatchFullOffload(["a", new Proxy(["a", "b"], { get(o, k) { if (k === "1") throw SENT; return o[k]; } })]),
    ]) {
        const p = f();
        try { await p; a.ok(false, "no rejection"); } catch (e) { a.ok(e === SENT, "the getter error rejects: " + e); }
    }
    const nul = await tok.encodeBatchFullOffload(["a\u0000b", te.encode("a\u0000b"), "\uD800", ""]);
    equal(a, nul, tok.encodeBatchFull(["a\u0000b", te.encode("a\u0000b"), "\uD800", ""]), "NUL, lone surrogate, empty");
    const closing = load({});
    const killer = ["a", "b"];
    Object.defineProperty(killer, 1, { get() { closing.close(); return "b"; } });
    await rejects(a, closing.encodeBatchFullOffload(killer), TypeError);
    closing.close();
    await rejects(a, closing.encodeBatchFullOffload(["a"]), TypeError);
    let bytes = "";
    for (let i = 0; i < 256; i++) bytes += btoa(String.fromCharCode(i)) + " " + i + "\n";
    await rejects(a, Tokenizer.fromTiktoken(te.encode(bytes)).encodeBatchFullOffload(["a"]), TypeError, /fromJSON/);
    await rejects(a, Tokenizer.prototype.encodeBatchFullOffload.call({}, ["a"]), TypeError);
});

t.test("byte rows are copied as they are read: a later getter cannot change an earlier row", async (a) => {
    const tok = load({});
    const want = tok.encodeBatchFull(["a a", "b"]);
    for (const offload of [false, true]) {
        const first = te.encode("a a");
        const input = [first, "b"];
        Object.defineProperty(input, 1, { get() { first.fill(99); return "b"; } });
        equal(a, offload ? await tok.encodeBatchFullOffload(input) : tok.encodeBatchFull(input), want, "offload " + offload);
    }
});

t.test("the inputs are mine again when the call returns: overwrite, detach, truncate, close and collect in flight", async (a) => {
    const N = 20000;
    const build = (n = N) => Array.from({ length: n }, (_, i) => {
        const s = "abc abd né c b a ".repeat(40) + "d ".repeat(i % 3);
        if (i % 2) return te.encode(s);
        return i % 4 ? [s, te.encode(s)] : s + String(i % 10);
    });
    const opts = { offsets: true, maxLength: 24 };
    const attempt = async (round, n) => {
        let tok = load({});
        const want = tok.encodeBatchFull(build(n), opts);
        let input = build(n);
        const options = { ...opts };
        const p = tok.encodeBatchFullOffload(input, options);
        for (let i = n - 1; i >= 0; i--) {
            const x = input[i];
            if (x instanceof Uint8Array) { x.fill(i % 2 ? 0xff : 120); if (i % 5 === 1) x.buffer.transfer(0); }
            else if (Array.isArray(x)) { x[1].fill(0xff); x[0] = "x"; x[1] = null; }
            input[i] = null;
        }
        input.length = 0;
        input = null;
        options.maxLength = 3;
        if (round === 2) { tok.close(); tok = null; } else if (round === 1) { tok = load({}); }
        gc();
        const noise = Array.from({ length: 4000 }, (_, i) => "z".repeat(60 + (i % 80)));
        const t0 = performance.now();
        const got = await p;
        const waited = performance.now() - t0;
        equal(a, got, want, "round " + round + " rows " + n + " noise " + noise.length);
        return waited;
    };
    for (let round = 0; round < 3; round++) {
        let waited = 0;
        for (let n = N; waited <= 2 && n <= N * 8; n *= 2) waited = await attempt(round, n);
        a.ok(waited > 2, "the batch was still running after the overwrite and the collection: waited " + waited.toFixed(1) + " ms");
    }
    let dropped = load({}).encodeBatchFullOffload(build(), opts);
    gc();
    equal(a, await dropped, load({}).encodeBatchFull(build(), opts), "the tokenizer object was never held by the caller");
});

t.test("several batches in flight at once", async (a) => {
    const tok = load({});
    const inputs = [many(500, 0), many(2, 1), many(1500, 2), [], many(700, 3)];
    const got = await Promise.all(inputs.map((x) => tok.encodeBatchFullOffload(x, { offsets: true })));
    inputs.forEach((x, i) => equal(a, got[i], tok.encodeBatchFull(x, { offsets: true }), "batch " + i));
});

await t.run();
