// covers: contract dyna:bytes.Bytes -- hostile arguments, index rules, limits and mid-call buffer changes
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, sharedView, detachedView, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-worst-case-Bytes");

t.test("wrong input types are a TypeError", (a) => {
    for (const bad of [...nonByteSources(), sharedView()]) {
        if (typeof bad === "string") continue;
        a.throws(() => new B.Bytes(bad), TypeError, "Bytes " + typeof bad);
        for (const fn of ["compare", "equal", "indexOf", "lastIndexOf", "contains", "count"]) a.throws(() => B[fn](bad, new Uint8Array(1)), TypeError, fn);
        a.throws(() => B.concat([bad]), TypeError, "concat");
    }
    for (const bad of nonStrings()) a.throws(() => new B.Text(bad), TypeError, "Text " + typeof bad);
});

t.test("index arguments must be integers", (a) => {
    const h = new B.Bytes("abcabc");
    for (const i of [0.5, -1.5, NaN, Infinity, -Infinity]) {
        for (const m of ["indexOf", "lastIndexOf", "count", "indexOfAny", "startsWith"]) a.throws(() => h[m](new Uint8Array([97]), i), RangeError, m + " " + i);
        a.throws(() => B.indexOf(h.array, 97, i), RangeError, "free indexOf " + i);
    }
    for (const n of [256, -1, 1.5, NaN]) a.throws(() => h.indexOf(n), RangeError, "needle byte " + n);
    for (let i = -20; i < 0; i++) a.eq(h.indexOf(97, i), 0, "negative clamps " + i);
});

t.test("alloc limits", (a) => {
    for (const n of [-1, -(2 ** 32), Infinity, -Infinity]) a.throws(() => B.Bytes.alloc(n), RangeError, "alloc " + n);
    for (const n of [2 ** 31, 2 ** 32, 2 ** 53]) a.throws(() => B.Bytes.alloc(n), RangeError, "alloc " + n);
});

t.test("alloc(NaN) is refused", (a) => {
    a.throws(() => B.Bytes.alloc(NaN), RangeError);
});

t.test("alloc refuses a fraction and propagates a throwing coercion", (a) => {
    a.throws(() => B.Bytes.alloc(3.7), RangeError);
    // a number is required: an object is not asked to convert itself
    a.throws(() => B.Bytes.alloc(throwingCoercer(new Error("marker"))), TypeError);
});

t.test("detach, resize and transfer from a coercion hook", (a) => {
    for (const m of ["indexOf", "lastIndexOf", "count", "indexOfAny", "startsWith"]) {
        for (const kind of ["shrink", "transfer"]) {
            const data = new Uint8Array(new ArrayBuffer(4096, { maxByteLength: 8192 })).fill(97);
            const evil = { valueOf() { if (kind === "shrink") data.buffer.resize(1); else data.buffer.transfer(); return 0; } };
            returnsOrThrowsError(a, () => B[m]?.(data, 97, evil) ?? new B.Bytes(data)[m](new Uint8Array([97]), evil), m + " " + kind);
        }
    }
    returnsOrThrowsError(a, () => B.indexOf(detachedView(), 97), "detached");
});

t.test("the Bytes owns a copy: later writes to the source are invisible", (a) => {
    const src = new Uint8Array([97, 98, 99]);
    const h = new B.Bytes(src);
    src.fill(255);
    a.eq(h.toString(), "abc");
    a.eq(h.isAscii, true);
    const view = h.array;
    view[0] = 200;
    a.eq(h.isAscii, false, "writes through array are seen");
    a.eq(h.isValidUtf8, false);
});

t.test("periodic needles over large buffers count exactly", (a) => {
    const n = sanScale(4 << 20, 1 << 18);
    const hay = new B.Bytes(new Uint8Array(n).fill(97));
    for (const m of [1, 2, 7, 16, 17, 33, 1000]) {
        const needle = new Uint8Array(m).fill(97);
        a.eq(hay.count(needle), Math.floor(n / m), "count " + m);
        needle[m - 1] = 98;
        a.eq(hay.indexOf(needle), -1);
        needle[m - 1] = 97; needle[0] = 98;
        a.eq(hay.lastIndexOf(needle), -1);
    }
});

await t.run();
