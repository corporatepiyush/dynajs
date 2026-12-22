// covers: contract dyna:mmapds.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as DS from "dyna:mmapds";
import * as F from "dyna:file";

const t = suite("mmapds-prob-parametric");
const tr = createTracker("mmapds-prob");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-mmapds-p-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter, TDigest, TopK", async (a) => {
    const dir = ensureTmpDir();

    const bf = new DS.BloomFilter({ bits: 1024, hashes: 5, seed: 42, path: dir.join("bf.ds") });
    bf.add("alpha").add("beta");
    await bf.addMany(["gamma", "delta"]);
    a.eq(bf.mayContain("alpha"), true);
    a.eq(bf.mayContain("gamma"), true);
    a.deep(Array.from(await bf.mayContainMany(["alpha", "beta"])), [1, 1]);
    const bf2 = new DS.BloomFilter({ bits: 1024, hashes: 5, seed: 42 });
    bf2.add("omega");
    await bf.merge(bf2);
    a.eq(bf.mayContain("omega"), true);
    await bf.persist();
    a.eq(await bf.verify(), true);
    bf2.close();
    bf.close();
    const bfOpen = DS.BloomFilter.open({ path: dir.join("bf.ds") });
    a.eq(bfOpen.mayContain("omega"), true);
    bfOpen.clear().close();

    const cms = new DS.CountMinSketch({ width: 256, depth: 4, seed: 7 });
    cms.add("hot", 10).add("warm", 3);
    await cms.addMany(["hot", "cold"], [5, 1]);
    a.ok(cms.count("hot") >= 15);
    a.ok((await cms.countMany(["hot", "warm"]))[0] >= 15);
    const cms2 = new DS.CountMinSketch({ width: 256, depth: 4, seed: 7 });
    cms2.add("hot", 5);
    await cms.merge(cms2);
    a.ok(cms.count("hot") >= 20);
    cms2.close();
    cms.clear().close();

    const hll = new DS.HyperLogLog({ precision: 10, seed: 9 });
    for (let i = 0; i < 100; i++) hll.add("u" + i);
    await hll.addMany(["u100", "u101", "u102"]);
    a.ok(hll.count() > 80 && hll.count() < 130);
    const hll2 = new DS.HyperLogLog({ precision: 10, seed: 9 });
    for (let i = 100; i < 200; i++) hll2.add("u" + i);
    await hll.merge(hll2);
    a.ok(hll.count() > 150 && hll.count() < 260);
    hll2.close();
    hll.clear().close();

    const cf = new DS.CuckooFilter({ capacity: 256, seed: 11 });
    a.eq(cf.add("k1"), true);
    a.eq(cf.mayContain("k1"), true);
    a.eq(await cf.addMany(["k2", "k3"]), 2);
    a.deep(Array.from(await cf.mayContainMany(["k1", "k2"])), [1, 1]);
    a.eq(cf.delete("k1"), true);
    a.eq(await cf.deleteMany(["k2"]), 1);
    cf.clear().close();

    const td = new DS.TDigest({ compression: 100 });
    for (let i = 1; i <= 100; i++) td.add(i);
    await td.addMany([101, 102, 103]);
    a.eq(td.count, 103);
    a.eq(td.min, 1);
    a.eq(td.max, 103);
    a.near(td.quantile(0.5), 52, 2);
    a.near(td.cdf(52), 0.5, 0.05);
    a.eq((await td.quantiles([0.25, 0.5, 0.75])).length, 3);
    a.eq((await td.cdfs([25, 50, 75])).length, 3);
    const td2 = new DS.TDigest({ compression: 100 });
    td2.add(200);
    td.merge(td2);
    a.eq(td.max, 200);
    td2.close();
    td.clear().close();

    const tk = new DS.TopK({ k: 5 });
    tk.add("a", 10);
    tk.add("b", 5);
    await tk.addMany(["a", "c"], [5, 20]);
    a.eq(tk.has("c"), true);
    a.ok(tk.count("c") >= 20);
    a.eq((await tk.countMany(["a", "c"])).length, 2);
    a.eq((await tk.hasMany(["a", "z"])).length, 2);
    a.ok(tk.list().length >= 3);
    const tk2 = new DS.TopK({ k: 5 });
    tk2.add("d", 30);
    tk.merge(tk2);
    a.eq(tk.has("d"), true);
    tk2.close();
    tk.clear().close();
    tr.hitN("roundtrip", 36, "prob.sketches");
});

t.test("BitSet, RoaringBitmap, Fenwick, SegTree, UnionFind + randomized invariants", async (a) => {
    const bs = new DS.BitSet({ size: 128 });
    bs.set(3).set(10).flip(10).set(64);
    a.eq(bs.get(3), true);
    a.eq(bs.get(10), false);
    a.eq(bs.nextSet(4), 64);
    await bs.setMany([7, 8]);
    await bs.clearMany([8]);
    a.deep(Array.from(await bs.getMany([3, 7, 8])), [1, 1, 0]);
    const bs2 = new DS.BitSet({ size: 128 });
    bs2.set(7).set(99);
    await bs.or(bs2);
    a.eq(bs.get(99), true);
    await bs.and(bs2);
    a.eq(bs.get(3), false);
    await bs.xor(bs2);
    a.eq(bs.count, 0);
    bs2.close();
    bs.close();

    const rb1 = new DS.RoaringBitmap();
    const rb2 = new DS.RoaringBitmap();
    rb1.add(1).addRange(10, 20);
    rb2.addRange(15, 25);
    a.eq(rb1.has(15), true);
    a.eq(rb1.size, 11);
    a.eq(rb1.min(), 1);
    a.eq(rb1.max(), 19);
    a.eq(rb1.rank(15), 7);
    a.eq(rb1.select(0), 1);
    a.eq(rb1.rangeCardinality(10, 15), 5);
    a.eq(rb1.andCardinality(rb2), 5);
    a.eq(rb1.orCardinality(rb2), 16);
    a.eq(rb1.xorCardinality(rb2), 11);
    a.eq(rb1.andNotCardinality(rb2), 6);
    a.eq(rb1.intersects(rb2), true);
    a.eq(rb1.isSubsetOf(rb2), false);
    a.near(rb1.jaccard(rb2), 5 / 16, 1e-12);
    await rb1.addMany([100, 200]);
    a.eq(await rb1.removeMany([200]), 1);
    a.deep(Array.from(await rb1.hasMany([100, 200])), [1, 0]);
    a.ok((await rb1.toArray()).length === 12);
    a.ok((await rb1.scan(0, 200)).items.length === 12);
    rb1.removeRange(10, 15).or(rb2).and(rb2).xor(rb2).andNot(rb2);
    a.eq(rb1.isEmpty(), true);
    rb2.close();
    rb1.close();

    const fw = DS.Fenwick.from({ values: [1, 2, 3, 4, 5] });
    a.eq(fw.size, 5);
    a.eq(fw.prefixSum(2), 6);
    a.eq(fw.rangeQuery(1, 3), 9);
    a.eq(fw.lowerBound(6), 2);
    a.eq(fw.upperBound(6), 3);
    fw.update(2, 10);
    a.eq(fw.get(2), 13);
    await fw.updateMany([0, 4], [1, 1]);
    a.eq((await fw.prefixSumMany([0, 4])).length, 2);
    a.eq((await fw.rangeQueryMany([0], [4]))[0], 27);
    fw.close();

    for (const op of ["sum", "min", "max"]) {
        const st = DS.SegTree.from({ values: [3, 1, 4, 1, 5, 9], op });
        a.eq(st.op, op);
        a.eq(st.rangeQuery(0, 5), op === "sum" ? 23 : op === "min" ? 1 : 9);
        st.update(1, 10);
        a.eq(st.get(1), 10);
        await st.updateMany([0], [2]);
        a.eq((await st.rangeQueryMany([0], [2])).length, 1);
        st.close();
        tr.hit("roundtrip", `SegTree.${op}`);
    }

    const uf = new DS.UnionFind({ size: 10 });
    a.eq(uf.count, 10);
    a.eq(uf.union(0, 1), true);
    a.eq(uf.union(1, 2), true);
    a.eq(uf.connected(0, 2), true);
    a.eq(uf.setSize(0), 3);
    a.eq(await uf.unionMany([3, 4], [4, 5]), 2);
    a.deep(Array.from(await uf.connectedMany([0, 3], [2, 5])), [1, 1]);
    a.eq((await uf.findMany([0, 2]))[0], (await uf.findMany([0, 2]))[1]);
    uf.close();
    tr.hitN("roundtrip", 26, "BitSet/Roaring/Fenwick/SegTree/UF");

    const rng = makeRng(5501);
    const rbRand = new DS.RoaringBitmap();
    const refSet = new Set();
    const fwRand = new DS.Fenwick({ size: 32 });
    const refArr = new Float64Array(32);
    for (let i = 0; i < sanScale(220, 80); i++) {
        const x = rng.int(128);
        if (rng.bool()) { rbRand.add(x); refSet.add(x); }
        else { rbRand.delete(x); refSet.delete(x); }
        a.eq(rbRand.has(x), refSet.has(x));
        a.eq(rbRand.size, refSet.size);

        const idx = rng.int(32);
        const d = rng.range(-10, 10);
        fwRand.update(idx, d);
        refArr[idx] += d;
        const lo = rng.int(16), hi = lo + rng.int(16);
        let s = 0;
        for (let k = lo; k <= hi; k++) s += refArr[k];
        a.near(fwRand.rangeQuery(lo, hi), s, 1e-9);
        tr.hitN("random", 2, "prob.modelCheck");
    }
    rbRand.close();
    fwRand.close();
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
