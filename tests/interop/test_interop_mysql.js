// covers: integration dyna:mysql.MySQL -- real MySQL 9 wire interop
import { MySQL, MySQLError } from "dyna:mysql";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live MySQL interop";

const t = suite("interop_mysql");
let db = null;

function mysqlOpts(extra = {}) {
    return {
        host: sys.getEnv("DYNA_INTEROP_MYSQL_HOST") || "127.0.0.1",
        port: Number(sys.getEnv("DYNA_INTEROP_MYSQL_PORT") || "13306"),
        user: sys.getEnv("DYNA_INTEROP_MYSQL_USER") || "dyna",
        password: sys.getEnv("DYNA_INTEROP_MYSQL_PASS") || "dyna",
        database: sys.getEnv("DYNA_INTEROP_MYSQL_DB") || "dyna",
        tls: true,
        insecure: true,
        connectTimeoutMs: 10000,
        queryTimeoutMs: 15000,
        ...extra,
    };
}

function makePatternBytes(len, seed = 17) {
    const buf = new Uint8Array(len);
    for (let i = 0; i < len; i++) {
        buf[i] = (i * 31 + seed + (i >> 8)) & 0xff;
    }
    return buf;
}

function bytesEqual(a, b) {
    if (!(a instanceof Uint8Array) || !(b instanceof Uint8Array)) return false;
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
        if (a[i] !== b[i]) return false;
    }
    return true;
}

function uniq(prefix) {
    return `${prefix}_${sys.pid()}_${Math.floor(Math.random() * 1e6)}`;
}

t.before(async () => {
    if (!LIVE) return;
    db = new MySQL(mysqlOpts());
});

t.after(() => {
    if (db && !db.closed) db.close();
});

t.test("connect with TLS + caching_sha2_password and run text + binary queries", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const r1 = await db.query("SELECT 19 + 23 AS total, 'dyna' AS tag");
    a.ok(db.ready, "client ready");
    a.ok(db.connectionId > 0, "connectionId populated");
    a.ok(typeof db.serverVersion === "string" && db.serverVersion.length > 0, "serverVersion populated");
    a.eq(r1.rows.length, 1);
    a.eq(Number(r1.rows[0].total), 42);
    a.eq(r1.rows[0].tag, "dyna");

    const r2 = await db.execute("SELECT ? + ? AS total, ? AS tag", [100, 23, "mysql9"]);
    a.eq(r2.rows.length, 1);
    a.eq(Number(r2.rows[0].total), 123);
    a.eq(r2.rows[0].tag, "mysql9");

    await db.ping();
});

t.test("DDL, CRUD, JSON/BLOB types, and transaction + savepoint rollback/commit", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const tbl = uniq("interop_mysql");
    try {
        await db.query(`CREATE TABLE ${tbl} (id INT AUTO_INCREMENT PRIMARY KEY, name VARCHAR(64) NOT NULL, val INT NOT NULL, meta JSON)`);
        await db.begin();
        a.ok(db.inTransaction, "inTransaction true after begin");
        await db.execute(`INSERT INTO ${tbl} (name, val, meta) VALUES (?, ?, ?)`, ["rollback-me", 1, '{"ok":false}']);
        await db.rollback();

        const afterRollback = await db.query(`SELECT COUNT(*) AS n FROM ${tbl}`);
        a.eq(Number(afterRollback.rows[0].n), 0);

        await db.begin();
        const ins1 = await db.execute(`INSERT INTO ${tbl} (name, val, meta) VALUES (?, ?, ?)`, ["alpha", 10, '{"k":1}']);
        a.ok(Number(ins1.insertId) >= 1, "insertId populated");
        await db.savepoint("sp1");
        await db.execute(`INSERT INTO ${tbl} (name, val, meta) VALUES (?, ?, ?)`, ["discard-me", 99, '{"k":99}']);
        await db.rollbackTo("sp1");
        await db.releaseSavepoint("sp1");
        await db.execute(`INSERT INTO ${tbl} (name, val, meta) VALUES (?, ?, ?)`, ["beta", 20, '{"k":2}']);
        await db.commit();

        const rows = await db.execute(`SELECT name, val, meta FROM ${tbl} ORDER BY id`);
        a.eq(rows.rows.length, 2);
        a.eq(rows.rows[0].name, "alpha");
        a.eq(rows.rows[0].val, 10);
        a.eq(rows.rows[0].meta.k, 1);
        a.eq(rows.rows[1].name, "beta");
        a.eq(rows.rows[1].val, 20);
    } finally {
        await db.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }
});

t.test("all SQL types in text (query) and binary (execute) protocols including NULLs", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const tbl = uniq("interop_types");
    const bigClient = new MySQL(mysqlOpts({ bigint: true }));
    try {
        await db.query(`
            CREATE TABLE ${tbl} (
                id INT PRIMARY KEY,
                c_tiny TINYINT,
                c_small SMALLINT,
                c_int INT,
                c_big BIGINT,
                c_ubig BIGINT UNSIGNED,
                c_flt FLOAT,
                c_dbl DOUBLE,
                c_dec DECIMAL(18, 6),
                c_var VARCHAR(128),
                c_bin VARBINARY(64),
                c_blob BLOB,
                c_json JSON,
                c_date DATE,
                c_time TIME,
                c_dt DATETIME,
                c_ts TIMESTAMP NULL
            )
        `);

        const binSample = new Uint8Array([0x00, 0x01, 0x7f, 0x80, 0xfe, 0xff]);
        const blobSample = makePatternBytes(257, 9);
        const bigSigned = 9007199254740995n; // > 2^53
        const bigUnsigned = 18446744073709551610n; // near UINT64_MAX

        await db.execute(
            `INSERT INTO ${tbl} VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
            [
                1,
                -42,
                -12345,
                123456789,
                bigSigned,
                bigUnsigned,
                3.25,
                123456.789012,
                "123456789012.345678",
                "hello-mysql-utf8-λ",
                binSample,
                blobSample,
                JSON.stringify({ nested: [1, true, "ok"] }),
                "2026-06-15",
                "12:34:56",
                "2026-06-15 12:34:56",
                "2026-06-15 12:34:56",
            ]
        );
        await db.execute(
            `INSERT INTO ${tbl} VALUES (?, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL)`,
            [2]
        );

        const checkPopulated = (row, mode, expectBigInt) => {
            a.eq(row.c_tiny, -42, `${mode}: TINYINT`);
            a.eq(row.c_small, -12345, `${mode}: SMALLINT`);
            a.eq(row.c_int, 123456789, `${mode}: INT`);
            if (expectBigInt) {
                a.eq(row.c_big, bigSigned, `${mode}: BIGINT > 2^53`);
                a.eq(row.c_ubig, bigUnsigned, `${mode}: BIGINT UNSIGNED > 2^53`);
            } else {
                a.eq(BigInt(row.c_big), bigSigned, `${mode}: BIGINT > 2^53 auto-BigInt`);
                a.eq(BigInt(row.c_ubig), bigUnsigned, `${mode}: BIGINT UNSIGNED auto-BigInt`);
            }
            a.ok(Math.abs(Number(row.c_flt) - 3.25) < 1e-4, `${mode}: FLOAT`);
            a.ok(Math.abs(Number(row.c_dbl) - 123456.789012) < 1e-6, `${mode}: DOUBLE`);
            a.eq(String(row.c_dec), "123456789012.345678", `${mode}: DECIMAL(18,6)`);
            a.eq(row.c_var, "hello-mysql-utf8-λ", `${mode}: VARCHAR`);
            a.ok(bytesEqual(row.c_bin, binSample), `${mode}: VARBINARY`);
            a.ok(bytesEqual(row.c_blob, blobSample), `${mode}: BLOB`);
            a.eq(row.c_json.nested[0], 1, `${mode}: JSON[0]`);
            a.eq(row.c_json.nested[2], "ok", `${mode}: JSON[2]`);
            a.ok(String(row.c_date).startsWith("2026-06-15"), `${mode}: DATE`);
            a.ok(String(row.c_time).startsWith("12:34:56"), `${mode}: TIME`);
            a.ok(String(row.c_dt).startsWith("2026-06-15") && String(row.c_dt).includes("12:34:56"), `${mode}: DATETIME`);
            a.ok(String(row.c_ts).startsWith("2026-06-15") && String(row.c_ts).includes("12:34:56"), `${mode}: TIMESTAMP`);
        };

        const checkNulls = (row, mode) => {
            for (const col of [
                "c_tiny", "c_small", "c_int", "c_big", "c_ubig",
                "c_flt", "c_dbl", "c_dec", "c_var", "c_bin",
                "c_blob", "c_json", "c_date", "c_time", "c_dt", "c_ts",
            ]) {
                a.eq(row[col], null, `${mode}: ${col} is null`);
            }
        };

        const textRes = await db.query(`SELECT * FROM ${tbl} ORDER BY id`);
        a.eq(textRes.rows.length, 2);
        checkPopulated(textRes.rows[0], "text", false);
        checkNulls(textRes.rows[1], "text");

        const binRes = await db.execute(`SELECT * FROM ${tbl} ORDER BY id`);
        a.eq(binRes.rows.length, 2);
        checkPopulated(binRes.rows[0], "binary", false);
        checkNulls(binRes.rows[1], "binary");

        const bigText = await bigClient.query(`SELECT c_big, c_ubig FROM ${tbl} WHERE id = 1`);
        a.eq(typeof bigText.rows[0].c_big, "bigint", "bigint:true text returns bigint");
        a.eq(bigText.rows[0].c_big, bigSigned);
        a.eq(bigText.rows[0].c_ubig, bigUnsigned);

        const bigBin = await bigClient.execute(`SELECT c_big, c_ubig FROM ${tbl} WHERE id = ?`, [1]);
        a.eq(typeof bigBin.rows[0].c_big, "bigint", "bigint:true binary returns bigint");
        a.eq(bigBin.rows[0].c_big, bigSigned);
        a.eq(bigBin.rows[0].c_ubig, bigUnsigned);
    } finally {
        bigClient.close();
        await db.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }
});

t.test("client decode options: raw, bigint, dates, json", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const cRaw = new MySQL(mysqlOpts({ raw: true, bigint: true }));
    const cDateJsonStr = new MySQL(mysqlOpts({ dates: "date", json: "string" }));
    const cDateStrJsonParse = new MySQL(mysqlOpts({ dates: "string", json: "parse" }));
    try {
        const rRaw = await cRaw.execute("SELECT CAST(7 AS SIGNED) AS n, 'hi' AS s");
        a.ok(Array.isArray(rRaw.rows[0]), "raw:true returns array rows");
        a.eq(rRaw.rows[0][0], 7n, "bigint:true returns bigint even for small LONGLONG");
        a.eq(rRaw.rows[0][1], "hi");

        const sql = "SELECT CAST('2026-07-04 08:09:10' AS DATETIME) AS dt, CAST('{\"a\":1}' AS JSON) AS j";
        const r1 = await cDateJsonStr.execute(sql);
        a.ok(r1.rows[0].dt instanceof Date, 'dates:"date" returns Date');
        a.eq(r1.rows[0].dt.getUTCFullYear(), 2026);
        a.eq(r1.rows[0].dt.getUTCMonth(), 6);
        a.eq(r1.rows[0].dt.getUTCDate(), 4);
        a.eq(typeof r1.rows[0].j, "string", 'json:"string" returns string');
        a.eq(JSON.parse(r1.rows[0].j).a, 1);

        const r2 = await cDateStrJsonParse.execute(sql);
        a.eq(typeof r2.rows[0].dt, "string", 'dates:"string" returns string');
        a.ok(r2.rows[0].dt.startsWith("2026-07-04"), "ISO date string");
        a.eq(typeof r2.rows[0].j, "object", 'json:"parse" returns parsed object');
        a.eq(r2.rows[0].j.a, 1);
    } finally {
        cRaw.close();
        cDateJsonStr.close();
        cDateStrJsonParse.close();
    }
});

t.test("prepared statement LRU cache reuse and eviction", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const lru = new MySQL(mysqlOpts({ statementCacheSize: 2 }));
    try {
        const queries = [
            "SELECT ? + 1 AS v",
            "SELECT ? + 2 AS v",
            "SELECT ? + 3 AS v",
            "SELECT ? + 4 AS v",
            "SELECT ? + 5 AS v",
        ];
        for (let round = 0; round < 3; round++) {
            for (let i = 0; i < queries.length; i++) {
                const res = await lru.execute(queries[i], [round * 10]);
                a.eq(Number(res.rows[0].v), round * 10 + i + 1);
                a.ok(lru.statementCache <= 2, `cache size ${lru.statementCache} <= 2`);
            }
        }
        a.eq(lru.statementCache, 2, "cache settled at capacity 2");
        await lru.reset();
        a.eq(lru.statementCache, 0, "reset() clears statement cache");
    } finally {
        lru.close();
    }
});

t.test("large binary payloads: 256 KiB and 2 MiB LONGBLOB round-trip", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const tbl = uniq("interop_blob");
    try {
        await db.query(`CREATE TABLE ${tbl} (id INT PRIMARY KEY, data LONGBLOB NOT NULL)`);
        const p256k = makePatternBytes(256 * 1024, 3);
        const p2m = makePatternBytes(2 * 1024 * 1024, 11);

        await db.execute(`INSERT INTO ${tbl} (id, data) VALUES (?, ?)`, [1, p256k]);
        await db.execute(`INSERT INTO ${tbl} (id, data) VALUES (?, ?)`, [2, p2m]);

        const r1 = await db.execute(`SELECT data FROM ${tbl} WHERE id = ?`, [1]);
        a.ok(bytesEqual(r1.rows[0].data, p256k), "256 KiB LONGBLOB round-trip matches");

        const r2 = await db.execute(`SELECT data FROM ${tbl} WHERE id = ?`, [2]);
        a.ok(bytesEqual(r2.rows[0].data, p2m), "2 MiB LONGBLOB round-trip matches");
    } finally {
        await db.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }
});

t.test("concurrent queued queries and queryIter streaming 200 rows (batch: 17)", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const jobs = [];
    for (let i = 0; i < 20; i++) {
        if (i % 2 === 0) {
            jobs.push(db.query(`SELECT ${i} * 3 AS v`));
        } else {
            jobs.push(db.execute("SELECT ? * 3 AS v", [i]));
        }
    }
    const results = await Promise.all(jobs);
    a.eq(results.length, 20);
    for (let i = 0; i < 20; i++) {
        a.eq(Number(results[i].rows[0].v), i * 3, `concurrent query ${i}`);
    }

    const tbl = uniq("interop_iter200");
    try {
        await db.query(`CREATE TABLE ${tbl} (id INT PRIMARY KEY, label VARCHAR(32))`);
        const placeholders = [];
        const vals = [];
        for (let i = 1; i <= 200; i++) {
            placeholders.push("(?, ?)");
            vals.push(i, `row-${i}`);
        }
        await db.execute(`INSERT INTO ${tbl} (id, label) VALUES ${placeholders.join(",")}`, vals);

        const seen = [];
        for await (const row of db.queryIter(`SELECT id, label FROM ${tbl} ORDER BY id`, [], { batch: 17 })) {
            seen.push(row);
        }
        a.eq(seen.length, 200);
        a.eq(seen[0].id, 1);
        a.eq(seen[0].label, "row-1");
        a.eq(seen[199].id, 200);
        a.eq(seen[199].label, "row-200");

        // Early break must close cursor and keep connection usable
        const partial = [];
        for await (const row of db.queryIter(`SELECT id FROM ${tbl} ORDER BY id`, [], { batch: 17 })) {
            partial.push(row.id);
            if (partial.length === 25) break;
        }
        a.eq(partial.length, 25);
        const after = await db.query("SELECT 77 AS ok");
        a.eq(Number(after.rows[0].ok), 77);
    } finally {
        await db.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }
});

t.test("error recovery: syntax error, duplicate key, bad auth, connection stays healthy", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    let syntaxErr = null;
    try {
        await db.query("SELECT FROM WHERE ???");
    } catch (e) {
        syntaxErr = e;
    }
    a.ok(syntaxErr !== null, "syntax error rejects");
    a.ok(syntaxErr instanceof MySQLError || syntaxErr instanceof Error, "syntax error is Error");

    const tbl = uniq("interop_dup");
    try {
        await db.query(`CREATE TABLE ${tbl} (id INT PRIMARY KEY)`);
        await db.execute(`INSERT INTO ${tbl} (id) VALUES (?)`, [1]);
        let dupErr = null;
        try {
            await db.execute(`INSERT INTO ${tbl} (id) VALUES (?)`, [1]);
        } catch (e) {
            dupErr = e;
        }
        a.ok(dupErr !== null, "duplicate key rejects");
        a.eq(dupErr.errno, 1062, "duplicate key errno is 1062");
        a.eq(dupErr.sqlState, "23000", "duplicate key sqlState is 23000");

        // Verify main connection is still healthy after SQL errors
        await db.ping();
        const check = await db.execute("SELECT ? AS alive", ["yes"]);
        a.eq(check.rows[0].alive, "yes");
    } finally {
        await db.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }

    // Bad auth credentials on a separate client
    const bad = new MySQL(mysqlOpts({ password: "definitely-wrong-password" }));
    try {
        let authErr = null;
        try {
            await bad.query("SELECT 1");
        } catch (e) {
            authErr = e;
        }
        a.ok(authErr !== null, "bad auth credentials reject");
    } finally {
        bad.close();
    }
});

await t.run();
