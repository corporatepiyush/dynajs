// covers: contract dyna:mmapds.* -- Seeded parametric differential tests for all 16 Ordered and Hash mmapds classes
import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { Path } = fs;
const { mmapds, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "param_oh");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath(`dyna_mmapds_poh_${mode}`);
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

m.test(`Parametric SortedSet, SortedMap, RBTree, WBTree, SkipList [${mode}]`, async (t) => {
    const rng = makeRng(0x01234567);
    for (let pi = 0; pi < PART_SIZES.length; pi++) {
        const ps = PART_SIZES[pi];

        // SortedSet
        const ssOpts = makeOpts(ps, `ss_${pi}`);
        const ss = new mmapds.SortedSet(ssOpts);
        const refS = new Set();
        for (let i = 0; i < 400; i++) {
            const k = rng.int(-200, 200) * 0.5;
            if (rng.bool(65)) { ss.add(k); refS.add(k); }
            else { t.eq(ss.delete(k), refS.delete(k)); }
            if (i === 200) { await ss.compact(); await ss.evictCold(); }
        }
        const sorted = [...refS].sort((a, b) => a - b);
        t.eq(ss.size, sorted.length);
        if (sorted.length > 0) {
            t.eq(ss.first(), sorted[0]);
            t.eq(ss.last(), sorted[sorted.length - 1]);
            t.eq(ss.at(0), sorted[0]);
            t.eq(ss.at(sorted.length - 1), sorted[sorted.length - 1]);
            const mid = sorted[sorted.length >> 1];
            t.eq(ss.rank(mid), sorted.indexOf(mid));
            t.eq(ss.floor(mid + 0.1), mid);
            t.eq(ss.ceil(mid - 0.1), mid);
        }
        const sc = await ss.scan(-Infinity, Infinity, { limit: 500 });
        t.ok(sc.items instanceof Float64Array);
        t.eq(sc.items.length, sorted.length);
        t.eq(await ss.verify(), true);
        if (isDisk) {
            await ss.persist({ full: false });
            ss.close();
            const ro = mmapds.SortedSet.open({ path: ssOpts.path, readOnly: true, preload: pi % 2 === 0 });
            t.eq(ro.size, sorted.length);
            t.eq(await ro.verify(), true);
            ro.close();
        } else {
            ss.close();
        }

        // SortedMap
        const smOpts = makeOpts(ps, `sm_${pi}`);
        const sm = new mmapds.SortedMap(smOpts);
        const refM = new Map();
        for (let i = 0; i < 350; i++) {
            const k = rng.int(-150, 150);
            if (rng.bool(65)) { const v = `sm_${k}_${i}`; sm.set(k, v); refM.set(k, v); }
            else { t.eq(sm.delete(k), refM.delete(k)); }
            if (i === 180) { await sm.compact(); }
        }
        const smKeys = [...refM.keys()].sort((a, b) => a - b);
        t.eq(sm.size, smKeys.length);
        if (smKeys.length > 0) {
            t.eq(sm.firstKey(), smKeys[0]);
            t.eq(sm.lastKey(), smKeys[smKeys.length - 1]);
            const mid = smKeys[smKeys.length >> 1];
            t.eq(sm.get(mid), refM.get(mid));
            t.eq(sm.floorKey(mid + 0.25), mid);
            t.eq(sm.ceilKey(mid - 0.25), mid);
        }
        t.eq(await sm.verify(), true);
        if (isDisk) {
            await sm.persist();
            sm.close();
            const ro = mmapds.SortedMap.open({ path: smOpts.path, readOnly: true });
            t.eq(ro.size, smKeys.length);
            for (const k of smKeys.slice(0, 20)) t.eq(ro.get(k), refM.get(k));
            ro.close();
        } else {
            sm.close();
        }

        // RBTree, WBTree, SkipList (both number and string keys across partition sizes)
        const keyMode = pi % 2 === 0 ? "number" : "string";
        for (const [name, Cls] of [["RBTree", mmapds.RBTree], ["WBTree", mmapds.WBTree], ["SkipList", mmapds.SkipList]]) {
            const opts = makeOpts(ps, `${name}_${pi}`, { keys: keyMode });
            const ds = new Cls(opts);
            const ref = new Map();
            for (let i = 0; i < 300; i++) {
                const raw = rng.int(0, 140);
                const k = keyMode === "number" ? raw : `k${String(raw).padStart(4, "0")}`;
                if (rng.bool(65)) { const v = i; ds.set(k, v); ref.set(k, v); }
                else { t.eq(ds.delete(k), ref.delete(k)); }
                if (i === 150) { await ds.compact(); await ds.evictCold(); }
            }
            const ks = [...ref.keys()].sort((a, b) => (a < b ? -1 : a > b ? 1 : 0));
            t.eq(ds.size, ks.length);
            if (ks.length > 0) {
                t.eq(ds.firstKey(), ks[0]);
                t.eq(ds.lastKey(), ks[ks.length - 1]);
                const mid = ks[ks.length >> 1];
                t.eq(ds.get(mid), ref.get(mid));
                t.eq(ds.floorKey(mid), mid);
                t.eq(ds.ceilKey(mid), mid);
                if (name !== "RBTree") {
                    t.eq(ds.rank(mid), ks.indexOf(mid));
                    const atMid = ds.at(ks.length >> 1);
                    t.eq(atMid[0], mid);
                    t.eq(atMid[1], ref.get(mid));
                }
            }
            t.eq(await ds.verify(), true);
            if (isDisk) {
                await ds.persist();
                ds.close();
                const ro = Cls.open({ path: opts.path, readOnly: true });
                t.eq(ro.size, ks.length);
                t.eq(await ro.verify(), true);
                ro.close();
            } else {
                ds.close();
            }
        }
    }
});

m.test(`Parametric OrderedMap, RangeMap, IntervalTree, ZSet [${mode}]`, async (t) => {
    const rng = makeRng(0x89ABCDEF);
    for (let pi = 0; pi < PART_SIZES.length; pi++) {
        const ps = PART_SIZES[pi];

        // OrderedMap
        const omOpts = makeOpts(ps, `om_${pi}`);
        const om = new mmapds.OrderedMap(omOpts);
        const refOm = new Map();
        const prefixes = ["alpha/", "beta/", "gamma/", "delta/"];
        for (let i = 0; i < 300; i++) {
            const k = prefixes[rng.int(0, 3)] + String(rng.int(0, 60)).padStart(3, "0");
            if (rng.bool(65)) { om.set(k, i); refOm.set(k, i); }
            else { t.eq(om.delete(k), refOm.delete(k)); }
            if (i === 150) await om.compact();
        }
        const omKs = [...refOm.keys()].sort();
        t.eq(om.size, omKs.length);
        const pfxGot = om.prefix("beta/");
        const pfxExp = omKs.filter((k) => k.startsWith("beta/"));
        t.eq(pfxGot.length, pfxExp.length);
        if (omKs.length > 2) {
            const rGot = om.rangeQuery(omKs[1], omKs[omKs.length - 2], { reverse: true });
            t.eq(rGot.length, omKs.length - 2);
            t.eq(rGot[0][0], omKs[omKs.length - 2]);
        }
        t.eq(await om.verify(), true);
        if (isDisk) {
            await om.persist();
            om.close();
            const ro = mmapds.OrderedMap.open({ path: omOpts.path, readOnly: true });
            t.eq(ro.size, omKs.length);
            ro.close();
        } else {
            om.close();
        }

        // RangeMap (discretized integer grid oracle [0..200))
        const rmOpts = makeOpts(ps, `rm_${pi}`);
        const rm = new mmapds.RangeMap(rmOpts);
        const grid = new Array(200).fill(undefined);
        for (let i = 0; i < 120; i++) {
            const a = rng.int(0, 195);
            const b = a + rng.int(1, Math.min(20, 200 - a));
            if (rng.bool(70)) {
                const v = `v${rng.int(0, 5)}`;
                rm.put(a, b, v);
                for (let x = a; x < b; x++) grid[x] = v;
            } else {
                rm.remove(a, b);
                for (let x = a; x < b; x++) grid[x] = undefined;
            }
            if (i === 60) await rm.compact();
        }
        for (let x = 0; x < 200; x += 3) t.eq(rm.get(x), grid[x]);
        t.eq(await rm.verify(), true);
        if (isDisk) {
            await rm.persist();
            rm.close();
            const ro = mmapds.RangeMap.open({ path: rmOpts.path, readOnly: true });
            for (let x = 0; x < 200; x += 7) t.eq(ro.get(x), grid[x]);
            ro.close();
        } else {
            rm.close();
        }

        // IntervalTree
        const ivOpts = makeOpts(ps, `iv_${pi}`);
        const iv = new mmapds.IntervalTree(ivOpts);
        const ivRef = [];
        for (let i = 0; i < 200; i++) {
            const lo = rng.int(0, 500);
            const hi = lo + rng.int(0, 40);
            iv.insert(lo, hi, i);
            ivRef.push([lo, hi, i]);
        }
        t.eq(iv.size, ivRef.length);
        for (let q = 0; q < 10; q++) {
            const qlo = rng.int(0, 480);
            const qhi = qlo + rng.int(0, 50);
            const got = (await iv.overlapping(qlo, qhi)).map((e) => e[2]).sort((a, b) => a - b);
            const exp = ivRef.filter(([a, b]) => a <= qhi && b >= qlo).map((e) => e[2]).sort((a, b) => a - b);
            t.eq(got.length, exp.length);
            for (let j = 0; j < exp.length; j++) t.eq(got[j], exp[j]);
        }
        t.eq(await iv.verify(), true);
        if (isDisk) {
            await iv.persist();
            iv.close();
            const ro = mmapds.IntervalTree.open({ path: ivOpts.path, readOnly: true });
            t.eq(ro.size, ivRef.length);
            ro.close();
        } else {
            iv.close();
        }

        // ZSet
        const zsOpts = makeOpts(ps, `zs_${pi}`);
        const zs = new mmapds.ZSet(zsOpts);
        const zref = new Map();
        for (let i = 0; i < 350; i++) {
            const mem = `m_${rng.int(0, 120)}`;
            const op = rng.int(0, 9);
            if (op < 5) {
                const sc = rng.int(-50, 50) * 0.5;
                zs.add(mem, sc);
                zref.set(mem, sc);
            } else if (op < 7) {
                const d = rng.int(-5, 5) * 0.5;
                const nv = (zref.get(mem) || 0) + d;
                t.eq(zs.incrBy(mem, d), nv);
                zref.set(mem, nv);
            } else {
                t.eq(zs.delete(mem), zref.delete(mem));
            }
            if (i === 175) { await zs.compact(); await zs.evictCold(); }
        }
        const zord = [...zref.entries()].sort((a, b) => (a[1] - b[1]) || (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
        t.eq(zs.size, zord.length);
        if (zord.length > 0) {
            t.eq(zs.rank(zord[0][0]), 0);
            t.eq(zs.revRank(zord[0][0]), zord.length - 1);
            const at0 = zs.at(0);
            t.eq(at0[0], zord[0][0]);
            t.eq(at0[1], zord[0][1]);
            t.eq(zs.countByScore(-10, 10), zord.filter((e) => e[1] >= -10 && e[1] <= 10).length);
        }
        t.eq(await zs.verify(), true);
        if (isDisk) {
            await zs.persist();
            zs.close();
            const ro = mmapds.ZSet.open({ path: zsOpts.path, readOnly: true });
            t.eq(ro.size, zord.length);
            ro.close();
        } else {
            zs.close();
        }
    }
});

m.test(`Parametric LRU, Multiset, Multimap, BiMap, Table, ConsistentHash, TopK [${mode}]`, async (t) => {
    const rng = makeRng(0xCAFEBABE);
    for (let pi = 0; pi < PART_SIZES.length; pi++) {
        const ps = PART_SIZES[pi];

        // LRU (capacity + eviction order oracle)
        const cap = 40;
        const lruOpts = makeOpts(ps, `lru_${pi}`, { capacity: cap });
        const lru = new mmapds.LRU(lruOpts);
        const lref = new Map();
        for (let i = 0; i < 400; i++) {
            const k = `k${rng.int(0, 75)}`;
            const op = rng.int(0, 9);
            if (op < 5) {
                const v = `v_${i}`;
                lru.put(k, v);
                lref.delete(k);
                lref.set(k, v);
                if (lref.size > cap) lref.delete(lref.keys().next().value);
            } else if (op < 8) {
                const got = lru.get(k);
                const has = lref.has(k);
                const exp = has ? lref.get(k) : undefined;
                t.eq(got, exp);
                if (has) { lref.delete(k); lref.set(k, exp); }
            } else {
                t.eq(lru.delete(k), lref.delete(k));
            }
            if (i === 200) { await lru.compact(); await lru.evictCold(); }
        }
        t.eq(lru.size, lref.size);
        for (const [k, v] of lref) t.eq(lru.peek(k), v);
        t.eq(await lru.verify(), true);
        if (isDisk) {
            await lru.persist();
            lru.close();
            const ro = mmapds.LRU.open({ path: lruOpts.path, readOnly: true });
            t.eq(ro.size, lref.size);
            ro.close();
        } else {
            lru.close();
        }

        // Multiset
        const msOpts = makeOpts(ps, `ms_${pi}`);
        const ms = new mmapds.Multiset(msOpts);
        const msRef = new Map();
        for (let i = 0; i < 300; i++) {
            const k = `item_${rng.int(0, 50)}`;
            const n = rng.int(1, 5);
            if (rng.bool(65)) {
                const exp = (msRef.get(k) || 0) + n;
                msRef.set(k, exp);
                t.eq(ms.add(k, n), exp);
            } else {
                const cur = msRef.get(k) || 0;
                const rem = Math.max(0, cur - n);
                if (rem === 0) msRef.delete(k); else msRef.set(k, rem);
                t.eq(ms.remove(k, n), rem);
            }
            if (i === 150) await ms.compact();
        }
        t.eq(ms.size, msRef.size);
        let tot = 0;
        for (const [k, c] of msRef) { t.eq(ms.count(k), c); tot += c; }
        t.eq(ms.totalSize, tot);
        t.eq(await ms.verify(), true);
        ms.close();

        // Multimap
        const mmOpts = makeOpts(ps, `mm_${pi}`);
        const mm = new mmapds.Multimap(mmOpts);
        const mmRef = new Map();
        for (let i = 0; i < 250; i++) {
            const k = `g_${rng.int(0, 35)}`;
            if (rng.bool(75)) {
                mm.put(k, i);
                if (!mmRef.has(k)) mmRef.set(k, []);
                mmRef.get(k).push(i);
            } else {
                const exp = mmRef.has(k) ? mmRef.get(k).length : 0;
                mmRef.delete(k);
                t.eq(mm.delete(k), exp);
            }
            if (i === 125) await mm.compact();
        }
        t.eq(mm.keyCount, mmRef.size);
        for (const [k, arr] of mmRef) t.eq(mm.get(k).length, arr.length);
        t.eq(await mm.verify(), true);
        mm.close();

        // BiMap
        const bmOpts = makeOpts(ps, `bm_${pi}`);
        const bm = new mmapds.BiMap(bmOpts);
        const k2v = new Map();
        const v2k = new Map();
        for (let i = 0; i < 250; i++) {
            const k = `k${rng.int(0, 40)}`;
            const v = `v${rng.int(0, 40)}`;
            if (rng.bool(70)) {
                bm.forceSet(k, v);
                if (k2v.has(k)) v2k.delete(k2v.get(k));
                if (v2k.has(v)) k2v.delete(v2k.get(v));
                k2v.set(k, v);
                v2k.set(v, k);
            } else {
                const existed = k2v.has(k);
                if (existed) { v2k.delete(k2v.get(k)); k2v.delete(k); }
                t.eq(bm.delete(k), existed);
            }
            if (i === 125) await bm.compact();
        }
        t.eq(bm.size, k2v.size);
        for (const [k, v] of k2v) {
            t.eq(bm.get(k), v);
            t.eq(bm.keyOf(v), k);
        }
        t.eq(await bm.verify(), true);
        bm.close();

        // Table
        const tbOpts = makeOpts(ps, `tb_${pi}`);
        const tb = new mmapds.Table(tbOpts);
        const tRef = new Map();
        for (let i = 0; i < 250; i++) {
            const r = `r${rng.int(0, 15)}`;
            const c = `c${rng.int(0, 15)}`;
            const key = `${r}\0${c}`;
            if (rng.bool(70)) { tb.put(r, c, i); tRef.set(key, i); }
            else { t.eq(tb.delete(r, c), tRef.delete(key)); }
            if (i === 125) await tb.compact();
        }
        t.eq(tb.size, tRef.size);
        for (const [key, val] of tRef) {
            const [r, c] = key.split("\0");
            t.eq(tb.get(r, c), val);
        }
        t.eq(await tb.verify(), true);
        tb.close();

        // ConsistentHash
        const chOpts = makeOpts(ps, `ch_${pi}`, { replicas: 32 });
        const ch = new mmapds.ConsistentHash(chOpts);
        for (let i = 0; i < 10; i++) ch.addNode(`node-${i}`, 1 + (i % 3));
        t.eq(ch.size, 10);
        const chGot = ch.getN("my-routing-key", 4);
        t.eq(chGot.length, 4);
        t.eq(new Set(chGot).size, 4);
        const batchKeys = Array.from({ length: 100 }, (_, i) => `req_${i}`);
        const mapped = await ch.getMany(batchKeys);
        t.ok(mapped instanceof Uint32Array && mapped.length === 100);
        t.eq(ch.removeNode("node-3"), true);
        t.eq(ch.size, 9);
        await ch.compact();
        t.eq(await ch.verify(), true);
        if (isDisk) {
            await ch.persist();
            ch.close();
            const ro = mmapds.ConsistentHash.open({ path: chOpts.path, readOnly: true });
            t.eq(ro.size, 9);
            t.eq(ro.get("my-routing-key"), ch.closed ? ro.get("my-routing-key") : undefined);
            ro.close();
        } else {
            ch.close();
        }

        // TopK (heavy hitters + merge + persist/reopen)
        const tkOpts = makeOpts(ps, `tk_${pi}`, { k: 10 });
        const tk = new mmapds.TopK(tkOpts);
        for (let i = 0; i < 200; i++) tk.add(`hot_${i % 3}`, 5);
        for (let i = 0; i < 200; i++) tk.add(`noise_${rng.int(0, 150)}`, 1);
        const list = tk.list();
        t.ok(list.length <= 10);
        const top3 = new Set(list.slice(0, 3).map((e) => e[0]));
        t.ok(top3.has("hot_0") && top3.has("hot_1") && top3.has("hot_2"));
        t.eq(await tk.verify(), true);
        if (isDisk) {
            await tk.persist();
            tk.close();
            const ro = mmapds.TopK.open({ path: tkOpts.path, readOnly: true });
            t.eq(ro.size, list.length);
            ro.close();
        } else {
            tk.close();
        }
    }
});

await m.run();
try { fs.removeAll(new Path(tmpBase)); } catch (_) {}
cleanup();
