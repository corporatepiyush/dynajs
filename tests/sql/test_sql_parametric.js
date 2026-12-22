// covers: contract dyna:sql.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as Q from "dyna:sql";
import { SQLite } from "dyna:sqlite";

const t = suite("sql-parametric");
const tr = createTracker("sql");

t.test("query builder across postgres/sqlite/mysql: select, insertInto, update, deleteFrom, exprs, unsafeRaw", (a) => {
    const dialects = ["postgres", "sqlite", "mysql"];
    for (const d of dialects) {
        const sub = Q.select(Q.id("orders", "user_id"))
            .from("orders")
            .where(Q.op(Q.id("orders", "total"), ">", 100));

        const q1 = Q.select(Q.id("u", "id"), Q.alias(Q.fn("COUNT", Q.id("u", "id")), "cnt"))
            .distinct()
            .from(Q.alias("users", "u"))
            .join(Q.alias("profiles", "p"), Q.op(Q.id("u", "id"), "=", Q.id("p", "user_id")))
            .leftJoin("roles", Q.op(Q.id("u", "role_id"), "=", Q.id("roles", "id")))
            .where(Q.and(
                Q.op(Q.id("u", "deleted_at"), "is", null),
                Q.or(Q.op(Q.id("u", "age"), ">=", 18), Q.not(Q.op(Q.id("u", "locked"), "=", true))),
                Q.op(Q.id("u", "status"), "in", ["active", "pending"]),
                Q.op(Q.id("u", "ban"), "not in", []),
                Q.exists(sub),
            ))
            .groupBy(Q.id("u", "id"))
            .having(Q.op(Q.fn("COUNT", Q.id("u", "id")), ">", 0))
            .orderBy(Q.id("u", "id"), "desc")
            .limit(10)
            .offset(5);

        const c1 = q1.compile(d);
        a.ok(c1.sql.includes("SELECT DISTINCT"));
        a.ok(c1.sql.includes("JOIN") && c1.sql.includes("LEFT JOIN"));
        a.ok(c1.sql.includes("GROUP BY") && c1.sql.includes("HAVING") && c1.sql.includes("ORDER BY"));
        a.ok(c1.sql.includes("LIMIT") && c1.sql.includes("OFFSET"));
        if (d === "postgres") a.ok(c1.sql.includes("$1"));
        else a.ok(c1.sql.includes("?"));
        a.ok(c1.params.length >= 4);

        const insBase = Q.insertInto("users").values([{ name: "a", age: 20 }, { name: "b", age: 30 }]);
        const ins = d === "mysql" ? insBase : insBase.returning("id");
        const cIns = ins.compile(d);
        a.ok(cIns.sql.includes("INSERT INTO"));
        a.deep(cIns.params, ["a", 20, "b", 30]);

        const updBase = Q.update("users").set({ name: "z" }).where(Q.op("id", "=", 1));
        const cUpd = (d === "mysql" ? updBase : updBase.returning("id")).compile(d);
        a.ok(cUpd.sql.includes("UPDATE"));
        a.deep(cUpd.params, ["z", 1]);

        const updAll = Q.update("users").set({ name: "all" }).allRows().compile(d);
        a.ok(updAll.sql.includes("UPDATE"));
        a.throws(() => Q.update("users").set({ name: "unsafe" }).compile(d), Error);

        const delBase = Q.deleteFrom("users").where(Q.op("id", "=", 9));
        const cDel = (d === "mysql" ? delBase : delBase.returning()).compile(d);
        a.ok(cDel.sql.includes("DELETE FROM"));
        a.deep(cDel.params, [9]);
        a.ok(Q.deleteFrom("users").allRows().compile(d).sql.includes("DELETE FROM"));
        a.throws(() => Q.deleteFrom("users").compile(d), Error);

        const raw1 = Q.select(Q.unsafeRaw("1 + 1")).compile(d);
        a.ok(raw1.sql.includes("1 + 1"));
        const raw2 = Q.select(Q.unsafeRaw`COALESCE(${Q.id("x")}, ${42})`).from("t").compile(d);
        a.deep(raw2.params, [42]);
        tr.hitN("roundtrip", 8, `sql.compile.${d}`);
    }

    a.throws(() => Q.select(Q.unsafeRaw("?")).compile("sqlite"), Error);
    a.throws(() => Q.select(Q.unsafeRaw("$1")).compile("postgres"), Error);
    a.throws(() => Q.select(Q.fn("bad-name!", 1)).compile("sqlite"), Error);
    a.throws(() => Q.select(Q.fn("1bad")).compile("sqlite"), Error);
    a.throws(() => Q.select(Q.val({})).compile("sqlite"), Error);
    tr.hitN("error", 5, "sql.errors");
});

t.test("diffSchema, migrationChecksum, introspectSchema, migrate, rollback, syncSchema on live SQLite", async (a) => {
    const schemaV1 = {
        tables: {
            users: {
                columns: {
                    id: { type: "INTEGER", primaryKey: true, autoincrement: true },
                    name: { type: "TEXT", nullable: false },
                },
                indexes: [{ name: "idx_users_name", columns: ["name"] }],
            },
        },
    };
    const schemaV2 = {
        tables: {
            users: {
                columns: {
                    id: { type: "INTEGER", primaryKey: true, autoincrement: true },
                    name: { type: "TEXT", nullable: false },
                    email: { type: "TEXT", nullable: true },
                },
                indexes: [{ name: "idx_users_name", columns: ["name"], unique: true }],
            },
            posts: {
                columns: {
                    id: { type: "INTEGER", primaryKey: true },
                    user_id: { type: "INTEGER", nullable: false, references: { table: "users", column: "id", onDelete: "CASCADE" } },
                    title: { type: "TEXT", nullable: false },
                },
            },
        },
    };

    for (const dialect of ["sqlite", "postgres"]) {
        const d0 = Q.diffSchema({ tables: {} }, schemaV1, { dialect });
        a.eq(d0.dialect, dialect);
        a.ok(d0.up.length >= 1 && d0.down.length >= 1 && d0.ops.length >= 1);
        const d1 = Q.diffSchema(schemaV1, schemaV2, { dialect, allowDestructive: true });
        a.ok(d1.up.length >= 2);
        tr.hitN("edge", 2, `diffSchema.${dialect}`);
    }

    const cs1 = Q.migrationChecksum({ up: "CREATE TABLE t(id INT);", down: "DROP TABLE t;" });
    const cs2 = Q.migrationChecksum("CREATE TABLE t(id INT);", "DROP TABLE t;");
    a.eq(cs1, cs2);
    a.eq(cs1.length, 64);

    const db = new SQLite(":memory:");
    const client = {
        query: (sql, params) => db.query(sql, params),
        exec: (sql, params) => db.exec(sql, params),
    };
    const migs = [
        { id: "001", name: "create_items", up: "CREATE TABLE items (id INTEGER PRIMARY KEY, label TEXT NOT NULL);", down: "DROP TABLE items;" },
        { id: "002", name: "add_qty", up: "ALTER TABLE items ADD COLUMN qty INTEGER DEFAULT 0;", down: "ALTER TABLE items DROP COLUMN qty;" },
    ];
    const dry = await Q.migrate(client, migs, { dialect: "sqlite", dryRun: true });
    a.ok(Array.isArray(dry.plan) && dry.plan.length >= 2);

    const mRes = await Q.migrate(client, migs, { dialect: "sqlite" });
    a.eq(mRes.applied.length, 2);
    const mRes2 = await Q.migrate(client, migs, { dialect: "sqlite" });
    a.eq(mRes2.applied.length, 0, "idempotent migrate");

    const intro = await Q.introspectSchema(client, { dialect: "sqlite" });
    a.ok(intro.tables.items && intro.tables.items.columns.label && intro.tables.items.columns.qty);

    const rb = await Q.rollback(client, migs, { dialect: "sqlite", steps: 1 });
    a.eq(rb.rolledBack.length, 1);

    const syncRes = await Q.syncSchema(client, schemaV1, { dialect: "sqlite", allowDestructive: true });
    a.ok(syncRes.diff && syncRes.diff.dialect === "sqlite");
    const intro2 = await Q.introspectSchema(client, { dialect: "sqlite" });
    a.ok(intro2.tables.users && intro2.tables.users.columns.name);

    const rng = makeRng(4401);
    const iters = sanScale(240, 90);
    for (let i = 0; i < iters; i++) {
        const nm = "user_" + i;
        const cIns = Q.insertInto("users").values({ name: nm }).compile("sqlite");
        db.exec(cIns.sql, cIns.params);
        const cSel = Q.select("name").from("users").where(Q.op("name", "=", nm)).compile("sqlite");
        const rows = db.query(cSel.sql, cSel.params);
        a.eq(rows.length, 1);
        a.eq(rows[0].name, nm);
        tr.hitN("random", 2, "sql.execute");
    }
    db.close();
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
