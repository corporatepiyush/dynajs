// covers: contract dyna:mathx.factor -- bits, number theory and stats against exact saved vectors
import "./data_mathx.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:mathx";

const t = suite("mathx-vectors-parametric-factor");
const D = load("mathx/mathx");
const B = X.bits;
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("factor returns the ascending prime factorisation; primes(n) lists primes up to n", (a) => {
    for (const [n, f] of part(D.factors)) a.deep(X.factor(n), f, "factor " + n);
    const sieve = D.primes.filter(([n, p], i) => i < 1200 && p).map(([n]) => n);
    for (let n = 2; n < 1200; n += sanScale(1, 17)) a.deep(X.primes(n), sieve.filter((p) => p <= n), "primes " + n);
});

await t.run();
