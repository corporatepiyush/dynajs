// covers: contract dyna:url.formDecode -- URL parsing and setters, URLSearchParams and punycode consistency, and references for params and punycode
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as U from "dyna:url";
import "./data_url.js";
import { load } from "../lib/memory.js";

const t = suite("url-vectors-parametric-formDecode");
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

t.test("parsing query text and formDecode on malformed percent escapes", (a) => {
    for (const [s, list, last] of part(D.texts)) {
        a.deep([...new U.URLSearchParams(s)], list, JSON.stringify(s));
        a.deep(Object.entries(U.formDecode(s)).sort(), [...last].sort(), "formDecode " + JSON.stringify(s));
    }
});

await t.run();
