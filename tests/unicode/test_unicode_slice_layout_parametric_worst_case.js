// covers: dyna:unicode.slice
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as U from "dyna:unicode";

const t = suite("unicode-slice-layout-worst-case");
// narrow, wide, combining, emoji sequences, flags, controls, blanks, a lone surrogate
const ATOMS = ["a", "Z", " ", " ", "漢", "é", "é", "👨‍👩‍👧", "🇮🇳", "❤️", "‍", "\t", "\n", "\r\n", "¡", "\ud800", "\0", "가"];
const text = (rng, max) => Array.from({ length: rng.int(max) }, () => ATOMS[rng.int(ATOMS.length)]).join("");

t.test("slices of adjacent column ranges never overlap and stay inside their range", (a) => {
    const rng = makeRng(34);
    for (let i = 0; i < sanScale(3000, 300); i++) {
        const s = text(rng, 20).replace(/[\t\n\r]/g, ""), total = U.width(s), cut = rng.int(total + 2);
        const left = U.slice(s, 0, cut), right = U.slice(s, cut);
        if (U.width(left) > cut || U.width(right) > Math.max(0, total - cut) || U.width(left) + U.width(right) > total) a.ok(false, JSON.stringify(s) + " at " + cut + ": " + U.width(left) + "+" + U.width(right));
    }
    a.ok(true);
});

t.test("bounds and option keys are checked", (a) => {
    for (const b of [-1, 0.5, NaN, -Infinity, 2 ** 53]) {
        a.throws(() => U.slice("abc", b), RangeError, "start " + b);
        a.throws(() => U.slice("abc", 0, b), RangeError, "end " + b);
    }
    a.throws(() => U.slice("a", 0, 1, { multiline: true }), TypeError);
});

await t.run();
