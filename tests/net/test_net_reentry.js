// covers: contract dyna:net.TCPServer dyna:net.UDPSocket dyna:dns.DNSServer dyna:dns.DNSResolver -- reentrancy sweep
// (tests/lib/check_reentry.js) on 127.0.0.1: options, handler records and callbacks close or detach mid-call
// timeout: 300
import { reentry } from "../lib/check_reentry.js";
import { TCPServer, UDPSocket } from "dyna:net";
import { DNSServer, DNSResolver } from "dyna:dns";

const quiet = (fn) => { try { const r = fn(); if (r && typeof r.then === "function") r.then(undefined, () => {}); } catch (e) {} };
const wait = (ms) => new Promise((r) => setTimeout(r, ms));

await reentry("test_net_reentry", {
    "TCPServer and TCPServer.connect": async (h) => {
        let s = null, c = null, peer = null;
        const data = h.buf(new Uint8Array(4096).fill(65));
        return {
            run: async () => {
                s = new TCPServer(h.w("sopts", { port: 0, maxConnections: 4, idleTimeoutMs: 1000, highWaterMark: 65536 }));
                s.start(h.w("server", { connect: (k) => { peer = k; k.write(data); h.hit("after-server-write"); }, data: () => {}, close: () => {} }));
                c = TCPServer.connect(h.w("copts", { host: "127.0.0.1", port: s.port }), h.w("client", { connect: (k) => { k.write(h.str("cw", "ping")); }, data: () => {}, close: () => {} }));
                await wait(30);
            },
            close: () => { if (s) s.close(); if (c) c.close(); },
            actions: { serverclose: () => s && s.close(), clientclose: () => c && c.close(), peerclose: () => peer && peer.close() },
            cleanup: () => { quiet(() => c && c.close()); quiet(() => s && s.close()); },
            expect: ["server.connect", "client.connect"],
        };
    },
    "UDPSocket": async (h) => {
        let a = null, b = null;
        const data = h.buf(new Uint8Array(512).fill(66));
        return {
            run: async () => {
                a = new UDPSocket(h.w("opts", { port: 0, host: "127.0.0.1" }));
                b = new UDPSocket({ port: 0, host: "127.0.0.1" });
                a.start(h.w("handlers", { message: () => {} }));
                b.send(data, h.str("host", "127.0.0.1"), h.num("port", a.port));
                b.send(data, "127.0.0.1", a.port);
                await wait(20);
            },
            close: () => { if (a) a.close(); },
            actions: { sender: () => b && b.close() },
            cleanup: () => { quiet(() => a && a.close()); quiet(() => b && b.close()); },
            expect: ["handlers.message"],
        };
    },
    "DNSServer and DNSResolver": async (h) => {
        let s = null, r = null;
        return {
            run: async () => {
                s = new DNSServer(h.w("sopts", { port: 0, host: "127.0.0.1" }));
                s.start(h.w("handler", () => h.str("answer", "1.2.3.4")));
                r = new DNSResolver(h.w("ropts", { server: "127.0.0.1", port: s.port, timeoutMs: 200 }));
                r.query(h.str("qname", "a.test"), 1, h.w("callback", () => {}));
                await r.lookup("b.test").catch(() => {});
                await wait(20);
            },
            close: () => { if (r) r.close(); },
            actions: { serverclose: () => s && s.close() },
            cleanup: () => { quiet(() => r && r.close()); quiet(() => s && s.close()); },
            expect: ["handler", "callback"],
        };
    },
});
