// covers: contract dyna:test.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { createTracker, sanScale } from "../lib/parametric.js";
import * as T from "dyna:test";
import * as F from "dyna:file";

const t = suite("test-parametric");
const tr = createTracker("test");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-test-");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

t.test("TestRng and all 18 gen.* generators + shrinking", (a) => {
    const r1 = new T.TestRng(12345);
    const r2 = new T.TestRng(12345);
    a.eq(r1.seed, r2.seed);

    const iters = sanScale(120, 40);
    for (let i = 0; i < iters; i++) {
        a.eq(r1.u32(), r2.u32());
        const iv = r1.int(-50, 50);
        a.eq(iv, r2.int(-50, 50));
        a.ok(iv >= -50 && iv <= 50);
        const fv = r1.float(0, 10);
        a.eq(fv, r2.float(0, 10));
        a.ok(fv >= 0 && fv <= 10);
        a.eq(r1.bool(0.5), r2.bool(0.5));
        const bs = r1.bytes(1, 8);
        a.deep(bs, r2.bytes(1, 8));
        a.ok(bs.length >= 1 && bs.length <= 8);
        a.eq(r1.ascii(1, 8), r2.ascii(1, 8));
        a.eq(r1.utf8(1, 6), r2.utf8(1, 6));
        a.eq(r1.pick([10, 20, 30]), r2.pick([10, 20, 30]));
        a.deep(r1.shuffle([1, 2, 3, 4]), r2.shuffle([1, 2, 3, 4]));
        tr.hitN("random", 3, "TestRng");
    }
    const f1 = r1.fork();
    const f2 = r2.fork();
    a.eq(f1.u32(), f2.u32());

    const gens = [
        T.gen.int(-100, 100),
        T.gen.float(-10, 10),
        T.gen.bool(0.5),
        T.gen.ascii({ min: 0, max: 12 }),
        T.gen.utf8({ min: 0, max: 8 }),
        T.gen.bytes({ min: 0, max: 10 }),
        T.gen.oneOf(["a", "b", "c"]),
        T.gen.array(T.gen.int(0, 10), { min: 0, max: 5 }),
        T.gen.record({ a: T.gen.int(0, 5), b: T.gen.bool() }),
        T.gen.tuple(T.gen.int(0, 5), T.gen.ascii({ min: 1, max: 4 })),
        T.gen.map(T.gen.int(1, 10), (x) => x * 2),
        T.gen.filter(T.gen.int(0, 20), (x) => x % 2 === 0),
        T.gen.frequency([[1, T.gen.int(0, 5)], [3, T.gen.int(10, 15)]]),
        T.gen.option(T.gen.int(1, 5), 0.3),
        T.gen.dict(T.gen.ascii({ min: 1, max: 4 }), T.gen.int(0, 5), { min: 0, max: 4 }),
        T.gen.json({ maxDepth: 2 }),
        T.gen.edgeInt(),
        T.gen.edgeFloat(),
        T.gen.edgeString()
    ];

    for (let gi = 0; gi < gens.length; gi++) {
        for (let k = 0; k < 5; k++) {
            const val = gens[gi].generate(r1);
            const shrunk = gens[gi].shrink(val);
            a.ok(Array.isArray(shrunk));
        }
        tr.hitN("roundtrip", 5, "gen:" + gi);
    }
});

t.test("match.*, deepEqual, expect (all matchers), spy, spyOn, createClock", (a) => {
    const obj = {
        a: 42,
        b: "hello world",
        c: [1, 2, 3],
        d: { x: 1.0001, y: "abc-123" },
        e: new Uint8Array([0xDE, 0xAD, 0xBE, 0xEF])
    };
    a.eq(T.deepEqual(obj, {
        a: T.match.any(Number),
        b: T.match.stringContaining("world"),
        c: T.match.arrayContaining([3, 1]),
        d: T.match.objectContaining({ x: T.match.closeTo(1, 1e-3), y: T.match.stringMatching(/^abc-\d+$/) }),
        e: T.match.predicate((v) => v instanceof Uint8Array, "u8")
    }), true);
    a.eq(T.deepEqual(123, T.match.anything()), true);

    T.expect(10).toBe(10);
    T.expect(10).not.toBe(11);
    T.expect({ a: 1 }).toEqual({ a: 1 });
    T.expect({ a: 1 }).toStrictEqual({ a: 1 });
    T.expect(3.14159).toBeCloseTo(3.1416, 3);
    T.expect([1, 2, 3]).toBeAllClose([1.00001, 2, 3], 1e-3, 1e-3);
    T.expect(() => 1 + 1).toCompleteWithin(1000);
    T.expect(() => 1 + 1).toAllocateLessThan(1024 * 1024);
    T.expect(obj.e).toHaveByteLength(4);
    T.expect(obj.e).toStartWithBytes(new Uint8Array([0xDE, 0xAD]));
    T.expect(obj.e).toEndWithBytes(new Uint8Array([0xBE, 0xEF]));
    T.expect(obj.e).toEqualHex("deadbeef");
    T.expect([1, 2, 3, 4]).toBeMonotonic("strict-asc");
    T.expect([4, 3, 2, 1]).toBeMonotonic("strict-desc");
    T.expect([1, 2, 3, 4]).toHaveMeanCloseTo(2.5, 1e-9);
    T.expect("{\"ok\":true}").toBeValidJSON();
    T.expect(NaN).toBeNaN();
    T.expect(5).toBeFinite();
    T.expect(null).toBeNull();
    T.expect(undefined).toBeUndefined();
    T.expect(1).toBeDefined();
    T.expect(1).toBeTruthy();
    T.expect(0).toBeFalsy();
    T.expect(5).toBeGreaterThan(3);
    T.expect(5).toBeGreaterThanOrEqual(5);
    T.expect(5).toBeLessThan(7);
    T.expect(5).toBeLessThanOrEqual(5);
    T.expect(5).toBeBetween(1, 10);
    T.expect(new Date()).toBeInstanceOf(Date);
    T.expect("x").toBeTypeOf("string");
    T.expect([1, 2, 3]).toContain(2);
    T.expect([{ k: 1 }]).toContainEqual({ k: 1 });
    T.expect("abcd").toHaveLength(4);
    T.expect("hello123").toMatch(/\d+/);
    T.expect("hello").toStartWith("he");
    T.expect("hello").toEndWith("lo");
    T.expect({ a: { b: 7 } }).toHaveProperty("a.b", 7);
    T.expect({ a: 1, b: 2 }).toMatchObject({ a: 1 });
    T.expect({ a: 1, b: 2 }).toHaveKeys(["a", "b"]);
    T.expect([1, 2, 3]).toBeSorted();
    T.expect([1, 2, 3]).toHaveUniqueElements();
    T.expect(4).toSatisfy((x) => x % 2 === 0, "even");
    T.expect(() => { throw new TypeError("boom"); }).toThrow(TypeError);

    const sp = T.spy((x) => x + 1);
    sp.and.returnValue(99);
    a.eq(sp(1), 99);
    sp.and.returnValues(10, 20);
    a.eq(sp(2), 10);
    a.eq(sp(3), 20);
    sp.and.callFake((x) => x * 3);
    a.eq(sp(4), 12);
    sp.and.throwError(new RangeError("err"));
    a.throws(() => sp(5), RangeError);
    a.eq(sp.called, true);
    a.eq(sp.callCount, 5);
    a.eq(sp.calledWith(4), true);
    T.expect(sp).toHaveBeenCalled();
    T.expect(sp).toHaveBeenCalledTimes(5);
    T.expect(sp).toHaveBeenCalledWith(4);
    T.expect(sp).toHaveBeenLastCalledWith(5);
    T.expect(sp).toHaveBeenNthCalledWith(1, 1);
    sp.reset();
    a.eq(sp.callCount, 0);

    const target = { add(x, y) { return x + y; } };
    const spOn = T.spyOn(target, "add").and.callThrough();
    a.eq(target.add(2, 3), 5);
    a.eq(spOn.calledOnceWith(2, 3), true);
    spOn.restore();

    const clock = T.createClock(1000);
    clock.install();
    try {
        a.eq(clock.now(), 1000);
        let fired = 0;
        setTimeout(() => { fired++; }, 50);
        a.eq(clock.pendingCount, 1);
        clock.tick(60);
        a.eq(fired, 1);
        clock.setTime(5000);
        a.eq(clock.now(), 5000);
    } finally {
        clock.uninstall();
    }
    tr.hitN("roundtrip", 70, "expect/spy/clock");
});

t.test("describeModule, suite, verify.* (all 11 verifiers), and runParallel", (a) => {
    const s = T.describeModule("mini-sub-suite");
    let hookLog = [];
    s.beforeAll(() => hookLog.push("bA"));
    s.afterAll(() => hookLog.push("aA"));
    s.beforeEach(() => hookLog.push("bE"));
    s.afterEach(() => hookLog.push("aE"));
    s.cls("MathBox", (c) => {
        c.fn("ops", (f) => {
            f.test("assertions", (ta) => {
                ta.ok(true);
                ta.must(true);
                ta.eq(1, 1);
                ta.ne(1, 2);
                ta.deep([1], [1]);
                ta.near(1.0, 1.0001, 1e-2);
                ta.gt(2, 1);
                ta.gte(2, 2);
                ta.lt(1, 2);
                ta.lte(2, 2);
                ta.match("abc", /b/);
                ta.throws(() => { throw new Error("x"); }, Error);
                ta.expect(5).toBe(5);
                ta.soft(5).toBe(5);
            });
            f.param("squares", [1, 2, 3], (ta, row) => {
                ta.eq(row * row, Math.pow(row, 2));
            });
            f.property("commutativity", { trials: 20, seed: 7 }, [T.gen.int(-50, 50), T.gen.int(-50, 50)], (ta, x, y) => {
                ta.eq(x + y, y + x);
            });
            f.xit("skipped", () => {});
            f.pending("todo");
        });
    });
    s.describe("verifiers", (d) => {
        d.context("all", (cx) => {
            cx.it("run all 11 verify helpers", (ta) => {
                T.verify.hostileArgs(ta, (x) => String(x));
                T.verify.boundaries(ta, [-1, 0, 1], (e) => { ta.ok(Number.isFinite(e)); });
                T.verify.differential(ta, { impl: (x) => x * 2, oracle: (x) => x + x, gen: T.gen.int(-100, 100), trials: 20, seed: 1 });
                T.verify.stateMachine(ta, {
                    create: () => [],
                    model: () => [],
                    commands: [
                        { name: "push", run: (sut, mod, rng) => { const v = rng.int(0, 10); sut.push(v); mod.push(v); } },
                        { name: "pop", run: (sut, mod, _r, aa) => { aa.eq(sut.pop(), mod.pop()); } }
                    ],
                    trials: 5,
                    steps: 10,
                    seed: 2,
                    invariant: (sut, mod, aa) => aa.eq(sut.length, mod.length)
                });
                T.verify.prototypeIntegrity(ta, () => ({ a: 1 }));
                T.verify.noLeak(ta, () => { const z = [1, 2, 3]; return z.length; }, { warmup: 5, iters: 20, maxGrowthBytes: 16 * 1024 * 1024 });
                T.verify.roundtrip(ta, { encode: (x) => JSON.stringify(x), decode: (str) => JSON.parse(str), gen: T.gen.int(-50, 50), trials: 20, seed: 3 });
                T.verify.idempotent(ta, { fn: (x) => Math.abs(x), gen: T.gen.int(-50, 50), trials: 20, seed: 4 });
                T.verify.order(ta, { compare: (x, y) => x - y, gen: T.gen.int(-50, 50), trials: 20, seed: 5 });
                T.verify.metamorphic(ta, { fn: (x) => x.length, transform: (x) => x + x, relate: (y1, y2) => y2 === y1 * 2, gen: T.gen.ascii({ min: 0, max: 10 }), trials: 20, seed: 6 });
                T.verify.rejectsAll(ta, (x) => { if (typeof x !== "number") throw new TypeError("num"); return x; }, ["a", null, {}], TypeError);
            });
        });
    });

    const summary = s.run();
    a.eq(summary.failed, 0);
    a.ok(summary.passed >= 4);
    a.ok(hookLog.includes("bA") && hookLog.includes("aA"));

    const p1 = new F.Path(tmpDir).join("ok1.js").toString();
    const p2 = new F.Path(tmpDir).join("ok2.js").toString();
    F.writeFile(p1, "console.log('ok1');\n");
    F.writeFile(p2, "console.log('ok2');\n");
    const rep = T.runParallel([{ id: "t1", file: p1 }, { id: "t2", file: p2 }], { jobs: 2, timeoutMs: 5000, bin: "./dynajs" });
    a.eq(rep.total, 2);
    a.eq(rep.passed, 2);
    a.eq(rep.failed, 0);
    tr.hitN("roundtrip", 50, "suite/verify/runParallel");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
