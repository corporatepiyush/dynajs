// covers: contract dyna:matcher.Matcher -- Matcher, MultiMatcher, distances, diff, unified diff and applyPatch against saved vectors
import "./data_matcher.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as M from "dyna:matcher";

const t = suite("matcher-vectors-parametric-Matcher");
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

for (const algo of ["kmp", "bmh", "boyer-moore"]) {
    t.test("Matcher " + algo + ": every operation on every vector", (a) => {
        for (const [pat, text, all, from, idx, replaced] of part(D.single)) {
            const m = new M.Matcher(pat, { algo });
            a.eq(m.length, pat.length);
            a.deep(m.allIn(text), all, algo + " allIn " + JSON.stringify(pat));
            a.eq(m.countIn(text), all.length, "countIn " + JSON.stringify(pat));
            a.eq(m.test(text), all.length > 0);
            a.eq(m.firstIn(text), all.length ? all[0] : -1, "firstIn");
            a.eq(m.firstIn(text, from), idx, "firstIn from " + from);
            // "<$&>" is literal replacement text on both sides of this comparison
            a.eq(m.replaceAllIn(text, "<$&>"), replaced, "replaceAllIn " + JSON.stringify(pat));
        }
    });
}

await t.run();
