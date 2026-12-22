// covers: contract dyna:mathx.Expression -- Expression precedence and variables against a JS reference
import "./data_ndarray_expression.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Expression } from "dyna:mathx";

const t = suite("mathx-expression-parametric-Expression");
const D = load("mathx/expression");

t.test("eval and variables on saved expressions", (a) => {
    for (const v of D.expressions.filter((_, i) => i % sanScale(1, 4) === 0)) {
        try {
            const e = new Expression(v.s);
            a.deep(e.variables(), v.vars, "variables " + v.s);
            const got = e.eval(v.env), want = Number(v.out);
            a.ok(Object.is(got, v.out === "-0" ? -0 : want), v.s + " with " + JSON.stringify(v.env) + " got " + got + " want " + v.out);
        } catch (err) { a.ok(false, v.s + " " + err.message); }
    }
});

await t.run();
