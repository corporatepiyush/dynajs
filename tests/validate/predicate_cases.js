// The cases of one predicate; each has its own file.
import "./data_validate.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer } from "../lib/worstcase.js";

export async function labelled(t, name, fn) {
    t.test("every string labelled by construction", (a) => {
        for (const [s, ok] of load("validate/validate")[name].filter((_, i) => i % sanScale(1, 4) === 0)) a.eq(fn(s), ok === 1, JSON.stringify(s));
    });
    await t.run();
}

// good is a value the predicate accepts, or undefined; strictEnds is off where the contract accepts trimmed input
export async function hostile(t, fn, good, strictEnds = true) {
    t.test("a non-string argument is a TypeError or false, and no hook result validates", (a) => {
        for (const bad of [...nonStrings(), throwingCoercer(new Error("marker"))]) {
            let got;
            try { got = fn(bad); } catch (e) { a.ok(e instanceof Error); continue; }
            a.eq(got, false, typeof bad);
        }
    });
    if (good !== undefined) {
        t.test("a valid value followed or preceded by NUL, newline or a lone surrogate is rejected", (a) => {
            a.eq(fn(good), true, "control " + good);
            if (strictEnds) for (const junk of ["\0", "\n", "\r\n", "\uD800", "é", " x"]) {
                a.eq(fn(good + junk), false, "suffix " + JSON.stringify(junk));
                a.eq(fn(junk + good), false, "prefix " + JSON.stringify(junk));
            }
        });
    }
    t.test("megabyte strings return a boolean or a RangeError", (a) => {
        const n = sanScale(1 << 20, 1 << 16);
        for (const s of ["a".repeat(n), "1".repeat(n), "a.".repeat(n / 2), "-".repeat(n), ":".repeat(n), "a@".repeat(n / 2), "é".repeat(n), "[".repeat(n), "a".repeat(n) + "!", "1:".repeat(n / 2), "%".repeat(n)]) {
            try { a.eq(typeof fn(s), "boolean", s.slice(0, 4)); }
            catch (e) { a.ok(e instanceof RangeError, s.slice(0, 4) + ": " + e); }
        }
    });
    t.test("random soup never makes it throw", (a) => {
        for (const s of inputs("validate/soup", sanScale(20000, 3000), (rng) => {
            const A = ["a", "Z", "0", "9", ".", "-", "_", "@", ":", "/", "+", "=", "%", "#", " ", "\0", "é", "😀", "\uD800", "[", "]", "{", "\""];
            let s = "";
            for (let n = rng.int(40); n > 0; n--) s += A[rng.int(A.length)];
            return s;
        })) {
            let got;
            try { got = fn(s); } catch (e) { a.ok(false, "threw on " + JSON.stringify(s) + ": " + e); continue; }
            if (typeof got !== "boolean") a.ok(false, "returned " + typeof got);
        }
        a.ok(true);
    });
    await t.run();
}
