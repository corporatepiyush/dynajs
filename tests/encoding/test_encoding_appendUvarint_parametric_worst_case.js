// covers: contract dyna:encoding.appendUvarint -- varint, JSON5, canonical JSON, JSONPath, detection and QR under hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer, hostileProxy, detachedView, guarded } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-worst-case-appendUvarint");

t.test("appendUvarint writes nothing when the buffer is too small and never outside it", (a) => {
    for (let len = 0; len < 12; len++) for (let off = 0; off <= len + 1; off++) for (const v of [0, 127, 128, 2 ** 32, (1n << 64n) - 1n]) {
        const g = guarded(len);
        const before = Array.from(g.view);
        try { E.appendUvarint(g.view, v, off); } catch (e) { a.ok(e instanceof RangeError || e instanceof TypeError, e.message); a.deep(Array.from(g.view), before, "untouched"); }
        a.ok(g.intact(), "guards " + len + " " + off);
    }
    returnsOrThrowsError(a, () => E.appendUvarint(detachedView(), 1), "detached");
});

await t.run();
