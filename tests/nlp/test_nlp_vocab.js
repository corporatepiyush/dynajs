// covers: contract dyna:nlp.Tokenizer.fromTiktoken -- the .tiktoken loader and its limits on synthetic vocabularies (no download needed)
// Format: tiktoken/load.py load_tiktoken_bpe: one "base64(token) rank" per line, line.split() separators, empty lines skipped.
// Limit edges (0, max, max+1): token length 65535/65536, special count 4096/4097, special id 2^24-1 / 2^24, id space 2n+4096 / +1, rank 2^24-1 / 2^24.
// Mutants killed: dense-rank limit, base64 padding strictness, CRLF handling, duplicate detection (token, rank, special text, special id), byte-completeness.
import { suite } from "../lib/kit.js";
import { Tokenizer } from "dyna:nlp";
import { tinyVocab, byteTokens, tiktokenText, b64 } from "../lib/nlp-ref.js";

const t = suite("nlp-vocab");
const enc = new TextEncoder();
const ids = (tok, s, o) => Array.from(tok.encode(s, o));

t.test("a tiny vocabulary merges by lowest rank, leftmost first", (a) => {
    const tok = Tokenizer.fromTiktoken(tinyVocab(["ab", "bc", "abc"]));
    a.deep(ids(tok, "abc"), [258], "whole piece is a token");
    a.deep(ids(tok, "abcab"), [258, 256], "abc then ab");
    const t2 = Tokenizer.fromTiktoken(tinyVocab(["bc", "ab", "abc"]));
    a.deep(ids(t2, "abc"), [258], "abc is in the vocabulary as a whole");
    const t3 = Tokenizer.fromTiktoken(tinyVocab(["bc", "ab"]));
    a.deep(ids(t3, "abc"), [97, 256], "bc (rank 256) beats ab (rank 257)");
    const t4 = Tokenizer.fromTiktoken(tinyVocab(["ab", "bc"]));
    a.deep(ids(t4, "abc"), [256, 99], "ab (rank 256) beats bc (rank 257)");
    const t5 = Tokenizer.fromTiktoken(tinyVocab(["aa"]));
    a.deep(ids(t5, "aaa"), [256, 97], "equal ranks merge leftmost first");
    a.deep(ids(t5, "aaaa"), [256, 256]);
    a.deep(ids(t5, "a".repeat(1001)), [...Array(500).fill(256), 97], "a long run (heap merge path)");
    a.eq(t5.vocabSize, 257);
});

t.test("line formats: CRLF, blank lines, missing final newline, tabs", (a) => {
    const base = ["ab"];
    const want = ids(Tokenizer.fromTiktoken(tinyVocab(base)), "abab ab");
    a.deep(ids(Tokenizer.fromTiktoken(tinyVocab(base, { crlf: true })), "abab ab"), want, "CRLF");
    a.deep(ids(Tokenizer.fromTiktoken(tinyVocab(base, { noFinalNewline: true })), "abab ab"), want, "no final newline");
    const txt = tiktokenText([...byteTokens(), "ab"]).replace(/\n/g, "\n\n").replace(" 256", "\t 256");
    a.deep(ids(Tokenizer.fromTiktoken(enc.encode(txt)), "abab ab"), want, "blank lines and a tab separator");
    const shuffled = [...byteTokens(), "ab", "ba"];
    const lines = shuffled.map((tk, i) => b64(typeof tk === "string" ? enc.encode(tk) : tk) + " " + i).reverse().join("\n") + "\n";
    a.deep(ids(Tokenizer.fromTiktoken(enc.encode(lines)), "abba"), ids(Tokenizer.fromTiktoken(tinyVocab(["ab", "ba"])), "abba"), "rank order of the lines does not matter");
});

t.test("malformed vocabularies", (a) => {
    const good = tiktokenText([...byteTokens(), "ab"]);
    const bad = (txt, want, why) => a.throws(() => Tokenizer.fromTiktoken(typeof txt === "string" ? enc.encode(txt) : txt), want, why);
    bad("", RangeError, "empty file");
    bad("\n\n", RangeError, "only blank lines");
    bad(good + "!!!! 300\n", SyntaxError, "bad base64");
    bad(good + "YWI 300\n", SyntaxError, "unpadded base64");
    bad(good + "YWJ= 300\n", SyntaxError, "non-canonical padding bits");
    bad(good + "YWI=\n", SyntaxError, "no rank");
    bad(good + "YWI= -1\n", SyntaxError, "signed rank");
    bad(good + "YWI= 1x\n", SyntaxError, "rank junk");
    bad(good + "YWI= 1 2\n", SyntaxError, "three fields");
    bad(good + "= 300\n", SyntaxError, "empty token");
    bad(good + "YWI= 99999999999999\n", RangeError, "rank over 2^24");
    bad(good + "YWI= 16777216\n", RangeError, "rank 2^24 (max + 1)");
    bad(good + "YWI= 16777215\n", RangeError, "rank 2^24-1 is a sparse id space");
    bad(good + "YWI= 1000000\n", RangeError, "sparse rank");
    bad(good + b64(enc.encode("ab")) + " 300\n", RangeError, "duplicate token");
    bad(good.replace(/ 256\n/, " 255\n"), RangeError, "duplicate rank");
    bad(tiktokenText(byteTokens().slice(1)), RangeError, "byte 0 missing");
    bad(tiktokenText(byteTokens().slice(0, 255)), RangeError, "byte 255 missing");
    bad(new Uint8Array([0x00, 0xff, 0x0a]), SyntaxError, "binary junk");
    a.throws(() => Tokenizer.fromTiktoken("/nonexistent/x.tiktoken"), Error);
    a.throws(() => Tokenizer.fromTiktoken("a\0b"), TypeError, "NUL in the path");
    a.throws(() => Tokenizer.fromTiktoken(""), TypeError, "empty path");
    a.throws(() => Tokenizer.fromTiktoken(7), TypeError);
    a.throws(() => Tokenizer.fromTiktoken(), TypeError);
    a.throws(() => Tokenizer.fromTiktoken(new Uint16Array(4)), TypeError);
    a.throws(() => Tokenizer.fromTiktoken(enc.encode(good), { pattern: "gpt2" }), RangeError);
    a.throws(() => Tokenizer.fromTiktoken(enc.encode(good), { pattern: 5 }), TypeError);
    a.throws(() => Tokenizer.fromTiktoken(enc.encode(good), { patern: "o200k_base" }), TypeError, "strict option bag");
    a.throws(() => Tokenizer.fromTiktoken(enc.encode(good), 5), TypeError);
});

t.test("token length limit 65535 / 65536", (a) => {
    const ok = "a".repeat(65535), over = "a".repeat(65536);
    const tok = Tokenizer.fromTiktoken(enc.encode(tiktokenText([...byteTokens(), ok])));
    a.eq(tok.vocabSize, 257);
    a.deep(ids(tok, ok), [256], "the max-length token is a whole-piece hit");
    a.throws(() => Tokenizer.fromTiktoken(enc.encode(tiktokenText([...byteTokens(), over]))), SyntaxError, "65536 bytes");
    const t2 = Tokenizer.fromTiktoken(enc.encode(tiktokenText([...byteTokens(), "aa", ok])));
    a.deep(ids(t2, "a".repeat(65535)), [257], "a 65535-byte piece uses the heap merge and finds the whole token");
});

t.test("special token limits and rules", (a) => {
    const v = tinyVocab(["ab"]);
    const mk = (special, o) => Tokenizer.fromTiktoken(v, { special, ...o });
    a.deep(mk({ "<|x|>": 4609 }).specialTokens, { "<|x|>": 4609 }, "id 4609 is the last id of the 2n+4096 space (n = 257)");
    a.throws(() => mk({ "<|x|>": 4610 }), RangeError, "id 4610 (max + 1)");
    a.throws(() => mk({ "<|x|>": 16777215 }), RangeError, "id 2^24-1 beyond the id space");
    a.throws(() => mk({ "<|x|>": 16777216 }), RangeError, "id 2^24");
    a.throws(() => mk({ "<|x|>": -1 }), RangeError);
    a.throws(() => mk({ "<|x|>": 1.5 }), RangeError);
    a.throws(() => mk({ "<|x|>": NaN }), RangeError);
    a.throws(() => mk({ "<|x|>": "7" }), TypeError);
    a.throws(() => mk({ "<|x|>": 5 }), RangeError, "id of a rank");
    a.throws(() => mk({ "<|x|>": 300, "<|y|>": 300 }), RangeError, "duplicate id");
    a.throws(() => mk({ "": 300 }), RangeError, "empty text");
    a.throws(() => mk(5), TypeError);
    a.throws(() => mk(() => 1), TypeError);
    const many = (n) => Object.fromEntries(Array.from({ length: n }, (_, i) => ["<|s" + i + "|>", 300 + i]));
    a.eq(Object.keys(mk(many(4096)).specialTokens).length, 4096, "4096 specials");
    a.throws(() => mk(many(4097)), RangeError, "4097 specials");
    const tok = mk({ "<|a|>": 300, "<|a|>x": 301, "<": 302 }, {});
    a.deep(ids(tok, "<|a|>x<|a|>", { allowedSpecial: "all" }), [301, 300], "the longest special wins at a position");
    a.deep(ids(tok, "q<q", { allowedSpecial: ["<"] }), [113, 302, 113]);
    a.deep(ids(tok, "<|a|>", { allowedSpecial: ["<"], disallowedSpecial: [] }), [302, ...ids(tok, "|a|>")], "only the allowed prefix is a token");
    a.throws(() => tok.encode("zz<|a|>"), RangeError);
    a.eq(tok.decode([300, 97, 301]), "<|a|>a<|a|>x");
    const nul = mk({ "a\0b": 300 });
    a.deep(ids(nul, "xa\0by", { allowedSpecial: "all" }), [120, 300, 121], "a NUL inside a special token");
    a.deep(ids(nul, "a\0b", { disallowedSpecial: [] }), [97, 0, 98], "NUL bytes are ordinary text");
    const none = Tokenizer.fromTiktoken(v);
    a.deep(none.specialTokens, {});
    a.deep(ids(none, "<|endoftext|>"), ids(none, "<|endoftext|>", { allowedSpecial: [], disallowedSpecial: "all" }), "no specials: nothing to disallow");
});

t.test("encode, count and encodeInto of the empty and boundary inputs", (a) => {
    const tok = Tokenizer.fromTiktoken(tinyVocab(["ab"]));
    a.deep(ids(tok, ""), []);
    a.eq(tok.count(""), 0);
    a.deep(tok.encodeBatch([]), []);
    a.deep({ ...tok.encodeInto(new Uint32Array(0), "ab") }, { read: 0, written: 0 }, "zero capacity");
    a.deep({ ...tok.encodeInto(new Uint32Array(4), "") }, { read: 0, written: 0 }, "empty text");
    a.deep({ ...tok.encodeInto(new Uint32Array(1), "ab ab") }, { read: 2, written: 1 }, "stops before the piece that does not fit");
    a.deep(ids(tok, "a\0\0b\u0000"), [97, 0, 0, 98, 0]);
    const big = "ab".repeat(100000);
    a.eq(tok.count(big), tok.encode(big).length);
    a.eq(tok.encode(big).length, 100000, "ab ab ab ... is one piece of 200000 bytes merged to ab tokens");
    a.eq(tok.encode(" ".repeat(70000)).length, ids(tok, " ".repeat(70000)).length);
});

t.test("the vocabulary source may be any byte view", (a) => {
    const v = tinyVocab(["ab"]);
    for (const src of [v, v.buffer, new DataView(v.buffer), new Int8Array(v.buffer), new Uint8ClampedArray(v.buffer)]) a.eq(Tokenizer.fromTiktoken(src).vocabSize, 257);
    a.throws(() => Tokenizer.fromTiktoken(new Uint32Array(8)), TypeError);
});

await t.run();
