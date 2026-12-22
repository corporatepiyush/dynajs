// tests/types/sql: compile-time contract of src/modules/sql/sql.d.ts (tsc --strict --noEmit); @ts-expect-error lines must fail.
import { select, insertInto, update, deleteFrom, id, val, op, and, or, not, fn, exists, alias, unsafeRaw } from "dyna:sql";
import type { SqlCompiled, SqlExpr, SqlSelect, SqlValue } from "dyna:sql";

const sub: SqlSelect = select(val(1)).from("u").where(op(id("u", "k"), "=", id("t", "k")));
const cond: SqlExpr = and(op("a", "in", [1, "b", null]), or(op("b", "is", null), not(exists(sub))), op("c", "in", sub));
const q: SqlCompiled = select("a", alias(fn("count", id("*")), "n")).distinct().from(alias("t", "x")).join("u", cond)
    .leftJoin("v", cond).where(cond).groupBy("a").having(cond).orderBy("a", "desc").limit(1).offset(2).compile("postgres");
const params: SqlValue[] = q.params;
const text: string = q.sql;
insertInto("t").values([{ a: 1, b: new Uint8Array(1), c: op("d", "+", 1) }]).returning("a").compile("sqlite");
update("t").set({ a: 1n }).where(cond).allRows().returning().compile("mysql");
deleteFrom(id("s", "t")).where(unsafeRaw`a = ${1} AND ${cond}`).returning("a").compile("sqlite");
select(unsafeRaw("now()"));

// @ts-expect-error an unknown dialect
select().compile("oracle");
// @ts-expect-error an unknown operator
op("a", "&&", 1);
// @ts-expect-error null compares only with "is"
op("a", "=", null);
// @ts-expect-error an object is not a value
op("a", "=", { raw: "x" });
// @ts-expect-error a string is not a condition
select().where("1=1");
// @ts-expect-error a plain object is not an expression
select().where({});
// @ts-expect-error direction
select().orderBy("a", "up");
// @ts-expect-error and() needs a condition
and();
// @ts-expect-error inserts have no where()
insertInto("t").where(cond);
// @ts-expect-error selects have no set()
select().set({ a: 1 });
export { params, text };
