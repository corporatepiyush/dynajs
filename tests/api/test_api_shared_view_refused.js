// covers: integration dyna:crypto.CRC32 dyna:compress.gzip dyna:bytes.equal dyna:otp.HOTPGenerate dyna:encoding.HexEncode dyna:encoding.Base85Encode dyna:uuid.fromBytes dyna:serialize.MsgPackDecode dyna:serialize.CBORDecode dyna:serialize.BSONDecode dyna:serialize.Binary dyna:serialize.MsgPackEncode dyna:serialize.ValueHash dyna:http.MultipartParse -- one shared-memory rule
// A view over a SharedArrayBuffer is refused exactly like a bare SharedArrayBuffer: a Worker could change the bytes mid-call.
// Encoders and fetch bodies read their bytes outside dyn_arg_bytes and follow the same rule; a bare SharedArrayBuffer body is a
// string by WebIDL (not a BufferSource). Mutants (red): any one reader's shared check removed.
import { suite } from "../lib/kit.js";
import { CRC32 } from "dyna:crypto";
import { gzip, gunzip } from "dyna:compress";
import { equal } from "dyna:bytes";
import { HOTPGenerate } from "dyna:otp";
import { HexEncode, Base85Encode } from "dyna:encoding";
import { fromBytes } from "dyna:uuid";
import { MsgPackEncode, MsgPackDecode, CBOREncode, CBORDecode, BSONEncode, BSONDecode, Binary, ValueHash } from "dyna:serialize";
const streamFromBytes = (b) => new Blob([b]).stream();
import { MultipartParse, MultipartFormat } from "dyna:http";

const t = suite("api_shared_view_refused");
const key = new Uint8Array(16).fill(7);

const cases = [
    ["CRC32", key, (v) => CRC32(v)],
    ["gzip", key, (v) => gzip(v)],
    ["gunzip", gzip(key), (v) => gunzip(v)],
    ["bytes.equal first", key, (v) => equal(v, key)],
    ["bytes.equal second", key, (v) => equal(key, v)],
    ["HOTPGenerate", key, (v) => HOTPGenerate(v, 1n)],
    ["HexEncode", key, (v) => HexEncode(v)],
    ["Base85Encode", key, (v) => Base85Encode(v)],
    ["uuid.fromBytes", key, (v) => fromBytes(v)],
    ["MsgPackDecode", MsgPackEncode({ a: 1 }), (v) => MsgPackDecode(v)],
    ["CBORDecode", CBOREncode({ a: 1 }), (v) => CBORDecode(v)],
    ["BSONDecode", BSONEncode({ a: 1 }), (v) => BSONDecode(v)],
    ["Binary", key, (v) => new Binary(v, 128)],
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

const part = MultipartFormat([{ name: "a", value: "v" }], "x").body;
const readers = [
    ["MsgPackEncode", key, (v) => MsgPackEncode(v)],
    ["MsgPackEncode nested", key, (v) => MsgPackEncode({ a: [v] })],
    ["CBOREncode", key, (v) => CBOREncode(v)],
    ["ValueHash", key, (v) => ValueHash(v)],
    ["BSONEncode field", key, (v) => BSONEncode({ a: v })],
    ["stream.fromBytes", key, (v) => streamFromBytes(v)],
    ["MultipartParse", part, (v) => MultipartParse("multipart/form-data; boundary=x", v)],
    ["MultipartFormat body", key, (v) => MultipartFormat([{ name: "a", body: v }], "x")],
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
    a.throws(() => BSONEncode({ a: fill(key) }), TypeError, "BSONEncode field");
    a.throws(() => MultipartParse("multipart/form-data; boundary=x", fill(part)), TypeError, "MultipartParse");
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
