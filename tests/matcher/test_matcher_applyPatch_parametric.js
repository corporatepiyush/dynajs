// covers: contract dyna:matcher.applyPatch -- Matcher, MultiMatcher, distances, diff, unified diff and applyPatch against saved vectors
import "./data_matcher.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as M from "dyna:matcher";

const t = suite("matcher-vectors-parametric-applyPatch");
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

t.test("applyPatch(a, unifiedDiff(a, b)) is b for every context width", (a) => {
    for (const { x, y, context } of inputs("matcher/patch_pairs", sanScale(2500, 500), pair((rng) => !rng.int(4)))) {
        const patch = M.unifiedDiff(x, y, { context });
        a.eq(patch === "", x === y, "empty patch iff equal " + JSON.stringify([x, y]));
        a.eq(M.applyPatch(x, patch), y, "context " + context + " " + JSON.stringify([x, y]));
    }
});

await t.run();
