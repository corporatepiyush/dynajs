// tests/types/webrtc: compile-time contract of src/modules/webrtc/webrtc.d.ts stats, track and certificate types (tsc --strict --noEmit); each @ts-expect-error is a runtime rejection (runtime behaviour re-probed when authored; see REPORT types2).
import { RTCPeerConnection, RTCCertificate } from "dyna:webrtc";
import type { MediaStreamTrack, RTCStats, RTCStatsReport, RTCStatsType, MediaTrackSettings } from "dyna:webrtc";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

async function main() {
    const pc = new RTCPeerConnection();
    const report = await pc.getStats();
    assert<Eq<typeof report, RTCStatsReport>>();
    assert<Eq<typeof report, Map<string, RTCStats>>>();
    for (const [id, st] of report) {
        const idStr: string = id;
        const t: RTCStatsType = st.type;
        const ts: number = st.timestamp;
        const v = st["bytesSent"];
        assert<Eq<typeof v, string | number | boolean | undefined>>();
        void [idStr, t, ts];
    }
    const tr = pc.addTransceiver("audio");
    assert<Eq<Awaited<ReturnType<typeof tr.sender.getStats>>, RTCStatsReport>>();
    assert<Eq<Awaited<ReturnType<typeof tr.receiver.getStats>>, RTCStatsReport>>();

    const track: MediaStreamTrack = tr.receiver.track;
    assert<Eq<ReturnType<typeof track.getSettings>, MediaTrackSettings>>();
    const dev: string = track.getSettings().deviceId;
    void dev;
    assert<Eq<ReturnType<typeof track.getCapabilities>, Record<string, never>>>();
    assert<Eq<ReturnType<typeof track.getConstraints>, Record<string, never>>>();
    const w = track.getCapabilities().width;
    assert<Eq<typeof w, never>>();
    await track.applyConstraints();
    await track.applyConstraints(null);
    await track.applyConstraints({ width: { ideal: 1 } });
    // @ts-expect-error a string is TypeError
    await track.applyConstraints("x");
    // @ts-expect-error a number is TypeError
    await track.applyConstraints(5);

    const c1: RTCCertificate = await RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256" });
    await RTCPeerConnection.generateCertificate({ name: "ecdsa", namedCurve: "P-256", expires: 1000 });
    await RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: 65537, hash: "SHA-256" });
    await RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: { name: "SHA-256" } });
    void c1;
    // @ts-expect-error a bare algorithm name rejects NotSupportedError
    await RTCPeerConnection.generateCertificate("ECDSA");
    // @ts-expect-error ECDSA needs namedCurve
    await RTCPeerConnection.generateCertificate({ name: "ECDSA" });
    // @ts-expect-error only P-256 is supported
    await RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-384" });
    // @ts-expect-error an empty object rejects
    await RTCPeerConnection.generateCertificate({});
    await RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5" });
    await RTCPeerConnection.generateCertificate({ name: "rsassa-pkcs1-v1_5", modulusLength: 2048, publicExponent: 3, hash: "SHA-1" });
}
void main;
