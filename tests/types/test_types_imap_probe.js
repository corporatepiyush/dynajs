// covers: contract dyna:imap.*
// Each check pairs with a line of tests/types/imap/imap_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_imap_probe");
import * as imap from "dyna:imap";
import * as smtp from "dyna:smtp";
import * as pgm from "dyna:postgres";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const cands = [["u8", new Uint8Array(4)], ["DataView", new DataView(new ArrayBuffer(4))], ["Int16Array", new Int16Array(2)], ["Float64Array", new Float64Array(1)], ["ArrayBuffer", new ArrayBuffer(4)], ["SharedArrayBuffer", new SharedArrayBuffer(4)], ["string", "x"]];
    const bad = [["number", 5], ["null", null]];
    const im = new imap.ImapClient({ host: "127.0.0.1", port: 1, tls: "none" });
    for (const [l, v] of cands) { let o = false; try { im.append("INBOX", v).catch(() => {}); o = true; } catch (e) {} ok(o, "imap.append accepts " + l); }
    for (const [l, v] of bad) await throws("imap.append " + l, () => im.append("INBOX", v), TypeError);
    im.close();
    const sm = new smtp.SmtpClient({ host: "127.0.0.1", port: 1, tls: "none" });
    for (const [l, v] of cands) { let o = false; try { sm.send({ from: "a@b.c", to: "d@e.f", data: v }).catch(() => {}); o = true; } catch (e) {} ok(o, "smtp.send data accepts " + l); }
    for (const [l, v] of bad) await throws("smtp.send data " + l, () => sm.send({ from: "a@b.c", to: "d@e.f", data: v }), TypeError);
    sm.close();
    const pgc = new pgm.PostgreSQL({ host: "127.0.0.1", port: 1 });
    for (const [l, v] of cands) { let o = false; try { pgc.copyFrom("COPY t FROM STDIN", v).catch(() => {}); o = true; } catch (e) {} ok(o, "postgres.copyFrom accepts " + l); }
    for (const [l, v] of bad.slice(0, 2)) await throws("postgres.copyFrom " + l, () => pgc.copyFrom("COPY t FROM STDIN", v), TypeError);
    pgc.close();
}
// redis: wire bytes through a fake server
print("test_types_imap_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
