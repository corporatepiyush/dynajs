// covers: contract dyna:matcher.smithWaterman -- Matcher, MultiMatcher, distances, diff, unified diff and applyPatch against saved vectors
import "./data_matcher.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as M from "dyna:matcher";

const t = suite("matcher-vectors-parametric-smithWaterman");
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

t.test("smithWaterman: score equals the best local score, ranges and cigar replay it", (a) => {
    const list = inputs("matcher/alignments", sanScale(1500, 300), (rng) => {
        const str = () => Array.from({ length: rng.int(30) }, () => "ACGT"[rng.int(4)]).join("");
        return { x: str(), y: str(), match: rng.range(1, 4), mismatch: -rng.range(1, 4), gap: -rng.range(1, 4) };
    });
    for (const { x, y, match, mismatch, gap } of list) {
        let best = 0, row = Array(y.length + 1).fill(0);
        for (let p = 1; p <= x.length; p++) {
            const next = [0];
            for (let q = 1; q <= y.length; q++) {
                next[q] = Math.max(0, row[q - 1] + (x[p - 1] === y[q - 1] ? match : mismatch), row[q] + gap, next[q - 1] + gap);
                if (next[q] > best) best = next[q];
            }
            row = next;
        }
        const r = M.smithWaterman(x, y, { match, mismatch, gap, traceback: true });
        a.eq(r.score, best, "score " + x + " " + y);
        let p = r.aStart, q = r.bStart, s = 0;
        for (const [, n, op] of (r.cigar || "").matchAll(/(\d+)([MID])/g)) for (let k = 0; k < +n; k++) {
            if (op === "M") { s += x[p++] === y[q++] ? match : mismatch; } else if (op === "I") { s += gap; p++; } else { s += gap; q++; }
        }
        a.eq(s, best, "cigar score " + r.cigar);
        a.eq(p, r.aEnd); a.eq(q, r.bEnd);
    }
});

await t.run();
