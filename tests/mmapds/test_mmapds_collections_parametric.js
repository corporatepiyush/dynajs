// covers: contract dyna:mmapds.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as DS from "dyna:mmapds";

const t = suite("mmapds-collections-parametric");
const tr = createTracker("mmapds-collections");

t.test("LRU, Multiset, Multimap, BiMap, Table, ConsistentHash", async (a) => {
    const lru = new DS.LRU({ capacity: 3, ttlMs: 10000 });
    lru.put("a", 1).set("b", 2, { ttl: 5000 }).setWithTTL("c", 3, 5000);
    a.eq(lru.size, 3);
    a.eq(lru.capacity, 3);
    a.eq(lru.peek("a"), 1);
    a.eq(lru.get("a"), 1);
    lru.put("d", 4);
    a.eq(lru.has("b"), false, "LRU evicted least recently used");
    a.ok(lru.getRemainingTTL("c") > 0);
    a.eq(lru.entries().length, 3);
    a.eq(lru.rentries().length, 3);
    a.eq(lru.keys().length, 3);
    a.eq(lru.values().length, 3);
    a.eq(lru.delete("c"), true);
    a.eq(typeof lru.purgeExpired(), "number");
    a.ok(lru.cacheStats.hits >= 1);
    a.eq(typeof lru.storeStats().isDisk, "boolean");
    lru.clear();
    lru.close();

    const ms = new DS.Multiset();
    a.eq(ms.add("x", 3), 3);
    a.eq(ms.add("y", 2), 2);
    a.eq(ms.size, 2);
    a.eq(ms.totalSize, 5);
    a.eq(ms.remove("x", 1), 2);
    a.eq(ms.count("x"), 2);
    ms.setCount("z", 4);
    a.eq(ms.has("z"), true);
    a.eq(ms.elementSet().length, 3);
    a.eq(ms.entrySet().length, 3);
    a.eq(ms.delete("y"), true);
    ms.clear();
    ms.close();

    const mm = new DS.Multimap();
    mm.put("k1", 10).put("k1", 20).put("k2", 30);
    a.eq(mm.size, 3);
    a.eq(mm.keyCount, 2);
    a.deep(mm.get("k1"), [10, 20]);
    a.eq(mm.count("k1"), 2);
    a.eq(mm.removeAt("k1", 0), 10);
    a.eq(mm.keys().length, 2);
    a.eq(mm.entries().length, 2);
    a.eq(mm.delete("k1"), 1);
    mm.close();

    const bm = new DS.BiMap();
    bm.set("a", "1").set("b", "2");
    a.eq(bm.get("a"), "1");
    a.eq(bm.keyOf("2"), "b");
    a.eq(bm.has("a"), true);
    a.eq(bm.hasValue("1"), true);
    bm.forceSet("c", "1");
    a.eq(bm.has("a"), false);
    a.eq(bm.keyOf("1"), "c");
    a.eq(bm.entries().length, 2);
    a.eq(bm.inverseEntries().length, 2);
    a.eq(bm.delete("c"), true);
    a.eq(bm.deleteValue("2"), true);
    bm.clear();
    bm.close();

    const tbl = new DS.Table();
    tbl.put("r1", "c1", 1).put("r1", "c2", 2).put("r2", "c1", 3);
    a.eq(tbl.size, 3);
    a.eq(tbl.get("r1", "c2"), 2);
    a.eq(tbl.has("r2", "c1"), true);
    a.eq(tbl.row("r1").length, 2);
    a.eq(tbl.column("c1").length, 2);
    a.eq(tbl.cells().length, 3);
    a.eq(tbl.delete("r1", "c1"), true);
    tbl.clear();
    tbl.close();

    const ch = new DS.ConsistentHash({ replicas: 32, seed: 42 });
    ch.addNode("n1", 1).addNode("n2", 2).addNode("n3", 1);
    a.eq(ch.size, 3);
    a.eq(ch.hasNode("n2"), true);
    a.ok(ch.nodes().includes("n1"));
    a.ok(ch.entries().length === 3);
    const target = ch.get("user:123");
    a.ok(["n1", "n2", "n3"].includes(target));
    a.eq(ch.getN("user:123", 2).length, 2);
    a.eq((await ch.getMany(["a", "b", "c"])).length, 3);
    const jb = DS.ConsistentHash.jump("key-1", 10);
    a.ok(jb >= 0 && jb < 10);
    a.eq(ch.removeNode("n3"), true);
    ch.clear();
    ch.close();
    tr.hitN("roundtrip", 34, "LRU/Multi/BiMap/Table/CH");
});

t.test("Deque, RingBuffer, List, Heap, MinMaxHeap, IndexedHeap + randomized invariants", async (a) => {
    const dq = new DS.Deque();
    dq.pushBack(2); dq.pushFront(1); dq.pushBackMany([3, 4]); dq.pushFrontMany([0]);
    a.eq(dq.length, 5);
    a.eq(dq.peekFront(), 0);
    a.eq(dq.peekBack(), 4);
    a.eq(dq.get(2), 2);
    dq.rotate(1);
    a.eq(dq.peekMany(0, 2).length, 2);
    a.eq(dq.shiftMany(2).length, 2);
    a.eq(dq.popMany(1).length, 1);
    a.eq(dq.toArray().length, 2);
    dq.clear();
    dq.close();

    const rb = new DS.RingBuffer({ capacity: 4 });
    rb.pushMany([1, 2, 3, 4]);
    a.eq(rb.full, true);
    a.eq(rb.capacity, 4);
    rb.push(5);
    a.deep(rb.toArray(), [2, 3, 4, 5]);
    a.eq(rb.shift(), 2);
    a.eq(rb.pop(), 5);
    rb.clear();
    rb.close();

    const lst = new DS.List();
    lst.pushBack(1); lst.pushBackMany([2, 3]); lst.pushFront(0); lst.pushFrontMany([-1]);
    a.eq(lst.front(), -1);
    a.eq(lst.back(), 3);
    lst.reverse();
    a.eq(lst.front(), 3);
    a.eq(lst.popFrontMany(2).length, 2);
    a.eq(lst.popBackMany(1).length, 1);
    lst.clear();
    lst.close();

    const hp = new DS.Heap();
    hp.push(30); hp.push(10); hp.push(20);
    await hp.pushMany([5, 25]);
    a.eq(hp.peek(), 5);
    a.eq(hp.pop(), 5);
    a.eq(hp.pushPop(1), 1);
    a.eq(hp.replace(50), 10);
    a.eq((await hp.topN(2)).length, 2);
    a.deep(await hp.toSortedArray(), [20, 25, 30, 50]);
    a.deep(hp.popMany(2), [20, 25]);
    hp.clear();
    hp.close();

    const mmh = new DS.MinMaxHeap();
    mmh.push(10, "a").push(50, "c").push(20, "b");
    await mmh.pushMany([5, 60], ["min", "max"]);
    a.eq(mmh.peekMin(), "min");
    a.eq(mmh.peekMax(), "max");
    a.eq(mmh.peekMinPriority(), 5);
    a.eq(mmh.peekMaxPriority(), 60);
    a.eq(mmh.popMin(), "min");
    a.eq(mmh.popMax(), "max");
    a.eq((await mmh.toSortedArray()).length, 3);
    a.eq(mmh.popMinMany(1).length, 1);
    a.eq(mmh.popMaxMany(1).length, 1);
    mmh.clear();
    mmh.close();

    const ih = new DS.IndexedHeap({ max: false });
    ih.push(1, 30).push(2, 10).push(3, 20);
    await ih.pushMany([4, 5], [40, 50]);
    a.eq(ih.peek(), 2);
    a.eq(ih.peekPriority(), 10);
    a.eq(ih.has(3), true);
    a.eq(ih.priority(3), 20);
    await ih.decreaseKeyMany([3], [5]);
    a.eq(ih.peek(), 3);
    await ih.updateMany([4], [1]);
    a.eq(ih.peek(), 4);
    a.eq((await ih.priorityMany([3, 4]))[1], 1);
    a.deep(Array.from(await ih.hasMany([4, 99])), [1, 0]);
    a.deep(ih.popEntry(), [4, 1]);
    a.eq(ih.pop(), 3);
    a.eq((await ih.topN(2)).length, 2);
    a.eq(ih.popUntil(25).length, 1);
    a.eq(ih.delete(5), true);
    await ih.deleteMany([1]);
    ih.clear();
    ih.close();
    tr.hitN("roundtrip", 34, "Deque/Ring/List/Heaps");

    const rng = makeRng(5701);
    const hpR = new DS.Heap();
    const ref = [];
    for (let i = 0; i < sanScale(440, 160); i++) {
        if (rng.int(3) < 2 || ref.length === 0) {
            const v = rng.range(-1000, 1000);
            hpR.push(v);
            ref.push(v);
            ref.sort((x, y) => x - y);
        } else {
            a.eq(hpR.pop(), ref.shift());
        }
        a.eq(hpR.size, ref.length);
        a.eq(hpR.peek(), ref[0]);
        tr.hit("random", "Heap.modelCheck");
    }
    hpR.close();
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
