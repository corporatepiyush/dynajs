// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { rng, b64 } from "../lib/gen_corpus.mjs";

const r = rng(0x5117);
const pick = (a) => a[r.int(a.length)];
const value = () => {
    const k = r.int(5);
    if (k === 0) return null;
    if (k === 1) return pick([0, 1, -1, 2 ** 31, -(2 ** 31), 9007199254740991, -9007199254740991, r.int(1000)]);
    if (k === 2) return pick([0.5, -2.25, 1e300, 5e-324, 3.141592653589793, -0.1]);
    if (k === 3) return pick(["", "a", "é中😀", "a'b\"c", "x\ny", "?", "%_", "a".repeat(r.int(3000))]);
    return { b: b64(Buffer.from(Array.from({ length: r.int(40) }, () => r() & 255))) };
};
const rows = Array.from({ length: 1500 }, (_, id) => [id, value(), value()]);
// SQLite's value order: NULL, then numbers, then text by bytes, then blobs by bytes
const rank = (v) => (v === null ? 0 : typeof v === "number" ? 1 : typeof v === "string" ? 2 : 3);
const bytes = (v) => (typeof v === "string" ? Buffer.from(v) : Buffer.from(v.b, "base64"));
const order = (x, y) => rank(x) - rank(y) || (x === null ? 0 : typeof x === "number" ? Math.sign(x - y) : Buffer.compare(bytes(x), bytes(y)));
// an integral double outside the safe range is stored as REAL
const kind = (v) => (v === null ? "null" : typeof v === "string" ? "text" : typeof v !== "number" ? "blob" : Number.isSafeInteger(v) ? "integer" : "real");
// the text of a REAL is SQLite's own formatting, so its length is not asked for
const size = (v) => (v === null || kind(v) === "real" ? null : typeof v === "string" ? [...v].length : typeof v === "number" ? String(v).length : bytes(v).length);
const quoted = (v) => (v === null ? "NULL" : typeof v === "string" ? "'" + v.replaceAll("'", "''") + "'" : typeof v === "number" ? String(v) : "X'" + bytes(v).toString("hex").toUpperCase() + "'");
function run(sql, [p]) {
    if (sql === SQL[0]) return rows.filter((row) => row[0] === p).map(([id, a, b]) => ({ id, ta: kind(a), la: size(a), a, b }));
    if (sql === SQL[1]) { const hit = rows.filter(([id, a]) => kind(a) === kind(p) && id < 700); return [{ c: hit.length, ca: hit.filter((x) => x[1] !== null).length, s: hit.length ? hit.reduce((n, x) => n + x[0], 0) : null }]; }
    const same = (a) => kind(a) !== "blob" && kind(p) !== "blob" ? a === p : kind(a) === kind(p) && order(a, p) === 0;
    if (sql === SQL[2]) return rows.filter((x) => same(x[1])).slice(0, 20).map(([id]) => ({ id }));
    if (sql === SQL[3]) return p === null ? [] : rows.filter((x) => x[2] !== null && order(x[2], p) > 0).sort((x, y) => order(x[2], y[2]) || x[0] - y[0]).slice(0, 7).map(([id]) => ({ id }));
    return [{ q: quoted(p), t: kind(p) }];
}
const SQL = [
    "SELECT id, typeof(a) AS ta, CASE WHEN typeof(a) <> 'real' THEN length(a) END AS la, a, b FROM t WHERE id = ?",
    "SELECT count(*) AS c, count(a) AS ca, sum(id) AS s FROM t WHERE typeof(a) = typeof(?) AND id < 700",
    "SELECT id FROM t WHERE a IS ? ORDER BY id LIMIT 20",
    "SELECT id FROM t WHERE b > ? ORDER BY b, id LIMIT 7",
    "SELECT quote(?) AS q, typeof(?1) AS t",
];
const queries = [];
for (let i = 0; i < 1500; i++) {
    const sql = pick(SQL);
    let p = sql === SQL[0] ? r.int(1600) : sql.includes("quote") ? value() : r.int(3) ? value() : rows[r.int(rows.length)][1];
    if (sql.includes("quote")) while (kind(p) === "real") p = value();
    queries.push({ sql, params: [p], out: run(sql, [p]) });
}
put("sqlite/sqlite", ({ rows, queries }));
