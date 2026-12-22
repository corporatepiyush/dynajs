// covers: contract dyna:mathx.Expression -- Expression with malformed text, deep nesting and hostile variable objects
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, nonStrings, hostileProxy } from "../lib/worstcase.js";
import { Expression } from "dyna:mathx";

const t = suite("mathx-expression-worst-case-Expression");

t.test("malformed text is refused", (a) => {
    for (const s of ["", " ", "1 +", "(1", "1)", "1 2", "* 1", "()", "1..2", "a b", "x =", "1;2", "a.b", "a[0]", "'x'", "1 \0"]) a.throws(() => new Expression(s), undefined, JSON.stringify(s));
    for (const v of nonStrings()) returnsOrThrowsError(a, () => new Expression(v), typeof v);
});

t.test("no eval and no scope: globals are only free variables", (a) => {
    for (const name of ["globalThis", "Math", "constructor", "__proto__", "toString"]) {
        returnsOrThrowsError(a, () => new Expression(name).eval({}), name);
        let got;
        try { got = new Expression(name).eval({}); } catch (e) { got = e; }
        a.ok(typeof got === "number" || got instanceof Error, name + " gave " + typeof got);
    }
});

t.test("variables are read from own data properties only", (a) => {
    const e = new Expression("x + 1");
    for (const vars of [Object.create({ x: 1 }), { get x() { throw new Error("ran"); } }, null, undefined, 1, {}]) returnsOrThrowsError(a, () => e.eval(vars), "vars");
    let ran = false;
    try { e.eval({ get x() { ran = true; return 1; } }); } catch {}
    a.eq(ran, false, "getter not run");
    returnsOrThrowsError(a, () => e.eval(hostileProxy(new Error("m"))), "proxy");
});

t.test("deep nesting, long chains and random soup terminate", (a) => {
    for (const n of [100, sanScale(100000, 10000)]) {
        returnsOrThrowsError(a, () => new Expression("(".repeat(n) + "1" + ")".repeat(n)).eval(), "parens " + n);
        returnsOrThrowsError(a, () => new Expression("-".repeat(n) + "1").eval(), "negations " + n);
        returnsOrThrowsError(a, () => new Expression("1" + "+1".repeat(n)).eval(), "chain " + n);
    }
    for (const s of inputs("mathx_expression/soup", sanScale(20000, 3000), (rng) => {
        const A = ["1", "x", "+", "-", "*", "/", "^", "(", ")", ",", " ", ".", "e", "%", "!", "sin", "max", "é", "\0"], H = [""];
        let s = H[rng.int(H.length)];
        for (let n = 0 + rng.int(12); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) {
        returnsOrThrowsError(a, () => new Expression(s).eval({ x: 2, e: 1, sin: 1, max: 1 }), JSON.stringify(s));
    }
});

await t.run();
