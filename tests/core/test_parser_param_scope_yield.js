// covers: c:src/parser/parser.inc.c
// A computed key in a parameter pattern is an expression, so the body gets its own var scope (ECMAScript 10.2.11 step 27), and
// `yield / x` divides where yield is an identifier while a nested generator still reads `yield /re/` as a regular expression.
// Mutants: no flag for the computed key; yield always followed by a regular expression.
import { suite } from "../lib/kit.js";

const t = suite("parser-param-scope-yield");
const run = (src) => (0, eval)(src);

t.test("computed keys evaluate in the parameter scope", (a) => {
    a.eq(run("var k1='a'; (function({[k1]: y}) { var k1='b'; return y })({a:1,b:2})"), 1, "function");
    a.eq(run("var k2='a'; (({[k2]: y}) => { var k2='b'; return y })({a:1,b:2})"), 1, "arrow");
    a.eq(run("var k3='a'; (function([{[k3]: y}]) { var k3='b'; return y })([{a:1,b:2}])"), 1, "nested");
    a.eq(run("var k4='a'; ({m({[k4]: y}) { var k4='b'; return y }}).m({a:1,b:2})"), 1, "method");
    a.eq(run("var k5='a'; (function(p, {q, [k5]: y}) { var k5='b'; return y })(0, {a:1,b:2})"), 1, "after comma");
    a.eq(run("var k6='a'; (function(...{[k6]: y}) { var k6='b'; return y })()"), undefined, "rest");
    a.eq(run("(function([x], {y: [z]}) { var x; var z; return x + z })([1], {y: [2]})"), 3, "no expression: one scope");
});

t.test("yield as an identifier divides", (a) => {
    a.eq(run("var yield=8, g=2; ((a = yield / g) => a)()"), 4, "arrow default");
    a.eq(run("var yield=8; (function(){ var [b = yield / 2] = []; return b })()"), 4, "declaration pattern");
    a.eq(run("var yield=8, v; [v = yield / 2] = []; v"), 4, "assignment pattern");
    a.eq(run("var yield=8, v; for ([v = yield / 2] of [[]]); v"), 4, "for-of pattern");
    a.eq(run("var yield=8, p=2; ((a = p * yield / 2) => a)()"), 8, "after a product");
});

t.test("a nested generator keeps its regular expression", (a) => {
    for (const [name, src] of [
        ["function*", "((a = function*(){ yield /[)}\\]]/ }) => a().next().value.source)()"],
        ["method", "((a = {*m(){ yield /[)}\\]]/ }}) => a.m().next().value.source)()"],
        ["async method", "((a = {async *m(){ yield /[)}\\]]/ }}) => typeof a.m)()"],
        ["second class method", "((a = class { n(){} *m(){ yield /[)}\\]]/ } }) => typeof a)()"],
        ["pattern", "var v; [v = function*(){ yield /[)}\\]]/ }] = []; typeof v"],
    ]) a.ok(run(src), name);
});

t.test("a regular expression after a block or a control head", (a) => {
    for (const [name, body] of [
        ["if block", "if (1) {} /[)\\]}]/.test(\x27)\x27)"],
        ["bare block", "{} /[(\x27;]/.test(\x27}\x27)"],
        ["nested block", "{ {} /\x27/.test(\x27x\x27) }"],
        ["if head", "if (1) /[)]/.test(\x27)\x27)"],
        ["while head", "while (0) /[}]/.test(\x27)\x27)"],
        ["else block", "if (0) {} else {} /[)]/.test(\x27)\x27)"],
        ["try finally", "try {} finally {} /[)]/.test(\x27)\x27)"],
        ["object division", "var q = {} / 2, r = function () {} / 2, s = ({}) / 2, u = [{}] / 1"],
        ["call then division", "var f = () => 4; var q = f() / 2 / 1"],
    ]) {
        a.eq(run("((a = function () { " + body + " }) => 1)()"), 1, "arrow " + name);
        a.eq(run("var v" + name.replace(/ /g, "") + "; [v" + name.replace(/ /g, "") + " = function () { " + body + " }] = []; 1"), 1, "pattern " + name);
    }
});

await t.run();
