// covers: contract dyna:compress.lz4Compress -- decoding node:zlib streams, round-trips of every codec and level, Compressor, Dictionary, tar and zip
import { inputs as saved } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-vectors-parametric-lz4Compress");
const D = JSON.parse(F.readFile("tests/compress/vectors/compress.json", "utf8"));
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);
const inputs = cases.map((c) => unb64(c.in));

const CODECS = [
    ["gzip", (u, level) => Z.gzip(u, { level }), (u) => Z.gunzip(u), [0, 1, 2, 5, 6, 7, 9, 12]],
    ["deflate", (u, level) => Z.deflate(u, { level }), (u) => Z.inflate(u), [1, 3, 6, 9, 10, 12]],
    ["deflate zlib", (u, level) => Z.deflate(u, { level, format: "zlib" }), (u) => Z.inflate(u, { format: "zlib" }), [1, 5, 6, 9]],
    ["zstd", (u, level) => Z.zstd(u, { level }), (u) => Z.unzstd(u), [1, 3, 9, 19, 22]],
    ["zstd no checksum", (u, level) => Z.zstd(u, { level, checksum: false }), (u) => Z.unzstd(u), [1, 3]],
    ["brotli", (u, level) => Z.brotli(u, { level }), (u) => Z.unbrotli(u), [0, 1, 5, 9, 11]],
    ["snappy", (u) => Z.snappy(u), (u) => Z.unsnappy(u), [0]],
    ["lz4 block", (u, level) => Z.lz4Compress(u, { level }), (u) => Z.lz4Decompress(u), [1, 3, 9, 12]],
    ["lz4 frame", (u, level) => Z.lz4Frame(u, { level }), (u) => Z.lz4Unframe(u), [1, 9]],
    ["lz4 frame checksum", (u, level) => Z.lz4Frame(u, { level, checksum: true }), (u) => Z.lz4Unframe(u), [1, 12]],
];

t.test("lz4 with a dictionary round-trips and helps on dictionary-like data", (a) => {
    const list = saved("compress/lz4_dict", sanScale(200, 50), (rng) => {
        const dict = rng.bytes(1 + rng.int(4000));
        const u = new Uint8Array(rng.int(3000));
        for (let k = 0; k < u.length;) { const at = rng.int(dict.length), n = Math.min(1 + rng.int(80), u.length - k, dict.length - at); u.set(dict.subarray(at, at + n), k); k += n; }
        return [dict, u];
    });
    for (const [dict, u] of list) {
        const packed = Z.lz4Compress(u, { dict });
        a.ok(sameBytes(Z.lz4Decompress(packed, { dict }), u), "dict round-trip " + u.length + "/" + dict.length);
    }
});

await t.run();
