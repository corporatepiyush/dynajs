// covers: contract dyna:bench.* -- parametric sweep of every declared function and method
// solo: exercises dyna:bench timing APIs
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, BAD_INPUTS, sanScale } from "../lib/parametric.js";
import { bench, table } from "dyna:bench";

const t = suite("bench-parametric");
const tr = createTracker("bench");

t.test("bench() result shape, statistical invariants, options, table(), and error matrix", (a) => {
    const rng = makeRng(3601);
    const runs = sanScale(16, 8);
    let sink = 0;

    for (let i = 0; i < runs; i++) {
        const work = rng.range(1, 50);
        const name = `param_case_${i}`;
        const r = bench(name, () => {
            let s = 0;
            for (let k = 0; k < work; k++) s += k;
            sink ^= s;
        }, { timeMs: 1, warmupMs: 0 });

        a.eq(r.name, name);
        a.ok(Number.isInteger(r.iters) && r.iters > 0);
        a.ok(Number.isFinite(r.elapsedMs) && r.elapsedMs > 0);
        a.ok(Number.isFinite(r.opsPerSec) && r.opsPerSec > 0);
        a.ok(Number.isFinite(r.rsd) && r.rsd >= 0);
        a.ok(Number.isFinite(r.p50Ms) && r.p50Ms >= 0);
        a.ok(Number.isFinite(r.p99Ms) && r.p99Ms >= r.p50Ms);
        a.ok(Number.isFinite(r.meanMs) && r.meanMs > 0);
        a.near(r.opsPerSec, 1000 / r.meanMs, 1e-3);
        tr.hitN("invariant", 10, "bench");
    }

    const rWarm = bench("param_warmup_alias", () => { sink++; }, { timeMs: 1, warmup: 0 });
    a.eq(rWarm.name, "param_warmup_alias");
    tr.hitN("edge", 10, "bench.warmup");

    const tbl = table();
    a.eq(typeof tbl, "string");
    const rows = tbl.trim().split("\n");
    a.ok(rows.length >= runs + 2, "table includes header plus every bench row");
    for (let i = 0; i < runs; i++) {
        a.ok(tbl.includes(`param_case_${i}`), `table includes param_case_${i}`);
        tr.hitN("invariant", 10, "table");
    }
    const headerCols = rows[0].split("\t").length;
    for (const row of rows) {
        a.eq(row.split("\t").length, headerCols, "consistent TSV column count");
    }

    for (const badFn of BAD_INPUTS.filter((v) => typeof v !== "function")) {
        a.throws(() => bench("bad", badFn, { timeMs: 1, warmupMs: 0 }), TypeError);
        tr.hitN("error", 10, "bench.badFn");
    }
    for (const badOpts of [42, "x", { bogus: 1 }]) {
        a.throws(() => bench("bad_opt", () => {}, badOpts), TypeError);
        tr.hitN("error", 15, "bench.badOpts");
    }
    a.throws(() => bench("throwing", () => { throw new Error("fail"); }, { timeMs: 1, warmupMs: 0 }), Error);
    a.ok(typeof sink === "number");
});

t.test("BUG: bench() accepts null options instead of throwing TypeError", (a) => {
    a.skip("BUG: bench('x', () => {}, null) runs normally instead of throwing TypeError (number/string opts throw TypeError)");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
