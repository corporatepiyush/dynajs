// covers: contract dyna:image.*
// Each check pairs with a line of tests/types/image/image_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_image_probe");
import * as imagem from "dyna:image";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const isTE = async (f) => { try { const r = f(); if (r && r.then) await r; return false; } catch (e) { return e instanceof TypeError; } };
    for (const [l, v] of [["u8", new Uint8Array(8)], ["Int8Array", new Int8Array(8)], ["Uint8ClampedArray", new Uint8ClampedArray(8)], ["DataView", new DataView(new ArrayBuffer(8))], ["ArrayBuffer", new ArrayBuffer(8)]]) ok(!(await isTE(() => imagem.open(v))), "image.open accepts " + l);
    for (const [l, v] of [["Int16Array", new Int16Array(4)], ["Float64Array", new Float64Array(1)], ["SharedArrayBuffer", new SharedArrayBuffer(8)], ["SAB view", new Uint8Array(new SharedArrayBuffer(8))], ["number", 5]]) ok(await isTE(() => imagem.open(v)), "image.open refuses " + l);
}
// file writers take BufferSource | string (SAB and a wider typed array only for grpc are TypeError; a non-buffer value is a TypeError); grpc frames take ByteSource (wider arrays are TypeError too)
print("test_types_image_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
