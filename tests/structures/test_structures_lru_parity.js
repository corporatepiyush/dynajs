// flags: --test-hooks
// covers: dyna:structures.LRU
// lru-cache parity: maxSize + sizeCalculation, per-entry ttl, allowStale, updateAgeOnGet, getRemainingTTL, peek,
// fetch() dedupe (one loader per key, rejection not cached, set/delete/clear during a load wins), typed keys
// (number / bigint / string never collide), serialize v2 for typed keys while string-only records stay byte-identical.
import { sections as __kitSections } from "../lib/kit.js";
import { LRU } from "dyna:structures";
const __kitS = __kitSections("test_structures_lru_parity");

let n = 0, fails = 0;
const J = x => JSON.stringify(x, (k, v) => typeof v === "bigint" ? "big:" + v : ArrayBuffer.isView(v) ? Array.from(v) : v === undefined ? "<u>" : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function ok(c, m) { n++; if (!c) { fails++; print("FAIL " + m); } }
function throws(fn, ctor, re, m) {
    n++;
    try { fn(); } catch (e) {
        if (!(e instanceof ctor) || (re && !re.test(e.message))) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); }
        return;
    }
    fails++; print("FAIL " + m + ": did not throw");
}
function passMs(ms) { const t = Date.now(); while (Date.now() - t < ms) { } }
const tick = () => new Promise(r => setTimeout(r, 0));

__kitS.section("typed keys never collide and keep their type", () => {
    const c = new LRU(16);
    c.set(1, "n").set("1", "s").set(1n, "b").set(-0, "z").set(NaN, "nan").set("NaN", "snan").set(0n, "b0");
    eq([c.get(1), c.get("1"), c.get(1n), c.get(0), c.get(-0), c.get(NaN), c.get("NaN"), c.get(0n), c.get("0")], ["n", "s", "b", "z", "z", "nan", "snan", "b0", undefined], "seven distinct keys");
    eq(c.size, 7, "size counts distinct typed keys");
    const ks = [...c.rkeys()];
    eq(ks.map(k => typeof k), ["number", "string", "bigint", "number", "number", "string", "bigint"], "keys keep their type");
    ok(Object.is([...c.rkeys()][3], 0), "-0 is stored as +0 (SameValueZero)");
    c.set(2n ** 64n - 1n, "umax").set(-(2n ** 63n), "imin");
    eq([c.get(2n ** 64n - 1n), c.get(-(2n ** 63n)), c.get(-1n)], ["umax", "imin", undefined], "bigint edges 2^64-1 and -2^63");
    throws(() => c.set(2n ** 64n, 1), RangeError, /BigInt/, "2^64 is out of range");
    throws(() => c.get(-(2n ** 63n) - 1n), RangeError, /BigInt/, "-2^63-1 is out of range");
    const ev = [];
    const e = new LRU(1, { onEvict: (k, v) => ev.push([typeof k, k, v]) });
    e.set(5, "five"); e.set(7n, "seven"); e.set("x", "ex");
    eq(ev, [["number", 5, "five"], ["bigint", 7n, "seven"]], "onEvict receives the typed key");
    const s = new LRU(4); s.set({ toString() { return "obj"; } }, 1);
    eq(s.get("obj"), 1, "other key types share the string space via ToString");
    const nul = new LRU(4); nul.set("a\0b", 1); nul.set("a", 2);
    eq([nul.get("a\0b"), nul.get("a"), nul.get("a\0")], [1, 2, undefined], "NUL bytes in string keys are significant");
});

__kitS.section("maxSize + sizeCalculation", () => {
    const ev = [];
    const c = new LRU(100, { maxSize: 10, sizeCalculation: (v, k) => v.length, onEvict: (k, v) => ev.push(k) });
    c.set("a", "aaaa").set("b", "bbbb");
    eq([c.calculatedSize, c.maxSize, c.size], [8, 10, 2], "sizes add up");
    c.set("c", "ccc");
    eq([[...c.keys()], c.calculatedSize, ev], [["c", "b"], 7, ["a"]], "the LRU entry goes when the budget is exceeded");
    c.set("big", "x".repeat(11));
    eq([c.has("big"), c.size, ev], [false, 2, ["a"]], "an entry larger than maxSize is not stored, nothing evicted");
    c.set("b", "x".repeat(11));
    eq([c.has("b"), c.size, c.calculatedSize], [false, 1, 3], "an oversize update removes the existing entry");
    c.set("d", "dddddddddd");
    eq([[...c.keys()], c.calculatedSize], [["d"], 10], "an entry of exactly maxSize evicts everything else but stays");
    c.set("e", "e", { size: 10 });
    eq([[...c.keys()], c.calculatedSize], [["e"], 10], "an explicit size overrides sizeCalculation");
    const args = [];
    new LRU(4, { maxSize: 9, sizeCalculation: (v, k) => (args.push([v, k]), 1) }).set(3, "v");
    eq(args, [["v", 3]], "sizeCalculation(value, key) with the typed key");
    throws(() => new LRU(4, { sizeCalculation: () => 1 }), TypeError, /maxSize/, "sizeCalculation needs maxSize");
    const ns = new LRU(4, { maxSize: 9 });
    throws(() => ns.set("a", 1), TypeError, /size/, "maxSize without a size source is a TypeError on set");
    ns.set("a", 1, { size: 3 });
    eq(ns.calculatedSize, 3, "maxSize with an explicit size");
    for (const bad of [0, -1, 1.5, NaN, Infinity, 2 ** 53]) {
        const b = new LRU(4, { maxSize: 9, sizeCalculation: () => bad });
        throws(() => b.set("k", 1), RangeError, /size/, "size " + bad + " is rejected");
        eq(b.size, 0, "a rejected size stores nothing");
    }
    const str = new LRU(4, { maxSize: 9, sizeCalculation: () => "3" });
    throws(() => str.set("k", 1), TypeError, /number/, "a string size is a TypeError");
    const boom = new LRU(4, { maxSize: 9, sizeCalculation: () => { throw new SyntaxError("calc"); } });
    throws(() => boom.set("k", 1), SyntaxError, /calc/, "sizeCalculation's error propagates");
    eq(boom.size, 0, "nothing stored after sizeCalculation throws");
    throws(() => new LRU(4, { maxSize: -1 }), RangeError, /maxSize/, "negative maxSize");
    throws(() => new LRU(4, { maxSize: 1.5 }), RangeError, /maxSize/, "fractional maxSize");
    const z = new LRU(2, { maxSize: 100, sizeCalculation: v => v });
    z.set("a", 1).set("b", 1).set("c", 1);
    eq([...z.keys()], ["c", "b"], "the count bound still applies under maxSize");
});

__kitS.section("onEvict errors during a multi-entry eviction", () => {
    const seen = [];
    const c = new LRU(100, { maxSize: 10, sizeCalculation: v => v, onEvict: (k) => { seen.push(k); if (k !== "c") throw new Error("ev " + k); } });
    c.set("a", 3).set("b", 3).set("c", 3);
    throws(() => c.set("d", 10), Error, /ev a/, "the first onEvict error is rethrown");
    eq([seen, [...c.keys()], c.calculatedSize], [["a", "b", "c"], ["d"], 10], "every victim was still evicted and notified");
});

__kitS.section("per-entry ttl, getRemainingTTL, peek, allowStale, updateAgeOnGet", () => {
    const c = new LRU(8, { ttlMs: 10000 });
    c.set("short", 1, { ttl: 30 }).set("forever", 2, { ttl: 0 }).set("dflt", 3);
    ok(c.getRemainingTTL("short") > 0 && c.getRemainingTTL("short") <= 30, "per-entry ttl overrides the default");
    eq(c.getRemainingTTL("forever"), Infinity, "ttl 0 never expires");
    ok(c.getRemainingTTL("dflt") > 9000, "the default ttl applies");
    eq(c.getRemainingTTL("absent"), 0, "absent key reads 0");
    passMs(40);
    eq([c.getRemainingTTL("short"), c.has("short"), c.peek("short")], [0, false, undefined], "stale reads absent without allowStale");
    eq(c.get("short"), undefined, "get drops the stale entry");
    eq([c.stats.expired, c.stats.misses], [1, 1], "counted expired then miss");
    throws(() => c.set("x", 1, { ttl: -1 }), RangeError, /ttl/, "negative ttl");
    throws(() => c.set("x", 1, { tll: 5 }), TypeError, /unknown option/, "set options are strict");
    throws(() => c.set("x", 1, 5), TypeError, /object/, "set options must be an object");

    const s = new LRU(8, { allowStale: true });
    s.set("k", "v", { ttl: 20 }); s.set("j", "w", { ttl: 20 });
    passMs(30);
    eq([s.has("k"), s.peek("k"), s.size], [false, "v", 2], "peek returns a stale value under allowStale and keeps it");
    eq([s.get("k"), s.has("k"), s.size, s.stats.expired], ["v", false, 1, 1], "get returns the stale value once and drops it");
    eq(s.get("k"), undefined, "the next get misses");

    const u = new LRU(8, { updateAgeOnGet: true });
    u.set("k", 1, { ttl: 400 });
    passMs(240); eq(u.get("k"), 1, "hit before expiry");
    passMs(240); eq(u.get("k"), 1, "updateAgeOnGet refreshed the expiry");
    passMs(450); eq(u.get("k"), undefined, "expires once not read");
    const p = new LRU(8);
    p.set("a", 1).set("b", 2);
    eq([p.peek("a"), [...p.keys()], p.stats.hits], [1, ["b", "a"], 0], "peek does not touch recency or stats");
    const st = new LRU(4);
    st.setWithTTL("t", 1, 20);
    passMs(30);
    eq(st.purgeExpired(), 1, "setWithTTL and purgeExpired still work");
});

await __kitS.section("fetch dedupes, stores, does not cache rejection", async () => {
    const c = new LRU(8);
    let calls = 0;
    let release;
    const gate = new Promise(r => release = r);
    const p1 = c.fetch("k", async k => { calls++; await gate; return k + "!"; });
    const p2 = c.fetch("k", () => { calls++; return "other"; });
    ok(p1 === p2, "concurrent fetches of one key share the promise");
    ok(p1 instanceof Promise, "fetch returns a Promise");
    eq([calls, c.has("k")], [1, false], "one loader call, nothing stored yet");
    release();
    eq(await p1, "k!", "the loaded value");
    eq([c.get("k"), calls], ["k!", 1], "the loaded value is stored");
    eq(await c.fetch("k", () => { calls++; return 0; }), "k!", "a hit does not call the loader");
    eq(calls, 1, "still one loader call");
    let r = 0;
    const e1 = c.fetch("e", async () => { r++; throw new TypeError("nope"); });
    let got = null; try { await e1; } catch (e) { got = e; }
    ok(got instanceof TypeError && got.message === "nope", "rejection reaches the caller");
    eq(c.has("e"), false, "a rejection is not cached");
    eq(await c.fetch("e", async () => { r++; return 5; }), 5, "a later fetch calls the loader again");
    eq(r, 2, "two loader calls across a rejection");
    let sync = null; try { await c.fetch("s", () => { throw new RangeError("sync"); }); } catch (e) { sync = e; }
    ok(sync instanceof RangeError, "a synchronous loader throw rejects the promise");
    eq(c.has("s"), false, "nothing stored after a sync throw");
    eq(await c.fetch("s", () => 7), 7, "a plain (non-promise) loader value is stored");
    eq(c.get("s"), 7, "stored");
    throws(() => c.fetch("q"), TypeError, /loader/, "fetch without a loader");
    throws(() => c.fetch("q", 5), TypeError, /loader/, "fetch with a non-function loader");
    const typed = new LRU(4);
    eq(await typed.fetch(3, k => typeof k), "number", "the loader gets the typed key");
    eq([typed.get(3), typed.get("3")], ["number", undefined], "stored under the typed key");
});

await __kitS.section("set / delete / clear during a load win over the loaded value", async () => {
    for (const op of ["set", "delete", "clear"]) {
        const c = new LRU(8);
        let release;
        const p = c.fetch("k", () => new Promise(r => release = r));
        if (op === "set") c.set("k", "fresh"); else if (op === "delete") c.delete("k"); else c.clear();
        release("stale");
        eq(await p, "stale", op + ": the promise still resolves with the loader value");
        eq(c.get("k"), op === "set" ? "fresh" : undefined, op + ": the loader value is not stored");
        let again = 0;
        await c.fetch("k", () => (again++, "new"));
        eq(again, op === "set" ? 0 : 1, op + ": no stale inflight entry is left behind");
    }
    const c = new LRU(4);
    let inner;
    const p = c.fetch("r", () => { inner = c.fetch("r", () => "never"); return "outer"; });
    ok(inner === p, "a reentrant fetch of the same key inside the loader returns the same promise");
    eq(await p, "outer", "reentrant value");
    const sz = new LRU(4, { maxSize: 5, sizeCalculation: v => { if (v === "bad") throw new Error("size"); return 1; } });
    let e = null; try { await sz.fetch("k", async () => "bad"); } catch (x) { e = x; }
    ok(e && e.message === "size", "a sizeCalculation error on the loaded value rejects the fetch");
    eq(sz.has("k"), false, "and stores nothing");
});

await __kitS.section("fetch survives GC with the cache dropped", async () => {
    let release;
    const p = (() => { const c = new LRU(4); return c.fetch("k", () => new Promise(r => release = r)); })();
    for (let i = 0; i < 5; i++) { gc(); await tick(); }
    release(42);
    eq(await p, 42, "the inflight promise settles after the cache was collected");
    const many = [];
    for (let i = 0; i < 200; i++) { const c = new LRU(2); many.push(c.fetch(i, async k => { await tick(); return k * 2; })); }
    gc();
    const vals = await Promise.all(many);
    eq(vals.reduce((a, b) => a + b, 0), 199 * 200, "200 dropped caches with loads in flight all settle");
});

__kitS.section("serialize: string-only stays legacy, typed keys use v2", () => {
    const legacy = "44594e530100090000000000320000000000000005000000030000000100000062000000000100000061180000000d01027809030801020902050207027907086e756c000502e3becd12";
    const bytes = Uint8Array.from(legacy.match(/../g).map(h => parseInt(h, 16)));
    const old = LRU.deserialize(bytes);
    eq([old.capacity, old.entries()], [5, [["a", 1], ["", "nul\0"], ["b", { x: [1, "y"] }]]], "a record from before the change loads");
    const again = Array.from(old.serialize(), b => b.toString(16).padStart(2, "0")).join("");
    eq(again, legacy, "a string-only cache serializes byte-identically to the legacy format");
    const t = new LRU(9);
    t.set("s", 1).set(2, "n").set(-3n, "b").set(2n ** 64n - 1n, "u").set(NaN, "nan").set("2", "s2");
    const back = LRU.deserialize(t.serialize());
    eq([back.capacity, [...back.entries()].map(([k, v]) => [typeof k, k, v])], [9, [...t.entries()].map(([k, v]) => [typeof k, k, v])], "typed keys round-trip with their types and order");
    const raw = t.serialize();
    const forged = raw.slice();
    let hit = 0;
    for (let i = 0; i < forged.length; i++) { const f2 = forged.slice(); f2[i] ^= 0x5a; try { LRU.deserialize(f2); } catch (e) { hit++; } }
    ok(hit > 0, "corrupted typed records are rejected, never crash (" + hit + " of " + forged.length + ")");
});

__kitS.section("clone, equals, from, bytes, shrinkToFit", () => {
    const c = new LRU(4, { ttlMs: 100000, maxSize: 50, sizeCalculation: v => v.length });
    c.set("a", "aa").set(1, "bbb").set(2n, "c");
    const d = c.clone();
    eq([d.equals(c), d.capacity, d.maxSize, d.calculatedSize, [...d]], [true, 4, 50, 6, [...c]], "clone keeps options, sizes and order");
    ok(d.getRemainingTTL("a") > 90000, "clone keeps each entry's expiry");
    d.get("a");
    eq([d.equals(c), c.equals(d)], [false, false], "recency is part of equality");
    eq(d.stats.hits, 1, "clone stats start fresh then count");
    ok(!c.equals({}) && !c.equals(null) && !c.equals(new LRU(4)), "equals with foreign values");
    const f = LRU.from([["x", 1], ["y", 2]]);
    eq([f.capacity, [...f.keys()]], [2, ["y", "x"]], "from: capacity defaults to the entry count; later entries are MRU");
    eq(LRU.from([]).capacity, 1, "from of nothing has capacity 1");
    throws(() => LRU.from([1]), TypeError, /pair/, "from rejects a non-pair entry");
    const big = new LRU(100000);
    const b0 = big.bytes;
    for (let i = 0; i < 50000; i++) big.set(i, i);
    const b1 = big.bytes;
    for (let i = 0; i < 49990; i++) big.delete(i);
    big.shrinkToFit();
    const b2 = big.bytes;
    ok(b1 > b0 && b2 < b1 / 20, "bytes grows with entries and shrinkToFit releases buckets (" + b0 + " " + b1 + " " + b2 + ")");
    eq(big.size, 10, "shrinkToFit keeps entries");
    eq(big.get(49995), 49995, "and lookups still work");
});

__kitS.end();
print("test_structures_lru_parity: " + n + " checks, " + fails + " failures");
if (fails) throw new Error(fails + " failures");
