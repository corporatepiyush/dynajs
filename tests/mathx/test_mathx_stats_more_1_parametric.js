// covers: contract dyna:mathx.stats -- more 1: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-more-1-parametric");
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

sweep("pAdjust: bonferroni, holm, hochberg, bh, by", "padjust_bonferroni_holm_hochberg_bh_by", (rng) => Array.from({ length: 1 + rng.int(25) }, () => (rng.int(5) === 0 ? rng.pick([0, 1, 0.05]) : rng.float())), (a, c) => {
    const p = c;
    const m = p.length, order = p.map((_, i) => i).sort((i, j) => p[i] - p[j]);
    const up = (f) => { const out = []; let run = 1; for (let k = m - 1; k >= 0; k--) { run = Math.min(run, f(k) * p[order[k]]); out[order[k]] = run; } return out; };
    const down = (f) => { const out = []; let run = 0; for (let k = 0; k < m; k++) { run = Math.max(run, Math.min(1, f(k) * p[order[k]])); out[order[k]] = run; } return out; };
    const h = p.reduce((s, _, i) => s + 1 / (i + 1), 0);
    for (const [method, want] of [["bonferroni", p.map((v) => Math.min(1, v * m))], ["holm", down((k) => m - k)], ["hochberg", up((k) => m - k)], ["bh", up((k) => m / (k + 1))], ["by", up((k) => (m * h) / (k + 1))]]) {
        const got = S.pAdjust(p, method);
        for (let i = 0; i < m; i++) near(a, got[i], want[i], method + " [" + i + "] of " + p);
    }
});

await t.run();
