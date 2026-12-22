// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x6902);
const pick = (a) => a[r.int(a.length)];
const KEYS = ["a", "b", "0", "1", "", "a/b", "m~n", "~1", "~0", " ", "é", "k\"l", "c%d", "-"];
const value = (d) => {
    const k = r.int(d > 2 ? 4 : 7);
    if (k < 4) return [null, r.int(2) === 1, r.int(1000), pick(KEYS)][k];
    if (k === 4) return Array.from({ length: r.int(4) }, () => value(d + 1));
    return Object.fromEntries(Array.from({ length: r.int(5) }, () => [pick(KEYS), value(d + 1)]));
};
const esc = (s) => String(s).replace(/~/g, "~0").replace(/\//g, "~1");
function paths(v, at, out) {
    out.push(at);
    if (v && typeof v === "object") for (const k of Object.keys(v)) paths(v[k], [...at, k], out);
    return out;
}
const ptr = (p) => p.map((k) => "/" + esc(k)).join("");
const walk = (d, p) => p.reduce((v, k) => v[k], d);
const clone = (v) => structuredClone(v);
function add(doc, p, v) {
    if (!p.length) return v;
    const parent = walk(doc, p.slice(0, -1)), k = p.at(-1);
    if (Array.isArray(parent)) parent.splice(k === "-" ? parent.length : +k, 0, v); else parent[k] = v;
    return doc;
}
function remove(doc, p) {
    const parent = walk(doc, p.slice(0, -1)), k = p.at(-1);
    if (Array.isArray(parent)) parent.splice(+k, 1); else delete parent[k];
    return doc;
}
/** A location an add may target: a new or existing member, or any array index up to the length. */
function target(doc) {
    const containers = paths(doc, [], []).filter((p) => { const v = walk(doc, p); return v && typeof v === "object"; });
    if (!containers.length) return [];
    const p = pick(containers), v = walk(doc, p);
    return [...p, Array.isArray(v) ? (r.int(3) === 0 ? "-" : String(r.int(v.length + 1))) : pick(KEYS)];
}
const gets = [], patches = [];
for (let i = 0; i < 1200; i++) {
    const doc = { root: value(0), [pick(KEYS)]: value(0) };
    const all = paths(doc, [], []);
    const p = pick(all);
    gets.push([doc, ptr(p), walk(doc, p)]);
}
for (let i = 0; i < 2000; i++) {
    const doc = { root: value(0), list: [value(1), value(1)], obj: { [pick(KEYS)]: value(1) } };
    let cur = clone(doc);
    const ops = [];
    for (let n = 1 + r.int(5); n > 0; n--) {
        const members = paths(cur, [], []).filter((p) => p.length);
        const op = pick(["add", "remove", "replace", "move", "copy", "test"]);
        if (op === "add") { const p = target(cur), v = value(1); ops.push({ op, path: ptr(p), value: v }); cur = add(cur, p, clone(v)); }
        else if (!members.length) continue;
        else if (op === "remove") { const p = pick(members); ops.push({ op, path: ptr(p) }); cur = remove(cur, p); }
        else if (op === "replace") { const p = pick(members), v = value(1); ops.push({ op, path: ptr(p), value: v }); walk(cur, p.slice(0, -1))[p.at(-1)] = clone(v); }
        else if (op === "test") { const p = pick(members); ops.push({ op, path: ptr(p), value: clone(walk(cur, p)) }); }
        else {
            const from = pick(members), v = clone(walk(cur, from));
            const after = op === "move" ? remove(clone(cur), from) : clone(cur);
            const to = target(after);
            // RFC 6902: "from" must not be a proper prefix of "path"
            if (op === "move" && to.length > from.length && from.every((k, i) => k === to[i])) continue;
            ops.push({ op, from: ptr(from), path: ptr(to) });
            cur = add(after, to, v);
        }
    }
    patches.push([doc, ops, cur]);
}
put("json/pointer", ({ gets, patches }));
