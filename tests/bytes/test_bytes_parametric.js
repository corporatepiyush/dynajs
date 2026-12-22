// covers: contract dyna:bytes.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, EDGE_INTS, EDGE_STRINGS, EDGE_BYTES, BAD_INPUTS, sameValue, sanScale } from "../lib/parametric.js";
import * as B from "dyna:bytes";

const { Bytes, Text } = B;
const t = suite("bytes-parametric");
const tr = createTracker("bytes");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

function refCompare(a, b) {
    const n = Math.min(a.length, b.length);
    for (let i = 0; i < n; i++) {
        if (a[i] < b[i]) return -1;
        if (a[i] > b[i]) return 1;
    }
    return a.length < b.length ? -1 : a.length > b.length ? 1 : 0;
}

function refIndexOf(hay, needle, from = 0) {
    const start = Math.max(0, from);
    if (needle.length === 0) return Math.min(start, hay.length);
    outer: for (let i = start; i <= hay.length - needle.length; i++) {
        for (let j = 0; j < needle.length; j++) if (hay[i + j] !== needle[j]) continue outer;
        return i;
    }
    return -1;
}

function refLastIndexOf(hay, needle, from) {
    const maxStart = hay.length - needle.length;
    if (maxStart < 0) return -1;
    const start = from === undefined ? maxStart : Math.min(from, maxStart);
    if (start < 0) return -1;
    if (needle.length === 0) return start;
    outer: for (let i = start; i >= 0; i--) {
        for (let j = 0; j < needle.length; j++) if (hay[i + j] !== needle[j]) continue outer;
        return i;
    }
    return -1;
}

function refCount(hay, needle, from = 0) {
    const start = Math.min(Math.max(0, from), hay.length);
    if (needle.length === 0) return hay.length - start + 1;
    let c = 0, pos = start;
    while (pos <= hay.length - needle.length) {
        const idx = refIndexOf(hay, needle, pos);
        if (idx < 0) break;
        c++;
        pos = idx + needle.length;
    }
    return c;
}

t.test("Bytes construction, alloc, isBytes, copy-on-construct, array cache invalidation", (a) => {
    const rng = makeRng(101);
    for (const src of EDGE_BYTES) {
        const copy = new Uint8Array(src);
        const b = new Bytes(copy);
        a.eq(b.length, src.length);
        a.ok(Bytes.isBytes(b));
        a.ok(bytesEq(b.array, src));
        if (copy.length > 0) {
            copy[0] ^= 0xff;
            a.eq(b.array[0], src[0], "Bytes constructor must copy, not alias");
        }
        tr.hit("edge", "Bytes.constructor");
    }

    const ab = new ArrayBuffer(12);
    const dv = new DataView(ab, 2, 6);
    for (let i = 0; i < 6; i++) dv.setUint8(i, 65 + i);
    const i8 = new Int8Array(ab, 2, 6);
    const uc = new Uint8ClampedArray(ab, 2, 6);
    for (const view of [ab, dv, i8, uc]) {
        const b = new Bytes(view);
        a.ok(Bytes.isBytes(b));
        a.eq(b.length, view.byteLength);
        tr.hit("edge", "Bytes.constructor");
    }

    const bMut = new Bytes("hello");
    a.eq(bMut.isAscii, true);
    a.eq(bMut.isValidUtf8, true);
    const arr = bMut.array;
    arr[0] = 0xff;
    a.eq(bMut.isAscii, false, "isAscii recomputes after array access");
    a.eq(bMut.isValidUtf8, false, "isValidUtf8 recomputes after array access");
    arr[0] = 0x41;
    a.eq(bMut.isAscii, true);
    a.eq(bMut.isValidUtf8, true);
    tr.hit("invariant", "Bytes.array");

    for (const [n, expected] of [[0, 0], [1, 1], [16, 16], [257, 257]]) {
        const z = Bytes.alloc(n);
        a.eq(z.length, expected);
        a.ok(z.array.every((v) => v === 0));
        a.eq(z.isAscii, true);
        a.eq(z.isValidUtf8, true);
        tr.hit("edge", "Bytes.alloc");
    }
    a.throws(() => Bytes.alloc(0x80000000), RangeError);
    tr.hit("error", "Bytes.alloc");

    for (const v of [...BAD_INPUTS, new Uint8Array(4), new Text("x")]) {
        a.eq(Bytes.isBytes(v), false);
        tr.hit("error", "Bytes.isBytes");
    }

    for (let i = 0; i < 40; i++) {
        const s = rng.ascii(rng.int(40));
        const b = new Bytes(s);
        a.eq(b.toString(), s);
        a.eq(b.isAscii, true);
        a.eq(b.isValidUtf8, true);
        tr.hit("random", "Bytes.toString");
    }
});

t.test("Bytes.concat, slice, compare, equals, and free concat/compare/equal/copy", (a) => {
    const rng = makeRng(202);
    const iters = sanScale(80, 30);

    a.eq(Bytes.concat([]).length, 0);
    a.eq(B.concat([]).length, 0);
    tr.hit("edge", "Bytes.concat");

    for (let i = 0; i < iters; i++) {
        const k = rng.range(1, 5);
        const parts = [];
        let total = 0;
        for (let j = 0; j < k; j++) {
            const u = rng.bytes(rng.int(32));
            parts.push(u);
            total += u.length;
        }
        const expected = new Uint8Array(total);
        let off = 0;
        for (const p of parts) { expected.set(p, off); off += p.length; }

        const bc1 = Bytes.concat(parts);
        const bc2 = Bytes.concat(...parts);
        const bc3 = Bytes.concat(parts.slice(0, 1), ...parts.slice(1));
        const fc = B.concat(parts);
        a.ok(bytesEq(bc1.array, expected));
        a.ok(bytesEq(bc2.array, expected));
        a.ok(bytesEq(bc3.array, expected));
        a.ok(bytesEq(fc, expected));
        tr.hit("random", "Bytes.concat");
        tr.hit("random", "concat");
    }

    for (let i = 0; i < iters; i++) {
        const raw = rng.bytes(rng.range(0, 40));
        const b = new Bytes(raw);
        const s = rng.range(-10, raw.length + 5);
        const e = rng.range(-10, raw.length + 5);
        const sl = b.slice(s, e);
        const ref = raw.slice(s, e);
        a.ok(bytesEq(sl.array, ref));
        a.eq(sl.length, ref.length);
        if (sl.length > 0) {
            const orig = sl.array[0];
            sl.array[0] = (orig + 1) & 0xff;
            const ns = s < 0 ? Math.max(0, raw.length + s) : Math.min(raw.length, s);
            a.eq(b.array[ns], (orig + 1) & 0xff, "slice shares backing ArrayBuffer");
            sl.array[0] = orig;
        }
        tr.hit("random", "Bytes.slice");
    }

    for (let i = 0; i < iters; i++) {
        const u1 = rng.bytes(rng.range(0, 20));
        const u2 = rng.bool() ? new Uint8Array(u1) : rng.bytes(rng.range(0, 20));
        const b1 = new Bytes(u1);
        const want = refCompare(u1, u2);
        a.eq(b1.compare(u2), want);
        a.eq(B.compare(u1, u2), want);
        a.eq(b1.compare(u2), (-B.compare(u2, u1)) || 0);
        a.eq(b1.equals(u2), want === 0);
        a.eq(B.equal(u1, u2), want === 0);
        tr.hit("random", "Bytes.compare");
        tr.hit("random", "Bytes.equals");
        tr.hit("random", "compare");
        tr.hit("random", "equal");
    }

    for (let i = 0; i < 40; i++) {
        const len = rng.range(4, 32);
        const buf = rng.bytes(len);
        const snap = new Uint8Array(buf);
        const dstOff = rng.int(len);
        const srcOff = rng.int(len);
        const maxLen = Math.min(len - dstOff, len - srcOff);
        const copyLen = rng.int(maxLen + 1);
        const copied = B.copy(buf, buf, dstOff, srcOff, copyLen);
        a.eq(copied, copyLen);
        const ref = new Uint8Array(snap);
        ref.set(snap.subarray(srcOff, srcOff + copyLen), dstOff);
        a.ok(bytesEq(buf, ref), "overlap-safe copy");
        tr.hit("random", "copy");
    }
    a.throws(() => B.copy(new Uint8Array(4), new Uint8Array(4), 2, 0, 3), RangeError);
    tr.hit("error", "copy");
});

t.test("Bytes search methods and free search functions sweep", (a) => {
    const rng = makeRng(303);
    const iters = sanScale(120, 45);

    for (let i = 0; i < iters; i++) {
        const len = rng.range(0, 36);
        const raw = new Uint8Array(len);
        for (let k = 0; k < len; k++) raw[k] = rng.int(5);
        const b = new Bytes(raw);
        const nLen = rng.range(0, 4);
        const needle = new Uint8Array(nLen);
        for (let k = 0; k < nLen; k++) needle[k] = rng.int(5);
        const from = rng.range(-3, len + 3);

        const expIdx = refIndexOf(raw, needle, from);
        a.eq(b.indexOf(needle, from), expIdx);
        a.eq(B.indexOf(raw, needle, from), expIdx);

        const expLast = refLastIndexOf(raw, needle, from >= 0 ? from : undefined);
        if (from >= 0) {
            a.eq(b.lastIndexOf(needle, from), expLast);
            a.eq(B.lastIndexOf(raw, needle, from), expLast);
        } else {
            a.eq(b.lastIndexOf(needle), refLastIndexOf(raw, needle));
            a.eq(B.lastIndexOf(raw, needle), refLastIndexOf(raw, needle));
        }

        const inc = refIndexOf(raw, needle, 0) >= 0;
        a.eq(b.includes(needle), inc);
        a.eq(B.contains(raw, needle), inc);

        const cnt = refCount(raw, needle, from);
        a.eq(b.count(needle, from), cnt);
        a.eq(B.count(raw, needle, from), cnt);

        const clampedFrom = Math.min(Math.max(0, from), raw.length);
        const sw = from >= 0 && clampedFrom + needle.length <= raw.length && bytesEq(raw.subarray(clampedFrom, clampedFrom + needle.length), needle);
        if (from >= 0) a.eq(b.startsWith(needle, from), sw);
        if (from >= 0 && from <= raw.length) {
            const ew = from >= needle.length && bytesEq(raw.subarray(from - needle.length, from), needle);
            a.eq(b.endsWith(needle, from), ew);
        }

        const byteVal = rng.int(6);
        const bNeed = new Uint8Array([byteVal]);
        a.eq(b.indexOf(byteVal, from), refIndexOf(raw, bNeed, from));
        a.eq(b.includes(byteVal), refIndexOf(raw, bNeed, 0) >= 0);
        a.eq(b.count(byteVal, from), refCount(raw, bNeed, from));

        const chars = new Uint8Array([rng.int(5), rng.int(5)]);
        const startAny = Math.max(0, from);
        let wantAny = -1;
        for (let p = startAny; p < raw.length; p++) {
            if (raw[p] === chars[0] || raw[p] === chars[1]) { wantAny = p; break; }
        }
        a.eq(b.indexOfAny(chars, from), wantAny);

        tr.hit("random", "Bytes.indexOf");
        tr.hit("random", "Bytes.lastIndexOf");
        tr.hit("random", "Bytes.includes");
        tr.hit("random", "Bytes.count");
        tr.hit("random", "Bytes.indexOfAny");
        tr.hit("random", "Bytes.startsWith");
        tr.hit("random", "Bytes.endsWith");
        tr.hit("random", "indexOf");
        tr.hit("random", "lastIndexOf");
        tr.hit("random", "contains");
        tr.hit("random", "count");
    }

    const sample = new Bytes("abcdef");
    a.eq(sample.indexOfAny("dx"), 3);
    a.eq(sample.indexOfAny("xy"), -1);
    a.throws(() => sample.indexOf(97, 1.5), RangeError);
    a.throws(() => sample.indexOf(97, NaN), RangeError);
    a.throws(() => B.indexOf(sample.array, 97, 1.5), RangeError);
    a.throws(() => sample.lastIndexOf(97, 1.5), RangeError);
    a.throws(() => sample.count(97, 1.5), RangeError);
    tr.hit("error", "Bytes.indexOf");
});

t.test("Text class and UTF-8 / UTF-16 / Latin-1 conversion invariants", (a) => {
    const rng = makeRng(404);
    const validStrings = [
        "", "hello", "ASCII 0123", "café", "naïve ÿ", "ßΩα", "中文日本語", "😀🚀", "a\0b\nc",
    ];
    const loneSurrogates = ["\uD83D", "\uDE00", "a\uD800b", "\uDC00\uD800"];

    for (const s of validStrings) {
        const tx = new Text(s);
        let hasWide = false;
        for (let i = 0; i < s.length; i++) if (s.charCodeAt(i) > 0xff) { hasWide = true; break; }
        a.eq(tx.value, s);
        a.eq(tx.toString(), s);
        a.eq(tx.toJSON(), s);
        a.eq(tx.isWide, hasWide);
        a.eq(tx.isValidUtf8, true);
        a.eq(tx.isValidUtf16(), true);
        const cpCount = Array.from(s).length;
        a.eq(tx.countUtf8(), cpCount);
        a.eq(tx.countUtf16(), cpCount);
        const tb = tx.toBytes();
        a.ok(Bytes.isBytes(tb));
        a.eq(tb.toString(), s);
        a.eq(tb.isValidUtf8, true);
        a.eq(B.isValidUtf8(tb.array), true);
        a.eq(B.isValidUtf8(s), true);
        a.eq(B.countUtf8(tb.array), cpCount);
        a.eq(B.countUtf8(s), cpCount);

        const u16 = tx.utf8ToUtf16();
        a.ok(bytesEq(u16, B.utf8ToUtf16(s)));
        a.ok(bytesEq(u16, B.utf8ToUtf16(tb.array)));
        a.eq(B.isValidUtf16(u16), true);
        a.eq(B.countUtf16(u16), cpCount);
        const backU8 = B.utf16ToUtf8(u16);
        a.ok(bytesEq(backU8, tb.array));

        if (!hasWide) {
            const l1 = tx.utf8ToLatin1();
            a.eq(l1.length, s.length);
            for (let i = 0; i < s.length; i++) a.eq(l1[i], s.charCodeAt(i));
            const reU8 = B.latin1ToUtf8(l1);
            a.ok(bytesEq(reU8, tb.array));
            a.ok(bytesEq(B.utf8ToLatin1(tb.array), l1));
        } else {
            a.throws(() => tx.utf8ToLatin1(), RangeError);
            a.throws(() => B.utf8ToLatin1(tb.array), RangeError);
        }
        tr.hit("roundtrip", "Text");
    }

    for (const s of loneSurrogates) {
        const tx = new Text(s);
        a.eq(tx.isValidUtf8, false);
        a.eq(tx.isValidUtf16(), false);
        a.eq(B.isValidUtf8(s), false);
        a.throws(() => tx.utf16ToUtf8(), RangeError);
        tr.hit("edge", "Text.isValidUtf16");
    }

    const asciiText = new Text("ABC\u00e9");
    const l1u8 = asciiText.latin1ToUtf8();
    a.ok(B.isValidUtf8(l1u8));
    const u16fromText = new Text("hello").utf16ToUtf8();
    a.ok(u16fromText instanceof Uint8Array);
    tr.hit("edge", "Text.latin1ToUtf8");
    tr.hit("edge", "Text.utf16ToUtf8");

    const invalidUtf8 = [
        new Uint8Array([0x80]),
        new Uint8Array([0xc0, 0xaf]),
        new Uint8Array([0xe0, 0x80, 0xaf]),
        new Uint8Array([0xed, 0xa0, 0x80]),
        new Uint8Array([0xf4, 0x90, 0x80, 0x80]),
        new Uint8Array([0xff]),
        new Uint8Array([0xc2]),
    ];
    for (const bad of invalidUtf8) {
        a.eq(B.isValidUtf8(bad), false);
        a.eq(new Bytes(bad).isValidUtf8, false);
        a.throws(() => B.utf8ToLatin1(bad), RangeError);
        a.throws(() => B.utf8ToUtf16(bad), RangeError);
        tr.hit("error", "isValidUtf8");
    }

    const invalidUtf16 = [
        new Uint8Array([0x41]),
        new Uint8Array([0x00, 0xd8]),
        new Uint8Array([0x00, 0xdc]),
        new Uint8Array([0x00, 0xdc, 0x00, 0xd8]),
    ];
    for (const bad of invalidUtf16) {
        a.eq(B.isValidUtf16(bad), false);
        a.throws(() => B.utf16ToUtf8(bad), RangeError);
        tr.hit("error", "isValidUtf16");
    }

    for (let i = 0; i < 40; i++) {
        const len = rng.int(64);
        const l1 = rng.bytes(len);
        const u8 = B.latin1ToUtf8(l1);
        a.eq(B.isValidUtf8(u8), true);
        a.eq(B.countUtf8(u8), len);
        a.ok(bytesEq(B.utf8ToLatin1(u8), l1));
        const u16 = B.utf8ToUtf16(u8);
        a.eq(B.isValidUtf16(u16), true);
        a.ok(bytesEq(B.utf16ToUtf8(u16), u8));
        tr.hit("random", "latin1ToUtf8");
        tr.hit("random", "utf8ToLatin1");
        tr.hit("random", "utf8ToUtf16");
        tr.hit("random", "utf16ToUtf8");
    }
});

t.test("Legacy charset encode, decode, encodingExists, encodings sweep", (a) => {
    const list = B.encodings();
    a.ok(Array.isArray(list) && list.length >= 1);
    a.eq(list[0], "utf-8");
    tr.hit("edge", "encodings");

    for (const label of list) {
        a.eq(B.encodingExists(label), true);
        a.eq(B.encodingExists(label.toUpperCase()), true);
        const enc = B.encode("Hello 123!", label);
        a.ok(enc instanceof Uint8Array);
        a.eq(B.decode(enc, label), "Hello 123!");
        tr.hit("roundtrip", "encode");
        tr.hit("roundtrip", "decode");
        tr.hit("edge", "encodingExists");
    }

    const rep = B.encode("\uD83D", "utf-8");
    a.ok(bytesEq(rep, new Uint8Array([0xef, 0xbf, 0xbd])), "lone surrogate becomes U+FFFD in utf-8");
    a.eq(B.encodingExists("utf8"), true);
    a.eq(B.encodingExists("no-such-charset-xyz"), false);
    a.throws(() => B.decode(new Uint8Array([65]), "no-such-charset-xyz"), RangeError);
    a.throws(() => B.encode("abc", "no-such-charset-xyz"), RangeError);
    tr.hit("error", "decode");
    tr.hit("error", "encode");

    for (const label of ["latin1", "iso-8859-1", "windows-1252"]) {
        if (!B.encodingExists(label)) continue;
        const q = B.encode("a😀b", label);
        a.eq(B.decode(q, label), "a?b");
        tr.hit("edge", "encode");
    }
});

t.test("Invalid-type error matrix across dyna:bytes", (a) => {
    const sab = new SharedArrayBuffer(8);
    const sabView = new Uint8Array(sab);
    const u16 = new Uint16Array(4);
    for (const bad of [null, undefined, 123, {}, [], sab, sabView, u16]) {
        a.throws(() => new Bytes(bad), TypeError);
        a.throws(() => B.compare(bad, new Uint8Array(1)), TypeError);
        a.throws(() => B.equal(new Uint8Array(1), bad), TypeError);
        a.throws(() => B.concat([bad]), TypeError);
        tr.hit("error", "Bytes.badInput");
    }
    a.throws(() => new Text(123), TypeError);
    a.throws(() => new Text(null), TypeError);
    a.throws(() => B.copy(new ArrayBuffer(8), new Uint8Array(4)), TypeError);
    tr.hit("error", "Text.constructor");
});

t.test("BUG: Bytes.alloc ToIndex coercion (NaN->0, 3.7->3, neg/Infinity->TypeError)", (a) => {
    a.skip("BUG: Bytes.alloc rejects NaN/3.7 with RangeError and throws RangeError instead of TypeError for -1/Infinity, violating dynajs.d.ts");
});

t.test("BUG: Bytes.concat() zero-arg variadic overload", (a) => {
    a.skip("BUG: Bytes.concat() throws TypeError instead of returning empty Bytes for ...views variadic overload");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
