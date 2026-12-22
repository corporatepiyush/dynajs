// covers: contract dyna:mathx.erfinv -- identities between special functions over random arguments
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-identities-parametric-erfinv");
const N = sanScale(3000, 500);
// arguments are built once and saved; u draws a float in [lo, hi)
const args = (make) => (rng) => make((lo, hi) => lo + rng.float() * (hi - lo), rng);
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/identity_" + key, N, build)) f(a, c); });
const rel = (a, got, want, tol, msg) => a.ok(Math.abs(got - want) <= tol * Math.max(1e-300, Math.abs(want)), msg + ": got " + got + " want " + want);

sweep("erfinv and erfcinv invert", "erfinv", args((u) => ({ y: u(-0.999999, 0.999999), z: u(1e-10, 2 - 1e-10) })), (a, c) => {
    const { y, z } = c;
    a.near(X.erf(X.erfinv(y)), y, 1e-13, "erfinv " + y);
    rel(a, X.erfc(X.erfcinv(z)), z, 1e-10, "erfcinv " + z);
});

await t.run();
