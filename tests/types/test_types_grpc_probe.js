// covers: contract dyna:grpc.*
// Each check pairs with a line of tests/types/grpc/grpc_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_grpc_probe");
import * as grpcm from "dyna:grpc";
import * as file from "dyna:file";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const dir = file.makeTempDir("types4fw");
    try {
        const p = new file.Path(dir + "/w.bin");
        const wf = (v) => file.writeFile(p, v);
        for (const [l, v] of [["string", "a\0b"], ["u8", new Uint8Array(3)], ["Int8Array", new Int8Array(3)], ["DataView", new DataView(new ArrayBuffer(3))], ["ArrayBuffer", new ArrayBuffer(3)], ["Int16Array", new Int16Array(2)], ["Float64Array", new Float64Array(1)], ["empty", new ArrayBuffer(0)]]) ok((() => { try { wf(v); return true; } catch (e) { return false; } })(), "file.writeFile accepts " + l);
        for (const [l, v] of [["SharedArrayBuffer", new SharedArrayBuffer(4)], ["SAB view", new Uint8Array(new SharedArrayBuffer(4))], ["null", null]]) await throws("file.writeFile " + l, () => wf(v), TypeError);
    } finally { file.removeAll(dir); }
    for (const [l, v] of [["u8", new Uint8Array(3)], ["Int8Array", new Int8Array(3)], ["DataView", new DataView(new ArrayBuffer(3))], ["ArrayBuffer", new ArrayBuffer(3)], ["empty", new ArrayBuffer(0)]]) ok((() => { try { grpcm.encodeFrame(v); return true; } catch (e) { return false; } })(), "grpc.encodeFrame accepts " + l);
    for (const [l, v] of [["Int16Array", new Int16Array(2)], ["Float64Array", new Float64Array(1)], ["SharedArrayBuffer", new SharedArrayBuffer(4)], ["SAB view", new Uint8Array(new SharedArrayBuffer(4))], ["number", 5], ["string", "x"]]) { await throws("grpc.encodeFrame " + l, () => grpcm.encodeFrame(v), TypeError); await throws("grpc.decodeFrame " + l, () => grpcm.decodeFrame(v), TypeError); }
}
// dkim.sign message (ByteSource), ftp.upload data (BufferSource), smpp submit data (ByteSource): a TypeError means refused at the argument check
print("test_types_grpc_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
