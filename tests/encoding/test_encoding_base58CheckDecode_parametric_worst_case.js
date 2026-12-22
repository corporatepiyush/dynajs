// covers: contract dyna:encoding.base58CheckDecode -- hostile and limit inputs for the byte<->text codecs
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, detachedView, sharedView, guarded, sameBytes, returnsOrThrowsError } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-codecs-worst-case-base58CheckDecode");
const NAMES = ["hex", "base64", "base64URL", "base32", "base32Hex", "base85", "base58", "base58Check"];
const intoName = (n, verb) => n.replace("URL", "Url") + verb + "Into";

t.test("base58Check rejects every single-character substitution and every truncation", (a) => {
    const A = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    for (const { raw, sub } of inputs("encoding/base58check", sanScale(12, 4), (rng) => ({ raw: rng.bytes(rng.range(1, 30)), sub: Array.from({ length: 48 }, () => rng.int(57)) }))) {
        const text = E.base58CheckEncode(raw);
        for (let i = 0; i < text.length; i++) {
            const c = A[(A.indexOf(text[i]) + 1 + sub[i % sub.length]) % 58];
            a.throws(() => E.base58CheckDecode(text.slice(0, i) + c + text.slice(i + 1)), SyntaxError, "sub at " + i);
        }
        for (let n = 0; n < text.length; n++) a.throws(() => E.base58CheckDecode(text.slice(0, n)), SyntaxError, "cut to " + n);
    }
});

await t.run();
