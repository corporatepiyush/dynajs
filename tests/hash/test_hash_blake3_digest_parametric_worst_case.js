// covers: contract dyna:hash.blake3 dyna:hash.blake3Hex -- hostile input and limits
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached, lengthHook } from "./digest_cases.js";

const t = suite("hash-blake3-worst-case");
await detached(t, [H.blake3, H.blake3Hex]);
lengthHook(t, H.blake3);
t.test("the key is exactly 32 bytes and unknown option keys are a TypeError", (a) => {
    for (let k = 0; k <= 70; k++) if (k !== 32) a.throws(() => H.blake3("x", { key: new Uint8Array(k).fill(1) }), undefined, "key " + k);
    a.throws(() => H.blake3("x", { bogus: 1 }), TypeError);
});
await t.run();
