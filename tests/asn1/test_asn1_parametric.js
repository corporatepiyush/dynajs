// covers: contract dyna:asn1.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { ASN1 } from "dyna:asn1";

const t = suite("asn1-parametric");
const tr = createTracker("asn1");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.test("ASN1 builders, encode, decode (ByteSource & SharedArrayBuffer), and error bounds", (a) => {
    const rng = makeRng(2701);
    const tree = ASN1.seq([
        ASN1.int(0),
        ASN1.int(127),
        ASN1.int(128),
        ASN1.int(-1),
        ASN1.int(-129),
        ASN1.int(9007199254740993n),
        ASN1.int(-9007199254740993n),
        ASN1.bool(true),
        ASN1.bool(false),
        ASN1.null(),
        ASN1.octets(new Uint8Array([0, 1, 2, 255])),
        ASN1.bitString(new Uint8Array([0xf0, 0xa8]), 3),
        ASN1.oid("1.2.840.113549.1.1.11"),
        ASN1.utf8("hello café 日本語"),
        ASN1.ia5String("user@example.com"),
        ASN1.bmpString("BMP café Ω"),
        ASN1.universalString("Uni 😀"),
        ASN1.printable("Printable 123"),
        ASN1.utcTime("260501120000Z"),
        ASN1.generalizedTime("20260501120000Z"),
        ASN1.set([ASN1.int(1), ASN1.int(2)]),
        ASN1.context(0, new Uint8Array([0xaa, 0xbb])),
        ASN1.contextC(1, [ASN1.utf8("tagged")]),
    ]);

    const der = ASN1.encode(tree);
    a.ok(der instanceof Uint8Array && der.length > 0);
    const dec = ASN1.decode(der);
    a.eq(dec.constructed, true);
    a.eq(dec.value.length, 23);
    a.eq(dec.value[0].value, 0);
    a.eq(dec.value[2].value, 128);
    a.eq(dec.value[3].value, -1);
    a.eq(dec.value[5].value, 9007199254740993n);
    a.eq(dec.value[6].value, -9007199254740993n);
    a.eq(dec.value[7].value, true);
    a.eq(dec.value[8].value, false);
    a.eq(dec.value[9].value, null);
    a.ok(bytesEq(dec.value[10].value, new Uint8Array([0, 1, 2, 255])));
    a.eq(dec.value[11].value.unused, 3);
    a.ok(bytesEq(dec.value[11].value.bytes, new Uint8Array([0xf0, 0xa8])));
    a.eq(dec.value[12].value, "1.2.840.113549.1.1.11");
    a.eq(dec.value[13].value, "hello café 日本語");
    a.eq(dec.value[14].value, "user@example.com");
    a.eq(dec.value[15].value, "BMP café Ω");
    a.eq(dec.value[16].value, "Uni 😀");
    a.eq(dec.value[17].value, "Printable 123");
    a.eq(dec.value[18].value, "260501120000Z");
    a.eq(dec.value[19].value, "20260501120000Z");
    a.eq(dec.value[20].value.length, 2);
    a.ok(bytesEq(dec.value[21].value, new Uint8Array([0xaa, 0xbb])));
    a.eq(dec.value[22].constructed, true);
    a.eq(ASN1.decode(dec.value[22].value).value, "tagged");
    a.ok(bytesEq(ASN1.encode(dec), der), "DER re-encode byte-identical");

    const sab = new SharedArrayBuffer(der.length);
    new Uint8Array(sab).set(der);
    const decSab = ASN1.decode(sab);
    a.eq(decSab.value.length, 23);
    tr.hitN("roundtrip", 24, "ASN1.allBuilders");

    a.throws(() => ASN1.encode(ASN1.ia5String("café")), Error);
    a.throws(() => ASN1.encode(ASN1.bmpString("😀")), Error);
    a.throws(() => ASN1.encode(ASN1.universalString("\uD800")), Error);
    a.throws(() => ASN1.decode(new Uint16Array(4)), TypeError);
    a.throws(() => ASN1.decode(new Uint8Array([0x30, 0x80, 0x00, 0x00])), Error);
    a.throws(() => ASN1.decode(new Uint8Array([0x02, 0x05, 0x01])), Error);
    const deep = new Uint8Array(260 * 2);
    for (let i = 0; i < 260; i++) { deep[i * 2] = 0x30; deep[i * 2 + 1] = 0x81; }
    a.throws(() => ASN1.decode(deep), Error);
    tr.hitN("error", 7, "ASN1.errors");

    const iters = sanScale(260, 100);
    for (let i = 0; i < iters; i++) {
        const iv = rng.range(-1000000, 1000000);
        const oct = rng.bytes(rng.range(0, 32));
        const str = rng.ascii(rng.range(0, 20));
        const oidStr = `1.2.${rng.range(1, 999)}.${rng.range(0, 9999)}`;
        const node = ASN1.seq([ASN1.int(iv), ASN1.octets(oct), ASN1.utf8(str), ASN1.oid(oidStr), ASN1.bool(rng.bool())]);
        const enc = ASN1.encode(node);
        const back = ASN1.decode(enc);
        a.eq(back.value[0].value, iv);
        a.ok(bytesEq(back.value[1].value, oct));
        a.eq(back.value[2].value, str);
        a.eq(back.value[3].value, oidStr);
        a.ok(bytesEq(ASN1.encode(back), enc));
        tr.hitN("random", 2, "ASN1.roundtrip");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
