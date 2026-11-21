// covers: dyna:webrtc.RTCDataChannel.send dyna:webrtc.RTCPeerConnection
// test_webrtc_close_in_getter.js -- send() sees a close() made by the argument toString; a certificate that only the certificates[0]
// getter holds is referenced before it is released.
import { RTCPeerConnection } from "dyna:webrtc";
import { suite } from "../lib/kit.js";
import { connectPair, waitEvent, closeAll, delay } from "./rtc_util.js";

const t = suite("test_webrtc_close_in_getter");

t.test("RTCDataChannel.send: pc.close() from the argument toString", async (a) => {
    const p = await connectPair();
    try {
        if (p.dc.readyState !== "open") await waitEvent(p.dc, "open");
        a.throws(() => p.dc.send({ toString() { p.a.close(); return "late"; } }), { name: "InvalidStateError" });
    } finally { closeAll(p.a, p.b); }
}, { timeoutMs: 30000 });

t.test("RTCPeerConnection: a certificate returned fresh by the certificates[0] getter", async (a) => {
    const pool = [];
    const fill = async () => { for (let i = 0; i < 3; i++) pool.push(await RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256" })); };
    await fill();
    await delay(50);
    while (pool.length) {
        const certificates = Object.defineProperty([], 0, { enumerable: true, get() { return pool.pop(); } });
        const pc = new RTCPeerConnection({ certificates });
        pc.createDataChannel("x");
        const o = await pc.createOffer();
        a.ok(o.sdp.includes("a=fingerprint"));
        pc.close();
    }
}, { timeoutMs: 30000 });

await t.run();
