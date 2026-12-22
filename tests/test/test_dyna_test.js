// covers: integration dyna:test.* -- self-test of dyna:test module, Mocha/Jasmine BDD, spies, fake clock, fluent expect(), asymmetric matchers, parallel pool, RNG, shrinking, and verifiers
import { describeModule, deepEqual, expect, match, spy, spyOn, createClock, TestRng, gen, verify, runParallel } from "dyna:test";
import { makeTempDir, writeFile, removeAll } from "dyna:file";
import * as sys from "dyna:sys";

const m = describeModule("dyna:test");

m.fn("deepEqual", (t) => {
    t.test("primitives, NaN, -0 vs +0, TypedArrays, nested objects, cycles", (a) => {
        a.ok(deepEqual(1, 1));
        a.ok(deepEqual(NaN, NaN), "NaN equals NaN");
        a.ok(!deepEqual(-0, 0), "-0 !== +0");
        a.ok(deepEqual(new Uint8Array([1, 2, 3]), new Uint8Array([1, 2, 3])));
        a.ok(!deepEqual(new Uint8Array([1, 2, 3]), new Uint8Array([1, 2, 4])));
        a.ok(deepEqual({ a: [1, { b: "x" }] }, { a: [1, { b: "x" }] }));
        a.ok(!deepEqual({ a: [1, { b: "x" }] }, { a: [1, { b: "y" }] }));
        const c1 = { v: 1 }; c1.self = c1;
        const c2 = { v: 1 }; c2.self = c2;
        a.ok(deepEqual(c1, c2), "cyclic objects match");
    });
});

m.cls("TestRng", (c) => {
    c.fn("int", (t) => {
        t.test("deterministic across identical seeds and stays within [min, max]", (a) => {
            const r1 = new TestRng(12345);
            const r2 = new TestRng(12345);
            for (let i = 0; i < 200; i++) {
                const v1 = r1.int(-50, 50);
                const v2 = r2.int(-50, 50);
                a.eq(v1, v2);
                a.gte(v1, -50);
                a.lte(v1, 50);
            }
        });
        t.test("string seed hashes deterministically and fork() diverges", (a) => {
            const a1 = new TestRng("hello-seed");
            const a2 = new TestRng("hello-seed");
            a.eq(a1.u32(), a2.u32());
            const child = a1.fork();
            a.ne(child.u32(), a1.u32());
        });
    });

    c.fn("bytes", (t) => {
        t.test("generates Uint8Array within requested length range", (a) => {
            const r = new TestRng(7);
            const b = r.bytes(8, 16);
            a.ok(b instanceof Uint8Array);
            a.gte(b.length, 8);
            a.lte(b.length, 16);
        });
    });

    c.fn("utf8", (t) => {
        t.test("generates valid UTF-8 strings with multi-byte codepoints", (a) => {
            const r = new TestRng(99);
            const s = r.utf8(32, 64);
            a.eq(typeof s, "string");
            a.gte(s.length, 32);
        });
    });
});

m.cls("gen", (c) => {
    c.fn("shrink", (t) => {
        t.test("shrinks integers toward zero and arrays/strings toward shorter inputs", (a) => {
            const gi = gen.int(-100, 100);
            const si = gi.shrink(64);
            a.ok(si.includes(0), "int shrinks to 0");
            a.ok(si.some((x) => x > 0 && x < 64), "int shrinks monotonically");
            const ga = gen.array(gen.int(0, 10), { min: 0, max: 10 });
            const sa = ga.shrink([1, 2, 3, 4]);
            a.ok(sa.some((x) => x.length === 0), "array shrinks to empty");
            a.ok(sa.some((x) => x.length === 2), "array bisects");
        });
    });
});

m.cls("TestScope", (c) => {
    c.fn("param", (t) => {
        t.param("arithmetic table", [
            { x: 2, y: 3, sum: 5 },
            { x: -1, y: 1, sum: 0 },
            { x: 100, y: 23, sum: 123 },
        ], (a, row) => {
            a.eq(row.x + row.y, row.sum);
        });
    });

    c.fn("property", (t) => {
        t.property("array reverse is an involution", { seed: 42, trials: 100, shrink: true },
            [gen.array(gen.int(-100, 100), { min: 0, max: 20 })],
            (a, arr) => {
                a.deep(arr.slice().reverse().reverse(), arr);
            }
        );
    });
});

m.cls("verify", (c) => {
    c.fn("hostileArgs", (t) => {
        t.test("accepts clean TypeError throws and rejects nothing on valid guard", (a) => {
            verify.hostileArgs(a, (x) => {
                if (typeof x !== "string") throw new TypeError("need string");
                return x.length;
            });
        });
    });

    c.fn("boundaries", (t) => {
        t.test("runs every boundary value", (a) => {
            const seen = [];
            verify.boundaries(a, [0, -0, 1, -1, Number.MAX_SAFE_INTEGER], (v) => {
                seen.push(v);
                a.eq(typeof v, "number");
            });
            a.eq(seen.length, 5);
        });
    });

    c.fn("differential", (t) => {
        t.test("matches implementation against oracle over 100 random inputs", (a) => {
            verify.differential(a, {
                impl: (xs) => xs.slice().sort((x, y) => x - y),
                oracle: (xs) => {
                    const out = xs.slice();
                    for (let i = 1; i < out.length; i++) {
                        let k = out[i], j = i - 1;
                        while (j >= 0 && out[j] > k) { out[j + 1] = out[j]; j--; }
                        out[j + 1] = k;
                    }
                    return out;
                },
                gen: gen.array(gen.int(-500, 500), { min: 0, max: 25 }),
                trials: 100,
                seed: 77,
            });
        });
    });

    c.fn("stateMachine", (t) => {
        t.test("verifies Map model against plain object SUT over random command traces", (a) => {
            verify.stateMachine(a, {
                create: () => Object.create(null),
                model: () => new Map(),
                trials: 15,
                steps: 30,
                seed: 1337,
                commands: [
                    {
                        name: "set",
                        run(sut, ref, rng) {
                            const k = "k" + rng.int(0, 8);
                            const v = rng.int(-100, 100);
                            sut[k] = v;
                            ref.set(k, v);
                        },
                    },
                    {
                        name: "del",
                        run(sut, ref, rng) {
                            const k = "k" + rng.int(0, 8);
                            delete sut[k];
                            ref.delete(k);
                        },
                    },
                    {
                        name: "get",
                        run(sut, ref, rng, asrt) {
                            const k = "k" + rng.int(0, 8);
                            asrt.eq(sut[k], ref.get(k));
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(Object.keys(sut).length, ref.size);
                },
            });
        });
    });

    c.fn("prototypeIntegrity", (t) => {
        t.test("passes when built-in prototypes are untouched", (a) => {
            verify.prototypeIntegrity(a, () => {
                const x = [1, 2, 3].map((n) => n * 2);
                a.eq(x.length, 3);
            });
        });
    });

    c.fn("noLeak", (t) => {
        t.test("passes for non-leaking workload", (a) => {
            verify.noLeak(a, () => {
                const b = new Uint8Array(1024);
                b[0] = 42;
            }, { warmup: 5, iters: 50, maxGrowthBytes: 16 << 20 });
        });
    });
});

m.cls("TestExpect", (c) => {
    c.fn("fluent", (t) => {
        t.it("supports .not, numerical allclose, sorting, uniqueness, properties, and asymmetric matchers", (a) => {
            a.expect(42).toBe(42);
            a.expect(42).not.toBe(43);
            a.expect(3.14159).toBeCloseTo(3.14, 2);
            a.expect(new Float64Array([1.0, 2.0, 3.0])).toBeAllClose([1.0 + 1e-7, 2.0, 3.0 - 1e-7]);
            a.expect(NaN).toBeNaN();
            a.expect(10).toBeFinite();
            a.expect(null).toBeNull();
            a.expect(undefined).toBeUndefined();
            a.expect(0).toBeDefined();
            a.expect(1).toBeTruthy();
            a.expect("").toBeFalsy();
            a.expect(5).toBeBetween(1, 10);
            a.expect("hello world").toStartWith("hello");
            a.expect("hello world").toEndWith("world");
            a.expect("hello world").toMatch(/wor/);
            a.expect([1, 2, 3, 4]).toBeSorted();
            a.expect([1, 2, 3, 4]).toHaveUniqueElements();
            a.expect([1, 2, 2]).not.toHaveUniqueElements();
            a.expect({ user: { id: 7, name: "ada", tags: ["c17", "js"] } }).toEqual({
                user: {
                    id: match.any(Number),
                    name: match.stringContaining("da"),
                    tags: match.arrayContaining(["js"]),
                },
            });
            a.expect({ a: 1, b: { c: 2 }, extra: true }).toMatchObject({
                a: match.predicate((x) => x > 0, "positive"),
                b: match.objectContaining({ c: match.closeTo(2.0, 1e-6) }),
            });
            a.expect({ a: { b: 99 } }).toHaveProperty("a.b", 99);
            a.expect({ a: 1, b: 2 }).toHaveKeys(["a", "b"]);
            a.expect(() => { throw new RangeError("bad range"); }).toThrow(RangeError);
            expect(123).toBeTypeOf("number");
        });
    });
});

m.cls("TestSpy", (c) => {
    c.fn("spyOn", (t) => {
        t.it("records calls, supports returnValue/returnValues/callFake/throwError, and restores original", (a) => {
            const target = { mul(x, y) { return x * y; } };
            const s = spyOn(target, "mul");
            a.expect(target.mul(3, 4)).toBe(12);
            a.expect(s).toHaveBeenCalled();
            a.expect(s).toHaveBeenCalledTimes(1);
            a.expect(s).toHaveBeenCalledWith(3, match.any(Number));
            a.expect(s).toHaveBeenLastCalledWith(3, 4);
            a.expect(s).toHaveBeenNthCalledWith(1, 3, 4);

            s.and.returnValues(10, 20);
            a.expect(target.mul(1, 1)).toBe(10);
            a.expect(target.mul(1, 1)).toBe(20);

            s.and.callFake((x, y) => x + y);
            a.expect(target.mul(3, 4)).toBe(7);

            s.and.throwError("boom");
            a.expect(() => target.mul(1, 1)).toThrow("boom");

            s.restore();
            a.expect(target.mul(3, 4)).toBe(12);

            const standalone = spy().and.returnValue("ok");
            a.expect(standalone("a")).toBe("ok");
            a.expect(standalone.callCount).toBe(1);
            standalone.reset();
            a.expect(standalone.called).toBe(false);
        });
    });
});

m.cls("TestClock", (c) => {
    c.fn("tick", (t) => {
        t.it("deterministically advances setTimeout, setInterval, and Date.now", (a) => {
            const clk = createClock(1000).install();
            const log = [];
            try {
                a.expect(Date.now()).toBe(1000);
                setTimeout(() => log.push("t1@" + Date.now()), 50);
                const iv = setInterval(() => log.push("iv@" + Date.now()), 30);
                const cancel = setTimeout(() => log.push("never"), 40);
                clearTimeout(cancel);
                a.expect(clk.pendingCount).toBe(2);
                clk.tick(95);
                clearInterval(iv);
                a.expect(Date.now()).toBe(1095);
                a.expect(log).toEqual(["iv@1030", "t1@1050", "iv@1060", "iv@1090"]);
                a.expect(clk.pendingCount).toBe(0);
            } finally {
                clk.uninstall();
            }
        });
    });
});

m.cls("MochaFeatures", (c) => {
    c.fn("retries", (t) => {
        let attempts = 0;
        t.it("retries a flaky test until it passes", (a) => {
            attempts++;
            a.expect(attempts).toBe(2);
        }, { retries: 2 });
    });
});

m.fn("runParallel", (t) => {
    t.test("runs targeted function-level sub-suites in parallel, enforces timeout, and captures CPU/RSS", (a) => {
        const dir = makeTempDir("dynatest_par_").toString();
        try {
            const f1 = dir + "/s1.js";
            const f2 = dir + "/s2.js";
            const f3 = dir + "/hang.js";
            writeFile(f1, `
                import { describeModule } from "dyna:test";
                const m = describeModule("demo:math");
                m.cls("Calc", (c) => {
                    c.fn("add", (t) => t.test("1+2", (a) => a.eq(1 + 2, 3)));
                    c.fn("bad", (t) => t.test("boom", (a) => a.eq(1, 2)));
                });
                m.run();
            `);
            writeFile(f2, `
                import { describeModule } from "dyna:test";
                const m = describeModule("demo:str");
                m.fn("upper", (t) => t.test("abc", (a) => a.eq("abc".toUpperCase(), "ABC")));
                m.run();
            `);
            writeFile(f3, `setTimeout(() => {}, 10000);`);

            const bin = sys.args()[0];
            const rep = runParallel([
                { id: "add-only", file: f1, target: "demo:math#Calc.add", args: ["--json"] },
                { id: "str-upper", file: f2, target: "demo:str.upper", args: ["--json"] },
                { id: "bad-only", file: f1, target: "demo:math#Calc.bad" },
                { id: "timeout-case", file: f3, timeoutMs: 250, isolation: "solo" },
            ], { bin, jobs: 2 });

            a.eq(rep.total, 4);
            a.eq(rep.passed, 2);
            a.eq(rep.failed, 2);
            a.eq(rep.timedOut, 1);
            const rAdd = rep.results.find((r) => r.id === "add-only");
            const rBad = rep.results.find((r) => r.id === "bad-only");
            const rHang = rep.results.find((r) => r.id === "timeout-case");
            a.ok(rAdd && rAdd.ok && rAdd.stdout.includes("DYNA_TEST_JSON"), "pinpointed Calc.add passed without running Calc.bad");
            a.ok(rAdd.maxRssBytes > 0, "maxRssBytes populated");
            a.ok(rBad && !rBad.ok && rBad.stdout.includes("FAIL:"), "pinpointed Calc.bad failed");
            a.ok(rHang && !rHang.ok && rHang.timedOut, "hung worker killed cleanly on timeout");
        } finally {
            removeAll(dir);
        }
    });
});

m.cls("HarshReviewRegressions", (c) => {
    const trace = [];
    c.beforeEach(() => trace.push("before"));
    c.afterEach(() => trace.push("after"));

    c.fn("deepEqualEdge", (t) => {
        t.it("distinguishes Map, Set, Date ms, RegExp, Error, and own vs inherited keys", (a) => {
            a.expect(deepEqual(new Map([["a", 1]]), new Map([["a", 1]]))).toBe(true);
            a.expect(deepEqual(new Map([["a", 1]]), new Map([["b", 2]]))).toBe(false);
            a.expect(deepEqual(new Set([1, 2]), new Set([1, 2]))).toBe(true);
            a.expect(deepEqual(new Set([1]), new Set([2]))).toBe(false);
            a.expect(deepEqual(new Date(1000), new Date(1000))).toBe(true);
            a.expect(deepEqual(new Date(1000), new Date(1500))).toBe(false);
            a.expect(deepEqual(/abc/g, /abc/g)).toBe(true);
            a.expect(deepEqual(/abc/g, /abc/i)).toBe(false);
            a.expect(deepEqual(new TypeError("x"), new TypeError("x"))).toBe(true);
            a.expect(deepEqual(new TypeError("x"), new TypeError("y"))).toBe(false);
            a.expect(deepEqual(Object.create(null), Object.create(null))).toBe(true);
            a.expect(deepEqual({ toString: Object.prototype.toString }, { x: 1 })).toBe(false);
            a.expect(new Set([1, 2, 3])).toHaveLength(3);
            a.expect(new Map([["k", "v"]])).toHaveLength(1);
            a.expect([1, NaN, 2]).not.toBeSorted();
        });
    });

    c.fn("protoSpyAndAsync", (t) => {
        t.it("restores prototype-inherited spyOn without leaving own property and supports toResolve/toReject", (a) => {
            class Box { val() { return 7; } }
            const b = new Box();
            const s = spyOn(b, "val").and.returnValue(99);
            a.expect(b.val()).toBe(99);
            a.expect(s.calledOnceWith()).toBe(true);
            s.restore();
            a.expect(Object.prototype.hasOwnProperty.call(b, "val")).toBe(false);
            a.expect(b.val()).toBe(7);
            a.expect(Promise.resolve(42)).toResolve(42);
            a.expect(Promise.reject(new RangeError("bad"))).toReject(RangeError);
            a.expect(trace.includes("before")).toBe(true);
        });
    });

    c.fn("advancedPropertyAndSystemsAssertions", (t) => {
        t.it("supports combinator generators, law verifiers, binary/budget assertions, order-independent Map/Set, and clock args", (a) => {
            a.expect(deepEqual(new Map([["a", 1], ["b", 2]]), new Map([["b", 2], ["a", 1]]))).toBe(true);
            a.expect(deepEqual(new Set([1, 2, 3]), new Set([3, 1, 2]))).toBe(true);

            verify.roundtrip(a, {
                encode: (x) => JSON.stringify(x),
                decode: (s) => JSON.parse(s),
                gen: gen.json({ maxDepth: 2 }),
                trials: 50,
                seed: 11,
            });
            verify.idempotent(a, {
                fn: (s) => s.trim(),
                gen: gen.edgeString(),
                trials: 50,
                seed: 22,
            });
            verify.order(a, {
                compare: (x, y) => (x < y ? -1 : x > y ? 1 : 0),
                gen: gen.edgeInt(),
                trials: 60,
                seed: 33,
            });
            verify.metamorphic(a, {
                fn: (xs) => xs.slice().sort((x, y) => x - y),
                transform: (xs) => xs.slice().reverse(),
                relate: (y1, y2) => deepEqual(y1, y2),
                gen: gen.array(gen.int(-50, 50), { min: 0, max: 15 }),
                trials: 50,
                seed: 44,
            });
            verify.rejectsAll(a, (s) => JSON.parse(s), ["{", "[1,", "undefined"], SyntaxError);

            const gEven = gen.filter(gen.int(0, 100), (x) => x % 2 === 0);
            const gPair = gen.tuple(gEven, gen.map(gen.int(1, 5), (n) => n * 10));
            const rng = new TestRng(55);
            const [ev, mul] = gPair.generate(rng);
            a.expect(ev % 2).toBe(0);
            a.expect(mul % 10).toBe(0);

            const buf = new Uint8Array([0xde, 0xad, 0xbe, 0xef]);
            a.expect(buf).toHaveByteLength(4);
            a.expect(buf).toStartWithBytes(new Uint8Array([0xde, 0xad]));
            a.expect(buf).toEndWithBytes(new Uint8Array([0xbe, 0xef]));
            a.expect(buf).toEqualHex("deadbeef");
            a.expect([1, 2, 3, 4]).toBeMonotonic("strict-asc");
            a.expect([4, 3, 2, 1]).toBeMonotonic("strict-desc");
            a.expect([1, 2, 3, 4]).toHaveMeanCloseTo(2.5, 1e-9);
            a.expect('{"ok":true}').toBeValidJSON();
            a.expect("{bad").not.toBeValidJSON();
            a.expect(() => 1 + 1).toCompleteWithin(50);
            a.expect(() => new Uint8Array(64)).toAllocateLessThan(16 << 20);

            const clk = createClock(0).install();
            const got = [];
            try {
                setTimeout((x, y) => got.push(x + y), 10, 20, 22);
                clk.tick(20);
                a.expect(got).toEqual([42]);
            } finally {
                clk.uninstall();
            }
        });
    });
});

m.run();
