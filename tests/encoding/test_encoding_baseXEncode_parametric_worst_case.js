// covers: contract dyna:encoding.baseXEncode -- hostile and limit inputs for the byte<->text codecs
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, detachedView, sharedView, guarded, sameBytes, returnsOrThrowsError } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-codecs-worst-case-baseXEncode");
const NAMES = ["hex", "base64", "base64URL", "base32", "base32Hex", "base85", "base58", "base58Check"];
const intoName = (n, verb) => n.replace("URL", "Url") + verb + "Into";

t.test("baseX alphabet limits: fewer than 2, over 255, duplicate symbols", (a) => {
    for (const A of ["", "a", "aa", "abca", "0123456789".repeat(2), Array.from({ length: 256 }, (_, i) => String.fromCodePoint(0x100 + i)).join("")]) {
        a.throws(() => E.baseXEncode("x", A), undefined, "encode alphabet of " + A.length);
        a.throws(() => E.baseXDecode("x", A), undefined, "decode alphabet of " + A.length);
    }
    for (const bad of nonStrings()) a.throws(() => E.baseXEncode("x", bad), TypeError);
    a.throws(() => E.baseXDecode("012z", "012"), SyntaxError);
});

await t.run();
