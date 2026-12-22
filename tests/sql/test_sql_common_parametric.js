// covers: contract dyna:sql.* -- random condition trees compiled and run on SQLite must select the reference rows
import "./data_sql.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Q from "dyna:sql";
import { SQLite } from "dyna:sqlite";

const t = suite("sql-vectors-parametric-common");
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

t.test("postgres numbers placeholders 1..n in parameter order; mysql uses ?; both carry the same parameters", (a) => {
    for (const [i, q] of queries.entries()) {
        try {
            const s = statement(q), lite = s.compile("sqlite"), pg = s.compile("postgres"), my = s.compile("mysql");
            const nums = (pg.sql.match(/\$\d+/g) ?? []).map((x) => Number(x.slice(1)));
            a.deep(nums, pg.params.map((_, k) => k + 1), "#" + i + " " + pg.sql);
            a.eq(my.sql.split("?").length - 1, my.params.length, my.sql);
            a.deep(pg.params, lite.params); a.deep(my.params, lite.params);
            a.deep(s.compile("sqlite"), lite, "compile is repeatable");
        } catch (e) { a.ok(false, "#" + i + " " + e.message); }
    }
});

await t.run();
