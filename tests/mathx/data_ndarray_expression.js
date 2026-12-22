// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x0d0a);
const pick = (a) => a[r.int(a.length)];
const prod = (s) => s.reduce((a, b) => a * b, 1);
const nest = (flat, shape) => { if (!shape.length) return flat[0]; const step = prod(shape.slice(1)); return Array.from({ length: shape[0] }, (_, i) => nest(flat.slice(i * step, (i + 1) * step), shape.slice(1))); };
const flat = (x) => (Array.isArray(x) ? x.flatMap(flat) : [x]);
const at = (x, idx) => idx.reduce((v, i) => v[i], x);
function* indices(shape) { const n = prod(shape); for (let k = 0; k < n; k++) { const idx = []; let v = k; for (let d = shape.length - 1; d >= 0; d--) { idx[d] = v % shape[d]; v = Math.floor(v / shape[d]); } yield idx; } }

const arrays = [];
for (let i = 0; i < 2500; i++) {
    const shape = Array.from({ length: 1 + r.int(4) }, () => 1 + r.int(5));
    const n = prod(shape), values = Array.from({ length: n }, () => r.int(201) - 100), a = nest(values, shape);
    const perm = shape.map((_, k) => k).sort(() => r.int(3) - 1);
    const tshape = perm.map((k) => shape[k]);
    const transposed = nest([...indices(tshape)].map((idx) => { const src = []; idx.forEach((v, d) => (src[perm[d]] = v)); return at(a, src); }), tshape);
    const specs = shape.map((len) => {
        if (r.int(4) === 0) return r.int(len * 2) - len;
        const step = pick([1, 1, 2, -1, -2, 3]);
        const bound = () => (r.int(3) === 0 ? null : r.int(2 * len + 3) - len - 1);
        return [bound(), bound(), step];
    });
    // NumPy slice semantics
    const axis = (len, spec) => {
        if (typeof spec === "number") return [spec < 0 ? spec + len : spec];
        let [start, stop, step] = spec;
        const lo = step < 0 ? -1 : 0, hi = step < 0 ? len - 1 : len;
        const clamp = (v, dflt) => (v === null ? dflt : Math.min(hi, Math.max(lo, v < 0 ? v + len : v)));
        start = clamp(start, step < 0 ? hi : lo); stop = clamp(stop, step < 0 ? lo : hi);
        const out = [];
        for (let k = start; step > 0 ? k < stop : k > stop; k += step) out.push(k);
        return out;
    };
    const picks = shape.map((len, d) => axis(len, specs[d]));
    const sliceShape = picks.filter((_, d) => typeof specs[d] !== "number").map((p) => p.length);
    const sliced = [...indices(picks.map((p) => p.length))].map((idx) => at(a, idx.map((v, d) => picks[d][v])));
    const lead = Array.from({ length: r.int(3) }, () => 1 + r.int(3));
    const bshape = [...lead, ...shape.map((v) => (v === 1 ? 1 + r.int(4) : v))];
    const broadcast = nest([...indices(bshape)].map((idx) => at(a, idx.slice(lead.length).map((v, d) => (shape[d] === 1 ? 0 : v)))), bshape);
    const factors = [];
    let m = n;
    while (m > 1 && factors.length < 3) { const d = pick([2, 3, 4, 5].filter((q) => m % q === 0).concat(m)); factors.push(d); m /= d; }
    if (m > 1 || !factors.length) factors.push(m);
    arrays.push({ shape, values, perm, transposed, specs, sliceShape, sliced, bshape, broadcast, reshape: factors, reshaped: nest(values, factors) });
}
put("mathx/ndarray", ({ arrays }));

const VARS = ["x", "y", "z", "a1", "_q"];
function expr(d) {
    const k = r.int(d > 3 ? 2 : 6);
    if (k === 0) { const v = pick([0, 1, 2, 3, 0.5, 10, 100, 7]); return { s: String(v), f: () => v }; }
    if (k === 1) { const v = pick(VARS); return { s: v, f: (e) => e[v], vars: [v] }; }
    if (k === 2) { const x = expr(d + 1); return { s: "(" + x.s + ")", f: x.f, vars: x.vars }; }
    if (k === 3) { const x = expr(d + 1); return { s: "-(" + x.s + ")", f: (e) => -x.f(e), vars: x.vars }; }
    const op = pick(["+", "-", "*", "/"]), x = expr(d + 1), y = expr(d + 1);
    const wrap = (n) => "(" + n.s + ")";
    return { s: wrap(x) + " " + op + " " + wrap(y), f: (e) => { const p = x.f(e), q = y.f(e); return op === "+" ? p + q : op === "-" ? p - q : op === "*" ? p * q : p / q; }, vars: [...(x.vars ?? []), ...(y.vars ?? [])] };
}
/** Flat chains exercise precedence: * and / bind tighter than + and -, both left associative. */
function chain() {
    const terms = Array.from({ length: 2 + r.int(8) }, () => expr(4)), ops = terms.slice(1).map(() => pick(["+", "-", "*", "/"]));
    const s = terms.map((t, i) => (i ? " " + ops[i - 1] + " " : "") + t.s).join("");
    const f = (e) => {
        const sum = [terms[0].f(e)], signs = [];
        ops.forEach((o, i) => { const v = terms[i + 1].f(e); if (o === "*") sum[sum.length - 1] *= v; else if (o === "/") sum[sum.length - 1] /= v; else { sum.push(v); signs.push(o); } });
        return signs.reduce((acc, o, i) => (o === "+" ? acc + sum[i + 1] : acc - sum[i + 1]), sum[0]);
    };
    return { s, f, vars: terms.flatMap((t) => t.vars ?? []) };
}
const expressions = [];
for (let i = 0; i < 4000; i++) {
    const x = i % 2 ? chain() : expr(0), env = Object.fromEntries(VARS.map((v) => [v, (r.int(41) - 20) / 4]));
    const v = x.f(env);
    expressions.push({ s: x.s, env, vars: [...new Set(x.vars ?? [])], out: Number.isFinite(v) && !Object.is(v, -0) ? v : String(Object.is(v, -0) ? "-0" : v) });
}
put("mathx/expression", ({ expressions }));
