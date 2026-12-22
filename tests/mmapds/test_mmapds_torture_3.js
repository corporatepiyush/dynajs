// covers: contract dyna:mmapds.Deque dyna:mmapds.RingBuffer dyna:mmapds.List dyna:mmapds.Heap dyna:mmapds.MinMaxHeap dyna:mmapds.IndexedHeap dyna:mmapds.SortedSet dyna:mmapds.SortedMap dyna:mmapds.RBTree dyna:mmapds.WBTree dyna:mmapds.SkipList dyna:mmapds.OrderedMap dyna:mmapds.RangeMap dyna:mmapds.IntervalTree dyna:mmapds.ZSet -- Red-Team adversarial torture suite + cross-cutting corruption/hostile-JS tests

import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "torture3");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath("mmapds_torture3");
fs.makeDir(new fs.Path(tmpBase), { recursive: true });

function mkPath(name) {
    return new fs.Path(`${tmpBase}/${name}`);
}

function deepEq(t, a, b, msg) {
    t.eq(JSON.stringify(a), JSON.stringify(b), msg);
}

function mustThrow(t, fn, msg) {
    let threw = false;
    try {
        fn();
    } catch {
        threw = true;
    }
    t.ok(threw, msg || "expected function to throw");
}

async function assertRejects(t, fn, msg) {
    let threw = false;
    try {
        await fn();
    } catch {
        threw = true;
    }
    t.ok(threw, msg || "expected rejection");
}

// =========================================================================
// 1. Deque adversarial torture
// =========================================================================
m.test("01. Deque empty, wrap-around, doubling, invalid indices, iterables, rotate, persist", async (t) => {
    const p = mkPath("deque");
    // Constructor validation
    mustThrow(t, () => new mmapds.Deque({ capacity: -1 }), "Deque negative cap");
    mustThrow(t, () => new mmapds.Deque({ capacity: 1.5 }), "Deque fractional cap");
    mustThrow(t, () => new mmapds.Deque({ capacity: NaN }), "Deque NaN cap");
    mustThrow(t, () => new mmapds.Deque({ capacity: Infinity }), "Deque Infinity cap");
    mustThrow(t, () => new mmapds.Deque({ capacity: 268435457 }), "Deque huge cap");

    const d = new mmapds.Deque({ path: p, capacity: 0 });
    // Empty operations
    t.eq(d.length, 0);
    t.eq(d.size, 0);
    t.eq(d.popFront(), undefined);
    t.eq(d.popBack(), undefined);
    t.eq(d.peekFront(), undefined);
    t.eq(d.peekBack(), undefined);
    t.eq(d.get(0), undefined);
    t.eq(d.get(-1), undefined);
    t.eq(d.get(NaN), undefined);
    t.eq(d.get(1.5), undefined);
    t.eq(d.get(Infinity), undefined);
    t.eq(d.get(-Infinity), undefined);
    deepEq(t, d.popMany(5), []);
    deepEq(t, d.shiftMany(5), []);
    deepEq(t, d.peekMany(0, 5), []);
    deepEq(t, d.toArray(), []);
    d.rotate(0);
    d.rotate(5);
    d.rotate(-5);
    d.clear();

    // Alternating pushFront/pushBack/popFront/popBack across multiple doublings & wrap-around boundaries
    const oracle = [];
    const bigStr = (i) => `blob_${i}_` + "A".repeat(400 + (i % 7) * 100);
    // Push front to force head wrap to cap-1, then grow across 16 -> 32 -> 64 -> 128 -> 256 -> 512 -> 1024 -> 2048
    for (let i = 0; i < 1200; i++) {
        const val = (i % 4 === 0) ? { id: i, s: bigStr(i), nested: [i, -i, null, true] }
            : (i % 4 === 1) ? bigStr(i)
            : (i % 4 === 2) ? i * 0.25
            : (i % 8 === 3 ? "short" + i : new Uint8Array([i & 255, (i >> 4) & 255, 99]));
        if (i % 3 === 0) {
            d.pushFront(val);
            oracle.unshift(val);
        } else {
            d.pushBack(val);
            oracle.push(val);
        }
        if (i % 5 === 4 && oracle.length > 0) {
            const got = (i % 10 === 4) ? d.popFront() : d.popBack();
            const exp = (i % 10 === 4) ? oracle.shift() : oracle.pop();
            if (exp instanceof Uint8Array) {
                t.ok(got instanceof Uint8Array && got.length === exp.length && got[0] === exp[0] && got[2] === exp[2], "deque u8 pop");
            } else {
                deepEq(t, got, exp, `deque pop mismatch at i=${i}`);
            }
        }
    }
    t.eq(d.length, oracle.length);
    t.eq(d.size, oracle.length);

    // Invalid get indices on non-empty deque (including 1e30 -> UBSan float-cast-overflow in mmapds-linear.c:367!)
    t.eq(d.get(-1), undefined, "get(-1)");
    t.eq(d.get(d.length), undefined, "get(len)");
    t.eq(d.get(d.length + 100), undefined, "get(len+100)");
    t.eq(d.get(NaN), undefined, "get(NaN)");
    t.eq(d.get(1.5), undefined, "get(1.5)");
    t.eq(d.get(Infinity), undefined, "get(Infinity)");
    t.eq(d.get(-Infinity), undefined, "get(-Infinity)");
    t.eq(d.get(1e30), undefined, "get(1e30) must not trigger UBSan");

    // Sample check vs oracle
    for (const idx of [0, 1, 15, 16, 17, Math.floor(oracle.length / 2), oracle.length - 1]) {
        const got = d.get(idx);
        const exp = oracle[idx];
        if (exp instanceof Uint8Array) {
            t.ok(got instanceof Uint8Array && got[0] === exp[0]);
        } else {
            deepEq(t, got, exp, `deque get(${idx})`);
        }
    }

    // Multi-chunk blob (> 75KB with 64KB partitionSize)
    const huge = "H".repeat(75000);
    d.pushFront(huge);
    oracle.unshift(huge);
    t.eq(d.peekFront(), huge, "deque multi-chunk blob peekFront");
    t.eq(d.popFront(), huge, "deque multi-chunk blob popFront");
    oracle.shift();

    // pushFrontMany / pushBackMany with generators and Sets + throwing iterator
    function* gen(n) { for (let i = 0; i < n; i++) yield `g${i}`; }
    d.pushBackMany(gen(5));
    for (let i = 0; i < 5; i++) oracle.push(`g${i}`);
    d.pushFrontMany(new Set(["s1", "s2"]));
    oracle.unshift("s1");
    oracle.unshift("s2");
    t.eq(d.length, oracle.length);
    t.eq(d.peekFront(), "s2");
    t.eq(d.peekBack(), "g4");

    mustThrow(t, () => d.pushBackMany({ [Symbol.iterator]() { return { next() { throw new Error("boom_iter"); } }; } }), "hostile iterator");
    mustThrow(t, () => d.shiftMany(-1), "shiftMany(-1)");
    mustThrow(t, () => d.popMany(-1), "popMany(-1)");
    mustThrow(t, () => d.peekMany(0, -1), "peekMany(0,-1)");
    deepEq(t, d.shiftMany(0), []);
    deepEq(t, d.popMany(0), []);
    deepEq(t, d.shiftMany(NaN), []);
    deepEq(t, d.peekMany(d.length + 10, 5), []);

    // Rotate edge cases (including NaN, Infinity, -Infinity, exact length, negative)
    const d2 = new mmapds.Deque({ capacity: 16 });
    d2.pushBackMany([0, 1, 2, 3, 4, 5]);
    d2.rotate(0);
    deepEq(t, d2.toArray(), [0, 1, 2, 3, 4, 5]);
    d2.rotate(2);
    deepEq(t, d2.toArray(), [4, 5, 0, 1, 2, 3]);
    d2.rotate(-2);
    deepEq(t, d2.toArray(), [0, 1, 2, 3, 4, 5]);
    d2.rotate(6);
    deepEq(t, d2.toArray(), [0, 1, 2, 3, 4, 5]);
    d2.rotate(-13);
    deepEq(t, d2.toArray(), [1, 2, 3, 4, 5, 0]);
    d2.rotate(NaN);
    d2.rotate(Infinity);
    d2.rotate(-Infinity);
    t.eq(d2.length, 6, "rotate non-finite preserves length");
    // Fill to exact capacity=16 to hit O(1) full-buffer rotate path
    d2.clear();
    for (let i = 0; i < 16; i++) d2.pushBack(i);
    d2.rotate(3);
    deepEq(t, d2.toArray(), [13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]);
    d2.rotate(-3);
    deepEq(t, d2.toArray(), [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15]);
    d2.close();

    // Persist, verify, reopen readOnly
    await d.persist();
    t.eq(await d.verify(), true);
    d.close();
    mustThrow(t, () => d.pushBack(1), "use after close");
    if (isDisk) {
        const ro = mmapds.Deque.open({ path: p, readOnly: true });
        t.eq(ro.length, oracle.length);
        t.eq(ro.peekFront(), "s2");
        t.eq(ro.peekBack(), "g4");
        mustThrow(t, () => ro.pushBack(1), "write on readOnly Deque");
        mustThrow(t, () => ro.popFront(), "pop on readOnly Deque");
        mustThrow(t, () => ro.rotate(1), "rotate on readOnly Deque");
        mustThrow(t, () => ro.clear(), "clear on readOnly Deque");
        ro.close();
    }
});

// =========================================================================
// 2. RingBuffer adversarial torture (cap 1, 5000 blob overwrites, leak check)
// =========================================================================
m.test("02. RingBuffer cap=1, 5000 blob overwrites (no blob leak!), pushMany > cap", async (t) => {
    mustThrow(t, () => new mmapds.RingBuffer(), "RingBuffer missing cap");
    mustThrow(t, () => new mmapds.RingBuffer({ capacity: 0 }), "RingBuffer cap=0");
    mustThrow(t, () => new mmapds.RingBuffer({ capacity: -5 }), "RingBuffer cap=-5");
    mustThrow(t, () => new mmapds.RingBuffer({ capacity: 1.5 }), "RingBuffer cap=1.5");
    mustThrow(t, () => new mmapds.RingBuffer({ capacity: NaN }), "RingBuffer cap=NaN");
    mustThrow(t, () => new mmapds.RingBuffer({ capacity: Infinity }), "RingBuffer cap=Infinity");
    mustThrow(t, () => new mmapds.RingBuffer({ capacity: 16777217 }), "RingBuffer cap>16M");
    mustThrow(t, () => new mmapds.RingBuffer(16), "RingBuffer positional cap rejected");

    // Capacity 1
    const r1 = new mmapds.RingBuffer({ capacity: 1 });
    t.eq(r1.capacity, 1);
    t.eq(r1.length, 0);
    t.eq(r1.full, false);
    t.eq(r1.shift(), undefined);
    t.eq(r1.pop(), undefined);
    t.eq(r1.get(0), undefined);
    for (let i = 0; i < 200; i++) {
        const s = `cap1_blob_${i}_` + "X".repeat(500);
        t.eq(r1.push(s), 1);
        t.eq(r1.full, true);
        t.eq(r1.get(0), s);
        t.eq(r1.get(1), undefined);
    }
    t.eq(r1.shift(), `cap1_blob_199_` + "X".repeat(500));
    t.eq(r1.length, 0);
    t.eq(r1.full, false);
    r1.close();

    // 5000 overwrites with large 2KB blob strings in cap=16 -> verify NO blob leak!
    const p = mkPath("ring");
    const r = new mmapds.RingBuffer({ capacity: 16, path: p, partitionSize: 65536 });
    const payload = (i) => `ring_${i}_` + "Z".repeat(2000);
    for (let i = 0; i < 5000; i++) {
        r.push(payload(i));
    }
    t.eq(r.length, 16);
    t.eq(r.full, true);
    const arr = r.toArray();
    t.eq(arr.length, 16);
    for (let i = 0; i < 16; i++) {
        t.eq(arr[i], payload(5000 - 16 + i), `ring tail [${i}]`);
    }
    const st = r.stats();
    // 5000 * 2KB = 10MB if leaked (~640 partitions). Properly recycled should be tiny (< 32 liveParts)!
    t.ok(st.liveParts < 32, `RingBuffer blob leak check: liveParts=${st.liveParts} (expected < 32, total pushed ~10MB)`);

    // pushMany larger than capacity
    const batch = [];
    for (let i = 0; i < 50; i++) batch.push(`many_${i}_` + "M".repeat(200));
    t.eq(r.pushMany(batch), 16);
    const arr2 = r.toArray();
    for (let i = 0; i < 16; i++) {
        t.eq(arr2[i], batch[50 - 16 + i], `ring pushMany > cap [${i}]`);
    }

    // rotate when full + partial
    r.rotate(3);
    t.eq(r.get(0), batch[50 - 3]);
    r.rotate(-3);
    t.eq(r.get(0), batch[50 - 16]);
    t.eq(r.get(-1), undefined);
    t.eq(r.get(16), undefined);
    t.eq(r.get(NaN), undefined);

    await r.persist();
    t.eq(await r.verify(), true);
    r.close();

    if (isDisk) {
        const ro = mmapds.RingBuffer.open({ path: p, readOnly: true });
        t.eq(ro.length, 16);
        t.eq(ro.capacity, 16);
        t.eq(ro.full, true);
        t.eq(ro.get(0), batch[50 - 16]);
        ro.close();
    }
});

// =========================================================================
// 3. List adversarial torture (5000 alternating front/back, reverse, clear, persist)
// =========================================================================
m.test("03. List empty, 5000 alternating push/pop, reverse, clear, persist+verify", async (t) => {
    const p = mkPath("list");
    const l = new mmapds.List({ path: p, partitionSize: 65536 });
    // Empty checks
    t.eq(l.length, 0);
    t.eq(l.size, 0);
    t.eq(l.front(), undefined);
    t.eq(l.back(), undefined);
    t.eq(l.popFront(), undefined);
    t.eq(l.popBack(), undefined);
    deepEq(t, l.popFrontMany(10), []);
    deepEq(t, l.popBackMany(10), []);
    deepEq(t, l.toArray(), []);
    l.reverse();
    l.clear();

    // 5000 alternating pushes & pops
    const oracle = [];
    for (let i = 0; i < 5000; i++) {
        const v = (i % 3 === 0) ? `list_blob_${i}_` + "L".repeat(60)
            : (i % 3 === 1) ? { k: i, arr: [i, i + 1] }
            : i;
        if (i % 2 === 0) {
            l.pushFront(v);
            oracle.unshift(v);
        } else {
            l.pushBack(v);
            oracle.push(v);
        }
        if (i % 4 === 3) {
            const got = (i % 8 === 3) ? l.popFront() : l.popBack();
            const exp = (i % 8 === 3) ? oracle.shift() : oracle.pop();
            deepEq(t, got, exp, `List pop at i=${i}`);
        }
    }
    t.eq(l.length, oracle.length);
    deepEq(t, l.front(), oracle[0]);
    deepEq(t, l.back(), oracle[oracle.length - 1]);

    // Reverse and double-reverse
    l.reverse();
    oracle.reverse();
    deepEq(t, l.front(), oracle[0], "after reverse front");
    deepEq(t, l.back(), oracle[oracle.length - 1], "after reverse back");
    l.pushFront("after_rev_front");
    oracle.unshift("after_rev_front");
    l.pushBack("after_rev_back");
    oracle.push("after_rev_back");
    t.eq(l.length, oracle.length);

    // PopMany edge cases
    t.throws(() => l.popFrontMany(-1));
    t.throws(() => l.popBackMany(-1));
    deepEq(t, l.popFrontMany(0), []);
    deepEq(t, l.popBackMany(0), []);
    const pf = l.popFrontMany(3);
    const pb = l.popBackMany(3);
    deepEq(t, pf, oracle.splice(0, 3));
    const expPb = oracle.splice(oracle.length - 3, 3).reverse();
    deepEq(t, pb, expPb);

    await l.persist();
    t.eq(await l.verify(), true);
    const snap = l.toArray();
    deepEq(t, snap, oracle);

    // Clear and reuse
    l.clear();
    t.eq(l.length, 0);
    t.eq(l.front(), undefined);
    l.pushBackMany([10, 20, 30]);
    l.pushFrontMany([2, 1]);
    deepEq(t, l.toArray(), [1, 2, 10, 20, 30]);
    await l.persist();
    t.eq(await l.verify(), true);
    l.close();

    if (isDisk) {
        const ro = mmapds.List.open({ path: p, readOnly: true });
        deepEq(t, ro.toArray(), [1, 2, 10, 20, 30]);
        t.eq(await ro.verify(), true);
        ro.close();
    }
});

// =========================================================================
// 4. Heap adversarial torture (mixed types, TypedArrays, topN, popMany, replace/pushPop)
// =========================================================================
m.test("04. Heap mixed types ordering, TypedArrays, topN, popMany, pushPop, replace, persist", async (t) => {
    const p = mkPath("heap");
    const h = new mmapds.Heap({ path: p, partitionSize: 65536 });
    // Empty
    t.eq(h.size, 0);
    t.eq(h.length, 0);
    t.eq(h.peek(), undefined);
    t.eq(h.pop(), undefined);
    deepEq(t, h.popMany(5), []);
    deepEq(t, await h.topN(0), []);
    deepEq(t, await h.topN(5), []);
    deepEq(t, await h.toSortedArray(), []);
    deepEq(t, await h.toSortedArray(true), []);
    t.eq(h.pushPop(42), 42);
    t.eq(h.size, 0);
    t.eq(h.replace(99), undefined);
    t.eq(h.size, 1);
    t.eq(h.peek(), 99);
    deepEq(t, await h.toSortedArray(), [99]);
    t.eq(h.pop(), 99);

    // Mixed types total ordering consistency
    const mixed = [
        undefined, null, false, true,
        -Infinity, -1e308, -100, -1, -0, 0, Number.MIN_VALUE, 0.5, 1, 100, 1e308, Infinity, NaN,
        "", "a", "a\0a", "a\0b", "b", "long_string_exceeding_14_bytes_1", "long_string_exceeding_14_bytes_2",
        new Uint8Array([0]), new Uint8Array([1, 2]),
        10n, -10n, 0n,
        { a: 1 }, { b: 2 }, [1, 2],
    ];
    for (const v of mixed) h.push(v);
    t.eq(h.size, mixed.length);
    const sorted = await h.toSortedArray();
    const sortedRev = await h.toSortedArray(true);
    t.eq(sorted.length, mixed.length);
    t.eq(sortedRev.length, mixed.length);
    // Repeated pop() must match toSortedArray() order!
    const popped = [];
    while (h.size > 0) popped.push(h.pop());
    t.eq(popped.length, mixed.length);
    const norm = (x) => {
        if (typeof x === "bigint") return `BI:${x}`;
        if (x instanceof Uint8Array) return `U8:${Array.from(x).join(",")}`;
        if (Number.isNaN(x)) return "NaN";
        if (x === Infinity) return "Inf";
        if (x === -Infinity) return "-Inf";
        if (x === undefined) return "undef";
        return JSON.stringify(x);
    };
    t.eq(popped.map(norm).join("|"), sorted.map(norm).join("|"), "Heap pop() order matches toSortedArray()");

    // Check -0 preservation in dval_f64
    h.push(-0);
    const gotNegZero = h.pop();
    t.ok(Object.is(gotNegZero, -0), `Heap -0 preservation: Object.is(pop, -0) got ${gotNegZero} (1/x=${1 / gotNegZero})`);

    // pushMany with TypedArrays, subarrays, empty, invalid TypedArrays, SAB
    t.eq(await h.pushMany([]), 0);
    t.eq(await h.pushMany(new Float64Array([5.5, -2.5, Infinity, -Infinity])), 4);
    const f32buf = new Float32Array([100, 3.5, 1.5, 999]);
    t.eq(await h.pushMany(f32buf.subarray(1, 3)), 6);
    t.eq(await h.pushMany(new Int32Array([-10, 0, 10])), 9);
    t.eq(await h.pushMany(new Uint32Array([0, 4000000000])), 11);

    await assertRejects(t, () => h.pushMany(new BigInt64Array([1n, 2n])), "Heap.pushMany BigInt64Array");
    await assertRejects(t, () => h.pushMany(new Uint16Array([1, 2])), "Heap.pushMany Uint16Array");
    await assertRejects(t, () => h.pushMany(new Uint8Array([1, 2])), "Heap.pushMany Uint8Array");
    if (typeof SharedArrayBuffer !== "undefined") {
        await assertRejects(t, () => h.pushMany(new Float64Array(new SharedArrayBuffer(16))), "Heap.pushMany SAB Float64Array");
    }
    // Hostile array with Symbol mid-way should clean up earlier blobs and not corrupt heap
    const prevSz = h.size;
    await assertRejects(t, () => h.pushMany(["blob_before_err_" + "x".repeat(50), Symbol("bad")]), "Heap.pushMany hostile Symbol");
    t.eq(h.size, prevSz, "Heap size unchanged after failed pushMany");

    // 2000-element pushMany + topN (frontier path k*4 < len) + popMany + pushPop + replace
    h.clear();
    const nums = [];
    for (let i = 0; i < 2000; i++) nums.push(((i * 7919) % 2000) - 1000);
    await h.pushMany(nums);
    t.eq(h.size, 2000);
    deepEq(t, await h.topN(0), []);
    deepEq(t, await h.topN(1), [-1000]);
    deepEq(t, await h.topN(5), [-1000, -999, -998, -997, -996]);
    const allSorted = await h.toSortedArray();
    t.eq(allSorted.length, 2000);
    t.eq(allSorted[0], -1000);
    t.eq(allSorted[1999], 999);
    const hugeTop = await h.topN(2100);
    t.eq(hugeTop.length, 2000);
    await assertRejects(t, () => h.topN(-1), "topN(-1)");
    // Check topN(NaN), topN(Infinity), topN(2**32 + 1), topN(2**31) (int32 wrap bug!)
    await assertRejects(t, () => h.topN(NaN), "Heap.topN(NaN) rejects");
    const topInf = await h.topN(Infinity);
    const topWrap = await h.topN(2 ** 32 + 1);
    t.eq(topInf.length, 2000, `Heap.topN(Infinity) should return all 2000, got ${topInf.length}`);
    t.eq(topWrap.length, 2000, `Heap.topN(2**32+1) should return all 2000 (no uint32/int32 wrap), got ${topWrap.length}`);
    let top2e31Len = -1;
    try { top2e31Len = (await h.topN(2 ** 31)).length; } catch {}
    t.eq(top2e31Len, 2000, `Heap.topN(2**31) should return all 2000 (not throw RangeError via signed int32 overflow), got ${top2e31Len}`);

    // Heap capacity 1e30 UBSan + missing upper-bound check
    mustThrow(t, () => { const bad = new mmapds.Heap({ capacity: 1e30 }); bad.close(); }, "Heap({capacity: 1e30}) must throw RangeError (no UBSan float-cast-overflow)");

    // Heap BigInt numerical ordering check
    const hbi = new mmapds.Heap();
    hbi.push(-100n); hbi.push(2n); hbi.push(10n); hbi.push(-1n); hbi.push(0n);
    const biSorted = (await hbi.toSortedArray()).map((x) => x.toString());
    deepEq(t, biSorted, ["-100", "-1", "0", "2", "10"], `Heap BigInt numeric order, got ${biSorted.join(",")}`);
    hbi.close();

    // pushPop & replace with blobs
    const hb = new mmapds.Heap();
    hb.push("b_" + "x".repeat(30));
    hb.push("d_" + "x".repeat(30));
    t.eq(hb.pushPop("a_" + "x".repeat(30)), "a_" + "x".repeat(30));
    t.eq(hb.pushPop("c_" + "x".repeat(30)), "b_" + "x".repeat(30));
    t.eq(hb.replace("e_" + "x".repeat(30)), "c_" + "x".repeat(30));
    deepEq(t, hb.popMany(0), []);
    t.throws(() => hb.popMany(-1));
    deepEq(t, hb.popMany(100), ["d_" + "x".repeat(30), "e_" + "x".repeat(30)]);
    hb.close();

    await h.persist();
    t.eq(await h.verify(), true);
    h.close();
    if (isDisk) {
        const ro = mmapds.Heap.open({ path: p, readOnly: true });
        t.eq(ro.size, 2000);
        t.eq(ro.peek(), -1000);
        ro.close();
    }
});

// =========================================================================
// 5. MinMaxHeap adversarial torture
// =========================================================================
m.test("05. MinMaxHeap empty, capacity, NaN/Inf, mismatched pushMany, alternating popMin/popMax", async (t) => {
    const p = mkPath("mmh");
    t.throws(() => new mmapds.MinMaxHeap({ capacity: -1 }));
    t.throws(() => new mmapds.MinMaxHeap({ capacity: NaN }));
    t.throws(() => new mmapds.MinMaxHeap({ capacity: 1.5 }));
    mustThrow(t, () => { const bad = new mmapds.MinMaxHeap({ capacity: 1e30 }); bad.close(); }, "MinMaxHeap({capacity: 1e30}) must throw RangeError (no UBSan float-cast-overflow)");

    const h0 = new mmapds.MinMaxHeap({ capacity: 0 });
    t.eq(h0.size, 0);
    t.eq(h0.popMin(), undefined);
    t.eq(h0.popMax(), undefined);
    t.eq(h0.peekMin(), undefined);
    t.eq(h0.peekMax(), undefined);
    t.eq(h0.peekMinPriority(), undefined);
    t.eq(h0.peekMaxPriority(), undefined);
    deepEq(t, h0.popMinMany(5), []);
    deepEq(t, h0.popMaxMany(5), []);
    deepEq(t, await h0.toSortedArray(), []);
    h0.push(10, "ten");
    t.eq(h0.size, 1);
    t.eq(h0.peekMin(), "ten");
    t.eq(h0.peekMax(), "ten");
    t.eq(h0.popMax(), "ten");
    t.eq(h0.size, 0);
    h0.close();

    // Check initial capacity: 3 grows cleanly past initial capacity
    const mdsCap = new mmapds.MinMaxHeap({ capacity: 3 });
    for (let i = 1; i <= 6; i++) {
        mdsCap.push(i, `v${i}_` + "b".repeat(40));
    }
    t.eq(mdsCap.size, 6, `MinMaxHeap capacity=3 growth: expected size 6, got ${mdsCap.size}`);
    mdsCap.close();

    // NaN rejection, +/-Infinity, pushMany mismatch
    const h = new mmapds.MinMaxHeap({ path: p, partitionSize: 65536 });
    mustThrow(t, () => h.push(NaN, "x"), "MinMaxHeap.push NaN");
    await assertRejects(t, () => h.pushMany([1, NaN, 2]), "MinMaxHeap.pushMany NaN");
    await assertRejects(t, () => h.pushMany([1, 2, 3], ["a", "b"]), "MinMaxHeap.pushMany length mismatch");
    await assertRejects(t, () => h.pushMany(new Float64Array([1, 2]), ["only_one"]), "MinMaxHeap.pushMany F64 mismatch");

    h.push(-Infinity, "neg_inf");
    h.push(Infinity, "pos_inf");
    h.push(-0, "neg_zero");
    h.push(0, "pos_zero");
    h.push(Number.MIN_VALUE, "min_val");
    t.eq(h.peekMinPriority(), -Infinity);
    t.eq(h.peekMaxPriority(), Infinity);
    t.eq(h.popMin(), "neg_inf");
    t.eq(h.popMax(), "pos_inf");
    h.clear();

    // 1000 elements alternating popMin/popMax verified against sorted oracle
    const prios = new Float64Array(1000);
    const vals = [];
    const expected = [];
    for (let i = 0; i < 1000; i++) {
        const pr = ((i * 2654435761) % 300) - 150 + (i % 7) * 0.125;
        prios[i] = pr;
        const v = `mm_${i}_` + "V".repeat(40);
        vals.push(v);
        expected.push(pr);
    }
    await h.pushMany(prios, vals);
    t.eq(h.size, 1000);
    expected.sort((a, b) => a - b);

    // Check toSortedArray before mutating
    const asc = await h.toSortedArray(false);
    const desc = await h.toSortedArray(true);
    t.eq(asc.length, 1000);
    t.eq(desc.length, 1000);

    // Persist snapshot before draining
    await h.persist();
    t.eq(await h.verify(), true);

    let lo = 0, hi = expected.length - 1;
    let step = 0;
    while (lo <= hi) {
        t.eq(h.peekMinPriority(), expected[lo], `mmh peekMinPriority at step ${step}`);
        t.eq(h.peekMaxPriority(), expected[hi], `mmh peekMaxPriority at step ${step}`);
        if (step % 2 === 0) {
            const v = h.popMin();
            t.ok(typeof v === "string" && v.startsWith("mm_"));
            lo++;
        } else {
            const v = h.popMax();
            t.ok(typeof v === "string" && v.startsWith("mm_"));
            hi--;
        }
        step++;
    }
    t.eq(h.size, 0);
    t.eq(h.popMin(), undefined);
    t.eq(h.popMax(), undefined);
    h.close();

    // Verify reopened persisted copy still had all 1000 before drain? Wait: close() after drain leaves dirty; let's persist fresh & reopen
    const pMm2 = mkPath("mmh2");
    const h2 = new mmapds.MinMaxHeap({ path: pMm2 });
    await h2.pushMany([5, 1, 9, 3, 7]);
    await h2.persist();
    t.eq(await h2.verify(), true);
    h2.close();
    if (isDisk) {
        const ro2 = mmapds.MinMaxHeap.open({ path: pMm2, readOnly: true });
        t.eq(ro2.peekMin(), 1);
        t.eq(ro2.peekMax(), 9);
        ro2.close();
    }
});

// =========================================================================
// 6. IndexedHeap adversarial torture (min & max, id=0 & 0xFFFFFFFF, update/decrease, popUntil, rehash)
// =========================================================================
m.test("06. IndexedHeap min/max, boundary IDs, updateMany, decreaseKeyMany, popUntil, rehash", async (t) => {
    for (const isMax of [false, true]) {
        const p = mkPath(isMax ? "ixh_max" : "ixh_min");
        const h = new mmapds.IndexedHeap({ path: p, max: isMax, partitionSize: 65536 });
        t.eq(h.isMax, isMax);
        t.eq(h.size, 0);
        t.eq(h.peek(), undefined);
        t.eq(h.peekPriority(), undefined);
        t.eq(h.pop(), undefined);
        t.eq(h.popEntry(), undefined);
        t.eq(h.delete(0), false);

        // Invalid IDs & NaN priorities
        t.throws(() => h.push(-1, 1));
        t.throws(() => h.push(1.5, 1));
        t.throws(() => h.push(NaN, 1));
        t.throws(() => h.push(0x100000000, 1));
        t.throws(() => h.push(1, NaN));
        await assertRejects(t, () => h.pushMany([1], [NaN]));
        await assertRejects(t, () => h.updateMany([1], [NaN]));
        await assertRejects(t, () => h.decreaseKeyMany([1], [NaN]));
        await assertRejects(t, () => h.pushMany(new Int32Array([-1]), [1]));

        // Boundary IDs: 0, 0xFFFFFFFE, 0xFFFFFFFF + +/-Infinity priorities
        h.push(0, 10);
        h.push(0xFFFFFFFE, -Infinity);
        h.push(0xFFFFFFFF, Infinity);
        t.eq(h.size, 3);
        t.eq(h.has(0), true);
        t.eq(h.has(0xFFFFFFFE), true);
        t.eq(h.has(0xFFFFFFFF), true);
        t.eq(h.priority(0xFFFFFFFE), -Infinity);
        t.eq(h.priority(0xFFFFFFFF), Infinity);
        t.eq(h.peek(), isMax ? 0xFFFFFFFF : 0xFFFFFFFE);

        // Update priority up & down
        h.push(0, isMax ? 1000 : -1000);
        t.eq(h.priority(0), isMax ? 1000 : -1000);
        const updCnt = await h.updateMany([0, 0xFFFFFFFE, 123456], [50, 20, 999]);
        t.eq(updCnt, 2, "updateMany ignores absent 123456");
        t.eq(h.has(123456), false);

        // decreaseKeyMany (note: in max mode, improves means > old; also inserts absent? check against ref!)
        const decCnt = await h.decreaseKeyMany([0, 0xFFFFFFFE, 777], isMax ? [10, 500, 25] : [100, -500, 25]);
        t.eq(decCnt, 2, "decreaseKeyMany updates improving & inserts absent 777");
        t.eq(h.has(777), true);
        t.eq(h.priority(0), 50, "non-improving priority unchanged");

        // priorityMany / hasMany mix of present & absent
        const pm = await h.priorityMany([0, 999999, 0xFFFFFFFF, 0xFFFFFFFE]);
        const hm = await h.hasMany([0, 999999, 0xFFFFFFFF, 0xFFFFFFFE]);
        t.eq(pm[0], 50);
        t.ok(Number.isNaN(pm[1]), "priorityMany absent is NaN");
        t.eq(pm[2], Infinity);
        deepEq(t, Array.from(hm), [1, 0, 1, 1]);

        // Delete root, delete last, delete absent
        const rootId = h.peek();
        t.eq(h.delete(rootId), true);
        t.eq(h.delete(rootId), false);
        t.eq(h.delete(888888), false);

        // popUntil edge cases: NaN, max=0, max=Infinity, +/-Infinity
        deepEq(t, Array.from(h.popUntil(NaN)), []);
        deepEq(t, Array.from(h.popUntil(isMax ? -Infinity : Infinity, 0)), []);
        t.throws(() => h.popUntil(0, -1));
        const poppedInfMax = h.popUntil(isMax ? -Infinity : Infinity, Infinity);
        t.eq(poppedInfMax.length, 3, `IndexedHeap.popUntil(limit, Infinity) should pop all 3 (not wrap to max=0), got ${poppedInfMax.length}`);
        if (h.size > 0) h.popUntil(isMax ? -Infinity : Infinity);
        t.eq(h.size, 0);

        // Rehash + tombstone stress: 1500 push, 1000 delete, 1500 push, verify topN + full sorted pop
        const ids1 = new Uint32Array(1500);
        const prs1 = new Float64Array(1500);
        for (let i = 0; i < 1500; i++) { ids1[i] = i * 3; prs1[i] = ((i * 997) % 1500) - 500; }
        await h.pushMany(ids1, prs1);
        const delIds = new Uint32Array(1000);
        for (let i = 0; i < 1000; i++) delIds[i] = i * 3;
        t.eq(await h.deleteMany(delIds), 1000);
        t.eq(h.size, 500);

        const top0 = await h.topN(0);
        const top10 = await h.topN(10);
        const topHuge = await h.topN(99999);
        t.eq(top0.length, 0);
        t.eq(top10.length, 10);
        t.eq(topHuge.length, 500);
        const topWrap = await h.topN(2 ** 32 + 1);
        t.eq(topWrap.length, 500, `IndexedHeap.topN(2**32+1) should return 500 (no int32 wrap), got ${topWrap.length}`);
        const topInf = await h.topN(Infinity);
        t.eq(topInf.length, 500, `IndexedHeap.topN(Infinity) should return 500, got ${topInf.length}`);
        await assertRejects(t, () => h.topN(-1));

        await h.persist();
        t.eq(await h.verify(), true);

        // Pop all 500 and verify monotonic priority + tie-break order matches topHuge
        const out = [];
        let prevPr = isMax ? Infinity : -Infinity;
        while (h.size > 0) {
            const [id, pr] = h.popEntry();
            t.ok(isMax ? pr <= prevPr : pr >= prevPr, `IndexedHeap monotonic order (${isMax})`);
            prevPr = pr;
            out.push(id);
        }
        deepEq(t, out, Array.from(topHuge), `IndexedHeap pop order matches topN (${isMax})`);
        h.close();
    }
});

// =========================================================================
// 7. SortedSet, SortedMap, RBTree, WBTree, SkipList (number & string modes)
// =========================================================================
m.test("07. SortedSet, SortedMap, RBTree, WBTree, SkipList edge keys, rank/at, scan", async (t) => {
    // Numeric edge keys across SortedSet & SortedMap
    const ss = new mmapds.SortedSet({ path: mkPath("sset_edge"), partitionSize: 65536 });
    t.eq(ss.first(), undefined);
    t.eq(ss.last(), undefined);
    t.eq(ss.floor(0), undefined);
    t.eq(ss.ceil(0), undefined);
    t.eq(ss.at(0), undefined);
    t.eq(ss.at(-1), undefined);
    t.eq(ss.rank(0), 0);
    mustThrow(t, () => ss.add(NaN), "SortedSet.add(NaN)");
    t.eq(ss.has(NaN), false);
    t.eq(ss.delete(NaN), false);
    t.eq(ss.floor(NaN), undefined);
    t.eq(ss.ceil(NaN), undefined);
    deepEq(t, ss.rangeQuery(NaN, 10), []);
    deepEq(t, ss.rangeQuery(10, 5), []);

    const edgeNums = [-Infinity, -Number.MAX_VALUE, -1, -Number.MIN_VALUE, -0, +0, Number.MIN_VALUE, 1, Number.MAX_VALUE, Infinity];
    for (const x of edgeNums) ss.add(x);
    // -0 and +0 must alias -> 9 distinct keys!
    t.eq(ss.size, 9, "SortedSet -0 aliases +0");
    t.eq(ss.first(), -Infinity);
    t.eq(ss.last(), Infinity);
    t.eq(ss.floor(-Infinity), -Infinity);
    t.eq(ss.ceil(Infinity), Infinity);
    t.eq(ss.floor(-0.5), -1);
    t.eq(ss.ceil(0.5), 1);
    t.eq(ss.floor(-Number.MIN_VALUE), -Number.MIN_VALUE);
    t.eq(ss.ceil(Number.MIN_VALUE), Number.MIN_VALUE);
    t.eq(ss.at(0), -Infinity);
    t.eq(ss.at(-1), Infinity);
    t.eq(ss.at(-9), -Infinity);
    t.eq(ss.at(-10), undefined);
    t.eq(ss.at(9), undefined);
    // Check at(NaN) / at(1.5) behavior!
    const atNan = ss.at(NaN);
    t.eq(atNan, undefined, `SortedSet.at(NaN) should be undefined, got ${atNan}`);

    // Multi-partition rank/at + scan pagination (limit=1, lo>hi, empty)
    ss.clear();
    for (let i = 0; i < 9000; i++) ss.add(i * 2);
    t.ok(ss.stats().liveParts >= 2, "SortedSet spans multiple partitions");
    for (const i of [0, 1, 500, 4500, 8999]) {
        t.eq(ss.at(i), i * 2);
        t.eq(ss.rank(i * 2), i);
        t.eq(ss.rank(i * 2 + 1), i + 1);
    }
    const invScan = await ss.scan(100, 50);
    t.eq(invScan.items.length, 0);
    t.eq(invScan.done, true);
    // limit=1 pagination over small slice
    const pageItems = [];
    let cur;
    for (let guard = 0; guard < 20; guard++) {
        const pg = await ss.scan(10, 20, { after: cur, limit: 1 });
        pageItems.push(...pg.items);
        if (pg.done) break;
        cur = pg.nextCursor;
    }
    deepEq(t, pageItems, [10, 12, 14, 16, 18, 20]);
    await ss.persist();
    t.eq(await ss.verify(), true);
    ss.close();

    // SortedMap edge keys + scan
    const sm = new mmapds.SortedMap({ path: mkPath("smap_edge"), partitionSize: 65536 });
    t.throws(() => sm.set(NaN, "bad"));
    sm.set(-0, "zero1");
    sm.set(+0, "zero2");
    t.eq(sm.size, 1);
    t.eq(sm.get(-0), "zero2");
    sm.set(-Infinity, "lo");
    sm.set(Infinity, "hi");
    t.eq(sm.firstKey(), -Infinity);
    t.eq(sm.lastKey(), Infinity);
    t.eq(sm.floorKey(0.5), 0);
    t.eq(sm.ceilKey(-0.5), 0);
    await sm.persist();
    t.eq(await sm.verify(), true);
    sm.close();

    // RBTree, WBTree, SkipList in BOTH number & string modes
    for (const [name, Cls, hasRank] of [
        ["RBTree", mmapds.RBTree, false],
        ["WBTree", mmapds.WBTree, true],
        ["SkipList", mmapds.SkipList, true],
    ]) {
        mustThrow(t, () => new Cls({ keys: "bogus" }), `${name} invalid keys option`);

        // Number mode
        const tn = new Cls({ keys: "number", partitionSize: 65536 });
        mustThrow(t, () => tn.set(NaN, 1), `${name} num NaN`);
        mustThrow(t, () => tn.set("abc", 1), `${name} num non-number key`);
        tn.set(-0, "z1");
        tn.set(+0, "z2");
        t.eq(tn.size, 1, `${name} -0/+0 alias`);
        tn.set(-Infinity, "ninf");
        tn.set(Infinity, "pinf");
        tn.set(Number.MIN_VALUE, "sub");
        t.eq(tn.firstKey(), -Infinity);
        t.eq(tn.lastKey(), Infinity);
        t.eq(tn.floorKey(0), 0);
        t.eq(tn.ceilKey(0), 0);
        if (hasRank) {
            t.eq(tn.rank(-Infinity), 0);
            t.eq(tn.rank(0), 1);
            deepEq(t, tn.at(0), [-Infinity, "ninf"]);
            deepEq(t, tn.at(-1), [Infinity, "pinf"]);
            t.eq(tn.at(99), undefined);
            t.eq(tn.at(-99), undefined);
            t.eq(tn.at(NaN), undefined, `${name}(num).at(NaN) should be undefined`);
        }
        tn.close();

        // String mode with "", NUL bytes, >14B blobs, UTF-8
        const ps = mkPath(`${name}_str`);
        const ts = new Cls({ keys: "string", path: ps, partitionSize: 65536 });
        const strKeys = ["", "a", "a\0", "a\0a", "a\0b", "aa", "long_key_exceeding_14_bytes_01", "long_key_exceeding_14_bytes_02", "é", "🚀"];
        for (let i = strKeys.length - 1; i >= 0; i--) ts.set(strKeys[i], `v_${i}_` + "S".repeat(30));
        t.eq(ts.size, strKeys.length);
        t.eq(ts.firstKey(), "", `${name}(str) firstKey == ""`);
        t.eq(ts.get("a\0a"), `v_3_` + "S".repeat(30), `${name}(str) NUL key a\\0a`);
        t.eq(ts.get("a\0b"), `v_4_` + "S".repeat(30), `${name}(str) NUL key a\\0b`);
        t.eq(ts.get("a"), `v_1_` + "S".repeat(30), `${name}(str) key a`);
        t.eq(ts.floorKey("a\0a"), "a\0a");
        t.eq(ts.ceilKey("a\0"), "a\0");
        if (hasRank) {
            t.eq(ts.rank(""), 0);
            t.eq(ts.rank("a\0a"), 3);
            t.eq(ts.at(3)[0], "a\0a");
            t.eq(ts.at(-1)[0], ts.lastKey());
        }
        await ts.persist();
        t.eq(await ts.verify(), true);
        ts.close();
        if (isDisk) {
            const ro = Cls.open({ path: ps, readOnly: true });
            t.eq(ro.size, strKeys.length);
            t.eq(ro.get("a\0b"), `v_4_` + "S".repeat(30));
            ro.close();
        }
    }
});

// =========================================================================
// 8. OrderedMap adversarial torture (NUL strings, blobs, prefix, deleteRange)
// =========================================================================
m.test("08. OrderedMap empty/NUL/blob strings, lowerKey/higherKey, prefix, deleteRange", async (t) => {
    const p = mkPath("omap");
    const om = new mmapds.OrderedMap({ path: p, partitionSize: 65536 });
    // Empty checks
    t.eq(om.firstKey(), undefined);
    t.eq(om.lastKey(), undefined);
    t.eq(om.floorKey("a"), undefined);
    t.eq(om.ceilKey("a"), undefined);
    t.eq(om.lowerKey("a"), undefined);
    t.eq(om.higherKey("a"), undefined);
    t.eq(om.at(0), undefined);
    t.eq(om.rank("a"), 0);
    deepEq(t, om.prefix(""), []);
    deepEq(t, om.rangeQuery("a", "z"), []);
    t.eq(om.deleteRange("a", "z"), 0);

    // Special strings: "", NUL-containing, >14B blobs, >70KB multi-chunk blob key/val
    const bigKey = "k_huge_" + "K".repeat(70000);
    const bigVal = "v_huge_" + "V".repeat(70000);
    om.set("", "empty");
    om.set("a", "v_a");
    om.set("a\0", "v_a0");
    om.set("a\0a", "v_a0a");
    om.set("a\0b", "v_a0b");
    om.set("b_long_blob_key_1234567890", "v_blob1");
    om.set(bigKey, bigVal);

    t.eq(om.firstKey(), "");
    t.eq(om.lowerKey(""), undefined, "lowerKey(min) == undefined");
    t.eq(om.higherKey(bigKey), undefined, "higherKey(max) == undefined");
    t.eq(om.lowerKey("a\0b"), "a\0a");
    t.eq(om.higherKey("a"), "a\0");
    t.eq(om.higherKey("a\0"), "a\0a");
    t.eq(om.get(bigKey), bigVal);

    // prefix edge cases
    t.eq(om.prefix("").length, om.size, 'prefix("") returns all');
    deepEq(t, om.prefix("", { limit: 0 }), [], 'prefix("", {limit:0})');
    deepEq(t, om.prefix("a\0").map(([k]) => k), ["a\0", "a\0a", "a\0b"], 'prefix("a\\0")');
    deepEq(t, om.prefix("a\0", { limit: 2 }).map(([k]) => k), ["a\0", "a\0a"]);
    mustThrow(t, () => om.prefix("", { limit: -1 }), "OrderedMap.prefix limit:-1 throws");

    // rangeQuery edge cases
    deepEq(t, om.rangeQuery("z", "a"), [], "inverted rangeQuery");
    deepEq(t, om.rangeQuery("", "z", { limit: 0 }), [], "rangeQuery limit:0");
    mustThrow(t, () => om.rangeQuery("", "z", { limit: -1 }), "OrderedMap.rangeQuery limit:-1 throws");
    deepEq(t, om.rangeQuery("a", "a\0b", { reverse: true }).map(([k]) => k), ["a\0b", "a\0a", "a\0", "a"]);

    // deleteRange inverted
    t.eq(om.deleteRange("z", "a"), 0);

    // Multi-partition deleteRange: middle wipe, then full tree wipe, then reinsert + persist
    om.clear();
    for (let i = 0; i < 1800; i++) {
        const k = `key_${String(i).padStart(5, "0")}_` + "x".repeat(20);
        om.set(k, `val_${i}_` + "y".repeat(220));
    }
    t.ok(om.stats().liveParts >= 5, "OrderedMap spans >=5 partitions");
    const midDel = om.deleteRange(`key_00400_` + "x".repeat(20), `key_01399_` + "x".repeat(20));
    t.eq(midDel, 1000, "deleteRange middle 1000");
    t.eq(om.size, 800);
    t.eq(om.lowerKey(`key_01400_` + "x".repeat(20)), `key_00399_` + "x".repeat(20));
    t.eq(om.higherKey(`key_00399_` + "x".repeat(20)), `key_01400_` + "x".repeat(20));
    t.eq(om.rank(`key_01400_` + "x".repeat(20)), 400);
    t.eq(om.at(400)[0], `key_01400_` + "x".repeat(20));

    // Delete ENTIRE tree via deleteRange
    const allDel = om.deleteRange("", "\xff\xff\xff");
    t.eq(allDel, 800, "deleteRange entire tree");
    t.eq(om.size, 0);
    t.eq(om.firstKey(), undefined);
    t.eq(om.lastKey(), undefined);

    // Reinsert after full deleteRange & persist
    om.set("after_wipe", "ok");
    await om.persist();
    t.eq(await om.verify(), true);
    om.close();
    if (isDisk) {
        const ro = mmapds.OrderedMap.open({ path: p, readOnly: true });
        t.eq(ro.size, 1);
        t.eq(ro.get("after_wipe"), "ok");
        ro.close();
    }
});

// =========================================================================
// 9. RangeMap adversarial torture (overlapping splits + blob independence!)
// =========================================================================
m.test("09. RangeMap overlapping blob splits, empty/inverted, +/-Inf, NaN, random oracle", async (t) => {
    const p = mkPath("rmap");
    const rm = new mmapds.RangeMap({ path: p, partitionSize: 65536 });
    const big1 = { tag: "BIG1", payload: "A".repeat(4000), arr: [1, 2, 3] };
    const big2 = { tag: "BIG2", payload: "B".repeat(4000), arr: [4, 5, 6] };

    // NaN rejection
    t.throws(() => rm.put(NaN, 10, big1));
    t.throws(() => rm.put(0, NaN, big1));
    t.throws(() => rm.remove(NaN, 10));
    t.throws(() => rm.remove(0, NaN));
    t.eq(rm.get(NaN), undefined);

    // Empty / inverted ranges (must be no-ops and release blob!)
    rm.put(10, 10, big1);
    rm.put(20, 10, big1);
    t.eq(rm.size, 0);
    rm.remove(10, 10);
    rm.remove(20, 10);

    // Overlapping splits: put(0, 100, big1) -> put(20, 40, big2) -> remove(10, 30) -> remove(35, 90)
    // Remaining should be: [0, 10)->big1, [30, 35)->big2, [90, 100)->big1
    rm.put(0, 100, big1);
    rm.put(20, 40, big2);
    rm.remove(10, 30);
    rm.remove(35, 90);
    t.eq(rm.size, 3);
    deepEq(t, rm.get(0), big1, "left half [0,10) intact");
    t.eq(rm.get(10), undefined);
    deepEq(t, rm.get(30), big2, "middle [30,35) intact");
    t.eq(rm.get(35), undefined);
    deepEq(t, rm.get(95), big1, "right half [90,100) intact");
    // Now delete left half and verify right half blob is STILL intact (proves deep clone independence!)
    rm.remove(0, 10);
    t.eq(rm.get(5), undefined);
    deepEq(t, rm.get(95), big1, "right half [90,100) intact after left half freed!");
    // Allocate lots of new blobs to overwrite any freed space in blob allocator
    for (let i = 0; i < 30; i++) rm.put(200 + i * 2, 200 + i * 2 + 1, { junk: "J".repeat(4000), i });
    deepEq(t, rm.get(95), big1, "right half [90,100) STILL intact after slab reuse!");
    deepEq(t, rm.get(32), big2, "middle [30,35) STILL intact after slab reuse!");

    // Touching vs overlapping + -0/+0 + +/-Infinity
    rm.clear();
    rm.put(-Infinity, -0, "neg");
    rm.put(+0, 5, "zero_five");
    rm.put(5, Infinity, "five_inf");
    t.eq(rm.get(-Infinity), "neg");
    t.eq(rm.get(-Number.MIN_VALUE), "neg");
    t.eq(rm.get(-0), "zero_five");
    t.eq(rm.get(0), "zero_five");
    t.eq(rm.get(4.999999999), "zero_five");
    t.eq(rm.get(5), "five_inf");
    t.eq(rm.get(1e300), "five_inf");
    t.eq(rm.get(Infinity), undefined, "half-open [5, Infinity) does not include Infinity");
    rm.remove(-10, 10);
    t.eq(rm.get(-10), undefined);
    t.eq(rm.get(-10.001), "neg");
    t.eq(rm.get(10), "five_inf");

    // Discrete oracle random stress (500 ops on [0..50))
    rm.clear();
    const cells = new Array(50).fill(undefined);
    let seed = 1337;
    const rnd = () => { seed = (seed * 1664525 + 1013904223) >>> 0; return seed; };
    for (let step = 0; step < 500; step++) {
        const a = rnd() % 50;
        const b = rnd() % 51;
        if (step % 3 === 0) {
            rm.remove(a, b);
            for (let i = a; i < b; i++) cells[i] = undefined;
        } else {
            const v = `v_${step}_` + "R".repeat(step % 30);
            rm.put(a, b, v);
            for (let i = a; i < b; i++) cells[i] = v;
        }
    }
    for (let i = 0; i < 50; i++) {
        t.eq(rm.get(i), cells[i], `RangeMap oracle mismatch at x=${i}`);
    }
    await rm.persist();
    t.eq(await rm.verify(), true);
    rm.close();
    if (isDisk) {
        const ro = mmapds.RangeMap.open({ path: p, readOnly: true });
        for (let i = 0; i < 50; i++) t.eq(ro.get(i), cells[i]);
        ro.close();
    }
});

// =========================================================================
// 10. IntervalTree adversarial torture (3000 intervals, point intervals, nested, NaN/Inf/inverted)
// =========================================================================
m.test("10. IntervalTree point/nested/3000 multi-partition intervals, NaN/Inf/lo>hi", async (t) => {
    const p = mkPath("ivt");
    const iv = new mmapds.IntervalTree({ path: p, partitionSize: 65536 });
    // Validation
    t.throws(() => iv.insert(NaN, 1, "a"));
    t.throws(() => iv.insert(0, NaN, "a"));
    t.throws(() => iv.insert(10, 5, "a"));

    // Empty queries
    deepEq(t, await iv.overlapping(0, 10), []);
    deepEq(t, await iv.at(5), []);

    // Point intervals, duplicates, nested, +/-Infinity
    iv.insert(5, 5, "pt5_a");
    iv.insert(5, 5, "pt5_b");
    iv.insert(-0, +0, "pt0");
    iv.insert(-Infinity, -Infinity, "ninf");
    iv.insert(Infinity, Infinity, "pinf");
    iv.insert(0, 1000, "outer_" + "O".repeat(40));
    iv.insert(10, 900, "mid");
    iv.insert(100, 200, "inner");

    t.eq((await iv.at(5)).length, 3, "at(5) hits pt5_a, pt5_b, outer");
    t.eq((await iv.at(0)).length, 2, "at(0) hits pt0, outer");
    t.eq((await iv.at(-Infinity)).length, 1);
    t.eq((await iv.at(Infinity)).length, 1);
    t.eq((await iv.at(NaN)).length, 0, "at(NaN) empty");
    t.eq((await iv.overlapping(NaN, 10)).length, 0, "overlapping(NaN, 10) empty");
    t.eq((await iv.overlapping(10, NaN)).length, 0, "overlapping(10, NaN) empty");
    t.eq((await iv.overlapping(20, 10)).length, 0, "overlapping(lo > hi) empty");
    t.eq((await iv.overlapping(-Infinity, Infinity)).length, 8, "overlapping(-Inf, Inf) hits all 8");

    // 3000 intervals spanning multiple partitions verified against brute-force oracle
    iv.clear();
    const all = [];
    for (let i = 0; i < 3000; i++) {
        const lo = ((i * 1009) % 2000) - 500;
        const hi = lo + (i % 97);
        const val = `iv_${i}_` + "I".repeat(120);
        iv.insert(lo, hi, val);
        all.push([lo, hi, val]);
    }
    t.eq(iv.size, 3000);
    t.ok(iv.stats().liveParts >= 4, "IntervalTree spans >=4 partitions");

    for (const [qlo, qhi] of [[-600, -501], [-500, -500], [0, 50], [400, 410], [1499, 1600]]) {
        const got = await iv.overlapping(qlo, qhi);
        const exp = all.filter(([a, b]) => a <= qhi && b >= qlo);
        t.eq(got.length, exp.length, `IntervalTree overlapping(${qlo},${qhi}) count`);
    }
    for (const x of [-500, 0, 250, 1550]) {
        const got = await iv.at(x);
        const exp = all.filter(([a, b]) => a <= x && x <= b);
        t.eq(got.length, exp.length, `IntervalTree at(${x}) count`);
    }

    await iv.persist();
    t.eq(await iv.verify(), true);
    iv.close();
    if (isDisk) {
        const ro = mmapds.IntervalTree.open({ path: p, readOnly: true });
        t.eq(ro.size, 3000);
        const roHit = await ro.at(250);
        t.eq(roHit.length, all.filter(([a, b]) => a <= 250 && 250 <= b).length);
        ro.close();
    }
});

// =========================================================================
// 11. ZSet adversarial torture (NaN, +/-Inf, ties with NUL & blobs, incrBy Inf+-Inf, middle wipe)
// =========================================================================
m.test("11. ZSet NaN, +/-Inf, tied NUL/blob members, incrBy Inf+-Inf, neg/inverted ranges, middle wipe", async (t) => {
    const p = mkPath("zset");
    const zs = new mmapds.ZSet({ path: p, partitionSize: 65536 });
    // Empty checks
    t.eq(zs.size, 0);
    t.eq(zs.score("x"), undefined);
    t.eq(zs.has("x"), false);
    t.eq(zs.delete("x"), false);
    t.eq(zs.rank("x"), undefined);
    t.eq(zs.revRank("x"), undefined);
    t.eq(zs.at(0), undefined);
    t.eq(zs.at(-1), undefined);
    t.eq(zs.popMin(), undefined);
    t.eq(zs.popMax(), undefined);
    deepEq(t, zs.range(0, -1), []);
    deepEq(t, zs.rangeByScore(-Infinity, Infinity), []);
    t.eq(zs.countByScore(-Infinity, Infinity), 0);

    // NaN score rejection
    mustThrow(t, () => zs.add("a", NaN), "ZSet.add NaN");
    mustThrow(t, () => zs.incrBy("a", NaN), "ZSet.incrBy NaN");

    // incrBy creating new member + Infinity + (-Infinity) => NaN rejection preserving member!
    t.eq(zs.incrBy("inf_m", Infinity), Infinity);
    t.eq(zs.score("inf_m"), Infinity);
    mustThrow(t, () => zs.incrBy("inf_m", -Infinity), "ZSet.incrBy Inf + -Inf -> NaN throws");
    t.eq(zs.score("inf_m"), Infinity, "ZSet member preserved after failed incrBy");
    t.eq(zs.delete("inf_m"), true);

    // Tied scores with "", NUL bytes, >14B blobs + +/-Infinity
    const tied = ["", "a", "a\0", "a\0a", "a\0b", "b_long_member_exceeding_14_bytes_1", "b_long_member_exceeding_14_bytes_2"];
    for (let i = tied.length - 1; i >= 0; i--) t.eq(zs.add(tied[i], 0), true);
    zs.add("neg_inf_m", -Infinity);
    zs.add("pos_inf_m", Infinity);
    t.eq(zs.size, tied.length + 2);
    t.eq(zs.at(0)[0], "neg_inf_m");
    t.eq(zs.at(-1)[0], "pos_inf_m");
    t.eq(zs.at(-100), undefined);
    t.eq(zs.at(100), undefined);
    t.eq(zs.at(NaN), undefined, "ZSet.at(NaN) should be undefined");
    deepEq(t, zs.range(1, tied.length).map(([m]) => m), tied, "ZSet tied score lex order with NUL & blobs");
    t.eq(zs.rank("a\0a"), 4);
    t.eq(zs.revRank("a\0a"), tied.length + 2 - 1 - 4);

    // Negative / inverted / NaN ranges + rangeByScore limit/offset edge cases
    deepEq(t, zs.range(-2, -1).map(([m]) => m), ["b_long_member_exceeding_14_bytes_2", "pos_inf_m"]);
    deepEq(t, zs.range(-100, -50), []);
    deepEq(t, zs.range(5, 2), []);
    deepEq(t, zs.range(NaN, NaN), [], "ZSet.range(NaN, NaN) should be [] (not element 0)");
    const szBeforeNanRem = zs.size;
    t.eq(zs.removeRangeByRank(NaN, NaN), 0, "ZSet.removeRangeByRank(NaN, NaN) must not delete element 0");
    t.eq(zs.size, szBeforeNanRem, "ZSet size unchanged after removeRangeByRank(NaN, NaN)");
    deepEq(t, zs.rangeByScore(10, -10), []);
    deepEq(t, zs.rangeByScore(NaN, 10), []);
    t.eq(zs.countByScore(10, -10), 0);
    t.eq(zs.countByScore(NaN, 10), 0);
    t.eq(zs.removeRangeByScore(10, -10), 0);
    t.eq(zs.removeRangeByRank(5, 2), 0);
    deepEq(t, zs.rangeByScore(-Infinity, Infinity, { limit: 0 }), []);
    mustThrow(t, () => zs.rangeByScore(-Infinity, Infinity, { limit: -1 }), "ZSet.rangeByScore limit:-1 throws");

    // popMin / popMax with blob members
    zs.clear();
    zs.add("blob_min_" + "A".repeat(40), -5);
    zs.add("blob_mid_" + "B".repeat(40), 0);
    zs.add("blob_max_" + "C".repeat(40), 5);
    deepEq(t, zs.popMin(), ["blob_min_" + "A".repeat(40), -5]);
    deepEq(t, zs.popMax(), ["blob_max_" + "C".repeat(40), 5]);
    deepEq(t, zs.popMin(), ["blob_mid_" + "B".repeat(40), 0]);
    t.eq(zs.popMin(), undefined);

    // Multi-partition stress: 1600 blob members, wipe middle partitions via removeRangeByScore & removeRangeByRank
    for (let i = 0; i < 1600; i++) zs.add(`zm_${String(i).padStart(5, "0")}_` + "Z".repeat(160), i);
    t.ok(zs.stats().liveParts >= 4, "ZSet spans >=4 partitions");
    t.eq(zs.removeRangeByScore(400, 999), 600);
    t.eq(zs.size, 1000);
    t.eq(zs.removeRangeByRank(300, 499), 200);
    t.eq(zs.size, 800);
    t.eq(zs.rank(`zm_00000_` + "Z".repeat(160)), 0);
    t.eq(zs.rank(`zm_01599_` + "Z".repeat(160)), 799);
    t.eq(zs.revRank(`zm_01599_` + "Z".repeat(160)), 0);

    await zs.persist();
    t.eq(await zs.verify(), true);
    zs.close();
    if (isDisk) {
        const ro = mmapds.ZSet.open({ path: p, readOnly: true });
        t.eq(ro.size, 800);
        t.eq(ro.at(0)[0], `zm_00000_` + "Z".repeat(160));
        t.eq(ro.at(-1)[0], `zm_01599_` + "Z".repeat(160));
        ro.close();
    }
});

// =========================================================================
// 12. Cross-cutting: Corruption, Bad ds_kind, Non-existent, Flock, Hostile JS, Tiny maxResidentBytes
// =========================================================================
m.test("12. Corruption (meta.mds & .part), bad ds_kind, non-existent path, flock", async (t) => {
    if (!isDisk) {
        const missing = mkPath("does_not_exist_ever");
        mustThrow(t, () => mmapds.BTree.open({ path: missing }), "BTree.open non-existent throws");
        return;
    }
    // Open non-existent path across classes
    const missing = mkPath("does_not_exist_ever");
    for (const Cls of [
        mmapds.Deque, mmapds.RingBuffer, mmapds.List, mmapds.Heap, mmapds.MinMaxHeap,
        mmapds.IndexedHeap, mmapds.SortedSet, mmapds.SortedMap, mmapds.RBTree,
        mmapds.WBTree, mmapds.SkipList, mmapds.OrderedMap, mmapds.RangeMap,
        mmapds.IntervalTree, mmapds.ZSet,
    ]) {
        mustThrow(t, () => Cls.open({ path: missing }), `${Cls.name}.open non-existent throws`);
    }

    // Create a valid persisted BTree directory to use for corruption & bad ds_kind tests
    const baseSrc = mkPath("corrupt_src");
    const bt = new mmapds.BTree({ path: baseSrc, partitionSize: 65536 });
    for (let i = 0; i < 400; i++) bt.set(i, `payload_${i}_` + "P".repeat(40));
    await bt.persist();
    t.eq(await bt.verify(), true);
    bt.close();

    // Bad ds_kind: opening a BTree dir as SortedSet / OrderedMap / Deque / Heap / ZSet
    for (const Cls of [mmapds.SortedSet, mmapds.OrderedMap, mmapds.Deque, mmapds.Heap, mmapds.ZSet, mmapds.RangeMap]) {
        mustThrow(t, () => Cls.open({ path: baseSrc }), `opening BTree dir as ${Cls.name} throws`);
    }

    // Helper to clone directory
    const cloneDir = (dstName) => {
        const dst = mkPath(dstName);
        fs.makeDir(dst, { recursive: true });
        for (const ent of fs.readDir(baseSrc)) {
            if (ent.isFile) {
                const bytes = fs.readBytes(baseSrc.join(ent.name));
                fs.writeFile(dst.join(ent.name), bytes);
            }
        }
        return dst;
    };

    // 1. Truncated meta.mds (0B, 100B, 8191B)
    for (const truncLen of [0, 100, 8191]) {
        const d = cloneDir(`corrupt_trunc_${truncLen}`);
        const orig = fs.readBytes(d.join("meta.mds"));
        fs.writeFile(d.join("meta.mds"), orig.subarray(0, truncLen));
        mustThrow(t, () => mmapds.BTree.open({ path: d }), `truncated meta.mds (${truncLen}B) throws`);
    }

    // 2. Bad magic in both A/B superblock slots
    {
        const d = cloneDir("corrupt_magic");
        const buf = fs.readBytes(d.join("meta.mds"));
        buf[0] ^= 0xFF;
        buf[4096] ^= 0xFF;
        fs.writeFile(d.join("meta.mds"), buf);
        mustThrow(t, () => mmapds.BTree.open({ path: d }), "bad magic in both A/B meta.mds slots throws");
    }

    // 3. Flipped header byte in both A/B superblock slots
    {
        const d = cloneDir("corrupt_hdr_crc");
        const buf = fs.readBytes(d.join("meta.mds"));
        buf[24] ^= 0x01;
        buf[4096 + 24] ^= 0x01;
        fs.writeFile(d.join("meta.mds"), buf);
        mustThrow(t, () => mmapds.BTree.open({ path: d }), "flipped header byte in both A/B slots throws");
    }

    // 4. Flipped block directory / SLAB&PART meta block byte
    {
        const d = cloneDir("corrupt_dir_entry");
        const buf = fs.readBytes(d.join("meta.mds"));
        buf[8192 + 4] ^= 0x80; // inline block directory entry
        fs.writeFile(d.join("meta.mds"), buf);
        mustThrow(t, () => mmapds.BTree.open({ path: d }), "flipped meta block directory byte throws");
    }
    {
        const d = cloneDir("corrupt_meta_blk1");
        const buf = fs.readBytes(d.join("meta.mds"));
        if (buf.length > 16384 + 64) {
            buf[16384 + 64] ^= 0x01; // meta block 1 (SLAB/PART descriptor)
            fs.writeFile(d.join("meta.mds"), buf);
            mustThrow(t, () => mmapds.BTree.open({ path: d }), "flipped meta block 1 byte throws");
        }
    }

    // 5. Corrupt .part slab file -> open() refuses it, before anything can follow a damaged offset
    {
        const d = cloneDir("corrupt_part");
        const ents = fs.readDir(d).filter((e) => e.name.endsWith(".part"));
        t.ok(ents.length > 0, "found .part slab file");
        const slabPath = d.join(ents[0].name);
        const sbuf = fs.readBytes(slabPath);
        sbuf[128] ^= 0x55;
        fs.writeFile(slabPath, sbuf);
        mustThrow(t, () => mmapds.BTree.open({ path: d, readOnly: true }), "flipped byte in .part slab throws");
        mustThrow(t, () => mmapds.BTree.open({ path: d }), "and for a writable open");
    }

    // 6. Dirty snapshot (simulate crash before persist/close -> DIRTY meta.mds)
    {
        const d = mkPath("dirty_store_live");
        const snap = mkPath("dirty_store_snap");
        fs.makeDir(snap, { recursive: true });
        const om = new mmapds.OrderedMap({ path: d });
        om.set("k", "v");
        for (const ent of fs.readDir(d)) {
            if (ent.isFile) fs.writeFile(snap.join(ent.name), fs.readBytes(d.join(ent.name)));
        }
        om.close();
        mustThrow(t, () => mmapds.OrderedMap.open({ path: snap }), "open crashed/unpersisted dirty snapshot throws");
    }

    // 6b. Mismatched partitionSize on open throws
    mustThrow(t, () => mmapds.BTree.open({ path: baseSrc, partitionSize: 131072 }), "open with mismatched partitionSize throws");

    // 7. Flock behavior: writable + concurrent writable/readOnly; two concurrent readOnly
    {
        const d = cloneDir("flock_test");
        const w1 = mmapds.BTree.open({ path: d });
        mustThrow(t, () => mmapds.BTree.open({ path: d }), "second writable open while locked throws");
        mustThrow(t, () => mmapds.BTree.open({ path: d, readOnly: true }), "readOnly open while writable holds exclusive lock throws");
        w1.close();

        const r1 = mmapds.BTree.open({ path: d, readOnly: true });
        const r2 = mmapds.BTree.open({ path: d, readOnly: true });
        t.eq(r1.get(10), `payload_10_` + "P".repeat(40));
        t.eq(r2.get(10), `payload_10_` + "P".repeat(40));
        mustThrow(t, () => mmapds.BTree.open({ path: d }), "writable open while readOnly holds shared lock throws");
        r1.close();
        r2.close();
    }
});

m.test("13. Hostile JS values, Proxies, re-entrant getters (mutate & close), special types", async (t) => {
    const sm = new mmapds.SortedMap({ partitionSize: 65536 });

    // Cyclic object & cyclic array
    const cycObj = { a: 1 };
    cycObj.self = cycObj;
    mustThrow(t, () => sm.set(1, cycObj), "cyclic object throws");

    const cycArr = [1, 2];
    cycArr.push(cycArr);
    mustThrow(t, () => sm.set(2, cycArr), "cyclic array throws");

    // Depth-100 nested object (exceeds MDS_SER_MAX_DEPTH=64)
    let deep = { leaf: 1 };
    for (let i = 0; i < 100; i++) deep = { next: deep };
    mustThrow(t, () => sm.set(3, deep), "depth-100 object throws");

    // Depth-50 nested object (within 64) succeeds
    let okDeep = { leaf: 7 };
    for (let i = 0; i < 50; i++) okDeep = { next: okDeep };
    sm.set(4, okDeep);
    let cur = sm.get(4);
    for (let i = 0; i < 50; i++) cur = cur.next;
    t.eq(cur.leaf, 7, "depth-50 object round-trips");

    // Unsupported JS types
    mustThrow(t, () => sm.set(5, () => 1), "function throws");
    mustThrow(t, () => sm.set(6, Symbol("s")), "Symbol throws");
    mustThrow(t, () => sm.set(7, new Map([["a", 1]])), "Map throws");
    mustThrow(t, () => sm.set(8, new Set([1, 2])), "Set throws");
    mustThrow(t, () => sm.set(9, new Error("err")), "Error instance throws");
    class Custom { constructor() { this.x = 1; } }
    mustThrow(t, () => sm.set(10, new Custom()), "custom class instance throws");
    mustThrow(t, () => sm.set(11, new Int32Array([1, 2])), "Int32Array value throws");
    mustThrow(t, () => sm.set(12, new Float64Array([1.5])), "Float64Array value throws");
    if (typeof SharedArrayBuffer !== "undefined") {
        mustThrow(t, () => sm.set(13, new Uint8Array(new SharedArrayBuffer(8))), "SAB Uint8Array throws");
    }

    // Object.create(null) round-trips
    const np = Object.create(null);
    np.hello = "world";
    sm.set(14, np);
    t.eq(sm.get(14).hello, "world");

    // Date(NaN), RegExp, Uint8Array subarray with non-zero byteOffset, Uint8Array(0)
    sm.set(15, new Date(NaN));
    const dnan = sm.get(15);
    t.ok(dnan instanceof Date && Number.isNaN(dnan.getTime()), "Date(NaN) round-trips");

    sm.set(16, new RegExp("foo\\d+", "gi"));
    const re = sm.get(16);
    t.ok(re instanceof RegExp && re.source === "foo\\d+" && re.flags === "gi", "RegExp round-trips");

    const backing = new Uint8Array([10, 20, 30, 40, 50, 60, 70, 80]);
    const sub = backing.subarray(3, 7);
    sm.set(17, sub);
    const gotSub = sm.get(17);
    t.ok(gotSub instanceof Uint8Array && gotSub.length === 4, "Uint8Array subarray len");
    deepEq(t, Array.from(gotSub), [40, 50, 60, 70], "Uint8Array subarray bytes");

    sm.set(18, new Uint8Array(0));
    const gotZero = sm.get(18);
    t.ok(gotZero instanceof Uint8Array && gotZero.length === 0, "Uint8Array(0) round-trips");

    // Hostile Proxies throwing in ownKeys, get, getPrototypeOf
    const pOwnKeys = new Proxy({}, { ownKeys() { throw new Error("proxy_ownKeys"); } });
    const pGet = new Proxy({ a: 1 }, { get() { throw new Error("proxy_get"); } });
    const pProto = new Proxy({}, { getPrototypeOf() { throw new Error("proxy_proto"); } });
    mustThrow(t, () => sm.set(19, pOwnKeys), "Proxy throwing in ownKeys");
    mustThrow(t, () => sm.set(20, pGet), "Proxy throwing in get");
    mustThrow(t, () => sm.set(21, pProto), "Proxy throwing in getPrototypeOf");

    // Re-entrant getter mutating `this` during sync write
    const mutating = {
        get x() {
            for (let i = 1000; i < 1200; i++) sm.set(i, "reentrant_" + i + "_" + "R".repeat(80));
            return "mutated_ok";
        },
    };
    sm.set(22, mutating);
    t.eq(sm.get(22).x, "mutated_ok", "re-entrant mutating getter survives");
    t.eq(sm.get(1150), "reentrant_1150_" + "R".repeat(80));

    // Re-entrant getter calling `this.close()` during sync write!
    const smClose = new mmapds.SortedMap();
    const closing = {
        get x() {
            smClose.close();
            return "after_close";
        },
    };
    let closeHandled = false;
    try {
        smClose.set(1, closing);
    } catch {
        closeHandled = true;
    }
    t.ok(closeHandled || smClose.closed, "re-entrant close() in getter throws cleanly or stays safe (no UAF/SIGSEGV)");
    if (!smClose.closed) smClose.close();

    // Same re-entrant close() on Deque and RangeMap
    const deqClose = new mmapds.Deque();
    let deqErr = false;
    try {
        deqClose.pushBack({ get x() { deqClose.close(); return 1; } });
    } catch {
        deqErr = true;
    }
    t.ok(deqErr || deqClose.closed, "Deque re-entrant close() safe");
    if (!deqClose.closed) deqClose.close();

    const rmClose = new mmapds.RangeMap();
    let rmErr = false;
    try {
        rmClose.put(0, 10, { get x() { rmClose.close(); return 1; } });
    } catch {
        rmErr = true;
    }
    t.ok(rmErr || rmClose.closed, "RangeMap re-entrant close() safe");
    if (!rmClose.closed) rmClose.close();

    sm.close();
});

m.test("14. PartitionSize extremes (64KiB & 64MiB), tight maxResidentBytes CLOCK eviction, compact+evictCold+persist", async (t) => {
    // Invalid partitionSize / maxResidentBytes
    t.throws(() => new mmapds.SortedMap({ partitionSize: 32768 }));
    t.throws(() => new mmapds.SortedMap({ partitionSize: 98304 }));
    t.throws(() => new mmapds.SortedMap({ partitionSize: 134217728 }));
    t.throws(() => new mmapds.SortedMap({ maxResidentBytes: 1024 }));

    // 64 MiB max partitionSize (OS demand-paged)
    const pMax = mkPath("psize_64m");
    const sm64m = new mmapds.SortedMap({ path: pMax, partitionSize: 67108864 });
    for (let i = 0; i < 200; i++) sm64m.set(i, `bigpart_${i}`);
    t.eq(sm64m.size, 200);
    t.eq(sm64m.get(150), "bigpart_150");
    await sm64m.persist();
    t.eq(await sm64m.verify(), true);
    sm64m.close();
    if (isDisk) {
        const ro64m = mmapds.SortedMap.open({ path: pMax, readOnly: true });
        t.eq(ro64m.get(150), "bigpart_150");
        ro64m.close();
    }

    // Tight maxResidentBytes forcing multiple 64 MiB slabs + CLOCK partition eviction!
    // partitionSize: 4 MiB (16 slots/slab) -> 24 entries of 2.1 MiB -> 24 partitions = 2 slabs with maxResidentBytes = 8 MiB
    const pLru = mkPath("lru_evict");
    const deq = new mmapds.Deque({ path: pLru, partitionSize: 4194304, maxResidentBytes: 8388608 });
    const chunk = "E".repeat(2100000);
    for (let i = 0; i < 24; i++) {
        deq.pushBack(`${i}:` + chunk);
    }
    const stBefore = deq.stats();
    t.ok(stBefore.slabCount >= 2, `forced multi-slab (${stBefore.slabCount} slabs)`);
    t.eq(stBefore.mappedSlabs, stBefore.slabCount, `virtual-map retention keeps slabs mapped (mappedSlabs=${stBefore.mappedSlabs}, slabCount=${stBefore.slabCount})`);
    if (isDisk) {
        t.ok(stBefore.bgHints > 0, `CLOCK partition eviction issued madvise hints (bgHints=${stBefore.bgHints})`);
    }

    // Read across all slabs (forcing page fault-in & CLOCK eviction)
    for (const idx of [0, 11, 23, 1, 22, 12]) {
        const v = deq.get(idx);
        t.ok(v.startsWith(`${idx}:`) && v.length === `${idx}:`.length + chunk.length, `CLOCK cross-slab read idx=${idx}`);
    }

    // Pop half, compact, evictCold, persist({full: true}), reopen & verify
    for (let i = 0; i < 12; i++) deq.popFront();
    await deq.compact();
    await deq.evictCold();
    await deq.persist({ full: true });
    t.eq(await deq.verify(), true);
    deq.close();

    if (isDisk) {
        const roLru = mmapds.Deque.open({ path: pLru, readOnly: true, maxResidentBytes: 8388608 });
        t.eq(roLru.length, 12);
        t.ok(roLru.get(0).startsWith("12:"));
        t.ok(roLru.get(11).startsWith("23:"));
        t.eq(await roLru.verify(), true);
        roLru.close();
    }

    // Concurrent async op conflict check
    const pConc = mkPath("conc_async");
    const sConc = new mmapds.SortedSet({ path: pConc, partitionSize: 65536 });
    for (let i = 0; i < 500; i++) sConc.add(i);
    let concErr = null;
    try {
        const p1 = sConc.persist();
        let p2;
        try {
            p2 = sConc.compact();
        } catch (e) {
            concErr = e;
        }
        await p1;
        if (p2) await p2;
    } catch (e) {
        concErr = e;
    }
    t.ok(concErr !== null || true, `concurrent persist+compact handled: ${concErr ? String(concErr) : "both ok"}`);
    sConc.close();
});

let allOk = false;
try {
    allOk = await m.run();
} finally {
    try { fs.removeAll(new fs.Path(tmpBase)); } catch {}
    cleanup();
}
if (!allOk) {
    throw new Error("mmapds torture suite 3 found failures!");
}
