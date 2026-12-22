// covers: contract dyna:encoding.putUvarint -- varint, JSON5, canonical JSON, JSONPath, detection and QR under hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer, hostileProxy, detachedView, guarded } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-worst-case-putUvarint");

t.test("varints: truncated, overlong and overflowing input", (a) => {
    for (const fn of ["uvarint", "varint"]) {
        for (const b of [[], [0x80], [0xff, 0xff], Array(11).fill(0xff), [...Array(10).fill(0x80), 1]]) returnsOrThrowsError(a, () => E[fn](new Uint8Array(b)), fn + " " + b.length);
        for (const bad of nonByteSources()) if (typeof bad !== "string") a.throws(() => E[fn](bad), TypeError, fn + " " + typeof bad);
    }
    for (const fn of ["uvarintAt", "varintAt"]) {
        a.eq(E[fn](new Uint8Array([0x80, 0x80]), 0), 0, "truncated returns 0 " + fn);
        a.throws(() => E[fn](new Uint8Array(Array(11).fill(0xff)), 0), RangeError, "overflow " + fn);
        for (const off of [-1, 1.5, 100]) returnsOrThrowsError(a, () => E[fn](new Uint8Array(4), off), fn + " offset " + off);
    }
    for (const v of [-1, -1n, 1.5, NaN, Infinity, 1n << 64n, "5", null]) a.throws(() => E.putUvarint(v), undefined, "putUvarint " + String(v));
    for (const v of [1n << 63n, -(1n << 63n) - 1n, 1.5, NaN, "5"]) a.throws(() => E.putVarint(v), undefined, "putVarint " + String(v));
});

await t.run();
