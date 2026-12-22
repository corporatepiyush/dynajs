// covers: contract dyna:mathx.gamma -- identities between special functions over random arguments
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-identities-parametric-gamma");
const N = sanScale(3000, 500);
// arguments are built once and saved; u draws a float in [lo, hi)
const args = (make) => (rng) => make((lo, hi) => lo + rng.float() * (hi - lo), rng);
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/identity_" + key, N, build)) f(a, c); });
const rel = (a, got, want, tol, msg) => a.ok(Math.abs(got - want) <= tol * Math.max(1e-300, Math.abs(want)), msg + ": got " + got + " want " + want);

sweep("gamma recurrence, factorial values, lgamma and gammaln agree, beta from gamma", "gamma", args((u, rng) => ({ x: u(0.05, 40), y: u(0.05, 40), n: 1 + rng.int(20) })), (a, c) => {
    const { x, y, n } = c;
    rel(a, X.gamma(x + 1), x * X.gamma(x), 1e-12, "recurrence " + x);
    let f = 1; for (let k = 2; k < n; k++) f *= k;
    rel(a, X.gamma(n), f, 1e-13, "gamma " + n);
    a.near(X.lgamma(x)[0], Math.log(X.gamma(x)), 1e-11, "lgamma " + x);
    a.near(X.gammaln(x), X.lgamma(x)[0], 1e-13);
    a.near(X.betaln(x, y), X.gammaln(x) + X.gammaln(y) - X.gammaln(x + y), 1e-10, "betaln " + x + " " + y);
    rel(a, X.beta(x, y), Math.exp(X.betaln(x, y)), 1e-10, "beta");
    rel(a, X.beta(x, y), X.beta(y, x), 1e-13, "symmetry");
});

await t.run();
