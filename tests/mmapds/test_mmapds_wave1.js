// covers: contract dyna:mmapds.* -- Wave 1 differential oracle & disk/async verification (Families 1 & 2)
import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "wave1");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath("dyna_mmapds_w1");

m.test("BloomFilter: zero false negatives, merge, disk persist + verify + readOnly", async (t) => {
    const dirA = new fs.Path(tmpBase + "/bloom_a");
    const dirB = new fs.Path(tmpBase + "/bloom_b");
    try {
        const a = new mmapds.BloomFilter({ bits: 1 << 18, hashes: 5, seed: 42n, path: dirA, partitionSize: 65536 });
        const b = new mmapds.BloomFilter({ bits: 1 << 18, hashes: 5, seed: 42n, path: dirB, partitionSize: 65536 });
        const keysA = [];
        const keysB = [];
        for (let i = 0; i < 2000; i++) {
            keysA.push("a_key_" + i);
            keysB.push("b_key_" + i);
        }
        await a.addMany(keysA);
        await b.addMany(keysB);
        t.ok(a.setBits > 0 && b.setBits > 0);
        t.eq(a.seed, 42n);

        // Zero false negatives on own keys
        const hitA = await a.mayContainMany(keysA);
        for (let i = 0; i < hitA.length; i++) t.eq(hitA[i], 1);

        // Merge B into A
        await a.merge(b);
        const hitB = await a.mayContainMany(keysB);
        for (let i = 0; i < hitB.length; i++) t.eq(hitB[i], 1);

        // Low false-positive rate on disjoint keys
        let fps = 0;
        for (let i = 0; i < 1000; i++) {
            if (a.mayContain("absent_key_" + i)) fps++;
        }
        t.ok(fps < 50, "expected low FPR, got " + fps);

        await a.persist();
        t.eq(await a.verify(), true);
        a.close();
        b.close();

        if (isDisk) {
            const ro = mmapds.BloomFilter.open({ path: dirA, readOnly: true, preload: true });
            t.eq(await ro.verify(), true);
            t.eq(ro.mayContain("a_key_1234"), true);
            t.eq(ro.mayContain("b_key_1999"), true);
            t.throws(() => ro.add("nope"));
            ro.close();
        }
    } finally {
        try { fs.rm(dirA, { recursive: true, force: true }); } catch (_) {}
        try { fs.rm(dirB, { recursive: true, force: true }); } catch (_) {}
    }
});

m.test("CountMinSketch: frequency upper-bound, merge, persist + verify", async (t) => {
    const dir = new fs.Path(tmpBase + "/cms");
    try {
        const a = new mmapds.CountMinSketch({ width: 4096, depth: 5, seed: 7n, path: dir, partitionSize: 65536 });
        const b = new mmapds.CountMinSketch({ width: 4096, depth: 5, seed: 7n });
        await a.addMany(["alpha", "beta", "gamma"], [10, 25, 100]);
        await b.addMany(["alpha", "delta"], [5, 40]);
        a.add("alpha", 2);
        await a.merge(b);
        t.eq(a.totalCount, 182);
        const est = await a.countMany(["alpha", "beta", "gamma", "delta"]);
        t.ok(est[0] >= 17 && est[0] <= 20);
        t.ok(est[1] >= 25 && est[2] >= 100 && est[3] >= 40);

        await a.persist();
        t.eq(await a.verify(), true);
        a.close();
        b.close();

        if (isDisk) {
            const ro = mmapds.CountMinSketch.open({ path: dir, readOnly: true });
            t.eq(ro.totalCount, 182);
            t.ok(ro.count("gamma") >= 100);
            ro.close();
        }
    } finally {
        try { fs.rm(dir, { recursive: true, force: true }); } catch (_) {}
    }
});

m.test("HyperLogLog: cardinality accuracy, SIMD merge, O(1) reopen count", async (t) => {
    const dir = new fs.Path(tmpBase + "/hll");
    try {
        const a = new mmapds.HyperLogLog({ precision: 14, seed: 99n, path: dir });
        const b = new mmapds.HyperLogLog({ precision: 14, seed: 99n });
        const kA = [];
        const kB = [];
        for (let i = 0; i < 5000; i++) kA.push("u_" + i);
        for (let i = 2500; i < 7500; i++) kB.push("u_" + i);
        await a.addMany(kA);
        await b.addMany(kB);
        const estA = a.count();
        t.ok(Math.abs(estA - 5000) / 5000 < 0.05, "HLL estA=" + estA);
        await a.merge(b);
        const estAB = a.count();
        t.ok(Math.abs(estAB - 7500) / 7500 < 0.05, "HLL estAB=" + estAB);
        await a.persist();
        t.eq(await a.verify(), true);
        a.close();
        b.close();

        if (isDisk) {
            const ro = mmapds.HyperLogLog.open({ path: dir, readOnly: true });
            t.eq(ro.count(), estAB);
            t.eq(await ro.verify(), true);
            ro.close();
        }
    } finally {
        try { fs.rm(dir, { recursive: true, force: true }); } catch (_) {}
    }
});

m.test("CuckooFilter: add, mayContain, delete, batch ops, persist + verify", async (t) => {
    const dir = new fs.Path(tmpBase + "/cuckoo");
    try {
        const cf = new mmapds.CuckooFilter({ capacity: 4096, seed: 123n, path: dir, partitionSize: 65536 });
        const keys = [];
        for (let i = 0; i < 2000; i++) keys.push("ck_" + i);
        const added = await cf.addMany(keys);
        t.eq(added, 2000);
        t.eq(cf.size, 2000);
        const hits = await cf.mayContainMany(keys);
        for (let i = 0; i < hits.length; i++) t.eq(hits[i], 1);

        const delKeys = keys.slice(0, 1000);
        const removed = await cf.deleteMany(delKeys);
        t.eq(removed, 1000);
        t.eq(cf.size, 1000);
        t.eq(cf.mayContain("ck_1500"), true);

        await cf.persist();
        t.eq(await cf.verify(), true);
        cf.close();

        if (isDisk) {
            const ro = mmapds.CuckooFilter.open({ path: dir, readOnly: true });
            t.eq(ro.size, 1000);
            t.eq(ro.mayContain("ck_1999"), true);
            ro.close();
        }
    } finally {
        try { fs.rm(dir, { recursive: true, force: true }); } catch (_) {}
    }
});

m.test("BitSet: differential oracle, sparse partitions, bitops, scan, compact", async (t) => {
    const dir = new fs.Path(tmpBase + "/bitset");
    try {
        const refA = new Set();
        const refB = new Set();
        const toSorted = (s) => [...s].sort((x, y) => x - y);
        const nextSetRef = (s, q) => {
            let best = -1;
            for (const x of s) if (x >= q && (best < 0 || x < best)) best = x;
            return best;
        };
        const a = new mmapds.BitSet({ size: 0, path: dir, partitionSize: 65536 });
        const b = new mmapds.BitSet();

        // Set sparse bits across multiple 131,072-bit partitions
        const idxA = [0, 7, 63, 64, 1000, 131071, 131072, 500000, 1048575, 2000000];
        const idxB = [7, 64, 999, 131072, 500000, 3000000];
        for (const x of idxA) { refA.add(x); a.set(x); }
        for (const x of idxB) { refB.add(x); b.set(x); }
        t.eq(a.count, refA.size);
        t.eq(a.toArray().join(","), toSorted(refA).join(","));

        // Verify sparse nextSet parity
        for (const q of [0, 1, 8, 65, 1001, 131073, 500001, 2000001])
            t.eq(a.nextSet(q), nextSetRef(refA, q));

        // OR / XOR / AND parity
        for (const x of refB) refA.add(x);
        await a.or(b);
        t.eq(a.toArray().join(","), toSorted(refA).join(","));

        for (const x of refB) {
            if (refA.has(x)) refA.delete(x);
            else refA.add(x);
        }
        await a.xor(b);
        t.eq(a.toArray().join(","), toSorted(refA).join(","));

        // Paginated scan
        const scanned = [];
        let cursor = undefined;
        for (;;) {
            const pg = await a.scan(0, 4000000, { after: cursor, limit: 3 });
            scanned.push(...pg.items);
            if (pg.done) break;
            cursor = pg.nextCursor;
        }
        t.eq(scanned.join(","), toSorted(refA).join(","));

        await a.compact();
        await a.persist();
        t.eq(await a.verify(), true);
        a.close();
        b.close();

        if (isDisk) {
            const ro = mmapds.BitSet.open({ path: dir, readOnly: true });
            t.eq(ro.count, refA.size);
            t.eq(ro.toArray().join(","), toSorted(refA).join(","));
            ro.close();
        }
    } finally {
        try { fs.rm(dir, { recursive: true, force: true }); } catch (_) {}
    }
});

m.test("Fenwick: 2-level blocked differential oracle", async (t) => {
    const dir = new fs.Path(tmpBase + "/fenwick");
    try {
        const N = 6000;
        const init = new Float64Array(N);
        for (let i = 0; i < N; i++) init[i] = (i % 17) + 1;
        const arr = Float64Array.from(init);
        const prefixRef = (idx) => { let s = 0; for (let i = 0; i <= idx; i++) s += arr[i]; return s; };
        const lbRef = (target) => { let s = 0; for (let i = 0; i < N; i++) { s += arr[i]; if (s >= target) return i; } return N; };
        const ubRef = (target) => { let s = 0; for (let i = 0; i < N; i++) { s += arr[i]; if (s > target) return i; } return N; };
        const f = mmapds.Fenwick.from({ values: init, path: dir, partitionSize: 65536 });
        t.eq(f.size, N);

        const upIdx = new Uint32Array([0, 511, 2047, 2048, 4095, 5999]);
        const upDel = new Float64Array([10, 20, 30, 40, 50, 60]);
        for (let i = 0; i < upIdx.length; i++) arr[upIdx[i]] += upDel[i];
        await f.updateMany(upIdx, upDel);

        const qIdx = new Uint32Array([0, 100, 2047, 2048, 4096, 5999]);
        const fps = await f.prefixSumMany(qIdx);
        for (let i = 0; i < qIdx.length; i++) t.eq(fps[i], prefixRef(qIdx[i]));

        const lo = new Uint32Array([0, 500, 2040, 4000]);
        const hi = new Uint32Array([10, 2500, 4100, 5999]);
        const frq = await f.rangeQueryMany(lo, hi);
        for (let i = 0; i < lo.length; i++) {
            let s = 0;
            for (let k = lo[i]; k <= hi[i]; k++) s += arr[k];
            t.eq(frq[i], s);
        }

        for (const target of [0, 1, 500, 10000, 35000, 9999999]) {
            t.eq(f.lowerBound(target), lbRef(target));
            t.eq(f.upperBound(target), ubRef(target));
        }

        await f.persist();
        t.eq(await f.verify(), true);
        f.close();

        if (isDisk) {
            const ro = mmapds.Fenwick.open({ path: dir, readOnly: true });
            t.eq(ro.prefixSum(5999), prefixRef(5999));
            ro.close();
        }
    } finally {
        try { fs.rm(dir, { recursive: true, force: true }); } catch (_) {}
    }
});

m.test("SegTree: 8-ary differential oracle (sum, min, max, NaN, -0)", async (t) => {
    const dir = new fs.Path(tmpBase + "/segtree");
    try {
        const N = 5000;
        const init = new Float64Array(N);
        for (let i = 0; i < N; i++) init[i] = ((i * 73) % 1000) - 500;
        for (const op of ["sum", "min", "max"]) {
            const p = new fs.Path(tmpBase + "/segtree_" + op);
            const arr = Float64Array.from(init);
            const rqRef = (l, r) => {
                if (op === "sum") { let s = 0; for (let i = l; i <= r; i++) s += arr[i]; return s; }
                if (op === "min") { let m = Infinity; for (let i = l; i <= r; i++) if (arr[i] < m) m = arr[i]; return m; }
                let m = -Infinity; for (let i = l; i <= r; i++) if (arr[i] > m) m = arr[i]; return m;
            };
            const s = mmapds.SegTree.from({ values: init, op, path: p, partitionSize: 65536 });
            t.eq(s.size, N);
            t.eq(s.op, op);

            const uIdx = new Uint32Array([0, 7, 8, 63, 64, 512, 2048, 4999]);
            const uVal = new Float64Array([-999, 777, 0, -0, 1234, -4321, 42, 9999]);
            for (let i = 0; i < uIdx.length; i++) arr[uIdx[i]] = uVal[i];
            await s.updateMany(uIdx, uVal);

            const lo = new Uint32Array([0, 1, 7, 8, 50, 2000, 4990, 0]);
            const hi = new Uint32Array([0, 7, 9, 64, 600, 4500, 4999, 4999]);
            const srq = await s.rangeQueryMany(lo, hi);
            for (let i = 0; i < lo.length; i++) t.eq(srq[i], rqRef(lo[i], hi[i]));

            await s.persist();
            t.eq(await s.verify(), true);
            s.close();

            if (isDisk) {
                const ro = mmapds.SegTree.open({ path: p, readOnly: true });
                t.eq(ro.rangeQuery(0, N - 1), rqRef(0, N - 1));
                ro.close();
            }
            try { fs.rm(p, { recursive: true, force: true }); } catch (_) {}
        }
    } finally {
        try { fs.rm(dir, { recursive: true, force: true }); } catch (_) {}
    }
});

m.test("UnionFind: 4B negative-size differential oracle + readOnly non-mutating find", async (t) => {
    const dir = new fs.Path(tmpBase + "/uf");
    try {
        const N = 10000;
        const par = Int32Array.from({ length: N }, (_, i) => i);
        const sz = Int32Array.from({ length: N }, () => 1);
        let cnt = N;
        const findRef = (x) => { while (par[x] !== x) { par[x] = par[par[x]]; x = par[x]; } return x; };
        const unionRef = (x, y) => {
            let rx = findRef(x), ry = findRef(y);
            if (rx === ry) return 0;
            if (sz[rx] < sz[ry]) { const tmp = rx; rx = ry; ry = tmp; }
            par[ry] = rx; sz[rx] += sz[ry]; cnt--; return 1;
        };
        const u = new mmapds.UnionFind({ size: N, path: dir, partitionSize: 65536 });
        const xs = new Uint32Array(5000);
        const ys = new Uint32Array(5000);
        let rm = 0;
        for (let i = 0; i < 5000; i++) {
            xs[i] = (i * 13) % N;
            ys[i] = (i * 29 + 7) % N;
            rm += unionRef(xs[i], ys[i]);
        }
        const um = await u.unionMany(xs, ys);
        t.eq(um, rm);
        t.eq(u.count, cnt);

        const uc = await u.connectedMany(xs, ys);
        for (let i = 0; i < 5000; i++) t.eq(uc[i], findRef(xs[i]) === findRef(ys[i]) ? 1 : 0);
        for (let i = 0; i < 200; i++) t.eq(u.setSize(i * 41), sz[findRef(i * 41)]);

        await u.persist();
        t.eq(await u.verify(), true);
        u.close();

        if (isDisk) {
            const ro = mmapds.UnionFind.open({ path: dir, readOnly: true });
            t.eq(ro.count, cnt);
            const roC = await ro.connectedMany(xs, ys);
            for (let i = 0; i < 5000; i++) t.eq(roC[i], findRef(xs[i]) === findRef(ys[i]) ? 1 : 0);
            t.throws(() => ro.union(0, 1));
            ro.close();
        }
    } finally {
        try { fs.removeAll(new fs.Path(tmpBase)); } catch (_) {}
    }
});

try {
    await m.run();
} finally {
    cleanup();
}
