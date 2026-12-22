// covers: contract dyna:redis.*
// Each check pairs with a line of tests/types/redis/redis_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_redis_probe");
import * as rds from "dyna:redis";
import * as net from "dyna:net";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const te = new TextEncoder();
{
    const got = [];
    const srv = new net.TCPServer({ port: 0 });
    srv.start({ data: (c, b) => { got.push(new TextDecoder().decode(b)); c.write(te.encode("+OK\r\n")); } });
    const rd = new rds.Redis({ host: "127.0.0.1", port: srv.port });
    const ab = new Uint8Array([65, 66]).buffer, sab = new SharedArrayBuffer(2); new Uint8Array(sab).set([67, 68]);
    const wire = async (v) => { await rd.command("PING", v); return got.pop(); };
    const frame = (s) => "*2\r\n$4\r\nPING\r\n$" + s.length + "\r\n" + s + "\r\n";
    try {
        await rd.command("PING", "warm"); got.length = 0;
        for (const [l, v, s] of [["string", "x", "x"], ["number", 5, "5"], ["bigint", 7n, "7"], ["Uint8Array", new Uint8Array([65]), "A"], ["Int16Array", new Int16Array([0x4141]), "AA"], ["DataView", new DataView(ab), "AB"], ["ArrayBuffer", ab, "AB"], ["SharedArrayBuffer", sab, "CD"]]) ok((await wire(v)) === frame(s), "redis argument " + l);
        await throws("redis symbol argument", () => rd.command("PING", Symbol("s")), TypeError);
        await throws("redis pipeline symbol", () => rd.pipeline([["PING", Symbol("s")]]), TypeError);
        await rd.pipeline([["PING", new DataView(ab)]]); ok(got.pop() === frame("AB"), "redis pipeline DataView");
        {
            const rab = new ArrayBuffer(8, { maxByteLength: 16 });
            const oobv = new Uint8Array(rab, 4);
            rab.resize(2);
            const detb = new ArrayBuffer(4);
            detb.transfer();
            let rran = 0;
            for (const [l, v] of [["detached ArrayBuffer", detb], ["out-of-bounds resizable view", oobv], ["object with valueOf/toString", { valueOf() { rran++; return 1; }, toString() { rran++; return "x"; } }], ["Proxy over a Uint8Array", new Proxy(new Uint8Array(2), {})]]) {
                await throws("redis command refuses " + l, () => rd.command("PING", v), TypeError);
                await throws("redis pipeline refuses " + l, () => rd.pipeline([["PING", v]]), TypeError);
            }
            ok(rran === 0, "redis never runs a hostile valueOf or toString on a byte argument");
            const lie = new (class extends Uint8Array { get byteLength() { rran++; return 1 << 30; } get length() { rran++; return 1 << 30; } })(2);
            await rd.command("PING", lie); got.pop();
            ok(rran === 0, "redis ignores the getters of a Uint8Array subclass");
        }
    } finally { rd.close(); srv.close(); }
}
// MIME / query maps
print("test_types_redis_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
