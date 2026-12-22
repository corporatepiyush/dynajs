// covers: integration c:src/parser/parser.inc.c
// Annex B: a block function in eval writes the variable environment; a catch parameter of the same name is left alone.
import { sections as __kitSections } from "../lib/kit.js";
const S = __kitSections("test_eval_annexb_catch");
let fails = 0;
function eq(got, want, m) { if (got !== want) { fails++; print("FAIL " + m + ": got " + got + ", want " + want); } }
const run = eval;

S.section("in a function, the catch parameter keeps its value", () => {
    eq(run(`(function(){ try { throw 1 } catch (f) { eval("{ function f(){} }"); return typeof f } })()`), "number", "inside catch");
    eq(run(`(function(){ try { throw 1 } catch (f) { eval("{ function f(){ return 7 } }") } return f() })()`), 7, "the var binding");
    eq(run(`(function(){ var f = 0; try { throw 1 } catch (f) { eval("{ function f(){} }"); if (f !== 1) return "param " + typeof f } return typeof f })()`), "function", "outer var");
    eq(run(`(function(){ try { throw 1 } catch (f) { return (function(){ eval("{ function f(){} }"); return typeof f })() + typeof f } })()`), "functionnumber", "nested function");
});

S.section("eval at script level", () => {
    eq(run(`var r1; try { throw 1 } catch (ab1) { eval("r1 = 'ab1' in globalThis; { function ab1(){} }"); r1 = r1 + " " + typeof ab1 + " " + typeof globalThis.ab1 } r1`), "true number function", "block function");
    eq(run(`try { throw 1 } catch (ab2) { eval("var ab2") } "ab2" in globalThis`), true, "a plain var is declared too");
    eq(run(`var r3; try { throw 1 } catch (ab3) { eval("var ab3 = 5"); r3 = ab3 } r3 + " " + typeof globalThis.ab3`), "5 undefined", "an initialiser writes the catch parameter");
});

S.section("a catch written inside the eval", () => {
    eq(run(`(function(){ return eval("var k; try { throw 1 } catch (g) { { function g(){} } k = typeof g } k + typeof g") })()`), "numberfunction", "own catch");
});

if (fails) print("FAIL " + fails);
S.end();
