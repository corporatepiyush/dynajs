// covers: contract dyna:hash.sha256Hex -- hostile arguments, documented limits and lifetime of dyna:hash
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, detachedView, sharedView, throwingCoercer, hostileProxy, returnsOrThrowsError } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-worst-case-sha256Hex");
const ONESHOT = ["md5", "md5Hex", "sha1", "sha1Hex", "sha224", "sha224Hex", "sha256", "sha256Hex", "sha384", "sha384Hex", "sha512", "sha512Hex",
    "crc32", "crc32c", "adler32", "cdcChunks", "sha3_224", "sha3_224Hex", "sha3_256", "sha3_256Hex", "sha3_384", "sha3_384Hex", "sha3_512",
    "sha3_512Hex", "keccak256", "keccak256Hex", "shake128", "shake128Hex", "shake256", "shake256Hex", "blake3", "blake3Hex", "blake2b",
    "blake2bHex", "blake2s", "blake2sHex", "murmur3_128", "murmur3_128Hex", "xxHash32", "xxHash64", "xxh3_64"];

t.test("many Hashers created, abandoned and closed", (a) => {
    const want = H.sha256Hex("abc");
    for (const [i, close] of inputs("hash/abandoned", sanScale(20000, 3000), (rng) => rng.bool()).entries()) {
        const h = new H.Hasher("sha256");
        h.update("a").update("bc");
        if (close) h.close(); else if (i % 97 === 0) a.eq(h.digestHex(), want);
    }
    a.eq(H.sha256Hex("abc"), want);
});

await t.run();
