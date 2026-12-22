// covers: dyna:serialize.msgPackDecode
import { suite } from "../lib/kit.js";
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-msg-pack-decode-hostile-worst-case");

t.test("non-byte input is a TypeError", (a) => {
    for (const bad of [...nonByteSources(), sharedView(), "abc"]) a.throws(() => S.msgPackDecode(bad), TypeError, typeof bad);
});
const CASES = load("serialize/serialize").cases;

t.test("every strict prefix of a value, and a trailing byte, are refused", (a) => {
    for (const [i, c] of CASES.entries()) {
        const b = unb64(c.mp);
        if (i % sanScale(5, 40) || b.length > 400) continue;
        for (let n = 0; n < b.length; n++) a.throws(() => S.msgPackDecode(b.subarray(0, n)), undefined, "prefix " + n + " of " + i);
        a.throws(() => S.msgPackDecode(new Uint8Array([...b, 0])), undefined, "trailing byte " + i);
    }
});

t.test("mutated and random bytes return or throw an Error", (a) => {
    const list = inputs("serialize/mutants_mp", sanScale(20000, 3000), (rng, i) => (i % 2 ? rng.bytes(1 + rng.int(40)) : [rng.u32(), Array.from({ length: rng.range(1, 3) }, () => [rng.u32(), rng.u32() & 255])]));
    for (const [i, c] of list.entries()) {
        let b = c;
        if (i % 2 === 0) {
            b = unb64(CASES[c[0] % CASES.length].mp).slice(0, 2000);
            for (const [at, v] of c[1]) b[at % b.length] = v;
        }
        returnsOrThrowsError(a, () => S.msgPackDecode(b, { bigint: i % 3 === 0 }), "#" + i);
    }
});

await t.run();
