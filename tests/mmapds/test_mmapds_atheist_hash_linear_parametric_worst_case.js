// covers: contract dyna:mmapds.* -- atheist fuzz for LRU, Multiset, Multimap, BiMap, Table, ZSet,
// Deque, RingBuffer, List, Heap, MinMaxHeap, IndexedHeap, and Interner.
// Atheist differential fuzzing for all 13 hash/cache/linear/heap/interner structures across
// partition sizes, >RAM budgets, extreme values, NUL/UTF-8/chunked blobs, compact/reopen/readOnly.
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as rawMmapds from "dyna:mmapds";
import * as F from "dyna:file";
import { initMmapdsMode } from "./mode_helper.js";

const { Path } = F;
const { mmapds: M, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "atheist_hash_linear");

const t = suite(`mmapds-atheist-hash-linear (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-mds-ath-hl-${mode}-`);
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
        pick(arr) { return arr[this.int(arr.length)]; },
    };
}

function chmodRecursive(root, dirMode, fileMode) {
    const ents = F.readDir(root);
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..") continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) {
            chmodRecursive(full, dirMode, fileMode);
            F.chmod(full, dirMode);
        } else {
            F.chmod(full, fileMode);
        }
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

const enc = new TextEncoder();
function cmpUtf8(a, b) {
    const ba = enc.encode(a), bb = enc.encode(b);
    const n = Math.min(ba.length, bb.length);
    for (let i = 0; i < n; i++) if (ba[i] !== bb[i]) return ba[i] - bb[i];
    return ba.length - bb.length;
}

const ADV_STRS = [
    "", "\0", "a\0b", "a\0c", "0123456789abcd", "0123456789abcde", "🚀🔥",
    "long_key_" + "z".repeat(120), "blob_key_" + "k".repeat(2000),
];
const ADV_VALS = [
    null, true, false, 0, -42, 3.5, 1e200, "", "\0", "short_14_bytes",
    "over_14_bytes_str", new Uint8Array([0, 9, 255]), { k: [1, 2, "x"] }, "Z".repeat(18000),
];

function valEq(a, b) {
    if (Object.is(a, b)) return true;
    if (a === 0 && b === 0) return true;
    if (a instanceof Uint8Array && b instanceof Uint8Array) {
        if (a.length !== b.length) return false;
        for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
        return true;
    }
    if (a && b && typeof a === "object" && typeof b === "object") return JSON.stringify(a) === JSON.stringify(b);
    return false;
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
// 1. LRU differential oracle (capacity + maxSize + peek + rentries + delete + clear)
// ---------------------------------------------------------------------------
t.test("LRU atheist differential oracle across capacities, mixed key types, and maxSize", async (a) => {
    const rng = makeRng(0xCAFE0001);
    const ops = sanScale(600, 200);

    for (const [cap, ps] of [[1, 65536], [7, 65536], [64, 65536], [128, 131072]]) {
        const opts = diskOpt("lru", ps, { capacity: cap, maxResidentBytes: 131072 });
        let lru = new rawMmapds.LRU(opts);
        // JS Map preserves insertion order: oldest = first key, newest = last key
        const oracle = new Map();
        const keyPool = [
            ...ADV_STRS.slice(0, 7),
            ...Array.from({ length: cap * 2 + 10 }, (_, i) => (i % 5 === 0 ? i : (i % 5 === 1 ? BigInt(i) + (1n << 55n) : `lk_${i}`))),
        ];

        for (let step = 0; step < ops; step++) {
            const k = rng.pick(keyPool);
            const r = rng.int(100);
            if (r < 45) {
                const v = (step % 23 === 0) ? rng.pick(ADV_VALS) : `lv_${step}`;
                lru.set(k, v);
                if (oracle.has(k)) oracle.delete(k);
                oracle.set(k, v);
                while (oracle.size > cap) oracle.delete(oracle.keys().next().value);
            } else if (r < 75) {
                const got = lru.get(k);
                if (oracle.has(k)) {
                    const v = oracle.get(k);
                    oracle.delete(k);
                    oracle.set(k, v);
                    a.ok(valEq(got, v), `lru cap=${cap} get hit`);
                } else {
                    a.eq(got, undefined, `lru cap=${cap} get miss`);
                }
            } else if (r < 85) {
                const got = lru.peek(k);
                a.ok(valEq(got, oracle.has(k) ? oracle.get(k) : undefined), `lru cap=${cap} peek`);
            } else {
                const exp = oracle.delete(k);
                a.eq(lru.delete(k), exp, `lru cap=${cap} delete`);
            }
            if (step === Math.floor(ops / 2)) {
                await lru.compact();
                await lru.evictCold();
            }
        }

        const verifyLru = async (inst, tag) => {
            a.eq(inst.size, oracle.size, `${tag}: size`);
            // LRU entries() is MRU -> LRU; JS Map is LRU -> MRU
            const expMru = Array.from(oracle.entries()).reverse();
            const gotEnts = inst.entries();
            const gotRev = inst.rentries();
            a.eq(gotEnts.length, expMru.length, `${tag}: entries len`);
            a.eq(gotRev.length, expMru.length, `${tag}: rentries len`);
            for (let i = 0; i < expMru.length; i++) {
                a.eq(gotEnts[i][0], expMru[i][0], `${tag}: mru key[${i}]`);
                a.ok(valEq(gotEnts[i][1], expMru[i][1]), `${tag}: mru val[${i}]`);
                a.eq(gotRev[i][0], expMru[expMru.length - 1 - i][0], `${tag}: lru key[${i}]`);
            }
        };

        await verifyLru(lru, `lru-cap=${cap}-ps=${ps}`);
        if (isDisk) {
            await lru.persist();
            lru.close();
            lru = await reopenRo(rawMmapds.LRU, opts, verifyLru, a, `lru-cap=${cap}`);
        }
        lru.close();
    }

    // maxSize byte-weight eviction invariant
    const wLru = new M.LRU({ capacity: 100, maxSize: 50, partitionSize: 65536 });
    for (let i = 0; i < 40; i++) {
        wLru.set(`w${i}`, i, { size: 10 });
        a.ok(wLru.calculatedSize <= 50, `weighted lru calcSize <= 50 (got ${wLru.calculatedSize})`);
    }
    a.eq(wLru.size, 5, "weighted lru retains exactly 5 items of size 10");
    wLru.close();
});

// ---------------------------------------------------------------------------
// 2. Multiset + Multimap + BiMap + Table differential oracle
// ---------------------------------------------------------------------------
t.test("Multiset + Multimap + BiMap + Table atheist differential oracle", async (a) => {
    const rng = makeRng(0xCAFE0002);
    const ops = sanScale(500, 160);

    for (const ps of [65536, 131072]) {
        const msOpts = diskOpt("ms", ps);
        const mmOpts = diskOpt("mm", ps);
        const bmOpts = diskOpt("bm", ps);
        const tbOpts = diskOpt("tb", ps);
        let ms = new rawMmapds.Multiset(msOpts);
        let mm = new rawMmapds.Multimap(mmOpts);
        let bm = new rawMmapds.BiMap(bmOpts);
        let tb = new rawMmapds.Table(tbOpts);

        const msM = new Map();
        const mmM = new Map();
        const bmKV = new Map(), bmVK = new Map();
        const tbM = new Map();
        const keys = [...ADV_STRS, ...Array.from({ length: 80 }, (_, i) => `k_${i}`)];
        const cols = ["", "\0c", "c0", "c1", "c2", "c3", "c4", "🚀"];

        for (let i = 0; i < ops; i++) {
            const k = rng.pick(keys);
            const r = rng.int(100);
            // Multiset
            if (r < 55) {
                const n = 1 + rng.int(5);
                const exp = (msM.get(k) || 0) + n;
                msM.set(k, exp);
                a.eq(ms.add(k, n), exp, `ms.add`);
            } else if (r < 80) {
                const n = 1 + rng.int(4);
                const cur = msM.get(k) || 0;
                const exp = Math.max(0, cur - n);
                if (exp === 0) msM.delete(k); else msM.set(k, exp);
                a.eq(ms.remove(k, n), exp, `ms.remove`);
            } else if (r < 90) {
                const nc = rng.int(4);
                if (nc === 0) msM.delete(k); else msM.set(k, nc);
                ms.setCount(k, nc);
            } else {
                a.eq(ms.delete(k), msM.delete(k), `ms.delete`);
            }

            // Multimap
            if (r < 60) {
                const v = (i % 19 === 0) ? rng.pick(ADV_VALS) : `mv_${i}`;
                mm.put(k, v);
                if (!mmM.has(k)) mmM.set(k, []);
                mmM.get(k).push(v);
            } else if (r < 85 && mmM.has(k) && mmM.get(k).length > 0) {
                const arr = mmM.get(k);
                const idx = rng.int(arr.length);
                const exp = arr.splice(idx, 1)[0];
                if (arr.length === 0) mmM.delete(k);
                a.ok(valEq(mm.removeAt(k, idx), exp), `mm.removeAt`);
            } else {
                const exp = mmM.has(k) ? mmM.get(k).length : 0;
                mmM.delete(k);
                a.eq(mm.delete(k), exp, `mm.delete`);
            }

            // BiMap
            const bv = rng.pick(keys);
            if (r < 40) {
                const conflict = bmVK.has(bv) && bmVK.get(bv) !== k;
                if (conflict) {
                    let threw = false;
                    try { bm.set(k, bv); } catch (_) { threw = true; }
                    a.eq(threw, true, `bm.set value conflict must throw`);
                } else {
                    if (bmKV.has(k)) bmVK.delete(bmKV.get(k));
                    bmKV.set(k, bv);
                    bmVK.set(bv, k);
                    bm.set(k, bv);
                }
            } else if (r < 70) {
                if (bmKV.has(k)) bmVK.delete(bmKV.get(k));
                if (bmVK.has(bv)) bmKV.delete(bmVK.get(bv));
                bmKV.set(k, bv);
                bmVK.set(bv, k);
                bm.forceSet(k, bv);
            } else if (r < 85) {
                const had = bmKV.has(k);
                if (had) { bmVK.delete(bmKV.get(k)); bmKV.delete(k); }
                a.eq(bm.delete(k), had, `bm.delete`);
            } else {
                const had = bmVK.has(bv);
                if (had) { bmKV.delete(bmVK.get(bv)); bmVK.delete(bv); }
                a.eq(bm.deleteValue(bv), had, `bm.deleteValue`);
            }

            // Table
            const row = keys[rng.int(Math.min(20, keys.length))];
            const col = rng.pick(cols);
            const tk = JSON.stringify([row, col]);
            if (r < 68) {
                const v = (i % 23 === 0) ? rng.pick(ADV_VALS) : i;
                tb.put(row, col, v);
                tbM.set(tk, [row, col, v]);
            } else {
                a.eq(tb.delete(row, col), tbM.delete(tk), `tb.delete`);
            }
        }

        const verifyAll = async (msI, mmI, bmI, tbI, tag) => {
            a.eq(msI.size, msM.size, `${tag}: ms.size`);
            let expTot = 0;
            for (const [k, c] of msM) { expTot += c; a.eq(msI.count(k), c, `${tag}: ms.count`); }
            a.eq(msI.totalSize, expTot, `${tag}: ms.totalSize`);

            a.eq(mmI.keyCount, mmM.size, `${tag}: mm.keyCount`);
            let mmTot = 0;
            for (const [k, arr] of mmM) {
                mmTot += arr.length;
                const got = mmI.get(k);
                a.eq(got.length, arr.length, `${tag}: mm.get len`);
                for (let j = 0; j < arr.length; j++) a.ok(valEq(got[j], arr[j]), `${tag}: mm.get[${j}]`);
            }
            a.eq(mmI.size, mmTot, `${tag}: mm.size`);

            a.eq(bmI.size, bmKV.size, `${tag}: bm.size`);
            for (const [k, v] of bmKV) {
                a.eq(bmI.get(k), v, `${tag}: bm.get`);
                a.eq(bmI.keyOf(v), k, `${tag}: bm.keyOf`);
            }

            a.eq(tbI.size, tbM.size, `${tag}: tb.size`);
            for (const [, [r0, c0, v0]] of tbM) {
                a.ok(valEq(tbI.get(r0, c0), v0), `${tag}: tb.get`);
            }
            for (const c0 of cols) {
                const expCol = Array.from(tbM.values()).filter(([, c]) => c === c0);
                a.eq(tbI.column(c0).length, expCol.length, `${tag}: tb.column(${c0}) len`);
            }
        };

        await ms.compact(); await mm.compact(); await bm.compact(); await tb.compact();
        await verifyAll(ms, mm, bm, tb, `ps=${ps}`);
        if (isDisk) {
            await ms.persist(); await mm.persist(); await bm.persist(); await tb.persist();
            ms.close(); mm.close(); bm.close(); tb.close();
            ms = await reopenRo(rawMmapds.Multiset, msOpts, async (inst, l) => a.eq(inst.size, msM.size, l), a, `ms-${ps}`);
            mm = await reopenRo(rawMmapds.Multimap, mmOpts, async (inst, l) => a.eq(inst.keyCount, mmM.size, l), a, `mm-${ps}`);
            bm = await reopenRo(rawMmapds.BiMap, bmOpts, async (inst, l) => a.eq(inst.size, bmKV.size, l), a, `bm-${ps}`);
            tb = await reopenRo(rawMmapds.Table, tbOpts, async (inst, l) => a.eq(inst.size, tbM.size, l), a, `tb-${ps}`);
            await verifyAll(ms, mm, bm, tb, `ps=${ps}:reopen`);
        }
        ms.close(); mm.close(); bm.close(); tb.close();
    }
});

// ---------------------------------------------------------------------------
// 3. ZSet differential oracle (ties, incrBy, rank/revRank, rangeByScore, popMin/Max)
// ---------------------------------------------------------------------------
t.test("ZSet atheist differential oracle (ties, extreme scores, removeRange, popMin/Max)", async (a) => {
    const rng = makeRng(0xCAFE0003);
    const ops = sanScale(500, 160);
    const scores = [-1e200, -100, -1, -0, 0, 0.5, 1, 1, 1, 2, 100, 1e200];

    for (const ps of [65536, 131072]) {
        const opts = diskOpt("zset", ps, { maxResidentBytes: 131072 });
        let zs = new rawMmapds.ZSet(opts);
        const map = new Map();
        const mems = [...ADV_STRS, ...Array.from({ length: 120 }, (_, i) => `m_${String(i).padStart(3, "0")}`)];

        const sortedEntries = () => Array.from(map.entries()).sort((x, y) =>
            (x[1] !== y[1]) ? (x[1] - y[1]) : cmpUtf8(x[0], y[0])
        );

        for (let i = 0; i < ops; i++) {
            const m = rng.pick(mems);
            const r = rng.int(100);
            if (r < 55) {
                const sc = (r < 15) ? rng.pick(scores) : (rng.int(50) - 25);
                const isNew = !map.has(m);
                map.set(m, sc === 0 ? 0 : sc);
                a.eq(zs.add(m, sc), isNew, `zs ps=${ps} add`);
            } else if (r < 75) {
                const d = rng.int(11) - 5;
                const cur = map.has(m) ? map.get(m) : 0;
                if (Math.abs(cur) < 1e100) {
                    const ns = (cur + d) === 0 ? 0 : (cur + d);
                    map.set(m, ns);
                    a.eq(zs.incrBy(m, d), ns, `zs ps=${ps} incrBy`);
                }
            } else if (r < 90) {
                a.eq(zs.delete(m), map.delete(m), `zs ps=${ps} delete`);
            } else if (map.size > 0) {
                const se = sortedEntries();
                if (r < 95) {
                    const [ek, es] = se[0];
                    map.delete(ek);
                    const got = zs.popMin();
                    a.eq(got[0], ek, `zs popMin key`);
                    a.eq(got[1], es, `zs popMin score`);
                } else {
                    const [ek, es] = se[se.length - 1];
                    map.delete(ek);
                    const got = zs.popMax();
                    a.eq(got[0], ek, `zs popMax key`);
                    a.eq(got[1], es, `zs popMax score`);
                }
            }
            if (i === Math.floor(ops / 2)) {
                await zs.compact();
                await zs.evictCold();
            }
        }

        const verifyZs = async (inst, tag) => {
            const se = sortedEntries();
            a.eq(inst.size, se.length, `${tag}: size`);
            const gotAll = inst.entries();
            a.eq(gotAll.length, se.length, `${tag}: entries len`);
            for (let i = 0; i < se.length; i++) {
                a.eq(gotAll[i][0], se[i][0], `${tag}: entry key[${i}]`);
                a.eq(gotAll[i][1], se[i][1], `${tag}: entry score[${i}]`);
                if (i % 7 === 0) {
                    a.eq(inst.rank(se[i][0]), i, `${tag}: rank`);
                    a.eq(inst.revRank(se[i][0]), se.length - 1 - i, `${tag}: revRank`);
                    a.eq(inst.score(se[i][0]), se[i][1], `${tag}: score`);
                    a.eq(inst.at(i)[0], se[i][0], `${tag}: at`);
                }
            }
            const rbs = inst.rangeByScore(-10, 10, { offset: 2, limit: 15, reverse: true });
            const expRbs = se.filter(([, s]) => s >= -10 && s <= 10).reverse().slice(2, 17);
            a.eq(rbs.length, expRbs.length, `${tag}: rangeByScore len`);
            for (let i = 0; i < expRbs.length; i++) a.eq(rbs[i][0], expRbs[i][0], `${tag}: rbs[${i}]`);
            a.eq(inst.countByScore(-10, 10), se.filter(([, s]) => s >= -10 && s <= 10).length, `${tag}: countByScore`);
        };

        await verifyZs(zs, `zs-ps=${ps}`);
        if (isDisk) {
            await zs.persist();
            zs.close();
            zs = await reopenRo(rawMmapds.ZSet, opts, verifyZs, a, `zs-${ps}`);
        }
        // removeRangeByScore + removeRangeByRank
        const expRemScore = Array.from(map.entries()).filter(([, s]) => s >= -5 && s <= 5);
        for (const [k] of expRemScore) map.delete(k);
        a.eq(zs.removeRangeByScore(-5, 5), expRemScore.length, `zs removeRangeByScore`);
        const se2 = sortedEntries();
        if (se2.length >= 6) {
            for (let i = 1; i <= 4; i++) map.delete(se2[i][0]);
            a.eq(zs.removeRangeByRank(1, 4), 4, `zs removeRangeByRank`);
        }
        await zs.compact();
        await verifyZs(zs, `zs-ps=${ps}:after-remRange`);
        zs.close();
    }
});

// ---------------------------------------------------------------------------
// 4. Deque + RingBuffer + List differential oracle (cross-partition growth, rotate, reverse)
// ---------------------------------------------------------------------------
t.test("Deque + RingBuffer + List atheist differential oracle", async (a) => {
    const rng = makeRng(0xCAFE0004);
    const ops = sanScale(1600, 500); // crosses 16 KiB partitionSize (1024 dval_t / part)!

    for (const ps of [65536, 131072]) {
        const dqOpts = diskOpt("dq", ps);
        const lsOpts = diskOpt("ls", ps);
        let dq = new rawMmapds.Deque(dqOpts);
        let ls = new rawMmapds.List(lsOpts);
        const arr = [];

        for (let i = 0; i < ops; i++) {
            const r = rng.int(100);
            if (r < 35) {
                const v = (i % 41 === 0) ? rng.pick(ADV_VALS) : i;
                dq.pushBack(v); ls.pushBack(v); arr.push(v);
            } else if (r < 65) {
                const v = (i % 43 === 0) ? rng.pick(ADV_VALS) : -i;
                dq.pushFront(v); ls.pushFront(v); arr.unshift(v);
            } else if (r < 78) {
                const exp = arr.shift();
                a.ok(valEq(dq.popFront(), exp), `dq popFront`);
                a.ok(valEq(ls.popFront(), exp), `ls popFront`);
            } else if (r < 90) {
                const exp = arr.pop();
                a.ok(valEq(dq.popBack(), exp), `dq popBack`);
                a.ok(valEq(ls.popBack(), exp), `ls popBack`);
            } else if (r < 95 && arr.length > 0) {
                const k = rng.int(21) - 10;
                dq.rotate(k);
                // rotate(k): positive rotates right by k, negative rotates left by -k
                const n = arr.length;
                const shift = ((k % n) + n) % n;
                if (shift > 0) {
                    const tail = arr.splice(n - shift, shift);
                    arr.unshift(...tail);
                }
                // Sync ls with arr by rebuilding or reverse test separately
                ls.clear();
                ls.pushBackMany(arr);
            } else {
                ls.reverse();
                arr.reverse();
                dq.clear();
                dq.pushBackMany(arr);
            }
        }

        const checkSeq = async (inst, tag) => {
            a.eq(inst.length, arr.length, `${tag}: len`);
            const got = inst.toArray();
            a.eq(got.length, arr.length, `${tag}: toArray len`);
            for (let i = 0; i < arr.length; i++) {
                if (!valEq(got[i], arr[i])) a.fail(`${tag}: mismatch at ${i}`);
            }
        };
        await dq.compact(); await ls.compact();
        await checkSeq(dq, `dq-${ps}`);
        await checkSeq(ls, `ls-${ps}`);
        if (isDisk) {
            await dq.persist(); await ls.persist();
            dq.close(); ls.close();
            dq = await reopenRo(rawMmapds.Deque, dqOpts, checkSeq, a, `dq-${ps}`);
            ls = await reopenRo(rawMmapds.List, lsOpts, checkSeq, a, `ls-${ps}`);
        }
        dq.close(); ls.close();
    }

    // RingBuffer wraparound overwrite across odd & multi-partition capacities
    for (const cap of [1, 2, 7, 1024, 1100]) {
        const rb = new M.RingBuffer({ capacity: cap, partitionSize: 65536 });
        const exp = [];
        const total = Math.min(cap * 2 + 15, sanScale(2400, 1200));
        for (let i = 0; i < total; i++) {
            const v = (i % 37 === 0) ? `r_${i}_str_over_14b` : i;
            rb.push(v);
            exp.push(v);
            if (exp.length > cap) exp.shift();
            if (i % 19 === 0 && exp.length > 0) {
                a.ok(valEq(rb.shift(), exp.shift()), `ring cap=${cap} shift`);
            }
        }
        const got = rb.toArray();
        a.eq(got.length, exp.length, `ring cap=${cap} len`);
        for (let i = 0; i < exp.length; i++) a.ok(valEq(got[i], exp[i]), `ring cap=${cap}[${i}]`);
        a.eq(await rb.verify(), true, `ring cap=${cap} verify`);
        rb.close();
    }
});

// ---------------------------------------------------------------------------
// 5. Heap + MinMaxHeap + IndexedHeap + Interner differential oracle
// ---------------------------------------------------------------------------
t.test("Heap + MinMaxHeap + IndexedHeap + Interner atheist differential oracle", async (a) => {
    const rng = makeRng(0xCAFE0005);
    const N = sanScale(1400, 450); // crosses 16 KiB partition (1024 dval_t / 512 mmh)!

    for (const ps of [65536, 131072]) {
        // Heap (min-heap)
        const hp = new M.Heap({ partitionSize: ps });
        const hArr = [];
        for (let i = 0; i < N; i++) {
            const r = rng.int(100);
            const v = (rng.int(2000) - 1000) * 0.5;
            if (r < 60) {
                hp.push(v); hArr.push(v);
            } else if (r < 80 && hArr.length > 0) {
                hArr.sort((x, y) => x - y);
                a.eq(hp.pop(), hArr.shift(), `heap ps=${ps} pop`);
            } else if (r < 90) {
                hArr.push(v);
                hArr.sort((x, y) => x - y);
                a.eq(hp.pushPop(v), hArr.shift(), `heap ps=${ps} pushPop`);
            } else if (hArr.length > 0) {
                hArr.sort((x, y) => x - y);
                const exp = hArr.shift();
                hArr.push(v);
                a.eq(hp.replace(v), exp, `heap ps=${ps} replace`);
            }
        }
        hArr.sort((x, y) => x - y);
        const top15 = await hp.topN(15);
        a.eq(top15.length, Math.min(15, hArr.length), `heap topN len`);
        for (let i = 0; i < top15.length; i++) a.eq(top15[i], hArr[i], `heap topN[${i}]`);
        const sortedAll = await hp.toSortedArray();
        a.eq(sortedAll.length, hArr.length, `heap toSortedArray len`);
        for (let i = 0; i < sortedAll.length; i++) a.eq(sortedAll[i], hArr[i], `heap sorted[${i}]`);
        hp.close();

        // MinMaxHeap
        const mmh = new M.MinMaxHeap({ partitionSize: ps });
        const mArr = [];
        for (let i = 0; i < N; i++) {
            const r = rng.int(100);
            if (r < 62) {
                const p = (rng.int(500) - 250) * 0.25;
                mmh.push(p, p);
                mArr.push(p);
            } else if (r < 81 && mArr.length > 0) {
                mArr.sort((x, y) => x - y);
                const exp = mArr.shift();
                a.eq(mmh.peekMinPriority(), exp, `mmh peekMin`);
                a.eq(mmh.popMin(), exp, `mmh popMin`);
            } else if (mArr.length > 0) {
                mArr.sort((x, y) => x - y);
                const exp = mArr.pop();
                a.eq(mmh.peekMaxPriority(), exp, `mmh peekMax`);
                a.eq(mmh.popMax(), exp, `mmh popMax`);
            }
        }
        mArr.sort((x, y) => x - y);
        const mmSorted = await mmh.toSortedArray();
        a.eq(mmSorted.length, mArr.length, `mmh sorted len`);
        for (let i = 0; i < mArr.length; i++) a.eq(mmSorted[i], mArr[i], `mmh sorted[${i}]`);
        mmh.close();

        // IndexedHeap (both min and max!)
        for (const isMax of [false, true]) {
            const ih = new M.IndexedHeap({ max: isMax, partitionSize: ps });
            const iMap = new Map();
            for (let i = 0; i < Math.floor(N / 2); i++) {
                const id = rng.int(300);
                const pr = (rng.int(1000) - 500) * 0.5;
                const r = rng.int(100);
                if (r < 65) {
                    ih.push(id, pr);
                    iMap.set(id, pr);
                } else if (r < 80) {
                    a.eq(ih.delete(id), iMap.delete(id), `ih max=${isMax} del`);
                } else if (iMap.size > 0) {
                    const best = Array.from(iMap.entries()).sort((x, y) =>
                        isMax ? (y[1] - x[1]) : (x[1] - y[1])
                    )[0];
                    const [gid, gpr] = ih.popEntry();
                    a.eq(gpr, best[1], `ih max=${isMax} popEntry prio`);
                    a.eq(iMap.get(gid), gpr, `ih max=${isMax} popEntry id valid`);
                    iMap.delete(gid);
                }
            }
            a.eq(ih.size, iMap.size, `ih max=${isMax} size`);
            for (const [id, pr] of iMap) a.eq(ih.priority(id), pr, `ih prio(${id})`);
            const until = ih.popUntil(0, 20);
            for (const id of until) {
                const p0 = iMap.get(id);
                a.ok(isMax ? p0 >= 0 : p0 <= 0, `ih popUntil bound`);
                iMap.delete(id);
            }
            a.eq(ih.size, iMap.size, `ih size after popUntil`);
            a.eq(await ih.verify(), true, `ih verify`);
            ih.close();
        }

        // Interner (id stability across persist/open + NUL/emoji/oversized strings)
        const inOpts = diskOpt("intern", ps);
        let intern = new rawMmapds.Interner(inOpts);
        const s2id = new Map();
        const id2s = new Map();
        const strs = [...ADV_STRS, ...Array.from({ length: 300 }, (_, i) => `sym_${i}_${i % 11 === 0 ? "x".repeat(40) : "s"}`)];
        for (const s of strs) {
            const id = intern.intern(s);
            if (s2id.has(s)) {
                a.eq(id, s2id.get(s), `intern dup id`);
            } else {
                s2id.set(s, id);
                id2s.set(id, s);
            }
        }
        const batchIds = await intern.internMany(strs);
        for (let i = 0; i < strs.length; i++) a.eq(batchIds[i], s2id.get(strs[i]), `internMany[${i}]`);
        const verifyIn = async (inst, tag) => {
            a.eq(inst.size, s2id.size, `${tag}: size`);
            for (const [s, id] of s2id) {
                a.eq(inst.lookup(s), id, `${tag}: lookup`);
                a.eq(inst.get(id), s, `${tag}: get`);
            }
        };
        await verifyIn(intern, `intern-${ps}`);
        if (isDisk) {
            await intern.persist();
            intern.close();
            intern = await reopenRo(rawMmapds.Interner, inOpts, verifyIn, a, `intern-${ps}`);
        }
        intern.close();
    }
});

await t.run();
