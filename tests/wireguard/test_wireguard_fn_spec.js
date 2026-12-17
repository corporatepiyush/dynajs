// covers: contract dyna:wireguard.* -- function-level spec for WireGuard config, peers, TCP/UDP tunnels, and stats
import { describeModule, verify } from "dyna:test";
import { WireGuard } from "dyna:wireguard";

const m = describeModule("dyna:wireguard");
const dec = new TextDecoder();
const ZERO_KEY = "A".repeat(43) + "=";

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

async function readAll(rs) {
    const reader = rs.getReader();
    const parts = [];
    let total = 0;
    try {
        for (;;) {
            const { value, done } = await reader.read();
            if (done) break;
            parts.push(value);
            total += value.length;
        }
    } finally {
        reader.releaseLock();
    }
    const out = new Uint8Array(total);
    let off = 0;
    for (const p of parts) {
        out.set(p, off);
        off += p.length;
    }
    return out;
}

async function createLoopbackPair(opts = {}) {
    const ka = await WireGuard.generateKeyPair();
    const kb = await WireGuard.generateKeyPair();
    const psk = opts.withPsk ? (await WireGuard.generateKeyPair()).privateKey : undefined;
    const peerAOnB = {
        publicKey: ka.publicKey,
        allowedIPs: opts.ipv6 ? ["10.77.0.1/32", "fd77::1/128"] : ["10.77.0.1/32"],
    };
    if (psk) peerAOnB.presharedKey = psk;
    const b = await WireGuard.create({
        privateKey: kb.privateKey,
        address: opts.ipv6 ? ["10.77.0.2/24", "fd77::2/64"] : ["10.77.0.2/24"],
        peers: [peerAOnB],
    });
    const peerBOnA = {
        publicKey: kb.publicKey,
        allowedIPs: opts.ipv6 ? ["10.77.0.0/24", "fd77::/64"] : ["10.77.0.0/24"],
        endpoint: `127.0.0.1:${b.listenPort}`,
    };
    if (psk) peerBOnA.presharedKey = psk;
    if (opts.keepalive !== undefined) peerBOnA.persistentKeepalive = opts.keepalive;
    let a = null;
    try {
        a = await WireGuard.create({
            privateKey: ka.privateKey,
            address: opts.ipv6 ? ["10.77.0.1/24", "fd77::1/64"] : ["10.77.0.1/24"],
            peers: [peerBOnA],
        });
    } catch (e) {
        b.close();
        throw e;
    }
    return { a, b, ka, kb };
}

// ============================================================================
// WireGuard
// ============================================================================

m.cls("WireGuard", (c) => {
    c.fn("constructor", (t) => {
        t.it("is private and throws TypeError on direct construction", (a) => {
            a.expect(() => new WireGuard()).toThrow(TypeError);
            a.expect(() => WireGuard()).toThrow(TypeError);
        });
    });

    c.fn("generateKeyPair", (t) => {
        t.it("generates fresh 32-byte base64 X25519 key pairs", async (a) => {
            const k1 = await WireGuard.generateKeyPair();
            const k2 = await WireGuard.generateKeyPair();
            const b64Re = /^[A-Za-z0-9+/]{43}=$/;
            a.expect(k1.privateKey).toMatch(b64Re);
            a.expect(k1.publicKey).toMatch(b64Re);
            a.expect(k2.privateKey).toMatch(b64Re);
            a.expect(k2.publicKey).toMatch(b64Re);
            a.expect(k1.privateKey).not.toBe(k2.privateKey);
            a.expect(k1.publicKey).not.toBe(k2.publicKey);
        });
    });

    c.fn("parseConfig", (t) => {
        t.it("parses wg-quick INI configs including case-insensitive keys, comments, CRLF, and ignored keys", async (a) => {
            const kp1 = await WireGuard.generateKeyPair();
            const kp2 = await WireGuard.generateKeyPair();
            const conf = [
                "# wg-quick config",
                "[Interface]",
                `PrivateKey = ${kp1.privateKey}`,
                "ListenPort = 51820",
                "Address = 10.200.100.8/24, fd42::8/64",
                "Address = 10.200.101.8",
                "DNS = 10.200.100.1",
                "Table = auto",
                "FwMark = 0x1234",
                "PreUp = true",
                "PostUp = true",
                "PreDown = true",
                "PostDown = true",
                "SaveConfig = false",
                "MTU = 1380",
                "",
                "[peer]",
                `publickey = ${kp2.publicKey}`,
                `PresharedKey = ${kp1.privateKey}`,
                "AllowedIPs = 10.200.100.0/24 # inline comment",
                "allowedips = 0.0.0.0/0",
                "Endpoint = 127.0.0.1:51820",
                "PersistentKeepalive = 25",
                "",
                "[Peer]",
                `PublicKey = ${kp2.publicKey}`,
                "AllowedIPs = 10.10.10.230/32",
                "PersistentKeepalive = off",
            ].join("\r\n");

            const parsed = WireGuard.parseConfig(conf);
            a.expect(parsed.privateKey).toBe(kp1.privateKey);
            a.expect(parsed.listenPort).toBe(51820);
            a.expect(parsed.mtu).toBe(1380);
            a.expect(parsed.address).toEqual(["10.200.100.8/24", "fd42::8/64", "10.200.101.8"]);
            a.expect(parsed.peers.length).toBe(2);
            a.expect(parsed.peers[0].publicKey).toBe(kp2.publicKey);
            a.expect(parsed.peers[0].presharedKey).toBe(kp1.privateKey);
            a.expect(parsed.peers[0].allowedIPs).toEqual(["10.200.100.0/24", "0.0.0.0/0"]);
            a.expect(parsed.peers[0].endpoint).toBe("127.0.0.1:51820");
            a.expect(parsed.peers[0].persistentKeepalive).toBe(25);
            a.expect(parsed.peers[1].persistentKeepalive).toBe(0);
            a.expect("dns" in parsed).toBe(false);
            a.expect("DNS" in parsed).toBe(false);

            // Empty config and MTU range edges 1280 and 1420
            a.expect(WireGuard.parseConfig("")).toEqual({ address: [], peers: [] });
            a.expect(WireGuard.parseConfig("[Interface]\nMTU = 1280").mtu).toBe(1280);
            a.expect(WireGuard.parseConfig("[Interface]\nMTU = 1420").mtu).toBe(1420);

            // Output feeds directly into WireGuard.create
            const usable = `[Interface]\nPrivateKey = ${kp1.privateKey}\nAddress = 10.9.9.1/24\n[Peer]\nPublicKey = ${kp2.publicKey}\nAllowedIPs = 10.9.9.2/32\nEndpoint = 127.0.0.1:9\n`;
            const wg = await WireGuard.create(WireGuard.parseConfig(usable));
            try {
                a.expect(wg.publicKey).toBe(kp1.publicKey);
                a.expect(wg.stats().peers).toBe(1);
            } finally {
                wg.close();
            }
        });

        t.it("rejects malformed INI with SyntaxError and non-string/hostile inputs with TypeError", (a) => {
            verify.rejectsAll(a, (txt) => WireGuard.parseConfig(txt), [
                "[Interface]\nFoo = 1",
                "PrivateKey = x",
                "[Interface]\nListenPort = 1\nListenPort = 2",
                "[Interface]\nListenPort = 99999",
                "[Interface]\nListenPort = -1",
                "[Interface]\nMTU = 1279",
                "[Interface]\nMTU = 1421",
                "[Interface]\n[Interface]",
                "[Unknown]",
                "[Peer",
                "[Peer]\nPublicKey",
                "[Peer]\nPublicKey = ",
                "[Peer]\nPrivateKey = x",
                "[Interface]\n" + "#".repeat(5000),
                "[Interface]\nPrivateKey = a\0b",
            ], SyntaxError);

            verify.rejectsAll(a, (bad) => WireGuard.parseConfig(bad), [
                null,
                undefined,
                123,
                {},
                [],
                true,
            ], TypeError);

            verify.hostileArgs(a, (x) => WireGuard.parseConfig(x));
        });
    });

    c.fn("create", (t) => {
        t.it("creates a device with valid options, exposes readonly getters, and validates option bags", async (a) => {
            const k1 = await WireGuard.generateKeyPair();
            const k2 = await WireGuard.generateKeyPair();

            const w = await WireGuard.create({
                privateKey: k1.privateKey,
                listenPort: 0,
                address: ["10.0.0.1/24", "fd00::1/64"],
                mtu: 1280,
                peers: [],
            });
            try {
                a.expect(w).toBeInstanceOf(WireGuard);
                a.expect(w.publicKey).toBe(k1.publicKey);
                a.expect(w.listenPort).toBeGreaterThan(0);
                a.expect(w.listenPort).toBeLessThanOrEqual(65535);
                a.expect(w.tun).toBeNull();
                a.expect(w.closed).toBe(false);
            } finally {
                w.close();
            }

            // Rejects bad options (never throws synchronously)
            const base = { privateKey: k1.privateKey, address: ["10.0.0.1/24"] };
            await a.rejects(() => WireGuard.create(), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, bogus: 1 }), TypeError);
            await a.rejects(() => WireGuard.create({ address: ["10.0.0.1"] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, privateKey: "short" }), TypeError);
            await a.rejects(() => WireGuard.create({ privateKey: k1.privateKey }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, address: "10.0.0.1" }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, address: ["10.0.0.300"] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, listenPort: 70000 }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, mtu: 1279 }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, mtu: 1421 }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: {} }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: k2.publicKey }] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: k2.publicKey, allowedIPs: [] }] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: k2.publicKey, allowedIPs: ["10.0.0.2/33"] }] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: k2.publicKey, allowedIPs: ["10.0.0.2/32"], extra: 1 }] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: k2.publicKey, allowedIPs: ["10.0.0.2/32"], endpoint: "[::1]:51820" }] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: k2.publicKey, allowedIPs: ["10.0.0.2/32"], endpoint: "host.test:51820" }] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: k2.publicKey, allowedIPs: ["10.0.0.2/32"], endpoint: "127.0.0.1:0" }] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: k2.publicKey, allowedIPs: ["10.0.0.2/32"], persistentKeepalive: -1 }] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, tun: "x".repeat(16) }), TypeError);

            // Duplicate peer key -> TypeError; low-order peer key -> Error
            const dup = { publicKey: k2.publicKey, allowedIPs: ["10.0.0.2/32"] };
            await a.rejects(() => WireGuard.create({ ...base, peers: [dup, dup] }), TypeError);
            await a.rejects(() => WireGuard.create({ ...base, peers: [{ publicKey: ZERO_KEY, allowedIPs: ["10.0.0.2/32"] }] }), Error);
        });
    });

    c.fn("addPeer", (t) => {
        t.it("adds and removes peers dynamically, rejects duplicates/low-order/pending-removal", async (a) => {
            const k1 = await WireGuard.generateKeyPair();
            const k2 = await WireGuard.generateKeyPair();
            const k3 = await WireGuard.generateKeyPair();
            const k4 = await WireGuard.generateKeyPair();
            const w = await WireGuard.create({ privateKey: k1.privateKey, address: ["10.0.0.1/24"] });
            try {
                await w.addPeer({
                    publicKey: k2.publicKey,
                    presharedKey: k3.privateKey,
                    allowedIPs: ["10.0.0.2/32"],
                    persistentKeepalive: 0,
                });
                a.expect(w.stats().peers).toBe(1);

                await a.rejects(() => w.addPeer({ publicKey: k2.publicKey, allowedIPs: ["10.0.0.3/32"] }), TypeError);
                await a.rejects(() => w.addPeer({ publicKey: ZERO_KEY, allowedIPs: ["10.0.0.4/32"] }), Error);
                await a.rejects(() => w.addPeer({ publicKey: "bad", allowedIPs: ["10.0.0.4/32"] }), TypeError);
                a.expect(w.stats().peers).toBe(1);

                // Remove unknown key returns false; bad key throws TypeError
                a.expect(w.removePeer(k3.publicKey)).toBe(false);
                a.expect(() => w.removePeer("not-a-key")).toThrow(TypeError);

                // Removing while addPeer is in flight rejects the pending promise
                const pending = w.addPeer({ publicKey: k3.publicKey, allowedIPs: ["10.0.0.5/32"] });
                a.expect(w.removePeer(k3.publicKey)).toBe(true);
                await a.rejects(() => pending, Error);

                a.expect(w.removePeer(k2.publicKey)).toBe(true);
                a.expect(w.stats().peers).toBe(0);

                // Closing device rejects pending addPeer
                const pendingClose = w.addPeer({ publicKey: k4.publicKey, allowedIPs: ["10.0.0.6/32"] });
                w.close();
                await a.rejects(() => pendingClose, Error);
            } finally {
                w.close();
            }
        });
    });

    c.fn("dial", (t) => {
        t.it("establishes TCP over loopback tunnel (IPv4 + IPv6 + PSK), echoes streams, and handles errors", async (a) => {
            const { a: devA, b: devB } = await createLoopbackPair({ ipv6: true, withPsk: true });
            let listener = null;
            try {
                listener = devB.listen(8080, (conn) => {
                    conn.readable.pipeTo(conn.writable).catch(() => {});
                });
                a.expect(listener.port).toBe(8080);
                // Duplicate listen port and invalid handler throw TypeError
                a.expect(() => devB.listen(8080, () => {})).toThrow(TypeError);
                a.expect(() => devB.listen(8081)).toThrow(TypeError);

                // IPv4 tunnel TCP echo
                const conn4 = await withDeadline(devA.dial("10.77.0.2", 8080), 8000, "dial ipv4");
                try {
                    a.expect(conn4.remoteAddress).toBe("10.77.0.2");
                    a.expect(conn4.remotePort).toBe(8080);
                    a.expect(conn4.localAddress).toBe("10.77.0.1");
                    a.expect(conn4.localPort).toBeGreaterThanOrEqual(1024);

                    const payload = new Uint8Array(4096);
                    for (let i = 0; i < payload.length; i++) payload[i] = (i * 31) & 0xff;
                    const reading = withDeadline(readAll(conn4.readable), 8000, "read ipv4");
                    const writer = conn4.writable.getWriter();
                    await writer.write(payload);
                    await writer.close();
                    const echoed = await reading;
                    a.expect(echoed.length).toBe(payload.length);
                    a.expect(echoed[0]).toBe(payload[0]);
                    a.expect(echoed[4095]).toBe(payload[4095]);
                } finally {
                    conn4.close();
                    conn4.close();
                }

                // IPv6 tunnel TCP echo
                const conn6 = await withDeadline(devA.dial("fd77::2", 8080), 8000, "dial ipv6");
                try {
                    a.expect(conn6.remoteAddress).toBe("fd77::2");
                    a.expect(conn6.localAddress).toBe("fd77::1");
                    const reading6 = withDeadline(readAll(conn6.readable), 8000, "read ipv6");
                    const w6 = conn6.writable.getWriter();
                    await w6.write("hello-wg-v6");
                    await w6.close();
                    const got6 = await reading6;
                    a.expect(dec.decode(got6)).toBe("hello-wg-v6");
                } finally {
                    conn6.close();
                }

                // Refused port, no route, and bad dial args
                await a.rejects(() => withDeadline(devA.dial("10.77.0.2", 9999), 8000, "refused"), Error);
                await a.rejects(() => withDeadline(devA.dial("10.99.0.9", 80), 8000, "no route"), Error);
                a.expect(() => devA.dial("host.test", 80)).toThrow(TypeError);
                a.expect(() => devA.dial("10.77.0.2", 0)).toThrow(TypeError);

                // Stats populated after tunnel traffic
                const stB = devB.stats();
                a.expect(stB.peers).toBe(1);
                a.expect(stB.rxPackets).toBeGreaterThan(0);
                a.expect(stB.txPackets).toBeGreaterThan(0);
                a.expect(typeof stB.handshakesSent).toBe("number");
                a.expect(typeof stB.handshakesCompleted).toBe("number");
                a.expect(typeof stB.rxDropped).toBe("number");
                a.expect(typeof stB.txDropped).toBe("number");
                a.expect(typeof stB.checksumsVerified).toBe("number");
                a.expect(typeof stB.poolJobs).toBe("number");
                a.expect(typeof stB.inlineJobs).toBe("number");
                a.expect(stB.tunRx).toBe(0);
                a.expect(stB.tunTx).toBe(0);
                a.expect(typeof stB.tcpConnections).toBe("number");
                a.expect(typeof stB.timerFires).toBe("number");
            } finally {
                if (listener) {
                    listener.close();
                    listener.close();
                }
                devA.close();
                devB.close();
            }
        });
    });

    c.fn("udp", (t) => {
        t.it("sends and receives UDP datagrams through the tunnel and validates limits and errors", async (a) => {
            const { a: devA, b: devB } = await createLoopbackPair();
            let ua = null;
            let ub = null;
            try {
                ub = devB.udp(5353, (data, host, port) => {
                    ub.send(data, host, port);
                });
                a.expect(ub.port).toBe(5353);
                a.expect(() => devB.udp(5353, () => {})).toThrow(TypeError);

                let gotResolve = null;
                const gotPromise = new Promise((resolve) => {
                    gotResolve = resolve;
                });
                ua = devA.udp(0, (data, host, port) => {
                    gotResolve({ data, host, port });
                });
                a.expect(ua.port).toBeGreaterThan(0);
                a.expect(ua.send("ping-udp", "10.77.0.2", 5353)).toBe(true);
                const reply = await withDeadline(gotPromise, 8000, "udp echo");
                a.expect(dec.decode(reply.data)).toBe("ping-udp");
                a.expect(reply.host).toBe("10.77.0.2");
                a.expect(reply.port).toBe(5353);

                // Unroutable returns false; >65507 throws RangeError; bad host/family throws TypeError
                a.expect(ua.send("x", "10.99.0.1", 5353)).toBe(false);
                a.expect(() => ua.send(new Uint8Array(65508), "10.77.0.2", 5353)).toThrow(RangeError);
                a.expect(() => ua.send("x", "not-an-ip", 5353)).toThrow(TypeError);
                a.expect(() => ua.send("x", "fd00::2", 5353)).toThrow(TypeError);

                ua.close();
                a.expect(() => ua.send("x", "10.77.0.2", 5353)).toThrow(TypeError);
            } finally {
                if (ua) ua.close();
                if (ub) ub.close();
                devA.close();
                devB.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, prototypeIntegrity, and post-close throws", async (a) => {
            const k = await WireGuard.generateKeyPair();
            const w1 = await WireGuard.create({ privateKey: k.privateKey, address: ["10.1.0.1/24"] });
            a.expect(w1.closed).toBe(false);
            verify.prototypeIntegrity(a, () => {
                w1.stats();
            });
            w1.close();
            w1.close();
            a.expect(w1.closed).toBe(true);
            a.expect(() => w1.stats()).toThrow(TypeError);
            a.expect(() => w1.dial("10.1.0.2", 80)).toThrow(TypeError);

            const w2 = await WireGuard.create({ privateKey: k.privateKey, address: ["10.1.0.1/24"] });
            w2.dispose();
            a.expect(w2.closed).toBe(true);

            const w3 = await WireGuard.create({ privateKey: k.privateKey, address: ["10.1.0.1/24"] });
            w3[Symbol.dispose]();
            a.expect(w3.closed).toBe(true);

            {
                using w4 = await WireGuard.create({ privateKey: k.privateKey, address: ["10.1.0.1/24"] });
                a.expect(w4.closed).toBe(false);
            }
        });
    });
});

m.run();
