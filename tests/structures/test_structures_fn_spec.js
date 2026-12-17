// covers: contract dyna:structures.* -- function-level spec for dyna:structures classes, state machines, roundtrips, and adversarial checks
import {
    LRU,
    Heap,
    MinMaxHeap,
    SortedSet,
    SortedMap,
    BTree,
    RBTree,
    WBTree,
    SkipList,
    Deque,
    List,
    RingBuffer,
    BitSet,
    UnionFind,
    Fenwick,
    SegTree,
    BloomFilter,
    Trie,
    Multiset,
    Multimap,
    BiMap,
    ZSet,
    OrderedMap,
    RoaringBitmap,
    TDigest,
    TopK,
    CuckooFilter,
    IndexedHeap,
    SyntaxTree,
    Interner,
    XArray,
    PatriciaTrie,
    CSRGraph,
    RStarTree,
    SuffixArray,
    Table,
    RangeSet,
    RangeMap,
    IntervalTree,
    CountMinSketch,
    HyperLogLog,
    KDTree,
    BKDTree,
    ConsistentHash,
    InvertedIndex,
} from "dyna:structures";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, gen, verify } from "dyna:test";

const m = describeModule("dyna:structures");

let tmpDir = null;
let fileSeq = 0;
function tmpPath(name) {
    return new Path(`${tmpDir}/${name}_${++fileSeq}.dyns`);
}

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-struct-spec-");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

// ============================================================================
// 1. LRU
// ============================================================================
m.cls("LRU", (c) => {
    c.fn("core", (t) => {
        t.it("supports put, get, peek, has, delete, set, batch ops, clone, equals, iterators, stats", (a) => {
            const evicted = [];
            const lru = new LRU(3, { onEvict: (k, v) => evicted.push([k, v]) });
            a.expect(lru.capacity).toBe(3);
            a.expect(lru.size).toBe(0);

            lru.put("a", 1).put("b", 2).set("c", 3);
            a.expect(lru.size).toBe(3);
            a.expect(lru.peek("a")).toBe(1); // does not refresh
            a.expect(lru.has("b")).toBe(true);
            a.expect(lru.get("a")).toBe(1); // refreshes 'a' -> MRU: a, c, b
            lru.put("d", 4); // evicts 'b'
            a.expect(lru.has("b")).toBe(false);
            a.expect(evicted).toEqual([["b", 2]]);

            a.expect(lru.getMany(["d", "missing", "a"])).toEqual([4, undefined, 1]);
            a.expect(Array.from(lru.hasMany(["a", "b", "d"]))).toEqual([1, 0, 1]);
            a.expect(lru.deleteMany(["c", "missing"])).toBe(1);

            lru.setMany(["x", "y"], [10, 20]);
            a.expect(Array.from(lru.keys())).toEqual(["y", "x", "a"]);
            a.expect(Array.from(lru.rkeys())).toEqual(["a", "x", "y"]);
            a.expect(Array.from(lru.values())).toEqual([20, 10, 1]);
            a.expect(Array.from(lru.rvalues())).toEqual([1, 10, 20]);
            a.expect(Array.from(lru.rentries())).toEqual([["a", 1], ["x", 10], ["y", 20]]);

            const cp = lru.clone();
            a.expect(cp.equals(lru)).toBe(true);
            a.expect(lru.bytes).toBeGreaterThan(0);
            a.expect(lru.stats.size).toBe(3);
            a.expect(lru.stats.capacity).toBe(3);

            lru.shrinkToFit();
            lru.clear();
            a.expect(lru.size).toBe(0);

            const fromLru = LRU.from([["k1", 10], [2, 20], [3n, 30]], 4);
            a.expect(fromLru.get("k1")).toBe(10);
            a.expect(fromLru.get(2)).toBe(20);
            a.expect(fromLru.get(3n)).toBe(30);
        });

        t.it("supports TTL, maxSize, and async fetch", async (a) => {
            const lru = new LRU(5, {
                maxSize: 10,
                sizeCalculation: (v) => String(v).length,
            });
            lru.set("a", "1234", { ttl: 5000 });
            a.expect(lru.calculatedSize).toBe(4);
            a.expect(lru.maxSize).toBe(10);
            a.expect(lru.getRemainingTTL("a")).toBeGreaterThan(0);
            lru.setWithTTL("b", "56789", 5000);
            a.expect(lru.calculatedSize).toBe(9);
            a.expect(lru.purgeExpired()).toBe(0);

            let loads = 0;
            const lru2 = new LRU(5);
            const [v1, v2] = await Promise.all([
                lru2.fetch("k", async () => { loads++; return 42; }),
                lru2.fetch("k", async () => { loads++; return 99; }),
            ]);
            a.expect(v1).toBe(42);
            a.expect(v2).toBe(42);
            a.expect(loads).toBe(1);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map-based LRU model under random ops", (a) => {
            const CAP = 6;
            const KEYS = ["k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7", "k8", "k9"];
            verify.stateMachine(a, {
                create: () => new LRU(CAP),
                model: () => new Map(),
                trials: 8,
                steps: 50,
                seed: 101,
                commands: [
                    {
                        name: "put",
                        run(sut, ref, rng) {
                            const k = rng.pick(KEYS);
                            const v = rng.int(-100, 100);
                            sut.put(k, v);
                            if (ref.has(k)) ref.delete(k);
                            ref.set(k, v);
                            if (ref.size > CAP) ref.delete(ref.keys().next().value);
                        },
                    },
                    {
                        name: "get",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KEYS);
                            const got = sut.get(k);
                            if (ref.has(k)) {
                                const v = ref.get(k);
                                ref.delete(k);
                                ref.set(k, v);
                                asrt.eq(got, v);
                            } else {
                                asrt.eq(got, undefined);
                            }
                        },
                    },
                    {
                        name: "delete",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KEYS);
                            asrt.eq(sut.delete(k), ref.delete(k));
                        },
                    },
                    {
                        name: "peek",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KEYS);
                            asrt.eq(sut.peek(k), ref.get(k));
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.size);
                    // ref is LRU->MRU, sut.entries() is MRU->LRU
                    const want = Array.from(ref.entries()).reverse();
                    asrt.deep(sut.entries(), want);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips through serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 8 }), gen.int(-500, 500)), { min: 0, max: 20 }),
                trials: 25,
                seed: 102,
                encode(pairs) {
                    const lru = new LRU(16);
                    for (const [k, v] of pairs) lru.put(k, v);
                    return lru.serialize();
                },
                decode(bytes) {
                    return LRU.deserialize(bytes).entries();
                },
                compare(got, origPairs) {
                    const ref = new LRU(16);
                    for (const [k, v] of origPairs) ref.put(k, v);
                    return JSON.stringify(got) === JSON.stringify(ref.entries());
                },
            });
            const lru = LRU.from([["a", 1], ["b", 2]], 4);
            const p = tmpPath("lru");
            lru.save(p, { fsync: false });
            const loaded = LRU.load(p);
            a.expect(loaded.equals(lru)).toBe(true);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new LRU(x));
            verify.prototypeIntegrity(a, () => {
                const lru = new LRU(4);
                lru.put("a", 1);
                lru.get("a");
            });
        });
    });
});

// ============================================================================
// 2. Heap
// ============================================================================
m.cls("Heap", (c) => {
    c.fn("core", (t) => {
        t.it("supports natural and comparator heaps, batch ops, pushPop, replace, topN, drainInto", (a) => {
            const h = Heap.from([5, 1, 9, 2, 7]);
            a.expect(h.size).toBe(5);
            a.expect(h.length).toBe(5);
            a.expect(h.peek()).toBe(1);
            a.expect(h.topN(3)).toEqual([1, 2, 5]);
            a.expect(h.toSortedArray()).toEqual([1, 2, 5, 7, 9]);
            a.expect(h.toSortedArray(true)).toEqual([9, 7, 5, 2, 1]);

            a.expect(h.pushPop(0)).toBe(0);
            a.expect(h.pushPop(4)).toBe(1);
            a.expect(h.replace(3)).toBe(2);
            a.expect(h.popMany(2)).toEqual([3, 4]);

            const dst = new Float64Array(4);
            a.expect(h.drainInto(dst)).toBe(3);
            a.expect(Array.from(dst.subarray(0, 3))).toEqual([5, 7, 9]);

            h.pushMany([10, 20, 30]);
            const cp = h.clone();
            a.expect(cp.equals(h)).toBe(true);
            a.expect(h.bytes).toBeGreaterThan(0);
            h.shrinkToFit();
            h.clear();
            a.expect(h.size).toBe(0);

            const maxH = new Heap((x, y) => y - x);
            maxH.pushMany([3, 8, 1]);
            a.expect(maxH.pop()).toBe(8);
            const rt = Heap.deserialize(maxH.serialize(), (x, y) => y - x);
            a.expect(rt.pop()).toBe(3);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches sorted-array oracle under random push/pop/replace/pushPop", (a) => {
            verify.stateMachine(a, {
                create: () => new Heap(),
                model: () => [],
                trials: 8,
                steps: 50,
                seed: 201,
                commands: [
                    {
                        name: "push",
                        run(sut, ref, rng, asrt) {
                            const v = rng.int(-50, 50);
                            asrt.eq(sut.push(v), ref.push(v));
                        },
                    },
                    {
                        name: "pop",
                        run(sut, ref, _rng, asrt) {
                            ref.sort((x, y) => x - y);
                            asrt.eq(sut.pop(), ref.shift());
                        },
                    },
                    {
                        name: "pushPop",
                        run(sut, ref, rng, asrt) {
                            const v = rng.int(-50, 50);
                            ref.push(v);
                            ref.sort((x, y) => x - y);
                            asrt.eq(sut.pushPop(v), ref.shift());
                        },
                    },
                    {
                        name: "replace",
                        run(sut, ref, rng, asrt) {
                            const v = rng.int(-50, 50);
                            ref.sort((x, y) => x - y);
                            const old = ref.shift();
                            ref.push(v);
                            asrt.eq(sut.replace(v), old);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.length);
                    ref.sort((x, y) => x - y);
                    asrt.eq(sut.peek(), ref[0]);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-1000, 1000), { min: 0, max: 30 }),
                trials: 25,
                seed: 202,
                encode: (arr) => Heap.from(arr).serialize(),
                decode: (bytes) => Heap.deserialize(bytes).toSortedArray(),
                compare: (got, orig) => JSON.stringify(got) === JSON.stringify([...orig].sort((x, y) => x - y)),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new Heap(x));
            verify.prototypeIntegrity(a, () => Heap.from([3, 1, 2]).pop());
        });
    });
});

// ============================================================================
// 3. MinMaxHeap
// ============================================================================
m.cls("MinMaxHeap", (c) => {
    c.fn("core", (t) => {
        t.it("supports push, pushMany, popMin, popMax, peek, drain, toSortedArray, clone, equals", (a) => {
            const mm = MinMaxHeap.from([10, 2, 8, 5], ["ten", "two", "eight", "five"]);
            a.expect(mm.size).toBe(4);
            a.expect(mm.peekMin()).toBe("two");
            a.expect(mm.peekMax()).toBe("ten");
            a.expect(mm.peekMinPriority()).toBe(2);
            a.expect(mm.peekMaxPriority()).toBe(10);
            a.expect(mm.toSortedArray()).toEqual(["two", "five", "eight", "ten"]);
            a.expect(mm.toSortedArray(true)).toEqual(["ten", "eight", "five", "two"]);
            a.expect(mm.popMin()).toBe("two");
            a.expect(mm.popMax()).toBe("ten");

            mm.push(1, "one").pushMany([9, 3], ["nine", "three"]);
            a.expect(mm.popMinMany(2)).toEqual(["one", "three"]);
            a.expect(mm.popMaxMany(1)).toEqual(["nine"]);

            const dst = new Float64Array(4);
            const mm2 = MinMaxHeap.from([4, 1, 7]);
            a.expect(mm2.drainMinInto(dst)).toBe(3);
            a.expect(Array.from(dst.subarray(0, 3))).toEqual([1, 4, 7]);
            const mm3 = MinMaxHeap.from([4, 1, 7]);
            a.expect(mm3.drainMaxInto(dst)).toBe(3);
            a.expect(Array.from(dst.subarray(0, 3))).toEqual([7, 4, 1]);

            const cp = mm.clone();
            a.expect(cp.equals(mm)).toBe(true);
            a.expect(mm.bytes).toBeGreaterThan(0);
            mm.shrinkToFit();
            mm.clear();
            a.expect(mm.size).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches sorted-array oracle under push/popMin/popMax", (a) => {
            verify.stateMachine(a, {
                create: () => new MinMaxHeap(),
                model: () => [],
                trials: 8,
                steps: 50,
                seed: 301,
                commands: [
                    {
                        name: "push",
                        run(sut, ref, rng) {
                            const p = rng.int(-50, 50);
                            sut.push(p, p);
                            ref.push(p);
                        },
                    },
                    {
                        name: "popMin",
                        run(sut, ref, _rng, asrt) {
                            ref.sort((x, y) => x - y);
                            asrt.eq(sut.popMin(), ref.shift());
                        },
                    },
                    {
                        name: "popMax",
                        run(sut, ref, _rng, asrt) {
                            ref.sort((x, y) => x - y);
                            asrt.eq(sut.popMax(), ref.pop());
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    ref.sort((x, y) => x - y);
                    asrt.eq(sut.size, ref.length);
                    asrt.eq(sut.peekMinPriority(), ref[0]);
                    asrt.eq(sut.peekMaxPriority(), ref[ref.length - 1]);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-500, 500), { min: 0, max: 25 }),
                trials: 25,
                seed: 302,
                encode: (arr) => MinMaxHeap.from(arr).serialize(),
                decode: (bytes) => MinMaxHeap.deserialize(bytes).toSortedArray(),
                compare: (got, orig) => JSON.stringify(got) === JSON.stringify([...orig].sort((x, y) => x - y)),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new MinMaxHeap(x));
            verify.prototypeIntegrity(a, () => MinMaxHeap.from([2, 1]).popMax());
        });
    });
});

// ============================================================================
// 4. SortedSet
// ============================================================================
m.cls("SortedSet", (c) => {
    c.fn("core", (t) => {
        t.it("supports add, has, delete, first, last, floor, ceil, rangeQuery, toArray, iterator", (a) => {
            const s = new SortedSet();
            s.add(10).add(5).add(20).add(10);
            a.expect(s.size).toBe(3);
            a.expect(s.has(5)).toBe(true);
            a.expect(s.first()).toBe(5);
            a.expect(s.last()).toBe(20);
            a.expect(s.floor(15)).toBe(10);
            a.expect(s.ceil(15)).toBe(20);
            a.expect(s.rangeQuery(5, 15)).toEqual([5, 10]);
            a.expect(s.toArray()).toEqual([5, 10, 20]);
            a.expect(Array.from(s)).toEqual([5, 10, 20]);
            a.expect(s.delete(10)).toBe(true);
            a.expect(s.delete(10)).toBe(false);
            a.expect(() => s.add(NaN)).toThrow(RangeError);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Set model under add/delete/floor/ceil/rangeQuery", (a) => {
            verify.stateMachine(a, {
                create: () => new SortedSet(),
                model: () => new Set(),
                trials: 8,
                steps: 50,
                seed: 401,
                commands: [
                    { name: "add", run(sut, ref, rng) { const x = rng.int(-30, 30); sut.add(x); ref.add(x); } },
                    { name: "delete", run(sut, ref, rng, asrt) { const x = rng.int(-30, 30); asrt.eq(sut.delete(x), ref.delete(x)); } },
                    {
                        name: "floorCeil",
                        run(sut, ref, rng, asrt) {
                            const x = rng.int(-35, 35);
                            const sorted = Array.from(ref).sort((p, q) => p - q);
                            const fl = sorted.filter((v) => v <= x).pop();
                            const cl = sorted.find((v) => v >= x);
                            asrt.eq(sut.floor(x), fl);
                            asrt.eq(sut.ceil(x), cl);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    const sorted = Array.from(ref).sort((p, q) => p - q);
                    asrt.eq(sut.size, sorted.length);
                    asrt.deep(sut.toArray(), sorted);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-500, 500), { min: 0, max: 30 }),
                trials: 25,
                seed: 402,
                encode(arr) { const s = new SortedSet(); for (const x of arr) s.add(x); return s.serialize(); },
                decode: (bytes) => SortedSet.deserialize(bytes).toArray(),
                compare: (got, orig) => JSON.stringify(got) === JSON.stringify(Array.from(new Set(orig)).sort((x, y) => x - y)),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const s = new SortedSet();
            verify.hostileArgs(a, (x) => s.add(x));
            verify.prototypeIntegrity(a, () => { const s2 = new SortedSet(); s2.add(1); s2.has(1); });
        });
    });
});

// ============================================================================
// 5. SortedMap & 6. BTree
// ============================================================================
for (const [name, Cls, seedBase] of [["SortedMap", SortedMap, 500], ["BTree", BTree, 600]]) {
    m.cls(name, (c) => {
        c.fn("core", (t) => {
            t.it("supports set, get, has, delete, firstKey, lastKey, floorKey, ceilKey, rangeQuery, keys", (a) => {
                const map = new Cls();
                map.set(10, "ten").set(2, "two").set(7, "seven");
                a.expect(map.size).toBe(3);
                a.expect(map.get(7)).toBe("seven");
                a.expect(map.has(2)).toBe(true);
                a.expect(map.firstKey()).toBe(2);
                a.expect(map.lastKey()).toBe(10);
                a.expect(map.floorKey(8)).toBe(7);
                a.expect(map.ceilKey(8)).toBe(10);
                a.expect(map.keys()).toEqual([2, 7, 10]);
                a.expect(map.rangeQuery(2, 8)).toEqual([[2, "two"], [7, "seven"]]);
                a.expect(map.delete(7)).toBe(true);
                a.expect(map.delete(7)).toBe(false);
            });
        });

        c.fn("stateMachine", (t) => {
            t.it("matches JS Map reference model", (a) => {
                verify.stateMachine(a, {
                    create: () => new Cls(),
                    model: () => new Map(),
                    trials: 8,
                    steps: 50,
                    seed: seedBase + 1,
                    commands: [
                        { name: "set", run(sut, ref, rng) { const k = rng.int(-30, 30); const v = rng.int(0, 999); sut.set(k, v); ref.set(k, v); } },
                        { name: "delete", run(sut, ref, rng, asrt) { const k = rng.int(-30, 30); asrt.eq(sut.delete(k), ref.delete(k)); } },
                        { name: "get", run(sut, ref, rng, asrt) { const k = rng.int(-30, 30); asrt.eq(sut.get(k), ref.get(k)); } },
                    ],
                    invariant(sut, ref, asrt) {
                        const ks = Array.from(ref.keys()).sort((x, y) => x - y);
                        asrt.eq(sut.size, ks.length);
                        asrt.deep(sut.keys(), ks);
                    },
                });
            });
        });

        c.fn("serialize", (t) => {
            t.it("roundtrips via serialize/deserialize", (a) => {
                verify.roundtrip(a, {
                    gen: gen.array(gen.tuple(gen.int(-200, 200), gen.int(-500, 500)), { min: 0, max: 25 }),
                    trials: 25,
                    seed: seedBase + 2,
                    encode(pairs) { const m2 = new Cls(); for (const [k, v] of pairs) m2.set(k, v); return m2.serialize(); },
                    decode(bytes) { const m2 = Cls.deserialize(bytes); return m2.keys().map((k) => [k, m2.get(k)]); },
                    compare(got, origPairs) {
                        const ref = new Map();
                        for (const [k, v] of origPairs) ref.set(k, v);
                        const want = Array.from(ref.entries()).sort((p, q) => p[0] - q[0]);
                        return JSON.stringify(got) === JSON.stringify(want);
                    },
                });
            });
        });

        c.fn("adversarial", (t) => {
            t.it("rejects hostile args and preserves prototype integrity", (a) => {
                const map = new Cls();
                verify.hostileArgs(a, (x) => map.set(x, 1));
                verify.prototypeIntegrity(a, () => { const m2 = new Cls(); m2.set(1, "a"); m2.get(1); });
            });
        });
    });
}

// ============================================================================
// 7. RBTree, 8. WBTree, 9. SkipList
// ============================================================================
for (const [name, Cls, hasRank, seedBase] of [
    ["RBTree", RBTree, false, 700],
    ["WBTree", WBTree, true, 800],
    ["SkipList", SkipList, true, 900],
]) {
    m.cls(name, (c) => {
        c.fn("core", (t) => {
            t.it("supports number and string keys, ordered queries, save/load", (a) => {
                const numTree = new Cls();
                for (let i = 0; i < 150; i++) numTree.set((i * 37) % 150, i);
                a.expect(numTree.size).toBe(150);
                a.expect(numTree.firstKey()).toBe(0);
                a.expect(numTree.lastKey()).toBe(149);
                a.expect(numTree.floorKey(50.5)).toBe(50);
                a.expect(numTree.ceilKey(50.5)).toBe(51);
                if (hasRank) {
                    a.expect(numTree.rank(50)).toBe(50);
                    a.expect(numTree.at(0)[0]).toBe(0);
                    a.expect(numTree.at(-1)[0]).toBe(149);
                }

                const strTree = new Cls({ keys: "string" });
                strTree.set("banana", 2).set("apple", 1).set("cherry", 3);
                a.expect(strTree.keys()).toEqual(["apple", "banana", "cherry"]);
                a.expect(strTree.values()).toEqual([1, 2, 3]);
                a.expect(strTree.entries()).toEqual([["apple", 1], ["banana", 2], ["cherry", 3]]);
                a.expect(Array.from(strTree)).toEqual([["apple", 1], ["banana", 2], ["cherry", 3]]);

                const p = tmpPath(name.toLowerCase());
                strTree.save(p, { fsync: false });
                const loaded = Cls.load(p);
                a.expect(loaded.entries()).toEqual(strTree.entries());
            });
        });

        c.fn("stateMachine", (t) => {
            t.it("matches JS Map reference model", (a) => {
                verify.stateMachine(a, {
                    create: () => new Cls(),
                    model: () => new Map(),
                    trials: 6,
                    steps: 50,
                    seed: seedBase + 1,
                    commands: [
                        { name: "set", run(sut, ref, rng) { const k = rng.int(-40, 40); const v = rng.int(0, 999); sut.set(k, v); ref.set(k, v); } },
                        { name: "delete", run(sut, ref, rng, asrt) { const k = rng.int(-40, 40); asrt.eq(sut.delete(k), ref.delete(k)); } },
                        {
                            name: "rankAt",
                            run(sut, ref, rng, asrt) {
                                if (!hasRank || ref.size === 0) return;
                                const ks = Array.from(ref.keys()).sort((x, y) => x - y);
                                const idx = rng.int(0, ks.length - 1);
                                asrt.eq(sut.rank(ks[idx]), idx);
                                asrt.eq(sut.at(idx)[0], ks[idx]);
                            },
                        },
                    ],
                    invariant(sut, ref, asrt) {
                        const ks = Array.from(ref.keys()).sort((x, y) => x - y);
                        asrt.eq(sut.size, ks.length);
                        asrt.deep(sut.keys(), ks);
                    },
                });
            });
        });

        c.fn("adversarial", (t) => {
            t.it("rejects hostile args and preserves prototype integrity", (a) => {
                verify.hostileArgs(a, (x) => new Cls(x));
                verify.prototypeIntegrity(a, () => { const tr = new Cls(); tr.set(1, "v"); tr.delete(1); });
            });
        });
    });
}

// ============================================================================
// 10. Deque
// ============================================================================
m.cls("Deque", (c) => {
    c.fn("core", (t) => {
        t.it("supports push/pop both ends, rotate, peekMany, drainInto, clone, equals", (a) => {
            const d = Deque.from([1, 2, 3]);
            d.pushFront(0);
            d.pushBack(4);
            a.expect(d.toArray()).toEqual([0, 1, 2, 3, 4]);
            a.expect(d.peekFront()).toBe(0);
            a.expect(d.peekBack()).toBe(4);
            a.expect(d.get(2)).toBe(2);
            d.rotate(2);
            a.expect(d.toArray()).toEqual([3, 4, 0, 1, 2]);
            a.expect(d.peekMany(1, 3)).toEqual([4, 0, 1]);
            a.expect(d.shiftMany(2)).toEqual([3, 4]);
            a.expect(d.popMany(1)).toEqual([2]);
            d.pushBackMany([5, 6]);
            d.pushFrontMany([9, 8]); // 8, 9, 0, 1, 5, 6
            a.expect(d.toArray()).toEqual([8, 9, 0, 1, 5, 6]);
            const dst = new Int32Array(3);
            a.expect(d.drainInto(dst)).toBe(3);
            a.expect(Array.from(dst)).toEqual([8, 9, 0]);
            a.expect(Array.from(d.rvalues())).toEqual([6, 5, 1]);
            a.expect(d.clone().equals(d)).toBe(true);
            d.shrinkToFit();
            d.clear();
            a.expect(d.length).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Array model under push/pop/rotate", (a) => {
            verify.stateMachine(a, {
                create: () => new Deque(),
                model: () => [],
                trials: 8,
                steps: 50,
                seed: 1001,
                commands: [
                    { name: "pushBack", run(sut, ref, rng, asrt) { const v = rng.int(-50, 50); asrt.eq(sut.pushBack(v), ref.push(v)); } },
                    { name: "pushFront", run(sut, ref, rng, asrt) { const v = rng.int(-50, 50); asrt.eq(sut.pushFront(v), ref.unshift(v)); } },
                    { name: "popFront", run(sut, ref, _rng, asrt) { asrt.eq(sut.popFront(), ref.shift()); } },
                    { name: "popBack", run(sut, ref, _rng, asrt) { asrt.eq(sut.popBack(), ref.pop()); } },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.length);
                    asrt.deep(sut.toArray(), ref);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-500, 500), { min: 0, max: 30 }),
                trials: 25,
                seed: 1002,
                encode: (arr) => Deque.from(arr).serialize(),
                decode: (bytes) => Deque.deserialize(bytes).toArray(),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new Deque({ capacity: x }));
            verify.prototypeIntegrity(a, () => Deque.from([1, 2]).popFront());
        });
    });
});

// ============================================================================
// 11. List
// ============================================================================
m.cls("List", (c) => {
    c.fn("core", (t) => {
        t.it("supports push/pop both ends, reverse, drainInto, clone, equals", (a) => {
            const l = List.from([1, 2, 3]);
            l.pushFront(0);
            l.pushBack(4);
            a.expect(l.front()).toBe(0);
            a.expect(l.back()).toBe(4);
            l.reverse();
            a.expect(l.toArray()).toEqual([4, 3, 2, 1, 0]);
            a.expect(l.popFrontMany(2)).toEqual([4, 3]);
            a.expect(l.popBackMany(1)).toEqual([0]);
            l.pushFrontMany([7, 8]);
            l.pushBackMany([9]);
            a.expect(l.toArray()).toEqual([8, 7, 2, 1, 9]);
            const dst = new Int32Array(2);
            a.expect(l.drainInto(dst)).toBe(2);
            a.expect(Array.from(dst)).toEqual([8, 7]);
            a.expect(Array.from(l.rvalues())).toEqual([9, 1, 2]);
            a.expect(l.clone().equals(l)).toBe(true);
            l.shrinkToFit();
            l.clear();
            a.expect(l.size).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Array model", (a) => {
            verify.stateMachine(a, {
                create: () => new List(),
                model: () => [],
                trials: 8,
                steps: 50,
                seed: 1101,
                commands: [
                    { name: "pushBack", run(sut, ref, rng, asrt) { const v = rng.int(-50, 50); asrt.eq(sut.pushBack(v), ref.push(v)); } },
                    { name: "pushFront", run(sut, ref, rng, asrt) { const v = rng.int(-50, 50); asrt.eq(sut.pushFront(v), ref.unshift(v)); } },
                    { name: "popFront", run(sut, ref, _rng, asrt) { asrt.eq(sut.popFront(), ref.shift()); } },
                    { name: "popBack", run(sut, ref, _rng, asrt) { asrt.eq(sut.popBack(), ref.pop()); } },
                    { name: "reverse", run(sut, ref) { sut.reverse(); ref.reverse(); } },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.length, ref.length);
                    asrt.deep(sut.toArray(), ref);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-500, 500), { min: 0, max: 30 }),
                trials: 25,
                seed: 1102,
                encode: (arr) => List.from(arr).serialize(),
                decode: (bytes) => List.deserialize(bytes).toArray(),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const l = new List();
            verify.hostileArgs(a, (x) => l.popFrontMany(x));
            verify.prototypeIntegrity(a, () => List.from([1, 2]).reverse());
        });
    });
});

// ============================================================================
// 12. RingBuffer
// ============================================================================
m.cls("RingBuffer", (c) => {
    c.fn("core", (t) => {
        t.it("supports overwrite-on-full, shift, pop, rotate, peekMany, drainInto, clone, equals", (a) => {
            const rb = new RingBuffer(4);
            rb.pushMany([1, 2, 3, 4, 5]); // overwrites 1 -> [2, 3, 4, 5]
            a.expect(rb.full).toBe(true);
            a.expect(rb.capacity).toBe(4);
            a.expect(rb.toArray()).toEqual([2, 3, 4, 5]);
            rb.rotate(1);
            a.expect(rb.toArray()).toEqual([5, 2, 3, 4]);
            a.expect(rb.get(1)).toBe(2);
            a.expect(rb.peekMany(1, 2)).toEqual([2, 3]);
            a.expect(rb.shift()).toBe(5);
            a.expect(rb.pop()).toBe(4);
            const dst = new Int32Array(2);
            a.expect(rb.drainInto(dst)).toBe(2);
            a.expect(Array.from(dst)).toEqual([2, 3]);
            a.expect(rb.size).toBe(0);
            const rb2 = RingBuffer.from([10, 20, 30], 2);
            a.expect(rb2.toArray()).toEqual([20, 30]);
            a.expect(rb2.clone().equals(rb2)).toBe(true);
            rb2.clear();
            a.expect(rb2.size).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches bounded-array reference model", (a) => {
            const CAP = 5;
            verify.stateMachine(a, {
                create: () => new RingBuffer(CAP),
                model: () => [],
                trials: 8,
                steps: 50,
                seed: 1201,
                commands: [
                    {
                        name: "push",
                        run(sut, ref, rng, asrt) {
                            const v = rng.int(-50, 50);
                            ref.push(v);
                            if (ref.length > CAP) ref.shift();
                            asrt.eq(sut.push(v), ref.length);
                        },
                    },
                    { name: "shift", run(sut, ref, _rng, asrt) { asrt.eq(sut.shift(), ref.shift()); } },
                    { name: "pop", run(sut, ref, _rng, asrt) { asrt.eq(sut.pop(), ref.pop()); } },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.length, ref.length);
                    asrt.eq(sut.full, ref.length === CAP);
                    asrt.deep(sut.toArray(), ref);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-500, 500), { min: 0, max: 20 }),
                trials: 25,
                seed: 1202,
                encode: (arr) => RingBuffer.from(arr, 10).serialize(),
                decode: (bytes) => RingBuffer.deserialize(bytes).toArray(),
                compare: (got, orig) => JSON.stringify(got) === JSON.stringify(orig.slice(-10)),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new RingBuffer(x));
            verify.prototypeIntegrity(a, () => RingBuffer.from([1, 2], 4).shift());
        });
    });
});

// ============================================================================
// 13. BitSet
// ============================================================================
m.cls("BitSet", (c) => {
    c.fn("core", (t) => {
        t.it("supports set, clear, flip, nextSet, bitwise ops, copyInto, iterators, count cache", (a) => {
            const b = new BitSet(64, { cache: { count: true } });
            b.set(1).set(65).flip(1).flip(100);
            a.expect(b.get(1)).toBe(false);
            a.expect(b.get(65)).toBe(true);
            a.expect(b.count).toBe(2);
            a.expect(b.size).toBe(2);
            a.expect(b.nextSet(0)).toBe(65);
            a.expect(b.nextSet(66)).toBe(100);
            a.expect(b.nextSet(101)).toBe(-1);

            const b2 = BitSet.from([65, 200]);
            const u = b.clone().or(b2);
            a.expect(u.toArray()).toEqual([65, 100, 200]);
            const inter = b.clone().and(b2);
            a.expect(inter.toArray()).toEqual([65]);
            const diff = b.clone().xor(b2);
            a.expect(diff.toArray()).toEqual([100, 200]);

            const dst = new Uint32Array(3);
            a.expect(u.copyInto(dst)).toBe(3);
            a.expect(Array.from(dst)).toEqual([65, 100, 200]);
            a.expect(Array.from(u.rvalues())).toEqual([200, 100, 65]);
            u.clearMany([65, 200]);
            a.expect(Array.from(u.getMany([65, 100]))).toEqual([0, 1]);
            u.shrinkToFit();
            u.clearAll();
            a.expect(u.count).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Set model", (a) => {
            verify.stateMachine(a, {
                create: () => new BitSet(128, { cache: true }),
                model: () => new Set(),
                trials: 8,
                steps: 50,
                seed: 1301,
                commands: [
                    { name: "set", run(sut, ref, rng) { const i = rng.int(0, 200); sut.set(i); ref.add(i); } },
                    { name: "clear", run(sut, ref, rng) { const i = rng.int(0, 200); sut.clear(i); ref.delete(i); } },
                    { name: "flip", run(sut, ref, rng) { const i = rng.int(0, 200); sut.flip(i); if (ref.has(i)) ref.delete(i); else ref.add(i); } },
                ],
                invariant(sut, ref, asrt) {
                    const sorted = Array.from(ref).sort((x, y) => x - y);
                    asrt.eq(sut.count, sorted.length);
                    asrt.deep(sut.toArray(), sorted);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(0, 500), { min: 0, max: 30 }),
                trials: 25,
                seed: 1302,
                encode: (arr) => BitSet.from(arr).serialize(),
                decode: (bytes) => BitSet.deserialize(bytes).toArray(),
                compare: (got, orig) => JSON.stringify(got) === JSON.stringify(Array.from(new Set(orig)).sort((x, y) => x - y)),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const b = new BitSet();
            verify.hostileArgs(a, (x) => b.set(x));
            verify.prototypeIntegrity(a, () => BitSet.from([1, 5]).or(BitSet.from([2])));
        });
    });
});

// ============================================================================
// 14. UnionFind
// ============================================================================
m.cls("UnionFind", (c) => {
    c.fn("core", (t) => {
        t.it("supports union, find, connected, batch ops, setSize, components, clone, equals", (a) => {
            const uf = new UnionFind(6);
            a.expect(uf.size).toBe(6);
            a.expect(uf.count).toBe(6);
            a.expect(uf.union(0, 1)).toBe(true);
            a.expect(uf.union(0, 1)).toBe(false);
            a.expect(uf.unionMany([1, 3], [2, 4])).toBe(2);
            a.expect(uf.connected(0, 2)).toBe(true);
            a.expect(Array.from(uf.connectedMany([0, 0], [2, 3]))).toEqual([1, 0]);
            a.expect(uf.setSize(0)).toBe(3);
            a.expect(uf.count).toBe(3);
            a.expect(uf.components().map((c0) => Array.from(c0))).toEqual([[0, 1, 2], [3, 4], [5]]);
            a.expect(uf.clone().equals(uf)).toBe(true);
            const fromUf = UnionFind.from(uf.toArray());
            a.expect(fromUf.equals(uf)).toBe(true);
            const dst = new Uint32Array(6);
            a.expect(uf.copyInto(dst)).toBe(6);
            uf.shrinkToFit();
            uf.clear();
            a.expect(uf.count).toBe(6);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches naive component-id model", (a) => {
            const N = 16;
            verify.stateMachine(a, {
                create: () => new UnionFind(N),
                model: () => Array.from({ length: N }, (_, i) => i),
                trials: 8,
                steps: 40,
                seed: 1401,
                commands: [
                    {
                        name: "union",
                        run(sut, ref, rng, asrt) {
                            const x = rng.int(0, N - 1);
                            const y = rng.int(0, N - 1);
                            const wasSame = ref[x] === ref[y];
                            asrt.eq(sut.union(x, y), !wasSame);
                            if (!wasSame) {
                                const oldC = ref[y];
                                const newC = ref[x];
                                for (let i = 0; i < N; i++) if (ref[i] === oldC) ref[i] = newC;
                            }
                        },
                    },
                    {
                        name: "connected",
                        run(sut, ref, rng, asrt) {
                            const x = rng.int(0, N - 1);
                            const y = rng.int(0, N - 1);
                            asrt.eq(sut.connected(x, y), ref[x] === ref[y]);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.count, new Set(ref).size);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(0, 15), gen.int(0, 15)), { min: 0, max: 20 }),
                trials: 20,
                seed: 1402,
                encode(pairs) { const uf = new UnionFind(16); for (const [x, y] of pairs) uf.union(x, y); return uf.serialize(); },
                decode: (bytes) => UnionFind.deserialize(bytes).components().map((x) => Array.from(x)),
                compare(got, pairs) {
                    const uf = new UnionFind(16);
                    for (const [x, y] of pairs) uf.union(x, y);
                    return JSON.stringify(got) === JSON.stringify(uf.components().map((x) => Array.from(x)));
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new UnionFind(x));
            verify.prototypeIntegrity(a, () => { const uf = new UnionFind(4); uf.union(0, 1); });
        });
    });
});

// ============================================================================
// 15. Fenwick
// ============================================================================
m.cls("Fenwick", (c) => {
    c.fn("core", (t) => {
        t.it("supports from, update, updateMany, get, prefixSum, rangeQuery, lowerBound, upperBound", (a) => {
            const fw = Fenwick.from([1, 2, 3, 4, 5]);
            a.expect(fw.size).toBe(5);
            a.expect(fw.get(2)).toBe(3);
            a.expect(fw.prefixSum(2)).toBe(6);
            a.expect(fw.rangeQuery(1, 3)).toBe(9);
            a.expect(Array.from(fw.prefixSumMany([0, 4]))).toEqual([1, 15]);
            a.expect(Array.from(fw.rangeQueryMany([0, 2], [2, 4]))).toEqual([6, 12]);
            a.expect(fw.lowerBound(6)).toBe(2);
            a.expect(fw.upperBound(6)).toBe(3);
            fw.update(1, 10);
            fw.updateMany([0, 4], [1, 2]);
            a.expect(fw.toArray()).toEqual([2, 12, 3, 4, 7]);
            a.expect(fw.clone().equals(fw)).toBe(true);
            const dst = new Float64Array(5);
            a.expect(fw.copyInto(dst)).toBe(5);
            fw.clear();
            a.expect(fw.prefixSum(4)).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches dense array reference model", (a) => {
            const N = 16;
            verify.stateMachine(a, {
                create: () => new Fenwick(N),
                model: () => new Array(N).fill(0),
                trials: 8,
                steps: 45,
                seed: 1501,
                commands: [
                    {
                        name: "update",
                        run(sut, ref, rng) {
                            const i = rng.int(0, N - 1);
                            const d = rng.int(0, 20);
                            sut.update(i, d);
                            ref[i] += d;
                        },
                    },
                    {
                        name: "rangeQuery",
                        run(sut, ref, rng, asrt) {
                            const lo = rng.int(0, N - 1);
                            const hi = rng.int(lo, N - 1);
                            let sum = 0;
                            for (let i = lo; i <= hi; i++) sum += ref[i];
                            asrt.eq(sut.rangeQuery(lo, hi), sum);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.deep(sut.toArray(), ref);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-100, 100), { min: 1, max: 25 }),
                trials: 25,
                seed: 1502,
                encode: (arr) => Fenwick.from(arr).serialize(),
                decode: (bytes) => Fenwick.deserialize(bytes).toArray(),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new Fenwick(x));
            verify.prototypeIntegrity(a, () => Fenwick.from([1, 2, 3]).prefixSum(2));
        });
    });
});

// ============================================================================
// 16. SegTree
// ============================================================================
m.cls("SegTree", (c) => {
    c.fn("core", (t) => {
        t.it("supports sum, min, max folds, updateMany, rangeQueryMany, clone, equals", (a) => {
            const stSum = SegTree.from([2, 5, 1, 8, 3], "sum");
            a.expect(stSum.op).toBe("sum");
            a.expect(stSum.rangeQuery(1, 3)).toBe(14);
            stSum.update(2, 10);
            a.expect(stSum.get(2)).toBe(10);
            a.expect(stSum.rangeQuery(1, 3)).toBe(23);

            const stMin = SegTree.from([2, 5, 1, 8, 3], "min");
            a.expect(stMin.rangeQuery(0, 4)).toBe(1);
            const stMax = SegTree.from([2, 5, 1, 8, 3], "max");
            a.expect(stMax.rangeQuery(0, 4)).toBe(8);
            stMax.updateMany([0, 4], [20, 15]);
            a.expect(Array.from(stMax.rangeQueryMany([0, 1], [2, 4]))).toEqual([20, 15]);
            a.expect(stMax.clone().equals(stMax)).toBe(true);
            const dst = new Float64Array(5);
            a.expect(stMax.copyInto(dst)).toBe(5);
            stMax.clear();
            a.expect(stMax.get(0)).toBe(-Infinity);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches array reference model for min/max/sum", (a) => {
            const N = 16;
            for (const op of ["sum", "min", "max"]) {
                verify.stateMachine(a, {
                    create: () => SegTree.from(new Array(N).fill(0), op),
                    model: () => new Array(N).fill(0),
                    trials: 4,
                    steps: 35,
                    seed: 1601 + op.charCodeAt(0),
                    commands: [
                        {
                            name: "update",
                            run(sut, ref, rng) {
                                const i = rng.int(0, N - 1);
                                const v = rng.int(-50, 50);
                                sut.update(i, v);
                                ref[i] = v;
                            },
                        },
                        {
                            name: "rangeQuery",
                            run(sut, ref, rng, asrt) {
                                const lo = rng.int(0, N - 1);
                                const hi = rng.int(lo, N - 1);
                                const slice = ref.slice(lo, hi + 1);
                                const want = op === "sum"
                                    ? slice.reduce((acc, x) => acc + x, 0)
                                    : op === "min"
                                        ? Math.min(...slice)
                                        : Math.max(...slice);
                                asrt.eq(sut.rangeQuery(lo, hi), want);
                            },
                        },
                    ],
                    invariant(sut, ref, asrt) {
                        asrt.deep(sut.toArray(), ref);
                    },
                });
            }
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-100, 100), { min: 1, max: 25 }),
                trials: 20,
                seed: 1602,
                encode: (arr) => SegTree.from(arr, "min").serialize(),
                decode: (bytes) => SegTree.deserialize(bytes).toArray(),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new SegTree(x));
            verify.prototypeIntegrity(a, () => SegTree.from([1, 2, 3], "sum").rangeQuery(0, 2));
        });
    });
});

// ============================================================================
// 17. BloomFilter
// ============================================================================
m.cls("BloomFilter", (c) => {
    c.fn("core", (t) => {
        t.it("has zero false negatives, supports addMany, mayContainMany, merge, clone, equals, copyInto", (a) => {
            const bf1 = new BloomFilter(1024, 4, { seed: 42n });
            const bf2 = new BloomFilter(1024, 4, { seed: 42n });
            bf1.add("alpha").addMany(["beta", "gamma"]);
            bf2.add("delta");
            a.expect(bf1.bits).toBe(1024);
            a.expect(bf1.hashes).toBe(4);
            a.expect(bf1.seed).toBe(42n);
            a.expect(bf1.setBits).toBeGreaterThan(0);
            a.expect(bf1.mayContain("alpha")).toBe(true);
            a.expect(Array.from(bf1.mayContainMany(["alpha", "beta", "gamma"]))).toEqual([1, 1, 1]);

            bf1.merge(bf2);
            a.expect(bf1.mayContain("delta")).toBe(true);
            a.expect(bf1.clone().equals(bf1)).toBe(true);

            const dst = new Uint32Array(64);
            a.expect(bf1.copyInto(dst)).toBeGreaterThan(0);
            bf1.clear();
            a.expect(bf1.setBits).toBe(0);
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.ascii({ min: 1, max: 12 }), { min: 1, max: 20 }),
                trials: 20,
                seed: 1701,
                encode(keys) {
                    const bf = new BloomFilter(512, 3, { seed: 7n });
                    bf.addMany(keys);
                    return bf.serialize();
                },
                decode: (bytes) => BloomFilter.deserialize(bytes),
                compare(got, keys) {
                    return keys.every((k) => got.mayContain(k));
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new BloomFilter(x));
            verify.prototypeIntegrity(a, () => { const bf = new BloomFilter(128, 3); bf.add("x"); bf.mayContain("x"); });
        });
    });
});

// ============================================================================
// 18. Trie
// ============================================================================
m.cls("Trie", (c) => {
    c.fn("core", (t) => {
        t.it("supports insert, has, delete, keysWithPrefix, hasPrefix, longestPrefix, iterator", (a) => {
            const tr = new Trie();
            tr.insert("app").insert("apple").insert("banana");
            a.expect(tr.size).toBe(3);
            a.expect(tr.has("app")).toBe(true);
            a.expect(tr.has("ap")).toBe(false);
            a.expect(tr.hasPrefix("ap")).toBe(true);
            a.expect(tr.hasPrefix("z")).toBe(false);
            a.expect(tr.keysWithPrefix("app").sort()).toEqual(["app", "apple"]);
            a.expect(tr.longestPrefix("applesauce")).toBe("apple");
            a.expect(Array.from(tr).sort()).toEqual(["app", "apple", "banana"]);
            a.expect(tr.delete("apple")).toBe(true);
            a.expect(tr.delete("apple")).toBe(false);
            a.expect(tr.longestPrefix("applesauce")).toBe("app");
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Set model", (a) => {
            const WORDS = ["a", "ab", "abc", "abd", "b", "ba", "bb", "c", "cat", "car", "cart"];
            verify.stateMachine(a, {
                create: () => new Trie(),
                model: () => new Set(),
                trials: 8,
                steps: 50,
                seed: 1801,
                commands: [
                    { name: "insert", run(sut, ref, rng) { const w = rng.pick(WORDS); sut.insert(w); ref.add(w); } },
                    { name: "delete", run(sut, ref, rng, asrt) { const w = rng.pick(WORDS); asrt.eq(sut.delete(w), ref.delete(w)); } },
                    {
                        name: "prefix",
                        run(sut, ref, rng, asrt) {
                            const p = rng.pick(["", "a", "ab", "b", "ca", "z"]);
                            const want = Array.from(ref).filter((w) => w.startsWith(p)).sort();
                            asrt.eq(sut.hasPrefix(p), want.length > 0);
                            asrt.deep(sut.keysWithPrefix(p).sort(), want);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.size);
                    asrt.deep(Array.from(sut).sort(), Array.from(ref).sort());
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.ascii({ min: 1, max: 10 }), { min: 0, max: 25 }),
                trials: 25,
                seed: 1802,
                encode(arr) { const tr = new Trie(); for (const s of arr) tr.insert(s); return tr.serialize(); },
                decode: (bytes) => Array.from(Trie.deserialize(bytes)).sort(),
                compare: (got, orig) => JSON.stringify(got) === JSON.stringify(Array.from(new Set(orig)).sort()),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("handles hostile args and preserves prototype integrity", (a) => {
            const tr = new Trie();
            verify.hostileArgs(a, (x) => tr.insert(x));
            verify.prototypeIntegrity(a, () => { const t2 = new Trie(); t2.insert("hi"); t2.has("hi"); });
        });
    });
});

// ============================================================================
// 19. Multiset
// ============================================================================
m.cls("Multiset", (c) => {
    c.fn("core", (t) => {
        t.it("supports add, remove, count, has, setCount, delete, elementSet, entrySet, clear", (a) => {
            const ms = new Multiset();
            a.expect(ms.add("a", 3)).toBe(3);
            a.expect(ms.add("b")).toBe(1);
            a.expect(ms.size).toBe(2);
            a.expect(ms.totalSize).toBe(4);
            a.expect(ms.remove("a", 2)).toBe(1);
            a.expect(ms.count("a")).toBe(1);
            ms.setCount("c", 5);
            a.expect(ms.has("c")).toBe(true);
            a.expect(ms.elementSet().sort()).toEqual(["a", "b", "c"]);
            a.expect(ms.entrySet().sort((x, y) => x[0].localeCompare(y[0]))).toEqual([["a", 1], ["b", 1], ["c", 5]]);
            a.expect(ms.delete("c")).toBe(true);
            ms.clear();
            a.expect(ms.size).toBe(0);
            a.expect(ms.totalSize).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map<string, number> model", (a) => {
            const KEYS = ["a", "b", "c", "d", "e"];
            verify.stateMachine(a, {
                create: () => new Multiset(),
                model: () => new Map(),
                trials: 8,
                steps: 50,
                seed: 1901,
                commands: [
                    {
                        name: "add",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KEYS);
                            const n = rng.int(1, 5);
                            const next = (ref.get(k) || 0) + n;
                            ref.set(k, next);
                            asrt.eq(sut.add(k, n), next);
                        },
                    },
                    {
                        name: "remove",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KEYS);
                            const n = rng.int(1, 5);
                            const cur = ref.get(k) || 0;
                            const next = Math.max(0, cur - n);
                            if (next === 0) ref.delete(k); else ref.set(k, next);
                            asrt.eq(sut.remove(k, n), next);
                        },
                    },
                    { name: "delete", run(sut, ref, rng, asrt) { const k = rng.pick(KEYS); asrt.eq(sut.delete(k), ref.delete(k)); } },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.size);
                    let total = 0;
                    for (const v of ref.values()) total += v;
                    asrt.eq(sut.totalSize, total);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 6 }), gen.int(1, 20)), { min: 0, max: 20 }),
                trials: 20,
                seed: 1902,
                encode(pairs) { const ms = new Multiset(); for (const [k, n] of pairs) ms.add(k, n); return ms.serialize(); },
                decode: (bytes) => Multiset.deserialize(bytes).entrySet().sort((x, y) => x[0].localeCompare(y[0])),
                compare(got, pairs) {
                    const ref = new Map();
                    for (const [k, n] of pairs) ref.set(k, (ref.get(k) || 0) + n);
                    const want = Array.from(ref.entries()).sort((x, y) => x[0].localeCompare(y[0]));
                    return JSON.stringify(got) === JSON.stringify(want);
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("handles hostile args and preserves prototype integrity", (a) => {
            const ms = new Multiset();
            verify.hostileArgs(a, (x) => ms.setCount("a", x));
            verify.prototypeIntegrity(a, () => { const m2 = new Multiset(); m2.add("x", 2); m2.remove("x", 1); });
        });
    });
});

// ============================================================================
// 20. Multimap
// ============================================================================
m.cls("Multimap", (c) => {
    c.fn("core", (t) => {
        t.it("supports put, get, count, delete, removeAt, keys, entries, iterator", (a) => {
            const mm = new Multimap();
            mm.put("a", 1).put("a", 2).put("b", 3);
            a.expect(mm.size).toBe(3);
            a.expect(mm.keyCount).toBe(2);
            a.expect(mm.get("a")).toEqual([1, 2]);
            a.expect(mm.count("a")).toBe(2);
            a.expect(mm.removeAt("a", 0)).toBe(1);
            a.expect(mm.get("a")).toEqual([2]);
            a.expect(mm.keys().sort()).toEqual(["a", "b"]);
            a.expect(mm.entries().length).toBe(2);
            a.expect(mm.delete("a")).toBe(1);
            a.expect(mm.keyCount).toBe(1);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map<string, number[]> model", (a) => {
            const KEYS = ["a", "b", "c", "d"];
            verify.stateMachine(a, {
                create: () => new Multimap(),
                model: () => new Map(),
                trials: 8,
                steps: 45,
                seed: 2001,
                commands: [
                    {
                        name: "put",
                        run(sut, ref, rng) {
                            const k = rng.pick(KEYS);
                            const v = rng.int(0, 100);
                            sut.put(k, v);
                            if (!ref.has(k)) ref.set(k, []);
                            ref.get(k).push(v);
                        },
                    },
                    {
                        name: "removeAt",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KEYS);
                            const arr = ref.get(k);
                            if (!arr || arr.length === 0) {
                                asrt.eq(sut.removeAt(k, 0), undefined);
                            } else {
                                const idx = rng.int(0, arr.length - 1);
                                const [want] = arr.splice(idx, 1);
                                if (arr.length === 0) ref.delete(k);
                                asrt.eq(sut.removeAt(k, idx), want);
                            }
                        },
                    },
                    {
                        name: "delete",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KEYS);
                            const n = ref.has(k) ? ref.get(k).length : 0;
                            ref.delete(k);
                            asrt.eq(sut.delete(k), n);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.keyCount, ref.size);
                    for (const k of KEYS) asrt.deep(sut.get(k), ref.get(k) || []);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 5 }), gen.int(-100, 100)), { min: 0, max: 20 }),
                trials: 20,
                seed: 2002,
                encode(pairs) { const mm = new Multimap(); for (const [k, v] of pairs) mm.put(k, v); return mm.serialize(); },
                decode(bytes) {
                    const mm = Multimap.deserialize(bytes);
                    return mm.keys().sort().map((k) => [k, mm.get(k)]);
                },
                compare(got, pairs) {
                    const ref = new Map();
                    for (const [k, v] of pairs) { if (!ref.has(k)) ref.set(k, []); ref.get(k).push(v); }
                    const want = Array.from(ref.keys()).sort().map((k) => [k, ref.get(k)]);
                    return JSON.stringify(got) === JSON.stringify(want);
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const mm = new Multimap();
            verify.hostileArgs(a, (x) => mm.removeAt("a", x));
            verify.prototypeIntegrity(a, () => { const m2 = new Multimap(); m2.put("a", 1); m2.get("a"); });
        });
    });
});

// ============================================================================
// 21. BiMap
// ============================================================================
m.cls("BiMap", (c) => {
    c.fn("core", (t) => {
        t.it("supports set, forceSet, get, keyOf, has, hasValue, delete, deleteValue, entries, inverseEntries", (a) => {
            const bm = new BiMap();
            bm.set("k1", "v1").set("k2", "v2");
            a.expect(() => bm.set("k3", "v1")).toThrow(TypeError);
            bm.forceSet("k3", "v1");
            a.expect(bm.has("k1")).toBe(false);
            a.expect(bm.get("k3")).toBe("v1");
            a.expect(bm.keyOf("v1")).toBe("k3");
            a.expect(bm.hasValue("v2")).toBe(true);
            a.expect(bm.deleteValue("v2")).toBe(true);
            a.expect(bm.entries()).toEqual([["k3", "v1"]]);
            a.expect(bm.inverseEntries()).toEqual([["v1", "k3"]]);
            bm.clear();
            a.expect(bm.size).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches dual-Map bijection model", (a) => {
            const KS = ["k1", "k2", "k3", "k4", "k5"];
            const VS = ["v1", "v2", "v3", "v4", "v5"];
            verify.stateMachine(a, {
                create: () => new BiMap(),
                model: () => ({ fwd: new Map(), inv: new Map() }),
                trials: 8,
                steps: 50,
                seed: 2101,
                commands: [
                    {
                        name: "forceSet",
                        run(sut, ref, rng) {
                            const k = rng.pick(KS);
                            const v = rng.pick(VS);
                            sut.forceSet(k, v);
                            if (ref.fwd.has(k)) ref.inv.delete(ref.fwd.get(k));
                            if (ref.inv.has(v)) ref.fwd.delete(ref.inv.get(v));
                            ref.fwd.set(k, v);
                            ref.inv.set(v, k);
                        },
                    },
                    {
                        name: "delete",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KS);
                            const existed = ref.fwd.has(k);
                            if (existed) { ref.inv.delete(ref.fwd.get(k)); ref.fwd.delete(k); }
                            asrt.eq(sut.delete(k), existed);
                        },
                    },
                    {
                        name: "deleteValue",
                        run(sut, ref, rng, asrt) {
                            const v = rng.pick(VS);
                            const existed = ref.inv.has(v);
                            if (existed) { ref.fwd.delete(ref.inv.get(v)); ref.inv.delete(v); }
                            asrt.eq(sut.deleteValue(v), existed);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.fwd.size);
                    for (const [k, v] of ref.fwd) {
                        asrt.eq(sut.get(k), v);
                        asrt.eq(sut.keyOf(v), k);
                    }
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 6 }), gen.ascii({ min: 1, max: 6 })), { min: 0, max: 15 }),
                trials: 20,
                seed: 2102,
                encode(pairs) { const bm = new BiMap(); for (const [k, v] of pairs) bm.forceSet(k, v); return bm.serialize(); },
                decode: (bytes) => BiMap.deserialize(bytes).entries().sort((x, y) => x[0].localeCompare(y[0])),
                compare(got, pairs) {
                    const bm = new BiMap();
                    for (const [k, v] of pairs) bm.forceSet(k, v);
                    return JSON.stringify(got) === JSON.stringify(bm.entries().sort((x, y) => x[0].localeCompare(y[0])));
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("handles hostile args and preserves prototype integrity", (a) => {
            const bm = new BiMap();
            verify.hostileArgs(a, (x) => bm.set(x, "v"));
            verify.prototypeIntegrity(a, () => { const b2 = new BiMap(); b2.set("a", "b"); b2.keyOf("b"); });
        });
    });
});

// ============================================================================
// 22. ZSet
// ============================================================================
m.cls("ZSet", (c) => {
    c.fn("core", (t) => {
        t.it("supports add, incrBy, score, rank, revRank, at, range, rangeByScore, countByScore, popMin/Max, removeRange", (a) => {
            const z = new ZSet();
            a.expect(z.add("alice", 10)).toBe(true);
            a.expect(z.add("bob", 20)).toBe(true);
            a.expect(z.add("carol", 10)).toBe(true);
            a.expect(z.incrBy("alice", 5)).toBe(15);
            a.expect(z.score("alice")).toBe(15);
            a.expect(z.rank("carol")).toBe(0);
            a.expect(z.revRank("bob")).toBe(0);
            a.expect(z.at(-1)).toEqual(["bob", 20]);
            a.expect(z.range(0, -1)).toEqual([["carol", 10], ["alice", 15], ["bob", 20]]);
            a.expect(z.rangeByScore(10, 15)).toEqual([["carol", 10], ["alice", 15]]);
            a.expect(z.countByScore(10, 20)).toBe(3);
            a.expect(z.popMin()).toEqual(["carol", 10]);
            a.expect(z.popMax()).toEqual(["bob", 20]);
            z.add("x", 1); z.add("y", 2); z.add("z", 3);
            a.expect(z.removeRangeByScore(1, 2)).toBe(2);
            a.expect(z.removeRangeByRank(0, 0)).toBe(1);
            z.clear();
            a.expect(z.size).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map reference model", (a) => {
            const MEMBERS = ["m0", "m1", "m2", "m3", "m4", "m5", "m6"];
            const sortedRef = (ref) => Array.from(ref.entries()).sort((x, y) => (x[1] !== y[1] ? x[1] - y[1] : (x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : 0)));
            verify.stateMachine(a, {
                create: () => new ZSet(),
                model: () => new Map(),
                trials: 8,
                steps: 50,
                seed: 2201,
                commands: [
                    {
                        name: "add",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(MEMBERS);
                            const sc = rng.int(-20, 20);
                            const isNew = !ref.has(k);
                            ref.set(k, sc);
                            asrt.eq(sut.add(k, sc), isNew);
                        },
                    },
                    {
                        name: "incrBy",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(MEMBERS);
                            const d = rng.int(-10, 10);
                            const next = (ref.get(k) || 0) + d;
                            ref.set(k, next);
                            asrt.eq(sut.incrBy(k, d), next);
                        },
                    },
                    { name: "delete", run(sut, ref, rng, asrt) { const k = rng.pick(MEMBERS); asrt.eq(sut.delete(k), ref.delete(k)); } },
                ],
                invariant(sut, ref, asrt) {
                    const want = sortedRef(ref);
                    asrt.eq(sut.size, want.length);
                    asrt.deep(sut.entries(), want);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 6 }), gen.int(-200, 200)), { min: 0, max: 20 }),
                trials: 20,
                seed: 2202,
                encode(pairs) { const z = new ZSet(); for (const [m0, s] of pairs) z.add(m0, s); return z.serialize(); },
                decode: (bytes) => ZSet.deserialize(bytes).entries(),
                compare(got, pairs) {
                    const z = new ZSet();
                    for (const [m0, s] of pairs) z.add(m0, s);
                    return JSON.stringify(got) === JSON.stringify(z.entries());
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const z = new ZSet();
            verify.hostileArgs(a, (x) => z.add("a", x));
            verify.prototypeIntegrity(a, () => { const z2 = new ZSet(); z2.add("a", 1); z2.rank("a"); });
        });
    });
});

// ============================================================================
// 23. OrderedMap
// ============================================================================
m.cls("OrderedMap", (c) => {
    c.fn("core", (t) => {
        t.it("supports set, get, seeks, rank, at, rangeQuery, prefix, deleteRange", (a) => {
            const om = new OrderedMap();
            om.set("b", 2).set("a", 1).set("ba", 3).set("c", 4);
            a.expect(om.firstKey()).toBe("a");
            a.expect(om.lastKey()).toBe("c");
            a.expect(om.floorKey("bb")).toBe("ba");
            a.expect(om.ceilKey("bb")).toBe("c");
            a.expect(om.lowerKey("b")).toBe("a");
            a.expect(om.higherKey("b")).toBe("ba");
            a.expect(om.rank("ba")).toBe(2);
            a.expect(om.at(-1)).toEqual(["c", 4]);
            a.expect(om.prefix("b")).toEqual([["b", 2], ["ba", 3]]);
            a.expect(om.rangeQuery("a", "ba", { reverse: true })).toEqual([["ba", 3], ["b", 2], ["a", 1]]);
            a.expect(om.deleteRange("b", "ba")).toBe(2);
            a.expect(om.keys()).toEqual(["a", "c"]);
            om.clear();
            a.expect(om.size).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map reference model", (a) => {
            const KEYS = ["a", "aa", "ab", "b", "ba", "c", "ca", "d"];
            verify.stateMachine(a, {
                create: () => new OrderedMap(),
                model: () => new Map(),
                trials: 8,
                steps: 50,
                seed: 2301,
                commands: [
                    { name: "set", run(sut, ref, rng) { const k = rng.pick(KEYS); const v = rng.int(0, 100); sut.set(k, v); ref.set(k, v); } },
                    { name: "delete", run(sut, ref, rng, asrt) { const k = rng.pick(KEYS); asrt.eq(sut.delete(k), ref.delete(k)); } },
                    {
                        name: "prefix",
                        run(sut, ref, rng, asrt) {
                            const p = rng.pick(["a", "b", "c"]);
                            const want = Array.from(ref.entries()).filter(([k]) => k.startsWith(p)).sort((x, y) => (x[0] < y[0] ? -1 : 1));
                            asrt.deep(sut.prefix(p), want);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    const want = Array.from(ref.entries()).sort((x, y) => (x[0] < y[0] ? -1 : 1));
                    asrt.eq(sut.size, want.length);
                    asrt.deep(sut.entries(), want);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 8 }), gen.int(-200, 200)), { min: 0, max: 20 }),
                trials: 20,
                seed: 2302,
                encode(pairs) { const om = new OrderedMap(); for (const [k, v] of pairs) om.set(k, v); return om.serialize(); },
                decode: (bytes) => OrderedMap.deserialize(bytes).entries(),
                compare(got, pairs) {
                    const om = new OrderedMap();
                    for (const [k, v] of pairs) om.set(k, v);
                    return JSON.stringify(got) === JSON.stringify(om.entries());
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("handles hostile args and preserves prototype integrity", (a) => {
            const om = new OrderedMap();
            verify.hostileArgs(a, (x) => om.at(x));
            verify.prototypeIntegrity(a, () => { const m2 = new OrderedMap(); m2.set("a", 1); m2.floorKey("b"); });
        });
    });
});

// ============================================================================
// 24. RoaringBitmap
// ============================================================================
m.cls("RoaringBitmap", (c) => {
    c.fn("core", (t) => {
        t.it("supports add, tryAdd, addRange, removeRange, rank, select, set algebra, jaccard, iterators", (a) => {
            const rb = RoaringBitmap.from([10, 20, 70000]);
            a.expect(rb.tryAdd(20)).toBe(false);
            a.expect(rb.tryAdd(30)).toBe(true);
            rb.addRange(100, 105);
            rb.removeRange(102, 104);
            a.expect(rb.has(101)).toBe(true);
            a.expect(rb.has(102)).toBe(false);
            a.expect(rb.rank(30)).toBe(3);
            a.expect(rb.select(0)).toBe(10);
            a.expect(rb.rangeCardinality(10, 31)).toBe(3);
            a.expect(rb.min()).toBe(10);
            a.expect(rb.max()).toBe(70000);

            const rb2 = RoaringBitmap.from([20, 30, 99999]);
            a.expect(rb.andCardinality(rb2)).toBe(2);
            a.expect(rb.orCardinality(rb2)).toBe(rb.size + 1);
            a.expect(rb.xorCardinality(rb2)).toBe(rb.size - 1);
            a.expect(rb.andNotCardinality(rb2)).toBe(rb.size - 2);
            a.expect(rb.intersects(rb2)).toBe(true);
            a.expect(rb.isSubsetOf(rb.clone().or(rb2))).toBe(true);
            a.expect(rb.jaccard(rb)).toBe(1);

            const c1 = rb.clone().and(rb2);
            a.expect(Array.from(c1.toArray())).toEqual([20, 30]);
            const c2 = rb.clone().andNot(rb2);
            a.expect(c2.has(20)).toBe(false);
            const c3 = rb.clone().xor(rb2);
            a.expect(c3.has(99999)).toBe(true);

            const dst = new Uint32Array(2);
            a.expect(c1.copyInto(dst)).toBe(2);
            a.expect(Array.from(dst)).toEqual([20, 30]);
            a.expect(Array.from(c1.rvalues())).toEqual([30, 20]);
            c1.shrinkToFit();
            c1.clear();
            a.expect(c1.isEmpty()).toBe(true);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Set model", (a) => {
            verify.stateMachine(a, {
                create: () => new RoaringBitmap(),
                model: () => new Set(),
                trials: 8,
                steps: 45,
                seed: 2401,
                commands: [
                    { name: "add", run(sut, ref, rng) { const x = rng.int(0, 120); sut.add(x); ref.add(x); } },
                    { name: "delete", run(sut, ref, rng, asrt) { const x = rng.int(0, 120); asrt.eq(sut.delete(x), ref.delete(x)); } },
                    {
                        name: "addRange",
                        run(sut, ref, rng) {
                            const lo = rng.int(0, 100);
                            const hi = lo + rng.int(0, 15);
                            sut.addRange(lo, hi);
                            for (let i = lo; i < hi; i++) ref.add(i);
                        },
                    },
                    {
                        name: "removeRange",
                        run(sut, ref, rng) {
                            const lo = rng.int(0, 100);
                            const hi = lo + rng.int(0, 15);
                            sut.removeRange(lo, hi);
                            for (let i = lo; i < hi; i++) ref.delete(i);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    const want = Array.from(ref).sort((x, y) => x - y);
                    asrt.eq(sut.size, want.length);
                    asrt.deep(Array.from(sut.toArray()), want);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(0, 100000), { min: 0, max: 30 }),
                trials: 25,
                seed: 2402,
                encode: (arr) => RoaringBitmap.from(arr).serialize(),
                decode: (bytes) => Array.from(RoaringBitmap.deserialize(bytes).toArray()),
                compare: (got, orig) => JSON.stringify(got) === JSON.stringify(Array.from(new Set(orig)).sort((x, y) => x - y)),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const rb = new RoaringBitmap();
            verify.hostileArgs(a, (x) => rb.add(x));
            verify.prototypeIntegrity(a, () => RoaringBitmap.from([1, 2]).or(RoaringBitmap.from([3])));
        });
    });
});

// ============================================================================
// 25. TDigest
// ============================================================================
m.cls("TDigest", (c) => {
    c.fn("core", (t) => {
        t.it("estimates quantiles/cdfs accurately and supports addMany, merge, clone, equals, copyInto", (a) => {
            const td = new TDigest(100);
            const vals = [];
            for (let i = 1; i <= 1000; i++) vals.push(i);
            td.addMany(vals);
            a.expect(td.count).toBe(1000);
            a.expect(td.min).toBe(1);
            a.expect(td.max).toBe(1000);
            a.expect(td.mean).toBeCloseTo(500.5, 6);
            a.expect(td.compression).toBe(100);
            a.expect(td.quantile(0.5)).toBeCloseTo(500.5, 10);
            a.expect(td.quantiles([0, 0.5, 1]).length).toBe(3);
            a.expect(td.cdf(500)).toBeCloseTo(0.5, 0.05);
            a.expect(td.cdfs([1, 500, 1000]).length).toBe(3);

            const td2 = new TDigest(100);
            td2.add(2000, 10);
            const cp = td.clone();
            a.expect(cp.equals(td)).toBe(true);
            cp.merge(td2);
            a.expect(cp.count).toBe(1010);
            a.expect(cp.max).toBe(2000);

            const dst = new Float64Array(16);
            a.expect(td.copyInto(dst)).toBeGreaterThan(0);
            td.clear();
            a.expect(td.count).toBe(0);
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize with bit-exact equality", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.int(-1000, 1000), { min: 1, max: 40 }),
                trials: 20,
                seed: 2501,
                encode(arr) { const td = new TDigest(50); td.addMany(arr); return td.serialize(); },
                decode: (bytes) => TDigest.deserialize(bytes),
                compare(got, arr) {
                    const orig = new TDigest(50);
                    orig.addMany(arr);
                    return got.equals(orig);
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new TDigest(x));
            verify.prototypeIntegrity(a, () => { const td = new TDigest(); td.add(1).add(2); td.quantile(0.5); });
        });
    });
});

// ============================================================================
// 26. TopK
// ============================================================================
m.cls("TopK", (c) => {
    c.fn("core", (t) => {
        t.it("tracks heavy hitters, supports addMany, countMany, hasMany, error, list, merge, clone, equals, copyInto", (a) => {
            const tk = new TopK(3);
            tk.addMany(["hot", "hot", "hot", "warm", "warm", "cold"]);
            a.expect(tk.k).toBe(3);
            a.expect(tk.size).toBe(3);
            a.expect(tk.total).toBe(6);
            a.expect(tk.has("hot")).toBe(true);
            a.expect(tk.count("hot")).toBe(3);
            a.expect(tk.error("hot")).toBe(0);
            a.expect(Array.from(tk.hasMany(["hot", "missing"]))).toEqual([1, 0]);
            a.expect(Array.from(tk.countMany(["hot", "warm"]))).toEqual([3, 2]);
            a.expect(tk.list()[0][0]).toBe("hot");

            const tk2 = new TopK(3);
            tk2.add("hot", 5);
            const cp = tk.clone();
            a.expect(cp.equals(tk)).toBe(true);
            cp.merge(tk2);
            a.expect(cp.count("hot")).toBe(8);
            const dst = new Float64Array(3);
            a.expect(cp.copyInto(dst)).toBe(3);
            tk.clear();
            a.expect(tk.size).toBe(0);
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.ascii({ min: 1, max: 6 }), { min: 1, max: 25 }),
                trials: 20,
                seed: 2601,
                encode(arr) { const tk = new TopK(5); tk.addMany(arr); return tk.serialize(); },
                decode: (bytes) => TopK.deserialize(bytes),
                compare(got, arr) {
                    const orig = new TopK(5);
                    orig.addMany(arr);
                    return got.equals(orig);
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new TopK(x));
            verify.prototypeIntegrity(a, () => { const tk = new TopK(4); tk.add("a"); tk.list(); });
        });
    });
});

// ============================================================================
// 27. CuckooFilter
// ============================================================================
m.cls("CuckooFilter", (c) => {
    c.fn("core", (t) => {
        t.it("supports add, mayContain, delete, batch ops, clone, equals, copyInto", (a) => {
            const cf = new CuckooFilter(128, { seed: 99n });
            a.expect(cf.add("k1")).toBe(true);
            a.expect(cf.addMany(["k2", "k3", "k4"])).toBe(3);
            a.expect(cf.size).toBe(4);
            a.expect(cf.seed).toBe(99n);
            a.expect(cf.loadFactor).toBeGreaterThan(0);
            a.expect(Array.from(cf.mayContainMany(["k1", "k2", "k3", "k4"]))).toEqual([1, 1, 1, 1]);
            a.expect(cf.delete("k2")).toBe(true);
            a.expect(cf.deleteMany(["k3", "k4"])).toBe(2);
            a.expect(cf.size).toBe(1);
            a.expect(cf.clone().equals(cf)).toBe(true);
            const dst = new Uint16Array(16);
            a.expect(cf.copyInto(dst)).toBe(16);
            cf.clear();
            a.expect(cf.size).toBe(0);
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.ascii({ min: 1, max: 10 }), { min: 1, max: 20 }),
                trials: 20,
                seed: 2701,
                encode(arr) { const cf = new CuckooFilter(128, { seed: 11n }); cf.addMany(arr); return cf.serialize(); },
                decode: (bytes) => CuckooFilter.deserialize(bytes),
                compare(got, arr) {
                    const orig = new CuckooFilter(128, { seed: 11n });
                    orig.addMany(arr);
                    return got.equals(orig);
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new CuckooFilter(x));
            verify.prototypeIntegrity(a, () => { const cf = new CuckooFilter(32); cf.add("a"); cf.delete("a"); });
        });
    });
});

// ============================================================================
// 28. IndexedHeap
// ============================================================================
m.cls("IndexedHeap", (c) => {
    c.fn("core", (t) => {
        t.it("supports min/max, push, updateMany, decreaseKeyMany, popEntry, popUntil, topN, drainInto", (a) => {
            const ih = IndexedHeap.from([1, 2, 3], [30, 10, 20]);
            a.expect(ih.isMax).toBe(false);
            a.expect(ih.peek()).toBe(2);
            a.expect(ih.peekPriority()).toBe(10);
            a.expect(ih.priority(3)).toBe(20);
            a.expect(ih.has(1)).toBe(true);
            a.expect(Array.from(ih.hasMany([1, 99]))).toEqual([1, 0]);
            a.expect(ih.updateMany([1, 99], [5, 1])).toBe(1);
            a.expect(ih.decreaseKeyMany([3, 4], [25, 15])).toBe(1); // 3 not lowered (20 < 25), 4 inserted
            a.expect(Array.from(ih.topN(3))).toEqual([1, 2, 4]);
            a.expect(Array.from(ih.popUntil(15))).toEqual([1, 2, 4]);
            a.expect(ih.popEntry()).toEqual([3, 20]);

            const maxH = new IndexedHeap({ max: true });
            maxH.pushMany([10, 20, 30], [1, 5, 3]);
            a.expect(maxH.peek()).toBe(20);
            const idDst = new Uint32Array(3);
            const prDst = new Float64Array(3);
            a.expect(maxH.drainInto(idDst, prDst)).toBe(3);
            a.expect(Array.from(idDst)).toEqual([20, 30, 10]);
            a.expect(Array.from(prDst)).toEqual([5, 3, 1]);
            maxH.shrinkToFit();
            maxH.clear();
            a.expect(maxH.size).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map<id, priority> reference model", (a) => {
            verify.stateMachine(a, {
                create: () => new IndexedHeap(),
                model: () => new Map(),
                trials: 8,
                steps: 50,
                seed: 2801,
                commands: [
                    { name: "push", run(sut, ref, rng) { const id = rng.int(0, 15); const p = rng.int(-50, 50); sut.push(id, p); ref.set(id, p); } },
                    { name: "delete", run(sut, ref, rng, asrt) { const id = rng.int(0, 15); asrt.eq(sut.delete(id), ref.delete(id)); } },
                    {
                        name: "pop",
                        run(sut, ref, _rng, asrt) {
                            if (ref.size === 0) { asrt.eq(sut.pop(), undefined); return; }
                            const sorted = Array.from(ref.entries()).sort((x, y) => (x[1] !== y[1] ? x[1] - y[1] : x[0] - y[0]));
                            const [bestId] = sorted[0];
                            ref.delete(bestId);
                            asrt.eq(sut.pop(), bestId);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.size);
                    if (ref.size > 0) {
                        const sorted = Array.from(ref.entries()).sort((x, y) => (x[1] !== y[1] ? x[1] - y[1] : x[0] - y[0]));
                        asrt.eq(sut.peek(), sorted[0][0]);
                        asrt.eq(sut.peekPriority(), sorted[0][1]);
                    }
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(0, 50), gen.int(-200, 200)), { min: 0, max: 25 }),
                trials: 20,
                seed: 2802,
                encode(pairs) { const ih = new IndexedHeap(); for (const [id, p] of pairs) ih.push(id, p); return ih.serialize(); },
                decode: (bytes) => IndexedHeap.deserialize(bytes),
                compare(got, pairs) {
                    const orig = new IndexedHeap();
                    for (const [id, p] of pairs) orig.push(id, p);
                    return got.equals(orig);
                },
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new IndexedHeap(x));
            verify.prototypeIntegrity(a, () => IndexedHeap.from([1, 2], [2, 1]).pop());
        });
    });
});

// ============================================================================
// 29. SyntaxTree
// ============================================================================
m.cls("SyntaxTree", (c) => {
    c.fn("core", (t) => {
        t.it("builds fromParents and answers structural, subtree, ancestor, join, and save/load queries", (a) => {
            // 0: Program (root)
            //   1: Func (role: decl)
            //     2: Block
            //       3: Ident (value: 42)
            //     4: Ident (role: param, value: 7)
            const st = SyntaxTree.fromParents({
                parent: new Uint32Array([0xFFFFFFFF, 0, 1, 2, 1]),
                kind: new Uint16Array([0, 1, 2, 3, 3]),
                role: new Uint8Array([0, 1, 0, 0, 2]),
                tok: new Uint32Array([0, 0, 2, 3, 1]),
                tokEnd: new Uint32Array([5, 5, 4, 4, 2]),
                value: new Uint32Array([0, 0, 0, 42, 7]),
            }, {
                kinds: ["Program", "Func", "Block", "Ident"],
                roles: ["none", "decl", "param"],
            });

            a.expect(st.size).toBe(5);
            a.expect(st.roots).toBe(1);
            a.expect(st.kinds).toEqual(["Program", "Func", "Block", "Ident"]);
            a.expect(st.roles).toEqual(["none", "decl", "param"]);
            a.expect(st.memoryUsage).toBeGreaterThan(0);

            a.expect(st.kind(0)).toBe(0);
            a.expect(st.kindName(1)).toBe("Func");
            a.expect(st.parent(0)).toBe(-1);
            a.expect(st.parent(1)).toBe(0);
            a.expect(st.end(0)).toBe(5);
            a.expect(st.depth(3)).toBe(3);
            a.expect(st.role(1)).toBe(1);
            a.expect(st.value(3)).toBe(42);
            a.expect(st.orig(3)).toBe(3);
            a.expect(st.span(3)).toEqual([3, 4]);
            a.expect(st.column("kind").length).toBe(5);
            a.expect(Array.from(st.children())).toEqual([0]);
            a.expect(Array.from(st.children(1))).toEqual([2, 4]);
            a.expect(Array.from(st.ofKind("Ident"))).toEqual([3, 4]);
            a.expect(st.ancestorOfKind(3, "Func")).toBe(1);
            a.expect(st.isAncestor(1, 3)).toBe(true);
            a.expect(st.isAncestor(3, 1)).toBe(false);
            a.expect(Array.from(st.findInSubtree(0, { kind: "Ident", value: 42 }))).toEqual([3]);
            a.expect(Array.from(st.childrenOfKind(1, "Ident"))).toEqual([4]);
            a.expect(st.childByRole(1, "param")).toBe(4);
            a.expect(st.nearestAncestorAny(3, ["Func", "Program"])).toBe(1);
            a.expect(Array.from(st.subtreesJoin("Func", "Ident"))).toEqual([1, 3, 1, 4]);

            const cp = st.clone();
            a.expect(cp.equals(st)).toBe(true);
            const p = tmpPath("syntaxtree");
            st.save(p, { fsync: false });
            a.expect(SyntaxTree.load(p).equals(st)).toBe(true);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => SyntaxTree.fromParents(x, { kinds: ["A"] }));
            verify.prototypeIntegrity(a, () => {
                SyntaxTree.fromParents({ parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]) }, { kinds: ["Root"] });
            });
        });
    });
});

// ============================================================================
// 30. Interner
// ============================================================================
m.cls("Interner", (c) => {
    c.fn("core", (t) => {
        t.it("supports intern, lookup, has, get, batch ops, iterators, clone, equals, clear", (a) => {
            const intern = Interner.from(["foo", "bar", "foo"]);
            a.expect(intern.size).toBe(2);
            a.expect(intern.lookup("foo")).toBe(0);
            a.expect(intern.lookup("bar")).toBe(1);
            a.expect(intern.lookup("baz")).toBe(undefined);
            a.expect(intern.has("bar")).toBe(true);
            a.expect(intern.get(1)).toBe("bar");
            a.expect(intern.intern("baz")).toBe(2);
            a.expect(Array.from(intern.internMany(["bar", "qux"]))).toEqual([1, 3]);
            a.expect(intern.getMany([0, 3, 99])).toEqual(["foo", "qux", undefined]);
            a.expect(Array.from(intern.lookupMany(["foo", "missing", "qux"]))).toEqual([0, -1, 3]);
            a.expect(Array.from(intern.values())).toEqual(["foo", "bar", "baz", "qux"]);
            a.expect(Array.from(intern.rkeys())).toEqual([3, 2, 1, 0]);
            a.expect(Array.from(intern.entries())).toEqual([[0, "foo"], [1, "bar"], [2, "baz"], [3, "qux"]]);
            a.expect(intern.clone().equals(intern)).toBe(true);
            a.expect(intern.bytes).toBeGreaterThan(0);
            intern.shrinkToFit();
            intern.clear();
            a.expect(intern.size).toBe(0);
            a.expect(intern.intern("fresh")).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map + Array dictionary model", (a) => {
            const WORDS = ["alpha", "beta", "gamma", "delta", "eps", "zeta", ""];
            verify.stateMachine(a, {
                create: () => new Interner(),
                model: () => ({ byStr: new Map(), byId: [] }),
                trials: 8,
                steps: 45,
                seed: 3001,
                commands: [
                    {
                        name: "intern",
                        run(sut, ref, rng, asrt) {
                            const s = rng.pick(WORDS);
                            let id = ref.byStr.get(s);
                            if (id === undefined) {
                                id = ref.byId.length;
                                ref.byId.push(s);
                                ref.byStr.set(s, id);
                            }
                            asrt.eq(sut.intern(s), id);
                        },
                    },
                    {
                        name: "lookup",
                        run(sut, ref, rng, asrt) {
                            const s = rng.pick(WORDS);
                            asrt.eq(sut.lookup(s), ref.byStr.get(s));
                        },
                    },
                    {
                        name: "get",
                        run(sut, ref, rng, asrt) {
                            const id = rng.int(0, WORDS.length + 1);
                            asrt.eq(sut.get(id), ref.byId[id]);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.byId.length);
                    asrt.deep(Array.from(sut), ref.byId);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.ascii({ min: 0, max: 12 }), { min: 0, max: 25 }),
                trials: 25,
                seed: 3002,
                encode: (arr) => Interner.from(arr).serialize(),
                decode: (bytes) => Array.from(Interner.deserialize(bytes)),
                compare: (got, orig) => JSON.stringify(got) === JSON.stringify(Array.from(new Set(orig))),
            });
        });
    });

    c.fn("adversarial", (t) => {
        t.it("handles hostile args and preserves prototype integrity", (a) => {
            const intern = new Interner();
            verify.hostileArgs(a, (x) => intern.get(x));
            verify.prototypeIntegrity(a, () => { const i2 = new Interner(); i2.intern("a"); i2.lookup("a"); });
        });
    });
});

// ============================================================================
// 31. XArray
// ============================================================================
m.cls("XArray", (c) => {
    c.fn("core", (t) => {
        t.it("supports set, get, has, delete, batch ops, marks, ranges, 64-bit indices, iterators, clone, equals", (a) => {
            const xa = new XArray();
            a.expect(xa.size).toBe(0);
            a.expect(xa.next()).toBe(undefined);

            xa.set(0, "zero").set(100, "hundred").set(1n << 60n, "big");
            a.expect(xa.size).toBe(3);
            a.expect(xa.get(0)).toBe("zero");
            a.expect(xa.get(100)).toBe("hundred");
            a.expect(xa.get(1n << 60n)).toBe("big");
            a.expect(xa.has(100)).toBe(true);
            a.expect(xa.has(50)).toBe(false);

            // Marks on occupied vs empty slots
            a.expect(xa.mark(50, 0, true)).toBe(false);
            a.expect(xa.mark(100, 0, true)).toBe(true);
            a.expect(xa.mark(100, 2, true)).toBe(true);
            a.expect(xa.mark(1n << 60n, 0, true)).toBe(true);
            a.expect(xa.isMarked(100, 0)).toBe(true);
            a.expect(xa.isMarked(100, 1)).toBe(false);
            a.expect(xa.isMarked(100, 2)).toBe(true);
            // Overwriting occupied slot preserves marks
            xa.set(100, "hundred-v2");
            a.expect(xa.isMarked(100, 0)).toBe(true);
            a.expect(xa.get(100)).toBe("hundred-v2");

            a.expect(xa.next(1)).toEqual([100, "hundred-v2"]);
            a.expect(xa.next(101)).toEqual([1n << 60n, "big"]);
            a.expect(xa.nextMarked(0, 0)).toEqual([100, "hundred-v2"]);
            a.expect(xa.nextMarked(0, 101)).toEqual([1n << 60n, "big"]);
            a.expect(xa.nextMarked(2, 0, 200)).toEqual([100, "hundred-v2"]);

            // findMarked throws RangeError when a marked index > 2^53-1 is in range
            a.expect(() => xa.findMarked(0, 0)).toThrow(RangeError);
            a.expect(Array.from(xa.findMarked(0, 0, 1000))).toEqual([100]);

            const u64 = new BigUint64Array(4);
            a.expect(xa.findMarkedInto(0, u64, 0)).toBe(2);
            a.expect(Array.from(u64.subarray(0, 2))).toEqual([100n, 1n << 60n]);

            const f64 = new Float64Array(4);
            a.expect(xa.findMarkedInto(2, f64, 0, 200)).toBe(1);
            a.expect(f64[0]).toBe(100);

            // Batch ops
            xa.setMany(new BigUint64Array([10n, 20n]), ["ten", "twenty"]);
            a.expect(xa.getMany([10, 20, 999])).toEqual(["ten", "twenty", undefined]);
            a.expect(Array.from(xa.hasMany([0, 10, 999]))).toEqual([1, 1, 0]);
            a.expect(() => xa.setMany([1, 2], ["only-one"])).toThrow(RangeError);

            // Iterators
            a.expect(Array.from(xa.keys())).toEqual([0, 10, 20, 100, 1n << 60n]);
            a.expect(Array.from(xa.rkeys())).toEqual([1n << 60n, 100, 20, 10, 0]);
            a.expect(Array.from(xa.values())).toEqual(["zero", "ten", "twenty", "hundred-v2", "big"]);
            a.expect(Array.from(xa.rvalues())).toEqual(["big", "hundred-v2", "twenty", "ten", "zero"]);
            a.expect(xa.entries(10, 100)).toEqual([[10, "ten"], [20, "twenty"], [100, "hundred-v2"]]);
            a.expect(Array.from(xa.rentries()).length).toBe(5);

            // Clone, equals, bytes, shrinkToFit
            const cp = xa.clone();
            a.expect(cp.equals(xa)).toBe(true);
            cp.mark(100, 0, false);
            a.expect(cp.equals(xa)).toBe(false);
            a.expect(xa.bytes).toBeGreaterThan(0);

            // deleteMany & eraseRange
            a.expect(xa.deleteMany([10, 999])).toBe(1);
            a.expect(xa.eraseRange(0, 100)).toBe(3); // 0, 20, 100
            a.expect(xa.size).toBe(1);
            a.expect(xa.delete(1n << 60n)).toBe(true);
            a.expect(xa.delete(1n << 60n)).toBe(false);
            xa.shrinkToFit();
            xa.clear();
            a.expect(xa.size).toBe(0);

            // XArray.from pairs and typed array
            const fromPairs = XArray.from([[5, "a"], [15, "b"]]);
            a.expect(fromPairs.size).toBe(2);
            a.expect(fromPairs.get(15)).toBe("b");
            const fromTA = XArray.from(new Int32Array([10, 20, 30]));
            a.expect(Array.from(fromTA.entries())).toEqual([[0, 10], [1, 20], [2, 30]]);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches Map + mark-bit model under random set/delete/mark/eraseRange/next", (a) => {
            verify.stateMachine(a, {
                create: () => new XArray(),
                model: () => ({ vals: new Map(), marks: [new Set(), new Set(), new Set()] }),
                trials: 8,
                steps: 50,
                seed: 3101,
                commands: [
                    {
                        name: "set",
                        run(sut, ref, rng) {
                            const k = rng.int(0, 40);
                            const v = rng.int(-100, 100);
                            sut.set(k, v);
                            ref.vals.set(k, v);
                        },
                    },
                    {
                        name: "delete",
                        run(sut, ref, rng, asrt) {
                            const k = rng.int(0, 40);
                            const had = ref.vals.delete(k);
                            for (const s of ref.marks) s.delete(k);
                            asrt.eq(sut.delete(k), had);
                        },
                    },
                    {
                        name: "mark",
                        run(sut, ref, rng, asrt) {
                            const k = rng.int(0, 40);
                            const mIdx = rng.int(0, 2);
                            const on = rng.int(0, 1) === 1;
                            const ok = ref.vals.has(k);
                            if (ok) {
                                if (on) ref.marks[mIdx].add(k);
                                else ref.marks[mIdx].delete(k);
                            }
                            asrt.eq(sut.mark(k, mIdx, on), ok);
                        },
                    },
                    {
                        name: "eraseRange",
                        run(sut, ref, rng, asrt) {
                            const lo = rng.int(0, 35);
                            const hi = rng.int(lo, 40);
                            let removed = 0;
                            for (const k of Array.from(ref.vals.keys())) {
                                if (k >= lo && k <= hi) {
                                    ref.vals.delete(k);
                                    for (const s of ref.marks) s.delete(k);
                                    removed++;
                                }
                            }
                            asrt.eq(sut.eraseRange(lo, hi), removed);
                        },
                    },
                    {
                        name: "nextMarked",
                        run(sut, ref, rng, asrt) {
                            const mIdx = rng.int(0, 2);
                            const from = rng.int(0, 40);
                            const sorted = Array.from(ref.marks[mIdx]).filter((k) => k >= from).sort((x, y) => x - y);
                            const want = sorted.length > 0 ? [sorted[0], ref.vals.get(sorted[0])] : undefined;
                            asrt.deep(sut.nextMarked(mIdx, from), want);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.vals.size);
                    const sorted = Array.from(ref.vals.entries()).sort((x, y) => x[0] - y[0]);
                    asrt.deep(sut.entries(), sorted);
                },
            });
        });
    });

    c.fn("persist", (t) => {
        t.it("roundtrips via save/load preserving values and marks", (a) => {
            const xa = new XArray();
            xa.set(0, "a").set(42, "b").set(1n << 58n, "c");
            xa.mark(42, 1, true);
            xa.mark(1n << 58n, 2, true);
            const p = tmpPath("xarray");
            xa.save(p, { fsync: false });
            const loaded = XArray.load(p);
            a.expect(loaded.equals(xa)).toBe(true);
            a.expect(loaded.isMarked(42, 1)).toBe(true);
            a.expect(loaded.isMarked(1n << 58n, 2)).toBe(true);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const xa = new XArray();
            verify.hostileArgs(a, (x) => xa.set(x, 1));
            verify.hostileArgs(a, (x) => xa.mark(0, x, true));
            verify.prototypeIntegrity(a, () => {
                const x2 = new XArray();
                x2.set(1, "v");
                x2.get(1);
                x2.mark(1, 0, true);
            });
        });
    });
});

// ============================================================================
// 32. PatriciaTrie
// ============================================================================
m.cls("PatriciaTrie", (c) => {
    c.fn("core", (t) => {
        t.it("supports string keys, byte keys, and CIDR IPv4/IPv6 longest-prefix routing", (a) => {
            // String mode
            const pt = new PatriciaTrie();
            a.expect(pt.size).toBe(0);
            pt.set("", "root").set("a", 1).set("app", 2).set("apple", 3).set("banana", 4);
            a.expect(pt.size).toBe(5);
            a.expect(pt.get("app")).toBe(2);
            a.expect(pt.has("apple")).toBe(true);
            a.expect(pt.has("ap")).toBe(false);
            a.expect(pt.longestPrefix("applesauce")).toEqual(["apple", 3]);
            a.expect(pt.longestPrefix("apricot")).toEqual(["a", 1]);
            a.expect(pt.longestPrefix("zzz")).toEqual(["", "root"]);
            a.expect(pt.withPrefix("app")).toEqual([["app", 2], ["apple", 3]]);
            a.expect(pt.delete("apple")).toBe(true);
            a.expect(pt.delete("apple")).toBe(false);
            a.expect(pt.longestPrefix("applesauce")).toEqual(["app", 2]);

            // Bytes mode
            const bpt = new PatriciaTrie({ keys: "bytes" });
            const k1 = new Uint8Array([1, 2]);
            const k2 = new Uint8Array([1, 2, 3, 4]);
            bpt.set(k1, "short").set(k2, "long");
            a.expect(bpt.size).toBe(2);
            a.expect(bpt.get(k1)).toBe("short");
            a.expect(bpt.has(k2)).toBe(true);
            const lp = bpt.longestPrefix(new Uint8Array([1, 2, 3, 9]));
            a.expect(lp[1]).toBe("short");
            a.expect(Array.from(lp[0])).toEqual([1, 2]);
            a.expect(bpt.withPrefix(new Uint8Array([1, 2])).length).toBe(2);
            a.expect(bpt.delete(k1)).toBe(true);
            a.expect(bpt.size).toBe(1);

            // CIDR mode
            const cidr = new PatriciaTrie();
            cidr.addCIDR("10.0.0.0/8", "private-10");
            cidr.addCIDR("10.1.2.0/24", "subnet");
            cidr.addCIDR("10.1.2.3", "host");
            cidr.addCIDR("2001:db8::/32", "v6-doc");
            a.expect(cidr.matchIP("10.1.2.3")).toBe("host");
            a.expect(cidr.matchIP("10.1.2.99")).toBe("subnet");
            a.expect(cidr.matchIP("10.9.9.9")).toBe("private-10");
            a.expect(cidr.matchIP("192.168.1.1")).toBe(undefined);
            a.expect(cidr.matchIP("2001:db8::1")).toBe("v6-doc");
            a.expect(cidr.matchIP("::ffff:10.1.2.3")).toBe(undefined);
            a.expect(cidr.deleteCIDR("10.1.2.3")).toBe(true);
            a.expect(cidr.deleteCIDR("10.1.2.3")).toBe(false);
            a.expect(cidr.matchIP("10.1.2.3")).toBe("subnet");
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map model under set/delete/get/longestPrefix/withPrefix", (a) => {
            const KEYS = ["", "a", "ab", "abc", "abd", "b", "ba", "bb", "cat", "car", "cart", "dog"];
            verify.stateMachine(a, {
                create: () => new PatriciaTrie(),
                model: () => new Map(),
                trials: 8,
                steps: 50,
                seed: 3201,
                commands: [
                    {
                        name: "set",
                        run(sut, ref, rng) {
                            const k = rng.pick(KEYS);
                            const v = rng.int(-50, 50);
                            sut.set(k, v);
                            ref.set(k, v);
                        },
                    },
                    {
                        name: "delete",
                        run(sut, ref, rng, asrt) {
                            const k = rng.pick(KEYS);
                            asrt.eq(sut.delete(k), ref.delete(k));
                        },
                    },
                    {
                        name: "longestPrefix",
                        run(sut, ref, rng, asrt) {
                            const q = rng.pick(["abce", "cartoon", "b", "zzz", ""]);
                            let best = undefined;
                            for (const [k, v] of ref) {
                                if (q.startsWith(k) && (!best || k.length > best[0].length)) {
                                    best = [k, v];
                                }
                            }
                            asrt.deep(sut.longestPrefix(q), best);
                        },
                    },
                    {
                        name: "withPrefix",
                        run(sut, ref, rng, asrt) {
                            const p = rng.pick(["", "a", "ab", "c", "z"]);
                            const want = Array.from(ref.entries())
                                .filter(([k]) => k.startsWith(p))
                                .sort((x, y) => (x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : 0));
                            asrt.deep(sut.withPrefix(p), want);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.size);
                    for (const k of KEYS) asrt.eq(sut.get(k), ref.get(k));
                },
            });
        });
    });

    c.fn("persist", (t) => {
        t.it("roundtrips string, bytes, and CIDR tries via save/load", (a) => {
            const pt = new PatriciaTrie();
            pt.set("alpha", 1).set("alphabet", 2).set("beta", 3);
            const p1 = tmpPath("patricia_str");
            pt.save(p1, { fsync: false });
            const loaded1 = PatriciaTrie.load(p1);
            a.expect(loaded1.size).toBe(3);
            a.expect(loaded1.withPrefix("")).toEqual(pt.withPrefix(""));

            const cidr = new PatriciaTrie();
            cidr.addCIDR("192.168.0.0/16", "lan").addCIDR("192.168.1.0/24", "home");
            const p2 = tmpPath("patricia_cidr");
            cidr.save(p2, { fsync: false });
            const loaded2 = PatriciaTrie.load(p2);
            a.expect(loaded2.matchIP("192.168.1.5")).toBe("home");
            a.expect(loaded2.matchIP("192.168.2.5")).toBe("lan");
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new PatriciaTrie(x));
            const pt = new PatriciaTrie();
            a.expect(() => pt.addCIDR("not-a-cidr", 1)).toThrow();
            verify.prototypeIntegrity(a, () => {
                const t2 = new PatriciaTrie();
                t2.set("abc", 1);
                t2.longestPrefix("abcdef");
            });
        });
    });
});

// ============================================================================
// 33. CSRGraph
// ============================================================================
m.cls("CSRGraph", (c) => {
    c.fn("core", (t) => {
        t.it("supports directed/undirected construction, neighbors, weights, degree, bfs, dijkstra, pagerank, components", (a) => {
            const g = new CSRGraph(5, [
                [0, 1, 2],
                [0, 2, 5],
                [1, 2, 1],
                [2, 3, 3],
            ]);
            a.expect(g.nodes).toBe(5);
            a.expect(g.edgeCount).toBe(4);
            a.expect(g.degree(0)).toBe(2);
            a.expect(g.degree(4)).toBe(0);
            a.expect(Array.from(g.neighbors(0)).sort((x, y) => x - y)).toEqual([1, 2]);
            a.expect(g.weights(0).length).toBe(2);

            a.expect(Array.from(g.bfs(0))).toEqual([0, 1, 1, 2, -1]);
            const dj = g.dijkstra(0);
            a.expect(Array.from(dj.dist)).toEqual([0, 2, 3, 6, Infinity]);
            a.expect(Array.from(dj.prev)).toEqual([-1, 0, 1, 2, -1]);

            const pr = g.pagerank({ damping: 0.85, iterations: 100, tolerance: 1e-10 });
            a.expect(pr.length).toBe(5);
            const sum = Array.from(pr).reduce((acc, x) => acc + x, 0);
            a.expect(Math.abs(sum - 1)).toBeLessThan(1e-6);

            const comps = g.components();
            a.expect(comps.count).toBe(2); // {0,1,2,3} and {4}
            a.expect(comps.labels[0]).toBe(comps.labels[3]);
            a.expect(comps.labels[4]).not.toBe(comps.labels[0]);

            // Undirected graph stores each edge twice
            const ug = new CSRGraph(3, [[0, 1], [1, 2]], { directed: false });
            a.expect(ug.edgeCount).toBe(4);
            a.expect(Array.from(ug.bfs(2))).toEqual([2, 1, 0]);

            // Negative weight throws RangeError in dijkstra
            const neg = new CSRGraph(2, [[0, 1, -1]]);
            a.expect(() => neg.dijkstra(0)).toThrow(RangeError);
        });
    });

    c.fn("differential", (t) => {
        t.it("matches reference BFS and Dijkstra on random weighted graphs", (a) => {
            const N = 8;
            verify.differential(a, {
                gen: gen.array(gen.tuple(gen.int(0, 7), gen.int(0, 7), gen.int(1, 20)), { min: 0, max: 20 }),
                trials: 25,
                seed: 3301,
                impl(edges) {
                    const g = new CSRGraph(N, edges);
                    return {
                        bfs: Array.from(g.bfs(0)),
                        dist: Array.from(g.dijkstra(0).dist),
                    };
                },
                oracle(edges) {
                    const adj = Array.from({ length: N }, () => []);
                    for (const [u, v, w] of edges) adj[u].push([v, w]);
                    const bfsRef = new Int32Array(N).fill(-1);
                    bfsRef[0] = 0;
                    const q = [0];
                    for (let i = 0; i < q.length; i++) {
                        const u = q[i];
                        for (const [v] of adj[u]) {
                            if (bfsRef[v] === -1) {
                                bfsRef[v] = bfsRef[u] + 1;
                                q.push(v);
                            }
                        }
                    }
                    const distRef = new Float64Array(N).fill(Infinity);
                    distRef[0] = 0;
                    for (let iter = 0; iter < N - 1; iter++) {
                        for (const [u, v, w] of edges) {
                            if (distRef[u] + w < distRef[v]) distRef[v] = distRef[u] + w;
                        }
                    }
                    return {
                        bfs: Array.from(bfsRef),
                        dist: Array.from(distRef),
                    };
                },
            });
        });
    });

    c.fn("persist", (t) => {
        t.it("roundtrips via save/load", (a) => {
            const g = new CSRGraph(4, [[0, 1, 1.5], [1, 2, 2.5], [2, 3, 3.5]]);
            const p = tmpPath("csrgraph");
            g.save(p, { fsync: false });
            const loaded = CSRGraph.load(p);
            a.expect(loaded.nodes).toBe(4);
            a.expect(loaded.edgeCount).toBe(3);
            a.expect(Array.from(loaded.dijkstra(0).dist)).toEqual([0, 1.5, 4, 7.5]);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new CSRGraph(x, []));
            verify.prototypeIntegrity(a, () => {
                const g = new CSRGraph(3, [[0, 1, 1]]);
                g.bfs(0);
                g.dijkstra(0);
            });
        });
    });
});

// ============================================================================
// 34. RStarTree
// ============================================================================
m.cls("RStarTree", (c) => {
    c.fn("core", (t) => {
        t.it("supports insert, remove, search, nearest, multi-dimensional boxes, and splits", (a) => {
            const rt = new RStarTree(2);
            a.expect(rt.dims).toBe(2);
            a.expect(rt.size).toBe(0);
            a.expect(rt.search([0, 0], [10, 10])).toEqual([]);
            a.expect(rt.nearest([0, 0], 3)).toEqual([]);

            for (let i = 0; i < 60; i++) {
                rt.insert([i * 2, i * 2], [i * 2 + 1, i * 2 + 1], i);
            }
            a.expect(rt.size).toBe(60);
            a.expect(rt.height).toBeGreaterThanOrEqual(1);

            // Edges are inclusive
            a.expect(rt.search([1, 1], [4, 4]).sort((x, y) => x - y)).toEqual([0, 1, 2]);
            const nn = rt.nearest([10.5, 10.5], 2);
            a.expect(nn.length).toBe(2);
            a.expect(nn[0].id).toBe(5);
            a.expect(nn[0].distance).toBe(0);

            a.expect(rt.remove([10, 10], [11, 11], 5)).toBe(true);
            a.expect(rt.remove([10, 10], [11, 11], 5)).toBe(false);
            a.expect(rt.size).toBe(59);

            // 3D tree
            const rt3 = new RStarTree(3);
            rt3.insert([0, 0, 0], [1, 1, 1], 7);
            a.expect(rt3.search([0.5, 0.5, 0.5], [2, 2, 2])).toEqual([7]);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches brute-force box list under insert, remove, search, nearest", (a) => {
            function boxDist(pt, lo, hi) {
                let s = 0;
                for (let d = 0; d < pt.length; d++) {
                    const dx = pt[d] < lo[d] ? lo[d] - pt[d] : pt[d] > hi[d] ? pt[d] - hi[d] : 0;
                    s += dx * dx;
                }
                return Math.sqrt(s);
            }
            let nextId = 1;
            verify.stateMachine(a, {
                create: () => new RStarTree(2),
                model: () => [],
                trials: 6,
                steps: 40,
                seed: 3401,
                commands: [
                    {
                        name: "insert",
                        run(sut, ref, rng) {
                            const x1 = rng.int(-20, 20), y1 = rng.int(-20, 20);
                            const x2 = x1 + rng.int(0, 8), y2 = y1 + rng.int(0, 8);
                            const id = nextId++;
                            sut.insert([x1, y1], [x2, y2], id);
                            ref.push({ lo: [x1, y1], hi: [x2, y2], id });
                        },
                    },
                    {
                        name: "remove",
                        run(sut, ref, rng, asrt) {
                            if (ref.length === 0) return;
                            const idx = rng.int(0, ref.length - 1);
                            const item = ref.splice(idx, 1)[0];
                            asrt.eq(sut.remove(item.lo, item.hi, item.id), true);
                        },
                    },
                    {
                        name: "search",
                        run(sut, ref, rng, asrt) {
                            const x1 = rng.int(-25, 25), y1 = rng.int(-25, 25);
                            const x2 = x1 + rng.int(0, 15), y2 = y1 + rng.int(0, 15);
                            const want = ref
                                .filter((b) => b.lo[0] <= x2 && b.hi[0] >= x1 && b.lo[1] <= y2 && b.hi[1] >= y1)
                                .map((b) => b.id)
                                .sort((x, y) => x - y);
                            const got = sut.search([x1, y1], [x2, y2]).sort((x, y) => x - y);
                            asrt.deep(got, want);
                        },
                    },
                    {
                        name: "nearest",
                        run(sut, ref, rng, asrt) {
                            const pt = [rng.int(-25, 25), rng.int(-25, 25)];
                            const k = rng.int(1, 4);
                            const got = sut.nearest(pt, k);
                            const wantLen = Math.min(k, ref.length);
                            asrt.eq(got.length, wantLen);
                            if (wantLen > 0) {
                                const minRef = Math.min(...ref.map((b) => boxDist(pt, b.lo, b.hi)));
                                asrt.ok(Math.abs(got[0].distance - minRef) < 1e-9);
                            }
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.length);
                },
            });
        });
    });

    c.fn("persist", (t) => {
        t.it("roundtrips via save/load preserving query results", (a) => {
            const rt = new RStarTree(2);
            for (let i = 0; i < 30; i++) rt.insert([i, i], [i + 2, i + 2], i);
            const p = tmpPath("rstartree");
            rt.save(p, { fsync: false });
            const loaded = RStarTree.load(p);
            a.expect(loaded.size).toBe(30);
            a.expect(loaded.dims).toBe(2);
            a.expect(loaded.search([5, 5], [10, 10]).sort((x, y) => x - y))
                .toEqual(rt.search([5, 5], [10, 10]).sort((x, y) => x - y));
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new RStarTree(x));
            verify.prototypeIntegrity(a, () => {
                const rt = new RStarTree(2);
                rt.insert([0, 0], [1, 1], 1);
                rt.search([0, 0], [1, 1]);
            });
        });
    });
});

// ============================================================================
// 35. SuffixArray
// ============================================================================
m.cls("SuffixArray", (c) => {
    c.fn("core", (t) => {
        t.it("supports string & bytes, array, lcp, count, countMany, find, longestRepeat, iterators, cache, clone, equals", (a) => {
            const sa = new SuffixArray("banana", { cache: true });
            a.expect(sa.length).toBe(6);
            a.expect(Array.from(sa.array())).toEqual([5, 3, 1, 0, 4, 2]);
            a.expect(Array.from(sa.lcp())).toEqual([0, 1, 3, 0, 0, 2]);
            a.expect(sa.count("ana")).toBe(2);
            a.expect(sa.count("")).toBe(0);
            a.expect(sa.count("xyz")).toBe(0);
            a.expect(sa.find("ana")).toEqual([1, 3]);
            a.expect(Array.from(sa.countMany(["a", "na", "ban", "z"]))).toEqual([3, 2, 1, 0]);
            a.expect(sa.longestRepeat()).toEqual({ start: 1, length: 3 });

            a.expect(Array.from(sa.values())).toEqual([5, 3, 1, 0, 4, 2]);
            a.expect(Array.from(sa.rvalues())).toEqual([2, 4, 0, 1, 3, 5]);
            a.expect(Array.from(sa)).toEqual([5, 3, 1, 0, 4, 2]);
            a.expect(sa.bytes).toBeGreaterThan(0);

            const cp = sa.clone();
            a.expect(cp.equals(sa)).toBe(true);
            a.expect(sa.equals(new SuffixArray("banan"))).toBe(false);

            // No repeat
            a.expect(new SuffixArray("abcdef").longestRepeat()).toBe(undefined);
            // Empty text
            const empty = new SuffixArray("");
            a.expect(empty.length).toBe(0);
            a.expect(empty.count("a")).toBe(0);
            a.expect(empty.longestRepeat()).toBe(undefined);

            // Bytes mode
            const bsa = new SuffixArray(new Uint8Array([1, 2, 1, 2, 3]));
            a.expect(bsa.length).toBe(5);
            a.expect(bsa.count(new Uint8Array([1, 2]))).toBe(2);
            a.expect(bsa.find(new Uint8Array([1, 2]))).toEqual([0, 2]);
            a.expect(bsa.equals(new SuffixArray(new Uint8Array([1, 2, 1, 2, 3])))).toBe(true);

            // countMany refuses a string source
            a.expect(() => sa.countMany("ana")).toThrow(TypeError);
        });
    });

    c.fn("differential", (t) => {
        t.it("matches naive JS suffix sort and substring search on random strings", (a) => {
            verify.differential(a, {
                gen: gen.ascii({ min: 1, max: 30 }),
                trials: 30,
                seed: 3501,
                impl(text) {
                    const sa = new SuffixArray(text);
                    const pat = text.slice(0, Math.min(3, text.length));
                    return {
                        arr: Array.from(sa.array()),
                        count: sa.count(pat),
                        find: sa.find(pat),
                    };
                },
                oracle(text) {
                    const n = text.length;
                    const arr = Array.from({ length: n }, (_, i) => i).sort((i, j) => {
                        const si = text.slice(i), sj = text.slice(j);
                        return si < sj ? -1 : si > sj ? 1 : 0;
                    });
                    const pat = text.slice(0, Math.min(3, n));
                    const find = [];
                    for (let i = 0; i + pat.length <= n; i++) {
                        if (text.slice(i, i + pat.length) === pat) find.push(i);
                    }
                    return { arr, count: find.length, find };
                },
            });
        });
    });

    c.fn("persist", (t) => {
        t.it("roundtrips via save/load", (a) => {
            const sa = new SuffixArray("mississippi");
            const p = tmpPath("suffixarray");
            sa.save(p, { fsync: false });
            const loaded = SuffixArray.load(p);
            a.expect(loaded.equals(sa)).toBe(true);
            a.expect(loaded.find("issi")).toEqual([1, 4]);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new SuffixArray("abc", x));
            verify.prototypeIntegrity(a, () => {
                const sa = new SuffixArray("banana");
                sa.count("ana");
                sa.find("na");
            });
        });
    });
});

// ============================================================================
// 36. Table
// ============================================================================
m.cls("Table", (c) => {
    c.fn("core", (t) => {
        t.it("supports put, get, has, delete, row, column, cells, iterator", (a) => {
            const tbl = new Table();
            a.expect(tbl.size).toBe(0);
            tbl.put("r1", "c1", 10).put("r1", "c2", 20).put("r2", "c1", 30);
            a.expect(tbl.size).toBe(3);
            a.expect(tbl.get("r1", "c1")).toBe(10);
            a.expect(tbl.get("r1", "missing")).toBe(undefined);
            a.expect(tbl.has("r2", "c1")).toBe(true);
            a.expect(tbl.has("r2", "c2")).toBe(false);

            a.expect(tbl.row("r1").sort((x, y) => x[0].localeCompare(y[0]))).toEqual([["c1", 10], ["c2", 20]]);
            a.expect(tbl.row("none")).toEqual([]);
            a.expect(tbl.column("c1").sort((x, y) => x[0].localeCompare(y[0]))).toEqual([["r1", 10], ["r2", 30]]);
            a.expect(tbl.column("none")).toEqual([]);
            a.expect(tbl.cells().length).toBe(3);
            a.expect(Array.from(tbl).length).toBe(3);

            // Overwrite and delete
            tbl.put("r1", "c1", 99);
            a.expect(tbl.size).toBe(3);
            a.expect(tbl.get("r1", "c1")).toBe(99);
            a.expect(tbl.delete("r1", "c1")).toBe(true);
            a.expect(tbl.delete("r1", "c1")).toBe(false);
            a.expect(tbl.size).toBe(2);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches nested Map model under put/delete/get/row/column", (a) => {
            const ROWS = ["r0", "r1", "r2", "r3"];
            const COLS = ["c0", "c1", "c2", "c3"];
            verify.stateMachine(a, {
                create: () => new Table(),
                model: () => new Map(),
                trials: 8,
                steps: 50,
                seed: 3601,
                commands: [
                    {
                        name: "put",
                        run(sut, ref, rng) {
                            const r = rng.pick(ROWS), col = rng.pick(COLS), v = rng.int(-50, 50);
                            sut.put(r, col, v);
                            ref.set(`${r}\0${col}`, [r, col, v]);
                        },
                    },
                    {
                        name: "delete",
                        run(sut, ref, rng, asrt) {
                            const r = rng.pick(ROWS), col = rng.pick(COLS);
                            asrt.eq(sut.delete(r, col), ref.delete(`${r}\0${col}`));
                        },
                    },
                    {
                        name: "row",
                        run(sut, ref, rng, asrt) {
                            const r = rng.pick(ROWS);
                            const want = Array.from(ref.values())
                                .filter(([rr]) => rr === r)
                                .map(([, cc, v]) => [cc, v])
                                .sort((x, y) => x[0].localeCompare(y[0]));
                            const got = sut.row(r).sort((x, y) => x[0].localeCompare(y[0]));
                            asrt.deep(got, want);
                        },
                    },
                    {
                        name: "column",
                        run(sut, ref, rng, asrt) {
                            const col = rng.pick(COLS);
                            const want = Array.from(ref.values())
                                .filter(([, cc]) => cc === col)
                                .map(([rr, , v]) => [rr, v])
                                .sort((x, y) => x[0].localeCompare(y[0]));
                            const got = sut.column(col).sort((x, y) => x[0].localeCompare(y[0]));
                            asrt.deep(got, want);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.size);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 5 }), gen.ascii({ min: 1, max: 5 }), gen.int(-200, 200)), { min: 0, max: 20 }),
                trials: 25,
                seed: 3602,
                encode(cells) {
                    const tbl = new Table();
                    for (const [r, col, v] of cells) tbl.put(r, col, v);
                    return tbl.serialize();
                },
                decode(bytes) {
                    return Table.deserialize(bytes).cells().sort();
                },
                compare(got, cells) {
                    const ref = new Table();
                    for (const [r, col, v] of cells) ref.put(r, col, v);
                    return JSON.stringify(got) === JSON.stringify(ref.cells().sort());
                },
            });
            const tbl = new Table();
            tbl.put("a", "b", 123);
            const p = tmpPath("table");
            tbl.save(p, { fsync: false });
            a.expect(Table.load(p).get("a", "b")).toBe(123);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("handles hostile args and preserves prototype integrity", (a) => {
            const tbl = new Table();
            verify.hostileArgs(a, (x) => tbl.put(x, "c", 1));
            verify.prototypeIntegrity(a, () => {
                const t2 = new Table();
                t2.put("r", "c", 1);
                t2.get("r", "c");
            });
        });
    });
});

// ============================================================================
// 37. RangeSet
// ============================================================================
m.cls("RangeSet", (c) => {
    c.fn("core", (t) => {
        t.it("supports add, remove, merging, splitting, contains, encloses, intersects, complement, measure, clear", (a) => {
            const rs = new RangeSet();
            a.expect(rs.size).toBe(0);
            a.expect(rs.measure).toBe(0);

            rs.add(0, 5).add(5, 10).add(20, 30);
            a.expect(rs.size).toBe(2);
            a.expect(rs.ranges()).toEqual([[0, 10], [20, 30]]);
            a.expect(rs.measure).toBe(20);
            a.expect(rs.contains(0)).toBe(true);
            a.expect(rs.contains(9.99)).toBe(true);
            a.expect(rs.contains(10)).toBe(false);
            a.expect(rs.encloses(2, 8)).toBe(true);
            a.expect(rs.encloses(8, 22)).toBe(false);
            a.expect(rs.intersects(9, 15)).toBe(true);
            a.expect(rs.intersects(10, 20)).toBe(false);
            a.expect(rs.complement(0, 35)).toEqual([[10, 20], [30, 35]]);

            // Split by remove
            rs.remove(3, 7);
            a.expect(rs.ranges()).toEqual([[0, 3], [7, 10], [20, 30]]);
            a.expect(Array.from(rs)).toEqual([[0, 3], [7, 10], [20, 30]]);
            a.expect(rs.measure).toBe(16);

            // Empty/inverted range is a no-op; NaN throws RangeError
            rs.add(5, 5).add(8, 4);
            a.expect(rs.size).toBe(3);
            a.expect(() => rs.add(NaN, 5)).toThrow(RangeError);
            a.expect(() => rs.add(0, NaN)).toThrow(RangeError);

            rs.clear();
            a.expect(rs.size).toBe(0);
            a.expect(rs.measure).toBe(0);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches boolean-cell model over [0, 40)", (a) => {
            const N = 40;
            verify.stateMachine(a, {
                create: () => new RangeSet(),
                model: () => new Uint8Array(N),
                trials: 8,
                steps: 50,
                seed: 3701,
                commands: [
                    {
                        name: "add",
                        run(sut, ref, rng) {
                            const lo = rng.int(0, N - 1);
                            const hi = rng.int(lo, N);
                            sut.add(lo, hi);
                            for (let i = lo; i < hi; i++) ref[i] = 1;
                        },
                    },
                    {
                        name: "remove",
                        run(sut, ref, rng) {
                            const lo = rng.int(0, N - 1);
                            const hi = rng.int(lo, N);
                            sut.remove(lo, hi);
                            for (let i = lo; i < hi; i++) ref[i] = 0;
                        },
                    },
                    {
                        name: "queries",
                        run(sut, ref, rng, asrt) {
                            const lo = rng.int(0, N - 1);
                            const hi = rng.int(lo + 1, N);
                            let allIn = true, anyIn = false;
                            for (let i = lo; i < hi; i++) {
                                if (ref[i]) anyIn = true;
                                else allIn = false;
                            }
                            asrt.eq(sut.contains(lo), ref[lo] === 1);
                            asrt.eq(sut.encloses(lo, hi), allIn);
                            asrt.eq(sut.intersects(lo, hi), anyIn);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    let sum = 0;
                    for (let i = 0; i < N; i++) sum += ref[i];
                    asrt.eq(sut.measure, sum);
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(-50, 50), gen.int(1, 20)), { min: 0, max: 15 }),
                trials: 25,
                seed: 3702,
                encode(spans) {
                    const rs = new RangeSet();
                    for (const [lo, len] of spans) rs.add(lo, lo + len);
                    return rs.serialize();
                },
                decode: (bytes) => RangeSet.deserialize(bytes).ranges(),
                compare(got, spans) {
                    const ref = new RangeSet();
                    for (const [lo, len] of spans) ref.add(lo, lo + len);
                    return JSON.stringify(got) === JSON.stringify(ref.ranges());
                },
            });
            const rs = new RangeSet().add(1, 5).add(10, 20);
            const p = tmpPath("rangeset");
            rs.save(p, { fsync: false });
            a.expect(RangeSet.load(p).ranges()).toEqual([[1, 5], [10, 20]]);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const rs = new RangeSet();
            verify.hostileArgs(a, (x) => rs.add(x, 10));
            verify.prototypeIntegrity(a, () => {
                const r2 = new RangeSet();
                r2.add(0, 5);
                r2.contains(2);
            });
        });
    });
});

// ============================================================================
// 38. RangeMap
// ============================================================================
m.cls("RangeMap", (c) => {
    c.fn("core", (t) => {
        t.it("supports put, get, remove, splitting, entries, iterator", (a) => {
            const rm = new RangeMap();
            a.expect(rm.size).toBe(0);
            rm.put(0, 10, "a");
            a.expect(rm.get(0)).toBe("a");
            a.expect(rm.get(9.5)).toBe("a");
            a.expect(rm.get(10)).toBe(undefined);

            // Overlapping put splits into 3 spans
            rm.put(3, 7, "b");
            a.expect(rm.entries()).toEqual([[0, 3, "a"], [3, 7, "b"], [7, 10, "a"]]);
            a.expect(rm.size).toBe(3);

            // Empty range stores nothing
            rm.put(5, 5, "noop").put(8, 2, "noop");
            a.expect(rm.size).toBe(3);

            // Remove middle
            rm.remove(2, 8);
            a.expect(Array.from(rm)).toEqual([[0, 2, "a"], [8, 10, "a"]]);
            a.expect(rm.get(5)).toBe(undefined);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches discrete cell array over [0, 40)", (a) => {
            const N = 40;
            const VALS = ["a", "b", "c", "d"];
            verify.stateMachine(a, {
                create: () => new RangeMap(),
                model: () => new Array(N).fill(undefined),
                trials: 8,
                steps: 50,
                seed: 3801,
                commands: [
                    {
                        name: "put",
                        run(sut, ref, rng) {
                            const lo = rng.int(0, N - 1);
                            const hi = rng.int(lo, N);
                            const v = rng.pick(VALS);
                            sut.put(lo, hi, v);
                            for (let i = lo; i < hi; i++) ref[i] = v;
                        },
                    },
                    {
                        name: "remove",
                        run(sut, ref, rng) {
                            const lo = rng.int(0, N - 1);
                            const hi = rng.int(lo, N);
                            sut.remove(lo, hi);
                            for (let i = lo; i < hi; i++) ref[i] = undefined;
                        },
                    },
                    {
                        name: "get",
                        run(sut, ref, rng, asrt) {
                            const x = rng.int(0, N - 1);
                            asrt.eq(sut.get(x), ref[x]);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    for (let i = 0; i < N; i++) {
                        asrt.eq(sut.get(i), ref[i]);
                    }
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(-30, 30), gen.int(1, 15), gen.int(0, 10)), { min: 0, max: 15 }),
                trials: 25,
                seed: 3802,
                encode(ops) {
                    const rm = new RangeMap();
                    for (const [lo, len, v] of ops) rm.put(lo, lo + len, v);
                    return rm.serialize();
                },
                decode: (bytes) => RangeMap.deserialize(bytes).entries(),
                compare(got, ops) {
                    const ref = new RangeMap();
                    for (const [lo, len, v] of ops) ref.put(lo, lo + len, v);
                    return JSON.stringify(got) === JSON.stringify(ref.entries());
                },
            });
            const rm = new RangeMap().put(0, 10, "x").put(4, 6, "y");
            const p = tmpPath("rangemap");
            rm.save(p, { fsync: false });
            a.expect(RangeMap.load(p).entries()).toEqual(rm.entries());
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const rm = new RangeMap();
            verify.hostileArgs(a, (x) => rm.put(x, 10, "v"));
            verify.prototypeIntegrity(a, () => {
                const r2 = new RangeMap();
                r2.put(0, 5, "v");
                r2.get(2);
            });
        });
    });
});

// ============================================================================
// 39. IntervalTree
// ============================================================================
m.cls("IntervalTree", (c) => {
    c.fn("core", (t) => {
        t.it("supports insert, overlapping, at, degenerate point intervals, and boundary validation", (a) => {
            const it = new IntervalTree();
            a.expect(it.size).toBe(0);
            a.expect(it.overlapping(0, 10)).toEqual([]);
            a.expect(it.at(5)).toEqual([]);

            it.insert(0, 10, "a").insert(5, 15, "b").insert(20, 20, "pt");
            a.expect(it.size).toBe(3);
            a.expect(it.overlapping(8, 12).map((e) => e[2]).sort()).toEqual(["a", "b"]);
            a.expect(it.overlapping(10, 10).map((e) => e[2]).sort()).toEqual(["a", "b"]);
            a.expect(it.overlapping(15, 20).map((e) => e[2]).sort()).toEqual(["b", "pt"]);
            a.expect(it.at(7).map((e) => e[2]).sort()).toEqual(["a", "b"]);
            a.expect(it.at(20)).toEqual([[20, 20, "pt"]]);

            // Inverted or NaN bounds throw RangeError
            a.expect(() => it.insert(10, 5, "bad")).toThrow(RangeError);
            a.expect(() => it.insert(NaN, 5, "bad")).toThrow(RangeError);
            a.expect(() => it.insert(0, NaN, "bad")).toThrow(RangeError);
        });
    });

    c.fn("differential", (t) => {
        t.it("matches brute-force overlap scan on random intervals", (a) => {
            const qLo = -5, qHi = 10;
            verify.differential(a, {
                gen: gen.array(gen.tuple(gen.int(-30, 30), gen.int(1, 20)), { min: 0, max: 25 }),
                trials: 25,
                seed: 3901,
                impl(spans) {
                    const it = new IntervalTree();
                    for (let i = 0; i < spans.length; i++) {
                        it.insert(spans[i][0], spans[i][0] + spans[i][1], i);
                    }
                    return {
                        size: it.size,
                        overlaps: it.overlapping(qLo, qHi).map((e) => e[2]).sort((x, y) => x - y),
                    };
                },
                oracle(spans) {
                    const overlaps = [];
                    for (let i = 0; i < spans.length; i++) {
                        const lo = spans[i][0], hi = lo + spans[i][1];
                        if (lo <= qHi && hi >= qLo) overlaps.push(i);
                    }
                    return { size: spans.length, overlaps };
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(-50, 50), gen.int(0, 20), gen.int(0, 100)), { min: 0, max: 20 }),
                trials: 25,
                seed: 3902,
                encode(items) {
                    const it = new IntervalTree();
                    for (const [lo, len, v] of items) it.insert(lo, lo + len, v);
                    return it.serialize();
                },
                decode: (bytes) => IntervalTree.deserialize(bytes).overlapping(-100, 100).sort(),
                compare(got, items) {
                    const ref = new IntervalTree();
                    for (const [lo, len, v] of items) ref.insert(lo, lo + len, v);
                    return JSON.stringify(got) === JSON.stringify(ref.overlapping(-100, 100).sort());
                },
            });
            const it = new IntervalTree().insert(1, 5, "x").insert(3, 8, "y");
            const p = tmpPath("intervaltree");
            it.save(p, { fsync: false });
            a.expect(IntervalTree.load(p).at(4).map((e) => e[2]).sort()).toEqual(["x", "y"]);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            const it = new IntervalTree();
            verify.hostileArgs(a, (x) => it.insert(x, 10, "v"));
            verify.prototypeIntegrity(a, () => {
                const i2 = new IntervalTree();
                i2.insert(0, 5, "v");
                i2.at(2);
            });
        });
    });
});

// ============================================================================
// 40. CountMinSketch
// ============================================================================
m.cls("CountMinSketch", (c) => {
    c.fn("core", (t) => {
        t.it("supports add, count, addMany, countMany, merge, clear, clone, equals, copyInto", (a) => {
            const cms1 = new CountMinSketch(256, 4, { seed: 99n });
            const cms2 = new CountMinSketch(256, 4, { seed: 99n });
            a.expect(cms1.width).toBe(256);
            a.expect(cms1.depth).toBe(4);
            a.expect(cms1.seed).toBe(99n);
            a.expect(cms1.totalCount).toBe(0);
            a.expect(cms1.bytes).toBe(32 + 8 * 256 * 4);

            cms1.add("apple", 3).add("banana", 5n);
            cms1.addMany(["apple", "cherry"], [2, 4]);
            a.expect(cms1.totalCount).toBe(14);
            a.expect(cms1.count("apple")).toBeGreaterThanOrEqual(5);
            a.expect(cms1.count("banana")).toBeGreaterThanOrEqual(5);
            a.expect(cms1.count("cherry")).toBeGreaterThanOrEqual(4);
            const cm = cms1.countMany(["apple", "banana", "missing"]);
            a.expect(cm[0]).toBeGreaterThanOrEqual(5);
            a.expect(cm[1]).toBeGreaterThanOrEqual(5);

            cms2.add("apple", 7).add("date", 1);
            cms1.merge(cms2);
            a.expect(cms1.totalCount).toBe(22);
            a.expect(cms1.count("apple")).toBeGreaterThanOrEqual(12);
            a.expect(cms1.count("date")).toBeGreaterThanOrEqual(1);

            const cp = cms1.clone();
            a.expect(cp.equals(cms1)).toBe(true);
            a.expect(cms1.equals("not-a-cms")).toBe(false);

            const dst = new Float64Array(16);
            a.expect(cms1.copyInto(dst, 0)).toBe(16);

            // Self-merge and mismatched seed/shape throw TypeError
            a.expect(() => cms1.merge(cms1)).toThrow(TypeError);
            a.expect(() => cms1.merge(new CountMinSketch(256, 4, { seed: 100n }))).toThrow(TypeError);
            a.expect(() => cms1.add("x", -1)).toThrow(RangeError);
            a.expect(() => cms1.add("x", NaN)).toThrow(RangeError);
            a.expect(() => cms1.addMany("not-array")).toThrow(TypeError);

            cms1.clear();
            a.expect(cms1.totalCount).toBe(0);
            a.expect(cms1.count("apple")).toBe(0);
        });
    });

    c.fn("differential", (t) => {
        t.it("never underestimates exact frequency map", (a) => {
            verify.differential(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 8 }), gen.int(1, 20)), { min: 1, max: 30 }),
                trials: 20,
                seed: 4001,
                impl(entries) {
                    const cms = new CountMinSketch(128, 4, { seed: 11n });
                    for (const [k, n] of entries) cms.add(k, n);
                    const counts = new Map();
                    for (const [k] of entries) counts.set(k, cms.count(k));
                    return { total: cms.totalCount, counts };
                },
                oracle(entries) {
                    const exact = new Map();
                    let total = 0;
                    for (const [k, n] of entries) {
                        exact.set(k, (exact.get(k) || 0) + n);
                        total += n;
                    }
                    return { total, counts: exact };
                },
                compare(got, want) {
                    if (got.total !== want.total) return false;
                    for (const [k, v] of want.counts) {
                        if (got.counts.get(k) < v) return false;
                    }
                    return true;
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load (including incremental & mmap)", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 8 }), gen.int(1, 10)), { min: 0, max: 20 }),
                trials: 20,
                seed: 4002,
                encode(entries) {
                    const cms = new CountMinSketch(64, 3, { seed: 5n });
                    for (const [k, n] of entries) cms.add(k, n);
                    return cms.serialize();
                },
                decode: (bytes) => CountMinSketch.deserialize(bytes),
                compare(got, entries) {
                    const ref = new CountMinSketch(64, 3, { seed: 5n });
                    for (const [k, n] of entries) ref.add(k, n);
                    return got.equals(ref);
                },
            });
            const cms = new CountMinSketch(256, 4, { seed: 7n });
            cms.add("k1", 10).add("k2", 20);
            const p = tmpPath("cms");
            cms.save(p, { fsync: false });
            cms.add("k3", 30);
            cms.save(p, { fsync: false, incremental: true });
            const loaded = CountMinSketch.load(p);
            a.expect(loaded.equals(cms)).toBe(true);
            const mapped = CountMinSketch.load(p, { mmap: true });
            a.expect(mapped.equals(cms)).toBe(true);
            mapped.add("k4", 1); // copy-on-write
            a.expect(mapped.count("k4")).toBeGreaterThanOrEqual(1);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new CountMinSketch(x));
            verify.prototypeIntegrity(a, () => {
                const cms = new CountMinSketch(64, 3);
                cms.add("x", 1);
                cms.count("x");
            });
        });
    });
});

// ============================================================================
// 41. HyperLogLog
// ============================================================================
m.cls("HyperLogLog", (c) => {
    c.fn("core", (t) => {
        t.it("supports add, addMany, count, merge, clear, clone, equals, copyInto, accuracy", (a) => {
            const h1 = new HyperLogLog(10, { seed: 55n });
            const h2 = new HyperLogLog(10, { seed: 55n });
            a.expect(h1.precision).toBe(10);
            a.expect(h1.registers).toBe(1024);
            a.expect(h1.seed).toBe(55n);
            a.expect(h1.bytes).toBe(296 + 1024);
            a.expect(h1.count()).toBe(0);

            for (let i = 0; i < 500; i++) h1.add(`item-${i}`);
            // Duplicate adds should not change register state
            const beforeDup = h1.count();
            for (let i = 0; i < 100; i++) h1.add(`item-${i}`);
            a.expect(h1.count()).toBe(beforeDup);
            a.expect(beforeDup).toBeGreaterThan(400);
            a.expect(beforeDup).toBeLessThan(600);

            const batch = [];
            for (let i = 500; i < 1000; i++) batch.push(`item-${i}`);
            h2.addMany(batch);
            h1.merge(h2);
            const mergedCount = h1.count();
            a.expect(mergedCount).toBeGreaterThan(800);
            a.expect(mergedCount).toBeLessThan(1200);

            const cp = h1.clone();
            a.expect(cp.equals(h1)).toBe(true);
            a.expect(h1.equals("not-hll")).toBe(false);

            const regs = new Uint8Array(16);
            a.expect(h1.copyInto(regs, 0)).toBe(16);

            // Mismatched precision or seed throws TypeError
            a.expect(() => h1.merge(new HyperLogLog(8, { seed: 55n }))).toThrow(TypeError);
            a.expect(() => h1.merge(new HyperLogLog(10, { seed: 56n }))).toThrow(TypeError);
            a.expect(() => h1.addMany("string-not-allowed")).toThrow(TypeError);

            h1.clear();
            a.expect(h1.count()).toBe(0);
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load (including incremental & mmap)", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.ascii({ min: 1, max: 10 }), { min: 0, max: 25 }),
                trials: 20,
                seed: 4101,
                encode(keys) {
                    const h = new HyperLogLog(8, { seed: 3n });
                    h.addMany(keys);
                    return h.serialize();
                },
                decode: (bytes) => HyperLogLog.deserialize(bytes),
                compare(got, keys) {
                    const ref = new HyperLogLog(8, { seed: 3n });
                    ref.addMany(keys);
                    return got.equals(ref);
                },
            });
            const h = new HyperLogLog(10, { seed: 12n });
            h.addMany(["a", "b", "c", "d"]);
            const p = tmpPath("hll");
            h.save(p, { fsync: false });
            h.addMany(["e", "f", "g"]);
            h.save(p, { fsync: false, incremental: true });
            a.expect(HyperLogLog.load(p).equals(h)).toBe(true);
            const mapped = HyperLogLog.load(p, { mmap: true });
            a.expect(mapped.equals(h)).toBe(true);
            mapped.add("z"); // copy-on-write
            a.expect(mapped.count()).toBeGreaterThan(0);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new HyperLogLog(x));
            verify.prototypeIntegrity(a, () => {
                const h = new HyperLogLog(8);
                h.add("x");
                h.count();
            });
        });
    });
});

// ============================================================================
// 42. KDTree
// ============================================================================
m.cls("KDTree", (c) => {
    c.fn("core", (t) => {
        t.it("supports number[][] and flat typed array construction, knn, nearest, knnMany, radius, box, point", (a) => {
            const pts = [[0, 0], [1, 0], [0, 1], [3, 4], [10, 10]];
            const kd = new KDTree(pts);
            a.expect(kd.size).toBe(5);
            a.expect(kd.dims).toBe(2);
            a.expect(Array.from(kd.point(3))).toEqual([3, 4]);
            a.expect(kd.point(-1)).toBe(undefined);
            a.expect(kd.point(99)).toBe(undefined);

            a.expect(kd.nearest([0.1, 0.1])).toBe(0);
            const nn = kd.knn([0, 0], 3);
            a.expect(Array.from(nn.indices)).toEqual([0, 1, 2]);
            a.expect(nn.distances[0]).toBe(0);
            a.expect(Math.abs(nn.distances[1] - 1)).toBeLessThan(1e-12);

            const many = kd.knnMany(new Float64Array([0, 0, 10, 10]), 2);
            a.expect(Array.from(many.indices)).toEqual([0, 1, 4, 3]);

            const rad = kd.radius([0, 0], 1.1);
            a.expect(Array.from(rad.indices)).toEqual([0, 1, 2]);

            const bx = kd.box([0, 0], [3, 4]);
            a.expect(Array.from(bx)).toEqual([0, 1, 2, 3]);

            // Flat typed array constructor
            const flat = new KDTree(new Float32Array([1, 2, 3, 4, 5, 6]), 3);
            a.expect(flat.size).toBe(2);
            a.expect(flat.dims).toBe(3);
            a.expect(flat.nearest([4, 5, 6])).toBe(1);

            // Empty KDTree
            const empty = new KDTree([], 2);
            a.expect(empty.size).toBe(0);
            a.expect(empty.nearest([0, 0])).toBe(-1);
            a.expect(empty.knn([0, 0], 3).indices.length).toBe(0);
            a.expect(empty.radius([0, 0], 5).indices.length).toBe(0);
            a.expect(empty.box([0, 0], [5, 5]).length).toBe(0);
        });
    });

    c.fn("differential", (t) => {
        t.it("matches brute-force Euclidean nearest, knn, radius, and box on random 2D points", (a) => {
            const q = [3, -4];
            const r = 20;
            verify.differential(a, {
                gen: gen.array(gen.tuple(gen.int(-50, 50), gen.int(-50, 50)), { min: 1, max: 30 }),
                trials: 25,
                seed: 4201,
                impl(pts) {
                    const kd = new KDTree(pts);
                    const k = Math.min(4, pts.length);
                    return {
                        nearest: kd.nearest(q),
                        knnDists: Array.from(kd.knn(q, k).distances),
                        radiusLen: kd.radius(q, r).indices.length,
                        box: Array.from(kd.box([-15, -15], [15, 15])),
                    };
                },
                oracle(pts) {
                    const dists = pts.map((p, i) => ({
                        i,
                        d: Math.hypot(p[0] - q[0], p[1] - q[1]),
                    })).sort((x, y) => (x.d !== y.d ? x.d - y.d : x.i - y.i));
                    const k = Math.min(4, pts.length);
                    const box = pts
                        .map((p, i) => ({ p, i }))
                        .filter(({ p }) => p[0] >= -15 && p[0] <= 15 && p[1] >= -15 && p[1] <= 15)
                        .map(({ i }) => i);
                    return {
                        nearest: dists[0].i,
                        knnDists: dists.slice(0, k).map((x) => x.d),
                        radiusLen: dists.filter((x) => x.d <= r + 1e-12).length,
                        box,
                    };
                },
                compare(got, want) {
                    if (got.nearest !== want.nearest) return false;
                    if (got.radiusLen !== want.radiusLen) return false;
                    if (JSON.stringify(got.box) !== JSON.stringify(want.box)) return false;
                    if (got.knnDists.length !== want.knnDists.length) return false;
                    for (let j = 0; j < got.knnDists.length; j++) {
                        if (Math.abs(got.knnDists[j] - want.knnDists[j]) > 1e-9) return false;
                    }
                    return true;
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(-100, 100), gen.int(-100, 100)), { min: 1, max: 20 }),
                trials: 20,
                seed: 4202,
                encode: (pts) => new KDTree(pts).serialize(),
                decode(bytes) {
                    const kd = KDTree.deserialize(bytes);
                    const out = [];
                    for (let i = 0; i < kd.size; i++) out.push(Array.from(kd.point(i)));
                    return out;
                },
            });
            const kd = new KDTree([[1, 2], [3, 4], [5, 6]]);
            const p = tmpPath("kdtree");
            kd.save(p, { fsync: false });
            const loaded = KDTree.load(p);
            a.expect(loaded.size).toBe(3);
            a.expect(loaded.nearest([3.1, 3.9])).toBe(1);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new KDTree(x));
            verify.prototypeIntegrity(a, () => {
                const kd = new KDTree([[0, 0], [1, 1]]);
                kd.nearest([0.2, 0.2]);
            });
        });
    });
});

// ============================================================================
// 43. BKDTree
// ============================================================================
m.cls("BKDTree", (c) => {
    c.fn("core", (t) => {
        t.it("supports f64, i64, ip (cidr), latlon (box & distance), docIds, and async build", async (a) => {
            // 1D f64 with special values and custom docIds (multi-valued)
            const f1 = new BKDTree([-Infinity, -0, 0, 10, 20, Infinity, NaN], {
                type: "f64",
                docIds: new Uint32Array([1, 2, 3, 4, 4, 5, 6]),
                leafSize: 4,
            });
            a.expect(f1.size).toBe(7);
            a.expect(f1.dims).toBe(1);
            a.expect(f1.type).toBe("f64");
            a.expect(f1.leafSize).toBe(4);
            // Multi-valued doc 4 has two points in [10, 20]
            a.expect(f1.rangeCount(10, 20)).toBe(2);
            a.expect(Array.from(f1.range(10, 20))).toEqual([4]);
            // Inverted range matches nothing
            a.expect(f1.rangeCount(20, 10)).toBe(0);
            a.expect(f1.range(20, 10).size).toBe(0);

            // i64 tree
            const i64 = new BKDTree(new BigInt64Array([-100n, 0n, 50n, (1n << 62n)]), { type: "i64" });
            a.expect(i64.type).toBe("i64");
            a.expect(Array.from(i64.range(-Infinity, 50n))).toEqual([0, 1, 2]);
            a.expect(Array.from(i64.range(0n, Infinity))).toEqual([1, 2, 3]);

            // ip tree + cidr
            const ipTree = new BKDTree(["10.0.0.1", "10.0.1.5", "192.168.1.1", "2001:db8::1"], { type: "ip" });
            a.expect(ipTree.type).toBe("ip");
            a.expect(Array.from(ipTree.cidr("10.0.0.0/16"))).toEqual([0, 1]);
            a.expect(Array.from(ipTree.cidr("0.0.0.0/0"))).toEqual([0, 1, 2]);
            a.expect(Array.from(ipTree.cidr("::/0"))).toEqual([0, 1, 2, 3]);
            a.expect(() => ipTree.cidr("not-a-cidr")).toThrow(RangeError);
            a.expect(() => f1.cidr("10.0.0.0/8")).toThrow(TypeError);

            // latlon tree + box (including antimeridian) + distance
            const geo = new BKDTree([
                [0, 0],        // 0: Null Island
                [0, 1],        // 1: ~111.195 km east
                [10, 179.5],   // 2: near antimeridian east
                [10, -179.5],  // 3: near antimeridian west
            ], { type: "latlon" });
            a.expect(geo.type).toBe("latlon");
            a.expect(geo.dims).toBe(2);
            // Antimeridian crossing box: minLon > maxLon
            a.expect(Array.from(geo.box(5, 15, 179, -179))).toEqual([2, 3]);
            // Distance 0 matches exact point; 120 km includes (0, 1)
            a.expect(Array.from(geo.distance(0, 0, 0))).toEqual([0]);
            a.expect(Array.from(geo.distance(0, 0, 120000))).toEqual([0, 1]);
            a.expect(() => geo.box(-95, 0, 0, 10)).toThrow(RangeError);
            a.expect(() => f1.box(0, 1, 0, 1)).toThrow(TypeError);

            // Async build on io pool
            const built = await BKDTree.build([[1, 2], [3, 4], [5, 6]], { type: "f64", leafSize: 2 });
            a.expect(built.size).toBe(3);
            a.expect(Array.from(built.range([2, 2], [6, 6]))).toEqual([1, 2]);

            // Empty tree
            const empty = new BKDTree([]);
            a.expect(empty.size).toBe(0);
            a.expect(empty.rangeCount(-Infinity, Infinity)).toBe(0);
        });
    });

    c.fn("differential", (t) => {
        t.it("matches brute-force 2D box scan on random f64 points", (a) => {
            const lo = [-20, -15], hi = [25, 30];
            verify.differential(a, {
                gen: gen.array(gen.tuple(gen.int(-50, 50), gen.int(-50, 50)), { min: 1, max: 40 }),
                trials: 25,
                seed: 4301,
                impl(pts) {
                    const bkd = new BKDTree(pts, { type: "f64", leafSize: 4 });
                    return {
                        count: bkd.rangeCount(lo, hi),
                        ids: Array.from(bkd.range(lo, hi)),
                    };
                },
                oracle(pts) {
                    const ids = [];
                    for (let i = 0; i < pts.length; i++) {
                        if (pts[i][0] >= lo[0] && pts[i][0] <= hi[0] && pts[i][1] >= lo[1] && pts[i][1] <= hi[1]) {
                            ids.push(i);
                        }
                    }
                    return { count: ids.length, ids };
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips f64, i64, ip, and latlon via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(-100, 100), gen.int(-100, 100)), { min: 1, max: 25 }),
                trials: 20,
                seed: 4302,
                encode: (pts) => new BKDTree(pts, { type: "f64", leafSize: 4 }).serialize(),
                decode: (bytes) => Array.from(BKDTree.deserialize(bytes).range([-50, -50], [50, 50])),
                compare(got, pts) {
                    const ref = new BKDTree(pts, { type: "f64", leafSize: 4 });
                    return JSON.stringify(got) === JSON.stringify(Array.from(ref.range([-50, -50], [50, 50])));
                },
            });
            const geo = new BKDTree([[37.77, -122.42], [40.71, -74.01]], { type: "latlon" });
            const p = tmpPath("bkdtree");
            geo.save(p, { fsync: false });
            const loaded = BKDTree.load(p);
            a.expect(loaded.type).toBe("latlon");
            a.expect(Array.from(loaded.distance(37.77, -122.42, 1000))).toEqual([0]);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new BKDTree([1, 2], x));
            verify.prototypeIntegrity(a, () => {
                const t2 = new BKDTree([1, 2, 3]);
                t2.range(1, 2);
            });
        });
    });
});

// ============================================================================
// 44. ConsistentHash
// ============================================================================
m.cls("ConsistentHash", (c) => {
    c.fn("core", (t) => {
        t.it("supports addNode, removeNode, hasNode, get, getN, getMany, jump, iterators, cache, clone, equals", (a) => {
            const ch = new ConsistentHash({ replicas: 32, seed: 77n, cache: { jump: true } });
            a.expect(ch.size).toBe(0);
            a.expect(ch.replicas).toBe(32);
            a.expect(ch.points).toBe(0);
            a.expect(ch.get("k")).toBe(undefined);
            a.expect(ch.getN("k", 2)).toEqual([]);
            a.expect(Array.from(ch.getMany(["k"]))).toEqual([0xFFFFFFFF]);

            ch.addNode("n1", 1).addNode("n2", 2).addNode("n3", 1);
            a.expect(ch.size).toBe(3);
            a.expect(ch.points).toBe(32 * 4);
            a.expect(ch.hasNode("n2")).toBe(true);
            a.expect(ch.hasNode("missing")).toBe(false);
            a.expect(ch.nodes()).toEqual(["n1", "n2", "n3"]);

            const owner = ch.get("user:42");
            a.expect(["n1", "n2", "n3"].includes(owner)).toBe(true);
            const reps = ch.getN("user:42", 2);
            a.expect(reps.length).toBe(2);
            a.expect(reps[0]).toBe(owner);
            a.expect(reps[0]).not.toBe(reps[1]);
            // Requesting more replicas than nodes caps at size
            a.expect(ch.getN("user:42", 10).length).toBe(3);

            const idxs = ch.getMany(["user:42", "user:99"]);
            a.expect(idxs.length).toBe(2);
            a.expect(ch.nodes()[idxs[0]]).toBe(owner);

            // Iterators
            a.expect(Array.from(ch.values())).toEqual(["n1", "n2", "n3"]);
            a.expect(Array.from(ch.rvalues())).toEqual(["n3", "n2", "n1"]);
            a.expect(Array.from(ch.entries())).toEqual([["n1", 1], ["n2", 2], ["n3", 1]]);
            a.expect(Array.from(ch.rentries())).toEqual([["n3", 1], ["n2", 2], ["n1", 1]]);
            a.expect(Array.from(ch)).toEqual(["n1", "n2", "n3"]);

            // Clone & equals (insertion order ignored)
            const cp = ch.clone();
            a.expect(cp.equals(ch)).toBe(true);
            const reordered = new ConsistentHash({ replicas: 32, seed: 77n })
                .addNode("n3", 1).addNode("n1", 1).addNode("n2", 2);
            a.expect(reordered.equals(ch)).toBe(true);
            // Cached vs uncached routing must match identically
            for (let i = 0; i < 30; i++) {
                a.expect(ch.get(`key-${i}`)).toBe(reordered.get(`key-${i}`));
            }

            a.expect(ch.bytes).toBeGreaterThan(0);
            a.expect(ch.removeNode("n2")).toBe(true);
            a.expect(ch.removeNode("n2")).toBe(false);
            a.expect(ch.size).toBe(2);
            ch.clear();
            a.expect(ch.size).toBe(0);

            // Static jump consistent hash
            for (let i = 0; i < 20; i++) {
                const b = ConsistentHash.jump(`k-${i}`, 10);
                a.expect(b).toBeGreaterThanOrEqual(0);
                a.expect(b).toBeLessThan(10);
                a.expect(ConsistentHash.jump(`k-${i}`, 10)).toBe(b);
            }
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.ascii({ min: 1, max: 8 }), gen.int(1, 5)), { min: 0, max: 10 }),
                trials: 20,
                seed: 4401,
                encode(nodes) {
                    const ch = new ConsistentHash({ replicas: 16, seed: 13n });
                    for (const [n, w] of nodes) ch.addNode(n, w);
                    return ch.serialize();
                },
                decode: (bytes) => ConsistentHash.deserialize(bytes),
                compare(got, nodes) {
                    const ref = new ConsistentHash({ replicas: 16, seed: 13n });
                    for (const [n, w] of nodes) ref.addNode(n, w);
                    return got.equals(ref);
                },
            });
            const ch = new ConsistentHash({ replicas: 20, seed: 9n }).addNode("a", 1).addNode("b", 3);
            const p = tmpPath("consistenthash");
            ch.save(p, { fsync: false });
            a.expect(ConsistentHash.load(p).equals(ch)).toBe(true);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new ConsistentHash(x));
            verify.prototypeIntegrity(a, () => {
                const ch = new ConsistentHash({ replicas: 8 });
                ch.addNode("a", 1);
                ch.get("k");
            });
        });
    });
});

// ============================================================================
// 45. InvertedIndex
// ============================================================================
m.cls("InvertedIndex", (c) => {
    c.fn("core", (t) => {
        t.it("supports tokenize, add, replace, remove, has, docLength, search (or/and/prefix/limit), docFreq, suggest, stopWords", (a) => {
            a.expect(InvertedIndex.tokenize("Hello, World_123! Café")).toEqual(["hello", "world_123", "café"]);

            const idx = new InvertedIndex({ k1: 1.5, b: 0.75, stopWords: ["the", "and"] });
            a.expect(idx.size).toBe(0);
            a.expect(idx.termCount).toBe(0);
            a.expect(idx.avgLength).toBe(0);
            a.expect(idx.search("hello")).toEqual([]);

            idx.add(1, "the quick brown fox");
            idx.add(2, "the lazy brown dog and fox");
            idx.add(3, "quick quantum computing");
            a.expect(idx.size).toBe(3);
            a.expect(idx.has(1)).toBe(true);
            a.expect(idx.has(99)).toBe(false);
            a.expect(idx.docLength(1)).toBe(3); // "the" is a stopWord
            a.expect(idx.docLength(99)).toBe(undefined);
            a.expect(idx.docFreq("the")).toBe(0);
            a.expect(idx.docFreq("fox")).toBe(2);
            a.expect(idx.docFreq("quick")).toBe(2);
            a.expect(idx.avgLength).toBeGreaterThan(0);

            // OR search vs AND search
            const orRes = idx.search("quick dog", { mode: "or", limit: 10 });
            a.expect(orRes.map((r) => r[0]).sort((x, y) => x - y)).toEqual([1, 2, 3]);
            const andRes = idx.search("quick fox", { mode: "and" });
            a.expect(andRes.map((r) => r[0])).toEqual([1]);

            // Prefix search & suggest
            const prefRes = idx.search("qu", { prefix: true });
            a.expect(prefRes.map((r) => r[0]).sort((x, y) => x - y)).toEqual([1, 3]);
            const sug = idx.suggest("qu", 5);
            a.expect(sug.map((s) => s[0]).sort()).toEqual(["quantum", "quick"]);

            // Replace doc 1 and remove doc 2
            idx.add(1, "completely different text");
            a.expect(idx.docFreq("brown")).toBe(1);
            a.expect(idx.remove(2)).toBe(true);
            a.expect(idx.remove(2)).toBe(false);
            a.expect(idx.docFreq("brown")).toBe(0);
            a.expect(idx.size).toBe(2);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches Map<id, tokens> model under add/replace/remove/docFreq/docLength", (a) => {
            const DOCS = [
                "alpha beta gamma",
                "beta delta",
                "alpha alpha eps",
                "gamma zeta",
                "",
            ];
            verify.stateMachine(a, {
                create: () => new InvertedIndex(),
                model: () => new Map(),
                trials: 8,
                steps: 45,
                seed: 4501,
                commands: [
                    {
                        name: "add",
                        run(sut, ref, rng) {
                            const id = rng.int(0, 7);
                            const text = rng.pick(DOCS);
                            sut.add(id, text);
                            ref.set(id, InvertedIndex.tokenize(text));
                        },
                    },
                    {
                        name: "remove",
                        run(sut, ref, rng, asrt) {
                            const id = rng.int(0, 7);
                            asrt.eq(sut.remove(id), ref.delete(id));
                        },
                    },
                    {
                        name: "docFreq",
                        run(sut, ref, rng, asrt) {
                            const term = rng.pick(["alpha", "beta", "gamma", "delta", "eps", "zeta", "none"]);
                            let df = 0;
                            for (const toks of ref.values()) {
                                if (toks.includes(term)) df++;
                            }
                            asrt.eq(sut.docFreq(term), df);
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(sut.size, ref.size);
                    for (const [id, toks] of ref) {
                        asrt.eq(sut.has(id), true);
                        asrt.eq(sut.docLength(id), toks.length);
                    }
                },
            });
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(0, 15), gen.ascii({ min: 1, max: 20 })), { min: 0, max: 15 }),
                trials: 20,
                seed: 4502,
                encode(docs) {
                    const idx = new InvertedIndex();
                    for (const [id, txt] of docs) idx.add(id, txt);
                    return idx.serialize();
                },
                decode(bytes) {
                    const idx = InvertedIndex.deserialize(bytes);
                    return { size: idx.size, terms: idx.termCount };
                },
                compare(got, docs) {
                    const ref = new InvertedIndex();
                    for (const [id, txt] of docs) ref.add(id, txt);
                    return got.size === ref.size && got.terms === ref.termCount;
                },
            });
            const idx = new InvertedIndex().add(1, "rust c17 engine").add(2, "fast c17 runtime");
            const p = tmpPath("invertedindex");
            idx.save(p, { fsync: false });
            const loaded = InvertedIndex.load(p);
            a.expect(loaded.size).toBe(2);
            a.expect(loaded.search("c17").map((r) => r[0]).sort((x, y) => x - y)).toEqual([1, 2]);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new InvertedIndex(x));
            verify.prototypeIntegrity(a, () => {
                const idx = new InvertedIndex();
                idx.add(1, "hello world");
                idx.search("hello");
            });
        });
    });
});

m.run();
