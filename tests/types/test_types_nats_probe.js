// covers: contract dyna:nats.*
// Each check pairs with a line of tests/types/nats/nats_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_nats_probe");
import * as natsm from "dyna:nats";
import * as net from "dyna:net";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const outcomeOf = async (f) => { try { const r = f(); if (r && r.then) await r; return "accept"; } catch (e) { return e instanceof TypeError ? "TypeError" : "other"; } };
{
    const nsrv = new net.TCPServer({ port: 0 });
    const te4 = new TextEncoder(), td4 = new TextDecoder();
    nsrv.start({
        connect: (c) => { if (c) c.write(te4.encode('INFO {"server_id":"X","version":"2.10.0","proto":1,"max_payload":1048576,"headers":true}\r\n')); },
        data: (c, b) => { if (/\bPING\r\n/.test(td4.decode(b))) c.write(te4.encode("PONG\r\n")); },
    });
    const nc = new natsm.NATSClient({ host: "127.0.0.1", port: nsrv.port });
    try {
        await nc.connect();
        let ran = 0;
        for (const [l, v] of [["string", "x"], ["Uint8Array", new Uint8Array(2)], ["Int8Array", new Int8Array(2)], ["Uint8ClampedArray", new Uint8ClampedArray(2)], ["DataView", new DataView(new ArrayBuffer(2), 1, 1)], ["ArrayBuffer", new ArrayBuffer(2)], ["empty", new ArrayBuffer(0)], ["undefined", undefined]]) ok((await outcomeOf(() => nc.publish("t", v))) !== "TypeError", "nats.publish accepts " + l);
        const rab = new ArrayBuffer(8, { maxByteLength: 16 });
        const oob = new Uint8Array(rab, 4);
        rab.resize(2);
        const det = new ArrayBuffer(4);
        det.transfer();
        for (const [l, v] of [["Int16Array", new Int16Array(2)], ["Float64Array", new Float64Array(1)], ["SharedArrayBuffer", new SharedArrayBuffer(4)], ["SAB view", new Uint8Array(new SharedArrayBuffer(4))], ["Proxy over a Uint8Array", new Proxy(new Uint8Array(2), {})], ["detached ArrayBuffer", det], ["out-of-bounds resizable view", oob], ["number", 5], ["object with valueOf/toString", { valueOf() { ran++; return 1; }, toString() { ran++; return "x"; } }]]) ok((await outcomeOf(() => nc.publish("t", v))) === "TypeError", "nats.publish refuses " + l);
        ok(ran === 0, "nats.publish never runs a hostile valueOf or toString");
    } finally { nc.close(); nsrv.close(); }
}
// image inputs take ByteSource: wider arrays and SharedArrayBuffer are TypeError at the argument check (a bad image is another error class)
print("test_types_nats_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
