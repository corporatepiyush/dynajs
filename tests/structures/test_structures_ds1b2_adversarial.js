// timeout: 300
// flags: --test-hooks
// covers: dyna:structures.BitSet dyna:structures.RoaringBitmap
// Rule 18 for the BitSet/RoaringBitmap batch API: sources that throw part way (nothing committed), hostile valueOf/
// getters/Proxies that run before the receiver is read, wrong receivers, limit edges 0/max/max+1 (2^30 bits, 2^32
// values), NUL and non-numbers, detached destinations, forged records at the decoder caps (BitSet 2^24 words; a bit at
// 2^30-1 round trips), legacy BitSet records, GC mid-iteration (live cursors), and a --timeout-ms interrupt inside a source.
import { sections as __kitSections } from "../lib/kit.js";
import { BitSet, RoaringBitmap, UnionFind } from "dyna:structures";
import { CRC32C } from "dyna:hash";
import { Exec, args } from "dyna:sys";
const __kitS = __kitSections("test_structures_ds1b2_adversarial", { chain: true });
const SELF = "tests/structures/test_structures_ds1b2_adversarial.js";
const spin = () => { let i = 0; for (;;) i++; };
if (args().includes("--child")) {
    const which = args()[args().indexOf("--child") + 1];
    const src = [1, 2, 3];
    Object.defineProperty(src, 1, { get() { spin(); } });
    const b = new BitSet(), r = new RoaringBitmap();
    for (;;) { try { which === "bitset" ? b.setMany(src) : r.addMany(src); } catch (e) {} }
}

let n = 0, fails = 0;
const J = (x) => JSON.stringify(x, (k, v) => ArrayBuffer.isView(v) ? Array.from(v) : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}

const targets = () => {
    const b = BitSet.from([1, 2, 70]), r = RoaringBitmap.from([1, 2, 70000]);
    return [
        ["bitset.setMany", b, (s) => b.setMany(s), () => b.toArray()],
        ["bitset.clearMany", b, (s) => b.clearMany(s), () => b.toArray()],
        ["roar.addMany", r, (s) => r.addMany(s), () => Array.from(r.toArray())],
        ["roar.removeMany", r, (s) => r.removeMany(s), () => Array.from(r.toArray())],
    ];
};

__kitS.section("a batch that cannot complete commits nothing", () => {
    for (const [name, , call, snap] of targets()) {
        const before = snap(), good = [5, 2, 9];
        const untouched = (m) => eq(snap(), before, name + " unchanged after " + m);
        function* gen() { yield good[0]; throw new EvalError("gen"); }
        throws(() => call(gen()), EvalError, name + " generator throw");
        throws(() => call(new Proxy(good.slice(), { get(t, k) { if (k === "1") throw new URIError("trap"); return Reflect.get(t, k); } })), URIError, name + " proxy throw");
        const g = good.slice();
        Object.defineProperty(g, 1, { get() { throw new SyntaxError("getter"); } });
        throws(() => call(g), SyntaxError, name + " array getter");
        throws(() => call(5), TypeError, name + " a number is not a source");
        throws(() => call([1, "2"]), TypeError, name + " a string element");
        throws(() => call(["\0"]), TypeError, name + " a NUL string element");
        throws(() => call(new BigInt64Array(2)), TypeError, name + " BigInt array");
        for (const bad of [-1, 1.5, NaN, 4294967296, Infinity]) { throws(() => call([3, bad]), RangeError, name + " value " + bad); untouched("bad value " + bad); }
        untouched("source failures");
    }
    const b = BitSet.from([4]);
    throws(() => b.setMany([7, 1 << 30]), RangeError, "setMany 2^30");
    throws(() => BitSet.from([1 << 30]), RangeError, "from 2^30");
    eq(b.toArray(), [4], "nothing set before the bad index");
    eq(b.setMany([(1 << 30) - 1]).get((1 << 30) - 1), true, "2^30-1 is the last bit");
    eq(b.clearMany([4294967295, (1 << 30) - 1]).toArray(), [4], "clearMany accepts any u32");
    eq(b.getMany([4294967295, 4, 0]), [0, 1, 0], "getMany past the size is 0");
    eq(RoaringBitmap.from([4294967295, 0]).toArray(), [0, 4294967295], "the 0 and 2^32-1 edges");
    eq([new BitSet().setMany([]).count, new RoaringBitmap().removeMany([]), new RoaringBitmap().hasMany([]).length], [0, 0, 0], "empty batches");
});

__kitS.section("user code runs before the receiver is read", () => {
    const b = BitSet.from([1, 2, 3]);
    const src = [9, 10];
    Object.defineProperty(src, 0, { get() { b.clearAll(); return 9; } });
    b.setMany(src);
    eq(b.toArray(), [9, 10], "getter cleared the set, then the batch applied");
    const cached = new BitSet(0, { cache: true }).set(1).set(2);
    const cs = [1, 3];
    Object.defineProperty(cs, 0, { get() { cached.set(50); return 1; } });
    cached.setMany(cs);
    eq([cached.count, cached.toArray()], [4, [1, 2, 3, 50]], "count cache stays exact through a reentrant set");
    const r = RoaringBitmap.from([1, 2]);
    const rs = [0];
    Object.defineProperty(rs, 0, { get() { r.add(77); return 77; } });
    eq(r.removeMany(rs), 1, "a getter that adds what the batch removes");
    const dest = new Uint32Array(3);
    eq(r.copyInto(dest, { valueOf() { r.add(0); return 0; } }), 3, "start coerced first");
    eq(Array.from(dest), [0, 1, 2], "copy sees the add");
    const gone = new Uint32Array(new ArrayBuffer(12));
    throws(() => r.copyInto(gone, { valueOf() { gone.buffer.transfer(); return 0; } }), TypeError, "start detaches dest");
    throws(() => b.copyInto([0, 0]), TypeError, "a plain array is not a destination");
    throws(() => b.copyInto(new BigInt64Array(1)), TypeError, "BigInt destination");
    throws(() => b.copyInto(new Uint32Array(1), -1), RangeError, "negative start");
    eq([b.copyInto(new Uint32Array(0)), r.copyInto(new Uint32Array(4), 99)], [0, 0], "zero length / start past the end");
    const clamp = new Uint8ClampedArray(2);
    RoaringBitmap.from([300, 70000]).copyInto(clamp);
    eq(Array.from(clamp), [255, 255], "typed conversion clamps");
    const i8 = new Int8Array(2);
    BitSet.from([200, 255]).copyInto(i8);
    eq(Array.from(i8), [-56, -1], "typed conversion wraps");
});

__kitS.section("wrong receivers and non-constructors", () => {
    for (const C of [BitSet, RoaringBitmap]) {
        const p = C.prototype;
        for (const name of Object.getOwnPropertyNames(p)) {
            if (name === "constructor") continue;
            const d = Object.getOwnPropertyDescriptor(p, name), fn = d.get ?? d.value;
            if (typeof fn !== "function" || name === "serialize" || name === "save") continue;
            for (const recv of [{}, null, new UnionFind(2), C === BitSet ? new RoaringBitmap() : new BitSet()])
                throws(() => fn.call(recv, [0], [0]), Error, C.name + "." + name + " on a wrong receiver");
        }
        throws(() => C.from.call(undefined, 5), TypeError, C.name + ".from(5)");
    }
});

const u16 = (v) => [v & 255, v >>> 8 & 255];
const u32 = (v) => [...u16(v & 65535), ...u16(v >>> 16)];
function record(tid, payload) {
    const body = [0x44, 0x59, 0x4e, 0x53, ...u16(1), ...u16(tid), ...u32(0), ...u32(payload.length), ...u32(0), ...payload];
    return new Uint8Array([...body, ...u32(CRC32C(new Uint8Array(body)) >>> 0)]);
}

__kitS.section("BitSet records at the caps, legacy records, lazy allocation", () => {
    const last = new BitSet().set((1 << 28) - 1), rec = last.serialize();
    const back = BitSet.deserialize(rec);
    eq([back.toArray(), back.equals(last), rec.length < 10000], [[(1 << 28) - 1], true, true], "a bit at 2^28-1 round trips as a chunked record (4096 chunks)");
    const big = new BitSet().set(1 << 28), brec = big.serialize();
    eq([brec.length < 20000, BitSet.deserialize(brec).equals(big)], [true, true], "past 2^22 used words the chunked record stays small and round trips");
    const hint = new BitSet(2 ** 30).serialize();
    eq([hint.length < 64, BitSet.deserialize(hint).count], [true, 0], "an empty 2^30-bit hint writes no words and round trips");
    const empties = (words) => record(1, [...u32(0xFFFFFFFF), ...u32(words), ...u32(Math.ceil(words / 1024)), ...new Array(Math.ceil(words / 1024)).fill(0)]);
    const lazy = BitSet.deserialize(empties(1 << 22));
    eq([lazy.count, lazy.bytes], [0, 16], "2^22 declared words, all empty: nothing allocated");
    throws(() => BitSet.deserialize(empties((1 << 22) + 1)), Error, "a chunked record past 2^22 words is refused (amplification cap)");
    throws(() => BitSet.deserialize(record(1, [...u32(0xFFFFFFFF), ...u32(2048), ...u32(3), 0, 0, 0])), Error, "chunk count must match the words");
    const legacy = BitSet.deserialize(record(1, [...u32(2), ...u32(0b1010), ...u32(0), ...u32(0), ...u32(1 << 31)]));
    eq(legacy.toArray(), [1, 3, 127], "a legacy raw record still loads");
    throws(() => BitSet.deserialize(record(1, [...u32(3), ...u32(1), ...u32(0)])), Error, "a short legacy record is refused");
    const run = record(1, [...u32(0xFFFFFFFF), ...u32(2), ...u32(1), 3, ...u16(1), ...u16(120), ...u16(7)]);
    eq(BitSet.deserialize(run).toArray(), [120, 121, 122, 123, 124, 125, 126, 127], "a forged run chunk ends at its word count");
    throws(() => BitSet.deserialize(record(1, [...u32(0xFFFFFFFF), ...u32(2), ...u32(1), 3, ...u16(1), ...u16(120), ...u16(8)])), Error, "a run past the chunk is refused");
});

__kitS.section("RoaringBitmap records accept only canonical containers", () => {
    const ct = (key, type, card, data) => [...u16(key), type, ...u32(card), ...data];
    const arr = (vals) => vals.flatMap(u16);
    const ok = RoaringBitmap.deserialize(record(33, [...u32(2), ...ct(1, 1, 2, arr([3, 9])), ...ct(5, 3, 65536, [])]));
    eq([ok.size, ok.has(65536 + 9), ok.has(5 * 65536 + 777)], [65538, true, true], "array + full");
    for (const [m, payload] of [
        ["keys out of order", [...u32(2), ...ct(5, 1, 1, arr([1])), ...ct(1, 1, 1, arr([1]))]],
        ["duplicate key", [...u32(2), ...ct(1, 1, 1, arr([1])), ...ct(1, 1, 1, arr([2]))]],
        ["unsorted array", [...u32(1), ...ct(0, 1, 2, arr([9, 3]))]],
        ["empty array", [...u32(1), ...ct(0, 1, 0, [])]],
        ["array of 4097", [...u32(1), ...ct(0, 1, 4097, arr(Array.from({ length: 4097 }, (_, i) => i)))]],
        ["full with a wrong card", [...u32(1), ...ct(0, 3, 65535, [])]],
        ["unknown type", [...u32(1), ...ct(0, 9, 1, [])]],
        ["count past the bytes", [...u32(65537)]],
    ]) throws(() => RoaringBitmap.deserialize(record(33, payload)), Error, m);
    const words = new Array(8192).fill(0); words[0] = 1;
    throws(() => RoaringBitmap.deserialize(record(33, [...u32(1), ...ct(0, 2, 4097, words)])), Error, "bitmap popcount differs from its card");
});

__kitS.section("GC while live cursors are open", () => {
    for (let round = 0; round < 20; round++) {
        const b = BitSet.from([1, 5, 9, 200]), r = RoaringBitmap.from([7, 70000, 140000]);
        const it = b.entries(), ir = r.rvalues();
        it.next(); ir.next();
        b.clearAll(); r.clear();
        gc();
        eq([it.next().value, [...it].length, [...ir]], [undefined, 0, []], "a cleared set ends its live cursors, through gc");
    }
});

__kitS.section("an interrupt inside a batch source ends a catch-all loop", () => {
    for (const mode of ["bitset", "roaring"]) {
        const t0 = Date.now();
        const i = Exec(args()[0], ["--test-hooks", "--timeout-ms", "300", SELF, "--child", mode], { timeoutMs: 20000 });
        eq(i.code !== 0 && !i.timedOut && /interrupt/i.test(i.stderr + i.stdout), true, mode + " child ends: rc " + i.code + " after " + (Date.now() - t0) + " ms");
    }
});

__kitS.end();
if (fails === 0) print("test_structures_ds1b2_adversarial: all " + n + " checks passed");
else throw new Error("test_structures_ds1b2_adversarial: " + fails + " of " + n + " failed");
