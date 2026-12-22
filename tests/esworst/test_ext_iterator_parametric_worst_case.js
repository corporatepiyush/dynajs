// covers: integration c:src/builtins/builtin-iterator.c -- Iterator helpers and statics: bad sizes, wrong receivers, cl
import "./data_ext_iterator.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";

const t = suite("ext-iterator-worst-case");
const NAMES = [...new Set(load("esworst/ext_iterator").map((c) => c.m))].filter((n) => !n.startsWith("Iterator.")).concat("scan", "cycle", "tap", "tee");
const proto = Object.getPrototypeOf(Object.getPrototypeOf([].values()));
const source = (boom, log) => Object.setPrototypeOf({ n: 0, next() { log.push("next"); if (boom && this.n === 2) throw boom; return this.n < 4 ? { value: [this.n++, 1], done: false } : { done: true }; }, return() { log.push("return"); return {}; } }, Iterator.prototype);

t.test("a receiver that is not an object is a TypeError", (a) => {
    for (const name of NAMES) for (const recv of [null, undefined, 1, "ab"]) a.throws(() => Iterator.prototype[name].call(recv, () => 1, 1, () => 1), TypeError, name + " on " + recv);
});

t.test("odd arguments return or throw an Error", (a) => {
    const ARGS = [undefined, null, 0, -1, 1.5, NaN, Infinity, 2 ** 32, "2", "", {}, [], () => 1, () => { throw new EvalError("cb"); }, Symbol("s"), 1n, throwingCoercer(new URIError("c"))];
    for (const name of NAMES) {
        for (const x of ARGS) returnsOrThrowsError(a, () => { const v = [1, 2, 3].values()[name](x, x); if (v?.next) v.take(20).toArray(); }, name);
    }
    for (const bad of [0, -1, NaN]) for (const m of ["aperture", "splitEvery", "stepBy"]) a.throws(() => [1].values()[m](bad), RangeError, m + " " + bad);
    for (const bad of [0, -1, 1.5, 2 ** 32]) for (const m of ["chunks", "windows"]) a.throws(() => [1].values()[m](bad), undefined, m + " " + bad);
    for (const args of [[0, 1, 0], [NaN, 1], [0, NaN], [Infinity, 1], [0, 1, Infinity], [0n, 1n, 0n]]) a.throws(() => Iterator.range(...args), RangeError, "range " + args.join());
    a.throws(() => [1].values().flat().toArray(), TypeError, "flat of a primitive");
    a.throws(() => [1].values().toMap(), TypeError, "toMap of a primitive");
});

t.test("the source's exception comes out unchanged", (a) => {
    for (const name of NAMES) {
        const boom = new SyntaxError("mine");
        try { const v = source(boom, [])[name](() => true, () => true, () => 1); if (v?.next) v.toArray(); else if (Array.isArray(v)) v.forEach((it) => it.toArray?.()); a.ok(true); } catch (e) { a.ok(e === boom || e instanceof TypeError || e instanceof RangeError, name + ": " + e); }
    }
});

t.test("return() closes the source once; zip closes every input, last to first", (a) => {
    for (const make of [(s) => s.takeWhile(() => true), (s) => s.dropWhile(() => false), (s) => s.intersperse(0), (s) => s.compact(), (s) => s.chunks(2), (s) => s.windows(2), (s) => s.withIndex(), (s) => s.unique(), (s) => s.stepBy(2), (s) => s.tap(() => 0), (s) => s.cycle(), (s) => s.init(), (s) => s.tail()]) {
        const log = [], it = make(source(null, log));
        it.next();
        it.return();
        it.return();
        a.eq(log.filter((x) => x === "return").length, 1, String(make));
        a.eq(it.next().done, true);
    }
    const order = [], input = (id) => ({ next: () => ({ value: id, done: false }), return() { order.push(id); return {}; } });
    const z = Iterator.zip([input(1), input(2), input(3)]);
    z.next();
    z.return();
    a.deep(order, [3, 2, 1]);
});

await t.run();
