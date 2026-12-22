// covers: contract dyna:encoding.hexEncodeInto -- hostile and limit inputs for the byte<->text codecs
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, detachedView, sharedView, guarded, sameBytes, returnsOrThrowsError } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-codecs-worst-case-hexEncodeInto");
const NAMES = ["hex", "base64", "base64URL", "base32", "base32Hex", "base85", "base58", "base58Check"];
const intoName = (n, verb) => n.replace("URL", "Url") + verb + "Into";

t.test("hexEncodeInto refuses overlapping source and destination at every shift", (a) => {
    for (let shift = 0; shift < 16; shift++) {
        const buf = new Uint8Array(64);
        a.throws(() => E.hexEncodeInto(buf.subarray(shift, shift + 8), buf.subarray(0, 40)), undefined, "shift " + shift);
    }
});

await t.run();
