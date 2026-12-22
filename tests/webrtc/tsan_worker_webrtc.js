// covers: dyna:webrtc in Workers (P1 review concurrency note 4). Four Workers and the main thread each connect a pair
// of RTCPeerConnections over loopback, generate an ECDSA and an RSA certificate (the io-pool offload), exchange 300
// messages and close. Under ThreadSanitizer (tests/ctest/run.sh tsan-workers) any process-global state the stack
// shares (the DTLS BIO method, SSL_CTX, RNG, SCTP slot caches, class ids) shows up as a data race; on an ordinary build
// it checks that every Worker completes. A peer connection cannot leave its thread: postMessage of an
// RTCPeerConnection or RTCDataChannel throws (not structured-cloneable), so no PC is ever used from another Worker.
import { RTCPeerConnection } from "dyna:webrtc";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { removeQuiet } from "../lib/sysio.js";
const N = 300;
const body = `
const LO = { iceLocalAddresses: ["127.0.0.1"] };
async function run() {
    const c1 = await RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256" });
    const c2 = await RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: "SHA-256" });
    const x = new RTCPeerConnection({ ...LO, certificates: [c1] }), y = new RTCPeerConnection({ ...LO, certificates: [c2] });
    x.onicecandidate = (e) => { if (e.candidate) y.addIceCandidate(e.candidate); };
    y.onicecandidate = (e) => { if (e.candidate) x.addIceCandidate(e.candidate); };
    const dc = x.createDataChannel("w");
    let got = 0;
    const done = new Promise((res) => {
        y.ondatachannel = (e) => { e.channel.onmessage = () => { if (++got === ${N}) res(); }; };
    });
    dc.onopen = () => { for (let i = 0; i < ${N}; i++) dc.send("m" + i); };
    const o = await x.createOffer(); await x.setLocalDescription(o); await y.setRemoteDescription(o);
    const a = await y.createAnswer(); await y.setLocalDescription(a); await x.setRemoteDescription(a);
    await Promise.race([done, new Promise((r) => setTimeout(r, 20000))]);
    x.close(); y.close();
    return got;
}
`;
const W = (sys.getEnv("TMPDIR") || "/tmp") + "/dj_tsan_rtc." + sys.pid() + ".js";
file.writeFile(W, `\nimport { RTCPeerConnection } from "dyna:webrtc";\n${body}\nrun().then((n) => Worker.parent.postMessage(n), (e) => Worker.parent.postMessage("ERR " + e));\n`);
const run = new Function("RTCPeerConnection", body + "\nreturn run;")(RTCPeerConnection);
const got = await new Promise((resolve) => {
    const out = [];
    for (let k = 0; k < 4; k++) { const w = new Worker(W); w.onmessage = (e) => { out.push(e.data); w.onmessage = null; if (out.length === 4) resolve(out); }; }
    setTimeout(() => resolve(["TIMEOUT", out]), 60000);
});
const mine = await run();
removeQuiet(W);
let refused = 0;
const probe = new Worker("data:text/javascript,");
const pc = new RTCPeerConnection();
const ch = pc.createDataChannel("p");
for (const v of [pc, ch]) { try { probe.postMessage(v); } catch (e) { refused++; } }
pc.close();
probe.onmessage = null;
const ok = JSON.stringify(got) === JSON.stringify([N, N, N, N]) && mine === N && refused === 2;
print("tsan_worker_webrtc: " + (ok ? "ok" : "FAILED " + JSON.stringify(got) + " main " + mine + " refused " + refused) + " (4 workers + main, " + N + " messages each)");
if (!ok) sys.exit(1);
sys.exit(0);
