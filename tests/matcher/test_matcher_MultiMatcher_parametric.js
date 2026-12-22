// covers: contract dyna:matcher.MultiMatcher -- Matcher, MultiMatcher, distances, diff, unified diff and applyPatch against saved vectors
import "./data_matcher.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as M from "dyna:matcher";

const t = suite("matcher-vectors-parametric-MultiMatcher");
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

t.test("MultiMatcher: hits in end order, longest first at one end", (a) => {
    for (const [pats, text, hits] of part(D.multi)) {
        const m = new M.MultiMatcher(pats);
        const got = m.allIn(text).map((h) => [h.index, h.at]);
        a.deep(got, hits, JSON.stringify(pats) + " in " + JSON.stringify(text));
        a.eq(m.countIn(text), hits.length);
        a.eq(m.test(text), hits.length > 0);
        const first = m.firstIn(text);
        if (!hits.length) a.eq(first, null);
        else a.ok(first && hits.some(([k, at]) => k === first.index && at === first.at), "firstIn is a hit");
    }
});

t.test("matchSpansInto: byte spans, both modes, and short output arrays", (a) => {
    const te = new TextEncoder();
    for (const [pats, text, hits] of part(D.multi)) {
        const buf = te.encode(text), n = hits.length;
        const all = hits.map(([k, at]) => { const s = te.encode(text.slice(0, at)).length; return [s, s + te.encode(pats[k]).length, k]; });
        const m = new M.MultiMatcher(pats);
        for (const cap of [n + 2, Math.max(0, n - 1), 0]) {
            const s = new Int32Array(cap).fill(-7), e = new Int32Array(cap).fill(-7), id = new Int32Array(cap).fill(-7);
            a.eq(m.matchSpansInto(buf, s, e, id), n, "total " + cap);
            for (let i = 0; i < cap; i++) a.deep([s[i], e[i], id[i]], i < n ? all[i] : [-7, -7, -7], "slot " + i);
        }
        const want = [];
        for (let pos = 0; ;) {
            const c = all.filter((h) => h[0] >= pos).sort((x, y) => x[0] - y[0] || y[1] - x[1])[0];
            if (!c) break;
            want.push(c); pos = c[1];
        }
        const s = new Int32Array(n + 1), e = new Int32Array(n + 1), id = new Int32Array(n + 1);
        a.eq(m.matchSpansInto(buf, s, e, id, { longestOnly: true }), want.length, "longestOnly total");
        a.deep(want.map((_, i) => [s[i], e[i], id[i]]), want, "longestOnly " + JSON.stringify(pats));
    }
});

await t.run();
