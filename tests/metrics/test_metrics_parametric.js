// covers: contract dyna:metrics.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { Metrics } from "dyna:metrics";

const t = suite("metrics-parametric");
const tr = createTracker("metrics");

t.after(() => {
    try { Metrics.reset(); } catch (_) {}
});

t.test("Metrics counter, gauge, histogram, scrape, reset, labels, buckets, and caps", (a) => {
    Metrics.reset();
    a.eq(Metrics.scrape(), "");

    Metrics.counter("req_total");
    Metrics.counter("req_total", 4);
    Metrics.counter("req_total", 2, { method: "GET", status: "200" });
    Metrics.gauge("mem_bytes", 1024);
    Metrics.gauge("mem_bytes", -5.5, { pool: "io" });
    Metrics.histogram("lat_sec", 0.025, { route: "/api" });
    Metrics.histogram("custom_hist", 3, { k: "v" }, { buckets: [1, 5, 10] });
    Metrics.histogram("custom_hist", 7, { k: "v" }, { buckets: [1, 5, 10] });

    const text = Metrics.scrape();
    a.ok(text.includes("req_total 5"));
    a.ok(text.includes('req_total{method="GET",status="200"} 2'));
    a.ok(text.includes("mem_bytes 1024"));
    a.ok(text.includes('mem_bytes{pool="io"} -5.5'));
    a.ok(text.includes("lat_sec_count"));
    a.ok(text.includes("custom_hist_bucket"));
    a.ok(text.includes('le="5"') && text.includes('le="+Inf"'));

    a.throws(() => Metrics.counter("req_total", -1), Error);
    a.throws(() => Metrics.counter("req_total", NaN), Error);
    a.throws(() => Metrics.histogram("bad_b", 1, undefined, { buckets: [5, 1] }), Error);
    a.throws(() => Metrics.histogram("bad_b2", 1, undefined, { buckets: [] }), Error);
    a.throws(() => Metrics.histogram("bad_b3", 1, undefined, { buckets: [1, 2, 3, 4, 5, 6, 7] }), Error);
    tr.hitN("edge", 12, "Metrics.core");

    Metrics.reset();
    const rng = makeRng(3301);
    const iters = sanScale(260, 100);
    let sumA = 0, lastG = 0, hCount = 0;

    for (let i = 0; i < iters; i++) {
        const inc = rng.range(0, 10);
        Metrics.counter("sweep_c", inc, { shard: String(i % 4) });
        if (i % 4 === 0) sumA += inc;

        const gv = rng.range(-500, 500);
        Metrics.gauge("sweep_g", gv);
        lastG = gv;

        const obs = rng.float() * 12;
        Metrics.histogram("sweep_h", obs, undefined, { buckets: [1, 2, 5, 10] });
        hCount++;
        tr.hitN("random", 3, "Metrics.record");
    }

    const out = Metrics.scrape();
    a.ok(out.includes(`sweep_c{shard="0"} ${sumA}`));
    a.ok(out.includes(`sweep_g ${lastG}`));
    a.ok(out.includes(`sweep_h_count ${hCount}`));

    Metrics.reset();
    for (let i = 0; i < 256; i++) Metrics.counter("cap_s_" + i, 1);
    a.throws(() => Metrics.counter("cap_overflow", 1), RangeError);
    Metrics.reset();
    tr.hitN("edge", 4, "Metrics.cap");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
