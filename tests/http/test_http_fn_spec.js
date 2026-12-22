// covers: contract dyna:http.* -- function-level spec for HTTP protocol codecs, Headers/Request/Response/FormData/AbortController, CookieJar state machine, SSEParser chunk-split property, HTTPServer/HTTPServerAsync, App (routes/use/rpc/static/proxy/upload/sse/ws), HTTPClient, fetch, EventSource, WsClient, hostile args, and prototype integrity
import { describeModule, gen, verify } from "dyna:test";
import {
    contentTypeParse, contentTypeFormat,
    negotiate, negotiateToken,
    rangeParse,
    cookieParse, cookieSerialize,
    eTagMatch,
    multipartParse, multipartFormat,
    HTTPClient, HTTPServer, HTTPServerAsync,
    App, WsClient,
    CookieJar, SSEParser, EventSource,
    fetch, Request, Response, Headers, AbortController, AbortSignal, FormData,
} from "dyna:http";
import { File, makeDir, makeTempDir, removeAll } from "dyna:file";

const m = describeModule("dyna:http");

let tmpDir = null;
let staticDir = null;
let uploadDir = null;

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-http-fn-spec");
    staticDir = tmpDir.join("static");
    uploadDir = tmpDir.join("uploads");
    makeDir(staticDir, { recursive: true });
    makeDir(uploadDir, { recursive: true });
    new File(staticDir.join("hello.txt")).writeText("hello static world");
    new File(staticDir.join(".secret")).writeText("hidden");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

// ============================================================================
// Pure Protocol Codecs
// ============================================================================
m.fn("contentTypeParse", (t) => {
    t.it("parses valid Content-Type headers, returns null on malformed input, and roundtrips with contentTypeFormat", (a) => {
        const ct = contentTypeParse('text/html; charset="utf-8"; boundary=abc');
        a.expect(ct).toEqual({
            type: "text",
            subtype: "html",
            parameters: { charset: "utf-8", boundary: "abc" },
        });
        a.expect(contentTypeFormat(ct)).toContain("text/html");
        a.expect(contentTypeParse("")).toBeNull();
        a.expect(contentTypeParse("noslash")).toBeNull();
        a.expect(contentTypeParse("/subtype")).toBeNull();
        a.expect(contentTypeParse("type/")).toBeNull();

        const tokenPool = ["text", "application", "image", "audio", "x-custom"];
        const subPool = ["plain", "json", "html", "octet-stream", "vnd.api+json"];
        const paramPool = [
            {},
            { charset: "utf-8" },
            { charset: "utf-8", version: "1" },
            { boundary: "----WebKitFormBoundary7MA4YWxk" },
        ];
        const ctGen = {
            generate(rng) {
                return {
                    type: rng.pick(tokenPool),
                    subtype: rng.pick(subPool),
                    parameters: { ...rng.pick(paramPool) },
                };
            },
            shrink() { return []; },
        };
        verify.roundtrip(a, {
            gen: ctGen,
            trials: 60,
            seed: 3101,
            encode: (v) => contentTypeFormat(v),
            decode: (s) => contentTypeParse(s),
        });

        verify.hostileArgs(a, (x) => contentTypeParse(x));
        verify.hostileArgs(a, (x) => contentTypeFormat(x));
        verify.prototypeIntegrity(a, () => {
            contentTypeFormat(contentTypeParse("application/json; charset=utf-8"));
        });
    });
});

m.fn("negotiate", (t) => {
    t.it("selects best media type by q-value, excludes q=0, preserves tie order, and validates candidates", (a) => {
        a.expect(negotiate("text/html, application/json;q=0.9", ["application/json", "text/html"])).toBe("text/html");
        a.expect(negotiate("text/html;q=0.5, application/json;q=0.9", ["text/html", "application/json"])).toBe("application/json");
        a.expect(negotiate("text/html;q=0", ["text/html"])).toBeNull();
        a.expect(negotiate("text/html;q=0, text/plain;q=0.5", ["text/html", "text/plain"])).toBe("text/plain");
        a.expect(negotiate("text/html;q=0, */*;q=1", ["text/html", "text/plain"])).toBe("text/plain");
        a.expect(negotiate("text/html;q=0, */*;q=0.5", ["text/html"])).toBeNull();
        a.expect(negotiate("text/html; q = 0.8, application/json; q = 0.8", ["application/json", "text/html"])).toBe("text/html");
        a.expect(negotiate("image/png", ["text/html"])).toBeNull();
        // Non-qvalue q weighs 1 per RFC 9110 12.4.2
        a.expect(negotiate("application/json;q=abc, text/plain;q=0.5", ["text/plain", "application/json"])).toBe("application/json");
        // Non-string candidate or array hole throws TypeError
        a.expect(() => negotiate("*/*", [123])).toThrow(TypeError);
        const sparse = new Array(2);
        sparse[0] = "text/plain";
        a.expect(() => negotiate("*/*", sparse)).toThrow(TypeError);

        verify.hostileArgs(a, (x) => negotiate(x, ["text/plain"]));
        verify.hostileArgs(a, (x) => negotiate("*/*", x));
    });
});

m.fn("negotiateToken", (t) => {
    t.it("selects best supported token by q-value and handles wildcard '*'", (a) => {
        a.expect(negotiateToken("gzip;q=0.8, br;q=1.0", ["gzip", "br"])).toBe("br");
        a.expect(negotiateToken("gzip;q=0, deflate;q=0.5", ["gzip", "deflate"])).toBe("deflate");
        a.expect(negotiateToken("gzip;q=0, *;q=1", ["gzip", "br"])).toBe("br");
        a.expect(negotiateToken("gzip;q=0, *", ["gzip"])).toBeNull();
        a.expect(negotiateToken("*", ["first", "second"])).toBe("first");
        a.expect(negotiateToken("br", ["gzip"])).toBeNull();
        a.expect(() => negotiateToken("*", [null])).toThrow(TypeError);
        verify.hostileArgs(a, (x) => negotiateToken(x, ["gzip"]));
        verify.hostileArgs(a, (x) => negotiateToken("*", x));
    });
});

m.fn("rangeParse", (t) => {
    t.param("byte range matrix", [
        { hdr: "bytes=0-9", size: 100, want: [{ start: 0, end: 9 }] },
        { hdr: "bytes=50-", size: 100, want: [{ start: 50, end: 99 }] },
        { hdr: "bytes=-20", size: 100, want: [{ start: 80, end: 99 }] },
        { hdr: "bytes=0-9, 20-29", size: 100, want: [{ start: 0, end: 9 }, { start: 20, end: 29 }] },
        { hdr: "bytes=200-300", size: 100, want: "unsatisfiable" },
        { hdr: "bytes=0-10", size: 0, want: "unsatisfiable" },
        { hdr: "items=0-5", size: 100, want: null },
        { hdr: "bytes=", size: 100, want: null },
    ], (a, row) => {
        a.expect(rangeParse(row.hdr, row.size)).toEqual(row.want);
    });

    t.it("handles hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => rangeParse(x, 100));
    });
});

m.fn("cookieParse", (t) => {
    t.it("parses Cookie headers keeping the LAST value for repeated names", (a) => {
        a.expect(cookieParse("a=1; b=two; a=3")).toEqual({ a: "3", b: "two" });
        a.expect(cookieParse("")).toEqual({});
        a.expect(cookieParse("   ")).toEqual({});
        verify.hostileArgs(a, (x) => cookieParse(x));
    });
});

m.fn("cookieSerialize", (t) => {
    t.it("serializes cookies with strict option bag validation", (a) => {
        a.expect(cookieSerialize("sid", "abc123")).toBe("sid=abc123");
        const full = cookieSerialize("sid", "xyz", {
            maxAge: 3600,
            domain: "example.com",
            path: "/app",
            sameSite: "Strict",
            secure: true,
            httpOnly: true,
        });
        a.expect(full).toContain("sid=xyz");
        a.expect(full).toContain("Max-Age=3600");
        a.expect(full).toContain("Domain=example.com");
        a.expect(full).toContain("Path=/app");
        a.expect(full).toContain("SameSite=Strict");
        a.expect(full).toContain("Secure");
        a.expect(full).toContain("HttpOnly");

        a.expect(() => cookieSerialize("sid", "v", { unknownAttr: true })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => cookieSerialize(x, "v"));
        verify.hostileArgs(a, (x) => cookieSerialize("k", x));
    });
});

m.fn("eTagMatch", (t) => {
    t.param("If-None-Match matrix", [
        { hdr: '"abc"', etag: '"abc"', want: true },
        { hdr: 'W/"abc"', etag: '"abc"', want: true },
        { hdr: '"abc"', etag: 'W/"abc"', want: true },
        { hdr: '"x", "y", "abc"', etag: '"abc"', want: true },
        { hdr: "*", etag: '"anything"', want: true },
        { hdr: '"def"', etag: '"abc"', want: false },
        { hdr: "", etag: '"abc"', want: false },
    ], (a, row) => {
        a.expect(eTagMatch(row.hdr, row.etag)).toBe(row.want);
    });

    t.it("handles hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => eTagMatch(x, '"a"'));
        verify.hostileArgs(a, (x) => eTagMatch('"a"', x));
    });
});

m.fn("multipartFormat", (t) => {
    t.it("formats and parses multipart bodies with text, binary, and filenames, and roundtrips", (a) => {
        const bin = new Uint8Array([0, 1, 2, 255, 13, 10, 45, 45]);
        const formatted = multipartFormat([
            { name: "field1", value: "hello world" },
            { name: "file1", filename: "data.bin", body: bin },
        ], "TestBoundary123");
        a.expect(formatted.contentType).toContain("multipart/form-data");
        a.expect(formatted.contentType).toContain("TestBoundary123");
        a.expect(formatted.body).toBeInstanceOf(Uint8Array);

        const parsed = multipartParse(formatted.contentType, formatted.body);
        a.expect(parsed).toHaveLength(2);
        a.expect(parsed[0].name).toBe("field1");
        a.expect(new TextDecoder().decode(parsed[0].body)).toBe("hello world");
        a.expect(parsed[1].name).toBe("file1");
        a.expect(parsed[1].filename).toBe("data.bin");
        a.expect(parsed[1].body).toEqual(bin);

        // Roundtrip property over random binary parts
        const partsGen = gen.array(
            gen.record({
                name: gen.oneOf(["a", "b", "field_x", "payload"]),
                body: gen.bytes({ min: 0, max: 48 }),
            }),
            { min: 1, max: 4 },
        );
        verify.roundtrip(a, {
            gen: partsGen,
            trials: 50,
            seed: 3201,
            encode: (parts) => multipartFormat(parts),
            decode: ({ contentType, body }) => multipartParse(contentType, body).map((p) => ({
                name: p.name,
                body: p.body,
            })),
        });

        verify.hostileArgs(a, (x) => multipartFormat(x));
        verify.hostileArgs(a, (x) => multipartParse(x, new Uint8Array(0)));
        verify.prototypeIntegrity(a, () => {
            const f = multipartFormat([{ name: "k", value: "v" }]);
            multipartParse(f.contentType, f.body);
        });
    });
});

// ============================================================================
// WHATWG Web Platform Classes (Headers, Request, Response, FormData, AbortController)
// ============================================================================
m.cls("Headers", (c) => {
    c.fn("methods", (t) => {
        t.it("supports case-insensitive get/set/append/has/delete/iteration", (a) => {
            const h = new Headers({ "Content-Type": "text/plain", "X-One": "1" });
            a.expect(h.get("content-type")).toBe("text/plain");
            a.expect(h.has("X-ONE")).toBe(true);
            h.append("x-one", "2");
            a.expect(h.get("x-one")).toBe("1, 2");
            h.set("X-Two", "two");
            a.expect(h.get("x-two")).toBe("two");
            h.delete("X-One");
            a.expect(h.has("x-one")).toBe(false);
            const entries = [...h.entries()];
            a.expect(entries.length).toBe(2);
            const seen = [];
            h.forEach((v, k) => seen.push([k, v]));
            a.expect(seen).toEqual(entries);
        });
    });
});

m.cls("Request", (c) => {
    c.fn("methods", (t) => {
        t.it("constructs requests, clones, and reads body as text/json/bytes", async (a) => {
            const req = new Request("http://127.0.0.1/test", {
                method: "POST",
                headers: { "Content-Type": "application/json" },
                body: JSON.stringify({ hello: "world" }),
            });
            a.expect(req.method).toBe("POST");
            a.expect(req.url).toBe("http://127.0.0.1/test");
            a.expect(req.headers.get("content-type")).toBe("application/json");
            const cloned = req.clone();
            a.expect(await req.json()).toEqual({ hello: "world" });
            a.expect(await cloned.text()).toBe('{"hello":"world"}');
        });
    });
});

m.cls("Response", (c) => {
    c.fn("methods", (t) => {
        t.it("supports constructors, static helpers, clone, and body readers", async (a) => {
            const r = new Response("hello", { status: 201, statusText: "Created", headers: { "X-A": "1" } });
            a.expect(r.status).toBe(201);
            a.expect(r.ok).toBe(true);
            a.expect(r.headers.get("x-a")).toBe("1");
            const r2 = r.clone();
            a.expect(await r.text()).toBe("hello");
            const buf = new Uint8Array(await r2.arrayBuffer());
            a.expect(buf).toEqual(new TextEncoder().encode("hello"));

            const jr = Response.json({ ok: true }, { status: 200 });
            a.expect(jr.headers.get("content-type")).toContain("application/json");
            a.expect(await jr.json()).toEqual({ ok: true });

            const redir = Response.redirect("http://127.0.0.1/next", 302);
            a.expect(redir.status).toBe(302);
            a.expect(redir.headers.get("location")).toBe("http://127.0.0.1/next");

            const err = Response.error();
            a.expect(err.status).toBe(0);
        });
    });
});

m.cls("FormData", (c) => {
    c.fn("methods", (t) => {
        t.it("supports append/set/get/getAll/has/delete/entries", (a) => {
            const fd = new FormData();
            fd.append("k", "v1");
            fd.append("k", "v2");
            a.expect(fd.has("k")).toBe(true);
            a.expect(fd.get("k")).toBe("v1");
            a.expect(fd.getAll("k")).toEqual(["v1", "v2"]);
            fd.set("k", "v3");
            a.expect(fd.getAll("k")).toEqual(["v3"]);
            fd.delete("k");
            a.expect(fd.has("k")).toBe(false);
        });
    });
});

m.cls("AbortController", (c) => {
    c.fn("abort", (t) => {
        t.it("aborts signal with reason and supports AbortSignal.abort", (a) => {
            const ac = new AbortController();
            a.expect(ac.signal.aborted).toBe(false);
            ac.abort("stop-now");
            a.expect(ac.signal.aborted).toBe(true);
            a.expect(ac.signal.reason).toBe("stop-now");

            const pre = AbortSignal.abort("already");
            a.expect(pre.aborted).toBe(true);
            a.expect(pre.reason).toBe("already");
        });
    });
});

// ============================================================================
// CookieJar (RFC 6265 + Stateful Model Verification)
// ============================================================================
m.cls("CookieJar", (c) => {
    c.fn("setCookie", (t) => {
        t.it("enforces RFC 6265 rules, prefixes, maxCookies eviction, storeResponse, and disposal", (a) => {
            const jar = new CookieJar({ maxCookies: 3 });
            try {
                a.expect(jar.size).toBe(0);
                a.expect(jar.setCookie("http://example.com/app/page", "a=1")).toBe("stored");
                a.expect(jar.setCookie("http://example.com/", "b=2; Path=/")).toBe("stored");
                a.expect(jar.size).toBe(2);
                // Longer path first
                a.expect(jar.cookieHeader("http://example.com/app/x")).toBe("a=1; b=2");
                a.expect(jar.cookieHeader("http://example.com/other")).toBe("b=2");

                // Max-Age <= 0 deletes
                a.expect(jar.setCookie("http://example.com/", "b=2; Path=/; Max-Age=0")).toBe("deleted");
                a.expect(jar.size).toBe(1);

                // Secure / __Host- / __Secure- over http ignored
                a.expect(jar.setCookie("http://example.com/", "__Secure-x=1; Secure")).toBe("ignored");
                a.expect(jar.setCookie("https://example.com/", "__Host-x=1; Secure; Path=/")).toBe("stored");
                a.expect(jar.cookieHeader("http://example.com/")).toBe("");
                a.expect(jar.cookieHeader("https://example.com/")).toBe("__Host-x=1");

                // Non-http(s) or NUL ignored
                a.expect(jar.setCookie("ftp://example.com/", "x=1")).toBe("ignored");
                a.expect(jar.setCookie("http://example.com/\0", "x=1")).toBe("ignored");
                a.expect(jar.cookieHeader("http://example.com/\0")).toBe("");

                // storeResponse handles newline-joined Set-Cookie
                const stored = jar.storeResponse("http://store.test/", {
                    "set-cookie": "c1=v1; Path=/\nc2=v2; Path=/",
                });
                a.expect(stored).toBe(2);
                // maxCookies=3 evicts oldest
                a.expect(jar.size).toBeLessThanOrEqual(3);

                jar.clear();
                a.expect(jar.size).toBe(0);
            } finally {
                jar.close();
            }
            a.expect(jar.closed).toBe(true);
            const j2 = new CookieJar();
            j2.dispose();
            a.expect(j2.closed).toBe(true);
            const j3 = new CookieJar();
            j3[Symbol.dispose]();
            a.expect(j3.closed).toBe(true);

            verify.hostileArgs(a, (x) => new CookieJar(x));
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches a JS Map model across random set/overwrite/delete/clear operations", (a) => {
            const url = "http://state.test/";
            const names = ["c0", "c1", "c2", "c3", "c4"];
            const jars = [];
            try {
                verify.stateMachine(a, {
                    trials: 12,
                    steps: 35,
                    seed: 6265,
                    create() {
                        const j = new CookieJar();
                        jars.push(j);
                        return j;
                    },
                    model() {
                        return new Map();
                    },
                    commands: [
                        {
                            name: "set",
                            run(sut, model, rng, assert) {
                                const k = rng.pick(names);
                                const v = "v" + rng.int(0, 999);
                                const res = sut.setCookie(url, `${k}=${v}; Path=/`);
                                assert.expect(res).toBe("stored");
                                model.set(k, v);
                            },
                        },
                        {
                            name: "delete",
                            run(sut, model, rng, assert) {
                                const k = rng.pick(names);
                                sut.setCookie(url, `${k}=; Path=/; Max-Age=0`);
                                model.delete(k);
                            },
                        },
                        {
                            name: "clear",
                            run(sut, model) {
                                sut.clear();
                                model.clear();
                            },
                        },
                    ],
                    invariant(sut, model, assert) {
                        assert.expect(sut.size).toBe(model.size);
                        const hdr = sut.cookieHeader(url);
                        const parsed = cookieParse(hdr);
                        const expected = Object.fromEntries(model.entries());
                        assert.expect(parsed).toEqual(expected);
                    },
                });
            } finally {
                for (const j of jars) {
                    if (!j.closed) j.close();
                }
            }
        });
    });
});

// ============================================================================
// SSEParser (Streaming Chunk-Split Property)
// ============================================================================
m.cls("SSEParser", (c) => {
    c.fn("feed", (t) => {
        t.it("parses events, tracks lastEventId, resets, enforces maxEventBytes, and disposes", (a) => {
            const p = new SSEParser({ maxEventBytes: 1024 });
            try {
                const evs = p.feed(": comment\nevent: ping\nid: 42\nretry: 1500\ndata: line1\ndata: line2\n\n");
                a.expect(evs).toEqual([{
                    event: "ping",
                    data: "line1\nline2",
                    id: "42",
                    retry: 1500,
                }]);
                a.expect(p.lastEventId).toBe("42");

                p.reset();
                a.expect(p.lastEventId).toBe("");

                // Exceeding maxEventBytes throws RangeError
                a.expect(() => p.feed("data: " + "x".repeat(2048) + "\n\n")).toThrow(RangeError);
            } finally {
                p.close();
            }
            a.expect(p.closed).toBe(true);
            a.expect(() => new SSEParser({ badOpt: 1 })).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new SSEParser(x));
        });

        t.property(
            "produces identical events regardless of arbitrary byte chunk splits",
            { trials: 60, seed: 8801 },
            [gen.array(gen.int(1, 17), { min: 1, max: 30 })],
            (a, splits) => {
                const sample =
                    ": keepalive\r\n" +
                    "event: update\r\n" +
                    "id: e-1\r\n" +
                    "data: hello 🌍\r\n" +
                    "data: second line\r\n\r\n" +
                    "data: default-msg\n\n" +
                    "id: e-2\nretry: 500\ndata: final\r\r";
                const raw = new TextEncoder().encode(sample);

                const whole = new SSEParser();
                const chunked = new SSEParser();
                try {
                    const expected = whole.feed(raw);
                    const got = [];
                    let off = 0;
                    let idx = 0;
                    while (off < raw.length) {
                        const step = splits[idx % splits.length];
                        idx++;
                        const end = Math.min(raw.length, off + step);
                        const evs = chunked.feed(raw.subarray(off, end));
                        for (const e of evs) got.push(e);
                        off = end;
                    }
                    a.expect(got).toEqual(expected);
                    a.expect(chunked.lastEventId).toBe(whole.lastEventId);
                } finally {
                    whole.close();
                    chunked.close();
                }
            },
        );
    });
});

// ============================================================================
// HTTPServer & HTTPServerAsync
// ============================================================================
m.cls("HTTPServer", (c) => {
    c.fn("start", (t) => {
        t.it("serves static routes on ephemeral loopback port 0 and closes cleanly", async (a) => {
            const srv = new HTTPServer({
                port: 0,
                host: "127.0.0.1",
                routes: {
                    "/hello": "world",
                    "/json": { status: 201, contentType: "application/json", body: '{"ok":true}' },
                },
            });
            srv.start();
            try {
                a.expect(srv.port).toBeGreaterThan(0);
                a.expect(srv.closed).toBe(false);
                const r1 = await fetch(`http://127.0.0.1:${srv.port}/hello`);
                a.expect(r1.status).toBe(200);
                a.expect(await r1.text()).toBe("world");
                const r2 = await fetch(`http://127.0.0.1:${srv.port}/json`);
                a.expect(r2.status).toBe(201);
                a.expect(await r2.json()).toEqual({ ok: true });
            } finally {
                srv.stop();
                srv.close();
            }
            a.expect(srv.closed).toBe(true);
        });
    });
});

m.cls("HTTPServerAsync", (c) => {
    c.fn("start", (t) => {
        t.it("serves static routes asynchronously on ephemeral loopback port 0 and closes cleanly", async (a) => {
            const srv = new HTTPServerAsync({
                port: 0,
                host: "127.0.0.1",
                routes: {
                    "/ping": "pong",
                },
            });
            srv.start();
            try {
                a.expect(srv.port).toBeGreaterThan(0);
                const r = await fetch(`http://127.0.0.1:${srv.port}/ping`);
                a.expect(r.status).toBe(200);
                a.expect(await r.text()).toBe("pong");
            } finally {
                srv.stop();
                srv.close();
            }
            a.expect(srv.closed).toBe(true);
        });
    });
});

// ============================================================================
// App + HTTPClient + fetch + EventSource + WsClient (Ephemeral Loopback)
// ============================================================================
m.cls("App", (c) => {
    c.fn("routes", (t) => {
        t.it("req.queryAll keeps every value of a repeated key in wire order while req.query keeps the last", async (a) => {
            const app = new App({ port: 0, host: "127.0.0.1" });
            app.get("/q", (req) => ({
                query: req.query,
                all: req.queryAll,
                nullProto: Object.getPrototypeOf(req.queryAll) === null,
                keys: Object.keys(req.queryAll),
            }));
            app.start();
            try {
                const get = async (qs) => (await fetch(`http://127.0.0.1:${app.port}/q${qs}`)).json();
                const r = await get("?tag=a&tag=b&x=1&bare&tag=c&t=%20z+w&e=");
                a.expect(r.query.tag).toBe("c");
                a.expect(r.all.tag).toEqual(["a", "b", "c"]);
                a.expect(r.all.x).toEqual(["1"]);
                a.expect(r.all.bare).toEqual([""]);
                a.expect(r.all.t).toEqual([" z w"]);
                a.expect(r.all.e).toEqual([""]);
                a.expect(r.nullProto).toBe(true);
                const none = await get("");
                a.expect(none.all).toEqual({});
                a.expect(none.nullProto).toBe(true);
                const empty = await get("?");
                a.expect(empty.keys).toEqual([]);
                const proto = await get("?__proto__=p&__proto__=q&constructor=c");
                a.expect(proto.keys.sort()).toEqual(["__proto__", "constructor"]);
                a.expect(proto.all["__proto__"]).toEqual(["p", "q"]);
                a.expect(({}).p).toBe(undefined);
                const enc = await get("?%74ag=1&tag=2&k%20ey=%E2%9C%93&k%20ey=y");
                a.expect(enc.all.tag).toEqual(["1", "2"]);
                a.expect(enc.all["k ey"]).toEqual(["\u2713", "y"]);
            } finally {
                app.close();
            }
        });

        t.it("handles GET/POST/PUT/PATCH/DELETE, params, wildcard, middleware, RPC, static, proxy, upload, and streamBody", async (a) => {
            const upstream = new HTTPServer({
                port: 0,
                host: "127.0.0.1",
                routes: { "/info": "from-upstream", "/proxied/info": "from-upstream" },
            });
            upstream.start();

            const app = new App({ port: 0, host: "127.0.0.1", workers: 1, backlog: 64, compress: false });
            try {
                a.expect(app.workers).toBe(1);
                a.expect(app.backlog).toBe(64);

                app.use((req) => {
                    if (req.headers["x-block"] === "1") {
                        return { response: { status: 403, body: "blocked-by-mw" } };
                    }
                });

                app.get("/users/:id", (req) => ({
                    method: req.method,
                    id: req.params.id,
                    q: req.query.q || "",
                }));
                app.get("/files/*rest", (req) => ({ rest: req.params.rest }));
                app.post("/echo", (req) => ({ method: req.method, data: req.body }));
                app.put("/item/:id", (req) => ({ method: req.method, id: req.params.id, data: req.body }));
                app.patch("/item/:id", (req) => ({ method: req.method, id: req.params.id, data: req.body }));
                app.del("/item/:id", (req) => ({ method: req.method, id: req.params.id }));
                app.post("/stream-in", async (req) => {
                    const reader = req.body.getReader();
                    let total = 0;
                    for (;;) {
                        const { done, value } = await reader.read();
                        if (done) break;
                        total += value.byteLength;
                    }
                    return { bytes: total };
                }, { streamBody: true, maxBodyBytes: 65536 });

                app.rpc("/rpc", {
                    add(x, y) { return x + y; },
                });
                app.static("/static", staticDir);
                app.proxy("/proxied", { host: "127.0.0.1", port: upstream.port });
                app.upload("/upload", { dir: uploadDir, maxFileSize: 1024 * 1024, allow: ["text/plain"] }, (_saved, meta) => ({
                    saved: true,
                    size: meta.size,
                }));

                app.start();
                const base = `http://127.0.0.1:${app.port}`;

                // GET + params + query + HEAD
                const rGet = await fetch(`${base}/users/42?q=hi`);
                a.expect(rGet.status).toBe(200);
                a.expect(await rGet.json()).toEqual({ method: "GET", id: "42", q: "hi" });

                const rHead = await fetch(`${base}/users/42`, { method: "HEAD" });
                a.expect(rHead.status).toBe(200);
                a.expect(await rHead.text()).toBe("");

                // Wildcard *rest
                const rWild = await fetch(`${base}/files/a/b/c.txt`);
                a.expect(await rWild.json()).toEqual({ rest: "a/b/c.txt" });

                // POST / PUT / PATCH / DELETE
                const rPost = await fetch(`${base}/echo`, { method: "POST", body: "payload" });
                a.expect(await rPost.json()).toEqual({ method: "POST", data: "payload" });

                const rPut = await fetch(`${base}/item/7`, { method: "PUT", body: "upd" });
                a.expect(await rPut.json()).toEqual({ method: "PUT", id: "7", data: "upd" });

                const rPatch = await fetch(`${base}/item/7`, { method: "PATCH", body: "pat" });
                a.expect(await rPatch.json()).toEqual({ method: "PATCH", id: "7", data: "pat" });

                const rDel = await fetch(`${base}/item/7`, { method: "DELETE" });
                a.expect(await rDel.json()).toEqual({ method: "DELETE", id: "7" });

                // 405 method mismatch
                const r405 = await fetch(`${base}/echo`, { method: "DELETE" });
                a.expect(r405.status).toBe(405);

                // Middleware short-circuit
                const rBlocked = await fetch(`${base}/users/1`, { headers: { "X-Block": "1" } });
                a.expect(rBlocked.status).toBe(403);
                a.expect(await rBlocked.text()).toBe("blocked-by-mw");

                // streamBody route
                const rStream = await fetch(`${base}/stream-in`, { method: "POST", body: "0123456789" });
                a.expect(await rStream.json()).toEqual({ bytes: 10 });

                // JSON-RPC 2.0
                const rRpc = await fetch(`${base}/rpc`, {
                    method: "POST",
                    headers: { "Content-Type": "application/json" },
                    body: JSON.stringify({ jsonrpc: "2.0", id: 1, method: "add", params: [19, 23] }),
                });
                a.expect(rRpc.status).toBe(200);
                a.expect(await rRpc.json()).toEqual({ jsonrpc: "2.0", id: 1, result: 42 });

                // Static mount + dotfile 404
                const rStatic = await fetch(`${base}/static/hello.txt`);
                a.expect(rStatic.status).toBe(200);
                a.expect(await rStatic.text()).toBe("hello static world");
                const rDot = await fetch(`${base}/static/.secret`);
                a.expect(rDot.status).toBe(404);

                // Proxy mount
                const rProxy = await fetch(`${base}/proxied/info`);
                a.expect(rProxy.status).toBe(200);
                a.expect(await rProxy.text()).toBe("from-upstream");

                // Upload endpoint
                const rUp = await fetch(`${base}/upload`, {
                    method: "POST",
                    headers: { "Content-Type": "text/plain" },
                    body: "uploaded bytes",
                });
                a.expect(rUp.status).toBe(200);
                a.expect(await rUp.json()).toEqual({ saved: true, size: 14 });
            } finally {
                app.close();
                upstream.stop();
                upstream.close();
            }
            a.expect(app.closed).toBe(true);
        });
    });

    c.fn("sse", (t) => {
        t.it("streams Server-Sent Events from App.sse to EventSource (async iterator + listeners)", async (a) => {
            const app = new App({ port: 0, host: "127.0.0.1" });
            app.sse("/events", {
                open(stream) {
                    stream.send("first", { event: "greet", id: "1" });
                    stream.send("second", "message", "2");
                    stream.close();
                },
            });
            app.start();
            let es = null;
            try {
                const url = `http://127.0.0.1:${app.port}/events`;
                es = new EventSource(url, { maxRetries: 0 });
                a.expect(es.url).toBe(url);
                a.expect(EventSource.CONNECTING).toBe(0);
                a.expect(EventSource.OPEN).toBe(1);
                a.expect(EventSource.CLOSED).toBe(2);

                const received = [];
                for await (const ev of es) {
                    received.push({ type: ev.type, data: ev.data, id: ev.id });
                    if (received.length >= 2) break;
                }
                a.expect(received).toEqual([
                    { type: "greet", data: "first", id: "1" },
                    { type: "message", data: "second", id: "2" },
                ]);
                a.expect(es.lastEventId).toBe("2");
            } finally {
                if (es) es.close();
                app.close();
            }
            a.expect(es.closed).toBe(true);
        });
    });

    c.fn("ws", (t) => {
        t.it("exchanges text and binary frames between App.ws and WsClient and honors upgrade hook", async (a) => {
            const app = new App({ port: 0, host: "127.0.0.1" });
            app.ws("/ws", {
                upgrade(req) {
                    return req.host !== null;
                },
                message(sock, data, isBinary) {
                    if (isBinary) {
                        sock.send(data);
                    } else {
                        sock.send("echo:" + data);
                    }
                },
            });
            app.start();

            let client = null;
            try {
                const replies = await new Promise((resolve, reject) => {
                    const out = [];
                    const timer = setTimeout(() => reject(new Error("ws timeout")), 5000);
                    client = new WsClient(`ws://127.0.0.1:${app.port}/ws`, {
                        open(ws) {
                            ws.send("hello-ws");
                            ws.send(new Uint8Array([1, 2, 3, 4]));
                        },
                        message(ws, data, isBinary) {
                            out.push({ data, isBinary });
                            if (out.length === 2) {
                                clearTimeout(timer);
                                ws.close();
                                resolve(out);
                            }
                        },
                    });
                });
                a.expect(replies[0]).toEqual({ data: "echo:hello-ws", isBinary: false });
                a.expect(replies[1].isBinary).toBe(true);
                a.expect(replies[1].data).toEqual(new Uint8Array([1, 2, 3, 4]));
            } finally {
                if (client && !client.closed) client.close();
                app.close();
            }
            a.expect(client.closed).toBe(true);
        });

        t.it("send takes string | ByteSource on both ends: 1-byte views, DataView and ArrayBuffer are binary frames, wider arrays and shared memory are TypeError", async (a) => {
            const app = new App({ port: 0, host: "127.0.0.1" });
            const kinds = (mk) => [["Int8Array", () => new Int8Array([1, 2])], ["Uint8ClampedArray", () => new Uint8ClampedArray([3])], ["DataView", () => new DataView(new Uint8Array([9, 8, 7]).buffer, 1, 2)], ["ArrayBuffer", () => new Uint8Array([5, 6]).buffer], ["empty", () => new ArrayBuffer(0)]];
            const bad = [["Int16Array", () => new Int16Array(2)], ["Float64Array", () => new Float64Array(1)], ["SharedArrayBuffer", () => new SharedArrayBuffer(4)], ["SAB view", () => new Uint8Array(new SharedArrayBuffer(4))], ["detached", () => { const b = new ArrayBuffer(4); b.transfer(); return b; }]];
            const probe = (ws) => {
                const out = { ok: [], refused: [] };
                for (const [l, mk] of kinds()) { try { ws.send(mk()); out.ok.push(l); } catch (e) { out.ok.push("!" + l); } }
                for (const [l, mk] of bad) { try { ws.send(mk()); out.refused.push("!" + l); } catch (e) { if (e instanceof TypeError) out.refused.push(l); else out.refused.push("?" + l); } }
                return out;
            };
            let serverSide = null;
            app.ws("/ws", { message(sock) { serverSide = probe(sock); sock.send("done"); } });
            app.start();
            let client = null;
            try {
                const clientSide = await new Promise((resolve, reject) => {
                    const timer = setTimeout(() => reject(new Error("ws timeout")), 5000);
                    let cs = null;
                    client = new WsClient(`ws://127.0.0.1:${app.port}/ws`, {
                        open(ws) { cs = probe(ws); ws.send("go"); },
                        message(ws, data) { if (data === "done") { clearTimeout(timer); ws.close(); resolve(cs); } },
                    });
                });
                const want = { ok: ["Int8Array", "Uint8ClampedArray", "DataView", "ArrayBuffer", "empty"], refused: ["Int16Array", "Float64Array", "SharedArrayBuffer", "SAB view", "detached"] };
                a.expect(clientSide).toEqual(want);
                a.expect(serverSide).toEqual(want);
            } finally {
                if (client && !client.closed) client.close();
                app.close();
            }
        });
    });
});

// ============================================================================
// HTTPClient
// ============================================================================
m.cls("HTTPClient", (c) => {
    c.fn("methods", (t) => {
        t.it("supports get, post, request, getStream, useCookies, onConnect, setTimeout, disconnect, and close", async (a) => {
            const app = new App({ port: 0, host: "127.0.0.1", compress: false });
            app.get("/set-cookie", () => ({
                status: 200,
                headers: { "Set-Cookie": "tok=abc; Path=/" },
                body: "cookie-set",
            }));
            app.get("/check-cookie", (req) => req.headers.cookie || "none");
            app.post("/submit", (req) => ({ got: req.body }));
            app.put("/custom", (req) => ({ m: req.method, b: req.body }));
            app.start();

            const client = new HTTPClient(1024 * 1024, { dyna: { maxPerOrigin: 8 } });
            const jar = new CookieJar();
            const connectedIps = [];
            try {
                const base = `http://127.0.0.1:${app.port}`;
                client.setTimeout(5000);
                client.onConnect = (ip) => {
                    connectedIps.push(ip);
                    return true;
                };
                client.useCookies(jar);

                const r1 = await client.get(`${base}/set-cookie`);
                a.expect(r1.status).toBe(200);
                a.expect(r1.ok).toBe(true);
                a.expect(r1.body).toBe("cookie-set");
                a.expect(connectedIps.length).toBeGreaterThanOrEqual(1);

                const r2 = await client.get(`${base}/check-cookie`);
                a.expect(r2.body).toBe("tok=abc");

                const rPost = await client.post(`${base}/submit`, "hello-post");
                a.expect(JSON.parse(rPost.body)).toEqual({ got: "hello-post" });

                const rReq = await client.request("PUT", `${base}/custom`, "put-body");
                a.expect(JSON.parse(rReq.body)).toEqual({ m: "PUT", b: "put-body" });

                // getStream
                const sr = await client.getStream(`${base}/check-cookie`);
                try {
                    a.expect(sr.status).toBe(200);
                    a.expect(sr.ok).toBe(true);
                    a.expect(sr.url).toBe(`${base}/check-cookie`);
                    const reader = sr.body.getReader();
                    const chunks = [];
                    for (;;) {
                        const { done, value } = await reader.read();
                        if (done) break;
                        chunks.push(new TextDecoder().decode(value));
                    }
                    a.expect(chunks.join("")).toBe("tok=abc");
                } finally {
                    sr.close();
                }
                a.expect(sr.closed).toBe(true);

                // disconnect closes idle pooled conns; subsequent request still succeeds
                client.disconnect();
                const rAfter = await client.get(`${base}/check-cookie`);
                a.expect(rAfter.body).toBe("tok=abc");

                // onConnect returning false refuses connection
                client.disconnect();
                client.onConnect = () => false;
                await a.rejects(() => client.get(`${base}/check-cookie`));
                client.onConnect = undefined;

                // Detach cookie jar
                client.useCookies(null);
                const rNoCookie = await client.get(`${base}/check-cookie`);
                a.expect(rNoCookie.body).toBe("none");

                // Strict options bag check
                a.expect(() => new HTTPClient(1024, { badKey: 1 })).toThrow(TypeError);
            } finally {
                jar.close();
                client.close();
                app.close();
            }
            a.expect(client.closed).toBe(true);
        });

        t.it("post and request take body as string | ByteSource: bytes are sent verbatim, wider arrays, shared memory and detached buffers are TypeError", async (a) => {
            const app = new App({ port: 0, host: "127.0.0.1", compress: false });
            app.post("/len", (req) => String(req.rawBody ? req.rawBody.length : (req.body || "").length));
            app.start();
            const client = new HTTPClient();
            const base = `http://127.0.0.1:${app.port}`;
            try {
                const sent = async (body) => (await client.post(`${base}/len`, body)).body;
                a.expect(await sent("abc")).toBe("3");
                a.expect(await sent(new Uint8Array([65, 66, 67, 68]))).toBe("4");
                a.expect(await sent(new Int8Array(5))).toBe("5");
                a.expect(await sent(new Uint8ClampedArray(2))).toBe("2");
                a.expect(await sent(new DataView(new Uint8Array([1, 2, 3, 4, 5]).buffer, 1, 3))).toBe("3");
                a.expect(await sent(new Uint8Array([0, 1, 2, 3, 4, 5, 6, 7]).subarray(2, 6))).toBe("4");
                a.expect(await sent(new Uint8Array([9, 9, 9, 9, 9, 9]).buffer)).toBe("6");
                const refused = (body) => { try { client.post(`${base}/len`, body).catch(() => {}); return false; } catch (e) { return e instanceof TypeError; } };
                a.expect(refused(new Int16Array(2))).toBe(true);
                a.expect(refused(new Float64Array(1))).toBe(true);
                a.expect(refused(new SharedArrayBuffer(4))).toBe(true);
                a.expect(refused(new Uint8Array(new SharedArrayBuffer(4)))).toBe(true);
                const det = new ArrayBuffer(4);
                det.transfer();
                a.expect(refused(det)).toBe(true);
                const rab = new ArrayBuffer(8, { maxByteLength: 16 });
                const oob = new Uint8Array(rab, 4);
                rab.resize(2);
                a.expect(refused(oob)).toBe(true);
                a.expect(refused(new Uint8Array(0).buffer)).toBe(false);
            } finally {
                client.close();
                app.close();
            }
        });
    });
});

m.run();
