// covers: contract dyna:sql.* -- function-level spec for SQL builder, diffSchema, migrate, rollback, and syncSchema
import {
    select, insertInto, update, deleteFrom,
    id, val, op, and, or, not, fn, exists, alias, unsafeRaw,
    diffSchema, migrationChecksum, introspectSchema, migrate, rollback, syncSchema,
} from "dyna:sql";
import { SQLite } from "dyna:sqlite";
import { describeModule, gen, verify } from "dyna:test";

const m = describeModule("dyna:sql");

// ============================================================================
// Query builders: select, insertInto, update, deleteFrom
// ============================================================================
m.fn("select", (t) => {
    t.it("builds immutable SELECT statements across postgres, sqlite, and mysql dialects", (a) => {
        const base = select(alias(id("u", "id"), "uid"), id("u", "name"), fn("count", id("o", "*")))
            .distinct()
            .from(alias("users", "u"))
            .join(alias("orders", "o"), op(id("o", "user_id"), "=", id("u", "id")))
            .leftJoin("profiles", op(id("profiles", "user_id"), "=", id("u", "id")))
            .where(op(id("u", "active"), "=", true))
            .where(op(id("o", "amount"), ">=", 100))
            .groupBy(id("u", "id"), id("u", "name"))
            .having(op(fn("count", id("o", "*")), ">", 1))
            .orderBy(id("u", "name"), "desc")
            .limit(10)
            .offset(5);

        // Immutability: deriving a second query must not alter base
        const derived = base.where(op(id("u", "role"), "=", "admin"));
        const pgBase = base.compile("postgres");
        const pgDerived = derived.compile("postgres");
        a.expect(pgBase.params).toEqual([true, 100, 1, 10, 5]);
        a.expect(pgDerived.params).toEqual([true, 100, "admin", 1, 10, 5]);
        a.expect(pgBase.sql).toContain("SELECT DISTINCT");
        a.expect(pgBase.sql).toContain("\"u\".\"id\" AS \"uid\"");
        a.expect(pgBase.sql).toContain("$1");
        a.expect(pgBase.sql).toContain("$2");
        a.expect(pgBase.sql).toContain("$3");
        a.expect(pgBase.sql).toContain("LIMIT $4");
        a.expect(pgBase.sql).toContain("OFFSET $5");

        const sq = base.compile("sqlite");
        a.expect(sq.sql).toContain("`u`.`id` AS `uid`");
        a.expect(sq.sql).toContain("?");
        a.expect(sq.params).toEqual([true, 100, 1, 10, 5]);

        const my = base.compile("mysql");
        a.expect(my.sql).toContain("`u`.`id` AS `uid`");
        a.expect(my.params).toEqual([true, 100, 1, 10, 5]);

        // Empty select() selects *
        const star = select().from("items").compile("postgres");
        a.expect(star.sql).toBe("SELECT * FROM \"items\"");
        a.expect(star.params).toEqual([]);

        a.throws(() => select().from("t").compile("oracle"), TypeError);
        a.throws(() => select().from("t").orderBy("a", "sideways"), TypeError);
        a.throws(() => select().from("t").limit(-1), RangeError);
        a.throws(() => select().from("t").offset(-1), RangeError);
    });
});

m.fn("insertInto", (t) => {
    t.it("compiles single and multi-row inserts with RETURNING and dialect checks", (a) => {
        const single = insertInto("users").values({ name: "Ada", age: 36 }).returning("id", "name");
        const pg = single.compile("postgres");
        a.expect(pg.sql).toBe("INSERT INTO \"users\" (\"name\", \"age\") VALUES ($1, $2) RETURNING \"id\", \"name\"");
        a.expect(pg.params).toEqual(["Ada", 36]);

        const multi = insertInto("users")
            .values([{ name: "Ada", age: 36 }, { name: "Grace", age: 40 }])
            .returning();
        const sq = multi.compile("sqlite");
        a.expect(sq.sql).toBe("INSERT INTO `users` (`name`, `age`) VALUES (?, ?), (?, ?) RETURNING *");
        a.expect(sq.params).toEqual(["Ada", 36, "Grace", 40]);

        // MySQL does not support RETURNING
        a.throws(() => single.compile("mysql"), TypeError);
        const my = insertInto("users").values({ name: "Ada", age: 36 }).compile("mysql");
        a.expect(my.sql).toBe("INSERT INTO `users` (`name`, `age`) VALUES (?, ?)");

        // Mismatched keys or empty rows rejected
        a.throws(() => insertInto("users").values([]).compile("sqlite"), TypeError);
        a.throws(() => insertInto("users").values([{ a: 1 }, { b: 2 }]).compile("sqlite"), TypeError);
    });
});

m.fn("update", (t) => {
    t.it("requires where() or allRows() and compiles SET, WHERE, and RETURNING", (a) => {
        a.throws(() => update("users").set({ name: "X" }).compile("postgres"), TypeError);

        const q1 = update("users")
            .set({ name: "Ada", score: op("score", "+", 1) })
            .where(op("id", "=", 42))
            .returning("id", "score");
        const pg = q1.compile("postgres");
        a.expect(pg.sql).toBe("UPDATE \"users\" SET \"name\" = $1, \"score\" = (\"score\" + $2) WHERE \"id\" = $3 RETURNING \"id\", \"score\"");
        a.expect(pg.params).toEqual(["Ada", 1, 42]);

        const qAll = update("users").set({ active: false }).allRows().compile("sqlite");
        a.expect(qAll.sql).toBe("UPDATE `users` SET `active` = ?");
        a.expect(qAll.params).toEqual([false]);
    });
});

m.fn("deleteFrom", (t) => {
    t.it("requires where() or allRows() and compiles WHERE and RETURNING", (a) => {
        a.throws(() => deleteFrom("users").compile("sqlite"), TypeError);

        const q1 = deleteFrom("users").where(op("id", "=", 7)).returning("id");
        const pg = q1.compile("postgres");
        a.expect(pg.sql).toBe("DELETE FROM \"users\" WHERE \"id\" = $1 RETURNING \"id\"");
        a.expect(pg.params).toEqual([7]);

        const qAll = deleteFrom("users").allRows().compile("mysql");
        a.expect(qAll.sql).toBe("DELETE FROM `users`");
        a.expect(qAll.params).toEqual([]);
    });
});

// ============================================================================
// Expression builders: id, val, op, and, or, not, fn, exists, alias, unsafeRaw
// ============================================================================
m.fn("id", (t) => {
    t.it("quotes qualified identifiers and treats trailing '*' as SQL star while bare '*' is quoted", (a) => {
        const q = select(id("public", "users", "name"), id("users", "*"), id("*"), "*").from("users").compile("postgres");
        a.expect(q.sql).toBe("SELECT \"public\".\"users\".\"name\", \"users\".*, *, \"*\" FROM \"users\"");

        // Embedded quotes are escaped by doubling
        const escPg = select(id("a\"b")).from("t").compile("postgres");
        a.expect(escPg.sql).toBe("SELECT \"a\"\"b\" FROM \"t\"");
        const escSq = select(id("a`b")).from("t").compile("sqlite");
        a.expect(escSq.sql).toBe("SELECT `a``b` FROM `t`");
    });
});

m.fn("val", (t) => {
    t.it("binds null, boolean, number, bigint, string, and Uint8Array, rejecting plain objects", (a) => {
        const bin = new Uint8Array([1, 2, 3]);
        const q = select(val(null), val(true), val(42), val(9007199254740993n), val("hi"), val(bin)).compile("postgres");
        a.expect(q.sql).toBe("SELECT $1, $2, $3, $4, $5, $6");
        a.expect(q.params).toEqual([null, true, 42, 9007199254740993n, "hi", bin]);

        a.throws(() => val({ plain: true }), TypeError);
        a.throws(() => val(new Date()), TypeError);
    });
});

m.fn("op", (t) => {
    t.it("supports comparison, arithmetic, string, IS NULL, IN/NOT IN (including empty list and subquery)", (a) => {
        const sub = select("id").from("admins");
        const cond = and(
            op("deleted_at", "is", null),
            op("email", "is not", null),
            op("id", "in", [1, 2, 3]),
            op("role", "not in", []),
            op("tag", "in", []),
            op("id", "in", sub),
            or(op("name", "like", "A%"), op("name", "not like", "Z%")),
            not(op("score", "<>", 0)),
            op(op("a", "+", id("b")), ">", 10)
        );
        const c = select("id").from("users").where(cond).compile("postgres");
        a.expect(c.sql).toContain("IS NULL");
        a.expect(c.sql).toContain("IS NOT NULL");
        a.expect(c.sql).toContain("IN ($1, $2, $3)");
        a.expect(c.sql).toContain("1 = 1");
        a.expect(c.sql).toContain("1 = 0");
        a.expect(c.sql).toContain("IN (SELECT \"id\" FROM \"admins\")");
        a.expect(c.sql).toContain("NOT (");
        a.expect(c.params).toEqual([1, 2, 3, "A%", "Z%", 0, 10]);

        // Plain object pretending to be SqlExpr must be rejected
        a.throws(() => select().from("t").where({ __sqlExpr: true }), TypeError);
    });
});

m.fn("exists", (t) => {
    t.it("compiles EXISTS subqueries with bound parameters in order", (a) => {
        const sub = select(val(1)).from("orders").where(op(id("orders", "uid"), "=", id("users", "id")));
        const q = select("id").from("users").where(exists(sub)).compile("sqlite");
        a.expect(q.sql).toBe("SELECT `id` FROM `users` WHERE EXISTS (SELECT ? FROM `orders` WHERE `orders`.`uid` = `users`.`id`)");
        a.expect(q.params).toEqual([1]);
    });
});

m.fn("fn", (t) => {
    t.it("validates SQL function names and binds string arguments as parameters", (a) => {
        const q = select(fn("coalesce", id("nick"), "anon")).from("users").compile("postgres");
        a.expect(q.sql).toBe("SELECT coalesce(\"nick\", $1) FROM \"users\"");
        a.expect(q.params).toEqual(["anon"]);

        a.throws(() => select(fn("bad-name", 1)).compile("postgres"), TypeError);
        a.throws(() => select(fn("1invalid", 1)).compile("postgres"), TypeError);
    });
});

m.fn("unsafeRaw", (t) => {
    t.it("supports plain and tagged template forms while rejecting raw dialect placeholders", (a) => {
        const raw1 = unsafeRaw("CURRENT_TIMESTAMP");
        const q1 = select(alias(raw1, "now")).compile("postgres");
        a.expect(q1.sql).toBe("SELECT CURRENT_TIMESTAMP AS \"now\"");

        const raw2 = unsafeRaw`${id("a")} + ${10}`;
        const q2 = select(raw2).from("t").compile("postgres");
        a.expect(q2.sql).toBe("SELECT \"a\" + $1 FROM \"t\"");
        a.expect(q2.params).toEqual([10]);

        // Placeholder injection guards
        a.throws(() => select(unsafeRaw("?")).compile("sqlite"), TypeError);
        a.throws(() => select(unsafeRaw("?")).compile("mysql"), TypeError);
        a.throws(() => select(unsafeRaw("$1")).compile("postgres"), TypeError);
        a.throws(() => select(unsafeRaw(":named")).compile("sqlite"), TypeError);
    });
});

// ============================================================================
// Schema diff, checksum, introspection, migrate, rollback, syncSchema
// ============================================================================
m.fn("diffSchema", (t) => {
    t.it("produces deterministic UP/DOWN DDL for tables, columns, indexes, FKs, checks, and destructive guard", (a) => {
        const v1 = {
            tables: {
                users: {
                    columns: {
                        id: { type: "INTEGER", primaryKey: true, autoincrement: true },
                        email: { type: "TEXT", nullable: false, unique: true },
                    },
                },
            },
        };
        const v2 = {
            tables: {
                users: {
                    columns: {
                        id: { type: "INTEGER", primaryKey: true, autoincrement: true },
                        email: { type: "TEXT", nullable: false, unique: true },
                        bio: { type: "TEXT", nullable: true, default: "" },
                    },
                    indexes: [{ name: "idx_users_email", columns: ["email"], unique: true }],
                    checks: [{ name: "chk_email_nonempty", expr: "length(email) > 0" }],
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

        const dCreate = diffSchema({ tables: {} }, v1, { dialect: "sqlite" });
        a.expect(dCreate.dialect).toBe("sqlite");
        a.expect(dCreate.destructive).toBe(false);
        a.expect(dCreate.up.length).toBeGreaterThan(0);
        a.expect(dCreate.down.length).toBeGreaterThan(0);
        a.expect(dCreate.ops.map((o) => o.kind)).toContain("createTable");

        const dAdd = diffSchema(v1, v2, { dialect: "postgres" });
        a.expect(dAdd.dialect).toBe("postgres");
        a.expect(dAdd.ops.some((o) => o.kind === "addColumn" && o.table === "users")).toBe(true);
        a.expect(dAdd.ops.some((o) => o.kind === "createTable" && o.table === "posts")).toBe(true);
        a.expect(dAdd.ops.some((o) => o.kind === "createIndex")).toBe(true);

        // Destructive dropTable refused when allowDestructive: false
        a.throws(() => diffSchema(v2, v1, { dialect: "sqlite", allowDestructive: false }), Error);
        const dDrop = diffSchema(v2, v1, { dialect: "sqlite", allowDestructive: true });
        a.expect(dDrop.destructive).toBe(true);
        a.expect(dDrop.ops.some((o) => o.kind === "dropTable" && o.table === "posts")).toBe(true);
    });
});

m.fn("migrationChecksum", (t) => {
    t.it("computes deterministic 64-hex SHA-256 checksum for object and (up, down) overloads", (a) => {
        const c1 = migrationChecksum({ up: ["CREATE TABLE t (id INT)"], down: ["DROP TABLE t"] });
        const c2 = migrationChecksum(["CREATE TABLE t (id INT)"], ["DROP TABLE t"]);
        const c3 = migrationChecksum("CREATE TABLE t (id INT)", "DROP TABLE t");
        const c4 = migrationChecksum({ up: "CREATE TABLE t2 (id INT)", down: "DROP TABLE t2" });

        a.expect(c1).toMatch(/^[0-9a-f]{64}$/);
        a.expect(c1).toBe(c2);
        a.expect(c1).toBe(c3);
        a.expect(c1).not.toBe(c4);
    });
});

m.fn("migrate", (t) => {
    t.it("applies migrations, verifies checksums, supports dryRun and rollback on live SQLite", async (a) => {
        const db = new SQLite(":memory:");
        try {
            const migs = [
                {
                    id: "001",
                    name: "create_items",
                    up: "CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT NOT NULL)",
                    down: "DROP TABLE items",
                },
                {
                    id: "002",
                    name: "add_qty",
                    up: ["ALTER TABLE items ADD COLUMN qty INTEGER NOT NULL DEFAULT 0"],
                    down: ["ALTER TABLE items DROP COLUMN qty"],
                },
            ];

            const dry = await migrate(db, migs, { dialect: "sqlite", dryRun: true });
            a.expect(dry.applied.length).toBe(2);
            a.expect(dry.plan.length).toBe(2);
            const afterDry = await introspectSchema(db, { dialect: "sqlite" });
            a.expect(Object.keys(afterDry.tables)).toEqual([]);

            const res = await migrate(db, migs, { dialect: "sqlite", historyTable: "_my_migs" });
            a.expect(res.applied.length).toBe(2);
            a.expect(res.applied[0].id).toBe("001");
            a.expect(res.applied[0].checksum).toBe(migrationChecksum(migs[0]));

            // Idempotent re-run applies 0
            const res2 = await migrate(db, migs, { dialect: "sqlite", historyTable: "_my_migs" });
            a.expect(res2.applied.length).toBe(0);

            // Tampered migration checksum is rejected
            const tampered = [{ ...migs[0], up: "CREATE TABLE items (id INTEGER PRIMARY KEY)" }, migs[1]];
            await a.rejects(() => migrate(db, tampered, { dialect: "sqlite", historyTable: "_my_migs" }), Error);

            // Rollback 1 step
            const rb = await rollback(db, migs, { dialect: "sqlite", historyTable: "_my_migs", steps: 1 });
            a.expect(rb.rolledBack.length).toBe(1);
            a.expect(rb.rolledBack[0].id).toBe("002");

            const schema = await introspectSchema(db, { dialect: "sqlite" });
            a.expect("items" in schema.tables).toBe(true);
            a.expect("qty" in schema.tables.items.columns).toBe(false);
        } finally {
            db.close();
        }
    });
});

m.fn("syncSchema", (t) => {
    t.it("introspects, diffs, and converges live SQLite schema to target with zero residual diff", async (a) => {
        const db = new SQLite(":memory:");
        try {
            const target = {
                tables: {
                    accounts: {
                        columns: {
                            id: { type: "INTEGER", primaryKey: true },
                            handle: { type: "TEXT", nullable: false, unique: true },
                            balance: { type: "INTEGER", nullable: false, default: 0 },
                        },
                        indexes: [{ name: "idx_accounts_balance", columns: ["balance"] }],
                    },
                },
            };

            const s1 = await syncSchema(db, target, { dialect: "sqlite" });
            a.expect(s1.diff.ops.length).toBeGreaterThan(0);

            // Introspect (excluding history table) and diff against target -> 0 ops
            const live = await introspectSchema(db, { dialect: "sqlite" });
            const liveWithoutHistory = { tables: { accounts: live.tables.accounts } };
            const residual = diffSchema(liveWithoutHistory, target, { dialect: "sqlite" });
            a.expect(residual.ops).toEqual([]);
            a.expect(residual.up).toEqual([]);

            // Re-syncing is a no-op
            const s2 = await syncSchema(db, target, { dialect: "sqlite" });
            a.expect(s2.diff.ops).toEqual([]);
        } finally {
            db.close();
        }
    });
});

// ============================================================================
// Roundtrip, AST/formatter invariants, hostileArgs, and prototypeIntegrity
// ============================================================================
m.fn("roundtrip", (t) => {
    t.it("roundtrips bound parameter values through SQLite compile + execute with verify.roundtrip", (a) => {
        const db = new SQLite(":memory:");
        try {
            db.exec("CREATE TABLE kv (k INTEGER PRIMARY KEY, s TEXT, n INTEGER)");
            let seq = 0;

            verify.roundtrip(a, {
                trials: 40,
                seed: 20260401,
                gen: gen.record({
                    s: gen.utf8({ min: 0, max: 32 }),
                    n: gen.int(-1000000, 1000000),
                }),
                encode(v) {
                    const k = ++seq;
                    const ins = insertInto("kv").values({ k, s: v.s, n: v.n }).compile("sqlite");
                    db.query(ins.sql, ins.params);
                    return k;
                },
                decode(k) {
                    const sel = select("s", "n").from("kv").where(op("k", "=", k)).compile("sqlite");
                    const rows = db.query(sel.sql, sel.params);
                    return { s: rows[0].s, n: rows[0].n };
                },
            });
        } finally {
            db.close();
        }
    });
});

m.fn("adversarial", (t) => {
    t.it("rejects hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => select().from("t").compile(x));
        verify.hostileArgs(a, (x) => fn(x, 1));
        verify.hostileArgs(a, (x) => diffSchema({ tables: {} }, { tables: {} }, x));
        verify.prototypeIntegrity(a, () => {
            const q = select("a", "b").from("t").where(op("a", "=", 1)).compile("postgres");
            a.expect(q.params).toEqual([1]);
            const d = diffSchema({ tables: {} }, { tables: {} }, { dialect: "sqlite" });
            a.expect(d.ops).toEqual([]);
        });
    });
});

m.run();
