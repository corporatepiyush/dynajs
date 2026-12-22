// covers: contract dyna:url.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as U from "dyna:url";

const t = suite("url-parametric");
const tr = createTracker("url");

t.test("URL constructor, static parse/canParse/join, getters & setters", (a) => {
    const u = new U.URL("https://user:pass@Example.COM:443/a/b/../c?k=1&k=2#frag");
    a.eq(u.protocol, "https:");
    a.eq(u.username, "user");
    a.eq(u.password, "pass");
    a.eq(u.hostname, "example.com");
    a.eq(u.port, "");
    a.eq(u.host, "example.com");
    a.eq(u.pathname, "/a/c");
    a.eq(u.search, "?k=1&k=2");
    a.eq(u.hash, "#frag");
    a.eq(u.origin, "https://example.com");
    a.eq(u.toString(), u.href);
    a.eq(u.toJSON(), u.href);

    u.protocol = "http:";
    a.eq(u.protocol, "http:");
    u.username = "u2";
    u.password = "p2";
    u.port = "8080";
    a.eq(u.host, "example.com:8080");
    u.hostname = "api.test";
    a.eq(u.host, "api.test:8080");
    u.host = "other.test:9000";
    a.eq(u.hostname, "other.test");
    a.eq(u.port, "9000");
    u.pathname = "/v1/items";
    a.eq(u.pathname, "/v1/items");
    u.search = "?x=9";
    a.eq(u.search, "?x=9");
    u.hash = "#top";
    a.eq(u.hash, "#top");
    u.searchParams.append("y", "2");
    a.eq(u.search, "?x=9&y=2");
    u.searchParams = new U.URLSearchParams([["z", "3"]]);
    a.eq(u.search, "?z=3");

    const rel = new U.URL("../next?a=1", "https://example.com/dir/page.html");
    a.eq(rel.href, "https://example.com/next?a=1");
    a.eq(U.URL.join("https://example.com/dir/page.html", "../next"), "https://example.com/next");
    a.eq(U.URL.canParse("https://example.com/"), true);
    a.eq(U.URL.canParse("not a url"), false);
    a.eq(U.URL.parse("not a url"), null);
    a.eq(U.URL.parse("/p", "https://a.test").href, "https://a.test/p");

    a.throws(() => new U.URL(), TypeError);
    a.throws(() => new U.URL("not a url"), TypeError);
    a.throws(() => new U.URL("https://a.test/" + "a".repeat(70000)), RangeError);
    a.throws(() => U.URL.join("bad", "x"), TypeError);
    tr.hitN("edge", 24, "URL");

    const rng = makeRng(2001);
    for (let i = 0; i < sanScale(140, 50); i++) {
        const host = `h${rng.int(100)}.example.test`;
        const port = rng.range(1000, 65000);
        const seg = rng.ascii(rng.range(1, 10)).replace(/[^a-zA-Z0-9_-]/g, "x");
        const built = new U.URL(`https://${host}:${port}/${seg}?q=${i}#f${i}`);
        a.eq(built.hostname, host);
        a.eq(built.port, String(port));
        a.eq(built.pathname, "/" + seg);
        a.eq(built.searchParams.get("q"), String(i));
        a.eq(new U.URL(built.href).href, built.href);
        tr.hit("random", "URL.roundtrip");
    }
});

t.test("URLSearchParams: all constructors, CRUD, sort, iterators, *Array helpers", (a) => {
    const p1 = new U.URLSearchParams("b=2&a=1&a=3");
    const p2 = new U.URLSearchParams([["b", "2"], ["a", "1"], ["a", "3"]]);
    const p3 = new U.URLSearchParams({ b: "2", a: "1" });
    const p4 = new U.URLSearchParams(p1);
    a.eq(p1.toString(), p2.toString());
    a.eq(p1.toString(), p4.toString());
    a.eq(p3.size, 2);

    a.eq(p1.size, 3);
    a.eq(p1.get("a"), "1");
    a.eq(p1.get("none"), null);
    a.deep(p1.getAll("a"), ["1", "3"]);
    a.eq(p1.has("a"), true);
    a.eq(p1.has("a", "3"), true);
    a.eq(p1.has("a", "9"), false);

    p1.append("c", "4");
    a.eq(p1.size, 4);
    p1.delete("a", "1");
    a.deep(p1.getAll("a"), ["3"]);
    p1.set("a", "10");
    a.deep(p1.getAll("a"), ["10"]);
    p1.sort();
    a.deep(p1.keysArray(), ["a", "b", "c"]);
    a.deep(p1.valuesArray(), ["10", "2", "4"]);
    a.deep(p1.entriesArray(), [["a", "10"], ["b", "2"], ["c", "4"]]);
    a.deep(Array.from(p1), [["a", "10"], ["b", "2"], ["c", "4"]]);
    a.deep(Array.from(p1.entries()), [["a", "10"], ["b", "2"], ["c", "4"]]);
    a.deep(Array.from(p1.keys()), ["a", "b", "c"]);
    a.deep(Array.from(p1.values()), ["10", "2", "4"]);

    const visited = [];
    p1.forEach((v, k, self) => { a.eq(self, p1); visited.push([k, v]); });
    a.deep(visited, [["a", "10"], ["b", "2"], ["c", "4"]]);
    p1.delete("b");
    a.eq(p1.has("b"), false);
    tr.hitN("edge", 18, "URLSearchParams");

    const rng = makeRng(2002);
    for (let i = 0; i < sanScale(120, 45); i++) {
        const pairs = Array.from({ length: rng.range(1, 6) }, (_, j) => [`k${j}`, rng.ascii(rng.range(0, 12))]);
        const sp = new U.URLSearchParams(pairs);
        const reparsed = new U.URLSearchParams(sp.toString());
        a.deep(reparsed.entriesArray(), pairs);
        tr.hit("random", "URLSearchParams.roundtrip");
    }
});

t.test("IDNA (domainToASCII/domainToUnicode), punycode, formEncode/formDecode, encodeURIComponentStrict", (a) => {
    const domains = [
        ["example.com", "example.com"],
        ["bücher.example", "xn--bcher-kva.example"],
        ["日本語.jp", "xn--wgv71a119e.jp"],
        ["café.fr", "xn--caf-dma.fr"],
    ];
    for (const [uni, asc] of domains) {
        a.eq(U.domainToASCII(uni), asc);
        a.eq(U.domainToASCII(uni, { strict: true }), asc);
        a.eq(U.domainToUnicode(asc), uni);
        tr.hitN("roundtrip", 2, "IDNA");
    }
    a.throws(() => U.domainToASCII("bad\uD800.com", { strict: true }), TypeError);
    a.throws(() => U.domainToASCII("a.com", { bogus: 1 }), TypeError);

    for (const s of ["bücher", "mañana", "日本語", "hello-123", "αβγ"]) {
        const enc = U.punycodeEncode(s);
        a.eq(U.punycodeDecode(enc), s);
        tr.hit("roundtrip", "punycode");
    }
    a.throws(() => U.punycodeEncode("a".repeat(1025)), Error);

    const rng = makeRng(2003);
    for (let i = 0; i < sanScale(140, 50); i++) {
        const obj = {
            a: rng.ascii(rng.range(0, 15)),
            b: String(rng.range(-999, 999)),
            u: undefined,
        };
        const enc = U.formEncode(obj);
        const dec = U.formDecode(enc);
        a.eq(dec.a, obj.a);
        a.eq(dec.b, obj.b);
        a.eq(dec.u, undefined);
        tr.hit("random", "formEncode/Decode");
    }

    const strict = U.encodeURIComponentStrict("a!'()~*b c");
    a.ok(strict.includes("%21") && strict.includes("%27") && strict.includes("%28") && strict.includes("%29") && strict.includes("%7E"));
    a.eq(decodeURIComponent(strict), "a!'()~*b c");

    for (let i = 0; i < sanScale(80, 30); i++) {
        const s = rng.ascii(rng.range(1, 20));
        a.eq(decodeURIComponent(U.encodeURIComponentStrict(s)), s);
        tr.hit("random", "encodeURIComponentStrict");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
