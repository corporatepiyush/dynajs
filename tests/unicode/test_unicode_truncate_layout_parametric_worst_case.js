// covers: dyna:unicode.truncate
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as U from "dyna:unicode";

const t = suite("unicode-truncate-layout-worst-case");
// narrow, wide, combining, emoji sequences, flags, controls, blanks, a lone surrogate
const ATOMS = ["a", "Z", " ", " ", "漢", "é", "é", "👨‍👩‍👧", "🇮🇳", "❤️", "‍", "\t", "\n", "\r\n", "¡", "\ud800", "\0", "가"];
const text = (rng, max) => Array.from({ length: rng.int(max) }, () => ATOMS[rng.int(ATOMS.length)]).join("");

t.test("truncate fits the columns, never splits a cluster, and leaves fitting text alone", (a) => {
    const rng = makeRng(31);
    for (let i = 0; i < sanScale(4000, 400); i++) {
        const s = text(rng, 24).replace(/[\t\n\r]/g, ""), cols = rng.int(20), position = ["end", "start", "middle"][rng.int(3)];
        const out = U.truncate(s, cols, { position }), what = JSON.stringify(s) + " to " + cols + " " + position + " gave " + JSON.stringify(out);
        if (U.width(out) > cols) a.ok(false, "too wide: " + what);
        if (U.width(s) <= cols && out !== s) a.ok(false, "changed fitting text: " + what);
        const parts = U.graphemes(s);
        for (const g of U.graphemes(out)) if (g !== "…" && !parts.includes(g)) a.ok(false, "split cluster: " + what);
    }
    a.ok(true);
});

t.test("bounds and option keys are checked", (a) => {
    for (const c of [-1, 1.5, NaN, Infinity, 16777217, 2 ** 32 + 3]) a.throws(() => U.truncate("abc", c), RangeError, "columns " + c);
    a.throws(() => U.truncate("a", 1, { align: "left" }), TypeError);
});

await t.run();
