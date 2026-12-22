// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0xd0c);
const pick = (a) => a[r.int(a.length)];
const STR = ["", "a", "b", "abc", "é"];
const scalar = () => { const k = r.int(5); return k === 0 ? null : k === 1 ? r.int(2) === 1 : k === 2 ? pick(STR) : r.int(11) - 5; };
const doc = (i) => { const d = { _id: i }; for (const f of ["a", "b", "c"]) if (r.int(5)) d[f] = scalar(); if (r.int(2)) d.n = r.int(100); return d; };
// comparisons only match values of the same type, and a missing field equals null
const rank = (v) => (v === null ? 0 : typeof v);
const eq = (v, w) => (w === null ? v === undefined || v === null : v === w);
// against null, a missing field compares as null (MongoDB)
const order = (v, w, f) => (w === null ? (v === undefined || v === null) && f(0) : v !== undefined && rank(v) === rank(w) && f(v < w ? -1 : v > w ? 1 : 0));
const test = (v, [op, w]) => op === "$eq" ? eq(v, w) : op === "$ne" ? !eq(v, w) : op === "$in" ? w.some((x) => eq(v, x)) : op === "$nin" ? !w.some((x) => eq(v, x))
    : op === "$exists" ? (v !== undefined) === w : op === "$gt" ? order(v, w, (c) => c > 0) : op === "$gte" ? order(v, w, (c) => c >= 0) : op === "$lt" ? order(v, w, (c) => c < 0) : order(v, w, (c) => c <= 0);
function filter(d) {
    const k = r.int(d > 1 ? 6 : 9);
    if (k < 6) {
        const field = pick(["a", "b", "c"]), op = pick(["$eq", "$ne", "$in", "$nin", "$exists", "$gt", "$gte", "$lt", "$lte"]);
        const w = op === "$in" || op === "$nin" ? Array.from({ length: r.int(4) }, scalar) : op === "$exists" ? r.int(2) === 1 : scalar();
        if (r.int(5) === 0) return { q: { [field]: { $not: { [op]: w } } }, f: (x) => !test(x[field], [op, w]) };
        return { q: { [field]: { [op]: w } }, f: (x) => test(x[field], [op, w]) };
    }
    const list = Array.from({ length: 1 + r.int(3) }, () => filter(d + 1));
    const op = k === 6 ? "$and" : k === 7 ? "$or" : "$nor";
    return { q: { [op]: list.map((x) => x.q) }, f: (x) => (op === "$and" ? list.every((c) => c.f(x)) : op === "$or" ? list.some((c) => c.f(x)) : !list.some((c) => c.f(x))) };
}
const docs = Array.from({ length: 150 }, (_, i) => doc(i));
const finds = Array.from({ length: 1500 }, () => { const x = filter(0); return { q: x.q, ids: docs.filter(x.f).map((d) => d._id) }; });
const runs = [];
for (let run = 0; run < 120; run++) {
    let state = Array.from({ length: 1 + r.int(20) }, (_, i) => ({ _id: i, a: scalar(), n: r.int(10), list: Array.from({ length: r.int(4) }, () => r.int(5)) }));
    const start = structuredClone(state), steps = [];
    let next = state.length;
    for (let s = 0; s < 14; s++) {
        const x = filter(0), kind = pick(["updateOne", "updateMany", "updateMany", "deleteOne", "deleteMany", "insertOne"]);
        let hit = state.filter(x.f);
        // which match a *One operation picks is not specified: pin it to one _id
        if (kind.endsWith("One") && kind !== "insertOne" && hit.length > 1) { const d = hit[r.int(hit.length)]; x.q = { $and: [x.q, { _id: d._id }] }; hit = [d]; }
        if (kind === "insertOne") { const d = { _id: next++, a: scalar(), n: r.int(10), list: [] }; state.push(structuredClone(d)); steps.push([kind, d]); }
        else if (kind.startsWith("delete")) {
            const gone = kind === "deleteOne" ? hit.slice(0, 1) : hit;
            state = state.filter((d) => !gone.includes(d));
            steps.push([kind, x.q, gone.length]);
        } else {
            const op = pick(["$set", "$inc", "$unset", "$push", "$pull", "$addToSet", "$max", "$min"]), v = r.int(5);
            const update = op === "$set" ? { a: scalar() } : op === "$inc" || op === "$max" || op === "$min" ? { n: v } : op === "$unset" ? { a: "" } : { list: v };
            const targets = kind === "updateOne" ? hit.slice(0, 1) : hit;
            let modified = 0;
            for (const d of targets) {
                const before = JSON.stringify(d);
                if (op === "$set") d.a = update.a; else if (op === "$inc") d.n += v; else if (op === "$max") d.n = Math.max(d.n, v); else if (op === "$min") d.n = Math.min(d.n, v);
                else if (op === "$unset") delete d.a; else if (op === "$push") d.list.push(v); else if (op === "$pull") d.list = d.list.filter((e) => e !== v); else if (!d.list.includes(v)) d.list.push(v);
                if (JSON.stringify(d) !== before) modified++;
            }
            steps.push([kind, x.q, { [op]: update }, targets.length, modified]);
        }
        steps.at(-1).push(structuredClone(state));
    }
    runs.push({ start, steps, index: r.int(2) === 1 });
}
put("docdb/docdb", ({ docs, finds, runs }));
