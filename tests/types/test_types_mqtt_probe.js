// covers: contract dyna:mqtt.*
// Each check pairs with a line of tests/types/mqtt/mqtt_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_mqtt_probe");
import * as mqttm from "dyna:mqtt";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const mc = new mqttm.MQTTClient({ host: "127.0.0.1", port: 1 });
    const okv = [["u8", new Uint8Array(2)], ["Int8Array", new Int8Array(2)], ["Uint8ClampedArray", new Uint8ClampedArray(2)], ["DataView", new DataView(new ArrayBuffer(2))], ["ArrayBuffer", new ArrayBuffer(2)], ["empty", new ArrayBuffer(0)], ["string", "x"]];
    const badv = [["Int16Array", new Int16Array(2)], ["Float64Array", new Float64Array(1)], ["SharedArrayBuffer", new SharedArrayBuffer(2)], ["SAB view", new Uint8Array(new SharedArrayBuffer(2))], ["number", 5], ["null", null]];
    for (const [l, v] of okv) { let o = false; try { mc.publish("t", v).catch(() => {}); o = true; } catch (e) {} ok(o, "mqtt.publish accepts " + l); }
    for (const [l, v] of badv) await throws("mqtt.publish " + l, () => mc.publish("t", v), TypeError);
    mc.close();
}
// AllowSharedBufferSource consumers that need a peer: imap, smtp, postgres (argument checks run before any connection)
print("test_types_mqtt_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
