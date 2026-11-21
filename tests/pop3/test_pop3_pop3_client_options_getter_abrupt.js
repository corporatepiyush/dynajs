// covers: dyna:pop3.Pop3Client
// test_pop3_pop3_client_options_getter_abrupt.js -- rule 18 for every Pop3Client option bag and method argument: unknown keys are a TypeError,
// a throwing getter / valueOf / Proxy trap propagates the very same error, strings are never coerced (toString not called), message
// numbers are never coerced (valueOf not called), NUL/CR/LF/lone surrogates in option strings throw, and numeric limits hold at 0, min,
// max and max+1; every prototype member refuses a foreign this.
import { suite } from "../lib/kit.js";
import { Pop3Client } from "dyna:pop3";

const t = suite("test_pop3_pop3_client_options_getter_abrupt");
const H = { host: "127.0.0.1", tls: "none", user: "u", pass: "p" };
const mk = (o) => new Pop3Client({ ...H, ...o });
const C = () => mk({ port: 1 });
const S = new Error("sentinel");
const boom = () => { throw S; };
const same = (a, fn, what) => { let got; try { fn(); } catch (e) { got = e; } a.ok(got === S, what + ": " + String(got)); };
const getter = (o, k) => Object.defineProperty({ ...o }, k, { get: boom, enumerable: true });

const CTOR = ["host", "port", "tls", "ca", "servername", "user", "pass", "token", "authzid", "mechanisms", "insecureAuth", "connectTimeoutMs", "commandTimeoutMs", "scramMaxIterations", "limits", "meta"];

t.test("constructor: unknown keys, non-object, credentials required, every getter propagates", (a) => {
    a.throws(() => mk({ bogus: 1 }), TypeError);
    a.throws(() => mk({ enable: [] }), TypeError, "IMAP-only option is unknown");
    a.throws(() => new Pop3Client(), TypeError);
    a.throws(() => new Pop3Client("h"), TypeError);
    a.throws(() => new Pop3Client({ tls: "none", user: "u", pass: "p" }), TypeError, "host required");
    a.throws(() => new Pop3Client({ host: "h", tls: "none" }), TypeError, "user required");
    a.throws(() => mk({ pass: undefined }), TypeError, "user needs pass or token");
    a.throws(() => mk({ user: undefined }), TypeError, "pass needs user");
    mk({ pass: undefined, token: "t" }).dispose();
    for (const k of CTOR) same(a, () => new Pop3Client(getter(H, k)), "getter " + k);
    for (const k of ["lineBytes", "messageBytes"]) same(a, () => mk({ limits: getter({}, k) }), "limits." + k);
    for (const k of ["pipelining", "utf8"]) same(a, () => mk({ meta: getter({}, k) }), "meta." + k);
    same(a, () => mk({ port: { valueOf: boom } }), "port valueOf");
    same(a, () => mk({ limits: { messageBytes: { valueOf: boom } } }), "messageBytes valueOf");
    same(a, () => mk({ meta: { utf8: { valueOf: boom } } }) && boom(), "meta.utf8 is ToBoolean (no valueOf), then sentinel");
    same(a, () => mk({ meta: new Proxy({}, { ownKeys: boom }) }), "meta ownKeys");
    same(a, () => mk({ limits: new Proxy({}, { get: boom }) }), "limits get");
    same(a, () => new Pop3Client(new Proxy(H, { ownKeys: boom })), "options ownKeys");
    same(a, () => new Pop3Client(new Proxy(H, { get(t, k) { if (k === "pass") boom(); return Reflect.get(t, k); } })), "options get pass");
    same(a, () => mk({ mechanisms: new Proxy(["PLAIN"], { get(t, k) { if (k === "0") boom(); return Reflect.get(t, k); } }) }), "mechanisms[0]");
    same(a, () => mk({ mechanisms: new Proxy(["PLAIN"], { get(t, k) { if (k === "length") boom(); return Reflect.get(t, k); } }) }), "mechanisms.length");
    a.throws(() => mk({ limits: { bogus: 1 } }), TypeError);
    a.throws(() => mk({ meta: { bogus: 1 } }), TypeError);
    a.throws(() => mk({ limits: 5 }), TypeError);
    a.throws(() => mk({ meta: "x" }), TypeError);
});

t.test("strings: never coerced; NUL, CR, LF and lone surrogates rejected; enumerations", (a) => {
    let called = 0;
    a.throws(() => mk({ host: { toString() { called++; return "h"; } } }), TypeError);
    a.throws(() => mk({ pass: { toString() { called++; return "p"; } } }), TypeError);
    a.eq(called, 0, "toString not called");
    for (const k of ["host", "ca", "servername", "user", "pass", "token", "authzid", "tls"]) {
        for (const bad of ["a\0b", "a\rb", "a\nb", "a\ud800b", "\udc00"]) a.throws(() => mk({ [k]: bad }), TypeError, k + " " + JSON.stringify(bad));
    }
    a.throws(() => mk({ tls: "opportunistic" }), RangeError);
    a.throws(() => mk({ mechanisms: [] }), RangeError);
    a.throws(() => mk({ mechanisms: ["CRAM-MD5"] }), RangeError);
    a.throws(() => mk({ mechanisms: ["apop"] }), RangeError, "case-sensitive names");
    a.throws(() => mk({ mechanisms: [1] }), TypeError);
    a.throws(() => mk({ mechanisms: "USER" }), TypeError);
    mk({ mechanisms: ["APOP"] }).dispose();
    mk({ user: "jörg", pass: "päss" }).dispose();
});

t.test("numeric edges: 0, min, max, max+1, fractions, NaN", (a) => {
    const edge = (k, lo, hi, nest) => {
        const o = (v) => nest ? { [nest]: { [k]: v } } : { [k]: v };
        a.throws(() => mk(o(lo - 1)), RangeError, k + " " + (lo - 1));
        mk(o(lo)).dispose();
        mk(o(hi)).dispose();
        a.throws(() => mk(o(hi + 1)), RangeError, k + " " + (hi + 1));
        a.throws(() => mk(o(lo + 0.5)), RangeError, k + " fraction");
        a.throws(() => mk(o(NaN)), RangeError, k + " NaN");
    };
    edge("port", 1, 65535);
    edge("connectTimeoutMs", 1, 3600000);
    edge("commandTimeoutMs", 1, 3600000);
    edge("scramMaxIterations", 4096, 1000000);
    edge("lineBytes", 512, 16777216, "limits");
    edge("messageBytes", 1024, 2147483647, "limits");
    a.throws(() => mk({ port: 0 }), RangeError, "port 0");
    a.throws(() => mk({ limits: { messageBytes: 0 } }), RangeError, "messageBytes 0 never means unlimited");
});

t.test("message numbers and TOP lines: numbers only (no valueOf), 1..2^32-1, lines 0..2^32-1", (a) => {
    const c = C();
    let called = 0;
    const v = { valueOf() { called++; return 1; } };
    for (const m of ["retr", "dele", "list", "uidl"]) {
        a.throws(() => c[m](v), TypeError, m + " object");
        a.throws(() => c[m]("1"), TypeError, m + " string");
        a.throws(() => c[m](1n), TypeError, m + " bigint");
        for (const bad of [0, -1, 1.5, NaN, Infinity, 4294967296]) a.throws(() => c[m](bad), RangeError, m + " " + bad);
        c[m](4294967295).catch(() => {});
        c[m](1).catch(() => {});
    }
    a.throws(() => c.retr(), TypeError, "retr needs msg");
    a.throws(() => c.top(1), TypeError, "top needs lines");
    a.throws(() => c.top(1, -1), RangeError);
    a.throws(() => c.top(1, 4294967296), RangeError);
    a.throws(() => c.top(0, 0), RangeError);
    c.top(1, 0).catch(() => {});
    c.top(4294967295, 4294967295).catch(() => {});
    c.list(undefined).catch(() => {});
    a.eq(called, 0, "valueOf never called");
    c.dispose();
});

t.test("foreign this and disposed client for every prototype member", async (a) => {
    const P = Pop3Client.prototype;
    for (const k of ["connect", "stat", "list", "uidl", "retr", "top", "dele", "noop", "rset", "stats", "dispose"]) a.throws(() => P[k].call({}, 1, 1), TypeError, k);
    for (const k of ["closed", "capabilities"]) a.throws(() => Object.getOwnPropertyDescriptor(P, k).get.call({}), TypeError, k);
    const c = C();
    c.dispose();
    a.eq(c.closed, true);
    a.throws(() => c.stat(), TypeError, "disposed client");
    c.dispose();
    await c.close();
    await c[Symbol.asyncDispose]();
});

await t.run();
