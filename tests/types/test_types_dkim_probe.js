// covers: contract dyna:dkim.*
// Each check pairs with a line of tests/types/dkim/dkim_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_dkim_probe");
import * as dkimm from "dyna:dkim";
import * as ftpm from "dyna:ftp";
import * as smppm from "dyna:smpp";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const refusedBy = async (f) => { try { const r = f(); if (r && r.then) await r.catch((e) => { throw e; }); return false; } catch (e) { return e instanceof TypeError; } };
    const dk = (v) => dkimm.sign(v, { domain: "e.com", selector: "s", privateKey: "x" });
    const fcl = new ftpm.FtpClient({ host: "127.0.0.1", port: 1 });
    const scl = new smppm.SmppClient({ host: "127.0.0.1", port: 1, systemId: "a", password: "b", mode: "transmitter" });
    const sabv = new Uint8Array(new SharedArrayBuffer(2));
    const byteOk = [["u8", new Uint8Array(2)], ["Int8Array", new Int8Array(2)], ["DataView", new DataView(new ArrayBuffer(2))], ["ArrayBuffer", new ArrayBuffer(2)], ["empty", new ArrayBuffer(0)]];
    for (const [l, v] of byteOk) {
        ok(!(await refusedBy(() => dk(v))), "dkim.sign accepts " + l);
        ok(!(await refusedBy(() => fcl.upload("/x", v))), "ftp.upload accepts " + l);
        ok(!(await refusedBy(() => scl.submit({ from: "1", to: "2", data: v }))), "smpp.submit data accepts " + l);
    }
    ok(!(await refusedBy(() => fcl.upload("/x", new Int16Array(2)))), "ftp.upload accepts Int16Array (BufferSource)");
    for (const [l, v] of [["Int16Array", new Int16Array(2)], ["SharedArrayBuffer", new SharedArrayBuffer(2)], ["SAB view", sabv], ["number", 5]]) {
        ok(await refusedBy(() => dk(v)), "dkim.sign refuses " + l);
        ok(await refusedBy(() => scl.submit({ from: "1", to: "2", data: v })), "smpp.submit data refuses " + l);
    }
    for (const [l, v] of [["SharedArrayBuffer", new SharedArrayBuffer(2)], ["SAB view", sabv], ["number", 5]]) ok(await refusedBy(() => fcl.upload("/x", v)), "ftp.upload refuses " + l);
    try { fcl.close(); } catch (e) {}
    try { scl.close(); } catch (e) {}
}
// dkim.sign| string consumer mqtt: publish payload, will payload, password (argument checks run before any connection)
print("test_types_dkim_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
