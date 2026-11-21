// covers: c:src/dyna-nat.c c:src/modules/webrtc/webrtc-pc.c c:src/modules/scrape/scrape-fetcher.c c:src/modules/proxy/proxy-options.c
// Option values are taken whole: a port, QR version or mask outside its range is refused instead of wrapping or truncating, a string with a NUL byte
// is refused instead of being cut, and an option getter's own exception comes out unchanged.
// Mutants: dyn_nat_to_port returning (int64_t)d unchecked; dyn_nat_cstring_nonul back to JS_ToCString.
import { suite } from "../lib/kit.js";
import { App, HTTPServer, HTTPServerAsync } from "dyna:http";
import { TCPServer, UDPSocket, connectHappy } from "dyna:net";
import { DNSServer } from "dyna:dns";
import { TCPProxy } from "dyna:proxy";
import { QREncode } from "dyna:encoding";
import { JWTSign } from "dyna:crypto";
import { Logger } from "dyna:log";
import { Fetcher } from "dyna:scrape";
import { memoryUsage } from "dyna:sys";
import { RTCPeerConnection } from "dyna:webrtc";

const t = suite("net-option-validation");
const BAD_PORTS = [65536, -1, 80.5, NaN, 2 ** 32 + 80, 2 ** 64, "x"];
const close = (r) => { if (r && r.close) r.close(); };
const BOOM = { get port() { throw new Error("boom"); } };
const h = { data() {}, close() {}, error() {} };

const SERVERS = {
    App: (port) => new App({ port }),
    HTTPServer: (port) => new HTTPServer({ port }),
    HTTPServerAsync: (port) => new HTTPServerAsync({ port }),
    TCPServer: (port) => new TCPServer({ port }),
    UDPSocket: (port) => new UDPSocket({ port }),
    DNSServer: (port) => new DNSServer({ port }),
    TCPProxy: (port) => new TCPProxy({ port, upstream: { host: "127.0.0.1", port: 9 } }),
};
for (const [name, make] of Object.entries(SERVERS))
    t.test(name + " port", (a) => {
        for (const port of BAD_PORTS) a.throws(() => close(make(port)), RangeError, String(port));
        close(make(0));
    });

t.test("peer ports", (a) => {
    const app = new App({ port: 0 }), udp = new UDPSocket({ port: 0 });
    for (const port of [...BAD_PORTS, 0, 2 ** 32 + 9]) {
        a.throws(() => close(TCPServer.connect({ host: "127.0.0.1", port }, h)), RangeError, "connect " + port);
        a.throws(() => close(connectHappy("127.0.0.1", port, {}, h)), RangeError, "connectHappy " + port);
        a.throws(() => udp.send("x", "127.0.0.1", port), RangeError, "send " + port);
        a.throws(() => app.proxy("/p", { port }), RangeError, "App.proxy " + port);
        a.throws(() => close(new TCPProxy({ port: 0, upstream: { host: "127.0.0.1", port } })), RangeError, "upstream " + port);
    }
    close(udp);
    close(app);
});

t.test("getter exceptions come out", (a) => {
    for (const C of [App, TCPServer, UDPSocket, DNSServer]) a.throws(() => close(new C(BOOM)), /boom/, C.name);
    a.throws(() => close(new UDPSocket({ get host() { throw new Error("boom"); } })), /boom/, "UDPSocket host");
    for (const key of ["compress", "metrics", "workers", "backlog"])
        a.throws(() => close(new App({ port: 0, host: "127.0.0.1", get [key]() { throw new Error("boom"); } })), /boom/, "App " + key);
    a.throws(() => close(TCPServer.connect({ host: "127.0.0.1", get port() { throw new Error("boom"); } }, h)), /boom/, "connect port");
    for (const C of [HTTPServer, HTTPServerAsync]) a.throws(() => close(new C(BOOM)), /boom/, C.name);
    a.throws(() => JWTSign({}, "k", { get alg() { throw new Error("boom"); } }), /boom/, "JWTSign alg");
});

t.test("a throwing port getter releases the host", (a) => {
    const boom = (i) => () => TCPServer.connect({ host: "h".repeat(4096) + i, get port() { throw new Error("boom"); } }, h);
    const fail = (n) => { for (let i = 0; i < n; i++) a.throws(boom(i), /boom/); return memoryUsage().mallocSize; };
    const before = fail(8), after = fail(256);
    a.ok(after - before < 256 * 1024, "grew " + (after - before));
});

t.test("QR version, mask and ecc", (a) => {
    for (const version of [0, 41, 1.5, NaN, 2 ** 32 + 1]) a.throws(() => QREncode("x", { version }), RangeError, "version " + version);
    for (const mask of [-1, 8, 0.5, NaN, 2 ** 32 + 3]) a.throws(() => QREncode("x", { mask }), RangeError, "mask " + mask);
    a.throws(() => QREncode("x", { ecc: "L\0H" }), TypeError, "ecc NUL");
    a.eq(QREncode("x", { version: 40, mask: 7, ecc: "H" }).version, 40);
});

t.test("NUL bytes are refused", (a) => {
    a.throws(() => JWTSign({}, "k", { alg: "HS256\0x" }), TypeError, "alg");
    a.throws(() => new Logger({ level: "info\0x" }), RangeError, "level");
    const log = new Logger({ level: "info" });
    a.throws(() => log.enabled("info\0x"), RangeError, "enabled");
    a.throws(() => log.child({}, { level: "info\\0x" }), RangeError, "child");
    a.throws(() => { log.level = "info\0x"; }, RangeError, "setter");
    a.throws(() => close(new Fetcher({ agent: "a", proxy: "http://127.0.0.1:9\0x" })), TypeError, "proxy");
    a.throws(() => close(new Fetcher({ agent: "a", ca: "/etc/hosts\0x" })), TypeError, "ca");
    const ice = (s) => () => close(new RTCPeerConnection({ iceServers: [s] }));
    a.throws(ice({ urls: "turn:h", username: "u\0x", credential: "c" }), TypeError, "username");
    a.throws(ice({ urls: "turn:h", username: "u", credential: "c\0x" }), TypeError, "credential");
    a.throws(ice({ urls: "stun:h\0x" }), TypeError, "url");
});

await t.run();
