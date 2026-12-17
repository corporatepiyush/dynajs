// covers: contract c:src/modules/libc/libc-wst-rs.c c:src/modules/oauth2/oauth2-parse.c c:src/modules/http/http-websocket-client.c c:src/modules/scrape/scrape-fetcher.c c:src/modules/s3/s3-opts.c c:src/modules/schema/schema-compile.c c:src/modules/webrtc/webrtc-media.c c:src/modules/webrtc/webrtc-pc.c c:src/modules/http/http-cookiejar.c -- embedded NUL refusal in enum and option names
// An enum value, option key or credential with an embedded NUL is not the name before the NUL.
import { suite } from "../lib/kit.js";
import { parseTokenResponse } from "dyna:oauth2";
import { WsClient, CookieJar } from "dyna:http";
import "dyna:webrtc";
import { Fetcher } from "dyna:scrape";
import { S3Client } from "dyna:s3";
import { Schema } from "dyna:schema";

const t = suite("nul_enum_names");

async function refused(a, what, fn) {
    let err = null;
    try { await fn(); } catch (e) { err = e; }
    a.ok(err instanceof TypeError, what + ": " + String(err));
}

t.test("embedded NUL in enum values, option keys, and credentials is refused", async (a) => {
    await refused(a, "ReadableStream type", () => new ReadableStream({ type: "bytes\0x" }));
    await refused(a, "getReader mode", () => new ReadableStream({ type: "bytes" }).getReader({ mode: "byob\0x" }));
    await refused(a, "token_type", () => parseTokenResponse('{"access_token":"a","token_type":"Bearer\\u0000mac"}'));
    await refused(a, "WsClient url", () => new WsClient("ws://127.0.0.1:9/\0evil", {}).close());
    await refused(a, "Fetcher agent", () => new Fetcher({ agent: "bot\0/evil" }).close());
    const s3 = new S3Client({ endpoint: "http://127.0.0.1:9", accessKeyId: "a", secretAccessKey: "b", region: "r", maxAttempts: 1 });
    await refused(a, "S3 option key", () => s3.headObject("bucket", "k", { "versionId\0x": "1" }));
    const vocab = "https://json-schema.org/draft/2020-12/vocab/";
    await refused(a, "schema vocabulary", () => Schema.compile({ $schema: "urn:meta", type: "string" }, {
        schemas: { "urn:meta": { $schema: "https://json-schema.org/draft/2020-12/schema", $id: "urn:meta", $vocabulary: { [vocab + "core"]: true, [vocab + "validation\0x"]: true } } },
    }));
    await refused(a, "S3 metadata name", () => s3.putObject("bucket", "k", "x", { metadata: { "a\0b": "v" } }));
    a.eq(new CookieJar().storeResponse("http://a.example/", { "set-cookie\0x": "a=1" }), 0, "cookie header name");
    const pc = new RTCPeerConnection();
    const peer = new RTCPeerConnection();
    const track = pc.addTransceiver("audio").receiver.track;
    const stream = new MediaStream([track]);
    a.ok(stream.getTrackById(track.id) && !stream.getTrackById(track.id + "\0x"), "getTrackById");
    const offer = await pc.createOffer();
    await refused(a, "description type", () => peer.setRemoteDescription({ type: "offer\0x", sdp: offer.sdp }));
    await peer.setRemoteDescription(offer);
    await refused(a, "ICE candidate", () => peer.addIceCandidate({ candidate: "candidate:1 1 udp 1 127.0.0.1 9 typ host\0zz", sdpMid: "0" }));
    pc.close();
    peer.close();
});

await t.run();
