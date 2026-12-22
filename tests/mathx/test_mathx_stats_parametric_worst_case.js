// covers: contract dyna:mathx.stats -- non-finite, out-of-domain and hostile arguments never crash
import { suite } from "../lib/kit.js";
import { sanScale, EDGE_FLOATS } from "../lib/parametric.js";
import { hostileProxy, returnsOrThrowsError, detachedView, sharedView } from "../lib/worstcase.js";
import * as X from "dyna:mathx";

const t = suite("mathx-worst-case-stats");
const ONE = ["round", "roundToEven", "fix", "sign", "signbit", "trunc", "modf", "gamma", "cbrt", "expm1", "log1p", "log2", "logb", "pow2", "deg2rad", "rad2deg",
    "nextpow2", "frexp", "ilogb", "isInf", "isNaN", "erf", "erfc", "erfinv", "erfcinv", "erfcx", "lgamma", "gammaln", "psi", "expint", "ellipke", "airy", "eps"];
const TWO = ["mod", "rem", "fmod", "remainder", "idivide", "nthroot", "hypot", "copysign", "nextafter", "scalbn", "ldexp", "beta", "betaln", "polygamma", "gammainc",
    "gammaincinv", "besselj", "bessely", "besseli", "besselk", "ellipj", "legendreP"];
const VALUES = [...EDGE_FLOATS, 2 ** 31, -(2 ** 31), 2 ** 53, 1e300, -1e300, 170, 172, -171.5, 1e16, -1e-300];

t.test("stats on empty, non-array, detached, shared and self-mutating inputs", (a) => {
    for (const fn of ["sum", "mean", "variance", "stddev", "median", "min", "max"]) {
        for (const v of [[], new Float64Array(0), [1], [NaN, 1], [Infinity, -Infinity], detachedView(), sharedView(), null, 1, "12"]) returnsOrThrowsError(a, () => X.stats[fn](v), fn + " " + typeof v);
        const arr = [1, 2, 3, 4];
        arr[0] = { valueOf() { arr.length = 0; return 1; } };
        returnsOrThrowsError(a, () => X.stats[fn](arr), fn + " shrinking");
        returnsOrThrowsError(a, () => X.stats[fn](hostileProxy(new Error("marker"), [])), fn + " proxy");
    }
    for (const q of [-0.1, 1.1, NaN]) a.throws(() => X.stats.quantile([1, 2], q), undefined, "quantile " + q);
});

await t.run();
