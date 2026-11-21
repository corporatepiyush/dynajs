// covers: dyna:ftp.FtpServer
// test_ftp_server_options_getter_abrupt.js -- rule 18 for the FtpServer option bags: unknown keys (top, limits, meta) are a TypeError,
// a throwing getter or Proxy trap propagates the very same error, strings are never coerced (toString not called), NUL/CR/LF/lone
// surrogates in strings throw, every limit holds at min-1, min, max and max+1, valueOf on a limit propagates its throw, tls needs
// cert/key, require* need tls, passivePorts/passiveAddress validate, onAuth is required, and members refuse a foreign this.
import { suite } from "../lib/kit.js";
import { FtpServer } from "dyna:ftp";

const t = suite("test_ftp_server_options_getter_abrupt");
const H = { host: "127.0.0.1", port: 0, onAuth: () => false };
const mk = (o) => new FtpServer({ ...H, ...o });
const S = new Error("sentinel");
const boom = () => { throw S; };
const same = (a, fn, what) => { let got; try { fn(); } catch (e) { got = e; } a.ok(got === S, what + ": " + String(got)); };
const getter = (o, k) => Object.defineProperty({ ...o }, k, { get: boom, enumerable: true });
const TOP = ["host", "port", "name", "tls", "cert", "key", "requireTls", "requireProtP", "requireSessionReuse", "activeMode", "passivePorts", "passiveAddress", "strictDataPeer", "onAuth", "onCommand", "limits", "meta"];
const LIM = { maxConnections: [1, 100000], maxPerIp: [1, 100000], maxLoginFailures: [1, 100], loginDelayMs: [0, 60000], idleTimeoutMs: [1000, 86400000], dataTimeoutMs: [1000, 3600000], bandwidth: [0, 2 ** 40], lineBytes: [512, 65536], listBytes: [4096, 2 ** 30] };

t.test("constructor shape: non-object, unknown keys, onAuth required", (a) => {
    a.throws(() => new FtpServer(), TypeError);
    a.throws(() => new FtpServer(1), TypeError);
    a.throws(() => mk({ bogus: 1 }), TypeError);
    a.throws(() => mk({ limits: { bogus: 1 } }), TypeError);
    a.throws(() => mk({ meta: { bogus: 1 } }), TypeError);
    a.throws(() => mk({ limits: 5 }), TypeError);
    a.throws(() => new FtpServer({ host: "127.0.0.1" }), TypeError, "onAuth required");
    a.throws(() => mk({ onAuth: 1 }), TypeError);
    a.throws(() => mk({ onCommand: "x" }), TypeError);
    mk({}).dispose();
});

t.test("every getter and Proxy trap propagates the same error", (a) => {
    for (const k of TOP) same(a, () => new FtpServer(getter(H, k)), "getter " + k);
    for (const k of Object.keys(LIM)) same(a, () => mk({ limits: getter({}, k) }), "limits getter " + k);
    same(a, () => mk({ meta: getter({}, "sendfile") }), "meta getter");
    same(a, () => new FtpServer(new Proxy(H, { ownKeys: boom })), "ownKeys trap");
    same(a, () => new FtpServer(new Proxy(H, { get: boom })), "get trap");
    same(a, () => mk({ limits: { maxPerIp: { valueOf: boom } } }), "valueOf on a limit");
    same(a, () => mk({ passivePorts: [{ valueOf: boom }, 2000] }), "valueOf in passivePorts");
});

t.test("strings are never coerced and must be clean", (a) => {
    let called = 0;
    const tricky = { toString() { called++; return "127.0.0.1"; } };
    a.throws(() => mk({ host: tricky }), TypeError);
    a.throws(() => mk({ name: 5 }), TypeError);
    a.eq(called, 0, "toString not called");
    for (const bad of ["a\0b", "a\rb", "a\nb", "a\ud800b"]) {
        a.throws(() => mk({ name: bad }), TypeError, JSON.stringify(bad));
        a.throws(() => mk({ passiveAddress: bad }), TypeError);
    }
    a.throws(() => mk({ passiveAddress: "::1" }), TypeError, "IPv4 only");
    a.throws(() => mk({ passiveAddress: "1.2.3" }), TypeError);
    mk({ passiveAddress: "192.0.2.1", name: "café 😀" }).dispose();
});

t.test("limits at min-1, min, max, max+1; non-integers", (a) => {
    for (const [k, [lo, hi]] of Object.entries(LIM)) {
        a.throws(() => mk({ limits: { [k]: lo - 1 } }), RangeError, k + " min-1");
        mk({ limits: { [k]: lo } }).dispose();
        mk({ limits: { [k]: hi } }).dispose();
        a.throws(() => mk({ limits: { [k]: hi + 1 } }), RangeError, k + " max+1");
        a.throws(() => mk({ limits: { [k]: lo + 0.5 } }), RangeError, k + " fraction");
        a.throws(() => mk({ limits: { [k]: NaN } }), RangeError, k + " NaN");
    }
    a.throws(() => mk({ port: -1 }), RangeError);
    a.throws(() => mk({ port: 65536 }), RangeError);
});

t.test("tls, require*, passivePorts", (a) => {
    a.throws(() => mk({ tls: "starttls" }), RangeError);
    a.throws(() => mk({ tls: "explicit" }), TypeError, "cert/key required");
    a.throws(() => mk({ tls: "implicit", cert: "/nonexistent.pem", key: "/nonexistent.pem" }), TypeError, "unreadable cert");
    for (const k of ["requireTls", "requireProtP", "requireSessionReuse"]) a.throws(() => mk({ [k]: true }), TypeError, k + " without tls");
    mk({ requireTls: false, requireProtP: false, requireSessionReuse: false }).dispose();
    for (const bad of [[1023, 2000], [2000, 1999], [1024, 65536], [1024], [1024, 2000, 3000], "1024-2000", [1024.5, 2000]])
        a.throws(() => mk({ passivePorts: bad }), Error, JSON.stringify(bad));
    mk({ passivePorts: [1024, 1024] }).dispose();
    mk({ passivePorts: [65535, 65535] }).dispose();
});

t.test("members refuse a foreign this; listen twice; closed server", (a) => {
    const s = mk({});
    for (const m of ["listen", "stats"]) a.throws(() => FtpServer.prototype[m].call({}), TypeError, m);
    a.throws(() => Object.getOwnPropertyDescriptor(FtpServer.prototype, "port").get.call({}), TypeError);
    const p = s.listen();
    a.ok(p > 0 && s.port === p);
    a.throws(() => s.listen(), TypeError, "listen twice");
    a.eq(s.stats().connections, 0);
    s.close();
    a.ok(s.closed);
    s.close();
    a.throws(() => s.listen(), TypeError, "listen after close");
});

await t.run();
