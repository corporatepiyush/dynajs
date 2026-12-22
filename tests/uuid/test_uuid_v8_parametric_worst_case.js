// covers: contract dyna:uuid.v8 -- v4, v7, v8, ulid and nanoID limits, order and hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:uuid";

const t = suite("uuid-worst-case-v8");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-([0-9a-f])[0-9a-f]{3}-([89ab])[0-9a-f]{3}-[0-9a-f]{12}$/;

t.test("v8 overwrites only the version nibble and variant bits; wrong length is a RangeError", (a) => {
    for (const fill of inputs("uuid/v8_fills", sanScale(3000, 500), (rng) => rng.bytes(16))) {
        const want = fill.slice();
        want[6] = (want[6] & 15) | 0x80;
        want[8] = (want[8] & 63) | 0x80;
        a.eq(U.v8({ fill }), U.fromBytes(want));
        a.eq(U.version(U.v8({ fill })), 8);
    }
    for (const n of [0, 15, 17, 32]) a.throws(() => U.v8({ fill: new Uint8Array(n) }), RangeError, "length " + n);
    for (const bad of nonByteSources()) if (typeof bad !== "string") a.throws(() => U.v8({ fill: bad }), TypeError, typeof bad);
});

await t.run();
