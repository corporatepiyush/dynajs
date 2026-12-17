// covers: contract dyna:matcher.* -- function-level spec for Matcher, MultiMatcher, edit distances, diffs, and stem
import { describeModule, gen, verify } from "dyna:test";
import {
    Matcher,
    MultiMatcher,
    Levenshtein,
    DiceCoefficient,
    JaroWinkler,
    DamerauLevenshtein,
    SmithWaterman,
    DiffChars,
    DiffWords,
    DiffLines,
    UnifiedDiff,
    ApplyPatch,
    stem,
} from "dyna:matcher";

const m = describeModule("dyna:matcher");

function naiveAllIn(text, pat) {
    if (pat.length === 0) {
        const out = [];
        for (let i = 0; i <= text.length; i++) out.push(i);
        return out;
    }
    const out = [];
    let pos = 0;
    while (pos <= text.length) {
        const idx = text.indexOf(pat, pos);
        if (idx < 0) break;
        out.push(idx);
        pos = idx + 1;
    }
    return out;
}

function naiveMultiAllIn(text, patterns) {
    const dedup = [];
    const seen = new Set();
    for (let i = 0; i < patterns.length; i++) {
        if (!seen.has(patterns[i])) {
            seen.add(patterns[i]);
            dedup.push({ pat: patterns[i], idx: i });
        }
    }
    const hits = [];
    for (const item of dedup) {
        let pos = 0;
        while (pos <= text.length) {
            const at = text.indexOf(item.pat, pos);
            if (at < 0) break;
            hits.push({ index: item.idx, at, end: at + item.pat.length, len: item.pat.length });
            pos = at + 1;
        }
    }
    hits.sort((a, b) => (a.end - b.end) || (b.len - a.len) || (a.index - b.index));
    return hits.map((h) => ({ index: h.index, at: h.at }));
}

function naiveLevenshtein(a, b) {
    const ca = Array.from(a);
    const cb = Array.from(b);
    const n = ca.length;
    const k = cb.length;
    const dp = new Int32Array(k + 1);
    for (let j = 0; j <= k; j++) dp[j] = j;
    for (let i = 1; i <= n; i++) {
        let prev = dp[0];
        dp[0] = i;
        for (let j = 1; j <= k; j++) {
            const tmp = dp[j];
            const cost = ca[i - 1] === cb[j - 1] ? 0 : 1;
            let best = dp[j] + 1;
            if (dp[j - 1] + 1 < best) best = dp[j - 1] + 1;
            if (prev + cost < best) best = prev + cost;
            dp[j] = best;
            prev = tmp;
        }
    }
    return dp[k];
}

function naiveOSA(a, b) {
    const ca = Array.from(a);
    const cb = Array.from(b);
    const n = ca.length;
    const k = cb.length;
    const dp = Array.from({ length: n + 1 }, () => new Int32Array(k + 1));
    for (let i = 0; i <= n; i++) dp[i][0] = i;
    for (let j = 0; j <= k; j++) dp[0][j] = j;
    for (let i = 1; i <= n; i++) {
        for (let j = 1; j <= k; j++) {
            const cost = ca[i - 1] === cb[j - 1] ? 0 : 1;
            let best = Math.min(dp[i - 1][j] + 1, dp[i][j - 1] + 1, dp[i - 1][j - 1] + cost);
            if (i > 1 && j > 1 && ca[i - 1] === cb[j - 2] && ca[i - 2] === cb[j - 1]) {
                best = Math.min(best, dp[i - 2][j - 2] + 1);
            }
            dp[i][j] = best;
        }
    }
    return dp[n][k];
}

function naiveDice(a, b) {
    const ca = Array.from(a);
    const cb = Array.from(b);
    if (ca.length < 2 && cb.length < 2) {
        return a === b ? 1 : 0;
    }
    if (ca.length < 2 || cb.length < 2) return 0;
    const map = new Map();
    for (let i = 0; i < ca.length - 1; i++) {
        const bg = ca[i] + "\0" + ca[i + 1];
        map.set(bg, (map.get(bg) || 0) + 1);
    }
    let inter = 0;
    for (let i = 0; i < cb.length - 1; i++) {
        const bg = cb[i] + "\0" + cb[i + 1];
        const c = map.get(bg) || 0;
        if (c > 0) {
            inter++;
            map.set(bg, c - 1);
        }
    }
    return (2 * inter) / ((ca.length - 1) + (cb.length - 1));
}

function reconstructDiff(hunks) {
    let a = "";
    let b = "";
    for (const h of hunks) {
        if (h.op <= 0) a += h.text;
        if (h.op >= 0) b += h.text;
    }
    return { a, b };
}

const smallAlphaGen = gen.map(
    gen.array(gen.oneOf(["a", "b", "c", "d", "é", "🚀"]), { min: 0, max: 14 }),
    (xs) => xs.join("")
);

const smallAsciiGen = gen.map(
    gen.array(gen.oneOf(["a", "b", "c"]), { min: 0, max: 18 }),
    (xs) => xs.join("")
);

m.cls("Matcher", (c) => {
    c.fn("constructor", (t) => {
        t.it("supports kmp, bmh, boyer-moore algorithms and rejects bad options", (a) => {
            const mDef = new Matcher("abc");
            const mKmp = new Matcher("abc", { algo: "kmp" });
            const mBmh = new Matcher("abc", { algo: "bmh" });
            const mBm = new Matcher("abc", { algo: "boyer-moore" });
            a.expect(mDef.algo).toBe("kmp");
            a.expect(mKmp.algo).toBe("kmp");
            a.expect(mBmh.algo).toBe("bmh");
            a.expect(mBm.algo).toBe("boyer-moore");
            a.expect(mDef.length).toBe(3);

            a.expect(() => new Matcher("abc", { algo: "invalid" })).toThrow(RangeError);
            verify.rejectsAll(a, (opts) => new Matcher("abc", opts), [
                { algo: "kmp\0" },
                { algo: 123 },
            ], TypeError);
            verify.hostileArgs(a, (x) => new Matcher(x));
        });
    });

    c.fn("firstIn", (t) => {
        t.it("matches String.prototype.indexOf differentially across kmp and bmh", (a) => {
            const pairGen = gen.record({
                text: smallAlphaGen,
                pat: gen.map(gen.array(gen.oneOf(["a", "b", "c", "é", "🚀"]), { min: 1, max: 5 }), (xs) => xs.join("")),
                from: gen.int(-3, 16),
            });
            for (const algo of ["kmp", "bmh"]) {
                verify.differential(a, {
                    impl: ({ text, pat, from }) => new Matcher(pat, { algo }).firstIn(text, from),
                    oracle: ({ text, pat, from }) => text.indexOf(pat, from),
                    gen: pairGen,
                    trials: 60,
                    seed: algo === "kmp" ? 1001 : 1002,
                });
            }
            verify.hostileArgs(a, (x) => new Matcher("ab").firstIn(x));
        });
    });

    c.fn("test", (t) => {
        t.it("matches String.prototype.includes differentially", (a) => {
            const pairGen = gen.record({
                text: smallAlphaGen,
                pat: gen.map(gen.array(gen.oneOf(["a", "b", "é"]), { min: 0, max: 4 }), (xs) => xs.join("")),
            });
            verify.differential(a, {
                impl: ({ text, pat }) => new Matcher(pat).test(text),
                oracle: ({ text, pat }) => text.includes(pat),
                gen: pairGen,
                trials: 50,
                seed: 1003,
            });
            verify.hostileArgs(a, (x) => new Matcher("ab").test(x));
        });
    });

    c.fn("countIn", (t) => {
        t.it("counts overlapping occurrences accurately", (a) => {
            a.expect(new Matcher("aa").countIn("aaaa")).toBe(3);
            a.expect(new Matcher("aa", { algo: "bmh" }).countIn("aaaa")).toBe(3);
            a.expect(new Matcher("aba").countIn("ababa")).toBe(2);
            a.expect(new Matcher("xyz").countIn("abc")).toBe(0);
            verify.hostileArgs(a, (x) => new Matcher("aa").countIn(x));
        });
    });

    c.fn("allIn", (t) => {
        t.it("returns every match offset differentially against naive reference", (a) => {
            const pairGen = gen.record({
                text: smallAsciiGen,
                pat: gen.map(gen.array(gen.oneOf(["a", "b"]), { min: 1, max: 4 }), (xs) => xs.join("")),
            });
            for (const algo of ["kmp", "bmh"]) {
                verify.differential(a, {
                    impl: ({ text, pat }) => new Matcher(pat, { algo }).allIn(text),
                    oracle: ({ text, pat }) => naiveAllIn(text, pat),
                    gen: pairGen,
                    trials: 60,
                    seed: algo === "kmp" ? 1004 : 1005,
                });
            }
            verify.hostileArgs(a, (x) => new Matcher("ab").allIn(x));
        });
    });

    c.fn("replaceAllIn", (t) => {
        t.it("performs non-overlapping left-to-right replacement differentially", (a) => {
            const pairGen = gen.record({
                text: smallAsciiGen,
                pat: gen.map(gen.array(gen.oneOf(["a", "b"]), { min: 1, max: 3 }), (xs) => xs.join("")),
                repl: gen.oneOf(["", "X", "ab", "🚀"]),
            });
            verify.differential(a, {
                impl: ({ text, pat, repl }) => new Matcher(pat).replaceAllIn(text, repl),
                oracle: ({ text, pat, repl }) => text.split(pat).join(repl),
                gen: pairGen,
                trials: 60,
                seed: 1006,
            });
            verify.hostileArgs(a, (x) => new Matcher("a").replaceAllIn(x, "b"));
            verify.hostileArgs(a, (x) => new Matcher("a").replaceAllIn("aaa", x));
        });
    });

    c.fn("length", (t) => {
        t.it("exposes pattern code-unit length and preserves prototype integrity", (a) => {
            a.expect(new Matcher("").length).toBe(0);
            a.expect(new Matcher("hello").length).toBe(5);
            a.expect(new Matcher("🚀").length).toBe(2);
            verify.prototypeIntegrity(a, () => {
                const m1 = new Matcher("aba");
                m1.allIn("ababa");
                m1.replaceAllIn("ababa", "z");
            });
        });
    });

    c.fn("algo", (t) => {
        t.it("exposes algorithm name", (a) => {
            a.expect(new Matcher("x").algo).toBe("kmp");
            a.expect(new Matcher("x", { algo: "bmh" }).algo).toBe("bmh");
            a.expect(new Matcher("x", { algo: "boyer-moore" }).algo).toBe("boyer-moore");
        });
    });
});

m.cls("MultiMatcher", (c) => {
    c.fn("constructor", (t) => {
        t.it("builds Aho-Corasick automaton, deduplicates identical patterns, and rejects invalid inputs", (a) => {
            const mm = new MultiMatcher(["he", "she", "his", "hers", "he"]);
            a.expect(mm).toBeInstanceOf(MultiMatcher);
            a.expect(mm.size).toBe(5);
            a.expect(mm.states).toBeGreaterThan(1);

            verify.rejectsAll(a, (p) => new MultiMatcher(p), [
                [],
                [""],
                ["ok", ""],
                "not-an-array",
                null,
                123,
            ]);
            verify.hostileArgs(a, (x) => new MultiMatcher(x));
        });
    });

    c.fn("firstIn", (t) => {
        t.it("returns earliest hit or null and handles Unicode", (a) => {
            const mm = new MultiMatcher(["world", "hello", "🚀"]);
            a.expect(mm.firstIn("say hello world")).toEqual({ index: 1, at: 4 });
            a.expect(mm.firstIn("go 🚀 now")).toEqual({ index: 2, at: 3 });
            a.expect(mm.firstIn("nothing here")).toBeNull();
            verify.hostileArgs(a, (x) => mm.firstIn(x));
        });
    });

    c.fn("test", (t) => {
        t.it("returns boolean match presence", (a) => {
            const mm = new MultiMatcher(["cat", "dog"]);
            a.expect(mm.test("my dog")).toBe(true);
            a.expect(mm.test("my bird")).toBe(false);
            verify.hostileArgs(a, (x) => mm.test(x));
        });
    });

    c.fn("countIn", (t) => {
        t.it("counts all overlapping emitted hits and deduplicates identical patterns", (a) => {
            const mm = new MultiMatcher(["a", "ab", "b", "a"]);
            a.expect(mm.countIn("ab")).toBe(3);
            a.expect(mm.countIn("xyz")).toBe(0);
            verify.hostileArgs(a, (x) => mm.countIn(x));
        });
    });

    c.fn("allIn", (t) => {
        t.it("matches naive Aho-Corasick reference differentially in end-then-longest order", (a) => {
            const caseGen = gen.record({
                text: smallAsciiGen,
                patterns: gen.array(
                    gen.map(gen.array(gen.oneOf(["a", "b", "c"]), { min: 1, max: 4 }), (xs) => xs.join("")),
                    { min: 1, max: 5 }
                ),
            });
            verify.differential(a, {
                impl: ({ text, patterns }) => new MultiMatcher(patterns).allIn(text),
                oracle: ({ text, patterns }) => naiveMultiAllIn(text, patterns),
                gen: caseGen,
                trials: 60,
                seed: 2001,
            });
            verify.hostileArgs(a, (x) => new MultiMatcher(["a", "ab"]).allIn(x));
        });
    });

    c.fn("replaceAllIn", (t) => {
        t.it("replaces with static string or callback and propagates callback errors", (a) => {
            const mm = new MultiMatcher(["foo", "bar"]);
            a.expect(mm.replaceAllIn("foo and bar and foo", "X")).toBe("X and X and X");
            a.expect(mm.replaceAllIn("foo+bar", (match, idx) => `${idx}:${match.toUpperCase()}`)).toBe("0:FOO+1:BAR");
            a.expect(() => mm.replaceAllIn("foo", () => {
                throw new RangeError("stop");
            })).toThrow(RangeError);
            verify.hostileArgs(a, (x) => mm.replaceAllIn(x, "Y"));
        });
    });

    c.fn("matchSpansInto", (t) => {
        t.it("writes overlapping and longestOnly byte spans into Int32Arrays and reports overflow total", (a) => {
            const mm = new MultiMatcher(["he", "she", "hers", "his"]);
            const buf = new TextEncoder().encode("ushers");
            const starts = new Int32Array(8);
            const ends = new Int32Array(8);
            const ids = new Int32Array(8);

            const n = mm.matchSpansInto(buf, starts, ends, ids);
            a.expect(n).toBe(3);
            a.expect(Array.from(starts.subarray(0, n))).toEqual([1, 2, 2]);
            a.expect(Array.from(ends.subarray(0, n))).toEqual([4, 4, 6]);
            a.expect(Array.from(ids.subarray(0, n))).toEqual([1, 0, 2]);

            const s2 = new Int32Array(8);
            const e2 = new Int32Array(8);
            const i2 = new Int32Array(8);
            const n2 = mm.matchSpansInto(buf, s2, e2, i2, { longestOnly: true });
            a.expect(n2).toBe(1);
            a.expect(s2[0]).toBe(1);
            a.expect(e2[0]).toBe(4);
            a.expect(i2[0]).toBe(1);

            const smallS = new Int32Array([99]);
            const smallE = new Int32Array([99]);
            const smallI = new Int32Array([99]);
            const total = mm.matchSpansInto(buf, smallS, smallE, smallI);
            a.expect(total).toBe(3);
            a.expect(smallS[0]).toBe(1);
            a.expect(smallE[0]).toBe(4);
            a.expect(smallI[0]).toBe(1);
        });

        t.it("rejects mismatched lengths, aliased buffers, wrong types, and unknown options", (a) => {
            const mm = new MultiMatcher(["ab"]);
            const buf = new Uint8Array([97, 98]);
            const s = new Int32Array(4);
            const e = new Int32Array(4);
            const id = new Int32Array(4);
            const shortArr = new Int32Array(2);
            const shared = new ArrayBuffer(32);
            const v1 = new Int32Array(shared, 0, 4);
            const v2 = new Int32Array(shared, 0, 4);

            a.expect(() => mm.matchSpansInto("ab", s, e, id)).toThrow(TypeError);
            a.expect(() => mm.matchSpansInto(buf, new Uint32Array(4), e, id)).toThrow(TypeError);
            a.expect(() => mm.matchSpansInto(buf, s, shortArr, id)).toThrow(TypeError);
            a.expect(() => mm.matchSpansInto(buf, v1, v2, id)).toThrow(TypeError);
            a.expect(() => mm.matchSpansInto(buf, s, e, id, { unknown: true })).toThrow(TypeError);
            a.expect(() => mm.matchSpansInto(buf, s, e, id, { longestOnly: 1 })).toThrow(TypeError);
        });
    });

    c.fn("size", (t) => {
        t.it("exposes input pattern count", (a) => {
            a.expect(new MultiMatcher(["a", "b", "a"]).size).toBe(3);
        });
    });

    c.fn("states", (t) => {
        t.it("exposes positive automaton state count and preserves prototype integrity", (a) => {
            const mm = new MultiMatcher(["alpha", "beta"]);
            a.expect(mm.states).toBeGreaterThan(5);
            verify.prototypeIntegrity(a, () => {
                mm.allIn("alpha beta");
            });
        });
    });
});

m.fn("Levenshtein", (t) => {
    t.it("matches naive DP differentially across short, Unicode, and >=64-char inputs", (a) => {
        const pairGen = gen.record({ a: smallAlphaGen, b: smallAlphaGen });
        verify.differential(a, {
            impl: ({ a: x, b: y }) => Levenshtein(x, y),
            oracle: ({ a: x, b: y }) => naiveLevenshtein(x, y),
            gen: pairGen,
            trials: 80,
            seed: 3001,
        });

        const longA = "a".repeat(70) + "xyz" + "b".repeat(10);
        const longB = "a".repeat(70) + "wxy" + "b".repeat(10);
        a.expect(Levenshtein(longA, longB)).toBe(naiveLevenshtein(longA, longB));
        a.expect(Levenshtein("kitten", "sitting")).toBe(3);
        a.expect(Levenshtein("kitten", "sitting", { max: 2 })).toBe(3);
        a.expect(Levenshtein("kitten", "sitting", { max: 3 })).toBe(3);
        a.expect(Levenshtein("🚀🔥", "🚀💧")).toBe(1);
    });

    t.it("rejects bad options and hostile arguments", (a) => {
        verify.rejectsAll(a, (opts) => Levenshtein("a", "b", opts), [
            { unknown: 1 },
            { extra: true },
        ], TypeError);
        verify.hostileArgs(a, (x) => Levenshtein(x, "abc"));
        verify.hostileArgs(a, (x) => Levenshtein("abc", x));
        verify.prototypeIntegrity(a, () => {
            Levenshtein("abc", "axc");
        });
    });
});

m.fn("DiceCoefficient", (t) => {
    t.it("matches naive bigram multiset reference differentially", (a) => {
        const pairGen = gen.record({ a: smallAlphaGen, b: smallAlphaGen });
        verify.differential(a, {
            impl: ({ a: x, b: y }) => DiceCoefficient(x, y),
            oracle: ({ a: x, b: y }) => naiveDice(x, y),
            gen: pairGen,
            trials: 80,
            seed: 3002,
            compare: (got, want) => Math.abs(got - want) < 1e-12,
        });
        a.expect(DiceCoefficient("", "")).toBe(1);
        a.expect(DiceCoefficient("a", "a")).toBe(1);
        a.expect(DiceCoefficient("a", "b")).toBe(0);
        a.expect(DiceCoefficient("night", "nacht")).toBeCloseTo(0.25, 1e-12);
        verify.hostileArgs(a, (x) => DiceCoefficient(x, "ab"));
        verify.hostileArgs(a, (x) => DiceCoefficient("ab", x));
        verify.prototypeIntegrity(a, () => {
            DiceCoefficient("hello", "hallo");
        });
    });
});

m.fn("JaroWinkler", (t) => {
    t.it("computes standard Jaro-Winkler similarity vectors, symmetry, and bounds", (a) => {
        a.expect(JaroWinkler("", "")).toBe(1);
        a.expect(JaroWinkler("abc", "abc")).toBe(1);
        a.expect(JaroWinkler("abc", "xyz")).toBe(0);
        a.expect(JaroWinkler("MARTHA", "MARHTA")).toBeCloseTo(0.9611111111, 1e-6);
        a.expect(JaroWinkler("DIXON", "DICKSONX")).toBeCloseTo(0.8133333333, 1e-6);
        a.expect(JaroWinkler("JELLYFISH", "SMELLYFISH")).toBeCloseTo(0.8962962963, 1e-6);
        a.expect(JaroWinkler("MARTHA", "MARHTA")).toBeCloseTo(JaroWinkler("MARHTA", "MARTHA"), 1e-12);
        a.expect(JaroWinkler("🚀abc", "🚀abd")).toBeGreaterThan(0.8);
        verify.hostileArgs(a, (x) => JaroWinkler(x, "abc"));
        verify.hostileArgs(a, (x) => JaroWinkler("abc", x));
        verify.prototypeIntegrity(a, () => {
            JaroWinkler("martha", "marhta");
        });
    });
});

m.fn("DamerauLevenshtein", (t) => {
    t.it("matches naive OSA reference differentially and respects max cap", (a) => {
        const pairGen = gen.record({ a: smallAlphaGen, b: smallAlphaGen });
        verify.differential(a, {
            impl: ({ a: x, b: y }) => DamerauLevenshtein(x, y),
            oracle: ({ a: x, b: y }) => naiveOSA(x, y),
            gen: pairGen,
            trials: 80,
            seed: 3003,
        });
        a.expect(DamerauLevenshtein("ab", "ba")).toBe(1);
        a.expect(DamerauLevenshtein("ca", "abc")).toBe(3);
        a.expect(DamerauLevenshtein("abcdef", "uvwxyz", { max: 2 })).toBe(3);
        verify.rejectsAll(a, (opts) => DamerauLevenshtein("a", "b", opts), [
            { extra: 1 },
            { unknown: true },
        ], TypeError);
        verify.hostileArgs(a, (x) => DamerauLevenshtein(x, "ab"));
        verify.hostileArgs(a, (x) => DamerauLevenshtein("ab", x));
        verify.prototypeIntegrity(a, () => {
            DamerauLevenshtein("ab", "ba");
        });
    });
});

m.fn("SmithWaterman", (t) => {
    t.it("aligns strings and Int32Array/Uint32Array tokens with scoring, band, diagonal, and traceback", (a) => {
        const r1 = SmithWaterman("ACGTACGT", "TGACGTAC", { traceback: true });
        a.expect(r1.score).toBe(12);
        a.expect(r1.aStart).toBe(0);
        a.expect(r1.aEnd).toBe(6);
        a.expect(r1.bStart).toBe(2);
        a.expect(r1.bEnd).toBe(8);
        a.expect(r1.matches).toBe(6);
        a.expect(r1.cigar).toBe("6M");

        const rNoTb = SmithWaterman("ACGT", "ACGT", { match: 3, mismatch: -2, gap: -1, traceback: false });
        a.expect(rNoTb.score).toBe(12);
        a.expect(rNoTb.cigar).toBeUndefined();

        const rBand = SmithWaterman("AAACGT", "CCACGT", { band: 2, diagonal: 0, traceback: true });
        a.expect(rBand.score).toBeGreaterThan(0);

        const rEmpty = SmithWaterman("", "ACGT");
        a.expect(rEmpty.score).toBe(0);

        const tA = new Int32Array([10, 20, 30, 40]);
        const tB = new Int32Array([99, 20, 30, 88]);
        const rInt = SmithWaterman(tA, tB, { traceback: true });
        a.expect(rInt.aStart).toBe(1);
        a.expect(rInt.aEnd).toBe(3);
        a.expect(rInt.bStart).toBe(1);
        a.expect(rInt.bEnd).toBe(3);
        a.expect(rInt.cigar).toBe("2M");

        const uA = new Uint32Array([1, 2, 3]);
        const uB = new Uint32Array([1, 2, 3]);
        a.expect(SmithWaterman(uA, uB).score).toBe(6);
    });

    t.it("rejects mixed input types, bad options, and hostile arguments", (a) => {
        a.expect(() => SmithWaterman("abc", new Int32Array([1, 2, 3]))).toThrow(TypeError);
        verify.rejectsAll(a, (opts) => SmithWaterman("ac", "ac", opts), [
            { unknown: 1 },
            "bad",
        ], TypeError);
        verify.hostileArgs(a, (x) => SmithWaterman(x, "ac"));
        verify.hostileArgs(a, (x) => SmithWaterman("ac", x));
        verify.prototypeIntegrity(a, () => {
            SmithWaterman("ACGT", "ACGT", { traceback: true });
        });
    });
});

m.fn("DiffChars", (t) => {
    t.property("hunks reconstruct both inputs exactly",
        { seed: 4001, trials: 60 },
        [smallAlphaGen, smallAlphaGen],
        (a, x, y) => {
            const hunks = DiffChars(x, y);
            const rec = reconstructDiff(hunks);
            a.eq(rec.a, x);
            a.eq(rec.b, y);
        }
    );

    t.it("validates dyna.maxSteps options and rejects hostile arguments", (a) => {
        a.expect(DiffChars("abc", "adc", { dyna: { maxSteps: Infinity } }).length).toBeGreaterThan(0);
        a.expect(DiffChars("abc", "adc", { dyna: { maxSteps: 2147483648 } }).length).toBeGreaterThan(0);
        a.expect(() => DiffChars("a", "b", { dyna: { maxSteps: 100 } })).toThrow(RangeError);
        a.expect(() => DiffChars("a", "b", { unknown: true })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => DiffChars(x, "a"));
        verify.hostileArgs(a, (x) => DiffChars("a", x));
        verify.prototypeIntegrity(a, () => {
            DiffChars("hello", "hallo");
        });
    });
});

m.fn("DiffWords", (t) => {
    t.it("diffs by words, reconstructs both sides, and enforces strict options", (a) => {
        const s1 = "the quick brown fox";
        const s2 = "the fast brown dog";
        const hunks = DiffWords(s1, s2);
        const rec = reconstructDiff(hunks);
        a.expect(rec.a).toBe(s1);
        a.expect(rec.b).toBe(s2);
        a.expect(DiffWords("", "")).toEqual([]);
        a.expect(() => DiffWords("a", "b", { dyna: { maxSteps: 10 } })).toThrow(RangeError);
        a.expect(() => DiffWords("a", "b", { badOpt: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => DiffWords(x, "a"));
        verify.hostileArgs(a, (x) => DiffWords("a", x));
        verify.prototypeIntegrity(a, () => {
            DiffWords("one two", "one three");
        });
    });
});

m.fn("DiffLines", (t) => {
    t.it("diffs by lines, preserves trailing newlines, and enforces strict options", (a) => {
        const s1 = "line1\nline2\nline3\n";
        const s2 = "line1\nLINE2\nline3\nline4";
        const hunks = DiffLines(s1, s2);
        const rec = reconstructDiff(hunks);
        a.expect(rec.a).toBe(s1);
        a.expect(rec.b).toBe(s2);
        a.expect(() => DiffLines("a\n", "b\n", { dyna: { maxSteps: 5 } })).toThrow(RangeError);
        a.expect(() => DiffLines("a\n", "b\n", { bad: true })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => DiffLines(x, "a\n"));
        verify.hostileArgs(a, (x) => DiffLines("a\n", x));
        verify.prototypeIntegrity(a, () => {
            DiffLines("a\nb\n", "a\nc\n");
        });
    });
});

m.fn("UnifiedDiff", (t) => {
    t.it("produces standard diff -u output with custom names, context, and no-newline marker", (a) => {
        a.expect(UnifiedDiff("same\n", "same\n")).toBe("");
        const patch = UnifiedDiff("a\nb\nc", "a\nB\nc", {
            aName: "old.txt",
            bName: "new.txt",
            context: 1,
            dyna: { maxSteps: Infinity },
        });
        a.expect(patch).toStartWith("--- old.txt\n+++ new.txt\n");
        a.expect(patch).toContain("-b\n+B\n");
        a.expect(patch).toContain("\\ No newline at end of file");
    });

    t.it("rejects invalid header names, bad context, unknown options, and hostile args", (a) => {
        verify.rejectsAll(a, (opts) => UnifiedDiff("a\n", "b\n", opts), [
            { aName: "bad\nname" },
            { bName: "bad\0name" },
            { context: -1 },
            { unknown: 1 },
            { dyna: { maxSteps: 1 } },
        ]);
        verify.hostileArgs(a, (x) => UnifiedDiff(x, "a\n"));
        verify.hostileArgs(a, (x) => UnifiedDiff("a\n", x));
        verify.prototypeIntegrity(a, () => {
            UnifiedDiff("a\n", "b\n");
        });
    });
});

m.fn("ApplyPatch", (t) => {
    const docGen = gen.map(
        gen.record({
            lines: gen.array(gen.oneOf(["alpha", "beta", "gamma", "delta", "", "日本語"]), { min: 0, max: 12 }),
            trailingNl: gen.bool(0.7),
        }),
        ({ lines, trailingNl }) => {
            if (lines.length === 0) return "";
            return lines.join("\n") + (trailingNl ? "\n" : "");
        }
    );

    t.property("roundtrips ApplyPatch(a, UnifiedDiff(a, b)) === b",
        { seed: 5001, trials: 80 },
        [docGen, docGen],
        (a, src, dst) => {
            const patch = UnifiedDiff(src, dst, { context: 2 });
            a.eq(ApplyPatch(src, patch), dst);
        }
    );

    t.it("skips preamble headers, handles empty patch, and rejects corrupted or mismatched patches", (a) => {
        a.expect(ApplyPatch("hello\n", "")).toBe("hello\n");
        const gitPatch = "diff --git a/f b/f\nindex 111..222 100644\n--- a/f\n+++ b/f\n@@ -1 +1 @@\n-old\n+new\n";
        a.expect(ApplyPatch("old\n", gitPatch)).toBe("new\n");

        verify.rejectsAll(a, (p) => ApplyPatch("a\nb\n", p), [
            "@@ bad header @@\n-a\n+x\n",
            "@@ -1,2 +1,2 @@\n-a\n",
            "@@ -1,1 +1,1 @@\n?invalid\n",
        ], SyntaxError);

        a.expect(() => ApplyPatch("wrong\n", "@@ -1 +1 @@\n-expected\n+new\n")).toThrow(Error);
        verify.hostileArgs(a, (x) => ApplyPatch(x, ""));
        verify.hostileArgs(a, (x) => ApplyPatch("a\n", x));
        verify.prototypeIntegrity(a, () => {
            ApplyPatch("a\n", UnifiedDiff("a\n", "b\n"));
        });
    });
});

m.fn("stem", (t) => {
    t.param("Snowball English (Porter2) vectors and 3.x rules", [
        { word: "", want: "" },
        { word: "running", want: "run" },
        { word: "generously", want: "generous" },
        { word: "communal", want: "communal" },
        { word: "communication", want: "communic" },
        { word: "arsenal", want: "arsenal" },
        { word: "pastoral", want: "pastor" },
        { word: "universal", want: "universal" },
        { word: "university", want: "universiti" },
        { word: "archaeologist", want: "archaeolog" },
        { word: "tying", want: "tie" },
        { word: "éying", want: "éie" },
        { word: "add", want: "add" },
        { word: "ebb", want: "ebb" },
        { word: "err", want: "err" },
        { word: "off", want: "off" },
        { word: "evening", want: "evening" },
        { word: "skis", want: "ski" },
        { word: "skies", want: "sky" },
    ], (a, row) => {
        a.expect(stem(row.word)).toBe(row.want);
    });

    t.it("rejects non-strings and preserves prototype integrity", (a) => {
        verify.rejectsAll(a, (x) => stem(x), [null, undefined, 42, {}, []], TypeError);
        verify.hostileArgs(a, (x) => stem(x));
        verify.prototypeIntegrity(a, () => {
            stem("running");
        });
    });
});

m.run();
