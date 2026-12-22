// covers: dyna:unicode.wrap
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as U from "dyna:unicode";

const t = suite("unicode-wrap-layout-worst-case");
// narrow, wide, combining, emoji sequences, flags, controls, blanks, a lone surrogate
const ATOMS = ["a", "Z", " ", " ", "漢", "é", "é", "👨‍👩‍👧", "🇮🇳", "❤️", "‍", "\t", "\n", "\r\n", "¡", "\ud800", "\0", "가"];
const text = (rng, max) => Array.from({ length: rng.int(max) }, () => ATOMS[rng.int(ATOMS.length)]).join("");

t.test("wrap keeps lines within the columns, one wide cluster apart, and keeps every non-blank cluster", (a) => {
    const rng = makeRng(33);
    const solid = (x) => x.replace(/[ \t\r\n]/g, "");
    for (let i = 0; i < sanScale(4000, 400); i++) {
        const s = text(rng, 40).replace(/\t/g, " "), cols = 1 + rng.int(12), trim = rng.int(2) === 1;
        const lines = U.wrap(s, cols, { hard: true, trim }), what = JSON.stringify(s) + " wrap " + cols + " trim " + trim + " gave " + JSON.stringify(lines);
        for (const l of lines) if (U.width(l.replace(/ +$/, "")) > cols && U.graphemes(l.trim()).filter((g) => U.width(g) > 0).length > 1) a.ok(false, "line too wide: " + JSON.stringify(l) + " of " + what);
        if (solid(lines.join("").toWellFormed()) !== solid(s.toWellFormed())) a.ok(false, "text lost: " + what);
    }
    a.ok(true);
});

t.test("bounds and option keys are checked", (a) => {
    for (const c of [-1, 1.5, NaN, Infinity, 16777217, 2 ** 32 + 3]) a.throws(() => U.wrap("abc", c), RangeError, "columns " + c);
    a.throws(() => U.wrap("abc", 0), RangeError);
    a.throws(() => U.wrap("a", 1, { fill: " " }), TypeError);
});

await t.run();
