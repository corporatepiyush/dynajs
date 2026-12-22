// covers: contract dyna:sql.select -- hostile names and values, documented refusals, forged expressions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Q from "dyna:sql";
import { SQLite } from "dyna:sqlite";

const t = suite("sql-worst-case-select");

t.test("objects are not values; a look-alike object is not an expression", (a) => {
    for (const v of [{}, { __sqlExpr: true }, { sql: "1", params: [] }, [1], new Date(), () => 1, Symbol("s")]) {
        a.throws(() => Q.select("a").from("t").where(Q.op("a", "=", v)).compile("sqlite"), undefined, String(typeof v));
        a.throws(() => Q.insertInto("t").values({ a: v }).compile("sqlite"), undefined);
    }
    a.throws(() => Q.select("a").from("t").where({ __sqlExpr: true }).compile("sqlite"));
});

await t.run();
