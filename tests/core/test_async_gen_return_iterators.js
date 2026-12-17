// covers: c:src/parser/parser.inc.c -- return in an async generator closes sync iterators without await and async iterators with await
// The return path treated every open iterator as async: an exhausted destructuring iterator threw "cannot read property 'return' of undefined",
// a sync return() result was awaited, and a for-await return() resolving to a primitive passed the object check made before the await.
import { suite } from "../lib/kit.js";

const t = suite("async_gen_return_iterators");
const log = [];
const L = (x) => log.push(x);
const mk = (name, values, ret) => ({
    [Symbol.iterator]() {
        let i = 0;
        return {
            next: () => ({ done: i >= values.length, value: values[i++] }),
            return: ret || (() => { L("close-" + name); return {}; }),
        };
    },
});
const amk = (name, values, ret) => ({
    [Symbol.asyncIterator]() {
        let i = 0;
        return {
            next: async () => ({ done: i >= values.length, value: values[i++] }),
            return: ret || (async () => { L("close-" + name); return {}; }),
        };
    },
});
const build = (src) => new Function("mk", "amk", "L", "return " + src)(mk, amk, L);

const EXHAUSTED = [
    ["const pattern", "const [a, b = yield 1] = [];", []],
    ["assignment pattern", "let a, b; [a, b = yield 1] = [];", []],
    ["member target after the end", "const o = {}; [o.a, o[yield 1]] = [1];", []],
    ["after elisions", "const [, , b = yield 1] = [];", []],
    ["rest consumes the iterator", "const [a, ...[b = yield 1]] = [1];", []],
    ["object default after the end", "const [a = 1, { b = yield 1 } = {}] = [];", []],
    ["inner exhausted, outer open", 'const [[a, b = yield 1]] = mk("o", [[], 2]);', ["close-o"]],
    ["inner open, outer exhausted", 'const [x, y, [b = yield 1] = mk("i", [undefined, 2])] = [];', ["close-i"]],
    ["for-await head", "for await (const [a, b = yield 1] of [[]]) {}", []],
    ["for-await head, async source", 'for await (const [a, b = yield 1] of amk("loop", [[]])) {}', ["close-loop"]],
    ["for-of head", 'for (const [a, b = yield 1] of mk("loop", [[]])) {}', ["close-loop"]],
    ["catch parameter", "try { throw [] } catch ([a, b = yield 1]) {} finally { L('fin') }", ["fin"]],
];

const WRAPS = [
    ["plain", (b) => b, []],
    ["in for-of", (b) => 'for (const _ of mk("outer", [1])) { ' + b + " }", ["close-outer"]],
    ["in for-await", (b) => 'for await (const _ of amk("aouter", [1])) { ' + b + " }", ["close-aouter"]],
    ["in try/finally", (b) => "try { " + b + ' } finally { L("outer-fin") }', ["outer-fin"]],
];

for (const [name, body, want] of EXHAUSTED) {
    t.test("return() with " + name, async (a) => {
        for (const [wn, wrap, more] of WRAPS) {
            log.length = 0;
            const g = build("async function* () { " + wrap(body) + " }")();
            a.eq((await g.next()).done, false, wn + " yields");
            const r = await g.return(5);
            a.eq(r.value, 5, wn + " value");
            a.eq(r.done, true, wn + " done");
            a.eq(log.join(), want.concat(more).join(), wn + " order");
        }
    });
}

const run = async (src) => {
    log.length = 0;
    const g = build(src)();
    await g.next();
    const r = await g.return(5);
    return [r.value, r.done, log.join()].join("|");
};
const SYNC_HOLDERS = [
    ["for-of", (it) => "for (const x of " + it + ") { yield 1 }"],
    ["destructuring", (it) => "const [a = yield 1] = " + it + ";"],
];
const it = (ret) => 'mk("s", [undefined, 2], ' + ret + ")";

for (const [name, hold] of SYNC_HOLDERS) {
    t.test("a sync iterator in " + name + " is closed without await", async (a) => {
        a.eq(await run("async function* () { " + hold(it("() => ({ then(r) { L('then-called'); r({}) } })")) + " }"), "5|true|");
        a.eq(await run("async function* () { try { " + hold(it("() => { L('ret'); Promise.resolve().then(() => L('tick')); return {} }")) + " } finally { L('fin') } }"), "5|true|ret,fin,tick");
        log.length = 0;
        const g = build("async function* () { try { " + hold(it("() => 7")) + " } finally { L('fin') } }")();
        await g.next();
        await a.rejects(g.return(5), TypeError, "primitive result");
        a.eq(log.join(), "fin");
        log.length = 0;
        const h = build("async function* () { try { " + hold(it("() => { throw new URIError('r') }")) + " } finally { L('fin') } }")();
        await h.next();
        await a.rejects(h.return(5), URIError, "throwing return");
        a.eq(log.join(), "fin");
    });
    t.test("a generator return() checks the result of a sync iterator in " + name, (a) => {
        const g = build("function* () { " + hold(it("() => 7")) + " }")();
        g.next();
        a.throws(() => g.return(5), TypeError);
    });
}

t.test("return statements leave sync iterators unawaited", async (a) => {
    log.length = 0;
    const g = build("async function* () { for (const x of mk('s', [1], () => ({ then() { L('then-called') } }))) { return 3 } }")();
    const r = await g.next();
    a.eq(r.value, 3);
    a.eq(r.done, true);
    a.eq(log.join(), "");
});

const AITER = (ret) => "{ [Symbol.asyncIterator]() { return { next: async () => ({ value: 1, done: false })" + (ret ? ", return: " + ret : "") + " } } }";
const forAwait = (ret) => "async function* () { try { for await (const x of " + AITER(ret) + ") { yield 1 } } finally { L('fin') } }";

t.test("a for-await iterator is awaited, then checked", async (a) => {
    a.eq(await run(forAwait("() => { L('r'); return Promise.resolve().then(() => { L('resolved'); return {} }) }")), "5|true|r,resolved,fin");
    a.eq(await run(forAwait("() => { L('r'); return { then(ok) { L('then'); ok({}) } } }")), "5|true|r,then,fin");
    a.eq(await run(forAwait(null)), "5|true|fin");
    for (const [name, ret, err] of [
        ["resolves to a primitive", "async () => 5", TypeError],
        ["returns a primitive", "() => 5", TypeError],
        ["rejects", "async () => { throw new URIError('r') }", URIError],
        ["throws", "() => { throw new URIError('r') }", URIError],
    ]) {
        log.length = 0;
        const g = build(forAwait(ret))();
        await g.next();
        await a.rejects(g.return(5), err, name);
        a.eq(log.join(), "fin", name);
    }
});

t.test("sync and async iterators nest in one return", async (a) => {
    a.eq(await run("async function* () { for await (const x of amk('a', [1])) { for (const y of mk('s', [1])) { const [p, q = yield 1] = []; } } }"), "5|true|close-s,close-a");
    a.eq(await run("async function* () { for (const y of mk('s', [1])) { for await (const x of amk('a', [1])) { yield 1 } } }"), "5|true|close-a,close-s");
});

await t.run();
