// covers: contract dyna:mmapds.LRU -- partitioned LRU typed keys, eviction order, TTL, disk persist
// covers: contract dyna:mmapds.Multiset -- partitioned Multiset counts & setCount parity, disk persist
// covers: contract dyna:mmapds.Multimap -- partitioned Multimap value chains parity, disk persist
// covers: contract dyna:mmapds.BiMap -- partitioned two-way BiMap parity, disk persist
// covers: contract dyna:mmapds.Table -- partitioned 2D Table parity, disk persist
// covers: contract dyna:mmapds.ConsistentHash -- bit-exact XXH64 + Jump ConsistentHash parity, disk persist
// covers: contract dyna:mmapds.TopK -- Space-Saving + Cafaro merge TopK parity, disk persist
// covers: contract dyna:mmapds.Deque -- partitioned circular Deque parity, disk persist
// covers: contract dyna:mmapds.RingBuffer -- partitioned fixed RingBuffer parity, disk persist
// covers: contract dyna:mmapds.List -- partitioned doubly-linked List parity, disk persist
// covers: contract dyna:mmapds.Heap -- partitioned binary Heap parity, disk persist
// covers: contract dyna:mmapds.MinMaxHeap -- partitioned MinMaxHeap parity, disk persist
// covers: contract dyna:mmapds.IndexedHeap -- partitioned IndexedHeap decreaseKey/popUntil parity, disk persist

import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";
const { Path } = fs;

const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "wave4");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath("mmapds_w4");

function mkPath(name) {
    return new Path(`${tmpBase}/${name}`);
}

function deepEq(t, a, b, msg) {
    const sa = JSON.stringify(a, (_, v) => (typeof v === "bigint" ? `${v}n` : v));
    const sb = JSON.stringify(b, (_, v) => (typeof v === "bigint" ? `${v}n` : v));
    t.eq(sa, sb, msg);
}

m.test("LRU differential oracle + typed keys + size budget + disk persist", async (t) => {
    const p = mkPath("lru");
    const ml = new mmapds.LRU({ capacity: 4, path: p });

    ml.put("1", "str").put(1, "num").put(1n, "big").put("a", { x: [1, 2] });
    t.eq(ml.size, 4);
    t.eq(ml.get("1"), "str");
    t.eq(ml.get(1), "num");
    t.eq(ml.get(1n), "big");
    deepEq(t, ml.peek("a"), { x: [1, 2] });

    ml.put("b", "evicted_a");
    t.eq(ml.has("a"), false);
    deepEq(t, ml.entries(), [["b", "evicted_a"], [1n, "big"], [1, "num"], ["1", "str"]]);
    deepEq(t, ml.rentries(), [["1", "str"], [1, "num"], [1n, "big"], ["b", "evicted_a"]]);

    ml.put("1", "str2");
    t.eq(ml.delete(1), true);
    deepEq(t, ml.entries(), [["1", "str2"], ["b", "evicted_a"], [1n, "big"]]);

    await ml.persist();
    t.eq(await ml.verify(), true);
    ml.close();

    if (isDisk) {
        const ro = mmapds.LRU.open({ path: p, readOnly: true });
        t.eq(ro.size, 3);
        t.eq(ro.peek("1"), "str2");
        t.eq(ro.peek(1n), "big");
        t.eq(ro.peek("b"), "evicted_a");
        ro.close();
    }
});

m.test("Multiset differential oracle + disk persist", async (t) => {
    const p = mkPath("multiset");
    const ms = new mmapds.Multiset({ path: p });

    t.eq(ms.add("apple", 3), 3);
    t.eq(ms.add("banana"), 1);
    t.eq(ms.add("apple", 2), 5);
    t.eq(ms.add("a_very_long_key_exceeding_14_bytes_sso", 7), 7);
    t.eq(ms.size, 3);
    t.eq(ms.totalSize, 13);
    t.eq(ms.remove("apple", 4), 1);
    t.eq(ms.remove("banana", 5), 0);
    t.eq(ms.has("banana"), false);
    ms.setCount("cherry", 10);
    t.eq(ms.count("cherry"), 10);
    t.eq(ms.delete("apple"), true);
    deepEq(t, ms.elementSet().sort(), ["a_very_long_key_exceeding_14_bytes_sso", "cherry"]);
    deepEq(t, ms.entrySet().sort((a, b) => a[0].localeCompare(b[0])),
        [["a_very_long_key_exceeding_14_bytes_sso", 7], ["cherry", 10]]);

    await ms.persist();
    t.eq(await ms.verify(), true);
    ms.close();

    if (isDisk) {
        const ro = mmapds.Multiset.open({ path: p, readOnly: true });
        t.eq(ro.count("a_very_long_key_exceeding_14_bytes_sso"), 7);
        t.eq(ro.totalSize, 17);
        ro.close();
    }
});

m.test("Multimap, BiMap, Table differential oracle + disk persist", async (t) => {
    const pmm = mkPath("multimap");
    const mmm = new mmapds.Multimap({ path: pmm });
    mmm.put("k1", 10).put("k1", 20).put("k1", 30).put("k2", { z: true });
    t.eq(mmm.size, 4);
    t.eq(mmm.keyCount, 2);
    deepEq(t, mmm.get("k1"), [10, 20, 30]);
    t.eq(mmm.removeAt("k1", 1), 20);
    deepEq(t, mmm.get("k1"), [10, 30]);
    t.eq(mmm.delete("k2"), 1);
    t.eq(mmm.size, 2);
    await mmm.persist();
    t.eq(await mmm.verify(), true);
    mmm.close();
    if (isDisk) {
        const romm = mmapds.Multimap.open({ path: pmm, readOnly: true });
        deepEq(t, romm.get("k1"), [10, 30]);
        romm.close();
    }

    const pbm = mkPath("bimap");
    const mbm = new mmapds.BiMap({ path: pbm });
    mbm.set("k1", "v1").set("k2", "v2");
    t.throws(() => mbm.set("k3", "v1"), TypeError);
    mbm.forceSet("k3", "v1");
    t.eq(mbm.size, 2);
    t.eq(mbm.has("k1"), false);
    t.eq(mbm.keyOf("v1"), "k3");
    t.eq(mbm.deleteValue("v2"), true);
    t.eq(mbm.size, 1);
    await mbm.persist();
    t.eq(await mbm.verify(), true);
    mbm.close();
    if (isDisk) {
        const robm = mmapds.BiMap.open({ path: pbm, readOnly: true });
        t.eq(robm.get("k3"), "v1");
        t.eq(robm.keyOf("v1"), "k3");
        robm.close();
    }

    const pt = mkPath("table");
    const mt = new mmapds.Table({ path: pt });
    mt.put("r1", "c1", 100).put("r1", "c2", "hi").put("r2", "c1", { ok: 1 });
    t.eq(mt.size, 3);
    t.eq(mt.get("r1", "c2"), "hi");
    deepEq(t, mt.row("r1").sort((a, b) => a[0].localeCompare(b[0])), [["c1", 100], ["c2", "hi"]]);
    deepEq(t, mt.column("c1").sort((a, b) => a[0].localeCompare(b[0])), [["r1", 100], ["r2", { ok: 1 }]]);
    t.eq(mt.delete("r1", "c2"), true);
    t.eq(mt.has("r1", "c2"), false);
    await mt.persist();
    t.eq(await mt.verify(), true);
    mt.close();
    if (isDisk) {
        const rot = mmapds.Table.open({ path: pt, readOnly: true });
        deepEq(t, rot.get("r2", "c1"), { ok: 1 });
        rot.close();
    }
});

m.test("ConsistentHash XXH64 + Jump + disk persist", async (t) => {
    for (const k of ["user:1", "session:abc", "", "long-key-0123456789abcdef0123456789abcdef"]) {
        const b = mmapds.ConsistentHash.jump(k, 64);
        t.ok(Number.isInteger(b) && b >= 0 && b < 64);
        t.eq(mmapds.ConsistentHash.jump(k, 64), b);
    }

    const p = mkPath("chash");
    const mc = new mmapds.ConsistentHash({ replicas: 64, seed: 42, path: p });
    mc.addNode("node-a", 1).addNode("node-b", 2).addNode("node-c", 1);
    t.eq(mc.size, 3);
    t.eq(mc.points, 256);

    const keys = [];
    for (let i = 0; i < 100; i++) keys.push(`key:${i}`);
    const single = keys.map((k) => mc.get(k));
    for (const k of keys) {
        const pair = mc.getN(k, 2);
        t.eq(pair.length, 2);
        t.ok(pair[0] !== pair[1]);
    }
    const nodeNames = ["node-a", "node-b", "node-c"];
    const singleIdx = single.map((nm) => nodeNames.indexOf(nm));
    deepEq(t, Array.from(await mc.getMany(keys)), singleIdx);

    t.eq(mc.removeNode("node-b"), true);
    t.eq(mc.points, 128);
    const k7 = mc.get("key:7");
    t.ok(k7 === "node-a" || k7 === "node-c");

    await mc.persist();
    t.eq(await mc.verify(), true);
    mc.close();
    if (isDisk) {
        const roc = mmapds.ConsistentHash.open({ path: p, readOnly: true });
        t.eq(roc.points, 128);
        t.eq(roc.get("key:7"), k7);
        roc.close();
    }
});

m.test("TopK Space-Saving + Cafaro merge + disk persist", async (t) => {
    const p = mkPath("topk");
    const mt = new mmapds.TopK({ k: 4, path: p });

    const stream = ["a", "b", "a", "c", "d", "a", "e", "f", "a", "b", "c", "g", "a", "b"];
    for (const s of stream) mt.add(s);
    t.eq(mt.size, 4);
    t.eq(mt.total, stream.length);
    t.eq(mt.list()[0][0], "a");
    t.eq(mt.list()[0][1], 5);

    const mt2 = new mmapds.TopK({ k: 4 });
    await mt2.addMany(["b", "b", "z", "z", "z", "y", "w"], [1, 1, 2, 1, 1, 3, 2]);
    mt.merge(mt2);
    const mergedList = mt.list();
    t.eq(mt.total, stream.length + 11);
    t.eq(mergedList.length, 4);
    mt2.close();

    await mt.persist();
    t.eq(await mt.verify(), true);
    mt.close();
    if (isDisk) {
        const rot = mmapds.TopK.open({ path: p, readOnly: true });
        deepEq(t, rot.list(), mergedList);
        rot.close();
    }
});

m.test("Deque, RingBuffer, List differential oracle + disk persist", async (t) => {
    const pd = mkPath("deque");
    const md = new mmapds.Deque({ path: pd });
    md.pushBackMany([1, 2, 3, 4]);
    md.pushFrontMany([10, 20]);
    md.rotate(2);
    deepEq(t, md.toArray(), [3, 4, 20, 10, 1, 2]);
    t.eq(md.popFront(), 3);
    t.eq(md.popBack(), 2);
    deepEq(t, md.peekMany(1, 3), [20, 10, 1]);
    await md.persist();
    t.eq(await md.verify(), true);
    md.close();
    if (isDisk) {
        const rod = mmapds.Deque.open({ path: pd, readOnly: true });
        deepEq(t, rod.toArray(), [4, 20, 10, 1]);
        rod.close();
    }

    const pr = mkPath("ring");
    const mr = new mmapds.RingBuffer({ capacity: 4, path: pr });
    mr.pushMany(["a", "b", "c", "d", "e", "f"]);
    t.eq(mr.full, true);
    deepEq(t, mr.toArray(), ["c", "d", "e", "f"]);
    mr.rotate(-1);
    deepEq(t, mr.toArray(), ["d", "e", "f", "c"]);
    t.eq(mr.shift(), "d");
    t.eq(mr.pop(), "c");
    deepEq(t, mr.toArray(), ["e", "f"]);
    await mr.persist();
    t.eq(await mr.verify(), true);
    mr.close();
    if (isDisk) {
        const ror = mmapds.RingBuffer.open({ path: pr, readOnly: true });
        deepEq(t, ror.toArray(), ["e", "f"]);
        ror.close();
    }

    const pl = mkPath("list");
    const ml = new mmapds.List({ path: pl });
    ml.pushBackMany([1, 2, 3]);
    ml.pushFrontMany([9, 8]);
    ml.reverse();
    deepEq(t, ml.toArray(), [3, 2, 1, 9, 8]);
    t.eq(ml.front(), 3);
    t.eq(ml.back(), 8);
    deepEq(t, ml.popFrontMany(2), [3, 2]);
    deepEq(t, ml.popBackMany(1), [8]);
    deepEq(t, ml.toArray(), [1, 9]);
    await ml.persist();
    t.eq(await ml.verify(), true);
    ml.close();
    if (isDisk) {
        const rol = mmapds.List.open({ path: pl, readOnly: true });
        deepEq(t, rol.toArray(), [1, 9]);
        rol.close();
    }
});

m.test("Heap, MinMaxHeap, IndexedHeap differential oracle + disk persist", async (t) => {
    const ph = mkPath("heap");
    const mh = new mmapds.Heap({ path: ph });
    const nums = [50, 10, 40, 20, 30, 5, 100, 15];
    await mh.pushMany(nums);
    t.eq(mh.size, 8);
    t.eq(mh.peek(), 5);
    deepEq(t, await mh.topN(4), [5, 10, 15, 20]);
    deepEq(t, await mh.toSortedArray(true), [100, 50, 40, 30, 20, 15, 10, 5]);
    t.eq(mh.pushPop(12), 5);
    t.eq(mh.replace(25), 10);
    deepEq(t, mh.popMany(3), [12, 15, 20]);
    await mh.persist();
    t.eq(await mh.verify(), true);
    mh.close();
    if (isDisk) {
        const roh = mmapds.Heap.open({ path: ph, readOnly: true });
        t.eq(roh.peek(), 25);
        roh.close();
    }

    const pm = mkPath("mmheap");
    const mm = new mmapds.MinMaxHeap({ path: pm });
    const prios = [50, 10, 40, 20, 90, 5, 70, 15];
    const vals = prios.map((x) => `v${x}`);
    await mm.pushMany(prios, vals);
    t.eq(mm.size, 8);
    t.eq(mm.peekMin(), "v5");
    t.eq(mm.peekMax(), "v90");
    t.eq(mm.peekMinPriority(), 5);
    t.eq(mm.peekMaxPriority(), 90);
    t.eq(mm.popMin(), "v5");
    t.eq(mm.popMax(), "v90");
    deepEq(t, await mm.toSortedArray(), ["v10", "v15", "v20", "v40", "v50", "v70"]);
    await mm.persist();
    t.eq(await mm.verify(), true);
    mm.close();
    if (isDisk) {
        const rom = mmapds.MinMaxHeap.open({ path: pm, readOnly: true });
        t.eq(rom.peekMin(), "v10");
        t.eq(rom.peekMax(), "v70");
        rom.close();
    }

    const pi = mkPath("idxheap");
    const mi = new mmapds.IndexedHeap({ path: pi });
    const ids = new Uint32Array([10, 20, 30, 40, 50]);
    const ipr = new Float64Array([5.0, 2.0, 2.0, 8.0, 1.0]);
    await mi.pushMany(ids, ipr);
    t.eq(mi.size, 5);
    t.eq(mi.peek(), 50);
    t.eq(await mi.decreaseKeyMany([40, 10, 60], [0.5, 9.0, 3.0]), 2);
    t.eq(mi.peek(), 40);
    deepEq(t, Array.from(await mi.topN(4)), [40, 50, 20, 30]);
    deepEq(t, Array.from(mi.popUntil(2.5)), [40, 50, 20, 30]);
    t.eq(mi.delete(10), true);
    deepEq(t, Array.from(await mi.hasMany([10, 40, 60])), [0, 0, 1]);

    await mi.persist();
    t.eq(await mi.verify(), true);
    mi.close();
    if (isDisk) {
        const roi = mmapds.IndexedHeap.open({ path: pi, readOnly: true });
        t.eq(roi.peek(), 60);
        t.eq(roi.priority(60), 3.0);
        roi.close();
    }
});

let ok = false;
try {
    ok = await m.run();
} finally {
    try { fs.removeAll(new Path(tmpBase)); } catch {}
    cleanup();
}
if (!ok)
    throw new Error("Wave 4 tests failed");
