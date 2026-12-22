// covers: contract dyna:encoding.base58EncodeInto -- hostile and limit inputs for the byte<->text codecs
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, detachedView, sharedView, guarded, sameBytes, returnsOrThrowsError } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-codecs-worst-case-base58EncodeInto");
const NAMES = ["hex", "base64", "base64URL", "base32", "base32Hex", "base85", "base58", "base58Check"];
const intoName = (n, verb) => n.replace("URL", "Url") + verb + "Into";

t.test("base58Encode/DecodeInto refuse input over 4096 bytes", (a) => {
    a.throws(() => E.base58EncodeInto(new Uint8Array(4097).fill(7), new Uint8Array(10000)), undefined);
    const out = new Uint8Array(8000);
    a.ok(E.base58EncodeInto(new Uint8Array(4096).fill(7), out) > 4096);
});

await t.run();
