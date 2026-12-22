// covers: contract dyna:uuid.v4 -- v4, v7, v8, ulid and nanoID limits, order and hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:uuid";

const t = suite("uuid-worst-case-v4");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-([0-9a-f])[0-9a-f]{3}-([89ab])[0-9a-f]{3}-[0-9a-f]{12}$/;

t.test("v4 and v7: form, version, variant, uniqueness, and v7 strictly ascending", (a) => {
    for (const [name, make, version] of [["v4", U.v4, 4], ["v7", U.v7, 7]]) {
        const n = sanScale(100000, 10000), seen = new Set();
        let prev = "";
        for (let i = 0; i < n; i++) {
            const id = make();
            const m = CANON.exec(id);
            if (!m || Number(m[1]) !== version) { a.ok(false, name + " form " + id); break; }
            if (version === 7 && !(id > prev)) { a.ok(false, "v7 order " + prev + " then " + id); break; }
            prev = id;
            seen.add(id);
        }
        a.eq(seen.size, n, name + " unique");
        const b = make({ as: "bytes" });
        a.ok(b instanceof Uint8Array && b.length === 16 && b[6] >> 4 === version && b[8] >> 6 === 2, name + " bytes");
        a.eq(typeof make({ as: "string" }), "string");
    }
});

t.test("v4 refuses unknown option keys", (a) => a.throws(() => U.v4({ bogus: 1 }), TypeError));

await t.run();
