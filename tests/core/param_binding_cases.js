// Cases for functions with parameter expressions (ECMA-262 10.2.11 and EvalDeclarationInstantiation). The matrix model
// has three bindings of x: the parameter, a body one only when the body var-declares x, and one a sloppy direct eval
// creates in the body; the body sees the innermost, closures written in the parameter list see only the parameter.

const norm = "const n = (v) => v === undefined ? 'u' : typeof v === 'function' ? 'f' : v;";

export const kinds = [
    { name: "simple", param: "x", args: ["5"], value: 5 },
    { name: "default unused", param: "x = 0", args: ["5"], value: 5 },
    { name: "default used", param: "x = 5", args: ["undefined"], value: 5 },
    { name: "object", param: "{ x }", args: ["{ x: 5 }"], value: 5 },
    { name: "object default", param: "{ x } = { x: 5 }", args: ["undefined"], value: 5 },
    { name: "array", param: "[x]", args: ["[5]"], value: 5 },
    { name: "rest", param: "...x", args: ["5"], value: [5], rest: true },
    { name: "rest pattern", param: "...[x]", args: ["5"], value: 5, rest: true },
];

const asFn = (v) => (typeof v === "function" ? "f" : v === undefined ? "u" : v);
const fn = () => {};
const same = (v) => [v, v];

export const ops = [
    { name: "none", code: "", run: (v) => same(v) },
    { name: "assign", code: "x = 7;", run: () => same(7) },
    { name: "add", code: "x += 1;", run: (v) => same(v + 1) },
    { name: "increment", code: "x++;", run: (v) => { let t = v; t++; return same(t); } },
    { name: "logical assign", code: "x &&= 7;", run: () => same(7) },
    { name: "array destructuring", code: "[x] = [7];", run: () => same(7) },
    { name: "object destructuring", code: "({ a: x } = { a: 7 });", run: () => same(7) },
    { name: "for of", code: "for (x of [7]);", run: () => same(7) },
    { name: "for in", code: "for (x in { k: 1 });", run: () => same("k") },
    { name: "arrow write", code: "(() => { x = 7; })();", run: () => same(7) },
    { name: "function write", code: "(function () { x = 7; })();", run: () => same(7) },
    { name: "inner declaration write", code: "function h() { x = 7; } h();", run: () => same(7) },
    { name: "block closure write", code: "var w; { let y = 7; w = () => { x = y; }; } w();", run: () => same(7) },
    { name: "generator write", code: "(function* () { x = 7; })().next();", run: () => same(7) },
    { name: "eval write", code: "eval('x = 7');", run: () => same(7) },
    { name: "eval in arrow write", code: "(() => eval('x = 7'))();", run: () => same(7) },
    { name: "eval in function write", code: "(function () { eval('x = 7'); })();", run: () => same(7) },
    { name: "param closure write", code: "s(7);", run: () => same(7) },
    { name: "with miss", code: "with ({}) { x = 7; }", sloppy: true, run: () => same(7) },
    { name: "with hit", code: "var o = { x: 1 }; with (o) { x = 7; }", sloppy: true, run: (v) => same(v) },
    { name: "delete", code: "delete x;", sloppy: true, run: (v) => same(v) },
    { name: "block let", code: "{ let x = 7; x++; }", run: (v) => same(v) },
    { name: "catch binding", code: "try { throw 7; } catch (x) { x++; }", run: (v) => same(v) },

    { name: "var", code: "var x;", run: (v) => [v, v] },
    { name: "var then assign", code: "var x; x = 7;", run: (v) => [v, 7] },
    { name: "var initializer", code: "var x = 7;", run: (v) => [v, 7] },
    { name: "var from itself", code: "var x = x + 1;", run: (v) => [v, v + 1] },
    { name: "assign before var", code: "x = 7; var x;", run: (v) => [v, 7] },
    { name: "arrow write then var", code: "(() => { x = 7; })(); var x;", run: (v) => [v, 7] },
    { name: "var in block", code: "if (x) { var x = 7; }", run: (v) => [v, 7] },
    { name: "var for of", code: "for (var x of [7]);", run: (v) => [v, 7] },
    { name: "var pattern", code: "var [x] = [7];", run: (v) => [v, 7] },
    { name: "function declaration", code: "function x() {}", run: (v) => [v, fn] },
    { name: "var then param write", code: "var x; s(7);", run: (v) => [7, v] },
    { name: "var then eval write", code: "var x; eval('x = 7');", run: (v) => [v, 7] },
    { name: "var then eval var", code: "var x; eval('var x = 7');", run: (v, strict) => (strict ? [v, v] : [v, 7]) },

    { name: "eval var", code: "eval('var x');", run: (v, strict) => (strict ? [v, v] : [v, undefined]) },
    { name: "eval var initializer", code: "eval('var x = 7');", run: (v, strict) => (strict ? [v, v] : [v, 7]) },
    { name: "eval var from itself", code: "eval('var x = typeof x');", run: (v, strict) => (strict ? [v, v] : [v, "undefined"]) },
    { name: "eval function", code: "eval('function x() {}');", run: (v, strict) => (strict ? [v, v] : [v, fn]) },
    { name: "eval block function", code: "eval('{ function x() {} }');", run: (v, strict) => (strict ? [v, v] : [v, fn]) },
    { name: "nested eval var", code: "eval('eval(\"var x = 7\")');", run: (v, strict) => (strict ? [v, v] : [v, 7]) },
    { name: "eval var then assign", code: "eval('var x'); x = 7;", run: (v, strict) => (strict ? [7, 7] : [v, 7]) },
    { name: "eval var then param write", code: "eval('var x'); s(7);", run: (v, strict) => (strict ? [7, 7] : [7, undefined]) },
    { name: "eval var then delete", code: "eval('var x = 7'); delete x;", sloppy: true, run: (v) => [v, v] },
    { name: "arrow eval var", code: "(() => { eval('var x = 7'); })();", run: (v) => same(v) },
];

export const observers = [
    { name: "reads", code: "return [n(g()), n(x), n((() => x)())];", expect: (p, b) => [p, b, b] },
    { name: "eval reads", code: "return [n(g()), n(x), n(eval('x')), n((() => eval('x'))())];", expect: (p, b) => [p, b, b, b] },
];

export const forms = [
    { name: "function", make: (p, b, a) => `(function (${p}) { ${b} })(${a})` },
    { name: "arrow", make: (p, b, a) => `((${p}) => { ${b} })(${a})` },
    { name: "method", make: (p, b, a) => `({ m(${p}) { ${b} } }).m(${a})` },
    { name: "constructor", make: (p, b, a) => `new (function (${p}) { ${b} })(${a})` },
    { name: "generator", make: (p, b, a) => `(function* (${p}) { ${b} })(${a}).next().value` },
    { name: "async function", make: (p, b, a) => `(async function (${p}) { ${b} })(${a})` },
    { name: "async arrow", make: (p, b, a) => `(async (${p}) => { ${b} })(${a})` },
    { name: "async generator", make: (p, b, a) => `(async function* (${p}) { ${b} })(${a}).next().then((r) => r.value)` },
    { name: "strict function", strict: true, make: (p, b, a) => `(function () { "use strict"; return (function (${p}) { ${b} })(${a}); })()` },
    { name: "class method", strict: true, make: (p, b, a) => `new (class { m(${p}) { ${b} } })().m(${a})` },
    { name: "class constructor", strict: true, make: (p, b, a) => `new (class { constructor(${p}) { ${b} } })(${a})` },
];

export function* matrix() {
    const helpers = ["g = () => x", "s = (v) => { x = v; }"];
    for (const form of forms) {
        for (const kind of kinds) {
            const params = (kind.rest ? [...helpers, kind.param] : [kind.param, ...helpers]).join(", ");
            const args = (kind.rest ? ["undefined", "undefined", ...kind.args] : kind.args).join(", ");
            const rows = [];
            for (const op of ops) {
                if (op.sloppy && form.strict) continue;
                const [p, b] = op.run(kind.value, !!form.strict);
                for (const obs of observers) {
                    const src = form.make(params, `${norm} ${op.code} ${obs.code}`, args);
                    rows.push({ name: `${op.name} / ${obs.name}`, src, want: JSON.stringify(obs.expect(asFn(p), asFn(b))) });
                }
            }
            yield { name: `${form.name} / ${kind.name}`, rows };
        }
    }
}

const SE = "SyntaxError";
const RE = "ReferenceError";
const TE = "TypeError";

export const fixed = {
    "arguments is a parameter binding": [
        ["(function (a = () => arguments) { arguments = 1; return a(); })(undefined)", 1],
        ["(function (a = () => arguments) { arguments = 1; return [a(), arguments]; })(undefined)", [1, 1]],
        ["(function (a = 0, g = () => arguments) { (() => { arguments = 1; })(); return [g(), arguments]; })()", [1, 1]],
        ["(function (a = 0, g = () => arguments) { eval('arguments = 1'); return g(); })()", 1],
        ["(function (a = 0, g = () => typeof arguments) { var h = () => arguments.length; return [h(), g()]; })(3, undefined, 9)", [3, "object"]],
        ["(function (a = arguments = 7) { var arguments; return arguments; })()", 7],
        ["(function (a = arguments = 7) { return (() => arguments)(); })()", 7],
        ["(function (a = arguments = 7) { var h = () => typeof arguments; return [h(), arguments]; })()", ["number", 7]],
        ["(function (a = arguments = 7) { return (() => eval('arguments'))(); })()", 7],
        ["(function (a = () => arguments) { var arguments = 2; return [a().length, arguments]; })()", [0, 2]],
        ["(function (a = () => arguments) { var arguments; arguments = 2; return [typeof a(), arguments]; })()", ["object", 2]],
        ["(function (a = 1) { var arguments; return arguments.length; })(undefined)", 1],
        ["(function (a = 1) { eval('var arguments'); return typeof arguments; })()", "undefined"],
        ["(function (a = () => arguments) { eval('var arguments = 4'); return [arguments, typeof a()]; })()", [4, "object"]],
        ["(function (a = 1) { return eval('arguments.length'); })(undefined, 2)", 2],
        ["(function (a = () => eval('arguments.length')) { return a(); })(undefined, 2)", 2],
        ["(function (a = () => arguments) { return a() === arguments; })()", true],
        ["(function ({} = class { [eval('arguments.length')]() {} }) { return 1; })()", 1],
        ["(function ([] = [(() => eval('arguments.length'))()]) { return 1; })()", 1],
        ["(function (a = class { [eval('typeof arguments')]() {} }, b = arguments) { return [b.length, Object.getOwnPropertyNames(a.prototype)]; })()", [0, ["constructor", "object"]]],
        ["(function (a = class { [eval('arguments[1]')]() {} }) { return Object.getOwnPropertyNames(a.prototype); })(undefined, 'k')", ["constructor", "k"]],
        ["(function (a = class { [eval('arguments.length')]() {} }, b = 0) { return Object.getOwnPropertyNames(a.prototype); })(undefined, 'k')", ["2", "constructor"]],
        ["(function (a = class { [(() => eval('arguments[1]'))()]() {} }) { return Object.getOwnPropertyNames(a.prototype); })(undefined, 'k')", ["constructor", "k"]],
        ["new (class { m(a = () => arguments) { return a() === arguments; } })().m()", true],
        ["new (class { m(a = eval('arguments.length')) { return a; } })().m(undefined, 2)", 2],
        ["new (class { m(a = () => eval('arguments.length')) { return a(); } })().m(undefined, 2)", 2],
        ["new (class { m(a = 1) { return eval('arguments.length'); } })().m(undefined, 2)", 2],
        ["(function (a = 0) { return [arguments[0], arguments.length]; })(5)", [5, 1]],
        ["(function (x, y = 1) { x = 2; return [arguments[0], arguments.length]; })(5)", [5, 1]],
        ["(function (arguments, g = () => arguments) { arguments = 2; return g(); })(1)", 2],
        ["(function ({ arguments }, g = () => arguments) { arguments = 2; return g(); })({ arguments: 1 })", 2],
        ["(function (arguments, y = 1) { return arguments; })(8)", 8],
        ["(function (a = 0) { function arguments() {} return typeof arguments; })()", "function"],
        ["(function (a = () => arguments) { function arguments() {} return [typeof arguments, typeof a()]; })()", ["function", "object"]],
        ["(function (a = () => arguments) { let arguments = 3; return [arguments, typeof a()]; })()", [3, "object"]],
        ["(function () { return ((a = () => arguments) => { arguments = 1; return a(); })(); })()", 1],
    ],
    "closures and bindings across body, eval and frames": [
        ["(function (x, g = () => x) { var h = () => eval('x = 8'); h(); return g(); })(5)", 8],
        ["(function (x, g = () => x) { var h = () => { x = 6; return [eval('x'), x]; }; return [h(), g()]; })(5)", [[6, 6], 6]],
        ["(function (x, g = () => x) { var h = () => { eval('var x = 2'); return [eval('x'), x]; }; return [h(), x, g()]; })(5)", [[2, 2], 5, 5]],
        ["(function (x, g = () => { eval('var x = 2'); return x; }) { x = 9; return [g(), x]; })(5)", [2, 9]],
        ["(function (x, y = 1) { var h = () => { eval('var x = 2'); return x; }; return [h(), x, eval('x')]; })(5)", [2, 5, 5]],
        ["(function (x, y = 1) { eval('var x = 2'); return (() => eval('x'))(); })(5)", 2],
        ["(function () { var K = 'outer'; return (function (K, g = () => K) { eval('var K = 1'); return [(() => K)(), g()]; })('p'); })()", [1, "p"]],
        ["(function (x, g = () => x) { function x() {} return [typeof x, g()]; })(5)", ["function", 5]],
        ["(function (x, g = (v) => { if (v !== undefined) x = v; return x; }) { var x = 2; g(9); return [x, g()]; })(5)", [2, 9]],
        ["(function () { var p = (function (x, g = () => x, s = (v) => { x = v; }) { x = 7; return [g, s]; })(5); var a = p[0](); p[1](8); return [a, p[0]()]; })()", [7, 8]],
        ["(function () { try { (function (x, g = () => x) { x = 7; throw g; })(5); } catch (g) { return g(); } })()", 7],
        ["(function () { function t(f) { var a = 1, b = 2; return f(a + b); } return (function (x, g = () => x) { x = 7; return t(g); })(5); })()", 7],
        ["(function () { var it = (function* (x, g = () => x) { x = 7; yield g(); x = 9; yield g(); })(5); return [it.next().value, it.next().value]; })()", [7, 9]],
        ["(function () { var leak; var it = (function* (x, s = (leak = (v) => { x = v; })) { var x; yield x; })(1); leak(2); return it.next().value; })()", 1],
        ["(function () { var leak; var it = (function* (x, s = (leak = (v) => { x = v; })) { yield x; })(1); leak(2); return it.next().value; })()", 2],
        ["(function (x, g = () => x) { var r = []; for (let i = 0; i < 3; i++) { x = i; r.push(() => x); } return [g(), r[0]()]; })(5)", [2, 2]],
        ["(function (x, y = (x = 10)) { var x; return x; })(5)", 10],
        ["(function ({ a = 1 } = { get a() { return 2; } }, g = () => a) { a = 3; return g(); })()", 3],
        ["(function (x, g = new Proxy(() => x, {})) { x = 7; return g(); })(5)", 7],
        ["(function outer(x, g = () => x) { return (function () { x = 12; return g(); })(); })(5)", 12],
        ["(function (a, b = () => a, c = () => d, d) { a = 1; d = 2; return [b(), c()]; })()", [1, 2]],
        ["(function () { const K = 1; return (function (K = 2, g = () => K) { K = 3; return [K, g()]; })(); })()", [3, 3]],
        ["(function () { const Q = 1; return (function (a = 0, Q = 2) { var g = () => Q; return [Q, g()]; })(); })()", [2, 2]],
        ["(function ({ [(\"k\")]: a, ...b }, c = 3) { return [a, b, c]; })({ k: 1, z: 2 })", [1, { z: 2 }, 3]],
        ["Function('x', 'g = () => x', 'x = 7; return g()')(5)", 7],
        ["(function (x, y = 1) { { let x = 2; } return x; })(5)", 5],
    ],
    "parameter list errors and temporal dead zone": [
        ["(function (a = b, b) { return 0; })()", RE],
        ["(function (a = () => b, b = a()) { return 0; })()", RE],
        ["(function ({ [y]: a }, y) { return 1; })({}, 'k')", RE],
        ["(function ({ [(() => y)()]: a }, y) { return a; })({ k: 3 }, 'k')", RE],
        ["(function (x, y = eval('var x')) { return x; })(5)", SE],
        ["(function (x, y = eval('function x() {}')) { return x; })(5)", SE],
        ["(function ({ x }, y = eval('var x')) { return x; })({ x: 5 })", SE],
        ["(function (x, y = eval('var arguments')) { return 1; })(5)", SE],
        ["(function (x, y = 1) { let x; })", SE],
        ["(function (x, y = 1) { const x = 1; })", SE],
        ["(function (x, y = 1) { class x {} })", SE],
        ["(function ({ x }, y = 1) { let x; })", SE],
        ["(function ([x] = [], y) { let x; })", SE],
        ["(function (...x) { let x; })", SE],
        ["(function (...[x]) { const x = 1; })", SE],
        ["(function ([x]) { let x; })", SE],
        ["((x, y = 1) => { let y; })", SE],
    ],
    "block functions never touch a parameter": [
        ["(function (x) { { function x() {} } return x; })(5)", 5],
        ["(function (x, y = 1) { { function x() {} } return x; })(5)", 5],
        ["(function (x, g = () => x) { { function x() {} } return [x, g()]; })(5)", [5, 5]],
        ["(function ([x]) { { function x() {} } return x; })([5])", 5],
        ["(function ({ x }, y = 1) { { function x() {} } return x; })({ x: 5 })", 5],
        ["(function (...x) { { function x() {} } return x; })(5)", [5]],
        ["(function (a = 0, ...[x]) { { function x() {} } return x; })(1, 5)", 5],
        ["(function (a = 0) { { function z() {} } return typeof z; })()", "function"],
    ],
    "a block function in eval that meets a lexical binding is not hoisted": [
        ["(function (x, y = eval('{ function x() {} } 1')) { return [x, y]; })(5)", [5, 1]],
        ["(function (x, y = eval('if (1) function x() {} 1')) { return x; })(5)", 5],
        ["(function (x, y = eval('{ function arguments() {} } 1')) { return typeof arguments; })(5)", "object"],
        ["(function (x, y = eval('var q = 1; { function x() {} } q')) { return [x, y]; })(5)", [5, 1]],
        ["(function (x, y = eval('{ function z() {} } typeof z')) { return y; })(5)", "function"],
        ["(function () { { let x = 3; eval('{ function x() {} }'); return x; } })()", 3],
        ["(function () { let x = 3; eval('{ function x() {} }'); return x; })()", 3],
        ["(function () { { let pbx = 3; eval('{ function pbx() {} }'); } return typeof pbx; })()", "undefined"],
        ["(function (x) { eval('{ function x() {} }'); return typeof x; })(5)", "function"],
        ["(function () { try { throw { e: 1 }; } catch ({ e }) { eval('{ function e() {} }'); return typeof e; } })()", "number"],
        ["(function () { let x = 3; try { throw 1; } catch (x) { eval('{ function x() {} }'); return typeof x; } })()", "number"],
        ["(function () { let x = 3; eval('var x; { function x() {} }'); })()", SE],
        ["(function () { let x = 3; eval('{ function x() {} } var x'); })()", SE],
        ["(function () { let x = 3; eval(\"eval('{ function x() {} }')\"); return x; })()", 3],
        ["(function (x, g = () => x) { eval('{ function x() {} }'); return [typeof x, typeof g()]; })(5)", ["function", "number"]],
        ["(function (x, y = 1) { eval('{ function x() {} }'); return typeof x; })(5)", "function"],
    ],
    "no parameter expressions keeps one binding": [
        ["(function (x) { x = 9; return [arguments[0], x]; })(5)", [9, 9]],
        ["(function (x) { arguments[0] = 3; return x; })(5)", 3],
        ["(function (x) { var x; return [x, arguments[0]]; })(5)", [5, 5]],
        ["(function (x) { var x = 2; return [x, arguments[0]]; })(5)", [2, 2]],
        ["(function (x) { function x() {} return typeof arguments[0]; })(5)", "function"],
        ["(function (x) { eval('var x; x = 3'); return [x, arguments[0]]; })(5)", [3, 3]],
        ["(function ([x]) { eval('var x'); return x; })([5])", 5],
        ["(function (...x) { eval('var x'); return x; })(5)", [5]],
        ["(function ({ x }) { var x; var g = () => x; x = 4; return g(); })({ x: 5 })", 4],
    ],
    "function name stays outside parameters and body": [
        ["(function f(a = 1) { eval('var f = 1'); return typeof f; })()", "number"],
        ["(function f() { eval('var f = 1'); return typeof f; })()", "number"],
        ["(function f() { eval('var f'); return typeof f; })()", "undefined"],
        ["(function f() { return eval('typeof f'); })()", "function"],
        ["(function f() { eval('f = 2'); return typeof f; })()", "function"],
        ["(function f(f = 1) { return eval('f'); })()", 1],
        ["(function f(f) { return eval('f'); })(4)", 4],
        ["(function f(f = 1) { var g = () => eval('f'); return g(); })()", 1],
        ["(function f(a = () => f) { eval('var f = 1'); return [f, typeof a()]; })()", [1, "function"]],
        ["(function f(a = eval('var f = 1; f')) { return [a, f]; })()", [1, 1]],
        ["(function f(a = () => eval('f = 1; typeof f')) { return a(); })()", "function"],
        ["(function f(a = eval('f = 1; typeof f')) { return a; })()", "function"],
        ["(function f() { return (() => eval('f = 1; typeof f'))(); })()", "function"],
        ["(function () { 'use strict'; return (function f() { return (() => eval('f = 1'))(); })(); })()", TE],
        ["(function () { 'use strict'; return (function f(a = () => eval('f = 1')) { return a(); })(); })()", TE],
        ["(function () { 'use strict'; return (function f() { return eval('f = 1'); })(); })()", TE],
    ],
    "duplicate parameter names: direct eval finds the last one": [
        ["(function (x, x) { return typeof eval('x'); })(5)", "undefined"],
        ["(function (x, x) { return eval('x'); })(1, 2)", 2],
        ["(function (x, y, x) { eval('x = 3'); return [x, arguments[0], arguments[2]]; })(5, 6, 7)", [3, 5, 3]],
        ["(function (x, x) { return eval('eval(\"x\")'); })(1, 2)", 2],
        ["(function (x, x) { return eval('() => x')(); })(1, 2)", 2],
        ["(function (x, x) { return (function () { return eval('x'); })(); })(1, 2)", 2],
        ["(function (x, x) { var g = function () { eval('x = 9'); }; g(); return [x, arguments[0], arguments[1]]; })(1, 2)", [9, 1, 9]],
    ],
};

export function wanted(w) {
    return w === SE || w === RE || w === TE ? "throw " + w : JSON.stringify(w);
}
