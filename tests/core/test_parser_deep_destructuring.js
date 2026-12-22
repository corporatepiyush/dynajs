// Nested destructuring patterns parse at any depth the parse stack allows (the lookahead scan used to give up past 256 levels): declarations, assignment, parameters, arrows, for-of heads, template nesting.
// Mutant: js_parse_scan returning at level >= state_size for stop_bits == 0.
import { suite } from "../lib/kit.js";

const t = suite("parser-deep-destructuring");
const pat = (n, leaf) => "[".repeat(n) + leaf + "]".repeat(n);
const val = (n) => "[".repeat(n) + "7" + "]".repeat(n);

for (const n of [255, 256, 257, 300, 1000]) {
    t.test("depth " + n, (a) => {
        const run = (src) => (0, eval)(src);
        a.eq(run("let a1; " + "let " + pat(n, "a") + " = " + val(n) + "; a"), 7, "let");
        a.eq(run("var " + pat(n, "b") + " = " + val(n) + "; b"), 7, "var");
        a.eq(run("var c; " + pat(n, "c") + " = " + val(n) + "; c"), 7, "assignment");
        a.eq(new Function("return function (" + pat(n, "p") + ") { return p; }")()(eval(val(n))), 7, "parameter");
        a.eq(new Function("return (" + pat(n, "q") + ") => q")()(eval(val(n))), 7, "arrow parameter");
        a.eq(run("var r; for (" + pat(n, "r") + " of [" + val(n) + "]) ; r"), 7, "for-of");
        a.eq(run("var s = " + "`${".repeat(n) + "7" + "}`".repeat(n) + "; s"), "7", "nested templates");
    });
}

t.test("an unbalanced deep pattern is a SyntaxError", (a) => {
    a.throws(() => (0, eval)("let " + "[".repeat(300) + "a" + "]".repeat(299) + " = 1"), SyntaxError, "unbalanced");
});
await t.run();
