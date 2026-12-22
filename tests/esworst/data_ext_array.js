// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";
import { decode, show } from "./ext_common.js";

const r = rng(0xa11a);
const pick = (a) => a[r.int(a.length)];
const times = (n, f) => Array.from({ length: n }, (_, i) => f(i));
const fn = (...n) => ({ $fn: pick(n) });
const int = () => r.int(9) - 2;
const ints = (min = 0) => times(min + r.int(10), int);
const count = () => r.int(12);
const index = () => r.int(25) - 12;
const nested = (d) => times(r.int(4), () => (d < 3 && r.int(3) === 0 ? nested(d + 1) : int()));

const distinct = (a, key = (v) => v) => { const seen = new Set(); return a.filter((v) => { const k = key(v); return !seen.has(k) && seen.add(k); }); };
const group = (a, key) => a.reduce((o, v) => ((o[key(v)] ??= []).push(v), o), {});
const whileLen = (a, p) => { let i = 0; while (i < a.length && p(a[i])) i++; return i; };
const has = (a, v) => a.some((x) => Object.is(x, v) || x === v);
const at = (a, i) => (i < 0 ? i + a.length : i);
const inRange = (a) => (a.length ? r.int(a.length) : 0);
const chunk = (a, n) => times(Math.ceil(a.length / n), (i) => a.slice(i * n, i * n + n));
const windows = (a, n) => times(Math.max(0, a.length - n + 1), (i) => a.slice(i, i + n));
const exactly = (a, f) => { const x = a.filter(f); return [x, a.filter((v) => !f(v))]; };
const dedupRuns = (a, same) => a.filter((v, i) => i === 0 || !same(a[i - 1], v));
const median = (a) => { const s = [...a].sort((x, y) => x - y), m = s.length >> 1; return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2; };
const lower = (a, v, cmp) => { let i = 0; while (i < a.length && cmp(a[i], v) < 0) i++; return i; };
const best = (a, f, better) => a.reduce((x, v) => (better(f(v), f(x)) ? v : x));
const sum = (a) => a.reduce((x, y) => x + y, 0);

// name: [receiver, arguments(receiver), reference(receiver, ...decoded arguments)]
const M = {
    isEmpty: [ints, () => [], (a) => a.length === 0], first: [ints, () => [], (a) => a[0]], head: [ints, () => [], (a) => a[0]], last: [ints, () => [], (a) => a.at(-1)],
    sum: [ints, () => [], sum], average: [() => ints(1), () => [], (a) => sum(a) / a.length], mean: [() => ints(1), () => [], (a) => sum(a) / a.length],
    compact: [() => times(r.int(10), () => pick([0, 1, null, { $u: 1 }, "", false, { $num: "NaN" }])), () => [], (a) => a.filter((v) => v !== null && v !== undefined)],
    count: [ints, () => pick([[], [int()], [fn("odd", "gt2", "yes", "no")]]), (a, ...m) => (m.length === 0 ? a.length : typeof m[0] === "function" ? a.filter((v) => m[0](v)).length : a.filter((v) => v === m[0]).length)],
    none: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => !a.some((v) => p(v))], any: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => a.some((v) => p(v))], all: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => a.every((v) => p(v))],
    min: [() => distinct(ints(1), Math.abs), () => pick([[], [fn("neg", "double")]]), (a, f = (v) => v) => best(a, f, (x, y) => x < y)],
    max: [() => distinct(ints(1), Math.abs), () => pick([[], [fn("neg", "double")]]), (a, f = (v) => v) => best(a, f, (x, y) => x > y)],
    take: [ints, () => [count()], (a, n) => a.slice(0, n)], drop: [ints, () => [count()], (a, n) => a.slice(n)],
    takeLast: [ints, () => [count()], (a, n) => (n ? a.slice(-n) : [])], dropLast: [ints, () => [count()], (a, n) => a.slice(0, Math.max(0, a.length - n))],
    sortBy: [ints, () => [fn("same", "neg", "mod3")], (a, k) => [...a].sort((x, y) => k(x) - k(y))],
    sortedIndexOf: [() => distinct(ints()).sort((x, y) => x - y), () => [int()], (a, v) => a.indexOf(v)],
    groupBy: [ints, () => [fn("mod3", "str")], (a, k) => group(a, (v) => k(v))], unique: [ints, () => pick([[], [fn("mod3", "same")]]), (a, k) => distinct(a, k ? (v) => k(v) : undefined)],
    uniq: [ints, () => [], (a) => distinct(a)], uniqBy: [ints, () => [fn("mod3", "neg")], (a, k) => distinct(a, (v) => k(v))],
    intersect: [() => distinct(ints()), () => [distinct(ints())], (a, b) => a.filter((v) => has(b, v))], intersection: [() => distinct(ints()), () => [distinct(ints())], (a, b) => a.filter((v) => has(b, v))],
    difference: [() => distinct(ints()), () => [ints()], (a, b) => a.filter((v) => !has(b, v))], without: [ints, () => [ints()], (a, b) => a.filter((v) => !has(b, v))],
    union: [() => distinct(ints()), () => [distinct(ints())], (a, b) => distinct([...a, ...b])], partition: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => exactly(a, (v) => p(v))],
    pluck: [() => times(r.int(6), () => ({ k: int(), j: 1 })), () => ["k"], (a, k) => a.map((o) => o[k])],
    zip: [ints, () => [ints()], (a, b) => times(Math.min(a.length, b.length), (i) => [a[i], b[i]])], zipWith: [ints, () => [fn("sum"), ints()], (a, f, b) => times(Math.min(a.length, b.length), (i) => f(a[i], b[i]))],
    intersperse: [ints, () => [99], (a, v) => a.flatMap((x, i) => (i ? [v, x] : [x]))], flatten: [() => nested(0), () => [], (a) => a.flat(Infinity)], unnest: [() => nested(0), () => [], (a) => a.flat(1)],
    transpose: [() => { const w = r.int(4); return times(r.int(4), () => times(w, int)); }, () => [], (a) => (a.length ? times(a[0].length, (i) => a.map((row) => row[i])) : [])],
    xprod: [ints, () => [ints()], (a, b) => a.flatMap((x) => b.map((y) => [x, y]))],
    aperture: [ints, () => [r.int(13)], (a, n) => (n === 0 ? times(a.length + 1, () => []) : windows(a, n))], splitEvery: [ints, () => [1 + r.int(12)], (a, n) => chunk(a, n)],
    splitAt: [ints, () => [index()], (a, i) => [a.slice(0, i), a.slice(i)]],
    adjust: [() => ints(1), (a) => [inRange(a), fn("neg", "double")], (a, i, f) => a.with(i, f(a[i]))], update: [() => ints(1), (a) => [inRange(a), 99], (a, i, v) => a.with(i, v)],
    move: [() => ints(1), (a) => [inRange(a), inRange(a)], (a, f, t) => { const c = [...a]; c.splice(t, 0, ...c.splice(f, 1)); return c; }],
    swap: [() => ints(1), (a) => [inRange(a), inRange(a)], (a, i, j) => { const c = [...a]; [c[i], c[j]] = [c[j], c[i]]; return c; }],
    nth: [ints, () => [r.int(12)], (a, i) => a[i]], init: [ints, () => [], (a) => a.slice(0, -1)], tail: [ints, () => [], (a) => a.slice(1)],
    takeWhile: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => a.slice(0, whileLen(a, p))], dropWhile: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => a.slice(whileLen(a, p))],
    takeLastWhile: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => a.slice(a.length - whileLen([...a].reverse(), p))], dropLastWhile: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => a.slice(0, a.length - whileLen([...a].reverse(), p))],
    append: [ints, () => [99], (a, v) => [...a, v]], prepend: [ints, () => [99], (a, v) => [v, ...a]], reject: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => a.filter((v) => !p(v))],
    insert: [ints, (a) => [r.int(a.length + 1), 99], (a, i, v) => a.toSpliced(i, 0, v)], insertAll: [ints, (a) => [r.int(a.length + 1), ints()], (a, i, v) => a.toSpliced(i, 0, ...v)],
    removeAt: [() => ints(1), (a) => [inRange(a)], (a, i) => a.toSpliced(i, 1)],
    zipObj: [() => distinct(ints()), () => [ints()], (a, b) => Object.fromEntries(times(Math.min(a.length, b.length), (i) => [a[i], b[i]]))],
    fromPairs: [() => times(r.int(7), () => [pick("abcde"), int()]), () => [], (a) => Object.fromEntries(a)],
    median: [() => ints(1), () => [], median], product: [ints, () => [], (a) => a.reduce((x, y) => x * y, 1)],
    scan: [ints, () => [fn("sum"), int()], (a, f, seed) => a.reduce((acc, v) => [...acc, f(acc.at(-1), v)], [seed])],
    countBy: [ints, () => [fn("mod3", "str")], (a, k) => Object.fromEntries(Object.entries(group(a, (v) => k(v))).map(([key, v]) => [key, v.length]))],
    indexBy: [ints, () => [fn("mod3", "str")], (a, k) => Object.fromEntries(a.map((v) => [k(v), v]))],
    remove: [ints, () => [int()], (a, v) => a.filter((x) => x !== v)], exclude: [ints, () => [int()], (a, v) => a.filter((x) => x !== v)],
    removeRange: [ints, (a) => [r.int(a.length + 1), count()], (a, f, n) => a.toSpliced(f, n)],
    splitWhen: [ints, () => [fn("odd", "gt2", "yes", "no")], (a, p) => { const i = whileLen(a, (v) => !p(v)); return [a.slice(0, i), a.slice(i)]; }],
    innerJoin: [ints, () => [fn("eq", "eqMod3"), ints()], (a, p, b) => a.filter((x) => b.some((y) => p(x, y)))],
    startsWith: [ints, (a) => [r.int(2) ? a.slice(0, r.int(a.length + 1)) : ints()], (a, p) => p.length <= a.length && p.every((v, i) => a[i] === v)],
    endsWith: [ints, (a) => [r.int(2) ? a.slice(r.int(a.length + 1)) : ints()], (a, p) => p.length <= a.length && p.every((v, i) => a[a.length - p.length + i] === v)],
    dropRepeats: [() => times(r.int(12), () => r.int(3)), () => [], (a) => dedupRuns(a, (x, y) => x === y)],
    dropRepeatsWith: [ints, () => [fn("eqMod3")], (a, eq) => dedupRuns(a, (x, y) => eq(x, y))], dropRepeatsBy: [ints, () => [fn("mod3")], (a, k) => dedupRuns(a, (x, y) => k(x) === k(y))],
    sortWith: [ints, () => [{ $fns: pick([["asc"], ["desc"], ["byMod3", "asc"], ["byMod3", "desc"]]) }], (a, c) => [...a].sort((x, y) => c.reduce((s, f) => s || f(x, y), 0))],
    unionWith: [() => distinct(ints()), () => [fn("eq"), distinct(ints())], (a, eq, b) => distinct([...a, ...b])],
    differenceWith: [() => distinct(ints(), (v) => ((v % 3) + 3) % 3), () => [fn("eq", "eqMod3"), ints()], (a, eq, b) => a.filter((x) => !b.some((y) => eq(x, y)))],
    symmetricDifference: [() => distinct(ints()), () => [distinct(ints())], (a, b) => [...a.filter((v) => !has(b, v)), ...b.filter((v) => !has(a, v))]],
    symmetricDifferenceWith: [() => distinct(ints()), () => [fn("eq"), distinct(ints())], (a, eq, b) => [...a.filter((v) => !has(b, v)), ...b.filter((v) => !has(a, v))]],
    reduceBy: [ints, () => [fn("sum"), 0, fn("mod3", "str")], (a, f, seed, k) => Object.fromEntries(Object.entries(group(a, (v) => k(v))).map(([key, v]) => [key, v.reduce((x, y) => f(x, y), seed)]))],
};
// the FromIndex family: start inside the array, with and without wrap-around
const order = (a, start, loop, down) => (down ? times(loop ? a.length : start + 1, (i) => (start - i + a.length) % a.length) : times(loop ? a.length : a.length - start, (i) => (start + i) % a.length));
const fromArgs = (names) => (a) => [r.int(a.length), ...pick([[], [true], [false]]), fn(...names)];
const FROM = {
    mapFromIndex: [["pair", "double"], (a, o, f) => o.map((i) => f(a[i], i))], filterFromIndex: [["odd", "yes"], (a, o, p) => o.filter((i) => p(a[i])).map((i) => a[i])],
    findFromIndex: [["odd", "gt2", "no"], (a, o, p) => { const i = o.find((i) => p(a[i])); return i === undefined ? undefined : a[i]; }], findIndexFromIndex: [["odd", "gt2", "no"], (a, o, p) => o.find((i) => p(a[i])) ?? -1],
    someFromIndex: [["odd", "gt2", "no"], (a, o, p) => o.some((i) => p(a[i]))], everyFromIndex: [["odd", "gt2", "yes"], (a, o, p) => o.every((i) => p(a[i]))],
};
for (const [name, [names, ref]] of Object.entries(FROM)) M[name] = [() => ints(1), fromArgs(names), (a, start, ...rest) => ref(a, order(a, start, rest.length === 2 && rest[0]), rest.at(-1))];

const out = [];
for (const [name, [recv, args, ref]] of Object.entries(M)) {
    const seen = new Set();
    for (let tries = 0; seen.size < 250 && tries < 1500; tries++) {
        const R = recv(), c = { m: name, r: R, a: args(decode(R)) };
        const k = JSON.stringify(c);
        if (seen.has(k)) continue;
        seen.add(k);
        c.e = show(ref(decode(c.r), ...decode(c.a)));
        out.push(c);
    }
}
put("esworst/ext_array", (out));
