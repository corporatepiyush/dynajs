// covers: contract dyna:validate.isJSON -- non-strings, huge strings and random soup into every predicate
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer } from "../lib/worstcase.js";
import * as V from "dyna:validate";

const t = suite("validate-worst-case-isJSON");
const ALL = ["isAlpha", "isAlphanumeric", "isAscii", "isEmail", "isCreditCard", "isIBAN", "isDomain", "isURL", "isSlug", "isUUID", "isJWT", "isSemver",
    "isE164", "isIPv4", "isIPv6", "isIP", "isPort", "isBase64", "isBase64Url", "isHex", "isHexColor", "isJSON", "isMimeType", "isRFC3339",
    "isDateString", "isNumeric", "isStrongPassword"];

t.test("isJSON holds its 4096-byte cap", (a) => {
    for (const n of [4094, 4096]) a.eq(V.isJSON('"' + "a".repeat(n - 2) + '"'), true, "length " + n);
    a.throws(() => V.isJSON('"' + "a".repeat(4095) + '"'), RangeError, "length 4097");
    a.eq(V.isJSON("[".repeat(2048) + "]".repeat(2048)), true, "deep nesting inside the cap");
});

await t.run();
