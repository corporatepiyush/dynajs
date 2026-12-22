// covers: contract dyna:mathx.stats -- more 3: statistics against their definitions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-stats-more-3-parametric");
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

t.test("documented errors and NaN results", (a) => {
    for (const f of [() => S.ttest1samp([1, NaN], 0), () => S.ttestRel([1, 2], [1]), () => S.proportionsZTest(5, 4, 1, 2), () => S.proportionsZTest(0, 0, 1, 2),
        () => S.chiSquare([1, 2], [5, 5]), () => S.chi2Contingency([[1, 2], [3]]), () => S.chi2Contingency([[0, 0], [1, 2]]), () => S.chi2Contingency([[-1, 2], [3, 4]]),
        () => S.pAdjust([1.5]), () => S.pAdjust([0.5], "nope"), () => S.ttestInd([1, 2], [3, 4], { alternative: "nope" })]) a.throws(f, RangeError, String(f));
    a.throws(() => S.ttestInd([1, 2], [3, 4], { bogus: 1 }), TypeError);
    for (const r of [S.ttest1samp([1], 0), S.ttestInd([1], [2, 3])]) a.ok(Number.isNaN(r.statistic) && Number.isNaN(r.pvalue), "fewer than 2 values");
    a.ok(Number.isNaN(S.pearson([1, 1, 1], [1, 2, 3]).statistic));
});

await t.run();
