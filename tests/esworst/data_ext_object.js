// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { deepEqual as same } from "../lib/kit.js";
import { rng } from "../lib/gen_corpus.mjs";
import { decode, show } from "./ext_common.js";

const r = rng(0x0b1e);
const pick = (a) => a[r.int(a.length)];
const times = (n, f) => Array.from({ length: n }, (_, i) => f(i));
const fn = (...n) => ({ $fn: pick(n) });
const K = ["a", "b", "c", "d", "1"];
const leaf = () => pick([0, 1, 2, -3, "x", "", true, null, { $num: "NaN" }, { $u: 1 }, [1, 2], []]);
const obj = (d = 0) => Object.fromEntries(times(r.int(5), () => [pick(K), d < 2 && r.int(3) === 0 ? obj(d + 1) : leaf()]));
const nums = () => Object.fromEntries(times(r.int(5), () => [pick(K), r.int(9) - 2]));
const keys = () => [...new Set(times(r.int(4), () => pick(K)))];
const path = () => times(1 + r.int(3), () => pick(K));
const pathArg = () => { const p = path(); return r.int(2) ? p.join(".") : p; };
const value = () => (r.int(3) === 0 ? obj() : leaf());

const isPlain = (v) => v !== null && typeof v === "object" && !Array.isArray(v);
const split = (p) => (Array.isArray(p) ? p : p.split("."));
const own = (o, k) => o != null && Object.prototype.hasOwnProperty.call(o, k);
const walk = (p, o) => split(p).reduce((v, k) => (v == null ? undefined : v[k]), o);
const present = (p, o) => split(p).every((k) => { if (!own(o, k)) return false; o = o[k]; return true; });
const mapE = (o, f) => Object.fromEntries(Object.entries(o).map(f));
const filterE = (o, f) => Object.fromEntries(Object.entries(o).filter(f));
const assocPath = (p, v, o) => {
    if (!p.length) return v;
    const [k, ...rest] = p, base = o !== null && typeof o === "object" ? o : {};
    const copy = Array.isArray(base) ? base.slice() : { ...base };
    copy[k] = assocPath(rest, v, base[k]);
    return copy;
};
const deep = (a, b) => (isPlain(a) && isPlain(b) ? mapE({ ...a, ...b }, ([k]) => [k, own(a, k) && own(b, k) ? deep(a[k], b[k]) : own(b, k) ? b[k] : a[k]]) : b);
const evolve = (spec, o) => mapE(o, ([k, v]) => [k, !own(spec, k) ? v : typeof spec[k] === "function" ? spec[k](v) : isPlain(spec[k]) && isPlain(v) ? evolve(spec[k], v) : v]);

const one = () => [obj()], two = () => [obj(), obj()];
const M = {};
const add = (name, args, ref) => (M[name] = [args, ref]);
const anyValue = () => [pick([obj(), leaf(), "s", 5])];
add("isObject", anyValue, isPlain); add("isArray", anyValue, Array.isArray); add("isBoolean", anyValue, (v) => typeof v === "boolean"); add("isNumber", anyValue, (v) => typeof v === "number");
add("isString", anyValue, (v) => typeof v === "string"); add("isNil", anyValue, (v) => v === null || v === undefined); add("isNotNil", anyValue, (v) => v !== null && v !== undefined);
add("isFunction", () => [pick([fn("odd"), 1, obj(), null])], (v) => typeof v === "function");
add("defaultTo", () => [leaf(), leaf()], (d, v) => (v === null || v === undefined || Number.isNaN(v) ? d : v));
add("size", one, (o) => Object.keys(o).length); add("isEmpty", () => [pick([{}, obj()])], (o) => Object.keys(o).length === 0);
const strs = () => Object.fromEntries(times(r.int(5), () => [pick(K), pick(["p", "q", "r", 1])]));
add("invert", () => [strs()], (o) => mapE(o, ([k, v]) => [v, k])); add("invertObj", () => [strs()], (o) => mapE(o, ([k, v]) => [v, k]));
add("objOf", () => [pick(K), leaf()], (k, v) => ({ [k]: v }));
add("pick", () => [keys(), obj()], (ks, o) => filterE(o, ([k]) => ks.includes(k))); add("omit", () => [keys(), obj()], (ks, o) => filterE(o, ([k]) => !ks.includes(k)));
add("pickBy", () => [fn("odd", "gt2", "yes", "no"), nums()], (p, o) => filterE(o, ([k, v]) => p(v, k)));
add("toPairs", one, Object.entries); add("fromPairs", () => [times(r.int(5), () => [pick(K), leaf()])], Object.fromEntries);
add("assoc", () => [pick(K), leaf(), obj()], (k, v, o) => ({ ...o, [k]: v })); add("dissoc", () => [pick(K), obj()], (k, o) => filterE(o, ([x]) => x !== k));
add("tap", () => [fn("yes"), leaf()], (f, v) => v);
add("clone", () => [value()], (v) => structuredClone(v));
add("equals", () => { const a = value(); return [a, r.int(2) ? structuredClone(a) : value()]; }, (a, b) => same(a, b));
add("identical", () => [pick([0, { $num: "-0" }, { $num: "NaN" }, "a", null]), pick([0, { $num: "-0" }, { $num: "NaN" }, "a", null])], Object.is);
add("prop", () => [pick(K), obj()], (k, o) => o[k]); add("propOr", () => ["dflt", pick(K), obj()], (d, k, o) => (o[k] === undefined ? d : o[k]));
add("props", () => [keys(), obj()], (ks, o) => ks.map((k) => o[k]));
add("path", () => [pathArg(), obj()], walk); add("get", () => [obj(), pathArg()], (o, p) => walk(p, o));
add("pathOr", () => ["dflt", pathArg(), obj()], (d, p, o) => (walk(p, o) === undefined ? d : walk(p, o)));
add("paths", () => [times(r.int(3), pathArg), obj()], (ps, o) => ps.map((p) => walk(p, o)));
add("assocPath", () => [path(), 7, obj()], (p, v, o) => assocPath(p, v, o));
add("hasPath", () => [pathArg(), obj()], present); add("has", () => [pick(K), obj()], (k, o) => own(o, k)); add("hasIn", () => [pick([...K, "toString"]), obj()], (k, o) => k in o);
add("keysIn", one, (o) => { const out = []; for (const k in o) out.push(k); return out; }); add("valuesIn", one, (o) => { const out = []; for (const k in o) out.push(o[k]); return out; });
add("propEq", () => [value(), pick(K), obj()], (v, k, o) => same(o[k], v)); add("eqProps", () => [pick(K), obj(), obj()], (k, a, b) => same(a[k], b[k]));
add("pathEq", () => [value(), pathArg(), obj()], (v, p, o) => same(walk(p, o), v));
const preds = () => Object.fromEntries(keys().map((k) => [k, fn("odd", "gt2", "yes", "no")]));
add("where", () => [preds(), nums()], (s, o) => Object.entries(s).every(([k, p]) => p(o[k]))); add("whereAny", () => [preds(), nums()], (s, o) => Object.entries(s).some(([k, p]) => p(o[k])));
add("whereEq", () => [obj(), obj()], (s, o) => Object.entries(s).every(([k, v]) => same(o[k], v)));
add("mergeRight", two, (a, b) => ({ ...a, ...b })); add("merge", two, (a, b) => ({ ...a, ...b })); add("mergeLeft", two, (a, b) => ({ ...b, ...a }));
add("mergeDeepRight", two, deep); add("mergeDeepLeft", two, (a, b) => deep(b, a));
add("defaults", two, (o, d) => ({ ...d, ...o }));
add("set", () => [obj(), path(), 7], (o, p, v) => assocPath(p, v, o));
add("evolve", () => [Object.fromEntries(keys().map((k) => [k, r.int(3) ? fn("double", "str") : { [pick(K)]: fn("double", "str") }])), obj()], evolve);
add("mapObjIndexed", () => [fn("double", "str"), nums()], (f, o) => mapE(o, ([k, v]) => [k, f(v, k, o)]));
add("forEachObjIndexed", () => [fn("yes"), nums()], (f, o) => o);
add("mapKeys", () => [fn("str"), obj()], (f, o) => mapE(o, ([k, v]) => [f(k), v]));
const overlap = (f) => (a, b) => mapE({ ...a, ...b }, ([k]) => [k, own(a, k) && own(b, k) ? f(k, a[k], b[k]) : own(b, k) ? b[k] : a[k]]);
add("mergeWith", () => [fn("sum"), nums(), nums()], (f, a, b) => overlap((k, x, y) => f(x, y))(a, b));
add("mergeWithKey", () => [fn("list"), Object.fromEntries(keys().map((k) => [k, 1])), nums()], (f, a, b) => overlap((k, x, y) => f([k, x], y))(a, b));
M.mergeWithKey = [() => [fn("yes"), nums(), nums()], (f, a, b) => overlap(() => true)(a, b)];
add("modify", () => [pick(K), fn("double", "str"), nums()], (k, f, o) => (own(o, k) ? { ...o, [k]: f(o[k]) } : o));
add("modifyPath", () => [pathArg(), fn("double", "str"), obj()], (p, f, o) => (present(p, o) ? assocPath(split(p), f(walk(p, o)), o) : o));
add("pickAll", () => [keys(), obj()], (ks, o) => Object.fromEntries(ks.map((k) => [k, o[k]])));
add("project", () => [keys(), times(r.int(4), () => obj())], (ks, a) => a.map((o) => filterE(o, ([k]) => ks.includes(k))));
add("propSatisfies", () => [fn("odd", "gt2", "no"), pick(K), nums()], (p, k, o) => p(o[k])); add("pathSatisfies", () => [fn("odd", "gt2", "no"), pathArg(), obj()], (p, path_, o) => p(walk(path_, o)));
add("renameKeys", () => [Object.fromEntries(keys().map((k) => [k, "new_" + k])), obj()], (m, o) => mapE(o, ([k, v]) => [own(m, k) ? m[k] : k, v]));
add("propIs", () => [{ $type: pick(["Number", "String", "Array", "Boolean"]) }, pick(K), obj()], (T, k, o) => (T === "Array" ? Array.isArray(o[k]) : typeof o[k] === T.toLowerCase()));
add("groupBy", () => [times(r.int(8), () => r.int(9)), fn("mod3", "str")], (items, k) => items.reduce((o, v, i) => ((o[k(v, i)] ??= []).push(v), o), {}));

const out = [];
for (const [name, [args, ref]] of Object.entries(M)) {
    const seen = new Set();
    for (let tries = 0; seen.size < 250 && tries < 1500; tries++) {
        const c = { m: name, a: args() };
        const k = JSON.stringify(c);
        if (seen.has(k)) continue;
        seen.add(k);
        const decoded = decode(c.a).map((v) => (v && v.$type ? v.$type : v));
        c.e = show(ref(...decoded));
        out.push(c);
    }
}
put("esworst/ext_object", (out));
