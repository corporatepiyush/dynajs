// covers: contract dyna:otp.*
// Each check pairs with a line of tests/types/otp/otp_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_otp_probe");
import * as otp from "dyna:otp";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const te = new TextEncoder();
const okey = new Uint8Array(20);
await throws("otp secret number", () => otp.hotpGenerate(5, 0), TypeError);
await throws("otp secret array", () => otp.hotpGenerate([1], 0), TypeError);
await throws("otp algo md5", () => otp.hotpGenerate(okey, 0, { algo: "md5" }), TypeError);
await throws("otp unknown option", () => otp.hotpGenerate(okey, 0, { x: 1 }), TypeError);
await throws("otp keyURIBuild no account", () => otp.keyURIBuild({ secret: okey }), TypeError);
ok(otp.hotpGenerate("secret", 0) === otp.hotpGenerate(te.encode("secret"), 0) && otp.hotpGenerate(new ArrayBuffer(20), 0) === otp.hotpGenerate(new DataView(new ArrayBuffer(20)), 0), "otp secret forms agree");
ok(otp.keyURIParse(otp.keyURIBuild({ secret: okey, account: "a@b", issuer: "I" })).secret instanceof Uint8Array, "otp keyURIParse secret is Uint8Array");
// validate
print("test_types_otp_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
