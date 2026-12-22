// covers: contract dyna:url.URL -- URL parsing and setters, URLSearchParams and punycode consistency, and references for params and punycode
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as U from "dyna:url";
import "./data_url.js";
import { load } from "../lib/memory.js";

const t = suite("url-vectors-parametric-URL");
const D = load("url/url");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);
const FIELDS = ["href", "origin", "protocol", "username", "password", "host", "hostname", "port", "pathname", "search", "hash"];
const get = (u) => FIELDS.map((k) => u[k]);

// no expected values here: whatever parses must be stable, and the parts must agree with each other
const stable = (a, u, m) => {
    const again = U.URL.parse(u.href);
    if (!a.ok(again !== null, "href does not reparse " + m + " " + u.href)) return false;
    return a.ok(JSON.stringify(get(again)) === JSON.stringify(get(u)), "reparse changes " + m + " " + JSON.stringify(get(u)) + " into " + JSON.stringify(get(again)));
};

t.test("constructor, parse, canParse and join agree; a parsed URL is a fixed point", (a) => {
    for (const [input, base] of part(D.parses)) {
        const m = JSON.stringify(input) + (base === null ? "" : " base " + JSON.stringify(base));
        const args = base === null ? [input] : [input, base];
        const p = U.URL.parse(...args);
        a.eq(U.URL.canParse(...args), p !== null, "canParse " + m);
        if (p === null) { a.throws(() => new U.URL(...args), TypeError, "constructor " + m); continue; }
        a.eq(new U.URL(...args).href, p.href);
        a.eq(p.toString(), p.href); a.eq(p.toJSON(), p.href);
        if (base !== null) a.eq(U.URL.join(base, input), p.href, "join " + m);
        a.ok(p.href.startsWith(p.protocol), "scheme of " + p.href);
        a.eq(p.host, p.hostname + (p.port ? ":" + p.port : ""), "host " + m);
        stable(a, p, m);
    }
});

t.test("after every setter the URL is still a fixed point", (a) => {
    for (const [input, steps] of part(D.setters)) {
        const u = U.URL.parse(input);
        if (!u) continue;
        for (const [i, [key, value]] of steps.entries()) {
            u[key] = value;
            if (!stable(a, u, JSON.stringify(input) + " " + JSON.stringify(steps.slice(0, i + 1)))) break;
        }
    }
});

await t.run();
