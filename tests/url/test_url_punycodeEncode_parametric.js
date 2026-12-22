// covers: contract dyna:url.punycodeEncode -- URL parsing and setters, URLSearchParams and punycode consistency, and references for params and punycode
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as U from "dyna:url";
import "./data_url.js";
import { load } from "../lib/memory.js";

const t = suite("url-vectors-parametric-punycodeEncode");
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

t.test("punycodeEncode and punycodeDecode", (a) => {
    for (const [s, enc] of part(D.puny)) {
        a.eq(U.punycodeEncode(s), enc, JSON.stringify(s));
        if (new TextEncoder().encode(enc).length <= 1024) a.eq(U.punycodeDecode(enc), s, "decode " + enc);
    }
});

await t.run();
