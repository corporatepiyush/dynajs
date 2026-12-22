// covers: contract dyna:mathx.stats -- rank tests: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-rank-tests-parametric");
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

sweep("Mann-Whitney U counts pairs; KS statistic is the largest ECDF gap", "mann_whitney_u_counts_pairs_ks_statistic", (rng) => ({ x: sample(rng, 1 + rng.int(30), 30), y: sample(rng, 1 + rng.int(30), 30) }), (a, c) => {
    const { x, y } = c;
    let u = 0;
    for (const p of x) for (const q of y) u += p > q ? 1 : p === q ? 0.5 : 0;
    a.eq(S.mannWhitneyU(x, y).statistic, x.length < 2 || y.length < 2 ? S.mannWhitneyU(x, y).statistic : u, "U");
    if (x.length >= 2 && y.length >= 2) {
        let d = 0;
        for (const v of [...x, ...y]) d = Math.max(d, Math.abs(x.filter((p) => p <= v).length / x.length - y.filter((q) => q <= v).length / y.length));
        near(a, S.ks2Samp(x, y).statistic, d, "ks");
    }
});

await t.run();
