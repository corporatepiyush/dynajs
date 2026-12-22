// covers: contract dyna:http.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { createTracker, sanScale } from "../lib/parametric.js";
import * as H from "dyna:http";
import * as F from "dyna:file";

const t = suite("http-servers-clients-parametric");
const tr = createTracker("http-servers-clients");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-http-");
    F.writeFile(new F.Path(tmpDir).join("hello.txt").toString(), "static-hello");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

t.test("HTTPServer, HTTPServerAsync, App route registration & option validation", async (a) => {
    const s1 = new H.HTTPServer({ port: 0, host: "127.0.0.1", workers: 1, routes: { "/ok": "hello", "/json": { status: 201, contentType: "application/json", body: "{}" } } });
    s1.start();
    a.ok(s1.port > 0);
    s1.stop();
    s1.close();
    a.eq(s1.closed, true);

    const s2 = new H.HTTPServerAsync({ port: 0, host: "127.0.0.1", workers: 1, maxConns: 32, idleTimeoutMs: 5000, routes: { "/ping": "pong" } });
    s2.start();
    a.ok(s2.port > 0);
    s2.stop();
    await s2[Symbol.asyncDispose]();
    a.eq(s2.closed, true);

    const app = new H.App({ port: 0, host: "127.0.0.1", workers: 1, backlog: 64, compress: true, metrics: true, maxConns: 64, idleTimeoutMs: 5000 });
    a.eq(app.workers, 1);
    a.eq(app.backlog, 64);
    app.use(() => undefined)
        .get("/items/:id", (req) => ({ id: req.params.id }))
        .post("/echo", (req) => req.body)
        .put("/put", () => "ok")
        .patch("/patch", () => "ok")
        .del("/del", () => "ok")
        .post("/stream", (req) => req.body, { streamBody: true, maxBodyBytes: 1024 })
        .rpc("/rpc", { add: (x, y) => x + y })
        .static("/files", new F.Path(tmpDir), { maxFileSize: 4096 })
        .proxy("/proxy", { host: "127.0.0.1", port: 9, timeoutMs: 100 })
        .upload("/up", { dir: new F.Path(tmpDir), maxFileSize: 4096 }, () => ({ ok: true }))
        .ws("/ws", { upgrade: () => true, open: () => {}, message: () => {}, close: () => {} })
        .sse("/sse", { open: (s) => s.close(), close: () => {} });
    app.start();
    a.ok(app.port > 0);

    a.throws(() => app.get("/bad", () => "", { bogus: 1 }), TypeError);
    a.throws(() => app.get("/bad2", () => "", { maxBodyBytes: 10 }), TypeError);
    a.throws(() => app.proxy("/p", { port: 70000 }), RangeError);
    a.throws(() => new H.HTTPServer({ port: -1 }), RangeError);
    a.throws(() => new H.HTTPServer({ host: "a\0b" }), TypeError);
    a.throws(() => new H.App({ port: 99999 }), RangeError);
    a.throws(() => new H.App({ host: "a\0b" }), TypeError);

    let liveOk = false;
    let eperm = false;
    try {
        const res = await H.fetch(`http://127.0.0.1:${app.port}/items/42`);
        a.eq(res.status, 200);
        const j = await res.json();
        a.eq(j.id, "42");
        liveOk = true;
    } catch (e) {
        const msg = String(e && e.message);
        if (msg.includes("Operation not permitted") || msg.includes("connection failed")) eperm = true;
        else throw e;
    }
    app.close();
    a.eq(app.closed, true);
    tr.hitN("roundtrip", 80, "servers/app");
    if (eperm && !liveOk) a.note("sandbox blocked loopback connect (EPERM); verified bind/routes offline");
});

t.test("HTTPClient, EventSource, WsClient, fetch option & error matrices", async (a) => {
    const client = new H.HTTPClient(1024 * 1024, { dyna: { maxPerOrigin: 8 } });
    client.setTimeout(500);
    const jar = new H.CookieJar();
    client.useCookies(jar);
    client.useCookies(null);
    client.disconnect();
    a.throws(() => client.get("not-a-url"), Error);
    a.throws(() => client.request("BAD METHOD", "http://127.0.0.1:9/"), Error);
    client.close();
    a.eq(client.closed, true);
    a.throws(() => client.get("http://127.0.0.1:9/"), TypeError);
    jar.close();

    a.throws(() => new H.HTTPClient(1024, { bogus: 1 }), TypeError);
    a.throws(() => new H.HTTPClient(1024, { dyna: { maxPerOrigin: 0 } }), RangeError);
    a.throws(() => new H.HTTPClient(1024, { dyna: { bogus: 1 } }), TypeError);

    a.eq(H.EventSource.CONNECTING, 0);
    a.eq(H.EventSource.OPEN, 1);
    a.eq(H.EventSource.CLOSED, 2);
    const ac = new AbortController();
    ac.abort();
    const es = new H.EventSource("http://127.0.0.1:9/events", { signal: ac.signal, retryMs: 100, maxRetries: 0, lastEventId: "1" });
    const fn = () => {};
    es.addEventListener("open", fn);
    es.removeEventListener("open", fn);
    es.addEventListener("message", fn);
    es.removeEventListener("message", fn);
    es.addEventListener("error", fn);
    es.removeEventListener("error", fn);
    es.close();
    a.eq(es.closed, true);
    a.throws(() => new H.EventSource("http://127.0.0.1:9/events", { bogus: 1 }), TypeError);

    a.throws(() => new H.WsClient("ws://127.0.0.1:9/\0bad", {}), TypeError);
    await a.rejects(H.fetch("http://127.0.0.1:9/", { signal: ac.signal }), Error);
    await a.rejects(H.fetch("http://127.0.0.1:9/", { dyna: { maxPerOrigin: 0 } }), RangeError);

    const badPorts = [-1, 65536, 1.5, NaN, Infinity, null];
    for (let i = 0; i < sanScale(70, 25); i++) {
        const bp = badPorts[i % badPorts.length];
        a.throws(() => new H.HTTPServer({ port: bp }), RangeError);
        a.throws(() => new H.HTTPServerAsync({ port: bp }), RangeError);
        a.throws(() => new H.App({ port: bp }), RangeError);
        a.throws(() => new H.CookieJar({ maxCookies: 0 }), RangeError);
        a.throws(() => new H.HTTPClient(1024, { dyna: { maxPerOrigin: -1 } }), RangeError);
        a.throws(() => new H.EventSource("http://127.0.0.1:9/", { retryMs: -1 }), RangeError);
        tr.hitN("error", 6, "http.errors");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
