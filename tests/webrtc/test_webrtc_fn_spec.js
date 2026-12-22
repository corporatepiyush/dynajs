// covers: contract dyna:webrtc.* -- function-level spec for RTCPeerConnection, DataChannel, ICE/DTLS, RTP, DTMF
import { describeModule, verify } from "dyna:test";
import {
    RTCPeerConnection,
    RTCSessionDescription,
    RTCIceCandidate,
    RTCCertificate,
    RTCDataChannel,
    RTCDtlsTransport,
    RTCIceTransport,
    RTCRtpSender,
    RTCRtpReceiver,
    RTCRtpTransceiver,
    RTCDTMFSender,
    MediaStream,
    MediaStreamTrack,
} from "dyna:webrtc";

const m = describeModule("dyna:webrtc");
const LO = Object.freeze({ iceLocalAddresses: ["127.0.0.1"] });

function waitEvent(target, type, ms = 10000, pred = null) {
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
            target.removeEventListener(type, onEvent);
            reject(new Error(`timeout (${ms}ms) waiting for ${type}`));
        }, ms);
        function onEvent(ev) {
            if (pred && !pred(ev)) return;
            clearTimeout(timer);
            target.removeEventListener(type, onEvent);
            resolve(ev);
        }
        target.addEventListener(type, onEvent);
    });
}

function waitState(pc, want, ms = 10000) {
    if (pc.connectionState === want) return Promise.resolve();
    return waitEvent(pc, "connectionstatechange", ms, () => pc.connectionState === want).then(() => undefined);
}

function wireTrickle(a, b) {
    const fwd = (to) => (ev) => {
        if (!ev.candidate) {
            to.addIceCandidate(null).catch(() => {});
            return;
        }
        to.addIceCandidate(ev.candidate.toJSON()).catch(() => {});
    };
    a.addEventListener("icecandidate", fwd(b));
    b.addEventListener("icecandidate", fwd(a));
}

async function negotiate(a, b) {
    const offer = await a.createOffer();
    await a.setLocalDescription(offer);
    await b.setRemoteDescription(offer);
    const answer = await b.createAnswer();
    await b.setLocalDescription(answer);
    await a.setRemoteDescription(answer);
}

function makeTrack(kind) {
    const pc = new RTCPeerConnection(LO);
    try {
        return pc.addTransceiver(kind).receiver.track;
    } finally {
        pc.close();
    }
}

// ============================================================================
// RTCSessionDescription & RTCIceCandidate
// ============================================================================

m.cls("RTCSessionDescription", (c) => {
    c.fn("constructor", (t) => {
        t.it("stores type/sdp, serializes with toJSON(), matches global, and rejects bad inputs", (a) => {
            a.expect(globalThis.RTCSessionDescription).toBe(RTCSessionDescription);
            for (const type of ["offer", "pranswer", "answer", "rollback"]) {
                const d = new RTCSessionDescription({ type, sdp: "v=0\r\n" });
                a.expect(d.type).toBe(type);
                a.expect(d.sdp).toBe("v=0\r\n");
                a.expect(d.toJSON()).toEqual({ type, sdp: "v=0\r\n" });
            }
            const emptySdp = new RTCSessionDescription({ type: "rollback" });
            a.expect(emptySdp.sdp).toBe("");

            verify.rejectsAll(a, (bad) => new RTCSessionDescription(bad), [
                null,
                undefined,
                42,
                {},
                { type: "invalid" },
            ], TypeError);
            verify.hostileArgs(a, (x) => new RTCSessionDescription(x));
        });
    });
});

m.cls("RTCIceCandidate", (c) => {
    c.fn("constructor", (t) => {
        t.it("parses RFC 8839 host and srflx candidates, exposes fields, and serializes with toJSON()", (a) => {
            a.expect(globalThis.RTCIceCandidate).toBe(RTCIceCandidate);
            const hostStr = "candidate:1 1 udp 2122260223 127.0.0.1 54321 typ host";
            const c1 = new RTCIceCandidate({
                candidate: hostStr,
                sdpMid: "0",
                sdpMLineIndex: 0,
                usernameFragment: "ufrag1",
            });
            a.expect(c1.candidate).toBe(hostStr);
            a.expect(c1.sdpMid).toBe("0");
            a.expect(c1.sdpMLineIndex).toBe(0);
            a.expect(c1.foundation).toBe("1");
            a.expect(c1.component).toBe("rtp");
            a.expect(c1.protocol).toBe("udp");
            a.expect(c1.priority).toBe(2122260223);
            a.expect(c1.address).toBe("127.0.0.1");
            a.expect(c1.port).toBe(54321);
            a.expect(c1.type).toBe("host");
            a.expect(c1.tcpType).toBeNull();
            a.expect(c1.relatedAddress).toBeNull();
            a.expect(c1.relatedPort).toBeNull();
            a.expect(c1.usernameFragment).toBe("ufrag1");
            a.expect(c1.relayProtocol).toBeNull();
            a.expect(c1.url).toBeNull();
            a.expect(c1.toJSON()).toEqual({
                candidate: hostStr,
                sdpMid: "0",
                sdpMLineIndex: 0,
                usernameFragment: "ufrag1",
            });

            const srflxStr = "candidate:2 1 udp 1686052607 203.0.113.5 40000 typ srflx raddr 10.0.0.1 rport 50000";
            const c2 = new RTCIceCandidate({ candidate: srflxStr, sdpMid: "0" });
            a.expect(c2.type).toBe("srflx");
            a.expect(c2.relatedAddress).toBe("10.0.0.1");
            a.expect(c2.relatedPort).toBe(50000);

            // Empty end-of-candidates init with sdpMid
            const end = new RTCIceCandidate({ candidate: "", sdpMid: "0" });
            a.expect(end.candidate).toBe("");
            a.expect(end.type).toBeNull();

            // Missing both sdpMid and sdpMLineIndex throws TypeError
            a.expect(() => new RTCIceCandidate({ candidate: hostStr })).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new RTCIceCandidate(x));
        });
    });
});

// ============================================================================
// RTCCertificate
// ============================================================================

m.cls("RTCCertificate", (c) => {
    c.fn("generateCertificate", (t) => {
        t.it("generates ECDSA P-256 and RSA-2048 certificates with sha-256 fingerprints and rejects bad algorithms", async (a) => {
            const ecdsa = await RTCPeerConnection.generateCertificate({
                name: "ECDSA",
                namedCurve: "P-256",
                expires: 86400000,
            });
            a.expect(ecdsa).toBeInstanceOf(RTCCertificate);
            a.expect(ecdsa.expires).toBeGreaterThan(Date.now());
            const fps = ecdsa.getFingerprints();
            a.expect(fps.length).toBe(1);
            a.expect(fps[0].algorithm).toBe("sha-256");
            a.expect(fps[0].value).toMatch(/^([0-9a-fA-F]{2}:){31}[0-9a-fA-F]{2}$/);

            const rsa = await RTCPeerConnection.generateCertificate({
                name: "RSASSA-PKCS1-v1_5",
                modulusLength: 2048,
                expires: 3600000,
            });
            a.expect(rsa).toBeInstanceOf(RTCCertificate);
            a.expect(rsa.getFingerprints().length).toBe(1);

            await a.rejects(() => RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-384" }));
            await a.rejects(() => RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 512 }));
            await a.rejects(() => RTCPeerConnection.generateCertificate("ECDSA"));
        });
    });
});

// ============================================================================
// MediaStreamTrack & MediaStream
// ============================================================================

m.cls("MediaStreamTrack", (c) => {
    c.fn("lifecycle", (t) => {
        t.it("exposes properties, contentHint, clone, stop, capabilities/constraints/settings, and EventTarget", async (a) => {
            a.expect(globalThis.MediaStreamTrack).toBe(MediaStreamTrack);
            a.expect(() => new MediaStreamTrack()).toThrow(TypeError);

            const pc = new RTCPeerConnection(LO);
            try {
                const audioTrack = pc.addTransceiver("audio").receiver.track;
                const videoTrack = pc.addTransceiver("video").receiver.track;

                a.expect(audioTrack).toBeInstanceOf(MediaStreamTrack);
                a.expect(audioTrack.kind).toBe("audio");
                a.expect(videoTrack.kind).toBe("video");
                a.expect(audioTrack.id.length).toBeGreaterThan(10);
                a.expect(typeof audioTrack.label).toBe("string");
                a.expect(audioTrack.enabled).toBe(true);
                audioTrack.enabled = false;
                a.expect(audioTrack.enabled).toBe(false);
                a.expect(typeof audioTrack.muted).toBe("boolean");
                a.expect(audioTrack.readyState).toBe("live");

                // contentHint accepts valid values and ignores invalid ones
                audioTrack.contentHint = "speech";
                a.expect(audioTrack.contentHint).toBe("speech");
                audioTrack.contentHint = "bogus-hint";
                a.expect(audioTrack.contentHint).toBe("speech");
                videoTrack.contentHint = "motion";
                a.expect(videoTrack.contentHint).toBe("motion");

                a.expect(audioTrack.getCapabilities()).toEqual({});
                a.expect(audioTrack.getConstraints()).toEqual({});
                a.expect(typeof audioTrack.getSettings().deviceId).toBe("string");
                await audioTrack.applyConstraints({});

                // EventTarget dispatchEvent / addEventListener / removeEventListener
                let heard = 0;
                const onMute = () => {
                    heard++;
                };
                audioTrack.addEventListener("mute", onMute);
                a.expect(audioTrack.dispatchEvent({ type: "mute" })).toBe(true);
                a.expect(heard).toBe(1);
                audioTrack.removeEventListener("mute", onMute);
                audioTrack.dispatchEvent({ type: "mute" });
                a.expect(heard).toBe(1);
                a.expect(() => audioTrack.dispatchEvent(null)).toThrow(TypeError);

                const cloned = audioTrack.clone();
                a.expect(cloned.id).not.toBe(audioTrack.id);
                a.expect(cloned.kind).toBe("audio");
                cloned.stop();
                a.expect(cloned.readyState).toBe("ended");
            } finally {
                pc.close();
            }
        });
    });
});

m.cls("MediaStream", (c) => {
    c.fn("constructor", (t) => {
        t.it("manages tracks, audio/video filtering, lookup by id, active state, and clone()", (a) => {
            a.expect(globalThis.MediaStream).toBe(MediaStream);
            const pc = new RTCPeerConnection(LO);
            try {
                const at = pc.addTransceiver("audio").receiver.track;
                const vt = pc.addTransceiver("video").receiver.track;

                const s1 = new MediaStream([at, vt]);
                a.expect(typeof s1.id).toBe("string");
                a.expect(s1.active).toBe(true);
                a.expect(s1.getTracks().length).toBe(2);
                a.expect(s1.getAudioTracks().length).toBe(1);
                a.expect(s1.getVideoTracks().length).toBe(1);
                a.expect(s1.getTrackById(at.id)).toBe(at);
                a.expect(s1.getTrackById("missing")).toBeNull();

                // Duplicate addTrack is a no-op
                s1.addTrack(at);
                a.expect(s1.getTracks().length).toBe(2);

                const copy = new MediaStream(s1);
                a.expect(copy.id).not.toBe(s1.id);
                a.expect(copy.getTracks().length).toBe(2);

                const cloned = s1.clone();
                a.expect(cloned.id).not.toBe(s1.id);
                a.expect(cloned.getTracks()[0].id).not.toBe(at.id);

                s1.removeTrack(at);
                a.expect(s1.getAudioTracks().length).toBe(0);
                vt.stop();
                a.expect(s1.active).toBe(false);
            } finally {
                pc.close();
            }
        });
    });
});

// ============================================================================
// RTCRtpSender, RTCRtpReceiver, RTCRtpTransceiver, RTCDTMFSender
// ============================================================================

m.cls("RTCRtpTransceiver", (c) => {
    c.fn("capabilitiesAndParams", (t) => {
        t.it("exposes sender/receiver capabilities, transceiver direction/codecPrefs, parameters, and streams", async (a) => {
            const audioCaps = RTCRtpSender.getCapabilities("audio");
            const videoCaps = RTCRtpReceiver.getCapabilities("video");
            a.expect(audioCaps.codecs.length).toBeGreaterThan(0);
            a.expect(audioCaps.headerExtensions.length).toBeGreaterThan(0);
            a.expect(videoCaps.codecs.length).toBeGreaterThan(0);
            a.expect(RTCRtpSender.getCapabilities("unknown")).toBeNull();
            a.expect(RTCRtpReceiver.getCapabilities("unknown")).toBeNull();

            const pc = new RTCPeerConnection(LO);
            try {
                const stream = new MediaStream();
                const tr = pc.addTransceiver("video", {
                    direction: "sendrecv",
                    streams: [stream],
                    sendEncodings: [
                        { rid: "lo", active: true, scaleResolutionDownBy: 4, maxBitrate: 150000, maxFramerate: 15, priority: "low", networkPriority: "low" },
                        { rid: "hi", active: true, scaleResolutionDownBy: 1, maxBitrate: 1000000, maxFramerate: 30, priority: "high", networkPriority: "high" },
                    ],
                });
                a.expect(tr).toBeInstanceOf(RTCRtpTransceiver);
                a.expect(tr.sender).toBeInstanceOf(RTCRtpSender);
                a.expect(tr.receiver).toBeInstanceOf(RTCRtpReceiver);
                a.expect(tr.sender.dtmf).toBeNull();
                a.expect(tr.mid).toBeNull();
                a.expect(tr.direction).toBe("sendrecv");
                a.expect(tr.currentDirection).toBeNull();

                // setParameters round-trip within same task
                const params = tr.sender.getParameters();
                a.expect(typeof params.transactionId).toBe("string");
                a.expect(params.encodings.length).toBe(2);
                params.encodings[0].active = false;
                await tr.sender.setParameters(params);
                a.expect(tr.sender.getParameters().encodings[0].active).toBe(false);

                // Receiver jitterBufferTarget, sources, getParameters, getStats
                tr.receiver.jitterBufferTarget = 50;
                a.expect(tr.receiver.jitterBufferTarget).toBe(50);
                tr.receiver.jitterBufferTarget = null;
                a.expect(tr.receiver.jitterBufferTarget).toBeNull();
                a.expect(() => {
                    tr.receiver.jitterBufferTarget = 5000;
                }).toThrow(RangeError);
                a.expect(Array.isArray(tr.receiver.getContributingSources())).toBe(true);
                a.expect(Array.isArray(tr.receiver.getSynchronizationSources())).toBe(true);
                a.expect(tr.receiver.getParameters()).toHaveKeys(["codecs", "headerExtensions", "rtcp"]);
                a.expect(await tr.sender.getStats()).toBeInstanceOf(Map);
                a.expect(await tr.receiver.getStats()).toBeInstanceOf(Map);

                // setCodecPreferences valid & reset & invalid
                tr.setCodecPreferences([videoCaps.codecs[0]]);
                tr.setCodecPreferences([]);
                a.expect(() => tr.setCodecPreferences([{ mimeType: "video/bogus", clockRate: 90000 }])).toThrow();

                // direction changes, invalid "stopped" throws TypeError
                tr.direction = "recvonly";
                a.expect(tr.direction).toBe("recvonly");
                a.expect(() => {
                    tr.direction = "stopped";
                }).toThrow(TypeError);

                // setStreams & replaceTrack
                const s2 = new MediaStream();
                tr.sender.setStreams(s2);
                const vt = makeTrack("video");
                await tr.sender.replaceTrack(vt);
                a.expect(tr.sender.track).toBe(vt);
                await tr.sender.replaceTrack(null);
                a.expect(tr.sender.track).toBeNull();

                // stop() sets direction to "stopped" and ends receiver track
                tr.stop();
                a.expect(tr.direction).toBe("stopped");
                a.expect(tr.receiver.track.readyState).toBe("ended");
            } finally {
                pc.close();
            }
        });
    });
});

m.cls("RTCDTMFSender", (c) => {
    c.fn("insertDTMF", (t) => {
        t.it("enforces state/character checks, normalizes a-d, and plays tones over loopback", async (a) => {
            a.expect(globalThis.RTCDTMFSender).toBe(RTCDTMFSender);
            a.expect(() => new RTCDTMFSender()).toThrow(TypeError);

            const x = new RTCPeerConnection(LO);
            const y = new RTCPeerConnection(LO);
            try {
                wireTrickle(x, y);
                const tr = x.addTransceiver(makeTrack("audio"), { direction: "sendrecv" });
                const dtmf = tr.sender.dtmf;
                a.expect(dtmf).toBeInstanceOf(RTCDTMFSender);
                a.expect(dtmf.canInsertDTMF).toBe(false);
                a.expect(dtmf.toneBuffer).toBe("");
                a.expect(() => dtmf.insertDTMF("1")).toThrow();

                await negotiate(x, y);
                await Promise.all([waitState(x, "connected"), waitState(y, "connected")]);

                a.expect(dtmf.canInsertDTMF).toBe(true);
                a.expect(() => dtmf.insertDTMF("12Z")).toThrow();
                a.expect(dtmf.toneBuffer).toBe("");

                const played = [];
                dtmf.ontonechange = (ev) => {
                    played.push(ev.tone);
                };
                const done = waitEvent(dtmf, "tonechange", 10000, (ev) => ev.tone === "");
                dtmf.insertDTMF("1a#", 40, 30);
                a.expect(dtmf.toneBuffer).toBe("1A#");
                await done;
                a.expect(played).toEqual(["1", "A", "#", ""]);
                a.expect(dtmf.toneBuffer).toBe("");
            } finally {
                x.close();
                y.close();
            }
        });
    });
});

// ============================================================================
// RTCPeerConnection, RTCDataChannel, RTCDtlsTransport, RTCIceTransport
// ============================================================================

m.cls("RTCPeerConnection", (c) => {
    c.fn("configuration", (t) => {
        t.it("validates RTCConfiguration, setConfiguration, getConfiguration, and dynaOptions.sdpLimits", async (a) => {
            a.expect(globalThis.RTCPeerConnection).toBe(RTCPeerConnection);
            const cert = await RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256" });
            const pc = new RTCPeerConnection({
                iceServers: [{ urls: "stun:127.0.0.1:3478" }],
                iceTransportPolicy: "all",
                bundlePolicy: "max-bundle",
                rtcpMuxPolicy: "require",
                certificates: [cert],
                iceCandidatePoolSize: 0,
                iceLocalAddresses: ["127.0.0.1"],
                sctpStreams: 64,
                sctpZeroChecksum: true,
            }, {
                sdpLimits: {
                    maxInputBytes: 65536,
                    maxLineBytes: 2048,
                    maxMediaSections: 16,
                    maxCodecsPerSection: 64,
                    maxHeaderExtensions: 32,
                    maxCandidatesPerSection: 32,
                    maxSsrcsPerSection: 32,
                    maxMsidsPerSection: 8,
                    maxSsrcGroups: 8,
                    maxSsrcsPerGroup: 8,
                    maxUnknownLines: 256,
                },
            });
            try {
                const cfg = pc.getConfiguration();
                a.expect(cfg.bundlePolicy).toBe("max-bundle");
                a.expect(cfg.iceTransportPolicy).toBe("all");
                a.expect(cfg.rtcpMuxPolicy).toBe("require");

                // setConfiguration updates iceTransportPolicy; changing bundlePolicy throws
                pc.setConfiguration({ ...cfg, iceTransportPolicy: "relay" });
                a.expect(pc.getConfiguration().iceTransportPolicy).toBe("relay");
                a.expect(() => pc.setConfiguration({ ...cfg, bundlePolicy: "balanced" })).toThrow();

                // Initial state properties
                a.expect(pc.signalingState).toBe("stable");
                a.expect(pc.iceGatheringState).toBe("new");
                a.expect(pc.iceConnectionState).toBe("new");
                a.expect(pc.connectionState).toBe("new");
                a.expect(pc.localDescription).toBeNull();
                a.expect(pc.currentLocalDescription).toBeNull();
                a.expect(pc.pendingLocalDescription).toBeNull();
                a.expect(pc.remoteDescription).toBeNull();
                a.expect(pc.currentRemoteDescription).toBeNull();
                a.expect(pc.pendingRemoteDescription).toBeNull();
                a.expect(pc.canTrickleIceCandidates).toBeNull();
                a.expect(pc.sctp).toBeNull();
            } finally {
                pc.close();
            }

            // Invalid dynaOptions and configuration rejected
            a.expect(() => new RTCPeerConnection(LO, { bogus: 1 })).toThrow(TypeError);
            a.expect(() => new RTCPeerConnection(LO, { sdpLimits: { maxInputBytes: 0 } })).toThrow(RangeError);
            a.expect(() => new RTCPeerConnection(LO, "not-an-object")).toThrow(TypeError);
            a.expect(() => new RTCPeerConnection({ rtcpMuxPolicy: "negotiate" })).toThrow();
            a.expect(() => new RTCPeerConnection({ iceServers: [{ urls: "turn:127.0.0.1:3478" }] })).toThrow();
        });
    });

    c.fn("dataChannelAndTransports", (t) => {
        t.it("connects loopback peers, exchanges text/binary/Blob/negotiated DataChannels, inspects transports and stats", async (a) => {
            a.expect(() => new RTCDtlsTransport()).toThrow(TypeError);
            a.expect(() => new RTCIceTransport()).toThrow(TypeError);

            const x = new RTCPeerConnection(LO);
            const y = new RTCPeerConnection(LO);
            try {
                wireTrickle(x, y);

                // Audio track + stream to also verify ontrack, addTrack, removeTrack, getSenders/Receivers/Transceivers
                const stream = new MediaStream();
                const sender = x.addTrack(makeTrack("audio"), stream);
                a.expect(x.getSenders().length).toBe(1);
                a.expect(x.getReceivers().length).toBe(1);
                a.expect(x.getTransceivers().length).toBe(1);

                // Ordered DCEP channel + pre-negotiated unreliable channel
                const dc = x.createDataChannel("chat", {
                    ordered: true,
                    protocol: "json",
                    priority: "high",
                });
                a.expect(dc).toBeInstanceOf(RTCDataChannel);
                a.expect(dc.label).toBe("chat");
                a.expect(dc.ordered).toBe(true);
                a.expect(dc.protocol).toBe("json");
                a.expect(dc.negotiated).toBe(false);
                a.expect(dc.priority).toBe("high");
                a.expect(dc.binaryType).toBe("arraybuffer");
                a.expect(dc.bufferedAmountLowThreshold).toBe(0);
                dc.bufferedAmountLowThreshold = 1024;
                a.expect(dc.bufferedAmountLowThreshold).toBe(1024);

                // Both maxPacketLifeTime and maxRetransmits throws TypeError
                a.expect(() => x.createDataChannel("bad", { maxPacketLifeTime: 100, maxRetransmits: 2 })).toThrow(TypeError);

                const negX = x.createDataChannel("pre", { negotiated: true, id: 7, ordered: false, maxRetransmits: 0 });
                const negY = y.createDataChannel("pre", { negotiated: true, id: 7, ordered: false, maxRetransmits: 0 });
                a.expect(negX.id).toBe(7);
                a.expect(negX.maxRetransmits).toBe(0);
                a.expect(negX.maxPacketLifeTime).toBeNull();

                const remoteDcP = waitEvent(y, "datachannel", 10000);
                const remoteTrackP = waitEvent(y, "track", 10000);

                await negotiate(x, y);
                await Promise.all([waitState(x, "connected"), waitState(y, "connected")]);

                const trackEv = await remoteTrackP;
                a.expect(trackEv.track.kind).toBe("audio");
                a.expect(trackEv.streams.length).toBe(1);

                const rdc = (await remoteDcP).channel;
                if (dc.readyState !== "open") await waitEvent(dc, "open", 10000);
                if (rdc.readyState !== "open") await waitEvent(rdc, "open", 10000);
                if (negX.readyState !== "open") await waitEvent(negX, "open", 10000);
                if (negY.readyState !== "open") await waitEvent(negY, "open", 10000);

                // Text, ArrayBuffer, and Blob messaging
                const msg1P = waitEvent(rdc, "message", 10000);
                dc.send("hello-webrtc");
                a.expect((await msg1P).data).toBe("hello-webrtc");

                rdc.binaryType = "arraybuffer";
                const msg2P = waitEvent(rdc, "message", 10000);
                dc.send(new Uint8Array([10, 20, 30, 40]));
                const m2 = (await msg2P).data;
                a.expect(m2).toBeInstanceOf(ArrayBuffer);
                a.expect(Array.from(new Uint8Array(m2))).toEqual([10, 20, 30, 40]);

                rdc.binaryType = "blob";
                const msg3P = waitEvent(rdc, "message", 10000);
                dc.send(new Blob([new Uint8Array([7, 8, 9])]));
                const m3 = (await msg3P).data;
                a.expect(m3).toBeInstanceOf(Blob);
                a.expect(m3.size).toBe(3);

                // Negotiated channel echo
                const negMsgP = waitEvent(negY, "message", 10000);
                negX.send("neg-ok");
                a.expect((await negMsgP).data).toBe("neg-ok");

                // Inspect SCTP, DTLS, and ICE transports
                a.expect(x.sctp).not.toBeNull();
                a.expect(x.sctp.state).toBe("connected");
                a.expect(x.sctp.maxMessageSize).toBeGreaterThan(0);
                a.expect(x.sctp.maxChannels).toBeGreaterThan(0);

                const dtls = x.sctp.transport;
                a.expect(dtls).toBeInstanceOf(RTCDtlsTransport);
                a.expect(dtls.state).toBe("connected");
                a.expect(dtls.getRemoteCertificates().length).toBe(1);

                const ice = dtls.iceTransport;
                a.expect(ice).toBeInstanceOf(RTCIceTransport);
                a.expect(ice.component).toBe("rtp");
                a.expect(ice.role).toBe("controlling");
                a.expect(ice.getLocalCandidates().length).toBeGreaterThanOrEqual(1);
                a.expect(ice.getRemoteCandidates().length).toBeGreaterThanOrEqual(1);
                a.expect(ice.getSelectedCandidatePair()).not.toBeNull();
                a.expect(ice.getLocalParameters()).not.toBeNull();
                a.expect(ice.getRemoteParameters()).not.toBeNull();

                // getStats() returns Map with core RTCStats entries
                const stats = await x.getStats();
                a.expect(stats).toBeInstanceOf(Map);
                const types = new Set(Array.from(stats.values()).map((s) => s.type));
                a.expect(types.has("peer-connection")).toBe(true);
                a.expect(types.has("data-channel")).toBe(true);
                a.expect(types.has("transport")).toBe(true);
                a.expect(types.has("sctp-transport")).toBe(true);
                a.expect(types.has("candidate-pair")).toBe(true);
                a.expect(types.has("certificate")).toBe(true);

                // Close data channel cleanly and removeTrack
                const closedP = waitEvent(rdc, "close", 10000);
                dc.close();
                await closedP;
                a.expect(rdc.readyState).toBe("closed");

                x.removeTrack(sender);
                a.expect(sender.track).toBeNull();
            } finally {
                x.close();
                y.close();
            }
        });
    });

    c.fn("signalingAndRestart", (t) => {
        t.it("supports implicit setLocalDescription, rollback, restartIce, and prototypeIntegrity", async (a) => {
            const pc = new RTCPeerConnection(LO);
            try {
                verify.prototypeIntegrity(a, () => {
                    pc.getConfiguration();
                    pc.getTransceivers();
                });

                pc.createDataChannel("s");
                // Implicit setLocalDescription() creates and applies an offer
                await pc.setLocalDescription();
                a.expect(pc.signalingState).toBe("have-local-offer");
                a.expect(pc.pendingLocalDescription).not.toBeNull();
                const ufrag1 = pc.localDescription.sdp.match(/a=ice-ufrag:([^\r\n]+)/)[1];

                // Rollback returns to stable
                await pc.setLocalDescription({ type: "rollback" });
                a.expect(pc.signalingState).toBe("stable");
                a.expect(pc.pendingLocalDescription).toBeNull();

                // restartIce() produces fresh ICE credentials on next offer
                pc.restartIce();
                const offer2 = await pc.createOffer({ iceRestart: true });
                const ufrag2 = offer2.sdp.match(/a=ice-ufrag:([^\r\n]+)/)[1];
                a.expect(ufrag2).not.toBe(ufrag1);

                // Post-close operations reject with InvalidStateError
                pc.close();
                a.expect(pc.signalingState).toBe("closed");
                a.expect(pc.connectionState).toBe("closed");
                await a.rejects(() => pc.createOffer());
                await a.rejects(() => pc.createAnswer());
            } finally {
                pc.close();
            }
        });
    });
});

m.run();
