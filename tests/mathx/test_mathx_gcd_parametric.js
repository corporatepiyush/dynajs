// covers: contract dyna:mathx.gcd -- bits, number theory and stats against exact saved vectors
import "./data_mathx.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-vectors-parametric-gcd");
const D = load("mathx/mathx");
const B = X.bits;
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("gcd and lcm over BigInt and safe Numbers", (a) => {
    for (const [x, y, g, l] of part(D.gcds)) {
        const p = BigInt(x), q = BigInt(y);
        a.eq(X.gcd(p, q), BigInt(g), "gcd " + x + " " + y);
        if (l !== null) a.eq(X.lcm(p, q), BigInt(l), "lcm " + x + " " + y);
        if (Number.isSafeInteger(Number(x)) && Number.isSafeInteger(Number(y))) a.eq(X.gcd(Number(x), Number(y)), BigInt(g), "gcd numbers " + x + " " + y);
    }
});

await t.run();
