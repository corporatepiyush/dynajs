// covers: contract dyna:mathx.besselj -- identities between special functions over random arguments
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-identities-parametric-besselj");
const N = sanScale(3000, 500);
// arguments are built once and saved; u draws a float in [lo, hi)
const args = (make) => (rng) => make((lo, hi) => lo + rng.float() * (hi - lo), rng);
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/identity_" + key, N, build)) f(a, c); });
const rel = (a, got, want, tol, msg) => a.ok(Math.abs(got - want) <= tol * Math.max(1e-300, Math.abs(want)), msg + ": got " + got + " want " + want);

sweep("Bessel recurrences and Wronskian", "bessel", args((u, rng) => ({ x: u(0.1, 30), n: 1 + rng.int(8) })), (a, c) => {
    const { x, n } = c;
    a.near(X.besselj(n - 1, x) + X.besselj(n + 1, x), (2 * n / x) * X.besselj(n, x), 1e-9, "J " + n + " " + x);
    const w = X.besselj(n + 1, x) * X.bessely(n, x) - X.besselj(n, x) * X.bessely(n + 1, x);
    rel(a, w, 2 / (Math.PI * x), 1e-8, "wronskian " + n + " " + x);
    rel(a, X.besseli(n, x) * X.besselk(n + 1, x) + X.besseli(n + 1, x) * X.besselk(n, x), 1 / x, 1e-8, "IK " + n + " " + x);
    rel(a, X.besseliScaled(n, x), Math.exp(-x) * X.besseli(n, x), 1e-10, "scaled I");
    rel(a, X.besselkScaled(n, x), Math.exp(x) * X.besselk(n, x), 1e-10, "scaled K");
    const h = X.besselh(n, x, 1);
    rel(a, h[0], X.besselj(n, x), 1e-13, "H real"); rel(a, h[1], X.bessely(n, x), 1e-13, "H imag");
});

await t.run();
