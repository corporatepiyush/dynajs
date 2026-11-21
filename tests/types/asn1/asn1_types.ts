// tests/types/asn1: compile-time contract of src/modules/asn1/asn1.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { ASN1, ASN1Node, ASN1Value, ASN1BitString } from "dyna:asn1";

const n: ASN1Node = ASN1.seq([ASN1.int(5), ASN1.bool(true), ASN1.null(), ASN1.oid("1.2.3"), ASN1.bitString(new Uint8Array(1), 0)]);
const bytes: Uint8Array = ASN1.encode(n);
const back = ASN1.decode(bytes);
const v: ASN1Value = back.value;
if (Array.isArray(v)) v[0].tag.toFixed();
else if (typeof v === "bigint" || typeof v === "number") v.toString();
const bs: ASN1BitString = { unused: 3, bytes: new Uint8Array(2) };
const manual: ASN1Node = { cls: 0, tag: 3, constructed: false, value: bs };
// @ts-expect-error a node value is never a plain object other than a BIT STRING
const bad: ASN1Node = { cls: 0, tag: 4, constructed: false, value: { x: 1 } };
// @ts-expect-error decode takes bytes
ASN1.decode("30 00");
void manual; void bad;
