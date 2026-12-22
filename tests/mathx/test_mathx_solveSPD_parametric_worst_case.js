// covers: contract dyna:mathx.solveSPD -- non-finite, out-of-domain and hostile arguments never crash
import { suite } from "../lib/kit.js";
import { sanScale, EDGE_FLOATS } from "../lib/parametric.js";
import { hostileProxy, returnsOrThrowsError, detachedView, sharedView } from "../lib/worstcase.js";
import * as X from "dyna:mathx";

const t = suite("mathx-worst-case-solveSPD");
const ONE = ["round", "roundToEven", "fix", "sign", "signbit", "trunc", "modf", "gamma", "cbrt", "expm1", "log1p", "log2", "logb", "pow2", "deg2rad", "rad2deg",
    "nextpow2", "frexp", "ilogb", "isInf", "isNaN", "erf", "erfc", "erfinv", "erfcinv", "erfcx", "lgamma", "gammaln", "psi", "expint", "ellipke", "airy", "eps"];
const TWO = ["mod", "rem", "fmod", "remainder", "idivide", "nthroot", "hypot", "copysign", "nextafter", "scalbn", "ldexp", "beta", "betaln", "polygamma", "gammainc",
    "gammaincinv", "besselj", "bessely", "besseli", "besselk", "ellipj", "legendreP"];
const VALUES = [...EDGE_FLOATS, 2 ** 31, -(2 ** 31), 2 ** 53, 1e300, -1e300, 170, 172, -171.5, 1e16, -1e-300];

t.test("solveSPD with wrong shapes and singular matrices", (a) => {
    for (const [A, b] of [[new Float64Array(3), new Float64Array(2)], [new Float64Array(4), new Float64Array(2)], [new Float64Array(0), new Float64Array(0)],
        [new Float64Array([1, 2, 2, 1]), new Float64Array(2)], [[1, 0, 0, 1], [1, 1]], [new Float64Array(4), new Float64Array(3)]]) {
        returnsOrThrowsError(a, () => X.solveSPD(A, b), "solveSPD " + A.length + "," + b.length);
    }
});

await t.run();
