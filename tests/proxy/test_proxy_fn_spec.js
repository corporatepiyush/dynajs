// covers: contract dyna:proxy.* -- function-level spec for TCPProxy forwarding, upstream pools, limits, and stats
import { describeModule, verify } from "dyna:test";
import { TCPProxy } from "dyna:proxy";
import { TCPServer } from "dyna:net";

const m = describeModule("dyna:proxy");

// ============================================================================
// Loopback TCP Echo Backend Helpers (127.0.0.1:0, zero external network)
// ============================================================================

function makeEchoServer(tagByte = null) {
    let connCount = 0;
    const srv = new TCPServer({ port: 0 });
    srv.start({
        connect: () => {
            connCount++;
        },
        data: (conn, chunk) => {
            if (tagByte === null) {
                conn.write(chunk);
                return;
            }
            const out = new Uint8Array(chunk.length + 1);
            out[0] = tagByte;
            out.set(chunk, 1);
            conn.write(out);
        },
    });
    return {
        srv,
        get port() { return srv.port; },
        get connCount() { return connCount; },
        close() { srv.close(); },
    };
}

function tcpRoundTrip(port, payload, expectedLen = payload.length) {
    return new Promise((resolve, reject) => {
        const chunks = [];
        let got = 0;
        let settled = false;
        let client = null;
        const timer = setTimeout(() => {
            if (!settled) {
                settled = true;
                try { if (client) client.close(); } catch (_) {}
                reject(new Error(`tcpRoundTrip timed out (${got}/${expectedLen} bytes)`));
            }
        }, 4000);
        const finish = (err, data) => {
            if (settled) return;
            settled = true;
            clearTimeout(timer);
            try { if (client) client.close(); } catch (_) {}
            if (err) reject(err);
            else resolve(data);
        };
        client = TCPServer.connect({ host: "127.0.0.1", port, connectTimeoutMs: 2000 }, {
            connect: (conn, err) => {
                if (err || !conn) {
                    finish(new Error(err || "connect failed"));
                    return;
                }
                conn.write(payload);
            },
            data: (conn, chunk) => {
                chunks.push(new Uint8Array(chunk));
                got += chunk.length;
                if (got >= expectedLen) {
                    const out = new Uint8Array(got);
                    let off = 0;
                    for (const c of chunks) {
                        out.set(c, off);
                        off += c.length;
                    }
                    conn.close();
                    finish(null, out);
                }
            },
            close: () => {
                if (!settled && got < expectedLen) {
                    finish(new Error(`connection closed early (${got}/${expectedLen} bytes)`));
                }
            },
        });
    });
}

function waitUntil(pred, timeoutMs = 3000) {
    return new Promise((resolve, reject) => {
        const deadline = Date.now() + timeoutMs;
        const tick = () => {
            if (pred()) {
                resolve();
                return;
            }
            if (Date.now() >= deadline) {
                reject(new Error("waitUntil timed out"));
                return;
            }
            setTimeout(tick, 15);
        };
        tick();
    });
}

let sharedBackend = null;

m.beforeAll(() => {
    sharedBackend = makeEchoServer();
});

m.afterAll(() => {
    if (sharedBackend) {
        try { sharedBackend.close(); } catch (_) {}
        sharedBackend = null;
    }
});

// ============================================================================
// TCPProxy
// ============================================================================

m.cls("TCPProxy", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts single upstream and upstream arrays with full option bags", (a) => {
            const p1 = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
                maxConns: 16,
                idleTimeoutMs: 0,
                connectTimeoutMs: 2000,
            });
            try {
                a.expect(p1).toBeInstanceOf(TCPProxy);
                a.expect(p1.closed).toBe(false);
            } finally {
                p1.close();
            }

            const p2 = new TCPProxy({
                port: 0,
                upstream: [
                    { host: "127.0.0.1", port: sharedBackend.port },
                    { port: sharedBackend.port },
                ],
            });
            try {
                a.expect(p2).toBeInstanceOf(TCPProxy);
                a.expect(p2.closed).toBe(false);
            } finally {
                p2.close();
            }
        });

        t.it("enforces strict option bags, port/host ranges, NUL rejection, and hostile args", (a) => {
            // Requires new
            a.expect(() => TCPProxy({
                port: 0,
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
            })).toThrow(TypeError);

            // Unknown option bag keys
            a.expect(() => new TCPProxy({
                port: 0,
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
                unknownOpt: 1,
            })).toThrow(TypeError);
            a.expect(() => new TCPProxy({
                port: 0,
                upstream: { host: "127.0.0.1", badPortKey: 80 },
            })).toThrow(TypeError);

            // Missing or empty upstream
            verify.rejectsAll(a, (bad) => new TCPProxy(bad), [
                { port: 0 },
                { port: 0, upstream: [] },
                { port: 0, upstream: null },
                { port: 0, upstream: "127.0.0.1:80" },
            ]);

            // Listen port and upstream port out of range
            verify.rejectsAll(a, (bad) => new TCPProxy(bad), [
                { port: -1, upstream: { host: "127.0.0.1", port: 80 } },
                { port: 65536, upstream: { host: "127.0.0.1", port: 80 } },
                { port: 1.5, upstream: { host: "127.0.0.1", port: 80 } },
                { port: 2 ** 54, upstream: { host: "127.0.0.1", port: 80 } },
                { port: 0, upstream: { host: "127.0.0.1", port: 0 } },
                { port: 0, upstream: { host: "127.0.0.1", port: -1 } },
                { port: 0, upstream: { host: "127.0.0.1", port: 65536 } },
                { port: 0, upstream: { host: "127.0.0.1", port: 1.5 } },
            ], RangeError);

            // Listen host validation: empty, >255 chars, NUL byte
            verify.rejectsAll(a, (badHost) => new TCPProxy({
                port: 0,
                host: badHost,
                upstream: { host: "127.0.0.1", port: 80 },
            }), ["", "a".repeat(256), "127.0.0.1\0x"], RangeError);

            // Upstream host NUL byte is TypeError
            a.expect(() => new TCPProxy({
                port: 0,
                upstream: { host: "127.0.0.1\0x", port: 80 },
            })).toThrow(TypeError);

            // Throwing valueOf and Symbol on numeric options propagate
            a.expect(() => new TCPProxy({
                port: 0,
                upstream: { host: "127.0.0.1", port: 80 },
                maxConns: { valueOf() { throw new Error("boom-maxConns"); } },
            })).toThrow(/boom-maxConns/);
            a.expect(() => new TCPProxy({
                port: 0,
                upstream: { host: "127.0.0.1", port: 80 },
                idleTimeoutMs: Symbol("x"),
            })).toThrow(TypeError);

            verify.hostileArgs(a, (x) => {
                const p = new TCPProxy(x);
                p.close();
            });
            verify.prototypeIntegrity(a, () => {
                const p = new TCPProxy({
                    port: 0,
                    host: "127.0.0.1",
                    upstream: { host: "127.0.0.1", port: sharedBackend.port },
                });
                p.close();
            });
        });
    });

    c.fn("start", (t) => {
        t.it("forwards bidirectional binary and multi-KB payloads losslessly over loopback", async (a) => {
            const proxy = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
                maxConns: 8,
                connectTimeoutMs: 2000,
            });
            try {
                proxy.start();
                a.expect(proxy.port).toBeGreaterThan(0);

                // All 256 byte values roundtrip losslessly
                const allBytes = new Uint8Array(256);
                for (let i = 0; i < 256; i++) allBytes[i] = i;
                const gotSmall = await tcpRoundTrip(proxy.port, allBytes);
                a.expect(gotSmall).toEqual(allBytes);

                // Multi-KB payload roundtrip
                const big = new Uint8Array(64 * 1024);
                for (let i = 0; i < big.length; i++) big[i] = (i * 131 + 17) & 0xff;
                const gotBig = await tcpRoundTrip(proxy.port, big);
                a.expect(gotBig.length).toBe(big.length);
                a.expect(gotBig).toEqual(big);

                // Verify cumulative byte counters
                const st = proxy.stats();
                a.expect(st.accepted).toBeGreaterThanOrEqual(2);
                a.expect(st.bytesUp).toBeGreaterThanOrEqual(allBytes.length + big.length);
                a.expect(st.bytesDown).toBeGreaterThanOrEqual(allBytes.length + big.length);
                a.expect(st.connectFailed).toBe(0);
            } finally {
                proxy.close();
            }
        });

        t.it("distributes connections across multiple upstreams in a pool", async (a) => {
            const b1 = makeEchoServer(0x41);
            const b2 = makeEchoServer(0x42);
            const proxy = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: [
                    { host: "127.0.0.1", port: b1.port },
                    { host: "127.0.0.1", port: b2.port },
                ],
                connectTimeoutMs: 2000,
            });
            try {
                proxy.start();
                const payload = new Uint8Array([1, 2, 3, 4]);
                const tags = new Set();
                for (let i = 0; i < 4; i++) {
                    const res = await tcpRoundTrip(proxy.port, payload, payload.length + 1);
                    tags.add(res[0]);
                    a.expect(res.subarray(1)).toEqual(payload);
                }
                a.expect(tags.has(0x41)).toBe(true);
                a.expect(tags.has(0x42)).toBe(true);
            } finally {
                proxy.close();
                b1.close();
                b2.close();
            }
        });

        t.it("throws when started after close", (a) => {
            const proxy = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
            });
            proxy.close();
            a.expect(() => proxy.start()).toThrow();
        });
    });

    c.fn("stats", (t) => {
        t.it("reports zeroed initial counters and tracks refused, idleClosed, and connectFailed", async (a) => {
            const proxy = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
                maxConns: 1,
                idleTimeoutMs: 120,
                connectTimeoutMs: 2000,
            });
            let c1 = null;
            let c2 = null;
            try {
                a.expect(proxy.stats()).toEqual({
                    live: 0,
                    accepted: 0,
                    refused: 0,
                    idleClosed: 0,
                    connectFailed: 0,
                    bytesUp: 0,
                    bytesDown: 0,
                });

                proxy.start();

                // Hold 1 connection open to saturate maxConns: 1
                await new Promise((resolve, reject) => {
                    c1 = TCPServer.connect({ host: "127.0.0.1", port: proxy.port }, {
                        connect: (conn, err) => {
                            if (err || !conn) reject(new Error(err || "c1 connect failed"));
                            else resolve();
                        },
                    });
                });
                await waitUntil(() => proxy.stats().live >= 1);

                // Second connection while at maxConns: 1 must increment refused
                c2 = TCPServer.connect({ host: "127.0.0.1", port: proxy.port }, {
                    connect: () => {},
                    close: () => {},
                });
                await waitUntil(() => proxy.stats().refused >= 1);
                a.expect(proxy.stats().refused).toBeGreaterThanOrEqual(1);

                // Leave c1 idle until idleTimeoutMs fires
                await waitUntil(() => proxy.stats().idleClosed >= 1);
                a.expect(proxy.stats().idleClosed).toBeGreaterThanOrEqual(1);
            } finally {
                if (c2) { try { c2.close(); } catch (_) {} }
                if (c1) { try { c1.close(); } catch (_) {} }
                proxy.close();
            }

            // Dead upstream increments connectFailed cleanly
            const deadBackend = new TCPServer({ port: 0 });
            deadBackend.start({});
            const deadPort = deadBackend.port;
            deadBackend.close();

            const deadProxy = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: deadPort },
                connectTimeoutMs: 500,
            });
            let cDead = null;
            try {
                deadProxy.start();
                cDead = TCPServer.connect({ host: "127.0.0.1", port: deadProxy.port }, {
                    connect: (conn) => { if (conn) conn.write(new Uint8Array([1, 2, 3])); },
                    close: () => {},
                });
                await waitUntil(() => deadProxy.stats().connectFailed >= 1);
                a.expect(deadProxy.stats().connectFailed).toBeGreaterThanOrEqual(1);
            } finally {
                if (cDead) { try { cDead.close(); } catch (_) {} }
                deadProxy.close();
            }
        });
    });

    c.fn("port", (t) => {
        t.it("resolves ephemeral port 0 upon start()", (a) => {
            const proxy = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
            });
            try {
                proxy.start();
                a.expect(typeof proxy.port).toBe("number");
                a.expect(proxy.port).toBeGreaterThan(0);
                a.expect(proxy.port).toBeLessThanOrEqual(65535);
            } finally {
                proxy.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and closed property idempotently", (a) => {
            const p1 = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
            });
            a.expect(p1.closed).toBe(false);
            p1.start();
            p1.close();
            a.expect(p1.closed).toBe(true);
            p1.close();
            a.expect(p1.closed).toBe(true);

            const p2 = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
            });
            p2.dispose();
            a.expect(p2.closed).toBe(true);

            const p3 = new TCPProxy({
                port: 0,
                host: "127.0.0.1",
                upstream: { host: "127.0.0.1", port: sharedBackend.port },
            });
            p3[Symbol.dispose]();
            a.expect(p3.closed).toBe(true);
        });
    });
});

m.run();
