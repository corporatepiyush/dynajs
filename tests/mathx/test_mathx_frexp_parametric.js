// covers: contract dyna:mathx.frexp -- identities between special functions over random arguments
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-identities-parametric-frexp");
const N = sanScale(3000, 500);
// arguments are built once and saved; u draws a float in [lo, hi)
const args = (make) => (rng) => make((lo, hi) => lo + rng.float() * (hi - lo), rng);
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/identity_" + key, N, build)) f(a, c); });
const rel = (a, got, want, tol, msg) => a.ok(Math.abs(got - want) <= tol * Math.max(1e-300, Math.abs(want)), msg + ": got " + got + " want " + want);

sweep("float decomposition: frexp, ldexp, scalbn, ilogb, modf, nextafter, roots", "floats", args((u) => ({ x: u(-1, 1) * 2 ** Math.floor(u(-900, 900)), y: u(-1e9, 1e9), k: 2 + Math.floor(u(0, 6)), b: u(0.001, 1000) })), (a, c) => {
    const { x, y, k, b } = c;
    if (x === 0) return;
    const [fr, e] = X.frexp(x);
    a.ok(Math.abs(fr) >= 0.5 && Math.abs(fr) < 1, "frexp range " + x);
    a.eq(X.ldexp(fr, e), x); a.eq(X.scalbn(fr, e), x);
    a.eq(X.ilogb(x), e - 1);
    const [ip, frac] = X.modf(y);
    a.eq(ip, Math.trunc(y)); a.eq(ip + frac, y);
    const next = X.nextafter(x, Infinity);
    a.ok(next > x); a.eq(X.nextafter(next, -Infinity), x);
    rel(a, X.nthroot(b ** k, k), b, 1e-14, "nthroot " + k);
    a.near(X.cbrt(y) ** 3, y, 1e-14);
});

await t.run();
