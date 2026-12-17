// covers: c:src/parser/parser.inc.c -- a body let/const/class may not repeat a name bound by the parameter list
// ECMA-262 15.2.1 Early Errors: BoundNames of FormalParameters and LexicallyDeclaredNames of FunctionBody are disjoint,
// destructured names included. Mutant (red): only plain parameters are checked.
import { suite } from "../lib/kit.js";

const t = suite("param_lexical_redeclaration");

const forms = [
    ["declaration", (p, b) => `function f(${p}) { ${b} }`],
    ["expression", (p, b) => `(function (${p}) { ${b} })`],
    ["arrow", (p, b) => `((${p}) => { ${b} })`],
    ["async arrow", (p, b) => `(async (${p}) => { ${b} })`],
    ["method", (p, b) => `({ m(${p}) { ${b} } })`],
    ["class method", (p, b) => `(class { m(${p}) { ${b} } })`],
    ["static method", (p, b) => `(class { static m(${p}) { ${b} } })`],
    ["constructor", (p, b) => `(class { constructor(${p}) { ${b} } })`],
    ["generator", (p, b) => `(function* (${p}) { ${b} })`],
    ["async", (p, b) => `(async function (${p}) { ${b} })`],
    ["async generator", (p, b) => `(async function* (${p}) { ${b} })`],
    ["Function()", (p, b) => `new Function(${JSON.stringify(p)}, ${JSON.stringify(b)})`],
];
const params = ["[x]", "{ x }", "{ k: x }", "[[x]]", "[...x]", "{ ...x }", "[x = 1]", "{ x = 1 }", "[x] = []", "{ x } = {}", "y = 1, [x]", "[x], y = 1", "...[x]", "x = 1", "x", "...x", "[arguments]"];
const clashes = (n) => [`let ${n};`, `const ${n} = 1;`, `class ${n} {}`, `let a, ${n};`, `let [${n}] = [];`, `const { ${n} } = {};`];
const fine = (n) => [`var ${n};`, `{ let ${n}; }`, `for (let ${n};;) break;`, `if (0) { const ${n} = 1; }`, `(() => { let ${n}; });`, `try {} catch (${n}) {}`, `switch (0) { default: let ${n}; }`, `function ${n}() {}`, `let q${n};`];

const parses = (src) => {
    try { (0, eval)(src); return "parses"; } catch (e) { return e.constructor.name; }
};

const strictForms = ["class method", "static method", "constructor"];

for (const [form, wrap] of forms) {
    t.test(form, (a) => {
        for (const p of params) {
            const name = p.includes("arguments") ? "arguments" : "x";
            if (name === "arguments" && strictForms.includes(form)) {
                a.eq(parses(wrap(p, "")), "SyntaxError", `strict (${p})`);
                continue;
            }
            for (const b of clashes(name))
                a.eq(parses(wrap(p, b)), "SyntaxError", `(${p}) { ${b} }`);
            for (const b of fine(name))
                a.eq(parses(wrap(p, b)), "parses", `(${p}) { ${b} }`);
        }
    });
}

t.test("a name that only appears inside a parameter default is not a parameter", (a) => {
    for (const src of ["(function (a = class x {}) { let x; })", "(function (a = function x() {}) { let x; })",
        "(function ([a = (x) => x]) { let x; })", "(function ({ x: a }) { let x; })", "(function (a = () => { var x; }) { let x; })",
        "(function x([a]) { let x; })", "(function ([a]) { let arguments; })", "(function (a = arguments) { let arguments; })",
        "(function ([a] = arguments) { let arguments; })", "(function f(a = f) { let f; })", "(function ([a = this, b = new.target]) { let x; })",
        "(function ([a = eval('x')]) { let x; })", "(function ([a] = eval('x'), b = () => eval('y')) { let x; })",
        "({ set m([a]) { let x; } })"])
        a.eq(parses(src), "parses", src);
});

t.test("setter, catch and other neighbouring early errors", (a) => {
    for (const src of ["({ set m([x]) { let x; } })", "(class { set m({ x }) { const x = 1; } })",
        "try {} catch ([x]) { let x; }", "try {} catch ([x]) { var x; }", "try {} catch (x) { let x; }",
        "(function ([x]) { 'use strict'; })", "(function (x = 1) { 'use strict'; })", "(function (...x) { 'use strict'; })",
        "(function ([x], x) {})", "(function (x, { x }) {})", "(function (x, x = 1) {})", "((x, x) => 0)", "({ m(x, x) {} })",
        "for (let [x] of []) { var x; }", "(function (...x,) {})", "(function (...x = 1) {})"])
        a.eq(parses(src), "SyntaxError", src);
    for (const src of ["try {} catch (x) { var x; }", "(function (x, x) {})", "(function (x) { let y; var x; })"])
        a.eq(parses(src), "parses", src);
});

await t.run();
