// covers: contract dyna:hash.cdcChunks -- every digest and checksum against saved vectors, one-shot, streamed and through every input container
import "./data_hash.js";
import { load } from "../lib/memory.js";
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-vectors-parametric-cdcChunks");
const V = load("hash/hash");
const step = sanScale(1, 4);
const cases = V.cases.filter((_, i) => i % step === 0 || i >= V.cases.length - 2);
const hex = (u) => u.toHex();

const FIXED = ["md5", "sha1", "sha224", "sha256", "sha384", "sha512", "sha3_224", "sha3_256", "sha3_384", "sha3_512", "keccak256"];
const STREAM = [...FIXED.map((n) => [n, n, undefined]), ["shake128", "shake128", "xlen"], ["shake256", "shake256", "xlen"],
    ["blake3", "blake3", "xlen"], ["blake2b", "blake2b", "b2len"], ["blake2s", "blake2s", "b2slen"]];

t.test("cdcChunks: ends ascend to the length, sizes respect min/max, and are stable", (a) => {
    const list = inputs("hash/cdc_bounds", sanScale(120, 25), (rng) => ({ raw: rng.bytes(rng.int(1 << (6 + rng.int(12)))), shift: rng.int(6), factor: 2 + rng.int(6) }));
    for (const { raw, shift, factor } of list) {
        const avg = 1 << (8 + shift), min = Math.max(64, avg >> 2), max = avg * factor;
        const ends = H.cdcChunks(raw, { min, avg, max });
        a.ok(ends instanceof Uint32Array);
        let prev = 0, ok = true;
        for (let k = 0; k < ends.length; k++) {
            const size = ends[k] - prev;
            if (size <= 0 || size > max || (k < ends.length - 1 && size < min)) ok = false;
            prev = ends[k];
        }
        a.ok(ok, "chunk bounds min " + min + " avg " + avg + " max " + max + " len " + raw.length);
        a.eq(prev, raw.length, "last end is the length");
        a.ok(sameBytes(H.cdcChunks(raw, { min, avg, max }), ends));
    }
});

t.test("cdcChunks: an insertion near the front leaves later boundaries in place", (a) => {
    const list = inputs("hash/cdc_insertions", sanScale(20, 5), (rng) => ({ raw: rng.bytes(200000), cut: 1000 + rng.int(3000), extra: rng.bytes(1 + rng.int(40)) }));
    for (const { raw, cut, extra } of list) {
        const ins = extra.length;
        const edited = new Uint8Array(raw.length + ins);
        edited.set(raw.subarray(0, cut)); edited.set(extra, cut); edited.set(raw.subarray(cut), cut + ins);
        const before = new Set(Array.from(H.cdcChunks(raw), (e) => e + ins));
        const after = H.cdcChunks(edited);
        const tail = Array.from(after).filter((e) => e > raw.length / 2);
        a.ok(tail.length > 0 && tail.every((e) => before.has(e)), "tail boundaries moved, insert " + ins + " at " + cut);
    }
});

await t.run();
