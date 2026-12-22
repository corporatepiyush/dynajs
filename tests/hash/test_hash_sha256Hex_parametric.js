// covers: contract dyna:hash.sha256Hex -- every digest and checksum against saved vectors, one-shot, streamed and through every input container
import "./data_hash.js";
import { load } from "../lib/memory.js";
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-vectors-parametric-sha256Hex");
const V = load("hash/hash");
const step = sanScale(1, 4);
const cases = V.cases.filter((_, i) => i % step === 0 || i >= V.cases.length - 2);
const hex = (u) => u.toHex();

const FIXED = ["md5", "sha1", "sha224", "sha256", "sha384", "sha512", "sha3_224", "sha3_256", "sha3_384", "sha3_512", "keccak256"];
const STREAM = [...FIXED.map((n) => [n, n, undefined]), ["shake128", "shake128", "xlen"], ["shake256", "shake256", "xlen"],
    ["blake3", "blake3", "xlen"], ["blake2b", "blake2b", "b2len"], ["blake2s", "blake2s", "b2slen"]];

t.test("every input container and offset hashes to the same value", (a) => {
    for (const c of cases.filter((_, i) => i % 9 === 0)) {
        const raw = unb64(c.in);
        for (let off = 0; off < 9; off++) {
            const buf = new Uint8Array(raw.length + off + 5).fill(0xee);
            buf.set(raw, off);
            for (const view of [buf.subarray(off, off + raw.length), new DataView(buf.buffer, off, raw.length), new Int8Array(buf.buffer, off, raw.length)]) {
                a.eq(H.sha256Hex(view), c.sha256);
                a.eq(H.crc32(view), c.crc32);
                a.eq(H.crc32c(view), c.crc32c);
                a.eq(H.blake3Hex(view, c.xlen), c.blake3);
                a.eq(H.xxHash32(view, c.seed), c.xxh32);
            }
        }
        a.eq(H.sha256Hex(raw.slice().buffer), c.sha256, "ArrayBuffer");
    }
});

await t.run();
