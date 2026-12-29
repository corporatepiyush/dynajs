// covers: integration dyna:uring.* dyna:net.* dyna:http.* dyna:file.* dyna:sys.Spawn dyna:jobqueue.* -- end-to-end network, disk, pipe, timer, and dependent module verification under io_uring
import { describeModule } from "dyna:test";
import { TCPServer, UDPSocket, connectHappy } from "dyna:net";
import { HTTPServer, App, fetch } from "dyna:http";
import { Path, File, makeTempDir, makeDir, removeAll, async as fsAsync } from "dyna:file";
import * as sys from "dyna:sys";
import { JobQueue } from "dyna:jobqueue";
import * as compress from "dyna:compress";
import * as hash from "dyna:hash";

let uring = null;
try {
    uring = await import("dyna:uring");
} catch (_) {
    uring = null;
}

const m = describeModule("dyna:uring");
const enc = new TextEncoder();
const dec = new TextDecoder();

function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
}

function concatBytes(chunks) {
    let total = 0;
    for (const c of chunks) total += c.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return out;
}

function withDeadline(promise, ms, label) {
    let timer = null;
    return Promise.race([
        promise.finally(() => { if (timer !== null) clearTimeout(timer); }),
        new Promise((_, reject) => {
            timer = setTimeout(() => reject(new Error(`deadline exceeded (${ms}ms): ${label}`)), ms);
        }),
    ]);
}

let tmpDir = null;

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-uring-e2e");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

m.fn("readFile", (t) => {
    t.it("exercises concurrent async disk I/O and dyna:uring readers/checksums", async (a) => {
        const sub = tmpDir.join("disk");
        await fsAsync.makeDir(sub, { recursive: true });
        const files = [];
        const payloads = [];
        for (let i = 0; i < 16; i++) {
            const p = sub.join(`chunk_${i}.bin`);
            const raw = enc.encode(`uring-disk-payload-${i}:`.repeat(2048));
            files.push(p);
            payloads.push(raw);
        }

        await Promise.all(files.map((p, i) => fsAsync.writeFile(p, payloads[i], { atomic: true, fsync: i % 4 === 0 })));
        const readBack = await Promise.all(files.map((p) => fsAsync.readBytes(p)));
        for (let i = 0; i < files.length; i++) {
            a.expect(readBack[i].length).toBe(payloads[i].length);
            a.expect(hash.sha256Hex(readBack[i])).toBe(hash.sha256Hex(payloads[i]));
        }

        const copyDst = sub.join("copied.bin");
        await fsAsync.copyFile(files[0], copyDst, { overwrite: true });
        a.expect((await fsAsync.stat(copyDst)).size).toBe(payloads[0].length);

        if (uring) {
            const targetPath = new Path(files[0].toString());
            const syncSum = uring.checksum(targetPath, false);
            a.expect(syncSum.bytes).toBe(payloads[0].length);
            try {
                const uringBytes = uring.readFileBytes(targetPath);
                a.expect(hash.sha256Hex(uringBytes)).toBe(hash.sha256Hex(payloads[0]));
                const uringSum = uring.checksum(targetPath, true);
                a.expect(uringSum.bytes).toBe(syncSum.bytes);
                a.expect(uringSum.sum).toBe(syncSum.sum);
            } catch (e) {
                a.expect(String(e && e.message)).toMatch(/io_uring|unsupported|not available|unavailable|EPERM|ENOSYS/i);
            }
        }
    });
});

m.fn("network", (t) => {
    t.it("drives concurrent TCP echo connections, large payloads, and UDP datagram bursts", async (a) => {
        const srv = new TCPServer({ port: 0, maxConnections: 64, highWaterMark: 262144 });
        srv.start({
            data(conn, bytes) {
                conn.write(bytes);
            },
        });
        try {
            const clients = Array.from({ length: 12 }, (_, idx) => (async () => {
                const body = enc.encode(`tcp-uring-${idx}-` + "X".repeat(32768));
                const wantHash = hash.sha256Hex(body);
                const echoed = await withDeadline(new Promise((resolve, reject) => {
                    const chunks = [];
                    let gotLen = 0;
                    const handlers = {
                        connect(conn, err) {
                            if (err || !conn) {
                                reject(new Error(err || "connect failed"));
                                return;
                            }
                            conn.write(body);
                            if (conn.bufferedAmount === 0) conn.end();
                        },
                        drain(conn) {
                            if (conn.bufferedAmount === 0) conn.end();
                        },
                        data(conn, bytes) {
                            chunks.push(new Uint8Array(bytes));
                            gotLen += bytes.length;
                            if (gotLen >= body.length) {
                                conn.close();
                                resolve(concatBytes(chunks));
                            }
                        },
                        close() {
                            if (gotLen < body.length) resolve(concatBytes(chunks));
                        },
                    };
                    if (idx % 2 === 0) {
                        TCPServer.connect({ host: "127.0.0.1", port: srv.port }, handlers);
                    } else {
                        connectHappy("127.0.0.1", srv.port, { fallbackMs: 1000 }, handlers);
                    }
                }), 5000, `tcp roundtrip ${idx}`);
                a.expect(echoed.length).toBe(body.length);
                a.expect(hash.sha256Hex(echoed)).toBe(wantHash);
            })());
            await Promise.all(clients);
        } finally {
            srv.close();
        }

        const u1 = new UDPSocket({ port: 0, host: "127.0.0.1" });
        const u2 = new UDPSocket({ port: 0, host: "127.0.0.1" });
        try {
            let echoed = 0;
            let resolveAll = null;
            const allDone = new Promise((resolve) => { resolveAll = resolve; });
            u1.start({
                message(data, from) {
                    u1.send(data, from.address, from.port);
                },
            });
            u2.start({
                message(data) {
                    if (dec.decode(data).startsWith("dg:")) {
                        echoed++;
                        if (echoed === 64 && resolveAll) resolveAll();
                    }
                },
            });
            for (let i = 0; i < 64; i++) {
                u2.send(`dg:${i}`, "127.0.0.1", u1.port);
                if (i % 8 === 7) await sleep(2);
            }
            await withDeadline(allDone, 5000, "udp 64 datagrams");
            a.expect(echoed).toBe(64);
        } finally {
            u1.close();
            u2.close();
        }
    });
});

m.fn("http", (t) => {
    t.it("serves concurrent HTTP requests, static files, compressed bodies, pipes, and JobQueue together", async (a) => {
        const staticDir = tmpDir.join("static");
        makeDir(staticDir, { recursive: true });
        const staticPayload = "static-uring-file-content-".repeat(1024);
        new File(staticDir.join("asset.txt")).writeText(staticPayload);

        const app = new App({ port: 0, host: "127.0.0.1", workers: 1, backlog: 128, compress: false });
        app.static("/assets", staticDir);
        app.post("/echo-z", (req) => {
            const raw = enc.encode(typeof req.body === "string" ? req.body : "");
            const gz = compress.gzip(raw);
            return {
                status: 200,
                contentType: "application/octet-stream",
                headers: { "x-raw-sha": hash.sha256Hex(raw) },
                body: gz,
            };
        });
        app.start();

        const fastSrv = new HTTPServer({
            port: 0,
            host: "127.0.0.1",
            routes: { "/ping": "pong" },
        });
        fastSrv.start();

        const dbPath = tmpDir.join("uring_jq.db");
        const jq = new JobQueue(dbPath, { durable: false, strictLease: true, maxAttempts: 2 });
        let jqDone = 0;
        const worker = jq.process(async (job) => {
            const r = await fetch(`http://127.0.0.1:${fastSrv.port}/ping`);
            a.expect(await r.text()).toBe("pong");
            jqDone++;
            return job.payload;
        }, { concurrency: 8, leaseMs: 250, pollMs: 30 });

        try {
            await jq.addMany(Array.from({ length: 24 }, (_, i) => `job-${i}`));

            const httpReqs = Array.from({ length: 20 }, (_, i) => (async () => {
                if (i % 2 === 0) {
                    const r = await fetch(`http://127.0.0.1:${app.port}/assets/asset.txt`);
                    a.expect(r.status).toBe(200);
                    a.expect(await r.text()).toBe(staticPayload);
                } else {
                    const bodyText = `http-post-${i}-` + "Z".repeat(4096);
                    const body = enc.encode(bodyText);
                    const r = await fetch(`http://127.0.0.1:${app.port}/echo-z`, { method: "POST", body: bodyText });
                    a.expect(r.status).toBe(200);
                    const gz = new Uint8Array(await r.arrayBuffer());
                    const inflated = compress.gunzip(gz);
                    a.expect(hash.sha256Hex(inflated)).toBe(r.headers.get("x-raw-sha"));
                    a.expect(hash.sha256Hex(inflated)).toBe(hash.sha256Hex(body));
                }
            })());

            const spawnTasks = Array.from({ length: 6 }, (_, i) => (async () => {
                const p = new sys.Spawn("sh", ["-c", `printf 'pipe-ok-${i}\\n'; sleep 0.01; printf 'pipe-end-${i}\\n'`], { stdin: "ignore" });
                let out = "";
                for await (const chunk of p.stdout) out += dec.decode(chunk, { stream: true });
                out += dec.decode();
                const w = await p.wait();
                p.close();
                a.expect(w.code).toBe(0);
                a.expect(out).toBe(`pipe-ok-${i}\npipe-end-${i}\n`);
            })());

            await withDeadline(Promise.all([...httpReqs, ...spawnTasks]), 15000, "concurrent http + spawn pipes");

            const dl = Date.now() + 10000;
            while (jqDone < 24 && Date.now() < dl) await sleep(15);
            a.expect(jqDone).toBe(24);
            a.expect(await jq.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });
        } finally {
            await worker.stop();
            await jq.close();
            app.close();
            fastSrv.stop();
            fastSrv.close();
        }
    });
});

await m.run();
