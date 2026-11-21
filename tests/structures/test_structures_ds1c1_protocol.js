// timeout: 300
// flags: --test-hooks
// covers: dyna:structures.Interner dyna:structures.ConsistentHash dyna:structures.SuffixArray c:src/modules/structures/structures-interner.c c:src/modules/structures/structures-consistent-hash.c c:src/modules/structures/structures-suffix-array.c c:src/modules/structures/structures-u32-cursor.c c:src/core/ds/ds-interner.c c:src/core/ds/ds-consistent-hash.c c:src/core/ds/ds-suffix-array.c
// DS1c slice 1c-1: the protocol (lazy live cursors, clear/clone/equals/bytes/from) and batch methods (lookupMany, getMany,
// countMany) of Interner, ConsistentHash and SuffixArray. Batch results equal the per-item method; cursors see adds, skip
// removes, never repeat and end after clear(); golden records written by the binary before this slice still decode (and
// Interner/SuffixArray records stay byte-identical); rule 18: hostile sources, NUL bytes, limit edges, forced allocation
// failure, GC mid-batch and an interrupt inside a source. ConsistentHash.removeNode now keeps insertion order (nodes()).
import { sections as __kitSections } from "../lib/kit.js";
import { Interner, ConsistentHash, SuffixArray, BitSet } from "dyna:structures";
import { Exec, args, setNativeMemoryLimit } from "dyna:sys";
const __kitS = __kitSections("test_structures_ds1c1_protocol", { chain: true });
const SELF = "tests/structures/test_structures_ds1c1_protocol.js";
const spin = () => { let i = 0; for (;;) i++; };
if (args().includes("--child")) {
    const which = args()[args().indexOf("--child") + 1];
    const src = ["a", { toString() { spin(); } }];
    const ch = new ConsistentHash(); ch.addNode("n");
    const sa = new SuffixArray("banana");
    const it = new Interner();
    for (;;) {
        try {
            if (which === "from") Interner.from(src);
            else if (which === "lookup") it.lookupMany(src);
            else if (which === "chash") ch.getMany(src);
            else sa.countMany(src);
        } catch (e) {}
    }
}
let n = 0, fails = 0;
const J = (x) => JSON.stringify(x, (k, v) => typeof v === "bigint" ? v + "n" : ArrayBuffer.isView(v) ? Array.from(v) : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function ok(c, m) { n++; if (!c) { fails++; print("FAIL " + m); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join("");
const unhex = (s) => new Uint8Array(s.match(/../g).map((x) => parseInt(x, 16)));
const GOLD = {"interner":"44594e5301002900000000002300000000000000050000000100000061000000000300000062006305000000c3a974c3a9020000007a7a114e44f2","chash0":"44594e5301002700000000001c000000000000000300000002000000020000006e3301000000020000006e32020000007251dcb7","chash1":"44594e5301002700000000002200000000000000020000804d000000000000000200000001000000780100000001000000790300000050546b14","sa_str":"44594e5301003200000000000d00000000000000010800000062616e616e61c3a990747749","sa_bytes":"44594e5301003200000000000a000000000000000005000000030103010093aa4809"};
const STRS = ["a", "", "b\u0000c", "été", "zz"];

__kitS.section("Interner cursors are lazy, live and end after clear", () => {
    const t = Interner.from(STRS);
    eq([...t], STRS, "[Symbol.iterator] yields strings in id order");
    eq([...t.values()], STRS, "values");
    eq([...t.keys()], [0, 1, 2, 3, 4], "keys are ids");
    eq([...t.entries()], STRS.map((s, i) => [i, s]), "entries are [id, string]");
    eq([...t.rvalues()], STRS.slice().reverse(), "rvalues");
    eq([...t.rkeys()], [4, 3, 2, 1, 0], "rkeys");
    eq([...t.rentries()][0], [4, "zz"], "rentries");
    const it = t.values(); const seen = [];
    for (const s of it) { seen.push(s); if (seen.length === 2) t.intern("late"); if (seen.length > 20) break; }
    eq(seen, [...STRS, "late"], "an id added during iteration is seen once");
    const it2 = t.values(); it2.next(); t.clear();
    eq(it2.next().done, true, "clear ends a live cursor");
    const it3 = t.values(); t.intern("x"); const it4 = t.keys(); t.clear(); t.intern("y");
    eq([it3.next().done, it4.next().done], [true, true], "a cursor made before clear stays done after new ids");
    eq([...t], ["y"], "a fresh cursor sees the new contents");
    eq([...new Interner()], [], "empty interner");
    let g = Interner.from(["p", "q"]).values();
    gc();
    eq([g.next().value, g.next().value, g.next().done], ["p", "q", true], "the cursor keeps its interner alive across gc");
    throws(() => Interner.prototype.values.call(new BitSet()), TypeError, "values on another class");
});

__kitS.section("Interner clear/clone/equals/from/shrinkToFit/bytes/lookupMany", () => {
    const t = Interner.from(STRS);
    const c = t.clone();
    ok(c !== t && c.equals(t) && t.equals(c), "clone equals its source");
    c.intern("more");
    ok(!c.equals(t) && t.size === 5, "a clone is independent");
    ok(!Interner.from(["zz", "a"]).equals(Interner.from(["a", "zz"])), "id order matters for equals");
    eq([t.equals(new BitSet()), t.equals(null), t.equals({})], [false, false, false], "equals on other values");
    eq(Interner.from(new Set(["x", "y", "x"])).size, 2, "from(Set) dedups");
    eq([...Interner.from({ length: 2, 0: "u", 1: "v" })], ["u", "v"], "from plain array-like");
    eq([...Interner.from(new Proxy(["k1", "k2"], {}))], ["k1", "k2"], "from Proxy");
    eq([...Interner.from(new Uint16Array([7, 300]))], ["7", "300"], "from integer typed array uses ToString");
    throws(() => Interner.from("abc"), TypeError, "a string source");
    throws(() => Interner.from(), TypeError, "no source");
    throws(() => Interner.from({ length: 2, get 0() { throw new RangeError("g"); } }), RangeError, "a throwing getter propagates");
    eq(Interner.from([]).size, 0, "from([])");
    const b0 = new Interner().bytes, b1 = t.bytes;
    ok(b0 > 0 && b1 > b0, "bytes is native memory and grows (" + b0 + " -> " + b1 + ")");
    eq(t.shrinkToFit(), t, "shrinkToFit returns this");
    eq([...t], STRS, "shrinkToFit keeps contents");
    eq(Array.from(t.lookupMany(["zz", "nope", "", "b\u0000c"])), [4, -1, 1, 2], "lookupMany");
    ok(t.lookupMany([]) instanceof Int32Array && t.lookupMany([]).length === 0, "lookupMany([]) is an empty Int32Array");
    const keys = Array.from({ length: 300 }, (_, i) => "k" + (i % 150));
    const big = Interner.from(keys.slice(0, 100));
    eq(Array.from(big.lookupMany(keys)), keys.map((k) => big.has(k) ? big.lookup(k) : -1), "lookupMany equals lookup per key");
    throws(() => t.lookupMany("zz"), TypeError, "lookupMany(string)");
    eq(t.getMany({ length: 3, 0: 4, 1: 9, 2: 0 }), ["zz", undefined, "a"], "getMany(plain array-like) (sweep C10)");
    eq(t.getMany(new Proxy([1, 2], {})), ["", "b\u0000c"], "getMany(Proxy)");
    eq(t.getMany(new Set([3])), ["\u00e9t\u00e9"], "getMany(Set)");
    throws(() => t.getMany("01"), TypeError, "getMany(string)");
    t.clear();
    eq([t.size, t.lookup("a"), t.get(0)], [0, undefined, undefined], "clear empties");
    eq(t.intern("again"), 0, "ids restart at 0 after clear");
});

__kitS.section("ConsistentHash cursors follow insertion order, live", () => {
    const c = new ConsistentHash({ replicas: 8 });
    for (const x of ["a", "b", "c", "d"]) c.addNode(x, x === "c" ? 3 : 1);
    eq([...c], ["a", "b", "c", "d"], "[Symbol.iterator] yields names in insertion order");
    eq([...c.keys()], ["a", "b", "c", "d"], "keys are names");
    eq([...c.entries()], [["a", 1], ["b", 1], ["c", 3], ["d", 1]], "entries are [name, weight]");
    eq([...c.rvalues()], ["d", "c", "b", "a"], "rvalues");
    const it = c.values(); const seen = [];
    for (const x of it) {
        seen.push(x);
        if (x === "a") { c.removeNode("c"); c.addNode("e"); }
        if (x === "b") { c.removeNode("a"); c.addNode("b", 2); }
        if (seen.length > 10) break;
    }
    eq(seen, ["a", "b", "d", "e"], "removed ahead is skipped, added is seen, a weight change is no re-add");
    eq(c.nodes(), ["b", "d", "e"], "nodes() keeps insertion order after removes");
    const r = c.rkeys(); r.next(); c.clear();
    eq(r.next().done, true, "clear ends a live cursor");
    eq([c.size, c.points, c.get("k")], [0, 0, undefined], "clear empties");
    c.addNode("z");
    eq([...c], ["z"], "usable after clear");
    let g = (() => { const x = new ConsistentHash(); x.addNode("p"); x.addNode("q"); return x.values(); })();
    gc();
    eq([g.next().value, g.next().value, g.next().done], ["p", "q", true], "the cursor keeps its ring alive across gc");
});

__kitS.section("ConsistentHash clone/equals/bytes/getMany", () => {
    for (const seed of [0, 77]) {
        const c = new ConsistentHash({ replicas: 20, seed });
        for (let i = 0; i < 9; i++) c.addNode("node-" + i, 1 + (i % 3));
        c.removeNode("node-4");
        const d = c.clone();
        ok(d.equals(c) && c.equals(d), "clone equals (seed " + seed + ")");
        eq(d.nodes(), c.nodes(), "clone keeps node order");
        const keys = Array.from({ length: 2000 }, (_, i) => "key:" + i + (i % 7 === 0 ? "\u0000x" : ""));
        const ids = c.getMany(keys);
        ok(ids instanceof Uint32Array && ids.length === keys.length, "getMany gives a Uint32Array");
        const nodes = c.nodes();
        let same = 0;
        for (let i = 0; i < keys.length; i++) if (nodes[ids[i]] === c.get(keys[i]) && d.get(keys[i]) === c.get(keys[i])) same++;
        eq(same, keys.length, "getMany equals get per key and the clone routes alike (seed " + seed + ")");
        const e = new ConsistentHash({ replicas: 20, seed });
        for (let i = 8; i >= 0; i--) if (i !== 4) e.addNode("node-" + i, 1 + (i % 3));
        ok(e.equals(c), "equals ignores insertion order");
        e.addNode("node-0", 3);
        ok(!e.equals(c), "a weight differs");
        ok(c.bytes > new ConsistentHash().bytes, "bytes grows with the ring");
    }
    ok(!new ConsistentHash({ seed: 1 }).equals(new ConsistentHash({ seed: 2 })), "seeds differ");
    ok(!new ConsistentHash({ replicas: 3 }).equals(new ConsistentHash({ replicas: 4 })), "replicas differ");
    eq([new ConsistentHash().equals(new BitSet()), new ConsistentHash().equals(undefined)], [false, false], "equals other values");
    eq(Array.from(new ConsistentHash().getMany(["a", "b"])), [4294967295, 4294967295], "an empty ring gives 2^32-1");
    eq(new ConsistentHash().getMany([]).length, 0, "getMany([])");
    throws(() => new ConsistentHash().getMany("ab"), TypeError, "getMany(string)");
    const one = new ConsistentHash(); one.addNode("solo");
    eq(Array.from(one.getMany(new Uint8Array([1, 2]))), [0, 0], "typed keys");
});

__kitS.section("SuffixArray cursors, clone/equals/bytes, countMany", () => {
    for (const text of ["bananaé\u{1F600}ana", new Uint8Array([3, 1, 3, 1, 0, 3, 1])]) {
        const s = new SuffixArray(text);
        eq([...s], Array.from(s.array()), "[Symbol.iterator] equals array()");
        eq([...s.values()], Array.from(s.array()), "values equals array()");
        eq([...s.rvalues()], Array.from(s.array()).reverse(), "rvalues");
        const c = s.clone();
        ok(c.equals(s) && s.equals(c), "clone equals");
        eq([Array.from(c.array()), Array.from(c.lcp()), c.length], [Array.from(s.array()), Array.from(s.lcp()), s.length], "clone answers alike");
        ok(s.bytes > 0, "bytes");
        const pats = typeof text === "string" ? ["ana", "", "é", "\u{1F600}a", "zz", "a", "bananaé\u{1F600}ana", "x\u0000"]
            : [new Uint8Array([3, 1]), new Uint8Array([]), new Uint8Array([0]), new Uint8Array([9])];
        eq(Array.from(s.countMany(pats)), pats.map((p) => s.count(p)), "countMany equals count per pattern");
    }
    const a = new SuffixArray("abc"), b = new SuffixArray(new TextEncoder().encode("abc"));
    ok(!a.equals(b), "string and bytes texts differ");
    ok(a.equals(new SuffixArray("abc", { cache: true })), "the bucket cache is not content");
    eq(Array.from(new SuffixArray("").countMany(["a", ""])), [0, 0], "empty text");
    eq([...new SuffixArray("")], [], "empty text cursor");
    throws(() => a.countMany("ab"), TypeError, "countMany(string)");
    eq(Array.from(a.countMany(new Proxy(["a", "bc"], {}))), [1, 1], "countMany(Proxy)");
    eq(Array.from(a.countMany({ length: 1, 0: { toString() { return "b"; } } })), [1], "countMany ToString on a string text");
    const big = new SuffixArray("ab".repeat(5000), { cache: true });
    eq(Array.from(big.countMany(["ab", "ba", "a", "abab"])), [5000, 4999, 5000, 4999], "countMany through the bucket table");
});

__kitS.section("golden records from the pre-slice binary", () => {
    const i = Interner.deserialize(unhex(GOLD.interner));
    eq([...i], STRS, "old Interner record decodes");
    eq(hex(Interner.from(STRS).serialize()), GOLD.interner, "Interner record bytes are unchanged");
    const c0 = ConsistentHash.deserialize(unhex(GOLD.chash0));
    eq([c0.nodes(), c0.points, c0.replicas], [["n3", "n2"], 9, 3], "old ring record decodes");
    eq(hex(c0.serialize()), GOLD.chash0, "re-serialize keeps the record order");
    const ref = new ConsistentHash({ replicas: 3 }); ref.addNode("n2", 2); ref.addNode("n3");
    ok(ref.equals(c0), "decoded ring equals a rebuilt one");
    const c1 = ConsistentHash.deserialize(unhex(GOLD.chash1));
    eq(hex(c1.serialize()), GOLD.chash1, "seeded record round-trips");
    eq([...SuffixArray.deserialize(unhex(GOLD.sa_str))], Array.from(new SuffixArray("bananaé").array()), "old string SuffixArray record");
    eq(hex(new SuffixArray("bananaé").serialize()), GOLD.sa_str, "SuffixArray record bytes unchanged");
    eq(hex(new SuffixArray(new Uint8Array([3, 1, 3, 1, 0])).serialize()), GOLD.sa_bytes, "bytes SuffixArray record unchanged");
});

__kitS.section("forged records are TypeErrors", () => {
    for (const [C, rec] of [[Interner, GOLD.interner], [ConsistentHash, GOLD.chash0], [ConsistentHash, GOLD.chash1]]) {
        const u = unhex(rec);
        for (let cut = 1; cut < u.length - 4; cut += 3) {
            let threw = false;
            try { C.deserialize(u.slice(0, cut)); } catch (e) { threw = e instanceof TypeError || e instanceof RangeError; }
            ok(threw, C.name + " truncated at " + cut);
        }
    }
});

__kitS.section("forced allocation failure leaves sources intact", () => {
    const keys = Array.from({ length: 20000 }, (_, i) => "interned-key-" + i);
    const t = Interner.from(keys);
    const ch = new ConsistentHash({ replicas: 1000 }); for (let i = 0; i < 20; i++) ch.addNode("n" + i, 10);
    const sa = new SuffixArray("x".repeat(1 << 18));
    const before = [t.size, t.bytes, ch.points, sa.length];
    setNativeMemoryLimit(64 << 10);
    let threw = 0;
    try {
        for (const f of [() => t.clone(), () => ch.clone(), () => sa.clone(), () => Interner.from(keys),
            () => t.internMany(Array.from({ length: 20000 }, (_, i) => "fresh-" + i)), () => ch.addNode("big", 1000),
            () => ch.removeNode("n3"), () => ch.getMany(keys), () => t.lookupMany(keys)]) {
            try { f(); } catch (e) { threw++; }
        }
    } finally { setNativeMemoryLimit(0); }
    ok(threw >= 6, "allocations past the cap throw (" + threw + " of 9)");
    eq([t.size >= before[0], ch.size >= 19, sa.length], [true, true, before[3]], "sources stay usable");
    eq(t.lookupMany(keys.slice(0, 3)).length, 3, "interner works after the cap");
    let consistent = 0;
    for (let i = 0; i < t.size; i++) if (t.lookup(t.get(i)) === i) consistent++;
    eq(consistent, t.size, "every id maps back after failed interns");
    eq(ch.getMany(["q"]).length, 1, "ring works after the cap");
});

__kitS.section("GC while a batch is converting", () => {
    for (let round = 0; round < 10; round++) {
        const src = Array.from({ length: 40 }, (_, i) => i === 20 ? { toString() { gc(); return "mid"; } } : "g" + i);
        const t = Interner.from(src);
        eq([t.lookup("mid"), t.size], [20, 40], "from survives gc mid-source");
        eq(t.lookupMany(src)[20], 20, "lookupMany survives gc");
        const ch = new ConsistentHash(); ch.addNode("only");
        eq(ch.getMany(src)[20], 0, "getMany survives gc");
        eq(new SuffixArray("amid").countMany(src)[20], 1, "countMany survives gc");
    }
});

__kitS.section("an interrupt inside a source ends a catch-all loop", () => {
    for (const mode of ["from", "lookup", "chash", "sa"]) {
        const t0 = Date.now();
        const i = Exec(args()[0], ["--test-hooks", "--timeout-ms", "300", SELF, "--child", mode], { timeoutMs: 20000 });
        eq(i.code !== 0 && !i.timedOut && /interrupt/i.test(i.stderr + i.stdout), true, mode + " child ends: rc " + i.code + " after " + (Date.now() - t0) + " ms");
    }
});

__kitS.end();
if (fails === 0) print("test_structures_ds1c1_protocol: all " + n + " checks passed");
else throw new Error("test_structures_ds1c1_protocol: " + fails + " of " + n + " failed");
