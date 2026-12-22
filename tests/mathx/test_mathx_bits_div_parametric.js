// covers: contract dyna:mathx.bits -- div with carry, borrow and wide results against exact vectors
import "./data_mathx.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-bits-div-parametric");
t.test("matches the vectors", (a) => {
    for (const v of load("mathx/mathx").wide.filter((_, i) => i % sanScale(1, 4) === 0)) {
        const { w } = v, n = (s) => (w === 64 ? BigInt(s) : Number(s)), c = w === 64 ? BigInt(v.c) : v.c;
        const x = n(v.a), y = n(v.b), m = w + " " + v.a + " " + v.b;
        a.deep(X.bits["div" + w](n(v.hi), n(v.lo), n(v.y)), [n(v.div[0]), n(v.div[1])], m);
    }
});

await t.run();
