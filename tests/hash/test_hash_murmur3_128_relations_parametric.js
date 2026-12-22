// covers: contract dyna:hash.murmur3_128 dyna:hash.murmur3_128Hex -- relations the contract states
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";

const t = suite("hash-murmur3-128-parametric");
const INPUTS = () => inputs("hash/relations", sanScale(400, 80), (rng, i) => ({ raw: rng.bytes(i % 300), seed: rng.int(2 ** 31) }));
t.test("sixteen bytes, the same as the hex form, offset independent, and the seed matters", (a) => {
    for (const { raw, seed } of INPUTS()) {
        const m = H.murmur3_128(raw, seed);
        a.eq(m.length, 16);
        a.eq(m.toHex(), H.murmur3_128Hex(raw, seed));
        a.ok(raw.length === 0 || m.toHex() !== H.murmur3_128Hex(raw, (seed ^ 1) >>> 0), "seed must matter");
        const shifted = new Uint8Array(raw.length + 3);
        shifted.set(raw, 3);
        a.eq(H.murmur3_128Hex(shifted.subarray(3), seed), m.toHex());
        a.eq(H.murmur3_128Hex(shifted.subarray(3), seed), H.murmur3_128Hex(raw.slice(), seed));
    }
});
await t.run();
