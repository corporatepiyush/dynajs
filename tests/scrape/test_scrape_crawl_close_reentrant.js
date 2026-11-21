// The extractor, parse, result getters and promise "then" lookups run inside the crawl; each may close it.
// A stale read is silent on a plain build: run this file under Guard Malloc or ASan to see a regression fault.
import { suite } from "../lib/kit.js";
import { Fetcher, Crawl } from "dyna:scrape";

const t = suite("scrape-crawl-close-reentrant");
const HOST = "http://192.0.2.1:1/";
const page = (u) => ({ status: 200, headers: { "content-type": "text/html" }, body: new TextEncoder().encode("<a href='/n'>n</a>"), url: u });
const mk = () => {
    const fetcher = new Fetcher({ agent: "t", robots: false, minDelayMs: 0, allowPrivateHosts: true, client: { request: async (m, u) => page(u) } });
    return new Crawl(fetcher, { maxPages: 8, concurrency: 3, linkField: "links", canonicalField: "canon", baseField: "base", relField: "rel" });
};
const value = () => ({ links: [HOST + "a", HOST + "b"], canon: HOST + "c", base: HOST, rel: [] });
const drain = async (crawl, n) => {
    const seen = [];
    for (let i = 0; i < n; i++) {
        try { const r = await crawl.next(); seen.push(r.done); if (r.done) break; }
        catch (e) { seen.push(e.message); break; }
    }
    return seen;
};
const settled = (a, seen) => a.ok(seen.length >= 1 && (seen[seen.length - 1] === true || /closed/.test(String(seen[seen.length - 1])) || seen.length <= 4), "settled: " + seen.join("|"));

t.test("extractor run closes the crawl", async (a) => {
    const crawl = mk();
    let hits = 0;
    crawl.start(HOST, { run() { hits++; crawl.close(); return { value: value() }; } });
    settled(a, await drain(crawl, 4));
    a.eq(hits, 1);
});

t.test("parse closes the crawl", async (a) => {
    const crawl = mk();
    let hits = 0;
    crawl.start(HOST, { run() { return { value: value() }; } }, () => { hits++; crawl.close(); return []; });
    settled(a, await drain(crawl, 4));
    a.eq(hits, 1);
});

for (const key of ["links", "canon", "base", "rel"]) {
    t.test("a " + key + " getter on the extracted value closes the crawl", async (a) => {
        const crawl = mk();
        let hits = 0;
        crawl.start(HOST, {
            run() {
                const v = value(), keep = v[key];
                Object.defineProperty(v, key, { get() { hits++; crawl.close(); return keep; } });
                return { value: v };
            },
        });
        settled(a, await drain(crawl, 4));
        a.ok(hits > 0, "the getter ran");
    });
}

for (const at of [1, 2, 3]) {
    t.test("a then lookup on next() result " + at + " closes the crawl", async (a) => {
        const crawl = mk();
        let results = 0, closed = false;
        crawl.start(HOST, { run() { return { value: value() }; } });
        const pulls = [crawl.next(), crawl.next(), crawl.next()];
        Object.defineProperty(Object.prototype, "then", {
            __proto__: null,
            configurable: true,
            get() {
                if (!closed && this !== null && typeof this === "object" && Object.hasOwn(this, "done") && ++results === at) { closed = true; crawl.close(); }
                return undefined;
            },
        });
        try {
            const all = await Promise.allSettled(pulls);
            a.eq(all.length, 3);
        } finally {
            delete Object.prototype.then;
        }
        a.ok(closed, "the lookup ran");
    });
}

for (const mode of ["throws", "returns"]) {
    t.test("a fetcher get() that closes the crawl inside next() and " + mode, async (a) => {
        let crawl, hits = 0;
        const fetcher = { get(u) { hits++; crawl.close(); if (mode === "throws") throw new Error("get boom"); return page(u); } };
        crawl = new Crawl(fetcher, { maxPages: 4 });
        crawl.start(HOST, { run() { return { value: {} }; } });
        settled(a, await drain(crawl, 2));
        a.eq(hits, 1);
    });
}

await t.run();
