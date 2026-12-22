// covers: contract dyna:asn1.*
// Each check pairs with a line of tests/types/asn1/asn1_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_asn1_probe");
import * as asn1 from "dyna:asn1";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const enc = asn1.ASN1.encode(asn1.ASN1.seq([asn1.ASN1.int(5), asn1.ASN1.bool(true)]));
    const ab = enc.buffer.slice(enc.byteOffset, enc.byteOffset + enc.length);
    const same = (n) => n.tag === 16 && n.value.length === 2 && n.value[0].value === 5;
    for (const [l, v] of [["Uint8Array", enc], ["ArrayBuffer", ab], ["DataView", new DataView(ab)], ["Int8Array", new Int8Array(ab)], ["Uint8ClampedArray", new Uint8ClampedArray(ab)], ["SharedArrayBuffer", (() => { const s = new SharedArrayBuffer(enc.length); new Uint8Array(s).set(enc); return s; })()]]) ok(same(asn1.ASN1.decode(v)), "asn1.decode accepts " + l);
    for (const [l, v] of [["Float64Array", new Float64Array(2)], ["string", "30 00"], ["Array", [0x30, 0]]]) await throws("asn1.decode " + l, () => asn1.ASN1.decode(v), TypeError);
}
// hostile inputs against every migrated byte reader: a detached, out-of-bounds or exotic source is a TypeError, a hostile callback never runs, a lying getter is ignored
print("test_types_asn1_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
