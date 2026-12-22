// covers: contract dyna:compress.Dictionary -- decoding node:zlib streams, round-trips of every codec and level, Compressor, Dictionary, tar and zip
import { inputs as saved } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-vectors-parametric-Dictionary");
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

t.test("Dictionary: random vocabularies over random text round-trip", (a) => {
    const list = saved("compress/dictionary_vocab", sanScale(150, 40), (rng) => {
        const A = "abcde é中\0";
        const word = () => Array.from({ length: 1 + rng.int(12) }, () => A[rng.int(A.length)]).join("");
        const phrases = [...new Set(Array.from({ length: 1 + rng.int(200) }, word))];
        let text = "";
        for (let k = rng.int(200); k > 0; k--) text += rng.bool() ? rng.pick(phrases) : word();
        return { phrases, text, bin: rng.bytes(rng.int(600)) };
    });
    for (const [i, { phrases, text, bin }] of list.entries()) {
        const d = new Z.Dictionary(phrases);
        a.eq(d.size, phrases.length);
        a.eq(d.id, new Z.Dictionary(phrases).id, "stable id");
        const u = new TextEncoder().encode(text);
        a.ok(sameBytes(d.decompress(d.compress(u)), u), "text " + i);
        a.ok(sameBytes(d.decompress(d.compress(bin)), bin), "binary " + i);
        d.close();
    }
});

await t.run();
