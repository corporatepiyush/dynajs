// covers: integration c:src/builtins/builtin-typed-array.c -- Object static extensions: nil arguments, prototype paths, cycl
import "./data_ext_object.js";
import { load } from "../lib/memory.js";
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, hostileProxy, throwingCoercer } from "../lib/worstcase.js";

const t = suite("ext-object-worst-case");
const NAMES = [...new Set(load("esworst/ext_object").map((c) => c.m))];
const ARGS = () => [undefined, null, 0, -1, NaN, "a", "a.b", {}, { a: { b: 1 } }, [], ["a"], [["a", 1]], () => true, () => { throw new EvalError("cb"); }, Symbol("s"), 1n, Object.create(null), new Map(), hostileProxy(new URIError("trap")), throwingCoercer(new URIError("coerce"))];

t.test("every static on hostile argument lists returns or throws an Error", (a) => {
    const picks = words("esworst/ext_object_hostile", sanScale(300, 60), 4);
    for (const name of NAMES) {
        for (const [n, ...w] of picks) {
            const A = ARGS(), args = w.slice(0, n % 4).map((x) => A[x % A.length]);
            returnsOrThrowsError(a, () => Object[name](...args), name);
        }
    }
});

t.test("set, assocPath and merges never reach a prototype", (a) => {
    for (const path of ["__proto__.polluted", "constructor.prototype.polluted", ["__proto__", "polluted"], ["a", "__proto__", "polluted"]]) {
        returnsOrThrowsError(a, () => Object.set({ a: {} }, path, 1), "set " + path);
        returnsOrThrowsError(a, () => Object.assocPath(path, 1, { a: {} }), "assocPath " + path);
        returnsOrThrowsError(a, () => Object.modifyPath(path, () => 1, { a: {} }), "modifyPath " + path);
    }
    const hostile = JSON.parse('{"__proto__": {"polluted": 1}, "constructor": {"prototype": {"polluted": 1}}}');
    for (const name of ["mergeRight", "mergeLeft", "mergeDeepRight", "mergeDeepLeft", "defaults"]) returnsOrThrowsError(a, () => Object[name]({}, hostile), name);
    a.eq({}.polluted, undefined);
    a.eq(Object.prototype.polluted, undefined);
});

t.test("cycles are a RangeError for clone and equals; very deep objects do not crash", (a) => {
    const cyc = {};
    cyc.self = cyc;
    const other = {};
    other.self = other;
    a.throws(() => Object.clone(cyc), RangeError);
    a.throws(() => Object.equals(cyc, other), RangeError);
    let deep = {};
    for (let i = 0; i < 200000; i++) deep = { a: deep };
    for (const f of [() => Object.clone(deep), () => Object.equals(deep, deep), () => Object.mergeDeepRight(deep, deep)]) returnsOrThrowsError(a, f, "deep");
});

await t.run();
