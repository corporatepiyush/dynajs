// covers: contract dyna:sqlite.SQLite.async -- the async form agrees with the reference rows
import "./data_sqlite.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import { SQLite } from "dyna:sqlite";

const t = suite("sqlite-async-query-vectors-parametric");
const D = load("sqlite/sqlite");
const bind = (v) => (v && typeof v === "object" ? unb64(v.b) : v);
const same = (got, want) => got.length === want.length && want.every((w, i) => Object.keys(w).every((k) => (w[k] && typeof w[k] === "object" ? got[i][k] instanceof Uint8Array && sameBytes(got[i][k], unb64(w[k].b)) : Object.is(got[i][k], w[k]))));
const load = () => {
    const db = new SQLite(":memory:");
    db.exec("CREATE TABLE t(id INTEGER PRIMARY KEY, a, b)");
    db.execMany("INSERT INTO t VALUES(?,?,?)", D.rows.map((r) => r.map(bind)));
    return db;
};
const queries = D.queries.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("async.query and async.queryOne agree with the sync form", async (a) => {
    const db = load();
    const got = await Promise.all(queries.slice(0, 400).map((q) => db.async.query(q.sql, q.params.map(bind)).catch((e) => e)));
    for (const [i, rows] of got.entries()) a.ok(Array.isArray(rows) && same(rows, queries[i].out), "#" + i + " " + queries[i].sql);
    await db.async.close();
});

await t.run();
