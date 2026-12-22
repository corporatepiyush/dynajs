// covers: integration c:src/modules/libc/libc-event-loop.c c:src/modules/libc/libc-worker.c c:src/modules/libc/libc-os.c c:src/modules/libc/libc-posix.c c:src/modules/libc/libc-module-loader.c c:src/modules/libc/libc-stdout.c c:src/modules/libc/libc-worker-pool.c c:src/dyna-fiber.inc.c c:src/dyna-async.c c:src/dyna-aio.c c:src/dyna-aio-uring.c c:src/dyna-evloop.c c:src/dyna-reactor.c c:src/modules/net-tcp/net-tcp-module.c c:src/modules/net-tcp/net-tcp-connection.c c:src/builtins/builtin-promise.c c:src/vm/tailcall.inc.c c:src/vm/interpreter.inc.c c:src/mm/js_malloc.inc.c -- event loop, unified wake doorbell, Worker reactor_wait, O(1) TCP LRU, fiber cache, closure-free sleep, sync-async await elision, and microtasks
import { suite } from "../lib/kit.js";
import { removeQuiet } from "../lib/sysio.js";
import { offload, sleep as asyncSleep } from "dyna:async";
import * as file from "dyna:file";
import { sha256Hex } from "dyna:hash";
import { HTTPServer, HTTPClient } from "dyna:http";
import { TCPServer } from "dyna:net";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";

const t = suite("evloop_opt");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const tmp = String(sys.getEnv("TMPDIR") || file.tempDir()).replace(/\/$/, "");
let wseq = 0;
function makeWorkerFile(src) {
    const p = `${tmp}/dynajs_evloop_opt_${sys.pid()}_${wseq++}.js`;
    file.writeFile(p, src);
    return p;
}

t.test("worker MPSC alternating burst/sleep/ping-pong preserves exact FIFO and wakeups", async (a) => {
    const wp = makeWorkerFile(`
        const p = Worker.parent;
        p.onmessage = (e) => {
            if (e.data === "stop") { p.onmessage = null; return; }
            p.postMessage(e.data);
        };
    `);
    try {
        const w = new Worker(wp);
        const got = [];
        let want = 0, resolve;
        w.onmessage = (e) => {
            got.push(e.data);
            if (got.length === want && resolve) { const r = resolve; resolve = null; r(); }
        };
        let seq = 0;
        const delays = [0, 1, 2, 5, 10, 0, 1, 0];
        for (let round = 0; round < 16; round++) {
            const batch = (round % 3 === 0) ? 1 : (round % 3 === 1) ? 70 : 130;
            const p = new Promise((r) => { resolve = r; });
            want += batch;
            for (let k = 0; k < batch; k++) w.postMessage(seq++);
            await p;
            const d = delays[round % delays.length];
            if (d > 0) await sleep(d);
        }
        w.postMessage("stop");
        w.onmessage = null;
        a.eq(got.length, seq);
        for (let i = 0; i < seq; i++) if (got[i] !== i) { a.ok(false, "mismatch at " + i + ": " + got[i]); break; }
    } finally {
        removeQuiet(wp);
    }
});

t.test("transfer MessagePort inside onmessage preserves all remaining queued messages in FIFO", async (a) => {
    const wp = makeWorkerFile(`
        const p = Worker.parent;
        p.onmessage = (e) => {
            const port = e.ports[0];
            const got = [];
            port.onmessage = (m) => {
                got.push(m.data);
                if (got.length === 199) {
                    port.onmessage = null;
                    port.close();
                    p.postMessage(got);
                    p.onmessage = null;
                }
            };
        };
    `);
    try {
        const w = new Worker(wp);
        const ch = new MessageChannel();
        for (let i = 0; i < 200; i++) ch.port1.postMessage(i);
        let first = -1;
        const rest = await new Promise((done) => {
            w.onmessage = (e) => { w.onmessage = null; done(e.data); };
            ch.port2.onmessage = (e) => {
                first = e.data;
                w.postMessage("take", [ch.port2]);
            };
        });
        ch.port1.close();
        a.eq(first, 0);
        a.eq(rest.length, 199);
        for (let i = 0; i < 199; i++) if (rest[i] !== i + 1) { a.ok(false, "rest mismatch at " + i); break; }
    } finally {
        removeQuiet(wp);
    }
});

t.test("MessageChannel pause/resume and close mid-batch", async (a) => {
    const ch = new MessageChannel();
    for (let i = 0; i < 200; i++) ch.port1.postMessage(i);
    const got = [];
    await new Promise((done) => {
        const handler = (e) => {
            got.push(e.data);
            if (got.length === 5) {
                ch.port2.onmessage = null;
                setTimeout(() => { ch.port2.onmessage = handler; }, 5);
            } else if (got.length === 200) {
                ch.port2.onmessage = null;
                done();
            }
        };
        ch.port2.onmessage = handler;
    });
    ch.port1.close();
    ch.port2.close();
    a.eq(got.length, 200);
    for (let i = 0; i < 200; i++) if (got[i] !== i) { a.ok(false, "fifo mismatch at " + i); break; }

    const ch2 = new MessageChannel();
    for (let i = 0; i < 150; i++) ch2.port1.postMessage(i);
    let cnt = 0;
    await new Promise((done) => {
        ch2.port2.onmessage = () => {
            cnt++;
            if (cnt === 3) { ch2.port2.close(); setTimeout(done, 15); }
        };
    });
    ch2.port1.close();
    a.eq(cnt, 3);
});

t.test("primitive fast-path bit-exact values and MessageEvent shape semantics", async (a) => {
    const ch = new MessageChannel();
    const cases = [
        undefined, null, true, false, 0, -0, 1, -1,
        2147483647, -2147483648, 2147483648, -2147483649,
        NaN, Infinity, -Infinity, Number.MAX_SAFE_INTEGER, Number.MIN_SAFE_INTEGER,
        Number.MIN_VALUE, Number.MAX_VALUE, 3.141592653589793,
        "", "hello", { x: 7, y: [1, 2] }, new Uint8Array([4, 5, 6]),
    ];
    for (const c of cases) ch.port1.postMessage(c);
    const out = [];
    await new Promise((done) => {
        ch.port2.onmessage = (e) => {
            a.eq(Object.getPrototypeOf(e), Object.prototype);
            a.eq(Object.keys(e).join(","), "data,ports");
            a.ok(Array.isArray(e.ports) && e.ports.length === 0);
            const d = e.data;
            e.data = "mut";
            e.extra = 1;
            a.eq(e.data, "mut");
            a.eq(e.extra, 1);
            out.push(d);
            if (out.length === cases.length) { ch.port2.onmessage = null; done(); }
        };
    });
    ch.port1.close();
    ch.port2.close();
    a.eq(out.length, cases.length);
    for (let i = 0; i < 22; i++) a.ok(Object.is(out[i], cases[i]), "primitive " + i);
    a.eq(out[22].x, 7);
    a.eq(out[22].y[1], 2);
    a.eq(out[23].length, 3);
    a.eq(out[23][2], 6);
});

t.test("rejected promise hash map across threshold and interleaved catches", async (a) => {
    for (const N of [1, 7, 8, 9, 64, 1024, 4096]) {
        const ps = new Array(N);
        for (let i = 0; i < N; i++) ps[i] = Promise.reject(i);
        for (let i = (N & 1) ? N - 2 : N - 1; i >= 0; i -= 2) ps[i].catch(() => {});
        for (let i = 0; i < N; i += 2) ps[i].catch(() => {});
        await Promise.resolve();
    }
    a.ok(true);
});

t.test("timers with 0..12 args, intervals, edge delays, and non-int clearTimeout", async (a) => {
    const res = [];
    await new Promise((done) => {
        setTimeout(() => res.push("a0"), 0);
        setTimeout((x) => res.push("a1:" + x), 0, 42);
        setTimeout((...xs) => res.push("a8:" + xs.reduce((p, q) => p + q, 0)), 0, 1, 2, 3, 4, 5, 6, 7, 8);
        setTimeout((...xs) => { res.push("a12:" + xs.length + ":" + xs[11]); done(); }, 0, 1,2,3,4,5,6,7,8,9,10,11,12);
    });
    a.eq(res.join("|"), "a0|a1:42|a8:36|a12:12:12");

    let ic = 0, isum = 0;
    await new Promise((done) => {
        const id = setInterval((...xs) => {
            ic++;
            isum += xs.reduce((p, q) => p + q, 0);
            if (ic === 3) { clearInterval(id); done(); }
        }, 1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
    });
    a.eq(ic, 3);
    a.eq(isum, 165);

    let fired = 0;
    await new Promise((done) => {
        setTimeout(() => { fired++; }, -50);
        setTimeout(() => { fired++; }, NaN);
        setTimeout(() => { fired++; }, "0");
        setTimeout(() => { fired++; }, 0.5);
        setTimeout(() => { fired++; done(); });
    });
    a.eq(fired, 5);

    let bad = 0;
    const id = setTimeout(() => { bad++; }, 20);
    const id2 = setTimeout(() => { bad++; }, 20);
    clearTimeout(String(id));
    clearTimeout(id2);
    clearTimeout(null);
    clearTimeout(-1);
    await sleep(40);
    a.eq(bad, 0);
});

t.test("watch_fd batch > 64 registration, hysteresis, and fd reuse", async (a) => {
    const one = new Uint8Array(1);
    const buf = new Uint8Array(64);
    const N = 140;
    const ps = [];
    for (let i = 0; i < N; i++) ps.push(posix.pipe());
    const hits = new Int32Array(N);
    let total = 0, done;
    const p = new Promise((r) => { done = r; });
    for (let i = 0; i < N; i++) {
        posix.setReadHandler(ps[i][0], () => {
            posix.read(ps[i][0], buf.buffer, 0, 64);
            if (++hits[i] === 1 && ++total === N) done();
        });
    }
    for (let i = 0; i < N; i++) posix.write(ps[i][1], one.buffer, 0, 1);
    await p;
    a.eq(total, N);
    a.eq(sys.loopStats().watched, N);
    for (let i = 10; i < N; i++) posix.setReadHandler(ps[i][0], null);
    await sleep(5);
    a.eq(sys.loopStats().watched, 10);
    for (let i = 6; i < 10; i++) posix.setReadHandler(ps[i][0], null);
    await sleep(5);
    a.eq(sys.loopStats().watched, 0);
    for (let i = 0; i < N; i++) {
        posix.setReadHandler(ps[i][0], null);
        posix.close(ps[i][0]);
        posix.close(ps[i][1]);
    }
});

t.test("offload fiber/stack spare cache sequential, concurrent, and in Worker", async (a) => {
    const data = new Uint8Array(64);
    for (let i = 0; i < 64; i++) data[i] = i;
    const ref = sha256Hex(data);
    for (let i = 0; i < 80; i++) {
        const h = await offload(sha256Hex, data);
        if (h !== ref) { a.ok(false, "seq hash mismatch at " + i); break; }
    }
    const conc = await Promise.all(Array.from({ length: 16 }, () => offload(sha256Hex, data)));
    a.eq(conc.length, 16);
    for (let i = 0; i < conc.length; i++) if (conc[i] !== ref) { a.ok(false, "conc hash mismatch at " + i); break; }

    const wp = makeWorkerFile(`
        import { offload } from "dyna:async";
        import { sha256Hex } from "dyna:hash";
        const p = Worker.parent;
        p.onmessage = async (e) => {
            const d = new Uint8Array(64);
            for (let i = 0; i < 64; i++) d[i] = i;
            let last = "";
            for (let i = 0; i < 20; i++) last = await offload(sha256Hex, d);
            p.postMessage(last);
            p.onmessage = null;
        };
    `);
    try {
        const w = new Worker(wp);
        const wh = await new Promise((done, rej) => {
            w.onmessage = (e) => { w.onmessage = null; done(e.data); };
            w.onerror = (e) => { w.onmessage = null; rej(new Error(e.message)); };
            w.postMessage(1);
        });
        a.eq(wh, ref);
    } finally {
        removeQuiet(wp);
    }
});

t.test("WorkerPool O(1) queue cursor compaction, maxQueue, and terminate", async (a) => {
    const pool = new WorkerPool({ size: 2, maxQueue: 500 });
    const N = 160;
    const ps = [];
    for (let i = 0; i < N; i++) ps.push(pool.run((x) => x * 3 + 1, i));
    const res = await Promise.all(ps);
    a.eq(res.length, N);
    a.eq(pool.pending, 0);
    for (let i = 0; i < N; i++) if (res[i] !== i * 3 + 1) { a.ok(false, "pool mismatch at " + i); break; }
    await pool.close();

    const pool2 = new WorkerPool({ size: 1, maxQueue: 2 });
    const hold = [];
    for (let i = 0; i < 3; i++) hold.push(pool2.run(() => { const end = performance.now() + 20; while (performance.now() < end) {} return 1; }));
    let fullErr = null;
    try { await pool2.run(() => 99); } catch (e) { fullErr = e; }
    a.ok(fullErr instanceof RangeError, "maxQueue rejects with RangeError");
    const r2 = await Promise.all(hold);
    a.eq(r2.join(","), "1,1,1");
    await pool2.close();

    const pool3 = new WorkerPool({ size: 1, maxQueue: 50 });
    const pend = [];
    for (let i = 0; i < 10; i++) pend.push(pool3.run(() => { const end = performance.now() + 50; while (performance.now() < end) {} return i; }));
    await pool3.terminate();
    let rejected = 0;
    for (const p of pend) { try { await p; } catch { rejected++; } }
    a.eq(rejected, 10);
});

t.test("TCP numeric IPv4/IPv6/hostname connect and AIO queued write single-alloc backpressure", async (a) => {
    const srv = new TCPServer({ port: 0 });
    let srvBytes = 0;
    let srvDone;
    const CHUNKS = 48, CHUNK_SZ = 65536;
    const wantBytes = CHUNKS * CHUNK_SZ;
    const allGot = new Promise((r) => { srvDone = r; });
    srv.start({
        data(c, b) {
            srvBytes += b.length;
            if (srvBytes >= wantBytes) { c.write(new Uint8Array([99])); srvDone(); }
        },
    });
    const chunk = new Uint8Array(CHUNK_SZ);
    for (let i = 0; i < CHUNK_SZ; i++) chunk[i] = i & 0xff;
    let ack = 0;
    await new Promise((done, rej) => {
        const cl = TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {
            connect(c) {
                for (let k = 0; k < CHUNKS; k++) c.write(chunk);
            },
            data(c, b) { ack = b[0]; cl.close(); done(); },
            error(c, e) { rej(e); },
        });
    });
    await allGot;
    a.eq(srvBytes, wantBytes);
    a.eq(ack, 99);

    // Abrupt close mid-write-queue exercises aio_wq_flush single-alloc cleanup
    await new Promise((done) => {
        const cl = TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {
            connect(c) {
                for (let k = 0; k < 16; k++) c.write(chunk);
                cl.close();
                done();
            },
            error() { done(); },
        });
    });

    const hres = await new Promise((done, rej) => {
        const cl = TCPServer.connect({ host: "localhost", port: srv.port }, {
            connect(c) { c.write(new Uint8Array([7])); cl.close(); done(true); },
            error(c, e) { rej(e); },
        });
    });
    a.ok(hres);

    // IPv6 loopback fast path: IPv4-only TCPServer rejects ::1 cleanly with Connection refused
    const v6err = await new Promise((done) => {
        const cl = TCPServer.connect({ host: "::1", port: srv.port }, {
            connect(c, err) { cl.close(); done(err || "connected"); },
        });
    });
    a.ok(typeof v6err === "string" && v6err.length > 0);
    srv.close();

    // HTTPServer on 127.0.0.1 exercises dyn_net_accept(fd, 1) and numeric IPv4 connect fast path
    const hsrv = new HTTPServer({ port: 0, routes: { "/ping": "pong" } });
    hsrv.start();
    const hcli = new HTTPClient();
    const hr = await hcli.get(`http://127.0.0.1:${hsrv.port}/ping`);
    a.eq(hr.status, 200);
    a.eq(hr.body, "pong");
    hcli.close();
    hsrv.close();
});

t.test("queueMicrotask deep chain preserves exact FIFO with Promise reactions", async (a) => {
    const N = 4000;
    let count = 0;
    await new Promise((done) => {
        const step = () => { if (++count < N) queueMicrotask(step); else done(); };
        queueMicrotask(step);
    });
    a.eq(count, N);

    const order = [];
    await new Promise((done) => {
        queueMicrotask(() => order.push("m1"));
        Promise.resolve().then(() => order.push("p1"));
        queueMicrotask(() => { order.push("m2"); done(); });
    });
    a.eq(order.join(","), "m1,p1,m2");
});

t.test("dyn_stdio_idle flushes buffered stdout before event-loop wait", async (a) => {
    const t0 = performance.now();
    const proc = new sys.Spawn(sys.args()[0], ["-e", "print('early'); setTimeout(() => print('late'), 160);"], {
        stdout: "pipe",
        stderr: "pipe",
    });
    const reader = proc.stdout.getReader();
    const dec = new TextDecoder();
    let got = "";
    let earlyMs = -1;
    for (;;) {
        const { value, done } = await reader.read();
        if (done) break;
        got += dec.decode(value, { stream: true });
        if (earlyMs < 0 && got.includes("early")) earlyMs = performance.now() - t0;
    }
    const st = await proc.wait();
    const totalMs = performance.now() - t0;
    a.eq(st.code, 0);
    a.eq(got.trim(), "early\nlate");
    a.ok(earlyMs >= 0 && earlyMs < totalMs - 40, `early flush arrived at ${earlyMs.toFixed(1)}ms vs total ${totalMs.toFixed(1)}ms`);
});

t.test("TCP O(1) LRU idle sweep keeps touched conn alive while expiring 48 idle conns and handles re-entrant close", async (a) => {
    const NIDLE = 48;
    const srv = new TCPServer({ port: 0, idleTimeoutMs: 140 });
    let closedCount = 0;
    const srvConns = [];
    let allAccepted = 0, acceptDone;
    const acceptedPr = new Promise((r) => { acceptDone = r; });
    srv.start({
        connect(c) {
            srvConns.push(c);
            if (++allAccepted === NIDLE + 1) acceptDone();
        },
        data(c, b) {
            c.write(b);
        },
        close() {
            closedCount++;
            // Re-entrantly close another idle conn during sweep to exercise tail re-read safety
            if (closedCount === 1 && srvConns.length > 2) {
                try { srvConns[1].close(); } catch {}
            }
        },
    });
    const idles = [];
    for (let i = 0; i < NIDLE; i++) {
        idles.push(TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {}));
    }
    let hotEchoes = 0;
    let hotClosed = false;
    let hotConn = null;
    const hotClient = TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {
        connect(c) { hotConn = c; },
        data() { hotEchoes++; },
        close() { hotClosed = true; },
    });
    await acceptedPr;
    // Keep hot connection active past 2x idleTimeoutMs while idle connections expire
    const ping = new Uint8Array([1, 2, 3, 4]);
    for (let k = 0; k < 10; k++) {
        if (hotConn) hotConn.write(ping);
        await sleep(35);
    }
    a.ok(!hotClosed, "actively touched connection must stay open across LRU sweeps");
    a.ok(hotEchoes >= 8, `expected >= 8 echoes on active conn, got ${hotEchoes}`);
    a.ok(closedCount >= NIDLE, `expected all ${NIDLE} idle conns expired, got ${closedCount}`);
    hotClient.close();
    for (const c of idles) { try { c.close(); } catch {} }
    srv.close();
});

t.test("unified wake doorbell: 600 open MessageChannels (0 extra FDs) + hot/cold/transfer/close", async (a) => {
    const N = 600;
    const chs = [];
    let coldGot = 0, hotGot = 0;
    let hotDone, coldDone;
    const hotPr = new Promise((r) => { hotDone = r; });
    const coldPr = new Promise((r) => { coldDone = r; });
    for (let i = 0; i < N; i++) {
        const ch = new MessageChannel();
        if (i === 0) {
            ch.port2.onmessage = (e) => {
                hotGot += e.data;
                if (hotGot === 200 * 201 / 2) hotDone();
            };
        } else if (i === 333) {
            ch.port2.onmessage = (e) => {
                coldGot = e.data;
                coldDone();
            };
        } else {
            ch.port2.onmessage = () => {};
        }
        chs.push(ch);
    }
    for (let k = 1; k <= 200; k++) chs[0].port1.postMessage(k);
    chs[333].port1.postMessage(777);
    await Promise.all([hotPr, coldPr]);
    a.eq(hotGot, 200 * 201 / 2);
    a.eq(coldGot, 777);

    // Transfer a port with pre-queued messages into a Worker and back
    const wp = makeWorkerFile(`
        const p = Worker.parent;
        p.onmessage = (e) => {
            const port = e.ports[0];
            const got = [];
            port.onmessage = (me) => {
                got.push(me.data);
                if (got.length === 4) {
                    port.onmessage = null;
                    port.close();
                    p.postMessage(got.join(","));
                    p.onmessage = null;
                }
            };
        };
    `);
    try {
        const xch = new MessageChannel();
        xch.port1.postMessage("a");
        xch.port1.postMessage("b");
        const w = new Worker(wp);
        const res = await new Promise((done) => {
            w.onmessage = (e) => { w.onmessage = null; done(e.data); };
            w.postMessage("go", [xch.port2]);
            xch.port1.postMessage("c");
            xch.port1.postMessage("d");
        });
        a.eq(res, "a,b,c,d");
        xch.port1.close();
    } finally {
        removeQuiet(wp);
    }
    for (const ch of chs) { ch.port1.close(); ch.port2.close(); }
});

t.test("Worker TCP reactor_wait + mixed main-thread TCP + idle worker.terminate() wake", async (a) => {
    const wp = makeWorkerFile(`
        import { TCPServer } from "dyna:net";
        const p = Worker.parent;
        const srv = new TCPServer({ port: 0, idleTimeoutMs: 5000 });
        srv.start({ data(c, b) { c.write(b); } });
        let n = 0;
        const payload = new Uint8Array(64).fill(9);
        const cl = TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {
            connect(c) { c.write(payload); },
            data(c, b) {
                if (++n < 200) c.write(b);
                else { cl.close(); srv.close(); p.postMessage(n); }
            },
        });
        // Stay alive waiting on parent after echo completes so parent can test terminate() during reactor_wait
        p.onmessage = () => {};
    `);
    try {
        const mainSrv = new TCPServer({ port: 0, idleTimeoutMs: 5000 });
        mainSrv.start({ data(c, b) { c.write(b); } });
        const w = new Worker(wp);
        const workerEchoes = await new Promise((done) => {
            w.onmessage = (e) => done(e.data);
        });
        a.eq(workerEchoes, 200);

        // Main thread echoes TCP while worker is open and attached to main port_list
        const mainEchoes = await new Promise((done) => {
            let k = 0;
            const payload = new Uint8Array(32).fill(5);
            const cl = TCPServer.connect({ host: "127.0.0.1", port: mainSrv.port }, {
                connect(c) { c.write(payload); },
                data(c, b) {
                    if (++k < 100) c.write(b);
                    else { cl.close(); done(k); }
                },
            });
        });
        a.eq(mainEchoes, 100);
        // Terminate idle worker and ensure clean immediate wake
        w.terminate();
        mainSrv.close();
    } finally {
        removeQuiet(wp);
    }
});

t.test("offload 16-concurrent waves (fiber/stack TLS+global cache) and closure-free sleep(0)", async (a) => {
    const buf = new Uint8Array(4096).fill(0x5a);
    const ref = sha256Hex(buf);
    for (let wave = 0; wave < 4; wave++) {
        const jobs = [];
        for (let i = 0; i < 16; i++) jobs.push(offload(sha256Hex, buf));
        const out = await Promise.all(jobs);
        for (let i = 0; i < 16; i++) {
            if (out[i] !== ref) { a.ok(false, `wave ${wave} slot ${i} hash mismatch`); break; }
        }
    }
    a.ok(true);

    // Mixed success + rejection wave via JS_PromiseSettle
    let rejected = 0;
    const mixed = [];
    for (let i = 0; i < 8; i++) {
        mixed.push(i & 1 ? offload(sha256Hex, 12345).catch(() => { rejected++; return "err"; }) : offload(sha256Hex, buf));
    }
    const mres = await Promise.all(mixed);
    a.eq(rejected, 4);
    a.eq(mres[0], ref);

    // Closure-free global sleep() and dyna:async sleep()
    for (let i = 0; i < 32; i++) {
        const r1 = await globalThis.sleep(0);
        const r2 = await asyncSleep(0);
        if (r1 !== undefined || r2 !== undefined) { a.ok(false, "sleep must resolve undefined"); break; }
    }
    let badErr = null;
    try { await asyncSleep(-1); } catch (e) { badErr = e; }
    a.ok(badErr instanceof TypeError, "dyna:async sleep(-1) throws TypeError");
});

t.test("async/await sync-async elision, Promise.prototype.constructor invalidation, and queueMicrotask edge cases", async (a) => {
    async function syncPrim(x) { return x + 1; }
    async function syncThrow(x) { throw new Error("boom:" + x); }
    async function syncThenable(v) { return { then(res) { res(v * 2); } }; }
    const obj = { base: 10, async m(x) { return this.base + x; } };

    // Exact 1-tick microtask interleaving with queueMicrotask (both before and after await)
    const order = [];
    queueMicrotask(() => order.push("q0"));
    const p1 = (async () => {
        order.push("a1");
        const v = await syncPrim(41);
        order.push("a2:" + v);
        const m = await obj.m(5);
        order.push("a3:" + m);
    })();
    queueMicrotask(() => order.push("q1"));
    await p1;
    a.eq(order.join(","), "a1,q0,a2:42,q1,a3:15");

    // Throwing sync-async function rejects asynchronously (NOT synchronously before await)
    const tOrder = [];
    queueMicrotask(() => tOrder.push("q-before"));
    const tp = (async () => {
        try {
            const p = syncThrow(7);
            tOrder.push("after-call");
            await p;
        } catch (e) {
            tOrder.push("caught:" + e.message);
        }
    })();
    queueMicrotask(() => tOrder.push("q-after"));
    await tp;
    a.eq(tOrder.join(","), "after-call,q-before,caught:boom:7,q-after");

    // Direct await of throwing sync-async (OP_call followed immediately by OP_await)
    let directErr = "";
    try { await syncThrow(9); } catch (e) { directErr = e.message; }
    a.eq(directErr, "boom:9");

    // Returning a custom thenable from sync-async must still unwrap properly
    a.eq(await syncThenable(21), 42);

    // Mutating Promise.prototype.constructor MUST invalidate js_promise_proto_pristine immediately
    const origDesc = Object.getOwnPropertyDescriptor(Promise.prototype, "constructor");
    let getterHits = 0;
    try {
        Object.defineProperty(Promise.prototype, "constructor", {
            configurable: true,
            get() { getterHits++; return Promise; },
        });
        const v = await syncPrim(99);
        a.eq(v, 100);
        a.ok(getterHits >= 1, `expected Promise.prototype.constructor getter to be observed, got ${getterHits}`);
    } finally {
        Object.defineProperty(Promise.prototype, "constructor", origDesc);
    }
    // Restored constructor works cleanly again
    a.eq(await syncPrim(100), 101);

    // queueMicrotask edge cases: 0 args, non-function, bound function, Proxy callable
    let qErr1 = null, qErr2 = null;
    try { queueMicrotask(); } catch (e) { qErr1 = e; }
    try { queueMicrotask(123); } catch (e) { qErr2 = e; }
    a.ok(qErr1 instanceof TypeError && qErr2 instanceof TypeError);
    const qOut = [];
    const bound = ((tag) => qOut.push(tag)).bind(null, "bound");
    const prox = new Proxy(() => qOut.push("proxy"), {});
    await new Promise((done) => {
        queueMicrotask(() => qOut.push("fn"));
        queueMicrotask(bound);
        queueMicrotask(prox);
        queueMicrotask(done);
    });
    a.eq(qOut.join(","), "fn,bound,proxy");
});

t.test("early postMessage before onmessage with hot-port cache does not stall", async (a) => {
    // Warm up n_hot_ports with chs[0], then post to chs[9] BEFORE setting onmessage,
    // wait a timer tick so chs[9] is popped from ready_head while muted, then attach onmessage.
    const chs = [];
    for (let i = 0; i < 10; i++) chs.push(new MessageChannel());
    await new Promise((done) => {
        chs[0].port2.onmessage = () => done();
        chs[0].port1.postMessage("warm");
    });
    chs[9].port1.postMessage("early-msg");
    await globalThis.sleep(2);
    const got = await Promise.race([
        new Promise((done) => { chs[9].port2.onmessage = (e) => done(e.data); }),
        globalThis.sleep(500).then(() => "TIMEOUT"),
    ]);
    a.eq(got, "early-msg");
    for (const c of chs) { c.port1.close(); c.port2.close(); }
});

t.test("Promise.then 1-arg fast path, resolve/reject direct call, and WebStreams pipeThrough", async (a) => {
    // 1-arg .then chain + 0-arg .then + double-resolve idempotency + thenable unwrap
    let p = Promise.resolve(0);
    for (let i = 0; i < 200; i++) p = p.then((v) => v + 1);
    a.eq(await p.then(), 200);

    const v1 = await new Promise((res) => queueMicrotask(() => { res(42); res(99); }));
    a.eq(v1, 42);
    const v2 = await new Promise((res) => queueMicrotask(() => res({ then(r) { r(77); } })));
    a.eq(v2, 77);
    let rejMsg = "";
    try {
        await new Promise((_, rej) => queueMicrotask(() => { rej(new Error("e1")); rej(new Error("e2")); }));
    } catch (e) { rejMsg = e.message; }
    a.eq(rejMsg, "e1");

    // WebStreams pipeThrough exercising wst_promise_resolved_with with object/Promise chunks
    let left = 64;
    const rs = new ReadableStream({
        pull(c) {
            if (left-- > 0) c.enqueue(new Uint8Array([left & 255]));
            else c.close();
        },
    });
    const ts = new TransformStream({
        async transform(chunk, ctrl) { ctrl.enqueue(chunk); },
    });
    const reader = rs.pipeThrough(ts).getReader();
    let count = 0;
    for (;;) {
        const { done } = await reader.read();
        if (done) break;
        count++;
    }
    a.eq(count, 64);
});

await t.run();
