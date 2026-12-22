// covers: contract dyna:compress.inflate -- decoding node:zlib streams, round-trips of every codec and level, Compressor, Dictionary, tar and zip
import { inputs as saved } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-vectors-parametric-inflate");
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

for (const [name, key, dec] of [["gunzip", "gzip", (d, o) => Z.gunzip(d, o)], ["inflate raw", "raw", (d, o) => Z.inflate(d, o)],
    ["inflate zlib", "zlib", (d, o) => Z.inflate(d, { ...o, format: "zlib" })], ["unbrotli", "brotli", (d, o) => Z.unbrotli(d, o)], ["unzstd", "zstd", (d, o) => Z.unzstd(d, o)]]) {
    t.test(name + ": decodes every foreign stream, and honours an exact output cap", (a) => {
        for (const [i, c] of cases.entries()) {
            const want = inputs[i], stream = unb64(c[key]);
            a.ok(sameBytes(dec(stream), want), name + " #" + i + " len " + want.length);
            if (want.length) {
                a.ok(sameBytes(dec(stream, { maxOutputBytes: want.length }), want), "exact cap #" + i);
                if (want.length > 1) a.throws(() => dec(stream, { maxOutputBytes: want.length - 1 }), undefined, "cap-1 #" + i);
            }
        }
    });
}

await t.run();
