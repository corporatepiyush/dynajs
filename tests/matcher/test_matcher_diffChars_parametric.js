// covers: contract dyna:matcher.diffChars -- Matcher, MultiMatcher, distances, diff, unified diff and applyPatch against saved vectors
import "./data_matcher.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as M from "dyna:matcher";

const t = suite("matcher-vectors-parametric-diffChars");
const D = load("matcher/matcher");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

const pair = (unrelated) => (rng) => {
    const LINES = ["a", "b", "c", "", "  x", "é中", "--- z", "+++ z", "@@ -1 +1 @@", "\\ No newline", " "];
    const doc = () => {
        const s = Array.from({ length: rng.int(rng.int(8) === 0 ? 200 : 20) }, () => rng.pick(LINES)).join("\n");
        return s && rng.bool() ? s + "\n" : s;
    };
    const edit = (s) => {
        const l = s.split("\n");
        for (let k = rng.int(6); k > 0; k--) l.splice(rng.int(l.length + 1), rng.int(3), ...Array.from({ length: rng.int(3) }, () => rng.pick(LINES)));
        return l.join("\n");
    };
    const x = doc(), y = unrelated(rng) ? doc() : edit(x);
    return { x, y, context: rng.pick([0, 1, 2, 3, 3, 10, 2 ** 30]) };
};

t.test("diffChars, diffWords, diffLines rebuild both sides and are minimal on the character level", (a) => {
    for (const { x, y } of inputs("matcher/diff_pairs", sanScale(1500, 300), pair((rng) => !rng.bool()))) {
        for (const fn of ["diffChars", "diffWords", "diffLines"]) {
            const h = M[fn](x, y);
            a.eq(h.filter((d) => d.op !== 1).map((d) => d.text).join(""), x, fn + " old side " + JSON.stringify([x, y]));
            a.eq(h.filter((d) => d.op !== -1).map((d) => d.text).join(""), y, fn + " new side");
        }
        if (x.length < 150 && y.length < 150) {
            const P = [...x], Q = [...y];
            const row = Array(Q.length + 1).fill(0);
            for (const c of P) { let diag = 0; for (let j = 1; j <= Q.length; j++) { const up = row[j]; row[j] = c === Q[j - 1] ? diag + 1 : Math.max(up, row[j - 1]); diag = up; } }
            const kept = M.diffChars(x, y).filter((d) => d.op === 0).reduce((n, d) => n + [...d.text].length, 0);
            a.eq(kept, row[Q.length], "common length is the LCS " + JSON.stringify([x, y]));
        }
    }
});

await t.run();
