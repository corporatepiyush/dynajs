// covers: contract dyna:mathx.erf -- identities between special functions over random arguments
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-identities-parametric-erf");
const N = sanScale(3000, 500);
// arguments are built once and saved; u draws a float in [lo, hi)
const args = (make) => (rng) => make((lo, hi) => lo + rng.float() * (hi - lo), rng);
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/identity_" + key, N, build)) f(a, c); });
const rel = (a, got, want, tol, msg) => a.ok(Math.abs(got - want) <= tol * Math.max(1e-300, Math.abs(want)), msg + ": got " + got + " want " + want);

sweep("erf is odd and erf + erfc = 1; erfcx = exp(x^2) erfc", "erf", args((u) => ({ x: u(-5, 5) })), (a, c) => {
    const { x } = c;
    a.eq(X.erf(-x), -X.erf(x), "odd " + x);
    a.near(X.erf(x) + X.erfc(x), 1, 1e-14, "sum " + x);
    rel(a, X.erfcx(x), Math.exp(x * x) * X.erfc(x), 1e-11, "erfcx " + x);
});

await t.run();
