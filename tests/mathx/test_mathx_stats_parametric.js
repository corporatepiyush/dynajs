// covers: contract dyna:mathx.stats -- bits, number theory and stats against exact saved vectors
import "./data_mathx.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-vectors-parametric-stats");
const D = load("mathx/mathx");
const B = X.bits;
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("stats: sum, mean, variance, stddev, cov, corr, median, quantile, min, max; array and typed input", (a) => {
    const S = X.stats;
    for (const v of part(D.stats)) {
        for (const [x, y] of [[v.a, v.b], [new Float64Array(v.a), new Float64Array(v.b)]]) {
            a.eq(S.sum(x), v.sum); a.near(S.mean(x), v.mean, 1e-12);
            a.near(S.variance(x), v.varS, 1e-10); a.near(S.variance(x, { pop: true }), v.varP, 1e-10);
            a.near(S.stddev(x), Math.sqrt(v.varS), 1e-10); a.near(S.cov(x, y), v.cov, 1e-10);
            if (v.corr !== null) a.near(S.corr(x, y), v.corr, 1e-10);
            a.near(S.median(x), v.median, 1e-12); a.near(S.quantile(x, v.q), v.quantile, 1e-12, "q " + v.q);
            a.eq(S.min(x), v.min); a.eq(S.max(x), v.max);
        }
        a.deep(X.cumsum(v.a), v.a.reduce((o, x) => (o.push((o.at(-1) ?? 0) + x), o), []));
        a.deep(X.diff(v.a), v.a.slice(1).map((x, i) => x - v.a[i]));
    }
});

await t.run();
