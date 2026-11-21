// timeout: 600
// covers: contract dyna:scrape.Fetcher dyna:scrape.Crawl -- reentrancy sweep (tests/lib/check_reentry.js) over an
// in-process client object: options, headers, the client's response, the extractor and its result close, mutate or
// detach mid-call.
import { reentry } from "../lib/check_reentry.js";
import { Fetcher, Crawl } from "dyna:scrape";

const HOST = "http://192.0.2.1:1/";
const quiet = (fn) => { try { const r = fn(); if (r && typeof r.then === "function") r.then(undefined, () => {}); } catch (e) {} };
const body = (h) => h.buf(new TextEncoder().encode("<a href='/n'>n</a>"));
const client = (h, bytes) => ({
    request: h.w("client.request", async (m, u) => h.w("response", { status: 200, headers: { "content-type": "text/html", etag: "\"e\"" }, body: bytes, url: u })),
});
const opts = (h, extra) => ({ agent: "t", robots: false, minDelayMs: 0, allowPrivateHosts: true, ...extra });

await reentry("test_scrape_reentry", {
    "Fetcher options and get": async (h) => {
        const bytes = body(h);
        let f = null;
        return {
            run: async () => {
                f = new Fetcher(h.w("opts", opts(h, { client: client(h, bytes), headers: { "x-a": "1" }, retries: 1, maxRedirects: 2, maxBodyBytes: 65536, poolSize: 1, revalidate: true })));
                await f.get(h.str("url", HOST + "a"));
                h.hit("after-first");
                await f.get(HOST + "a");
                f.stats();
            },
            close: () => f && f.close(),
            actions: { again: () => f && f.get(HOST + "b") },
            expect: ["opts.headers", "client.request", "response.body", "after-first"],
        };
    },
    "Fetcher get behind a then on Object.prototype": async (h) => {
        const f = new Fetcher(opts(h, { client: client(h, body(h)) }));
        return { run: () => { h.armThen(); return f.get(HOST + "a"); }, close: () => f.close() };
    },
    "Crawl options, extractor and result": async (h) => {
        const f = new Fetcher(opts(h, { client: client(h, body(h)) }));
        let c = null;
        return {
            run: async () => {
                c = new Crawl(f, h.w("crawl", { maxPages: 4, maxDepth: 2, sameHost: true, linkField: "links", baseField: "base", canonicalField: "canon", relField: "rel", concurrency: 2 }));
                c.start(h.str("seed", HOST), h.w("extractor", {
                    run: () => h.w("result", { value: { links: [HOST + "a", HOST + "b"], base: HOST, canon: HOST + "c", rel: [] } }),
                }));
                for (let i = 0; i < 4; i++) {
                    const r = await c.next();
                    h.hit("page");
                    if (r.done) break;
                }
                c.serialize();
                c.pages();
            },
            close: () => c && c.close(),
            actions: { fetcherclose: () => f.close(), next: () => c && c.next(), serialize: () => c && c.serialize() },
            cleanup: () => { quiet(() => c && c.close()); quiet(() => f.close()); },
            expect: ["crawl.maxPages", "extractor.run", "result.value", "result.value.links", "page"],
        };
    },
    "Crawl.resume": async (h) => {
        const f = new Fetcher(opts(h, { client: client(h, body(h)) }));
        const first = new Crawl(f, { maxPages: 4, linkField: "links" });
        first.start(HOST, { run: () => ({ value: { links: [HOST + "a", HOST + "b"] } }) });
        await first.next();
        const state = first.serialize();
        first.close();
        let c = null;
        return {
            run: async () => {
                c = Crawl.resume(f, state, h.w("extractor", { run: () => h.w("result", { value: { links: [] } }) }));
                await c.next();
            },
            close: () => c && c.close(),
            actions: { fetcherclose: () => f.close() },
            cleanup: () => { quiet(() => c && c.close()); quiet(() => f.close()); },
        };
    },
});
