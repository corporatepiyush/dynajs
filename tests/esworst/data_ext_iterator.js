// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { deepEqual as same } from "../lib/kit.js";
import { tools, emit } from "./gen_lib.mjs";

const { r, pick, times, fn } = tools(0x17e4);
const int = () => r.int(9) - 2;
const ints = (min = 0) => () => times(min + r.int(12), int);
const num = (v) => ({ $num: String(v) });
const group = (a, key) => a.reduce((o, v) => ((o[key(v)] ??= []).push(v), o), {});
const distinct = (a, key = (v) => v) => { const s = new Set(); return a.filter((v) => !s.has(key(v)) && s.add(key(v))); };
const whileLen = (a, p) => { let i = 0; while (i < a.length && p(a[i])) i++; return i; };
const runs = (a, eq) => a.filter((v, i) => i === 0 || !eq(a[i - 1], v));
const chunk = (a, n) => times(Math.ceil(a.length / n), (i) => a.slice(i * n, i * n + n));
const windows = (a, n) => times(Math.max(0, a.length - n + 1), (i) => a.slice(i, i + n));
const best = (a, f, better) => (a.length ? a.reduce((x, v, i) => (better(f(v, i), x[1]) ? [v, f(v, i)] : x), [a[0], f(a[0], 0)])[0] : undefined);
const P = () => [fn("odd", "gt2", "yes", "no")];
const none = () => [];

const M = {};
const add = (name, args, ref, recv = ints()) => (M[name] = [recv, args, ref]);
add("takeWhile", P, (a, p) => a.slice(0, whileLen(a, p))); add("dropWhile", P, (a, p) => a.slice(whileLen(a, p)));
add("intersperse", () => [99], (a, v) => a.flatMap((x, i) => (i ? [v, x] : [x])));
add("compact", none, (a) => a.filter((v) => v !== null && v !== undefined), () => times(r.int(10), () => pick([0, 1, null, { $u: 1 }, "", false, { $num: "NaN" }])));
add("dropRepeats", none, (a) => runs(a, (x, y) => x === y), () => times(r.int(12), () => r.int(3)));
add("dropRepeatsWith", () => [fn("eqMod3")], (a, eq) => runs(a, eq)); add("dropRepeatsBy", () => [fn("mod3")], (a, k) => runs(a, (x, y) => k(x) === k(y)));
add("aperture", () => [1 + r.int(13)], windows); add("splitEvery", () => [1 + r.int(13)], chunk); add("chunks", () => [1 + r.int(13)], chunk);
add("windows", () => { const n = 1 + r.int(13); return pick([[n], [n, "only-full"], [n, "allow-partial"]]); }, (a, n, mode) => (mode === "allow-partial" && a.length && a.length < n ? [a] : windows(a, n)));
add("withIndex", none, (a) => a.map((v, i) => [i, v])); add("enumerate", none, (a) => a.map((v, i) => [i, v]));
add("flat", none, (a) => a.flat(1), () => times(r.int(6), () => times(r.int(4), () => (r.int(5) === 0 ? [int()] : int()))));
add("stepBy", () => [1 + r.int(13)], (a, n) => a.filter((_, i) => i % n === 0));
add("zipWith", () => [fn("sum"), times(r.int(12), int)], (a, f, b) => times(Math.min(a.length, b.length), (i) => f(a[i], b[i])));
add("pluck", () => ["k"], (a) => a.map((o) => o.k), () => times(r.int(8), () => ({ k: int(), j: 1 })));
add("unique", none, (a) => distinct(a)); add("uniq", none, (a) => distinct(a)); add("uniqBy", () => [fn("mod3", "neg")], (a, k) => distinct(a, k));
add("toArray", none, (a) => a);
add("some", P, (a, p) => a.some((v) => p(v))); add("every", P, (a, p) => a.every((v) => p(v))); add("find", P, (a, p) => a.find((v) => p(v))); add("findIndex", P, (a, p) => a.findIndex((v) => p(v)));
add("includes", () => [pick([int(), num(NaN), num(-0), 0])], (a, v) => a.includes(v), () => times(r.int(8), () => pick([int(), num(NaN), 0, num(-0)])));
add("count", () => pick([[], P()]), (a, p) => (p ? a.filter((v) => p(v)).length : a.length));
add("first", none, (a) => a[0]); add("head", none, (a) => a[0]); add("last", none, (a) => a.at(-1)); add("nth", () => [r.int(14)], (a, i) => a[i]);
add("init", none, (a) => a.slice(0, -1)); add("tail", none, (a) => a.slice(1));
const sum = (a) => a.reduce((x, y) => x + y, 0);
add("sum", none, sum); add("average", none, (a) => sum(a) / a.length, ints(1)); add("mean", none, (a) => sum(a) / a.length, ints(1)); add("product", none, (a) => a.reduce((x, y) => x * y, 1));
add("min", none, (a) => best(a, (v) => v, (x, y) => x < y)); add("max", none, (a) => best(a, (v) => v, (x, y) => x > y));
add("minBy", () => [fn("mod3", "neg", "str")], (a, f) => best(a, f, (x, y) => x < y)); add("maxBy", () => [fn("mod3", "neg", "str")], (a, f) => best(a, f, (x, y) => x > y));
add("none", P, (a, p) => !a.some((v) => p(v))); add("any", P, (a, p) => a.some((v) => p(v))); add("all", P, (a, p) => a.every((v) => p(v)));
add("countBy", () => [fn("mod3", "str")], (a, k) => Object.fromEntries(Object.entries(group(a, k)).map(([x, v]) => [x, v.length])));
add("indexBy", () => [fn("mod3", "str")], (a, k) => Object.fromEntries(a.map((v) => [k(v), v])));
add("groupBy", () => [fn("mod3", "str")], (a, k) => group(a, k));
add("reduceBy", () => [fn("sum"), 0, fn("mod3", "str")], (a, f, seed, k) => Object.fromEntries(Object.entries(group(a, k)).map(([x, v]) => [x, v.reduce((p, q) => f(p, q), seed)])));
add("partition", P, (a, p) => [a.filter((v) => p(v)), a.filter((v) => !p(v))]);
add("toSet", none, (a) => distinct(a)); add("toMap", none, (a) => [...new Map(a)], () => times(r.int(8), () => [pick("abc"), int()]));
add("join", () => pick([[], ["-"], [""]]), (a, s) => a.join(s), () => times(r.int(8), () => pick([1, "a", null, { $u: 1 }, "", true])));

// statics: the receiver is unused
const small = () => r.int(21) - 10;
M["Iterator.range"] = [() => null, () => { const a = small(), b = small(), s = (b >= a ? 1 : -1) * (1 + r.int(4)); return pick([[a, b], [a, b, s], [a, b, { step: s }], [a, b, { step: s, inclusive: true }], [a, b, { inclusive: true }]]); },
    (_, a, b, o) => { const step = typeof o === "number" ? o : o?.step ?? (b > a ? 1 : -1), out = [];
    // the proposal stops at once when the step points away from the end; equal ends count as descending
    if (b > a !== step > 0) return out; for (let i = 0, v = a; step > 0 ? (o?.inclusive ? v <= b : v < b) : o?.inclusive ? v >= b : v > b; v = a + step * ++i) out.push(v); return out; }];
M["Iterator.concat"] = [() => null, () => times(r.int(5), () => times(r.int(4), int)), (_, ...a) => a.flat(1)];
const zipped = (lists, o) => { const mode = o?.mode ?? "shortest", lens = lists.map((l) => l.length); if (!lists.length) return []; if (mode === "strict" && new Set(lens).size > 1) return "TypeError"; const n = mode === "longest" ? Math.max(...lens) : Math.min(...lens); return times(n, (i) => lists.map((l, k) => (i < l.length ? l[i] : o?.padding?.[k]))); };
const zipArgs = () => { const lists = times(r.int(4), () => times(r.int(4), int)); return pick([[lists], [lists, { mode: "shortest" }], [lists, { mode: "longest" }], [lists, { mode: "longest", padding: [7, 8, 9] }], [lists, { mode: "strict" }]]); };
M["Iterator.zip"] = [() => null, zipArgs, (_, lists, o) => zipped(lists, o)];
M["Iterator.zipKeyed"] = [() => null, () => { const [lists, o] = zipArgs(); const keyed = (a) => Object.fromEntries(a.map((v, i) => ["k" + i, v])); return o ? [keyed(lists), { ...o, ...(o.padding ? { padding: keyed(o.padding) } : {}) }] : [keyed(lists)]; },
    (_, obj, o) => { const keys = Object.keys(obj), rows = zipped(keys.map((k) => obj[k]), o && { mode: o.mode, padding: keys.map((k) => o.padding?.[k]) }); return typeof rows === "string" ? rows : rows.map((row) => Object.fromEntries(keys.map((k, i) => [k, row[i]]))); }];
emit("iterator", M);
