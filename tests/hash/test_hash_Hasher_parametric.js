// covers: contract dyna:hash.Hasher -- every digest and checksum against saved vectors, one-shot, streamed and through every input container
import "./data_hash.js";
import { load } from "../lib/memory.js";
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-vectors-parametric-Hasher");
const V = load("hash/hash");
const step = sanScale(1, 4);
const cases = V.cases.filter((_, i) => i % step === 0 || i >= V.cases.length - 2);
const hex = (u) => u.toHex();

const FIXED = ["md5", "sha1", "sha224", "sha256", "sha384", "sha512", "sha3_224", "sha3_256", "sha3_384", "sha3_512", "keccak256"];
const STREAM = [...FIXED.map((n) => [n, n, undefined]), ["shake128", "shake128", "xlen"], ["shake256", "shake256", "xlen"],
    ["blake3", "blake3", "xlen"], ["blake2b", "blake2b", "b2len"], ["blake2s", "blake2s", "b2slen"]];

for (const [alg, key, lenKey] of STREAM) {
    t.test("Hasher " + alg + ": any split of the input gives the vector digest", (a) => {
        const splits = words("hash/stream_splits_" + alg.length, cases.length, 8);
        for (const [i, c] of cases.entries()) {
            const raw = unb64(c.in), want = c[key];
            const h = new H.Hasher(alg, lenKey ? { length: c[lenKey] } : undefined);
            a.eq(h.algorithm, alg);
            a.eq(h.digestSize, want.length / 2, "digestSize");
            const max = raw.length > 4096 ? 3000 : 1 + (splits[i][0] % 200);
            let turn = 1;
            for (let o = 0; o < raw.length;) {
                const w = splits[i][1 + (turn % 7)], n = (w + turn++ * 2654435761) % (max + 1);
                a.ok(h.update(raw.subarray(o, o + n)) === h);
                o += n;
            }
            a.eq(h.digestHex(), want, "split len " + raw.length);
            a.eq(hex(h.digest()), want, "digest again");
            const out = new Uint8Array(h.digestSize + 5).fill(0xa5);
            a.eq(h.digestInto(out), h.digestSize);
            a.eq(hex(out.subarray(0, h.digestSize)), want);
            a.ok(out.subarray(h.digestSize).every((v) => v === 0xa5), "digestInto wrote past digestSize");
            h.reset();
            a.eq(h.update(raw).digestHex(), want, "after reset");
            h.close();
        }
    });
}

t.test("Hasher split at every byte position around the block boundaries", (a) => {
    const raw = inputs("hash/block_boundaries", 1, (rng) => rng.bytes(300))[0].subarray(0, sanScale(300, 150));
    for (const [alg] of STREAM) {
        const whole = new H.Hasher(alg).update(raw).digestHex();
        for (let cut = 0; cut <= raw.length; cut++) {
            a.eq(new H.Hasher(alg).update(raw.subarray(0, cut)).update(raw.subarray(cut)).digestHex(), whole, alg + " cut " + cut);
        }
    }
});

await t.run();
