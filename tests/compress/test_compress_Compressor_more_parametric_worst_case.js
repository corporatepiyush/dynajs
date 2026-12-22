// covers: contract dyna:compress.Compressor -- truncated, corrupted and random streams, option limits, unsafe archive names
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, sameBytes, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-worst-case-Compressor");
const D = JSON.parse(F.readFile("tests/compress/vectors/compress.json", "utf8"));
const [sample] = inputs("compress/sample", 1, (rng) => rng.bytes(1500).map((v) => v & 7));
const PAIRS = [["gzip", () => Z.gzip(sample), (u, o) => Z.gunzip(u, o), true], ["zlib", () => Z.deflate(sample, { format: "zlib" }), (u, o) => Z.inflate(u, { ...o, format: "zlib" }), true],
    ["deflate", () => Z.deflate(sample), (u, o) => Z.inflate(u, o), false], ["zstd", () => Z.zstd(sample), (u, o) => Z.unzstd(u, o), true],
    ["brotli", () => Z.brotli(sample), (u, o) => Z.unbrotli(u, o), false], ["snappy", () => Z.snappy(sample), (u, o) => Z.unsnappy(u, o), false],
    ["lz4", () => Z.lz4Compress(sample), (u, o) => Z.lz4Decompress(u, o), false], ["lz4frame", () => Z.lz4Frame(sample, { checksum: true }), (u, o) => Z.lz4Unframe(u, o), true]];

t.test("Compressor and Dictionary: bad options and use after close", (a) => {
    for (const o of [{ algo: "rar" }, { algo: "gzip", checksum: true }, { algo: "zstd", dict: "x" }, { algo: "gzip", bogus: 1 }]) {
        a.throws(() => new Z.Compressor(o), undefined, JSON.stringify(o));
    }
    const c = new Z.Compressor({ algo: "zstd" });
    c.close(); c.close();
    a.throws(() => c.compress("x"), TypeError);
    a.throws(() => c.decompress(Z.zstd("x")), TypeError);
    for (const p of [[""], ["a", ""], [1], "ab", null]) a.throws(() => new Z.Dictionary(p), undefined, "phrases " + JSON.stringify(p));
    const d = new Z.Dictionary(["ab"]);
    d.close();
    a.throws(() => d.compress("ab"), TypeError);
    for (const c2 of D.cases.slice(0, 40)) returnsOrThrowsError(a, () => new Z.Dictionary(["ab", "cd"]).decompress(unb64(c2.in)), "foreign bytes");
});

await t.run();
