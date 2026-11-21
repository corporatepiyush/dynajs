// covers: dyna:imap.ImapClient
// test_imap_imap_client_options_getter_abrupt.js -- rule 18 for every ImapClient option bag and method argument: unknown keys are a
// TypeError, a throwing getter / valueOf / Proxy trap propagates the very same error, strings are never coerced
// (toString is not called), NUL/CR/LF in option strings throw, and numeric limits hold at 0, min, max and max+1.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";

const t = suite("test_imap_imap_client_options_getter_abrupt");
const H = { host: "127.0.0.1", tls: "none" };
const mk = (o) => new ImapClient({ ...H, ...o });
const C = () => mk({ port: 1 });
const S = new Error("sentinel");
const boom = () => { throw S; };
const same = (a, fn, what) => { let got; try { fn(); } catch (e) { got = e; } a.ok(got === S, what + ": " + String(got)); };
const getter = (o, k) => Object.defineProperty({ ...o }, k, { get: boom, enumerable: true });

const CTOR = ["host", "port", "tls", "ca", "servername", "user", "pass", "token", "authzid", "mechanisms", "insecureAuth", "enable", "clientId", "connectTimeoutMs", "commandTimeoutMs", "idleRefreshMs", "scramMaxIterations", "limits", "meta"];

t.test("constructor: unknown keys, non-object, every getter propagates", (a) => {
    a.throws(() => mk({ bogus: 1 }), TypeError);
    a.throws(() => mk({ idleRefreshMs: 1 }), RangeError, "idleRefreshMs 1000..1740000");
    a.throws(() => new ImapClient(), TypeError);
    a.throws(() => new ImapClient("h"), TypeError);
    a.throws(() => new ImapClient({ tls: "none" }), TypeError, "host required");
    for (const k of CTOR) same(a, () => new ImapClient(getter({ host: "h", tls: "none" }, k)), "getter " + k);
    for (const k of ["lineBytes", "literalBytes", "responseBytes", "depth", "items"]) same(a, () => mk({ limits: getter({}, k) }), "limits." + k);
    for (const k of ["pipelining", "condstore", "literalPlus", "binary", "nulInLiterals"]) same(a, () => mk({ meta: getter({}, k) }), "meta." + k);
    same(a, () => mk({ clientId: getter({}, "name") }), "clientId getter");
    same(a, () => mk({ port: { valueOf: boom } }), "port valueOf");
    same(a, () => mk({ limits: { depth: { valueOf: boom } } }), "depth valueOf");
    same(a, () => mk({ meta: new Proxy({}, { ownKeys: boom }) }), "meta ownKeys");
    same(a, () => new ImapClient(new Proxy({ host: "h" }, { ownKeys: boom })), "options ownKeys");
    same(a, () => mk({ user: "u", pass: "p", mechanisms: new Proxy(["PLAIN"], { get(t, k) { if (k === "0") boom(); return Reflect.get(t, k); } }) }), "mechanisms[0]");
    a.throws(() => mk({ limits: { bogus: 1 } }), TypeError);
    a.throws(() => mk({ meta: { bogus: 1 } }), TypeError);
    a.throws(() => mk({ limits: 5 }), TypeError);
});

t.test("strings: never coerced; NUL, CR, LF and lone surrogates rejected", (a) => {
    let called = 0;
    a.throws(() => new ImapClient({ host: { toString() { called++; return "h"; } }, tls: "none" }), TypeError);
    a.eq(called, 0, "toString not called");
    for (const k of ["host", "ca", "servername", "user", "pass", "token", "authzid"]) {
        for (const bad of ["a\0b", "a\rb", "a\nb", "a\ud800b"]) {
            const o = { host: "h", tls: "none", user: "u", pass: "p", [k]: bad };
            a.throws(() => new ImapClient(o), TypeError, k + " " + JSON.stringify(bad));
        }
    }
    a.throws(() => mk({ tls: "opportunistic" }), RangeError);
    a.throws(() => mk({ mechanisms: [] }), RangeError);
    a.throws(() => mk({ mechanisms: ["CRAM-MD5"] }), RangeError);
    a.throws(() => mk({ mechanisms: [1] }), TypeError);
    a.ok(mk({ enable: ["QRESYNC"] }), "QRESYNC accepted");
    a.throws(() => mk({ enable: ["QRESYNC=1"] }), RangeError, "unknown ENABLE name");
    a.throws(() => mk({ user: "u" }), TypeError, "user needs pass or token");
    a.throws(() => mk({ pass: "p" }), TypeError, "pass needs user");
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
    edge("lineBytes", 1024, 16777216, "limits");
    edge("literalBytes", 0, 4294967296, "limits");
    edge("responseBytes", 4096, 8589934592, "limits");
    edge("depth", 1, 1024, "limits");
    edge("items", 16, 100000000, "limits");
    a.throws(() => mk({ port: 0 }), RangeError, "port 0");
});

t.test("clientId: 30 fields, 30-octet keys, 1024-octet values (RFC 2971)", (a) => {
    const f = (n) => Object.fromEntries(Array.from({ length: n }, (_, i) => ["k" + i, "v"]));
    mk({ clientId: f(30) }).dispose();
    a.throws(() => mk({ clientId: f(31) }), RangeError);
    mk({ clientId: { ["k".repeat(30)]: "v" } }).dispose();
    a.throws(() => mk({ clientId: { ["k".repeat(31)]: "v" } }), RangeError);
    mk({ clientId: { k: "v".repeat(1024) } }).dispose();
    a.throws(() => mk({ clientId: { k: "v".repeat(1025) } }), RangeError);
    a.throws(() => mk({ clientId: { k: 1 } }), TypeError);
    a.throws(() => mk({ clientId: { k: "a\0" } }), RangeError);
    a.throws(() => mk({ clientId: { k: "a\r\nA1 LOGOUT" } }), RangeError, "CR/LF in a clientId value");
    a.throws(() => mk({ clientId: ["x"] }), TypeError);
});

t.test("method option bags: unknown keys and throwing getters", (a) => {
    const c = C();
    const bags = [
        ["list", (o) => c.list("", "*", o)], ["select", (o) => c.select("INBOX", o)], ["create", (o) => c.create("x", o)],
        ["search", (o) => c.search({ all: true }, o)], ["store", (o) => c.store(1, "add", [], o)], ["copy", (o) => c.copy(1, "x", o)],
        ["move", (o) => c.move(1, "x", o)], ["append", (o) => c.append("x", "m", o)], ["fetch", (o) => c.fetch(1, { flags: true, ...o })],
    ];
    const keys = { list: "subscribed", select: "readOnly", create: "specialUse", search: "uid", store: "silent", copy: "uid", move: "uid", append: "flags", fetch: "envelope" };
    for (const [n, f] of bags) {
        a.throws(() => f({ bogus: 1 }), TypeError, n + " unknown key");
        same(a, () => f(getter({}, keys[n])), n + " getter");
    }
    a.throws(() => c.fetch(1, { sections: [{ section: "", bogus: 1 }] }), TypeError, "section object unknown key");
    same(a, () => c.fetch(1, { sections: [getter({ section: "" }, "partial")] }), "section partial getter");
    same(a, () => c.search({ get all() { boom(); } }), "search key getter");
    same(a, () => c.search({ since: { valueOf: boom } }), "search date valueOf");
    same(a, () => c.fetch([1, { valueOf: boom }], { flags: true }), "seq element valueOf");
    same(a, () => c.store(1, "add", new Proxy(["\\Seen"], { get(t, k) { if (k === "length") boom(); return Reflect.get(t, k); } })), "flags length");
    c.dispose();
});

t.test("argument edges: sequence sets, flags, sections, partial, search, status items", (a) => {
    const c = C();
    const ok = (f, what) => { try { const r = f(); if (r && r.catch) r.catch(() => {}); if (r && r.next) r.next().catch(() => {}); a.ok(true); } catch (e) { a.ok(false, what + ": " + e); } };
    for (const bad of [0, -1, 1.5, NaN, 4294967296, [], "1:", "a", "1,,2", "0", "4294967296"]) a.throws(() => c.fetch(bad, { flags: true }), Error, "seq " + JSON.stringify(bad));
    for (const good of [1, 4294967295, "1:*", "*", "1,3:5", [5, 1, 1, 3], new Uint32Array([2, 4])]) ok(() => c.fetch(good, { flags: true }), "seq " + String(good));
    ok(() => c.store(1, "add", Array(1024).fill("kw")), "1024 flags");
    a.throws(() => c.store(1, "add", Array(1025).fill("kw")), RangeError);
    a.throws(() => c.store(1, "toggle", []), TypeError);
    for (const f of ["", "\\", "a b", "a\0", "a]", "(", "é"]) a.throws(() => c.store(1, "add", [f]), TypeError, "flag " + JSON.stringify(f));
    ok(() => c.fetch(1, { sections: Array(64).fill("TEXT") }), "64 sections");
    a.throws(() => c.fetch(1, { sections: Array(65).fill("TEXT") }), TypeError);
    for (const s of ["BOGUS", "1.", "0", "1.MIMEX", "HEADER.FIELDS ()", "HEADER.FIELDS (A B", "HEADER.FIELDS (A\r\nB)"]) a.throws(() => c.fetch(1, { sections: [s] }), TypeError, "section " + JSON.stringify(s));
    for (const s of ["", "1", "1.2.3", "HEADER", "TEXT", "1.MIME", "2.HEADER", "HEADER.FIELDS (DATE FROM)", "HEADER.FIELDS.NOT (X-A)"]) ok(() => c.fetch(1, { sections: [s] }), "section " + s);
    a.throws(() => c.fetch(1, { sections: [{ section: "TEXT", binary: true }] }), TypeError, "BINARY takes part numbers only");
    for (const p of [[-1, 1], [0, 0], [0.5, 1], [0], [0, 1, 2]]) a.throws(() => c.fetch(1, { sections: [{ section: "", partial: p }] }), Error, "partial " + JSON.stringify(p));
    ok(() => c.fetch(1, { sections: [{ section: "", partial: [4294967295, 9007199254740991] }] }), "partial max");
    a.throws(() => c.fetch(1, { sections: [{ section: "", partial: [4294967296, 1] }] }), RangeError, "partial origin max+1 (32-bit reply origin)");
    a.throws(() => c.fetch(1, { sections: [{ section: "", partial: [0, 9007199254740992] }] }), RangeError, "partial count max+1");
    a.throws(() => c.search({ larger: 4294967296 }), RangeError);
    ok(() => c.search({ larger: 4294967295 }), "larger max");
    a.throws(() => c.search({ modseq: -1n }), RangeError);
    a.throws(() => c.search({ since: new Date(NaN) }), RangeError);
    a.throws(() => c.search({ and: [] }), RangeError);
    a.throws(() => c.search({ or: [{ all: true }] }), RangeError);
    a.throws(() => c.search({ all: false }), TypeError);
    a.throws(() => c.search({ value: "x" }), TypeError, "value without header");
    a.throws(() => c.search({ all: true }, { charset: "latin1" }), RangeError);
    a.throws(() => c.status("INBOX", []), RangeError);
    a.throws(() => c.status("INBOX", Array(17).fill("messages")), RangeError);
    a.throws(() => c.status("INBOX", ["bogus"]), RangeError);
    a.throws(() => c.create("x", { specialUse: "\\Bogus" }), RangeError);
    a.throws(() => c.append("x", 5), TypeError);
    a.throws(() => c.append("x", "m", { date: new Date(NaN) }), RangeError);
    a.throws(() => c.select("a".repeat(65536)), TypeError, "mailbox over 65535 octets");
    ok(() => c.select("a".repeat(65535)), "mailbox 65535");
    a.throws(() => c.select(5), TypeError);
    c.dispose();
});

await t.run();
