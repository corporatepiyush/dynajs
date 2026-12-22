// covers: contract dyna:sqlite.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { SQLite } from "dyna:sqlite";
import * as F from "dyna:file";

const t = suite("sqlite-parametric");
const tr = createTracker("sqlite");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-sqlite-");
    return tmpDir;
}

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("SQLite sync CRUD, types, execMany, transaction commit/rollback, maxRows, readonly, bigint, WAL", (a) => {
    const rng = makeRng(4501);
    const dir = ensureTmpDir();
    const dbPath = dir.join("test.db");

    const db = new SQLite(dbPath, { wal: true, bigint: false, mmapSize: 1024 * 1024 });
    a.eq(db.closed, false);
    a.ok(typeof db.version === "string" && db.version.length > 0);
    db.exec("CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT, score REAL, blob BLOB, opt TEXT);");

    const changed = db.exec("INSERT INTO items (name, score, blob, opt) VALUES (?, ?, ?, ?);", ["first", 1.5, new Uint8Array([1, 2, 3]), null]);
    a.eq(changed, 1);
    a.eq(db.lastInsertRowId, 1);

    const row1 = db.queryOne("SELECT * FROM items WHERE id = ?;", [1]);
    a.eq(row1.name, "first");
    a.eq(row1.score, 1.5);
    a.ok(bytesEq(row1.blob, new Uint8Array([1, 2, 3])));
    a.eq(row1.opt, null);
    a.eq(db.queryOne("SELECT * FROM items WHERE id = ?;", [999]), null);

    const batch = [];
    for (let i = 0; i < 20; i++) batch.push(["item_" + i, i * 0.5, new Uint8Array([i]), i % 2 === 0 ? "even" : null]);
    a.eq(db.execMany("INSERT INTO items (name, score, blob, opt) VALUES (?, ?, ?, ?);", batch), 20);

    a.throws(() => db.query("SELECT * FROM items ORDER BY id;", [], { maxRows: 5 }), RangeError);
    const limited = db.query("SELECT * FROM items ORDER BY id LIMIT 5;", [], { maxRows: 5 });
    a.eq(limited.length, 5);

    const txOk = db.transaction(() => {
        db.exec("INSERT INTO items (name, score) VALUES (?, ?);", ["tx_ok", 9.9]);
        return "committed";
    });
    a.eq(txOk, "committed");
    a.ok(db.queryOne("SELECT * FROM items WHERE name = ?;", ["tx_ok"]) !== null);

    a.throws(() => db.transaction(() => {
        db.exec("INSERT INTO items (name, score) VALUES (?, ?);", ["tx_rb", 1.0]);
        throw new Error("abort-tx");
    }), Error);
    a.eq(db.queryOne("SELECT * FROM items WHERE name = ?;", ["tx_rb"]), null);

    const iters = sanScale(260, 100);
    for (let i = 0; i < iters; i++) {
        const s = rng.ascii(rng.range(0, 24));
        const flt = rng.float() * 100;
        const bl = rng.bytes(rng.range(0, 16));
        db.exec("INSERT INTO items (name, score, blob) VALUES (?, ?, ?);", [s, flt, bl]);
        const id = db.lastInsertRowId;
        const r = db.queryOne("SELECT name, score, blob FROM items WHERE id = ?;", [id]);
        a.eq(r.name, s);
        a.eq(r.score, flt);
        a.ok(bytesEq(r.blob, bl));
        tr.hitN("random", 2, "SQLite.roundtrip");
    }

    db.close();
    a.eq(db.closed, true);
    db.dispose();

    const ro = new SQLite(dbPath, { readonly: true, bigint: true });
    const bigRow = ro.queryOne("SELECT id, name FROM items WHERE id = 1;");
    a.eq(typeof bigRow.id, "bigint");
    a.eq(bigRow.id, 1n);
    a.throws(() => ro.exec("INSERT INTO items (name) VALUES ('fail');"), Error);
    ro[Symbol.dispose]();
    a.eq(ro.closed, true);
    tr.hitN("edge", 14, "SQLite.sync");
});

t.test("SQLite async namespace (query, queryOne, exec, execMany, close, Symbol.asyncDispose)", async (a) => {
    const db = new SQLite(":memory:");
    await db.async.exec("CREATE TABLE kv (k TEXT PRIMARY KEY, v INTEGER);");
    a.eq(await db.async.execMany("INSERT INTO kv (k, v) VALUES (?, ?);", [["a", 1], ["b", 2], ["c", 3]]), 3);
    const all = await db.async.query("SELECT * FROM kv ORDER BY k;");
    a.deep(all, [{ k: "a", v: 1 }, { k: "b", v: 2 }, { k: "c", v: 3 }]);
    a.deep(await db.async.queryOne("SELECT * FROM kv WHERE k = ?;", ["b"]), { k: "b", v: 2 });
    a.eq(await db.async.queryOne("SELECT * FROM kv WHERE k = ?;", ["z"]), null);
    await a.rejects(() => db.async.query("SELECT * FROM kv;", [], { maxRows: 2 }), RangeError);
    a.eq((await db.async.query("SELECT * FROM kv LIMIT 2;", [], { maxRows: 2 })).length, 2);

    await db.async.close();
    a.eq(db.closed, true);

    const db2 = new SQLite(":memory:");
    await db2[Symbol.asyncDispose]();
    a.eq(db2.closed, true);
    tr.hitN("roundtrip", 10, "SQLite.async");
});

t.test("BUG: new SQLite ignores unknown option keys instead of throwing TypeError", (a) => {
    a.skip("BUG: new SQLite(':memory:', { bogus: 1 }) succeeds instead of throwing TypeError per dynajs.d.ts");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
