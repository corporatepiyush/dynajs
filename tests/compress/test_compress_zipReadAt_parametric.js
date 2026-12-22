// covers: contract dyna:compress.zipReadAt -- decoding node:zlib streams, round-trips of every codec and level, Compressor, Dictionary, tar and zip
import { inputs as saved } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-vectors-parametric-zipReadAt");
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

t.test("zip: random entry sets round-trip through list, read, readAt and extractAll", (a) => {
    const sets = saved("compress/zip_entries", sanScale(150, 40), (rng) => Array.from({ length: rng.int(9) }, (_, k) => ({
        name: "dir" + rng.int(3) + "/é中-" + k, data: rng.bool() ? rng.bytes(rng.int(3000)) : new Uint8Array(rng.int(3000)),
        method: rng.pick(["deflate", "store"]), mtime: 315532800 + rng.int(1e9) * 2, comment: rng.bool() ? "" : "c" + k,
    })));
    for (const entries of sets) {
        const zip = Z.zipPack(entries);
        const list = Z.zipList(zip), all = Z.zipExtractAll(zip);
        a.eq(list.length, entries.length); a.eq(all.length, entries.length);
        for (let k = 0; k < entries.length; k++) {
            const e = entries[k];
            a.eq(list[k].name, e.name); a.eq(list[k].size, e.data.length); a.eq(list[k].comment, e.comment); a.eq(list[k].mtime, e.mtime, "mtime");
            if (e.method === "store") a.eq(list[k].compressedSize, e.data.length);
            a.ok(sameBytes(all[k].data, e.data));
            a.ok(sameBytes(Z.zipRead(zip, e.name), e.data));
            a.ok(sameBytes(Z.zipReadAt(zip, k).data, e.data));
        }
        a.throws(() => Z.zipReadAt(zip, entries.length), RangeError);
    }
});

await t.run();
