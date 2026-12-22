// covers: contract dyna:mathx.factorial -- bits, number theory and stats against exact saved vectors
import "./data_mathx.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-vectors-parametric-factorial");
const D = load("mathx/mathx");
const B = X.bits;
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("factorial, nchoosek, bitLen, popcount, abs", (a) => {
    for (const [n, f] of D.factorials) {
        const v = BigInt(f);
        a.eq(X.factorial(n), v, "factorial " + n);
        if (v >= 1n << 63n) continue;
        a.eq(X.bitLen(v), v.toString(2).length, "bitLen " + n);
        a.eq(X.popcount(v), v.toString(2).split("1").length - 1, "popcount " + n);
        a.eq(X.abs(-v), v); a.eq(X.abs(v), v);
    }
    for (const [n, k, c] of part(D.choose)) a.eq(X.nchoosek(n, k), c, n + " choose " + k);
});

await t.run();
