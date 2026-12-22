// covers: contract dyna:mathx.stats -- distributions: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-distributions-parametric");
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

sweep("cdf + sf = 1, ppf inverts cdf, array form equals scalar form", "cdf_sf_1_ppf_inverts_cdf_array_form_equa", (rng) => ({ x: (rng.float() - 0.5) * 8, p: 0.001 + 0.998 * rng.float(), k: 1 + rng.int(40), d: 1 + rng.int(40) }), (a, c) => {
    const { x, p, k, d } = c;
    for (const [name, at, params] of [["norm", x, []], ["t", x, [k]], ["chi2", Math.abs(x) * 5, [k]], ["f", Math.abs(x), [k, d]]]) {
        near(a, S[name + "Cdf"](at, ...params) + S[name + "Sf"](at, ...params), 1, name + " complement " + at);
        near(a, S[name + "Cdf"](S[name + "Ppf"](p, ...params), ...params), p, name + " ppf " + p + " " + params, 1e-8);
        a.eq(S[name + "Cdf"]([at, at], ...params)[1], S[name + "Cdf"](at, ...params), name + " vectorised");
    }
});

await t.run();
