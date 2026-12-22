// covers: contract dyna:sqlite.* -- function-level spec for SQLite, SQLiteAsync, state machine, transactions, FTS5/JSON1, bound-param roundtrips, hostile args, and prototype integrity
import { describeModule, gen, verify } from "dyna:test";
import { SQLite } from "dyna:sqlite";
import { Path, makeTempDir, removeAll } from "dyna:file";

const m = describeModule("dyna:sqlite");

let tmpDir = null;

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-sqlite-fn-spec");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

m.cls("SQLite", (c) => {
    c.fn("constructor", (t) => {
        t.it("opens :memory:, file string, and Path handles with default and explicit options", (a) => {
            const mem = new SQLite(":memory:");
            try {
                a.expect(mem.closed).toBe(false);
                a.expect(mem.queryOne("SELECT 1 AS v")).toEqual({ v: 1 });
            } finally {
                mem.close();
            }

            const dbPath = tmpDir.join("ctor_test.db");
            const rw = new SQLite(dbPath, { wal: true });
            try {
                rw.exec("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT)");
                rw.exec("INSERT INTO items (name) VALUES (?)", ["alpha"]);
                const jm = rw.queryOne("PRAGMA journal_mode");
                a.expect(String(jm.journal_mode).toLowerCase()).toBe("wal");
            } finally {
                rw.close();
            }

            const ro = new SQLite(dbPath.toString(), { readonly: true });
            try {
                a.expect(ro.queryOne("SELECT name FROM items")).toEqual({ name: "alpha" });
                a.expect(() => ro.exec("INSERT INTO items (name) VALUES (?)", ["beta"])).toThrow();
            } finally {
                ro.close();
            }

            const noWalPath = tmpDir.join("ctor_nowal.db");
            const noWal = new SQLite(noWalPath, { wal: false });
            try {
                noWal.exec("CREATE TABLE t (x INTEGER)");
                const jm = noWal.queryOne("PRAGMA journal_mode");
                a.expect(String(jm.journal_mode).toLowerCase()).not.toBe("wal");
            } finally {
                noWal.close();
            }
        });

        t.it("supports bigint option for 64-bit integer columns", (a) => {
            const db = new SQLite(":memory:", { bigint: true });
            try {
                db.exec("CREATE TABLE nums (id INTEGER PRIMARY KEY, v INTEGER)");
                const big = 9007199254740993n;
                const negBig = -9007199254740995n;
                db.exec("INSERT INTO nums (v) VALUES (?)", [big]);
                db.exec("INSERT INTO nums (v) VALUES (?)", [negBig]);
                const rows = db.query("SELECT v FROM nums ORDER BY id");
                a.expect(rows).toEqual([{ v: big }, { v: negBig }]);
            } finally {
                db.close();
            }
        });

        t.it("rejects NUL-byte paths, non-string/non-Path paths, throwing option getters, and hostile arguments", (a) => {
            a.expect(() => new SQLite("bad\0path.db")).toThrow(TypeError);
            verify.rejectsAll(a, (bad) => new SQLite(bad), [null, undefined, 0, NaN, Infinity, -Infinity, {}], TypeError);
            a.expect(() => new SQLite(":memory:", {
                get readonly() { throw new RangeError("boom"); },
            })).toThrow(RangeError);
            verify.hostileArgs(a, (x) => {
                const db = new SQLite(x);
                db.close();
            });
            verify.prototypeIntegrity(a, () => {
                const db = new SQLite(":memory:");
                db.close();
            });
        });
    });

    c.fn("query", (t) => {
        t.it("returns all matching rows, respects maxRows, and collapses duplicate column names to the last", (a) => {
            const db = new SQLite(":memory:");
            try {
                db.exec("CREATE TABLE t (id INTEGER PRIMARY KEY, val TEXT)");
                db.execMany("INSERT INTO t (val) VALUES (?)", [["a"], ["b"], ["c"], ["d"], ["e"]]);

                const all = db.query("SELECT id, val FROM t ORDER BY id");
                a.expect(all).toHaveLength(5);
                a.expect(all[0]).toEqual({ id: 1, val: "a" });
                a.expect(all[4]).toEqual({ id: 5, val: "e" });

                const exactCap = db.query("SELECT id, val FROM t ORDER BY id LIMIT 2", [], { maxRows: 2 });
                a.expect(exactCap).toHaveLength(2);
                a.expect(exactCap).toEqual([{ id: 1, val: "a" }, { id: 2, val: "b" }]);

                a.expect(() => db.query("SELECT id, val FROM t ORDER BY id", [], { maxRows: 2 })).toThrow(RangeError);

                const unlimited = db.query("SELECT id FROM t ORDER BY id", [], { maxRows: 0 });
                a.expect(unlimited).toHaveLength(5);

                const empty = db.query("SELECT id FROM t WHERE id > ?", [999]);
                a.expect(empty).toEqual([]);

                const dup = db.query("SELECT 1 AS x, 2 AS x");
                a.expect(dup).toEqual([{ x: 2 }]);
            } finally {
                db.close();
            }
        });

        t.property(
            "roundtrips bound parameter types (int, real, text, blob, null)",
            { trials: 80, seed: 20260401 },
            [
                gen.int(-2000000000, 2000000000),
                gen.float(-1e6, 1e6),
                gen.utf8({ min: 0, max: 64 }),
                gen.bytes({ min: 0, max: 64 }),
                gen.bool(),
            ],
            (a, iv, fv, sv, bv, isNull) => {
                const db = new SQLite(":memory:");
                try {
                    db.exec("CREATE TABLE rt (i INTEGER, f REAL, s TEXT, b BLOB, n TEXT)");
                    const nv = isNull ? null : "present";
                    db.exec("INSERT INTO rt (i, f, s, b, n) VALUES (?, ?, ?, ?, ?)", [iv, fv, sv, bv, nv]);
                    const row = db.queryOne("SELECT i, f, s, b, n FROM rt");
                    a.expect(row.i).toBe(iv);
                    if (Number.isFinite(fv)) {
                        a.expect(row.f).toBeCloseTo(fv, 1e-9);
                    }
                    a.expect(row.s).toBe(sv);
                    a.expect(row.b).toBeInstanceOf(Uint8Array);
                    a.expect(row.b).toEqual(bv);
                    a.expect(row.n).toBe(nv);
                } finally {
                    db.close();
                }
            },
        );

        t.it("binds BLOB parameters from any non-shared buffer or view and refuses shared memory, detached sources and plain objects", (a) => {
            const db = new SQLite(":memory:");
            try {
                db.exec("CREATE TABLE bl (b BLOB)");
                const stored = (v) => { db.exec("DELETE FROM bl"); db.exec("INSERT INTO bl VALUES (?)", [v]); return Array.from(db.queryOne("SELECT b FROM bl").b); };
                a.expect(stored(new Uint8Array([1, 2, 3]))).toEqual([1, 2, 3]);
                a.expect(stored(new Uint8Array([0, 1, 2, 3, 4, 5]).subarray(2, 5))).toEqual([2, 3, 4]);
                a.expect(stored(new Int16Array([0x0201]))).toEqual([1, 2]);
                a.expect(stored(new DataView(new Uint8Array([9, 8, 7, 6]).buffer, 1, 2))).toEqual([8, 7]);
                a.expect(stored(new Uint8Array([5, 6]).buffer)).toEqual([5, 6]);
                a.expect(stored(new ArrayBuffer(0))).toEqual([]);
                const insertRefused = (v) => { try { db.exec("INSERT INTO bl VALUES (?)", [v]); return false; } catch (e) { return e instanceof TypeError; } };
                a.expect(insertRefused(new SharedArrayBuffer(4))).toBe(true);
                a.expect(insertRefused(new Uint8Array(new SharedArrayBuffer(4)))).toBe(true);
                a.expect(insertRefused({})).toBe(true);
                a.expect(insertRefused(new Proxy(new Uint8Array(2), {}))).toBe(true);
                const det = new ArrayBuffer(4);
                det.transfer();
                a.expect(insertRefused(det)).toBe(true);
                const rab = new ArrayBuffer(8, { maxByteLength: 16 });
                const oob = new Uint8Array(rab, 4);
                rab.resize(2);
                a.expect(insertRefused(oob)).toBe(true);
                let ran = 0;
                a.expect(insertRefused({ valueOf() { ran++; return 1; }, toString() { ran++; return "x"; } })).toBe(true);
                a.expect(ran).toBe(0);
                a.expect(db.queryOne("SELECT count(*) AS n FROM bl").n).toBe(1);
            } finally {
                db.close();
            }
        });

        t.it("supports JSON1 and FTS5 queries", (a) => {
            const db = new SQLite(":memory:");
            try {
                // JSON1 functions
                const jrow = db.queryOne(
                    "SELECT json_extract(?, '$.user.name') AS name, json_array_length(?, '$.tags') AS ntags",
                    ['{"user":{"name":"Ada"},"tags":["sql","c17","fast"]}', '{"user":{"name":"Ada"},"tags":["sql","c17","fast"]}'],
                );
                a.expect(jrow).toEqual({ name: "Ada", ntags: 3 });

                const eachRows = db.query("SELECT value FROM json_each('[10, 20, 30]') ORDER BY key");
                a.expect(eachRows.map((r) => r.value)).toEqual([10, 20, 30]);

                // FTS5 virtual table
                db.exec("CREATE VIRTUAL TABLE docs USING fts5(title, body)");
                db.execMany("INSERT INTO docs (title, body) VALUES (?, ?)", [
                    ["QuickJS Engine", "Tail call threaded bytecode interpreter in C17"],
                    ["SQLite Guide", "Embedded database with FTS5 full text search"],
                    ["HTTP Server", "Non blocking kqueue reactor for fast web apps"],
                ]);
                const hits = db.query(
                    "SELECT title FROM docs WHERE docs MATCH ? ORDER BY rank",
                    ["C17 OR FTS5"],
                );
                a.expect(hits).toHaveLength(2);
                const titles = hits.map((r) => r.title).sort();
                a.expect(titles).toEqual(["QuickJS Engine", "SQLite Guide"]);
            } finally {
                db.close();
            }
        });

        t.it("rejects hostile arguments and invalid SQL", (a) => {
            const db = new SQLite(":memory:");
            try {
                a.expect(() => db.query("SELECT * FROM nonexistent_table")).toThrow();
                a.expect(() => db.query("INVALID SQL SYNTAX")).toThrow();
                verify.hostileArgs(a, (x) => db.query(x));
            } finally {
                db.close();
            }
        });
    });

    c.fn("queryOne", (t) => {
        t.it("returns the first row or null when no rows match", (a) => {
            const db = new SQLite(":memory:");
            try {
                db.exec("CREATE TABLE kv (k TEXT PRIMARY KEY, v INTEGER)");
                db.execMany("INSERT INTO kv (k, v) VALUES (?, ?)", [["a", 1], ["b", 2]]);
                a.expect(db.queryOne("SELECT k, v FROM kv ORDER BY k")).toEqual({ k: "a", v: 1 });
                a.expect(db.queryOne("SELECT k, v FROM kv WHERE k = ?", ["b"])).toEqual({ k: "b", v: 2 });
                a.expect(db.queryOne("SELECT k, v FROM kv WHERE k = ?", ["missing"])).toBeNull();
                verify.hostileArgs(a, (x) => db.queryOne(x));
            } finally {
                db.close();
            }
        });
    });

    c.fn("exec", (t) => {
        t.it("executes DDL and DML and returns rows changed", (a) => {
            const db = new SQLite(":memory:");
            try {
                db.exec("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, active INTEGER)");
                a.expect(db.exec("INSERT INTO users (name, active) VALUES (?, ?)", ["Alice", 1])).toBe(1);
                a.expect(db.exec("INSERT INTO users (name, active) VALUES (?, ?)", ["Bob", 1])).toBe(1);
                a.expect(db.exec("UPDATE users SET active = 0 WHERE active = 1")).toBe(2);
                a.expect(db.exec("DELETE FROM users WHERE name = ?", ["Alice"])).toBe(1);
                a.expect(db.exec("DELETE FROM users WHERE name = ?", ["Nobody"])).toBe(0);
                verify.hostileArgs(a, (x) => db.exec(x));
            } finally {
                db.close();
            }
        });
    });

    c.fn("execMany", (t) => {
        t.it("executes batches inside a savepoint and rolls back completely on error", (a) => {
            const db = new SQLite(":memory:");
            try {
                db.exec("CREATE TABLE uniq (k TEXT PRIMARY KEY, v INTEGER)");
                const changed = db.execMany("INSERT INTO uniq (k, v) VALUES (?, ?)", [
                    ["k1", 10],
                    ["k2", 20],
                    ["k3", 30],
                ]);
                a.expect(changed).toBe(3);
                a.expect(db.execMany("INSERT INTO uniq (k, v) VALUES (?, ?)", [])).toBe(0);

                // Duplicate key on 2nd row must roll back the 1st row too
                a.expect(() => db.execMany("INSERT INTO uniq (k, v) VALUES (?, ?)", [
                    ["k4", 40],
                    ["k1", 99],
                ])).toThrow();
                a.expect(db.queryOne("SELECT v FROM uniq WHERE k = ?", ["k4"])).toBeNull();
                a.expect(db.queryOne("SELECT v FROM uniq WHERE k = ?", ["k1"])).toEqual({ v: 10 });

                verify.hostileArgs(a, (x) => db.execMany(x, []));
                verify.hostileArgs(a, (x) => db.execMany("INSERT INTO uniq (k, v) VALUES (?, ?)", x));
            } finally {
                db.close();
            }
        });
    });

    c.fn("transaction", (t) => {
        t.it("commits on return, rolls back on throw, and supports nested savepoints", (a) => {
            const db = new SQLite(":memory:");
            try {
                db.exec("CREATE TABLE acct (id INTEGER PRIMARY KEY, bal INTEGER)");
                db.exec("INSERT INTO acct (id, bal) VALUES (1, 100), (2, 50)");

                const res = db.transaction(() => {
                    db.exec("UPDATE acct SET bal = bal - 25 WHERE id = 1");
                    db.exec("UPDATE acct SET bal = bal + 25 WHERE id = 2");
                    return "transferred";
                });
                a.expect(res).toBe("transferred");
                a.expect(db.query("SELECT id, bal FROM acct ORDER BY id")).toEqual([
                    { id: 1, bal: 75 },
                    { id: 2, bal: 75 },
                ]);

                // Throw inside transaction must roll back all mutations
                a.expect(() => db.transaction(() => {
                    db.exec("UPDATE acct SET bal = 0 WHERE id = 1");
                    throw new Error("boom");
                })).toThrow("boom");
                a.expect(db.queryOne("SELECT bal FROM acct WHERE id = 1")).toEqual({ bal: 75 });

                // Nested savepoint: inner throws and is caught, outer still commits
                db.transaction(() => {
                    db.exec("UPDATE acct SET bal = 80 WHERE id = 1");
                    try {
                        db.transaction(() => {
                            db.exec("UPDATE acct SET bal = 999 WHERE id = 2");
                            throw new Error("inner fail");
                        });
                    } catch (_) {
                        // inner savepoint rolled back
                    }
                });
                a.expect(db.query("SELECT id, bal FROM acct ORDER BY id")).toEqual([
                    { id: 1, bal: 80 },
                    { id: 2, bal: 75 },
                ]);

                verify.hostileArgs(a, (x) => db.transaction(x));
            } finally {
                db.close();
            }
        });
    });

    c.fn("lastInsertRowId", (t) => {
        t.it("tracks the rowid of the most recent INSERT", (a) => {
            const db = new SQLite(":memory:");
            try {
                db.exec("CREATE TABLE log (id INTEGER PRIMARY KEY AUTOINCREMENT, msg TEXT)");
                db.exec("INSERT INTO log (msg) VALUES (?)", ["first"]);
                a.expect(db.lastInsertRowId).toBe(1);
                db.exec("INSERT INTO log (msg) VALUES (?)", ["second"]);
                a.expect(db.lastInsertRowId).toBe(2);
                db.exec("INSERT INTO log (id, msg) VALUES (42, ?)", ["explicit"]);
                a.expect(db.lastInsertRowId).toBe(42);
            } finally {
                db.close();
            }
        });
    });

    c.fn("version", (t) => {
        t.it("returns the linked libsqlite3 version string", (a) => {
            const db = new SQLite(":memory:");
            try {
                a.expect(db.version).toBeTypeOf("string");
                a.expect(db.version).toMatch(/^\d+\.\d+\.\d+/);
            } finally {
                db.close();
            }
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches an in-memory JS Map across random INSERT/UPDATE/DELETE/SELECT sequences", (a) => {
            const keys = ["k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7"];
            const openDbs = [];
            try {
                verify.stateMachine(a, {
                    trials: 12,
                    steps: 40,
                    seed: 133742,
                    create() {
                        const db = new SQLite(":memory:");
                        db.exec("CREATE TABLE kv (k TEXT PRIMARY KEY, v INTEGER NOT NULL)");
                        openDbs.push(db);
                        return db;
                    },
                    model() {
                        return new Map();
                    },
                    commands: [
                        {
                            name: "insert_or_replace",
                            run(sut, model, rng, assert) {
                                const k = rng.pick(keys);
                                const v = rng.int(-1000, 1000);
                                const ch = sut.exec("INSERT OR REPLACE INTO kv (k, v) VALUES (?, ?)", [k, v]);
                                assert.expect(ch).toBe(1);
                                model.set(k, v);
                            },
                        },
                        {
                            name: "update",
                            run(sut, model, rng, assert) {
                                const k = rng.pick(keys);
                                const v = rng.int(-1000, 1000);
                                const ch = sut.exec("UPDATE kv SET v = ? WHERE k = ?", [v, k]);
                                if (model.has(k)) {
                                    assert.expect(ch).toBe(1);
                                    model.set(k, v);
                                } else {
                                    assert.expect(ch).toBe(0);
                                }
                            },
                        },
                        {
                            name: "delete",
                            run(sut, model, rng, assert) {
                                const k = rng.pick(keys);
                                const ch = sut.exec("DELETE FROM kv WHERE k = ?", [k]);
                                if (model.has(k)) {
                                    assert.expect(ch).toBe(1);
                                    model.delete(k);
                                } else {
                                    assert.expect(ch).toBe(0);
                                }
                            },
                        },
                        {
                            name: "select_one",
                            run(sut, model, rng, assert) {
                                const k = rng.pick(keys);
                                const row = sut.queryOne("SELECT k, v FROM kv WHERE k = ?", [k]);
                                if (model.has(k)) {
                                    assert.expect(row).toEqual({ k, v: model.get(k) });
                                } else {
                                    assert.expect(row).toBeNull();
                                }
                            },
                        },
                        {
                            name: "rolled_back_tx",
                            run(sut, model, rng, assert) {
                                const k = rng.pick(keys);
                                const v = rng.int(-1000, 1000);
                                assert.expect(() => sut.transaction(() => {
                                    sut.exec("INSERT OR REPLACE INTO kv (k, v) VALUES (?, ?)", [k, v]);
                                    throw new Error("abort");
                                })).toThrow("abort");
                            },
                        },
                    ],
                    invariant(sut, model, assert) {
                        const rows = sut.query("SELECT k, v FROM kv ORDER BY k");
                        const expected = Array.from(model.entries())
                            .sort((x, y) => (x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : 0))
                            .map(([k, v]) => ({ k, v }));
                        assert.expect(rows).toEqual(expected);
                    },
                });
            } finally {
                for (const db of openDbs) {
                    if (!db.closed) db.close();
                }
            }
        });
    });

    c.fn("async", (t) => {
        t.it("runs query, queryOne, exec, execMany, and close off-thread in serialized order", async (a) => {
            const db = new SQLite(":memory:");
            try {
                await db.async.exec("CREATE TABLE jobs (id INTEGER PRIMARY KEY, label TEXT, score REAL)");
                const n1 = await db.async.exec("INSERT INTO jobs (label, score) VALUES (?, ?)", ["a", 1.5]);
                a.expect(n1).toBe(1);

                const nMany = await db.async.execMany("INSERT INTO jobs (label, score) VALUES (?, ?)", [
                    ["b", 2.5],
                    ["c", 3.5],
                    ["d", 4.5],
                ]);
                a.expect(nMany).toBe(3);

                const all = await db.async.query("SELECT label, score FROM jobs ORDER BY id");
                a.expect(all).toHaveLength(4);
                a.expect(all[0]).toEqual({ label: "a", score: 1.5 });

                const limited = await db.async.query("SELECT label FROM jobs ORDER BY id LIMIT 2", [], { maxRows: 2 });
                a.expect(limited).toEqual([{ label: "a" }, { label: "b" }]);
                await a.rejects(() => db.async.query("SELECT label FROM jobs ORDER BY id", [], { maxRows: 2 }), RangeError);

                const one = await db.async.queryOne("SELECT label, score FROM jobs WHERE label = ?", ["c"]);
                a.expect(one).toEqual({ label: "c", score: 3.5 });

                const none = await db.async.queryOne("SELECT label FROM jobs WHERE label = ?", ["zzz"]);
                a.expect(none).toBeNull();

                // Serialized ordering: concurrent enqueued writes and read observe prior writes
                const p1 = db.async.exec("UPDATE jobs SET score = 99.0 WHERE label = ?", ["a"]);
                const p2 = db.async.queryOne("SELECT score FROM jobs WHERE label = ?", ["a"]);
                const [ch, row] = await Promise.all([p1, p2]);
                a.expect(ch).toBe(1);
                a.expect(row).toEqual({ score: 99.0 });

                await a.rejects(() => db.async.query("SELECT * FROM no_such_table"));
            } finally {
                await db.async.close();
            }
            a.expect(db.closed).toBe(true);
            await a.rejects(() => db.async.query("SELECT 1"));
        });

        t.it("supports Symbol.asyncDispose as async close alias", async (a) => {
            const db = new SQLite(":memory:");
            await db.async.exec("CREATE TABLE d (x INTEGER)");
            await db[Symbol.asyncDispose]();
            a.expect(db.closed).toBe(true);
        });
    });

    c.fn("close", (t) => {
        t.it("close, dispose, closed, and Symbol.dispose release the handle idempotently", (a) => {
            const db1 = new SQLite(":memory:");
            a.expect(db1.closed).toBe(false);
            db1.close();
            a.expect(db1.closed).toBe(true);
            db1.close(); // idempotent
            a.expect(() => db1.query("SELECT 1")).toThrow();
            a.expect(() => db1.exec("SELECT 1")).toThrow();
            a.expect(() => db1.queryOne("SELECT 1")).toThrow();

            const db2 = new SQLite(":memory:");
            db2.dispose();
            a.expect(db2.closed).toBe(true);

            const db3 = new SQLite(":memory:");
            db3[Symbol.dispose]();
            a.expect(db3.closed).toBe(true);

            let ref = null;
            {
                using db4 = new SQLite(":memory:");
                ref = db4;
                a.expect(db4.closed).toBe(false);
                a.expect(db4.queryOne("SELECT 42 AS n")).toEqual({ n: 42 });
            }
            a.expect(ref.closed).toBe(true);

            verify.prototypeIntegrity(a, () => {
                const db = new SQLite(":memory:");
                db.exec("CREATE TABLE p (x INTEGER)");
                db.exec("INSERT INTO p VALUES (?)", [7]);
                db.query("SELECT x FROM p");
                db.close();
            });
        });
    });
});

m.run();
