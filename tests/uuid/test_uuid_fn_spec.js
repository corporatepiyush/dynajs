// covers: contract dyna:uuid.* -- function-level spec for all UUID v3/v4/v5/v7/v8, codec, compare, nanoID, ulid, and constants
import { describeModule, gen, match, TestRng, verify } from "dyna:test";
import * as uuid from "dyna:uuid";

const UUID_RE = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const ULID_RE = /^[0-9A-HJKMNP-TV-Z]{26}$/;
const NANOID_DEFAULT_RE = /^[A-Za-z0-9_-]+$/;

function hexFromBytes(b) {
    let s = "";
    for (let i = 0; i < b.length; i++) {
        if (i === 4 || i === 6 || i === 8 || i === 10) s += "-";
        s += b[i].toString(16).padStart(2, "0");
    }
    return s;
}

const m = describeModule("dyna:uuid");

m.fn("constants", (t) => {
    t.it("exports canonical RFC 4122 / RFC 9562 constants", (a) => {
        a.expect(uuid.NIL).toBe("00000000-0000-0000-0000-000000000000");
        a.expect(uuid.MAX).toBe("ffffffff-ffff-ffff-ffff-ffffffffffff");
        a.expect(uuid.NAMESPACE_DNS).toBe("6ba7b810-9dad-11d1-80b4-00c04fd430c8");
        a.expect(uuid.NAMESPACE_URL).toBe("6ba7b811-9dad-11d1-80b4-00c04fd430c8");
        a.expect(uuid.NAMESPACE_OID).toBe("6ba7b812-9dad-11d1-80b4-00c04fd430c8");
        a.expect(uuid.NAMESPACE_X500).toBe("6ba7b814-9dad-11d1-80b4-00c04fd430c8");
        for (const c of [uuid.NIL, uuid.MAX, uuid.NAMESPACE_DNS, uuid.NAMESPACE_URL, uuid.NAMESPACE_OID, uuid.NAMESPACE_X500]) {
            a.expect(uuid.validate(c)).toBe(true);
            a.expect(uuid.parse(c)).toBe(c);
        }
    });
});

m.fn("v4", (t) => {
    t.it("generates unique RFC 4122 version-4 strings and 16-byte buffers", (a) => {
        const seen = new Set();
        for (let i = 0; i < 64; i++) {
            const s = uuid.v4();
            a.expect(s).toMatch(UUID_RE);
            a.expect(uuid.version(s)).toBe(4);
            a.expect(uuid.variant(s)).toBe("RFC4122");
            seen.add(s);
        }
        a.expect(seen.size).toBe(64);

        const s2 = uuid.v4({ as: "string" });
        a.expect(s2).toMatch(UUID_RE);
        a.expect(uuid.version(s2)).toBe(4);

        const b = uuid.v4({ as: "bytes" });
        a.expect(b).toBeInstanceOf(Uint8Array);
        a.expect(b).toHaveLength(16);
        a.expect(b[6] >> 4).toBe(4);
        a.expect(b[8] & 0xc0).toBe(0x80);
        a.expect(uuid.version(uuid.fromBytes(b))).toBe(4);
    });

    t.it("rejects unknown or invalid option bags and preserves prototypes", (a) => {
        a.expect(() => uuid.v4({ unknown: 1 })).toThrow(TypeError);
        a.expect(() => uuid.v4({ as: "hex" })).toThrow(TypeError);
        a.expect(() => uuid.v4(null)).toThrow(TypeError);
        a.expect(() => uuid.v4("bytes")).toThrow(TypeError);
        verify.hostileArgs(a, (x) => uuid.v4(x));
        verify.prototypeIntegrity(a, () => {
            uuid.v4();
            uuid.v4({ as: "bytes" });
        });
    });
});

m.fn("v7", (t) => {
    t.it("generates monotonic RFC 9562 version-7 UUIDs in string and bytes forms", (a) => {
        const ids = [];
        for (let i = 0; i < 200; i++) {
            const s = uuid.v7();
            a.expect(s).toMatch(UUID_RE);
            a.expect(uuid.version(s)).toBe(7);
            a.expect(uuid.variant(s)).toBe("RFC4122");
            ids.push(s);
        }
        for (let i = 1; i < ids.length; i++) {
            a.expect(uuid.compare(ids[i - 1], ids[i])).toBe(-1);
            a.ok(ids[i - 1] < ids[i], `lexicographic monotonicity at ${i}`);
        }

        const prevBytes = uuid.v7({ as: "bytes" });
        const nextBytes = uuid.v7({ as: "bytes" });
        a.expect(prevBytes).toBeInstanceOf(Uint8Array);
        a.expect(prevBytes).toHaveLength(16);
        a.expect(prevBytes[6] >> 4).toBe(7);
        a.expect(prevBytes[8] & 0xc0).toBe(0x80);
        a.expect(uuid.compare(uuid.fromBytes(prevBytes), uuid.fromBytes(nextBytes))).toBe(-1);
    });

    t.it("rejects bad options and hostile arguments", (a) => {
        a.expect(() => uuid.v7({ extra: true })).toThrow(TypeError);
        a.expect(() => uuid.v7({ as: "buffer" })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => uuid.v7(x));
        verify.prototypeIntegrity(a, () => { uuid.v7(); });
    });
});

m.fn("v8", (t) => {
    t.it("stamps only version 8 nibble and RFC 4122 variant bits onto caller bytes", (a) => {
        const fill = new Uint8Array(16);
        for (let i = 0; i < 16; i++) fill[i] = 0xff;
        const u = uuid.v8({ fill });
        a.expect(u).toMatch(UUID_RE);
        a.expect(uuid.version(u)).toBe(8);
        a.expect(uuid.variant(u)).toBe("RFC4122");
        const out = uuid.bytes(u);
        for (let i = 0; i < 16; i++) {
            if (i === 6) a.expect(out[i]).toBe(0x8f);
            else if (i === 8) a.expect(out[i]).toBe(0xbf);
            else a.expect(out[i]).toBe(0xff);
        }
        a.expect(fill[6]).toBe(0xff);
        a.expect(fill[8]).toBe(0xff);
    });

    t.property("preserves all non-version/non-variant bits across arbitrary 16-byte inputs", { seed: 808, trials: 100 },
        [gen.bytes({ min: 16, max: 16 })],
        (a, raw) => {
            const u = uuid.v8({ fill: raw });
            const out = uuid.bytes(u);
            for (let i = 0; i < 16; i++) {
                let want = raw[i];
                if (i === 6) want = (want & 0x0f) | 0x80;
                if (i === 8) want = (want & 0x3f) | 0x80;
                a.eq(out[i], want);
            }
        }
    );

    t.it("rejects wrong byte lengths, unknown keys, and hostile inputs", (a) => {
        verify.boundaries(a, [0, 1, 15, 17, 32], (len) => {
            a.expect(() => uuid.v8({ fill: new Uint8Array(len) })).toThrow(RangeError);
        });
        a.expect(() => uuid.v8({})).toThrow(TypeError);
        a.expect(() => uuid.v8({ fill: new Uint8Array(16), extra: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => uuid.v8(x));
        verify.hostileArgs(a, (x) => uuid.v8({ fill: x }));
    });
});

m.fn("v3", (t) => {
    t.param("matches RFC 4122 / RFC 9562 known test vectors", [
        { ns: uuid.NAMESPACE_DNS, name: "www.example.com", want: "5df41881-3aed-3515-88a7-2f4a814cf09e" },
        { ns: uuid.NAMESPACE_DNS, name: "python.org", want: "6fa459ea-ee8a-3ca4-894e-db77e160355e" },
        { ns: uuid.NAMESPACE_URL, name: "https://example.com/", want: "b9dcdff8-af4a-365d-8043-0f8361942709" },
    ], (a, row) => {
        const got = uuid.v3(row.ns, row.name);
        a.expect(got).toMatch(UUID_RE);
        a.expect(uuid.version(got)).toBe(3);
        a.expect(uuid.variant(got)).toBe("RFC4122");
        a.expect(got).toBe(row.want);
        a.expect(uuid.v3(uuid.bytes(row.ns), new TextEncoder().encode(row.name))).toBe(got);
    });

    t.it("is deterministic and rejects malformed namespaces and hostile inputs", (a) => {
        a.expect(uuid.v3(uuid.NIL, "")).toBe(uuid.v3(uuid.NIL, new Uint8Array(0)));
        a.expect(() => uuid.v3("not-a-uuid", "a")).toThrow(SyntaxError);
        a.expect(() => uuid.v3(new Uint8Array(15), "a")).toThrow(TypeError);
        verify.hostileArgs(a, (x) => uuid.v3(x, "name"));
        verify.hostileArgs(a, (x) => uuid.v3(uuid.NAMESPACE_DNS, x));
    });
});

m.fn("v5", (t) => {
    t.param("matches RFC 4122 / RFC 9562 known test vectors", [
        { ns: uuid.NAMESPACE_DNS, name: "www.example.com", want: "2ed6657d-e927-568b-95e1-2665a8aea6a2" },
        { ns: uuid.NAMESPACE_DNS, name: "python.org", want: "886313e1-3b8a-5372-9b90-0c9aee199e5d" },
    ], (a, row) => {
        const got = uuid.v5(row.ns, row.name);
        a.expect(got).toBe(row.want);
        a.expect(uuid.version(got)).toBe(5);
        a.expect(uuid.variant(got)).toBe("RFC4122");
        a.expect(uuid.v5(uuid.bytes(row.ns), new TextEncoder().encode(row.name))).toBe(row.want);
    });

    t.it("distinguishes namespaces and rejects bad inputs", (a) => {
        a.expect(uuid.v5(uuid.NAMESPACE_DNS, "x")).not.toBe(uuid.v5(uuid.NAMESPACE_URL, "x"));
        a.expect(uuid.v5(uuid.NAMESPACE_OID, "")).toBe(uuid.v5(uuid.NAMESPACE_OID, new Uint8Array(0)));
        a.expect(() => uuid.v5("bad", "x")).toThrow(SyntaxError);
        a.expect(() => uuid.v5(new Uint8Array(17), "x")).toThrow(TypeError);
        verify.hostileArgs(a, (x) => uuid.v5(x, "name"));
        verify.hostileArgs(a, (x) => uuid.v5(uuid.NAMESPACE_DNS, x));
    });
});

m.fn("parse", (t) => {
    const canon = "6ba7b810-9dad-11d1-80b4-00c04fd430c8";
    t.param("normalizes all accepted UUID string forms to canonical lowercase", [
        canon,
        canon.toUpperCase(),
        `{${canon}}`,
        `{${canon.toUpperCase()}}`,
        `urn:uuid:${canon}`,
        `URN:UUID:${canon.toUpperCase()}`,
        canon.replaceAll("-", ""),
        canon.replaceAll("-", "").toUpperCase(),
    ], (a, input) => {
        a.expect(uuid.parse(input)).toBe(canon);
    });

    t.param("rejects malformed UUID strings", [
        "",
        "6ba7b810-9dad-11d1-80b4-00c04fd430c",
        "6ba7b810-9dad-11d1-80b4-00c04fd430c80",
        "6ba7b810-9dad-11d1-80b4-00c04fd430cg",
        "6ba7b810_9dad_11d1_80b4_00c04fd430c8",
        `{${canon}`,
        `${canon}}`,
        `urn:uuid:${canon}\0`,
        ` ${canon}`,
        `${canon} `,
    ], (a, bad) => {
        a.expect(() => uuid.parse(bad)).toThrow(SyntaxError);
    });

    t.it("handles hostile arguments cleanly", (a) => {
        verify.hostileArgs(a, (x) => uuid.parse(x));
    });
});

m.fn("validate", (t) => {
    const canon = "550e8400-e29b-41d4-a716-446655440000";
    t.param("returns true for accepted forms and false for everything else", [
        { input: canon, want: true },
        { input: canon.toUpperCase(), want: true },
        { input: `{${canon}}`, want: true },
        { input: `urn:uuid:${canon}`, want: true },
        { input: canon.replaceAll("-", ""), want: true },
        { input: uuid.NIL, want: true },
        { input: uuid.MAX, want: true },
        { input: "", want: false },
        { input: "not-a-uuid", want: false },
        { input: `${canon}\0`, want: false },
        { input: null, want: false },
        { input: undefined, want: false },
        { input: 12345, want: false },
        { input: {}, want: false },
        { input: new Uint8Array(16), want: false },
    ], (a, row) => {
        a.expect(uuid.validate(row.input)).toBe(row.want);
    });

    t.it("never throws on hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => {
            const res = uuid.validate(x);
            a.eq(typeof res, "boolean");
            return res;
        });
    });
});

m.fn("version", (t) => {
    t.param("extracts the version nibble (0..15)", [
        { u: uuid.NIL, want: 0 },
        { u: uuid.NAMESPACE_DNS, want: 1 },
        { u: uuid.v3(uuid.NAMESPACE_DNS, "a"), want: 3 },
        { u: uuid.v4(), want: 4 },
        { u: uuid.v5(uuid.NAMESPACE_DNS, "a"), want: 5 },
        { u: uuid.v7(), want: 7 },
        { u: uuid.v8({ fill: new Uint8Array(16) }), want: 8 },
        { u: uuid.MAX, want: 15 },
    ], (a, row) => {
        a.expect(uuid.version(row.u)).toBe(row.want);
    });

    t.it("throws on malformed strings and hostile arguments", (a) => {
        a.expect(() => uuid.version("invalid")).toThrow(SyntaxError);
        verify.hostileArgs(a, (x) => uuid.version(x));
    });
});

m.fn("variant", (t) => {
    t.param("classifies NCS, RFC4122, Microsoft, and Future variants", [
        { byte8: 0x00, want: "NCS" },
        { byte8: 0x7f, want: "NCS" },
        { byte8: 0x80, want: "RFC4122" },
        { byte8: 0xbf, want: "RFC4122" },
        { byte8: 0xc0, want: "Microsoft" },
        { byte8: 0xdf, want: "Microsoft" },
        { byte8: 0xe0, want: "Future" },
        { byte8: 0xff, want: "Future" },
    ], (a, row) => {
        const b = new Uint8Array(16);
        b[8] = row.byte8;
        a.expect(uuid.variant(uuid.fromBytes(b))).toBe(row.want);
    });

    t.it("throws on malformed strings and hostile arguments", (a) => {
        a.expect(() => uuid.variant("invalid")).toThrow(SyntaxError);
        verify.hostileArgs(a, (x) => uuid.variant(x));
    });
});

m.fn("bytes", (t) => {
    t.it("decodes canonical and alternate UUID forms to 16 raw bytes", (a) => {
        const nilBytes = uuid.bytes(uuid.NIL);
        a.expect(nilBytes).toBeInstanceOf(Uint8Array);
        a.expect(nilBytes).toHaveLength(16);
        a.expect(Array.from(nilBytes).every((x) => x === 0)).toBe(true);

        const maxBytes = uuid.bytes(uuid.MAX);
        a.expect(Array.from(maxBytes).every((x) => x === 0xff)).toBe(true);

        const u = uuid.v4();
        a.expect(uuid.bytes(`{${u.toUpperCase()}}`)).toEqual(uuid.bytes(u));
        a.expect(() => uuid.bytes("bad")).toThrow(SyntaxError);
        verify.hostileArgs(a, (x) => uuid.bytes(x));
    });
});

m.fn("fromBytes", (t) => {
    t.property("roundtrips fromBytes(bytes(u)) === u and bytes(fromBytes(b)) === b", { seed: 4122, trials: 200 },
        [gen.bytes({ min: 16, max: 16 })],
        (a, raw) => {
            const u = uuid.fromBytes(raw);
            a.match(u, UUID_RE);
            a.eq(u, hexFromBytes(raw));
            a.deep(uuid.bytes(u), raw);
            a.eq(uuid.fromBytes(uuid.bytes(u)), u);
        }
    );

    t.it("supports subarray views and rejects wrong lengths or hostile inputs", (a) => {
        const backing = new Uint8Array(32);
        for (let i = 0; i < 32; i++) backing[i] = i;
        const sub = backing.subarray(4, 20);
        a.expect(uuid.fromBytes(sub)).toBe(hexFromBytes(sub));

        verify.boundaries(a, [0, 1, 15, 17, 32], (len) => {
            a.expect(() => uuid.fromBytes(new Uint8Array(len))).toThrow(RangeError);
        });
        verify.hostileArgs(a, (x) => uuid.fromBytes(x));
    });
});

m.fn("compare", (t) => {
    t.it("orders UUIDs identically to unsigned lexicographic byte order", (a) => {
        a.expect(uuid.compare(uuid.NIL, uuid.NIL)).toBe(0);
        a.expect(uuid.compare(uuid.NIL, uuid.MAX)).toBe(-1);
        a.expect(uuid.compare(uuid.MAX, uuid.NIL)).toBe(1);
        const u = uuid.v4();
        a.expect(uuid.compare(u, `{${u.toUpperCase()}}`)).toBe(0);
        a.expect(uuid.compare(u, `urn:uuid:${u}`)).toBe(0);
    });

    t.it("matches byte-wise reference oracle across random UUID pairs", (a) => {
        verify.differential(a, {
            impl: ([x, y]) => uuid.compare(uuid.fromBytes(x), uuid.fromBytes(y)),
            oracle: ([x, y]) => {
                for (let i = 0; i < 16; i++) {
                    if (x[i] < y[i]) return -1;
                    if (x[i] > y[i]) return 1;
                }
                return 0;
            },
            gen: gen.array(gen.bytes({ min: 16, max: 16 }), { min: 2, max: 2 }),
            trials: 150,
            seed: 9562,
        });
    });

    t.it("rejects invalid UUIDs and hostile inputs", (a) => {
        a.expect(() => uuid.compare("bad", uuid.NIL)).toThrow(TypeError);
        a.expect(() => uuid.compare(uuid.NIL, "bad")).toThrow(TypeError);
        verify.hostileArgs(a, (x) => uuid.compare(x, uuid.NIL));
        verify.hostileArgs(a, (x) => uuid.compare(uuid.NIL, x));
    });
});

m.fn("nanoID", (t) => {
    t.it("generates URL-safe IDs of default length 21 and boundary lengths 1..4096", (a) => {
        const def = uuid.nanoID();
        a.expect(def).toHaveLength(21);
        a.expect(def).toMatch(NANOID_DEFAULT_RE);

        verify.boundaries(a, [1, 2, 21, 64, 4096], (size) => {
            const id = uuid.nanoID(size);
            a.eq(id.length, size);
            a.match(id, NANOID_DEFAULT_RE);
        });
    });

    t.it("rejects out-of-range sizes, non-integers, and hostile arguments", (a) => {
        verify.boundaries(a, [0, -1, 4097, 1.5, NaN, Infinity, -Infinity], (badSize) => {
            a.expect(() => uuid.nanoID(badSize)).toThrow(RangeError);
        });
        verify.hostileArgs(a, (x) => uuid.nanoID(x));
        verify.prototypeIntegrity(a, () => { uuid.nanoID(16); });
    });
});

m.fn("nanoIDAlphabet", (t) => {
    t.it("draws exclusively from caller-supplied ASCII alphabet", (a) => {
        const alpha = "0123456789abcdef";
        const id = uuid.nanoIDAlphabet(alpha, 128);
        a.expect(id).toHaveLength(128);
        a.expect(id).toMatch(/^[0-9a-f]{128}$/);

        const bin = uuid.nanoIDAlphabet("01", 64);
        a.expect(bin).toHaveLength(64);
        a.expect(bin).toMatch(/^[01]{64}$/);

        const defLen = uuid.nanoIDAlphabet("ab");
        a.expect(defLen).toHaveLength(21);
    });

    t.it("rejects bad alphabet lengths, non-ASCII alphabets, bad sizes, and hostile args", (a) => {
        a.expect(() => uuid.nanoIDAlphabet("", 10)).toThrow(RangeError);
        a.expect(() => uuid.nanoIDAlphabet("a", 10)).toThrow(RangeError);
        a.expect(() => uuid.nanoIDAlphabet("a".repeat(257), 10)).toThrow(RangeError);
        a.expect(() => uuid.nanoIDAlphabet("ab\u00e9", 10)).toThrow(TypeError);
        a.expect(() => uuid.nanoIDAlphabet("ab", 0)).toThrow(RangeError);
        a.expect(() => uuid.nanoIDAlphabet("ab", 4097)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => uuid.nanoIDAlphabet(x, 10));
        verify.hostileArgs(a, (x) => uuid.nanoIDAlphabet("abcd", x));
    });
});

m.fn("ulid", (t) => {
    t.it("generates valid 26-char Crockford Base32 ULIDs and monotonic same-ms sequences", (a) => {
        const u = uuid.ulid();
        a.expect(u).toMatch(ULID_RE);

        const ts = 1700000000123;
        const uAt = uuid.ulid(ts);
        a.expect(uAt).toMatch(ULID_RE);
        a.expect(uuid.ulidTime(uAt)).toBe(ts);

        const uBig = uuid.ulid(BigInt(ts));
        a.expect(uuid.ulidTime(uBig)).toBe(ts);

        const seq = [];
        for (let i = 0; i < 128; i++) {
            seq.push(uuid.ulid(ts, { monotonic: true }));
        }
        a.expect(seq).toBeSorted((x, y) => (x < y ? -1 : x > y ? 1 : 0));
        a.expect(seq).toHaveUniqueElements();
        for (let i = 1; i < seq.length; i++) {
            a.ok(seq[i - 1] < seq[i], `strict monotonic ulid at ${i}`);
            a.eq(uuid.ulidTime(seq[i]), ts);
        }
    });

    t.it("handles timestamp boundaries and rejects invalid options/timestamps", (a) => {
        const zero = uuid.ulid(0);
        a.expect(uuid.ulidTime(zero)).toBe(0);
        a.expect(zero).toStartWith("0000000000");

        const maxMs = 281474976710655; // 2^48 - 1
        const maxU = uuid.ulid(maxMs);
        a.expect(uuid.ulidTime(maxU)).toBe(maxMs);
        a.expect(maxU).toStartWith("7ZZZZZZZZZ");

        a.expect(() => uuid.ulid(-1)).toThrow(RangeError);
        a.expect(() => uuid.ulid(maxMs + 1)).toThrow(RangeError);
        a.expect(() => uuid.ulid(0, { unknown: true })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => uuid.ulid(x));
        verify.hostileArgs(a, (x) => uuid.ulid(1000, x));
        verify.prototypeIntegrity(a, () => { uuid.ulid(1000, { monotonic: false }); });
    });
});

m.fn("ulidTime", (t) => {
    t.property("roundtrips timestamps across the full 48-bit millisecond range", { seed: 2026, trials: 120 },
        [gen.int(0, 2000000000)],
        (a, sec) => {
            const ms = sec * 1000 + (sec % 1000);
            const u = uuid.ulid(ms);
            a.eq(uuid.ulidTime(u), ms);
            a.eq(uuid.ulidTime(u.toLowerCase()), ms);
        }
    );

    t.it("rejects malformed ULIDs and hostile arguments", (a) => {
        const rng = new TestRng(55);
        a.expect({ id: uuid.ulid(), n: rng.int(1, 5) }).toEqual({
            id: match.stringMatching(ULID_RE),
            n: match.predicate((v) => v >= 1 && v <= 5, "1..5"),
        });
        verify.boundaries(a, [
            "",
            "01ARZ3NDEKTSV4RRFFQ69G5FA",
            "01ARZ3NDEKTSV4RRFFQ69G5FAVV",
            "01ARZ3NDEKTSV4RRFFQ69G5F\x00V",
            "01ARZ3NDEKTSV4RRFFQ69G5FA!",
        ], (bad) => {
            a.expect(() => uuid.ulidTime(bad)).toThrow(TypeError);
        });
        verify.hostileArgs(a, (x) => uuid.ulidTime(x));
    });
});

m.run();
