// covers: contract dyna:mathx.airy -- identities between special functions over random arguments
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-identities-parametric-airy");
const N = sanScale(3000, 500);
// arguments are built once and saved; u draws a float in [lo, hi)
const args = (make) => (rng) => make((lo, hi) => lo + rng.float() * (hi - lo), rng);
const sweep = (name, key, build, f) => t.test(name, (a) => { for (const c of inputs("mathx/identity_" + key, N, build)) f(a, c); });
const rel = (a, got, want, tol, msg) => a.ok(Math.abs(got - want) <= tol * Math.max(1e-300, Math.abs(want)), msg + ": got " + got + " want " + want);

sweep("Jacobi elliptic identities, airy Wronskian, Legendre recurrence", "elliptic", args((u, rng) => ({ m: u(0, 0.999), v: u(-5, 5), x: u(-4, 4), y: u(-1, 1), n: 2 + rng.int(12) })), (a, c) => {
    const { m, v, x, y: r, n } = c;
    const { sn, cn, dn } = X.ellipj(v, m);
    a.near(sn * sn + cn * cn, 1, 1e-12, "sn^2+cn^2"); a.near(dn * dn + m * sn * sn, 1, 1e-12, "dn");
    const A = X.airy(x);
    a.near(A.ai * A.bip - A.aip * A.bi, 1 / Math.PI, 1e-9, "airy " + x);
    const P = X.legendre(n, r);
    let p0 = 1, p1 = r;
    for (let k = 1; k < n; k++) [p0, p1] = [p1, ((2 * k + 1) * r * p1 - k * p0) / (k + 1)];
    a.near(X.legendreP(n, 0, r), p1, 1e-11, "P_" + n + "(" + r + ")");
    a.ok(Array.isArray(P) && P.length >= 1);
});

await t.run();
