// covers: contract dyna:mmapds.* -- atheist fuzz for BTree, SortedSet, SortedMap, RBTree, WBTree,
// SkipList, OrderedMap, RangeSet, RangeMap, IntervalTree, and XArray.
// Atheist model-based differential fuzzing across partition sizes, >RAM budgets, extreme values,
// inline/chunked blobs, compact/evictCold/verify/persist/reopen/readOnly(chmod 0555/0444), and GC.
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as rawMmapds from "dyna:mmapds";
import * as F from "dyna:file";
import { initMmapdsMode } from "./mode_helper.js";

const { Path } = F;
const { mmapds: M, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "atheist_ordered");

const t = suite(`mmapds-atheist-ordered (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-mds-ath-ord-${mode}-`);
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

const ADV_NUMS = [
    -1e200, -1e15, -Number.MAX_SAFE_INTEGER, -1000.5, -1, -1e-200, -Number.MIN_VALUE,
    -0, 0, Number.MIN_VALUE, 1e-200, 0.5, 1, 42, 1000.5, Number.MAX_SAFE_INTEGER, 1e15, 1e200,
    -Infinity, Infinity,
];

const ADV_STRS = [
    "", "\0", "\0\0", "a", "a\0b", "a\0c", "a\0", "0123456789abc", "0123456789abcd",
    "0123456789abcde", "0123456789abcdef", "🚀", "🚀\0🔥", "日本語キー", "\xff\xfe",
    "k".repeat(200), "L".repeat(2000),
];

const ADV_VALS = [
    null, true, false, 0, -0, 1, -42, 3.14159, 1e200, -1e-200,
    "", "\0", "inline_14bytes", "ref_string_over_14_bytes", "🎉\0utf8",
    new Uint8Array([0, 1, 255, 0, 42]),
    { nested: [1, "x", { ok: true }], empty: [] },
    "B".repeat(20000), // > 16 KiB partitionSize chunked blob!
];

function valEq(a, b) {
    if (Object.is(a, b)) return true;
    if (a === 0 && b === 0) return true; // -0 vs +0
    if (a instanceof Uint8Array && b instanceof Uint8Array) {
        if (a.length !== b.length) return false;
        for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
        return true;
    }
    if (a && b && typeof a === "object" && typeof b === "object") {
        return JSON.stringify(a) === JSON.stringify(b);
    }
    return false;
}

function normNum(x) { return x === 0 ? 0 : x; }

// Lexicographic UTF-8 byte comparison (matches C memcmp over UTF-8 bytes)
const enc = new TextEncoder();
function cmpUtf8(a, b) {
    const ba = enc.encode(a), bb = enc.encode(b);
    const n = Math.min(ba.length, bb.length);
    for (let i = 0; i < n; i++) {
        if (ba[i] !== bb[i]) return ba[i] - bb[i];
    }
    return ba.length - bb.length;
}

let seqPath = 0;
function diskOpt(tag, ps, mrb) {
    const o = { partitionSize: ps };
    if (mrb) o.maxResidentBytes = mrb;
    if (isDisk) o.path = new Path(`${tmpRoot}/${tag}_${seqPath++}`);
    return o;
}

async function reopenAndCheckRo(Cls, opts, checkFn, a, label) {
    if (!isDisk || !opts.path) return null;
    // Open RW, verify, close, then chmod 0555/0444 and open readOnly
    const rw = Cls.open({ path: opts.path, ...(opts.maxResidentBytes ? { maxResidentBytes: opts.maxResidentBytes } : {}) });
    a.eq(await rw.verify(), true, `${label}: reopen rw verify`);
    await checkFn(rw, `${label}:reopen-rw`);
    rw.close();

    const pStr = opts.path.toString();
    chmodRecursive(pStr, 0o555, 0o444);
    try {
        const ro = Cls.open({ path: opts.path, readOnly: true, ...(opts.maxResidentBytes ? { maxResidentBytes: opts.maxResidentBytes } : {}) });
        a.eq(await ro.verify(), true, `${label}: reopen ro verify`);
        await checkFn(ro, `${label}:reopen-ro`);
        ro.close();
    } finally {
        restorePermsRecursive(pStr);
    }
    return Cls.open({ path: opts.path, ...(opts.maxResidentBytes ? { maxResidentBytes: opts.maxResidentBytes } : {}) });
}

// ---------------------------------------------------------------------------
// 1. BTree + SortedSet + SortedMap differential fuzzing across partition sizes
// ---------------------------------------------------------------------------
t.test("BTree + SortedSet + SortedMap atheist differential matrix", async (a) => {
    const rng = makeRng(0xBEEF0001);
    const partSizes = [65536, 131072, 1048576];
    const opsPerWave = sanScale(600, 180);

    for (const ps of partSizes) {
        const mrb = ps === 65536 ? 131072 : undefined;
        const btOpts = diskOpt("bt", ps, mrb);
        const ssOpts = diskOpt("ss", ps, mrb);
        const smOpts = diskOpt("sm", ps, mrb);
        let bt = new rawMmapds.BTree(btOpts);
        let ss = new rawMmapds.SortedSet(ssOpts);
        let sm = new rawMmapds.SortedMap(smOpts);
        const map = new Map();

        const checkAll = async (btI, ssI, smI, tag) => {
            const sorted = Array.from(map.keys()).sort((x, y) => x - y);
            a.eq(btI.size, sorted.length, `${tag}: bt.size`);
            a.eq(ssI.size, sorted.length, `${tag}: ss.size`);
            a.eq(smI.size, sorted.length, `${tag}: sm.size`);
            if (sorted.length === 0) {
                a.eq(btI.first(), undefined, `${tag}: bt.first empty`);
                a.eq(btI.last(), undefined, `${tag}: bt.last empty`);
                a.eq(ssI.first(), undefined, `${tag}: ss.first empty`);
                a.eq(smI.firstKey(), undefined, `${tag}: sm.firstKey empty`);
            } else {
                a.eq(btI.first()[0], sorted[0], `${tag}: bt.first`);
                a.eq(btI.last()[0], sorted[sorted.length - 1], `${tag}: bt.last`);
                a.eq(ssI.first(), sorted[0], `${tag}: ss.first`);
                a.eq(ssI.last(), sorted[sorted.length - 1], `${tag}: ss.last`);
                a.eq(smI.firstKey(), sorted[0], `${tag}: sm.firstKey`);
                a.eq(smI.lastKey(), sorted[sorted.length - 1], `${tag}: sm.lastKey`);
            }
            for (let i = 0; i < sorted.length; i += Math.max(1, Math.floor(sorted.length / 40))) {
                const k = sorted[i];
                const v = map.get(k);
                a.ok(valEq(btI.get(k), v), `${tag}: bt.get(${k})`);
                a.eq(btI.has(k), true, `${tag}: bt.has(${k})`);
                a.eq(btI.rank(k), i, `${tag}: bt.rank(${k})`);
                a.eq(btI.at(i)[0], k, `${tag}: bt.at(${i})`);
                a.eq(ssI.has(k), true, `${tag}: ss.has(${k})`);
                a.eq(ssI.rank(k), i, `${tag}: ss.rank(${k})`);
                a.eq(ssI.at(i), k, `${tag}: ss.at(${i})`);
                a.ok(valEq(smI.get(k), v), `${tag}: sm.get(${k})`);
            }
            // Test floor / ceil / rangeQuery / scan / getMany
            const probes = sorted.length > 0
                ? [sorted[0] - 1, sorted[0], sorted[Math.floor(sorted.length / 2)], sorted[sorted.length - 1] + 1, 0, -0.5, 1e100]
                : [0, -1, 1];
            for (const q of probes) {
                let fl = undefined, cl = undefined;
                for (const k of sorted) {
                    if (k <= q) fl = k;
                    if (cl === undefined && k >= q) cl = k;
                }
                a.eq(ssI.floor(q), fl, `${tag}: ss.floor(${q})`);
                a.eq(ssI.ceil(q), cl, `${tag}: ss.ceil(${q})`);
                a.eq(smI.floorKey(q), fl, `${tag}: sm.floorKey(${q})`);
                a.eq(smI.ceilKey(q), cl, `${tag}: sm.ceilKey(${q})`);
            }
            const gm = await btI.getMany(probes);
            for (let i = 0; i < probes.length; i++) {
                const pk = normNum(probes[i]);
                const exp = map.has(pk) ? map.get(pk) : undefined;
                a.ok(valEq(gm[i], exp), `${tag}: bt.getMany[${i}]`);
            }
            // Full paginated scan parity
            const got = [];
            let after = undefined;
            for (let guard = 0; guard < 1000; guard++) {
                const pg = await btI.scan(undefined, undefined, after === undefined ? { limit: 37 } : { after, limit: 37 });
                for (const [k, v] of pg.items) got.push([k, v]);
                if (pg.done) break;
                after = pg.nextCursor;
            }
            a.eq(got.length, sorted.length, `${tag}: bt.scan count`);
            for (let i = 0; i < got.length; i++) {
                a.eq(got[i][0], sorted[i], `${tag}: bt.scan key[${i}]`);
            }
            const ssArr = ssI.toArray();
            a.eq(ssArr.length, sorted.length, `${tag}: ss.toArray len`);
            for (let i = 0; i < ssArr.length; i++) a.eq(ssArr[i], sorted[i], `${tag}: ss.toArray[${i}]`);
        };

        // Seed adversarial boundary numbers first
        for (let i = 0; i < ADV_NUMS.length; i++) {
            const k = ADV_NUMS[i];
            const v = ADV_VALS[i % ADV_VALS.length];
            bt.set(k, v);
            ss.add(k);
            sm.set(k, v);
            map.set(normNum(k), v);
        }
        // Random insert/overwrite/delete waves + tombstone storm
        for (let step = 0; step < opsPerWave; step++) {
            const r = rng.int(100);
            const k = (r < 15) ? rng.pick(ADV_NUMS) : (rng.int(400) - 200) * (r & 1 ? 1 : 0.25);
            if (r < 65) {
                const v = (step % 29 === 0) ? rng.pick(ADV_VALS) : step;
                bt.set(k, v);
                ss.add(k);
                sm.set(k, v);
                map.set(normNum(k), v);
            } else {
                const expDel = map.delete(normNum(k));
                a.eq(bt.delete(k), expDel, `ps=${ps} bt.delete(${k})`);
                a.eq(ss.delete(k), expDel, `ps=${ps} ss.delete(${k})`);
                a.eq(sm.delete(k), expDel, `ps=${ps} sm.delete(${k})`);
            }
            if (step === Math.floor(opsPerWave / 2)) {
                await bt.compact();
                await ss.compact();
                await sm.compact();
                await bt.evictCold();
                await ss.evictCold();
                await sm.evictCold();
                a.eq(await bt.verify(), true, `ps=${ps} mid bt.verify`);
                a.eq(await ss.verify(), true, `ps=${ps} mid ss.verify`);
                a.eq(await sm.verify(), true, `ps=${ps} mid sm.verify`);
            }
        }
        await checkAll(bt, ss, sm, `ps=${ps}:after-fuzz`);

        if (isDisk) {
            await bt.persist();
            await ss.persist();
            await sm.persist();
            bt.close();
            ss.close();
            sm.close();
            bt = await reopenAndCheckRo(rawMmapds.BTree, btOpts, async (inst, l) => {
                a.eq(inst.size, map.size, `${l}: size`);
            }, a, `bt-ps=${ps}`);
            ss = await reopenAndCheckRo(rawMmapds.SortedSet, ssOpts, async (inst, l) => {
                a.eq(inst.size, map.size, `${l}: size`);
            }, a, `ss-ps=${ps}`);
            sm = await reopenAndCheckRo(rawMmapds.SortedMap, smOpts, async (inst, l) => {
                a.eq(inst.size, map.size, `${l}: size`);
            }, a, `sm-ps=${ps}`);
            await checkAll(bt, ss, sm, `ps=${ps}:post-reopen`);
        }

        // 100% delete storm -> empty -> compact -> refill
        for (const k of Array.from(map.keys())) {
            a.eq(bt.delete(k), true, `ps=${ps} drain bt`);
            a.eq(ss.delete(k), true, `ps=${ps} drain ss`);
            a.eq(sm.delete(k), true, `ps=${ps} drain sm`);
            map.delete(k);
        }
        await bt.compact();
        await ss.compact();
        await sm.compact();
        await checkAll(bt, ss, sm, `ps=${ps}:drained`);

        for (let i = 0; i < 40; i++) {
            bt.set(i, `refill_${i}`);
            ss.add(i);
            sm.set(i, `refill_${i}`);
            map.set(i, `refill_${i}`);
        }
        await checkAll(bt, ss, sm, `ps=${ps}:refilled`);
        bt.close();
        ss.close();
        sm.close();
    }
});

// ---------------------------------------------------------------------------
// 2. RBTree, WBTree, SkipList (number AND string modes) + OrderedMap
// ---------------------------------------------------------------------------
t.test("RBTree + WBTree + SkipList (num+str) + OrderedMap atheist differential", async (a) => {
    const rng = makeRng(0xBEEF0002);
    const N = sanScale(500, 160);

    // 2a: Numeric mode across 64 KiB and 128 KiB
    for (const ps of [65536, 131072]) {
        const rb = new M.RBTree({ keys: "number", partitionSize: ps });
        const wb = new M.WBTree({ keys: "number", partitionSize: ps });
        const sl = new M.SkipList({ keys: "number", partitionSize: ps });
        const map = new Map();

        for (let i = 0; i < N; i++) {
            const k = (i < ADV_NUMS.length) ? ADV_NUMS[i] : (rng.int(250) - 125) * 0.5;
            if (i < ADV_NUMS.length || rng.int(100) < 68) {
                const v = (i % 19 === 0) ? rng.pick(ADV_VALS) : `v${i}`;
                rb.set(k, v); wb.set(k, v); sl.set(k, v);
                map.set(normNum(k), v);
            } else {
                const d = map.delete(normNum(k));
                a.eq(rb.delete(k), d, `num ps=${ps} rb.del`);
                a.eq(wb.delete(k), d, `num ps=${ps} wb.del`);
                a.eq(sl.delete(k), d, `num ps=${ps} sl.del`);
            }
            if (i === Math.floor(N / 2)) {
                await rb.compact(); await wb.compact(); await sl.compact();
                await rb.evictCold(); await wb.evictCold(); await sl.evictCold();
            }
        }
        const sorted = Array.from(map.keys()).sort((x, y) => x - y);
        a.eq(rb.size, sorted.length, `num ps=${ps} rb.size`);
        a.eq(wb.size, sorted.length, `num ps=${ps} wb.size`);
        a.eq(sl.size, sorted.length, `num ps=${ps} sl.size`);
        const rKeys = rb.keys(), wKeys = wb.keys(), sKeys = sl.keys();
        a.eq(rKeys.length, sorted.length, `num ps=${ps} rb.keys len`);
        for (let i = 0; i < sorted.length; i++) {
            a.eq(rKeys[i], sorted[i], `num rb.keys[${i}]`);
            a.eq(wKeys[i], sorted[i], `num wb.keys[${i}]`);
            a.eq(sKeys[i], sorted[i], `num sl.keys[${i}]`);
            if (i % 7 === 0) {
                a.eq(wb.rank(sorted[i]), i, `num wb.rank[${i}]`);
                a.eq(wb.at(i)[0], sorted[i], `num wb.at[${i}]`);
                a.eq(sl.rank(sorted[i]), i, `num sl.rank[${i}]`);
                a.eq(sl.at(i)[0], sorted[i], `num sl.at[${i}]`);
            }
        }
        a.eq(await rb.verify(), true, `num ps=${ps} rb.verify`);
        a.eq(await wb.verify(), true, `num ps=${ps} wb.verify`);
        a.eq(await sl.verify(), true, `num ps=${ps} sl.verify`);
        rb.close(); wb.close(); sl.close();
    }

    // 2b: String mode across RBTree, WBTree, SkipList, OrderedMap (incl. NUL, UTF-8, 14B/15B, >16KB blobs)
    for (const ps of [65536, 131072]) {
        const omOpts = diskOpt("om", ps, ps === 65536 ? 131072 : undefined);
        const rb = new M.RBTree({ keys: "string", partitionSize: ps });
        const wb = new M.WBTree({ keys: "string", partitionSize: ps });
        const sl = new M.SkipList({ keys: "string", partitionSize: ps });
        let om = new rawMmapds.OrderedMap(omOpts);
        const map = new Map();

        const pool = ADV_STRS.concat(Array.from({ length: 180 }, (_, i) =>
            `ns${i % 7}:k_${String(i).padStart(4, "0")}_${i % 3 === 0 ? "x".repeat(20) : "s"}`
        ));
        for (let i = 0; i < N; i++) {
            const k = (i < ADV_STRS.length) ? ADV_STRS[i] : rng.pick(pool);
            if (i < ADV_STRS.length || rng.int(100) < 70) {
                const v = (i % 23 === 0) ? rng.pick(ADV_VALS) : i;
                rb.set(k, v); wb.set(k, v); sl.set(k, v); om.set(k, v);
                map.set(k, v);
            } else {
                const d = map.delete(k);
                a.eq(rb.delete(k), d, `str ps=${ps} rb.del`);
                a.eq(wb.delete(k), d, `str ps=${ps} wb.del`);
                a.eq(sl.delete(k), d, `str ps=${ps} sl.del`);
                a.eq(om.delete(k), d, `str ps=${ps} om.del`);
            }
        }

        const verifyStrMap = async (omI, tag) => {
            const sorted = Array.from(map.keys()).sort(cmpUtf8);
            a.eq(omI.size, sorted.length, `${tag}: om.size`);
            const omKeys = omI.keys();
            a.eq(omKeys.length, sorted.length, `${tag}: om.keys len`);
            for (let i = 0; i < sorted.length; i++) {
                a.eq(omKeys[i], sorted[i], `${tag}: om.keys[${i}]`);
                if (i % 9 === 0) {
                    a.eq(omI.rank(sorted[i]), i, `${tag}: om.rank`);
                    a.eq(omI.at(i)[0], sorted[i], `${tag}: om.at`);
                    a.ok(valEq(omI.get(sorted[i]), map.get(sorted[i])), `${tag}: om.get`);
                }
            }
            // lowerKey / higherKey / floorKey / ceilKey / prefix / rangeQuery(reverse)
            for (const q of ["", "a", "a\0b", "ns3:", "ns3:k_0050", "z", "🚀"]) {
                let fl = undefined, cl = undefined, lo = undefined, hi = undefined;
                for (const k of sorted) {
                    const c = cmpUtf8(k, q);
                    if (c <= 0) fl = k;
                    if (c < 0) lo = k;
                    if (cl === undefined && c >= 0) cl = k;
                    if (hi === undefined && c > 0) hi = k;
                }
                a.eq(omI.floorKey(q), fl, `${tag}: floor(${JSON.stringify(q)})`);
                a.eq(omI.ceilKey(q), cl, `${tag}: ceil(${JSON.stringify(q)})`);
                a.eq(omI.lowerKey(q), lo, `${tag}: lower(${JSON.stringify(q)})`);
                a.eq(omI.higherKey(q), hi, `${tag}: higher(${JSON.stringify(q)})`);
            }
            for (const pfx of ["", "a\0", "ns2:", "ns99:"]) {
                const exp = sorted.filter((k) => k.startsWith(pfx));
                const got = omI.prefix(pfx);
                a.eq(got.length, exp.length, `${tag}: prefix(${JSON.stringify(pfx)}) len`);
                for (let i = 0; i < exp.length; i++) a.eq(got[i][0], exp[i], `${tag}: prefix[${i}]`);
            }
            const rqRev = omI.rangeQuery("ns1:", "ns5:", { reverse: true, limit: 15 });
            const expRev = sorted.filter((k) => cmpUtf8(k, "ns1:") >= 0 && cmpUtf8(k, "ns5:") <= 0).reverse().slice(0, 15);
            a.eq(rqRev.length, expRev.length, `${tag}: rangeQuery reverse len`);
            for (let i = 0; i < expRev.length; i++) a.eq(rqRev[i][0], expRev[i], `${tag}: rangeQuery rev[${i}]`);
        };

        await verifyStrMap(om, `str-ps=${ps}`);
        a.eq(rb.size, map.size, `str ps=${ps} rb.size`);
        a.eq(wb.size, map.size, `str ps=${ps} wb.size`);
        a.eq(sl.size, map.size, `str ps=${ps} sl.size`);

        if (isDisk) {
            await om.persist();
            om.close();
            om = await reopenAndCheckRo(rawMmapds.OrderedMap, omOpts, verifyStrMap, a, `om-ps=${ps}`);
        }
        // deleteRange parity
        const before = Array.from(map.keys()).sort(cmpUtf8);
        const delLo = "ns2:", delHi = "ns4:";
        let expDel = 0;
        for (const k of before) {
            if (cmpUtf8(k, delLo) >= 0 && cmpUtf8(k, delHi) <= 0) {
                map.delete(k);
                expDel++;
            }
        }
        a.eq(om.deleteRange(delLo, delHi), expDel, `str ps=${ps} om.deleteRange`);
        await om.compact();
        await verifyStrMap(om, `str-ps=${ps}:after-deleteRange`);

        rb.close(); wb.close(); sl.close(); om.close();
    }
});

// ---------------------------------------------------------------------------
// 3. RangeSet + RangeMap + IntervalTree differential oracle (discrete grid)
// ---------------------------------------------------------------------------
t.test("RangeSet + RangeMap + IntervalTree atheist differential oracle", async (a) => {
    const rng = makeRng(0xBEEF0003);
    const M_GRID = 120;
    const ops = sanScale(300, 100);

    for (const ps of [65536, 131072]) {
        const rsOpts = diskOpt("rset", ps, 131072);
        const rmOpts = diskOpt("rmap", ps, 131072);
        const itOpts = diskOpt("ivt", ps, 131072);
        let rs = new rawMmapds.RangeSet(rsOpts);
        let rm = new rawMmapds.RangeMap(rmOpts);
        let it = new rawMmapds.IntervalTree(itOpts);

        // Discrete cell oracle on [0, M_GRID): cell i represents [i, i+1)
        const rsGrid = new Uint8Array(M_GRID);
        const rmGrid = new Array(M_GRID).fill(undefined);
        const itList = [];

        for (let step = 0; step < ops; step++) {
            const lo = rng.int(M_GRID);
            const hi = lo + 1 + rng.int(Math.min(20, M_GRID - lo));
            if (rng.int(100) < 65) {
                const v = (step % 13 === 0) ? rng.pick(ADV_VALS.slice(0, 12)) : `tag_${step % 17}`;
                rs.add(lo, hi);
                rm.put(lo, hi, v);
                it.insert(lo, hi, step);
                for (let x = lo; x < hi; x++) { rsGrid[x] = 1; rmGrid[x] = v; }
                itList.push([lo, hi, step]);
            } else {
                rs.remove(lo, hi);
                rm.remove(lo, hi);
                for (let x = lo; x < hi; x++) { rsGrid[x] = 0; rmGrid[x] = undefined; }
            }
            if (step === Math.floor(ops / 2)) {
                await rs.compact(); await rm.compact(); await it.compact();
                await rs.evictCold(); await rm.evictCold(); await it.evictCold();
            }
        }

        const verifyRanges = async (rsI, rmI, itI, tag) => {
            let expMeas = 0;
            for (let x = 0; x < M_GRID; x++) {
                expMeas += rsGrid[x];
                a.eq(rsI.contains(x + 0.5), rsGrid[x] === 1, `${tag}: rs.contains(${x + 0.5})`);
                a.ok(valEq(rmI.get(x + 0.5), rmGrid[x]), `${tag}: rm.get(${x + 0.5})`);
            }
            a.eq(rsI.measure, expMeas, `${tag}: rs.measure`);
            // Check ranges() + complement(0, M_GRID) partition [0, M_GRID) cleanly
            const rgs = await rsI.ranges();
            const cmp = await rsI.complement(0, M_GRID);
            let sumM = 0;
            for (const [lo, hi] of rgs) sumM += (hi - lo);
            let sumC = 0;
            for (const [lo, hi] of cmp) sumC += (hi - lo);
            a.eq(sumM + sumC, M_GRID, `${tag}: ranges + complement == M_GRID`);

            // Check encloses / intersects on random sub-intervals
            for (let q = 0; q < 30; q++) {
                const lo = rng.int(M_GRID);
                const hi = lo + 1 + rng.int(Math.min(15, M_GRID - lo));
                let allIn = true, anyIn = false;
                for (let x = lo; x < hi; x++) {
                    if (rsGrid[x]) anyIn = true;
                    else allIn = false;
                }
                a.eq(rsI.encloses(lo, hi), allIn, `${tag}: encloses(${lo},${hi})`);
                a.eq(rsI.intersects(lo, hi), anyIn, `${tag}: intersects(${lo},${hi})`);
            }
            // IntervalTree overlapping + at differential vs brute-force list
            a.eq(itI.size, itList.length, `${tag}: it.size`);
            for (let q = 0; q < 25; q++) {
                const lo = rng.int(M_GRID);
                const hi = lo + rng.int(Math.min(12, M_GRID - lo));
                const got = await itI.overlapping(lo, hi);
                const exp = itList.filter(([a0, b0]) => a0 <= hi && b0 >= lo);
                a.eq(got.length, exp.length, `${tag}: it.overlapping(${lo},${hi}) count`);
                const pt = lo + 0.5;
                const gotAt = await itI.at(pt);
                const expAt = itList.filter(([a0, b0]) => a0 <= pt && pt <= b0);
                a.eq(gotAt.length, expAt.length, `${tag}: it.at(${pt}) count`);
            }
        };

        await verifyRanges(rs, rm, it, `ps=${ps}`);
        if (isDisk) {
            await rs.persist(); await rm.persist(); await it.persist();
            rs.close(); rm.close(); it.close();
            rs = await reopenAndCheckRo(rawMmapds.RangeSet, rsOpts, async (inst, l) => {
                a.eq(inst.measure, rsGrid.reduce((acc, x) => acc + x, 0), `${l}: measure`);
            }, a, `rset-ps=${ps}`);
            rm = await reopenAndCheckRo(rawMmapds.RangeMap, rmOpts, async (inst, l) => {
                a.ok(valEq(inst.get(0.5), rmGrid[0]), `${l}: get(0.5)`);
            }, a, `rmap-ps=${ps}`);
            it = await reopenAndCheckRo(rawMmapds.IntervalTree, itOpts, async (inst, l) => {
                a.eq(inst.size, itList.length, `${l}: size`);
            }, a, `ivt-ps=${ps}`);
            await verifyRanges(rs, rm, it, `ps=${ps}:reopen`);
        }
        rs.close(); rm.close(); it.close();
    }
});

// ---------------------------------------------------------------------------
// 4. XArray differential oracle (uint64/BigInt keys + 3 mark bits + eraseRange)
// ---------------------------------------------------------------------------
t.test("XArray atheist differential oracle (BigInt + 3 marks + eraseRange + compact)", async (a) => {
    const rng = makeRng(0xBEEF0004);
    const ops = sanScale(450, 150);
    const bigKeys = [0n, 1n, 63n, 64n, 4096n, (1n << 32n) - 1n, 1n << 32n, (1n << 53n) - 1n, (1n << 60n) + 7n, (1n << 64n) - 1n];

    for (const ps of [65536, 131072]) {
        const xaOpts = diskOpt("xa", ps, 131072);
        let xa = new rawMmapds.XArray(xaOpts);
        const vals = new Map();
        const marks = [new Set(), new Set(), new Set()];

        for (let i = 0; i < ops; i++) {
            const k = (i < bigKeys.length) ? bigKeys[i] : BigInt(rng.int(400));
            const r = rng.int(100);
            if (i < bigKeys.length || r < 50) {
                const v = (i % 17 === 0) ? rng.pick(ADV_VALS) : `xa_${i}`;
                xa.set(k, v);
                vals.set(k, v);
            } else if (r < 75) {
                const m = rng.int(3);
                const on = rng.int(2) === 1;
                const exp = vals.has(k);
                a.eq(xa.mark(k, m, on), exp, `xa ps=${ps} mark(${k},${m},${on})`);
                if (exp) {
                    if (on) marks[m].add(k);
                    else marks[m].delete(k);
                }
            } else {
                const exp = vals.delete(k);
                for (let m = 0; m < 3; m++) marks[m].delete(k);
                a.eq(xa.delete(k), exp, `xa ps=${ps} delete(${k})`);
            }
            if (i === Math.floor(ops / 2)) {
                await xa.compact();
                await xa.evictCold();
            }
        }

        const verifyXa = async (inst, tag) => {
            const sorted = Array.from(vals.keys()).sort((x, y) => (x < y ? -1 : x > y ? 1 : 0));
            a.eq(inst.size, sorted.length, `${tag}: size`);
            for (const k of sorted) {
                a.eq(inst.has(k), true, `${tag}: has(${k})`);
                a.ok(valEq(inst.get(k), vals.get(k)), `${tag}: get(${k})`);
                for (let m = 0; m < 3; m++) {
                    a.eq(inst.isMarked(k, m), marks[m].has(k), `${tag}: isMarked(${k},${m})`);
                }
            }
            for (let m = 0; m < 3; m++) {
                const expM = Array.from(marks[m]).filter((k) => k <= 400n).sort((x, y) => (x < y ? -1 : 1));
                const gotM = await inst.findMarked(m, 0, 400);
                a.eq(gotM.length, expM.length, `${tag}: findMarked(${m}) len`);
                for (let i = 0; i < expM.length; i++) a.eq(BigInt(gotM[i]), expM[i], `${tag}: findMarked(${m})[${i}]`);
            }
            // next / nextMarked
            const nx = inst.next(50n, 350n);
            const expNx = sorted.find((k) => k >= 50n && k <= 350n);
            if (expNx === undefined) a.eq(nx, undefined, `${tag}: next undef`);
            else a.eq(BigInt(nx[0]), expNx, `${tag}: next key`);
        };

        await verifyXa(xa, `xa-ps=${ps}`);
        if (isDisk) {
            await xa.persist();
            xa.close();
            xa = await reopenAndCheckRo(rawMmapds.XArray, xaOpts, verifyXa, a, `xa-ps=${ps}`);
        }
        // eraseRange [100, 250]
        let expErased = 0;
        for (const k of Array.from(vals.keys())) {
            if (k >= 100n && k <= 250n) {
                vals.delete(k);
                for (let m = 0; m < 3; m++) marks[m].delete(k);
                expErased++;
            }
        }
        a.eq(xa.eraseRange(100, 250), expErased, `xa ps=${ps} eraseRange`);
        await xa.compact();
        await verifyXa(xa, `xa-ps=${ps}:after-eraseRange`);
        xa.close();
    }
});

// ---------------------------------------------------------------------------
// 5. Ephemeral unreferenced GC + async offload safety (catches UAF like docdb maint_free!)
// ---------------------------------------------------------------------------
t.test("Ephemeral unreferenced async offload GC torture across ordered structures", async (a) => {
    const ps = [
        new M.BTree().compact(),
        new M.BTree().verify(),
        new M.BTree().evictCold(),
        new M.SortedSet().compact(),
        new M.SortedMap().verify(),
        new M.OrderedMap().compact(),
        new M.RangeSet().verify(),
        new M.RangeMap().compact(),
        new M.IntervalTree().overlapping(0, 10),
        new M.XArray().findMarked(0, 0, 100),
    ];
    const res = await Promise.all(ps);
    a.eq(res.length, 10, "all 10 ephemeral async ops settled cleanly");
    a.eq(res[1], true, "ephemeral BTree.verify");
    a.eq(res[4], true, "ephemeral SortedMap.verify");
    a.eq(res[6], true, "ephemeral RangeSet.verify");
});

await t.run();
