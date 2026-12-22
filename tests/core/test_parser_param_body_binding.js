// With parameter expressions a body shares the parameter binding unless it var-declares the name itself (ECMA-262 10.2.11).
// The engine once kept a second binding, so closures written in the parameter list did not see the body's writes, and a
// direct eval("var x") reused the parameter. Matrix of parameter kind x function form x body operation, plus fixed rows.
import { suite } from "../lib/kit.js";
import { matrix, fixed, wanted } from "./param_binding_cases.js";

const t = suite("parser-param-body-binding");

async function outcome(src) {
    try { return JSON.stringify(await (0, eval)(src)); }
    catch (e) { return "throw " + e.constructor.name; }
}

for (const group of matrix()) {
    t.test(group.name, async (a) => {
        for (const row of group.rows) a.eq(await outcome(row.src), row.want, row.name + " :: " + row.src);
    });
}

for (const [name, rows] of Object.entries(fixed)) {
    t.test(name, async (a) => {
        for (const [src, want] of rows) a.eq(await outcome(src), wanted(want), src);
    });
}

t.test("a spent parameter pre-scan budget keeps one binding for a list without patterns or defaults", (a) => {
    let nest = "[" + "1,".repeat(500000) + "1]";
    for (let i = 0; i < 60; i++) nest = "function ({ [" + nest + "]: a }) {}";
    const burn = "var q = " + nest + ";\n";
    const names = ["x", ...Array.from({ length: 300 }, (_, i) => "p" + i)].join(", ");
    const run = (body) => JSON.stringify(Function(burn + body)());
    a.eq(run("function f(" + names + ") { var g = function () { return x; }; arguments[0] = 3; var r = x; x = 4; return [r, arguments[0], g()]; } return f(5);"), "[3,4,4]", "mapped arguments");
    a.eq(run("function f(" + names + ") { eval('arguments[0] = 3'); var r = x; eval('x = 4'); return [r, arguments[0]]; } return f(5);"), "[3,4]", "mapped arguments through eval");
    a.eq(run("function f(" + names + ") { var x; arguments[0] = 3; return x; } return f(5);"), "3", "var of a mapped parameter");
    a.eq(run("function f(" + names + ", ...r) { eval('var x'); return x; } return f(5);"), "5", "rest list, eval var");
    a.throws(() => run("function f(" + names + ") { let x; } return 1;"), SyntaxError, "let of a parameter");
});

t.test("a block function dropped by a script-level eval creates no global", async (a) => {
    a.eq(await outcome("{ let pbGlobal = 3; eval('{ function pbGlobal() {} }'); } ('pbGlobal' in globalThis)"), "false", "lexical in the way");
    a.eq(await outcome("{ eval('{ function pbFree() {} }'); } typeof globalThis.pbFree"), "\"function\"", "nothing in the way");
});

await t.run();
