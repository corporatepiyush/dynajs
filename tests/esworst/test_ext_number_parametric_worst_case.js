// covers: integration c:src/builtins/builtin-number.c -- Number.prototype extensions: wrong receivers, huge widths and
import { inputs, words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";

const t = suite("ext-number-worst-case");
const NAMES = ["abs", "sqrt", "exp", "sin", "cos", "tan", "asin", "acos", "atan", "negate", "inc", "dec", "add", "subtract", "multiply", "divide", "modulo", "pow", "gt", "gte", "lt", "lte", "isInteger",
    "isOdd", "isEven", "isMultipleOf", "mathMod", "clamp", "log", "round", "ceil", "floor", "chr", "pad", "hex", "format", "abbr", "metric", "bytes", "ordinalize", "duration", "times", "upto", "downto"];
const EDGE = [0, -0, 1, -1, 0.5, 1e-320, 1e21, -1e21, 2 ** 31, 2 ** 53, 1.7976931348623157e308, Infinity, -Infinity, NaN];

t.test("a receiver that is not a number is a TypeError", (a) => {
    for (const name of NAMES) for (const recv of [null, undefined, "1", true, {}, 1n]) a.throws(() => Number.prototype[name].call(recv, 1, 2), TypeError, name + " on " + typeof recv);
});

t.test("edge values with odd arguments return or throw an Error", (a) => {
    const picks = words("esworst/ext_number_hostile", sanScale(12, 4), 4), ARGS = [undefined, null, 0, -1, 2, 37, 1.5, NaN, "2", "", {}, Symbol("s"), 1n, throwingCoercer(new URIError("c"))];
    for (const name of NAMES) {
        for (const x of EDGE) {
            for (const [p, q, s, n] of picks) {
                const args = [ARGS[p % ARGS.length], ARGS[q % ARGS.length], ARGS[s % ARGS.length]].slice(0, n % 4);
                // iteration from a huge receiver or to a huge end is a request for that much output
                if (["times", "upto", "downto"].includes(name) && (Math.abs(x) > 1000 || !Number.isFinite(x))) continue;
                returnsOrThrowsError(a, () => x[name](...args), name + " of " + x);
            }
        }
    }
    a.eq((5).pad(1e9).length <= 65536, true, "pad place is clamped");
    a.eq((5).hex(1e9).length <= 65536, true, "hex place is clamped");
    for (const base of [0, 1, 37, -1]) returnsOrThrowsError(a, () => (5).pad(3, false, base), "base " + base);
    for (const big of [() => Number.range(0, 1e18), () => (1e18).times(), () => (0).upto(1e18), () => Number.range(0, 10, 0), () => (0).upto(5, 0)]) returnsOrThrowsError(a, big, "huge or zero step");
});

t.test("format, abbr, metric, bytes and duration give strings for every finite value", (a) => {
    for (const x of inputs("esworst/ext_number_formats", sanScale(3000, 600), (rng) => (rng.bool() ? 1 : -1) * rng.int(1e9) * 10 ** (rng.int(20) - 10))) {
        for (const name of ["format", "abbr", "metric", "bytes", "duration"]) {
            try { a.eq(typeof x[name](), "string", name + " " + x); } catch (e) { a.ok(e instanceof RangeError, name + " " + x + ": " + e); }
        }
    }
});

await t.run();
