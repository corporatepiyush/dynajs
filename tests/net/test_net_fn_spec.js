// covers: contract dyna:net.* -- function-level spec for TCP, UDP, Unix sockets, TLS, decoders, and RateLimiter
import {
    RateLimiter,
    lengthFieldDecoder,
    delimiterDecoder,
    fixedLengthDecoder,
    TCPServer,
    UDPSocket,
    connectHappy,
    swallowedHandlerThrows,
} from "dyna:net";
import * as crypto from "dyna:crypto";
import { makeTempDir, removeAll, writeFile } from "dyna:file";
import { describeModule, TestRng, verify } from "dyna:test";

const m = describeModule("dyna:net");
const enc = new TextEncoder();
const dec = new TextDecoder();

let rootDir = null;
let tlsCertPath = null;
let tlsKeyPath = null;
let sockSeq = 0;

function bytesEqual(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
        if (a[i] !== b[i]) return false;
    }
    return true;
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
        promise.finally(() => {
            if (timer !== null) clearTimeout(timer);
        }),
        new Promise((_, reject) => {
            timer = setTimeout(() => reject(new Error(`timeout (${ms}ms): ${label}`)), ms);
        }),
    ]);
}

m.beforeAll(() => {
    rootDir = makeTempDir("net-");
    const kp = crypto.RSA.generate(2048);
    const certPem = crypto.X509.generateSelfSigned({
        key: kp.privateKey,
        subject: "localhost",
        days: 2,
    });
    tlsKeyPath = rootDir.join("server.key");
    tlsCertPath = rootDir.join("server.crt");
    writeFile(tlsKeyPath, kp.privateKey);
    writeFile(tlsCertPath, certPem);
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

// ============================================================================
// RateLimiter class
// ============================================================================
m.cls("RateLimiter", (c) => {
    c.fn("tokenBucket", (t) => {
        t.it("enforces burst, cost, reset, aliases, table growth, stats, and validates options", (a) => {
            const rl = new RateLimiter({ tokensPerSec: 1, burst: 5, slots: 8, grow: false });
            a.expect(rl.stats.tokensPerSec).toBe(1);
            a.expect(rl.stats.burst).toBe(5);
            a.expect(rl.stats.slots).toBeGreaterThanOrEqual(8);
            a.expect(rl.stats.allowed).toBe(0);
            a.expect(rl.stats.denied).toBe(0);

            a.expect(rl.allow("client-a", 3)).toBe(true);
            a.expect(rl.tokens("client-a")).toBeLessThanOrEqual(2.5);
            a.expect(rl.allow("client-a", 2)).toBe(true);
            a.expect(rl.allow("client-a", 1)).toBe(false);
            // Cost past 2^53 is denied
            a.expect(rl.allow("client-b", Number.MAX_SAFE_INTEGER + 100)).toBe(false);

            a.expect(rl.stats.allowed).toBe(2);
            a.expect(rl.stats.denied).toBe(2);

            // Reset single key restores burst
            rl.reset("client-a");
            a.expect(rl.allow("client-a", 5)).toBe(true);

            // Reset whole table
            rl.reset();
            a.expect(rl.stats.live).toBe(0);

            // Alias options: refill / capacity + grow: true
            const rlGrow = new RateLimiter({ refill: 100, capacity: 10, slots: 8, grow: true });
            for (let i = 0; i < 20; i++) {
                a.expect(rlGrow.allow(`k_${i}`, 1)).toBe(true);
            }
            a.expect(rlGrow.stats.grew).toBeGreaterThan(0);
            a.expect(rlGrow.stats.live).toBe(20);

            // Validation
            a.expect(() => new RateLimiter({ tokensPerSec: 10, burst: 0 })).toThrow(RangeError);
            a.expect(() => new RateLimiter({ tokensPerSec: 10, slots: 4 })).toThrow(RangeError);
            a.expect(() => new RateLimiter({ tokensPerSec: -1 })).toThrow(RangeError);
            a.expect(() => new RateLimiter({ tokensPerSec: 1.5 })).toThrow(RangeError);
            a.expect(() => new RateLimiter({})).toThrow();
            verify.hostileArgs(a, (x) => new RateLimiter(x));
        });
    });
});

// ============================================================================
// Frame Decoders (lengthFieldDecoder, delimiterDecoder, fixedLengthDecoder)
// ============================================================================
m.fn("frameDecoders", (t) => {
    t.it("validates lengthFieldDecoder, delimiterDecoder, and fixedLengthDecoder specs and rejects new/bad opts", (a) => {
        const lf = lengthFieldDecoder({
            offset: 0,
            width: 4,
            endian: "be",
            adjustment: 0,
            initialBytesToStrip: 4,
            maxFrameLength: 4096,
            failFast: true,
            dyna: {
                stopOnError: false,
                rejectUnsafeLength: false,
                resumeAfterError: false,
            },
        });
        a.expect(lf.kind).toBe("length");
        a.expect(lf.maxFrameLength).toBe(4096);

        const dl = delimiterDecoder({
            delimiter: ["\r\n", "\n"],
            stripDelimiter: true,
            maxFrameLength: 1024,
            failFast: true,
            dyna: {
                stopOnError: false,
                holdOverlapping: false,
                resumeAfterError: false,
            },
        });
        a.expect(dl.kind).toBe("delimiter");
        a.expect(dl.maxFrameLength).toBe(1024);

        const fx = fixedLengthDecoder(16);
        a.expect(fx.kind).toBe("fixed");
        a.expect(fx.maxFrameLength).toBe(16);

        // Plain functions: `new` throws TypeError
        a.expect(() => new lengthFieldDecoder()).toThrow(TypeError);
        a.expect(() => new delimiterDecoder({ delimiter: "\n" })).toThrow(TypeError);
        a.expect(() => new fixedLengthDecoder(8)).toThrow(TypeError);

        // Invalid options & strict bags
        a.expect(() => lengthFieldDecoder({ width: 5 })).toThrow(RangeError);
        a.expect(() => lengthFieldDecoder({ maxFrameLength: 0 })).toThrow(RangeError);
        a.expect(() => lengthFieldDecoder({ bogus: 1 })).toThrow(TypeError);
        a.expect(() => lengthFieldDecoder({ dyna: { bogusMeta: 1 } })).toThrow(TypeError);
        a.expect(() => lengthFieldDecoder({ dyna: 5 })).toThrow(TypeError);
        a.expect(() => lengthFieldDecoder({ dyna: () => 1 })).toThrow(TypeError);
        a.expect(() => delimiterDecoder({ delimiter: "\n", dyna: null })).toThrow(TypeError);
        a.expect(() => lengthFieldDecoder({ meta: { stopOnError: true } })).toThrow(TypeError);
        a.expect(() => lengthFieldDecoder({ dyna: { stopOnError: true } })).not.toThrow();
        a.expect(() => delimiterDecoder({ delimiter: "\n", dyna: { holdOverlapping: true, stopOnError: true } })).not.toThrow();
        a.expect(() => delimiterDecoder({ delimiter: "\n", bogus: 1 })).toThrow(TypeError);
        a.expect(() => delimiterDecoder({ delimiter: "\n", dyna: { bogusMeta: 1 } })).toThrow(TypeError);
        a.expect(() => fixedLengthDecoder(0)).toThrow(RangeError);
        a.expect(() => fixedLengthDecoder(-4)).toThrow(RangeError);
        a.expect(() => fixedLengthDecoder(NaN)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => fixedLengthDecoder(x));
    });
});

// ============================================================================
// TCPServer & TCPConn (loopback echo roundtrip, half-close, pause/resume, streams, decoders, Unix, TLS)
// ============================================================================
m.cls("TCPServer", (c) => {
    c.fn("echoRoundtrip", (t) => {
        t.it("roundtrips random payloads over loopback TCP and supports half-close end() and pause/resume", async (a) => {
            const srv = new TCPServer({ port: 0, maxConnections: 16, highWaterMark: 262144 });
            a.expect(srv.closed).toBe(false);
            const activeConns = [];

            srv.start({
                connect(conn) {
                    activeConns.push(conn);
                },
                data(conn, bytes) {
                    conn.write(bytes);
                },
            });
            a.expect(srv.port).toBeGreaterThan(0);

            try {
                const rng = new TestRng(5001);
                for (let trial = 0; trial < 8; trial++) {
                    const payload = rng.bytes(1, 4096);
                    const echoed = await withDeadline(new Promise((resolve, reject) => {
                        const chunks = [];
                        let gotLen = 0;
                        let cliConn = null;
                        TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {
                            connect(conn, err) {
                                if (err || !conn) {
                                    reject(new Error(err || "no conn"));
                                    return;
                                }
                                cliConn = conn;
                                a.eq(conn.paused, false);
                                conn.pause();
                                a.eq(conn.paused, true);
                                conn.resume();
                                a.eq(conn.paused, false);
                                conn.write(payload);
                                if (conn.bufferedAmount === 0) conn.end();
                            },
                            drain(conn) {
                                if (conn.bufferedAmount === 0) conn.end();
                            },
                            data(conn, bytes) {
                                chunks.push(new Uint8Array(bytes));
                                gotLen += bytes.length;
                                if (gotLen >= payload.length) {
                                    conn.close();
                                    resolve(concatBytes(chunks));
                                }
                            },
                            close() {
                                if (cliConn && gotLen < payload.length) {
                                    resolve(concatBytes(chunks));
                                }
                            },
                        });
                    }), 5000, `echo trial ${trial}`);
                    a.ok(bytesEqual(echoed, payload), `trial ${trial} bytes match`);
                }
            } finally {
                for (const conn of activeConns) conn.close();
                srv.close();
            }
            a.expect(srv.closed).toBe(true);
        });
    });

    c.fn("streams", (t) => {
        t.it("exposes WHATWG readable/writable streams with allowHalfOpen and rejects double streams()", async (a) => {
            const srv = new TCPServer({ port: 0 });
            srv.start({
                async connect(conn) {
                    const { readable, writable } = conn.streams({
                        readableHighWaterMark: 4096,
                        writableHighWaterMark: 4096,
                        allowHalfOpen: true,
                    });
                    // Second streams() throws
                    a.expect(() => conn.streams()).toThrow();
                    const r = readable.getReader();
                    const w = writable.getWriter();
                    const chunks = [];
                    while (true) {
                        const { value, done } = await r.read();
                        if (done) break;
                        chunks.push(value);
                    }
                    const req = dec.decode(concatBytes(chunks));
                    await w.write("ECHO:" + req);
                    await w.close();
                },
            });

            try {
                const reply = await withDeadline(new Promise((resolve, reject) => {
                    TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {
                        async connect(conn, err) {
                            if (err || !conn) {
                                reject(new Error(err || "connect failed"));
                                return;
                            }
                            a.expect(() => conn.streams({ bogus: 1 })).toThrow(TypeError);
                            const { readable, writable } = conn.streams({ allowHalfOpen: true });
                            const w = writable.getWriter();
                            const r = readable.getReader();
                            await w.write("stream-payload");
                            await w.close();
                            const out = [];
                            while (true) {
                                const { value, done } = await r.read();
                                if (done) break;
                                out.push(value);
                            }
                            resolve(dec.decode(concatBytes(out)));
                        },
                    });
                }), 5000, "tcp streams");
                a.expect(reply).toBe("ECHO:stream-payload");
            } finally {
                srv.close();
            }
        });
    });

    c.fn("decodersLive", (t) => {
        t.it("decodes LengthField, Delimiter, and FixedLength frames over TCP and handles decoder errors", async (a) => {
            // 1. lengthFieldDecoder with initialBytesToStrip: 4 and stopOnError
            const lfDec = lengthFieldDecoder(
                { width: 4, endian: "le", initialBytesToStrip: 4, maxFrameLength: 32, dyna: { stopOnError: true } }
            );
            const lfFrames = [];
            const lfErrors = [];
            let lfDone;
            const lfFinished = new Promise((r) => { lfDone = r; });

            const lfSrv = new TCPServer({ port: 0, decoder: lfDec });
            lfSrv.start({
                frame(_conn, f) {
                    lfFrames.push(dec.decode(f));
                },
                error(_conn, msg) {
                    lfErrors.push(msg);
                },
                close() {
                    lfDone();
                },
            });

            try {
                await withDeadline(new Promise((resolve, reject) => {
                    TCPServer.connect({ host: "127.0.0.1", port: lfSrv.port }, {
                        connect(conn, err) {
                            if (err || !conn) {
                                reject(new Error(err || "lf connect"));
                                return;
                            }
                            const b1 = enc.encode("hello");
                            const b2 = enc.encode("world!");
                            // Valid frame 1 + valid frame 2 + too-long frame (length 100 > 32)
                            const pkt = new Uint8Array(4 + b1.length + 4 + b2.length + 4);
                            const dv = new DataView(pkt.buffer);
                            dv.setUint32(0, b1.length, true);
                            pkt.set(b1, 4);
                            dv.setUint32(4 + b1.length, b2.length, true);
                            pkt.set(b2, 8 + b1.length);
                            dv.setUint32(8 + b1.length + b2.length, 100, true);
                            conn.write(pkt);
                            if (conn.bufferedAmount === 0) {
                                conn.end();
                                resolve();
                            }
                        },
                        drain(conn) {
                            if (conn.bufferedAmount === 0) {
                                conn.end();
                                resolve();
                            }
                        },
                    });
                }), 5000, "lf send");

                await withDeadline(lfFinished, 5000, "lf close");
                a.expect(lfFrames).toEqual(["hello", "world!"]);
                a.expect(lfErrors.length).toBe(1);
                a.expect(lfErrors[0].startsWith("frame decoder:")).toBe(true);
            } finally {
                lfSrv.close();
            }

            // 2. delimiterDecoder (line-based) + conn.setDecoder() + fixedLengthDecoder
            const dlFrames = [];
            let dlDone;
            const dlFinished = new Promise((r) => { dlDone = r; });
            const dlSrv = new TCPServer({ port: 0 });
            dlSrv.start({
                connect(conn) {
                    conn.setDecoder(delimiterDecoder({ delimiter: ["\r\n", "\n"], stripDelimiter: true }));
                    // Setting decoder twice throws TypeError
                    a.expect(() => conn.setDecoder(fixedLengthDecoder(4))).toThrow(TypeError);
                    // streams() on decoder connection throws TypeError
                    a.expect(() => conn.streams()).toThrow(TypeError);
                },
                frame(_conn, f) {
                    dlFrames.push(dec.decode(f));
                },
                close() {
                    dlDone();
                },
            });

            try {
                await withDeadline(new Promise((resolve, reject) => {
                    TCPServer.connect({ host: "127.0.0.1", port: dlSrv.port }, {
                        connect(conn, err) {
                            if (err || !conn) {
                                reject(new Error(err || "dl connect"));
                                return;
                            }
                            conn.write("one\r\ntwo\nthree\n");
                            if (conn.bufferedAmount === 0) {
                                conn.end();
                                resolve();
                            }
                        },
                        drain(conn) {
                            if (conn.bufferedAmount === 0) {
                                conn.end();
                                resolve();
                            }
                        },
                    });
                }), 5000, "dl send");

                await withDeadline(dlFinished, 5000, "dl close");
                a.expect(dlFrames).toEqual(["one", "two", "three"]);
            } finally {
                dlSrv.close();
            }

            // 3. fixedLengthDecoder
            const fxFrames = [];
            let fxDone;
            const fxFinished = new Promise((r) => { fxDone = r; });
            const fxSrv = new TCPServer({ port: 0, decoder: fixedLengthDecoder(3) });
            fxSrv.start({
                frame(_conn, f) {
                    fxFrames.push(dec.decode(f));
                },
                close() {
                    fxDone();
                },
            });

            try {
                await withDeadline(new Promise((resolve, reject) => {
                    TCPServer.connect({ host: "127.0.0.1", port: fxSrv.port }, {
                        connect(conn, err) {
                            if (err || !conn) {
                                reject(new Error(err || "fx connect"));
                                return;
                            }
                            conn.write("abcdefXY");
                            if (conn.bufferedAmount === 0) {
                                conn.end();
                                resolve();
                            }
                        },
                        drain(conn) {
                            if (conn.bufferedAmount === 0) {
                                conn.end();
                                resolve();
                            }
                        },
                    });
                }), 5000, "fx send");

                await withDeadline(fxFinished, 5000, "fx close");
                a.expect(fxFrames).toEqual(["abc", "def"]);
            } finally {
                fxSrv.close();
            }
        });
    });

    c.fn("unixSocket", (t) => {
        t.it("listens and connects over a Unix domain socket inside tempDir", async (a) => {
            const sockPath = rootDir.join(`u${++sockSeq}.s`).toString();
            let srvRef;
            {
                using srv = new TCPServer({ path: sockPath });
                srvRef = srv;
                srv.start({
                    data(conn, bytes) {
                        conn.write(bytes);
                        if (conn.bufferedAmount === 0) conn.end();
                    },
                    drain(conn) {
                        if (conn.bufferedAmount === 0) conn.end();
                    },
                });
                const reply = await withDeadline(new Promise((resolve, reject) => {
                    const chunks = [];
                    let got = 0;
                    TCPServer.connect({ path: sockPath }, {
                        connect(conn, err) {
                            if (err || !conn) {
                                reject(new Error(err || "unix connect"));
                                return;
                            }
                            conn.write("unix-hello");
                            if (conn.bufferedAmount === 0) conn.end();
                        },
                        drain(conn) {
                            if (conn.bufferedAmount === 0) conn.end();
                        },
                        data(conn, bytes) {
                            chunks.push(new Uint8Array(bytes));
                            got += bytes.length;
                            if (got >= 10) {
                                conn.close();
                                resolve(dec.decode(concatBytes(chunks)));
                            }
                        },
                        close() {
                            resolve(dec.decode(concatBytes(chunks)));
                        },
                    });
                }), 5000, "unix echo");
                a.expect(reply).toBe("unix-hello");
            }
            a.expect(srvRef.closed).toBe(true);
        });
    });

    c.fn("tlsLoopback", (t) => {
        t.it("handshakes TLS with pinned self-signed CA, alpn, minVersion, and rejectUnauthorized:false", async (a) => {
            const srv = new TCPServer({
                port: 0,
                tls: { cert: tlsCertPath, key: tlsKeyPath, alpn: "dyna-test" },
            });
            srv.start({
                data(conn, bytes) {
                    conn.write(bytes);
                    if (conn.bufferedAmount === 0) conn.end();
                },
                drain(conn) {
                    if (conn.bufferedAmount === 0) conn.end();
                },
            });

            try {
                // Verified connection with pinned CA + ALPN + minVersion 1.3
                const got1 = await withDeadline(new Promise((resolve, reject) => {
                    const chunks = [];
                    let gotLen = 0;
                    TCPServer.connect({
                        host: "127.0.0.1",
                        port: srv.port,
                        tls: {
                            ca: tlsCertPath,
                            servername: "localhost",
                            alpn: ["dyna-test"],
                            minVersion: "1.3",
                        },
                    }, {
                        connect(conn, err) {
                            if (err || !conn) {
                                reject(new Error(err || "tls connect"));
                                return;
                            }
                            conn.write("secret-tls");
                            if (conn.bufferedAmount === 0) conn.end();
                        },
                        drain(conn) {
                            if (conn.bufferedAmount === 0) conn.end();
                        },
                        data(conn, bytes) {
                            chunks.push(new Uint8Array(bytes));
                            gotLen += bytes.length;
                            if (gotLen >= 10) {
                                conn.close();
                                resolve(dec.decode(concatBytes(chunks)));
                            }
                        },
                        close() {
                            resolve(dec.decode(concatBytes(chunks)));
                        },
                    });
                }), 5000, "tls verified");
                a.expect(got1).toBe("secret-tls");

                // Unverified with rejectUnauthorized: false
                const got2 = await withDeadline(new Promise((resolve, reject) => {
                    const chunks = [];
                    let gotLen = 0;
                    TCPServer.connect({
                        host: "127.0.0.1",
                        port: srv.port,
                        tls: { rejectUnauthorized: false, minVersion: "1.2" },
                    }, {
                        connect(conn, err) {
                            if (err || !conn) {
                                reject(new Error(err || "tls unverified"));
                                return;
                            }
                            conn.write("tls-no-verify");
                            if (conn.bufferedAmount === 0) conn.end();
                        },
                        drain(conn) {
                            if (conn.bufferedAmount === 0) conn.end();
                        },
                        data(conn, bytes) {
                            chunks.push(new Uint8Array(bytes));
                            gotLen += bytes.length;
                            if (gotLen >= 13) {
                                conn.close();
                                resolve(dec.decode(concatBytes(chunks)));
                            }
                        },
                        close() {
                            resolve(dec.decode(concatBytes(chunks)));
                        },
                    });
                }), 5000, "tls unverified");
                a.expect(got2).toBe("tls-no-verify");
            } finally {
                srv.close();
            }
        });
    });

    c.fn("timeoutsAndValidation", (t) => {
        t.it("enforces idleTimeoutMs and rejects invalid ports and NUL hosts", async (a) => {
            let closedIdle;
            const idleP = new Promise((r) => { closedIdle = r; });
            const srv = new TCPServer({ port: 0, idleTimeoutMs: 60 });
            srv.start({
                close() {
                    closedIdle(true);
                },
            });

            let cliConn = null;
            try {
                TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {
                    connect(conn) {
                        cliConn = conn;
                    },
                });
                const didClose = await withDeadline(idleP, 5000, "idle timeout");
                a.expect(didClose).toBe(true);
            } finally {
                if (cliConn) cliConn.close();
                srv.dispose();
            }

            // Validation
            const portTooHigh = 65535 + 1;
            a.expect(() => new TCPServer({ port: -1 })).toThrow(RangeError);
            a.expect(() => new TCPServer({ port: portTooHigh })).toThrow(RangeError);
            a.expect(() => TCPServer.connect({ host: "127.0.0.1", port: 0 })).toThrow(RangeError);
            a.expect(() => TCPServer.connect({ host: "127.0.0.1", port: 70000 })).toThrow(RangeError);
            a.expect(() => TCPServer.connect({ host: "127.0.0.1\0bad", port: 80 })).toThrow(TypeError);
        });
    });
});

// ============================================================================
// UDPSocket class
// ============================================================================
m.cls("UDPSocket", (c) => {
    c.fn("datagrams", (t) => {
        t.it("exchanges IPv4 and IPv6 loopback datagrams, roundtrips random payloads, and validates args", async (a) => {
            const s1 = new UDPSocket({ port: 0, host: "127.0.0.1" });
            const s2 = new UDPSocket({ port: 0, host: "127.0.0.1" });
            a.expect(s1.port).toBeGreaterThan(0);
            a.expect(s2.port).toBeGreaterThan(0);
            a.expect(s1.closed).toBe(false);

            let onMsg = null;
            s1.start({
                message(data, from) {
                    s1.send(data, from.address, from.port);
                },
            });
            s2.start({
                message(data, from) {
                    if (onMsg) {
                        const fn = onMsg;
                        onMsg = null;
                        fn({ data: new Uint8Array(data), from });
                    }
                },
            });

            try {
                const rng = new TestRng(6001);
                for (let i = 0; i < 6; i++) {
                    const payload = rng.bytes(1, 1024);
                    const recvP = new Promise((r) => { onMsg = r; });
                    const sent = s2.send(payload, "127.0.0.1", s1.port);
                    a.eq(sent, payload.length);
                    const got = await withDeadline(recvP, 5000, `udp echo ${i}`);
                    a.eq(got.from.address, "127.0.0.1");
                    a.eq(got.from.port, s1.port);
                    a.ok(bytesEqual(got.data, payload));
                }

                // Validation on IPv4 socket
                a.expect(() => s2.send("x", "::1", s1.port)).toThrow(TypeError);
                a.expect(() => s2.send("x", "127.0.0.1", 0)).toThrow(RangeError);
                a.expect(() => s2.send("x", "127.0.0.1", 65536)).toThrow(RangeError);
                a.expect(() => s2.send("x", "127.0.0.1\0x", s1.port)).toThrow(TypeError);
            } finally {
                s1.close();
                s2.dispose();
            }
            a.expect(s1.closed).toBe(true);
            a.expect(s2.closed).toBe(true);

            // IPv6 loopback with using disposal
            let v6Ref;
            {
                using v6 = new UDPSocket({ port: 0, host: "::1" });
                v6Ref = v6;
                a.expect(v6.port).toBeGreaterThan(0);
                const gotV6 = new Promise((resolve) => {
                    v6.start({
                        message(data, from) {
                            resolve({ text: dec.decode(data), addr: from.address });
                        },
                    });
                });
                v6.send("hello-v6", "::1", v6.port);
                const res = await withDeadline(gotV6, 5000, "udp v6");
                a.expect(res.text).toBe("hello-v6");
                a.expect(res.addr).toBe("::1");
            }
            a.expect(v6Ref.closed).toBe(true);

            a.expect(() => new UDPSocket({ port: -1 })).toThrow(RangeError);
            a.expect(() => new UDPSocket({ port: 65536 })).toThrow(RangeError);
            a.expect(() => new UDPSocket({ host: "127.0.0.1\0bad" })).toThrow(TypeError);
        });
    });
});

// ============================================================================
// connectHappy & swallowedHandlerThrows
// ============================================================================
m.fn("connectHappy", (t) => {
    t.it("connects to loopback server with fallbackMs and setDecoder, and validates port/host", async (a) => {
        const srv = new TCPServer({ port: 0 });
        srv.start({
            connect(conn) {
                conn.write("happy-line\n");
                conn.end();
            },
        });

        try {
            const frame = await withDeadline(new Promise((resolve, reject) => {
                connectHappy("127.0.0.1", srv.port, { fallbackMs: 1000 }, {
                    connect(conn, err) {
                        if (err || !conn) {
                            reject(new Error(err || "connectHappy failed"));
                            return;
                        }
                        conn.setDecoder(delimiterDecoder({ delimiter: "\n" }));
                    },
                    frame(conn, f) {
                        conn.close();
                        resolve(dec.decode(f));
                    },
                });
            }), 5000, "connectHappy");
            a.expect(frame).toBe("happy-line");
        } finally {
            srv.close();
        }

        a.expect(() => connectHappy("127.0.0.1", 0)).toThrow(RangeError);
        a.expect(() => connectHappy("127.0.0.1", 65536)).toThrow(RangeError);
        a.expect(() => connectHappy("bad\0host", 80)).toThrow(TypeError);
    });
});

m.fn("swallowedHandlerThrows", (t) => {
    t.it("tracks exceptions thrown inside net event handlers", async (a) => {
        const before = swallowedHandlerThrows();
        a.expect(Number.isInteger(before)).toBe(true);
        a.expect(before).toBeGreaterThanOrEqual(0);

        const sock = new UDPSocket({ port: 0, host: "127.0.0.1" });
        let hit;
        const doneP = new Promise((r) => { hit = r; });
        sock.start({
            message() {
                setTimeout(hit, 10);
                throw new Error("intentional handler throw");
            },
        });
        try {
            sock.send("boom", "127.0.0.1", sock.port);
            await withDeadline(doneP, 5000, "swallowed throw");
            a.expect(swallowedHandlerThrows()).toBe(before + 1);
        } finally {
            sock.close();
        }
    });
});

// ============================================================================
// Prototype integrity
// ============================================================================
m.fn("adversarial", (t) => {
    t.it("preserves prototype integrity across dyna:net operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            const rl = new RateLimiter({ tokensPerSec: 5, burst: 2 });
            a.ok(rl.allow("k"));
            const d = fixedLengthDecoder(4);
            a.eq(d.kind, "fixed");
            a.ok(swallowedHandlerThrows() >= 0);
        });
    });
});

m.run();
