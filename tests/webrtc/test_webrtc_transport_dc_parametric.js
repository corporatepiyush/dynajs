// covers: contract dyna:webrtc.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as WRTC from "dyna:webrtc";

const t = suite("webrtc-transport-dc-parametric");
const tr = createTracker("webrtc-transport-dc");

t.test("RTCDataChannel options, events, sctp transport, configuration & error matrices", async (a) => {
    const rng = makeRng(8600);
    const cert = await WRTC.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256" });
    const pc = new WRTC.RTCPeerConnection(
        { certificates: [cert], sctpStreams: 16, sctpZeroChecksum: true, iceLocalAddresses: ["127.0.0.1"] },
        { sdpLimits: { maxMediaSections: 32, maxCodecsPerSection: 64 } }
    );

    for (let i = 0; i < sanScale(140, 45); i++) {
        const ordered = i % 2 === 0;
        const init = i % 3 === 0
            ? { ordered, maxPacketLifeTime: 100 + (i % 50), protocol: "p" + (i % 5), priority: "high" }
            : i % 3 === 1
            ? { ordered, maxRetransmits: i % 10, protocol: "proto", priority: "low" }
            : { ordered, negotiated: true, id: (i % 8) * 2 };
        const dc = pc.createDataChannel("ch_" + i, init);
        a.eq(dc.label, "ch_" + i);
        a.eq(dc.ordered, ordered);
        a.eq(dc.readyState, "connecting");
        a.eq(dc.bufferedAmount, 0);
        dc.bufferedAmountLowThreshold = 1024;
        a.eq(dc.bufferedAmountLowThreshold, 1024);
        dc.binaryType = "arraybuffer";
        a.eq(dc.binaryType, "arraybuffer");
        a.throws(() => dc.send("not open"), Error);

        let fired = 0;
        const listener = () => { fired++; };
        dc.addEventListener("open", listener, { once: true });
        dc.dispatchEvent({ type: "open" });
        dc.dispatchEvent({ type: "open" });
        a.eq(fired, 1);
        dc.removeEventListener("open", listener);
        dc.close();
        tr.hitN("random", 3, "RTCDataChannel");
    }

    a.throws(() => pc.createDataChannel("bad", { maxPacketLifeTime: 10, maxRetransmits: 2 }), TypeError);
    a.throws(() => pc.createDataChannel("bad2", { negotiated: true }), TypeError);

    pc.setConfiguration({ certificates: [cert], iceTransportPolicy: "relay" });
    a.eq(pc.getConfiguration().iceTransportPolicy, "relay");
    a.throws(() => pc.setConfiguration({ bundlePolicy: "max-bundle" }), Error);

    const liveDc = pc.createDataChannel("live");
    const pc2 = new WRTC.RTCPeerConnection({ iceLocalAddresses: ["127.0.0.1"] });
    const offer = await pc.createOffer();
    await pc.setLocalDescription(offer);
    await pc2.setRemoteDescription(offer);
    const answer = await pc2.createAnswer();
    await pc2.setLocalDescription(answer);
    await pc.setRemoteDescription(answer);
    a.ok(pc.sctp !== null);
    a.ok(pc.sctp.maxMessageSize > 0);
    a.ok(pc.sctp.transport !== null);
    a.eq(pc.sctp.transport.iceTransport.component, "rtp");
    await pc.addIceCandidate(null);

    liveDc.close();
    pc2.close();
    pc.close();
    await a.rejects(pc.createOffer(), Error);
    await a.rejects(pc.createAnswer(), Error);

    const badConfigs = [
        { rtcpMuxPolicy: "negotiate" },
        { iceServers: [{ urls: "not-a-url" }] },
        { iceServers: [{ urls: "stuns:example.com" }] },
        { iceServers: [{ urls: "turn:example.com" }] },
        { iceServers: [{ urls: "stun:a\0b" }] }
    ];
    for (let i = 0; i < sanScale(50, 20); i++) {
        a.throws(() => new WRTC.RTCPeerConnection(badConfigs[rng.int(badConfigs.length)]), Error);
        tr.hitN("error", 2, "pc.badConfig");
    }
    a.throws(() => new WRTC.RTCPeerConnection({}, { bogus: 1 }), TypeError);
    a.throws(() => new WRTC.RTCPeerConnection({}, { sdpLimits: { maxInputBytes: 0 } }), RangeError);
    tr.hitN("edge", 20, "pc.sctp/errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
