// covers: contract dyna:hash.blake2s dyna:hash.blake2sHex -- hostile input and limits
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { detached, lengthHook } from "./digest_cases.js";

const t = suite("hash-blake2s-worst-case");
await detached(t, [H.blake2s, H.blake2sHex]);
lengthHook(t, H.blake2s);
t.test("keys of 0..32 bytes, longer ones and unknown option keys refused", (a) => {
    for (let k = 0; k <= 70; k++) {
        const key = new Uint8Array(k).fill(1);
        if (k <= 32) a.eq(H.blake2s("x", { key }).length, 32, "key " + k);
        else a.throws(() => H.blake2s("x", { key }), undefined, "key " + k);
    }
    a.eq(H.blake2sHex("x", { key: "" }), H.blake2sHex("x"), "empty key is unkeyed");
    a.throws(() => H.blake2s("x", { bogus: 1 }), TypeError);
});
await t.run();
