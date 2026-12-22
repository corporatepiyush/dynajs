// covers: contract dyna:hash.blake2b dyna:hash.blake2bHex -- hostile input and limits
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached, lengthHook } from "./digest_cases.js";

const t = suite("hash-blake2b-worst-case");
await detached(t, [H.blake2b, H.blake2bHex]);
lengthHook(t, H.blake2b);
t.test("keys of 0..64 bytes, longer ones and unknown option keys refused", (a) => {
    for (let k = 0; k <= 70; k++) {
        const key = new Uint8Array(k).fill(1);
        if (k <= 64) a.eq(H.blake2b("x", { key }).length, 64, "key " + k);
        else a.throws(() => H.blake2b("x", { key }), undefined, "key " + k);
    }
    a.eq(H.blake2bHex("x", { key: "" }), H.blake2bHex("x"), "empty key is unkeyed");
    a.throws(() => H.blake2b("x", { bogus: 1 }), TypeError);
});
await t.run();
