// covers: contract dyna:mathx.stats -- binomial poisson: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-binomial-poisson-parametric");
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

sweep("binomial and Poisson: pmf sums to cdf", "binomial_and_poisson_pmf_sums_to_cdf", (rng) => { const n = rng.int(60); return { n, p: rng.float(), mu: rng.float() * 30, k: rng.int(n + 1) }; }, (a, c) => {
    const { n, p, mu, k } = c;
    let b = 0, q = 0;
    for (let j = 0; j <= k; j++) { b += S.binomPmf(j, n, p); q += S.poissonPmf(j, mu); }
    near(a, S.binomCdf(k, n, p), b, "binom cdf " + n + " " + p + " " + k);
    near(a, S.binomSf(k, n, p), 1 - b, "binom sf");
    near(a, S.poissonCdf(k, mu), q, "poisson cdf " + mu + " " + k);
    near(a, S.poissonSf(k, mu), 1 - q, "poisson sf");
});

await t.run();
