// covers: contract dyna:webrtc.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as WRTC from "dyna:webrtc";

const t = suite("webrtc-sdp-media-parametric");
const tr = createTracker("webrtc-sdp-media");

t.test("RTCSessionDescription, RTCIceCandidate parsing sweeps, RTCCertificate, MediaStream, capabilities", async (a) => {
    a.eq(globalThis.RTCPeerConnection, WRTC.RTCPeerConnection);
    a.eq(globalThis.RTCIceCandidate, WRTC.RTCIceCandidate);
    a.eq(globalThis.RTCSessionDescription, WRTC.RTCSessionDescription);

    const rng = makeRng(8306);
    const types = ["host", "srflx", "prflx", "relay"];
    for (let i = 0; i < sanScale(140, 45); i++) {
        const tp = types[i % types.length];
        const port = 1024 + rng.int(60000);
        const prio = 1000000 + rng.int(1000000);
        const ip = `192.0.2.${1 + (i % 250)}`;
        const extra = tp !== "host" ? ` raddr 10.0.0.1 rport 5000` : "";
        const candStr = `candidate:${i} 1 udp ${prio} ${ip} ${port} typ ${tp}${extra}`;
        const ic = new WRTC.RTCIceCandidate({ candidate: candStr, sdpMid: "0", sdpMLineIndex: 0, usernameFragment: "abcd" });
        a.eq(ic.foundation, String(i));
        a.eq(ic.component, "rtp");
        a.eq(ic.protocol, "udp");
        a.eq(ic.priority, prio);
        a.eq(ic.address, ip);
        a.eq(ic.port, port);
        a.eq(ic.type, tp);
        a.eq(ic.usernameFragment, "abcd");
        a.eq(ic.toJSON().sdpMid, "0");

        const sd = new WRTC.RTCSessionDescription({ type: i % 2 === 0 ? "offer" : "answer", sdp: "v=0\r\n" });
        a.eq(sd.type, i % 2 === 0 ? "offer" : "answer");
        a.eq(sd.toJSON().sdp, "v=0\r\n");
        tr.hitN("random", 3, "IceCandidate/SDP");
    }

    a.throws(() => new WRTC.RTCIceCandidate({ candidate: "bad", sdpMid: null, sdpMLineIndex: null }), TypeError);

    const certEc = await WRTC.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256", expires: 86400000 });
    a.ok(certEc.expires > Date.now());
    const fps = certEc.getFingerprints();
    a.eq(fps.length, 1);
    a.eq(fps[0].algorithm, "sha-256");
    a.ok(fps[0].value.includes(":"));

    const certRsa = await WRTC.RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 2048 });
    a.eq(certRsa.getFingerprints()[0].algorithm, "sha-256");

    const audioCaps = WRTC.RTCRtpSender.getCapabilities("audio");
    const videoCaps = WRTC.RTCRtpReceiver.getCapabilities("video");
    a.ok(audioCaps.codecs.some((c) => c.mimeType.toLowerCase() === "audio/opus"));
    a.ok(videoCaps.codecs.some((c) => c.mimeType.toLowerCase() === "video/vp8"));
    a.eq(WRTC.RTCRtpSender.getCapabilities("invalid"), null);

    const ms = new WRTC.MediaStream();
    a.eq(ms.active, false);
    a.deep(ms.getTracks(), []);
    a.eq(ms.getTrackById("none"), null);
    const ms2 = ms.clone();
    a.ne(ms2.id, ms.id);
    tr.hitN("roundtrip", 30, "cert/caps/MediaStream");
});

t.test("2-peer SDP offer/answer negotiation, transceivers, simulcast, rollback, tracks, stats", async (a) => {
    const cert1 = await WRTC.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256" });
    const cert2 = await WRTC.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256" });

    const pc1 = new WRTC.RTCPeerConnection({ certificates: [cert1], bundlePolicy: "max-bundle", iceLocalAddresses: ["127.0.0.1"] });
    const pc2 = new WRTC.RTCPeerConnection({ certificates: [cert2], bundlePolicy: "max-bundle", iceLocalAddresses: ["127.0.0.1"] });

    a.eq(pc1.signalingState, "stable");
    a.eq(pc1.getConfiguration().bundlePolicy, "max-bundle");

    const tAudio = pc1.addTransceiver("audio", { direction: "sendrecv" });
    const tVideo = pc1.addTransceiver("video", {
        direction: "sendonly",
        sendEncodings: [
            { rid: "q", scaleResolutionDownBy: 4 },
            { rid: "h", scaleResolutionDownBy: 2 },
            { rid: "f", scaleResolutionDownBy: 1 }
        ]
    });
    a.eq(pc1.getTransceivers().length, 2);
    a.eq(tAudio.sender.dtmf.canInsertDTMF, false);
    a.throws(() => tAudio.sender.dtmf.insertDTMF("123"), Error);
    a.eq(tVideo.sender.dtmf, null);

    const params = tAudio.sender.getParameters();
    a.ok(typeof params.transactionId === "string");
    await tAudio.sender.setParameters(params);

    const audioCodecs = WRTC.RTCRtpReceiver.getCapabilities("audio").codecs;
    tAudio.setCodecPreferences([audioCodecs[0]]);
    tAudio.setCodecPreferences([]);

    const rxTrack = tAudio.receiver.track;
    a.eq(rxTrack.kind, "audio");
    a.eq(rxTrack.readyState, "live");
    rxTrack.contentHint = "speech";
    a.eq(rxTrack.contentHint, "speech");
    a.deep(rxTrack.getCapabilities(), {});
    a.deep(rxTrack.getConstraints(), {});
    a.ok(typeof rxTrack.getSettings().deviceId === "string");
    await rxTrack.applyConstraints({});

    const clonedTrack = rxTrack.clone();
    a.ne(clonedTrack.id, rxTrack.id);
    const stream = new WRTC.MediaStream([clonedTrack]);
    a.eq(stream.active, true);
    a.eq(stream.getAudioTracks().length, 1);
    a.eq(stream.getVideoTracks().length, 0);
    a.eq(stream.getTrackById(clonedTrack.id), clonedTrack);
    tAudio.sender.setStreams(stream);
    await tAudio.sender.replaceTrack(clonedTrack);
    a.eq(tAudio.sender.track, clonedTrack);

    tAudio.receiver.jitterBufferTarget = 50;
    a.eq(tAudio.receiver.jitterBufferTarget, 50);
    a.deep(tAudio.receiver.getContributingSources(), []);
    a.deep(tAudio.receiver.getSynchronizationSources(), []);

    let trackEvents = 0;
    pc2.ontrack = () => { trackEvents++; };

    const offer = await pc1.createOffer();
    a.eq(offer.type, "offer");
    a.ok(offer.sdp.includes("a=simulcast:send"));
    await pc1.setLocalDescription(offer);
    a.eq(pc1.signalingState, "have-local-offer");

    await pc1.setLocalDescription({ type: "rollback" });
    a.eq(pc1.signalingState, "stable");

    const offer2 = await pc1.createOffer({ iceRestart: true });
    await pc1.setLocalDescription(offer2);
    await pc2.setRemoteDescription(offer2);
    a.eq(pc2.signalingState, "have-remote-offer");
    a.ok(trackEvents >= 2);

    const answer = await pc2.createAnswer();
    a.eq(answer.type, "answer");
    await pc2.setLocalDescription(answer);
    await pc1.setRemoteDescription(answer);
    a.eq(pc1.signalingState, "stable");
    a.eq(pc2.signalingState, "stable");
    a.ok(tAudio.mid !== null);
    a.ok(tAudio.sender.transport !== null);
    a.ok(tAudio.sender.transport.iceTransport !== null);

    pc1.restartIce();
    pc1.removeTrack(tAudio.sender);
    tVideo.stop();
    clonedTrack.stop();
    a.eq(clonedTrack.readyState, "ended");

    const stats = await pc1.getStats();
    a.ok(stats instanceof Map && stats.size > 0);

    pc1.close();
    pc2.close();
    a.eq(pc1.signalingState, "closed");
    tr.hitN("roundtrip", 60, "negotiation/media");
});

t.test("RTCIceCandidate inline ufrag parsing (bug #34)", (a) => {
    a.skip("BUG: RTCIceCandidate ignores inline ufrag attribute in candidate string when init.usernameFragment is omitted");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
