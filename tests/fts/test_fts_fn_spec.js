// covers: contract dyna:fts.* -- function-level spec for TermDictionary and Index (BM25, queries, segments, persist)
import { TermDictionary, Index } from "dyna:fts";
import { describeModule, gen, verify } from "dyna:test";

const m = describeModule("dyna:fts");

// ============================================================================
// TermDictionary
// ============================================================================
m.cls("TermDictionary", (c) => {
    c.fn("constructor", (t) => {
        t.it("refuses direct construction via private constructor", (a) => {
            a.throws(() => new TermDictionary(), TypeError);
        });
    });

    c.fn("build", (t) => {
        t.it("builds from sorted or unsorted entries with safe integers and uint64 bigints", async (a) => {
            const bigVal = (1n << 63n) + 42n;
            const maxVal = (1n << 64n) - 1n;
            const td = await TermDictionary.build([
                ["zebra", 3],
                ["apple", 0],
                ["banana", 9007199254740991],
                ["omega", bigVal],
                ["maxu64", maxVal],
                ["café", 7],
            ]);
            try {
                a.expect(td.size).toBe(6);
                a.expect(td.closed).toBe(false);
                a.expect(td.get("apple")).toBe(0);
                a.expect(td.get("zebra")).toBe(3);
                a.expect(td.get("banana")).toBe(9007199254740991);
                a.expect(td.get("omega")).toBe(bigVal);
                a.expect(td.get("maxu64")).toBe(maxVal);
                a.expect(td.get("café")).toBe(7);
            } finally {
                td.close();
            }
        });

        t.it("builds empty dictionary and offloaded large dictionary (>512 entries)", async (a) => {
            const empty = await TermDictionary.build([]);
            try {
                a.expect(empty.size).toBe(0);
                a.expect(empty.has("a")).toBe(false);
                a.expect(empty.get("a")).toBeUndefined();
            } finally {
                empty.close();
            }

            const entries = [];
            for (let i = 0; i < 650; i++) {
                entries.push([`term_${String(i).padStart(4, "0")}`, i * 10]);
            }
            const big = await TermDictionary.build(entries);
            try {
                a.expect(big.size).toBe(650);
                a.expect(big.get("term_0000")).toBe(0);
                a.expect(big.get("term_0649")).toBe(6490);
                a.expect(big.has("term_0321")).toBe(true);
                a.expect(big.has("term_9999")).toBe(false);
            } finally {
                big.close();
            }
        });

        t.it("rejects duplicate terms, lone surrogates, negative or out-of-range values", async (a) => {
            await a.rejects(() => TermDictionary.build([["dup", 1], ["dup", 2]]), TypeError);
            await a.rejects(() => TermDictionary.build([["bad\uD800", 1]]), TypeError);
            await a.rejects(() => TermDictionary.build([["neg", -1]]), RangeError);
            await a.rejects(() => TermDictionary.build([["bigneg", -1n]]), RangeError);
            await a.rejects(() => TermDictionary.build([["toobig", 1n << 64n]]), RangeError);
            await a.rejects(() => TermDictionary.build("not-array"), TypeError);
        });
    });

    c.fn("get", (t) => {
        t.it("returns stored value or undefined for absent terms", async (a) => {
            const td = await TermDictionary.build([["alpha", 11], ["beta", 22]]);
            try {
                a.expect(td.get("alpha")).toBe(11);
                a.expect(td.get("beta")).toBe(22);
                a.expect(td.get("gamma")).toBeUndefined();
                a.expect(td.get("")).toBeUndefined();
            } finally {
                td.close();
            }
        });
    });

    c.fn("has", (t) => {
        t.it("checks exact membership", async (a) => {
            const td = await TermDictionary.build([["", 0], ["rust", 1], ["rustc", 2]]);
            try {
                a.expect(td.has("")).toBe(true);
                a.expect(td.has("rust")).toBe(true);
                a.expect(td.has("rustc")).toBe(true);
                a.expect(td.has("rus")).toBe(false);
            } finally {
                td.close();
            }
        });
    });

    c.fn("prefix", (t) => {
        t.it("returns UTF-8 byte-ordered prefix matches respecting limit option", async (a) => {
            const td = await TermDictionary.build([
                ["app", 1],
                ["apple", 2],
                ["application", 3],
                ["apply", 4],
                ["banana", 5],
            ]);
            try {
                const all = td.prefix("app");
                a.expect(all).toEqual([
                    ["app", 1],
                    ["apple", 2],
                    ["application", 3],
                    ["apply", 4],
                ]);
                const limited = td.prefix("app", { limit: 2 });
                a.expect(limited).toEqual([
                    ["app", 1],
                    ["apple", 2],
                ]);
                a.expect(td.prefix("app", { limit: 0 })).toEqual([]);
                a.expect(td.prefix("zzz")).toEqual([]);
                a.throws(() => td.prefix("app", { bogus: 1 }), TypeError);
                a.throws(() => td.prefix("app", { limit: -1 }), RangeError);
            } finally {
                td.close();
            }
        });
    });

    c.fn("fuzzy", (t) => {
        t.it("matches within maxEdits with transpositions on and off", async (a) => {
            const td = await TermDictionary.build([
                ["form", 1],
                ["from", 2],
                ["fork", 3],
                ["four", 4],
                ["frames", 5],
            ]);
            try {
                const d0 = td.fuzzy("from", { maxEdits: 0 });
                a.expect(d0).toEqual([["from", 2, 0]]);

                const withTrans = td.fuzzy("from", { maxEdits: 1, transpositions: true });
                a.expect(withTrans.map((x) => x[0])).toContain("form");
                const formHit = withTrans.find((x) => x[0] === "form");
                a.expect(formHit[2]).toBe(1);

                const noTrans = td.fuzzy("from", { maxEdits: 1, transpositions: false });
                a.expect(noTrans.map((x) => x[0])).not.toContain("form");

                const lim = td.fuzzy("from", { maxEdits: 2, limit: 2 });
                a.expect(lim).toHaveLength(2);
                a.expect(lim[0][2]).toBeLessThanOrEqual(lim[1][2]);

                a.throws(() => td.fuzzy("bad\uD800"), TypeError);
                a.throws(() => td.fuzzy("from", { maxEdits: 3 }), RangeError);
                a.throws(() => td.fuzzy("from", { bogus: true }), TypeError);
            } finally {
                td.close();
            }
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips through open() with Uint8Array and ArrayBuffer and rejects corrupt bytes", async (a) => {
            const td = await TermDictionary.build([
                ["alpha", 1],
                ["beta", 2],
                ["gamma", (1n << 60n) + 7n],
            ]);
            try {
                const bytes = td.serialize();
                a.expect(bytes).toBeInstanceOf(Uint8Array);
                a.expect(bytes.byteLength).toBeGreaterThan(0);

                const reopened = await TermDictionary.open(bytes);
                try {
                    a.expect(reopened.size).toBe(3);
                    a.expect(reopened.get("alpha")).toBe(1);
                    a.expect(reopened.get("gamma")).toBe((1n << 60n) + 7n);
                } finally {
                    reopened.close();
                }

                const fromBuf = await TermDictionary.open(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
                try {
                    a.expect(fromBuf.size).toBe(3);
                    a.expect(fromBuf.has("beta")).toBe(true);
                } finally {
                    fromBuf.close();
                }

                const corrupt = bytes.slice();
                corrupt[0] ^= 0xff;
                await a.rejects(() => TermDictionary.open(corrupt), SyntaxError);
                await a.rejects(() => TermDictionary.open(new Uint8Array(4)), SyntaxError);
            } finally {
                td.close();
            }
        });

        t.it("verifies deterministic serialize/open roundtrip over generated term tables", async (a) => {
            const entries = [];
            for (let i = 0; i < 60; i++) {
                entries.push([`k_${i}`, i * 7 + 3]);
            }
            const td = await TermDictionary.build(entries);
            const raw = td.serialize();
            td.close();

            const td2 = await TermDictionary.open(raw);
            try {
                for (let i = 0; i < 60; i++) {
                    a.expect(td2.get(`k_${i}`)).toBe(i * 7 + 3);
                }
            } finally {
                td2.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close, dispose, Symbol.dispose, and rejects post-close calls", async (a) => {
            const td1 = await TermDictionary.build([["a", 1]]);
            a.expect(td1.closed).toBe(false);
            td1.close();
            a.expect(td1.closed).toBe(true);
            td1.close();
            a.throws(() => td1.get("a"), TypeError);
            a.throws(() => td1.has("a"), TypeError);
            a.throws(() => td1.prefix("a"), TypeError);
            a.throws(() => td1.fuzzy("a"), TypeError);
            a.throws(() => td1.serialize(), TypeError);

            const td2 = await TermDictionary.build([["b", 2]]);
            td2.dispose();
            a.expect(td2.closed).toBe(true);

            let ref;
            {
                using td3 = await TermDictionary.build([["c", 3]]);
                ref = td3;
                a.expect(td3.size).toBe(1);
            }
            a.expect(ref.closed).toBe(true);
        });
    });
});

// ============================================================================
// Index
// ============================================================================
m.cls("Index", (c) => {
    c.fn("constructor", (t) => {
        t.it("creates an index with weighted schema and BM25 options and rejects invalid schemas", (a) => {
            const idx = new Index({ title: { weight: 3.0 }, body: { weight: 1.0 } }, { k1: 1.5, b: 0.75 });
            try {
                a.expect(idx.fields).toEqual(["title", "body"]);
                a.expect(idx.docCount).toBe(0);
                a.expect(idx.segmentCount).toBe(0);
                a.expect(idx.pendingCount).toBe(0);
                a.expect(idx.closed).toBe(false);
            } finally {
                idx.close();
            }

            a.throws(() => new Index({}), RangeError);
            a.throws(() => new Index({ id: { weight: 1 } }), TypeError);
            a.throws(() => new Index({ title: { weight: 0 } }), RangeError);
            a.throws(() => new Index({ title: { weight: -1 } }), RangeError);
            a.throws(() => new Index({ title: { weight: NaN } }), RangeError);
            a.throws(() => new Index({ title: {} }, { k1: -1 }), RangeError);
            a.throws(() => new Index({ title: {} }, { b: 1.5 }), RangeError);
            a.throws(() => new Index({ title: {} }, { bogus: 1 }), TypeError);
        });
    });

    c.fn("add", (t) => {
        t.it("buffers documents, deduplicates pending adds by id, and commits into segments", async (a) => {
            const idx = new Index({ title: { weight: 2 }, body: {} });
            try {
                idx.add({ id: "d1", title: "alpha", body: "initial text" });
                a.expect(idx.pendingCount).toBe(1);
                a.expect(idx.docCount).toBe(0);

                idx.add({ id: "d1", title: "alpha", body: "replaced text" });
                a.expect(idx.pendingCount).toBe(1);

                idx.add({ id: "d2", title: "beta", body: "second document" });
                a.expect(idx.pendingCount).toBe(2);

                await idx.commit();
                a.expect(idx.pendingCount).toBe(0);
                a.expect(idx.docCount).toBe(2);
                a.expect(idx.segmentCount).toBe(1);

                const hits = idx.search("replaced");
                a.expect(hits.map((h) => h.id)).toEqual(["d1"]);
                a.expect(idx.search("initial")).toEqual([]);

                a.throws(() => idx.add({ id: "" }), TypeError);
                a.throws(() => idx.add({ title: "missing id" }), TypeError);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("remove", (t) => {
        t.it("removes both pending and committed documents immediately", async (a) => {
            const idx = new Index({ body: {} });
            try {
                idx.add({ id: "d1", body: "quick brown fox" });
                idx.add({ id: "d2", body: "lazy brown dog" });
                await idx.commit();
                a.expect(idx.docCount).toBe(2);

                idx.add({ id: "d3", body: "pending fox" });
                a.expect(idx.pendingCount).toBe(1);
                idx.remove("d3");
                a.expect(idx.pendingCount).toBe(0);

                idx.remove("d1");
                a.expect(idx.docCount).toBe(1);
                const hits = idx.search("brown");
                a.expect(hits.map((h) => h.id)).toEqual(["d2"]);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("merge", (t) => {
        t.it("compacts multiple segments into one and purges deleted documents", async (a) => {
            const idx = new Index({ body: {} });
            try {
                idx.add({ id: "a", body: "rust systems programming" });
                await idx.commit();
                idx.add({ id: "b", body: "javascript runtime engine" });
                await idx.commit();
                idx.add({ id: "c", body: "systems runtime search" });
                await idx.commit();
                a.expect(idx.segmentCount).toBe(3);
                a.expect(idx.docCount).toBe(3);

                idx.remove("b");
                a.expect(idx.docCount).toBe(2);

                await idx.merge();
                a.expect(idx.segmentCount).toBe(1);
                a.expect(idx.docCount).toBe(2);

                const hits = idx.search("runtime");
                a.expect(hits.map((h) => h.id)).toEqual(["c"]);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("search", (t) => {
        t.it("supports boolean AND/OR/NOT, +/-, parens, field:term, prefix*, fuzzy~1/~2, phrases, and options", async (a) => {
            const idx = new Index({ title: { weight: 3 }, body: { weight: 1 } });
            try {
                idx.add({ id: "1", title: "Full Text Search", body: "bm25 ranking algorithm for fast search" });
                idx.add({ id: "2", title: "Vector Search", body: "hnsw approximate nearest neighbor index" });
                idx.add({ id: "3", title: "Database Engine", body: "lsm tree storage with bloom filters" });
                idx.add({ id: "4", title: "Search Tricks", body: "exact phrase matching and fuzzy spelling" });
                await idx.commit();

                const andHits = idx.search("search AND bm25");
                a.expect(andHits.map((h) => h.id)).toEqual(["1"]);

                const notHits = idx.search("search NOT hnsw");
                a.expect(notHits.map((h) => h.id)).not.toContain("2");
                a.expect(notHits.map((h) => h.id)).toContain("1");

                const pmHits = idx.search("+search -vector");
                a.expect(pmHits.map((h) => h.id)).not.toContain("2");

                const parenHits = idx.search("(lsm OR hnsw) AND (filters OR neighbor)");
                a.expect(parenHits.map((h) => h.id).sort()).toEqual(["2", "3"]);

                const fieldHits = idx.search("title:vector");
                a.expect(fieldHits.map((h) => h.id)).toEqual(["2"]);

                const prefixHits = idx.search("algor*");
                a.expect(prefixHits.map((h) => h.id)).toEqual(["1"]);

                const fuzzyHits = idx.search("algorithn~1");
                a.expect(fuzzyHits.map((h) => h.id)).toEqual(["1"]);

                const fuzzy2Hits = idx.search("speling~2");
                a.expect(fuzzy2Hits.map((h) => h.id)).toEqual(["4"]);

                const phraseHits = idx.search('"exact phrase"');
                a.expect(phraseHits.map((h) => h.id)).toEqual(["4"]);

                const optAnd = idx.search("search bm25", { operator: "and" });
                a.expect(optAnd.map((h) => h.id)).toEqual(["1"]);

                const optFields = idx.search("vector", { fields: ["title"] });
                a.expect(optFields.map((h) => h.id)).toEqual(["2"]);

                const optLimit = idx.search("search", { limit: 1, k1: 1.5, b: 0.5, maxExpansions: 32 });
                a.expect(optLimit).toHaveLength(1);
                a.expect(optLimit[0].score).toBeGreaterThan(0);

                a.throws(() => idx.search("search", { operator: "xor" }), RangeError);
                a.throws(() => idx.search("search", { bogus: 1 }), TypeError);
                a.throws(() => idx.search("search", { limit: -1 }), RangeError);
                a.throws(() => idx.search("search", { maxExpansions: 0 }), RangeError);
            } finally {
                idx.close();
            }
        });

        t.it("ranks documents consistently with BM25 term frequency, field weight, and length normalization", async (a) => {
            const idx = new Index({ title: { weight: 4 }, body: { weight: 1 } }, { k1: 1.2, b: 0.75 });
            try {
                idx.add({ id: "title_match", title: "quantum", body: "general physics notes" });
                idx.add({ id: "body_hi_tf", title: "notes", body: "quantum quantum quantum" });
                idx.add({ id: "body_lo_tf_long", title: "notes", body: "quantum one two three four five six seven eight nine ten" });
                await idx.commit();

                const hits = idx.search("quantum");
                a.expect(hits).toHaveLength(3);
                a.expect(hits[0].id).toBe("title_match");
                a.expect(hits[1].id).toBe("body_hi_tf");
                a.expect(hits[2].id).toBe("body_lo_tf_long");
                a.expect(hits[0].score).toBeGreaterThan(hits[1].score);
                a.expect(hits[1].score).toBeGreaterThan(hits[2].score);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips committed segments via serialize() and Index.open() and rejects corrupt images", async (a) => {
            const idx = new Index({ title: { weight: 2 }, body: {} }, { k1: 1.3, b: 0.7 });
            try {
                idx.add({ id: "doc1", title: "C17 Engine", body: "portable full text index" });
                idx.add({ id: "doc2", title: "BM25 WAND", body: "block max wand scoring" });
                await idx.commit();

                const bytes = idx.serialize();
                a.expect(bytes).toBeInstanceOf(Uint8Array);
                const baseline = idx.search("wand");

                const reopened = await Index.open(bytes);
                try {
                    a.expect(reopened.docCount).toBe(2);
                    a.expect(reopened.segmentCount).toBe(1);
                    a.expect(reopened.fields).toEqual(["title", "body"]);
                    a.expect(reopened.search("wand")).toEqual(baseline);
                } finally {
                    reopened.close();
                }

                const fromAb = await Index.open(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
                try {
                    a.expect(fromAb.docCount).toBe(2);
                } finally {
                    fromAb.close();
                }

                const bad = bytes.slice();
                bad[0] ^= 0xff;
                await a.rejects(() => Index.open(bad), SyntaxError);
                await a.rejects(() => Index.open(new Uint8Array(2)), SyntaxError);
            } finally {
                idx.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close, dispose, Symbol.dispose, and throws TypeError after close", (a) => {
            const idx1 = new Index({ body: {} });
            a.expect(idx1.closed).toBe(false);
            idx1.close();
            a.expect(idx1.closed).toBe(true);
            idx1.close();
            a.throws(() => idx1.add({ id: "x", body: "y" }), TypeError);
            a.throws(() => idx1.remove("x"), TypeError);
            a.throws(() => idx1.search("y"), TypeError);
            a.throws(() => idx1.serialize(), TypeError);

            const idx2 = new Index({ body: {} });
            idx2.dispose();
            a.expect(idx2.closed).toBe(true);

            let ref;
            {
                using idx3 = new Index({ body: {} });
                ref = idx3;
                a.expect(idx3.closed).toBe(false);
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
        verify.hostileArgs(a, (arg) => {
            const idx = new Index(arg);
            idx.close();
        });
        verify.hostileArgs(a, (arg) => {
            const idx = new Index({ body: {} });
            try {
                idx.search(arg);
            } finally {
                idx.close();
            }
        });
    });

    t.it("preserves built-in prototypes across Index operations", async (a) => {
        const idx = new Index({ body: {} });
        try {
            idx.add({ id: "p1", body: "prototype check" });
            await idx.commit();
            verify.prototypeIntegrity(a, () => {
                idx.search("prototype");
                idx.serialize();
            });
        } finally {
            idx.close();
        }
    });
});

m.run();
