// covers: contract dyna:mathx.isPrime -- bits, number theory and stats against exact saved vectors
import "./data_mathx.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-vectors-parametric-isPrime");
const D = load("mathx/mathx");
const B = X.bits;
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("isPrime, including Carmichael numbers and strong pseudoprimes", (a) => {
    for (const [n, p] of part(D.primes)) a.eq(X.isPrime(n), p === 1, "isPrime " + n);
});

await t.run();
