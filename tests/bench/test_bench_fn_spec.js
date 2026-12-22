// covers: contract dyna:bench.* -- function-level spec for bench and table
// solo: bench timing measurements run exclusively to avoid parallel CPU contention
import { bench, table } from "dyna:bench";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:bench");

m.fn("bench", (t) => {
    t.it("measures a function with tiny timeMs/warmupMs and returns well-formed BenchResult metrics", (a) => {
        let sink = 0;
        const res = bench("tiny_add", () => {
            sink = (sink + 1) | 0;
        }, { timeMs: 2, warmupMs: 0 });

        a.expect(res.name).toBe("tiny_add");
        a.expect(res.iters).toBeGreaterThan(0);
        a.expect(sink).toBeGreaterThan(0);
        a.expect(res.elapsedMs).toBeFinite();
        a.expect(res.elapsedMs).toBeGreaterThanOrEqual(0);
        a.expect(res.meanMs).toBeFinite();
        a.expect(res.meanMs).toBeGreaterThanOrEqual(0);
        a.expect(res.p50Ms).toBeFinite();
        a.expect(res.p50Ms).toBeGreaterThanOrEqual(0);
        a.expect(res.p99Ms).toBeFinite();
        a.expect(res.p99Ms).toBeGreaterThanOrEqual(res.p50Ms);
        a.expect(res.rsd).toBeFinite();
        a.expect(res.rsd).toBeGreaterThanOrEqual(0);
        a.expect(res.opsPerSec).toBeFinite();
        if (res.meanMs > 0) {
            a.expect(res.opsPerSec).toBeCloseTo(1000 / res.meanMs, 2);
        }
    });

    t.it("supports warmupMs, warmup alias, null/undefined option fields, and long benchmark names", (a) => {
        let workCalls = 0;
        const r1 = bench("with_warmup_ms", () => {
            workCalls++;
        }, { timeMs: 1, warmupMs: 1 });
        a.expect(r1.name).toBe("with_warmup_ms");
        a.expect(r1.iters).toBeGreaterThan(0);
        a.expect(workCalls).toBeGreaterThan(0);

        const r2 = bench("with_warmup_alias", () => {}, { timeMs: 1, warmup: 1 });
        a.expect(r2.name).toBe("with_warmup_alias");
        a.expect(r2.iters).toBeGreaterThan(0);

        const r3 = bench("with_null_warmup", () => {}, { timeMs: 1, warmupMs: null, warmup: undefined });
        a.expect(r3.iters).toBeGreaterThan(0);

        const longName = "n".repeat(200);
        const rLong = bench(longName, () => {}, { timeMs: 1, warmupMs: 0 });
        a.expect(rLong.name.length).toBeGreaterThan(0);
        a.expect(rLong.name.length).toBeLessThanOrEqual(127);
        a.expect(longName.startsWith(rLong.name)).toBe(true);
    });

    t.it("propagates exceptions thrown during warmup and measurement without recording a table row", (a) => {
        const before = table();
        a.expect(() => bench("throw_default_opts", () => {
            throw new Error("warmup-default-boom");
        })).toThrow({ type: Error, message: "warmup-default-boom" });

        a.expect(() => bench("throw_null_opts", () => {
            throw new Error("warmup-null-boom");
        }, null)).toThrow({ type: Error, message: "warmup-null-boom" });

        a.expect(() => bench("throw_in_measure", () => {
            throw new Error("measure-boom");
        }, { timeMs: 2, warmupMs: 0 })).toThrow({ type: Error, message: "measure-boom" });

        const after = table();
        a.expect(after).toBe(before);
        a.expect(after).not.toContain("throw_in_measure");
    });

    t.it("rejects invalid arguments, unknown options, out-of-range durations, and hostile getters", (a) => {
        a.expect(() => bench()).toThrow(TypeError);
        a.expect(() => bench("only_name")).toThrow(TypeError);
        verify.rejectsAll(a, (badName) => bench(badName, () => {}, { timeMs: 1, warmupMs: 0 }), [123, null, undefined, {}, []], TypeError);
        verify.rejectsAll(a, (badFn) => bench("ok", badFn, { timeMs: 1, warmupMs: 0 }), ["fn", 42, null, undefined, {}], TypeError);
        verify.rejectsAll(a, (badOpts) => bench("ok", () => {}, badOpts), [42, "str", true], TypeError);
        a.expect(() => bench("strict", () => {}, { timeMs: 1, bogus: 1 })).toThrow(TypeError);

        verify.rejectsAll(a, (badTime) => bench("bad_t", () => {}, { timeMs: badTime, warmupMs: 0 }), [0, -1, 0.5, 60001, NaN, Infinity, -Infinity], RangeError);
        verify.rejectsAll(a, (badWarm) => bench("bad_w", () => {}, { timeMs: 1, warmupMs: badWarm }), [-1, 60001, NaN, Infinity, -Infinity], RangeError);
        verify.rejectsAll(a, (badWarm) => bench("bad_wa", () => {}, { timeMs: 1, warmup: badWarm }), [-1, 60001, NaN, Infinity, -Infinity], RangeError);

        const boom = new Error("bench-hostile-opt");
        a.expect(() => bench("hostile", () => {}, {
            get timeMs() {
                throw boom;
            },
        })).toThrow({ type: Error, message: "bench-hostile-opt" });

        verify.prototypeIntegrity(a, () => {
            bench("proto_check", () => {}, { timeMs: 1, warmupMs: 0 });
        });
    });
});

m.fn("table", (t) => {
    t.it("renders TSV header and appends a formatted row for each completed bench() run", (a) => {
        const beforeText = table();
        a.expect(beforeText).toBeTypeOf("string");
        const beforeLines = beforeText.trimEnd().split("\n");
        a.expect(beforeLines[0]).toBe("name\titers\tops/sec\trsd\tp50ms\tp99ms");

        const res = bench("table_probe_row", () => {}, { timeMs: 1, warmupMs: 0 });
        const afterText = table();
        const afterLines = afterText.trimEnd().split("\n");
        a.expect(afterLines[0]).toBe("name\titers\tops/sec\trsd\tp50ms\tp99ms");
        a.expect(afterLines.length).toBe(beforeLines.length + 1);

        const lastCols = afterLines[afterLines.length - 1].split("\t");
        a.expect(lastCols).toHaveLength(6);
        a.expect(lastCols[0]).toBe("table_probe_row");
        a.expect(Number(lastCols[1])).toBe(res.iters);
        a.expect(Number(lastCols[2])).toBeFinite();
        a.expect(Number(lastCols[3])).toBeFinite();
        a.expect(Number(lastCols[4])).toBeFinite();
        a.expect(Number(lastCols[5])).toBeFinite();
    });

    t.it("is pure and preserves prototype integrity when called repeatedly", (a) => {
        const t1 = table();
        const t2 = table();
        a.expect(t2).toBe(t1);
        verify.prototypeIntegrity(a, () => {
            table();
        });
    });
});

m.run();
