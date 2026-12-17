// covers: c:src/parser/parser.inc.c -- return() at a yield inside a for-of head pattern closes the pattern and loop iterators
// The head pattern runs with the loop's iterator record on the stack. When the parser did not mark that entry while the head was parsed, the return
// path closed the wrong records: a compile-time InternalError ("inconsistent stack size") or code that read a catch offset as a value.
import { suite } from "../lib/kit.js";

const t = suite("for_of_head_return");
const log = [];

const mk = (name, values) => ({
    [Symbol.iterator]() {
        let i = 0;
        return {
            next: () => ({ done: i >= values.length, value: values[i++] }),
            return: () => { log.push("close-" + name); return {}; },
        };
    },
});

const amk = (name, values) => ({
    [Symbol.asyncIterator]() {
        let i = 0;
        return {
            next: async () => ({ done: i >= values.length, value: values[i++] }),
            return: async () => { log.push("close-" + name); return {}; },
        };
    },
});

const SYNC = [
    ["head pattern", function* () { for (const [b = yield 1] of mk("loop", [mk("pat", [])])) {} }, "close-loop"],
    ["nested in a for-of", function* () { for (const x of mk("outer", [1])) { for (const [b = yield 1] of mk("loop", [mk("pat", [])])) {} } }, "close-loop,close-outer"],
    ["inside try/finally", function* () { try { for (const [b = yield 1] of mk("loop", [mk("pat", [])])) {} } finally { log.push("fin"); } }, "close-loop,fin"],
    ["inside try/catch in for-in", function* () { for (const k in { a: 1 }) { try { for (const [b = yield 1] of mk("loop", [mk("pat", [])])) {} } catch (e) {} } }, "close-loop"],
    ["object pattern", function* () { for (const { b = yield 1 } of mk("loop", [{}])) {} }, "close-loop"],
    ["var pattern", function* () { for (var [b = yield 1] of mk("loop", [mk("pat", [])])) {} }, "close-loop"],
    ["let pattern", function* () { for (let [b = yield 1] of mk("loop", [mk("pat", [])])) {} }, "close-loop"],
    ["assignment pattern", function* () { const o = {}; for ([o[yield 1]] of mk("loop", [mk("pat", [1])])) {} }, "close-pat,close-loop"],
    ["member target", function* () { for ((yield 1).p of mk("loop", [1])) {} }, "close-loop"],
    ["member target named of", function* () { const o = { of: {} }; for (o.of[yield 1] of mk("loop", [1])) {} }, "close-loop"],
    ["variable named of", function* () { for (const [of = yield 1] of mk("loop", [mk("pat", [])])) {} }, "close-loop"],
    ["member target named in", function* () { const o = { in: {} }; for (o.in[yield 1] of mk("loop", [1])) {} }, "close-loop"],
    ["member in after a computed key", function* () { const o = {}; for (o[yield 1].in of mk("loop", [1])) {} }, "close-loop"],
    ["member in below a member", function* () { const o = { x: { in: {} } }; for (o.x.in[yield 1] of mk("loop", [1])) {} }, "close-loop"],
    ["member of below in", function* () { const o = { in: { of: {} } }; for (o.in.of[yield 1] of mk("loop", [1])) {} }, "close-loop"],
    ["member in below of", function* () { const o = { of: { in: {} } }; for (o.of.in[yield 1] of mk("loop", [1])) {} }, "close-loop"],
    ["member in inside try/finally", function* () { const o = { in: {} }; try { for (o.in[yield 1] of mk("loop", [1])) {} } finally { log.push("fin"); } }, "close-loop,fin"],
    ["member in nested in a for-of", function* () { const o = {}; for (const x of mk("outer", [1])) { for (o[yield 1].in of mk("loop", [1])) {} } }, "close-loop,close-outer"],
    ["pattern after a member in", function* () { const o = { in: {} }; for ([o.in[yield 1]] of mk("loop", [mk("pat", [1])])) {} }, "close-pat,close-loop"],
    ["for-in member named in", function* () { const o = { in: {} }; try { for (o.in[yield 1] in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-in with in after a computed key", function* () { const o = {}; try { for (o[yield 1].in in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["optional member in the iterable", function* () { const o = {}; for (o[yield 1] of mk("loop", o?.in || [1])) {} }, "close-loop"],
    ["for-in pattern is not an iterator", function* () { try { for (const [x, y, b = yield 1] in { ab: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-in variable named of", function* () { try { const o = {}; for (o[yield 1] in { ab: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["let of in", function* () { for (const x of mk("outer", [1])) { for (let of in { a: yield 1 }) {} } }, "close-outer"],
    ["for-in target starting with of", function* () { const of = {}; try { for (of[yield 1] in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-in member named of", function* () { const o = { of: {} }; try { for (o.of[yield 1] in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-in key expression using in", function* () { const o = {}; try { for (o[("a" in o) + (yield 1)] in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-of target starting with of", function* () { const of = {}; for (of[yield 1] of mk("loop", [1])) {} }, "close-loop"],
    ["for-in over a variable named of", function* () { const of = { a: 1 }, o = {}; try { for (o[yield 1] in of) {} } finally { log.push("fin"); } }, "fin"],
    ["of in the iterable only", function* () { for (const x of [yield 1]) {} }, ""],
    ["for-in new of()", function* () { const of = function () { return {}; }; try { for (new of(yield 1).x in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-in function named of", function* () { try { for (function of() {}[yield 1] in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-in generator named of", function* () { try { for (function* of() {}[yield 1] in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-in class named of", function* () { try { for (class of {}[yield 1] in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["for-in class extending of", function* () { const of = function () {}; try { for (class extends of { [yield 1]() {} }.x in { a: 1 }) {} } finally { log.push("fin"); } }, "fin"],
    ["keyword property new before of", function* () { const o = { new: {} }; for (o[yield 1].new of mk("loop", [1])) {} }, "close-loop"],
    ["keyword property class before of", function* () { const o = { class: {} }; for (o[yield 1].class of mk("loop", [1])) {} }, "close-loop"],
    ["keyword property function before of", function* () { const o = { function: {} }; for (o[yield 1].function of mk("loop", [1])) {} }, "close-loop"],
    ["keyword property extends before of", function* () { const o = { extends: {} }; for (o[yield 1].extends of mk("loop", [1])) {} }, "close-loop"],
];

t.test("return at a yield in a for head closes exactly the open iterators", (a) => {
    for (const [name, gen, want] of SYNC) {
        log.length = 0;
        const g = gen();
        a.eq(g.next().done, false, name + " yields");
        const r = g.return(5);
        a.eq(r.value, 5, name + " value");
        a.eq(r.done, true, name + " done");
        a.eq(log.join(), want, name + " closes");
    }
});

t.test("async generator for-await and for-of heads", async (a) => {
    const cases = [
        ["for await head", async function* () { for await (const [b = yield 1] of amk("loop", [mk("pat", [undefined, 2])])) {} }, "close-pat,close-loop"],
        ["for await nested", async function* () { for await (const x of amk("outer", [1])) { for (const k in { q: 1 }) { try { for (const v of mk("mid", [1])) { for (const [b = yield 1] of mk("loop", [mk("pat", [undefined, 2])])) {} } } catch (e) {} } } }, "close-pat,close-loop,close-mid,close-outer"],
        ["sync for-of head", async function* () { for (const [b = yield 1] of mk("loop", [mk("pat", [undefined, 2])])) {} }, "close-pat,close-loop"],
        ["for await member in", async function* () { const o = { in: {} }; for await (o.in[yield 1] of amk("loop", [1])) {} }, "close-loop"],
        ["for-of member in", async function* () { const o = { in: {} }; for (o.in[yield 1] of mk("loop", [1])) {} }, "close-loop"],
    ];
    for (const [name, gen, want] of cases) {
        log.length = 0;
        const g = gen();
        a.eq((await g.next()).done, false, name + " yields");
        const r = await g.return(5);
        a.eq(r.value, 5, name + " value");
        a.eq(r.done, true, name + " done");
        a.eq(log.join(), want, name + " closes");
    }
});

t.test("return at a later yield of one head", (a) => {
    const cases = [
        ["two defaults", function* () { for (const [x = yield 1, y = yield 2] of mk("loop", [mk("pat", [])])) {} }, "close-loop"],
        ["two computed targets", function* () { const o = {}; for ([o[yield 1], o[yield 2]] of mk("loop", [mk("pat", [1, 2, 3])])) {} }, "close-pat,close-loop"],
        ["nested patterns", function* () { for (const [[x = yield 1, y = yield 2]] of mk("loop", [mk("pat", [mk("in", [])])])) {} }, "close-pat,close-loop"],
        ["for-in with an outer loop", function* () { const o = {}; for (const v of mk("outer", [1])) { for (o[(yield 1) + (yield 2)] in { a: 1 }) {} } }, "close-outer"],
    ];
    for (const [name, gen, want] of cases) {
        log.length = 0;
        const g = gen();
        a.eq(g.next().value, 1, name);
        a.eq(g.next().value, 2, name + " second yield");
        a.eq(g.return(5).value, 5, name + " value");
        a.eq(log.join(), want, name + " closes");
    }
});

t.test("a yield* in a head whose delegate completes on return", (a) => {
    const inner = { [Symbol.iterator]: () => ({ next: () => ({ done: false, value: 1 }), return: () => { log.push("close-inner"); return { done: true, value: 9 }; } }) };
    const cases = [
        ["for-of", function* () { const o = {}; for (o[yield* inner] of mk("loop", [1])) {} }, "close-inner,close-loop"],
        ["for-in", function* () { const o = {}; try { for (o[yield* inner] in { a: 1 }) {} } finally { log.push("fin"); } }, "close-inner,fin"],
        ["pattern", function* () { for (const [x = yield* inner] of mk("loop", [mk("pat", [])])) {} }, "close-inner,close-loop"],
    ];
    for (const [name, gen, want] of cases) {
        log.length = 0;
        const g = gen();
        a.eq(g.next().value, 1, name);
        const r = g.return(5);
        a.eq(r.value + " " + r.done, "9 true", name + " result");
        a.eq(log.join(), want, name + " closes");
    }
});

t.test("return at a yield in the iterable of a using head", (a) => {
    const build = (body) => new Function("mk", "log", "return function* () { " + body + " }")(mk, log);
    const cases = [
        ["using", "for (using x of (yield 1)) {}", ""],
        ["using inside a loop", "for (const v of mk('outer', [1])) { for (using x of (yield 1)) {} }", "close-outer"],
        ["using inside try/finally", "try { for (using x of (yield 1)) {} } finally { log.push('fin') }", "fin"],
    ];
    for (const [name, body, want] of cases) {
        log.length = 0;
        const g = build(body)();
        a.eq(g.next().value, 1, name);
        a.eq(g.return(5).value, 5, name + " value");
        a.eq(log.join(), want, name + " closes");
        log.length = 0;
        const h = build(body)();
        h.next();
        a.eq(h.next([{ [Symbol.dispose]: () => log.push("dispose") }]).done, true, name + " completes");
        a.eq(log.filter((x) => x === "dispose").length, 1, name + " disposes");
    }
});

t.test("return at a yield in the iterable of an await using head", async (a) => {
    const g = new Function("log", "return async function* () { try { for await (await using x of (yield 1)) {} } finally { log.push('fin') } }")(log)();
    log.length = 0;
    a.eq((await g.next()).value, 1);
    a.eq((await g.return(5)).value, 5);
    a.eq(log.join(), "fin");
});

t.test("a throw at the yield and a normal resume still work", (a) => {
    for (const [name, gen, want] of SYNC.slice(0, 3)) {
        log.length = 0;
        const g = gen();
        g.next();
        a.throws(() => g.throw(new RangeError("x")), RangeError, name);
        a.eq(log.join(), want, name + " closes on throw");
        const h = gen();
        h.next();
        a.eq(h.next(7).done, true, name + " resumes to completion");
    }
});

await t.run();
