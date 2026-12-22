// covers: integration c:src/builtins/builtin-number.c -- Number.prototype extensions and Number.range against reference
import { suite } from "../lib/kit.js";

const t = suite("ext-number-parametric-extra");
t.test("exp and the trigonometric methods agree with Math to within rounding", (a) => {
    for (let i = -3000; i <= 3000; i += 3) for (const f of ["exp", "sin", "cos", "tan", "asin", "acos", "atan"]) {
        const x = f === "asin" || f === "acos" ? i / 3000 : i / 64, want = Math[f](x), got = x[f]();
        a.ok(Object.is(got, want) || Math.abs(got - want) <= 4e-15 * Math.max(1e-300, Math.abs(want)), x + "." + f + "() = " + got + " want " + want);
    }
});
t.test("log in a base is ln(x) / ln(base) to within rounding", (a) => {
    for (let x = 1; x < 2000; x += 7) for (const b of [undefined, 2, 10, 3, 16]) {
        const want = b === undefined ? Math.log(x) : Math.log(x) / Math.log(b), got = b === undefined ? x.log() : x.log(b);
        a.ok(Math.abs(got - want) <= 1e-12 * Math.max(1, Math.abs(want)), x + ".log(" + b + ") = " + got);
    }
});

await t.run();
