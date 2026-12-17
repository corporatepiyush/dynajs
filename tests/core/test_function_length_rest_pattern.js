// covers: c:src/parser/parser.inc.c -- a destructured rest parameter is not counted by Function.prototype.length
// ECMAScript ExpectedArgumentCount stops before the rest parameter, whether it binds a name or a pattern, and BindingRestElement takes no
// initializer. Counting a rest pattern also made defined_arg_count exceed arg_count, which the bytecode reader refuses.
import { suite } from "../lib/kit.js";

const t = suite("function_length_rest_pattern");

const LENGTHS = [
    ["(...[a]) => 0", 0],
    ["(...{length}) => 0", 0],
    ["(function (...[]) {})", 0],
    ["(function (a, ...[b]) {})", 1],
    ["(function (a, ...{p: []}) {})", 1],
    ["(function* (a, b, ...[]) {})", 2],
    ["(async (x, ...[y = 2]) => 0)", 1],
    ["(async function* (...[[]]) {})", 0],
    ["({ m(a, ...[b]) {} }).m", 1],
    ["(class { static s(...[a]) {} }).s", 0],
    ["(class { constructor(a, ...{b}) {} })", 1],
    ["new Function('a', '...[b]', '')", 1],
    ["(function (a, [b], ...c) {})", 2],
    ["(function (a, [b] = [], c) {})", 1],
    ["(function ([a], {b}, ...[c = 1]) {})", 2],
    ["(function (a = 1, ...[b]) {})", 0],
];

t.test("length stops before a rest pattern", (a) => {
    for (const [src, want] of LENGTHS) a.eq((0, eval)(src).length, want, src);
});

t.test("the rest pattern still binds the remaining arguments", (a) => {
    a.eq(JSON.stringify(((x, ...[b, c = 3]) => [x, b, c])(1, 2)), "[1,2,3]", "array pattern with an inner default");
    a.eq((function (x, ...{ length }) { return x + length; })(10, 1, 2, 3), 13, "object pattern reads the rest array");
    a.eq((function (...[x, ...[y, ...z]]) { return z.join(); })(1, 2, 3, 4), "3,4", "nested rest patterns");
});

const BAD = [
    "(function (...[a] = []) {})",
    "(...{a} = {}) => 0",
    "(async (...[a] = [1]) => 0)",
    "({ m(...[x] = 2) {} })",
    "(function* (a, ...{} = 1) {})",
    "new Function('...[a]=[]', '')",
    "(function (...[a], b) {})",
];

t.test("a rest pattern takes no initializer and nothing follows it", (a) => {
    for (const src of BAD) a.throws(() => (0, eval)(src), SyntaxError, src);
});


await t.run();
