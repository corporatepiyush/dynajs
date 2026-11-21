// covers: dyna:structures.UnionFind dyna:structures.Fenwick dyna:structures.SegTree
// Every batch/protocol method of the three classes against a JS-loop reference model over seeded random op streams
// (the JS loop the batch call replaces is the model). Fenwick and sum values are small integers, so sums are exact.
import { sections as __kitSections } from "../lib/kit.js";
import { UnionFind, Fenwick, SegTree } from "dyna:structures";
const __kitS = __kitSections("test_structures_ds1b_model");

let n = 0, fails = 0;
const show = (v) => ArrayBuffer.isView(v) ? "[" + Array.from(v) + "]" : Array.isArray(v) ? "[" + v.map(show) + "]" : Object.is(v, -0) ? "-0" : String(v);
function same(a, b) {
    if ((Array.isArray(a) || ArrayBuffer.isView(a)) && (Array.isArray(b) || ArrayBuffer.isView(b)))
        return a.length === b.length && Array.prototype.every.call(a, (x, i) => same(x, b[i]));
    return Object.is(a, b);
}
function eq(a, b, m) { n++; if (!same(a, b)) { fails++; if (fails < 30) print("FAIL " + m + ": got " + show(a) + ", want " + show(b)); } }

function rng(seed) {
    let a = seed >>> 0;
    const next = () => {
        a = (a + 0x6D2B79F5) | 0;
        let t = Math.imul(a ^ (a >>> 15), 1 | a);
        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
    next.below = (k) => (next() * k) | 0;
    next.list = (k, max) => Array.from({ length: k }, () => next.below(max));
    return next;
}

const shapes = [(a) => a, (a) => Uint32Array.from(a), (a) => Int32Array.from(a), (a) => new Set(a).size === a.length ? new Set(a) : a, (a) => (function* () { yield* a; })()];
const shape = (r, a) => shapes[r.below(shapes.length)](a);

function protocol(c, want, label) {
    const idx = want.map((_, i) => i), pairs = want.map((v, i) => [i, v]);
    eq([...c], want, label + " iterator");
    eq([...c.values()], want, label + " values");
    eq([...c.rvalues()], [...want].reverse(), label + " rvalues");
    eq([...c.keys()], idx, label + " keys");
    eq([...c.rkeys()], [...idx].reverse(), label + " rkeys");
    eq([...c.entries()], pairs, label + " entries");
    eq([...c.rentries()], [...pairs].reverse(), label + " rentries");
    eq(c.toArray(), want, label + " toArray");
    const start = want.length >> 1, big = new Float64Array(want.length + 3).fill(-7);
    eq(c.copyInto(big), want.length, label + " copyInto count");
    eq(big.subarray(0, want.length), want, label + " copyInto data");
    eq([big[want.length] ?? -7, big[want.length + 2]], [-7, -7], label + " copyInto stops at size");
    const small = new Float64Array(Math.min(3, want.length - start));
    eq(c.copyInto(small, start), small.length, label + " copyInto(start) count");
    eq(small, want.slice(start, start + small.length), label + " copyInto(start) data");
    eq(c.copyInto(big, want.length + 5), 0, label + " copyInto past the end");
}

__kitS.section("UnionFind against a label array", () => {
    for (let seed = 1; seed <= 24; seed++) {
        const r = rng(seed), N = [0, 1, 2, 7, 64, 200][seed % 6] || 1, label = Array.from({ length: N }, (_, i) => i);
        const u = new UnionFind(N);
        let sized = false;
        const join = (x, y) => {
            const a = label[x], b = label[y];
            if (a === b) return false;
            for (let i = 0; i < N; i++) if (label[i] === b) label[i] = a;
            return true;
        };
        for (let step = 0; step < 60; step++) {
            const op = r.below(8), k = r.below(9), xs = r.list(k, N), ys = r.list(k, N), at = "uf seed " + seed + " step " + step;
            if (op === 0) { const x = r.below(N), y = r.below(N); eq(u.union(x, y), join(x, y), at + " union"); }
            else if (op === 1) { let m = 0; for (let i = 0; i < k; i++) m += join(xs[i], ys[i]); eq(u.unionMany(shape(r, xs), shape(r, ys)), m, at + " unionMany"); }
            else if (op === 2) eq(u.connectedMany(xs, ys), xs.map((x, i) => +(label[x] === label[ys[i]])), at + " connectedMany");
            else if (op === 3) eq(u.findMany(xs), xs.map((x) => u.find(x)), at + " findMany");
            else if (op === 4) { const x = r.below(N); eq(u.setSize(x), label.filter((l) => l === label[x]).length, at + " setSize"); sized = true; }
            else if (op === 5) {
                const groups = new Map();
                label.forEach((l, i) => { if (!groups.has(l)) groups.set(l, []); groups.get(l).push(i); });
                eq(u.components().map((g) => [...g]), [...groups.values()], at + " components");
            } else if (op === 6 && r.below(6) === 0) { u.clear(); label.forEach((_, i) => { label[i] = i; }); sized = false; }
            else if (op === 7) { u.shrinkToFit(); sized = false; }
            eq(u.count, new Set(label).size, at + " count");
            eq(u.bytes - new UnionFind(0).bytes, N * (sized ? 9 : 5), at + " bytes");
        }
        const roots = label.map((_, i) => u.find(i));
        protocol(u, roots, "uf seed " + seed);
        const c = u.clone(), back = UnionFind.from(u.toArray()), wire = UnionFind.deserialize(u.serialize());
        for (const [name, o] of [["clone", c], ["from(toArray)", back], ["deserialize", wire]]) {
            eq(o.equals(u) && u.equals(o), true, name + " equals seed " + seed);
            eq(o.count, u.count, name + " count");
            eq(o.components().map(String), u.components().map(String), name + " partition");
            if (N > 1) eq(o.setSize(0), u.setSize(0), name + " setSize");
        }
        if (u.count > 1) {
            const [a, b] = u.components();
            c.union(a[0], b[0]);
            eq([c.equals(u), u.equals(c)], [false, false], "a merged clone differs");
        }
    }
    const a = new UnionFind(4), b = new UnionFind(4);
    a.unionMany([0, 2], [1, 3]);
    b.unionMany([0, 1], [2, 3]);
    eq([a.equals(b), b.equals(a), a.equals(new UnionFind(5)), a.equals(null), a.equals({})], [false, false, false, false, false], "same count, other partition");
    eq(UnionFind.from([]).size, 0, "from empty");
    eq(new UnionFind().toArray(), [], "empty protocol");
});

__kitS.section("Fenwick against a plain array", () => {
    for (let seed = 1; seed <= 24; seed++) {
        const r = rng(seed * 7), N = [1, 2, 3, 8, 65, 300][seed % 6];
        const v = seed & 1 ? r.list(N, 9) : new Array(N).fill(0);
        const f = seed & 1 ? Fenwick.from(shape(r, v)) : new Fenwick(N);
        const sum = (lo, hi) => { let s = 0; for (let i = lo; i <= hi; i++) s += v[i]; return s; };
        for (let step = 0; step < 50; step++) {
            const op = r.below(6), k = r.below(9), xs = r.list(k, N), ys = r.list(k, N), d = r.list(k, 7), at = "fen seed " + seed + " step " + step;
            if (op === 0) { const i = r.below(N), x = r.below(9); v[i] += x; f.update(i, x); }
            else if (op === 1) { xs.forEach((i, j) => { v[i] += d[j]; }); f.updateMany(shape(r, xs), d); }
            else if (op === 2) eq(f.prefixSumMany(xs), xs.map((i) => sum(0, i)), at + " prefixSumMany");
            else if (op === 3) eq(f.rangeQueryMany(xs, ys), xs.map((lo, j) => sum(lo, ys[j])), at + " rangeQueryMany");
            else if (op === 4) {
                const total = sum(0, N - 1);
                for (const t of [-1, 0, 1, r.below(total + 2), total, total + 1, Infinity, -Infinity, 0.5]) {
                    let lb = 0, ub = 0, s = 0;
                    for (let i = 0; i < N; i++) { s += v[i]; if (s < t) lb = i + 1; if (s <= t) ub = i + 1; }
                    eq([f.lowerBound(t), f.upperBound(t)], [lb, ub], at + " bounds " + t);
                }
            } else if (op === 5 && r.below(5) === 0) { f.clear(); v.fill(0); }
            const i = r.below(N);
            eq([f.get(i), f.prefixSum(i)], [v[i], sum(0, i)], at + " get/prefix");
        }
        protocol(f, v, "fen seed " + seed);
        eq(f.bytes - new Fenwick(0).bytes, N * 8, "fen bytes");
        f.shrinkToFit();
        const built = Fenwick.from(v), c = f.clone();
        for (const [name, o] of [["from", built], ["clone", c], ["deserialize", Fenwick.deserialize(f.serialize())]])
            eq([o.equals(f), o.size, o.toArray()], [true, N, v], name + " fen seed " + seed);
        c.update(N - 1, 1);
        eq([c.equals(f), f.equals(c), f.equals(new Fenwick(N + 1)), f.equals(new SegTree(N))], [false, false, false, false], "fen differs");
    }
    eq([Fenwick.from([]).size, new Fenwick(0).lowerBound(1), new Fenwick(0).upperBound(-1), new Fenwick(0).toArray()], [0, 0, 0, []], "empty fenwick");
    const nan = Fenwick.from([1, NaN, 2]);
    eq(nan.equals(nan.clone()), true, "NaN equals NaN");
    const ten = Fenwick.from([0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7]);
    eq(ten.toArray(), ten.toArray().map((_, i) => ten.get(i)), "values() and get() agree bit for bit on fractions");
});

const FOLD = { sum: [0, (a, b) => a + b], min: [Infinity, Math.min], max: [-Infinity, Math.max] };

__kitS.section("SegTree against a folded array", () => {
    const special = [NaN, -0, 0, Infinity, -Infinity];
    for (let seed = 1; seed <= 36; seed++) {
        const r = rng(seed * 13), op = ["sum", "min", "max"][seed % 3], N = [1, 2, 5, 16, 63, 200][(seed >> 2) % 6];
        const [identity, fn] = FOLD[op];
        const val = () => op !== "sum" && r.below(10) === 0 ? special[r.below(special.length)] : r.below(41) - 20;
        let v = new Array(N).fill(identity);
        let s = new SegTree(N, op);
        if (seed & 1) { v = Array.from({ length: N }, val); s = SegTree.from(v, op); }
        const fold = (lo, hi) => { let a = identity; for (let i = lo; i <= hi; i++) a = fn(a, v[i]); return a; };
        const check = (lo, hi, at) => {
            const got = s.rangeQuery(lo, hi), want = fold(lo, hi);
            if (op === "sum") eq(got === want || Object.is(got, want), true, at + " sum " + lo + ".." + hi + " got " + got + " want " + want);
            else eq(got, want, at + " " + op + " " + lo + ".." + hi);
        };
        for (let step = 0; step < 40; step++) {
            const kind = r.below(4), at = "seg seed " + seed + " step " + step;
            if (kind === 0) { const i = r.below(N), x = val(); v[i] = x; s.update(i, x); }
            else if (kind === 1) {
                const k = r.below(2) ? r.below(3) : N + r.below(9), xs = r.list(k, N), ys = Array.from({ length: k }, val);
                xs.forEach((i, j) => { v[i] = ys[j]; });
                eq(s.updateMany(shape(r, xs), ys) === s, true, at + " updateMany returns this");
            } else if (kind === 2) {
                const k = r.below(9), lo = r.list(k, N), hi = r.list(k, N);
                eq(s.rangeQueryMany(lo, hi), lo.map((a, j) => s.rangeQuery(a, hi[j])), at + " rangeQueryMany");
                lo.forEach((a, j) => check(a, hi[j], at));
            } else if (r.below(6) === 0) { s.clear(); v.fill(identity); }
            const a = r.below(N), b = r.below(N);
            check(a, b, at);
            eq(s.get(a), v[a], at + " get");
        }
        for (let lo = 0; lo < N; lo += 1 + (N >> 4)) for (let hi = lo; hi < N; hi += 1 + (N >> 4)) check(lo, hi, "seg final " + seed);
        protocol(s, v, "seg seed " + seed);
        eq([s.op, s.bytes - new SegTree(1).bytes], [op, (N - 1) * 16], "seg op/bytes");
        s.shrinkToFit();
        const c = s.clone();
        for (const [name, o] of [["from", SegTree.from(v, op)], ["clone", c], ["deserialize", SegTree.deserialize(s.serialize())]])
            eq([o.equals(s), o.op, o.toArray()], [true, op, v], name + " seg seed " + seed);
        c.update(0, v[0] === 99 ? 98 : 99);
        eq([c.equals(s), s.equals(new SegTree(N, op === "sum" ? "min" : "sum"))], [false, false], "seg differs " + seed);
    }
});

__kitS.section("updateMany is bit-identical to an update() loop on fractions", () => {
    const r = rng(99), N = 333;
    for (const op of ["sum", "min", "max"]) {
        for (const k of [1, 5, 33, 40, 333, 2000]) {
            const base = Array.from({ length: N }, () => r() * 1e6 - 5e5), xs = r.list(k, N), ys = Array.from({ length: k }, () => r() * 1e3);
            const a = SegTree.from(base, op), b = SegTree.from(base, op), c = new SegTree(N, op);
            base.forEach((x, i) => c.update(i, x));
            for (let i = 0; i < k; i++) { b.update(xs[i], ys[i]); c.update(xs[i], ys[i]); }
            a.updateMany(xs, ys);
            const lo = r.list(200, N), hi = lo.map((x) => x + r.below(N - x));
            eq(a.rangeQueryMany(lo, hi), b.rangeQueryMany(lo, hi), op + " k=" + k + " updateMany vs loop");
            eq(c.rangeQueryMany(lo, hi), b.rangeQueryMany(lo, hi), op + " k=" + k + " from vs update loop");
        }
    }
    for (const k of [1, 64]) {
        const f = new Fenwick(50), g = new Fenwick(50), xs = r.list(k, 50), ys = Array.from({ length: k }, () => r());
        xs.forEach((x, i) => g.update(x, ys[i]));
        f.updateMany(xs, ys);
        eq([f.equals(g), f.prefixSumMany(Array.from({ length: 50 }, (_, i) => i))], [true, Array.from({ length: 50 }, (_, i) => g.prefixSum(i))], "fenwick updateMany vs loop k=" + k);
    }
});
__kitS.end();

if (fails === 0) print("test_structures_ds1b_model: all " + n + " checks passed");
else throw new Error("test_structures_ds1b_model: " + fails + " of " + n + " failed");
