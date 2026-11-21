// covers: contract dyna:nlp.Tokenizer.encodeOffload dyna:nlp.Tokenizer.encodeBatchOffload c:src/modules/nlp/nlp-async.c -- pool jobs equal the sync result
// The pool jobs copy their input, hold their own vocabulary reference and build the result on the calling thread: equal to the sync result,
// safe to overlap, safe against close() and GC while in flight. Mutants killed: a job that reads the caller's buffer after the call returns,
// a job that touches the main-thread encoder, a missing vocabulary reference (close during a job), a result built off-thread.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import { tinyVocab, Rng } from "../lib/nlp-ref.js";

const t = suite("nlp-async");
const mk = () => Tokenizer.fromTiktoken(tinyVocab(["ab", "bc", "abc", "aab", " a", " ab", "abab"]), { special: { "<|e|>": 400 } });
const rng = new Rng(7);
const text = (n) => { let s = ""; while (s.length < n) s += rng.pick(["ab", "a", "bc", " ", "abc", "\n", "<|e|>", "é", "ab ", "  "]); return s; };

t.test("equal to the sync result for every size", async (a) => {
    const tok = mk();
    for (const n of [0, 1, 7, 100, 4096, 70000, 1 << 20]) {
        const s = text(n);
        const o = { allowedSpecial: "all" };
        a.deep(Array.from(await tok.encodeOffload(s, o)), Array.from(tok.encode(s, o)), "size " + n);
    }
    const u8 = new TextEncoder().encode(text(5000));
    a.deep(Array.from(await tok.encodeOffload(u8, { disallowedSpecial: [] })), Array.from(tok.encode(u8, { disallowedSpecial: [] })), "bytes");
    const batch = [text(10), "", text(3000), u8, text(70000)];
    const got = await tok.encodeBatchOffload(batch, { disallowedSpecial: [] });
    const want = tok.encodeBatch(batch, { disallowedSpecial: [] });
    a.eq(got.length, want.length);
    got.forEach((g, i) => a.deep(Array.from(g), Array.from(want[i]), "batch item " + i));
    a.deep(await tok.encodeBatchOffload([]), []);
});

t.test("the input is copied before the call returns", async (a) => {
    const tok = mk();
    const u8 = new TextEncoder().encode("abcabc".repeat(20000));
    const want = Array.from(tok.encode(u8));
    const p = tok.encodeOffload(u8);
    u8.fill(0x7a);
    a.deep(Array.from(await p), want, "overwriting the buffer after the call changes nothing");
    const arr = ["abab", "bcbc"];
    const q = tok.encodeBatchOffload(arr);
    arr[0] = "zzzz";
    arr.length = 0;
    const r = await q;
    a.eq(r.length, 2, "the array is read at call time");
});

t.test("many jobs in flight, mixed with sync calls on the same tokenizer", async (a) => {
    const tok = mk();
    const texts = Array.from({ length: 64 }, (_, i) => text(1000 + i * 700));
    const ps = texts.map((s) => tok.encodeOffload(s, { disallowedSpecial: [] }));
    const syncs = texts.map((s) => Array.from(tok.encode(s, { disallowedSpecial: [] })));
    const got = await Promise.all(ps);
    got.forEach((g, i) => a.deep(Array.from(g), syncs[i], "job " + i));
});

t.test("close() and GC while jobs are in flight", async (a) => {
    let tok = mk();
    const s = text(300000);
    const want = Array.from(tok.encode(s, { disallowedSpecial: [] }));
    const ps = [tok.encodeOffload(s, { disallowedSpecial: [] }), tok.encodeBatchOffload([s, s], { disallowedSpecial: [] })];
    tok.close();
    tok = null;
    if (typeof gc === "function") gc();
    const [one, two] = await Promise.all(ps);
    a.deep(Array.from(one), want, "closed while in flight");
    a.deep(Array.from(two[1]), want, "batch of a closed tokenizer");
    let tok2 = mk();
    const p = tok2.encodeOffload(s, { disallowedSpecial: [] });
    tok2 = null;
    if (typeof gc === "function") { gc(); gc(); }
    a.deep(Array.from(await p), want, "unreachable while in flight");
    const spin = []; for (let i = 0; i < 20; i++) spin.push(mk().encodeOffload(text(2000), { disallowedSpecial: [] }));
    await Promise.all(spin);
    if (typeof gc === "function") gc();
    await new Promise((r) => setTimeout(r, 20));
});

t.test("errors reject and leave the tokenizer usable", async (a) => {
    const tok = mk();
    await a.rejects(tok.encodeOffload("x<|e|>"), RangeError);
    await a.rejects(tok.encodeOffload(new Uint8Array(1 << 20).fill(0xff)), RangeError);
    await a.rejects(tok.encodeBatchOffload(["ok", "<|e|>"]), RangeError);
    a.deep(Array.from(await tok.encodeOffload("abab")), Array.from(tok.encode("abab")));
});

await t.run();
