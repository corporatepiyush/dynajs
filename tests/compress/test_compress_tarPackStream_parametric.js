// covers: contract dyna:compress.tarPackStream -- decoding node:zlib streams, round-trips of every codec and level, Compressor, Dictionary, tar and zip
import { inputs as saved } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-vectors-parametric-tarPackStream");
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

t.test("tar streams: pack then unpack in arbitrary chunk sizes", async (a) => {
    const sets = saved("compress/tar_streams", sanScale(40, 12), (rng, i) => ({
        entries: Array.from({ length: 1 + rng.int(6) }, (_, k) => ({ name: "f" + k, data: rng.bytes(rng.int(5000)) })),
        chunks: Array.from({ length: 64 }, () => 1 + rng.int(i % 4 === 0 ? 7 : 2000)), read: Array.from({ length: 6 }, () => rng.bool()),
    }));
    for (const { entries, chunks, read } of sets) {
        const whole = new Uint8Array(await new Response(Z.tarPackStream(entries)).arrayBuffer());
        let at = 0, turn = 0;
        const src = new ReadableStream({ pull(c) { if (at >= whole.length) return c.close(); const n = chunks[turn++ % chunks.length]; c.enqueue(whole.slice(at, at + n)); at += n; } });
        let k = 0;
        for await (const e of Z.tarUnpackStream(src)) {
            a.eq(e.name, entries[k].name);
            if (read[k]) a.ok(sameBytes(await e.bytes(), entries[k].data), "body " + k);
            k++;
        }
        a.eq(k, entries.length);
    }
});

await t.run();
