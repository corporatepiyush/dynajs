// covers: contract dyna:webrtc.*
// Each check pairs with a line of tests/types/webrtc/webrtc_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_webrtc_probe");
import * as wr from "dyna:webrtc";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const pc = new wr.RTCPeerConnection(); const trk = pc.addTransceiver("audio").receiver.track;
ok(Object.keys(trk.getCapabilities()).length === 0 && Object.keys(trk.getConstraints()).length === 0, "empty caps/constraints");
ok(Object.keys(trk.getSettings()).join() === "deviceId" && typeof trk.getSettings().deviceId === "string", "settings deviceId only");
await throws("applyConstraints string", () => trk.applyConstraints("x"), TypeError);
await throws("applyConstraints number", () => trk.applyConstraints(5), TypeError);
await trk.applyConstraints(null); await trk.applyConstraints({ width: 1 }); await trk.applyConstraints();
ok((await pc.getStats()) instanceof Map && (await pc.getStats()).get("P").type === "peer-connection", "stats Map with P entry");
for (const [k, v] of await pc.getStats()) ok(k === v.id && typeof v.timestamp === "number" && ["string", "number", "boolean"].includes(typeof v.type === "string" ? "string" : "x") && Object.values(v).every((x) => ["string", "number", "boolean", "undefined"].includes(typeof x)), "stats entry " + k);
await throws("gen string", () => wr.RTCPeerConnection.generateCertificate("ECDSA"), Error);
await throws("gen ECDSA no curve", () => wr.RTCPeerConnection.generateCertificate({ name: "ECDSA" }), Error);
await throws("gen ECDSA P-384", () => wr.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-384" }), Error);
await throws("gen empty obj", () => wr.RTCPeerConnection.generateCertificate({}), Error);
ok((await wr.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256", expires: 1000 })) instanceof wr.RTCCertificate, "gen ECDSA ok");
ok((await wr.RTCPeerConnection.generateCertificate({ name: "ecdsa", namedCurve: "P-256" })) instanceof wr.RTCCertificate, "gen lowercase ok");
ok((await wr.RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: "SHA-256" })) instanceof wr.RTCCertificate, "gen RSA u8 ok");
ok((await wr.RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: 65537, hash: "SHA-256" })) instanceof wr.RTCCertificate, "gen RSA 65537 ok");
for (const [l, a] of [["RSA name only", { name: "RSASSA-PKCS1-v1_5" }], ["RSA lowercase + ignored fields", { name: "rsassa-pkcs1-v1_5", modulusLength: 2048, publicExponent: 3, hash: "SHA-1" }]]) ok((await wr.RTCPeerConnection.generateCertificate(a)) instanceof wr.RTCCertificate, "gen " + l);
pc.close();
// nn DynResource
print("test_types_webrtc_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
