// timeout: 120
// flags: --test-hooks
// covers: dyna:structures.BitSet dyna:structures.RoaringBitmap dyna:structures.LRU dyna:structures.Heap dyna:structures.MinMaxHeap dyna:structures.XArray dyna:structures.Deque dyna:structures.List dyna:structures.RingBuffer dyna:structures.UnionFind dyna:structures.Fenwick dyna:structures.SegTree dyna:structures.BloomFilter dyna:structures.CountMinSketch dyna:structures.HyperLogLog dyna:structures.CuckooFilter dyna:structures.IndexedHeap
// StructureSource<T> = Iterable<T> | ArrayLike<T>: every batch method and static from() that takes a source gives the
// same result for a plain array-like {length, 0: ..} (and a Proxy of one) as for the array; length goes through ToLength
// before the first element is read (NaN/negative -> empty, > 2^28 -> RangeError); getter and length errors propagate.
import { sections as __kitSections } from "../lib/kit.js";
import * as S from "dyna:structures";
import { setNativeMemoryLimit } from "dyna:sys";
const __kitS = __kitSections("test_structures_source_arraylike", { chain: true });

let n = 0, fails = 0;
const J = (x) => JSON.stringify(x, (k, v) => typeof v === "bigint" ? v + "n" : ArrayBuffer.isView(v) ? Array.from(v) : v instanceof Map ? [...v] : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}
const al = (a) => { const o = { length: a.length }; a.forEach((v, i) => { o[i] = v; }); return o; };
const prox = (a) => new Proxy(al(a), {});
const ser = (x) => Array.from(x.serialize());
const SEED = { seed: 7 };

const CASES = [
    ["BitSet.from", (s) => S.BitSet.from(s).toArray(), [3, 1, 200]],
    ["BitSet.setMany", (s) => new S.BitSet().setMany(s).toArray(), [5, 64, 1]],
    ["BitSet.clearMany", (s) => S.BitSet.from([1, 2, 3, 64]).clearMany(s).toArray(), [2, 64]],
    ["BitSet.getMany", (s) => S.BitSet.from([1, 2]).getMany(s), [0, 1, 2, 9]],
    ["RoaringBitmap ctor", (s) => new S.RoaringBitmap(s).toArray(), [70000, 1, 5]],
    ["RoaringBitmap.from", (s) => S.RoaringBitmap.from(s).toArray(), [9, 2 ** 32 - 1]],
    ["RoaringBitmap.addMany", (s) => new S.RoaringBitmap().addMany(s).toArray(), [4, 3]],
    ["RoaringBitmap.removeMany", (s) => { const r = S.RoaringBitmap.from([1, 2, 3]); return [r.removeMany(s), r.toArray()]; }, [2, 9]],
    ["RoaringBitmap.hasMany", (s) => S.RoaringBitmap.from([1, 2]).hasMany(s), [2, 3]],
    ["LRU.from", (s) => [...S.LRU.from(s, 4).entries()], [["a", 1], ["b", 2]]],
    ["LRU.getMany", (s) => S.LRU.from([["a", 1], ["b", 2]], 4).getMany(s), ["b", "x"]],
    ["LRU.setMany", (s) => [...new S.LRU(4).setMany(s, ["v1", "v2"]).entries()], ["k1", "k2"]],
    ["LRU.setMany values", (s) => [...new S.LRU(4).setMany(["k1", "k2"], s).entries()], [10, 20]],
    ["LRU.hasMany", (s) => S.LRU.from([["a", 1]], 4).hasMany(s), ["a", "z"]],
    ["LRU.deleteMany", (s) => S.LRU.from([["a", 1], ["b", 2]], 4).deleteMany(s), ["a", "q"]],
    ["Heap.from", (s) => S.Heap.from(s).toSortedArray(), [5, 2, 9]],
    ["Heap.pushMany", (s) => { const h = new S.Heap(); return [h.pushMany(s), h.size, h.peek()]; }, [5, 2, 9]],
    ["MinMaxHeap.from", (s) => { const h = S.MinMaxHeap.from(s); return [h.size, h.peekMin(), h.peekMax()]; }, [5, 2, 9]],
    ["MinMaxHeap.pushMany", (s) => { const h = new S.MinMaxHeap(); return [h.pushMany(s), h.peekMin(), h.peekMax()]; }, [7, 1, 3]],
    ["XArray.from", (s) => [...S.XArray.from(s).entries()], [[3, "c"], [1, "a"]]],
    ["XArray.setMany", (s) => [...new S.XArray().setMany(s, ["x", "y"]).entries()], [4, 2]],
    ["XArray.getMany", (s) => S.XArray.from([[1, "a"], [2, "b"]]).getMany(s), [2, 5]],
    ["XArray.hasMany", (s) => S.XArray.from([[1, "a"]]).hasMany(s), [1, 0]],
    ["XArray.deleteMany", (s) => S.XArray.from([[1, "a"], [2, "b"]]).deleteMany(s), [2, 3]],
    ["Deque.from", (s) => [...S.Deque.from(s)], [1, 2, 3]],
    ["Deque.pushBackMany", (s) => { const d = new S.Deque(); return [d.pushBackMany(s), [...d]]; }, [1, 2]],
    ["Deque.pushFrontMany", (s) => { const d = new S.Deque(); return [d.pushFrontMany(s), [...d]]; }, [1, 2]],
    ["List.from", (s) => [...S.List.from(s)], ["a", "b"]],
    ["List.pushFrontMany", (s) => { const l = new S.List(); return [l.pushFrontMany(s), [...l]]; }, [1, 2]],
    ["List.pushBackMany", (s) => { const l = new S.List(); return [l.pushBackMany(s), [...l]]; }, [1, 2]],
    ["RingBuffer.from", (s) => [...S.RingBuffer.from(s, 4)], [1, 2, 3]],
    ["RingBuffer.pushMany", (s) => { const r = new S.RingBuffer(2); return [r.pushMany(s), [...r]]; }, [1, 2, 3]],
    ["UnionFind.from", (s) => { const u = S.UnionFind.from(s); return [u.size, u.find(1) === u.find(0)]; }, [0, 0, 2]],
    ["UnionFind.unionMany", (s) => { const u = new S.UnionFind(6); return [u.unionMany(s, [1, 3]), u.connected(0, 1)]; }, [0, 2]],
    ["UnionFind.connectedMany", (s) => { const u = new S.UnionFind(6); u.union(0, 1); return u.connectedMany(s, [1, 2]); }, [0, 0]],
    ["UnionFind.findMany", (s) => { const u = new S.UnionFind(6); u.union(2, 3); return Array.from(u.findMany(s)).map((r, i, a) => r === a[0]); }, [2, 3, 4]],
    ["Fenwick.from", (s) => S.Fenwick.from(s).prefixSum(2), [1, 2, 3]],
    ["Fenwick.updateMany", (s) => new S.Fenwick(4).updateMany(s, [1, 2]).prefixSum(3), [0, 3]],
    ["Fenwick.prefixSumMany", (s) => S.Fenwick.from([1, 2, 3]).prefixSumMany(s), [0, 2]],
    ["Fenwick.rangeQueryMany", (s) => S.Fenwick.from([1, 2, 3]).rangeQueryMany(s, [2, 2]), [0, 1]],
    ["SegTree.from", (s) => S.SegTree.from(s).rangeQuery(0, 2), [4, 5, 6]],
    ["SegTree.updateMany", (s) => new S.SegTree(4).updateMany(s, [5, 6]).rangeQuery(0, 3), [1, 2]],
    ["SegTree.rangeQueryMany", (s) => S.SegTree.from([1, 2, 3]).rangeQueryMany(s, [2, 1]), [0, 1]],
    ["BloomFilter.addMany", (s) => ser(new S.BloomFilter(256, 3, SEED).addMany(s)), ["a", "b", 3]],
    ["BloomFilter.mayContainMany", (s) => new S.BloomFilter(256, 3, SEED).addMany(["a"]).mayContainMany(s), ["a", "zz"]],
    ["CountMinSketch.addMany", (s) => ser(new S.CountMinSketch(64, 3, SEED).addMany(s)), ["a", "a", "b"]],
    ["CountMinSketch.addMany counts", (s) => ser(new S.CountMinSketch(64, 3, SEED).addMany(["a", "b"], s)), [3, 4]],
    ["CountMinSketch.countMany", (s) => new S.CountMinSketch(64, 3, SEED).addMany(["a", "a"]).countMany(s), ["a", "b"]],
    ["HyperLogLog.addMany", (s) => ser(new S.HyperLogLog(6, SEED).addMany(s)), ["a", "b", "c"]],
    ["CuckooFilter.addMany", (s) => { const c = new S.CuckooFilter(64, SEED); return [c.addMany(s), ser(c)]; }, ["a", "b"]],
    ["CuckooFilter.mayContainMany", (s) => { const c = new S.CuckooFilter(64, SEED); c.addMany(["a"]); return c.mayContainMany(s); }, ["a", "q"]],
    ["CuckooFilter.deleteMany", (s) => { const c = new S.CuckooFilter(64, SEED); c.addMany(["a", "b"]); return c.deleteMany(s); }, ["a", "q"]],
    ["IndexedHeap.from", (s) => { const h = S.IndexedHeap.from(s, [3, 1]); return [h.size, h.peek()]; }, [10, 20]],
    ["IndexedHeap.from priorities", (s) => { const h = S.IndexedHeap.from([10, 20], s); return [h.size, h.peek()]; }, [3, 1]],
    ["IndexedHeap.updateMany", (s) => { const h = S.IndexedHeap.from([1, 2], [5, 6]); return [h.updateMany(s, [9, 1]), h.peek()]; }, [1, 2]],
    ["IndexedHeap.decreaseKeyMany", (s) => { const h = S.IndexedHeap.from([1, 2], [5, 6]); return [h.decreaseKeyMany(s, [0, 9]), h.peek()]; }, [2, 1]],
    ["IndexedHeap.priorityMany", (s) => S.IndexedHeap.from([1, 2], [5, 6]).priorityMany(s), [2, 1]],
    ["IndexedHeap.hasMany", (s) => S.IndexedHeap.from([1, 2], [5, 6]).hasMany(s), [2, 7]],
    ["IndexedHeap.deleteMany", (s) => S.IndexedHeap.from([1, 2], [5, 6]).deleteMany(s), [2, 7]],
];

function run(f, s) { try { return { ok: f(s) }; } catch (e) { return { err: e.name + ": " + e.message }; } }

__kitS.section("an array-like and a Proxy of one give the array's result", () => {
    for (const [name, f, arr] of CASES) {
        const want = run(f, arr);
        eq("err" in want, false, name + " works on the array");
        eq(run(f, al(arr)), want, name + " on a plain array-like");
        eq(run(f, prox(arr)), want, name + " on a Proxy array-like");
    }
});

__kitS.section("length goes through ToLength before any element is read", () => {
    for (const [name, f, arr] of CASES) {
        const empty = run(f, []);
        for (const len of [NaN, -1, -0, -(2 ** 53), "0", undefined, null, 0.9])
            eq(run(f, { length: len, 0: arr[0] }), empty, name + " length " + String(len) + " is empty");
        let reads = 0;
        const big = new Proxy({ length: 2 ** 28 + 1 }, { get(t, k) { if (typeof k === "string" && /^\d+$/.test(k)) reads++; return t[k]; } });
        throws(() => f(big), RangeError, name + " length 2^28+1 is a RangeError");
        throws(() => f({ length: Infinity }), RangeError, name + " length Infinity is a RangeError");
        throws(() => f({ length: 2 ** 64 }), RangeError, name + " length 2^64 is a RangeError (no wrap)");
        eq(reads, 0, name + " no element is read past a refused length");
        eq(run(f, { length: { valueOf() { return arr.length; } }, ...al(arr), length: { valueOf() { return arr.length; } } }), run(f, arr), name + " length via valueOf");
    }
});

__kitS.section("hostile getters, length and Proxies propagate their errors", () => {
    class Boom extends Error {}
    for (const [name, f, arr] of CASES) {
        const g = al(arr);
        Object.defineProperty(g, arr.length - 1, { get() { throw new Boom("element"); } });
        throws(() => f(g), Boom, name + " an element getter error propagates");
        throws(() => f({ get length() { throw new Boom("length"); } }), Boom, name + " a length getter error propagates");
        throws(() => f({ length: { valueOf() { throw new Boom("valueOf"); } } }), Boom, name + " a length valueOf error propagates");
        throws(() => f(new Proxy(al(arr), { get(t, k) { if (k === "0") throw new Boom("trap"); return t[k]; } })), Boom, name + " a Proxy get trap error propagates");
        throws(() => f({ length: 1, 0: arr[0], [Symbol.iterator]: 5 }), TypeError, name + " a non-callable @@iterator stays a TypeError");
    }
    const holes = { length: 3, 1: 5 };
    eq(run((s) => new S.Deque().pushBackMany(s), holes), run((s) => new S.Deque().pushBackMany(s), [undefined, 5, undefined]), "holes read as undefined");
    throws(() => S.BitSet.from({ length: 2, 0: 1 }), TypeError, "a hole is undefined, which BitSet refuses");
});

__kitS.section("a getter that mutates the target or runs gc mid-read", () => {
    const b = S.BitSet.from([1]);
    const src = { length: 3, 0: 4, get 1() { b.clearAll(); gc(); return 5; }, 2: 6 };
    eq(b.setMany(src).toArray(), [4, 5, 6], "the batch applies after every element is read");
    const r = new S.RoaringBitmap();
    const src2 = { length: 2, get 0() { r.add(100); return 1; }, 1: 2 };
    eq(r.addMany(src2).toArray(), [1, 2, 100], "a getter's own add survives the batch");
});

__kitS.section("forced allocation failure with an array-like source", () => {
    const src = { length: 200000 };
    for (let i = 0; i < 200000; i++) src[i] = i;
    const b = S.BitSet.from([1]);
    setNativeMemoryLimit(32 << 10);
    let threw = 0;
    try { try { b.setMany(src); } catch (e) { threw++; } try { S.RoaringBitmap.from(src); } catch (e) { threw++; } } finally { setNativeMemoryLimit(0); }
    eq(threw >= 1, true, "an allocation past the cap throws (" + threw + ")");
    eq(b.toArray().slice(0, 1), [1], "the target keeps its contents");
    eq(S.BitSet.from(src).count, 200000, "the same source works after the cap is lifted");
});

__kitS.end();
if (fails === 0) print("test_structures_source_arraylike: all " + n + " checks passed");
else throw new Error("test_structures_source_arraylike: " + fails + " of " + n + " failed");
