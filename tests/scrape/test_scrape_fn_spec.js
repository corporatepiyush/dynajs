// covers: contract dyna:scrape.* -- function-level spec for Robots, Extractor, Fetcher, Crawl, and Sitemap
import { describeModule, verify } from "dyna:test";
import { Crawl, Extractor, Fetcher, Robots, Sitemap } from "dyna:scrape";
import { App, CookieJar } from "dyna:http";
import { htmlParse, htmlText, Selector } from "dyna:html";

const m = describeModule("dyna:scrape");

function createScrapeServer() {
    const hits = {};
    let retryCount = 0;
    const app = new App({ port: 0, host: "127.0.0.1" });
    const bump = (p) => {
        hits[p] = (hits[p] || 0) + 1;
    };

    app.get("/robots.txt", () => {
        bump("/robots.txt");
        return {
            status: 200,
            contentType: "text/plain",
            body: "User-agent: *\nDisallow: /private/\nAllow: /private/public.html\n",
        };
    });

    app.get("/hello", (req) => {
        bump("/hello");
        return {
            status: 200,
            contentType: "text/plain; charset=utf-8",
            headers: {
                "x-robots-tag": "noindex, nofollow",
                link: '</canonical-hello>; rel="canonical"',
                "set-cookie": "sid=abc123; Path=/",
                "x-got-cookie": req.headers["cookie"] || "",
                "x-got-header": req.headers["x-custom"] || "",
            },
            body: "hello-scrape",
        };
    });

    app.get("/etag", (req) => {
        bump("/etag");
        if (req.headers["if-none-match"] === '"v1"') {
            return { status: 304, headers: { etag: '"v1"' }, body: "" };
        }
        return {
            status: 200,
            contentType: "text/plain",
            headers: { etag: '"v1"' },
            body: "cached-payload-12345",
        };
    });

    app.get("/flaky", () => {
        bump("/flaky");
        retryCount++;
        if (retryCount === 1) {
            return { status: 503, headers: { "retry-after": "0" }, body: "busy" };
        }
        return { status: 200, contentType: "text/plain", body: "recovered" };
    });

    app.get("/redir1", () => {
        bump("/redir1");
        return { status: 302, headers: { location: "/hello" }, body: "" };
    });

    app.get("/loop", () => {
        bump("/loop");
        return { status: 302, headers: { location: "/loop2" }, body: "" };
    });

    app.get("/loop2", () => {
        bump("/loop2");
        return { status: 302, headers: { location: "/loop" }, body: "" };
    });

    app.get("/big", () => {
        bump("/big");
        return { status: 200, contentType: "text/plain", body: "x".repeat(4096) };
    });

    app.get("/private/secret", () => {
        bump("/private/secret");
        return { status: 200, contentType: "text/plain", body: "secret" };
    });

    app.get("/crawl/index", () => {
        bump("/crawl/index");
        return {
            status: 200,
            contentType: "text/html",
            body:
                '<html><head><title>Root</title><base href="/crawl/"></head><body>' +
                '<a href="p1" rel="follow">P1</a>' +
                '<a href="p2" rel="nofollow">P2</a>' +
                '<a href="p3">P3</a>' +
                "</body></html>",
        };
    });

    app.get("/crawl/p1", () => {
        bump("/crawl/p1");
        return {
            status: 200,
            contentType: "text/html",
            headers: { "x-robots-tag": "noarchive" },
            body:
                '<html><head><title>Page 1</title><link rel="canonical" href="/crawl/p1">' +
                '<meta name="robots" content="index"></head><body>' +
                '<a href="/crawl/p4">P4</a>' +
                "</body></html>",
        };
    });

    app.get("/crawl/p2", () => {
        bump("/crawl/p2");
        return { status: 200, contentType: "text/html", body: "<html><head><title>Page 2</title></head></html>" };
    });

    app.get("/crawl/p3", () => {
        bump("/crawl/p3");
        return {
            status: 200,
            contentType: "text/html",
            body:
                '<html><head><title>Page 3</title><meta name="robots" content="nofollow"></head><body>' +
                '<a href="/crawl/p5">P5</a>' +
                "</body></html>",
        };
    });

    app.get("/crawl/p4", () => {
        bump("/crawl/p4");
        return { status: 200, contentType: "text/html", body: "<html><head><title>Page 4</title></head></html>" };
    });

    app.get("/crawl/p5", () => {
        bump("/crawl/p5");
        return { status: 200, contentType: "text/html", body: "<html><head><title>Page 5</title></head></html>" };
    });

    app.get("/sitemap-index.xml", () => {
        bump("/sitemap-index.xml");
        const base = "http://127.0.0.1:" + app.port;
        return {
            status: 200,
            contentType: "application/xml",
            body:
                '<?xml version="1.0" encoding="UTF-8"?>' +
                "<sitemapindex>" +
                "<sitemap><loc>" + base + "/sitemap-a.xml</loc></sitemap>" +
                "<sitemap><loc>" + base + "/sitemap-b.xml</loc></sitemap>" +
                "</sitemapindex>",
        };
    });

    app.get("/sitemap-a.xml", () => {
        bump("/sitemap-a.xml");
        return {
            status: 200,
            contentType: "application/xml",
            body: "<urlset><url><loc>http://example.test/a1</loc></url><url><loc>http://example.test/a2</loc></url></urlset>",
        };
    });

    app.get("/sitemap-b.xml", () => {
        bump("/sitemap-b.xml");
        return {
            status: 200,
            contentType: "application/xml",
            body: "<urlset><url><loc>http://example.test/b1</loc></url></urlset>",
        };
    });

    app.get("/sitemap-404.xml", () => ({ status: 404, body: "not found" }));

    app.start();
    return {
        app,
        hits,
        base: "http://127.0.0.1:" + app.port,
        resetRetry() {
            retryCount = 0;
        },
    };
}

async function readStreamText(stream) {
    const reader = stream.getReader();
    const chunks = [];
    let total = 0;
    while (true) {
        const { done, value } = await reader.read();
        if (done) {
            break;
        }
        chunks.push(value);
        total += value.byteLength;
    }
    const merged = new Uint8Array(total);
    let offset = 0;
    for (const c of chunks) {
        merged.set(c, offset);
        offset += c.byteLength;
    }
    return new TextDecoder().decode(merged);
}

// ============================================================================
// Robots
// ============================================================================
m.cls("Robots", (c) => {
    c.fn("allows", (t) => {
        t.it("enforces RFC 9309 longest-match precedence, wildcards, anchors, combined groups, and sitemaps", (a) => {
            const txt = [
                "User-agent: *",
                "Disallow: /admin",
                "Allow: /admin/help$",
                "Crawl-delay: 2",
                "",
                "User-agent: SpecBot",
                "Disallow: /secret/*",
                "Allow: /secret/open",
                "Crawl-delay: 3",
                "",
                "User-agent: SpecBot",
                "Disallow: /tmp/",
                "Crawl-delay: 5",
                "",
                "Sitemap: https://example.test/sitemap1.xml",
                "Sitemap: https://example.test/sitemap2.xml",
            ].join("\n");

            using rb = new Robots(txt, { agent: "SpecBot/1.0" });
            a.expect(rb.closed).toBe(false);
            a.expect(rb.ruleCount).toBe(3);
            a.expect(rb.allows("/")).toBe(true);
            a.expect(rb.allows("/secret/private")).toBe(false);
            a.expect(rb.allows("/secret/open")).toBe(true);
            a.expect(rb.allows("/tmp/file")).toBe(false);
            a.expect(rb.crawlDelay()).toBe(5);
            a.expect(rb.sitemaps()).toEqual([
                "https://example.test/sitemap1.xml",
                "https://example.test/sitemap2.xml",
            ]);

            using wild = new Robots(txt, { agent: "OtherBot" });
            a.expect(wild.allows("/admin/panel")).toBe(false);
            a.expect(wild.allows("/admin/help")).toBe(true);
            a.expect(wild.allows("/admin/help/more")).toBe(false);
            a.expect(wild.crawlDelay()).toBe(2);

            using minimal = new Robots("User-agent: *\nDisallow:\n");
            a.expect(minimal.allows("/anything")).toBe(true);
            a.expect(minimal.crawlDelay()).toBeNull();
            a.expect(minimal.sitemaps()).toEqual([]);

            minimal.close();
            a.expect(minimal.closed).toBe(true);
            a.throws(() => minimal.allows("/"), TypeError);

            const d = new Robots("");
            d.dispose();
            a.expect(d.closed).toBe(true);
        });

        t.it("validates options, handles hostile args, and preserves prototype integrity", (a) => {
            verify.rejectsAll(
                a,
                (opts) => new Robots("User-agent: *\n", opts),
                [{ unknownOpt: 1 }, { extra: "x" }],
                TypeError,
            );
            verify.hostileArgs(a, (arg) => new Robots(arg));
            verify.prototypeIntegrity(a, () => {
                using r = new Robots("User-agent: *\nDisallow: /x\n");
                r.allows("/x");
            });
        });
    });
});

// ============================================================================
// Extractor
// ============================================================================
m.cls("Extractor", (c) => {
    c.fn("run", (t) => {
        t.it("extracts text, attr, all, trim, source, default, required, and as (number/url/json)", (a) => {
            const html =
                '<html><head><title>  Widget  </title></head><body>' +
                '<div class="price">  42.5  </div>' +
                '<a class="rel" href="/items/1">One</a>' +
                '<a class="rel" href="/items/2">Two</a>' +
                '<script id="ld" type="application/json">{"sku":"W-1","qty":3}</script>' +
                "</body></html>";
            const doc = htmlParse(html);

            const ex = new Extractor(
                {
                    title: { sel: new Selector("title"), trim: true, required: true },
                    price: { sel: new Selector(".price"), as: "number", required: true },
                    links: { sel: new Selector("a.rel"), attr: "href", all: true, as: "url" },
                    meta: { sel: new Selector("#ld"), source: true, as: "json" },
                    fallback: { sel: new Selector(".absent"), default: "none" },
                },
                { text: htmlText },
            );

            const res = ex.run(doc, { base: "https://shop.example/catalog/" });
            a.expect(res.ok).toBe(true);
            a.expect(res.missing).toEqual([]);
            a.expect(res.value.title).toBe("Widget");
            a.expect(res.value.price).toBe(42.5);
            a.expect(res.value.links).toEqual(["https://shop.example/items/1", "https://shop.example/items/2"]);
            a.expect(res.value.meta).toEqual({ sku: "W-1", qty: 3 });
            a.expect(res.value.fallback).toBe("none");

            // Missing required field sets ok: false and lists the field name in missing
            const exMissing = new Extractor(
                { needed: { sel: new Selector(".does-not-exist"), required: true } },
                { text: htmlText },
            );
            const resMissing = exMissing.run(doc);
            a.expect(resMissing.ok).toBe(false);
            a.expect(resMissing.missing).toEqual(["needed"]);
        });

        t.it("rejects invalid specs, handles hostile args, and preserves prototype integrity", (a) => {
            verify.rejectsAll(
                a,
                (spec) => new Extractor(spec),
                [
                    null,
                    undefined,
                    "not-object",
                    [],
                    { bad: {} },
                    { bad: { sel: "not-a-selector" } },
                    { bad: { sel: new Selector("a"), as: "bogus" } },
                ],
            );
            verify.hostileArgs(a, (arg) => new Extractor(arg));
            verify.prototypeIntegrity(a, () => {
                const ex = new Extractor({ a: { sel: new Selector("a"), attr: "href" } });
                ex.run(htmlParse('<a href="/x">x</a>'));
            });
        });
    });
});

// ============================================================================
// Fetcher
// ============================================================================
m.cls("Fetcher", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates options, redacts proxy/ca in stats(), and enforces SSRF guard by default", (a) => {
            using f = new Fetcher({
                agent: "SpecFetcher/1.0",
                proxy: "http://user:secret@proxy.example:8080",
                ca: "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n",
                poolSize: 8,
            });
            a.expect(f.closed).toBe(false);
            const st = f.stats();
            a.expect(st.proxy).toContain("***@");
            a.expect(st.proxy).not.toContain("secret");
            a.expect(st.ca).toBe("<pem-redacted>");
            a.expect(st.poolSize).toBe(8);
            a.expect(st.fetched).toBe(0);

            // SSRF guard refuses private/loopback/link-local IPv4 and IPv6 literals synchronously
            const privateUrls = [
                "http://127.0.0.1/x",
                "http://localhost/x",
                "http://10.0.0.1/x",
                "http://169.254.169.254/latest/meta-data",
                "http://[::1]/x",
                "http://[fe80::1]/x",
                "http://[fc00::1]/x",
                "http://[::ffff:127.0.0.1]/x",
                "http://[64:ff9b::127.0.0.1]/x",
                "ftp://example.com/x",
                "http://example.com/\0bad",
            ];
            verify.rejectsAll(a, (u) => f.get(u), privateUrls, TypeError);
            a.throws(() => f.get("http://example.com/" + "a".repeat(1024)), RangeError);

            // Option validation errors
            verify.rejectsAll(
                a,
                (opts) => new Fetcher(opts),
                [
                    null,
                    {},
                    { agent: "" },
                    { agent: "bad\0agent" },
                    { agent: "ok", poolSize: 0 },
                    { agent: "ok", poolSize: 65 },
                    { agent: "ok", headers: { Authorization: "Bearer secret" } },
                    { agent: "ok", headers: { Cookie: "a=b" } },
                    { agent: "ok", cookieJar: new CookieJar(), client: { request: () => {} } },
                    { agent: "ok", retries: 2147483648 },
                    { agent: "ok", maxBodyBytes: -1 },
                    { agent: "ok", unknownKey: true },
                ],
            );

            f.dispose();
            a.expect(f.closed).toBe(true);
            a.throws(() => f.get("http://example.com/"), TypeError);

            verify.hostileArgs(a, (arg) => new Fetcher(arg));
            verify.prototypeIntegrity(a, () => {
                using tmp = new Fetcher({ agent: "p/1" });
                tmp.stats();
            });
        });
    });

    c.fn("get", (t) => {
        t.it("fetches, enforces robots.txt, retries, chases redirects, revalidates ETags, and uses CookieJar", async (a) => {
            const srv = createScrapeServer();
            try {
                const jar = new CookieJar();
                using f = new Fetcher({
                    agent: "SpecBot/1.0",
                    allowPrivateHosts: true,
                    minDelayMs: 0,
                    retries: 2,
                    maxRedirects: 2,
                    maxBodyBytes: 1024,
                    revalidate: true,
                    robots: true,
                    robotsTtlMs: 60000,
                    cookieJar: jar,
                    headers: { "x-custom": "hello-hdr" },
                });

                // Basic GET + X-Robots-Tag + Link canonical + Set-Cookie
                const r1 = await f.get(srv.base + "/hello");
                a.expect(r1.status).toBe(200);
                a.expect(r1.ok).toBe(true);
                a.expect(r1.body).toBe("hello-scrape");
                a.expect(r1.bodyBytes).toBeInstanceOf(ArrayBuffer);
                a.expect(r1.url).toBe(srv.base + "/hello");
                a.expect(r1.fromCache).toBe(false);
                a.expect(r1.notModified).toBe(false);
                a.expect(r1.headers["x-got-header"]).toBe("hello-hdr");
                a.expect(r1.robotsDirectives).toEqual(["noindex", "nofollow"]);
                a.expect(r1.canonicalUrl).toBe(srv.base + "/canonical-hello");

                // Second GET sends stored cookie from CookieJar
                const r1b = await f.get(srv.base + "/hello");
                a.expect(r1b.headers["x-got-cookie"]).toContain("sid=abc123");

                // Robots-disallowed URL is skipped
                const rBlocked = await f.get(srv.base + "/private/secret");
                a.expect(rBlocked.status).toBe(0);
                a.expect(f.stats().skippedByRobots).toBeGreaterThanOrEqual(1);

                // Conditional GET / ETag revalidation
                const rEtag1 = await f.get(srv.base + "/etag");
                a.expect(rEtag1.status).toBe(200);
                a.expect(rEtag1.body).toBe("cached-payload-12345");
                const rEtag2 = await f.get(srv.base + "/etag");
                a.expect(rEtag2.status).toBe(304);
                a.expect(rEtag2.notModified).toBe(true);
                a.expect(rEtag2.fromCache).toBe(true);
                a.expect(rEtag2.body).toBe("cached-payload-12345");
                a.expect(f.stats().revalidated).toBeGreaterThanOrEqual(1);
                a.expect(f.stats().savedBytes).toBeGreaterThanOrEqual(20);

                // Retry on 503
                srv.resetRetry();
                const rFlaky = await f.get(srv.base + "/flaky");
                a.expect(rFlaky.status).toBe(200);
                a.expect(rFlaky.body).toBe("recovered");
                a.expect(f.stats().retried).toBeGreaterThanOrEqual(1);

                // Redirect chase
                const rRedir = await f.get(srv.base + "/redir1");
                a.expect(rRedir.status).toBe(200);
                a.expect(rRedir.url).toBe(srv.base + "/hello");

                // Redirect loop hits maxRedirects
                await a.rejects(() => f.get(srv.base + "/loop"));

                // Response body exceeding maxBodyBytes rejects
                await a.rejects(() => f.get(srv.base + "/big"));

                // Injected mock client tests https -> http downgrade gate
                const mockClient = {
                    async request(_method, url) {
                        if (url === "https://pub.example/start") {
                            return {
                                status: 302,
                                statusText: "Found",
                                ok: false,
                                headers: { location: "http://pub.example/plain" },
                                contentType: "text/plain",
                                body: "",
                                bodyBytes: new ArrayBuffer(0),
                            };
                        }
                        return {
                            status: 200,
                            statusText: "OK",
                            ok: true,
                            headers: {},
                            contentType: "text/plain",
                            body: "downgraded",
                            bodyBytes: new TextEncoder().encode("downgraded").buffer,
                        };
                    },
                };
                using fStrict = new Fetcher({
                    agent: "SpecBot/1.0",
                    client: mockClient,
                    robots: false,
                    minDelayMs: 0,
                    allowInsecureDowngrade: false,
                });
                await a.rejects(() => fStrict.get("https://pub.example/start"));

                using fAllowDown = new Fetcher({
                    agent: "SpecBot/1.0",
                    client: mockClient,
                    robots: false,
                    minDelayMs: 0,
                    allowInsecureDowngrade: true,
                });
                const rDown = await fAllowDown.get("https://pub.example/start");
                a.expect(rDown.status).toBe(200);
                a.expect(rDown.body).toBe("downgraded");
            } finally {
                srv.app.close();
            }
        });
    });

    c.fn("getStream", (t) => {
        t.it("streams response body, enforces robots skip, and rejects oversized Content-Length", async (a) => {
            const srv = createScrapeServer();
            try {
                using f = new Fetcher({
                    agent: "SpecBot/1.0",
                    allowPrivateHosts: true,
                    minDelayMs: 0,
                    maxBodyBytes: 1024,
                    robots: true,
                });

                using st = await f.getStream(srv.base + "/hello");
                a.expect(st.status).toBe(200);
                a.expect(st.ok).toBe(true);
                a.expect(st.url).toBe(srv.base + "/hello");
                const txt = await readStreamText(st.body);
                a.expect(txt).toBe("hello-scrape");
                st.close();
                a.expect(st.closed).toBe(true);

                using skipped = await f.getStream(srv.base + "/private/secret");
                a.expect(skipped.status).toBe(0);
                a.expect(skipped.skippedByRobots).toBe(true);
                a.expect(await readStreamText(skipped.body)).toBe("");

                await a.rejects(() => f.getStream(srv.base + "/big"), RangeError);
            } finally {
                srv.app.close();
            }
        });
    });
});

// ============================================================================
// Crawl
// ============================================================================
m.cls("Crawl", (c) => {
    c.fn("start", (t) => {
        t.it("crawls with baseField, relField nofollow, robotsField nofollow, canonicalField, and concurrency", async (a) => {
            const srv = createScrapeServer();
            try {
                using f = new Fetcher({
                    agent: "SpecBot/1.0",
                    allowPrivateHosts: true,
                    minDelayMs: 0,
                    robots: false,
                });
                const ex = new Extractor(
                    {
                        title: { sel: new Selector("title"), trim: true },
                        links: { sel: new Selector("a"), attr: "href", all: true },
                        rels: { sel: new Selector("a"), attr: "rel", all: true },
                        base: { sel: new Selector("base"), attr: "href" },
                        canonical: { sel: new Selector('link[rel="canonical"]'), attr: "href" },
                        metaRobots: { sel: new Selector('meta[name="robots"]'), attr: "content" },
                    },
                    { text: htmlText },
                );

                using crawl = new Crawl(f, {
                    maxPages: 10,
                    maxDepth: 2,
                    sameHost: true,
                    linkField: "links",
                    baseField: "base",
                    canonicalField: "canonical",
                    relField: "rels",
                    robotsField: "metaRobots",
                    concurrency: 2,
                });
                const chained = crawl.start(srv.base + "/crawl/index", ex, htmlParse);
                a.expect(chained).toBe(crawl);

                const seen = [];
                for await (const page of crawl) {
                    seen.push(page);
                }
                const urls = seen.map((p) => p.url);
                a.expect(urls).toContain(srv.base + "/crawl/index");
                a.expect(urls).toContain(srv.base + "/crawl/p1");
                a.expect(urls).toContain(srv.base + "/crawl/p3");
                a.expect(urls).toContain(srv.base + "/crawl/p4");
                // p2 had rel="nofollow", p5 was linked from p3 which had meta robots nofollow
                a.expect(urls).not.toContain(srv.base + "/crawl/p2");
                a.expect(urls).not.toContain(srv.base + "/crawl/p5");

                const p1 = seen.find((p) => p.url === srv.base + "/crawl/p1");
                a.expect(p1.depth).toBe(1);
                a.expect(p1.status).toBe(200);
                a.expect(p1.value.title).toBe("Page 1");
                a.expect(p1.robots).toContain("noarchive");
            } finally {
                srv.app.close();
            }
        });
    });

    c.fn("resume", (t) => {
        t.it("serializes and resumes remaining frontier via pages() and next()", async (a) => {
            const srv = createScrapeServer();
            try {
                const makeEx = () =>
                    new Extractor(
                        {
                            title: { sel: new Selector("title"), trim: true },
                            links: { sel: new Selector("a"), attr: "href", all: true },
                            base: { sel: new Selector("base"), attr: "href" },
                        },
                        { text: htmlText },
                    );

                using f1 = new Fetcher({ agent: "SpecBot/1.0", allowPrivateHosts: true, minDelayMs: 0, robots: false });
                using c1 = new Crawl(f1, {
                    maxPages: 5,
                    maxDepth: 2,
                    linkField: "links",
                    baseField: "base",
                    concurrency: 1,
                }).start(srv.base + "/crawl/index", makeEx(), htmlParse);

                const first = await c1.next();
                a.expect(first.done).toBe(false);
                a.expect(first.value.url).toBe(srv.base + "/crawl/index");

                const snapshot = c1.serialize();
                a.expect(typeof snapshot).toBe("string");
                c1.close();
                a.expect(c1.closed).toBe(true);

                using f2 = new Fetcher({ agent: "SpecBot/1.0", allowPrivateHosts: true, minDelayMs: 0, robots: false });
                using c2 = Crawl.resume(f2, snapshot, makeEx(), htmlParse);
                const rest = [];
                for await (const page of c2.pages()) {
                    rest.push(page.url);
                }
                a.expect(rest.length).toBeGreaterThanOrEqual(3);
                a.expect(rest).not.toContain(srv.base + "/crawl/index");
                a.expect(rest).toContain(srv.base + "/crawl/p1");

                c2.dispose();
                a.expect(c2.closed).toBe(true);
            } finally {
                srv.app.close();
            }
        });

        t.it("validates options, handles hostile args, and preserves prototype integrity", (a) => {
            using f = new Fetcher({ agent: "SpecBot/1.0" });
            verify.rejectsAll(
                a,
                (opts) => new Crawl(f, opts),
                [{ concurrency: 0 }, { concurrency: 17 }, { unknownOpt: 1 }],
            );
            verify.rejectsAll(a, (state) => Crawl.resume(f, state), [null, "", "{bad json", "{}"]);
            verify.hostileArgs(a, (arg) => new Crawl(arg));
            verify.prototypeIntegrity(a, () => {
                using cr = new Crawl(f);
                a.throws(() => cr.serialize(), TypeError);
            });
        });
    });
});

// ============================================================================
// Sitemap
// ============================================================================
m.cls("Sitemap", (c) => {
    c.fn("parse", (t) => {
        t.it("parses urlset and sitemapindex in document order and rejects invalid inputs", (a) => {
            const urlset =
                '<?xml version="1.0"?><urlset>' +
                "<url><loc>https://example.test/1</loc></url>" +
                "<url><loc>https://example.test/2</loc></url>" +
                "</urlset>";
            a.expect(Sitemap.parse(urlset)).toEqual(["https://example.test/1", "https://example.test/2"]);

            const index =
                "<sitemapindex>" +
                "<sitemap><loc>https://example.test/s1.xml</loc></sitemap>" +
                "<sitemap><loc>https://example.test/s2.xml</loc></sitemap>" +
                "</sitemapindex>";
            a.expect(Sitemap.parse(index)).toEqual(["https://example.test/s1.xml", "https://example.test/s2.xml"]);

            verify.rejectsAll(a, (xml) => Sitemap.parse(xml), [null, undefined, 123]);
            verify.hostileArgs(a, (arg) => Sitemap.parse(arg));
            verify.prototypeIntegrity(a, () => {
                Sitemap.parse("<urlset></urlset>");
            });
        });
    });

    c.fn("list", (t) => {
        t.it("fetches and flattens sitemapindex one level with Fetcher or options bag and rejects non-2xx", async (a) => {
            const srv = createScrapeServer();
            try {
                using f = new Fetcher({
                    agent: "SpecBot/1.0",
                    allowPrivateHosts: true,
                    minDelayMs: 0,
                    robots: false,
                });
                const urlsFromFetcher = await Sitemap.list(srv.base + "/sitemap-index.xml", f);
                a.expect(urlsFromFetcher).toEqual([
                    "http://example.test/a1",
                    "http://example.test/a2",
                    "http://example.test/b1",
                ]);

                const urlsFromOpts = await Sitemap.list(srv.base + "/sitemap-a.xml", {
                    agent: "SpecBot/1.0",
                    allowPrivateHosts: true,
                    minDelayMs: 0,
                    maxBodyBytes: 65536,
                    retries: 1,
                    headers: { "x-sm": "1" },
                });
                a.expect(urlsFromOpts).toEqual(["http://example.test/a1", "http://example.test/a2"]);

                await a.rejects(() => Sitemap.list(srv.base + "/sitemap-404.xml", f), RangeError);
                a.throws(() => Sitemap.list(srv.base + "/sitemap-a.xml", { unknownOpt: 1 }), TypeError);
            } finally {
                srv.app.close();
            }
        });
    });
});

await m.run();
