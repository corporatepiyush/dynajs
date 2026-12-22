// covers: contract dyna:hash.xxh3_64 -- relations the contract states
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";

const t = suite("hash-xxh3-64-parametric");
const INPUTS = () => inputs("hash/relations", sanScale(400, 80), (rng, i) => ({ raw: rng.bytes(i % 300), seed: rng.int(2 ** 31) }));
t.test("sixteen hex digits, the bigint and byte forms agree, offset independent", (a) => {
    for (const { raw, seed } of INPUTS()) {
        const x = H.xxh3_64(raw, seed);
        a.match(x, /^[0-9a-f]{16}$/);
        a.eq(H.xxh3_64(raw, seed, { as: "bigint" }), BigInt("0x" + x));
        a.eq(H.xxh3_64(raw, seed, { as: "bytes" }).slice().reverse().toHex(), x);
        const shifted = new Uint8Array(raw.length + 3);
        shifted.set(raw, 3);
        a.eq(H.xxh3_64(shifted.subarray(3), seed), x);
    }
});
await t.run();
