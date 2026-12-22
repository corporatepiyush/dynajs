// covers: contract dyna:sql.insertInto -- random condition trees compiled and run on SQLite must select the reference rows
import "./data_sql.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Q from "dyna:sql";
import { SQLite } from "dyna:sqlite";

const t = suite("sql-vectors-parametric-insertInto");
const D = load("sql/sql");
const queries = D.queries.filter((_, i) => i % sanScale(1, 4) === 0);
const build = (x) => {
    if (x[0] === "op") return Q.op(x[1], x[2], x[3]);
    if (x[0] === "arith") return Q.op(Q.op(x[1], x[2], x[3]), ">", x[4]);
    if (x[0] === "not") return Q.not(build(x[1]));
    return Q[x[0]](...x[1].map(build));
};
const statement = (q) => {
    let s = Q.select("id").from("t").where(build(q.t)).orderBy("id", q.dir);
    if (q.limit !== null) s = s.limit(q.limit);
    if (q.offset) s = s.offset(q.offset);
    return s;
};

t.test("sqlite dialect: the database returns the reference ids; values are bound, never spliced", (a) => {
    const db = new SQLite(":memory:");
    db.exec("CREATE TABLE t(id INTEGER PRIMARY KEY, n INTEGER, m INTEGER, s TEXT)");
    const ins = Q.insertInto("t").values(D.rows).compile("sqlite");
    a.eq(db.exec(ins.sql, ins.params), D.rows.length);
    for (const [i, q] of queries.entries()) {
        try {
            const c = statement(q).compile("sqlite");
            a.eq(c.sql.split("?").length - 1, c.params.length, "placeholders #" + i);
            a.deep(db.query(c.sql, c.params).map((r) => r.id), q.ids, "#" + i + " " + c.sql + " " + JSON.stringify(c.params));
        } catch (e) { a.ok(false, "#" + i + " " + JSON.stringify(q.t) + " " + e.message); }
    }
    db.close();
});

await t.run();
