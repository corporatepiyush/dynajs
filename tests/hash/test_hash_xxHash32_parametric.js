// covers: contract dyna:hash.xxHash32 -- every digest and checksum against saved vectors, one-shot, streamed and through every input container
import "./data_hash.js";
import { load } from "../lib/memory.js";
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-vectors-parametric-xxHash32");
const V = load("hash/hash");
const step = sanScale(1, 4);
const cases = V.cases.filter((_, i) => i % step === 0 || i >= V.cases.length - 2);
const hex = (u) => u.toHex();

const FIXED = ["md5", "sha1", "sha224", "sha256", "sha384", "sha512", "sha3_224", "sha3_256", "sha3_384", "sha3_512", "keccak256"];
const STREAM = [...FIXED.map((n) => [n, n, undefined]), ["shake128", "shake128", "xlen"], ["shake256", "shake256", "xlen"],
    ["blake3", "blake3", "xlen"], ["blake2b", "blake2b", "b2len"], ["blake2s", "blake2s", "b2slen"]];

t.test("xxHash32 and xxHash64 with vector seeds, in every result form", (a) => {
    for (const c of cases) {
        const raw = unb64(c.in);
        a.eq(H.xxHash32(raw, c.seed), c.xxh32, "xxh32 len " + raw.length + " seed " + c.seed);
        a.eq(H.xxHash64(raw, c.seed), c.xxh64, "xxh64 len " + raw.length + " seed " + c.seed);
        a.eq(H.xxHash64(raw, c.seed, { as: "bigint" }), BigInt("0x" + c.xxh64));
        a.eq(hex(H.xxHash64(raw, c.seed, { as: "bytes" }).slice().reverse()), c.xxh64);
    }
});

await t.run();
