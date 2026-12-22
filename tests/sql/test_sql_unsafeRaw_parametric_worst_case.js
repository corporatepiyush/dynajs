// covers: contract dyna:sql.unsafeRaw -- hostile names and values, documented refusals, forged expressions
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as Q from "dyna:sql";
import { SQLite } from "dyna:sqlite";

const t = suite("sql-worst-case-unsafeRaw");

t.test("names, operators, dialects and unsafeRaw placeholder text are checked", (a) => {
    for (const n of ["1a", "a b", "a(", "", "a;"]) a.throws(() => Q.select(Q.fn(n)).compile("sqlite"), undefined, "fn " + n);
    for (const o of ["==", "; drop", "IS", ""]) a.throws(() => Q.select("a").from("t").where(Q.op("a", o, 1)).compile("sqlite"), undefined, "op " + o);
    a.throws(() => Q.select("a").compile("oracle"));
    a.throws(() => Q.insertInto("t").values({ a: 1 }).returning().compile("mysql"));
    a.throws(() => Q.insertInto("t").values([{ a: 1 }, { b: 1 }]).compile("sqlite"), undefined, "differing columns");
    for (const [text, d] of [["a = ?", "sqlite"], ["a = '?'", "mysql"], ["a = $1", "postgres"], ["a = :a", "sqlite"], ["a = @a", "sqlite"], ["a = $a", "sqlite"]]) {
        a.throws(() => Q.select("a").from("t").where(Q.unsafeRaw(text)).compile(d), undefined, d + " " + text);
    }
    for (const x of [-1, 1.5, NaN, "1"]) a.throws(() => Q.select("a").from("t").limit(x).compile("sqlite"), undefined, "limit " + x);
});

await t.run();
