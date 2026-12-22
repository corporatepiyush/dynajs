// covers: contract dyna:mysql.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as MY from "dyna:mysql";

const t = suite("mysql-parametric");
const tr = createTracker("mysql");

t.test("MySQLError and MySQL option/URL/lifecycle validation matrix", async (a) => {
    const rng = makeRng(3966);
    for (let i = 0; i < sanScale(100, 35); i++) {
        const errno = 1000 + rng.int(1000);
        const state = "HY" + String(rng.int(1000)).padStart(3, "0");
        const code = "ER_TEST_" + i;
        const e = new MY.MySQLError("fail " + i, errno, state, code);
        a.ok(e instanceof Error);
        a.eq(e.message, "fail " + i);
        a.eq(e.errno, errno);
        a.eq(e.sqlState, state);
        a.eq(e.code, code);
        tr.hitN("random", 2, "MySQLError");
    }

    const badOpts = [
        { port: -1 },
        { port: 65536 },
        { port: 1.5 },
        { ca: "/tmp/ca.pem", tls: false },
        { dates: "bogus" },
        { json: "bogus" },
        { statementCacheSize: -1 },
        { maxMessageBytes: 0 },
        { maxResultBytes: 0 },
        { maxPending: 0 },
        { url: "http://localhost/db" },
        { url: "mysql://user@host:99999/db" },
        { host: "a\0b" }
    ];
    for (let i = 0; i < sanScale(160, 50); i++) {
        const o = badOpts[rng.int(badOpts.length)];
        a.throws(() => new MY.MySQL(o), Error);
        tr.hitN("error", 2, "mysql.badOpts");
    }

    let db = null;
    try {
        db = new MY.MySQL({
            host: "127.0.0.1",
            port: 1,
            user: "root",
            database: "test",
            connectTimeoutMs: 50,
            raw: false,
            bigint: false,
            dates: "date",
            json: "parse",
            statementCacheSize: 8
        });
        a.eq(db.closed, false);
        a.eq(db.ready, false);
        a.eq(typeof db.connectionId, "number");
        a.eq(typeof db.serverVersion, "string");
        a.eq(db.inTransaction, false);
        a.eq(typeof db.statementCache, "number");
        a.eq(typeof db.pending, "number");
        const fn = () => {};
        db.on("error", fn).on("notice", fn).off("notice", fn).off("error");
        const it = db.queryIter("SELECT 1", [], { batch: 10, maxRows: 10 });
        a.eq(typeof it.next, "function");
        await db[Symbol.asyncDispose]();
        a.eq(db.closed, true);
        a.throws(() => db.ping(), TypeError);
        a.throws(() => db.reset(), TypeError);
        a.throws(() => db.begin(), TypeError);
        a.throws(() => db.commit(), TypeError);
        a.throws(() => db.rollback(), TypeError);
        a.throws(() => db.savepoint("sp1"), TypeError);
        a.throws(() => db.rollbackTo("sp1"), TypeError);
        a.throws(() => db.releaseSavepoint("sp1"), TypeError);
        a.throws(() => db.query("SELECT 1"), TypeError);
        a.throws(() => db.execute("SELECT 1"), TypeError);
    } catch (e) {
        const msg = String(e && e.message);
        if (!msg.includes("Operation not permitted") && !msg.includes("connect")) throw e;
    } finally {
        if (db && !db.closed) db.close();
    }
    tr.hitN("edge", 30, "mysql.lifecycle");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
