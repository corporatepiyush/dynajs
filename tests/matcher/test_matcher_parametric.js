// covers: contract dyna:matcher.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as M from "dyna:matcher";

const t = suite("matcher-parametric");
const tr = createTracker("matcher");

t.test("Matcher (kmp, bmh, boyer-moore) parity with JS String search", (a) => {
    const rng = makeRng(2401);
    const algos = ["kmp", "bmh", "boyer-moore"];
    const iters = sanScale(80, 30);

    for (let i = 0; i < iters; i++) {
        const alpha = rng.bool() ? ["a", "b", "c"] : ["a", "é", "中"];
        const mk = (len) => Array.from({ length: len }, () => rng.pick(alpha)).join("");
        const pat = mk(rng.range(1, 5));
        const txt = mk(rng.range(0, 40));

        const expectedAll = [];
        let pos = 0;
        while (pos <= txt.length - pat.length) {
            const idx = txt.indexOf(pat, pos);
            if (idx < 0) break;
            expectedAll.push(idx);
            pos = idx + 1;
        }
        const expectedRepl = txt.split(pat).join("X");

        for (const algo of algos) {
            const m = new M.Matcher(pat, { algo });
            a.eq(m.length, pat.length);
            a.eq(typeof m.algo, "string");
            a.eq(m.firstIn(txt), txt.indexOf(pat));
            a.eq(m.firstIn(txt, 3), txt.indexOf(pat, 3));
            a.eq(m.test(txt), expectedAll.length > 0);
            a.deep(m.allIn(txt), expectedAll);
            a.eq(m.countIn(txt), expectedAll.length);
            a.eq(m.replaceAllIn(txt, "X"), expectedRepl);
            tr.hit("random", `Matcher.${algo}`);
        }
    }
    const emptyM = new M.Matcher("");
    a.eq(emptyM.length, 0);
    a.eq(emptyM.firstIn("abc"), 0);
    a.throws(() => new M.Matcher("a", { algo: "bogus" }), Error);
    tr.hitN("error", 2, "Matcher.errors");
});

t.test("MultiMatcher (Aho-Corasick) and matchSpansInto", (a) => {
    const patterns = ["he", "she", "his", "hers", "he"];
    const mm = new M.MultiMatcher(patterns);
    a.eq(mm.size, patterns.length);
    a.ok(mm.states > 0);
    const text = "ushers and his he";
    a.eq(mm.test(text), true);
    a.eq(mm.test("zzzz"), false);
    const first = mm.firstIn(text);
    a.ok(first !== null && first.at === 1 && first.index === 1);
    const all = mm.allIn(text);
    a.eq(mm.countIn(text), all.length);
    a.ok(all.length >= 4);
    const rep1 = mm.replaceAllIn("she has hers", "X");
    a.ok(rep1.includes("X"));
    const rep2 = mm.replaceAllIn("she and his", (match, idx) => `[${idx}:${match}]`);
    a.ok(rep2.includes("[1:she]") && rep2.includes("[2:his]"));

    const buf = new TextEncoder().encode(text);
    const starts = new Int32Array(16), ends = new Int32Array(16), ids = new Int32Array(16);
    const total = mm.matchSpansInto(buf, starts, ends, ids);
    a.eq(total, all.length);
    for (let i = 0; i < total; i++) {
        a.ok(starts[i] >= 0 && starts[i] <= ends[i] && ends[i] <= buf.length);
        a.ok(ids[i] >= 0 && ids[i] < patterns.length);
    }

    const smallS = new Int32Array(2), smallE = new Int32Array(2), smallI = new Int32Array(2);
    a.eq(mm.matchSpansInto(buf, smallS, smallE, smallI), total, "returns total count even when capacity smaller");

    const lonS = new Int32Array(16), lonE = new Int32Array(16), lonI = new Int32Array(16);
    const lonN = mm.matchSpansInto(buf, lonS, lonE, lonI, { longestOnly: true });
    for (let i = 1; i < lonN; i++) a.ok(lonS[i] >= lonE[i - 1], "longestOnly non-overlapping");

    a.throws(() => mm.matchSpansInto(buf, starts, new Int32Array(8), ids), TypeError);
    a.throws(() => mm.matchSpansInto(buf, starts, starts, ids), TypeError);
    a.throws(() => mm.matchSpansInto(buf, starts, ends, ids, { bogus: 1 }), TypeError);
    tr.hitN("edge", 12, "MultiMatcher");

    const rng = makeRng(2402);
    for (let i = 0; i < sanScale(60, 20); i++) {
        const pats = ["ab", "bc", "abc", "cd"];
        const ac = new M.MultiMatcher(pats);
        const s = Array.from({ length: rng.range(1, 30) }, () => rng.pick(["a", "b", "c", "d"])).join("");
        const hits = ac.allIn(s);
        a.eq(ac.countIn(s), hits.length);
        a.eq(ac.test(s), hits.length > 0);
        const u8 = new TextEncoder().encode(s);
        const sA = new Int32Array(64), eA = new Int32Array(64), iA = new Int32Array(64);
        a.eq(ac.matchSpansInto(u8, sA, eA, iA), hits.length);
        tr.hit("random", "MultiMatcher");
    }
});

t.test("distances, smithWaterman, diffChars/Words/Lines, unifiedDiff/applyPatch, stem", (a) => {
    const rng = makeRng(2403);
    const iters = sanScale(80, 30);

    for (let i = 0; i < iters; i++) {
        const mk = () => Array.from({ length: rng.range(0, 14) }, () => rng.pick(["a", "b", "c", "d", "é"])).join("");
        const s1 = mk(), s2 = mk(), s3 = mk();
        const d12 = M.levenshtein(s1, s2);
        const d21 = M.levenshtein(s2, s1);
        const d23 = M.levenshtein(s2, s3);
        const d13 = M.levenshtein(s1, s3);
        a.eq(M.levenshtein(s1, s1), 0);
        a.eq(d12, d21, "levenshtein symmetry");
        a.ok(d13 <= d12 + d23, "levenshtein triangle inequality");
        a.ok(M.levenshtein(s1, s2, { max: 2 }) <= 3);

        const dl12 = M.damerauLevenshtein(s1, s2);
        a.eq(dl12, M.damerauLevenshtein(s2, s1));
        a.ok(dl12 <= d12, "damerau <= levenshtein");
        a.ok(M.damerauLevenshtein(s1, s2, { max: 2 }) <= 3);

        const dice = M.diceCoefficient(s1, s2);
        a.ok(dice >= 0 && dice <= 1);
        a.near(dice, M.diceCoefficient(s2, s1), 1e-12);

        const jw = M.jaroWinkler(s1, s2);
        a.ok(jw >= 0 && jw <= 1);
        a.eq(M.jaroWinkler(s1, s1), 1);

        const sw = M.smithWaterman(s1, s2, { match: 2, mismatch: -1, gap: -1, traceback: true });
        a.ok(sw.score >= 0 && sw.aStart <= sw.aEnd && sw.bStart <= sw.bEnd);
        a.eq(typeof sw.cigar, "string");

        const dc = M.diffChars(s1, s2);
        const recA = dc.filter((h) => h.op <= 0).map((h) => h.text).join("");
        const recB = dc.filter((h) => h.op >= 0).map((h) => h.text).join("");
        a.eq(recA, s1);
        a.eq(recB, s2);
        tr.hitN("random", 5, "distances/diffChars");
    }

    const swArr = M.smithWaterman(new Int32Array([1, 2, 3, 4]), new Int32Array([9, 2, 3, 8]), { band: 4, diagonal: 0, traceback: true });
    a.ok(swArr.score > 0 && swArr.matches >= 2);

    const wA = "the quick brown fox", wB = "the fast brown dog";
    const dw = M.diffWords(wA, wB);
    a.eq(dw.filter((h) => h.op <= 0).map((h) => h.text).join(""), wA);
    a.eq(dw.filter((h) => h.op >= 0).map((h) => h.text).join(""), wB);

    for (let i = 0; i < sanScale(60, 20); i++) {
        const mkLines = () => Array.from({ length: rng.range(0, 12) }, () => "line-" + rng.int(6)).join("\n") + (rng.bool() ? "\n" : "");
        const aTxt = mkLines();
        const bTxt = mkLines();
        const dl = M.diffLines(aTxt, bTxt);
        a.eq(dl.filter((h) => h.op <= 0).map((h) => h.text).join(""), aTxt);
        a.eq(dl.filter((h) => h.op >= 0).map((h) => h.text).join(""), bTxt);

        const patch = M.unifiedDiff(aTxt, bTxt, { context: rng.range(0, 3), aName: "old.txt", bName: "new.txt" });
        if (aTxt === bTxt) a.eq(patch, "");
        a.eq(M.applyPatch(aTxt, patch), bTxt, "applyPatch(a, unifiedDiff(a, b)) === b");
        tr.hitN("roundtrip", 2, "unifiedDiff/applyPatch");
    }

    const stems = [
        ["running", "run"], ["cats", "cat"], ["generously", "generous"],
        ["consolidation", "consolid"], ["evening", "evening"], ["add", "add"],
    ];
    for (const [w, want] of stems) {
        a.eq(M.stem(w), want);
        tr.hit("edge", "stem");
    }
    a.throws(() => M.stem(123), TypeError);
    a.throws(() => M.unifiedDiff("a\n", "b\n", { bogus: 1 }), TypeError);
    tr.hitN("error", 2, "matcher.miscErrors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
