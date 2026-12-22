// covers: contract dyna:sql.id -- hostile names and values, documented refusals, forged expressions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Q from "dyna:sql";
import { SQLite } from "dyna:sqlite";

const t = suite("sql-worst-case-id");

t.test("any column name or string value round-trips through sqlite without escaping the quoting", (a) => {
    const db = new SQLite(":memory:");
    const list = inputs("sql/hostile_names", sanScale(1500, 250), (rng) => {
        const A = ["a", "\"", "`", "'", " ", ";", "--", "/*", "?", "$1", ".", "*", "é", "\n", "[", "]", "\\", ":x"];
        let name = "c";
        for (let k = rng.int(10); k > 0; k--) name += rng.pick(A);
        let value = "";
        for (let k = rng.int(10); k > 0; k--) value += rng.pick(A);
        return [name, value];
    });
    db.exec("CREATE TABLE keep(x)");
    for (const [name, value] of list) {
        const quoted = '"' + name.replaceAll('"', '""') + '"';
        db.exec("DROP TABLE IF EXISTS t");
        db.exec("CREATE TABLE t(" + quoted + ")");
        try {
            const ins = Q.insertInto("t").values({ [name]: value }).compile("sqlite");
            db.exec(ins.sql, ins.params);
            const sel = Q.select(Q.alias(Q.id(name), "v")).from("t").where(Q.op(Q.id(name), "=", value)).compile("sqlite");
            a.deep(db.query(sel.sql, sel.params), [{ v: value }], JSON.stringify([name, value]));
        } catch (e) { a.ok(e instanceof TypeError || e instanceof RangeError, JSON.stringify(name) + " " + e.message); }
    }
    a.eq(db.query("SELECT count(*) AS c FROM sqlite_master WHERE name = 'keep'")[0].c, 1);
    db.close();
});

await t.run();
