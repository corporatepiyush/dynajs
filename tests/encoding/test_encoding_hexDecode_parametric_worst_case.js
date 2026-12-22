// covers: contract dyna:encoding.hexDecode -- hostile and limit inputs for the byte<->text codecs
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, detachedView, sharedView, guarded, sameBytes, returnsOrThrowsError } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-codecs-worst-case-hexDecode");
const NAMES = ["hex", "base64", "base64URL", "base32", "base32Hex", "base85", "base58", "base58Check"];
const intoName = (n, verb) => n.replace("URL", "Url") + verb + "Into";

t.test("hex: odd length and every non-hex code unit at every position is a SyntaxError", (a) => {
    for (let len = 1; len < 64; len += 2) a.throws(() => E.hexDecode("a".repeat(len)), SyntaxError);
    const good = "00112233445566778899aabbccddeeffAABBCCDDEEFF0011".repeat(2);
    const bad = ["g", "G", " ", "\n", "\0", "-", "+", "x", "/", ":", "@", "`", "é", "０", "\uD800"];
    for (let i = 0; i < good.length; i += sanScale(1, 5)) for (const c of bad) {
        const s = good.slice(0, i) + c + good.slice(i + 1);
        a.throws(() => E.hexDecode(s), SyntaxError, "pos " + i + " " + JSON.stringify(c));
    }
});

await t.run();
