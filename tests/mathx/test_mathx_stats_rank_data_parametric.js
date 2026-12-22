// covers: contract dyna:mathx.stats -- rank data: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-rank-data-parametric");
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

sweep("rankData in all five methods; spearman is pearson of the ranks", "rankdata_in_all_five_methods_spearman_is", (rng) => { const n = 3 + rng.int(40); return { x: sample(rng, n, 12), y: sample(rng, n, 12) }; }, (a, c) => {
    const { x, y } = c;
    for (const method of ["average", "min", "max", "dense", "ordinal"]) a.deep(Array.from(S.rankData(x, { method })), rank(x, method), method + " " + x);
    a.deep(Array.from(S.rankData(x)), rank(x, "average"));
    const s = S.spearman(x, y).statistic, p = S.pearson(rank(x, "average"), rank(y, "average")).statistic;
    if (Number.isNaN(p)) a.ok(Number.isNaN(s), "constant input"); else near(a, s, p, "spearman");
});

await t.run();
