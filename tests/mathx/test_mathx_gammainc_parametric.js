// covers: contract dyna:mathx.gammainc -- identities between special functions over random arguments
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-identities-parametric-gammainc");
const N = sanScale(3000, 500);
// arguments are built once and saved; u draws a float in [lo, hi)
const args = (make) => (rng) => make((lo, hi) => lo + rng.float() * (hi - lo), rng);
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/identity_" + key, N, build)) f(a, c); });
const rel = (a, got, want, tol, msg) => a.ok(Math.abs(got - want) <= tol * Math.max(1e-300, Math.abs(want)), msg + ": got " + got + " want " + want);

sweep("incomplete gamma and beta: complements, bounds, monotonic, inverses", "incomplete", args((u) => ({ x: u(0, 30), s: u(0.2, 20), p: u(0.001, 0.999), q: u(0.2, 20), z: u(0.001, 0.999) })), (a, c) => {
    const { x, s, p, q, z } = c;
    a.near(X.gammainc(x, s) + X.gammainc(x, s, "upper"), 1, 1e-12, "gammainc complement " + x + " " + s);
    a.ok(X.gammainc(x, s) <= X.gammainc(x + 0.5, s) + 1e-15, "monotonic");
    a.near(X.gammainc(X.gammaincinv(p, s), s), p, 1e-9, "gammaincinv " + p + " " + s);
    a.near(X.betainc(z, s, q) + X.betainc(1 - z, q, s), 1, 1e-11, "betainc symmetry " + z);
    a.near(X.betainc(X.betaincinv(p, s, q), s, q), p, 1e-8, "betaincinv " + p + " " + s + " " + q);
});

await t.run();
