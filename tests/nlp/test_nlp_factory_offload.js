// flags: --test-hooks
// covers: contract dyna:nlp.Tokenizer.fromTiktokenOffload dyna:nlp.Tokenizer.encodingOffload -- the pool forms of the tiktoken factories
// ORACLE: fromTiktoken and encoding: same tokenizer for the same input, same error class and message (the method name aside), always as a rejection.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import * as file from "dyna:file";
import { tinyVocab } from "../lib/nlp-ref.js";

const t = suite("test_nlp_factory_offload");
const dir = String(file.makeTempDir("nlpfac_"));
t.after(() => file.removeAll(dir));
const VOCAB = tinyVocab(["ab", "bc", "abc"]);
const TEXT = "abc ab bcab zz <|e|>";
const OPTS = { special: { "<|e|>": 400 } };
const ids = (tok) => tok.encode(TEXT, { allowedSpecial: "all" }).join();
const outcome = (fn) => { try { fn(); return "returned"; } catch (e) { return e.name + " " + e.message.replace(/Offload/g, ""); } };
const rejected = async (fn) => {
    let p;
    try { p = fn(); } catch (e) { return "threw synchronously " + e; }
    if (!(p instanceof Promise)) return "not a promise";
    try { await p; return "returned"; } catch (e) { return e.name + " " + e.message.replace(/Offload/g, ""); }
};

t.test("bytes and file sources build the same tokenizer; bytes are copied at the call", async (a) => {
    const want = ids(Tokenizer.fromTiktoken(VOCAB, OPTS));
    const mine = VOCAB.slice();
    const p = Tokenizer.fromTiktokenOffload(mine, OPTS);
    mine.fill(0);
    gc();
    a.eq(ids(await p), want, "bytes");
    file.writeFile(dir + "/v.tiktoken", VOCAB);
    a.eq(ids(await Tokenizer.fromTiktokenOffload(dir + "/v.tiktoken", OPTS)), want, "a file");
    const many = await Promise.all(Array.from({ length: 24 }, () => Tokenizer.fromTiktokenOffload(VOCAB, OPTS)));
    gc();
    a.ok(many.every((tok) => ids(tok) === want), "24 at once");
});

t.test("every error rejects with the synchronous factory's error", async (a) => {
    file.writeFile(dir + "/bad", "!!! not base64\n");
    const SENT = new Error("sentinel");
    const cases = [
        [], [5], [{}], [""], ["a\0b"], [dir + "/missing"], [dir + "/bad"], [new Uint8Array(0)], [new TextEncoder().encode("YQ== 0\n")],
        [VOCAB, 5], [VOCAB, { nope: 1 }], [VOCAB, { pattern: "x" }], [VOCAB, { pattern: 3 }], [VOCAB, { special: 3 }], [VOCAB, { special: { x: -1 } }], [VOCAB, { get special() { throw SENT; } }],
    ];
    for (const [i, c] of cases.entries()) {
        const want = outcome(() => Tokenizer.fromTiktoken(...c));
        a.ok(want !== "returned", "case " + i + " is an error");
        a.eq(await rejected(() => Tokenizer.fromTiktokenOffload(...c)), want, "fromTiktoken case " + i);
    }
    const enc = [[], ["cl100k_base"], ["cl100k_base", {}], ["nope", { vocab: VOCAB }], [5, { vocab: VOCAB }], ["cl100k_base", { vocab: VOCAB }], ["o200k_base", { vocab: dir + "/missing" }], ["cl100k_base", { vocab: VOCAB, extra: 1 }]];
    for (const [i, c] of enc.entries()) {
        const want = outcome(() => Tokenizer.encoding(...c));
        a.ok(want !== "returned", "encoding case " + i + " is an error");
        a.eq(await rejected(() => Tokenizer.encodingOffload(...c)), want, "encoding case " + i);
    }
});

await t.run();
