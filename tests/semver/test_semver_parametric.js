// covers: contract dyna:semver.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as SV from "dyna:semver";

const t = suite("semver-parametric");
const tr = createTracker("semver");

t.test("parse, isValid, clean, coerce, major/minor/patch/prerelease", (a) => {
    const p = SV.parse("1.2.3-alpha.1+build.42");
    a.eq(p.major, 1);
    a.eq(p.minor, 2);
    a.eq(p.patch, 3);
    a.deep(p.prerelease, ["alpha", 1]);
    a.deep(p.build, ["build", "42"]);
    a.eq(p.version, "1.2.3-alpha.1");

    a.eq(SV.major("1.2.3"), 1);
    a.eq(SV.minor("1.2.3"), 2);
    a.eq(SV.patch("1.2.3"), 3);
    a.eq(SV.prerelease("1.2.3"), null);
    a.deep(SV.prerelease("1.2.3-rc.2"), ["rc", 2]);

    a.eq(SV.isValid("1.2.3"), true);
    a.eq(SV.isValid("01.2.3"), false);
    a.eq(SV.isValid("not-a-ver"), false);
    a.eq(SV.clean("  =v1.2.3  "), "1.2.3");
    a.eq(SV.clean("invalid"), null);
    a.eq(SV.coerce("v2.3"), "2.3.0");
    a.eq(SV.coerce("foo 42 bar"), "42.0.0");
    a.eq(SV.coerce("none"), null);

    a.throws(() => SV.parse("9007199254740992.0.0"), Error);
    a.throws(() => SV.parse("1.2"), Error);
    tr.hitN("edge", 14, "semver.parse");
});

t.test("total order laws: compare, compareBuild, eq/neq/gt/gte/lt/lte, sort, diff", (a) => {
    const rng = makeRng(1501);
    const canonical = [
        "0.0.0", "0.0.1-alpha", "0.0.1-alpha.1", "0.0.1-alpha.beta",
        "0.0.1-beta", "0.0.1-beta.2", "0.0.1-beta.11", "0.0.1-rc.1",
        "0.0.1", "0.1.0", "1.0.0-0", "1.0.0-alpha", "1.0.0", "1.0.1", "2.0.0",
    ];
    for (let i = 0; i < canonical.length; i++) {
        for (let j = 0; j < canonical.length; j++) {
            const c = SV.compare(canonical[i], canonical[j]);
            const want = i < j ? -1 : i > j ? 1 : 0;
            a.eq(c, want);
            a.eq(SV.eq(canonical[i], canonical[j]), want === 0);
            a.eq(SV.neq(canonical[i], canonical[j]), want !== 0);
            a.eq(SV.lt(canonical[i], canonical[j]), want < 0);
            a.eq(SV.lte(canonical[i], canonical[j]), want <= 0);
            a.eq(SV.gt(canonical[i], canonical[j]), want > 0);
            a.eq(SV.gte(canonical[i], canonical[j]), want >= 0);
            tr.hit("invariant", "semver.compare");
        }
    }

    a.eq(SV.compare("1.0.0+a", "1.0.0+b"), 0);
    a.eq(SV.compareBuild("1.0.0", "1.0.0+a"), -1);
    a.eq(SV.compareBuild("1.0.0+a", "1.0.0+b"), -1);
    a.eq(SV.compareBuild("1.0.0+b", "1.0.0+a"), 1);
    a.eq(SV.diff("1.0.0", "2.0.0"), "major");
    a.eq(SV.diff("1.0.0", "1.2.0"), "minor");
    a.eq(SV.diff("1.0.0", "1.0.1"), "patch");
    a.eq(SV.diff("1.0.0-a", "1.0.0-b"), "prerelease");
    a.eq(SV.diff("1.0.0+a", "1.0.0+b"), "build");
    a.eq(SV.diff("1.0.0", "1.0.0"), null);
    tr.hitN("edge", 10, "semver.compareBuild/diff");

    for (let i = 0; i < sanScale(40, 15); i++) {
        const list = Array.from({ length: 12 }, () => {
            const ma = rng.int(4), mi = rng.int(4), pa = rng.int(4);
            const pre = rng.bool() ? "" : `-p.${rng.int(5)}`;
            return `${ma}.${mi}.${pa}${pre}`;
        });
        const copy = list.slice();
        const sorted = SV.sort(list);
        a.deep(list, copy, "sort does not mutate input");
        for (let k = 1; k < sorted.length; k++) {
            a.ok(SV.lte(sorted[k - 1], sorted[k]), "sorted order");
        }
        tr.hit("random", "semver.sort");
    }
});

t.test("inc across all release types, Range class, satisfies, max/minSatisfying, intersects", (a) => {
    const rels = ["major", "minor", "patch", "premajor", "preminor", "prepatch", "prerelease", "release"];
    const baseVersions = ["0.0.0", "1.2.3", "1.2.3-alpha.0", "2.0.0-0"];
    for (const v of baseVersions) {
        for (const r of rels) {
            const res = SV.inc(v, r, "beta");
            if (r === "release" && SV.prerelease(v) === null) {
                a.eq(res, null);
            } else {
                a.ok(typeof res === "string" && SV.isValid(res));
                a.ok(SV.gt(res, v), `inc(${v}, ${r}) > ${v}`);
            }
            tr.hit("edge", "semver.inc");
        }
    }
    a.throws(() => SV.inc("1.0.0", "bogus"), TypeError);

    const versions = ["0.9.0", "1.0.0", "1.2.0", "1.2.5", "1.9.9", "2.0.0-alpha.1", "2.0.0", "2.1.0", "3.0.0"];
    const rangeSpecs = [
        ["^1.0.0", ["1.0.0", "1.2.0", "1.2.5", "1.9.9"], 1],
        ["~1.2.0", ["1.2.0", "1.2.5"], 1],
        [">=1.2.0 <2.0.0", ["1.2.0", "1.2.5", "1.9.9"], 1],
        ["1.0.0 || 2.1.0", ["1.0.0", "2.1.0"], 2],
        [">=2.0.0-alpha.0 <2.0.0", ["2.0.0-alpha.1"], 1],
        ["1.x", ["1.0.0", "1.2.0", "1.2.5", "1.9.9"], 1],
        ["1.2.0 - 2.0.0", ["1.2.0", "1.2.5", "1.9.9", "2.0.0"], 1],
        ["*", ["0.9.0", "1.0.0", "1.2.0", "1.2.5", "1.9.9", "2.0.0", "2.1.0", "3.0.0"], 1],
    ];
    for (const [src, want, sets] of rangeSpecs) {
        const rg = new SV.Range(src);
        a.eq(rg.source, src);
        a.eq(rg.setCount, sets);
        a.deep(rg.filter(versions), want);
        a.eq(rg.maxSatisfying(versions), want[want.length - 1]);
        a.eq(rg.minSatisfying(versions), want[0]);
        a.eq(SV.maxSatisfying(versions, src), want[want.length - 1]);
        a.eq(SV.minSatisfying(versions, src), want[0]);
        for (const v of versions) {
            const m = rg.test(v);
            a.eq(m, SV.satisfies(v, src));
            a.eq(m, want.includes(v));
            tr.hit("invariant", "Range.test");
        }
        tr.hitN("edge", 5, "Range");
    }

    const r1 = new SV.Range(">=1.0.0 <2.0.0");
    const r2 = new SV.Range(">=1.5.0 <3.0.0");
    const r3 = new SV.Range(">=2.0.0");
    a.eq(SV.intersects(r1, r2), true);
    a.eq(SV.intersects(r1, r3), false);
    a.eq(r1.intersects(r2), true);
    a.eq(r1.intersects(r3), false);
    a.eq(r1.intersects("^1.2.0"), true);
    a.eq(SV.maxSatisfying(versions, ">=9.0.0"), null);
    a.eq(SV.minSatisfying(versions, ">=9.0.0"), null);
    a.throws(() => new SV.Range("not a valid range !!!"), TypeError);
    tr.hitN("edge", 8, "semver.intersects");

    const rng = makeRng(1502);
    for (let i = 0; i < sanScale(180, 70); i++) {
        const ma = rng.int(5), mi = rng.int(5), pa = rng.int(5);
        const v = `${ma}.${mi}.${pa}`;
        const rg = new SV.Range(`^${ma}.0.0`);
        a.eq(rg.test(v), ma > 0 ? true : mi === 0 && pa === 0);
        tr.hit("random", "Range.caret");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
