// covers: contract dyna:html.*
// Each check pairs with a line of tests/types/html/html_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_html_probe");
import * as sc from "dyna:scrape";
import * as html from "dyna:html";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const kinds = (r) => r.map((x) => x === null ? "null" : x && x.constructor ? x.constructor.name : typeof x).join();
{
    const root = html.htmlParse("<div><a href='/x'>hi</a><p class=n>42</p><p class=n>7</p><i>{\"j\":1}</i></div>");
    const Sel = (s) => new html.Selector(s);
    const X1 = (spec) => new sc.Extractor(spec, { text: html.htmlText });
    await throws("scrape sel string", () => X1({ a: { sel: "a" } }), TypeError);
    await throws("scrape field string", () => X1({ a: "a" }), TypeError);
    await throws("scrape as boolean", () => X1({ a: { sel: Sel("a"), as: "boolean" } }), TypeError);
    await throws("scrape unknown field key", () => X1({ a: { sel: Sel("a"), foo: 1 } }), TypeError);
    await throws("scrape spec string", () => new sc.Extractor("x"), TypeError);
    const r1 = X1({ title: { sel: Sel("a"), required: true, trim: true }, n: { sel: Sel(".n"), as: "number" }, all: { sel: Sel(".n"), all: true }, alln: { sel: Sel(".n"), all: true, as: "number" }, u: { sel: Sel("a"), attr: "href", as: "url" }, j: { sel: Sel("i"), as: "json" }, d: { sel: Sel("zz"), default: { x: [1, null, "s"] } }, miss: { sel: Sel("zz") } }).run(root, { base: "http://h/" });
    ok(r1.ok === true && r1.value.title === "hi" && r1.value.n === 42 && JSON.stringify(r1.value.all) === '["42","7"]' && JSON.stringify(r1.value.alln) === "[42,7]" && r1.value.u === "http://h/x" && r1.value.j.j === 1 && JSON.stringify(r1.value.d) === '{"x":[1,null,"s"]}' && r1.value.miss === undefined && r1.missing.length === 0, "scrape value kinds " + JSON.stringify(r1));
    const r2 = X1({ miss: { sel: Sel("zz"), required: true }, ok: { sel: Sel("a") } }).run(root);
    ok(r2.ok === false && r2.missing.join() === "miss" && r2.value.ok === "hi", "scrape required missing");
    ok(X1({ a: { sel: Sel("a"), as: "number" } }).run(root).value.a === undefined, "scrape failed coercion yields undefined");
}
// sqlite
{
    const s1 = new html.Sanitizer({ allow: { a: ["href"], b: true, i: false, p: [] } });
    ok(s1.clean("<a href='x' id=1>l</a><b class=z>b</b><i>i</i><p>p</p>") === '<a href="x">l</a><b>b</b><i>i</i><p>p</p>', "html allow array|boolean");
    await throws("html allow string", () => new html.Sanitizer({ allow: "x" }), TypeError);
    await throws("html allow null", () => new html.Sanitizer({ allow: null }), TypeError);
}
// mathx
print("test_types_html_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
