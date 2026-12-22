// covers: contract dyna:http.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as H from "dyna:http";

const t = suite("http-parsers-parametric");
const tr = createTracker("http-parsers");

t.test("contentType, negotiate, range, cookie, eTag, multipart parametric round-trips", (a) => {
    const rng = makeRng(2606);
    const types = ["text", "application", "image", "audio", "multipart"];
    const subs = ["plain", "json", "html", "octet-stream", "vnd.api+json"];

    for (let i = 0; i < sanScale(120, 40); i++) {
        const tp = types[rng.int(types.length)];
        const sb = subs[rng.int(subs.length)];
        const charset = i % 2 === 0 ? "utf-8" : "iso-8859-1";
        const formatted = H.contentTypeFormat({ type: tp, subtype: sb, parameters: { charset } });
        const parsed = H.contentTypeParse(formatted);
        a.eq(parsed.type, tp);
        a.eq(parsed.subtype, sb);
        a.eq(parsed.parameters.charset, charset);

        const size = 100 + rng.int(10000);
        const start = rng.int(size - 10);
        const end = start + rng.int(size - start);
        const ranges = H.rangeParse(`bytes=${start}-${end}`, size);
        a.eq(ranges.length, 1);
        a.eq(ranges[0].start, start);
        a.eq(ranges[0].end, end);

        const cname = "k" + i;
        const cval = "v" + rng.int(99999);
        const serialized = H.cookieSerialize(cname, cval, { maxAge: 60, path: "/", sameSite: "Lax", secure: true, httpOnly: true });
        a.ok(serialized.startsWith(`${cname}=${cval}`) && serialized.includes("HttpOnly") && serialized.includes("Secure"));
        a.eq(H.cookieSerialize(cname, cval), `${cname}=${cval}`);
        const cParsed = H.cookieParse(`a=1; ${cname}=${cval}; a=2`);
        a.eq(cParsed[cname], cval);
        a.eq(cParsed.a, "2");
        tr.hitN("random", 3, "ct/range/cookie");
    }

    a.eq(H.contentTypeParse("not-valid"), null);
    a.eq(H.negotiate("text/html;q=0.5, application/json;q=0.9", ["text/html", "application/json"]), "application/json");
    a.eq(H.negotiate("text/html;q=0", ["text/html"]), null);
    a.eq(H.negotiateToken("gzip;q=0.8, br;q=1.0", ["gzip", "br"]), "br");
    a.eq(H.negotiateToken("*", ["deflate", "gzip"]), "deflate");
    a.throws(() => H.negotiate("text/html", [123]), TypeError);

    a.eq(H.rangeParse("bytes=500-600", 100), "unsatisfiable");
    a.eq(H.rangeParse("invalid", 100), null);
    a.deep(H.rangeParse("bytes=-10", 100), [{ start: 90, end: 99 }]);

    a.eq(H.eTagMatch('W/"abc", "def"', '"abc"'), true);
    a.eq(H.eTagMatch("*", '"anything"'), true);
    a.eq(H.eTagMatch('"xyz"', '"abc"'), false);
    a.throws(() => H.cookieSerialize("a", "b", { bogus: 1 }), TypeError);

    for (let i = 0; i < sanScale(40, 15); i++) {
        const bin = rng.bytes(1 + rng.int(32));
        const strVal = "val_" + i;
        const { body, contentType } = H.multipartFormat([
            { name: "field", value: strVal },
            { name: "file", filename: "a.bin", body: bin }
        ]);
        const parts = H.multipartParse(contentType, body);
        a.eq(parts.length, 2);
        a.eq(parts[0].name, "field");
        a.eq(new TextDecoder().decode(parts[0].body), strVal);
        a.eq(parts[1].filename, "a.bin");
        a.deep(parts[1].body, bin);
        tr.hitN("roundtrip", 2, "multipart");
    }
});

t.test("CookieJar, SSEParser chunk-split sweeps, and WHATWG re-exports", (a) => {
    const jar = new H.CookieJar({ maxCookies: 50 });
    a.eq(jar.size, 0);
    a.eq(jar.setCookie("https://example.com/app/page", "sid=abc; Path=/app; Secure"), "stored");
    a.eq(jar.setCookie("https://example.com/", "root=1; Path=/"), "stored");
    a.eq(jar.setCookie("http://example.com/", "__Secure-bad=1"), "ignored");
    a.eq(jar.setCookie("https://example.com/", "__Host-ok=9; Path=/; Secure"), "stored");
    a.eq(jar.size, 3);
    const hdr = jar.cookieHeader("https://example.com/app/sub");
    a.ok(hdr.startsWith("sid=abc"));
    a.ok(hdr.includes("__Host-ok=9"));
    a.eq(jar.cookieHeader("http://example.com/app/sub").includes("sid=abc"), false);
    a.eq(jar.setCookie("https://example.com/app/page", "sid=; Path=/app; Max-Age=0"), "deleted");
    a.eq(jar.size, 2);
    a.eq(jar.storeResponse("https://example.com/", { "set-cookie": "x=1\ny=2" }), 2);
    a.eq(jar.size, 4);
    jar.clear();
    a.eq(jar.size, 0);
    jar.close();
    a.eq(jar.closed, true);

    const rng = makeRng(2607);
    const sseText = ":comment\nid: 1\nevent: update\nretry: 1500\ndata: line1\ndata: line2\n\nid: 2\ndata: solo\n\n";
    const sseBytes = new TextEncoder().encode(sseText);
    for (let i = 0; i < sanScale(60, 20); i++) {
        const parser = new H.SSEParser({ maxEventBytes: 4096 });
        const events = [];
        let pos = 0;
        while (pos < sseBytes.length) {
            const step = i === 0 ? 1 : (1 + rng.int(16));
            events.push(...parser.feed(i % 2 === 0 ? sseBytes.subarray(pos, pos + step) : sseText.slice(pos, pos + step)));
            pos += step;
        }
        a.eq(events.length, 2);
        a.eq(events[0].event, "update");
        a.eq(events[0].id, "1");
        a.eq(events[0].retry, 1500);
        a.eq(events[0].data, "line1\nline2");
        a.eq(events[1].event, "message");
        a.eq(events[1].data, "solo");
        a.eq(parser.lastEventId, "2");
        parser.reset();
        a.eq(parser.lastEventId, "");
        parser.close();
        tr.hitN("random", 2, "SSEParser");
    }

    const tinySse = new H.SSEParser({ maxEventBytes: 64 });
    a.throws(() => tinySse.feed("data: " + "x".repeat(200) + "\n\n"), RangeError);
    tinySse.close();
    a.throws(() => new H.SSEParser({ bogus: 1 }), TypeError);

    a.eq(H.Request, globalThis.Request);
    a.eq(H.Response, globalThis.Response);
    a.eq(H.Headers, globalThis.Headers);
    a.eq(H.AbortController, globalThis.AbortController);
    a.eq(H.AbortSignal, globalThis.AbortSignal);
    a.eq(H.FormData, globalThis.FormData);
    tr.hitN("edge", 25, "CookieJar/WHATWG");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
