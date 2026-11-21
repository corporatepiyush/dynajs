// The Fetcher engine runs user JS (url, headers option, response headers, HTTPClient prototype) while it holds its state.
import { suite } from "../lib/kit.js";
import { Fetcher } from "dyna:scrape";
import { HTTPClient } from "dyna:http";

const t = suite("scrape-fetcher-get-reentrant");
const URL = "http://192.0.2.1:1/";
const settle = async (fn) => { try { const r = await fn(); return "status " + r.status; } catch (e) { return e.message; } };
const reply = (headers) => ({ status: 200, headers: headers || {}, body: new Uint8Array(0), url: URL, close() {} });
const mock = (onSend, headers) => {
    const sent = [];
    const send = (u, h) => { if (!u.endsWith("/robots.txt")) { sent.push(h); if (onSend) onSend(); } return Promise.resolve(reply(headers)); };
    return { sent, request: (m, u, b, h) => send(u, h), getStream: (u, h) => send(u, h), get: (u, h) => send(u, h) };
};
const make = (client, headers) => new Fetcher({ agent: "dyn-agent/1", allowPrivateHosts: true, robots: false, client, headers });

const viaPrototype = async (c, fn) => {
    const orig = HTTPClient.prototype.getStream;
    HTTPClient.prototype.getStream = function (u, h) { return c.getStream(u, h); };
    try { return await fn(); } finally { HTTPClient.prototype.getStream = orig; }
};

for (const m of ["get", "getStream"]) {
    const run = (c, fn) => m === "get" ? settle(fn) : viaPrototype(c, () => settle(fn));
    t.test(m + ": a url whose toString closes the fetcher rejects as closed", async (a) => {
        const c = mock();
        const fe = make(c);
        a.match(await run(c, () => fe[m]({ toString() { fe.close(); return URL; } })), /closed/);
        a.eq(c.sent.length, 0);
    });

    t.test(m + ": a headers getter that closes the fetcher stops the request", async (a) => {
        const c = mock();
        let fe;
        fe = make(c, { get "X-A"() { fe.close(); return "1"; } });
        a.match(await run(c, () => fe[m](URL)), /closed/);
        a.eq(c.sent.length, 0);
    });

    t.test(m + ": a header value whose toString closes the fetcher stops the request", async (a) => {
        const c = mock();
        let fe;
        fe = make(c, { "X-A": { toString() { fe.close(); return "1"; } } });
        a.match(await run(c, () => fe[m](URL)), /closed/);
        a.eq(c.sent.length, 0);
    });

    for (let nth = 1; nth <= 6; nth++) {
        t.test(m + ": closing the fetcher during response header read " + nth + " settles", async (a) => {
            let fe, reads = 0;
            const headers = new Proxy({}, { ownKeys() { if (++reads === nth) fe.close(); return []; } });
            const c = mock(null, headers);
            fe = make(c);
            const r = await run(c, () => fe[m](URL));
            a.ok(reads > 0, "response headers were read");
            if (m === "getStream" && nth <= 2) a.match(r, nth === 1 ? /closed/ : /closed while getStream/);
            else a.match(r, /closed|^status 200$/);
        });
    }
}

for (const where of ["instance", "prototype"]) {
    t.test("getStream: a _sclient accessor on the " + where + " that closes the fetcher stops at once", async (a) => {
        const fe = new Fetcher({ agent: "t", robots: false });
        const target = where === "instance" ? fe : Fetcher.prototype;
        let hits = 0;
        Object.defineProperty(target, "_sclient", { __proto__: null, configurable: true, get() { hits++; fe.close(); return "not a client"; } });
        try { a.match(await settle(() => fe.getStream(URL)), /closed while getStream/); }
        finally { if (target !== fe) delete target._sclient; }
        a.ok(hits > 0, "the accessor ran");
    });
}

t.test("getStream: HTTPClient.prototype.setTimeout that closes the fetcher stops at once", async (a) => {
    const orig = HTTPClient.prototype.setTimeout;
    const fe = new Fetcher({ agent: "t", robots: false });
    HTTPClient.prototype.setTimeout = function (n) { fe.close(); return orig.call(this, n); };
    try { a.match(await settle(() => fe.getStream(URL)), /closed while getStream/); }
    finally { HTTPClient.prototype.setTimeout = orig; }
});

t.test("getStream: an HTTPClient.prototype.onConnect setter that closes the fetcher stops at once", async (a) => {
    const had = Object.getOwnPropertyDescriptor(HTTPClient.prototype, "onConnect");
    const fe = new Fetcher({ agent: "t", robots: false });
    Object.defineProperty(HTTPClient.prototype, "onConnect", { configurable: true, set() { fe.close(); } });
    try { a.match(await settle(() => fe.getStream(URL)), /closed while getStream/); }
    finally { if (had) Object.defineProperty(HTTPClient.prototype, "onConnect", had); else delete HTTPClient.prototype.onConnect; }
});

await t.run();
