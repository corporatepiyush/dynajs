// covers: contract dyna:hash.* -- function-level spec for all one-shot hashes, checksums, CDCChunks, and streaming Hasher class
import { describeModule, gen, match, TestRng, verify } from "dyna:test";
import * as H from "dyna:hash";

const m = describeModule("dyna:hash");

function toHex(bytes) {
    let out = "";
    for (let i = 0; i < bytes.length; i++) out += bytes[i].toString(16).padStart(2, "0");
    return out;
}

function concatBytes(chunks) {
    let total = 0;
    for (const c of chunks) total += c.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return out;
}

const FIXED_VECTORS = [
    { name: "MD5", bin: H.MD5, hex: H.MD5Hex, size: 16, emptyHex: "d41d8cd98f00b204e9800998ecf8427e", abcHex: "900150983cd24fb0d6963f7d28e17f72" },
    { name: "SHA1", bin: H.SHA1, hex: H.SHA1Hex, size: 20, emptyHex: "da39a3ee5e6b4b0d3255bfef95601890afd80709", abcHex: "a9993e364706816aba3e25717850c26c9cd0d89d" },
    { name: "SHA224", bin: H.SHA224, hex: H.SHA224Hex, size: 28, emptyHex: "d14a028c2a3a2bc9476102bb288234c415a2b01f828ea62ac5b3e42f", abcHex: "23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7" },
    { name: "SHA256", bin: H.SHA256, hex: H.SHA256Hex, size: 32, emptyHex: "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", abcHex: "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
    { name: "SHA384", bin: H.SHA384, hex: H.SHA384Hex, size: 48, emptyHex: "38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da274edebfe76f65fbd51ad2f14898b95b", abcHex: "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7" },
    { name: "SHA512", bin: H.SHA512, hex: H.SHA512Hex, size: 64, emptyHex: "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e", abcHex: "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f" },
    { name: "SHA3_224", bin: H.SHA3_224, hex: H.SHA3_224Hex, size: 28, emptyHex: "6b4e03423667dbb73b6e15454f0eb1abd4597f9a1b078e3f5b5a6bc7", abcHex: "e642824c3f8cf24ad09234ee7d3c766fc9a3a5168d0c94ad73b46fdf" },
    { name: "SHA3_256", bin: H.SHA3_256, hex: H.SHA3_256Hex, size: 32, emptyHex: "a7ffc6f8bf1ed76651c14756a061d662f580ff4de43b49fa82d80a4b80f8434a", abcHex: "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532" },
    { name: "SHA3_384", bin: H.SHA3_384, hex: H.SHA3_384Hex, size: 48, emptyHex: "0c63a75b845e4f7d01107d852e4c2485c51a50aaaa94fc61995e71bbee983a2ac3713831264adb47fb6bd1e058d5f004", abcHex: "ec01498288516fc926459f58e2c6ad8df9b473cb0fc08c2596da7cf0e49be4b298d88cea927ac7f539f1edf228376d25" },
    { name: "SHA3_512", bin: H.SHA3_512, hex: H.SHA3_512Hex, size: 64, emptyHex: "a69f73cca23a9ac5c8b567dc185a756e97c982164fe25859e0d1dcc1475c80a615b2123af1f5f94c11e3e9402c3ac558f500199d95b6d3e301758586281dcd26", abcHex: "b751850b1a57168a5693cd924b6b096e08f621827444f70d884f5d0240d2712e10e116e9192af3c91a7ec57647e3934057340b4cf408d5a56592f8274eec53f0" },
    { name: "Keccak256", bin: H.Keccak256, hex: H.Keccak256Hex, size: 32, emptyHex: "c5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470", abcHex: "4e03657aea45a94fc7d47ba826c8d667c0d1e6e33a64a036ec44f58fa12d6c45" },
];

for (const v of FIXED_VECTORS) {
    m.fn(v.name, (t) => {
        t.it(`matches RFC/FIPS vectors for "" and "abc" in binary and hex`, (a) => {
            const bEmpty = v.bin("");
            a.expect(bEmpty).toBeInstanceOf(Uint8Array);
            a.expect(bEmpty).toHaveLength(v.size);
            a.expect(toHex(bEmpty)).toBe(v.emptyHex);
            a.expect(v.hex("")).toBe(v.emptyHex);
            a.expect(v.hex(new Uint8Array(0))).toBe(v.emptyHex);

            const bAbc = v.bin("abc");
            a.expect(toHex(bAbc)).toBe(v.abcHex);
            a.expect(v.hex("abc")).toBe(v.abcHex);
            a.expect(v.bin(new Uint8Array([97, 98, 99]))).toEqual(bAbc);
        });

        t.it("rejects hostile arguments", (a) => {
            verify.hostileArgs(a, (x) => v.bin(x));
            verify.hostileArgs(a, (x) => v.hex(x));
        });
    });
}

m.fn("SHAKE128", (t) => {
    t.it("matches FIPS 202 vectors and variable output lengths", (a) => {
        a.expect(H.SHAKE128Hex("", 16)).toBe("7f9c2ba4e88f827d616045507605853e");
        a.expect(H.SHAKE128Hex("abc", 32)).toBe("5881092dd818bf5cf8a3ddb793fbcba74097d5c526a6d35f97b83351940f2cc8");
        a.expect(H.SHAKE128("abc", 1)).toHaveLength(1);
        a.expect(H.SHAKE128("abc")).toHaveLength(32);
        a.expect(toHex(H.SHAKE128("abc", 64))).toBe(H.SHAKE128Hex("abc", 64));
        a.expect(() => H.SHAKE128("abc", 0)).toThrow(RangeError);
        a.expect(() => H.SHAKE128("abc", (1 << 20) + 1)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => H.SHAKE128(x));
    });
});

m.fn("SHAKE256", (t) => {
    t.it("matches FIPS 202 vectors and variable output lengths", (a) => {
        a.expect(H.SHAKE256Hex("", 32)).toBe("46b9dd2b0ba88d13233b3feb743eeb243fcd52ea62b81b82b50c27646ed5762f");
        a.expect(H.SHAKE256Hex("abc", 32)).toBe("483366601360a8771c6863080cc4114d8db44530f8f1e1ee4f94ea37e78b5739");
        a.expect(H.SHAKE256("abc", 1)).toHaveLength(1);
        a.expect(toHex(H.SHAKE256("abc", 64))).toBe(H.SHAKE256Hex("abc", 64));
        a.expect(() => H.SHAKE256("abc", 0)).toThrow(RangeError);
        a.expect(() => H.SHAKE256("abc", (1 << 20) + 1)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => H.SHAKE256(x));
    });
});

m.fn("BLAKE3", (t) => {
    t.it("supports unkeyed, XOF length, keyed (32B), and deriveKey/context modes", (a) => {
        a.expect(H.BLAKE3Hex("")).toBe("af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");
        a.expect(H.BLAKE3Hex("abc")).toBe("6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85");
        a.expect(H.BLAKE3("abc", 64)).toHaveLength(64);
        a.expect(toHex(H.BLAKE3("abc", { length: 48 }))).toBe(H.BLAKE3Hex("abc", { length: 48 }));

        const key = new Uint8Array(32);
        key.fill(0x42);
        const keyed = H.BLAKE3Hex("abc", { key });
        a.expect(keyed).toHaveLength(64);
        a.expect(keyed).not.toBe(H.BLAKE3Hex("abc"));

        const d1 = H.BLAKE3Hex("material", { context: "dyna:test context" });
        const d2 = H.BLAKE3Hex("material", { deriveKey: "dyna:test context" });
        a.expect(d1).toBe(d2);
        a.expect(d1).toHaveLength(64);

        a.expect(() => H.BLAKE3("abc", { key: new Uint8Array(31) })).toThrow(RangeError);
        a.expect(() => H.BLAKE3("abc", { unknown: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => H.BLAKE3(x));
    });
});

m.fn("BLAKE2b", (t) => {
    t.it("matches RFC 7693 vectors, custom lengths 1..64, and keyed mode", (a) => {
        a.expect(H.BLAKE2bHex("")).toBe("786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce");
        a.expect(H.BLAKE2bHex("abc")).toBe("ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");
        a.expect(H.BLAKE2b("abc", 32)).toHaveLength(32);
        a.expect(H.BLAKE2bHex("abc", { key: new Uint8Array(0) })).toBe(H.BLAKE2bHex("abc"));
        const keyed = H.BLAKE2bHex("abc", { key: "secret", length: 32 });
        a.expect(keyed).toHaveLength(64);
        a.expect(keyed).not.toBe(H.BLAKE2bHex("abc", 32));
        a.expect(() => H.BLAKE2b("abc", 0)).toThrow(RangeError);
        a.expect(() => H.BLAKE2b("abc", 65)).toThrow(RangeError);
        a.expect(() => H.BLAKE2b("abc", { key: new Uint8Array(65) })).toThrow(RangeError);
        verify.hostileArgs(a, (x) => H.BLAKE2b(x));
    });
});

m.fn("BLAKE2s", (t) => {
    t.it("matches RFC 7693 vectors, custom lengths 1..32, and keyed mode", (a) => {
        a.expect(H.BLAKE2sHex("")).toBe("69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9");
        a.expect(H.BLAKE2sHex("abc")).toBe("508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982");
        a.expect(H.BLAKE2s("abc", 16)).toHaveLength(16);
        a.expect(H.BLAKE2sHex("abc", { key: new Uint8Array(0) })).toBe(H.BLAKE2sHex("abc"));
        a.expect(() => H.BLAKE2s("abc", 0)).toThrow(RangeError);
        a.expect(() => H.BLAKE2s("abc", 33)).toThrow(RangeError);
        a.expect(() => H.BLAKE2s("abc", { key: new Uint8Array(33) })).toThrow(RangeError);
        verify.hostileArgs(a, (x) => H.BLAKE2s(x));
    });
});

m.fn("CRC32", (t) => {
    t.it("matches IEEE 802.3 CRC-32 standard check vector", (a) => {
        a.expect(H.CRC32("")).toBe(0);
        a.expect(H.CRC32("123456789")).toBe(0xcbf43926);
        a.expect(H.CRC32(new TextEncoder().encode("123456789"))).toBe(0xcbf43926);
        verify.hostileArgs(a, (x) => H.CRC32(x));
    });
});

m.fn("CRC32C", (t) => {
    t.it("matches Castagnoli CRC-32C check vector and string/bytes equivalence", (a) => {
        a.expect(H.CRC32C("")).toBe(0);
        a.expect(H.CRC32C("123456789")).toBe(0xe3069283);
        verify.differential(a, {
            impl: (s) => H.CRC32C(s),
            oracle: (s) => H.CRC32C(new TextEncoder().encode(s)),
            gen: gen.ascii({ min: 0, max: 256 }),
            trials: 60,
            seed: 3201,
        });
        verify.hostileArgs(a, (x) => H.CRC32C(x));
    });
});

m.fn("Adler32", (t) => {
    t.it("matches RFC 1950 Adler-32 check vectors", (a) => {
        a.expect(H.Adler32("")).toBe(1);
        a.expect(H.Adler32("Wikipedia")).toBe(0x11e60398);
        verify.hostileArgs(a, (x) => H.Adler32(x));
    });
});

m.fn("CDCChunks", (t) => {
    t.it("partitions data into valid ascending chunk end offsets", (a) => {
        a.expect(H.CDCChunks(new Uint8Array(0))).toHaveLength(0);
        const rng = new TestRng(909);
        const buf = rng.bytes(20000, 20000);
        const ends = H.CDCChunks(buf, { min: 1024, avg: 4096, max: 16384 });
        a.expect(ends).toBeInstanceOf(Uint32Array);
        a.expect(ends.length).toBeGreaterThan(0);
        a.expect(ends[ends.length - 1]).toBe(buf.length);
        let prev = 0;
        for (let i = 0; i < ends.length; i++) {
            const sz = ends[i] - prev;
            a.expect(sz).toBeGreaterThan(0);
            a.expect(sz).toBeLessThanOrEqual(16384);
            if (i < ends.length - 1) a.expect(sz).toBeGreaterThanOrEqual(1024);
            prev = ends[i];
        }
        a.expect(() => H.CDCChunks(buf, { bogus: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => H.CDCChunks(x));
    });
});

m.fn("Murmur3_128", (t) => {
    t.it("matches known MurmurHash3_x64_128 vectors and is sensitive to seed", (a) => {
        a.expect(H.Murmur3_128Hex("", 0)).toBe("00000000000000000000000000000000");
        const b0 = H.Murmur3_128("hello");
        a.expect(b0).toBeInstanceOf(Uint8Array);
        a.expect(b0).toHaveLength(16);
        a.expect(toHex(b0)).toBe("029bbd41b3a7d8cb191dae486a901e5b");
        a.expect(toHex(b0)).toBe(H.Murmur3_128Hex("hello"));
        a.expect(H.Murmur3_128Hex("hello", 0)).toBe(H.Murmur3_128Hex("hello"));
        a.expect(H.Murmur3_128Hex("hello", 42)).not.toBe(H.Murmur3_128Hex("hello", 0));
        verify.hostileArgs(a, (x) => H.Murmur3_128(x));
    });
});

m.fn("XXHash32", (t) => {
    t.it("matches known XXH32 test vectors and seed sensitivity", (a) => {
        a.expect(H.XXHash32("", 0)).toBe(0x02cc5d05);
        a.expect(H.XXHash32("abc", 0)).toBe(0x32d153ff);
        a.expect(H.XXHash32("abc", 1)).not.toBe(H.XXHash32("abc", 0));
        verify.hostileArgs(a, (x) => H.XXHash32(x));
    });
});

m.fn("XXHash64", (t) => {
    t.it("matches known XXH64 vector and hex/bigint/bytes representations", (a) => {
        a.expect(H.XXHash64("", 0)).toBe("ef46db3751d8e999");
        a.expect(H.XXHash64("", 0, { as: "bigint" })).toBe(0xef46db3751d8e999n);
        const le = H.XXHash64("", 0, { as: "bytes" });
        a.expect(le).toBeInstanceOf(Uint8Array);
        a.expect(le).toHaveLength(8);
        let reconstructed = 0n;
        for (let i = 7; i >= 0; i--) reconstructed = (reconstructed << 8n) | BigInt(le[i]);
        a.expect(reconstructed).toBe(0xef46db3751d8e999n);
        a.expect(() => H.XXHash64("a", 0, { as: "bad" })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => H.XXHash64(x));
    });
});

m.fn("XXH3_64", (t) => {
    t.it("matches known XXH3-64 vector and consistent hex/bigint/bytes across random inputs", (a) => {
        a.expect(H.XXH3_64("", 0)).toBe("2d06800538d394c2");
        a.expect(H.XXH3_64("", 0, { as: "bigint" })).toBe(0x2d06800538d394c2n);
        verify.differential(a, {
            impl: (buf) => H.XXH3_64(buf, 7, { as: "bigint" }),
            oracle: (buf) => BigInt("0x" + H.XXH3_64(buf, 7, { as: "hex" })),
            gen: gen.bytes({ min: 0, max: 512 }),
            trials: 80,
            seed: 364,
        });
        verify.hostileArgs(a, (x) => H.XXH3_64(x));
    });
});

m.cls("Hasher", (c) => {
    c.fn("constructor", (t) => {
        t.it("sets algorithm and digestSize and rejects unknown algorithms or bad lengths", (a) => {
            const h = new H.Hasher("sha256");
            a.expect({ algo: h.algorithm, size: h.digestSize, closed: h.closed }).toEqual({
                algo: match.stringContaining("sha256"),
                size: 32,
                closed: false,
            });
            h.close();

            const xof = new H.Hasher("blake3", { length: 48 });
            a.expect(xof.digestSize).toBe(48);
            xof.close();

            a.expect(() => new H.Hasher("not-a-hash")).toThrow(TypeError);
            a.expect(() => new H.Hasher("sha256", { length: 16 })).toThrow(RangeError);
            a.expect(() => new H.Hasher("blake3", { length: 0 })).toThrow(RangeError);
            a.expect(() => new H.Hasher("sha256\0")).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new H.Hasher(x));
        });
    });

    c.fn("update", (t) => {
        const streamingPairs = [
            { algo: "sha256", oneshot: (b) => H.SHA256(b) },
            { algo: "sha512", oneshot: (b) => H.SHA512(b) },
            { algo: "blake3", oneshot: (b) => H.BLAKE3(b) },
            { algo: "blake2b", oneshot: (b) => H.BLAKE2b(b) },
            { algo: "blake2s", oneshot: (b) => H.BLAKE2s(b) },
            { algo: "sha3_256", oneshot: (b) => H.SHA3_256(b) },
            { algo: "keccak256", oneshot: (b) => H.Keccak256(b) },
            { algo: "md5", oneshot: (b) => H.MD5(b) },
            { algo: "sha1", oneshot: (b) => H.SHA1(b) },
        ];

        for (const pair of streamingPairs) {
            t.it(`streaming ${pair.algo} matches one-shot across random multi-chunk splits`, (a) => {
                verify.differential(a, {
                    impl: (chunks) => {
                        const h = new H.Hasher(pair.algo);
                        try {
                            for (const ch of chunks) {
                                a.eq(h.update(ch), h);
                            }
                            return h.digest();
                        } finally {
                            h.close();
                        }
                    },
                    oracle: (chunks) => pair.oneshot(concatBytes(chunks)),
                    gen: gen.array(gen.bytes({ min: 0, max: 192 }), { min: 0, max: 8 }),
                    trials: 40,
                    seed: 100 + pair.algo.length,
                });
            });
        }

        t.it("rejects hostile arguments", (a) => {
            const h = new H.Hasher("sha256");
            try {
                verify.hostileArgs(a, (x) => h.update(x));
            } finally {
                h.close();
            }
        });
    });

    c.fn("digest", (t) => {
        t.it("finalizes a snapshot without consuming or mutating the running stream", (a) => {
            const h = new H.Hasher("sha256");
            h.update("hello ");
            const d1 = h.digest();
            const d1Hex = h.digestHex();
            a.expect(toHex(d1)).toBe(d1Hex);
            a.expect(d1Hex).toBe(H.SHA256Hex("hello "));
            h.update("world");
            a.expect(h.digestHex()).toBe(H.SHA256Hex("hello world"));
            h.close();
        });
    });

    c.fn("digestInto", (t) => {
        t.it("writes digest into exact, larger, or subarray Uint8Array and keeps stream usable", (a) => {
            const h = new H.Hasher("sha256");
            h.update("payload");
            const want = H.SHA256("payload");

            const exact = new Uint8Array(32);
            a.expect(h.digestInto(exact)).toBe(32);
            a.expect(exact).toEqual(want);

            const padded = new Uint8Array(40);
            padded.fill(0xaa);
            const sub = padded.subarray(4, 36);
            a.expect(h.digestInto(sub)).toBe(32);
            a.expect(sub).toEqual(want);
            a.expect(padded[3]).toBe(0xaa);
            a.expect(padded[36]).toBe(0xaa);

            // Stream still usable after digestInto
            h.update("!");
            a.expect(h.digestHex()).toBe(H.SHA256Hex("payload!"));

            a.expect(() => h.digestInto(new Uint8Array(31))).toThrow(RangeError);
            verify.hostileArgs(a, (x) => h.digestInto(x));
            h.close();
        });
    });

    c.fn("reset", (t) => {
        t.it("returns hasher to clean initial state matching a fresh instance", (a) => {
            for (const algo of ["sha256", "sha512", "blake3", "blake2b", "sha3_256"]) {
                const h = new H.Hasher(algo);
                h.update("dirty-state");
                h.reset();
                const fresh = new H.Hasher(algo);
                a.expect(h.digestHex()).toBe(fresh.digestHex());
                h.update("after-reset");
                fresh.update("after-reset");
                a.expect(h.digestHex()).toBe(fresh.digestHex());
                h.close();
                fresh.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("is idempotent, supports dispose/Symbol.dispose, and poisons all post-close calls", (a) => {
            const h = new H.Hasher("sha256");
            a.expect(h.closed).toBe(false);
            h.close();
            a.expect(h.closed).toBe(true);
            h.close(); // idempotent
            h.dispose(); // idempotent
            a.expect(() => h.update("x")).toThrow(TypeError);
            a.expect(() => h.digest()).toThrow(TypeError);
            a.expect(() => h.digestHex()).toThrow(TypeError);
            a.expect(() => h.digestInto(new Uint8Array(32))).toThrow(TypeError);
            a.expect(() => h.reset()).toThrow(TypeError);
            a.expect(() => h.algorithm).toThrow(TypeError);
            a.expect(() => h.digestSize).toThrow(TypeError);

            const h2 = new H.Hasher("blake3");
            h2[Symbol.dispose]();
            a.expect(h2.closed).toBe(true);

            verify.prototypeIntegrity(a, () => {
                const tmp = new H.Hasher("sha256");
                tmp.update("abc").digestHex();
                tmp.close();
            });
        });
    });
});

m.run();
