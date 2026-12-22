// covers: contract dyna:semver.* -- function-level contract for SemVer 2.0.0 parsing, total-order comparison properties, parametric matrices, Range class, hostile args, and prototype integrity
import { describeModule, gen, match, verify } from "dyna:test";
import {
    parse, isValid, clean, coerce,
    compare, eq, neq, gt, gte, lt, lte,
    sort, major, minor, patch, prerelease, inc,
    satisfies, maxSatisfying, minSatisfying,
    diff, compareBuild, intersects, Range,
} from "dyna:semver";

const m = describeModule("dyna:semver");

const semverGen = {
    generate(rng) {
        const maj = rng.int(0, 5);
        const min = rng.int(0, 5);
        const pat = rng.int(0, 5);
        let s = `${maj}.${min}.${pat}`;
        if (rng.bool(0.45)) {
            const prePool = ["0", "1", "2", "10", "alpha", "beta", "rc", "alpha.1", "alpha.beta", "rc.0"];
            s += "-" + rng.pick(prePool);
        }
        if (rng.bool(0.3)) {
            const bldPool = ["001", "20130313", "exp.sha.5114f85", "a", "b"];
            s += "+" + rng.pick(bldPool);
        }
        return s;
    },
    shrink(v) {
        if (v === "0.0.0") return [];
        return ["0.0.0", "1.0.0"];
    },
};

m.fn("parse", (t) => {
    t.it("parses valid SemVer 2.0.0 strings into structured fields and rejects invalid/overflow inputs", (a) => {
        a.expect(parse("1.2.3-alpha.1+build.42")).toEqual({
            major: 1,
            minor: 2,
            patch: 3,
            prerelease: ["alpha", 1],
            build: ["build", "42"],
            version: "1.2.3-alpha.1",
        });
        a.expect(parse("0.0.0")).toMatchObject({
            major: 0,
            minor: 0,
            patch: 0,
            prerelease: [],
            build: [],
            version: "0.0.0",
        });
        verify.boundaries(a, [
            "", "1", "1.2", "01.2.3", "1.02.3", "1.2.03", "1.2.3-01",
            "1.2.3-", "1.2.3+", "9007199254740992.0.0", "1.2.3.4", "=1.2.3",
        ], (bad) => {
            a.expect(() => parse(bad)).toThrow();
        });
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => parse(x));
        verify.prototypeIntegrity(a, () => {
            parse("1.2.3-rc.1+meta");
        });
    });
});

m.fn("isValid", (t) => {
    t.param("validity matrix", [
        { v: "0.0.0", ok: true },
        { v: "1.2.3", ok: true },
        { v: "1.2.3-alpha.0+exp.sha", ok: true },
        { v: "1.2", ok: false },
        { v: "01.2.3", ok: false },
        { v: "1.2.3-01", ok: false },
        { v: "v1.2.3", ok: true },
        { v: "=1.2.3", ok: false },
        { v: "", ok: false },
    ], (a, row) => {
        a.expect(isValid(row.v)).toBe(row.ok);
    });

    t.it("handles hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => isValid(x));
    });
});

m.fn("clean", (t) => {
    t.param("normalization matrix", [
        { input: "  =v1.2.3  ", want: "1.2.3" },
        { input: "v1.2.3", want: "1.2.3" },
        { input: "=1.2.3-alpha.1", want: "1.2.3-alpha.1" },
        { input: "  1.2.3+build  ", want: "1.2.3" },
        { input: "not-a-version", want: null },
        { input: "1.2", want: null },
    ], (a, row) => {
        a.expect(clean(row.input)).toBe(row.want);
    });

    t.it("handles hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => clean(x));
    });
});

m.fn("coerce", (t) => {
    t.param("coercion matrix", [
        { input: "42", want: "42.0.0" },
        { input: "v2", want: "2.0.0" },
        { input: "1.2", want: "1.2.0" },
        { input: "v1.2.3.4", want: "1.2.3" },
        { input: "release-3.4.5-rc1", want: "3.4.5" },
        { input: "a.b.1.2", want: "1.2.0" },
        { input: "001.002.003", want: null },
        { input: "no digits here", want: null },
        { input: "", want: null },
    ], (a, row) => {
        a.expect(coerce(row.input)).toBe(row.want);
    });

    t.it("handles hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => coerce(x));
    });
});

m.fn("compare", (t) => {
    t.it("follows SemVer 2.0.0 §11 precedence chain and ignores build metadata", (a) => {
        const chain = [
            "1.0.0-alpha",
            "1.0.0-alpha.1",
            "1.0.0-alpha.beta",
            "1.0.0-beta",
            "1.0.0-beta.2",
            "1.0.0-beta.11",
            "1.0.0-rc.1",
            "1.0.0",
            "1.0.1",
            "1.1.0",
            "2.0.0",
        ];
        for (let i = 0; i < chain.length; i++) {
            a.expect(compare(chain[i], chain[i])).toBe(0);
            for (let j = i + 1; j < chain.length; j++) {
                a.expect(compare(chain[i], chain[j])).toBe(-1);
                a.expect(compare(chain[j], chain[i])).toBe(1);
            }
        }
        a.expect(compare("1.0.0+build.1", "1.0.0+build.2")).toBe(0);
    });

    t.property("total preorder: reflexivity, antisymmetry, and transitivity",
        { seed: 2000, trials: 120, shrink: true },
        [semverGen, semverGen, semverGen],
        (a, x, y, z) => {
            a.eq(compare(x, x), 0);
            const xy = compare(x, y);
            const yx = compare(y, x);
            a.eq(xy, -yx);
            const yz = compare(y, z);
            const xz = compare(x, z);
            if (xy <= 0 && yz <= 0) a.ok(xz <= 0, `transitivity failed for ${x}, ${y}, ${z}`);
            if (xy < 0 && yz <= 0) a.eq(xz, -1);
            if (xy <= 0 && yz < 0) a.eq(xz, -1);
            if (xy === 0 && yz === 0) a.eq(xz, 0);
        }
    );

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => compare(x, "1.0.0"));
        verify.hostileArgs(a, (x) => compare("1.0.0", x));
        verify.prototypeIntegrity(a, () => {
            compare("1.0.0-alpha.1", "1.0.0");
        });
    });
});

m.fn("eq", (t) => {
    t.property("consistent with compare(a, b) === 0",
        { seed: 2001, trials: 60 },
        [semverGen, semverGen],
        (a, x, y) => { a.eq(eq(x, y), compare(x, y) === 0); }
    );
    t.it("handles hostile arguments", (a) => { verify.hostileArgs(a, (x) => eq(x, "1.0.0")); });
});

m.fn("neq", (t) => {
    t.property("consistent with compare(a, b) !== 0",
        { seed: 2002, trials: 60 },
        [semverGen, semverGen],
        (a, x, y) => { a.eq(neq(x, y), compare(x, y) !== 0); }
    );
    t.it("handles hostile arguments", (a) => { verify.hostileArgs(a, (x) => neq(x, "1.0.0")); });
});

m.fn("gt", (t) => {
    t.property("consistent with compare(a, b) === 1",
        { seed: 2003, trials: 60 },
        [semverGen, semverGen],
        (a, x, y) => { a.eq(gt(x, y), compare(x, y) === 1); }
    );
    t.it("handles hostile arguments", (a) => { verify.hostileArgs(a, (x) => gt(x, "1.0.0")); });
});

m.fn("gte", (t) => {
    t.property("consistent with compare(a, b) >= 0",
        { seed: 2004, trials: 60 },
        [semverGen, semverGen],
        (a, x, y) => { a.eq(gte(x, y), compare(x, y) >= 0); }
    );
    t.it("handles hostile arguments", (a) => { verify.hostileArgs(a, (x) => gte(x, "1.0.0")); });
});

m.fn("lt", (t) => {
    t.property("consistent with compare(a, b) === -1",
        { seed: 2005, trials: 60 },
        [semverGen, semverGen],
        (a, x, y) => { a.eq(lt(x, y), compare(x, y) === -1); }
    );
    t.it("handles hostile arguments", (a) => { verify.hostileArgs(a, (x) => lt(x, "1.0.0")); });
});

m.fn("lte", (t) => {
    t.property("consistent with compare(a, b) <= 0",
        { seed: 2006, trials: 60 },
        [semverGen, semverGen],
        (a, x, y) => { a.eq(lte(x, y), compare(x, y) <= 0); }
    );
    t.it("handles hostile arguments", (a) => { verify.hostileArgs(a, (x) => lte(x, "1.0.0")); });
});

m.fn("sort", (t) => {
    t.it("sorts ascending without mutating the input array", (a) => {
        const input = ["2.0.0", "1.0.0-alpha", "1.0.0", "1.0.0-beta.2", "0.9.9"];
        const copy = input.slice();
        const out = sort(input);
        a.expect(input).toEqual(copy);
        a.expect(out).toEqual(["0.9.9", "1.0.0-alpha", "1.0.0-beta.2", "1.0.0", "2.0.0"]);
        a.expect(out).toBeSorted(compare);
        a.expect(sort([])).toEqual([]);
    });

    t.it("matches JS Array.sort(compare) differentially", (a) => {
        verify.differential(a, {
            impl: (xs) => sort(xs),
            oracle: (xs) => xs.slice().sort(compare),
            gen: gen.array(semverGen, { min: 0, max: 15 }),
            trials: 50,
            seed: 2007,
            compare: (got, want) => got.length === want.length && got.every((v, i) => compare(v, want[i]) === 0),
        });
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => sort(x));
        verify.prototypeIntegrity(a, () => { sort(["2.0.0", "1.0.0"]); });
    });
});

m.fn("major", (t) => {
    t.it("extracts major component and rejects invalid versions", (a) => {
        a.expect(major("12.3.4-rc.1")).toBe(12);
        a.expect(major("0.1.0")).toBe(0);
        verify.hostileArgs(a, (x) => major(x));
    });
});

m.fn("minor", (t) => {
    t.it("extracts minor component and rejects invalid versions", (a) => {
        a.expect(minor("12.34.5")).toBe(34);
        a.expect(minor("1.0.0")).toBe(0);
        verify.hostileArgs(a, (x) => minor(x));
    });
});

m.fn("patch", (t) => {
    t.it("extracts patch component and rejects invalid versions", (a) => {
        a.expect(patch("12.34.56+build")).toBe(56);
        a.expect(patch("1.2.0")).toBe(0);
        verify.hostileArgs(a, (x) => patch(x));
    });
});

m.fn("prerelease", (t) => {
    t.it("returns prerelease identifier array or null when absent", (a) => {
        a.expect(prerelease("1.2.3-alpha.1")).toEqual(["alpha", 1]);
        a.expect(prerelease("1.2.3-0")).toEqual([0]);
        a.expect(prerelease("1.2.3")).toBeNull();
        a.expect(prerelease("1.2.3+build")).toBeNull();
        verify.hostileArgs(a, (x) => prerelease(x));
    });
});

m.fn("inc", (t) => {
    t.param("all SemVerRelease bump modes", [
        { v: "1.2.3", rel: "major", id: undefined, want: "2.0.0" },
        { v: "1.2.3", rel: "minor", id: undefined, want: "1.3.0" },
        { v: "1.2.3", rel: "patch", id: undefined, want: "1.2.4" },
        { v: "1.2.3-alpha.1", rel: "patch", id: undefined, want: "1.2.3" },
        { v: "1.0.0-alpha.1", rel: "major", id: undefined, want: "1.0.0" },
        { v: "1.2.0-alpha.1", rel: "minor", id: undefined, want: "1.2.0" },
        { v: "1.2.3", rel: "premajor", id: "alpha", want: "2.0.0-alpha.0" },
        { v: "1.2.3", rel: "preminor", id: "beta", want: "1.3.0-beta.0" },
        { v: "1.2.3", rel: "prepatch", id: "rc", want: "1.2.4-rc.0" },
        { v: "1.2.3", rel: "prerelease", id: undefined, want: "1.2.4-0" },
        { v: "1.2.3-alpha.0", rel: "prerelease", id: undefined, want: "1.2.3-alpha.1" },
        { v: "1.2.3-alpha.0", rel: "prerelease", id: "beta", want: "1.2.3-beta.0" },
        { v: "1.2.3-alpha.1", rel: "release", id: undefined, want: "1.2.3" },
        { v: "1.2.3", rel: "release", id: undefined, want: null },
    ], (a, row) => {
        const got = row.id === undefined ? inc(row.v, row.rel) : inc(row.v, row.rel, row.id);
        a.expect(got).toBe(row.want);
    });

    t.it("rejects unknown release types and hostile args", (a) => {
        a.expect(() => inc("1.2.3", "bogus")).toThrow(TypeError);
        verify.hostileArgs(a, (x) => inc(x, "patch"));
        verify.hostileArgs(a, (x) => inc("1.2.3", x));
    });
});

m.fn("satisfies", (t) => {
    t.param("comparator, caret, tilde, hyphen, X-range, OR, and prerelease matrix", [
        { v: "1.2.3", r: "^1.0.0", want: true },
        { v: "2.0.0", r: "^1.0.0", want: false },
        { v: "0.2.5", r: "^0.2.3", want: true },
        { v: "0.3.0", r: "^0.2.3", want: false },
        { v: "0.0.3", r: "^0.0.3", want: true },
        { v: "0.0.4", r: "^0.0.3", want: false },
        { v: "1.2.9", r: "~1.2.3", want: true },
        { v: "1.3.0", r: "~1.2.3", want: false },
        { v: "1.5.0", r: "1.2.3 - 2.3.4", want: true },
        { v: "2.3.5", r: "1.2.3 - 2.3.4", want: false },
        { v: "1.2.9", r: "1.2.x", want: true },
        { v: "1.3.0", r: "1.2.x", want: false },
        { v: "3.0.0", r: "*", want: true },
        { v: "2.5.0", r: ">=1.0.0 <2.0.0 || >=2.5.0", want: true },
        { v: "2.0.0-alpha.1", r: ">=1.0.0", want: false },
        { v: "1.2.3-alpha.2", r: ">=1.2.3-alpha.1 <2.0.0", want: true },
        { v: "1.2.4-alpha.1", r: ">=1.2.3-alpha.1 <2.0.0", want: false },
    ], (a, row) => {
        a.expect(satisfies(row.v, row.r)).toBe(row.want);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => satisfies(x, "^1.0.0"));
        verify.hostileArgs(a, (x) => satisfies("1.0.0", x));
        verify.prototypeIntegrity(a, () => { satisfies("1.2.3", "^1.0.0"); });
    });
});

m.fn("maxSatisfying", (t) => {
    t.it("returns the highest matching version or null", (a) => {
        const vs = ["1.0.0", "1.2.3", "1.9.0", "2.0.0", "1.9.1-alpha.1"];
        a.expect(maxSatisfying(vs, "^1.0.0")).toBe("1.9.0");
        a.expect(maxSatisfying(vs, ">=3.0.0")).toBeNull();
        a.expect(maxSatisfying([], "*")).toBeNull();
        verify.hostileArgs(a, (x) => maxSatisfying(x, "*"));
    });
});

m.fn("minSatisfying", (t) => {
    t.it("returns the lowest matching version or null", (a) => {
        const vs = ["2.0.0", "1.9.0", "1.2.3", "1.0.0", "0.9.0"];
        a.expect(minSatisfying(vs, "^1.2.0")).toBe("1.2.3");
        a.expect(minSatisfying(vs, ">=3.0.0")).toBeNull();
        a.expect(minSatisfying([], "*")).toBeNull();
        verify.hostileArgs(a, (x) => minSatisfying(x, "*"));
    });
});

m.fn("diff", (t) => {
    t.param("highest-precedence differing component matrix", [
        { a: "1.0.0", b: "2.0.0", want: "major" },
        { a: "1.1.0", b: "1.2.0", want: "minor" },
        { a: "1.1.1", b: "1.1.2", want: "patch" },
        { a: "1.1.1-alpha.1", b: "1.1.1-alpha.2", want: "prerelease" },
        { a: "1.1.1-alpha.1", b: "1.1.1", want: "prerelease" },
        { a: "1.1.1+a", b: "1.1.1+b", want: "build" },
        { a: "1.1.1", b: "1.1.1+b", want: "build" },
        { a: "1.1.1+a", b: "1.1.1+a", want: null },
        { a: "1.1.1", b: "1.1.1", want: null },
    ], (a, row) => {
        a.expect(diff(row.a, row.b)).toBe(row.want);
        a.expect(diff(row.b, row.a)).toBe(row.want);
    });

    t.it("handles hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => diff(x, "1.0.0"));
        verify.hostileArgs(a, (x) => diff("1.0.0", x));
    });
});

m.fn("compareBuild", (t) => {
    t.it("breaks precedence ties using build metadata with absent build sorting lowest", (a) => {
        a.expect(compareBuild("1.0.0", "1.0.0+a")).toBe(-1);
        a.expect(compareBuild("1.0.0+a", "1.0.0")).toBe(1);
        a.expect(compareBuild("1.0.0+a", "1.0.0+b")).toBe(-1);
        a.expect(compareBuild("1.0.0+001", "1.0.0+001")).toBe(0);
        a.expect(compareBuild("1.0.0+z", "1.0.1+a")).toBe(-1);
    });

    t.property("strict total order across versions with build metadata",
        { seed: 2020, trials: 100 },
        [semverGen, semverGen, semverGen],
        (a, x, y, z) => {
            a.eq(compareBuild(x, x), 0);
            const xy = compareBuild(x, y);
            a.eq(xy, -compareBuild(y, x));
            const yz = compareBuild(y, z);
            const xz = compareBuild(x, z);
            if (xy <= 0 && yz <= 0) a.ok(xz <= 0);
        }
    );

    t.it("handles hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => compareBuild(x, "1.0.0"));
    });
});

m.fn("intersects", (t) => {
    t.param("range intersection matrix", [
        { a: "^1.0.0", b: "^1.5.0", want: true },
        { a: "^1.0.0", b: "^2.0.0", want: false },
        { a: ">=1.0.0 <2.0.0", b: ">=2.0.0", want: false },
        { a: ">=1.0.0 <=2.0.0", b: ">=2.0.0", want: true },
        { a: "1.x || 3.x", b: "^3.2.0", want: true },
        { a: "1.x || 3.x", b: "2.x", want: false },
        { a: "*", b: "0.0.1", want: true },
    ], (a, row) => {
        a.expect(intersects(row.a, row.b)).toBe(row.want);
        a.expect(intersects(new Range(row.a), row.b)).toBe(row.want);
        a.expect(intersects(row.a, new Range(row.b))).toBe(row.want);
        a.expect(intersects(new Range(row.a), new Range(row.b))).toBe(row.want);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => intersects(x, "^1.0.0"));
        verify.hostileArgs(a, (x) => intersects("^1.0.0", x));
        verify.prototypeIntegrity(a, () => { intersects("^1.0.0", "~1.2.0"); });
    });
});

m.cls("Range", (c) => {
    c.fn("constructor", (t) => {
        t.it("compiles valid ranges and throws TypeError on invalid range strings", (a) => {
            const r = new Range("^1.2.0 || >=3.0.0 <4.0.0");
            a.expect(r).toBeInstanceOf(Range);
            a.expect(() => new Range("not a valid range !!!")).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new Range(x));
        });
    });

    c.fn("test", (t) => {
        t.it("matches satisfies() differentially across generated versions", (a) => {
            const expr = "^1.2.0 || ~2.3.1 || >=3.0.0-alpha.1 <3.1.0";
            const compiled = new Range(expr);
            verify.differential(a, {
                impl: (v) => compiled.test(v),
                oracle: (v) => satisfies(v, expr),
                gen: semverGen,
                trials: 80,
                seed: 3001,
            });
            verify.hostileArgs(a, (x) => compiled.test(x));
        });
    });

    c.fn("filter", (t) => {
        t.it("returns matching versions while preserving input order", (a) => {
            const r = new Range("^1.0.0");
            const input = ["2.0.0", "1.5.0", "0.9.0", "1.0.1", "1.9.0"];
            a.expect(r.filter(input)).toEqual(["1.5.0", "1.0.1", "1.9.0"]);
            a.expect(r.filter([])).toEqual([]);
            verify.hostileArgs(a, (x) => r.filter(x));
        });
    });

    c.fn("maxSatisfying", (t) => {
        t.it("returns highest matching version or null", (a) => {
            const r = new Range("~1.2.0");
            a.expect(r.maxSatisfying(["1.2.0", "1.2.9", "1.3.0", "1.2.3"])).toBe("1.2.9");
            a.expect(r.maxSatisfying(["2.0.0"])).toBeNull();
            verify.hostileArgs(a, (x) => r.maxSatisfying(x));
        });
    });

    c.fn("minSatisfying", (t) => {
        t.it("returns lowest matching version or null", (a) => {
            const r = new Range("~1.2.0");
            a.expect(r.minSatisfying(["1.2.9", "1.2.1", "1.3.0", "1.2.3"])).toBe("1.2.1");
            a.expect(r.minSatisfying(["2.0.0"])).toBeNull();
            verify.hostileArgs(a, (x) => r.minSatisfying(x));
        });
    });

    c.fn("intersects", (t) => {
        t.it("checks intersection with both string and Range arguments", (a) => {
            const r1 = new Range("^1.2.0");
            const r2 = new Range(">=1.5.0 <3.0.0");
            const r3 = new Range("^2.0.0");
            a.expect(r1.intersects(r2)).toBe(true);
            a.expect(r1.intersects(">=1.5.0 <3.0.0")).toBe(true);
            a.expect(r1.intersects(r3)).toBe(false);
            a.expect(r1.intersects("^2.0.0")).toBe(false);
            verify.hostileArgs(a, (x) => r1.intersects(x));
        });
    });

    c.fn("source", (t) => {
        t.it("exposes original range string", (a) => {
            const expr = "^1.0.0 || ^2.0.0";
            a.expect(new Range(expr).source).toBe(expr);
        });
    });

    c.fn("setCount", (t) => {
        t.it("counts ||-separated comparator sets", (a) => {
            a.expect(new Range("^1.0.0").setCount).toBe(1);
            a.expect(new Range("^1.0.0 || ^2.0.0 || >=3.0.0 <4.0.0").setCount).toBe(3);
        });
    });
});

m.run();
