// covers: contract dyna:mathx.bits -- non-finite, out-of-domain and hostile arguments never crash
import { suite } from "../lib/kit.js";
import { sanScale, EDGE_FLOATS } from "../lib/parametric.js";
import { hostileProxy, returnsOrThrowsError, detachedView, sharedView } from "../lib/worstcase.js";
import * as X from "dyna:mathx";

const t = suite("mathx-worst-case-bits");
const ONE = ["round", "roundToEven", "fix", "sign", "signbit", "trunc", "modf", "gamma", "cbrt", "expm1", "log1p", "log2", "logb", "pow2", "deg2rad", "rad2deg",
    "nextpow2", "frexp", "ilogb", "isInf", "isNaN", "erf", "erfc", "erfinv", "erfcinv", "erfcx", "lgamma", "gammaln", "psi", "expint", "ellipke", "airy", "eps"];
const TWO = ["mod", "rem", "fmod", "remainder", "idivide", "nthroot", "hypot", "copysign", "nextafter", "scalbn", "ldexp", "beta", "betaln", "polygamma", "gammainc",
    "gammaincinv", "besselj", "bessely", "besseli", "besselk", "ellipj", "legendreP"];
const VALUES = [...EDGE_FLOATS, 2 ** 31, -(2 ** 31), 2 ** 53, 1e300, -1e300, 170, 172, -171.5, 1e16, -1e-300];

t.test("bits: division by zero, overflow and wrong types", (a) => {
    a.throws(() => X.bits.div32(0, 1, 0), undefined, "div32 by zero");
    a.throws(() => X.bits.div64(0n, 1n, 0n), undefined, "div64 by zero");
    a.throws(() => X.bits.rem32(0, 1, 0), undefined);
    a.throws(() => X.bits.rem64(0n, 1n, 0n), undefined);
    a.throws(() => X.bits.div32(5, 0, 5), undefined, "quotient overflow");
    a.throws(() => X.bits.div64(5n, 0n, 5n), undefined, "quotient overflow 64");
    for (const fn of Object.keys(X.bits).filter((k) => typeof X.bits[k] === "function")) {
        for (const v of [undefined, null, -1, 2 ** 40, 1.5, -1n, 1n << 70n, "1", {}]) returnsOrThrowsError(a, () => X.bits[fn](v, v, v), fn + " " + String(v));
    }
});

await t.run();
