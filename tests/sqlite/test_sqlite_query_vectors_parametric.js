// covers: contract dyna:sqlite.SQLite.query -- bound values and results against node:sqlite
import "./data_sqlite.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import { SQLite } from "dyna:sqlite";

const t = suite("sqlite-query-vectors-parametric");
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

t.test("query and queryOne", (a) => {
    const db = load();
    for (const [i, q] of queries.entries()) {
        try {
            const params = q.params.map(bind), m = "#" + i + " " + q.sql + " " + JSON.stringify(q.params).slice(0, 80);
            a.ok(same(db.query(q.sql, params), q.out), m);
            const first = db.queryOne(q.sql, params);
            a.ok(q.out.length ? same([first], [q.out[0]]) : first === null, "queryOne " + m);
            if (q.out.length > 3) a.throws(() => db.query(q.sql, params, { maxRows: 3 }), undefined, "maxRows " + m);
        } catch (e) { a.ok(false, "#" + i + " " + q.sql + " " + e.message); }
    }
    db.close();
});

await t.run();
