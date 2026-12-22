// covers: contract dyna:hash.cdcChunks -- hostile arguments, documented limits and lifetime of dyna:hash
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, detachedView, sharedView, throwingCoercer, hostileProxy, returnsOrThrowsError } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-worst-case-cdcChunks");
const ONESHOT = ["md5", "md5Hex", "sha1", "sha1Hex", "sha224", "sha224Hex", "sha256", "sha256Hex", "sha384", "sha384Hex", "sha512", "sha512Hex",
    "crc32", "crc32c", "adler32", "cdcChunks", "sha3_224", "sha3_224Hex", "sha3_256", "sha3_256Hex", "sha3_384", "sha3_384Hex", "sha3_512",
    "sha3_512Hex", "keccak256", "keccak256Hex", "shake128", "shake128Hex", "shake256", "shake256Hex", "blake3", "blake3Hex", "blake2b",
    "blake2bHex", "blake2s", "blake2sHex", "murmur3_128", "murmur3_128Hex", "xxHash32", "xxHash64", "xxh3_64"];

t.test("cdcChunks rejects or survives hostile size options", (a) => {
    const [data] = inputs("hash/cdc_hostile", 1, (rng) => rng.bytes(70000));
    for (const v of [0, 1, -1, 63, 2 ** 31, 2 ** 32, NaN, Infinity, 1.5]) for (const k of ["min", "avg", "max"]) {
        returnsOrThrowsError(a, () => H.cdcChunks(data, { [k]: v }), k + "=" + v);
    }
    a.throws(() => H.cdcChunks(data, { avg: 5000 }), undefined, "avg must be a power of two");
    a.eq(H.cdcChunks("").length, 0, "no data, no chunks");
});

await t.run();
