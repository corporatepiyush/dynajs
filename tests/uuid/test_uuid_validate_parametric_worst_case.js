// covers: contract dyna:uuid.validate -- v4, v7, v8, ulid and nanoID limits, order and hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:uuid";

const t = suite("uuid-worst-case-validate");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-([0-9a-f])[0-9a-f]{3}-([89ab])[0-9a-f]{3}-[0-9a-f]{12}$/;

t.test("malformed text is refused by every string function; validate answers false", (a) => {
    const good = "123e4567-e89b-42d3-a456-426614174000";
    const BAD = ["", "1", good.slice(1), good + "0", good.replace("-", "_"), good.replace("1", "g"), " " + good, good + " ", good + "\0", good.slice(0, 35) + "é", "0".repeat(100000)];
    for (const s of BAD) {
        a.eq(U.validate(s), false, JSON.stringify(s).slice(0, 60));
        for (const f of ["parse", "version", "variant", "bytes"]) a.throws(() => U[f](s), undefined, f + " " + JSON.stringify(s).slice(0, 60));
        a.throws(() => U.compare(s, good), undefined, "compare");
    }
    for (const v of nonStrings()) a.eq(U.validate(v), false, "validate " + typeof v);
    for (const n of [0, 15, 17]) a.throws(() => U.fromBytes(new Uint8Array(n)), undefined, "fromBytes " + n);
    a.eq(U.validate(U.NIL), true);
    a.eq(U.validate(U.MAX), true);
});

await t.run();
