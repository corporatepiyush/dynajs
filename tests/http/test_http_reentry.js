// timeout: 600
// covers: contract dyna:http.HTTPClient dyna:http.App dyna:http.WsClient dyna:http.HTTPServer -- reentrancy sweep
// against loopback peers (tests/lib/check_reentry.js): options getters, header records, callbacks, handler
// results and accessors close, abort, mutate or detach mid-call.
import { reentry } from "../lib/check_reentry.js";
import { App, HTTPClient, WsClient, CookieJar, HTTPServer, HTTPServerAsync, fetch, AbortController } from "dyna:http";
import * as file from "dyna:file";
import * as sys from "dyna:sys";

const quiet = (fn) => { try { const r = fn(); if (r && typeof r.then === "function") r.then(undefined, () => {}); } catch (e) {} };
const bytes = (s) => new TextEncoder().encode(s);
const BODY = () => bytes("hello body ".repeat(8));
const DIR = (sys.getEnv("TMPDIR") || ".").replace(/\/+$/, "") + "/reentry-http-" + sys.pid();
file.makeDir(DIR, { recursive: true });
file.writeFile(DIR + "/a.txt", "static file\n");

const peer = new App({ port: 0 });
peer.get("/", () => ({ status: 200, headers: { "set-cookie": "a=1", "x-b": "2" }, body: "ok" }));
peer.post("/", (req) => req.body);
peer.put("/", (req) => req.body);
peer.get("/redir", () => ({ status: 302, headers: { location: "/", "set-cookie": "r=1" }, body: "" }));
peer.start();
const URL = () => "http://127.0.0.1:" + peer.port + "/";

const client = (h, setup) => {
    const c = new HTTPClient();
    const jar = new CookieJar();
    c.useCookies(jar);
    c.onConnect = h.w("onConnect", () => true);
    return { c, jar, actions: {
        disconnect: () => c.disconnect(), timeout: () => c.setTimeout(1), nojar: () => c.useCookies(null),
        jarclose: () => jar.close(), again: () => c.get(URL()),
    }, close: () => c.close() };
};
const fetchInit = (h, ac, jar) => ({
    method: "POST", headers: { "x-a": "1", "content-type": "text/plain" }, body: "hello", redirect: "follow", timeout: 1000,
    onConnect: () => true, signal: ac.signal, cookieJar: jar, dyna: {}, mode: "cors", cache: "default",
    credentials: "same-origin", keepalive: false, priority: "auto", referrer: "", referrerPolicy: "", integrity: "",
});

const serve = (h, configure, drive) => {
    const app = new App({ port: 0 });
    const c = new HTTPClient();
    return {
        run() { configure(app); app.start(); return drive(app, c, "http://127.0.0.1:" + app.port); },
        close: () => app.close(),
        actions: {
            addroute: () => app.get("/late/" + Math.random(), () => "late"),
            clientclose: () => c.close(),
        },
        cleanup: () => { quiet(() => c.close()); quiet(() => app.close()); },
    };
};

await reentry("test_http_reentry", {
    "fetch: every init field": async (h) => {
        const ac = new AbortController(), jar = new CookieJar();
        return {
            run: () => fetch(h.str("url", URL()), h.w("init", fetchInit(h, ac, jar))).then((r) => r.text()),
            actions: { abort: () => ac.abort(), jarclose: () => jar.close() },
            expect: ["url", "init.method", "init.headers", "init.headers.x-a", "init.body", "init.signal"],
        };
    },
    "fetch: header pairs, byte body, redirect": async (h) => {
        const ac = new AbortController(), jar = new CookieJar();
        const body = h.buf(BODY());
        return {
            run: () => fetch(URL(), h.w("init", { method: "PUT", headers: [["x-a", "1"], ["x-b", "2"]], body, signal: ac.signal, cookieJar: jar }))
                .then((r) => r.bytes()).then(() => fetch(URL() + "redir", h.w("redir", { cookieJar: jar, redirect: "follow" }))).then((r) => r.text()),
            actions: { abort: () => ac.abort(), jarclose: () => jar.close() },
            expect: ["init.headers[]", "init.body"],
        };
    },
    "fetch: response promise sees a then on Object.prototype": async (h) => ({
        run: () => { h.armThen(); return fetch(URL(), { headers: { a: "b" } }).then((r) => r.text()); },
        actions: {},
    }),
    "HTTPClient.get: url, headers record, onConnect": async (h) => {
        const k = client(h);
        h.slot("onConnect slot", k.c, "onConnect");
        return {
            run: () => k.c.get(h.str("url", URL()), h.w("headers", { "x-a": "1", "x-b": "2" })).then(() => k.c.get(URL())),
            close: k.close, actions: k.actions, expect: ["headers.x-a", "onConnect"],
        };
    },
    "HTTPClient.post: byte body, headers": async (h) => {
        const k = client(h);
        const body = h.buf(BODY());
        return {
            run: () => k.c.post(h.str("url", URL()), body, h.w("headers", { "x-a": "1", "x-b": "2" })),
            close: k.close, actions: k.actions, expect: ["headers.x-a", "onConnect"],
        };
    },
    "HTTPClient.request: method, url, body, headers": async (h) => {
        const k = client(h);
        const body = h.buf(BODY());
        return {
            run: () => k.c.request(h.str("method", "PUT"), h.str("url", URL()), body, h.w("headers", { "x-a": h.str("hv", "1") })),
            close: k.close, actions: k.actions, expect: ["method", "url", "hv"],
        };
    },
    "HTTPClient.getStream: headers, then read": async (h) => {
        const k = client(h);
        return {
            run: async () => {
                const s = await k.c.getStream(URL(), h.w("headers", { "x-a": "1" }));
                h.hit("after-headers");
                const buf = new Uint8Array(1);
                while ((await s.read(buf)) > 0) h.hit("after-read");
                s.close();
            },
            close: k.close, actions: k.actions, expect: ["headers.x-a", "after-headers", "after-read"],
        };
    },
    "App handler result and middleware": async (h) => serve(h, (app) => {
        app.use(h.w("mw", () => undefined));
        app.get("/x", () => h.w("ret", { status: 201, headers: { "x-a": "1", "x-b": "2" }, body: "hi" }));
        app.get("/p", () => Promise.resolve(h.w("pret", { status: 200, headers: { "x-a": "1" }, body: bytes("yo") })));
        app.get("/s", () => h.str("sret", "plain"));
        app.post("/e", (req) => { h.hit("handler"); return req.body; });
    }, async (app, c, u) => {
        await c.get(u + "/x"); await c.get(u + "/p"); await c.get(u + "/s"); await c.post(u + "/e", "abc");
    }),
    "App handler result behind a then on Object.prototype": async (h) => serve(h, (app) => {
        app.get("/x", () => ({ status: 200, body: "hi" }));
    }, async (app, c, u) => { h.armThen(); await c.get(u + "/x"); }),
    "App route registration options": async (h) => serve(h, (app) => {
        app.rpc("/rpc", h.w("rpc", { add: (a, b) => a + b, echo: (x) => x }));
        app.static("/st", new file.Path(DIR), h.w("static", { maxFileSize: 1 << 20, allow: [".txt"] }));
        app.proxy("/px", h.w("proxy", { host: "127.0.0.1", port: peer.port }));
        app.upload("/up", h.w("upload", { dir: new file.Path(DIR), maxFileSize: 4096, allow: ["text/plain"] }), h.w("uphandler", () => ({ ok: 1 })));
        app.ws("/w", h.w("ws", { upgrade: () => true, open: () => {}, message: () => {}, close: () => {} }));
        app.sse("/ev", h.w("sse", { open: () => {}, close: () => {} }));
    }, async (app, c, u) => {
        await c.get(u + "/st/a.txt");
        await c.get(u + "/px/");
        await c.post(u + "/up", "text", { "content-type": "text/plain" });
        await c.post(u + "/rpc", '{"jsonrpc":"2.0","id":1,"method":"add","params":[1,2]}', { "content-type": "application/json" });
    }),
    "App rpc method result": async (h) => serve(h, (app) => {
        app.rpc("/rpc", { obj: () => h.w("result", { a: 1, b: [1, 2], c: { d: 3 } }), str: () => h.str("rs", "x") });
    }, async (app, c, u) => {
        for (const m of ["obj", "str"]) await c.post(u + "/rpc", '{"jsonrpc":"2.0","id":1,"method":"' + m + '"}', { "content-type": "application/json" });
    }),
    "App constructor options": async (h) => {
        let app = null;
        return {
            run: () => {
                app = new App(h.w("opts", { port: 0, host: "127.0.0.1", idleTimeoutMs: 1000, maxConns: 8, compress: true, metrics: true, backlog: 8, workers: 1 }));
                app.get("/", () => "ok");
                app.start();
            },
            close: () => app && app.close(),
            expect: ["opts.port", "opts.workers"],
        };
    },
    "HTTPServer and HTTPServerAsync options": async (h) => {
        const made = [];
        return {
            run: () => {
                for (const [S, tag] of [[HTTPServer, "sync"], [HTTPServerAsync, "async"]]) {
                    const opts = { port: 0, host: "127.0.0.1", backlog: 8, routes: { "/": { status: 200, contentType: "text/plain", body: "x" }, "/s": "y" } };
                    if (S === HTTPServer) opts.requestTimeoutMs = 500; else { opts.idleTimeoutMs = 500; opts.maxConns = 8; }
                    const s = new S(h.w(tag, opts));
                    made.push(s);
                }
                for (const s of made) { s.start(); h.hit("started"); s.stop(); }
            },
            close: () => { for (const s of made) quiet(() => s.close()); },
            expect: ["sync.port", "async.routes./.body", "started"],
        };
    },
    "websocket: server and client callbacks": async (h) => {
        const app = new App({ port: 0 });
        let ws = null, server = null, done;
        const finished = new Promise((r) => { done = r; });
        const data = h.buf(BODY());
        let fallback;
        return {
            run: () => {
                fallback = setTimeout(done, 300);
                app.ws("/w", h.w("server", {
                    upgrade: () => true,
                    open: (s) => { server = s; s.send(data); h.hit("after-server-send"); s.send(h.str("send-str", "text")); },
                    message: (s, d) => { s.send(d); h.hit("after-echo"); s.close(); h.hit("after-server-close"); },
                    close: () => {},
                }));
                app.start();
                let got = 0;
                ws = new WsClient("ws://127.0.0.1:" + app.port + "/w", h.w("client", {
                    open: (w) => { w.send(data.byteLength ? data : "detached"); h.hit("after-client-send"); },
                    message: () => { got++; },
                    close: () => done(),
                }));
                h.hit("constructed");
                return finished;
            },
            close: () => { if (ws) ws.close(); done(); },
            actions: {
                appclose: () => { app.close(); setTimeout(done, 50); },
                serverclose: () => { if (server) server.close(); setTimeout(done, 50); },
                send: () => { if (ws) ws.send("again"); if (server) server.send("again"); },
            },
            cleanup: () => { clearTimeout(fallback); quiet(() => ws && ws.close()); quiet(() => app.close()); },
            expect: ["server.open", "client.message", "after-echo"],
        };
    },
    "sse: stream send and close": async (h) => {
        const app = new App({ port: 0 });
        const c = new HTTPClient();
        let stream = null;
        return {
            run: async () => {
                app.sse("/ev", h.w("sse", {
                    open: (s) => { stream = s; s.send(h.str("data", "hello")); h.hit("after-send"); s.send("x".repeat(4096)); },
                    close: () => {},
                }));
                app.start();
                const fallback = setTimeout(() => quiet(() => app.close()), 300);
                const r = await c.getStream("http://127.0.0.1:" + app.port + "/ev");
                const buf = new Uint8Array(64);
                try { await r.read(buf); } finally { clearTimeout(fallback); }
                h.hit("after-read");
                r.close();
            },
            close: () => app.close(),
            actions: { streamclose: () => stream && stream.close(), clientclose: () => c.close() },
            cleanup: () => { quiet(() => c.close()); quiet(() => app.close()); },
            expect: ["data", "after-send"],
        };
    },
}, { after: () => { peer.close(); file.removeAll(DIR); } });
