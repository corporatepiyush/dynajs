// covers: contract dyna:compress.tarPack -- decoding node:zlib streams, round-trips of every codec and level, Compressor, Dictionary, tar and zip
import { inputs as saved } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-vectors-parametric-tarPack");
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

t.test("tar: random entry sets round-trip names, data, mode and mtime", (a) => {
    const sets = saved("compress/tar_entries", sanScale(150, 40), (rng, i) => Array.from({ length: rng.int(8) }, (_, k) => {
        const name = "d".repeat(1 + rng.int(i % 9 === 0 ? 140 : 20)) + "/é" + k + (i % 11 === 0 ? "x".repeat(rng.int(85)) : "");
        return rng.int(5) === 0 ? { name, type: "directory", mode: 0o755, mtime: rng.int(2e9) }
            : { name, data: rng.bytes(rng.pick([0, 1, 511, 512, 513, 1024, rng.int(3000)])), mode: rng.int(0o7777 + 1), mtime: rng.int(2e9) };
    }));
    for (const entries of sets) {
        const tar = Z.tarPack(entries);
        a.eq(tar.length % 512, 0, "block aligned");
        const got = Z.tarExtract(tar);
        a.eq(got.length, entries.length);
        for (let k = 0; k < got.length; k++) {
            const e = entries[k], g = got[k];
            a.eq(g.name.replace(/\/$/, ""), e.name);
            a.eq(g.type, e.data ? "file" : "directory");
            a.eq(g.mode, e.mode); a.eq(g.mtime, e.mtime);
            if (e.data) a.ok(sameBytes(g.data, e.data), "data " + e.name);
        }
        a.deep(Z.tarList(tar).map((x) => [x.name, x.size]), got.map((x) => [x.name, x.size]));
    }
});

await t.run();
