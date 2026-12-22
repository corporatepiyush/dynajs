// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x5e1);
const pick = (a) => a[r.int(a.length)];
const STR = ["a", "b", "abc", "", "O'Brien", "a\"b", "`x`", "?", "$1", ":a", "--", "; drop table t", "é中", "%", "_"];
const rows = Array.from({ length: 120 }, (_, id) => ({ id, n: r.int(5) === 0 ? null : r.int(21) - 10, m: r.int(9) - 4, s: r.int(6) === 0 ? null : pick(STR) }));
const not3 = (x) => (x === null ? null : !x);
const and3 = (l) => (l.includes(false) ? false : l.includes(null) ? null : true);
const or3 = (l) => (l.includes(true) ? true : l.includes(null) ? null : false);
const cmp = (a, o, b) => (a === null || b === null ? null : { "=": a === b, "<>": a !== b, "!=": a !== b, "<": a < b, "<=": a <= b, ">": a > b, ">=": a >= b }[o]);
function cond(d) {
    const k = r.int(d > 2 ? 4 : 7);
    const col = pick(["n", "m", "s"]), value = () => (col === "s" ? pick(STR) : r.int(21) - 10);
    if (k === 0) { const o = pick(["=", "<>", "!=", "<", "<=", ">", ">="]), v = value(); return { t: ["op", col, o, v], f: (row) => cmp(row[col], o, v) }; }
    if (k === 1) { const o = pick(["is", "is not"]); return { t: ["op", col, o, null], f: (row) => (row[col] === null) === (o === "is") }; }
    if (k === 2) { const o = pick(["in", "not in"]), list = Array.from({ length: r.int(4) }, value); return { t: ["op", col, o, list], f: (row) => { const x = !list.length ? false : row[col] === null ? null : list.includes(row[col]); return o === "in" ? x : not3(x); } }; }
    if (k === 3) { const o = pick(["+", "-", "*"]), v = r.int(7) - 3, w = r.int(21) - 10; return { t: ["arith", "n", o, v, w], f: (row) => (row.n === null ? null : (o === "+" ? row.n + v : o === "-" ? row.n - v : row.n * v) > w) }; }
    if (k === 4) { const c = cond(d + 1); return { t: ["not", c.t], f: (row) => not3(c.f(row)) }; }
    const list = Array.from({ length: 1 + r.int(3) }, () => cond(d + 1));
    return { t: [k === 5 ? "and" : "or", list.map((x) => x.t)], f: (row) => (k === 5 ? and3 : or3)(list.map((x) => x.f(row))) };
}
const queries = [];
for (let i = 0; i < 2500; i++) {
    const c = cond(0), dir = pick(["asc", "desc"]), limit = r.int(3) === 0 ? r.int(20) : null, offset = limit !== null && r.int(2) ? r.int(10) : 0;
    let ids = rows.filter((row) => c.f(row) === true).map((row) => row.id);
    if (dir === "desc") ids.reverse();
    ids = ids.slice(offset, limit === null ? undefined : offset + limit);
    queries.push({ t: c.t, dir, limit, offset, ids });
}
put("sql/sql", ({ rows, queries }));
