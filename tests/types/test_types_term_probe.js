// covers: contract dyna:term.*
// Each check pairs with a line of tests/types/term/term_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_term_probe");
import * as term from "dyna:term";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const grid = { a: [1, 2], b: ["x"] };
await throws("term sgr unknown style key", () => term.ansi.sgr({ bogus: true }));
await throws("term sgr depth 3", () => term.ansi.sgr({}, { depth: 3 }), RangeError);
await throws("term cursorMove direction", () => term.ansi.cursorMove("sideways", 1), TypeError);
await throws("term cursorTo string row", () => term.ansi.cursorTo("1", 1), TypeError);
await throws("term mode object", () => term.ansi.mode({}, true), TypeError);
await throws("term parse number", () => term.vtparse.parse(5), TypeError);
await throws("term parse maxOsc string", () => term.vtparse.parse("x", { maxOsc: "16" }), TypeError);
await throws("term lineedit unknown option", () => new term.lineedit.Editor({ bogus: true }), TypeError);
await throws("term lineedit mode", () => new term.lineedit.Editor({ mode: "nano" }), RangeError);
await throws("term lineedit maxBytes string", () => new term.lineedit.Editor({ maxBytes: "5" }), TypeError);
await throws("term lineedit bind command", () => new term.lineedit.Editor().bind("C-a", "nope"), RangeError);
await throws("term lineedit insert number", () => new term.lineedit.Editor().insert(5), TypeError);
await throws("term lineedit render string", () => new term.lineedit.Editor().render("5"), TypeError);
{ const le = new term.lineedit.Editor({ mode: "vi", multiline: true, maxBytes: 4096, history: { max: 10, dedupe: "all" }, complete: (b, a) => [b + a] }); ok((le.key("C-a") | le.insert("x") | le.paste("y") | le.set("abc", 1)) >= 0 && le.render(80, { promptWidth: 2, rows: 3 }).lines.length === 1, "term lineedit positive"); le.close(); }
ok(term.ansi.sgr({ fg: "#ff0000", bg: [1, 2, 3], underline: "curly", bold: true }, { depth: 8, colon: true }).length > 3, "term sgr positive");
ok(term.vtparse.parse(new Uint8Array(4), { c1: false, maxOsc: 64 }).length === 4, "term parse positive");
await throws("term grid put x string", () => new term.grid.Grid(2, 2).put("0", 0, "x"), TypeError);
await throws("term grid render cursor show", () => new term.grid.Screen(2, 2).render(new term.grid.Grid(2, 2), { cursor: "show" }), TypeError);
await throws("term prompt text without message", () => term.prompt.text({}), TypeError);
await throws("term prompt text unknown option", () => term.prompt.text({ message: "m", bogus: 1 }), TypeError);
await throws("term prompt select choices string", () => term.prompt.select({ message: "m", choices: "abc" }), TypeError);
await throws("term prompt number min string", () => term.prompt.number({ message: "m", min: "1" }), TypeError);
await throws("term prompt List labels string", () => new term.prompt.List("a"), TypeError);
await throws("term a11y set number", () => term.a11y.set(1), TypeError);
await throws("term prompt fuzzy items string", () => term.prompt.fuzzy("a", "abc"), TypeError);
{ const pl = new term.prompt.List(["a", "b"], { multiple: true }); ok(pl.setQuery("b") === 1 && term.prompt.fuzzy("ab", ["abc", "xyz"]).length === 1 && pl.render(20, 3).lines.length === 1, "term prompt positive"); }
await throws("term grid render not a grid", () => new term.grid.Screen(2, 2).render("x"), TypeError);
await throws("term format wrap without width", () => term.format.wrap("a"), TypeError);
await throws("term format node without label", () => term.format.tree({ children: [] }), TypeError);
await throws("term format box border", () => term.format.box("x", { border: "simple" }), RangeError);
{ const f = term.format; ok(f.wrap("a b", 10, { align: "justify", algorithm: "optimal", hard: false, indent: 1, hangingIndent: 2 })[0] === " a b" && f.box("x", { title: "t", width: 20, padding: 0, border: "double", align: "center", a11y: false }).startsWith("╔") && f.tree([{ label: "a", children: ["b"], style: { bold: true } }], { guides: "ascii", width: 20, overflow: "truncate", maxDepth: 3, a11y: false }).endsWith("`-- b\n"), "term format block positive"); }
await throws("term format boolean cell", () => term.format.table([[true]]), TypeError);
await throws("term format border name", () => term.format.table([["a"]], { border: "dotted" }), RangeError);
await throws("term format csv option", () => term.format.table([["a"]], { format: "csv" }), TypeError);
await throws("term format bar without total", () => new term.format.ProgressBar({}), TypeError);
await throws("term format bar value string", () => new term.format.ProgressBar({ total: 1 }).update("1"), TypeError);
{ const t = term.format.table([["a", 1, { text: "x", style: { fg: 1 } }]], { head: ["k", "n", { text: "s" }], border: "rounded", width: 40, overflow: "truncate", columns: [{ minWidth: 2, align: "center" }], a11y: false }); const b = new term.format.ProgressBar({ total: 3, label: "x", unicode: true, a11y: false }); ok(t.includes("╭") && term.format.table({ count: 10, row: (i) => [i] }, { offset: 2, limit: 3, a11y: false }) === "2\n3\n4\n" && typeof b.update(1) === "string" && new term.format.StatusLine({ width: 10, a11y: true, interval: 0, clock: () => 0 }).set("x") === "x\n", "term format positive"); }
await throws("term layout justify left", () => term.layout.solve({ justify: "left" }, { width: 5, height: 5 }), TypeError);
await throws("term layout width percent string", () => term.layout.solve({ children: [{ width: "50%" }] }, { width: 5, height: 5 }), TypeError);
ok(new term.grid.Screen(2, 1).render(new term.grid.Grid(2, 1), { sync: true, cursor: { x: 1, y: 0 }, profile: { depth: 8 } }).length > 3, "term grid positive");
ok(term.layout.solve({ direction: "column", gap: 1, children: [{ height: 3 }, { height: { fill: 2, min: 1, max: 10 }, border: ["top", "left"], padding: [0, 1, 0, 1] }, { height: { ratio: [1, 3] } }] }, { width: 80, height: 24 }).children.length === 3, "term layout positive");
await throws("term image format bgra", () => term.image.sixel({ width: 2, height: 2, data: new Uint8Array(16), format: "bgra" }), TypeError);
await throws("term image method x", () => term.image.sixel({ width: 2, height: 2, data: new Uint8Array(16) }, { method: "x" }), TypeError);
await throws("term image mode sextant", () => term.image.cells({ width: 2, height: 2, data: new Uint8Array(16) }, { mode: "sextant" }), TypeError);
await throws("term image bytes as image", () => term.image.sixel(new Uint8Array(16)), TypeError);
await throws("term image terminator esc", () => term.image.iterm2(new Uint8Array(40), { terminator: "esc" }), TypeError);
ok(term.image.sixel({ width: 2, height: 2, data: new Uint8Array(16) }, { colors: 16, method: "median", dither: "floyd" }).startsWith("\x1bP"), "term image positive");
print("test_types_term_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
