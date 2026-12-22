// covers: dyna:unicode.pad
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as U from "dyna:unicode";

const t = suite("unicode-pad-layout-worst-case");
// narrow, wide, combining, emoji sequences, flags, controls, blanks, a lone surrogate
const ATOMS = ["a", "Z", " ", " ", "漢", "é", "é", "👨‍👩‍👧", "🇮🇳", "❤️", "‍", "\t", "\n", "\r\n", "¡", "\ud800", "\0", "가"];
const text = (rng, max) => Array.from({ length: rng.int(max) }, () => ATOMS[rng.int(ATOMS.length)]).join("");

t.test("pad reaches exactly the columns unless the text is already as wide", (a) => {
    const rng = makeRng(32);
    for (let i = 0; i < sanScale(4000, 400); i++) {
        const s = text(rng, 16).replace(/[\t\n\r]/g, ""), cols = rng.int(30), align = ["left", "right", "center"][rng.int(3)];
        const out = U.pad(s, cols, { align }), want = Math.max(cols, U.width(s));
        if (U.width(out) !== want) a.ok(false, JSON.stringify(s) + " pad " + cols + " " + align + ": width " + U.width(out) + " != " + want);
        // a result that had to change reads a lone surrogate as U+FFFD
        if (!out.includes(s) && !out.includes(s.toWellFormed())) a.ok(false, "pad lost the text " + JSON.stringify(s));
    }
    a.ok(true);
});

t.test("bounds and option keys are checked", (a) => {
    for (const c of [-1, 1.5, NaN, Infinity, 16777217, 2 ** 32 + 3]) a.throws(() => U.pad("abc", c), RangeError, "columns " + c);
    a.throws(() => U.pad("a", 1, { hard: true }), TypeError);
    for (const fill of ["", "ab", "漢", "́", "\t"]) a.throws(() => U.pad("a", 4, { fill }), RangeError, "fill " + JSON.stringify(fill));
});

await t.run();
