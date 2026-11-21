// covers: contract dyna:webrtc.RTCPeerConnection c:src/modules/webrtc/webrtc-pc.c -- close() during argument conversion
// createDataChannel and setConfiguration throw InvalidStateError when a getter or toString closed the connection; the process then exits cleanly.
// Mutants killed: either closed re-check removed.
import { suite } from "../lib/kit.js";
import { RTCPeerConnection } from "dyna:webrtc";

const t = suite("webrtc-create-dc-close");
const closing = (pc, value) => () => { pc.close(); return value; };
const cases = {
    "label toString": (pc) => pc.createDataChannel({ toString: closing(pc, "a") }),
    "ordered getter": (pc) => pc.createDataChannel("a", { get ordered() { return closing(pc, true)(); } }),
    "maxRetransmits valueOf": (pc) => pc.createDataChannel("a", { maxRetransmits: { valueOf: closing(pc, 1) } }),
    "protocol toString": (pc) => pc.createDataChannel("a", { protocol: { toString: closing(pc, "p") } }),
    "negotiated getter with an id": (pc) => pc.createDataChannel("a", { id: 1, get negotiated() { return closing(pc, true)(); } }),
    "id valueOf": (pc) => pc.createDataChannel("a", { negotiated: true, id: { valueOf: closing(pc, 3) } }),
    "setConfiguration iceServers getter": (pc) => pc.setConfiguration({ get iceServers() { pc.close(); return [{ urls: "stun:127.0.0.1:3478" }]; } }),
};

t.test("close() during conversion is InvalidStateError", (a) => {
    for (const [label, run] of Object.entries(cases)) {
        const pc = new RTCPeerConnection();
        let err = null;
        try { run(pc); } catch (e) { err = e; }
        a.ok(err !== null && err.name === "InvalidStateError", label + ": " + (err && err.name + " " + err.message));
        a.ok(pc.signalingState === "closed", label + ": closed");
    }
});

await t.run();
