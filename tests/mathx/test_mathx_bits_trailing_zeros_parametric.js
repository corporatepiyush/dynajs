// covers: contract dyna:mathx.bits -- trailingZeros at every width against exact vectors
import "./data_mathx.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-bits-trailing-zeros-parametric");
t.test("matches the vectors", (a) => {
    for (const v of load("mathx/mathx").unary.filter((_, i) => i % sanScale(1, 4) === 0)) {
        const { w } = v, x = w === 64 ? BigInt(v.v) : Number(v.v), out = (s) => (w === 64 ? BigInt(s) : Number(s));
        a.eq(X.bits["trailingZeros" + w](x), v.tz, w + " " + v.v + " k=" + v.k);
    }
});

await t.run();
