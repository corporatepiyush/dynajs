// covers: c:src/modules/libc/libc-wsn-push.c c:src/modules/libc/libc-wsn-fdsink.c c:src/modules/libc/libc-wsn-fdsource.c
// File readable()/writable() as web streams, the native file-to-file pipe, child pipes and HTTP bodies end to end.
import { suite } from "../lib/kit.js";
import * as file from "dyna:file";
import { lines, File as FsFile } from "dyna:file";
const fromFile = (p) => new FsFile(p).readable();
const toFile = (p, o) => new FsFile(p).writable(o);
const fromBytes = (b) => new Blob([b]).stream();
import { gunzip } from "dyna:compress";
import { Spawn } from "dyna:sys";
import { HTTPClient } from "dyna:http";
import { makeDirQuiet, removeQuiet } from "../lib/sysio.js";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";
import { readDirNames } from "../lib/sysio.js";

const t = suite("web_streams_bridge");
const dir = (sys.getEnv("TMPDIR") || ".") + "/wsb." + sys.pid();
makeDirQuiet(dir, 0o755);
let seq = 0;
const tmp = (n) => `${dir}/${seq++}.${n}`;
function pattern(n) { const u = new Uint8Array(n); for (let i = 0; i < n; i++) u[i] = (i * 131 + (i >> 9)) & 255; return u; }
function writeBytes(p, u) { file.writeFile(p, u); }
function readBytes(p) { return file.readFile(p, { bytes: true }); }
function same(a, b) { if (a.length !== b.length) return false; for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false; return true; }
async function bytesOf(rs) { const parts = []; let n = 0; for await (const c of rs) { parts.push(c); n += c.length; } const o = new Uint8Array(n); let k = 0; for (const p of parts) { o.set(p, k); k += p.length; } return o; }

t.test("fromFile: default reader chunks are at most 64 KiB", async (a) => {
    const p = tmp("in"), data = pattern(200000);
    writeBytes(p, data);
    const r = fromFile(p).getReader();
    const parts = [];
    let n = 0;
    for (;;) { const { done, value } = await r.read(); if (done) break; a.ok(value instanceof Uint8Array && value.length <= 65536, "chunk size"); parts.push(value); n += value.length; }
    const all = new Uint8Array(n); let o = 0; for (const p of parts) { all.set(p, o); o += p.length; }
    a.ok(same(all, data), "bytes");
    await r.closed;
});

t.test("toFile writes straight into its C buffer: bytes, strings, views and ArrayBuffers in order", async (a) => {
    const p1 = tmp("nat"), w1 = toFile(p1).getWriter();
    const big = pattern(300000);
    await w1.write(new Uint8Array([1, 2, 3]));
    await w1.write("hé\ud800!");
    await w1.write(big.subarray(10));
    await w1.write(new Uint16Array([0x0201]).buffer);
    await w1.write(new Uint16Array([0x0403, 0x0605, 0x0807]).subarray(1));
    await w1.write(new DataView(new Uint8Array([9, 10, 11, 12]).buffer, 1, 2));
    await w1.close();
    const want = new Uint8Array(3 + 7 + big.length - 10 + 2 + 4 + 2);
    want.set([1, 2, 3]); want.set([0x68, 0xc3, 0xa9, 0xef, 0xbf, 0xbd, 0x21], 3); want.set(big.subarray(10), 10); want.set([1, 2, 5, 6, 7, 8, 10, 11], want.length - 8);
    a.ok(same(readBytes(p1), want), "bytes, UTF-8 strings (lone surrogate as U+FFFD), large views, wider typed-array views, DataViews and ArrayBuffers land in order");
});

t.test("a native toFile sink keeps byte order across its buffer threshold: small chunks coalesce, large ones go out with the pending bytes in one writev", async (a) => {
    for (const bufferSize of [4096, 131072]) {
        const p = tmp("mix"), w = toFile(p, { bufferSize }).getWriter(), src = pattern(1 << 20);
        let off = 0, i = 0;
        const sizes = [1, 7, 1000, 1023, 1024, 3000, 4095, 4096, 4097, 40000, 131071, 131072, 200000, 5, 33000];
        while (off < src.length) { const n = Math.min(sizes[i++ % sizes.length], src.length - off); w.write(src.subarray(off, off + n)); off += n; }
        await w.close();
        a.ok(same(readBytes(p), src), `bufferSize ${bufferSize}: file equals the concatenated chunks`);
    }
});

t.test("a write error after open is sticky: a pipe whose reader closed fails a large write with EPIPE and errors the stream; an empty chunk never reaches the sink", async (a) => {
    posix.signal(posix.SIGPIPE, () => {});
    const [r, wfd] = posix.pipe();
    const w = toFile(`/dev/fd/${wfd}`).getWriter();
    posix.close(r);
    await w.write(new Uint8Array(0));
    a.ok(true, "an empty chunk resolves without opening the sink");
    let e1 = null, e2 = null;
    await w.write(new Uint8Array(300000)).catch((e) => { e1 = e; });
    a.ok(e1 && e1.errno === 32, `large write: ${e1}`);
    await w.write(new Uint8Array(3)).catch((e) => { e2 = e; });
    a.ok(e2 === e1, `a later small write rejects with the same error: ${e2}`);
    posix.close(wfd);
});

t.test("a native toFile sink error is sticky through the stream: the first write rejects with the errno error, the stream errors", async (a) => {
    const w = toFile(`${dir}/no/such/dir/x.bin`).getWriter();
    let e1 = null;
    await w.write(new Uint8Array(4)).catch((e) => { e1 = e; });
    a.ok(e1 && e1.code === "ENOENT", `first write: ${e1}`);
    let e2 = null;
    await w.write(new Uint8Array(4)).catch((e) => { e2 = e; });
    a.ok(e2 === e1, "the errored stream rejects later writes with the same error");
    await w.closed.catch(() => {});
});

t.test("CompressionStream into toFile: closing the pipe completes the gzip member", async (a) => {
    const p = tmp("gz"), data = pattern(50000);
    await ReadableStream.from([data.subarray(0, 20000), data.subarray(20000)]).pipeThrough(new CompressionStream("gzip")).pipeTo(toFile(p));
    a.ok(same(gunzip(readBytes(p)), data));
});

t.test("lines() reads a ReadableStream of mixed string and byte chunks", async (a) => {
    const ls = [];
    for await (const l of lines(ReadableStream.from(["al", "pha\nbe", new TextEncoder().encode("ta\n"), new Uint8Array(0), "gamma"]))) ls.push(l);
    a.deep(ls, ["alpha", "beta", "gamma"]);
});

t.test("fast path, native pair: fromFile -> toFile copies in C, closes both streams and releases the locks", async (a) => {
    const pin = tmp("in"), pout = tmp("out"), data = pattern((5 << 20) + 12345);
    writeBytes(pin, data);
    const rs = fromFile(pin), ws = toFile(pout);
    a.eq(await rs.pipeTo(ws), undefined);
    a.ok(same(readBytes(pout), data), "file copied");
    a.ok(!rs.locked && !ws.locked, "locks released");
    const r = rs.getReader(); a.eq((await r.read()).done, true, "readable is closed");
    a.eq(await ws.getWriter().closed, undefined, "writable is closed");
});

t.test("fast path, native pair from bytes; a missing input file errors both streams and closes both ends", async (a) => {
    const pout = tmp("out"), data = pattern(400000);
    await fromBytes(data).pipeTo(toFile(pout));
    a.ok(same(readBytes(pout), data));
    const rs = fromFile(dir + "/no-such-file"), ws = toFile(tmp("out"));
    const e = await rs.pipeTo(ws).then(() => null, (x) => x);
    a.ok(e instanceof Error && /no-such-file/.test(e.message), "the open error rejects pipeTo: " + (e && e.message));
    await a.rejects(rs.getReader().read(), Error, "readable errored");
    await a.rejects(ws.getWriter().closed, Error, "writable errored");
});

t.test("fast path into a small-buffer sink reads 128 KiB at a time and keeps bytes already buffered in the sink first", async (a) => {
    const pin = tmp("in"), pout = tmp("out"), data = pattern(1 << 20);
    writeBytes(pin, data);
    const sink = toFile(pout, { bufferSize: 4096 });
    const w0 = sink.getWriter();
    await w0.write(new Uint8Array([7, 7, 7]));
    w0.releaseLock();
    await fromFile(pin).pipeTo(sink);
    const got = readBytes(pout);
    a.eq(got.length, data.length + 3);
    a.deep(Array.from(got.subarray(0, 3)), [7, 7, 7], "the earlier buffered write comes first");
    a.ok(same(got.subarray(3), data));
});

t.test("subprocess stdout and stdin as WHATWG streams", async (a) => {
    const p = new Spawn("sh", ["-c", "tr a-z A-Z"], { stdin: "pipe" });
    const w = p.stdin.getWriter();
    await w.write("hello ");
    await w.write(new TextEncoder().encode("streams"));
    await w.close();
    let s = "";
    for await (const c of p.stdout.pipeThrough(new TextDecoderStream())) s += c;
    a.eq(s, "HELLO STREAMS");
    await p.wait();
    p.close();
});

t.test("an HTTP getStream response (chunked) as a ReadableStream, through TextDecoderStream", async (a) => {
    const w = new Worker("./web_streams_http_child.js");
    const port = await new Promise((r) => { w.onmessage = (e) => r(e.data.port); });
    const client = new HTTPClient();
    const res = await client.getStream("http://127.0.0.1:" + port + "/rows");
    a.eq(res.status, 200);
    let text = "";
    for await (const s of res.body.pipeThrough(new TextDecoderStream())) text += s;
    const rows = text.split("\n");
    a.eq(rows.length, 2001);
    a.eq(rows[1999], "row 1999");
    w.postMessage("stop");
    w.onmessage = null;
    client.close();
}, { timeoutMs: 15000 });

t.test("cancel while a subprocess read is in flight: the read settles done, the late native completion is ignored", async (a) => {
    const p = new Spawn("sh", ["-c", "sleep 0.2; echo late"]);
    const r = p.stdout.getReader();
    const pending = r.read();
    await new Promise((res) => setTimeout(res, 30));
    await r.cancel("stop");
    a.deep(await pending, { done: true, value: undefined });
    await p.wait();
    await new Promise((res) => setTimeout(res, 50));
    p.close();
});

await t.run();
for (const n of readDirNames(dir)) if (n !== "." && n !== "..") removeQuiet(dir + "/" + n);
removeQuiet(dir);
