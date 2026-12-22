// covers: integration c:src/builtins/builtin-string.c -- String.prototype extensions: nil receivers, hostile arguments,
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import "./data_ext_string.js";
import { load } from "../lib/memory.js";

const t = suite("ext-string-worst-case");
const NAMES = [...new Set(load("esworst/ext_string").map((c) => c.m.replace(" base", "")))]
    .concat("humanize", "titleize", "parameterize", "pluralize", "singularize", "stripTags", "removeTags", "format", "truncate", "truncateOnWord", "lazy", "forEach", "wrapAnsi", "displayWidth", "unescapeHTML");
const INPUTS = ["", "a", "\0", "a\0b", "\ud800", "\udc00\ud800", "😀", "&#1114112;&#x110000;&#0;&amp", "%", "%zz", "%C3", "====", "<a <b <c", "{0}{", "}}{{", "\x1b[", "\x1b]", " ".repeat(5000), "a".repeat(20000), "<".repeat(5000)];

t.test("null and undefined receivers are TypeError", (a) => {
    for (const name of NAMES) for (const recv of [null, undefined]) a.throws(() => String.prototype[name].call(recv, 1, 1), TypeError, name + " on " + recv);
});

t.test("damaged and huge text with odd arguments returns or throws an Error", (a) => {
    const picks = words("esworst/ext_string_hostile", sanScale(8, 3), 4), ARGS = [undefined, null, 0, -1, 2, 37, 1.5, NaN, Infinity, "", "a", "\0", "<", {}, () => "x", () => { throw new EvalError("cb"); }, Symbol("s"), 1n, throwingCoercer(new URIError("c"))];
    for (const name of NAMES) {
        for (const s of INPUTS) {
            for (const [p, q, r, n] of picks) {
                const args = [ARGS[p % ARGS.length], ARGS[q % ARGS.length], ARGS[r % ARGS.length]].slice(0, n % 4);
                // an endless pad is a request for that much memory
                if (name === "pad" && args[0] === Infinity) continue;
                returnsOrThrowsError(a, () => s[name](...args), name + " of " + JSON.stringify(s.slice(0, 20)));
            }
        }
    }
    for (const huge of [() => "a".pad(2 ** 40), () => "a".insert("b", 2 ** 40), () => "abc".first(1e300), () => "abc".shift(1e300), () => "a b".wrapAnsi(0), () => "a".splitN("", -1)]) returnsOrThrowsError(a, huge, "huge argument");
});

t.test("an empty kept suffix is in range: truncate to nothing from every side", (a) => {
    for (const s of ["a", "ab", "abc def", "漢字 x", "x".repeat(64)]) {
        for (let n = 0; n <= s.length + 1; n++) {
            for (const from of ["left", "middle", "right"]) {
                a.ok(typeof s.truncate(n, from, "") === "string", s + " truncate " + n + " " + from);
                a.ok(typeof s.truncateOnWord(n, from, "") === "string", s + " truncateOnWord " + n + " " + from);
            }
        }
        a.eq(s.truncate(0, "left", ""), "", "nothing kept: " + s);
    }
});

await t.run();
