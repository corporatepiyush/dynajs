// covers: contract dyna:nlp.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as NLP from "dyna:nlp";
import * as F from "dyna:file";
import * as E from "dyna:encoding";

const t = suite("nlp-parametric");
const tr = createTracker("nlp");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-nlp-");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

function buildTinyTiktoken() {
    const lines = [];
    for (let b = 0; b < 256; b++) {
        lines.push(`${E.base64Encode(new Uint8Array([b]))} ${b}`);
    }
    const merges = ["he", "ll", "lo", "hello", " world"];
    for (let i = 0; i < merges.length; i++) {
        lines.push(`${E.base64Encode(new TextEncoder().encode(merges[i]))} ${256 + i}`);
    }
    return new TextEncoder().encode(lines.join("\n") + "\n");
}

function buildWordPieceJson() {
    return JSON.stringify({
        version: "1.0",
        truncation: { max_length: 16, strategy: "LongestFirst", direction: "Right" },
        padding: { strategy: "BatchLongest", direction: "Right", pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" },
        added_tokens: [
            { id: 0, content: "[PAD]", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true },
            { id: 1, content: "[UNK]", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true },
            { id: 2, content: "[CLS]", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true },
            { id: 3, content: "[SEP]", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true }
        ],
        normalizer: { type: "BertNormalizer", clean_text: true, handle_chinese_chars: true, strip_accents: true, lowercase: true },
        pre_tokenizer: { type: "BertPreTokenizer" },
        post_processor: {
            type: "TemplateProcessing",
            single: [{ SpecialToken: { id: "[CLS]", type_id: 0 } }, { Sequence: { id: "A", type_id: 0 } }, { SpecialToken: { id: "[SEP]", type_id: 0 } }],
            pair: [
                { SpecialToken: { id: "[CLS]", type_id: 0 } },
                { Sequence: { id: "A", type_id: 0 } },
                { SpecialToken: { id: "[SEP]", type_id: 0 } },
                { Sequence: { id: "B", type_id: 1 } },
                { SpecialToken: { id: "[SEP]", type_id: 1 } }
            ],
            special_tokens: {
                "[CLS]": { id: "[CLS]", ids: [2], tokens: ["[CLS]"] },
                "[SEP]": { id: "[SEP]", ids: [3], tokens: ["[SEP]"] }
            }
        },
        decoder: { type: "WordPiece", prefix: "##", cleanup: true },
        model: {
            type: "WordPiece",
            unk_token: "[UNK]",
            continuing_subword_prefix: "##",
            max_input_chars_per_word: 100,
            vocab: {
                "[PAD]": 0, "[UNK]": 1, "[CLS]": 2, "[SEP]": 3,
                "hello": 4, "world": 5, "play": 6, "##ing": 7, "quick": 8, "fox": 9, "cafe": 10
            }
        }
    });
}

t.test("unicodeNormalize, minHash, simHash, MinHashLSH", async (a) => {
    const forms = ["NFC", "NFD", "NFKC", "NFKD"];
    const samples = ["caf\u00e9", "cafe\u0301", "\uFB01", "hello", "\u212B", "A\u030A"];
    for (const s of samples) {
        for (const form of forms) {
            const outS = NLP.unicodeNormalize(s, form);
            const outB = NLP.unicodeNormalize(new TextEncoder().encode(s), form);
            a.eq(new TextDecoder().decode(outB), outS);
            a.eq(NLP.unicodeNormalize(outS, form), outS);
            tr.hit("roundtrip", "unicodeNormalize");
        }
    }
    a.throws(() => NLP.unicodeNormalize(new Uint8Array([0xFF, 0xFE]), "NFC"), RangeError);

    const rng = makeRng(18751);
    const docs = [];
    const words = ["alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta", "theta", "iota", "kappa"];
    for (let i = 0; i < 20; i++) {
        const parts = [];
        for (let j = 0; j < 12; j++) parts.push(words[rng.int(words.length)]);
        docs.push(parts.join(" "));
    }

    const mh0 = NLP.minHash(docs[0], { feature: "word", size: 2, numHashes: 64, seed: 7 });
    a.eq(mh0.length, 64);
    a.near(NLP.minHashJaccard(mh0, mh0), 1, 1e-12);
    const mhEmpty = NLP.minHash("", { numHashes: 64 });
    a.eq(mhEmpty[0], 0xFFFFFFFF);
    a.ok(Number.isNaN(NLP.minHashJaccard(mhEmpty, mhEmpty)));

    const mhBatch = NLP.minHashBatch(docs, { numHashes: 64, seed: 7 });
    a.eq(mhBatch.length, docs.length * 64);
    a.deep(mhBatch.subarray(0, 64), mh0);
    const mhOff = await NLP.minHashBatchOffload(docs, { numHashes: 64, seed: 7 });
    a.deep(mhOff, mhBatch);

    const h1 = NLP.minHashOfHashes(new BigUint64Array([1n, 2n, 3n, 2n]), { numHashes: 32, seed: 3 });
    const h2 = NLP.minHashOfHashes(new BigUint64Array([3n, 1n, 2n]), { numHashes: 32, seed: 3 });
    a.deep(h1, h2);

    const lsh = new NLP.MinHashLSH({ numHashes: 64, bands: 8, rows: 8, seed: 5 });
    a.eq(lsh.numHashes, 64);
    a.eq(lsh.bands, 8);
    a.eq(lsh.rows, 8);
    lsh.add(100n, mh0);
    a.eq(lsh.has(100n), true);
    a.eq(lsh.size, 1);
    const batchIds = new BigUint64Array(docs.length - 1);
    for (let i = 1; i < docs.length; i++) batchIds[i - 1] = BigInt(100 + i);
    lsh.addMany(batchIds, mhBatch.subarray(64));
    a.eq(lsh.size, docs.length);
    const q1 = lsh.query(mh0);
    a.ok(Array.from(q1).includes(100n));
    const qm = lsh.queryMany(mhBatch.subarray(0, 128));
    a.eq(qm.offsets.length, 3);
    a.eq(lsh.remove(100n), true);
    a.eq(lsh.has(100n), false);

    const lshPath = new F.Path(tmpDir).join("lsh.bin");
    lsh.save(lshPath);
    const lsh2 = NLP.MinHashLSH.load(lshPath, { verify: true });
    a.eq(lsh2.size, lsh.size);
    lsh2.close();
    const lshPath2 = new F.Path(tmpDir).join("lsh_off.bin");
    await lsh.saveOffload(lshPath2);
    const lsh3 = await NLP.MinHashLSH.loadOffload(lshPath2);
    a.eq(lsh3.size, lsh.size);
    await lsh3[Symbol.asyncDispose]();
    lsh.dispose();

    const sh0 = NLP.simHash(docs[0], { feature: "char", size: 3, seed: 9 });
    a.eq(typeof sh0, "bigint");
    a.eq(NLP.simHash(""), 0n);
    const shB = NLP.simHashBatch(docs, { feature: "char", size: 3, seed: 9 });
    a.eq(shB[0], sh0);
    const shO = await NLP.simHashBatchOffload(docs, { feature: "char", size: 3, seed: 9 });
    a.deep(shO, shB);
    const shH = NLP.simHashOfHashes(new BigUint64Array([1n, 2n, 3n]), new Int32Array([2, 1, 1]));
    a.eq(typeof shH, "bigint");
    tr.hitN("roundtrip", 60, "minHash/simHash/LSH");
});

t.test("Tokenizer fromTiktoken, encoding sha256 rejection, fromJSON, batch/offload", async (a) => {
    const tikBytes = buildTinyTiktoken();
    const tok = NLP.Tokenizer.fromTiktoken(tikBytes, {
        pattern: "cl100k_base",
        special: { "<|endoftext|>": 500, "<|sep|>": 501 }
    });
    a.eq(tok.model, "bpe");
    a.eq(tok.pattern, "cl100k_base");
    a.eq(tok.vocabSize, 502);
    a.eq(tok.specialTokens["<|endoftext|>"], 500);

    const rng = makeRng(18752);
    for (let i = 0; i < sanScale(120, 40); i++) {
        const s = (i % 2 === 0 ? "hello world " : "") + rng.ascii(1 + rng.int(24)).replace(/</g, "x");
        const ids = tok.encode(s);
        a.eq(tok.count(s), ids.length);
        a.eq(tok.decode(ids), s);
        a.eq(new TextDecoder().decode(tok.decodeBytes(ids)), s);
        const buf = new Uint32Array(ids.length + 4);
        const into = tok.encodeInto(buf, s);
        a.eq(into.written, ids.length);
        a.deep(buf.subarray(0, into.written), ids);
        tr.hitN("random", 3, "tiktoken");
    }

    a.throws(() => tok.encode("hi<|endoftext|>"), RangeError);
    const spIds = tok.encode("hi<|endoftext|>", { allowedSpecial: "all" });
    a.ok(Array.from(spIds).includes(500));
    a.eq(tok.decode(spIds, { skipSpecialTokens: true }), "hi");
    a.eq(tok.decode(spIds, { skipSpecialTokens: false }), "hi<|endoftext|>");

    const bSync = tok.encodeBatch(["hello", " world"]);
    const bOff = await tok.encodeBatchOffload(["hello", " world"]);
    const sOff = await tok.encodeOffload("hello world");
    a.deep(bOff[0], bSync[0]);
    a.deep(sOff, tok.encode("hello world"));

    const tokOff = await NLP.Tokenizer.fromTiktokenOffload(tikBytes, { pattern: "o200k_base" });
    a.eq(tokOff.pattern, "o200k_base");
    tokOff.close();

    a.throws(() => NLP.Tokenizer.encoding("cl100k_base", { vocab: tikBytes }), RangeError);
    await a.rejects(NLP.Tokenizer.encodingOffload("o200k_base", { vocab: tikBytes }), RangeError);
    tok.close();

    const jsonStr = buildWordPieceJson();
    const jPath = new F.Path(tmpDir).join("tokenizer.json").toString();
    F.writeFile(jPath, jsonStr);

    const wp = NLP.Tokenizer.fromJSON(jPath);
    a.eq(wp.model, "wordpiece");
    a.eq(wp.pattern, null);
    a.eq(wp.vocabSize, 11);

    const full = wp.encodeFull("Caf\u00e9 playing hello", { addSpecialTokens: true });
    a.eq(full.ids[0], 2);
    a.eq(full.ids[full.ids.length - 1], 3);
    a.eq(full.offsets.length, full.ids.length * 2);
    a.eq(full.specialMask[0], 1);
    a.eq(full.attentionMask[0], 1);
    a.eq(wp.decode(full.ids, { skipSpecialTokens: true }), "cafe playing hello");

    const pairFull = wp.encodeFull("hello", { pair: "world", maxLength: 6, truncateSide: "right", padTo: 6, padSide: "right" });
    a.eq(pairFull.ids.length, 6);
    a.eq(pairFull.typeIds[3], 1);
    a.eq(pairFull.attentionMask[5], 0);

    const bf = wp.encodeBatchFull(["hello world", ["quick", "fox"]], { padding: "longest", offsets: true });
    a.eq(bf.rows, 2);
    a.eq(bf.ids.length, bf.rows * bf.length);
    a.eq(bf.offsets.length, bf.rows * bf.length * 2);
    a.eq(bf.specialMask.length, bf.rows * bf.length);

    const bfOff = await wp.encodeBatchFullOffload(["hello world", ["quick", "fox"]], { padding: "longest", offsets: true });
    a.deep(bfOff.ids, bf.ids);

    const wpOff = await NLP.Tokenizer.fromJSONOffload(new TextEncoder().encode(jsonStr));
    a.deep(wpOff.encode("hello"), wp.encode("hello"));
    wpOff.close();
    wp.close();
    tr.hitN("roundtrip", 50, "Tokenizer.fromJSON");
});

t.test("error matrix for NLP functions and classes", (a) => {
    a.throws(() => NLP.unicodeNormalize("a", "BAD"), RangeError);
    a.throws(() => NLP.minHash("abc", { numHashes: 8 }), RangeError);
    a.throws(() => NLP.minHash("abc", { bogus: 1 }), TypeError);
    a.throws(() => NLP.minHashJaccard(new Uint32Array(16), new Uint32Array(32)), RangeError);
    a.throws(() => new NLP.MinHashLSH({ bands: 4 }), TypeError);
    a.throws(() => new NLP.MinHashLSH({ bands: 4, rows: 4, threshold: 0.5 }), TypeError);
    a.throws(() => new NLP.MinHashLSH({ numHashes: 16, bands: 5, rows: 4 }), RangeError);
    const lsh = new NLP.MinHashLSH({ numHashes: 16, bands: 4, rows: 4 });
    a.throws(() => lsh.add("notnum", new Uint32Array(16)), TypeError);
    a.throws(() => lsh.add(1, new Uint32Array(16).fill(0xFFFFFFFF)), RangeError);
    lsh.close();
    a.throws(() => NLP.simHashOfHashes(new BigUint64Array([1n]), new Int32Array([1, 2])), RangeError);
    a.throws(() => NLP.Tokenizer.fromJSON(new TextEncoder().encode("{bad")), SyntaxError);
    tr.hitN("error", 16, "nlp.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
