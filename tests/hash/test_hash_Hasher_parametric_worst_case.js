// covers: contract dyna:hash.Hasher -- hostile arguments, documented limits and lifetime of dyna:hash
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, detachedView, sharedView, throwingCoercer, hostileProxy, returnsOrThrowsError } from "../lib/worstcase.js";
import * as H from "dyna:hash";

const t = suite("hash-worst-case-Hasher");
const ONESHOT = ["md5", "md5Hex", "sha1", "sha1Hex", "sha224", "sha224Hex", "sha256", "sha256Hex", "sha384", "sha384Hex", "sha512", "sha512Hex",
    "crc32", "crc32c", "adler32", "cdcChunks", "sha3_224", "sha3_224Hex", "sha3_256", "sha3_256Hex", "sha3_384", "sha3_384Hex", "sha3_512",
    "sha3_512Hex", "keccak256", "keccak256Hex", "shake128", "shake128Hex", "shake256", "shake256Hex", "blake3", "blake3Hex", "blake2b",
    "blake2bHex", "blake2s", "blake2sHex", "murmur3_128", "murmur3_128Hex", "xxHash32", "xxHash64", "xxh3_64"];

t.test("non-byte input is a TypeError for every function and for Hasher.update", (a) => {
    const h = new H.Hasher("sha256");
    for (const bad of [...nonByteSources(), sharedView(), new SharedArrayBuffer(4)]) {
        for (const n of ONESHOT) a.throws(() => H[n](bad), TypeError, n);
        a.throws(() => h.update(bad), TypeError, "update");
    }
    a.eq(h.digestHex(), H.sha256Hex(""), "rejected updates absorbed nothing");
});

t.test("output length limits: 0, 1, max, max+1, and non-integers", (a) => {
    for (const [n, max] of [["shake128", 1 << 20], ["shake256", 1 << 20], ["blake3", 1 << 20], ["blake2b", 64], ["blake2s", 32]]) {
        a.eq(H[n]("x", 1).length, 1, n + " length 1");
        a.eq(H[n]("x", max).length, max, n + " length max");
        for (const bad of [0, -1, max + 1, 2 ** 32 + 1, 2 ** 53, Infinity]) a.throws(() => H[n]("x", bad), undefined, n + " length " + bad);
        a.throws(() => new H.Hasher(n, { length: max + 1 }), undefined, n + " Hasher max+1");
        a.throws(() => new H.Hasher(n, { length: 0 }), undefined, n + " Hasher 0");
    }
});

t.test("Hasher: unknown algorithm, short digestInto buffer, use after close", (a) => {
    for (const bad of ["", "SHA-257", "sha256 ", "sha256\0", "crc33", undefined, null, 1, {}]) a.throws(() => new H.Hasher(bad), undefined, String(bad));
    for (const alg of ["md5", "sha256", "sha512", "blake3", "shake256"]) {
        const h = new H.Hasher(alg);
        const small = new Uint8Array(h.digestSize - 1).fill(0xa5);
        a.throws(() => h.digestInto(small), RangeError, alg);
        a.ok(small.every((v) => v === 0xa5), alg + " wrote into a short buffer");
        a.eq(h.update("abc").digestHex(), new H.Hasher(alg).update("abc").digestHex(), alg + " usable afterwards");
        h.close();
        h.close();
        h.dispose();
        a.eq(h.closed, true);
        for (const [name, f] of [["update", () => h.update("a")], ["digest", () => h.digest()], ["digestHex", () => h.digestHex()],
            ["digestInto", () => h.digestInto(new Uint8Array(64))], ["reset", () => h.reset()], ["algorithm", () => h.algorithm],
            ["digestSize", () => h.digestSize]]) a.throws(f, TypeError, alg + " " + name + " after close");
    }
});

t.test("Hasher methods on a foreign receiver are a TypeError", (a) => {
    const P = H.Hasher.prototype;
    for (const m of ["update", "digest", "digestHex", "digestInto", "reset"]) {
        for (const bad of [{}, Object.create(P), null, 1]) a.throws(() => P[m].call(bad, new Uint8Array(64)), TypeError, m);
    }
});

await t.run();
