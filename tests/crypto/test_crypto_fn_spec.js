// covers: contract dyna:crypto.* -- function-level spec for AEAD, Ed25519/X25519, HMAC, KDFs, JWT, Bcrypt, Argon2id, RSA, X509, ECDSA, ECDH, and hash re-exports
import { describeModule, gen, TestRng, verify } from "dyna:test";
import * as Cr from "dyna:crypto";
import { offload } from "dyna:async";

const m = describeModule("dyna:crypto");

const encoder = new TextEncoder();

function toHex(bytes) {
    let out = "";
    for (let i = 0; i < bytes.length; i++) out += bytes[i].toString(16).padStart(2, "0");
    return out;
}

function flipByte(buf, idx = 0) {
    const out = new Uint8Array(buf);
    if (out.length > 0) out[idx % out.length] ^= 0x01;
    return out;
}

function base64url(str) {
    return btoa(str).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

// Lazy cached asymmetric keypairs so RSA/ECDSA/X509/JWT tests stay fast under ASan+UBSan
let cachedRsa = null;
function getRsa2048() {
    if (!cachedRsa) cachedRsa = Cr.RSA.generate(2048);
    return cachedRsa;
}

let cachedEc256 = null;
function getEc256() {
    if (!cachedEc256) cachedEc256 = Cr.ECDSA.generate("P-256");
    return cachedEc256;
}

// ---- Ed25519 ---------------------------------------------------------------

m.fn("Ed25519Generate", (t) => {
    t.it("generates distinct 32-byte raw keypairs", (a) => {
        const k1 = Cr.ed25519Generate();
        const k2 = Cr.ed25519Generate();
        a.expect(k1.privateKey).toBeInstanceOf(Uint8Array);
        a.expect(k1.publicKey).toBeInstanceOf(Uint8Array);
        a.expect(k1.privateKey).toHaveByteLength(32);
        a.expect(k1.publicKey).toHaveByteLength(32);
        a.expect(k1.publicKey).not.toEqual(k2.publicKey);
    });
});

m.fn("Ed25519Sign", (t) => {
    t.it("produces deterministic 64-byte signatures verifiable by Ed25519Verify", (a) => {
        const kp = Cr.ed25519Generate();
        const sig1 = Cr.ed25519Sign(kp.privateKey, "message");
        const sig2 = Cr.ed25519Sign(kp.privateKey, encoder.encode("message"));
        a.expect(sig1).toHaveByteLength(64);
        a.expect(sig1).toEqual(sig2);
        a.expect(Cr.ed25519Verify(kp.publicKey, "message", sig1)).toBe(true);

        a.expect(() => Cr.ed25519Sign(new Uint8Array(16), "msg")).toThrow(TypeError);
        verify.hostileArgs(a, (x) => Cr.ed25519Sign(x, "msg"));
    });
});

m.fn("Ed25519Verify", (t) => {
    t.it("rejects tampered messages, tampered signatures, wrong keys, and wrong-size signatures", (a) => {
        const kp1 = Cr.ed25519Generate();
        const kp2 = Cr.ed25519Generate();
        const msg = encoder.encode("authentic payload");
        const sig = Cr.ed25519Sign(kp1.privateKey, msg);

        a.expect(Cr.ed25519Verify(kp1.publicKey, msg, sig)).toBe(true);
        a.expect(Cr.ed25519Verify(kp1.publicKey, flipByte(msg, 0), sig)).toBe(false);
        a.expect(Cr.ed25519Verify(kp1.publicKey, msg, flipByte(sig, 0))).toBe(false);
        a.expect(Cr.ed25519Verify(kp1.publicKey, msg, flipByte(sig, 63))).toBe(false);
        a.expect(Cr.ed25519Verify(kp2.publicKey, msg, sig)).toBe(false);
        a.expect(Cr.ed25519Verify(kp1.publicKey, msg, new Uint8Array(63))).toBe(false);
        a.expect(Cr.ed25519Verify(kp1.publicKey, msg, new Uint8Array(0))).toBe(false);
        verify.hostileArgs(a, (x) => Cr.ed25519Verify(x, msg, sig));
    });
});

m.fn("Ed25519PemFromRaw", (t) => {
    t.it("roundtrips raw keys through PKCS#8 and SPKI PEM with Ed25519PemToRaw", (a) => {
        const kp = Cr.ed25519Generate();
        const pems = Cr.ed25519PemFromRaw(kp);
        a.expect(pems.privateKey).toStartWith("-----BEGIN PRIVATE KEY-----");
        a.expect(pems.publicKey).toStartWith("-----BEGIN PUBLIC KEY-----");

        const fromPriv = Cr.ed25519PemToRaw(pems.privateKey);
        a.expect(fromPriv.privateKey).toEqual(kp.privateKey);
        a.expect(fromPriv.publicKey).toEqual(kp.publicKey);

        const fromPub = Cr.ed25519PemToRaw(pems.publicKey);
        a.expect(fromPub.privateKey).toBeUndefined();
        a.expect(fromPub.publicKey).toEqual(kp.publicKey);

        verify.hostileArgs(a, (x) => Cr.ed25519PemFromRaw(x));
    });
});

m.fn("Ed25519PemToRaw", (t) => {
    t.it("rejects malformed PEM and hostile inputs", (a) => {
        verify.rejectsAll(a, (bad) => Cr.ed25519PemToRaw(bad), [
            "",
            "not a pem",
            "-----BEGIN PUBLIC KEY-----\nAAAA\n-----END PUBLIC KEY-----\n",
        ]);
        verify.hostileArgs(a, (x) => Cr.ed25519PemToRaw(x));
    });
});

// ---- X25519 ----------------------------------------------------------------

m.fn("X25519Generate", (t) => {
    t.it("generates distinct 32-byte raw keypairs", (a) => {
        const k1 = Cr.x25519Generate();
        const k2 = Cr.x25519Generate();
        a.expect(k1.privateKey).toHaveByteLength(32);
        a.expect(k1.publicKey).toHaveByteLength(32);
        a.expect(k1.publicKey).not.toEqual(k2.publicKey);
    });
});

m.fn("X25519Derive", (t) => {
    t.property(
        "satisfies Diffie-Hellman symmetry: derive(a.priv, b.pub) === derive(b.priv, a.pub)",
        { trials: 12, seed: 5101 },
        [gen.int(0, 100)],
        (a) => {
            const alice = Cr.x25519Generate();
            const bob = Cr.x25519Generate();
            const sAB = Cr.x25519Derive(alice.privateKey, bob.publicKey);
            const sBA = Cr.x25519Derive(bob.privateKey, alice.publicKey);
            a.expect(sAB).toHaveByteLength(32);
            a.expect(sAB).toEqual(sBA);
        },
    );

    t.it("rejects small-order (all-zero) peer public keys and hostile args", (a) => {
        const alice = Cr.x25519Generate();
        a.expect(() => Cr.x25519Derive(alice.privateKey, new Uint8Array(32))).toThrow(TypeError);
        a.expect(() => Cr.x25519Derive(new Uint8Array(16), alice.publicKey)).toThrow(TypeError);
        verify.hostileArgs(a, (x) => Cr.x25519Derive(alice.privateKey, x));
    });
});

m.fn("X25519PemFromRaw", (t) => {
    t.it("roundtrips X25519 raw keys through PEM with X25519PemToRaw", (a) => {
        const kp = Cr.x25519Generate();
        const pems = Cr.x25519PemFromRaw(kp);
        a.expect(pems.privateKey).toStartWith("-----BEGIN PRIVATE KEY-----");
        a.expect(pems.publicKey).toStartWith("-----BEGIN PUBLIC KEY-----");
        const round = Cr.x25519PemToRaw(pems.privateKey);
        a.expect(round.privateKey).toEqual(kp.privateKey);
        a.expect(round.publicKey).toEqual(kp.publicKey);
        verify.hostileArgs(a, (x) => Cr.x25519PemFromRaw(x));
    });
});

m.fn("X25519PemToRaw", (t) => {
    t.it("rejects malformed PEM and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => Cr.x25519PemToRaw(bad), ["", "garbage"]);
        verify.hostileArgs(a, (x) => Cr.x25519PemToRaw(x));
    });
});

// ---- AESGCM class ----------------------------------------------------------

m.cls("AESGCM", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts 16, 24, and 32 byte keys and rejects all other sizes", (a) => {
            for (const len of [16, 24, 32]) {
                const aead = new Cr.AESGCM(Cr.randomBytes(len));
                a.expect(aead.closed).toBe(false);
                aead.close();
            }
            for (const bad of [0, 15, 17, 23, 31, 33, 64]) {
                a.expect(() => new Cr.AESGCM(new Uint8Array(bad))).toThrow(TypeError);
            }
            verify.hostileArgs(a, (x) => new Cr.AESGCM(x));
        });
    });

    c.fn("seal", (t) => {
        t.it("roundtrips arbitrary plaintexts with open() and rejects tampered ciphertext, tag, or AAD", (a) => {
            const key = Cr.randomBytes(32);
            const nonce = Cr.randomBytes(12);
            const aad = encoder.encode("associated-data");
            const aead = new Cr.AESGCM(key);
            try {
                verify.roundtrip(a, {
                    encode: (pt) => aead.seal(nonce, pt, aad),
                    decode: (ct) => aead.open(nonce, ct, aad),
                    gen: gen.bytes({ min: 0, max: 1024 }),
                    trials: 35,
                    seed: 5201,
                });

                const pt = encoder.encode("top secret");
                const sealed = aead.seal(nonce, pt, aad);
                a.expect(sealed).toHaveByteLength(pt.length + 16);
                a.expect(aead.open(nonce, sealed, aad)).toEqual(pt);

                verify.rejectsAll(a, (fn) => fn(), [
                    () => aead.open(nonce, flipByte(sealed, 0), aad),
                    () => aead.open(nonce, flipByte(sealed, sealed.length - 1), aad),
                    () => aead.open(flipByte(nonce, 0), sealed, aad),
                    () => aead.open(nonce, sealed, flipByte(aad, 0)),
                    () => aead.open(nonce, sealed),
                    () => aead.open(nonce, new Uint8Array(15), aad),
                ]);
                a.expect(() => aead.seal(new Uint8Array(11), pt)).toThrow(TypeError);
                verify.hostileArgs(a, (x) => aead.seal(nonce, x));
            } finally {
                aead.close();
            }
        });
    });

    c.fn("open", (t) => {
        t.it("rejects hostile arguments and short nonces", (a) => {
            const aead = new Cr.AESGCM(Cr.randomBytes(16));
            try {
                const nonce = Cr.randomBytes(12);
                a.expect(() => aead.open(new Uint8Array(8), new Uint8Array(16))).toThrow(TypeError);
                verify.hostileArgs(a, (x) => aead.open(nonce, x));
            } finally {
                aead.close();
            }
        });
    });

    c.fn("sealInto", (t) => {
        t.it("supports in-place buffer, detached tagOut, and prefixNonce modes with openInto", (a) => {
            const aead = new Cr.AESGCM(Cr.randomBytes(32));
            try {
                const nonce = Cr.randomBytes(12);
                const pt = encoder.encode("zero-alloc sealInto test");
                const aad = encoder.encode("aad-1");

                // Combined ciphertext||tag
                const out = new Uint8Array(pt.length + 16);
                const nW = aead.sealInto(out, nonce, pt, aad);
                a.expect(nW).toBe(pt.length + 16);
                const dec = new Uint8Array(pt.length);
                const nR = aead.openInto(dec, nonce, out, aad);
                a.expect(nR).toBe(pt.length);
                a.expect(dec).toEqual(pt);

                // Detached tag
                const ctOnly = new Uint8Array(pt.length);
                const tag = new Uint8Array(16);
                const nDet = aead.sealInto(ctOnly, nonce, pt, aad, { tagOut: tag });
                a.expect(nDet).toBe(pt.length);
                const decDet = new Uint8Array(pt.length);
                a.expect(aead.openInto(decDet, nonce, ctOnly, aad, { tag })).toBe(pt.length);
                a.expect(decDet).toEqual(pt);
                a.expect(() => aead.openInto(decDet, nonce, ctOnly, aad, { tag: flipByte(tag, 0) })).toThrow();

                // prefixNonce mode
                const prefixed = new Uint8Array(12 + pt.length + 16);
                const nPre = aead.sealInto(prefixed, nonce, pt, aad, { prefixNonce: true });
                a.expect(nPre).toBe(12 + pt.length + 16);
                a.expect(prefixed).toStartWithBytes(nonce);
                const decPre = new Uint8Array(pt.length);
                a.expect(aead.openInto(decPre, undefined, prefixed, aad, { prefixNonce: true })).toBe(pt.length);
                a.expect(decPre).toEqual(pt);
            } finally {
                aead.close();
            }
        });
    });

    c.fn("openInto", (t) => {
        t.it("rejects undersized output buffer and tampered inputs", (a) => {
            const aead = new Cr.AESGCM(Cr.randomBytes(32));
            try {
                const nonce = Cr.randomBytes(12);
                const pt = encoder.encode("0123456789abcdef");
                const sealed = aead.seal(nonce, pt);
                a.expect(() => aead.openInto(new Uint8Array(4), nonce, sealed)).toThrow(RangeError);
                a.expect(() => aead.openInto(new Uint8Array(pt.length), nonce, flipByte(sealed, 2))).toThrow();
            } finally {
                aead.close();
            }
        });
    });

    c.fn("sealRandom", (t) => {
        t.it("seals with fresh 12-byte random nonces that open() decodes cleanly", (a) => {
            const aead = new Cr.AESGCM(Cr.randomBytes(32));
            try {
                const pt = encoder.encode("random nonce msg");
                const aad = encoder.encode("hdr");
                const r1 = aead.sealRandom(pt, aad);
                const r2 = aead.sealRandom(pt, aad);
                a.expect(r1.nonce).toHaveByteLength(12);
                a.expect(r2.nonce).toHaveByteLength(12);
                a.expect(r1.nonce).not.toEqual(r2.nonce);
                a.expect(aead.open(r1.nonce, r1.sealed, aad)).toEqual(pt);
                a.expect(aead.open(r2.nonce, r2.sealed, aad)).toEqual(pt);
            } finally {
                aead.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("is idempotent, supports dispose/Symbol.dispose, poisons post-close ops, and preserves prototypes", (a) => {
            const aead = new Cr.AESGCM(Cr.randomBytes(32));
            aead.close();
            a.expect(aead.closed).toBe(true);
            aead.close();
            aead.dispose();
            const n = Cr.randomBytes(12);
            a.expect(() => aead.seal(n, "x")).toThrow(TypeError);
            a.expect(() => aead.open(n, new Uint8Array(16))).toThrow(TypeError);

            const aead2 = new Cr.AESGCM(Cr.randomBytes(16));
            aead2[Symbol.dispose]();
            a.expect(aead2.closed).toBe(true);

            verify.prototypeIntegrity(a, () => {
                const tmp = new Cr.AESGCM(Cr.randomBytes(32));
                const { nonce, sealed } = tmp.sealRandom("check");
                tmp.open(nonce, sealed);
                tmp.close();
            });
        });
    });
});

// ---- ChaCha20Poly1305 class ------------------------------------------------

m.cls("ChaCha20Poly1305", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts 32-byte keys and rejects other sizes and hostile args", (a) => {
            const cc = new Cr.ChaCha20Poly1305(Cr.randomBytes(32));
            a.expect(cc.closed).toBe(false);
            cc.close();
            for (const bad of [0, 16, 24, 31, 33]) {
                a.expect(() => new Cr.ChaCha20Poly1305(new Uint8Array(bad))).toThrow(TypeError);
            }
            verify.hostileArgs(a, (x) => new Cr.ChaCha20Poly1305(x));
        });
    });

    c.fn("seal", (t) => {
        t.it("roundtrips arbitrary plaintexts with open() and rejects tampering", (a) => {
            const cc = new Cr.ChaCha20Poly1305(Cr.randomBytes(32));
            const nonce = Cr.randomBytes(12);
            const aad = encoder.encode("cc-aad");
            try {
                verify.roundtrip(a, {
                    encode: (pt) => cc.seal(nonce, pt, aad),
                    decode: (ct) => cc.open(nonce, ct, aad),
                    gen: gen.bytes({ min: 0, max: 1024 }),
                    trials: 35,
                    seed: 5202,
                });

                const sealed = cc.seal(nonce, "hello chacha", aad);
                verify.rejectsAll(a, (fn) => fn(), [
                    () => cc.open(nonce, flipByte(sealed, 0), aad),
                    () => cc.open(nonce, flipByte(sealed, sealed.length - 1), aad),
                    () => cc.open(nonce, sealed, flipByte(aad, 0)),
                ]);
                verify.hostileArgs(a, (x) => cc.seal(nonce, x));
            } finally {
                cc.close();
            }
        });
    });

    c.fn("open", (t) => {
        t.it("rejects bad nonces and hostile args", (a) => {
            const cc = new Cr.ChaCha20Poly1305(Cr.randomBytes(32));
            try {
                a.expect(() => cc.open(new Uint8Array(4), new Uint8Array(16))).toThrow(TypeError);
                verify.hostileArgs(a, (x) => cc.open(Cr.randomBytes(12), x));
            } finally {
                cc.close();
            }
        });
    });

    c.fn("sealInto", (t) => {
        t.it("supports combined, detached tagOut, and prefixNonce with openInto", (a) => {
            const cc = new Cr.ChaCha20Poly1305(Cr.randomBytes(32));
            try {
                const nonce = Cr.randomBytes(12);
                const pt = encoder.encode("chacha into");
                const aad = encoder.encode("meta");

                const ct = new Uint8Array(pt.length);
                const tag = new Uint8Array(16);
                a.expect(cc.sealInto(ct, nonce, pt, aad, { tagOut: tag })).toBe(pt.length);
                const dec = new Uint8Array(pt.length);
                a.expect(cc.openInto(dec, nonce, ct, aad, { tag })).toBe(pt.length);
                a.expect(dec).toEqual(pt);

                const pre = new Uint8Array(12 + pt.length + 16);
                a.expect(cc.sealInto(pre, nonce, pt, aad, { prefixNonce: true })).toBe(pre.length);
                const dec2 = new Uint8Array(pt.length);
                a.expect(cc.openInto(dec2, undefined, pre, aad, { prefixNonce: true })).toBe(pt.length);
                a.expect(dec2).toEqual(pt);
            } finally {
                cc.close();
            }
        });
    });

    c.fn("openInto", (t) => {
        t.it("rejects undersized buffer and forged tag", (a) => {
            const cc = new Cr.ChaCha20Poly1305(Cr.randomBytes(32));
            try {
                const nonce = Cr.randomBytes(12);
                const sealed = cc.seal(nonce, "payload");
                a.expect(() => cc.openInto(new Uint8Array(2), nonce, sealed)).toThrow(RangeError);
                a.expect(() => cc.openInto(new Uint8Array(7), nonce, flipByte(sealed, 0))).toThrow();
            } finally {
                cc.close();
            }
        });
    });

    c.fn("sealRandom", (t) => {
        t.it("generates unique 12-byte nonces and roundtrips via open()", (a) => {
            const cc = new Cr.ChaCha20Poly1305(Cr.randomBytes(32));
            try {
                const pt = encoder.encode("cc random");
                const r1 = cc.sealRandom(pt);
                const r2 = cc.sealRandom(pt);
                a.expect(r1.nonce).toHaveByteLength(12);
                a.expect(r1.nonce).not.toEqual(r2.nonce);
                a.expect(cc.open(r1.nonce, r1.sealed)).toEqual(pt);
            } finally {
                cc.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("closes idempotently, supports Symbol.dispose, and poisons subsequent calls", (a) => {
            const cc = new Cr.ChaCha20Poly1305(Cr.randomBytes(32));
            cc[Symbol.dispose]();
            a.expect(cc.closed).toBe(true);
            cc.close();
            cc.dispose();
            a.expect(() => cc.seal(Cr.randomBytes(12), "x")).toThrow(TypeError);
        });
    });
});

// ---- HMAC & Hmac class -----------------------------------------------------

m.fn("HMAC", (t) => {
    t.it("matches RFC 4231 test vector 2 for HMAC-SHA256 and rejects unknown algorithms", (a) => {
        const mac = Cr.hmac("sha256", "Jefe", "what do ya want for nothing?");
        a.expect(mac).toEqualHex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
        a.expect(() => Cr.hmac("sha256\0", "k", "m")).toThrow(TypeError);
        verify.hostileArgs(a, (x) => Cr.hmac("sha256", x, "m"));
    });
});

m.fn("HMACHex", (t) => {
    t.it("matches lowercase hex of HMAC across algorithms", (a) => {
        a.expect(Cr.hmacHex("sha256", "Jefe", "what do ya want for nothing?")).toBe(
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
        );
        a.expect(Cr.hmacHex("sha512", "k", "msg")).toBe(toHex(Cr.hmac("sha512", "k", "msg")));
        verify.hostileArgs(a, (x) => Cr.hmacHex("sha256", "k", x));
    });
});

m.cls("Hmac", (c) => {
    c.fn("update", (t) => {
        t.it("matches one-shot HMAC across arbitrary chunk splits (streaming vs one-shot differential)", (a) => {
            const key = encoder.encode("shared-hmac-key");
            const h = new Cr.Hmac("sha256", key);
            try {
                a.expect(h.algorithm).toBe("sha256");
                a.expect(h.digestSize).toBe(32);

                const rng = new TestRng(5301);
                verify.differential(a, {
                    impl: (buf) => {
                        h.reset();
                        let off = 0;
                        while (off < buf.length) {
                            const step = rng.int(1, Math.max(1, Math.min(32, buf.length - off)));
                            h.update(buf.subarray(off, off + step));
                            off += step;
                        }
                        return h.digest();
                    },
                    oracle: (buf) => Cr.hmac("sha256", key, buf),
                    gen: gen.bytes({ min: 0, max: 512 }),
                    trials: 40,
                    seed: 5302,
                });
            } finally {
                h.close();
            }
        });
    });

    c.fn("sign", (t) => {
        t.it("computes reusable sign/signHex/digestHex/reset/verify and rejects closed instance", (a) => {
            const h = new Cr.Hmac("sha256", "Jefe");
            try {
                const msg = "what do ya want for nothing?";
                const expected = "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843";
                a.expect(h.sign(msg)).toEqualHex(expected);
                a.expect(h.signHex(msg)).toBe(expected);

                h.update("what do ya ").update("want for nothing?");
                a.expect(h.digestHex()).toBe(expected);

                h.update("discarded");
                h.reset();
                h.update(msg);
                a.expect(h.digestHex()).toBe(expected);

                a.expect(h.verify(msg, expected)).toBe(true);
                a.expect(h.verify(msg, h.sign(msg))).toBe(true);
                a.expect(h.verify(msg, flipByte(h.sign(msg), 0))).toBe(false);
                a.expect(h.verify("tampered", expected)).toBe(false);
            } finally {
                h.close();
            }
            a.expect(h.closed).toBe(true);
            h.dispose();
            a.expect(() => h.sign("x")).toThrow(TypeError);
            a.expect(() => h.update("x")).toThrow(TypeError);
        });
    });
});

// ---- KDFs: HKDF, PBKDF2, Scrypt, Bcrypt, Argon2id -------------------------

m.fn("HKDF", (t) => {
    t.it("matches RFC 5869 test case 1 and validates options", (a) => {
        const ikm = new Uint8Array(22).fill(0x0b);
        const salt = new Uint8Array([0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c]);
        const info = new Uint8Array([0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9]);
        const okm = Cr.hkdf({ hash: "sha256", key: ikm, salt, info, length: 42 });
        a.expect(okm).toEqualHex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");

        // Defaults: sha256, length 32, absent salt/info
        a.expect(Cr.hkdf({ key: "secret" })).toHaveByteLength(32);
        a.expect(() => Cr.hkdf({ key: "secret", bad: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => Cr.hkdf(x));
    });
});

m.fn("PBKDF2", (t) => {
    t.it("matches RFC 6070 SHA-1/SHA-256 vectors asynchronously and requires salt", async (a) => {
        const dk = await Cr.pbkdf2({ hash: "sha256", password: "password", salt: "salt", iterations: 1, length: 32 });
        a.expect(dk).toEqualHex("120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
        const dk2 = await Cr.pbkdf2({ hash: "sha256", password: "password", salt: "salt", iterations: 2, length: 32 });
        a.expect(dk2).toEqualHex("ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");

        a.expect(() => Cr.pbkdf2({ password: "p" })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => Cr.pbkdf2(x));
    });
});

m.fn("Scrypt", (t) => {
    t.it("matches RFC 7914 test vector asynchronously and enforces budgets", async (a) => {
        const dk = await Cr.scrypt("", "", { N: 16, r: 1, p: 1, keyLen: 64, dyna: { maxConcurrent: 2 } });
        a.expect(dk).toEqualHex(
            "77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906",
        );
        a.expect(() => Cr.scrypt("pw", "salt", { N: 3, r: 1, p: 1 })).toThrow(RangeError);
        verify.hostileArgs(a, (x) => Cr.scrypt(x, "salt"));
    });
});

m.fn("Bcrypt", (t) => {
    t.it("hashes and verifies passwords, rejects >72-byte passwords and bad rounds", async (a) => {
        const h = await Cr.Bcrypt.hash("correct-horse", 4);
        a.expect(h).toStartWith("$2b$04$");
        a.expect(await Cr.Bcrypt.verify("correct-horse", h)).toBe(true);
        a.expect(await Cr.Bcrypt.verify("wrong-horse", h)).toBe(false);

        a.expect(() => Cr.Bcrypt.hash("a".repeat(73), 4)).toThrow(RangeError);
        a.expect(() => Cr.Bcrypt.hash("ok", 3)).toThrow(RangeError);
        a.expect(() => Cr.Bcrypt.hash("ok", 32)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => Cr.Bcrypt.hash(x, 4));
    });
});

m.fn("Argon2id", (t) => {
    t.it("hashes and verifies in both PHC encoded and raw modes", async (a) => {
        const salt = encoder.encode("0123456789abcdef");
        const opts = { iterations: 1, memory: 1024, parallelism: 1, hashLen: 32, dyna: { maxConcurrent: 2 } };

        const phc = await Cr.Argon2id.hash("s3cr3t", salt, opts);
        a.expect(phc).toStartWith("$argon2id$v=19$");
        a.expect(await Cr.Argon2id.verify(phc, "s3cr3t")).toBe(true);
        a.expect(await Cr.Argon2id.verify(phc, "wrong")).toBe(false);

        const raw = await Cr.Argon2id.hash("s3cr3t", salt, { ...opts, encoded: false });
        a.expect(raw).toHaveByteLength(32);
        a.expect(await Cr.Argon2id.verify("s3cr3t", salt, raw, opts)).toBe(true);
        a.expect(await Cr.Argon2id.verify("wrong", salt, raw, opts)).toBe(false);

        a.expect(() => Cr.Argon2id.hash("pw", "short")).toThrow(RangeError);
        verify.hostileArgs(a, (x) => Cr.Argon2id.hash(x, salt, opts));
    });
});

// ---- RandomBytes & TimingSafeEqual -----------------------------------------

m.fn("RandomBytes", (t) => {
    t.it("returns OS-entropy Uint8Arrays of requested length and rejects invalid counts", (a) => {
        a.expect(Cr.randomBytes(0)).toHaveByteLength(0);
        const b1 = Cr.randomBytes(32);
        const b2 = Cr.randomBytes(32);
        a.expect(b1).toHaveByteLength(32);
        a.expect(b1).not.toEqual(b2);
        a.expect(() => Cr.randomBytes(-1)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => Cr.randomBytes(x));
    });
});

m.fn("TimingSafeEqual", (t) => {
    t.it("compares equal/unequal/different-length buffers and strings in constant time", (a) => {
        a.expect(Cr.timingSafeEqual("abc", "abc")).toBe(true);
        a.expect(Cr.timingSafeEqual("abc", encoder.encode("abc"))).toBe(true);
        a.expect(Cr.timingSafeEqual("abc", "abd")).toBe(false);
        a.expect(Cr.timingSafeEqual("abc", "ab")).toBe(false);
        a.expect(Cr.timingSafeEqual(new Uint8Array(0), new Uint8Array(0))).toBe(true);
        verify.hostileArgs(a, (x) => Cr.timingSafeEqual(x, "abc"));
    });
});

// ---- JWT -------------------------------------------------------------------

m.fn("JWTSign", (t) => {
    t.it("signs HS256, RS256, and ES256 tokens verifiable by JWTVerify", (a) => {
        const payload = { sub: "user-42", role: "admin" };

        const hs = Cr.jwtSign(payload, "super-secret-key", { alg: "HS256" });
        a.expect(hs.split(".")).toHaveLength(3);
        a.expect(Cr.jwtVerify(hs, "super-secret-key", { algorithms: ["HS256"] })).toEqual(payload);

        const rsa = getRsa2048();
        const rs = Cr.jwtSign(payload, rsa.privateKey, { alg: "RS256" });
        a.expect(Cr.jwtVerify(rs, rsa.publicKey, { algorithms: ["RS256"] })).toEqual(payload);

        const ec = getEc256();
        const es = Cr.jwtSign(payload, ec.privateKey, { alg: "ES256" });
        a.expect(Cr.jwtVerify(es, ec.publicKey, { algorithms: ["ES256"] })).toEqual(payload);

        a.expect(() => Cr.jwtSign(payload, "k", { alg: "HS256\0" })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => Cr.jwtSign(payload, x, { alg: "HS256" }));
    });
});

m.fn("JWTVerify", (t) => {
    t.it("rejects tampered tokens, alg:none, crit headers, and algorithm mismatch", (a) => {
        const secret = "jwt-verify-secret";
        const tok = Cr.jwtSign({ sub: "alice" }, secret, { alg: "HS256" });
        const parts = tok.split(".");
        const tamperedPayload = `${parts[0]}.${base64url(JSON.stringify({ sub: "mallory" }))}.${parts[2]}`;
        const algNone = `${base64url(JSON.stringify({ alg: "none", typ: "JWT" }))}.${parts[1]}.`;
        const critHdr = `${base64url(JSON.stringify({ alg: "HS256", crit: ["exp"] }))}.${parts[1]}.${parts[2]}`;

        verify.rejectsAll(a, (bad) => Cr.jwtVerify(bad, secret, { algorithms: ["HS256"] }), [
            tamperedPayload,
            algNone,
            critHdr,
            `${parts[0]}.${parts[1]}.AAAA`,
            "not.a.jwt.at.all",
            "",
        ]);
        a.expect(() => Cr.jwtVerify(algNone, secret, { algorithms: ["none"] })).toThrow();
        a.expect(() => Cr.jwtVerify(tok, secret, { algorithms: ["HS512"] })).toThrow();
        verify.hostileArgs(a, (x) => Cr.jwtVerify(x, secret, { algorithms: ["HS256"] }));
    });
});

// ---- RSA, X509, ECDSA, ECDH ------------------------------------------------

m.fn("RSA", (t) => {
    t.it("supports generate, PKCS#1 v1.5 sign/verify, RSASSA-PSS, and RSA-OAEP seal/open", (a) => {
        const kp = getRsa2048();
        a.expect(kp.privateKey).toStartWith("-----BEGIN");
        a.expect(kp.publicKey).toStartWith("-----BEGIN PUBLIC KEY-----");

        // PKCS#1 v1.5
        const msg = encoder.encode("rsa message");
        const sig = Cr.RSA.sign("sha256", kp.privateKey, msg);
        a.expect(Cr.RSA.verify("sha256", kp.publicKey, msg, sig)).toBe(true);
        a.expect(Cr.RSA.verify("sha256", kp.publicKey, flipByte(msg, 0), sig)).toBe(false);
        a.expect(Cr.RSA.verify("sha256", kp.publicKey, msg, flipByte(sig, 0))).toBe(false);

        // RSASSA-PSS
        const pss = Cr.RSA.signPSS("sha256", kp.privateKey, msg, { saltLen: "auto" });
        a.expect(Cr.RSA.verifyPSS("sha256", kp.publicKey, msg, pss, { saltLen: "auto" })).toBe(true);
        a.expect(Cr.RSA.verifyPSS("sha256", kp.publicKey, msg, flipByte(pss, 0), { saltLen: "auto" })).toBe(false);

        // RSA-OAEP with label
        const pt = encoder.encode("oaep secret");
        const label = encoder.encode("ctx-label");
        const sealed = Cr.RSA.OAEP.seal(kp.publicKey, pt, { md: "sha256", label });
        a.expect(Cr.RSA.OAEP.open(kp.privateKey, sealed, { md: "sha256", label })).toEqual(pt);
        a.expect(() => Cr.RSA.OAEP.open(kp.privateKey, sealed, { md: "sha256", label: "wrong" })).toThrow();
        a.expect(() => Cr.RSA.OAEP.open(kp.privateKey, flipByte(sealed, 0), { md: "sha256", label })).toThrow();
    });
});

m.fn("X509", (t) => {
    t.it("generates self-signed v3 certs and parses subject, SANs, version, and fingerprint", (a) => {
        const kp = getEc256();
        const pem = Cr.X509.generateSelfSigned({
            key: kp.privateKey,
            subject: "example.test",
            days: 30,
            sans: ["example.test", "127.0.0.1", "ops@example.test"],
        });
        a.expect(pem).toStartWith("-----BEGIN CERTIFICATE-----");

        const info = Cr.X509.parse(pem);
        a.expect(info.version).toBe(3);
        a.expect(info.subject).toContain("example.test");
        a.expect(info.issuer).toContain("example.test");
        a.expect(info.fingerprint).toBeTypeOf("string");
        a.expect(info.sans.dns).toContain("example.test");
        a.expect(info.sans.ip).toContain("127.0.0.1");
        a.expect(info.sans.email).toContain("ops@example.test");

        verify.rejectsAll(a, (bad) => Cr.X509.parse(bad), ["", "not a cert"]);
        verify.hostileArgs(a, (x) => Cr.X509.parse(x));
    });
});

m.fn("ECDSA", (t) => {
    t.it("signs and verifies in raw and DER formats across curves and rejects tampering", (a) => {
        const kp = getEc256();
        const msg = encoder.encode("ecdsa message");

        const sigRaw = Cr.ECDSA.sign("sha256", kp.privateKey, msg, { format: "raw" });
        a.expect(sigRaw).toHaveByteLength(64);
        a.expect(Cr.ECDSA.verify("sha256", kp.publicKey, msg, sigRaw, { format: "raw" })).toBe(true);
        a.expect(Cr.ECDSA.verify("sha256", kp.publicKey, msg, flipByte(sigRaw, 0), { format: "raw" })).toBe(false);
        a.expect(Cr.ECDSA.verify("sha256", kp.publicKey, msg, new Uint8Array(63), { format: "raw" })).toBe(false);

        const sigDer = Cr.ECDSA.sign("sha256", kp.privateKey, msg, { format: "der" });
        a.expect(Cr.ECDSA.verify("sha256", kp.publicKey, msg, sigDer, { format: "der" })).toBe(true);
        a.expect(Cr.ECDSA.verify("sha256", kp.publicKey, flipByte(msg, 0), sigDer, { format: "der" })).toBe(false);
    });
});

m.fn("ECDH", (t) => {
    t.it("derives symmetric shared secrets across P-256 and P-384", (a) => {
        for (const [curve, expectedLen] of [["P-256", 32], ["P-384", 48]]) {
            const alice = Cr.ECDH.generate(curve);
            const bob = Cr.ECDH.generate(curve);
            const s1 = Cr.ECDH.derive(alice.privateKey, bob.publicKey);
            const s2 = Cr.ECDH.derive(bob.privateKey, alice.publicKey);
            a.expect(s1).toHaveByteLength(expectedLen);
            a.expect(s1).toEqual(s2);
        }
        verify.hostileArgs(a, (x) => Cr.ECDH.derive(x, getEc256().publicKey));
    });
});

// ---- Re-exported hash functions from dyna:crypto ---------------------------

m.fn("hashReExports", (t) => {
    t.it("exposes every hash/checksum function declared in crypto.d.ts and preserves prototype integrity", (a) => {
        a.expect(Cr.md5Hex("abc")).toBe("900150983cd24fb0d6963f7d28e17f72");
        a.expect(Cr.md5("abc")).toHaveByteLength(16);
        a.expect(Cr.sha1Hex("abc")).toBe("a9993e364706816aba3e25717850c26c9cd0d89d");
        a.expect(Cr.sha1("abc")).toHaveByteLength(20);
        a.expect(Cr.sha224Hex("abc")).toHaveLength(56);
        a.expect(Cr.sha224("abc")).toHaveByteLength(28);
        a.expect(Cr.sha256Hex("abc")).toBe("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        a.expect(Cr.sha256("abc")).toHaveByteLength(32);
        a.expect(Cr.sha384Hex("abc")).toHaveLength(96);
        a.expect(Cr.sha384("abc")).toHaveByteLength(48);
        a.expect(Cr.sha512Hex("abc")).toHaveLength(128);
        a.expect(Cr.sha512("abc")).toHaveByteLength(64);
        a.expect(Cr.crc32("123456789")).toBe(0xcbf43926);
        a.expect(Cr.crc32c("123456789")).toBe(0xe3069283);
        a.expect(Cr.adler32("Wikipedia")).toBe(0x11e60398);
        a.expect(Cr.cdcChunks(new Uint8Array(1024))).toBeInstanceOf(Uint32Array);
        a.expect(Cr.xxHash32("abc")).toBeTypeOf("number");
        a.expect(Cr.xxHash64("abc")).toBeTypeOf("string");
        a.expect(Cr.xxh3_64("abc")).toBeTypeOf("string");
        a.expect(Cr.sha3_224("abc")).toHaveByteLength(28);
        a.expect(Cr.sha3_224Hex("abc")).toHaveLength(56);
        a.expect(Cr.sha3_256("abc")).toHaveByteLength(32);
        a.expect(Cr.sha3_256Hex("abc")).toHaveLength(64);
        a.expect(Cr.sha3_384("abc")).toHaveByteLength(48);
        a.expect(Cr.sha3_384Hex("abc")).toHaveLength(96);
        a.expect(Cr.sha3_512("abc")).toHaveByteLength(64);
        a.expect(Cr.sha3_512Hex("abc")).toHaveLength(128);
        a.expect(Cr.keccak256("abc")).toHaveByteLength(32);
        a.expect(Cr.keccak256Hex("abc")).toHaveLength(64);
        a.expect(Cr.shake128("abc", 16)).toHaveByteLength(16);
        a.expect(Cr.shake128Hex("abc", 16)).toHaveLength(32);
        a.expect(Cr.shake256("abc", 32)).toHaveByteLength(32);
        a.expect(Cr.shake256Hex("abc", 32)).toHaveLength(64);
        a.expect(Cr.blake3("abc")).toHaveByteLength(32);
        a.expect(Cr.blake3Hex("abc")).toHaveLength(64);
        a.expect(Cr.blake2b("abc")).toHaveByteLength(64);
        a.expect(Cr.blake2bHex("abc")).toHaveLength(128);
        a.expect(Cr.blake2s("abc")).toHaveByteLength(32);
        a.expect(Cr.blake2sHex("abc")).toHaveLength(64);
        a.expect(Cr.murmur3_128("abc")).toHaveByteLength(16);
        a.expect(Cr.murmur3_128Hex("abc")).toHaveLength(32);

        verify.prototypeIntegrity(a, () => {
            Cr.sha256Hex("proto");
            Cr.hmac("sha256", "k", "m");
            Cr.timingSafeEqual("a", "a");
        });
    });
});

m.fn("offloadReadLock", (t) => {
    t.it("read-locks input buffers zero-copy during offloaded hashing and unlocks after await", async (a) => {
        const buf = new Uint8Array(1024 * 1024);
        for (let i = 0; i < buf.length; i++) buf[i] = (i * 23 + 3) & 255;
        const refSha = Cr.sha256Hex(buf);
        const refB3 = Cr.blake3Hex(buf);
        const p1 = offload(Cr.sha256Hex, buf);
        const p2 = offload(Cr.blake3Hex, buf);
        a.expect(buf[0]).toBe(3);
        a.expect(() => { buf[0] = 0; }).toThrow(TypeError);
        a.expect(() => buf.buffer.transfer()).toThrow(TypeError);
        const [s, b] = await Promise.all([p1, p2]);
        a.expect(s).toBe(refSha);
        a.expect(b).toBe(refB3);
        buf[0] = 99;
        a.expect(buf[0]).toBe(99);
    });
});

await m.run();
