// covers: contract dyna:mathx.stats -- more 2: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-more-2-parametric");
const S = X.stats;
const N = sanScale(500, 90);
const sample = (rng, n, levels = 1000) => Array.from({ length: n }, () => (rng.int(levels) - levels / 2) / 8);
const mean = (a) => a.reduce((p, q) => p + q, 0) / a.length;
const variance = (a) => { const m = mean(a); return a.reduce((p, q) => p + (q - m) ** 2, 0) / (a.length - 1); };
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/stats_" + key, N, build)) f(a, c); });
const near = (a, got, want, msg, tol = 1e-9) => a.ok(Math.abs(got - want) <= tol * Math.max(1, Math.abs(want)), msg + ": got " + got + " want " + want);

const rank = (a, method) => {
    const sorted = a.map((v, i) => [v, i]).sort((p, q) => p[0] - q[0] || p[1] - q[1]);
    const out = new Array(a.length);
    let dense = 0;
    for (let i = 0; i < sorted.length; ) {
        let j = i;
        while (j < sorted.length && sorted[j][0] === sorted[i][0]) j++;
        dense++;
        for (let k = i; k < j; k++) out[sorted[k][1]] = { average: (i + j + 1) / 2, min: i + 1, max: j, dense, ordinal: k + 1 }[method];
        i = j;
    }
    return out;
};

sweep("psiCounts from its formula", "psicounts_from_its_formula", (rng) => { const n = 2 + rng.int(12); return { e: Array.from({ length: n }, () => rng.int(50)), o: Array.from({ length: n }, () => rng.int(50)) }; }, (a, c) => {
    const { e, o } = c, n = e.length;
    const te = e.reduce((p, q) => p + q), to = o.reduce((p, q) => p + q);
    if (!te || !to) return;
    let want = 0;
    for (let i = 0; i < n; i++) { const pe = Math.max(e[i] / te, 1e-4), pa = Math.max(o[i] / to, 1e-4); want += (pa - pe) * Math.log(pa / pe); }
    near(a, S.psiCounts(e, o), want, "psi");
});

await t.run();
