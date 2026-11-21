// flags: --test-hooks
// covers: contract dyna:vec.VectorIndex dyna:vec.VectorIndex.train dyna:vec.VectorIndex.trained -- index "ivfpq" from JavaScript
// IVF-PQ through the binding: constructor option matrix at its limits, untrained behaviour, train() arguments and
// errors, call-order queueing around train, state while it is pending, GC and event-loop progress mid-train, search
// against a flat index (rerank on, every list probed: same ids and distances), nprobe, and --timeout-ms during train.
import { VectorIndex } from "dyna:vec";
import { RoaringBitmap, BitSet } from "dyna:structures";
import { Exec, args } from "dyna:sys";
import { suite } from "../lib/kit.js";

const t = suite("test_vec_ivfpq");
const rng = (seed) => {
    let a = seed >>> 0;
    return () => {
        a = (a + 0x6d2b79f5) >>> 0;
        let v = a;
        v = Math.imul(v ^ (v >>> 15), v | 1);
        v ^= v + Math.imul(v ^ (v >>> 7), v | 61);
        return ((v ^ (v >>> 14)) >>> 0) / 4294967296;
    };
};
function clustered(n, dim, seed, spread = 0.15) {
    const r = rng(seed), c = Float32Array.from({ length: 12 * dim }, () => r() * 2 - 1), x = new Float32Array(n * dim);
    for (let i = 0; i < n; i++) {
        const k = Math.floor(r() * 12);
        for (let j = 0; j < dim; j++) x[i * dim + j] = c[k * dim + j] + (r() - 0.5) * spread * 2;
    }
    return x;
}
const uniform = (n, dim, seed) => { const r = rng(seed); return Float32Array.from({ length: n * dim }, () => r() * 2 - 1); };
const ids = (n, base = 0) => BigUint64Array.from({ length: n }, (_, i) => BigInt(base + i * 3 + 1));
const row = (x, dim, i) => x.subarray(i * dim, (i + 1) * dim);
const text = (r) => Array.from(r.ids).join() + "|" + Array.from(r.distances).join();
const type = (re) => ({ name: "TypeError", message: re });
const range = (re) => ({ name: "RangeError", message: re });
const ivf = (dims, dyna, extra) => new VectorIndex(Object.assign({ dims, index: "ivfpq", dyna }, extra));
async function trained(dims, n, dyna, extra, seed = 5) {
    const x = clustered(n, dims, seed), ix = ivf(dims, dyna, extra);
    await ix.train(x);
    await ix.add(ids(n), x);
    return { ix, x };
}

t.test("options: ivfpq takes its keys at the limits", (a) => {
    const d = 8;
    const ix = ivf(d);
    a.eq(ix.index, "ivfpq");
    a.eq(ix.quantization, "f32");
    a.eq(ix.trained, false);
    a.eq(ix.size, 0);
    for (const [key, hi] of [["nlist", 65536], ["nprobe", 65536], ["pqM", d]]) {
        a.ok(ivf(d, { [key]: 1 }), key + " 1");
        a.ok(ivf(d, { [key]: hi }), key + " max");
        for (const bad of [0, hi + 1, 1.5, -1, NaN, Infinity]) a.throws(() => ivf(d, { [key]: bad }), range(new RegExp("dyna\\." + key + " must be an integer in \\[1, " + hi + "\\]")), key + " " + bad);
        for (const bad of ["1", null, 1n, {}, { valueOf: () => 1 }]) a.throws(() => ivf(d, { [key]: bad }), type(new RegExp("dyna\\." + key + " must be a number")), key + " not a number");
    }
    a.ok(ivf(d, { efSearch: 1, seed: 7, exactFallback: false, rerank: true, rerankFactor: 64 }), "shared keys");
    a.ok(ivf(d, { rerank: false }), "rerank false");
    a.ok(ivf(d, {}, { quantization: "f32", metric: "cosine" }), "f32 named");
    a.throws(() => ivf(d, { rerank: false, rerankFactor: 1 }), type(/rerankFactor needs dyna\.rerank true/));
    a.throws(() => ivf(d, { rerankFactor: 65 }), range(/rerankFactor/));
    a.throws(() => ivf(d, { rerankFactor: 0 }), range(/rerankFactor/));
    a.throws(() => ivf(d, { heuristic: true }), type(/do not apply to index "ivfpq"/));
    a.throws(() => ivf(d, undefined, { m: 8 }), type(/do not apply to index "ivfpq"/));
    a.throws(() => ivf(d, undefined, { efConstruction: 10 }), type(/do not apply to index "ivfpq"/));
    for (const q of ["sq8", "binary"]) a.throws(() => ivf(d, undefined, { quantization: q }), type(/takes no quantization/), q);
    a.throws(() => ivf(d, { nList: 1 }), type(/nList/), "unknown key");
    for (const index of ["hnsw", "flat"]) for (const key of ["nlist", "nprobe", "pqM"])
        a.throws(() => new VectorIndex({ dims: d, index, dyna: { [key]: 1 } }), type(/apply only to index "ivfpq"/), index + " " + key);
    a.eq(new VectorIndex({ dims: d }).trained, true, "hnsw is trained");
    a.eq(new VectorIndex({ dims: d, index: "flat" }).trained, true, "flat is trained");
});

t.test("options: hostile getters and proxies", (a) => {
    for (const key of ["nlist", "nprobe", "pqM"])
        a.throws(() => ivf(4, Object.defineProperty({}, key, { enumerable: true, get() { throw new Error("get " + key); } })), { name: "Error", message: new RegExp("get " + key) }, key);
    const seen = [];
    const ix = ivf(4, new Proxy({ nlist: 2, pqM: 2 }, { get(o, k) { seen.push(String(k)); return o[k]; } }));
    a.eq(ix.index, "ivfpq");
    for (const k of ["nlist", "nprobe", "pqM"]) a.eq(seen.filter((s) => s === k).length, 1, k + " read once");
    a.throws(() => ivf(4, new Proxy({}, { ownKeys() { throw new Error("keys"); } })), { name: "Error", message: /keys/ });
});

t.test("untrained: empty, add rejects, remove and has answer", async (a) => {
    const ix = ivf(4);
    const q = Float32Array.of(1, 2, 3, 4);
    a.eq((await ix.search(q, 3)).ids.length, 0);
    const b = await ix.searchBatch(new Float32Array(8).fill(1), 2);
    a.eq(Array.from(b.counts).join(), "0,0");
    await a.rejects(ix.add(ids(1), q), type(/not trained; call train\(\) first/));
    await a.rejects(ix.add(new BigUint64Array(0), new Float32Array(0)), type(/not trained/));
    a.eq(ix.size, 0);
    a.eq(ix.remove(ids(1)), 0);
    a.eq(ix.has(1n), false);
    await a.rejects(ix.search(Float32Array.of(2e16, 0, 0, 0), 1), range(/in \[-1e16, 1e16\]/));
});

t.test("train: arguments", async (a) => {
    const d = 4, good = clustered(256, d, 1);
    const bad = async (x, want, why, dyna, extra) => {
        const ix = ivf(d, dyna, extra);
        await a.rejects(ix.train(x), want, why);
        a.eq(ix.trained, false, why + ": stays untrained");
        await ix.train(good);
        a.eq(ix.trained, true, why + ": a later train works");
    };
    await bad(undefined, type(/must be a Float32Array/), "no argument");
    await bad([1, 2, 3, 4], type(/must be a Float32Array/), "array");
    await bad(new Float64Array(1024), type(/must be a Float32Array/), "f64");
    await bad(good.subarray(0, 1023), range(/not a multiple of dims 4/), "length");
    await bad(good.subarray(0, 255 * d), range(/at least max\(nlist, 256\)/), "255 rows");
    await bad(new Float32Array(0), range(/at least max\(nlist, 256\)/), "empty");
    const nan = Float32Array.from(good);
    nan[nan.length - 1] = NaN;
    await bad(nan, range(/NaN or Infinity/), "NaN in the last row");
    const inf = Float32Array.from(good);
    inf[0] = -Infinity;
    await bad(inf, range(/NaN or Infinity/), "Infinity");
    const huge = Float32Array.from(good);
    huge[5] = 2e16;
    await bad(huge, range(/in \[-1e16, 1e16\]/), "above 1e16");
    const zero = Float32Array.from(good);
    zero.fill(0, 4, 8);
    const cos = ivf(d, undefined, { metric: "cosine" });
    await a.rejects(cos.train(zero), range(/zero vector/));
    await cos.train(Float32Array.from(huge, (v) => v || 1));
    a.eq(cos.trained, true, "cosine takes large components");
    const gone = clustered(256, d, 2);
    gone.buffer.transfer();
    await bad(gone, type(/must be a Float32Array|detached|out of bounds/), "detached");
    const rab = new ArrayBuffer(256 * d * 4, { maxByteLength: 256 * d * 8 }), view = new Float32Array(rab, 0, 256 * d);
    rab.resize(16);
    await bad(view, type(/out of bounds|detached|Float32Array/), "shrunk buffer");
    const lists = ivf(d, { nlist: 300 });
    await a.rejects(lists.train(clustered(299, d, 3)), range(/at least max\(nlist, 256\)/), "299 rows for 300 lists");
    await lists.train(clustered(300, d, 3));
    a.eq(lists.trained, true, "300 rows for 300 lists");
    await a.rejects(new VectorIndex({ dims: d }).train(good), type(/applies only to index "ivfpq"/));
    await a.rejects(new VectorIndex({ dims: d, index: "flat" }).train(good), type(/applies only to index "ivfpq"/));
    const done = ivf(d);
    await done.train(good);
    await a.rejects(done.train(good), type(/already trained/));
    await a.rejects(done.train(undefined), type(/already trained/));
    done.close();
    await a.rejects(done.train(good), { name: "TypeError" }, "closed");
});

t.test("train copies its rows at the call", async (a) => {
    const x = clustered(600, 6, 9), copy = Float32Array.from(x);
    const one = ivf(6, { nlist: 8 }), two = ivf(6, { nlist: 8 });
    const p = one.train(x);
    x.fill(NaN);
    await p;
    await two.train(copy);
    await one.add(ids(600), copy);
    await two.add(ids(600), copy);
    for (let i = 0; i < 20; i++) a.eq(text(await one.search(row(copy, 6, i), 5)), text(await two.search(row(copy, 6, i), 5)), "query " + i);
});

t.test("train, add and search queue in call order", async (a) => {
    const d = 32, n = 6000, x = clustered(n, d, 11), ix = ivf(d, { nlist: 64 });
    let done = false;
    const p = ix.train(x).then(() => { done = true; });
    a.eq(done, false, "train is pending");
    a.eq(ix.trained, false, "trained holds until train resolves");
    a.throws(() => ix.has(1n), type(/has not settled/));
    a.throws(() => ix.remove(ids(1)), type(/has not settled/));
    a.throws(() => ix.save(undefined), type(/has not settled/));
    a.throws(() => ix.close(), { name: "TypeError" });
    const second = ix.train(x), add = ix.add(ids(n), x), found = ix.search(row(x, d, 7), 1);
    a.eq(ix.size, 0, "size holds");
    await p;
    await a.rejects(second, type(/already trained/), "a queued second train");
    await add;
    a.eq(Array.from((await found).ids).join(), "22");
    a.eq(ix.trained, true);
    a.eq(ix.size, n);
    const next = ix.add(ids(n, 1000000), x);
    a.eq(ix.size, n, "size holds while an add is pending");
    await next;
    a.eq(ix.size, 2 * n);
    ix.close();
});

t.test("a refused train leaves the queued add refused", async (a) => {
    const x = clustered(300, 4, 12), ix = ivf(4, { nlist: 400 });
    const r = await Promise.allSettled([ix.train(x), ix.add(ids(300), x)]);
    a.eq(r.map((s) => s.reason && s.reason.name).join(), "RangeError,TypeError");
    a.eq(ix.size, 0);
});

t.test("the event loop turns and GC runs while train is pending", async (a) => {
    const d = 48, n = 12000;
    let ticks = 0, live = true;
    const spin = () => { if (live) { ticks++; setTimeout(spin, 1); } };
    spin();
    const start = () => ivf(d, { nlist: 256 }).train(clustered(n, d, 13));
    const p = start();
    gc();
    setTimeout(() => gc(), 1);
    await p;
    live = false;
    a.ok(ticks > 3, "timers ran during train: " + ticks);
    gc();
});

t.test("search: every list probed with rerank equals flat", async (a) => {
    const d = 10, n = 1500;
    for (const metric of ["l2", "cosine", "ip"]) {
        const x = clustered(n, d, 17), q = uniform(10, d, 18);
        const ix = ivf(d, { nlist: 12, pqM: 3, rerankFactor: 64, efSearch: 2000 }, { metric }), flat = new VectorIndex({ dims: d, metric, index: "flat" });
        await ix.train(x);
        await ix.add(ids(n), x);
        await flat.add(ids(n), x);
        const gone = ids(n).filter((_, i) => i % 7 === 0);
        a.eq(ix.remove(gone), gone.length);
        flat.remove(gone);
        a.eq(ix.size, flat.size);
        const some = ids(n).filter((_, i) => i % 3 === 0), few = ids(n).slice(40, 60);
        const bits = new BitSet(), roar = new RoaringBitmap();
        for (const id of some) { bits.set(Number(id)); roar.add(Number(id)); }
        for (let i = 0; i < 10; i++) {
            const v = row(q, d, i);
            for (const filter of [undefined, some, few, bits, roar]) {
                const opts = filter ? { filter, nprobe: 12 } : { nprobe: 12 };
                a.eq(text(await ix.search(v, 9, opts)), text(await flat.search(v, 9, filter ? { filter } : {})), metric + " query " + i);
            }
        }
        const batch = await ix.searchBatch(q, 4, { nprobe: 12 }), single = [];
        for (let i = 0; i < 10; i++) single.push(...(await ix.search(row(q, d, i), 4, { nprobe: 12 })).ids);
        a.eq(Array.from(batch.ids).join(), single.join(), metric + " batch");
    }
});

t.test("search: nprobe is used, per call and from the constructor", async (a) => {
    const d = 16, n = 8000, x = uniform(n, d, 21), q = uniform(40, d, 22);
    const make = async (nprobe) => {
        const ix = ivf(d, { nlist: 200, nprobe, rerankFactor: 64 });
        await ix.train(x);
        await ix.add(ids(n), x);
        return ix;
    };
    const one = await make(1), all = await make(200), def = await make(undefined);
    let lower = 0, defOne = 0;
    for (let i = 0; i < 40; i++) {
        const v = row(q, d, i);
        const narrow = text(await all.search(v, 10, { nprobe: 1 })), wide = text(await all.search(v, 10));
        if (narrow !== wide) lower++;
        a.eq(text(await one.search(v, 10)), narrow, "constructor nprobe 1");
        a.eq(text(await one.search(v, 10, { nprobe: 200 })), wide, "call overrides");
        a.eq(text(await def.search(v, 10)), text(await def.search(v, 10, { nprobe: 32 })), "default 32");
        if (text(await def.search(v, 10)) !== wide) defOne++;
    }
    a.ok(lower > 20, "nprobe 1 differs from 200 on most queries: " + lower);
    a.ok(defOne > 0, "32 of 200 lists differs from all on some query: " + defOne);
    for (const bad of [0, 65537, 1.5]) await a.rejects(all.search(row(q, d, 0), 1, { nprobe: bad }), range(/nprobe must be an integer in \[1, 65536\]/));
    await a.rejects(all.search(row(q, d, 0), 1, { nprobe: "2" }), type(/nprobe must be a number/));
    a.eq((await all.search(row(q, d, 0), 3, { nprobe: 65536 })).ids.length, 3);
    await a.rejects(all.search(row(q, d, 0), 1, { get nprobe() { throw new Error("probe"); } }), { name: "Error", message: /probe/ });
    for (const index of ["hnsw", "flat"]) await a.rejects(new VectorIndex({ dims: d, index }).search(row(q, d, 0), 1, { nprobe: 1 }), type(/nprobe applies only to index "ivfpq"/), index);
});

t.test("search options that close or train mid-read", async (a) => {
    const { ix, x } = await trained(8, 600, { nlist: 8 });
    const r = await ix.search(row(x, 8, 0), 1, { get nprobe() { try { ix.close(); } catch (e) { } return 8; } }).then((v) => v.ids.length, (e) => e.name);
    a.ok(r === 1 || r === "TypeError", "close from the nprobe getter: " + r);
    const fresh = ivf(8), data = clustered(300, 8, 2);
    let inner;
    const out = await fresh.search(row(data, 8, 0), 1, { get nprobe() { inner = fresh.train(data); return 8; } });
    await inner;
    a.eq(out.ids.length, 0, "a search queued behind a train started by its getter");
    a.eq(fresh.trained, true);
});

t.test("rerank: default re-scores exactly, false returns estimates with high recall", async (a) => {
    const d = 16, n = 3000, x = clustered(n, d, 31), q = clustered(50, d, 31, 0.2);
    const flat = new VectorIndex({ dims: d, index: "flat" });
    await flat.add(ids(n), x);
    const build = async (dyna) => {
        const ix = ivf(d, Object.assign({ nlist: 32, nprobe: 32 }, dyna));
        await ix.train(x);
        await ix.add(ids(n), x);
        return ix;
    };
    const def = await build({}), on = await build({ rerank: true }), off = await build({ rerank: false, pqM: 8 });
    let hit = 0, inexact = 0, hitDef = 0;
    for (let i = 0; i < 50; i++) {
        const v = row(q, d, i), truth = await flat.search(v, 10), want = new Set(truth.ids);
        const r = await def.search(v, 10), e = await off.search(v, 10);
        a.eq(text(await on.search(v, 10)), text(r), "default is rerank true");
        const exact = await flat.search(v, 10, { filter: BigUint64Array.from(r.ids).sort() });
        a.eq(text(r), text(exact), "reranked distances are flat distances");
        for (const id of r.ids) if (want.has(id)) hitDef++;
        for (const id of e.ids) if (want.has(id)) hit++;
        if (e.distances[0] !== truth.distances[0]) inexact++;
    }
    a.ok(hitDef >= 450, "recall@10 with rerank: " + hitDef / 500);
    a.ok(hit >= 250, "recall@10 without rerank: " + hit / 500);
    a.ok(inexact > 25, "estimates differ from exact distances: " + inexact);
});

t.test("defaults: pqM is ceil(dims/4), nlist from the rows", async (a) => {
    const d = 10, x = clustered(512, d, 41);
    const a1 = ivf(d, { rerank: false }), a2 = ivf(d, { rerank: false, pqM: 3, nlist: 13 });
    await a1.train(x);
    await a2.train(x);
    await a1.add(ids(512), x);
    await a2.add(ids(512), x);
    for (let i = 0; i < 10; i++) a.eq(text(await a1.search(row(x, d, i), 5)), text(await a2.search(row(x, d, i), 5)), "query " + i);
});

t.test("add: ids and rows are checked, and nothing changes on a refusal", async (a) => {
    const { ix, x } = await trained(4, 400, { nlist: 4 });
    await a.rejects(ix.add(ids(1), row(x, 4, 0)), range(/already in the index/));
    await a.rejects(ix.add(Uint32Array.of(5, 5), x.subarray(0, 8)), range(/twice in the batch/));
    await a.rejects(ix.add(Uint32Array.of(5000, 5001), Float32Array.of(0, 0, 0, 0, 2e16, 0, 0, 0)), range(/in \[-1e16, 1e16\]/));
    await a.rejects(ix.add(Uint32Array.of(5000), Float32Array.of(0, NaN, 0, 0)), range(/NaN/));
    await a.rejects(ix.add(Uint32Array.of(5000), x.subarray(0, 3)), range(/expected ids\.length \* dims/));
    a.eq(ix.size, 400);
    await ix.add(Uint32Array.of(5000), row(x, 4, 0));
    a.eq(ix.has(5000), true);
    a.eq(ix.remove(Uint32Array.of(5000)), 1);
    await ix.add(Uint32Array.of(5000), row(x, 4, 1));
    a.eq(ix.size, 401);
    await ix.add(new BigUint64Array(0), new Float32Array(0));
});

async function offThread(p) {
    const order = [], done = p.then(() => order.push("call"));
    await Promise.resolve().then(() => order.push("micro"));
    await done;
    return order[0] === "micro";
}

t.test("search and add leave the JS thread by their cost, per-list tables and filters included", async (a) => {
    const d = 128, x = uniform(600, d, 11), q = row(x, d, 3);
    for (const [metric, nprobe, filtered, off] of [
        ["l2", 1, false, false], ["l2", 32, false, true], ["l2", 1, true, true],
        ["ip", 1, false, false], ["ip", 32, false, false], ["cosine", 32, false, false],
    ]) {
        const ix = ivf(d, { nlist: 32, nprobe: 1, rerank: false }, { metric });
        await ix.train(x);
        await ix.add(ids(600), x);
        const o = filtered ? { nprobe, filter: ids(600) } : { nprobe };
        a.eq(await offThread(ix.search(q, 10, o)), off, metric + " nprobe " + nprobe + (filtered ? " filtered" : ""));
        a.eq(await offThread(ix.add(ids(1, 700), q)), false, "one row inline");
        a.eq(await offThread(ix.add(ids(16, 800), x.subarray(0, 16 * d))), true, "16 rows offloaded");
        ix.close();
    }
});

t.test("a refused add keeps its error and hands the queue on", async (a) => {
    const d = 64, n = 4096, x = uniform(n, d, 21), one = row(x, d, 0);
    for (const index of ["flat", "ivfpq"]) {
        const ix = new VectorIndex({ dims: d, index });
        if (index === "ivfpq") await ix.train(x.subarray(0, 300 * d));
        const first = ix.add(ids(n), x), dup = ix.add(ids(1), one), dup2 = ix.add(ids(1, 3), one);
        const after = ix.search(one, 1), last = ix.add(ids(1, 90000), one);
        const got = await Promise.allSettled([first, dup, dup2, after, last]);
        a.eq(got.map((g) => g.status).join(), "fulfilled,rejected,rejected,fulfilled,fulfilled", index);
        for (const g of [got[1], got[2]]) a.ok(g.reason instanceof RangeError && /already in the index/.test(g.reason.message), index + " " + g.reason);
        a.eq(ix.size, n + 1);
        ix.close();
    }
});

t.test("--timeout-ms ends a process that is training", (a) => {
    const src = `import("dyna:vec").then(async ({ VectorIndex }) => {
        const x = new Float32Array(120000 * 96);
        const base = new Float32Array(400009);
        for (let i = 0; i < base.length; i++) base[i] = (i * 2654435761 % 1000003) / 1000003;
        for (let r = 0; r < 120000; r++) x.set(base.subarray(r * 31 % 399913, r * 31 % 399913 + 96), r * 96);
        const ix = new VectorIndex({ dims: 96, index: "ivfpq", dyna: { nlist: 4096 } });
        console.log("training");
        await ix.train(x);
        console.log("LEAK trained");
    });`;
    const t0 = Date.now();
    const r = Exec(args()[0], ["--timeout-ms", "700", "--eval", src], { timeoutMs: 60000 });
    const ms = Date.now() - t0, out = String(r.stdout);
    a.ok(r.code !== 0, "exits non-zero: " + r.code);
    a.ok(out.includes("training") && !out.includes("LEAK"), "stopped inside train: " + JSON.stringify(out));
    a.ok(String(r.stderr).includes("interrupted"), "reports interrupted: " + String(r.stderr).slice(0, 200));
    a.ok(!String(r.stderr).includes("terminating"), "the worker saw the cancel, no watchdog: " + String(r.stderr).slice(0, 200));
    a.note("ended after " + ms + " ms");
}, { timeoutMs: 90000 });

await t.run();
