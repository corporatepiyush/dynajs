// covers: contract dyna:sqlite.SQLite -- bad SQL and parameters, injection through values, use after close, readonly, bigint
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import { SQLite } from "dyna:sqlite";
import * as F from "dyna:file";

const t = suite("sqlite-worst-case-SQLite");

t.test("random SQL text returns or throws an Error and the handle stays usable", (a) => {
    const db = new SQLite(":memory:");
    const list = inputs("sqlite/sql_soup", sanScale(8000, 1500), (rng) => {
        const A = ["SELECT", " ", "1", "*", "FROM", "t", "(", ")", ",", "'", "\"", ";", "?", "--", "/*", "=", "WHERE", "x", "\0", "é", "PRAGMA ", "ATTACH "];
        let sql = "";
        for (let k = rng.int(10); k > 0; k--) sql += rng.pick(A);
        return sql;
    });
    db.exec("CREATE TABLE t(x)");
    for (const sql of list) {
        returnsOrThrowsError(a, () => db.query(sql), JSON.stringify(sql));
    }
    a.eq(db.queryOne("SELECT 1 AS v").v, 1);
    db.close();
});

t.test("bad parameters are refused and nothing is half-written", (a) => {
    const db = new SQLite(":memory:");
    db.exec("CREATE TABLE t(x)");
    for (const p of [[{}], [() => 1], [Symbol("s")], [1n << 64n]]) a.throws(() => db.exec("INSERT INTO t VALUES(?)", p), undefined, String(typeof p[0]));
    a.throws(() => db.execMany("INSERT INTO t VALUES(?)", [[1], [2], [{}]]));
    a.eq(db.queryOne("SELECT count(*) AS c FROM t").c, 0, "savepoint rolled back");
    a.throws(() => db.query("SELECT ?, ?", [1]), undefined, "too few");
    a.throws(() => db.query("SELECT ?", [1, 2]), undefined, "too many");
    returnsOrThrowsError(a, () => db.query("SELECT ?", [throwingCoercer(new Error("m"))]), "coercer");
    db.close();
});

t.test("use after close, readonly writes, bigint option", (a) => {
    const dir = F.makeTempDir("dyna-param-sqlite-"), path = dir + "/a.db";
    const w = new SQLite(path);
    w.exec("CREATE TABLE t(x)");
    w.exec("INSERT INTO t VALUES(9007199254740993)");
    w.close(); w.close();
    a.eq(w.closed, true);
    for (const f of [() => w.query("SELECT 1"), () => w.exec("SELECT 1"), () => w.queryOne("SELECT 1"), () => w.execMany("SELECT ?", [[1]]), () => w.transaction(() => 1)]) a.throws(f);
    const ro = new SQLite(path, { readonly: true });
    a.throws(() => ro.exec("INSERT INTO t VALUES(1)"), undefined, "readonly");
    returnsOrThrowsError(a, () => ro.query("SELECT x FROM t"), "past 2^53 without bigint");
    ro.close();
    const big = new SQLite(path, { bigint: true });
    a.eq(big.queryOne("SELECT x FROM t").x, 9007199254740993n);
    big.close();
    F.removeAll(dir);
});

await t.run();
