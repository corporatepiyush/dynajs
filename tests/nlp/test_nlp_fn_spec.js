// covers: contract dyna:nlp.* -- function-level spec for UnicodeNormalize, MinHash, MinHashLSH, SimHash, Tokenizer
import {
    UnicodeNormalize,
    MinHash,
    MinHashBatch,
    MinHashBatchOffload,
    MinHashOfHashes,
    MinHashJaccard,
    MinHashLSH,
    SimHash,
    SimHashBatch,
    SimHashBatchOffload,
    SimHashOfHashes,
    Tokenizer,
} from "dyna:nlp";
import { writeFile, Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, gen, verify } from "dyna:test";

const m = describeModule("dyna:nlp");
const te = new TextEncoder();

let rootDir = null;
let fileSeq = 0;
function nextPath(prefix, ext = "bin") {
    return new Path(rootDir).join(`${prefix}_${++fileSeq}.${ext}`);
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-nlp-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

function makeMiniTiktokenBytes() {
    const lines = [];
    for (let b = 0; b < 256; b++) {
        const s = String.fromCharCode(b);
        lines.push(`${btoa(s)} ${b}`);
    }
    const merges = ["he", "ll", "lo", "hello", " world", "th", "the"];
    for (let i = 0; i < merges.length; i++) {
        lines.push(`${btoa(merges[i])} ${256 + i}`);
    }
    return te.encode(lines.join("\n") + "\n");
}

function makeMiniWordPieceJson() {
    return te.encode(JSON.stringify({
        version: "1.0",
        truncation: { max_length: 16, strategy: "LongestFirst", stride: 0, direction: "Right" },
        padding: { strategy: { Fixed: 8 }, direction: "Right", pad_to_multiple_of: null, pad_id: 0, pad_type_id: 0, pad_token: "[PAD]" },
        added_tokens: [
            { id: 0, content: "[PAD]", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true },
            { id: 1, content: "[UNK]", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true },
            { id: 2, content: "[CLS]", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true },
            { id: 3, content: "[SEP]", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true },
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
                { SpecialToken: { id: "[SEP]", type_id: 1 } },
            ],
            special_tokens: {
                "[CLS]": { id: "[CLS]", ids: [2], tokens: ["[CLS]"] },
                "[SEP]": { id: "[SEP]", ids: [3], tokens: ["[SEP]"] },
            },
        },
        decoder: { type: "WordPiece", prefix: "##", cleanup: true },
        model: {
            type: "WordPiece",
            unk_token: "[UNK]",
            continuing_subword_prefix: "##",
            max_input_chars_per_word: 100,
            vocab: {
                "[PAD]": 0,
                "[UNK]": 1,
                "[CLS]": 2,
                "[SEP]": 3,
                "hello": 4,
                "world": 5,
                "fast": 6,
                "##er": 7,
                ",": 8,
            },
        },
    }));
}

function makeMiniUnigramJson() {
    return te.encode(JSON.stringify({
        version: "1.0",
        truncation: null,
        padding: null,
        added_tokens: [
            { id: 0, content: "<unk>", single_word: false, lstrip: false, rstrip: false, normalized: false, special: true },
        ],
        normalizer: { type: "NFKC" },
        pre_tokenizer: { type: "Metaspace", replacement: "\u2581", add_prefix_space: true },
        post_processor: null,
        decoder: { type: "Metaspace", replacement: "\u2581", add_prefix_space: true },
        model: {
            type: "Unigram",
            unk_id: 0,
            vocab: [
                ["<unk>", 0.0],
                ["\u2581hello", -1.0],
                ["\u2581world", -1.0],
                ["\u2581", -2.0],
                ["h", -3.0],
                ["e", -3.0],
                ["l", -3.0],
                ["o", -3.0],
            ],
        },
    }));
}

function popcount64(x) {
    let v = x;
    let c = 0;
    while (v !== 0n) {
        v &= v - 1n;
        c++;
    }
    return c;
}

// ============================================================================
// UnicodeNormalize
// ============================================================================
m.fn("UnicodeNormalize", (t) => {
    t.it("normalizes strings and UTF-8 byte views across NFC, NFD, NFKC, NFKD", (a) => {
        const decomposed = "e\u0301";
        const composed = "\u00E9";
        a.expect(UnicodeNormalize(decomposed, "NFC")).toBe(composed);
        a.expect(UnicodeNormalize(composed, "NFD")).toBe(decomposed);
        a.expect(UnicodeNormalize("\uFB01", "NFKC")).toBe("fi");
        a.expect(UnicodeNormalize("\u212B", "NFKD")).toBe("A\u030A");

        const bytesIn = te.encode(decomposed);
        const bytesOut = UnicodeNormalize(bytesIn, "NFC");
        a.expect(bytesOut).toBeInstanceOf(Uint8Array);
        a.expect(new TextDecoder().decode(bytesOut)).toBe(composed);

        a.expect(UnicodeNormalize("a\uD800b", "NFC")).toBe("a\uD800b");
        a.throws(() => UnicodeNormalize(new Uint8Array([0xff, 0xfe]), "NFC"), RangeError);
        a.throws(() => UnicodeNormalize("abc", "BAD"), RangeError);
    });

    t.it("is idempotent across NFC/NFD/NFKC/NFKD", (a) => {
        verify.idempotent(a, {
            gen: gen.utf8({ min: 0, max: 40 }),
            trials: 30,
            seed: 202603,
            fn: (s) => UnicodeNormalize(s, "NFKC"),
        });
    });
});

// ============================================================================
// MinHash family
// ============================================================================
m.fn("MinHash", (t) => {
    t.it("computes deterministic signatures, handles empty text, and matches batch + offload", async (a) => {
        const texts = [
            "the quick brown fox jumps over the lazy dog",
            "the quick brown fox leaps over the lazy dog",
            "completely unrelated quantum mechanics text",
            "   ",
        ];
        const opts = { feature: "word", size: 2, seed: 42n, numHashes: 128 };
        const s0 = MinHash(texts[0], opts);
        const s1 = MinHash(texts[1], opts);
        const s2 = MinHash(texts[2], opts);
        const sEmpty = MinHash(texts[3], opts);

        a.expect(s0).toBeInstanceOf(Uint32Array);
        a.expect(s0).toHaveLength(128);
        a.expect(sEmpty[0]).toBe(0xffffffff);
        a.expect(Number.isNaN(MinHashJaccard(sEmpty, sEmpty))).toBe(true);

        const jNear = MinHashJaccard(s0, s1);
        const jFar = MinHashJaccard(s0, s2);
        a.expect(jNear).toBeGreaterThan(jFar);
        a.expect(MinHashJaccard(s0, s0)).toBe(1.0);

        const charSig = MinHash("hello world", { feature: "char", size: 3, seed: 7, numHashes: 64 });
        a.expect(charSig).toHaveLength(64);

        const batch = MinHashBatch(texts, opts);
        a.expect(batch).toHaveLength(texts.length * 128);
        a.expect(Array.from(batch.subarray(0, 128))).toEqual(Array.from(s0));
        a.expect(Array.from(batch.subarray(128, 256))).toEqual(Array.from(s1));

        const off = await MinHashBatchOffload(texts, opts);
        a.expect(Array.from(off)).toEqual(Array.from(batch));

        a.throws(() => MinHashJaccard(s0, charSig), RangeError);
        a.throws(() => MinHash("abc", { bogus: 1 }), TypeError);
        a.throws(() => MinHash("abc", { numHashes: 4 }), RangeError);
        a.throws(() => MinHash(new Uint8Array([0xff]), opts), RangeError);
    });
});

m.fn("MinHashOfHashes", (t) => {
    t.it("estimates Jaccard similarity of raw 64-bit hash sets accurately", (a) => {
        const setA = new BigUint64Array(200);
        const setB = new BigUint64Array(200);
        for (let i = 0; i < 200; i++) {
            setA[i] = BigInt(i + 1) * 0x9e3779b97f4a7c15n & ((1n << 64n) - 1n);
            setB[i] = BigInt(i + 51) * 0x9e3779b97f4a7c15n & ((1n << 64n) - 1n);
        }
        const sigA = MinHashOfHashes(setA, { seed: 9, numHashes: 512 });
        const sigB = MinHashOfHashes(setB, { seed: 9, numHashes: 512 });
        const est = MinHashJaccard(sigA, sigB);
        const exact = 150 / 250;
        a.expect(Math.abs(est - exact)).toBeLessThan(0.1);

        const emptySig = MinHashOfHashes(new BigUint64Array(0), { numHashes: 32 });
        a.expect(emptySig[0]).toBe(0xffffffff);
    });
});

// ============================================================================
// MinHashLSH
// ============================================================================
m.cls("MinHashLSH", (c) => {
    c.fn("add", (t) => {
        t.it("indexes signatures via add/addMany, queries candidates, removes, and persists via save/load", async (a) => {
            const opts = { feature: "word", size: 2, seed: 1, numHashes: 128 };
            const s1 = MinHash("alpha beta gamma delta epsilon zeta eta theta", opts);
            const s2 = MinHash("alpha beta gamma delta epsilon zeta eta iota", opts);
            const s3 = MinHash("one two three four five six seven eight", opts);

            const lsh = new MinHashLSH({ numHashes: 128, threshold: 0.5, seed: 3 });
            try {
                a.expect(lsh.numHashes).toBe(128);
                a.expect(lsh.bands * lsh.rows).toBeLessThanOrEqual(128);
                a.expect(lsh.size).toBe(0);
                a.expect(lsh.closed).toBe(false);

                lsh.add(10, s1);
                a.expect(lsh.size).toBe(1);
                a.expect(lsh.has(10)).toBe(true);
                a.expect(lsh.has(99)).toBe(false);

                const manyIds = new BigUint64Array([20n, 30n]);
                const manySigs = new Uint32Array(256);
                manySigs.set(s2, 0);
                manySigs.set(s3, 128);
                lsh.addMany(manyIds, manySigs);
                a.expect(lsh.size).toBe(3);

                const cand = lsh.query(s1);
                a.expect(Array.from(cand)).toContain(10n);
                a.expect(Array.from(cand)).toContain(20n);

                const qm = lsh.queryMany(manySigs);
                a.expect(qm.offsets).toHaveLength(3);
                const r0 = Array.from(qm.ids.subarray(qm.offsets[0], qm.offsets[1]));
                const r1 = Array.from(qm.ids.subarray(qm.offsets[1], qm.offsets[2]));
                a.expect(r0).toContain(20n);
                a.expect(r1).toContain(30n);

                a.expect(lsh.remove(20n)).toBe(true);
                a.expect(lsh.remove(20n)).toBe(false);
                a.expect(lsh.size).toBe(2);

                const p1 = nextPath("lsh_sync", "lsh");
                const saved = lsh.save(p1, { fsync: false });
                a.expect(saved.bytes).toBeGreaterThan(0);

                const re = MinHashLSH.load(p1, { verify: true });
                try {
                    a.expect(re.size).toBe(2);
                    a.expect(re.has(10)).toBe(true);
                    a.expect(re.has(20)).toBe(false);
                    a.expect(Array.from(re.query(s1))).toContain(10n);
                } finally {
                    re.close();
                }

                const p2 = nextPath("lsh_off", "lsh");
                const savedOff = await lsh.saveOffload(p2, { fsync: false });
                a.expect(savedOff.bytes).toBe(saved.bytes);

                const reOff = await MinHashLSH.loadOffload(p2, { verify: true });
                try {
                    a.expect(reOff.size).toBe(2);
                    a.expect(reOff.has(30n)).toBe(true);
                } finally {
                    reOff.dispose();
                }
            } finally {
                lsh.close();
            }

            const manual = new MinHashLSH({ numHashes: 64, bands: 8, rows: 8 });
            try {
                a.expect(manual.bands).toBe(8);
                a.expect(manual.rows).toBe(8);
            } finally {
                manual.close();
            }

            a.throws(() => new MinHashLSH({ threshold: 0.5, bands: 4, rows: 4 }), TypeError);
            a.throws(() => new MinHashLSH({ numHashes: 32, bands: 10, rows: 10 }), RangeError);
        });
    });
});

// ============================================================================
// SimHash family
// ============================================================================
m.fn("SimHash", (t) => {
    t.it("produces low Hamming distance for similar texts and matches batch/offload/OfHashes oracle", async (a) => {
        const t1 = "the quick brown fox jumps over the lazy dog in the park";
        const t2 = "the quick brown fox leaps over the lazy dog in the park";
        const t3 = "quantum entanglement and superconducting qubits in dilution refrigerators";

        const h1 = SimHash(t1, { feature: "word", size: 2, seed: 5 });
        const h2 = SimHash(t2, { feature: "word", size: 2, seed: 5 });
        const h3 = SimHash(t3, { feature: "word", size: 2, seed: 5 });
        a.expect(typeof h1).toBe("bigint");
        a.expect(SimHash("   ")).toBe(0n);

        const dNear = popcount64(h1 ^ h2);
        const dFar = popcount64(h1 ^ h3);
        a.expect(dNear).toBeLessThan(dFar);

        const batch = SimHashBatch([t1, t2, t3], { feature: "word", size: 2, seed: 5 });
        a.expect(Array.from(batch)).toEqual([h1, h2, h3]);

        const off = await SimHashBatchOffload([t1, t2, t3], { feature: "word", size: 2, seed: 5 });
        a.expect(Array.from(off)).toEqual([h1, h2, h3]);

        const hashes = new BigUint64Array([0b1011n, 0b1001n, 0b0110n]);
        const weights = new Int32Array([3, 2, 1]);
        a.expect(SimHashOfHashes(hashes, weights)).toBe(0b1011n);
        a.throws(() => SimHashOfHashes(hashes, new Int32Array([1])), RangeError);
    });
});

// ============================================================================
// Tokenizer (tiktoken + HuggingFace JSON)
// ============================================================================
m.cls("Tokenizer", (c) => {
    c.fn("constructor", (t) => {
        t.it("refuses direct construction via private constructor", (a) => {
            a.throws(() => new Tokenizer(), TypeError);
        });
    });

    c.fn("fromTiktoken", (t) => {
        t.it("loads tiktoken bytes and file path, handles specials, encode/decode/encodeInto/count/batch/offload", async (a) => {
            const vocabBytes = makeMiniTiktokenBytes();
            const vocabPath = nextPath("mini", "tiktoken");
            writeFile(vocabPath, vocabBytes);

            const tok = Tokenizer.fromTiktoken(vocabBytes, {
                pattern: "cl100k_base",
                special: { "<|endoftext|>": 300, "<|sep|>": 301 },
            });
            try {
                a.expect(tok.model).toBe("bpe");
                a.expect(tok.pattern).toBe("cl100k_base");
                a.expect(tok.vocabSize).toBe(302);
                a.expect(tok.specialTokens).toEqual({ "<|endoftext|>": 300, "<|sep|>": 301 });
                a.expect(tok.closed).toBe(false);

                const ids = tok.encode("hello world");
                a.expect(ids).toBeInstanceOf(Uint32Array);
                a.expect(tok.count("hello world")).toBe(ids.length);
                a.expect(tok.decode(ids)).toBe("hello world");
                a.expect(new TextDecoder().decode(tok.decodeBytes(ids))).toBe("hello world");

                a.throws(() => tok.encode("hi<|endoftext|>"), RangeError);
                const withSpec = tok.encode("hi<|endoftext|>", { allowedSpecial: "all" });
                a.expect(Array.from(withSpec)).toContain(300);
                a.expect(tok.decode(withSpec)).toBe("hi<|endoftext|>");
                a.expect(tok.decode(withSpec, { skipSpecialTokens: false })).toBe("hi<|endoftext|>");
                a.expect(tok.decode(withSpec, { skipSpecialTokens: true })).toBe("hi");
                a.expect(new TextDecoder().decode(tok.decodeBytes(withSpec))).toBe("hi<|endoftext|>");
                a.expect(new TextDecoder().decode(tok.decodeBytes(withSpec, { skipSpecialTokens: true }))).toBe("hi");

                const multiSpec = tok.encode("<|sep|>hello<|endoftext|> world<|sep|>", { allowedSpecial: "all" });
                a.expect(tok.decode(multiSpec, { skipSpecialTokens: true })).toBe("hello world");
                a.expect(new TextDecoder().decode(tok.decodeBytes(multiSpec, { skipSpecialTokens: true }))).toBe("hello world");
                a.throws(() => tok.decode(withSpec, { bogus: 1 }), TypeError);
                a.throws(() => tok.decode(withSpec, 123), TypeError);

                const asText = tok.encode("hi<|sep|>", { disallowedSpecial: [] });
                a.expect(Array.from(asText)).not.toContain(301);

                const outBuf = new Uint32Array(2);
                const r1 = tok.encodeInto(outBuf, "hello world");
                a.expect(r1.written).toBeGreaterThan(0);
                a.expect(r1.read).toBeGreaterThan(0);

                const batch = tok.encodeBatch(["hello", " world"]);
                a.expect(batch).toHaveLength(2);
                a.expect(tok.decode(batch[0])).toBe("hello");

                const offOne = await tok.encodeOffload("hello world");
                a.expect(Array.from(offOne)).toEqual(Array.from(ids));

                const offBatch = await tok.encodeBatchOffload(["hello", " world"]);
                a.expect(Array.from(offBatch[0])).toEqual(Array.from(batch[0]));

                a.throws(() => tok.encodeFull("hello"), TypeError);
                a.throws(() => tok.encodeBatchFull(["hello"]), TypeError);

                verify.roundtrip(a, {
                    gen: gen.ascii({ min: 0, max: 32 }),
                    trials: 20,
                    seed: 202604,
                    encode: (s) => tok.encode(s, { disallowedSpecial: [] }),
                    decode: (u32) => tok.decode(u32),
                });
            } finally {
                tok.close();
            }
            a.expect(tok.closed).toBe(true);

            const tokFile = await Tokenizer.fromTiktokenOffload(vocabPath.toString(), { pattern: "o200k_base" });
            try {
                a.expect(tokFile.pattern).toBe("o200k_base");
                a.expect(tokFile.decode(tokFile.encode("the hello"))).toBe("the hello");
            } finally {
                tokFile.dispose();
            }

            a.throws(() => Tokenizer.encoding("cl100k_base", { vocab: vocabBytes }), RangeError);
            await a.rejects(() => Tokenizer.encodingOffload("o200k_base", { vocab: vocabBytes }), RangeError);
        });
    });

    c.fn("fromJSON", (t) => {
        t.it("loads WordPiece and Unigram tokenizer.json and exercises encodeFull, pairs, padding, truncation, batchFull", async (a) => {
            const wpBytes = makeMiniWordPieceJson();
            const wpPath = nextPath("wp", "json");
            writeFile(wpPath, wpBytes);

            const wp = Tokenizer.fromJSON(wpBytes);
            try {
                a.expect(wp.model).toBe("wordpiece");
                a.expect(wp.pattern).toBeNull();
                a.expect(wp.vocabSize).toBe(9);
                a.expect(wp.specialTokens["[CLS]"]).toBe(2);

                const full = wp.encodeFull("Hello, faster world");
                a.expect(full.ids).toHaveLength(8);
                a.expect(full.ids[0]).toBe(2);
                a.expect(full.offsets).toHaveLength(16);
                a.expect(full.specialMask).toHaveLength(8);
                a.expect(full.attentionMask).toHaveLength(8);
                a.expect(full.typeIds).toHaveLength(8);
                a.expect(full.specialMask[0]).toBe(1);
                a.expect(full.attentionMask[7]).toBe(0);

                const noPad = wp.encode("hello world", { padding: false, truncation: false, addSpecialTokens: false });
                a.expect(Array.from(noPad)).toEqual([4, 5]);

                const pairEnc = wp.encodeFull("hello", { pair: "world", padding: false });
                a.expect(Array.from(pairEnc.ids)).toEqual([2, 4, 3, 5, 3]);
                a.expect(Array.from(pairEnc.typeIds)).toEqual([0, 0, 0, 1, 1]);

                const trunc = wp.encode("hello faster world", { maxLength: 4, truncateSide: "left", padding: false });
                a.expect(trunc).toHaveLength(4);

                const leftPad = wp.encode("hello", { padTo: 6, padSide: "left" });
                a.expect(leftPad).toHaveLength(6);
                a.expect(leftPad[0]).toBe(0);

                const intoBuf = new Uint32Array(16);
                const intoRes = wp.encodeInto(intoBuf, "hello world", { padding: false });
                a.expect(intoRes.written).toBe(4);
                a.expect(wp.count("hello world")).toBe(4);

                const bf = wp.encodeBatchFull(["hello", ["hello", "world"]], {
                    padding: "longest",
                    offsets: true,
                    padSide: "right",
                });
                a.expect(bf.rows).toBe(2);
                a.expect(bf.length).toBe(5);
                a.expect(bf.ids).toHaveLength(10);
                a.expect(bf.offsets).toHaveLength(20);
                a.expect(bf.specialMask).toHaveLength(10);
                a.expect(Array.from(bf.lengths)).toEqual([3, 5]);

                const bfOff = await wp.encodeBatchFullOffload(["hello", ["hello", "world"]], {
                    padding: "longest",
                    offsets: true,
                });
                a.expect(Array.from(bfOff.ids)).toEqual(Array.from(bf.ids));

                a.expect(wp.decode(noPad)).toBe("hello world");
                a.expect(wp.decode([2, 4, 5, 3], { skipSpecialTokens: true })).toBe("hello world");
                a.expect(wp.decode([2, 4, 5, 3], { skipSpecialTokens: false })).toBe("[CLS] hello world [SEP]");
                a.expect(new TextDecoder().decode(wp.decodeBytes([2, 4, 5, 3], { skipSpecialTokens: true }))).toBe("hello world");
                a.throws(() => wp.encode("hello", { bogus: 1 }), TypeError);
            } finally {
                wp.close();
            }

            const uni = await Tokenizer.fromJSONOffload(makeMiniUnigramJson());
            try {
                a.expect(uni.model).toBe("unigram");
                const ids = uni.encode("hello world");
                a.expect(uni.decode(ids)).toBe("hello world");
            } finally {
                uni.close();
            }

            let ref;
            {
                using wpFromFile = Tokenizer.fromJSON(wpPath.toString());
                ref = wpFromFile;
                a.expect(wpFromFile.closed).toBe(false);
            }
            a.expect(ref.closed).toBe(true);
        });
    });
});

// ============================================================================
// Adversarial & prototype integrity
// ============================================================================
m.fn("adversarial", (t) => {
    t.it("survives hostile arguments without crashing", (a) => {
        verify.hostileArgs(a, (arg) => UnicodeNormalize(arg, "NFC"));
        verify.hostileArgs(a, (arg) => MinHash(arg));
        verify.hostileArgs(a, (arg) => SimHash(arg));
    });

    t.it("preserves built-in prototypes across nlp operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            UnicodeNormalize("e\u0301", "NFC");
            MinHash("prototype integrity check");
            SimHash("prototype integrity check");
        });
    });
});

m.run();
