// timeout: 300
// flags: --test-hooks
// covers: dyna:structures.BitSet dyna:structures.RoaringBitmap
// Live cursor iterators (values/keys/entries, r* reversed, Symbol.iterator): each step yields the next member after the
// last one yielded (reverse: before), so members added ahead are seen, deleted ones skipped, added behind not; done is
// sticky; nothing is copied, so 2^28+ members iterate without RangeError (toArray keeps its snapshot cap). Differential
// against a sorted model under random interleaved ops, %IteratorPrototype% chain, GC with the structure dropped,
// clear mid-iteration, wrong receivers, a native memory cap, and a --timeout-ms interrupt inside a long for-of.
import { sections as __kitSections } from "../lib/kit.js";
import { BitSet, RoaringBitmap } from "dyna:structures";
import { CRC32C } from "dyna:hash";
import { Exec, args, setNativeMemoryLimit } from "dyna:sys";
const __kitS = __kitSections("test_structures_bits_cursor", { chain: true });
const SELF = "tests/structures/test_structures_bits_cursor.js";
if (args().includes("--child")) {
    const which = args()[args().indexOf("--child") + 1];
    const s = which === "bitset" ? BitSet.from([1, 2, 3]) : RoaringBitmap.from([1, 2, 3]);
    const add = (x) => which === "bitset" ? s.set(x) : s.add(x);
    for (;;) { try { for (const x of s) if (x < 200000) add(x + 3); } catch (e) {} }
} else {

let n = 0, fails = 0;
const J = (x) => JSON.stringify(x, (k, v) => ArrayBuffer.isView(v) ? Array.from(v) : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}
let rs = 0x9e3779b9;
const rnd = (k) => { rs ^= rs << 13; rs ^= rs >>> 17; rs ^= rs << 5; return (rs >>> 0) % k; };

const KINDS = {
    bitset: { make: (a) => BitSet.from(a), add: (s, x) => s.set(x), del: (s, x) => s.clear(x), clear: (s) => s.clearAll(), max: 2 ** 30 - 1 },
    roaring: { make: (a) => RoaringBitmap.from(a), add: (s, x) => s.add(x), del: (s, x) => s.delete(x), clear: (s) => s.clear(), max: 2 ** 32 - 1 },
};
const ITP = Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]()));

__kitS.section("forward: adds ahead are seen, deletes ahead skipped, adds behind ignored", () => {
    for (const [k, K] of Object.entries(KINDS)) {
        const s = K.make([10, 20, 30, 40]);
        const it = s.values(), got = [];
        got.push(it.next().value);
        K.add(s, 15); K.add(s, 5); K.del(s, 30); K.add(s, 35);
        for (let r = it.next(), g = 0; !r.done && g < 100; r = it.next(), g++) {
            got.push(r.value);
            if (r.value === 35) { K.add(s, 36); K.del(s, 40); K.add(s, 1); }
        }
        eq(got, [10, 15, 20, 35, 36], k + " forward live semantics");
        K.add(s, 1000);
        eq([it.next(), it.next()], [{ value: undefined, done: true }, { value: undefined, done: true }], k + " done is sticky");
    }
});

__kitS.section("reverse: the mirror image", () => {
    for (const [k, K] of Object.entries(KINDS)) {
        const s = K.make([10, 20, 30, 40]);
        const it = s.rvalues(), got = [it.next().value];
        K.add(s, 35); K.add(s, 50); K.del(s, 20); K.add(s, 0);
        for (const v of it) { got.push(v); if (got.length > 100) break; }
        eq(got, [40, 35, 30, 10, 0], k + " reverse live semantics");
        const e = K.make([0, K.max]);
        eq([[...e.values()], [...e.rvalues()], [...e.entries()], [...e.rkeys()]], [[0, K.max], [K.max, 0], [[0, 0], [K.max, K.max]], [K.max, 0]], k + " ends at 0 and at the max");
        eq([...K.make([]).values(), ...K.make([]).rentries()], [], k + " empty");
    }
});

__kitS.section("iterator protocol shape", () => {
    for (const [k, K] of Object.entries(KINDS)) {
        const s = K.make([2, 4]);
        const it = s[Symbol.iterator]();
        eq([Object.getPrototypeOf(Object.getPrototypeOf(it)) === ITP, it[Symbol.iterator]() === it, typeof it.next, "return" in it], [true, true, "function", false], k + " %IteratorPrototype% chain");
        eq([[...s], [...s.keys()], [...s.entries()], [...s.rentries()], Array.from(s.toArray())], [[2, 4], [2, 4], [[2, 2], [4, 4]], [[4, 4], [2, 2]], [2, 4]], k + " kinds");
        const e = s.entries(), p1 = e.next().value;
        p1[0] = 99;
        eq(e.next().value, [4, 4], k + " entry arrays are fresh");
        for (const x of s) { if (x === 2) break; }
        eq([...s], [2, 4], k + " break, then a fresh cursor starts over");
        const other = k === "bitset" ? new RoaringBitmap() : new BitSet();
        throws(() => s.values.call(other), TypeError, k + " values on the wrong class");
        throws(() => s.values.call({}), TypeError, k + " values on a plain object");
        throws(() => it.next.call({}), TypeError, k + " next on a plain object");
        throws(() => it.next.call([][Symbol.iterator]()), TypeError, k + " next on an array iterator");
    }
    const a = BitSet.from([1]).values(), b = RoaringBitmap.from([7]).values();
    eq([a.next.call(b).value, a.next().value], [7, 1], "next is shared and reads its own receiver");
});

__kitS.section("differential against a sorted model under random ops", () => {
    for (const [k, K] of Object.entries(KINDS)) {
        const U = k === "bitset" ? 5000 : 400000;
        const pick = () => rnd(8) === 0 ? K.max - rnd(3) : rnd(4) === 0 ? 65536 * rnd(6) + rnd(3) - 1 : rnd(U);
        for (let round = 0; round < 60; round++) {
            const model = new Set(), init = [];
            for (let i = rnd(300); i-- > 0;) { const x = Math.max(0, pick()); init.push(x); model.add(x); }
            if (rnd(4) === 0 && k === "roaring") { const lo = rnd(U); for (let x = lo; x < lo + 5000; x++) { init.push(x); model.add(x); } }
            const s = K.make(init), rev = rnd(2) === 1, kind = ["values", "keys", "entries"][rnd(3)];
            const it = rev ? s["r" + kind]() : s[kind]();
            let last = null, steps = 0;
            for (;;) {
                for (let ops = rnd(3); ops-- > 0;) {
                    const x = Math.max(0, pick());
                    if (rnd(5) === 0 && model.size) { const arr = [...model]; const y = arr[rnd(arr.length)]; K.del(s, y); model.delete(y); }
                    else if (rnd(2)) { K.add(s, x); model.add(x); } else { K.del(s, x); model.delete(x); }
                    if (rnd(200) === 0) { K.clear(s); model.clear(); }
                }
                let want;
                for (const x of model) if (last === null || (rev ? x < last : x > last)) if (want === undefined || (rev ? x > want : x < want)) want = x;
                const r = it.next();
                const v = kind === "entries" && !r.done ? r.value[0] : r.value;
                if (want === undefined) { eq(r.done, true, k + " round " + round + " step " + steps + " done"); break; }
                if (r.done || v !== want || (kind === "entries" && r.value[1] !== want)) { eq(r, want, k + " round " + round + " step " + steps); break; }
                last = want;
                if (++steps > 4000) break;
            }
            n++;
        }
    }
});

__kitS.section("clear mid-iteration ends it; GC with the structure dropped keeps it alive", () => {
    for (const [k, K] of Object.entries(KINDS)) {
        const s = K.make([1, 2, 3]), it = s.values();
        it.next();
        K.clear(s);
        K.add(s, 0);
        eq(it.next().done, true, k + " cleared: nothing past the last value");
        for (let round = 0; round < 10; round++) {
            let its = (() => { const t = K.make([5, 6, 7, 70000 % (K.max + 1)]); return [t.values(), t.rentries()]; })();
            its[0].next();
            gc();
            const fw = [...its[0]], bw = [...its[1]];
            eq([fw[0], bw.length > 0], [6, true], k + " the cursor keeps its structure alive through gc");
            its = null;
            gc();
        }
    }
});

function u32(v) { return [v & 0xff, (v >>> 8) & 0xff, (v >>> 16) & 0xff, (v >>> 24) & 0xff]; }
function record(tid, payload) {
    const len = payload.length, out = new Uint8Array(20 + len + 4);
    out.set([0x44, 0x59, 0x4e, 0x53, 1, 0, tid & 0xff, tid >> 8, 0, 0, 0, 0, ...u32(len), 0, 0, 0, 0], 0);
    out.set(payload, 20);
    const crc = CRC32C(out.subarray(0, 20 + len)) >>> 0;
    out.set(u32(crc), 20 + len);
    return out;
}

__kitS.section("2^28+ members iterate from both ends without RangeError", () => {
    const N = 2 ** 28 + 16;
    const r = new RoaringBitmap().addRange(0, N);
    eq([r.size, r.values().next().value], [N, 0], "roaring: first value");
    const rv = r.rvalues();
    eq([rv.next().value, rv.next().value, r.entries().next().value], [N - 1, N - 2, [0, 0]], "roaring: last values");
    throws(() => r.toArray(), RangeError, "roaring: toArray keeps its 2^28 snapshot cap");
    let c = 0;
    for (const x of r) { if (++c === 1000) { r.removeRange(1000, N - 3); } if (c > 2000) break; }
    eq(c, 1003, "roaring: a removeRange ahead shortens a live for-of");
    const words = 2 ** 22 + 1, payload = [...u32(0xFFFFFFFF), ...u32(words), ...u32(4097)];
    for (let i = 0; i < 4096; i++) payload.push(3, 1, 0, 0, 0, 0xff, 0xff);
    payload.push(3, 1, 0, 0, 0, 63, 0);
    const b = BitSet.deserialize(record(1, payload));
    eq([b.count, b.values().next().value], [2 ** 28 + 64, 0], "bitset: 2^28+64 bits from a run record");
    const bv = b.rvalues();
    eq([bv.next().value, bv.next().value], [2 ** 28 + 63, 2 ** 28 + 62], "bitset: last values");
    throws(() => b.toArray(), RangeError, "bitset: toArray keeps its 2^28 snapshot cap");
});

__kitS.section("a native memory cap: cursors either work or throw, and the set is intact", () => {
    for (const [k, K] of Object.entries(KINDS)) {
        const s = K.make([1, 2, 3]);
        const made = [];
        setNativeMemoryLimit(1);
        let threw = 0;
        try { for (let i = 0; i < 50; i++) { try { made.push([...s.values()]); } catch (e) { threw++; } } } finally { setNativeMemoryLimit(0); }
        eq(made.every((x) => J(x) === "[1,2,3]"), true, k + " every cursor made under the cap is correct (" + threw + " threw)");
        eq([...s], [1, 2, 3], k + " the set is intact");
    }
});

__kitS.section("an interrupt inside a long live for-of ends a catch-all loop", () => {
    for (const mode of ["bitset", "roaring"]) {
        const t0 = Date.now();
        const i = Exec(args()[0], ["--test-hooks", "--timeout-ms", "300", SELF, "--child", mode], { timeoutMs: 20000 });
        eq(i.code !== 0 && !i.timedOut && /interrupt/i.test(i.stderr + i.stdout), true, mode + " child ends: rc " + i.code + " after " + (Date.now() - t0) + " ms");
    }
});

__kitS.end();
if (fails === 0) print("test_structures_bits_cursor: all " + n + " checks passed");
else throw new Error("test_structures_bits_cursor: " + fails + " of " + n + " failed");
}
