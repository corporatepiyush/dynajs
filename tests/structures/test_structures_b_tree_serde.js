// covers: dyna:structures.BTree
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_structures_b_tree_serde");
import * as S0 from "dyna:structures";
import { Graph as Graph0 } from "dyna:graph";
const S = { ...S0, Graph: Graph0 };
import * as GraphMod from "dyna:graph";

let n = 0, fails = 0;
function check(c, m) { n++; if (!c) { fails++; print("FAIL: " + m); } }
function eq(a, b, m) { check(a === b, m + " -- got " + a + ", want " + b); }
function throwsOf(fn, kind, m) {
    let e = null;
    try { fn(); } catch (x) { e = x; }
    check(e !== null, m + " (expected a throw)");
    if (e && kind) check(e instanceof kind,
        m + " (wanted " + kind.name + ", got " + (e && e.constructor.name) + ")");
    return e;
}

const BUILD = {
    BiMap: () => { const x = new S.BiMap(); x.set("a", 1); return x; },
    BitSet: () => { const x = new S.BitSet(64); x.set(3); return x; },
    BloomFilter: () => { const x = new S.BloomFilter(100, 0.01, { seed: 7 }); x.add("a"); return x; },
    CountMinSketch: () => { const x = new S.CountMinSketch(64, 4, { seed: 7 }); x.add("a"); return x; },
    BTree: () => { const x = new S.BTree(); x.set(1, "a"); x.set(2, "b"); return x; },
    Deque: () => { const x = new S.Deque(); x.pushBack(1); return x; },
    Fenwick: () => new S.Fenwick(8),
    Graph: () => { const x = new GraphMod.Graph(); x.addNode("a"); return x; },
    Heap: () => { const x = new S.Heap((a, b) => a - b); x.push(1); return x; },
    HyperLogLog: () => { const x = new S.HyperLogLog(undefined, { seed: 7 }); x.add("a"); return x; },
    IntervalTree: () => { const x = new S.IntervalTree(); x.insert(1, 2, "v"); return x; },
    LRU: () => { const x = new S.LRU(4); x.set("a", 1); return x; },
    List: () => { const x = new S.List(); x.pushBack(1); return x; },
    MinMaxHeap: () => { const x = new S.MinMaxHeap(); x.push(1); return x; },
    Multimap: () => { const x = new S.Multimap(); x.put("a", 1); return x; },
    Multiset: () => { const x = new S.Multiset(); x.add("a"); return x; },
    RangeMap: () => { const x = new S.RangeMap(); x.put(1, 2, "v"); return x; },
    RangeSet: () => { const x = new S.RangeSet(); x.add(1, 2); return x; },
    RingBuffer: () => { const x = new S.RingBuffer(4); x.push(1); return x; },
    SegTree: () => new S.SegTree(8),
    SortedMap: () => { const x = new S.SortedMap(); x.set(1, "a"); return x; },
    SortedSet: () => { const x = new S.SortedSet(); x.add(1); return x; },
    Table: () => { const x = new S.Table(); x.put("r", "c", 1); return x; },
    Trie: () => { const x = new S.Trie(); x.insert("ab"); return x; },
    ZSet: () => { const x = new S.ZSet(); x.add("a", 1); x.add("b", 2); return x; },
    OrderedMap: () => { const x = new S.OrderedMap(); x.set("a", 1); x.set("b", [2]); return x; },
    RoaringBitmap: () => { const x = new S.RoaringBitmap([1, 70000]); x.addRange(100, 6000); return x; },
    TDigest: () => { const x = new S.TDigest(); x.add(1); x.add(5); return x; },
    TopK: () => { const x = new S.TopK(2); x.add("a"); x.add("b", 3); return x; },
    CuckooFilter: () => { const x = new S.CuckooFilter(16, { seed: 7 }); x.add("a"); return x; },
    IndexedHeap: () => { const x = new S.IndexedHeap(); x.push(1, 2); x.push(3, 1); return x; },
    KDTree: () => new S.KDTree([[0, 0], [1, 2], [3, 1]]),
    BKDTree: () => new S.BKDTree([[0, 0], [1, 2], [3, 1]], { leafSize: 2 }),
    ConsistentHash: () => { const x = new S.ConsistentHash({ replicas: 4 }); x.addNode("a"); x.addNode("b", 2); return x; },
    InvertedIndex: () => { const x = new S.InvertedIndex({ stopWords: ["the"] }); x.add(1, "the red fox"); x.add(2, "red dog"); return x; },
    Interner: () => { const x = new S.Interner(); x.intern("a"); x.intern("b"); return x; },
    UnionFind: () => new S.UnionFind(8),
    RBTree: () => new S.RBTree().set(2, "b").set(1, { a: 1 }),
    WBTree: () => new S.WBTree({ keys: "string" }).set("b", 2).set("a", 1),
    SkipList: () => new S.SkipList().set(-1.5, "x").set(7, [7]),
    XArray: () => { const x = new S.XArray(); x.set(3, "c").set(2n ** 63n, "big"); x.mark(3, 1); return x; },
    PatriciaTrie: () => new S.PatriciaTrie().set("app", 1).set("apple", 2),
    CSRGraph: () => new S.CSRGraph(3, [[0, 1, 2], [1, 2, 0.5]]),
    SyntaxTree: () => S.SyntaxTree.fromParents({ parent: Uint32Array.of(0xFFFFFFFF, 0, 0), kind: Uint16Array.of(0, 1, 1), tok: Uint32Array.of(0, 1, 2), tokEnd: Uint32Array.of(5, 1, 4) }, { kinds: ["A", "B"] }),
    RStarTree: () => new S.RStarTree(2).insert([0, 0], [1, 1], 1).insert([2, 2], [3, 5], 2),
    SuffixArray: () => new S.SuffixArray("banana"),
};
const ARG = { Heap: (a, b) => a - b };

__kitS.section("every exported class is covered by this file: missing", () => {
    const exported = Object.keys(S).filter((k) => typeof S[k] === "function");
    const unbuilt = exported.filter((k) => !BUILD[k]);
    check(unbuilt.length === 0,
          "every exported class is covered by this file: missing " +
          JSON.stringify(unbuilt));

    for (const gone of ["Serializer", "typeOf", "deserialize", "encode", "decode"])
        check(!(gone in S), "dyna:structures must not export '" + gone + "'");

    let withSer = 0, withDe = 0;
    for (const name of exported) {
        const C = S[name];
        if (typeof C.prototype.serialize === "function") withSer++;
        if (typeof C.deserialize === "function") withDe++;
    }
    eq(withSer, exported.length, "every class has an instance serialize()");
    eq(withDe, exported.length, "every class has a static deserialize()");
});

__kitS.section(".prototype owns serialize", () => {
    for (const [name, build] of Object.entries(BUILD)) {
        const o = build();
        const C = S[name];
        check(Object.prototype.hasOwnProperty.call(C.prototype, "serialize"),
              name + ".prototype owns serialize");
        check(Object.prototype.hasOwnProperty.call(C, "deserialize"),
              name + " owns the static deserialize");
        eq(typeof o.serialize, "function", name + " instance sees serialize");
        eq(typeof o.deserialize, "undefined",
           name + " instances must not expose deserialize");
        eq(o.serialize.length, 0, name + ".serialize() takes no argument");
        check(C.deserialize.length >= 1, name + ".deserialize takes bytes");
    }
});

__kitS.section("serialize returns a Uint8Array", () => {
    for (const [name, build] of Object.entries(BUILD)) {
        const C = S[name];
        const o = build();
        const a = o.serialize();
        const b = o.serialize();
        check(a instanceof Uint8Array, name + " serialize returns a Uint8Array");
        eq(a.length, b.length, name + " two serializes agree in length");
        let same = true;
        for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) { same = false; break; }
        check(same, name + " two serializes are byte-identical");

        const back = C.deserialize(a, ARG[name]);
        check(back instanceof C, name + " deserialize returns a " + name);
        check(back !== o, name + " deserialize returns a NEW object");
        const c = back.serialize();
        eq(c.length, a.length, name + " re-serialize length matches");
    }
});

__kitS.section("the sweep covers real pairs", () => {
    const recs = [];
    for (const [name, build] of Object.entries(BUILD))
        recs.push([name, S[name], build().serialize()]);

    let pairs = 0, refused = 0, named = 0;
    for (const [nameA, C] of recs) {
        for (const [nameB, CB, bytesB] of recs) {
            if (C === CB) continue;
            pairs++;
            const e = (() => { try { C.deserialize(bytesB, ARG[nameA]); return null; }
                               catch (x) { return x; } })();
            if (e) {
                refused++;
                const msg = String(e.message || e);
                if (msg.indexOf(nameA) >= 0 && msg.indexOf(nameB) >= 0) named++;
            }
        }
    }
    check(pairs > 400, "the sweep covers real pairs, got " + pairs);
    eq(refused, pairs, "EVERY cross-type deserialize is refused");
    eq(named, pairs, "and every refusal names BOTH types");
    print("  cross-type: " + pairs + " pairs, " + refused + " refused, " +
          named + " naming both");
});

__kitS.section(".deserialize(too short)", () => {
    for (const [name] of Object.entries(BUILD)) {
        const C = S[name];
        throwsOf(() => C.deserialize(), TypeError, name + ".deserialize()");
        throwsOf(() => C.deserialize(null), TypeError, name + ".deserialize(null)");
        throwsOf(() => C.deserialize("bytes"), TypeError, name + ".deserialize(string)");
        throwsOf(() => C.deserialize(42), TypeError, name + ".deserialize(number)");
        throwsOf(() => C.deserialize({}), TypeError, name + ".deserialize({})");
        throwsOf(() => C.deserialize([]), TypeError, name + ".deserialize([])");
        throwsOf(() => C.deserialize(new Uint8Array(0)), TypeError,
                 name + ".deserialize(empty)");
        throwsOf(() => C.deserialize(new Uint8Array(8)), TypeError,
                 name + ".deserialize(too short)");
    }
});

__kitS.section("equal containers give equal-length records", () => {
    for (const [name, build] of Object.entries(BUILD)) {
        const C = S[name];
        const a = build().serialize();
        const b = build().serialize();
        eq(a.length, b.length, name + ": equal containers give equal-length records");
        let same = true;
        for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) { same = false; break; }
        check(same, name + ": equal containers give IDENTICAL bytes");

        const once = C.deserialize(a, ARG[name]).serialize();
        const twice = C.deserialize(once, ARG[name]).serialize();
        let stable = once.length === twice.length;
        for (let i = 0; stable && i < once.length; i++)
            if (once[i] !== twice[i]) stable = false;
        check(stable, name + ": decode/encode reaches a fixed point");
    }
});
__kitS.end();

if (fails === 0) print("test_structures_serde: all " + n + " checks passed");
else print("test_structures_serde: " + fails + " FAILED of " + n);
