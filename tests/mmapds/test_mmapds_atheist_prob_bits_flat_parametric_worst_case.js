// covers: contract dyna:mmapds.* -- atheist fuzz for BitSet, RoaringBitmap, BloomFilter,
// CountMinSketch, HyperLogLog, CuckooFilter, TDigest, Fenwick, SegTree, and UnionFind.
// Atheist differential fuzzing for all 10 probabilistic, bitset, roaring, sketch, and flat structures.
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as rawMmapds from "dyna:mmapds";
import * as F from "dyna:file";
import { initMmapdsMode } from "./mode_helper.js";

const { Path } = F;
const { mmapds: M, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "atheist_prob_bits_flat");

const t = suite(`mmapds-atheist-prob-bits-flat (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-mds-ath-pbf-${mode}-`);
t.after(() => {
    restorePermsRecursive(tmpRoot);
    F.removeAll(tmpRoot);
    cleanup();
});

function makeRng(seed) {
    let s = seed >>> 0;
    return {
        u32() {
            s = (s + 0x6D2B79F5) >>> 0;
            let z = Math.imul(s ^ (s >>> 15), 1 | s);
            z = (z + Math.imul(z ^ (z >>> 7), 61 | z)) ^ z;
            return (z ^ (z >>> 14)) >>> 0;
        },
        int(n) { return this.u32() % n; },
        f64() { return this.u32() / 4294967296; },
    };
}

function chmodRecursive(root, dirMode, fileMode) {
    const ents = F.readDir(root);
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..") continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) { chmodRecursive(full, dirMode, fileMode); F.chmod(full, dirMode); }
        else F.chmod(full, fileMode);
    }
    F.chmod(root, dirMode);
}

function restorePermsRecursive(root) {
    try { F.chmod(root, 0o755); } catch (_) {}
    let ents = [];
    try { ents = F.readDir(root); } catch (_) { return; }
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..") continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) restorePermsRecursive(full);
        else { try { F.chmod(full, 0o644); } catch (_) {} }
    }
}

let seqPath = 0;
function diskOpt(tag, ps, extra = {}) {
    const o = { partitionSize: ps, ...extra };
    if (isDisk) o.path = new Path(`${tmpRoot}/${tag}_${seqPath++}`);
    return o;
}

async function reopenRo(Cls, opts, checkFn, a, label) {
    if (!isDisk || !opts.path) return null;
    const rw = Cls.open({ path: opts.path });
    a.eq(await rw.verify(), true, `${label}: rw verify`);
    await checkFn(rw, `${label}:rw`);
    rw.close();
    const pStr = opts.path.toString();
    chmodRecursive(pStr, 0o555, 0o444);
    try {
        const ro = Cls.open({ path: opts.path, readOnly: true });
        a.eq(await ro.verify(), true, `${label}: ro verify`);
        await checkFn(ro, `${label}:ro`);
        ro.close();
    } finally {
        restorePermsRecursive(pStr);
    }
    return Cls.open({ path: opts.path });
}

// ---------------------------------------------------------------------------
// 1. BitSet differential oracle (multi-partition sparse high bits, and/or/xor, scan)
// ---------------------------------------------------------------------------
t.test("BitSet atheist differential oracle across sparse high bits and multi-partition bitops", async (a) => {
    const rng = makeRng(0xD00D0001);
    const ops = sanScale(800, 250);

    for (const ps of [65536, 131072]) {
        const bpp = ps * 8; // bits per partition
        const optsA = diskOpt("bsA", ps, { size: bpp * 3 });
        const optsB = diskOpt("bsB", ps, { size: bpp * 3 });
        let bsA = new rawMmapds.BitSet(optsA);
        const bsB = new rawMmapds.BitSet(optsB);
        const setA = new Set(), setB = new Set();

        // Hit exact partition boundaries: bpp-1, bpp, bpp+1, 2*bpp-1, 2*bpp
        const boundaryBits = [0, 1, 63, 64, bpp - 1, bpp, bpp + 1, 2 * bpp - 1, 2 * bpp];
        for (const b of boundaryBits) {
            bsA.set(b); setA.add(b);
            if ((b & 1) === 0) { bsB.set(b); setB.add(b); }
        }
        for (let i = 0; i < ops; i++) {
            const bit = (i % 5 === 0) ? (bpp + rng.int(400)) : (rng.int(3) * bpp + rng.int(1000));
            const r = rng.int(100);
            if (r < 55) { bsA.set(bit); setA.add(bit); }
            else if (r < 80) { bsA.clear(bit); setA.delete(bit); }
            else {
                bsA.flip(bit);
                if (setA.has(bit)) setA.delete(bit); else setA.add(bit);
            }
            if (r < 50) { bsB.set(bit); setB.add(bit); }
        }

        const verifyBs = async (inst, oracle, tag) => {
            const sorted = Array.from(oracle).sort((x, y) => x - y);
            a.eq(inst.count, sorted.length, `${tag}: count`);
            const arr = inst.toArray();
            a.eq(arr.length, sorted.length, `${tag}: toArray len`);
            for (let i = 0; i < sorted.length; i++) a.eq(arr[i], sorted[i], `${tag}: arr[${i}]`);
            // Walk via nextSet
            const walked = [];
            let cur = inst.nextSet(0);
            while (cur >= 0) { walked.push(cur); cur = inst.nextSet(cur + 1); }
            a.eq(walked.length, sorted.length, `${tag}: nextSet len`);
            // Paginated scan
            const scanned = [];
            let after = undefined;
            for (let g = 0; g < 1000; g++) {
                const pg = await inst.scan(undefined, undefined, after === undefined ? { limit: 41 } : { after, limit: 41 });
                for (const x of pg.items) scanned.push(x);
                if (pg.done) break;
                after = pg.nextCursor;
            }
            a.eq(scanned.length, sorted.length, `${tag}: scan len`);
        };

        await verifyBs(bsA, setA, `bsA-${ps}`);
        await bsA.or(bsB);
        for (const x of setB) setA.add(x);
        await verifyBs(bsA, setA, `bsA-or-${ps}`);

        await bsA.xor(bsB);
        for (const x of setB) { if (setA.has(x)) setA.delete(x); else setA.add(x); }
        await verifyBs(bsA, setA, `bsA-xor-${ps}`);

        await bsA.and(bsB);
        for (const x of Array.from(setA)) { if (!setB.has(x)) setA.delete(x); }
        await bsA.compact();
        await verifyBs(bsA, setA, `bsA-and-${ps}`);

        if (isDisk) {
            await bsA.persist();
            bsA.close();
            bsA = await reopenRo(rawMmapds.BitSet, optsA, (inst, l) => verifyBs(inst, setA, l), a, `bs-${ps}`);
        }
        bsA.close();
        bsB.close();
    }
});

// ---------------------------------------------------------------------------
// 2. RoaringBitmap differential oracle (4095<->4096<->4097 array<->bitmap, ranges, binops, container churn)
// ---------------------------------------------------------------------------
t.test("RoaringBitmap atheist differential oracle (4096 boundary, ranges, binops, churn)", async (a) => {
    const rng = makeRng(0xD00D0002);

    for (const ps of [65536, 131072]) {
        const optsA = diskOpt("roarA", ps);
        let ra = new rawMmapds.RoaringBitmap(optsA);
        const rb = new M.RoaringBitmap({ partitionSize: ps });
        const setA = new Set(), setB = new Set();

        // Force array -> bitmap -> array transitions right at 4096 elements in container 0!
        for (let i = 0; i < 4095; i++) { ra.add(i * 2); setA.add(i * 2); }
        a.eq(ra.size, 4095, `roar ${ps}: 4095`);
        ra.add(8190); setA.add(8190); // 4096
        ra.add(8192); setA.add(8192); // 4097 -> promotes to bitmap!
        a.eq(ra.size, 4097, `roar ${ps}: promoted 4097`);
        a.eq(ra.has(8192), true, `roar ${ps}: has promoted`);
        ra.delete(8192); setA.delete(8192); // 4096 -> demotes to array!
        ra.delete(8190); setA.delete(8190); // 4095
        a.eq(ra.size, 4095, `roar ${ps}: demoted 4095`);

        // Cross-container addRange / removeRange across 65536 boundary + high u32 container
        ra.addRange(65500, 65600);
        for (let x = 65500; x < 65600; x++) setA.add(x);
        ra.removeRange(65520, 65580);
        for (let x = 65520; x < 65580; x++) setA.delete(x);
        ra.add(0xFFFFFFFF); setA.add(0xFFFFFFFF);
        ra.add(0xFFFF0000); setA.add(0xFFFF0000);

        // Build rb overlapping container 0 and container 1
        rb.addRange(65510, 65620);
        for (let x = 65510; x < 65620; x++) setB.add(x);
        for (let i = 0; i < 500; i++) { const v = i * 4; rb.add(v); setB.add(v); }
        rb.add(0xFFFFFFFF); setB.add(0xFFFFFFFF);

        // Cardinality & set predicates vs JS Set
        let inter = 0, uni = setA.size, diff = 0;
        for (const x of setB) { if (setA.has(x)) inter++; else uni++; }
        for (const x of setA) { if (!setB.has(x)) diff++; }
        const xorC = uni - inter;
        a.eq(ra.andCardinality(rb), inter, `roar ${ps}: andCard`);
        a.eq(ra.orCardinality(rb), uni, `roar ${ps}: orCard`);
        a.eq(ra.xorCardinality(rb), xorC, `roar ${ps}: xorCard`);
        a.eq(ra.andNotCardinality(rb), diff, `roar ${ps}: andNotCard`);
        a.eq(ra.intersects(rb), inter > 0, `roar ${ps}: intersects`);
        a.ok(Math.abs(ra.jaccard(rb) - (inter / uni)) < 1e-12, `roar ${ps}: jaccard`);

        // rank / select / min / max / rangeCardinality
        const sortedA = Array.from(setA).sort((x, y) => x - y);
        a.eq(ra.min(), sortedA[0], `roar ${ps}: min`);
        a.eq(ra.max(), sortedA[sortedA.length - 1], `roar ${ps}: max`);
        for (const idx of [0, 1, 100, 2000, sortedA.length - 2, sortedA.length - 1]) {
            a.eq(ra.select(idx), sortedA[idx], `roar ${ps}: select(${idx})`);
            a.eq(ra.rank(sortedA[idx]), idx + 1, `roar ${ps}: rank`);
        }
        const expRC = sortedA.filter((x) => x >= 100 && x < 65550).length;
        a.eq(ra.rangeCardinality(100, 65550), expRC, `roar ${ps}: rangeCardinality`);

        // Mutating xor -> compact -> persist -> reopen(RO)
        ra.xor(rb);
        for (const x of setB) { if (setA.has(x)) setA.delete(x); else setA.add(x); }
        const verifyRoar = async (inst, tag) => {
            const expArr = Array.from(setA).sort((x, y) => x - y);
            a.eq(inst.size, expArr.length, `${tag}: size`);
            const gotArr = await inst.toArray();
            a.eq(gotArr.length, expArr.length, `${tag}: toArray len`);
            for (let i = 0; i < expArr.length; i++) a.eq(gotArr[i], expArr[i], `${tag}: [${i}]`);
        };
        await ra.compact();
        await verifyRoar(ra, `roar-${ps}`);
        if (isDisk) {
            await ra.persist();
            ra.close();
            ra = await reopenRo(rawMmapds.RoaringBitmap, optsA, verifyRoar, a, `roar-${ps}`);
        }
        ra.close();
        rb.close();
    }

    // Container-churn memory/part leak torture (create + destroy 300 distinct high containers)
    const churn = new M.RoaringBitmap({ partitionSize: 65536 });
    const rounds = sanScale(300, 100);
    for (let r = 0; r < rounds; r++) {
        const x = (r + 1) * 65536 + (rng.int(100));
        churn.add(x);
        a.eq(churn.delete(x), true, `churn del ${r}`);
    }
    a.eq(churn.size, 0, "churn empty");
    a.eq(await churn.verify(), true, "churn verify");
    churn.close();
});

// ---------------------------------------------------------------------------
// 3. BloomFilter + CountMinSketch + HyperLogLog + CuckooFilter + TDigest
// ---------------------------------------------------------------------------
t.test("Bloom + CMS + HLL + Cuckoo + TDigest atheist invariants & cross-partitionSize merge", async (a) => {
    const rng = makeRng(0xD00D0003);
    const N = sanScale(2500, 800);
    const seed = 0x123456789ABCDEFn;

    // 3a. BloomFilter: 0% false negatives + cross-partitionSize merge (64 KiB + 128 KiB)
    {
        const bf1 = new M.BloomFilter({ bits: 65536, hashes: 5, seed, partitionSize: 65536 });
        const bf2 = new M.BloomFilter({ bits: 65536, hashes: 5, seed, partitionSize: 131072 });
        const k1 = Array.from({ length: N }, (_, i) => `b1_${i}`);
        const k2 = Array.from({ length: N }, (_, i) => `b2_${i}`);
        await bf1.addMany(k1);
        await bf2.addMany(k2);
        await bf1.merge(bf2);
        const m1 = await bf1.mayContainMany(k1);
        const m2 = await bf1.mayContainMany(k2);
        for (let i = 0; i < N; i++) {
            if (m1[i] !== 1) a.fail(`bloom false negative k1[${i}]`);
            if (m2[i] !== 1) a.fail(`bloom false negative k2[${i}]`);
        }
        a.eq(await bf1.verify(), true, "bloom verify");
        bf1.close(); bf2.close();
    }

    // 3b. CountMinSketch: count(k) >= trueCount(k) + cross-partitionSize merge
    {
        const cms1 = new M.CountMinSketch({ width: 2048, depth: 5, seed, partitionSize: 65536 });
        const cms2 = new M.CountMinSketch({ width: 2048, depth: 5, seed, partitionSize: 131072 });
        const truth = new Map();
        for (let i = 0; i < N; i++) {
            const k = `ck_${i % 200}`;
            const c = 1 + (i % 7);
            if ((i & 1) === 0) cms1.add(k, c);
            else cms2.add(k, c);
            truth.set(k, (truth.get(k) || 0) + c);
        }
        await cms1.merge(cms2);
        const ks = Array.from(truth.keys());
        const est = await cms1.countMany(ks);
        for (let i = 0; i < ks.length; i++) {
            const tr = truth.get(ks[i]);
            a.ok(est[i] >= tr, `cms est(${est[i]}) >= truth(${tr})`);
        }
        a.eq(await cms1.verify(), true, "cms verify");
        cms1.close(); cms2.close();
    }

    // 3c. HyperLogLog: accuracy across precisions + cross-partitionSize merge
    {
        const h1 = new M.HyperLogLog({ precision: 12, seed, partitionSize: 65536 });
        const h2 = new M.HyperLogLog({ precision: 12, seed, partitionSize: 131072 });
        const ks1 = Array.from({ length: N }, (_, i) => `h_${i}`);
        const ks2 = Array.from({ length: N }, (_, i) => `h_${i + Math.floor(N / 2)}`);
        await h1.addMany(ks1);
        await h2.addMany(ks2);
        await h1.merge(h2);
        const trueCard = N + Math.floor(N / 2);
        const est = h1.count();
        const relErr = Math.abs(est - trueCard) / trueCard;
        a.ok(relErr < 0.12, `hll relErr=${relErr.toFixed(4)} est=${est} true=${trueCard}`);
        a.eq(await h1.verify(), true, "hll verify");
        h1.close(); h2.close();
    }

    // 3d. CuckooFilter: add / mayContain / delete multiplicity + batch ops
    {
        const cf = new M.CuckooFilter({ capacity: 4096, seed, partitionSize: 65536 });
        const inserted = [];
        for (let i = 0; i < Math.min(N, 1500); i++) {
            const k = `cf_${i}`;
            if (cf.add(k)) inserted.push(k);
        }
        a.eq(cf.size, inserted.length, "cuckoo size matches inserted");
        for (const k of inserted) {
            if (!cf.mayContain(k)) a.fail(`cuckoo false negative ${k}`);
        }
        const delHalf = inserted.slice(0, Math.floor(inserted.length / 2));
        const delCnt = await cf.deleteMany(delHalf);
        a.eq(delCnt, delHalf.length, "cuckoo deleteMany count");
        a.eq(cf.size, inserted.length - delHalf.length, "cuckoo size post delete");
        for (let i = delHalf.length; i < inserted.length; i++) {
            if (!cf.mayContain(inserted[i])) a.fail(`cuckoo lost survivor ${inserted[i]}`);
        }
        a.eq(await cf.verify(), true, "cuckoo verify");
        cf.close();
    }

    // 3e. TDigest: extreme values, monotonic quantiles/cdfs, merge, and readOnly non-mutating queries!
    {
        const tdOpts = diskOpt("td", 65536, { compression: 100 });
        let td1 = new rawMmapds.TDigest(tdOpts);
        const td2 = new M.TDigest({ compression: 100, partitionSize: 131072 });
        const vals = new Float64Array(N);
        for (let i = 0; i < N; i++) vals[i] = i;
        await td1.addMany(vals.subarray(0, Math.floor(N / 2)));
        await td2.addMany(vals.subarray(Math.floor(N / 2)));
        td1.merge(td2);
        a.eq(td1.count, N, "td count");
        a.eq(td1.min, 0, "td min");
        a.eq(td1.max, N - 1, "td max");
        const qs = await td1.quantiles([0, 0.1, 0.25, 0.5, 0.75, 0.9, 1]);
        for (let i = 1; i < qs.length; i++) a.ok(qs[i] >= qs[i - 1], `td quantiles monotonic [${i}]`);
        a.ok(Math.abs(qs[3] - (N - 1) / 2) < N * 0.03, `td median accuracy`);
        const cdfs = await td1.cdfs([-10, 0, (N - 1) / 2, N - 1, N + 10]);
        a.eq(cdfs[0], 0, "td cdf below min");
        a.eq(cdfs[4], 1, "td cdf above max");
        for (let i = 1; i < cdfs.length; i++) a.ok(cdfs[i] >= cdfs[i - 1], `td cdfs monotonic [${i}]`);

        // Extreme values (±1e150, ±1e-150) must not produce NaN
        const tdExt = new M.TDigest({ compression: 50, partitionSize: 65536 });
        tdExt.add(-1e150); tdExt.add(-1e-150); tdExt.add(0); tdExt.add(1e-150); tdExt.add(1e150);
        a.ok(Number.isFinite(tdExt.quantile(0.5)), "td extreme median finite");
        a.ok(Number.isFinite(tdExt.cdf(0)), "td extreme cdf finite");
        tdExt.close();

        if (isDisk) {
            // Uncompressed buffered values queried on chmod 0555/0444 readOnly handle!
            td1.add(N + 1);
            await td1.persist();
            td1.close();
            td1 = await reopenRo(rawMmapds.TDigest, tdOpts, async (inst, l) => {
                a.eq(inst.count, N + 1, `${l}: count`);
                a.ok(Number.isFinite(inst.quantile(0.5)), `${l}: ro quantile`);
                a.ok(Number.isFinite(inst.cdf(N / 2)), `${l}: ro cdf`);
            }, a, "td");
        }
        td1.close(); td2.close();
    }
});

// ---------------------------------------------------------------------------
// 4. Fenwick + SegTree (sum/min/max) + UnionFind differential oracle across multi-partition sizes
// ---------------------------------------------------------------------------
t.test("Fenwick + SegTree (sum/min/max) + UnionFind atheist differential oracle", async (a) => {
    const rng = makeRng(0xD00D0004);
    // 16 KiB holds 2048 doubles (Fenwick/SegTree) and 4096 int32s (UnionFind) -> pick sizes crossing boundaries!
    const sizes = [1, 7, 2047, 2048, 2049, sanScale(4500, 2100)];

    for (const n of sizes) {
        const init = new Float64Array(n);
        for (let i = 0; i < n; i++) init[i] = (rng.int(100) + 1); // positive so Fenwick lowerBound is well-defined

        const fw = M.Fenwick.from({ values: init, partitionSize: 65536 });
        const stSum = M.SegTree.from({ values: init, op: "sum", partitionSize: 65536 });
        const stMin = M.SegTree.from({ values: init, op: "min", partitionSize: 65536 });
        const stMax = M.SegTree.from({ values: init, op: "max", partitionSize: 65536 });
        const arr = Float64Array.from(init);

        const updates = Math.min(120, n * 3);
        for (let u = 0; u < updates; u++) {
            const idx = rng.int(n);
            const delta = rng.int(50) + 1;
            fw.update(idx, delta);
            arr[idx] += delta;
            stSum.update(idx, arr[idx]);
            stMin.update(idx, arr[idx]);
            stMax.update(idx, arr[idx]);
        }

        const pref = new Float64Array(n);
        for (let i = 0; i < n; i++) pref[i] = (i ? pref[i - 1] : 0) + arr[i];

        for (let q = 0; q < 20; q++) {
            const lo = rng.int(n);
            const hi = lo + rng.int(Math.min(200, n - lo));
            let s = 0, mn = Infinity, mx = -Infinity;
            for (let i = lo; i <= hi; i++) {
                s += arr[i];
                if (arr[i] < mn) mn = arr[i];
                if (arr[i] > mx) mx = arr[i];
            }
            a.eq(fw.prefixSum(hi), pref[hi], `fw n=${n} prefixSum(${hi})`);
            a.eq(fw.rangeQuery(lo, hi), s, `fw n=${n} range(${lo},${hi})`);
            a.eq(stSum.rangeQuery(lo, hi), s, `segSum n=${n} range(${lo},${hi})`);
            a.eq(stMin.rangeQuery(lo, hi), mn, `segMin n=${n} range(${lo},${hi})`);
            a.eq(stMax.rangeQuery(lo, hi), mx, `segMax n=${n} range(${lo},${hi})`);
        }
        // Fenwick lowerBound / upperBound parity
        const target = pref[Math.floor(n / 2)];
        let expLb = n, expUb = n;
        for (let i = 0; i < n; i++) {
            if (expLb === n && pref[i] >= target) expLb = i;
            if (expUb === n && pref[i] > target) expUb = i;
        }
        a.eq(fw.lowerBound(target), expLb, `fw n=${n} lowerBound`);
        a.eq(fw.upperBound(target), expUb, `fw n=${n} upperBound`);

        a.eq(await fw.verify(), true, `fw n=${n} verify`);
        a.eq(await stSum.verify(), true, `segSum n=${n} verify`);
        fw.close(); stSum.close(); stMin.close(); stMax.close();
    }

    // UnionFind multi-partition (> 16384 elems at 64 KiB) differential vs JS DSU
    const ufN = sanScale(18000, 4200);
    const ufOpts = diskOpt("uf", 65536, { size: ufN });
    let uf = new rawMmapds.UnionFind(ufOpts);
    const parent = Int32Array.from({ length: ufN }, (_, i) => i);
    const sz = Int32Array.from({ length: ufN }, () => 1);
    let comps = ufN;
    const findJs = (x) => { while (parent[x] !== x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; };

    const edges = sanScale(4000, 2000);
    for (let e = 0; e < edges; e++) {
        const x = rng.int(ufN), y = rng.int(ufN);
        const rx = findJs(x), ry = findJs(y);
        const expMerged = rx !== ry;
        if (expMerged) { parent[rx] = ry; sz[ry] += sz[rx]; comps--; }
        a.eq(uf.union(x, y), expMerged, `uf union ${e}`);
    }
    const verifyUf = async (inst, tag) => {
        a.eq(inst.count, comps, `${tag}: count`);
        for (let i = 0; i < 200; i++) {
            const x = rng.int(ufN), y = rng.int(ufN);
            const rx = findJs(x), ry = findJs(y);
            a.eq(inst.connected(x, y), rx === ry, `${tag}: connected`);
            a.eq(inst.setSize(x), sz[rx], `${tag}: setSize`);
        }
    };
    await verifyUf(uf, "uf");
    if (isDisk) {
        await uf.persist();
        uf.close();
        uf = await reopenRo(rawMmapds.UnionFind, ufOpts, verifyUf, a, "uf");
    }
    uf.close();
});

await t.run();
