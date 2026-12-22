// covers: c:src/modules/libc/libc-fetch.c
// AbortSignal.any converts its argument with the iterator protocol itself, never through the replaceable Array.from.
// Mutant: collecting through globalThis.Array.from.
import { suite } from "../lib/kit.js";

const t = suite("abortsignal-any-iterable");

t.test("a replaced Array.from is never called", (a) => {
    const orig = Array.from;
    let calls = 0;
    const c = new AbortController();
    let s;
    Array.from = () => { calls++; return []; };
    try { s = AbortSignal.any([c.signal]); } finally { Array.from = orig; }
    a.eq(calls, 0);
    c.abort("why");
    a.eq(s.aborted, true);
    a.eq(s.reason, "why");
});

t.test("any iterable of signals works, in order", (a) => {
    const x = new AbortController(), y = new AbortController();
    y.abort("y");
    x.abort("x");
    a.eq(AbortSignal.any(new Set([y.signal, x.signal])).reason, "y");
    a.eq(AbortSignal.any((function* () { yield x.signal; yield y.signal; })()).reason, "x");
    a.eq(AbortSignal.any([]).aborted, false);
    const many = Array.from({ length: 100 }, () => new AbortController());
    const s = AbortSignal.any(many.map((m) => m.signal));
    many[99].abort("last");
    a.eq(s.reason, "last");
    const arr = [x.signal];
    arr[Symbol.iterator] = function* () { yield y.signal; };
    a.eq(AbortSignal.any(arr).reason, "y", "own @@iterator is honoured");
});

t.test("non-iterables, bad elements and abrupt iterators throw", (a) => {
    const c = new AbortController();
    for (const v of [undefined, null, 1, "ab", {}, { length: 1, 0: c.signal }])
        a.throws(() => AbortSignal.any(v), TypeError, String(v));
    a.throws(() => AbortSignal.any([c.signal, {}]), TypeError, "element");
    a.throws(() => AbortSignal.any({ [Symbol.iterator]: () => 1 }), TypeError, "iterator not an object");
    a.throws(() => AbortSignal.any({ [Symbol.iterator]: () => ({ next: () => 1 }) }), TypeError, "result not an object");
    const boom = new RangeError("boom");
    for (const it of [
        { [Symbol.iterator]() { throw boom; } },
        { [Symbol.iterator]: () => ({ get next() { throw boom; } }) },
        { [Symbol.iterator]: () => ({ next() { throw boom; } }) },
        { [Symbol.iterator]: () => ({ next: () => ({ get done() { throw boom; } }) }) },
        { [Symbol.iterator]: () => ({ next: () => ({ done: false, get value() { throw boom; } }) }) },
    ]) a.throws(() => AbortSignal.any(it), RangeError);
    let n = 0;
    a.throws(() => AbortSignal.any({ [Symbol.iterator]: () => ({ next: () => (n++ < 20 ? { value: c.signal, done: false } : (() => { throw boom; })()) }) }), RangeError, "after collecting");
});

t.test("a source listed twice aborts its dependent once, direct or through another dependent", (a) => {
    const c = new AbortController();
    const flat = AbortSignal.any([c.signal, c.signal]);
    let hits = 0;
    flat.addEventListener("abort", () => hits++);
    c.abort(1);
    a.eq(hits, 1);
    const d = new AbortController();
    const inner = AbortSignal.any([d.signal, d.signal]);
    const outer = AbortSignal.any([inner, d.signal, inner]);
    let n = 0;
    inner.addEventListener("abort", () => n++);
    outer.addEventListener("abort", () => n++);
    d.abort(2);
    a.eq(n, 2);
});

await t.run();
