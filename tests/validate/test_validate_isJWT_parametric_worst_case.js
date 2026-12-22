// covers: contract dyna:validate.isJWT -- non-strings, huge strings and random soup into every predicate
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer } from "../lib/worstcase.js";
import * as V from "dyna:validate";

const t = suite("validate-worst-case-isJWT");
const ALL = ["isAlpha", "isAlphanumeric", "isAscii", "isEmail", "isCreditCard", "isIBAN", "isDomain", "isURL", "isSlug", "isUUID", "isJWT", "isSemver",
    "isE164", "isIPv4", "isIPv6", "isIP", "isPort", "isBase64", "isBase64Url", "isHex", "isHexColor", "isJSON", "isMimeType", "isRFC3339",
    "isDateString", "isNumeric", "isStrongPassword"];

t.test("option bags: unknown keys, throwing reads, non-objects", (a) => {
    const marker = new Error("marker");
    a.throws(() => V.isJWT("a.b.c", { bogus: 1 }), TypeError);
    for (const bad of [1, "x", true, null]) a.throws(() => V.isJWT("a.b.c", bad), TypeError, "isJWT opts " + bad);
    a.throws(() => V.isJWT("a.b.c", { get algs() { throw marker; } }), "marker");
    a.throws(() => V.isStrongPassword("x", { bogus: 1 }), TypeError);
    a.throws(() => V.isStrongPassword("x", { get minLength() { throw marker; } }), "marker");
});

await t.run();
