// covers: integration c:src/builtins/builtin-string.c -- String.prototype extensions against reference implementations
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";

const t = suite("ext-string-parametric-extra");
t.test("forms the docs leave open: consistency properties only", (a) => {
    const list = inputs("esworst/ext_string_open", sanScale(3000, 600), (rng) => {
        const A = ["a", "B", " ", "_", "-", "<", ">", "/", "&", ";", "#", "x", "é", "😀", "\n", "\x1b[1m", "p", "=", "\""];
        let s = "";
        for (let k = rng.int(20); k > 0; k--) s += rng.pick(A);
        return { s, n: rng.int(24), from: rng.pick(["left", "middle", "right"]), width: 1 + rng.int(12) };
    });
    for (const { s, n, from, width } of list) {
        a.eq(s.escapeHTML().unescapeHTML(), s, "unescape reverses escape " + JSON.stringify(s));
        for (const m of ["humanize", "titleize", "parameterize", "pluralize", "singularize", "stripTags", "removeTags", "format"]) a.eq(typeof s[m](), "string", m + " " + JSON.stringify(s));
        for (const m of ["truncate", "truncateOnWord"]) {
            const out = s[m](n, from, "~");
            a.ok(s.length > n || out === s, m + " keeps a short string " + JSON.stringify(s));
            a.ok(out.length <= Math.max(n + 1, s.length), m + " length " + JSON.stringify(s));
        }
        a.eq(s.lazy().toArray().join(""), s);
        const seen = [];
        s.forEach((c) => seen.push(c));
        a.eq(seen.join(""), s, "forEach visits every character");
        const wrapped = s.wrapAnsi(width, { hard: true, trim: false });
        a.ok(wrapped.stripAnsi().split("\n").every((l) => l.displayWidth() <= width || l.graphemes().length === 1), "wrap width " + width + " " + JSON.stringify(s));
        a.eq(wrapped.stripAnsi().replace(/\n/g, ""), s.stripAnsi().replace(/\n/g, ""), "wrap keeps the text " + JSON.stringify(s));
    }
    a.eq("Hello {0} and {name} {{x}} {gone}".format("A"), "Hello A and  {x} ");
    a.eq("{a}{b}".format({ a: 1, b: "two" }), "1two");
    a.eq("{toString}{__proto__}".format({}), "", "only own properties are read");
    for (const [s, w] of [["", 0], ["abc", 3], ["中文", 4], ["a\tb\n", 2], ["\x1b[31mred\x1b[0m", 3], ["e\u0301", 1], ["\ud800", 1]]) a.eq(s.displayWidth(), w, "width of " + JSON.stringify(s));
});

await t.run();
