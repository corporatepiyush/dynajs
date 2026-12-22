// covers: contract dyna:protobuf.* -- function-level spec for Protobuf schema, wire encode/decode, and oneof
import { Proto } from "dyna:protobuf";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:protobuf");
const u8 = (arr) => new Uint8Array(arr);

function hexOf(bytes) {
    return Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
}

function fromHex(h) {
    if (!h) return new Uint8Array(0);
    const out = new Uint8Array(h.length / 2);
    for (let i = 0; i < out.length; i++) out[i] = parseInt(h.slice(i * 2, i * 2 + 2), 16);
    return out;
}

const INNER_SCHEMA = {
    fields: [
        { name: "n", number: 1, type: "int32" },
        { name: "s", number: 2, type: "string" },
    ],
};

const FULL_SCHEMA = {
    fields: [
        { name: "i32", number: 1, type: "int32" },
        { name: "i64", number: 2, type: "int64" },
        { name: "u32", number: 3, type: "uint32" },
        { name: "u64", number: 4, type: "uint64" },
        { name: "s32", number: 5, type: "sint32" },
        { name: "s64", number: 6, type: "sint64" },
        { name: "f32", number: 7, type: "fixed32" },
        { name: "f64", number: 8, type: "fixed64" },
        { name: "sf32", number: 9, type: "sfixed32" },
        { name: "sf64", number: 10, type: "sfixed64" },
        { name: "fl", number: 11, type: "float" },
        { name: "db", number: 12, type: "double" },
        { name: "b", number: 13, type: "bool" },
        { name: "str", number: 14, type: "string" },
        { name: "byt", number: 15, type: "bytes" },
        { name: "en", number: 16, type: "enum" },
        { name: "inner", number: 17, type: "message", message: INNER_SCHEMA },
        { name: "rep_packed", number: 18, type: "int32", repeated: true },
        { name: "rep_unpacked", number: 19, type: "int32", repeated: true, packed: false },
        { name: "rep_str", number: 20, type: "string", repeated: true },
        { name: "mp", number: 21, type: "message", map: true, keyType: "string", valueType: "int32" },
        { name: "choice_str", number: 22, type: "string", oneof: "choice" },
        { name: "choice_num", number: 23, type: "int32", oneof: "choice" },
    ],
};

const fullMessageGen = {
    generate(rng) {
        const msg = {
            i32: rng.int(-2147483648, 2147483647),
            i64: rng.int(-1000000000, 1000000000),
            u32: rng.int(0, 2147483647),
            u64: rng.int(0, 1000000000),
            s32: rng.int(-2147483648, 2147483647),
            s64: rng.int(-1000000000, 1000000000),
            f32: rng.int(0, 2147483647),
            f64: rng.int(0, 1000000000),
            sf32: rng.int(-2147483648, 2147483647),
            sf64: rng.int(-1000000000, 1000000000),
            fl: rng.pick([0, 1.5, -2.25, 3.5, 0.125]),
            db: rng.pick([0, -0.25, 3.141592653589793, 1e12]),
            b: rng.bool(0.5),
            str: rng.utf8(1, 16),
            byt: rng.bytes(1, 12),
            en: rng.int(1, 5),
            inner: { n: rng.int(-1000, 1000) || 1, s: rng.ascii(1, 8) },
            rep_packed: [rng.int(-100, 100), rng.int(-100, 100), rng.int(-100, 100)],
            rep_unpacked: [rng.int(0, 500), rng.int(0, 500)],
            rep_str: [rng.ascii(1, 6), rng.ascii(1, 6)],
            mp: { a: rng.int(-50, 50) || 1, b: rng.int(-50, 50) || -2 },
        };
        if (rng.bool(0.5)) {
            msg.choice_str = rng.ascii(1, 10);
        } else {
            msg.choice_num = rng.int(1, 10000);
        }
        return msg;
    },
    shrink() {
        return [];
    },
};

function makeRecursiveSchema(depth) {
    let s = { fields: [{ name: "leaf", number: 1, type: "int32" }] };
    for (let i = 0; i < depth; i++) {
        s = { fields: [{ name: "sub", number: 1, type: "message", message: s }] };
    }
    return s;
}

function makeNestedWire(depth) {
    let cur = u8([0x08, 0x01]);
    for (let i = 0; i < depth; i++) {
        const len = cur.length;
        const next = new Uint8Array(2 + len);
        next[0] = 0x0a;
        next[1] = len;
        next.set(cur, 2);
        cur = next;
    }
    return cur;
}

m.cls("Proto", (c) => {
    c.fn("encode", (t) => {
        t.it("encodes canonical protobuf wire vectors for varint, zigzag, submessage, packed/unpacked, map, and oneof", (a) => {
            a.expect(hexOf(Proto.encode({ a: 150 }, { fields: [{ name: "a", number: 1, type: "int32" }] }))).toBe("089601");
            a.expect(hexOf(Proto.encode({ a: -2 }, { fields: [{ name: "a", number: 1, type: "int32" }] })))
                .toBe("08feffffffffffffffff01");
            a.expect(hexOf(Proto.encode({ c: -500 }, { fields: [{ name: "c", number: 1, type: "sint32" }] }))).toBe("08e707");
            a.expect(hexOf(Proto.encode({ b: "testing" }, { fields: [{ name: "b", number: 2, type: "string" }] })))
                .toBe("120774657374696e67");

            const nestedSchema = {
                fields: [{ name: "c", number: 3, type: "message", message: { fields: [{ name: "a", number: 1, type: "int32" }] } }],
            };
            a.expect(hexOf(Proto.encode({ c: { a: 150 } }, nestedSchema))).toBe("1a03089601");

            const packedSchema = { fields: [{ name: "e", number: 5, type: "int32", repeated: true }] };
            const unpackedSchema = { fields: [{ name: "e", number: 5, type: "int32", repeated: true, packed: false }] };
            a.expect(hexOf(Proto.encode({ e: [1, 2, 3] }, packedSchema))).toBe("2a03010203");
            a.expect(hexOf(Proto.encode({ e: [1, 2, 3] }, unpackedSchema))).toBe("280128022803");

            // Map with int32 and bool keys
            const mapIntSchema = {
                fields: [{ name: "m", number: 1, type: "message", map: true, keyType: "int32", valueType: "string" }],
            };
            const mapBoolSchema = {
                fields: [{ name: "m", number: 1, type: "message", map: true, keyType: "bool", valueType: "int32" }],
            };
            a.expect(hexOf(Proto.encode({ m: { "7": "seven", "-3": "neg" } }, mapIntSchema)))
                .toBe("0a0908071205736576656e0a1008fdffffffffffffffff0112036e6567");
            a.expect(hexOf(Proto.encode({ m: { "true": 1 } }, mapBoolSchema))).toBe("0a0408011001");

            // Oneof annotation
            const oneofSchema = {
                fields: [
                    { name: "a", number: 22, type: "string", oneof: "c" },
                    { name: "bb", number: 23, type: "int32", oneof: "c" },
                ],
            };
            a.expect(hexOf(Proto.encode({ bb: 77 }, oneofSchema))).toBe("b8014d");
        });

        t.it("rejects invalid schemas, out-of-range numbers, and type mismatches", (a) => {
            const sInt32 = { fields: [{ name: "x", number: 1, type: "int32" }] };
            const sUint32 = { fields: [{ name: "x", number: 1, type: "uint32" }] };
            const sStr = { fields: [{ name: "s", number: 1, type: "string" }] };
            const sBytes = { fields: [{ name: "b", number: 1, type: "bytes" }] };

            a.expect(() => Proto.encode({ x: 2147483648 }, sInt32)).toThrow();
            a.expect(() => Proto.encode({ x: -2147483649 }, sInt32)).toThrow();
            a.expect(() => Proto.encode({ x: -1 }, sUint32)).toThrow();
            a.expect(() => Proto.encode({ x: 4294967296 }, sUint32)).toThrow();
            a.expect(() => Proto.encode({ s: 123 }, sStr)).toThrow();
            a.expect(() => Proto.encode({ b: "not-bytes" }, sBytes)).toThrow();

            // Invalid schema definitions
            verify.rejectsAll(a, (badSchema) => Proto.encode({}, badSchema), [
                null,
                {},
                { fields: "not-array" },
                { fields: [{ name: "a", number: 0, type: "int32" }] },
                { fields: [{ name: "a", number: -1, type: "int32" }] },
                { fields: [{ name: "a", number: 1, type: "unknown_type" }] },
            ]);
        });

        t.it("roundtrips full messages covering every wire type, repeated, map, nested, enum, and oneof", (a) => {
            verify.roundtrip(a, {
                encode: (msg) => Proto.encode(msg, FULL_SCHEMA),
                decode: (wire) => Proto.decode(wire, FULL_SCHEMA),
                gen: fullMessageGen,
                trials: 60,
                seed: 5001,
            });
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            const s = { fields: [{ name: "a", number: 1, type: "int32" }] };
            verify.hostileArgs(a, (x) => Proto.encode({ a: 1 }, x));
            verify.hostileArgs(a, (x) => Proto.encode(x, s));
            verify.prototypeIntegrity(a, () => {
                Proto.encode({ a: 42 }, s);
            });
        });
    });

    c.fn("decode", (t) => {
        t.it("decodes packed/unpacked interchangeably, enforces oneof last-wins, and preserves unknown fields verbatim", (a) => {
            const packed = { fields: [{ name: "rep", number: 18, type: "int32", repeated: true }] };
            const unpacked = { fields: [{ name: "rep", number: 18, type: "int32", repeated: true, packed: false }] };
            a.expect(Proto.decode(fromHex("920103010203"), packed)).toEqual({ rep: [1, 2, 3] });
            a.expect(Proto.decode(fromHex("900101900102900103"), packed)).toEqual({ rep: [1, 2, 3] });
            a.expect(Proto.decode(fromHex("920103010203"), unpacked)).toEqual({ rep: [1, 2, 3] });
            a.expect(Proto.decode(fromHex("920100"), packed)).toEqual({ rep: [] });

            // Oneof is an annotation only; duplicate same-field wire records use last-wins
            const oneofSchema = {
                fields: [
                    { name: "a", number: 1, type: "string", oneof: "choice" },
                    { name: "b", number: 2, type: "int32", oneof: "choice" },
                ],
            };
            const dupScalar = new Uint8Array([
                ...Proto.encode({ b: 11 }, oneofSchema),
                ...Proto.encode({ b: 99 }, oneofSchema),
            ]);
            a.expect(Proto.decode(dupScalar, oneofSchema)).toEqual({ b: 99 });
            const bothWire = new Uint8Array([
                ...Proto.encode({ a: "first" }, oneofSchema),
                ...Proto.encode({ b: 99 }, oneofSchema),
            ]);
            const decodedOneof = Proto.decode(bothWire, oneofSchema);
            a.expect(decodedOneof.a).toBe("first");
            a.expect(decodedOneof.b).toBe(99);

            // Unknown fields are preserved and re-emitted verbatim on re-encode
            const smallSchema = { fields: [{ name: "a", number: 1, type: "int32" }] };
            const withUnknown = fromHex("089601a00605");
            const dec = Proto.decode(withUnknown, smallSchema);
            a.expect(dec).toEqual({ a: 150 });
            const reEncoded = hexOf(Proto.encode(dec, smallSchema));
            a.expect(reEncoded).toContain("a00605");
            a.expect(Proto.decode(fromHex(reEncoded), smallSchema)).toEqual(dec);
        });

        t.it("rejects truncated, malformed, overlong varint, invalid wire type, bad packed fixed32, invalid UTF-8, and depth>64 payloads", (a) => {
            const s = {
                fields: [
                    { name: "i", number: 1, type: "int32" },
                    { name: "s", number: 2, type: "string" },
                    { name: "f", number: 7, type: "fixed32", repeated: true },
                    { name: "d", number: 8, type: "double" },
                ],
            };

            verify.rejectsAll(a, (wire) => Proto.decode(wire, s), [
                // Truncated varint (MSB set with no continuation)
                u8([0x08, 0x80]),
                // Overlong varint (>10 bytes)
                u8([0x08, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x01]),
                // Invalid wire type 6 (field 1, wire type 6 -> 0x0e)
                u8([0x0e, 0x00]),
                // Invalid wire type 7 (field 1, wire type 7 -> 0x0f)
                u8([0x0f, 0x00]),
                // Field number 0 (tag 0x00)
                u8([0x00, 0x01]),
                // Truncated length-delimited string claiming 10 bytes with 2 present
                u8([0x12, 0x0a, 0x61, 0x62]),
                // Invalid UTF-8 in string field
                u8([0x12, 0x02, 0xff, 0xfe]),
                // Truncated fixed64 (double field 8, wire type 1 -> 0x41)
                u8([0x41, 0x01, 0x02, 0x03]),
                // Packed fixed32 payload whose length is not a multiple of 4
                fromHex("3a03010203"),
            ]);

            // Nesting depth > 64 is rejected
            const deepSchema = makeRecursiveSchema(70);
            const deepWire = makeNestedWire(70);
            a.expect(() => Proto.decode(deepWire, deepSchema)).toThrow();
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            const s = { fields: [{ name: "a", number: 1, type: "int32" }] };
            verify.hostileArgs(a, (x) => Proto.decode(x, s));
            verify.hostileArgs(a, (x) => Proto.decode(u8([0x08, 0x01]), x));
            verify.prototypeIntegrity(a, () => {
                Proto.decode(u8([0x08, 0x96, 0x01]), s);
            });
        });
    });
});

m.run();
