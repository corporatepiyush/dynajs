// covers: contract dyna:mathx.stats -- t tests: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-t-tests-parametric");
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

sweep("t tests: statistic, df, p-value from the t distribution, alternatives", "t_tests_statistic_df_p_value_from_the_t", (rng) => ({ x: sample(rng, 3 + rng.int(20)), y: sample(rng, 3 + rng.int(20)), mu: rng.int(9) - 4 }), (a, c) => {
    const { x, y, mu } = c;
    const one = S.ttest1samp(x, mu), st = (mean(x) - mu) / Math.sqrt(variance(x) / x.length);
    if (!Number.isFinite(st)) return;
    near(a, one.statistic, st, "1samp"); a.eq(one.df, x.length - 1);
    near(a, one.pvalue, 2 * S.tSf(Math.abs(st), x.length - 1), "1samp p");
    near(a, S.ttest1samp(x, mu, { alternative: "less" }).pvalue + S.ttest1samp(x, mu, { alternative: "greater" }).pvalue, 1, "one-sided sum");
    const df = x.length + y.length - 2, pooled = ((x.length - 1) * variance(x) + (y.length - 1) * variance(y)) / df;
    const two = S.ttestInd(x, y);
    near(a, two.statistic, (mean(x) - mean(y)) / Math.sqrt(pooled * (1 / x.length + 1 / y.length)), "ind"); a.eq(two.df, df);
    const u = variance(x) / x.length, v = variance(y) / y.length, welch = S.ttestInd(x, y, { equalVar: false });
    near(a, welch.statistic, (mean(x) - mean(y)) / Math.sqrt(u + v), "welch");
    near(a, welch.df, (u + v) ** 2 / (u * u / (x.length - 1) + v * v / (y.length - 1)), "welch df");
    const n = Math.min(x.length, y.length), d = x.slice(0, n).map((q, i) => q - y[i]);
    if (variance(d) > 0) near(a, S.ttestRel(x.slice(0, n), y.slice(0, n)).statistic, mean(d) / Math.sqrt(variance(d) / n), "rel");
});

await t.run();
