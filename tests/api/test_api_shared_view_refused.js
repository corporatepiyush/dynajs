// covers: integration dyna:crypto.crc32 dyna:compress.gzip dyna:bytes.equal dyna:otp.hotpGenerate dyna:encoding.hexEncode dyna:encoding.base85Encode dyna:uuid.fromBytes dyna:serialize.msgPackDecode dyna:serialize.cborDecode dyna:serialize.bsonDecode dyna:serialize.Binary dyna:serialize.msgPackEncode dyna:serialize.valueHash dyna:http.multipartParse dyna:mqtt.MQTTClient dyna:dkim.sign dyna:ftp.FtpClient dyna:smpp.SmppClient dyna:file.writeFile dyna:grpc.encodeFrame dyna:grpc.decodeFrame dyna:net.UDPSocket dyna:net.delimiterDecoder -- one shared-memory rule
// A view over a SharedArrayBuffer is refused exactly like a bare SharedArrayBuffer: a Worker could change the bytes mid-call.
// Encoders and fetch bodies read their bytes outside dyn_arg_bytes and follow the same rule; a bare SharedArrayBuffer body is a
// string by WebIDL (not a BufferSource). Mutants (red): any one reader's shared check removed.
import { suite } from "../lib/kit.js";
import { crc32 } from "dyna:crypto";
import { gzip, gunzip } from "dyna:compress";
import { equal } from "dyna:bytes";
import { hotpGenerate } from "dyna:otp";
import { hexEncode, base85Encode } from "dyna:encoding";
import { fromBytes } from "dyna:uuid";
import { msgPackEncode, msgPackDecode, cborEncode, cborDecode, bsonEncode, bsonDecode, Binary, valueHash } from "dyna:serialize";
const streamFromBytes = (b) => new Blob([b]).stream();
import { multipartParse, multipartFormat } from "dyna:http";
import * as mqttm from "dyna:mqtt";
import { sign as dkimSign } from "dyna:dkim";
import { FtpClient } from "dyna:ftp";
import { SmppClient } from "dyna:smpp";
import { encodeFrame, decodeFrame } from "dyna:grpc";
import * as filem from "dyna:file";
import * as netm from "dyna:net";

const t = suite("api_shared_view_refused");
const key = new Uint8Array(16).fill(7);
const mq = new mqttm.MQTTClient({ host: "127.0.0.1", port: 1 });
const fc = new FtpClient({ host: "127.0.0.1", port: 1 });
const sp = new SmppClient({ host: "127.0.0.1", port: 1, systemId: "a", password: "b", mode: "transmitter" });
const wdir = filem.makeTempDir("sharedrefused");
const us = new netm.UDPSocket({ port: 0, host: "127.0.0.1" });

const cases = [
    ["CRC32", key, (v) => crc32(v)],
    ["gzip", key, (v) => gzip(v)],
    ["gunzip", gzip(key), (v) => gunzip(v)],
    ["bytes.equal first", key, (v) => equal(v, key)],
    ["bytes.equal second", key, (v) => equal(key, v)],
    ["HOTPGenerate", key, (v) => hotpGenerate(v, 1n)],
    ["HexEncode", key, (v) => hexEncode(v)],
    ["Base85Encode", key, (v) => base85Encode(v)],
    ["uuid.fromBytes", key, (v) => fromBytes(v)],
    ["MsgPackDecode", msgPackEncode({ a: 1 }), (v) => msgPackDecode(v)],
    ["CBORDecode", cborEncode({ a: 1 }), (v) => cborDecode(v)],
    ["BSONDecode", bsonEncode({ a: 1 }), (v) => bsonDecode(v)],
    ["Binary", key, (v) => new Binary(v, 128)],
    ["mqtt.publish", key, (v) => { mq.publish("t", v).catch(() => {}); }],
    ["dkim.sign", key, (v) => { dkimSign(v, { domain: "e.com", selector: "s", privateKey: "x" }).catch(() => {}); }],
    ["ftp.upload", key, (v) => { fc.upload("/x", v).catch(() => {}); }],
    ["smpp.submit data", key, (v) => { sp.submit({ from: "1", to: "2", data: v }).catch(() => {}); }],
    ["file.writeFile", key, (v) => filem.writeFile(new filem.Path(wdir + "/w.bin"), v)],
    ["udp.send", key, (v) => us.send(v, "127.0.0.1", us.port)],
    ["net.delimiterDecoder delimiter", [10], (v) => netm.delimiterDecoder({ delimiter: v, maxFrameLength: 64 })],
    ["grpc.encodeFrame", key, (v) => encodeFrame(v)],
    ["grpc.decodeFrame", encodeFrame(key), (v) => decodeFrame(v)],
];

const shared = (bytes) => {
    const u = new Uint8Array(new SharedArrayBuffer(bytes.length + 4), 2, bytes.length);
    u.set(bytes);
    return u;
};

for (const [name, bytes, call] of cases) {
    t.test(name, (a) => {
        call(new Uint8Array(bytes));
        const view = shared(bytes);
        a.throws(() => call(view), TypeError, "view over shared memory");
        a.throws(() => call(new DataView(view.buffer, 2, bytes.length)), TypeError, "DataView over shared memory");
        const bare = new SharedArrayBuffer(bytes.length);
        new Uint8Array(bare).set(bytes);
        a.throws(() => call(bare), TypeError, "bare SharedArrayBuffer");
    });
}

const part = multipartFormat([{ name: "a", value: "v" }], "x").body;
const readers = [
    ["MsgPackEncode", key, (v) => msgPackEncode(v)],
    ["MsgPackEncode nested", key, (v) => msgPackEncode({ a: [v] })],
    ["CBOREncode", key, (v) => cborEncode(v)],
    ["ValueHash", key, (v) => valueHash(v)],
    ["BSONEncode field", key, (v) => bsonEncode({ a: v })],
    ["stream.fromBytes", key, (v) => streamFromBytes(v)],
    ["MultipartParse", part, (v) => multipartParse("multipart/form-data; boundary=x", v)],
    ["MultipartFormat body", key, (v) => multipartFormat([{ name: "a", body: v }], "x")],
];

for (const [name, bytes, call] of readers) {
    t.test(name, (a) => {
        call(new Uint8Array(bytes));
        const view = shared(bytes);
        a.throws(() => call(view), TypeError, "view over shared memory");
        a.throws(() => call(new DataView(view.buffer, 2, bytes.length)), TypeError, "DataView over shared memory");
    });
}

t.test("a bare SharedArrayBuffer is refused where a bare buffer is read", (a) => {
    const fill = (bytes) => { const sab = new SharedArrayBuffer(bytes.length); new Uint8Array(sab).set(bytes); return sab; };
    a.throws(() => streamFromBytes(fill(key)), TypeError, "stream.fromBytes");
    a.throws(() => bsonEncode({ a: fill(key) }), TypeError, "BSONEncode field");
    a.throws(() => multipartParse("multipart/form-data; boundary=x", fill(part)), TypeError, "MultipartParse");
});

t.test("Response and Request bodies refuse a view over shared memory", async (a) => {
    const url = "http://a.example/", view = shared(key);
    const bodies = [view, new DataView(view.buffer), new Uint32Array(new SharedArrayBuffer(8)), new Uint8Array(new SharedArrayBuffer(0))];
    for (const b of bodies) {
        a.throws(() => new Response(b), TypeError, "Response " + b.constructor.name + " " + b.byteLength);
        a.throws(() => new Request(url, { method: "POST", body: b }), TypeError, "Request " + b.constructor.name + " " + b.byteLength);
        await a.rejects(fetch(url, { method: "POST", body: b }), { type: TypeError, message: /SharedArrayBuffer/ }, "fetch " + b.constructor.name);
    }
    a.eq(await new Response(new Uint8Array([104, 105])).text(), "hi", "an unshared view is a body");
    a.eq(await new Response(new SharedArrayBuffer(3)).text(), "[object SharedArrayBuffer]", "a bare SharedArrayBuffer is not a BufferSource");
});

await t.run();
for (const c of [mq, fc, sp, us]) try { c.close(); } catch (e) {}
filem.removeAll(wdir);
