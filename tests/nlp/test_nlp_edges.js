// solo: the decode limit case allocates 1 GiB
// covers: c:src/core/textk/textk-json.c c:src/core/textk/textk-wp.c c:src/core/textk/textk-hfdec.c c:src/modules/nlp/nlp-hf.c -- escaped JSON keys, sparse WordPiece ids, the decode output limit
// ORACLE: JSON string escapes are equivalent spellings; decode is a pure id-to-token map whatever the id spacing; decode output is at most 1 GiB.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import { tinyVocab } from "../lib/nlp-ref.js";

const t = suite("test_nlp_edges");
const te = new TextEncoder();
const wp = (vocab, extra = {}) => Tokenizer.fromJSON(te.encode(JSON.stringify({ pre_tokenizer: { type: "BertPreTokenizer" }, decoder: { type: "WordPiece", prefix: "##", cleanup: false },
    model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab }, ...extra })));
const esc = (k) => k.replace(/[a-z]/, (c) => "\\u00" + c.charCodeAt(0).toString(16));

t.test("a key written with escapes is the same key", (a) => {
    const plain = JSON.stringify({ normalizer: { type: "Lowercase" }, pre_tokenizer: { type: "BertPreTokenizer" }, model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", vocab: { "[UNK]": 0, ab: 1, "##c": 2 } } });
    const want = Array.from(Tokenizer.fromJSON(te.encode(plain)).encode("ABC ab"));
    a.deep(want, [1, 2, 1], "the plain file");
    for (const key of ["normalizer", "pre_tokenizer", "model", "type", "vocab", "unk_token", "continuing_subword_prefix"]) {
        const text = plain.split('"' + key + '":').join('"' + esc(key) + '":');
        a.ok(text !== plain, "the key was rewritten: " + key);
        a.deep(Array.from(Tokenizer.fromJSON(te.encode(text)).encode("ABC ab")), want, "escaped " + key);
    }
    const value = plain.replace('"Lowercase"', '"Lowerc\\u0061se"');
    a.deep(Array.from(Tokenizer.fromJSON(te.encode(value)).encode("ABC ab")), want, "an escaped enum value");
});

t.test("sparse WordPiece ids decode like dense ones", (a) => {
    for (const n of [1, 2, 3, 64, 1000]) {
        const vocab = { "[UNK]": 0 }, ids = [0], words = ["[UNK]"];
        let id = 1, seed = n;
        for (let i = 0; i < n; i++) {
            seed = (seed * 48271) % 2147483647;
            id += i === 0 ? 1000000 : 1 + (seed % 100000);
            const w = "w" + i.toString(36);
            vocab[w] = id; ids.push(id); words.push(w);
        }
        const tok = wp(vocab);
        const order = ids.map((_, i) => (i * 7919) % ids.length);
        a.eq(tok.decode(order.map((k) => ids[k]), { skipSpecialTokens: false }), order.map((k) => words[k]).join(" "), "n=" + n);
        for (const miss of [1, id + 1, 4294967295, 999999])
            a.throws(() => tok.decode([miss]), RangeError, "absent id " + miss + " n=" + n);
    }
    const dup = wp({ "[UNK]": 0, x: 900000, y: 900000, z: 5 });
    const dense = wp({ "[UNK]": 0, x: 3, y: 3, z: 1 });
    a.eq(dup.decode([900000]), dense.decode([3]), "a repeated id resolves the same way, sparse or dense");
});

t.test("decode output is limited to 1 GiB", (a) => {
    const long = "a".repeat(65535);
    const hf = wp({ "[UNK]": 0, [long]: 1 });
    const ids = new Uint32Array(16385).fill(1);
    a.throws(() => hf.decodeBytes(ids), RangeError, "fromJSON decodeBytes");
    a.throws(() => hf.decode(ids), /exceed 1 GiB/, "fromJSON decode");
    a.eq(hf.decode(ids.subarray(0, 2)), long + " " + long, "and still works");
    const tik = Tokenizer.fromTiktoken(tinyVocab([long]));
    a.throws(() => tik.decodeBytes(new Uint32Array(16385).fill(256)), /exceed 1 GiB/, "tiktoken");
});

await t.run();
