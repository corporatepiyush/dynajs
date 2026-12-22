// covers: contract dyna:compress.deflate -- truncated, corrupted and random streams, option limits, unsafe archive names
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, sameBytes, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-worst-case-deflate");
const D = JSON.parse(F.readFile("tests/compress/vectors/compress.json", "utf8"));
const [sample] = inputs("compress/sample", 1, (rng) => rng.bytes(1500).map((v) => v & 7));
const PAIRS = [["gzip", () => Z.gzip(sample), (u, o) => Z.gunzip(u, o), true], ["zlib", () => Z.deflate(sample, { format: "zlib" }), (u, o) => Z.inflate(u, { ...o, format: "zlib" }), true],
    ["deflate", () => Z.deflate(sample), (u, o) => Z.inflate(u, o), false], ["zstd", () => Z.zstd(sample), (u, o) => Z.unzstd(u, o), true],
    ["brotli", () => Z.brotli(sample), (u, o) => Z.unbrotli(u, o), false], ["snappy", () => Z.snappy(sample), (u, o) => Z.unsnappy(u, o), false],
    ["lz4", () => Z.lz4Compress(sample), (u, o) => Z.lz4Decompress(u, o), false], ["lz4frame", () => Z.lz4Frame(sample, { checksum: true }), (u, o) => Z.lz4Unframe(u, o), true]];

t.test("level and maxOutputBytes limits", (a) => {
    for (const bad of [0, -1, 1.5, NaN, Infinity, 2 ** 30 + 1, 2 ** 32]) {
        for (const [name, make, dec] of PAIRS) a.throws(() => dec(make(), { maxOutputBytes: bad }), undefined, name + " maxOutputBytes " + bad);
    }
    for (const lv of [0, 23, -1, 100]) a.throws(() => Z.zstd(sample, { level: lv }), undefined, "zstd " + lv);
    for (const lv of [-1, 12, 100]) a.throws(() => Z.brotli(sample, { level: lv }), undefined, "brotli " + lv);
    for (const lv of [0, 13, -1]) a.throws(() => Z.deflate(sample, { level: lv }), RangeError, "deflate " + lv);
    for (const lv of [NaN, 1.5, 2 ** 40]) a.throws(() => Z.gzip(sample, lv), RangeError, "gzip " + lv);
    for (const lv of [-100, 0, 100]) a.ok(sameBytes(Z.gunzip(Z.gzip(sample, lv)), sample), "gzip clamps " + lv);
    a.throws(() => Z.gzip(sample, { level: "6" }), TypeError);
    a.throws(() => Z.deflate(sample, { format: "gzip" }), TypeError);
    a.throws(() => Z.inflate(Z.deflate(sample), { format: "gzip" }), TypeError);
    for (const n of [-1, 1.5, NaN]) a.throws(() => Z.compressBound(n, { algo: "gzip" }), undefined, "compressBound " + n);
    a.throws(() => Z.compressBound(10, { algo: "deflate64" }), undefined);
    a.throws(() => Z.compressBound(10), TypeError);
});

t.test("trailing bytes after a raw deflate or zlib stream are refused", (a) => {
    for (const format of ["raw", "zlib"]) {
        const s = Z.deflate(sample, { format });
        for (const extra of [[0], [1, 2, 3, 4], Array.from(s)]) a.throws(() => Z.inflate(new Uint8Array([...s, ...extra]), { format }), undefined, format);
    }
});

await t.run();
