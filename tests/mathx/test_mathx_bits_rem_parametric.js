// covers: contract dyna:mathx.bits -- rem with carry, borrow and wide results against exact vectors
import "./data_mathx.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-bits-rem-parametric");
t.test("matches the vectors", (a) => {
    for (const v of load("mathx/mathx").wide.filter((_, i) => i % sanScale(1, 4) === 0)) {
        const { w } = v, n = (s) => (w === 64 ? BigInt(s) : Number(s)), c = w === 64 ? BigInt(v.c) : v.c;
        const x = n(v.a), y = n(v.b), m = w + " " + v.a + " " + v.b;
        a.eq(X.bits["rem" + w](n(v.anyHi), n(v.lo), n(v.y)), n(v.rem), m);
    }
});

await t.run();
