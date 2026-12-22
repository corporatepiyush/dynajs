// covers: contract dyna:mathx.stats -- more 0: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-more-0-parametric");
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

sweep("chi-square goodness of fit and independence; proportions z", "chi_square_goodness_of_fit_and_independe", (rng) => { const obs = Array.from({ length: 2 + rng.int(8) }, () => 1 + rng.int(100)); const r = 3 + rng.int(3), c = 3 + rng.int(3), table = Array.from({ length: r }, () => Array.from({ length: c }, () => 1 + rng.int(60))); const n1 = 10 + rng.int(200), n2 = 10 + rng.int(200); return { obs, table, n1, n2, c1: 1 + rng.int(n1 - 1), c2: 1 + rng.int(n2 - 1) }; }, (a, c) => {
    const { obs, table, n1, n2, c1, c2 } = c, e = mean(obs);
    const gof = S.chiSquare(obs);
    near(a, gof.statistic, obs.reduce((p, o) => p + (o - e) ** 2 / e, 0), "gof"); a.eq(gof.df, obs.length - 1);
    near(a, gof.pvalue, S.chi2Sf(gof.statistic, gof.df), "gof p");
    const r = table.length, c_ = table[0].length;
    const rows = table.map((x) => x.reduce((p, q) => p + q)), cols = table[0].map((_, j) => table.reduce((p, x) => p + x[j], 0)), total = rows.reduce((p, q) => p + q);
    let stat = 0;
    for (let i = 0; i < r; i++) for (let j = 0; j < c_; j++) { const ex = rows[i] * cols[j] / total; stat += (table[i][j] - ex) ** 2 / ex; }
    const ind = S.chi2Contingency(table);
    near(a, ind.statistic, stat, "contingency"); a.eq(ind.df, (r - 1) * (c_ - 1));
    near(a, ind.expected[r - 1][c_ - 1], rows[r - 1] * cols[c_ - 1] / total, "expected");
    const pool = (c1 + c2) / (n1 + n2);
    near(a, S.proportionsZTest(c1, n1, c2, n2).statistic, (c1 / n1 - c2 / n2) / Math.sqrt(pool * (1 - pool) * (1 / n1 + 1 / n2)), "z");
});

await t.run();
