// covers: contract dyna:sql.update -- hostile names and values, documented refusals, forged expressions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Q from "dyna:sql";
import { SQLite } from "dyna:sqlite";

const t = suite("sql-worst-case-update");

t.test("update and delete need where() or allRows()", (a) => {
    for (const d of ["sqlite", "postgres", "mysql"]) {
        a.throws(() => Q.update("t").set({ a: 1 }).compile(d), undefined, "update " + d);
        a.throws(() => Q.deleteFrom("t").compile(d), undefined, "delete " + d);
        a.ok(Q.update("t").set({ a: 1 }).allRows().compile(d).sql.length > 0);
        a.ok(Q.deleteFrom("t").allRows().compile(d).sql.length > 0);
    }
});

await t.run();
