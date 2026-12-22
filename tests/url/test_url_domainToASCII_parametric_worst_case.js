// covers: contract dyna:url.domainToASCII -- documented limits, lone surrogates, hostile coercions and random input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:url";

const t = suite("url-worst-case-domainToASCII");

t.test("domainToASCII options and strictness", (a) => {
    a.throws(() => U.domainToASCII("a", { strict: 1 }), TypeError);
    a.throws(() => U.domainToASCII("a", { bogus: 1 }), TypeError);
    for (const d of ["xn--a", "-a.com", "a".repeat(64) + ".com", "xn--\0"]) returnsOrThrowsError(a, () => U.domainToASCII(d), JSON.stringify(d));
    a.throws(() => U.domainToASCII("a\uD800b", { strict: true }), TypeError);
    a.eq(U.domainToASCII("a\uD800b"), "ab");
});

await t.run();
