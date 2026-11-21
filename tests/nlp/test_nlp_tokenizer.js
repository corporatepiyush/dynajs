// covers: contract dyna:nlp.Tokenizer -- the real cl100k_base and o200k_base vocabularies (.agent-work/ugc, DYNA_UGC; cases skip loudly and are counted when absent)
// Vectors are published by OpenAI tiktoken (tests/test_encoding.py, tests/test_simple_public.py): "hello world" -> [15339, 1917]; "rer" -> [38149];
// "'rer" -> [2351, 81]; "today\n " -> [31213, 198, 220]; "today\n \n" -> [31213, 27907]; "today\n  \n" -> [31213, 14211]; " \x850" -> [220, 126, 227, 15];
// the thumbs-up emoji -> [9468, 239, 235]; a lone surrogate encodes like U+FFFD; the special-token table of test_special_token.
// Differential: tests/lib/nlp-ref.js (tiktoken's algorithm in plain JS over the engine RegExp on the real split patterns) on the repository's own text.
// Mutants killed: merge tie direction, cache key compare, whole-piece shortcut, special-token precedence, disallowed pre-scan, encodeInto cut, offsets, U+017F fold.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import * as file from "dyna:file";
import { SHA256Hex } from "dyna:hash";
import { VOCAB, SHA, haveVocab, makeRef, corpusFiles } from "../lib/nlp-ref.js";

const t = suite("nlp-tokenizer");
const toks = {};
function need(a, name) {
    if (!haveVocab(name)) a.skip("missing " + VOCAB[name] + " (fetch it into .agent-work/ugc; the owner approved the download)");
    if (!toks[name]) {
        const bytes = file.readFile(VOCAB[name], { bytes: true });
        a.eq(SHA256Hex(bytes), SHA[name], name + " file sha256");
        toks[name] = { tok: Tokenizer.encoding(name, { vocab: bytes }), bytes };
    }
    return toks[name];
}
const ids = (tok, s, o) => Array.from(tok.encode(s, o));

t.test("cl100k published vectors", (a) => {
    const { tok } = need(a, "cl100k_base");
    a.deep(ids(tok, "hello world"), [15339, 1917]);
    a.deep(ids(tok, "hello <|endoftext|>", { allowedSpecial: "all" }), [15339, 220, 100257]);
    a.deep(ids(tok, "rer"), [38149]);
    a.deep(ids(tok, "'rer"), [2351, 81]);
    a.deep(ids(tok, "today\n "), [31213, 198, 220]);
    a.deep(ids(tok, "today\n \n"), [31213, 27907]);
    a.deep(ids(tok, "today\n  \n"), [31213, 14211]);
    a.deep(ids(tok, " \u00850"), [220, 126, 227, 15]);
    a.deep(ids(tok, "\u{1F44D}"), [9468, 239, 235]);
    a.deep(ids(tok, "👍"), [9468, 239, 235]);
    a.deep(ids(tok, "\ud83d"), ids(tok, "�"));
    a.deep(ids(tok, ""), []);
    a.eq(tok.vocabSize, 100277);
    a.eq(tok.pattern, "cl100k_base");
    a.deep(tok.specialTokens, { "<|endoftext|>": 100257, "<|fim_prefix|>": 100258, "<|fim_middle|>": 100259, "<|fim_suffix|>": 100260, "<|endofprompt|>": 100276 });
});

t.test("o200k vectors and camel-case split", (a) => {
    const { tok } = need(a, "o200k_base");
    a.deep(ids(tok, "hello world"), [24912, 2375]);
    a.deep(ids(tok, "HelloWorld don't"), [13225, 13046, 4128]);
    a.eq(tok.vocabSize, 200019);
    a.deep(tok.specialTokens, { "<|endoftext|>": 199999, "<|endofprompt|>": 200018 });
});

t.test("special tokens follow tiktoken's table", (a) => {
    const { tok } = need(a, "cl100k_base");
    const txt = "<|endoftext|> hello <|fim_prefix|>";
    a.throws(() => tok.encode(txt), RangeError);
    a.throws(() => tok.encode(txt, { disallowedSpecial: "all" }), RangeError);
    a.throws(() => tok.encode(txt, { disallowedSpecial: ["<|endoftext|>"] }), RangeError);
    a.throws(() => tok.encode(txt, { disallowedSpecial: ["<|fim_prefix|>"] }), RangeError);
    a.throws(() => tok.encode(txt, { allowedSpecial: "all", disallowedSpecial: ["<|fim_prefix|>"] }), RangeError, "disallowed wins over allowed");
    const asText = ids(tok, txt, { disallowedSpecial: [] });
    a.ok(!asText.includes(100257) && !asText.includes(100258), "disallowedSpecial [] encodes them as text");
    const all = "<|endoftext|> hello <|fim_prefix|> there <|fim_middle|>";
    const has = (o) => { const r = ids(tok, all, o); return [100257, 100258, 100259].map((i) => r.includes(i)); };
    a.deep(has({ disallowedSpecial: [] }), [false, false, false]);
    a.deep(has({ allowedSpecial: "all", disallowedSpecial: [] }), [true, true, true]);
    a.deep(has({ allowedSpecial: "all", disallowedSpecial: "all" }), [true, true, true]);
    a.deep(has({ allowedSpecial: ["<|fim_prefix|>"], disallowedSpecial: [] }), [false, true, false]);
    a.deep(has({ allowedSpecial: ["<|endoftext|>"], disallowedSpecial: [] }), [true, false, false]);
    a.deep(has({ allowedSpecial: ["<|fim_middle|>"], disallowedSpecial: [] }), [false, false, true]);
    a.throws(() => tok.encode("x", { allowedSpecial: ["<|nope|>"] }), RangeError);
    a.throws(() => tok.encode("x", { allowedSpecial: "some" }), TypeError);
    a.throws(() => tok.encode("x", { allowedSpecial: [1] }), TypeError);
    a.throws(() => tok.encode("x", { allow: "all" }), TypeError);
    a.deep(ids(tok, "a<|endoftext|>", { allowedSpecial: "all" }).slice(-1), [100257]);
    a.deep(ids(tok, "  <|endoftext|>", { allowedSpecial: "all" }), [...ids(tok, "  "), 100257], "the text before a special ends the segment (whitespace anchors)");
});

t.test("differential against the plain-JS tiktoken on the repository text", (a) => {
    const text = corpusFiles(300000);
    for (const name of ["cl100k_base", "o200k_base"]) {
        const { tok, bytes } = need(a, name);
        const ref = makeRef(name, bytes);
        const want = ref.encode(text);
        const got = Array.from(tok.encode(text, { disallowedSpecial: [] }));
        a.eq(got.length, want.length, name + " token count");
        let bad = -1;
        for (let i = 0; i < want.length; i++) if (got[i] !== want[i]) { bad = i; break; }
        a.eq(bad, -1, name + " first differing token");
        a.eq(tok.count(text, { disallowedSpecial: [] }), want.length, name + " count");
        a.eq(tok.decode(Uint32Array.from(got)), text, name + " round trip");
        const pieces = ref.pieces("It's 5 o'clock; DON'T stop...\r\n\r\n  x\t\n   yſź 'S 'ſ 'LL 'Ve ÉǅǄǆ中文٣٤٥1234");
        a.deep(Array.from(tok.encode(pieces.join(""))), ref.encode(pieces.join("")), name + " mixed-class string");
    }
});

t.test("encodeInto resumes to the one-shot ids at every capacity", (a) => {
    const { tok } = need(a, "cl100k_base");
    const text = "The quick brown fox, 12345 jumps over <|endoftext|> the lazy dog.\n\n  éè \u{1F600}!".repeat(3);
    const opts = { allowedSpecial: "all" };
    const want = Array.from(tok.encode(text, opts));
    for (const cap of [1, 2, 3, 5, 8, 13, 100]) {
        const got = [];
        let at = 0, stall = 0;
        const out = new Uint32Array(cap);
        while (at < text.length) {
            const r = tok.encodeInto(out, text.slice(at), opts);
            if (r.read === 0) { a.ok(r.written === 0, "no read means no written"); if (++stall > 1) break; continue; }
            stall = 0;
            for (let i = 0; i < r.written; i++) got.push(out[i]);
            at += r.read;
        }
        if (cap >= 8) { a.eq(at, text.length, "cap " + cap + " consumed the text"); a.deep(got, want, "cap " + cap); }
        else a.deep(got, want.slice(0, got.length), "cap " + cap + " is a prefix");
    }
    const small = new Uint32Array(2);
    const r = tok.encodeInto(small, "\u{1F600} hello");
    a.eq(r.read % 1, 0);
    a.ok(r.read <= 2 + 6, "read counts UTF-16 units of a string");
    const bytes = new TextEncoder().encode("hello world");
    const o2 = new Uint32Array(10);
    a.deep({ ...tok.encodeInto(o2, bytes) }, { read: 11, written: 2 }, "read counts bytes for a Uint8Array");
});

t.test("count, batch and decode agree with encode", (a) => {
    const { tok } = need(a, "cl100k_base");
    const texts = ["", "a", "hello world", " ".repeat(40), "x".repeat(1000), "café 中文 \u{1F600}", "line\r\n\r\nline", "don't stop"];
    const batch = tok.encodeBatch(texts);
    a.eq(batch.length, texts.length);
    texts.forEach((s, i) => {
        a.deep(Array.from(batch[i]), ids(tok, s), "batch " + i);
        a.eq(tok.count(s), ids(tok, s).length, "count " + i);
        a.eq(tok.decode(tok.encode(s)), s, "round trip " + i);
        a.deep(Array.from(tok.decodeBytes(tok.encode(s))), Array.from(new TextEncoder().encode(s)), "decodeBytes " + i);
    });
    a.eq(tok.decode([]), "");
    a.eq(tok.decode(Uint32Array.of(9468)), "�", "a partial UTF-8 token decodes lossily");
    a.deep(Array.from(tok.decodeBytes([9468])), [0xf0, 0x9f]);
    a.eq(tok.decode([100257]), "<|endoftext|>", "a special id decodes to its text");
});

t.test("the same bytes as a Uint8Array, ArrayBuffer, DataView and Int8Array", (a) => {
    const { tok } = need(a, "cl100k_base");
    const s = "héllo wörld \u{1F600}";
    const u8 = new TextEncoder().encode(s);
    const want = ids(tok, s);
    a.deep(ids(tok, u8), want);
    a.deep(ids(tok, u8.buffer), want);
    a.deep(ids(tok, new DataView(u8.buffer)), want);
    a.deep(ids(tok, new Int8Array(u8.buffer)), want);
    a.deep(ids(tok, new Uint8ClampedArray(u8.buffer)), want);
    const padded = new Uint8Array(u8.length + 8);
    padded.set(u8, 4);
    a.deep(ids(tok, padded.subarray(4, 4 + u8.length)), want, "a view with an offset");
    a.throws(() => tok.encode(Uint8Array.of(0xff)), RangeError);
    a.throws(() => tok.encode(Uint8Array.of(0x61, 0xc3)), /offset 1/);
    a.throws(() => tok.encode(new Uint16Array(2)), TypeError);
    a.throws(() => tok.encode(5), TypeError);
    a.throws(() => tok.encode(undefined), TypeError);
});

t.test("vocabulary file path, bytes and tamper", (a) => {
    need(a, "cl100k_base");
    const viaPath = Tokenizer.encoding("cl100k_base", { vocab: VOCAB.cl100k_base });
    a.deep(ids(viaPath, "hello world"), [15339, 1917]);
    a.throws(() => Tokenizer.encoding("cl100k_base", { vocab: UGC_MISSING }), Error);
    a.throws(() => Tokenizer.encoding("cl100k_base", {}), TypeError);
    a.throws(() => Tokenizer.encoding("gpt2", { vocab: VOCAB.cl100k_base }), RangeError);
    viaPath.close();
    a.eq(viaPath.closed, true);
    a.throws(() => viaPath.encode("x"), TypeError);
});
const UGC_MISSING = "/nonexistent/vocab.tiktoken";

await t.run();
