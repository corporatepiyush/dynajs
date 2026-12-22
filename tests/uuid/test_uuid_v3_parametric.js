// covers: contract dyna:uuid.v3 -- name-based ids, parsing and byte forms against saved vectors
import "./data_uuid.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as U from "dyna:uuid";

const t = suite("uuid-vectors-parametric-v3");
const D = load("uuid/uuid");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("v3 and v5 with the namespace as text or bytes", (a) => {
    for (const c of cases) {
        const name = unb64(c.name), raw = unb64(c.raw);
        for (const ns of [c.ns, c.ns.toUpperCase(), raw]) {
            a.eq(U.v3(ns, name), c.v3, "v3 name length " + name.length);
            a.eq(U.v5(ns, name), c.v5, "v5 name length " + name.length);
        }
    }
});

await t.run();
