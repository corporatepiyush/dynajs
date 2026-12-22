// covers: contract dyna:uuid.parse -- name-based ids, parsing and byte forms against saved vectors
import "./data_uuid.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as U from "dyna:uuid";

const t = suite("uuid-vectors-parametric-parse");
const D = load("uuid/uuid");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("parse, bytes, fromBytes, version, variant, validate, compare", (a) => {
    for (const [i, c] of cases.entries()) {
        const raw = unb64(c.raw);
        a.eq(U.parse(c.ns.toUpperCase()), c.ns);
        a.ok(sameBytes(U.bytes(c.ns), raw), c.ns);
        a.eq(U.fromBytes(raw), c.ns);
        a.eq(U.version(c.ns), c.version, "version " + c.ns);
        a.eq(U.variant(c.ns), c.variant, "variant " + c.ns);
        a.eq(U.validate(c.ns), true);
        const other = cases[(i + 1) % cases.length].ns;
        a.eq(U.compare(c.ns, other), c.ns < other ? -1 : c.ns > other ? 1 : 0, c.ns + " " + other);
        a.eq(U.compare(c.ns, c.ns.toUpperCase()), 0);
    }
});

await t.run();
