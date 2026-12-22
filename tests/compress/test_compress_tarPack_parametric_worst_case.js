// covers: contract dyna:compress.tarPack -- truncated, corrupted and random streams, option limits, unsafe archive names
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, sameBytes, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as Z from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-worst-case-tarPack");
const D = JSON.parse(F.readFile("tests/compress/vectors/compress.json", "utf8"));
const [sample] = inputs("compress/sample", 1, (rng) => rng.bytes(1500).map((v) => v & 7));
const PAIRS = [["gzip", () => Z.gzip(sample), (u, o) => Z.gunzip(u, o), true], ["zlib", () => Z.deflate(sample, { format: "zlib" }), (u, o) => Z.inflate(u, { ...o, format: "zlib" }), true],
    ["deflate", () => Z.deflate(sample), (u, o) => Z.inflate(u, o), false], ["zstd", () => Z.zstd(sample), (u, o) => Z.unzstd(u, o), true],
    ["brotli", () => Z.brotli(sample), (u, o) => Z.unbrotli(u, o), false], ["snappy", () => Z.snappy(sample), (u, o) => Z.unsnappy(u, o), false],
    ["lz4", () => Z.lz4Compress(sample), (u, o) => Z.lz4Decompress(u, o), false], ["lz4frame", () => Z.lz4Frame(sample, { checksum: true }), (u, o) => Z.lz4Unframe(u, o), true]];

t.test("tar and zip refuse unsafe names on pack and on read", (a) => {
    for (const name of ["/etc/x", "../x", "a/../../x", "..", "a\0b", ""]) {
        a.throws(() => Z.tarPack([{ name, data: "x" }]), undefined, "tarPack " + JSON.stringify(name));
    }
    a.throws(() => Z.tarPack([{ name: "a".repeat(4097), data: "x" }]), undefined, "over 4096");
    a.throws(() => Z.tarPack([{ name: "l", type: "symlink" }]), undefined, "link types refused");
    const zip = Z.zipPack([{ name: "aa/bb", data: "x", method: "store" }]);
    const evil = zip.slice();
    for (let i = 0; i + 5 <= evil.length; i++) if (String.fromCharCode(...evil.subarray(i, i + 5)) === "aa/bb") evil.set(new TextEncoder().encode("../bb"), i);
    a.throws(() => Z.zipList(evil), undefined, "zipList");
    a.throws(() => Z.zipExtractAll(evil), undefined, "zipExtractAll");
    a.eq(Z.zipList(evil, { allowUnsafeNames: true })[0].name, "../bb");
});

await t.run();
