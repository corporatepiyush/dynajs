// covers: c:src/parser/parser.inc.c -- finally runs when a catch-parameter pattern returns, throws or is left at a yield
// The pattern is bound under the try statement's own handler: before it was, return() and every throw raised while binding skipped finally, and the
// parameter scope was never entered, so a later binding read as undefined instead of throwing ReferenceError (stale from the previous iteration).
import { suite } from "../lib/kit.js";

const t = suite("catch_param_finally");
const log = [];
const L = (x) => log.push(x);
const mk = (name, values) => ({
    [Symbol.iterator]() {
        let i = 0;
        return {
            next: () => ({ done: i >= values.length, value: values[i++] }),
            return: () => { L("close-" + name); return {}; },
        };
    },
});
const build = (src) => new Function("mk", "L", "return " + src)(mk, L);

const YIELDING = [
    ["array default", 'try { throw [] } catch ([a = yield 1]) { L("body") } finally { L("fin") }', ["fin"], ["body", "fin"]],
    ["object default", 'try { throw {} } catch ({ a = yield 1 }) { L("body") } finally { L("fin") }', ["fin"], ["body", "fin"]],
    ["nested default", 'try { throw [[]] } catch ([[a = yield 1] = []]) { L("body") } finally { L("fin") }', ["fin"], ["body", "fin"]],
    ["computed key", 'try { throw {} } catch ({ [yield 1]: a }) { L("body") } finally { L("fin") }', ["fin"], ["body", "fin"]],
    ["object in array", 'try { throw [{}] } catch ([{ a = yield 1 }]) { L("body") } finally { L("fin") }', ["fin"], ["body", "fin"]],
    ["live iterator", 'try { throw mk("pat", [undefined, 2]) } catch ([a = yield 1]) { L("body") } finally { L("fin") }', ["close-pat", "fin"], ["close-pat", "body", "fin"]],
    ["nested live iterators", 'try { throw mk("o", [mk("i", [undefined, 1]), 2]) } catch ([[a = yield 1]]) { L("body") } finally { L("fin") }', ["close-i", "close-o", "fin"], ["close-i", "close-o", "body", "fin"]],
    ["without finally", 'try { throw [] } catch ([a = yield 1]) { L("body") }', [], ["body"]],
    ["two finally blocks", 'try { try { throw [] } catch ([a = yield 1]) { L("body") } finally { L("in") } } finally { L("out") }', ["in", "out"], ["body", "in", "out"]],
    ["for-in and switch", 'for (const k in { q: 1 }) switch (k) { case "q": try { throw [] } catch ([a = yield 1]) { L("body") } finally { L("fin") } }', ["fin"], ["body", "fin"]],
    ["inside a finally block", 'try {} finally { try { throw [] } catch ([a = yield 1]) { L("body") } finally { L("fin") } }', ["fin"], ["body", "fin"]],
    ["inside a catch parameter try", 'try { throw [] } catch ([a = 1]) { try { throw [] } catch ([b = yield 1]) { L("body") } finally { L("in") } } finally { L("fin") }', ["in", "fin"], ["body", "in", "fin"]],
    ["for-of head in the catch block", 'try { throw [] } catch ([a = 1]) { for (const [b = yield 1] of mk("loop", [mk("pat", [])])) {} L("body") } finally { L("fin") }', ["close-loop", "fin"], ["body", "fin"]],
];

const WRAPS = [
    ["plain", (b) => b, [], []],
    ["in for-of", (b) => 'for (const _ of mk("outer", [1])) { ' + b + " }", ["close-outer"], []],
    ["in try/finally", (b) => "try { " + b + ' } finally { L("outer-fin") }', ["outer-fin"], ["outer-fin"]],
    ["in for-of in try/finally", (b) => 'try { for (const _ of mk("outer", [1])) { ' + b + ' } } finally { L("outer-fin") }', ["close-outer", "outer-fin"], ["outer-fin"]],
];

for (const [name, body, abrupt, normal] of YIELDING) {
    t.test("generator: " + name, (a) => {
        for (const [wn, wrap, wabrupt, wnormal] of WRAPS) {
            const gen = build("function* () { " + wrap(body) + " }");
            const wantAbrupt = abrupt.concat(wabrupt).join(), wantNormal = normal.concat(wnormal).join();
            log.length = 0;
            let g = gen();
            a.eq(g.next().done, false, wn + " yields");
            const r = g.return(5);
            a.eq(r.value, 5, wn + " return value");
            a.eq(r.done, true, wn + " return done");
            a.eq(log.join(), wantAbrupt, wn + " return order");
            log.length = 0;
            g = gen();
            g.next();
            a.throws(() => g.throw(new RangeError("x")), RangeError, wn + " throw");
            a.eq(log.join(), wantAbrupt, wn + " throw order");
            log.length = 0;
            g = gen();
            g.next();
            a.eq(g.next().done, true, wn + " resume");
            a.eq(log.join(), wantNormal, wn + " resume order");
        }
    });
    t.test("async generator: " + name, async (a) => {
        for (const [wn, wrap, wabrupt, wnormal] of WRAPS) {
            const gen = build("async function* () { " + wrap(body) + " }");
            const wantAbrupt = abrupt.concat(wabrupt).join(), wantNormal = normal.concat(wnormal).join();
            log.length = 0;
            let g = gen();
            a.eq((await g.next()).done, false, wn + " yields");
            const r = await g.return(5);
            a.eq(r.value, 5, wn + " return value");
            a.eq(r.done, true, wn + " return done");
            a.eq(log.join(), wantAbrupt, wn + " return order");
            log.length = 0;
            g = gen();
            await g.next();
            await a.rejects(g.throw(new RangeError("x")), RangeError, wn + " throw");
            a.eq(log.join(), wantAbrupt, wn + " throw order");
            log.length = 0;
            g = gen();
            await g.next();
            a.eq((await g.next()).done, true, wn + " resume");
            a.eq(log.join(), wantNormal, wn + " resume order");
        }
    });
}

const THROWING = [
    ["member of null in a default", "try { throw [] } catch ([a = null.x]) { L('body') }", TypeError],
    ["throwing getter", "try { throw { get a() { throw new EvalError('g') } } } catch ({ a }) { L('body') }", EvalError],
    ["not iterable", "try { throw 1 } catch ([a]) { L('body') }", TypeError],
    ["null object pattern", "try { throw null } catch ({}) { L('body') }", TypeError],
    ["later binding", "try { throw [] } catch ([a = b, b]) { L('body') }", ReferenceError],
    ["typeof a later binding", "try { throw {} } catch ({ a = typeof b, b }) { L('body') }", ReferenceError],
    ["eval of a later binding", "try { throw {} } catch ({ a = eval('b'), b }) { L('body') }", ReferenceError],
    ["next() throws", "try { throw { [Symbol.iterator]() { return { next() { throw new URIError('n') } } } } } catch ([a]) { L('body') }", URIError],
    ["return() throws on close", "try { throw { [Symbol.iterator]() { return { next: () => ({ value: 1, done: false }), return() { throw new URIError('r') } } } } } catch ([a]) { L('body') }", URIError],
    ["catch block after a pattern", "try { throw [] } catch ([a = 1]) { throw new URIError('c') }", URIError],
];

t.test("a throw while binding runs finally", (a) => {
    for (const [name, body, err] of THROWING) {
        log.length = 0;
        a.throws(build("function () { " + body + " finally { L('fin') } }"), err, name);
        a.eq(log.join(), "fin", name + " finally");
        log.length = 0;
        a.throws(build("function () { for (const _ of mk('outer', [1])) { " + body + " finally { L('fin') } } }"), err, name + " in for-of");
        a.eq(log.join(), "fin,close-outer", name + " in for-of order");
        log.length = 0;
        a.throws(build("function () { " + body + " }"), err, name + " without finally");
        a.eq(build("function () { try { " + body + " } catch (e) { return e.constructor.name } }")(), err.name, name + " reaches the outer catch");
        log.length = 0;
        a.eq(build("function () { " + body + " finally { return 'overridden' } }")(), "overridden", name + " finally may replace the throw");
    }
});

t.test("await rejection while binding runs finally", async (a) => {
    log.length = 0;
    await a.rejects(build("async function () { try { throw [] } catch ([a = await Promise.reject(new URIError('r'))]) {} finally { L('fin') } }")(), URIError);
    a.eq(log.join(), "fin");
});

t.test("finally may yield or return after return() in a parameter", (a) => {
    const g = build("function* () { try { throw [] } catch ([a = yield 1]) {} finally { yield 2 } }")();
    a.eq(g.next().value, 1);
    a.eq(g.return(5).value, 2);
    const r = g.next();
    a.eq(r.value, 5);
    a.eq(r.done, true);
    const h = build("function* () { try { throw [] } catch ([a = yield 1]) {} finally { return 9 } }")();
    h.next();
    a.eq(h.return(5).value, 9);
});

t.test("bindings, closures and completion values are unchanged", (a) => {
    a.eq(build("function () { const f = []; for (let i = 0; i < 3; i++) { try { throw [i] } catch ([x, g = () => x]) { f.push(g) } } return f.map((g) => g()).join() }")(), "0,1,2");
    a.eq(build("function () { try { throw {} } catch ({ a = () => b, b = 1 }) { return a() } }")(), 1);
    a.eq(build("function () { try { throw { a: 1, b: 2, c: 3 } } catch ({ a, ...r }) { return a + r.b + r.c } finally {} }")(), 6);
    a.eq(build("function () { try { throw 7 } catch (e) { return e } finally {} }")(), 7);
    a.eq(build("function () { try { throw 7 } catch { return 8 } finally {} }")(), 8);
    a.eq(build("function () { let n = 0; for (let i = 0; i < 4; i++) { try { throw [i] } catch ([x]) { if (x === 1) continue; if (x === 3) break; n += x } finally { n += 10 } } return n }")(), 42);
    a.eq((0, eval)("try { throw [7] } catch ([a]) { a } finally { 99 }"), 7);
    a.throws(() => build("function () { let i = 0; for (; i < 2; i++) { try { throw [i ? undefined : 1] } catch ([a = b, b]) {} } }")(), ReferenceError, "the second entry sees a fresh uninitialized binding");
});

t.test("a closure over an earlier entry's binding keeps its value", (a) => {
    a.eq(build("function () { let f; for (let i = 0; i < 2; i++) { try { try { throw i ? null : [5] } catch ([x]) { f = () => x; throw 1 } } catch (e) {} } return f() }")(), 5);
    a.eq(build("function () { const f = []; for (var i = 0; i < 3; i++) { try { try { throw [] } catch ([x = i, h = (f.push(() => x), null.p)]) {} } catch {} } return f.map((g) => g()).join() }")(), "0,1,2");
    a.eq(build("function () { const f = []; for (var i = 0; i < 3; i++) { try { throw [i] } catch ([x]) { f.push(() => x) } } return f.map((g) => g()).join() }")(), "0,1,2");
});

t.test("catch patterns share one frame slot for the exception", (a) => {
    a.eq(typeof build("function () { " + "try {} catch ([e]) {} ".repeat(33000) + " }"), "function");
});

t.test("a catch parameter takes no initializer", (a) => {
    for (const p of ["{ a } = { a: 7 }", "[a] = [7]", "a = 7"])
        a.throws(() => build("function () { try {} catch (" + p + ") {} }"), SyntaxError, p);
    a.eq(build("function () { try { throw {} } catch ({ a = 7 }) { return a } }")(), 7);
});

t.test("the exception is not retained by the frame after binding", async (a) => {
    // a later job observes it: the job that made the WeakRef keeps its target alive
    a.eq(await build("async function () { let w; const make = () => { const o = { k: 1 }; w = new WeakRef(o); return o }; try { throw make() } catch ({ k }) { await new Promise((r) => setTimeout(r)); return typeof w.deref() } }")(), "undefined");
});

await t.run();
