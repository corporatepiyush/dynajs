// covers: contract dyna:encoding.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, EDGE_BYTES, sanScale } from "../lib/parametric.js";
import * as E from "dyna:encoding";

const t = suite("encoding-parametric");
const tr = createTracker("encoding");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.test("byte<->text codecs and *Into variants round-trip sweep", (a) => {
    const rng = makeRng(1201);
    const td = new TextDecoder();
    const samples = [...EDGE_BYTES];
    for (let i = 0; i < sanScale(60, 25); i++) {
        samples.push(rng.bytes(rng.range(0, 64)));
    }
    samples.push(new Uint8Array([0, 0, 0, 1, 2, 3]));
    samples.push(new Uint8Array([0, 0, 0, 0]));

    for (const raw of samples) {
        const n = raw.length;
        const hex = E.hexEncode(raw);
        a.eq(hex.length, n * 2);
        a.ok(bytesEq(E.hexDecode(hex), raw));
        const hexBuf = new Uint8Array(n * 2);
        a.eq(E.hexEncodeInto(raw, hexBuf), n * 2);
        a.eq(td.decode(hexBuf), hex);
        const hexOut = new Uint8Array(n);
        a.eq(E.hexDecodeInto(hex, hexOut), n);
        a.ok(bytesEq(hexOut, raw));

        const b64 = E.base64Encode(raw);
        a.ok(bytesEq(E.base64Decode(b64), raw));
        const b64Cap = 4 * Math.ceil(n / 3);
        const b64Buf = new Uint8Array(b64Cap);
        const b64N = E.base64EncodeInto(raw, b64Buf);
        a.eq(td.decode(b64Buf.subarray(0, b64N)), b64);
        const b64Out = new Uint8Array(Math.max(0, 3 * (b64.length / 4)));
        const b64DecN = E.base64DecodeInto(b64, b64Out);
        a.ok(bytesEq(b64Out.subarray(0, b64DecN), raw));

        const b64u = E.base64URLEncode(raw);
        a.ok(bytesEq(E.base64URLDecode(b64u), raw));
        const b64uBuf = new Uint8Array(b64Cap);
        const b64uN = E.base64UrlEncodeInto(raw, b64uBuf);
        a.eq(td.decode(b64uBuf.subarray(0, b64uN)), b64u);
        const b64uOut = new Uint8Array(3 * Math.floor((b64u.length + 3) / 4));
        const b64uDecN = E.base64UrlDecodeInto(b64u, b64uOut);
        a.ok(bytesEq(b64uOut.subarray(0, b64uDecN), raw));

        const b32 = E.base32Encode(raw);
        a.ok(bytesEq(E.base32Decode(b32), raw));
        const b32Buf = new Uint8Array(Math.floor((n + 4) / 5) * 8);
        const b32N = E.base32EncodeInto(raw, b32Buf);
        a.eq(td.decode(b32Buf.subarray(0, b32N)), b32);
        const b32Out = new Uint8Array((b32.length / 8) * 5);
        const b32DecN = E.base32DecodeInto(b32, b32Out);
        a.ok(bytesEq(b32Out.subarray(0, b32DecN), raw));

        const b32h = E.base32HexEncode(raw);
        a.ok(bytesEq(E.base32HexDecode(b32h), raw));
        const b32hBuf = new Uint8Array(Math.floor((n + 4) / 5) * 8);
        const b32hN = E.base32HexEncodeInto(raw, b32hBuf);
        a.eq(td.decode(b32hBuf.subarray(0, b32hN)), b32h);
        const b32hOut = new Uint8Array((b32h.length / 8) * 5);
        const b32hDecN = E.base32HexDecodeInto(b32h, b32hOut);
        a.ok(bytesEq(b32hOut.subarray(0, b32hDecN), raw));

        const b85 = E.base85Encode(raw);
        a.ok(bytesEq(E.base85Decode(b85), raw));
        const b85Buf = new Uint8Array(Math.floor((n + 3) / 4) * 5);
        const b85N = E.base85EncodeInto(raw, b85Buf);
        a.eq(td.decode(b85Buf.subarray(0, b85N)), b85);
        const b85Out = new Uint8Array(4 * b85.length);
        const b85DecN = E.base85DecodeInto(b85, b85Out);
        a.ok(bytesEq(b85Out.subarray(0, b85DecN), raw));

        const b58 = E.base58Encode(raw);
        a.ok(bytesEq(E.base58Decode(b58), raw));
        const b58Buf = new Uint8Array(Math.floor((n * 8) / 5) + 2);
        const b58N = E.base58EncodeInto(raw, b58Buf);
        a.eq(td.decode(b58Buf.subarray(0, b58N)), b58);
        const b58Out = new Uint8Array(b58.length + 1);
        const b58DecN = E.base58DecodeInto(b58, b58Out);
        a.ok(bytesEq(b58Out.subarray(0, b58DecN), raw));

        const b58c = E.base58CheckEncode(raw);
        a.ok(bytesEq(E.base58CheckDecode(b58c), raw));
        const b58cBuf = new Uint8Array(Math.floor(((n + 4) * 8) / 5) + 2);
        const b58cN = E.base58CheckEncodeInto(raw, b58cBuf);
        a.eq(td.decode(b58cBuf.subarray(0, b58cN)), b58c);
        const b58cOut = new Uint8Array(b58c.length + 1);
        const b58cDecN = E.base58CheckDecodeInto(b58c, b58cOut);
        a.ok(bytesEq(b58cOut.subarray(0, b58cDecN), raw));

        const alpha = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
        const bx = E.baseXEncode(raw, alpha);
        a.ok(bytesEq(E.baseXDecode(bx, alpha), raw));

        tr.hitN("roundtrip", 9, "codecs");
    }

    a.eq(E.base64Encode("é"), "w6k=");
    a.throws(() => E.hexDecode("abc"), SyntaxError);
    a.throws(() => E.hexDecode("zz"), SyntaxError);
    a.throws(() => E.base64URLDecode("aaaaa"), SyntaxError);
    a.throws(() => E.base64URLDecode("ab+c"), SyntaxError);
    a.throws(() => E.base32Decode("!!!!"), SyntaxError);
    a.throws(() => E.base58Decode("0OIl"), SyntaxError);
    a.throws(() => E.base58CheckDecode("111"), SyntaxError);
    a.throws(() => E.hexEncodeInto(new Uint8Array(4), new Uint8Array(7)), RangeError);
    a.throws(() => E.base64EncodeInto(new Uint8Array(3), new Uint8Array(3)), RangeError);
    tr.hitN("error", 9, "codecs.errors");
});

t.test("varints: putUvarint, putVarint, uvarint, varint, appendUvarint, uvarintAt, varintAt", (a) => {
    const uVals = [
        0, 1, 127, 128, 255, 16383, 16384, 0xffffffff,
        Number.MAX_SAFE_INTEGER, 9007199254740992n, (1n << 64n) - 1n,
    ];
    for (const v of uVals) {
        const enc = E.putUvarint(v);
        const [dec, read] = E.uvarint(enc);
        a.eq(read, enc.length);
        a.eq(dec, v);

        const buf = new Uint8Array(32);
        const end = E.appendUvarint(buf, v, 5);
        a.eq(end, 5 + enc.length);
        a.eq(E.uvarintAt(buf, 5), v);
        tr.hitN("roundtrip", 2, "uvarint");
    }

    const sVals = [
        0, 1, -1, 63, -64, 64, -65, 8191, -8192,
        0x7fffffff, -0x80000000, Number.MAX_SAFE_INTEGER, Number.MIN_SAFE_INTEGER,
        (1n << 62n), -(1n << 62n),
    ];
    for (const v of sVals) {
        const enc = E.putVarint(v);
        const [dec, read] = E.varint(enc);
        a.eq(read, enc.length);
        a.eq(dec, v);
        const padded = new Uint8Array(enc.length + 4);
        padded.set(enc, 3);
        a.eq(E.varintAt(padded, 3), v);
        tr.hitN("roundtrip", 2, "varint");
    }

    a.throws(() => E.appendUvarint(new Uint8Array(1), 300, 0), RangeError);
    a.eq(E.uvarintAt(new Uint8Array([0x80]), 0), 0);
    a.throws(() => E.uvarintAt(new Uint8Array(11).fill(0x80), 0), RangeError);
    tr.hitN("error", 3, "varint.errors");
});

t.test("detectEncoding, json5Parse/json5Stringify, stableStringify, JSONPath, qrEncode/qrToString", (a) => {
    const u8 = new TextEncoder().encode("Hello café 日本語");
    a.eq(typeof E.detectEncoding(u8), "string");
    const utf8Bom = new Uint8Array([0xef, 0xbb, 0xbf, 0x41, 0x42]);
    a.ok(E.detectEncoding(utf8Bom).toLowerCase().includes("utf"));
    a.throws(() => E.detectEncoding(utf8Bom, { allowList: ["ascii"] }), TypeError);
    tr.hitN("edge", 3, "detectEncoding");

    const j5 = E.json5Parse("{ // comment\n  unquoted: 'hello', trailing: [1, 2,], hex: 0x10, inf: Infinity, nan: NaN, }");
    a.eq(j5.unquoted, "hello");
    a.deep(j5.trailing, [1, 2]);
    a.eq(j5.hex, 16);
    a.eq(j5.inf, Infinity);
    a.ok(Number.isNaN(j5.nan));
    const j5s = E.json5Stringify({ a: 1, b: [true, "x"], c: NaN, d: -Infinity }, { indent: 2 });
    const j5b = E.json5Parse(j5s);
    a.eq(j5b.a, 1);
    a.deep(j5b.b, [true, "x"]);
    a.ok(Number.isNaN(j5b.c));
    a.eq(j5b.d, -Infinity);
    a.throws(() => E.json5Parse("[".repeat(260) + "]".repeat(260)), RangeError);
    tr.hitN("roundtrip", 4, "json5");

    const s1 = E.stableStringify({ b: 1, a: 2, c: { z: true, m: [3, 1, 2] } });
    const s2 = E.stableStringify({ c: { m: [3, 1, 2], z: true }, a: 2, b: 1 }, { indent: 4 });
    a.eq(s1, s2);
    a.eq(s1, '{"a":2,"b":1,"c":{"m":[3,1,2],"z":true}}');
    a.throws(() => E.stableStringify({ x: NaN }), Error);
    a.throws(() => E.stableStringify({ x: Infinity }), Error);
    tr.hitN("invariant", 3, "stableStringify");

    const store = {
        store: {
            book: [
                { author: "Alice", price: 8.95 },
                { author: "Bob", price: 12.99 },
                { author: "Carol", price: 22.99 },
            ],
        },
    };
    const jpAll = new E.JSONPath("$.store.book[*].author");
    a.deep(jpAll.all(store), ["Alice", "Bob", "Carol"]);
    a.eq(jpAll.first(store), "Alice");
    a.deep(jpAll.paths(store), [
        "$['store']['book'][0]['author']",
        "$['store']['book'][1]['author']",
        "$['store']['book'][2]['author']",
    ]);
    const jpFilt = new E.JSONPath("$.store.book[?@.price < 15].author");
    a.deep(jpFilt.all(store), ["Alice", "Bob"]);
    const jpMiss = new E.JSONPath("$.missing");
    a.eq(jpMiss.first(store), undefined);
    a.throws(() => new E.JSONPath("$["), Error);
    tr.hitN("edge", 6, "JSONPath");

    for (const ecc of ["L", "M", "Q", "H"]) {
        const qr = E.qrEncode("https://example.com/" + ecc, { ecc });
        a.ok(qr.version >= 1 && qr.version <= 40);
        a.eq(qr.size, 17 + 4 * qr.version);
        a.eq(qr.modules.length, qr.size * qr.size);
        const qstr = E.qrToString("https://example.com/" + ecc, { ecc });
        a.ok(typeof qstr === "string" && qstr.length > 0);
        tr.hitN("edge", 2, "qrEncode/qrToString");
    }
    a.throws(() => E.qrEncode("hi", { version: 41 }), RangeError);
    a.throws(() => E.qrEncode("hi", { mask: 8 }), RangeError);
    tr.hitN("error", 2, "qr.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
