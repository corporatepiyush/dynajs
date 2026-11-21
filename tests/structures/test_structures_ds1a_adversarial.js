// flags: --test-hooks
// covers: dyna:structures.Deque dyna:structures.RingBuffer dyna:structures.List dyna:structures.Heap dyna:structures.MinMaxHeap dyna:structures.IndexedHeap dyna:structures.XArray dyna:structures.LRU
// Rule 18 for the batch/protocol API: hostile valueOf/toString/getters/Proxies that mutate the target mid-call, iterables
// that throw part way (nothing committed), limit edges 0/max/max+1, NaN/negative counts, detached or resized
// destinations, BigInt/Float16 destinations, reentrant comparators/onEvict, iterator protocol shape, GC mid-iteration.
import { sections as __kitSections } from "../lib/kit.js";
import { Deque, RingBuffer, List, Heap, MinMaxHeap, IndexedHeap, XArray, LRU } from "dyna:structures";
const __kitS = __kitSections("test_structures_ds1a_adversarial");

let n = 0, fails = 0;
const J = x => JSON.stringify(x, (k, v) => typeof v === "bigint" ? "big:" + v : ArrayBuffer.isView(v) ? Array.from(v) : v === undefined ? "<u>" : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function ok(c, m) { n++; if (!c) { fails++; print("FAIL " + m); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}
const seqs = () => [
    ["Deque", () => new Deque(), (d, a) => d.pushBackMany(a)],
    ["DequeFront", () => new Deque(), (d, a) => d.pushFrontMany(a)],
    ["RingBuffer", () => new RingBuffer(64), (d, a) => d.pushMany(a)],
    ["List", () => new List(), (d, a) => d.pushBackMany(a)],
    ["ListFront", () => new List(), (d, a) => d.pushFrontMany(a)],
    ["Heap", () => new Heap(), (d, a) => d.pushMany(a)],
    ["HeapCmp", () => new Heap((x, y) => x - y), (d, a) => d.pushMany(a)],
];
const snap = d => d.toArray ? d.toArray() : d.toSortedArray();

__kitS.section("an input that throws part way commits nothing", () => {
    for (const [name, mk, add] of seqs()) {
        const d = mk(); add(d, [1, 2, 3]);
        const before = snap(d);
        function* gen() { yield 10; yield 11; throw new EvalError("gen"); }
        throws(() => add(d, gen()), EvalError, name + " generator throw");
        eq(snap(d), before, name + " unchanged after a throwing generator");
        const prox = new Proxy([20, 21, 22], { get(t, k) { if (k === "2") throw new URIError("trap"); return Reflect.get(t, k); } });
        throws(() => add(d, prox), URIError, name + " proxy get trap throw");
        eq(snap(d), before, name + " unchanged after a throwing proxy");
        const getter = [30, 31];
        Object.defineProperty(getter, 1, { get() { throw new RangeError("getter"); } });
        throws(() => add(d, getter), RangeError, name + " array getter throw");
        eq(snap(d), before, name + " unchanged after a throwing getter");
        throws(() => add(d, 5), TypeError, name + " non-iterable");
        throws(() => add(d, new Float16Array ? new Float16Array(2) : null), TypeError, name + " Float16Array is rejected");
        eq(snap(d), before, name + " unchanged after rejected inputs");
    }
});

__kitS.section("an input that mutates the target while it is read", () => {
    for (const [name, mk, add] of seqs()) {
        const d = mk(); add(d, [1, 2, 3]);
        const arr = [7, 8];
        Object.defineProperty(arr, 0, { get() { if (d.clear) d.clear(); return 7; } });
        add(d, arr);
        eq(snap(d).length, 2, name + " input read first, then committed onto the mutated target");
        function* g() { yield 4; add(d, [100]); yield 5; }
        const pre = snap(d).length;
        add(d, g());
        eq(snap(d).length, pre + 3, name + " a generator that pushes into the target mid-read");
    }
    const big = new Deque();
    const many = { [Symbol.iterator]() { let i = 0; return { next() { if (i === 1000) big.clear(); return i < 2000 ? { value: i++, done: false } : { done: true, value: undefined }; } }; } };
    big.pushBackMany(Array.from({ length: 5000 }, (_, i) => i));
    big.pushBackMany(many);
    eq(big.length, 2000, "Deque: clear() from the iterator before commit");
});

__kitS.section("count and index arguments: hostile valueOf, NaN, negatives, huge", () => {
    const d = Deque.from([1, 2, 3, 4, 5]);
    eq(d.shiftMany({ valueOf() { d.clear(); d.pushBack(9); return 3; } }), [9], "valueOf runs before the deque is read");
    d.pushBackMany([1, 2, 3]);
    eq([d.shiftMany(NaN), d.popMany(0)], [[], []], "NaN and 0 take nothing");
    throws(() => d.shiftMany(-1), RangeError, "negative count");
    eq(d.shiftMany(Infinity).length, 3, "Infinity takes everything");
    d.pushBackMany([1, 2, 3]);
    eq(d.popMany(2 ** 53), [3, 2, 1], "2^53 is clamped");
    eq(d.shiftMany(), [], "undefined count on empty");
    d.pushBackMany([1, 2, 3]);
    eq(d.peekMany(1e9, 5), [], "peekMany start past the end");
    eq(d.peekMany(0, 0), [], "peekMany count 0");
    for (const k of [2 ** 53, -(2 ** 53), 1e300, -1e300, NaN, 0]) {
        const r = Deque.from([1, 2, 3]);
        try { r.rotate(k); } catch (e) { ok(e instanceof RangeError || e instanceof TypeError, "rotate(" + k + ") rejects with a RangeError/TypeError"); continue; }
        eq(r.toArray().slice().sort().join(), "1,2,3", "rotate(" + k + ") keeps the contents");
    }
    const h = Heap.from([5, 3, 1]);
    eq(h.popMany({ valueOf() { h.push(0); return 2; } }), [0, 1], "Heap.popMany count valueOf mutation");
    const x = new XArray();
    x.set(1, "a");
    eq(x.getMany([{ valueOf() { x.set(2, "b"); return 2; } }]), ["b"], "XArray index valueOf runs before the lookup");
    throws(() => x.set(-1, 1), RangeError, "XArray negative index");
    throws(() => x.setMany([2n ** 64n], [1]), RangeError, "XArray index 2^64");
    x.setMany([2n ** 64n - 1n], ["top"]);
    eq(x.getMany(new BigUint64Array([2n ** 64n - 1n])), ["top"], "XArray max index via BigUint64Array");
    x.mark(2n ** 64n - 1n, 0);
    throws(() => x.findMarked(0), RangeError, "findMarked refuses indices above 2^53-1");
    const dst = new BigUint64Array(2);
    eq([x.findMarkedInto(0, dst), dst[0]], [1, 2n ** 64n - 1n], "findMarkedInto a BigUint64Array carries the full index");
    throws(() => x.setMany([1, 2], [1]), RangeError, "setMany length mismatch");
    eq(x.eraseRange(0, 2n ** 64n - 1n), 3, "eraseRange over the whole index space");
    eq(x.size, 0, "empty after a full eraseRange");
    const q = new IndexedHeap();
    throws(() => q.pushMany([2 ** 32], [1]), RangeError, "IndexedHeap id 2^32");
    throws(() => q.updateMany([1], [NaN]), TypeError, "IndexedHeap NaN priority (TypeError, as pushMany)");
    throws(() => q.decreaseKeyMany([1, 2], [1]), RangeError, "IndexedHeap length mismatch");
    eq(q.size, 0, "nothing committed after rejected batches");
    const mm = new MinMaxHeap();
    mm.push(1, "a");
    throws(() => mm.pushMany([2, NaN, 3]), RangeError, "MinMaxHeap NaN priority");
    eq(mm.size, 1, "MinMaxHeap batch with a NaN commits nothing");
    throws(() => mm.pushMany([1, 2], ["x"]), RangeError, "MinMaxHeap values length mismatch");
    throws(() => RingBuffer.from([1], 0), RangeError, "RingBuffer.from capacity 0");
    throws(() => RingBuffer.from([1], 2 ** 24 + 1), RangeError, "RingBuffer.from capacity 2^24+1");
    eq(RingBuffer.from([1, 2, 3], 2).toArray(), [2, 3], "RingBuffer.from keeps the newest when over capacity");
    throws(() => new Deque({ capacity: -1 }), RangeError, "Deque capacity hint -1");
    throws(() => new Deque({ capacity: 2 ** 40 }), RangeError, "Deque capacity hint above the item limit");
    eq(new Deque({ capacity: 0 }).length, 0, "Deque capacity hint 0");
    throws(() => new Heap(undefined, { capacity: NaN, extra: 1 }), TypeError, "Heap opts are strict");
});

__kitS.section("destinations: detached, resized, typed kinds, conversion", () => {
    const kinds = [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, Float32Array, Float64Array];
    for (const K of kinds) {
        const d = Deque.from([300, -1, 1.5, 70000]);
        const t = new K(4);
        eq(d.drainInto(t), 4, K.name + " drain count");
        const want = new K(4); want[0] = 300; want[1] = -1; want[2] = 1.5; want[3] = 70000;
        eq(Array.from(t), Array.from(want), K.name + " matches the typed-array store conversion");
    }
    throws(() => Deque.from([1]).drainInto(new BigInt64Array(1)), TypeError, "Deque.drainInto refuses a BigInt destination");
    throws(() => Deque.from([1]).drainInto([0]), TypeError, "a plain array is not a destination");
    const ab = new ArrayBuffer(16); const view = new Float64Array(ab); ab.transfer();
    const d = Deque.from([1, 2]);
    throws(() => d.drainInto(view), TypeError, "a detached destination is a TypeError");
    eq(d.length, 2, "nothing popped for a detached destination");
    throws(() => Deque.from(["x", 1]).drainInto(new Float64Array(2)), TypeError, "a non-number element refuses the drain");
    const mixed = Deque.from([1, "x"]);
    try { mixed.drainInto(new Float64Array(2)); } catch (e) { }
    eq(mixed.toArray(), [1, "x"], "Deque.drainInto is atomic: nothing popped when an element is not a number");
    const rab = new ArrayBuffer(8, { maxByteLength: 64 });
    const grow = new Float64Array(rab);
    const h = new Heap((a, b) => { if (rab.byteLength === 8) rab.resize(0); return a - b; });
    h.pushMany([3, 1, 2]);
    rab.resize(64);
    let r; try { r = h.drainInto(grow); } catch (e) { r = e; }
    ok(r instanceof TypeError || typeof r === "number", "Heap.drainInto with a comparator that shrinks the destination");
    eq(h.size + (typeof r === "number" ? r : 0), 3, "no element lost when the destination shrank mid-drain");
    const ab2 = new ArrayBuffer(24); const v2 = new Float64Array(ab2);
    const hd = new Heap((a, b) => { if (ab2.byteLength) ab2.transfer(); return a - b; });
    hd.pushMany([1, 2, 3]);
    let r2; try { r2 = hd.drainInto(v2); } catch (e) { r2 = e; }
    eq(hd.size + (typeof r2 === "number" ? r2 : 0), 3, "Heap.drainInto with a comparator that detaches: every element accounted for");
    const ids = new Uint32Array(3), ps = new Float64Array(ids.buffer, 0, 1);
    const q = IndexedHeap.from([1, 2, 3], [3, 2, 1]);
    eq(q.drainInto(ids, ps), 1, "IndexedHeap.drainInto stops at the shorter destination");
    eq(q.size, 2, "IndexedHeap drained exactly one");
    const zero = Deque.from([1]);
    eq([zero.drainInto(new Float64Array(0)), zero.length], [0, 1], "a zero-length destination drains nothing");
});

__kitS.section("reentrant comparators and onEvict are refused, state stays valid", () => {
    let h;
    const reent = (op) => { h = new Heap((a, b) => { if (op.armed) { op.armed = false; op.fn(h); } return a - b; }); h.pushMany([5, 4, 3, 2, 1]); return h; };
    for (const [name, call] of [["pushMany", x => x.pushMany([0, 9])], ["popMany", x => x.popMany(2)], ["pushPop", x => x.pushPop(3)], ["replace", x => x.replace(3)], ["topN", x => x.topN(3)], ["toSortedArray", x => x.toSortedArray()], ["drainInto", x => x.drainInto(new Float64Array(2))], ["equals", x => x.equals(Heap.from([1, 2, 3, 4, 5], (a, b) => a - b))]]) {
        const op = { armed: false, fn: x => x.push(100) };
        const hh = reent(op);
        op.armed = true;
        throws(() => call(hh), TypeError, "Heap." + name + " with a comparator that pushes into its heap");
        const s = hh.toSortedArray();
        eq(s.slice().sort((a, b) => a - b), s, "Heap." + name + ": still a valid heap after the refused reentry");
        ok(s.length >= 3, "Heap." + name + ": no element lost (" + s.length + ")");
    }
    const thrower = new Heap((a, b) => { if (thrower.armed) throw new SyntaxError("cmp"); return a - b; });
    thrower.pushMany([4, 2, 6]);
    thrower.armed = true;
    for (const f of [x => x.pushMany([1, 2, 3]), x => x.popMany(2), x => x.pushPop(0), x => x.replace(9), x => x.topN(2)]) {
        throws(() => f(thrower), SyntaxError, "comparator throw propagates");
    }
    thrower.armed = false;
    eq(thrower.toSortedArray(), [2, 4, 6], "every comparator throw left the heap exactly as before");
    const c = new LRU(1, { onEvict: () => { c.set("z", 1); } });
    c.set("a", 1);
    throws(() => c.set("b", 2), TypeError, "onEvict that writes its own cache");
    eq([...c.keys()], ["b"], "the eviction still completed");
    const g = new LRU(1, { onEvict: (k) => { g.peek(k); g.has(k); g.getRemainingTTL(k); } });
    g.set("a", 1); g.set("b", 2);
    eq([...g.keys()], ["b"], "read-only calls from onEvict are allowed");
    const sc = new LRU(4, { maxSize: 100, sizeCalculation: v => { if (v === "re") sc.set("inner", "x"); return 1; } });
    sc.set("outer", "re");
    eq([...sc.keys()].sort(), ["inner", "outer"], "sizeCalculation that writes the cache: both writes land");
    const kc = new LRU(4);
    kc.set("a", 1);
    eq(kc.getMany([{ toString() { kc.clear(); return "a"; } }]), [undefined], "a key toString that clears the cache");
    eq(kc.deleteMany([{ toString() { kc.set("b", 2); return "b"; } }]), 1, "a key toString that inserts the key it names");
});

__kitS.section("native iterators: protocol shape, snapshot, GC mid-iteration", () => {
    const IterProto = Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]()));
    const all = [Deque.from([1, 2]), RingBuffer.from([1, 2]), List.from([1, 2]), Heap.from([1, 2]), MinMaxHeap.from([1, 2]), IndexedHeap.from([1, 2], [1, 2]), XArray.from([[1, "a"], [2, "b"]]), LRU.from([["a", 1], ["b", 2]])];
    for (const s of all) {
        const it = s[Symbol.iterator]();
        const name = s.constructor.name;
        ok(Object.getPrototypeOf(Object.getPrototypeOf(it)) === IterProto, name + " iterator inherits %IteratorPrototype%");
        ok(it[Symbol.iterator]() === it, name + " iterator is iterable");
        eq([...it].length, 2, name + " yields two");
        const done = it.next();
        eq([done.done, done.value], [true, undefined], name + " stays done");
        throws(() => it.next.call({}), TypeError, name + " next on a foreign receiver");
        if (typeof IterProto.map === "function") eq(s[Symbol.iterator]().map(v => 1).toArray(), [1, 1], name + " iterator helpers work");
    }
    const d = Deque.from([1, 2, 3]);
    const it = d.values();
    d.clear(); d.pushBack(99);
    eq([...it], [1, 2, 3], "an iterator is a snapshot taken at creation");
    const objs = [];
    const holder = (() => { const l = new List(); for (let i = 0; i < 1000; i++) l.pushBack({ i }); return l.values(); })();
    gc();
    let sum = 0; for (const o of holder) { sum += o.i; if (o.i % 100 === 0) gc(); }
    eq(sum, 499500, "an iterator keeps its values alive after the list is collected");
    const lru = new LRU(8); lru.set("a", 1);
    const li = lru.keys(); lru.delete("a");
    eq([...li], ["a"], "LRU iterator snapshot survives delete");
});

__kitS.section("NUL bytes and odd values pass through untouched", () => {
    const vals = ["", "\0", "a\0b", -0, NaN, null, undefined, 2n ** 70n, Symbol.for("s"), { o: 1 }];
    for (const mk of [() => new Deque(), () => new List(), () => new RingBuffer(64)]) {
        const d = mk();
        if (d.pushBackMany) d.pushBackMany(vals); else d.pushMany(vals);
        const got = [...d];
        ok(got.length === vals.length && got.every((v, i) => Object.is(v, vals[i])), d.constructor.name + " keeps every value by identity");
        ok(d.equals(d.clone()), d.constructor.name + " equals its clone with NaN/-0 (SameValueZero)");
    }
    const x = XArray.from(vals.map((v, i) => [i, v]));
    ok(x.getMany(vals.map((_, i) => i)).every((v, i) => Object.is(v, vals[i])), "XArray keeps every value");
    const c = new LRU(16);
    c.setMany(["", "\0", "\0\0"], [1, 2, 3]);
    eq(c.getMany(["", "\0", "\0\0", "\0\0\0"]), [1, 2, 3, undefined], "LRU NUL-only keys are distinct");
});

__kitS.end();
print("test_structures_ds1a_adversarial: " + n + " checks, " + fails + " failures");
if (fails) throw new Error(fails + " failures");
