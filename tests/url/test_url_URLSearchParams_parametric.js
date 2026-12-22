// covers: contract dyna:url.URLSearchParams -- URL parsing and setters, URLSearchParams and punycode consistency, and references for params and punycode
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as U from "dyna:url";
import "./data_url.js";
import { load } from "../lib/memory.js";

const t = suite("url-vectors-parametric-URLSearchParams");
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

t.test("URLSearchParams operation sequences, serialisation and iteration", (a) => {
    for (const [i, c] of part(D.params).entries()) {
        const p = new U.URLSearchParams(c.init);
        for (const [op, k, v, out] of c.ops) {
            const m = "#" + i + " " + op + " " + JSON.stringify([k, v]);
            if (op === "append") p.append(k, v);
            else if (op === "delete") p.delete(k);
            else if (op === "deleteValue") p.delete(k, v);
            else if (op === "set") p.set(k, v);
            else if (op === "get") a.eq(p.get(k), out, m);
            else if (op === "getAll") a.deep(p.getAll(k), out, m);
            else if (op === "has") a.eq(p.has(k), out, m);
            else if (op === "hasValue") a.eq(p.has(k, v), out, m);
            else p.sort();
        }
        const m = "#" + i + " " + JSON.stringify(c.init) + " " + JSON.stringify(c.ops.map((o) => o.slice(0, 3)));
        a.deep([...p], c.list, m);
        a.eq(p.toString(), c.str, m);
        a.eq(p.size, c.list.length);
        a.deep(p.entriesArray(), c.list); a.deep(p.keysArray(), c.list.map((x) => x[0])); a.deep(p.valuesArray(), c.list.map((x) => x[1]));
        a.deep([...p.keys()], p.keysArray()); a.deep([...p.values()], p.valuesArray()); a.deep([...p.entries()], p.entriesArray());
        const seen = [];
        p.forEach((v, k, self) => { seen.push([k, v]); a.ok(self === p); });
        a.deep(seen, c.list);
        a.deep([...new U.URLSearchParams(p.toString())], c.list, "reparse " + m);
        a.deep([...new U.URLSearchParams(p)], c.list, "copy " + m);
    }
});

await t.run();
