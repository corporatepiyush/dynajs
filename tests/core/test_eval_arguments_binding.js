// covers: c:src/parser/parser.inc.c -- sloppy direct eval binds `arguments` in the function's variable environment
// ECMA-262 19.2.1.4 EvalDeclarationInstantiation: a binding the variable environment holds is reused by eval var/function;
// 10.2.11 FunctionDeclarationInstantiation step 22: no arguments object when a parameter is named arguments, and it shadows a function name.
// With parameter expressions the body variable environment is separate (step 30) and parameter closures keep the object.
// Mutants (red): arguments added after the var object, added over a parameter, function name added over the object.
import { suite } from "../lib/kit.js";

const t = suite("eval_arguments_binding");
const run = (src) => (0, eval)(src);
const show = (v) => Object.prototype.toString.call(v) === "[object Arguments]" ? "arguments(" + v.length + ")" : typeof v + ":" + (typeof v === "function" ? v.name : String(v));
const each = (a, rows) => { for (const [src, want, what] of rows) a.eq(show(run(src)), want, what); };

t.test("eval var writes the function's arguments binding", (a) => {
    each(a, [
        [`(function () { eval("var arguments = 1"); return arguments; })()`, "number:1", "plain"],
        [`(function () { arguments; eval("var arguments = 1"); return arguments; })()`, "number:1", "used before"],
        [`(function () { eval("var arguments"); return arguments; })(7)`, "arguments(1)", "no initializer keeps the value"],
        [`(function () { eval("eval('var arguments = 1')"); return arguments; })()`, "number:1", "nested eval"],
        [`(function () { var h = () => arguments; eval("var arguments = 1"); return h(); })()`, "number:1", "closure made before"],
        [`(function () { { let z; eval("var arguments = 1"); } return arguments; })()`, "number:1", "inside a block"],
        [`({ m() { eval("var arguments = 1"); return arguments; } }).m()`, "number:1", "method"],
        [`(function* () { eval("var arguments = 1"); yield arguments; })().next().value`, "number:1", "generator"],
        [`(function (a = 0) { eval("var arguments = 1"); return arguments; })()`, "number:1", "parameter expressions, body"],
        [`(function () { eval("var arguments = 1"); return eval("arguments"); })()`, "number:1", "read by a later eval"],
    ]);
});

t.test("eval function declarations bind arguments", (a) => {
    each(a, [
        [`(function () { eval("function arguments() {}"); return arguments; })()`, "function:arguments", "declaration"],
        [`(function () { arguments; eval("function arguments() {}"); return arguments; })(1)`, "function:arguments", "used before"],
        [`(function () { eval("{ function arguments() {} }"); return arguments; })()`, "function:arguments", "Annex B block inside eval"],
        [`(function () { return eval("function arguments() {} arguments"); })()`, "function:arguments", "read inside the same eval"],
    ]);
});

t.test("environments without their own arguments binding", (a) => {
    each(a, [
        [`(function () { var g = () => { eval("var arguments = 1"); return arguments; }; return g(); })(2)`, "number:1", "arrow gets a new binding"],
        [`(function () { (() => { eval("var arguments = 1"); })(); return arguments; })(2)`, "arguments(1)", "arrow leaves the outer object"],
        [`(function () { eval("'use strict'; arguments"); return arguments; })(2)`, "arguments(1)", "strict eval"],
        [`(0, eval)("var arguments = 1"); var r = globalThis.arguments; delete globalThis.arguments; r`, "number:1", "indirect eval"],
    ]);
});

t.test("a parameter named arguments is the only binding", (a) => {
    each(a, [
        [`(function (arguments) { eval(""); return arguments; })(5)`, "number:5", "simple"],
        [`(function (arguments, b = 0) { eval(""); return arguments; })(5)`, "number:5", "with a default"],
        [`(function ({ arguments }) { eval(""); return arguments; })({ arguments: 6 })`, "number:6", "destructured"],
        [`(function ({ arguments } = { arguments: 8 }) { eval(""); return arguments; })()`, "number:8", "destructured default"],
        [`(function (...arguments) { eval(""); return arguments.length; })(4, 5)`, "number:2", "rest"],
        [`(function (arguments) { eval("var arguments = 1"); return arguments; })(5)`, "number:1", "eval var"],
        [`(function (arguments) { return (() => eval("arguments"))(); })(9)`, "number:9", "eval in an arrow"],
        [`(function (arguments) { return (() => { eval(""); return arguments; })(); })(9)`, "number:9", "arrow with eval"],
        [`(function () { return (function (arguments) { return eval("arguments"); })(3); })(1, 2)`, "number:3", "outer object stays hidden"],
    ]);
});

t.test("a function expression named arguments sees its arguments object", (a) => {
    each(a, [
        [`(function arguments() { eval(""); return arguments; })(1, 2)`, "arguments(2)", "with eval"],
        [`(function arguments() { return eval("arguments"); })(1)`, "arguments(1)", "read through eval"],
        [`(function arguments() { eval("var arguments = 2"); return arguments; })()`, "number:2", "eval var"],
        [`(function arguments() { return (() => eval("arguments"))(); })()`, "arguments(0)", "eval in an arrow"],
        [`(function arguments() { (function () { eval(""); }); return arguments; })(1)`, "arguments(1)", "an inner function has eval"],
    ]);
});

t.test("parameter scope", (a) => {
    each(a, [
        [`(function (a = () => arguments) { eval("var arguments = 1"); return a(); })()`, "arguments(0)", "parameter closure keeps the object"],
        [`(function (a = () => arguments) { eval("var arguments = 1"); return arguments; })()`, "number:1", "body sees the eval var"],
        [`(function (p = () => eval("var arguments = 1; arguments")) { return p(); })()`, "number:1", "arrow in a default"],
    ]);
    let name = "none";
    try { run(`(function (a = eval("var arguments = 1")) {})()`); } catch (e) { name = e.name; }
    a.eq(name, "SyntaxError", "eval in a parameter initializer cannot redeclare arguments");
    name = "none";
    try { run(`(function () { let arguments; eval("var arguments"); })()`); } catch (e) { name = e.name; }
    a.eq(name, "SyntaxError", "eval var over a lexical arguments");
});

await t.run();
