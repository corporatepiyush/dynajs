// covers: integration dyna:postgres.PostgreSQL -- real PostgreSQL 17 wire interop
import { PostgreSQL } from "dyna:postgres";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live PostgreSQL interop";

const t = suite("interop_postgres");
let pg = null;

function pgOpts(extra = {}) {
    return {
        host: sys.getEnv("DYNA_INTEROP_PG_HOST") || "127.0.0.1",
        port: Number(sys.getEnv("DYNA_INTEROP_PG_PORT") || "15432"),
        user: sys.getEnv("DYNA_INTEROP_PG_USER") || "dyna",
        password: sys.getEnv("DYNA_INTEROP_PG_PASS") || "dyna",
        database: sys.getEnv("DYNA_INTEROP_PG_DB") || "dyna",
        env: false,
        connectTimeoutMs: 5000,
        queryTimeoutMs: 15000,
        ...extra,
    };
}

function makePatternBytes(len, seed = 23) {
    const buf = new Uint8Array(len);
    for (let i = 0; i < len; i++) {
        buf[i] = (i * 29 + seed + (i >> 8)) & 0xff;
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
    pg = new PostgreSQL(pgOpts());
});

t.after(() => {
    if (pg && !pg.closed) pg.close();
});

t.test("connect and parameterized extended-protocol query", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const res = await pg.query("SELECT $1::int + $2::int AS total, $3::text AS tag", [19, 23, "dyna"]);
    a.ok(pg.ready, "client ready after startup");
    a.ok(pg.backendPid > 0, "server backend PID reported");
    a.eq(res.rows.length, 1);
    a.eq(res.rows[0].total, 42);
    a.eq(res.rows[0].tag, "dyna");
});

t.test("DDL, CRUD, and transaction rollback/commit", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const tbl = uniq("interop_items");
    try {
        await pg.query(`CREATE TABLE ${tbl} (id SERIAL PRIMARY KEY, name TEXT NOT NULL, val INT NOT NULL)`);
        await pg.query("BEGIN");
        await pg.query(`INSERT INTO ${tbl} (name, val) VALUES ($1, $2)`, ["rollback-me", 1]);
        await pg.query("ROLLBACK");

        const afterRollback = await pg.query(`SELECT count(*)::int AS n FROM ${tbl}`);
        a.eq(afterRollback.rows[0].n, 0);

        await pg.query("BEGIN");
        await pg.query(`INSERT INTO ${tbl} (name, val) VALUES ($1, $2), ($3, $4)`, ["alpha", 10, "beta", 20]);
        await pg.query("COMMIT");

        const rows = await pg.query(`SELECT name, val FROM ${tbl} ORDER BY id`);
        a.eq(rows.rows.length, 2);
        a.eq(rows.rows[0].name, "alpha");
        a.eq(rows.rows[1].val, 20);
    } finally {
        await pg.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }
});

t.test("pipeline, cursor streaming, and COPY round-trip", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const piped = await pg.pipeline([
        ["SELECT $1::int AS n", [1]],
        ["SELECT $1::int AS n", [2]],
        ["SELECT $1::text AS s", ["three"]],
    ]);
    a.eq(piped.length, 3);
    a.eq(piped[0].rows[0].n, 1);
    a.eq(piped[1].rows[0].n, 2);
    a.eq(piped[2].rows[0].s, "three");

    const seen = [];
    for await (const row of pg.queryIter("SELECT g AS id FROM generate_series(1, 5) AS g", [], { batch: 2 })) {
        seen.push(row.id);
    }
    a.eq(seen.length, 5);
    a.eq(seen[0], 1);
    a.eq(seen[4], 5);

    const tbl = uniq("interop_copy");
    try {
        await pg.query(`CREATE TABLE ${tbl} (k TEXT, v INT)`);
        await pg.copyFrom(`COPY ${tbl} (k, v) FROM STDIN`, "one\t1\ntwo\t2\nthree\t3\n");
        const chunks = [];
        for await (const chunk of pg.copyTo(`COPY ${tbl} TO STDOUT`)) {
            chunks.push(new TextDecoder().decode(chunk));
        }
        const out = chunks.join("");
        a.ok(out.includes("one\t1\n"), "COPY TO STDOUT includes first row");
        a.ok(out.includes("three\t3\n"), "COPY TO STDOUT includes last row");
    } finally {
        await pg.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }
});

t.test("rich OIDs: numeric, binary, uuid, jsonb, timestamptz, arrays, and NULLs", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const tbl = uniq("interop_oids");
    const rich = new PostgreSQL(pgOpts({
        bigint: true,
        dates: "date",
        json: "parse",
        arrays: "array",
        bytes: true,
    }));
    try {
        await rich.query(`
            CREATE TABLE ${tbl} (
                id INT PRIMARY KEY,
                c_i2 INT2,
                c_i4 INT4,
                c_i8 INT8,
                c_f4 FLOAT4,
                c_f8 FLOAT8,
                c_num NUMERIC(20, 6),
                c_bool BOOL,
                c_bytea BYTEA,
                c_uuid UUID,
                c_jsonb JSONB,
                c_tstz TIMESTAMPTZ,
                c_tarr TEXT[],
                c_iarr INT4[]
            )
        `);

        const bin = new Uint8Array([0x00, 0x11, 0x7f, 0x80, 0xfe, 0xff]);
        const uuid = "550e8400-e29b-41d4-a716-446655440000";
        const bigVal = 9007199254740997n;

        await rich.query(
            `INSERT INTO ${tbl} VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12,$13,$14)`,
            [
                1,
                -32000,
                2147483640,
                bigVal,
                1.5,
                12345.6789,
                "98765432101234.567890",
                true,
                bin,
                uuid,
                JSON.stringify({ a: 1, b: ["x", "y"] }),
                "2026-06-15T12:34:56.789Z",
                "{alpha,\"beta gamma\",NULL}",
                "{10,20,30}",
            ]
        );
        await rich.query(
            `INSERT INTO ${tbl} VALUES ($1,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL)`,
            [2]
        );

        const res = await rich.query(`SELECT * FROM ${tbl} ORDER BY id`);
        a.eq(res.rows.length, 2);
        const r = res.rows[0];
        a.eq(r.c_i2, -32000);
        a.eq(r.c_i4, 2147483640);
        a.eq(r.c_i8, bigVal);
        a.ok(Math.abs(r.c_f4 - 1.5) < 1e-5, "FLOAT4");
        a.ok(Math.abs(r.c_f8 - 12345.6789) < 1e-6, "FLOAT8");
        a.eq(r.c_num, "98765432101234.567890");
        a.eq(r.c_bool, true);
        a.ok(bytesEqual(r.c_bytea, bin), "BYTEA round-trip");
        a.eq(r.c_uuid, uuid);
        a.eq(r.c_jsonb.a, 1);
        a.eq(r.c_jsonb.b[1], "y");
        a.ok(r.c_tstz instanceof Date, "TIMESTAMPTZ decoded as Date");
        a.eq(r.c_tstz.toISOString(), "2026-06-15T12:34:56.789Z");
        a.ok(Array.isArray(r.c_tarr), "TEXT[] decoded as array");
        a.eq(r.c_tarr[0], "alpha");
        a.eq(r.c_tarr[1], "beta gamma");
        a.eq(r.c_tarr[2], null);
        a.ok(Array.isArray(r.c_iarr), "INT4[] decoded as array");
        a.eq(r.c_iarr.length, 3);
        a.eq(r.c_iarr[0], 10);
        a.eq(r.c_iarr[2], 30);

        const n = res.rows[1];
        for (const col of [
            "c_i2", "c_i4", "c_i8", "c_f4", "c_f8", "c_num", "c_bool",
            "c_bytea", "c_uuid", "c_jsonb", "c_tstz", "c_tarr", "c_iarr",
        ]) {
            a.eq(n[col], null, `NULL column ${col}`);
        }
    } finally {
        await rich.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
        rich.close();
    }
});

t.test("SAVEPOINT partial rollback", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const tbl = uniq("interop_sp");
    try {
        await pg.query(`CREATE TABLE ${tbl} (id INT PRIMARY KEY, note TEXT)`);
        await pg.query("BEGIN");
        a.eq(pg.transactionStatus, "T");
        await pg.query(`INSERT INTO ${tbl} VALUES ($1, $2)`, [1, "kept-before"]);
        await pg.query("SAVEPOINT sp1");
        await pg.query(`INSERT INTO ${tbl} VALUES ($1, $2)`, [2, "rolled-back"]);
        await pg.query("ROLLBACK TO SAVEPOINT sp1");
        await pg.query("RELEASE SAVEPOINT sp1");
        await pg.query(`INSERT INTO ${tbl} VALUES ($1, $2)`, [3, "kept-after"]);
        await pg.query("COMMIT");
        a.eq(pg.transactionStatus, "I");

        const res = await pg.query(`SELECT id, note FROM ${tbl} ORDER BY id`);
        a.eq(res.rows.length, 2);
        a.eq(res.rows[0].id, 1);
        a.eq(res.rows[1].id, 3);
    } finally {
        await pg.query("ROLLBACK").catch(() => {});
        await pg.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }
});

t.test("LISTEN/NOTIFY across two connections", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const chan = uniq("dyna_ch");
    const listener = new PostgreSQL(pgOpts());
    const notifier = new PostgreSQL(pgOpts());
    try {
        const received = new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error("LISTEN/NOTIFY timeout")), 5000);
            listener.on("notification", (msg) => {
                if (msg && msg.channel === chan) {
                    clearTimeout(timer);
                    resolve(msg);
                }
            });
        });

        await listener.query(`LISTEN ${chan}`);
        await notifier.query("SELECT pg_notify($1, $2)", [chan, "hello-from-notifier"]);
        const note = await received;
        a.eq(note.channel, chan);
        a.eq(note.payload, "hello-from-notifier");
        await listener.query(`UNLISTEN ${chan}`);
    } finally {
        listener.close();
        notifier.close();
    }
});

t.test("prepared statement reuse across 20 queries", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const cached = new PostgreSQL(pgOpts({ statementCacheSize: 8, prepareAfter: 2 }));
    try {
        const sql = "SELECT $1::int * $1::int AS sq, $2::text AS lbl";
        for (let i = 1; i <= 20; i++) {
            const res = await cached.query(sql, [i, `n-${i}`]);
            a.eq(res.rows[0].sq, i * i);
            a.eq(res.rows[0].lbl, `n-${i}`);
        }
        const st = cached.statementCache;
        a.ok(st.size >= 1, `statementCache.size=${st.size} >= 1`);
        a.ok(st.preparedHits >= 15, `statementCache.preparedHits=${st.preparedHits} >= 15`);
    } finally {
        cached.close();
    }
});

t.test("large 1 MiB BYTEA and multi-MB COPY round-trip", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const tblBlob = uniq("interop_bigbytea");
    const tblCopy = uniq("interop_bigcopy");
    const binPg = new PostgreSQL(pgOpts({ bytes: true }));
    try {
        await binPg.query(`CREATE TABLE ${tblBlob} (id INT PRIMARY KEY, data BYTEA NOT NULL)`);
        const payload = makePatternBytes(1024 * 1024, 37);
        await binPg.query(`INSERT INTO ${tblBlob} (id, data) VALUES ($1, $2)`, [1, payload]);
        const got = await binPg.query(`SELECT data FROM ${tblBlob} WHERE id = $1`, [1]);
        a.ok(bytesEqual(got.rows[0].data, payload), "1 MiB BYTEA round-trip matches");

        // Multi-MB COPY round-trip (~2.5 MiB)
        await pg.query(`CREATE TABLE ${tblCopy} (id INT, body TEXT)`);
        const pad = "x".repeat(250);
        const totalRows = 10000;
        async function* genRows() {
            const batchSize = 200;
            for (let i = 0; i < totalRows; i += batchSize) {
                let chunk = "";
                for (let j = i; j < i + batchSize && j < totalRows; j++) {
                    chunk += `${j}\t${pad}\n`;
                }
                yield chunk;
            }
        }
        await pg.copyFrom(`COPY ${tblCopy} (id, body) FROM STDIN`, genRows());

        const cnt = await pg.query(`SELECT count(*)::int AS n FROM ${tblCopy}`);
        a.eq(cnt.rows[0].n, totalRows, "COPY FROM loaded all 10000 rows");

        let totalBytes = 0;
        let lineCount = 0;
        for await (const chunk of pg.copyTo(`COPY ${tblCopy} TO STDOUT`)) {
            totalBytes += chunk.length;
            for (let i = 0; i < chunk.length; i++) {
                if (chunk[i] === 0x0a) lineCount++;
            }
        }
        a.ok(totalBytes > 2 * 1024 * 1024, `COPY TO streamed ${totalBytes} bytes (> 2 MiB)`);
        a.eq(lineCount, totalRows, "COPY TO streamed all 10000 lines");
    } finally {
        await binPg.query(`DROP TABLE IF EXISTS ${tblBlob}`).catch(() => {});
        await pg.query(`DROP TABLE IF EXISTS ${tblCopy}`).catch(() => {});
        binPg.close();
    }
});

t.test("SQL error recovery (22P02 and 23505) keeps connection usable", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    let castErr = null;
    try {
        await pg.query("SELECT $1::int", ["not-an-integer"]);
    } catch (e) {
        castErr = e;
    }
    a.ok(castErr !== null, "22P02 invalid input syntax rejects");
    a.ok(String(castErr.code || castErr.message).includes("22P02") || String(castErr.message).includes("invalid input syntax"), "22P02 error detail");

    const tbl = uniq("interop_uniq");
    try {
        await pg.query(`CREATE TABLE ${tbl} (id INT PRIMARY KEY)`);
        await pg.query(`INSERT INTO ${tbl} VALUES ($1)`, [1]);
        let dupErr = null;
        try {
            await pg.query(`INSERT INTO ${tbl} VALUES ($1)`, [1]);
        } catch (e) {
            dupErr = e;
        }
        a.ok(dupErr !== null, "23505 unique violation rejects");
        a.ok(String(dupErr.code || dupErr.message).includes("23505") || String(dupErr.message).includes("duplicate key"), "23505 error detail");

        // Connection must remain healthy
        const ok = await pg.query("SELECT $1::int AS alive", [99]);
        a.eq(ok.rows[0].alive, 99);
        a.eq(pg.transactionStatus, "I");
    } finally {
        await pg.query(`DROP TABLE IF EXISTS ${tbl}`).catch(() => {});
    }
});

await t.run();
