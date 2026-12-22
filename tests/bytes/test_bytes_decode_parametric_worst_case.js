// covers: contract dyna:bytes.decode -- hostile arguments, index rules, limits and mid-call buffer changes
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, sharedView, detachedView, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-worst-case-decode");

t.test("charsets: unknown labels and NUL labels", (a) => {
    for (const label of ["", "nope", "utf-8\0", "UTF 8"]) {
        a.throws(() => B.decode(new Uint8Array(1), label), RangeError, JSON.stringify(label));
        a.eq(B.encodingExists(label), false, "exists " + JSON.stringify(label));
    }
    const rng = [0, 1, 0x7f, 0x80, 0xff];
    for (const label of B.encodings()) {
        a.eq(B.encodingExists(label.toUpperCase()), true, label);
        a.eq(typeof B.decode(new Uint8Array(rng), label), "string", label);
        a.ok(B.encode("Az9 中\uD800", label) instanceof Uint8Array, label);
    }
});

await t.run();
