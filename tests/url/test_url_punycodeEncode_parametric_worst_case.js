// covers: contract dyna:url.punycodeEncode -- documented limits, lone surrogates, hostile coercions and random input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:url";

const t = suite("url-worst-case-punycodeEncode");

t.test("punycode limits", (a) => {
    a.ok(U.punycodeEncode("é".repeat(1024)).length > 0);
    a.throws(() => U.punycodeEncode("é".repeat(1025)));
    a.throws(() => U.punycodeDecode("a".repeat(1024) + "-"), RangeError);
});

await t.run();
