// covers: contract dyna:hash.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, EDGE_BYTES, sanScale } from "../lib/parametric.js";
import * as H from "dyna:hash";

const t = suite("hash-parametric");
const tr = createTracker("hash");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

function toHex(u8) {
    let s = "";
    for (let i = 0; i < u8.length; i++) s += u8[i].toString(16).padStart(2, "0");
    return s;
}

t.test("standard known test vectors (empty & 'abc')", (a) => {
    a.eq(H.md5Hex(""), "d41d8cd98f00b204e9800998ecf8427e");
    a.eq(H.md5Hex("abc"), "900150983cd24fb0d6963f7d28e17f72");
    a.eq(H.sha1Hex("abc"), "a9993e364706816aba3e25717850c26c9cd0d89d");
    a.eq(H.sha224Hex("abc"), "23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7");
    a.eq(H.sha256Hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    a.eq(H.sha384Hex("abc"), "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7");
    a.eq(H.sha512Hex("abc"), "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    a.eq(H.sha3_224Hex("abc"), "e642824c3f8cf24ad09234ee7d3c766fc9a3a5168d0c94ad73b46fdf");
    a.eq(H.sha3_256Hex("abc"), "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532");
    a.eq(H.sha3_384Hex("abc"), "ec01498288516fc926459f58e2c6ad8df9b473cb0fc08c2596da7cf0e49be4b298d88cea927ac7f539f1edf228376d25");
    a.eq(H.sha3_512Hex("abc"), "b751850b1a57168a5693cd924b6b096e08f621827444f70d884f5d0240d2712e10e116e9192af3c91a7ec57647e3934057340b4cf408d5a56592f8274eec53f0");
    a.eq(H.keccak256Hex(""), "c5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470");
    a.eq(H.crc32("123456789"), 0xcbf43926);
    a.eq(H.crc32c("123456789"), 0xe3069283);
    a.eq(H.adler32("Wikipedia"), 0x11e60398);
    a.eq(H.blake3Hex(""), "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");
    tr.hitN("vector", 16, "vectors");
});

t.test("one-shot vs hex parity, keyed/XOF options, checksums, and cdcChunks", (a) => {
    const rng = makeRng(1301);
    const fixed = [
        ["md5", H.md5, H.md5Hex, 16],
        ["sha1", H.sha1, H.sha1Hex, 20],
        ["sha224", H.sha224, H.sha224Hex, 28],
        ["sha256", H.sha256, H.sha256Hex, 32],
        ["sha384", H.sha384, H.sha384Hex, 48],
        ["sha512", H.sha512, H.sha512Hex, 64],
        ["sha3_224", H.sha3_224, H.sha3_224Hex, 28],
        ["sha3_256", H.sha3_256, H.sha3_256Hex, 32],
        ["sha3_384", H.sha3_384, H.sha3_384Hex, 48],
        ["sha3_512", H.sha3_512, H.sha3_512Hex, 64],
        ["keccak256", H.keccak256, H.keccak256Hex, 32],
    ];

    const inputs = [...EDGE_BYTES];
    for (let i = 0; i < sanScale(24, 10); i++) inputs.push(rng.bytes(rng.range(0, 200)));

    for (const buf of inputs) {
        for (const [name, fn, hfn, len] of fixed) {
            const raw = fn(buf);
            const hex = hfn(buf);
            a.eq(raw.length, len);
            a.eq(toHex(raw), hex);
            tr.hit("invariant", name);
        }

        const s128 = H.shake128(buf, 48);
        a.eq(toHex(s128), H.shake128Hex(buf, 48));
        a.ok(bytesEq(H.shake128(buf, 16), s128.subarray(0, 16)), "SHAKE128 prefix invariant");
        const s256 = H.shake256(buf, 64);
        a.eq(toHex(s256), H.shake256Hex(buf, 64));
        a.ok(bytesEq(H.shake256(buf, 32), s256.subarray(0, 32)), "SHAKE256 prefix invariant");

        const b3 = H.blake3(buf, 64);
        a.eq(toHex(b3), H.blake3Hex(buf, 64));
        a.ok(bytesEq(H.blake3(buf, 32), b3.subarray(0, 32)), "BLAKE3 XOF prefix invariant");

        const b2b = H.blake2b(buf, 32);
        a.eq(toHex(b2b), H.blake2bHex(buf, 32));
        const b2s = H.blake2s(buf, 16);
        a.eq(toHex(b2s), H.blake2sHex(buf, 16));

        const m3 = H.murmur3_128(buf, 42);
        a.eq(m3.length, 16);
        a.eq(toHex(m3), H.murmur3_128Hex(buf, 42));

        const x32 = H.xxHash32(buf, 123);
        a.ok(Number.isInteger(x32) && x32 >= 0 && x32 <= 0xffffffff);
        const x64h = H.xxHash64(buf, 123);
        const x64b = H.xxHash64(buf, 123, { as: "bigint" });
        const x64u = H.xxHash64(buf, 123, { as: "bytes" });
        a.eq(x64h.length, 16);
        a.eq(typeof x64b, "bigint");
        a.eq(x64u.length, 8);

        const xh3h = H.xxh3_64(buf, 123);
        const xh3b = H.xxh3_64(buf, 123, { as: "bigint" });
        const xh3u = H.xxh3_64(buf, 123, { as: "bytes" });
        a.eq(xh3h.length, 16);
        a.eq(typeof xh3b, "bigint");
        a.eq(xh3u.length, 8);
        tr.hitN("invariant", 8, "xof/noncrypto");
    }

    const k32 = rng.bytes(32);
    a.eq(toHex(H.blake3("msg", { key: k32, length: 40 })), H.blake3Hex("msg", { key: k32, length: 40 }));
    a.ok(bytesEq(H.blake3("msg", { context: "ctx1" }), H.blake3("msg", { deriveKey: "ctx1" })));
    a.eq(H.blake3Hex("msg", { context: "ctx1" }), H.blake3Hex("msg", { deriveKey: "ctx1" }));
    a.ok(bytesEq(H.blake2b("msg", { key: "" }), H.blake2b("msg")));
    a.ok(bytesEq(H.blake2s("msg", { key: "" }), H.blake2s("msg")));
    a.eq(toHex(H.blake2b("msg", { key: "k", length: 24 })), H.blake2bHex("msg", { key: "k", length: 24 }));
    a.eq(toHex(H.blake2s("msg", { key: "k", length: 24 })), H.blake2sHex("msg", { key: "k", length: 24 }));
    tr.hitN("edge", 7, "blake.keyed");

    const big = rng.bytes(65536);
    const cuts = H.cdcChunks(big, { min: 2048, avg: 8192, max: 32768 });
    a.ok(cuts instanceof Uint32Array && cuts.length >= 2);
    a.eq(cuts[cuts.length - 1], big.length);
    for (let i = 1; i < cuts.length; i++) a.ok(cuts[i] > cuts[i - 1], "monotonic chunk offsets");
    tr.hit("invariant", "cdcChunks");
});

t.test("Hasher streaming == one-shot across chunk splits, digestInto, reset, and lifecycle", async (a) => {
    const rng = makeRng(1302);
    const specs = [
        ["md5", undefined, (b) => H.md5(b)],
        ["sha1", undefined, (b) => H.sha1(b)],
        ["sha224", undefined, (b) => H.sha224(b)],
        ["sha256", undefined, (b) => H.sha256(b)],
        ["sha384", undefined, (b) => H.sha384(b)],
        ["sha512", undefined, (b) => H.sha512(b)],
        ["sha3_256", undefined, (b) => H.sha3_256(b)],
        ["keccak256", undefined, (b) => H.keccak256(b)],
        ["blake3", { length: 48 }, (b) => H.blake3(b, 48)],
        ["blake2b", { length: 32 }, (b) => H.blake2b(b, 32)],
        ["blake2s", { length: 20 }, (b) => H.blake2s(b, 20)],
        ["shake128", { length: 40 }, (b) => H.shake128(b, 40)],
        ["shake256", { length: 40 }, (b) => H.shake256(b, 40)],
    ];

    for (const [alg, opts, oneShot] of specs) {
        const hasher = opts ? new H.Hasher(alg, opts) : new H.Hasher(alg);
        a.eq(hasher.closed, false);
        a.eq(typeof hasher.algorithm, "string");
        const data = rng.bytes(rng.range(64, 300));
        const want = oneShot(data);
        a.eq(hasher.digestSize, want.length);

        let pos = 0;
        while (pos < data.length) {
            const step = rng.range(1, 31);
            hasher.update(data.subarray(pos, Math.min(data.length, pos + step)));
            pos += step;
        }
        const d1 = hasher.digest();
        a.ok(bytesEq(d1, want), `${alg} streaming == one-shot`);
        a.eq(hasher.digestHex(), toHex(want), "digest() keeps stream usable");

        const out = new Uint8Array(hasher.digestSize);
        a.eq(hasher.digestInto(out), hasher.digestSize);
        a.ok(bytesEq(out, want));
        a.throws(() => hasher.digestInto(new Uint8Array(hasher.digestSize - 1)), RangeError);

        hasher.reset();
        hasher.update("fresh");
        a.ok(bytesEq(hasher.digest(), oneShot(new TextEncoder().encode("fresh"))));

        hasher.close();
        a.eq(hasher.closed, true);
        hasher.dispose();
        await hasher[Symbol.asyncDispose]();
        a.throws(() => hasher.update("x"), TypeError);
        a.throws(() => hasher.digest(), TypeError);
        tr.hitN("invariant", 5, `Hasher.${alg}`);
    }

    a.throws(() => new H.Hasher("not-an-alg"), Error);
    a.throws(() => H.blake3("x", { key: new Uint8Array(16) }), Error);
    a.throws(() => H.shake128("x", 0), RangeError);
    tr.hitN("error", 3, "hash.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
