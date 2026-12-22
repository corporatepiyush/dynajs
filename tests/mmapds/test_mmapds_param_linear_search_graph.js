// covers: contract dyna:mmapds.* -- Seeded parametric differential tests for all 26 Linear, Heap, Search, Spatial, Graph, Flat, and Sketch mmapds classes
import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { Path } = fs;
const { mmapds, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "param_lsg");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath(`dyna_mmapds_plsg_${mode}`);
fs.makeDir(new Path(tmpBase), { recursive: true });
let seq = 0;
const mkDir = (tag) => new Path(`${tmpBase}/${tag}_${++seq}`);

function makeRng(seed) {
    let s = seed >>> 0;
    return {
        u32() {
            s ^= s << 13;
            s ^= s >>> 17;
            s ^= s << 5;
            return s >>> 0;
        },
        int(lo, hi) { return lo + (this.u32() % (hi - lo + 1)); },
        bool(pct = 50) { return (this.u32() % 100) < pct; },
    };
}

const PART_SIZES = [65536, 131072, 262144];
function makeOpts(ps, tag, extra = {}) {
    const o = { partitionSize: ps, maxResidentBytes: ps * 2, ...extra };
    if (isDisk) o.path = mkDir(tag);
    return o;
}

m.test(`Parametric Deque, RingBuffer, List, Heap, MinMaxHeap, IndexedHeap [${mode}]`, async (t) => {
    const rng = makeRng(0x11223344);
    for (let pi = 0; pi < PART_SIZES.length; pi++) {
        const ps = PART_SIZES[pi];

        // Deque
        const dqOpts = makeOpts(ps, `dq_${pi}`);
        const dq = new mmapds.Deque(dqOpts);
        const dqRef = [];
        for (let i = 0; i < 400; i++) {
            const op = rng.int(0, 5);
            if (op === 0) { dq.pushBack(i); dqRef.push(i); }
            else if (op === 1) { dq.pushFront(i); dqRef.unshift(i); }
            else if (op === 2) { t.eq(dq.popBack(), dqRef.pop()); }
            else if (op === 3) { t.eq(dq.popFront(), dqRef.shift()); }
            else if (op === 4 && dqRef.length > 1) {
                const k = rng.int(-5, 5);
                dq.rotate(k);
                const n = dqRef.length;
                const sh = ((k % n) + n) % n;
                if (sh > 0) {
                    const tail = dqRef.splice(n - sh, sh);
                    dqRef.unshift(...tail);
                }
            } else if (dqRef.length > 0) {
                const idx = rng.int(0, dqRef.length - 1);
                t.eq(dq.get(idx), dqRef[idx]);
            }
            if (i === 200) { await dq.compact(); await dq.evictCold(); }
        }
        t.eq(dq.length, dqRef.length);
        const dqArr = dq.toArray();
        for (let i = 0; i < dqRef.length; i++) t.eq(dqArr[i], dqRef[i]);
        t.eq(await dq.verify(), true);
        dq.close();

        // RingBuffer
        const rbCap = 32;
        const rbufOpts = makeOpts(ps, `rbuf_${pi}`, { capacity: rbCap });
        const rbuf = new mmapds.RingBuffer(rbufOpts);
        const rRef = [];
        for (let i = 0; i < 200; i++) {
            const op = rng.int(0, 4);
            if (op < 3) {
                rbuf.push(i);
                if (rRef.length === rbCap) rRef.shift();
                rRef.push(i);
            } else if (op === 3) {
                t.eq(rbuf.shift(), rRef.shift());
            } else {
                t.eq(rbuf.pop(), rRef.pop());
            }
        }
        t.eq(rbuf.length, rRef.length);
        const rArr = rbuf.toArray();
        for (let i = 0; i < rRef.length; i++) t.eq(rArr[i], rRef[i]);
        t.eq(await rbuf.verify(), true);
        rbuf.close();

        // List
        const lsOpts = makeOpts(ps, `ls_${pi}`);
        const ls = new mmapds.List(lsOpts);
        const lsRef = [];
        for (let i = 0; i < 250; i++) {
            const op = rng.int(0, 4);
            if (op === 0) { ls.pushBack(i); lsRef.push(i); }
            else if (op === 1) { ls.pushFront(i); lsRef.unshift(i); }
            else if (op === 2) { t.eq(ls.popBack(), lsRef.pop()); }
            else if (op === 3) { t.eq(ls.popFront(), lsRef.shift()); }
            else { ls.reverse(); lsRef.reverse(); }
            if (i === 125) await ls.compact();
        }
        t.eq(ls.length, lsRef.length);
        const lsArr = ls.toArray();
        for (let i = 0; i < lsRef.length; i++) t.eq(lsArr[i], lsRef[i]);
        t.eq(await ls.verify(), true);
        ls.close();

        // Heap (min-heap + pushMany TypedArray + toSortedArray)
        const hpOpts = makeOpts(ps, `hp_${pi}`);
        const hp = new mmapds.Heap(hpOpts);
        const hpRef = [];
        const batch = new Float64Array(120);
        for (let i = 0; i < 120; i++) { batch[i] = rng.int(-500, 500); hpRef.push(batch[i]); }
        await hp.pushMany(batch);
        for (let i = 0; i < 100; i++) {
            if (rng.bool(60)) {
                const v = rng.int(-500, 500);
                hp.push(v);
                hpRef.push(v);
            } else if (hpRef.length > 0) {
                hpRef.sort((a, b) => a - b);
                t.eq(hp.pop(), hpRef.shift());
            }
        }
        hpRef.sort((a, b) => a - b);
        const sortedHp = await hp.toSortedArray();
        t.eq(sortedHp.length, hpRef.length);
        for (let i = 0; i < hpRef.length; i++) t.eq(sortedHp[i], hpRef[i]);
        t.eq(await hp.verify(), true);
        hp.close();

        // MinMaxHeap
        const mmhOpts = makeOpts(ps, `mmh_${pi}`);
        const mmh = new mmapds.MinMaxHeap(mmhOpts);
        const mmhRef = [];
        for (let i = 0; i < 200; i++) {
            const p = rng.int(-200, 200);
            mmh.push(p, p);
            mmhRef.push(p);
        }
        mmhRef.sort((a, b) => a - b);
        for (let i = 0; i < 60; i++) {
            if (i % 2 === 0) t.eq(mmh.popMin(), mmhRef.shift());
            else t.eq(mmh.popMax(), mmhRef.pop());
        }
        t.eq(mmh.size, mmhRef.length);
        t.eq(await mmh.verify(), true);
        mmh.close();

        // IndexedHeap
        const ihOpts = makeOpts(ps, `ih_${pi}`);
        const ih = new mmapds.IndexedHeap(ihOpts);
        const ihRef = new Map();
        for (let i = 0; i < 120; i++) {
            const pr = rng.int(1, 1000);
            ih.push(i, pr);
            ihRef.set(i, pr);
        }
        const updIds = new Uint32Array([0, 10, 20, 30]);
        const updPrs = new Float64Array([1, 2, 3, 4]);
        await ih.updateMany(updIds, updPrs);
        for (let j = 0; j < updIds.length; j++) ihRef.set(updIds[j], updPrs[j]);
        for (let i = 0; i < 40; i++) {
            const [gotId, gotP] = ih.popEntry();
            let bestP = Infinity;
            for (const p of ihRef.values()) if (p < bestP) bestP = p;
            t.eq(gotP, bestP);
            t.eq(ihRef.get(gotId), gotP);
            ihRef.delete(gotId);
        }
        t.eq(ih.size, ihRef.size);
        t.eq(await ih.verify(), true);
        ih.close();
    }
});

m.test(`Parametric Trie, PatriciaTrie, Interner, InvertedIndex, SuffixArray, KDTree, BKDTree, RStarTree, RangeSet, XArray [${mode}]`, async (t) => {
    const rng = makeRng(0x55667788);
    for (let pi = 0; pi < PART_SIZES.length; pi++) {
        const ps = PART_SIZES[pi];

        // Trie
        const trOpts = makeOpts(ps, `tr_${pi}`);
        const tr = new mmapds.Trie(trOpts);
        const trRef = new Set();
        const words = ["app", "apple", "apply", "apt", "bat", "batch", "bath", "cat", "car", "card", "café", "🚀rocket"];
        for (let i = 0; i < 120; i++) {
            const w = words[rng.int(0, words.length - 1)] + (rng.bool(50) ? `_${rng.int(0, 15)}` : "");
            if (rng.bool(70)) { tr.insert(w); trRef.add(w); }
            else { t.eq(tr.delete(w), trRef.delete(w)); }
        }
        t.eq(tr.size, trRef.size);
        const appGot = (await tr.keysWithPrefix("app")).sort();
        const appExp = [...trRef].filter((w) => w.startsWith("app")).sort();
        t.eq(appGot.length, appExp.length);
        t.eq(await tr.verify(), true);
        tr.close();

        // PatriciaTrie (strings + CIDR)
        const ptOpts = makeOpts(ps, `pt_${pi}`);
        const pt = new mmapds.PatriciaTrie(ptOpts);
        const ptRef = new Map();
        for (let i = 0; i < 120; i++) {
            const k = `/api/v${rng.int(1, 3)}/svc_${rng.int(0, 25)}`;
            if (rng.bool(75)) { pt.set(k, i); ptRef.set(k, i); }
            else { t.eq(pt.delete(k), ptRef.delete(k)); }
        }
        t.eq(pt.size, ptRef.size);
        for (const [k, v] of ptRef) t.eq(pt.get(k), v);
        pt.addCIDR("10.0.0.0/8", "corp");
        pt.addCIDR("10.20.0.0/16", "sub");
        t.eq(pt.matchIP("10.20.1.5"), "sub");
        t.eq(pt.matchIP("10.30.1.5"), "corp");
        t.eq(await pt.verify(), true);
        pt.close();

        // Interner
        const inOpts = makeOpts(ps, `in_${pi}`);
        const intern = new mmapds.Interner(inOpts);
        const inRef = new Map();
        const batchS = [];
        for (let i = 0; i < 200; i++) batchS.push(`sym_${rng.int(0, 80)}`);
        const ids = await intern.internMany(batchS);
        t.ok(ids instanceof Uint32Array && ids.length === batchS.length);
        for (let i = 0; i < batchS.length; i++) {
            if (inRef.has(batchS[i])) t.eq(ids[i], inRef.get(batchS[i]));
            else inRef.set(batchS[i], ids[i]);
            t.eq(intern.get(ids[i]), batchS[i]);
        }
        t.eq(intern.size, inRef.size);
        t.eq(await intern.verify(), true);
        intern.close();

        // InvertedIndex
        const invOpts = makeOpts(ps, `inv_${pi}`);
        const inv = new mmapds.InvertedIndex(invOpts);
        const vocab = ["alpha", "beta", "gamma", "delta", "epsilon", "zeta", "omega"];
        const docTerms = new Map();
        for (let d = 1; d <= 80; d++) {
            const ts = [vocab[rng.int(0, 6)], vocab[rng.int(0, 6)], vocab[rng.int(0, 6)]];
            inv.add(d, ts.join(" "));
            docTerms.set(d, new Set(ts));
        }
        for (let d = 1; d <= 20; d++) {
            if (rng.bool(50)) { t.eq(inv.remove(d), true); docTerms.delete(d); }
        }
        t.eq(inv.size, docTerms.size);
        const hits = await inv.search("alpha beta", { mode: "and", limit: 100 });
        const expDocs = [...docTerms.entries()].filter(([, s]) => s.has("alpha") && s.has("beta")).map(([d]) => d).sort((a, b) => a - b);
        const gotDocs = hits.map((h) => h[0]).sort((a, b) => a - b);
        t.eq(gotDocs.length, expDocs.length);
        t.eq(await inv.verify(), true);
        inv.close();

        // SuffixArray
        const alpha = "abracadabra_banana_🚀_";
        let txt = "";
        for (let i = 0; i < 12; i++) txt += alpha;
        const saOpts = makeOpts(ps, `sa_${pi}`, { text: txt });
        const sa = new mmapds.SuffixArray(saOpts);
        for (const pat of ["abra", "banana", "🚀", "zzz"]) {
            const exp = [];
            for (let idx = txt.indexOf(pat); idx !== -1; idx = txt.indexOf(pat, idx + 1)) exp.push(idx);
            const got = await sa.find(pat);
            t.ok(got instanceof Uint32Array);
            t.eq(got.length, exp.length);
            t.eq(sa.count(pat), exp.length);
        }
        t.eq(await sa.verify(), true);
        sa.close();

        // KDTree
        const dims = 2 + (pi % 3);
        const pts = [];
        for (let i = 0; i < 150; i++) {
            const pt = [];
            for (let d = 0; d < dims; d++) pt.push(rng.int(-100, 100) * 0.25);
            pts.push(pt);
        }
        const kdOpts = makeOpts(ps, `kd_${pi}`, { points: pts });
        const kd = new mmapds.KDTree(kdOpts);
        for (let q = 0; q < 8; q++) {
            const qpt = Array.from({ length: dims }, () => rng.int(-100, 100) * 0.25);
            const nn = kd.nearest(qpt);
            const dist = (a, b) => Math.hypot(...a.map((v, k) => v - b[k]));
            let bestD = Infinity;
            for (const p of pts) { const d = dist(p, qpt); if (d < bestD) bestD = d; }
            t.ok(Math.abs(dist(pts[nn], qpt) - bestD) < 1e-9);
        }
        t.eq(await kd.verify(), true);
        kd.close();

        // BKDTree
        const bkdVals = new Float64Array(200);
        for (let i = 0; i < 200; i++) bkdVals[i] = rng.int(-100, 100);
        const bkdOpts = makeOpts(ps, `bkd_${pi}`, { values: bkdVals, dims: 2, type: "f64" });
        const bkd = new mmapds.BKDTree(bkdOpts);
        const rGot = await bkd.range([-40, -40], [40, 40]);
        t.ok(rGot instanceof Uint32Array);
        let rExp = 0;
        for (let i = 0; i < 100; i++) {
            if (bkdVals[i * 2] >= -40 && bkdVals[i * 2] <= 40 && bkdVals[i * 2 + 1] >= -40 && bkdVals[i * 2 + 1] <= 40) rExp++;
        }
        t.eq(rGot.length, rExp);
        t.eq(await bkd.verify(), true);
        bkd.close();

        // RStarTree
        const rstOpts = makeOpts(ps, `rst_${pi}`, { dims: 2 });
        const rst = new mmapds.RStarTree(rstOpts);
        const boxes = [];
        for (let i = 0; i < 160; i++) {
            const x = rng.int(0, 100), y = rng.int(0, 100);
            const b = { lo: [x, y], hi: [x + rng.int(1, 10), y + rng.int(1, 10)], id: i };
            boxes.push(b);
            rst.insert(b.lo, b.hi, b.id);
        }
        for (let i = 0; i < 40; i++) {
            const b = boxes.shift();
            t.eq(rst.remove(b.lo, b.hi, b.id), true);
        }
        await rst.compact();
        const rsGot = await rst.search([20, 20], [60, 60]);
        t.ok(rsGot instanceof Float64Array);
        const rsExp = boxes.filter((b) => b.lo[0] <= 60 && b.hi[0] >= 20 && b.lo[1] <= 60 && b.hi[1] >= 20).map((b) => b.id).sort((a, b) => a - b);
        const rsArr = Array.from(rsGot).sort((a, b) => a - b);
        t.eq(rsArr.length, rsExp.length);
        t.eq(await rst.verify(), true);
        rst.close();

        // RangeSet (integer grid oracle [0..200))
        const rsetOpts = makeOpts(ps, `rset_${pi}`);
        const rset = new mmapds.RangeSet(rsetOpts);
        const rgrid = new Uint8Array(200);
        for (let i = 0; i < 100; i++) {
            const a = rng.int(0, 190);
            const b = a + rng.int(1, Math.min(20, 200 - a));
            if (rng.bool(65)) { rset.add(a, b); for (let x = a; x < b; x++) rgrid[x] = 1; }
            else { rset.remove(a, b); for (let x = a; x < b; x++) rgrid[x] = 0; }
        }
        for (let x = 0; x < 200; x += 3) t.eq(rset.contains(x), rgrid[x] === 1);
        t.eq(await rset.verify(), true);
        rset.close();

        // XArray (sparse u64 + marks + eraseRange)
        const xaOpts = makeOpts(ps, `xa_${pi}`);
        const xa = new mmapds.XArray(xaOpts);
        const xRef = new Map();
        const xMark = new Set();
        for (let i = 0; i < 200; i++) {
            const idx = rng.int(0, 5000);
            if (rng.bool(70)) {
                xa.set(idx, `x_${i}`);
                xRef.set(idx, `x_${i}`);
                if (rng.bool(40)) { xa.mark(idx, 1, true); xMark.add(idx); }
            } else {
                t.eq(xa.delete(idx), xRef.delete(idx));
                xMark.delete(idx);
            }
            if (i === 100) await xa.compact();
        }
        t.eq(xa.size, xRef.size);
        const mkGot = await xa.findMarked(1, 0, 5000, 5000);
        t.ok(mkGot instanceof Float64Array);
        t.eq(mkGot.length, xMark.size);
        t.eq(await xa.verify(), true);
        xa.close();
    }
});

m.test(`Parametric Graph, CSRGraph, Fenwick, SegTree, UnionFind, BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter, TDigest [${mode}]`, async (t) => {
    const rng = makeRng(0xAABBCCDD);
    for (let pi = 0; pi < PART_SIZES.length; pi++) {
        const ps = PART_SIZES[pi];

        // Graph + CSRGraph
        const N = 40;
        const gOpts = makeOpts(ps, `gr_${pi}`, { directed: true, weighted: true });
        const gr = new mmapds.Graph(gOpts);
        const edges = [];
        for (let i = 0; i < N; i++) gr.addNode();
        for (let i = 0; i < 120; i++) {
            const u = rng.int(0, N - 1), v = rng.int(0, N - 1), w = rng.int(1, 20);
            if (u === v) continue;
            gr.addEdge(u, v, w, i % 4);
            edges.push([u, v, w]);
        }
        const bfs = await gr.bfs(0);
        t.ok(bfs instanceof Int32Array && bfs[0] === 0);
        const scc = await gr.stronglyConnectedComponents();
        t.ok(scc.count >= 1 && scc.labels.length === N);
        const csrOpts = makeOpts(ps, `csr_${pi}`, { nodes: N, edges, directed: true });
        const csr = new mmapds.CSRGraph(csrOpts);
        const cbfs = await csr.bfs(0);
        let cReach = 0;
        for (let i = 0; i < cbfs.length; i++) if (cbfs[i] >= 0) cReach++;
        t.eq(cReach, bfs.length);
        t.eq(await gr.verify(), true);
        t.eq(await csr.verify(), true);
        gr.close();
        csr.close();

        // Fenwick + SegTree
        const fn = 256;
        const fwOpts = makeOpts(ps, `fw_${pi}`, { size: fn });
        const fw = new mmapds.Fenwick(fwOpts);
        const stOpts = makeOpts(ps, `seg_${pi}`, { size: fn, op: "sum" });
        const seg = new mmapds.SegTree(stOpts);
        const arr = new Float64Array(fn);
        for (let i = 0; i < 300; i++) {
            const idx = rng.int(0, fn - 1);
            const delta = rng.int(-20, 20);
            fw.update(idx, delta);
            arr[idx] += delta;
            seg.update(idx, arr[idx]);
        }
        for (let q = 0; q < 15; q++) {
            const lo = rng.int(0, fn - 1);
            const hi = rng.int(lo, fn - 1);
            let sum = 0;
            for (let k = lo; k <= hi; k++) sum += arr[k];
            t.eq(fw.rangeQuery(lo, hi), sum);
            t.eq(seg.rangeQuery(lo, hi), sum);
        }
        t.eq(await fw.verify(), true);
        t.eq(await seg.verify(), true);
        fw.close();
        seg.close();

        // UnionFind
        const ufN = 200;
        const ufOpts = makeOpts(ps, `uf_${pi}`, { size: ufN });
        const uf = new mmapds.UnionFind(ufOpts);
        const comp = Array.from({ length: ufN }, (_, i) => i);
        for (let i = 0; i < 250; i++) {
            const a = rng.int(0, ufN - 1), b = rng.int(0, ufN - 1);
            const ca = comp[a], cb = comp[b];
            const merged = uf.union(a, b);
            t.eq(merged, ca !== cb);
            if (ca !== cb) for (let k = 0; k < ufN; k++) if (comp[k] === cb) comp[k] = ca;
        }
        for (let i = 0; i < 30; i++) {
            const a = rng.int(0, ufN - 1), b = rng.int(0, ufN - 1);
            t.eq(uf.connected(a, b), comp[a] === comp[b]);
        }
        t.eq(await uf.verify(), true);
        uf.close();

        // BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter, TDigest
        const bfA = new mmapds.BloomFilter(makeOpts(ps, `bfa_${pi}`, { bits: 16384, hashes: 5, seed: 7n }));
        const bfB = new mmapds.BloomFilter(makeOpts(ps, `bfb_${pi}`, { bits: 16384, hashes: 5, seed: 7n }));
        for (let i = 0; i < 100; i++) bfA.add(`a_${i}`);
        for (let i = 0; i < 100; i++) bfB.add(`b_${i}`);
        await bfA.merge(bfB);
        for (let i = 0; i < 100; i++) { t.eq(bfA.mayContain(`a_${i}`), true); t.eq(bfA.mayContain(`b_${i}`), true); }
        t.eq(await bfA.verify(), true);
        bfA.close();
        bfB.close();

        const cmsA = new mmapds.CountMinSketch(makeOpts(ps, `cmsa_${pi}`, { width: 256, depth: 4, seed: 9n }));
        const cmsB = new mmapds.CountMinSketch(makeOpts(ps, `cmsb_${pi}`, { width: 256, depth: 4, seed: 9n }));
        for (let i = 0; i < 50; i++) { cmsA.add(`k_${i}`, 3); cmsB.add(`k_${i}`, 2); }
        await cmsA.merge(cmsB);
        for (let i = 0; i < 50; i++) t.ok(cmsA.count(`k_${i}`) >= 5);
        t.eq(await cmsA.verify(), true);
        cmsA.close();
        cmsB.close();

        const hllA = new mmapds.HyperLogLog(makeOpts(ps, `hlla_${pi}`, { precision: 12, seed: 11n }));
        const hllB = new mmapds.HyperLogLog(makeOpts(ps, `hllb_${pi}`, { precision: 12, seed: 11n }));
        for (let i = 0; i < 500; i++) { hllA.add(`u_${i}`); hllB.add(`v_${i}`); }
        await hllA.merge(hllB);
        const est = hllA.count();
        t.ok(est > 850 && est < 1150);
        t.eq(await hllA.verify(), true);
        hllA.close();
        hllB.close();

        const cf = new mmapds.CuckooFilter(makeOpts(ps, `cf_${pi}`, { capacity: 2048, seed: 13n }));
        const cfKeys = [];
        for (let i = 0; i < 200; i++) { const k = `cf_${i}`; if (cf.add(k)) cfKeys.push(k); }
        for (const k of cfKeys) t.eq(cf.mayContain(k), true);
        for (const k of cfKeys.slice(0, 50)) t.eq(cf.delete(k), true);
        t.eq(await cf.verify(), true);
        cf.close();

        const td = new mmapds.TDigest(makeOpts(ps, `td_${pi}`, { compression: 100 }));
        for (let i = 1; i <= 1000; i++) td.add(i);
        const p50 = td.quantile(0.5);
        t.ok(p50 > 480 && p50 < 520);
        t.eq(await td.verify(), true);
        td.close();
    }
});

await m.run();
try { fs.removeAll(new Path(tmpBase)); } catch (_) {}
cleanup();
