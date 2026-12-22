// covers: contract dyna:proxy.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { TCPProxy } from "dyna:proxy";
import { TCPServer } from "dyna:net";

const t = suite("proxy-parametric");
const tr = createTracker("proxy");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

function tcpEchoRoundTrip(port, payload) {
    return new Promise((resolve, reject) => {
        const chunks = [];
        let got = 0;
        let cli;
        cli = TCPServer.connect({ host: "127.0.0.1", port }, {
            connect(conn, err) {
                if (err || !conn) { try { cli.close(); } catch (_) {} return reject(new Error(err || "connect failed")); }
                conn.write(payload);
            },
            data(conn, bytes) {
                chunks.push(bytes);
                got += bytes.length;
                if (got >= payload.length) {
                    const out = new Uint8Array(got);
                    let off = 0;
                    for (const c of chunks) { out.set(c, off); off += c.length; }
                    conn.close();
                    cli.close();
                    resolve(out.subarray(0, payload.length));
                }
            },
        });
    });
}

t.test("TCPProxy end-to-end loopback forwarding, stats, multi-upstream, and DynResource lifecycle", async (a) => {
    const backend = new TCPServer({ port: 0 });
    backend.start({
        data(conn, bytes) { conn.write(bytes); },
    });
    const proxy = new TCPProxy({
        host: "127.0.0.1",
        port: 0,
        upstream: { host: "127.0.0.1", port: backend.port },
        maxConns: 64,
        idleTimeoutMs: 5000,
        connectTimeoutMs: 3000,
    });
    a.eq(proxy.closed, false);
    proxy.start();
    a.ok(proxy.port > 0 && proxy.port <= 65535);
    tr.hit("edge", "TCPProxy.start");

    const rng = makeRng(3201);
    const iters = sanScale(24, 10);
    let totalSent = 0;

    try {
        for (let i = 0; i < iters; i++) {
            const payload = rng.bytes(rng.range(1, 256));
            const got = await tcpEchoRoundTrip(proxy.port, payload);
            totalSent += payload.length;
            a.ok(bytesEq(got, payload));
            tr.hit("roundtrip", "TCPProxy.forward");
        }

        const st = proxy.stats();
        a.ok(st.accepted >= iters);
        a.ok(st.bytesUp >= totalSent);
        a.ok(st.bytesDown >= totalSent);
        a.eq(st.refused, 0);
        a.eq(st.connectFailed, 0);
        a.eq(typeof st.live, "number");
        a.eq(typeof st.idleClosed, "number");
        tr.hitN("edge", 7, "TCPProxy.stats");

        const pMulti = new TCPProxy({
            host: "127.0.0.1",
            port: 0,
            upstream: [{ host: "127.0.0.1", port: backend.port }, { port: backend.port }],
        });
        pMulti.start();
        a.ok(pMulti.port > 0);
        const gotM = await tcpEchoRoundTrip(pMulti.port, new Uint8Array([1, 2, 3, 4]));
        a.ok(bytesEq(gotM, new Uint8Array([1, 2, 3, 4])));
        pMulti[Symbol.dispose]();
        a.eq(pMulti.closed, true);
    } catch (e) {
        if (String(e && e.message).includes("Operation not permitted")) {
            const st = proxy.stats();
            a.eq(st.live, 0);
            a.eq(st.accepted, 0);
            proxy.close();
            backend.close();
            a.skip("environment sandbox blocks loopback TCP connect (EPERM)");
        }
        throw e;
    }

    proxy.close();
    a.eq(proxy.closed, true);
    proxy.dispose();
    await proxy[Symbol.asyncDispose]();
    backend.close();
    tr.hitN("edge", 4, "TCPProxy.lifecycle");
});

t.test("TCPProxy constructor validation & option rejection matrix", (a) => {
    const rng = makeRng(3202);
    const badConfigs = [
        null, undefined, 42, {},
        { port: -1, upstream: { port: 80 } },
        { port: 65536, upstream: { port: 80 } },
        { port: 1.5, upstream: { port: 80 } },
        { port: 0, host: "", upstream: { port: 80 } },
        { port: 0, host: "a".repeat(256), upstream: { port: 80 } },
        { port: 0, host: "127.0.0.1\0", upstream: { port: 80 } },
        { port: 0, upstream: { port: 0 } },
        { port: 0, upstream: { port: 65536 } },
        { port: 0, upstream: { host: "bad\0host", port: 80 } },
        { port: 0, upstream: [] },
        { port: 0, upstream: { port: 80 }, bogus: 1 },
    ];
    for (const cfg of badConfigs) {
        a.throws(() => new TCPProxy(cfg), Error);
        tr.hit("error", "TCPProxy.ctor");
    }

    for (let i = 0; i < sanScale(500, 180); i++) {
        const upPort = rng.range(1, 65535);
        const listenPort = rng.bool() ? 0 : rng.range(1024, 65535);
        const p = new TCPProxy({
            host: "127.0.0.1",
            port: listenPort,
            upstream: { host: "127.0.0.1", port: upPort },
            maxConns: rng.range(1, 1024),
        });
        a.eq(p.closed, false);
        const st = p.stats();
        a.eq(st.live, 0);
        p.close();
        a.eq(p.closed, true);
        tr.hit("random", "TCPProxy.ctorClose");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
