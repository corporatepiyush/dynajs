// Closures created in a block that an exception, return or generator return abandons
// keep their own bindings (ECMAScript 14.2.2 NewDeclarativeEnvironment per entry).
// Mutants: drop close_abandoned_scopes at the catch entry or at the finally entry
// (src/parser/parser.inc.c, TOK_TRY).
import { suite } from "../lib/kit.js";

const t = suite("closure-after-exception");
const read = (f) => f.map((g) => g()).join(",");
const loop = (body) => { const f = []; for (let i = 0; i < 3; i++) body(f, i); return read(f); };
const WANT = "0,1,2";

const cases = {
    catchNoParam: (f, i) => { try { { let a = i; f.push(() => a); null.x; } } catch {} },
    catchIdent: (f, i) => { try { { let a = i; f.push(() => a); throw 1; } } catch (e) {} },
    catchReadsOld: (f, i) => { try { { let a = i; f.push(() => a); a += 0; throw 1; } } catch { let b = 9; (() => b)(); } },
    forLet: (f, i) => { try { for (let j = i; j < 9; j++) { f.push(() => j); throw 1; } } catch {} },
    forOf: (f, i) => { try { for (const j of [i]) { f.push(() => j); throw 1; } } catch {} },
    switchScope: (f, i) => { try { switch (1) { case 1: let a = i; f.push(() => a); null.x; } } catch {} },
    nestedTry: (f, i) => { try { { let a = i; f.push(() => a); try { null.x; } finally {} } } catch {} },
    innerCatchRethrows: (f, i) => { try { try { throw 1; } catch { { let a = i; f.push(() => a); throw 2; } } } catch {} },
    catchParamPattern: (f, i) => {
        try { try { throw { a: i }; } catch ({ a, b = (f.push(() => a), null.y) }) {} } catch {}
    },
    catchParamRethrow: (f, i) => { try { try { throw i; } catch (e) { f.push(() => e); throw e; } } catch {} },
    tryClosureNotCaught: (f, i) => {
        const g = () => { try { { let a = i; f.push(() => a); null.x; } } finally { return 1; } };
        g();
    },
};
for (const [name, body] of Object.entries(cases))
    t.test(name, (a) => a.eq(loop(body), WANT));

const finallyContinue = {
    throwInTry: (f) => { for (let i = 0; i < 3; i++) { try { { let a = i; f.push(() => a); throw 1; } } finally { continue; } } },
    returnInTry: (f) => { for (var i = 0; i < 3; i++) { try { { let a = i; f.push(() => a); return; } } finally { continue; } } },
    returnInForOf: (f) => { for (var i = 0; i < 3; i++) { try { for (const j of [i]) { f.push(() => j); return; } } finally { continue; } } },
    throwInCatch: (f) => { for (var i = 0; i < 3; i++) { try { throw 1; } catch { let a = i; f.push(() => a); throw 2; } finally { continue; } } },
    returnInCatch: (f) => { for (var i = 0; i < 3; i++) { try { throw 1; } catch { let a = i; f.push(() => a); return; } finally { continue; } } },
    returnPastCatchClause: (f) => { for (var i = 0; i < 3; i++) { try { { let a = i; f.push(() => a); return; } } catch {} finally { continue; } } },
};
for (const [name, run] of Object.entries(finallyContinue))
    t.test("finally " + name, (a) => { const f = []; run(f); a.eq(read(f), WANT); });

t.test("generator return", (a) => {
    const f = [];
    function* g() { for (let k = 0; k < 3; k++) { try { { let a = k; f.push(() => a); yield; } } finally { continue; } } }
    const it = g();
    it.next(); it.return(); it.return(); it.return();
    a.eq(read(f), WANT);
});
t.test("await rejection", async (a) => {
    const f = [];
    for (var v = 0; v < 3; v++) {
        try { { let a = v; f.push(() => a); await Promise.reject(1); } } catch {}
    }
    a.eq(read(f), WANT);
});
t.test("eval", (a) => {
    const f = eval("var f = []; for (var w = 0; w < 3; w++) { try { { let a = w; f.push(() => a); null.x; } } catch {} } f");
    a.eq(read(f), WANT);
});
t.test("closed pair shares its binding", (a) => {
    const f = [];
    for (var u = 0; u < 3; u++) {
        try { { let a = u; f.push([() => a, (x) => { a = x; }]); null.x; } } catch {}
    }
    f[0][1](7);
    a.eq(f.map((p) => p[0]()).join(","), "7,1,2");
});
t.test("catch parameter redeclared in its block", (a) => {
    const rejected = (src) => { try { new Function(src); return "accepts"; } catch (e) { return e.name; } };
    for (const p of ["e", "[e]", "{e}", "{a: [e = class { m() { let q; } }]}"])
        for (const decl of ["let e", "const e = 1", "class e {}", "function e() {}", "async function e() {}", "function* e() {}"])
            for (const mode of ["", "\x27use strict\x27;"])
                a.eq(rejected(mode + "try {} catch (" + p + ") { " + decl + " }"), "SyntaxError", mode + p + " " + decl);
    for (const src of ["try {} catch ([e]) { { let e } }", "try {} catch ([e]) { for (let e of []) ; }", "try {} catch ([e]) { e = 1 }",
        "try {} catch (e) { var e }", "try {} catch (e) { for (var e of []) ; }", "try {} catch ([e]) { let f; (() => { let e }) }", "try {} catch ({e: a}) { let e }"])
        a.eq(rejected(src), "accepts", src);
    for (const src of ["try {} catch ([e]) { var e }", "try {} catch ({e}) { { var e } }"])
        a.eq(rejected(src), "SyntaxError", src);
});
await t.run();
