// covers: contract dyna:mathx.psi -- identities between special functions over random arguments
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-identities-parametric-psi");
const N = sanScale(3000, 500);
// arguments are built once and saved; u draws a float in [lo, hi)
const args = (make) => (rng) => make((lo, hi) => lo + rng.float() * (hi - lo), rng);
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/identity_" + key, N, build)) f(a, c); });
const rel = (a, got, want, tol, msg) => a.ok(Math.abs(got - want) <= tol * Math.max(1e-300, Math.abs(want)), msg + ": got " + got + " want " + want);

sweep("psi recurrence and derivative order 1", "psi", args((u) => ({ x: u(0.1, 30) })), (a, c) => {
    const { x } = c;
    a.near(X.psi(x + 1) - X.psi(x), 1 / x, 1e-10, "psi " + x);
    a.near(X.polygamma(1, x) - X.polygamma(1, x + 1), 1 / (x * x), 1e-9, "trigamma " + x);
    rel(a, X.polygamma(0, x + 2), X.psi(x + 2), 1e-13, "order 0");
});

await t.run();
