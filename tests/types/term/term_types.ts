// tests/types/term: compile-time contract of src/modules/term/term.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError proven by tests/types/test_types_runtime_probe.js.
import { ansi, vtparse, grid, layout, lineedit, image, prompt, a11y, format } from "dyna:term";
import type { TermStyle, TermProfile, VtEvent, VtParserOptions, GridCell, LayoutNode, LayoutResult } from "dyna:term";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const style: TermStyle = { fg: "#ff0000", bg: [1, 2, 3], underline: "curly", bold: true };
const profile: TermProfile = { depth: 8, colon: true };
const s: string = ansi.sgr(style, profile);
const p: string = ansi.paint("x", style);
const d = ansi.downsample("#fff", 8);
assert<Eq<typeof d, number | string | null>>();
ansi.cursorTo(1, 1);
ansi.cursorMove("up", 2);
ansi.mode("altScreen", true);
ansi.hyperlink("https://a.b", { id: "x", schemes: ["https"] });
ansi.clipboard(new Uint8Array(3), "c");
assert<Eq<typeof ansi.reset, "\x1b[0m">>();
// @ts-expect-error a style key is not free-form (unknown keys throw)
const bad: TermStyle = { bogus: true };
// @ts-expect-error depth is 0, 4, 8 or 24 (RangeError)
const badDepth: TermProfile = { depth: 3 };
// @ts-expect-error a direction is a name (TypeError)
ansi.cursorMove("sideways", 1);
// @ts-expect-error row and column are numbers (TypeError)
ansi.cursorTo("1", 1);
// @ts-expect-error a mode is a name or a number (TypeError)
ansi.mode({}, true);

const ev: VtEvent[] = vtparse.parse("a\x1b[1m", { c1: false, maxOsc: 64 });
const first = ev[0];
if (first.type === "text") assert<Eq<typeof first.text, string>>();
if (first.type === "csi") assert<Eq<typeof first.params, number[][]>>();
const opts: VtParserOptions = { maxDcs: 1024 };
const parser = new vtparse.Parser(opts);
const evs: VtEvent[] = parser.feed(new Uint8Array(4));
parser.end();
parser.reset();
parser.close();
const closed: boolean = parser.closed;
assert<Eq<typeof vtparse.maxFeedBytes, 262144>>();
// @ts-expect-error data is a string or a byte view (TypeError)
vtparse.parse(5);
// @ts-expect-error a limit is a number (TypeError)
vtparse.parse("x", { maxOsc: "16" });
const gr = new grid.Grid(10, 3, { ambiguousWide: true });
const nx: number = gr.put(0, 0, "hi", { bold: true }, { clip: { x: 0, y: 0, width: 5, height: 1 }, link: "https://a.b" });
gr.fill({ x: 0, y: 0, width: 2, height: 1 }, "#", null, { uri: "https://a.b", id: "i" });
const cell: GridCell = gr.cell(0, 0);
assert<Eq<typeof cell.width, 0 | 1 | 2>>();
const sc = new grid.Screen(10, 3);
const frame: string = sc.render(gr, { sync: true, cursor: { x: 1, y: 1 }, profile: { depth: 8 } });
const vm = new grid.VtModel(10, 3, { legacy: true });
vm.feed(frame);
const same: boolean = vm.grid().equals(gr);
gr.composite([{ grid: gr.copy(), x: 1, y: 0, z: 2, opaque: true }]);
assert<Eq<typeof grid.maxSide, 65535>>();
// @ts-expect-error x is a number (TypeError)
gr.put("0", 0, "x");
// @ts-expect-error cursor is keep, hide or a position (TypeError)
sc.render(gr, { cursor: "show" });
// @ts-expect-error the screen takes a grid (TypeError)
sc.render("x");
const tree: LayoutNode = { direction: "column", gap: 1, children: [{ height: 3 }, { height: { fill: 2, min: 1, max: 10 }, border: ["top", "left"], padding: [0, 1, 0, 1] }, { height: { ratio: [1, 3] } }] };
const laid: LayoutResult = layout.solve(tree, { width: 80, height: 24 });
assert<Eq<typeof laid.children, LayoutResult[]>>();
// @ts-expect-error a justify is a name (TypeError)
const badJustify: LayoutNode = { justify: "left" };
// @ts-expect-error a size is a number or an object (TypeError)
const badSize: LayoutNode = { width: "50%" };
const pix = new Uint8Array(16);
const sx: string = image.sixel({ width: 2, height: 2, data: pix }, { colors: 16, method: "median", dither: "floyd", background: [0, 0, 0] });
const cx: string = image.cells({ width: 2, height: 2, data: pix, format: "rgba" }, { mode: "braille", columns: 10, profile: { depth: 8 } });
const kx: string = image.kitty.transmit(pix, { width: 2, height: 2, id: 1, display: { columns: 4, z: -1 } });
const kd: string = image.kitty.remove({ what: "I", id: 1 });
const kh: string = image.kitty.placeholders({ id: 1, columns: 2, rows: 2, indexed: true });
const ix: string = image.iterm2(pix, { name: "a.png", width: "50%", terminator: "st" });
const info: { width: number; height: number } = image.info(pix);
assert<Eq<typeof image.maxPixels, 33554432>>();
// @ts-expect-error a format is rgb or rgba (TypeError)
image.sixel({ width: 2, height: 2, data: pix, format: "bgra" });
// @ts-expect-error a method is median or fixed (TypeError)
image.sixel({ width: 2, height: 2, data: pix }, { method: "x" });
// @ts-expect-error a mode is half, quadrant or braille (TypeError)
image.cells({ width: 2, height: 2, data: pix }, { mode: "sextant" });
// @ts-expect-error the image is an object with data (TypeError)
image.sixel(pix);
// @ts-expect-error a terminator is bel or st (TypeError)
image.iterm2(pix, { terminator: "esc" });
void sx; void cx; void kx; void kd; void kh; void ix; void info;
void nx; void same; void badJustify; void badSize;
void s; void p; void bad; void badDepth; void evs; void closed;

const leo: lineedit.EditorOptions = { mode: "vi", multiline: true, maxBytes: 4096, history: { max: 10, dedupe: "all" }, complete: (b, a) => [b + a] };
const led = new lineedit.Editor(leo);
const lev: number = led.key("C-a") | led.insert("x") | led.paste("y") | led.set("abc", 1);
const lrd: lineedit.Rendered = led.render(80, { promptWidth: 2, rows: 3 });
assert<Eq<typeof lrd.lines, string[]>>();
assert<Eq<typeof lineedit.maxBytes, 67108864>>();
assert<Eq<typeof lineedit.Event.accept, 2>>();
const lh: string[] = led.history();
const lt: string = led.take();
led.bind("C-x", "kill-line");
led.bind("C-x", null);
led.close();
// @ts-expect-error an unknown option throws (TypeError)
new lineedit.Editor({ bogus: true });
// @ts-expect-error mode is "emacs" or "vi" (RangeError)
new lineedit.Editor({ mode: "nano" });
// @ts-expect-error a limit is a number (TypeError)
new lineedit.Editor({ maxBytes: "5" });
// @ts-expect-error a command is a known name (RangeError)
led.bind("C-a", "nope");
// @ts-expect-error text is a string (TypeError)
led.insert(5);
// @ts-expect-error cols is a number (TypeError)
led.render("5");
void lev; void lh; void lt;

const pl = new prompt.List(["a", "b"], { multiple: true, wrap: true, maxSelected: 2 });
const pn: number = pl.setQuery("a") + pl.command("down") + pl.size + pl.matches + pl.current + pl.selected;
const pr: number[] = pl.result();
const pv: prompt.ListView = pl.render(20, 3, { highlight: true, color: false });
assert<Eq<typeof pv.lines, string[]>>();
const pa: null | "empty" | "min" = pl.accept();
const pf: prompt.FuzzyMatch[] = prompt.fuzzy("a", ["ab"], { limit: 5, positions: true });
const pe: boolean = a11y.enabled() && a11y.color();
a11y.set(null);
const ps: Promise<number> = prompt.select({ message: "m", choices: [{ label: "a", value: 1 }, "b" as unknown as { label: string; value: number }], default: 1 });
const pm: Promise<string[]> = prompt.multiselect({ message: "m", choices: ["a", "b"], min: 1, max: 2, default: ["a"] });
const pw: Promise<Uint8Array> = prompt.password({ message: "m", asBytes: true });
const pt: Promise<string> = prompt.text({ message: "m", default: "d", signal: new AbortController().signal, timeoutMs: 1000, validate: (v) => (v ? true : "empty") });
const pc: Promise<boolean> = prompt.confirm({ message: "m", default: true });
const pq: Promise<number> = prompt.number({ message: "m", min: 0, max: 9, integer: true });
// @ts-expect-error message is required (TypeError)
prompt.text({});
// @ts-expect-error an unknown option throws (TypeError)
prompt.text({ message: "m", bogus: 1 });
// @ts-expect-error choices is an array (TypeError)
prompt.select({ message: "m", choices: "abc" });
// @ts-expect-error min is a number (TypeError)
prompt.number({ message: "m", min: "1" });
// @ts-expect-error labels are an array (TypeError)
new prompt.List("a");
// @ts-expect-error the override is a boolean or null (TypeError)
a11y.set(1);
// @ts-expect-error items are an array (TypeError)
prompt.fuzzy("a", "abc");
void pn; void pr; void pa; void pf; void pe; void ps; void pm; void pw; void pt; void pc; void pq;

const tbl: string = format.table([["a", 1, { text: "x", style: { fg: 1 } }]], { head: ["k", "n", { text: "s" }], border: "rounded", width: 40, overflow: "truncate", columns: [{ minWidth: 2, align: "center" }], a11y: false });
const virt: string = format.table({ count: 10, row: (i) => [i] }, { offset: 2, limit: 3 });
const bar = new format.ProgressBar({ total: 3, label: "x", unicode: true });
const line: string = bar.update(1);
const spin = new format.Spinner({ text: "t", write: (s: string) => Promise.resolve(s.length) });
const wrote: Promise<number> = spin.start();
const status = new format.StatusLine({ width: 10, a11y: true, interval: 0, clock: () => 0 });
const st: string = status.set("x");
const wl: string[] = format.wrap("a b", 10, { align: "justify", algorithm: "optimal", hard: false, indent: 1, hangingIndent: 2 });
const bx: string = format.box("x", { title: "t", width: 20, padding: 0, border: "double", align: "center", a11y: false });
const tr: string = format.tree([{ label: "a", children: ["b"], style: { bold: true } }], { guides: "ascii", width: 20, overflow: "truncate", maxDepth: 3, a11y: false });
// @ts-expect-error wrap needs a width (TypeError)
format.wrap("a");
// @ts-expect-error a node has a label (TypeError)
format.tree({ children: [] });
// @ts-expect-error simple is a table border, not a box border (RangeError)
format.box("x", { border: "simple" });
// @ts-expect-error rows hold text, numbers or { text, style } (TypeError)
format.table([[true]]);
// @ts-expect-error a border is a name (RangeError)
format.table([["a"]], { border: "dotted" });
// @ts-expect-error format is gone: csv belongs to dyna:csv (TypeError)
format.table([["a"]], { format: "csv" });
// @ts-expect-error total is required (TypeError)
new format.ProgressBar({});
// @ts-expect-error a value is a number (TypeError)
bar.update("1");
void [tbl, virt, line, wrote, st];
