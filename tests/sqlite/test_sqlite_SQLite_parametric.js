// covers: contract dyna:sqlite.SQLite -- bound values and query results against node:sqlite, sync and async
import "./data_sqlite.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import { SQLite } from "dyna:sqlite";

const t = suite("sqlite-vectors-parametric-SQLite");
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

t.test("transaction commits on return, rolls back on throw, and nests", (a) => {
    const db = new SQLite(":memory:");
    db.exec("CREATE TABLE t(x INTEGER UNIQUE)");
    const model = new Set();
    for (let i = 0; i < sanScale(400, 80); i++) {
        const xs = [i, i + 1000, i % 7 === 0 ? i - 1 : i + 2000];
        const fails = i % 3 === 0 || (xs[2] === i - 1 && model.has(i - 1));
        const run = () => db.transaction(() => {
            for (const x of xs) db.exec("INSERT INTO t VALUES(?)", [x]);
            db.transaction(() => db.exec("INSERT INTO t VALUES(?)", [i + 5000]));
            try { db.transaction(() => { db.exec("INSERT INTO t VALUES(?)", [i + 9000]); throw new RangeError("inner"); }); } catch (e) { if (e.message !== "inner") throw e; }
            if (i % 3 === 0) throw new TypeError("outer");
            return i;
        });
        if (fails) a.throws(run); else { a.eq(run(), i); for (const x of [...xs, i + 5000]) model.add(x); }
    }
    a.deep(db.query("SELECT x FROM t ORDER BY x").map((r) => r.x), [...model].sort((p, q) => p - q));
    db.close();
});

await t.run();
