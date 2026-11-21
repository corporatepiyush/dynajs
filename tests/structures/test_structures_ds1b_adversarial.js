// timeout: 300
// flags: --test-hooks
// covers: dyna:structures.UnionFind dyna:structures.Fenwick dyna:structures.SegTree dyna:structures.Interner dyna:structures.LRU
// Rule 18 for the UnionFind/Fenwick/SegTree batch API: inputs that throw part way (nothing committed), hostile
// valueOf/getters/Proxies that run before the receiver is read, limit edges 0/max/max+1, NUL in the op, wrong receivers,
// detached destinations, records around the decoder caps (serialize refuses what deserialize would refuse), forged
// SegTree internal nodes, GC mid-iteration; plus internMany atomicity and the LRU size read order.
import { sections as __kitSections } from "../lib/kit.js";
import { UnionFind, Fenwick, SegTree, Interner, LRU } from "dyna:structures";
import { CRC32C } from "dyna:hash";
const __kitS = __kitSections("test_structures_ds1b_adversarial", { chain: true });

let n = 0, fails = 0;
const J = (x) => JSON.stringify(x, (k, v) => ArrayBuffer.isView(v) ? Array.from(v) : typeof v === "number" && (v !== v || Object.is(v, -0)) ? String(Object.is(v, -0) ? "-0" : v) : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}

const targets = () => {
    const u = UnionFind.from([0, 0, 2, 3, 4, 5, 6, 7]);
    const f = Fenwick.from([1, 2, 3, 4, 5, 6, 7, 8]);
    const s = SegTree.from([1, 2, 3, 4, 5, 6, 7, 8], "sum");
    return [
        ["unionMany", u, (a, b) => u.unionMany(a, b), [2, 3], [4, 5]],
        ["fenwick.updateMany", f, (a, b) => f.updateMany(a, b), [1, 2], [10, 20]],
        ["segtree.updateMany", s, (a, b) => s.updateMany(a, b), [1, 2], [10, 20]],
    ];
};

__kitS.section("a batch that cannot complete commits nothing", () => {
    for (const [name, c, call, a, b] of targets()) {
        const before = c.toArray();
        const untouched = (m) => eq(c.toArray(), before, name + " unchanged after " + m);
        for (const side of [0, 1]) {
            const put = (src) => side ? call(a, src) : call(src, b);
            const good = side ? b : a;
            function* gen() { yield good[0]; throw new EvalError("gen"); }
            throws(() => put(gen()), EvalError, name + " generator throw side " + side);
            throws(() => put(new Proxy(good.slice(), { get(t, k) { if (k === "1") throw new URIError("trap"); return Reflect.get(t, k); } })), URIError, name + " proxy throw side " + side);
            const g = good.slice();
            Object.defineProperty(g, 1, { get() { throw new SyntaxError("getter"); } });
            throws(() => put(g), SyntaxError, name + " array getter side " + side);
            throws(() => put(5), TypeError, name + " a number is not a source");
            throws(() => put([good[0], "2"]), TypeError, name + " a string element");
            throws(() => put(new BigInt64Array(2)), TypeError, name + " BigInt array");
            throws(() => put(good.concat(1)), RangeError, name + " unequal lengths side " + side);
            untouched("source failures side " + side);
        }
        for (const bad of [8, 4294967295, -1, 1.5, 4294967296, NaN]) {
            throws(() => call([0, bad], [1, 1]), RangeError, name + " index " + bad);
            untouched("bad index " + bad);
        }
        if (name === "unionMany") { throws(() => call([1, 1], [0, 8]), RangeError, "second list out of range"); untouched("bad ys"); }
    }
    const u = new UnionFind(3);
    throws(() => UnionFind.from([0, 3, 1]), RangeError, "from: a label >= length");
    throws(() => u.connectedMany([0], [3]), RangeError, "connectedMany range");
    throws(() => u.findMany([3]), RangeError, "findMany range");
    throws(() => u.setSize(3), RangeError, "setSize range");
    throws(() => u.setSize(-1), RangeError, "setSize negative");
    const f = new Fenwick(3), s = new SegTree(3);
    for (const [c, m] of [[f, "fenwick"], [s, "segtree"]]) {
        throws(() => c.get(3), RangeError, m + " get range");
        throws(() => c.get(-1), RangeError, m + " get -1");
        throws(() => c.rangeQueryMany([0], [3]), RangeError, m + " rangeQueryMany hi");
        throws(() => c.rangeQueryMany([3], [0]), RangeError, m + " rangeQueryMany lo");
        throws(() => c.rangeQueryMany([0, 1], [1]), RangeError, m + " rangeQueryMany lengths");
    }
    throws(() => f.prefixSumMany([3]), RangeError, "prefixSumMany range");
    throws(() => f.lowerBound(NaN), RangeError, "lowerBound NaN");
    throws(() => f.upperBound("x"), RangeError, "upperBound non-number string");
});

__kitS.section("user code runs before the receiver is read", () => {
    const f = Fenwick.from([5, 5, 5]);
    const src = [1, 1];
    Object.defineProperty(src, 0, { get() { f.clear(); return 0; } });
    f.updateMany(src, [2, 3]);
    eq(f.toArray(), [2, 3, 0], "getter cleared the tree, then the batch applied");
    const u = new UnionFind(4);
    function* ys() { u.union(2, 3); yield 1; }
    eq(u.unionMany([0], ys()), 1, "a generator that unions mid-read");
    eq(u.count, 2, "both unions landed");
    const s = SegTree.from([9, 9, 9], "min");
    eq(s.rangeQuery({ valueOf() { s.update(1, 1); return 0; } }, 2), 1, "valueOf before the query");
    const dest = new Float64Array(3);
    eq(f.copyInto(dest, { valueOf() { f.update(0, 100); return 0; } }), 3, "start coerced first");
    eq(dest[0], 102, "copy sees the update");
    const gone = new Float64Array(new ArrayBuffer(24));
    throws(() => f.copyInto(gone, { valueOf() { gone.buffer.transfer(); return 0; } }), TypeError, "start detaches dest");
    throws(() => f.copyInto([0, 0]), TypeError, "a plain array is not a destination");
    throws(() => f.copyInto(new BigInt64Array(1)), TypeError, "BigInt destination");
    throws(() => f.copyInto(new Float64Array(1), -1), RangeError, "negative start");
    eq(f.copyInto(new Float64Array(0)), 0, "zero length destination");
    const clamp = new Uint8ClampedArray(3);
    Fenwick.from([300, -1, 1.5]).copyInto(clamp);
    eq(clamp, [255, 0, 2], "typed conversion");
    const backing = new ArrayBuffer(32, { maxByteLength: 64 }), view = new Float64Array(backing);
    throws(() => f.updateMany(view.subarray(0, 2), { length: 2, get 0() { backing.resize(0); return 1; }, get 1() { return 1; }, [Symbol.iterator]: Array.prototype[Symbol.iterator] }), Error, "resizing the other source cannot corrupt");
});

__kitS.section("wrong receivers and non-constructors", () => {
    const proto = [UnionFind, Fenwick, SegTree].map((C) => C.prototype);
    for (const p of proto) {
        for (const name of Object.getOwnPropertyNames(p)) {
            if (name === "constructor") continue;
            const d = Object.getOwnPropertyDescriptor(p, name), fn = d.get ?? d.value;
            if (typeof fn !== "function" || name === "serialize" || name === "save" || name === "equals") continue;
            for (const recv of [{}, null, new Interner()])
                throws(() => fn.call(recv, [0], [0]), Error, p.constructor.name + "." + name + " on a wrong receiver");
        }
    }
    eq(new UnionFind(2).equals(new Fenwick(2)), false, "equals across classes");
});

__kitS.section("limit edges and the NUL byte", () => {
    eq([new UnionFind(0).size, new Fenwick(0).size, new SegTree(1).size], [0, 0, 1], "smallest");
    throws(() => new UnionFind(67108865), RangeError, "uf max+1");
    throws(() => new Fenwick(67108865), RangeError, "fenwick max+1");
    throws(() => new SegTree(67108865), RangeError, "segtree max+1");
    throws(() => new SegTree(0), RangeError, "segtree 0");
    throws(() => SegTree.from([]), RangeError, "from empty segtree");
    for (const op of ["min\0x", "sum\0", "\0", "mi", "minn", "MIN", ""])
        for (const mk of [() => new SegTree(4, op), () => SegTree.from([1], op)])
            throws(mk, RangeError, "op " + J(op));
    throws(() => SegTree.from([1], Symbol("x")), TypeError, "symbol op");
    eq(SegTree.from([1, 2], { toString: () => "max" }).rangeQuery(0, 1), 2, "op is coerced");
    eq(SegTree.from([3, 4]).op, "sum", "default op");
});

__kitS.section("SegTree min/max do not depend on where a NaN or a signed zero sits", () => {
    for (const op of ["min", "max"]) {
        const fn = op === "min" ? Math.min : Math.max;
        for (const pair of [[NaN, 5], [5, NaN], [0, -0], [-0, 0], [NaN, NaN]]) {
            const built = SegTree.from(pair, op), stepped = new SegTree(2, op).update(0, pair[0]).update(1, pair[1]);
            for (const s of [built, stepped]) eq(s.rangeQuery(0, 1), fn(...pair), op + " " + J(pair));
        }
        const wide = SegTree.from([1, 2, NaN, 4, 5, 6, 7], op);
        eq([wide.rangeQuery(0, 6), wide.rangeQuery(3, 6)], [NaN, fn(4, 5, 6, 7)], op + " NaN only where covered");
        wide.update(2, 3);
        eq(wide.rangeQuery(0, 6), fn(1, 2, 3, 4, 5, 6, 7), op + " NaN can be overwritten");
    }
});

const u16 = (v) => [v & 255, v >>> 8 & 255];
const u32 = (v) => [...u16(v & 65535), ...u16(v >>> 16)];
const f64 = (v) => { const b = new Uint8Array(8); new DataView(b.buffer).setFloat64(0, v, true); return [...b]; };
function record(tid, payload) {
    const body = [0x44, 0x59, 0x4e, 0x53, ...u16(1), ...u16(tid), ...u32(0), ...u32(payload.length), ...u32(0), ...payload];
    return new Uint8Array([...body, ...u32(CRC32C(new Uint8Array(body)) >>> 0)]);
}

__kitS.section("a forged SegTree cannot disagree with its own leaves", () => {
    const nodes = [999.5, 999.5, 999.5, 1.5, 2.5, 3.5, 4.5];
    const forged = record(6, [...u32(0xFFFFFFFF), ...u32(0), ...u32(7), 0, ...nodes.flatMap(f64)]);
    const s = SegTree.deserialize(forged);
    eq([s.rangeQuery(0, 3), s.rangeQuery(0, 1), s.rangeQuery(0, 0)], [12, 4, 1.5], "queries come from the leaves");
    eq(s.equals(SegTree.from([1.5, 2.5, 3.5, 4.5])), true, "and the tree equals one built from them");
});

__kitS.section("serialize writes what deserialize accepts, or throws", () => {
    for (const [name, mk, C] of [
        ["uf 2^23+1 fresh", () => new UnionFind((1 << 23) + 1), UnionFind],
        ["fenwick 2^23+1 fresh", () => new Fenwick((1 << 23) + 1), Fenwick],
        ["segtree 2^22+1 fresh sum", () => new SegTree((1 << 22) + 1), SegTree],
        ["segtree 2^22+1 fresh min", () => new SegTree((1 << 22) + 1, "min"), SegTree],
        ["segtree 2^23 fresh", () => new SegTree(1 << 23), SegTree],
    ]) {
        const a = mk(), rec = a.serialize();
        eq(C.deserialize(rec).equals(a), true, name + " round trips (" + rec.length + " bytes)");
    }
    for (const [name, mk] of [
        ["uf 2^24+1", () => new UnionFind((1 << 24) + 1)],
        ["fenwick 2^24+1", () => new Fenwick((1 << 24) + 1)],
        ["segtree 2^23+1", () => new SegTree((1 << 23) + 1)],
    ]) {
        const e = throws(() => mk().serialize(), RangeError, name + " serialize");
        eq(/cannot be serialized/.test(e?.message), true, name + " says why");
    }
});

__kitS.section("GC while snapshot iterators are live", () => {
    for (let round = 0; round < 30; round++) {
        const s = SegTree.from(Array.from({ length: 50 }, (_, i) => i + 0.5), "max");
        const it = s.entries(), u = UnionFind.from([0, 0, 1]), parts = u.components();
        it.next();
        gc();
        eq([it.next().value, [...it].length, parts.length], [[1, 1.5], 48, 1], "iterator survives gc");
    }
});

__kitS.section("internMany commits nothing when an element fails", () => {
    for (const [bad, kind] of [[3, TypeError], [undefined, TypeError], [{}, TypeError]]) {
        const t = new Interner();
        throws(() => t.internMany(["a", "b", bad]), kind, "non-string element");
        eq([t.size, t.has("a")], [0, false], "nothing interned before the bad element");
    }
    const t = new Interner(), src = ["a", "b"];
    Object.defineProperty(src, 1, { get() { throw new EvalError("g"); } });
    throws(() => t.internMany(src), EvalError, "getter throws");
    eq(t.size, 0, "nothing interned before the getter");
    const p = new Proxy(["x", "y", "z"], { get(o, k) { if (k === "2") throw new URIError("p"); return Reflect.get(o, k); } });
    throws(() => t.internMany(p), URIError, "proxy throws");
    eq(t.size, 0, "proxy: nothing interned");
    const re = ["m", "n"];
    Object.defineProperty(re, 0, { get() { t.intern("inner"); return "m"; } });
    eq(t.internMany(re), [1, 2], "a getter that interns runs before the batch");
    eq([t.get(0), t.size], ["inner", 3], "reentrant intern kept");
    eq(t.internMany(["m", "q\0r", "", "m"]), [1, 3, 4, 1], "NUL and empty strings");
    eq(t.get(3), "q\0r", "NUL survives");
    eq(t.internMany([]), [], "empty");
    throws(() => Interner.prototype.internMany.call({}, ["a"]), Error, "wrong receiver");
    let reads = 0;
    const counted = new Proxy(["a"], { get(o, k) { reads++; return Reflect.get(o, k); } });
    throws(() => Interner.prototype.internMany.call({}, counted), Error, "wrong receiver, proxy source");
    eq(reads, 1, "only length is read for a wrong receiver");
});

__kitS.section("LRU reads opts.size only when maxSize is set", () => {
    let reads = 0;
    const opts = { get size() { reads++; return 2; } };
    new LRU(4).set("a", 1, opts);
    eq(reads, 0, "no maxSize: size not read");
    const c = new LRU(4, { maxSize: 10 });
    c.set("a", 1, opts);
    eq(reads, 1, "maxSize: size read once");
    throws(() => c.set("b", 1), TypeError, "no size and no sizeCalculation");
    const d = new LRU(4, { maxSize: 10, sizeCalculation: (v) => v });
    d.set("a", 3, { get size() { d.set("inner", 4); return undefined; } });
    eq([d.has("a"), d.has("inner")], [true, true], "a size getter that writes the cache");
});
__kitS.end();

if (fails === 0) print("test_structures_ds1b_adversarial: all " + n + " checks passed");
else throw new Error("test_structures_ds1b_adversarial: " + fails + " of " + n + " failed");
