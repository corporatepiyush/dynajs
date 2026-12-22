// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { tools, emit } from "./gen_lib.mjs";

const { r, pick, times, fn } = tools(0x4e42);
const num = (v) => ({ $num: Object.is(v, -0) ? "-0" : String(v) });
const any = () => num(pick([0, -0, 1, -1, 2, 7, 10, 0.5, -2.5, 100.125, 1e21, -1e-7, 2 ** 53, Infinity, -Infinity, NaN, r.int(1e6) / 64, -r.int(1e6) / 64]));
const int = () => num(r.int(2001) - 1000);
const nat = () => num(r.int(pick([10, 200, 100000])));
const nz = () => num(pick([-1, 1]) * (1 + r.int(50)));
// multiples of 1/64 are exact in binary, so rounding has one right answer
const dyadic = () => num((r.int(2e6) - 1e6) / 64);
const away = (x) => Math.sign(x) * Math.floor(Math.abs(x) + 0.5);
const scaled = (f) => (x, p = 0) => (p >= 0 ? f(x * 10 ** p) / 10 ** p : f(x / 10 ** -p) * 10 ** -p);
const ordinal = (n) => n + ({ 1: "st", 2: "nd", 3: "rd" }[n % 100 >= 11 && n % 100 <= 13 ? 0 : n % 10] ?? "th");
const range = (from, to, step, inclusive) => { const out = []; for (let v = from; step > 0 ? (inclusive ? v <= to : v < to) : inclusive ? v >= to : v > to; v += step) out.push(v); return out; };

const M = {};
const add = (name, recv, args, ref) => (M[name] = [recv, args, ref]);
const none = () => [];
// the other elementary functions are implementation-approximated: the suite compares them with a tolerance
for (const f of ["abs", "sqrt"]) add(f, any, none, (x) => Math[f](x));
add("negate", any, none, (x) => -x); add("inc", any, none, (x) => x + 1); add("dec", any, none, (x) => x - 1);
const ops = { add: (x, y) => x + y, subtract: (x, y) => x - y, multiply: (x, y) => x * y, divide: (x, y) => x / y, modulo: (x, y) => x % y, pow: (x, y) => x ** y, gt: (x, y) => x > y, gte: (x, y) => x >= y, lt: (x, y) => x < y, lte: (x, y) => x <= y };
for (const [name, f] of Object.entries(ops)) add(name, any, () => [any()], f);
add("isInteger", any, none, Number.isInteger);
add("isOdd", int, none, (x) => Math.abs(x % 2) === 1); add("isEven", int, none, (x) => x % 2 === 0);
add("isMultipleOf", int, () => [nz()], (x, y) => x % y === 0);
add("mathMod", int, () => [nz()], (x, y) => (y >= 1 ? ((x % y) + y) % y + 0 : NaN));
add("clamp", any, () => { let lo = r.int(100) - 50, hi = lo + r.int(60); return [num(lo), num(hi)]; }, (x, lo, hi) => (x < lo ? lo : x > hi ? hi : x));
add("round", dyadic, () => pick([[], [num(r.int(3))], [num(-r.int(3))]]), (x, p) => scaled(away)(x, p) + 0);
add("ceil", dyadic, () => pick([[], [num(r.int(3))]]), (x, p) => scaled(Math.ceil)(x, p) + 0);
add("floor", dyadic, () => pick([[], [num(r.int(3))]]), (x, p) => scaled(Math.floor)(x, p) + 0);
add("chr", () => num(pick([0, 65, 233, 0x4e2d, 0xffff, 0x10000, 0x1f600, 0x10ffff, r.int(0xd800)])), none, String.fromCodePoint);
add("hex", nat, () => pick([[], [num(r.int(12))]]), (x, p = 0) => x.toString(16).padStart(p, "0"));
add("pad", nat, () => { const place = num(r.int(12)); return pick([[place], [place, false], [place, true], [place, false, num(pick([2, 8, 16, 36]))]]); }, (x, place, sign, base = 10) => (sign ? "+" : "") + x.toString(base).padStart(place, "0"));
add("ordinalize", nat, none, ordinal);
add("times", () => num(r.int(20)), () => pick([[], [fn("double", "str", "odd")]]), (n, f = (v) => v) => times(n, (i) => f(i)));
for (const [name, dir] of [["upto", 1], ["downto", -1]]) {
    add(name, () => num(r.int(40) - 20), () => pick([[num(r.int(40) - 20)], [num(r.int(40) - 20), num(1 + r.int(5))], [num(r.int(40) - 20), num(1 + r.int(5)), fn("double", "str")]]),
        (x, end, step = 1, f = (v) => v) => range(x, end, dir * step, true).map((v, i) => f(v, i)));
}
add("Number.range", () => null, () => { const a = r.int(40) - 20, b = r.int(40) - 20; return pick([[num(a), num(b)], [num(a), num(b), num((b >= a ? 1 : -1) * (1 + r.int(5)))]]); }, (_, a, b, s = 1) => range(a, b, s, false));
// a descending range without a step is not specified
M["Number.range"][1] = () => { const a = r.int(40) - 20, b = r.int(40) - 20, s = (b >= a ? 1 : -1) * (1 + r.int(5)); return b >= a && r.int(2) ? [num(a), num(b)] : [num(a), num(b), num(s)]; };
emit("number", M);
