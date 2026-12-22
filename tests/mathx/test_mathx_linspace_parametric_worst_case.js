// covers: contract dyna:mathx.linspace -- non-finite, out-of-domain and hostile arguments never crash
import { suite } from "../lib/kit.js";
import { sanScale, EDGE_FLOATS } from "../lib/parametric.js";
import { hostileProxy, returnsOrThrowsError, detachedView, sharedView } from "../lib/worstcase.js";
import * as X from "dyna:mathx";

const t = suite("mathx-worst-case-linspace");
const ONE = ["round", "roundToEven", "fix", "sign", "signbit", "trunc", "modf", "gamma", "cbrt", "expm1", "log1p", "log2", "logb", "pow2", "deg2rad", "rad2deg",
    "nextpow2", "frexp", "ilogb", "isInf", "isNaN", "erf", "erfc", "erfinv", "erfcinv", "erfcx", "lgamma", "gammaln", "psi", "expint", "ellipke", "airy", "eps"];
const TWO = ["mod", "rem", "fmod", "remainder", "idivide", "nthroot", "hypot", "copysign", "nextafter", "scalbn", "ldexp", "beta", "betaln", "polygamma", "gammainc",
    "gammaincinv", "besselj", "bessely", "besseli", "besselk", "ellipj", "legendreP"];
const VALUES = [...EDGE_FLOATS, 2 ** 31, -(2 ** 31), 2 ** 53, 1e300, -1e300, 170, 172, -171.5, 1e16, -1e-300];

t.test("factorial, primes, linspace, perms, legendre reject or survive huge and negative sizes", (a) => {
    for (const n of [-1, -(2 ** 31), 2 ** 31, 2 ** 32, 2 ** 53, NaN, Infinity, 1.5]) {
        for (const fn of ["factorial", "primes", "factor"]) returnsOrThrowsError(a, () => X[fn](n), fn + " " + n);
        returnsOrThrowsError(a, () => X.linspace(0, 1, n), "linspace " + n);
        returnsOrThrowsError(a, () => X.logspace(0, 1, n), "logspace " + n);
        returnsOrThrowsError(a, () => X.legendre(n, 0.5), "legendre " + n);
        returnsOrThrowsError(a, () => X.nchoosek(n, 2), "nchoosek " + n);
    }
    returnsOrThrowsError(a, () => X.perms(Array(20).fill(0)), "perms 20!");
});

await t.run();
