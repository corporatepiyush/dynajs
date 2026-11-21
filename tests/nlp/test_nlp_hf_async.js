// covers: contract dyna:nlp.Tokenizer.fromJSONOffload dyna:nlp.Tokenizer.encodeOffload dyna:nlp.Tokenizer.encodeBatchOffload c:src/modules/nlp/nlp-hf.c -- pool jobs on a fromJSON tokenizer equal the sync result
// Same contract as test_nlp_async.js: the job copies its input, holds its own reference to the tokenizer data, builds results on the calling thread; fromJSONOffload reads and parses
// the file and builds the vocabulary on the pool. Mutants killed: reading the caller's buffer after return, a missing reference (close during a job), padding side/longest in a job.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import * as file from "dyna:file";
import { Rng } from "../lib/nlp-ref.js";

const t = suite("nlp-hf-async");
const te = new TextEncoder();
const fx = JSON.parse(new TextDecoder().decode(file.readFile("tests/nlp/fixtures/hf-synth-cases.json", { bytes: true })));
const bytes = (spec) => te.encode(JSON.stringify(spec));
const mk = () => Tokenizer.fromJSON(bytes(fx.tokenizers.bert));
const rng = new Rng(11);
const text = (n) => { let s = ""; while (s.length < n) s += rng.pick(["hello ", "world", "un", "aff", "able ", ", ", "café ", "北京", " ", "the "]); return s; };

t.test("equal to the sync result for every size and option", async (a) => {
    const tok = mk();
    for (const n of [0, 1, 7, 100, 4096, 70000, 1 << 20]) {
        const s = text(n);
        a.deep(Array.from(await tok.encodeOffload(s)), Array.from(tok.encode(s)), "size " + n);
        a.deep(Array.from(await tok.encodeOffload(s, { maxLength: 50, padTo: 60, padSide: "left" })), Array.from(tok.encode(s, { maxLength: 50, padTo: 60, padSide: "left" })), "options at " + n);
    }
    const u8 = te.encode(text(5000));
    a.deep(Array.from(await tok.encodeOffload(u8)), Array.from(tok.encode(u8)), "bytes");
    const batch = [text(10), "", text(3000), u8, text(70000)];
    const got = await tok.encodeBatchOffload(batch, { addSpecialTokens: false });
    const want = tok.encodeBatch(batch, { addSpecialTokens: false });
    a.eq(got.length, want.length);
    got.forEach((g, i) => a.deep(Array.from(g), Array.from(want[i]), "batch item " + i));
    a.deep(await tok.encodeBatchOffload([]), []);
});

t.test("padding longest and pad side in a batch job", async (a) => {
    const spec = JSON.parse(JSON.stringify(fx.tokenizers.bert));
    spec.padding = { strategy: "BatchLongest", direction: "Left", pad_to_multiple_of: null, pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" };
    const tok = Tokenizer.fromJSON(bytes(spec));
    const texts = ["hello", "hello world, hello", ""];
    const want = tok.encodeBatch(texts).map((x) => Array.from(x));
    const got = (await tok.encodeBatchOffload(texts)).map((x) => Array.from(x));
    a.deep(got, want);
    a.ok(want.every((r) => r.length === want[0].length), "all rows padded to the longest");
    a.eq(want[0][0], 0, "the file pads on the left");
    a.deep((await tok.encodeBatchOffload(texts, { padSide: "right" })).map((x) => Array.from(x)), tok.encodeBatch(texts, { padSide: "right" }).map((x) => Array.from(x)));
});

t.test("the input is copied before the call returns", async (a) => {
    const tok = mk();
    const u8 = te.encode("hello world ".repeat(20000));
    const want = Array.from(tok.encode(u8));
    const p = tok.encodeOffload(u8);
    u8.fill(0x7a);
    a.deep(Array.from(await p), want, "overwriting the buffer after the call changes nothing");
    const arr = ["hello", "world"];
    const q = tok.encodeBatchOffload(arr);
    arr[0] = "zzzz";
    arr.length = 0;
    a.eq((await q).length, 2, "the array is read at call time");
});

t.test("many jobs in flight, mixed with sync calls on the same tokenizer", async (a) => {
    const tok = mk();
    const texts = Array.from({ length: 64 }, (_, i) => text(1000 + i * 700));
    const ps = texts.map((s) => tok.encodeOffload(s));
    const syncs = texts.map((s) => Array.from(tok.encode(s)));
    const got = await Promise.all(ps);
    got.forEach((g, i) => a.deep(Array.from(g), syncs[i], "job " + i));
});

t.test("close() and GC while jobs are in flight", async (a) => {
    let tok = mk();
    const s = text(300000);
    const want = Array.from(tok.encode(s));
    const ps = [tok.encodeOffload(s), tok.encodeBatchOffload([s, s])];
    tok.close();
    tok = null;
    if (typeof gc === "function") gc();
    const [one, two] = await Promise.all(ps);
    a.deep(Array.from(one), want, "closed while in flight");
    a.deep(Array.from(two[1]), want, "batch of a closed tokenizer");
    let tok2 = mk();
    const p = tok2.encodeOffload(s);
    tok2 = null;
    if (typeof gc === "function") { gc(); gc(); }
    a.deep(Array.from(await p), want, "unreachable while in flight");
    const spin = [];
    for (let i = 0; i < 20; i++) spin.push(mk().encodeOffload(text(2000)));
    await Promise.all(spin);
    if (typeof gc === "function") gc();
    await new Promise((r) => setTimeout(r, 20));
});

t.test("errors reject and leave the tokenizer usable", async (a) => {
    const tok = mk();
    await a.rejects(tok.encodeOffload(5), TypeError);
    await a.rejects(tok.encodeOffload(new Uint8Array(1 << 20).fill(0xff)), RangeError);
    await a.rejects(tok.encodeBatchOffload(["ok", Uint8Array.of(0xc3)]), RangeError);
    await a.rejects(tok.encodeBatchOffload(["ok"], { padding: "longest" }), TypeError);
    await a.rejects(tok.encodeOffload("a", { maxLength: 0 }), RangeError);
    await a.rejects(tok.encodeOffload("a", { nope: 1 }), TypeError);
    for (const m of ["encodeOffload", "encodeBatchOffload"]) await a.rejects(Tokenizer.prototype[m].call({}, "a"), TypeError, m + " on a foreign this");
    a.deep(Array.from(await tok.encodeOffload("hello")), Array.from(tok.encode("hello")));
});

t.test("fromJSONOffload: bytes, a path, errors, the source copied at call time", async (a) => {
    const j = bytes(fx.tokenizers.bert);
    const p = Tokenizer.fromJSONOffload(j);
    j.fill(0x20);
    const tok = await p;
    a.deep(Array.from(tok.encode("hello world")), Array.from(mk().encode("hello world")));
    a.eq(tok.model, "wordpiece");
    const dir = file.makeTempDir("nlphfa");
    const path = dir + "/t.json";
    file.writeFile(path, JSON.stringify(fx.tokenizers.uniNfkc));
    const u = await Tokenizer.fromJSONOffload(path);
    a.deep(Array.from(u.encode("hello world")), Array.from(Tokenizer.fromJSON(path).encode("hello world")));
    file.remove(path);
    file.remove(dir);
    await a.rejects(Tokenizer.fromJSONOffload(new Uint8Array(3)), SyntaxError);
    await a.rejects(Tokenizer.fromJSONOffload("/nonexistent/dir/t.json"), Error);
    await a.rejects(Tokenizer.fromJSONOffload(5), TypeError);
    await a.rejects(Tokenizer.fromJSONOffload(te.encode('{"model":{"type":"WordLevel"}}')), TypeError);
    await a.rejects(Tokenizer.fromJSONOffload(bytes(fx.tokenizers.bert), { x: 1 }), TypeError);
    const many = [];
    for (let i = 0; i < 12; i++) many.push(Tokenizer.fromJSONOffload(bytes(fx.tokenizers.uniBytes)));
    const all = await Promise.all(many);
    all.forEach((x) => a.deep(Array.from(x.encode("hello")), Array.from(all[0].encode("hello"))));
});

await t.run();
