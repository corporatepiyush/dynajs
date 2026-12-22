// covers: contract dyna:encoding.base64URLDecode -- hostile and limit inputs for the byte<->text codecs
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, detachedView, sharedView, guarded, sameBytes, returnsOrThrowsError } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-codecs-worst-case-base64URLDecode");
const NAMES = ["hex", "base64", "base64URL", "base32", "base32Hex", "base85", "base58", "base58Check"];
const intoName = (n, verb) => n.replace("URL", "Url") + verb + "Into";

t.test("base64url of length 4k+1 is a SyntaxError", (a) => {
    for (let k = 0; k < 200; k++) a.throws(() => E.base64URLDecode("A".repeat(4 * k + 1)), SyntaxError, "k=" + k);
});

await t.run();
