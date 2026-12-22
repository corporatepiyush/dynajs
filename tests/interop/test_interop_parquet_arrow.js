// covers: integration dyna:parquet.readParquet -- real DuckDB bidirectional Parquet + Arrow IPC interop
import {
    ParquetReader,
    readParquet,
    readParquetMetadata,
    writeParquet,
} from "dyna:parquet";
import {
    ArrowType,
    fromColumns,
    readIPC,
    readStream,
    writeIPC,
    writeStream,
} from "dyna:arrow";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 for live DuckDB Parquet/Arrow interop";
const DUCKDB = sys.which("duckdb") || (file.exists("/opt/homebrew/bin/duckdb") ? "/opt/homebrew/bin/duckdb" : null);

function makeBitmap(bits) {
    const out = new Uint8Array(Math.ceil(bits.length / 8));
    for (let i = 0; i < bits.length; i++) {
        if (bits[i]) out[i >> 3] |= 1 << (i & 7);
    }
    return out;
}

function getBit(bitmap, i) {
    return (bitmap[i >> 3] >> (i & 7)) & 1;
}

function bytesEqual(a, b) {
    if (!(a instanceof Uint8Array) || !(b instanceof Uint8Array)) return false;
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
        if (a[i] !== b[i]) return false;
    }
    return true;
}

function runDuckDB(args, timeoutMs = 30000) {
    return sys.exec(DUCKDB, args, { encoding: "utf8", timeoutMs });
}

const t = suite("interop_parquet_arrow");
let tmpDir = null;

t.before(() => {
    if (!LIVE || !DUCKDB) return;
    tmpDir = file.makeTempDir("dyna-interop-parquet-");
});

t.after(() => {
    if (tmpDir) {
        file.removeAll(tmpDir);
        tmpDir = null;
    }
});

t.test("Scale & multi-row-group: DynaJS writeParquet (50k rows, 5 RGs) -> DuckDB aggregates", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DUCKDB) a.skip("duckdb binary not found on PATH");

    const N = 50000;
    const id = new Int32Array(N);
    const val = new BigInt64Array(N);
    const score = new Float64Array(N);
    const cat = new Array(N);
    const valBits = new Uint8Array(N);
    const scoreBits = new Uint8Array(N);
    const cats = ["north", "south", "east", "west"];

    let expectedValCount = 0;
    let expectedValSum = 0n;
    let expectedValMin = null;
    let expectedValMax = null;
    let expectedScoreCount = 0;
    let expectedScoreSum = 0;
    let expectedCatCount = 0;

    for (let i = 0; i < N; i++) {
        id[i] = i;
        if (i % 7 === 0) {
            valBits[i] = 0;
            val[i] = 0n;
        } else {
            valBits[i] = 1;
            const v = BigInt(i) * 1000003n - 25000000000n;
            val[i] = v;
            expectedValCount++;
            expectedValSum += v;
            if (expectedValMin === null || v < expectedValMin) expectedValMin = v;
            if (expectedValMax === null || v > expectedValMax) expectedValMax = v;
        }
        if (i % 11 === 0) {
            scoreBits[i] = 0;
            score[i] = 0;
        } else {
            scoreBits[i] = 1;
            const s = (i % 1000) * 0.25 - 125.0;
            score[i] = s;
            expectedScoreCount++;
            expectedScoreSum += s;
        }
        if (i % 13 === 0) {
            cat[i] = null;
        } else {
            cat[i] = cats[i & 3];
            expectedCatCount++;
        }
    }

    const pqPath = tmpDir.join("dyna_50k_5rg.parquet").toString();
    const bytes = await writeParquet(
        { id, val, score, cat },
        {
            nulls: {
                val: makeBitmap(valBits),
                score: makeBitmap(scoreBits),
            },
            compression: "zstd",
            rowGroupSize: 10000,
            dictionary: true,
        },
    );
    file.writeFile(pqPath, bytes);

    const meta = readParquetMetadata(bytes);
    a.eq(meta.numRows, N, "DynaJS metadata numRows");
    a.eq(meta.numRowGroups, 5, "DynaJS metadata numRowGroups");

    const q = runDuckDB([
        "-json",
        "-c",
        `SELECT ` +
            `COUNT(*)::INT AS n, ` +
            `MIN(id)::INT AS min_id, ` +
            `MAX(id)::INT AS max_id, ` +
            `COUNT(val)::INT AS n_val, ` +
            `(COUNT(*) - COUNT(val))::INT AS null_val, ` +
            `SUM(val)::VARCHAR AS sum_val, ` +
            `MIN(val)::VARCHAR AS min_val, ` +
            `MAX(val)::VARCHAR AS max_val, ` +
            `COUNT(score)::INT AS n_score, ` +
            `SUM(score) AS sum_score, ` +
            `COUNT(cat)::INT AS n_cat ` +
            `FROM read_parquet('${pqPath}')`,
    ]);
    a.eq(q.code, 0, `duckdb 50k aggregate failed: ${q.stderr}`);
    const agg = JSON.parse(q.stdout)[0];
    a.eq(agg.n, N, "COUNT(*)");
    a.eq(agg.min_id, 0, "MIN(id)");
    a.eq(agg.max_id, N - 1, "MAX(id)");
    a.eq(agg.n_val, expectedValCount, "COUNT(val)");
    a.eq(agg.null_val, N - expectedValCount, "NULL count(val)");
    a.eq(agg.sum_val, expectedValSum.toString(), "SUM(val)");
    a.eq(agg.min_val, expectedValMin.toString(), "MIN(val)");
    a.eq(agg.max_val, expectedValMax.toString(), "MAX(val)");
    a.eq(agg.n_score, expectedScoreCount, "COUNT(score)");
    a.ok(Math.abs(agg.sum_score - expectedScoreSum) < 1e-6, `SUM(score) got=${agg.sum_score} exp=${expectedScoreSum}`);
    a.eq(agg.n_cat, expectedCatCount, "COUNT(cat)");

    const qRg = runDuckDB([
        "-json",
        "-c",
        `SELECT COUNT(DISTINCT row_group_id)::INT AS rgs FROM parquet_metadata('${pqPath}')`,
    ]);
    a.eq(qRg.code, 0, `duckdb parquet_metadata failed: ${qRg.stderr}`);
    a.eq(JSON.parse(qRg.stdout)[0].rgs, 5, "DuckDB sees 5 row groups");
});

t.test("Scale & multi-row-group: DuckDB COPY (50k rows, 5 RGs, dict + high-card strings) -> DynaJS readParquet", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DUCKDB) a.skip("duckdb binary not found on PATH");

    const N = 50000;
    const pqPath = tmpDir.join("duckdb_50k_5rg.parquet").toString();
    const sql =
        `COPY (` +
        `SELECT ` +
        `i::INT AS id, ` +
        `CASE WHEN i % 5 = 0 THEN NULL ELSE (i::BIGINT * 999983 - 10000000000) END AS big, ` +
        `CASE WHEN i % 9 = 0 THEN NULL ELSE ((i % 200) * 0.5 - 50.0)::DOUBLE END AS dbl, ` +
        `CASE WHEN i % 17 = 0 THEN NULL ELSE (['alpha','beta','gamma','delta'])[1 + (i % 4)] END AS dict_str, ` +
        `'row_' || i::VARCHAR || '_tail' AS hi_str, ` +
        `CASE WHEN i % 19 = 0 THEN NULL ELSE (i % 2 = 0) END AS flag ` +
        `FROM range(0, ${N}) t(i)` +
        `) TO '${pqPath}' (FORMAT PARQUET, COMPRESSION 'ZSTD', ROW_GROUP_SIZE 10000)`;

    const res = runDuckDB(["-c", sql]);
    a.eq(res.code, 0, `duckdb 50k COPY failed: ${res.stderr}`);

    const bytes = file.readBytes(pqPath);
    const meta = readParquetMetadata(bytes);
    a.eq(meta.numRows, N, "meta.numRows");
    a.eq(meta.numRowGroups, 5, "meta.numRowGroups");

    const tbl = await readParquet(bytes);
    a.eq(tbl.numRows, N, "tbl.numRows");
    a.eq(tbl.numCols, 6, "tbl.numCols");

    const { id, big, dbl, dict_str, hi_str, flag } = tbl.columns;
    const bigNulls = tbl.nulls.big;
    const dblNulls = tbl.nulls.dbl;

    const dictChoices = ["alpha", "beta", "gamma", "delta"];
    let bigSum = 0n;
    let bigNonNull = 0;
    let expectedBigSum = 0n;
    let expectedBigNonNull = 0;
    let dblSum = 0;
    let expectedDblSum = 0;

    for (let i = 0; i < N; i++) {
        if (id[i] !== i) a.eq(id[i], i, `id[${i}]`);

        const bigValid = bigNulls ? getBit(bigNulls, i) === 1 : true;
        if (i % 5 === 0) {
            if (bigValid) a.eq(bigValid, false, `big[${i}] should be null`);
        } else {
            if (!bigValid) a.eq(bigValid, true, `big[${i}] should be valid`);
            const expBig = BigInt(i) * 999983n - 10000000000n;
            if (big[i] !== expBig) a.eq(big[i], expBig, `big[${i}]`);
            bigSum += big[i];
            bigNonNull++;
            expectedBigSum += expBig;
            expectedBigNonNull++;
        }

        const dblValid = dblNulls ? getBit(dblNulls, i) === 1 : true;
        if (i % 9 === 0) {
            if (dblValid) a.eq(dblValid, false, `dbl[${i}] should be null`);
        } else {
            if (!dblValid) a.eq(dblValid, true, `dbl[${i}] should be valid`);
            const expDbl = (i % 200) * 0.5 - 50.0;
            if (dbl[i] !== expDbl) a.eq(dbl[i], expDbl, `dbl[${i}]`);
            dblSum += dbl[i];
            expectedDblSum += expDbl;
        }

        const expDict = i % 17 === 0 ? null : dictChoices[i % 4];
        if (dict_str[i] !== expDict) a.eq(dict_str[i], expDict, `dict_str[${i}]`);

        const expHi = `row_${i}_tail`;
        if (hi_str[i] !== expHi) a.eq(hi_str[i], expHi, `hi_str[${i}]`);

        const expFlag = i % 19 === 0 ? null : (i % 2 === 0);
        if (flag[i] !== expFlag) a.eq(flag[i], expFlag, `flag[${i}]`);
    }

    a.eq(bigNonNull, expectedBigNonNull, "big non-null count");
    a.eq(bigSum, expectedBigSum, "big exact sum");
    a.ok(Math.abs(dblSum - expectedDblSum) < 1e-6, "dbl exact sum");

    // Verify ParquetReader.readRowGroup + column projection
    const reader = new ParquetReader(bytes);
    a.eq(reader.numRowGroups, 5, "reader.numRowGroups");
    const rg2Start = meta.rowGroups[0].numRows + meta.rowGroups[1].numRows;
    const rg2Rows = meta.rowGroups[2].numRows;
    const rg2 = await reader.readRowGroup(2, { columns: ["hi_str", "id"] });
    a.eq(rg2.numRows, rg2Rows, "rg2.numRows matches metadata");
    a.deep(rg2.columnNames, ["hi_str", "id"], "projected column order");
    a.eq(rg2.columns.id[0], rg2Start, "rg2 first id");
    a.eq(rg2.columns.hi_str[0], `row_${rg2Start}_tail`, "rg2 first hi_str");
    a.eq(rg2.columns.id[rg2Rows - 1], rg2Start + rg2Rows - 1, "rg2 last id");
    a.eq(rg2.columns.hi_str[rg2Rows - 1], `row_${rg2Start + rg2Rows - 1}_tail`, "rg2 last hi_str");
});

t.test("All types & edge cases bidirectional (INT32/64, FLOAT/DOUBLE, BOOL, UTF8, BINARY, DATE, TIMESTAMP, all-NULL, 0-row, projection)", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DUCKDB) a.skip("duckdb binary not found on PATH");

    const longStr = "x".repeat(4096) + "-🚀";
    const bin0 = new Uint8Array([0x00, 0x01, 0x7f, 0x80, 0xff]);
    const bin1 = new Uint8Array([]);
    const bin2 = new Uint8Array([0xde, 0xad, 0xbe, 0xef]);

    // 1) DynaJS -> DuckDB
    const dynaPath = tmpDir.join("dyna_all_types.parquet").toString();
    const dynaBytes = await writeParquet(
        {
            i32: new Int32Array([-2147483648, 0, 2147483647]),
            i64: new BigInt64Array([-9007199254740993n, 0n, 9007199254740993n]),
            f32: new Float32Array([-1.5, 0.0, 3.25]),
            f64: new Float64Array([-123456.789, 0.0, 0.125]),
            b: [true, false, null],
            s: ["", "héllo-🚀-日本語", longStr],
            bin: [bin0, bin1, bin2],
            dt: new Int32Array([0, 19000, 20000]),
            ts: new BigInt64Array([0n, 1700000000000n, 1735689600123n]),
            all_null: [null, null, null],
        },
        {
            schema: [
                { name: "dt", physicalType: "INT32", logicalType: "DATE" },
                { name: "ts", physicalType: "INT64", logicalType: "TIMESTAMP_MS" },
                { name: "all_null", physicalType: "INT32", nullable: true },
            ],
            compression: "snappy",
        },
    );
    file.writeFile(dynaPath, dynaBytes);

    const qDyna = runDuckDB([
        "-json",
        "-c",
        `SELECT ` +
            `i32, i64::VARCHAR AS i64_s, f32, f64, b, s, ` +
            `hex(bin) AS bin_hex, ` +
            `strftime(dt, '%Y-%m-%d') AS dt_s, ` +
            `epoch_ms(ts)::VARCHAR AS ts_ms, ` +
            `all_null ` +
            `FROM read_parquet('${dynaPath}')`,
    ]);
    a.eq(qDyna.code, 0, `duckdb all_types failed: ${qDyna.stderr}`);
    const rows = JSON.parse(qDyna.stdout);
    a.eq(rows.length, 3, "all_types row count");
    a.eq(rows[0].i32, -2147483648);
    a.eq(rows[2].i32, 2147483647);
    a.eq(rows[0].i64_s, "-9007199254740993");
    a.eq(rows[2].i64_s, "9007199254740993");
    a.eq(rows[0].f32, -1.5);
    a.eq(rows[2].f32, 3.25);
    a.eq(rows[0].f64, -123456.789);
    a.eq(rows[2].f64, 0.125);
    a.eq(rows[0].b, true);
    a.eq(rows[1].b, false);
    a.eq(rows[2].b, null);
    a.eq(rows[0].s, "");
    a.eq(rows[1].s, "héllo-🚀-日本語");
    a.eq(rows[2].s, longStr);
    a.eq(rows[0].bin_hex, "00017F80FF");
    a.eq(rows[1].bin_hex, "");
    a.eq(rows[2].bin_hex, "DEADBEEF");
    a.eq(rows[0].dt_s, "1970-01-01");
    a.eq(rows[1].dt_s, "2022-01-08");
    a.eq(rows[0].ts_ms, "0");
    a.eq(rows[1].ts_ms, "1700000000000");
    a.eq(rows[2].ts_ms, "1735689600123");
    a.eq(rows[0].all_null, null);
    a.eq(rows[1].all_null, null);
    a.eq(rows[2].all_null, null);

    // 2) DuckDB -> DynaJS (all types + all-NULL + projection)
    const duckPath = tmpDir.join("duckdb_all_types.parquet").toString();
    const duckSql =
        `COPY (` +
        `SELECT * FROM (VALUES ` +
        `((-2147483648)::INT, (-9007199254740993)::BIGINT, (-1.5)::FLOAT, (-123456.789)::DOUBLE, true::BOOLEAN, ''::VARCHAR, '\\x00\\x01\\x7F\\x80\\xFF'::BLOB, DATE '1970-01-01', TIMESTAMP_MS '1970-01-01 00:00:00', NULL::INT), ` +
        `(0::INT, 0::BIGINT, 0.0::FLOAT, 0.0::DOUBLE, false::BOOLEAN, 'héllo-🚀-日本語'::VARCHAR, ''::BLOB, DATE '2022-01-08', TIMESTAMP_MS '2023-11-14 22:13:20', NULL::INT), ` +
        `(2147483647::INT, 9007199254740993::BIGINT, 3.25::FLOAT, 0.125::DOUBLE, NULL::BOOLEAN, '${"y".repeat(2048)}'::VARCHAR, '\\xDE\\xAD\\xBE\\xEF'::BLOB, DATE '2024-10-04', TIMESTAMP_MS '2025-01-01 00:00:00.123', NULL::INT)` +
        `) AS t(i32, i64, f32, f64, b, s, bin, dt, ts, all_null)` +
        `) TO '${duckPath}' (FORMAT PARQUET, COMPRESSION 'ZSTD')`;
    const rDuck = runDuckDB(["-c", duckSql]);
    a.eq(rDuck.code, 0, `duckdb COPY all_types failed: ${rDuck.stderr}`);

    const dBytes = file.readBytes(duckPath);
    const dTbl = await readParquet(dBytes);
    a.eq(dTbl.numRows, 3);
    const dRows = dTbl.toRows();
    a.eq(dRows[0].i32, -2147483648);
    a.eq(dRows[2].i32, 2147483647);
    a.eq(dRows[0].i64, -9007199254740993n);
    a.eq(dRows[2].i64, 9007199254740993n);
    a.eq(dRows[0].f32, -1.5);
    a.eq(dRows[2].f32, 3.25);
    a.eq(dRows[0].f64, -123456.789);
    a.eq(dRows[2].f64, 0.125);
    a.eq(dRows[0].b, true);
    a.eq(dRows[1].b, false);
    a.eq(dRows[2].b, null);
    a.eq(dRows[0].s, "");
    a.eq(dRows[1].s, "héllo-🚀-日本語");
    a.eq(dRows[2].s, "y".repeat(2048));
    a.ok(bytesEqual(dRows[0].bin, bin0), "DuckDB->DynaJS bin[0]");
    a.ok(bytesEqual(dRows[1].bin, bin1), "DuckDB->DynaJS bin[1]");
    a.ok(bytesEqual(dRows[2].bin, bin2), "DuckDB->DynaJS bin[2]");
    a.eq(dRows[0].dt, 0);
    a.eq(dRows[1].dt, 19000);
    a.eq(dRows[2].dt, 20000);
    a.eq(dRows[0].ts, 0n);
    a.eq(dRows[1].ts, 1700000000000n);
    a.eq(dRows[2].ts, 1735689600123n);
    a.eq(dRows[0].all_null, null);
    a.eq(dRows[1].all_null, null);
    a.eq(dRows[2].all_null, null);

    // Column projection in reversed/subset order
    const proj = await readParquet(dBytes, { columns: ["s", "i64", "all_null"] });
    a.deep(proj.columnNames, ["s", "i64", "all_null"], "projected columns");
    a.eq(proj.numCols, 3);
    a.eq(proj.toRows()[1].s, "héllo-🚀-日本語");
    a.eq(proj.toRows()[2].i64, 9007199254740993n);
    a.eq(proj.toRows()[0].all_null, null);

    // 3) 0-row empty table bidirectional
    const emptyDynaPath = tmpDir.join("dyna_empty.parquet").toString();
    const emptyDynaBytes = await writeParquet({
        id: new Int32Array(0),
        name: [],
    });
    file.writeFile(emptyDynaPath, emptyDynaBytes);
    const qEmpty = runDuckDB([
        "-json",
        "-c",
        `SELECT COUNT(*)::INT AS n FROM read_parquet('${emptyDynaPath}')`,
    ]);
    a.eq(qEmpty.code, 0, `duckdb read empty parquet failed: ${qEmpty.stderr}`);
    a.eq(JSON.parse(qEmpty.stdout)[0].n, 0, "DuckDB reads 0 rows from DynaJS empty parquet");

    const emptyDuckPath = tmpDir.join("duckdb_empty.parquet").toString();
    const rEmptyDuck = runDuckDB([
        "-c",
        `COPY (SELECT 1::INT AS id, 'a'::VARCHAR AS name WHERE 1 = 0) TO '${emptyDuckPath}' (FORMAT PARQUET)`,
    ]);
    a.eq(rEmptyDuck.code, 0, `duckdb write empty parquet failed: ${rEmptyDuck.stderr}`);
    const emptyTbl = await readParquet(file.readBytes(emptyDuckPath));
    a.eq(emptyTbl.numRows, 0, "DynaJS reads 0 rows from DuckDB empty parquet");
    a.deep(emptyTbl.columnNames, ["id", "name"], "empty table preserves schema");
});

t.test("All codecs bidirectional (uncompressed, snappy, gzip, zstd, lz4_raw)", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DUCKDB) a.skip("duckdb binary not found on PATH");

    const codecs = [
        { dyna: "uncompressed", duck: "UNCOMPRESSED" },
        { dyna: "snappy", duck: "SNAPPY" },
        { dyna: "gzip", duck: "GZIP" },
        { dyna: "zstd", duck: "ZSTD" },
        { dyna: "lz4_raw", duck: "LZ4_RAW" },
    ];

    const cols = {
        i32: new Int32Array([10, 0, -42, 2147483647]),
        i64: new BigInt64Array([100000000000n, -50000000000n, 0n, 9007199254740991n]),
        f64: new Float64Array([1.5, -2.25, 3.75, 0.0]),
        utf8: ["alpha", null, "gamma-\u00e9", ""],
        flag: [true, false, null, true],
    };
    const nulls = {
        i32: makeBitmap([1, 0, 1, 1]),
        i64: makeBitmap([1, 1, 0, 1]),
        f64: makeBitmap([1, 1, 1, 0]),
    };

    for (const { dyna, duck } of codecs) {
        // DynaJS -> DuckDB
        const pqOut = tmpDir.join(`codec_dyna_${dyna}.parquet`).toString();
        file.writeFile(pqOut, await writeParquet(cols, { nulls, compression: dyna }));
        const q = runDuckDB([
            "-json",
            "-c",
            `SELECT i32, i64, f64, utf8, flag FROM read_parquet('${pqOut}')`,
        ]);
        a.eq(q.code, 0, `DynaJS->DuckDB (${dyna}) failed: ${q.stderr}`);
        const rows = JSON.parse(q.stdout);
        a.eq(rows.length, 4, `${dyna} row count`);
        a.eq(rows[0].i32, 10, `${dyna} row0.i32`);
        a.eq(rows[1].i32, null, `${dyna} row1.i32 null`);
        a.eq(rows[2].utf8, "gamma-\u00e9", `${dyna} row2.utf8`);
        a.eq(rows[2].flag, null, `${dyna} row2.flag null`);

        // DuckDB -> DynaJS (with NULLs)
        const pqIn = tmpDir.join(`codec_duck_${dyna}.parquet`).toString();
        const sql =
            `COPY (` +
            `SELECT * FROM (VALUES ` +
            `(1::INT, 100000000000::BIGINT, 1.5::DOUBLE, 'hello'::VARCHAR, true::BOOLEAN), ` +
            `(NULL::INT, -42::BIGINT, NULL::DOUBLE, 'world-\u00e9'::VARCHAR, false::BOOLEAN), ` +
            `(99::INT, NULL::BIGINT, -3.25::DOUBLE, NULL::VARCHAR, NULL::BOOLEAN)` +
            `) AS t(i32, i64, f64, s, b)` +
            `) TO '${pqIn}' (FORMAT PARQUET, COMPRESSION '${duck}')`;
        const c = runDuckDB(["-c", sql]);
        a.eq(c.code, 0, `DuckDB COPY (${duck}) failed: ${c.stderr}`);

        const tbl = await readParquet(file.readBytes(pqIn));
        a.deep(tbl.toRows(), [
            { i32: 1, i64: 100000000000n, f64: 1.5, s: "hello", b: true },
            { i32: null, i64: -42n, f64: null, s: "world-\u00e9", b: false },
            { i32: 99, i64: null, f64: -3.25, s: null, b: null },
        ], `DuckDB->DynaJS (${duck}) rows`);
    }
});

t.test("Arrow IPC File & Stream large multi-type round-trip + DuckDB Parquet cross-check", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DUCKDB) a.skip("duckdb binary not found on PATH");

    const N = 5000;
    const i32 = new Int32Array(N);
    const i64 = new BigInt64Array(N);
    const f32 = new Float32Array(N);
    const f64 = new Float64Array(N);
    const b = new Array(N);
    const s = new Array(N);
    const bin = new Array(N);
    const dictCodes = new Int32Array(N);
    const dictValues = ["red", "green", "blue", "gold"];
    const i32Bits = new Uint8Array(N);
    const i64Bits = new Uint8Array(N);

    let expectedI32Sum = 0;
    let expectedI32Count = 0;
    for (let i = 0; i < N; i++) {
        if (i % 8 === 0) {
            i32Bits[i] = 0;
            i32[i] = 0;
        } else {
            i32Bits[i] = 1;
            i32[i] = i - 2500;
            expectedI32Sum += i32[i];
            expectedI32Count++;
        }
        if (i % 10 === 0) {
            i64Bits[i] = 0;
            i64[i] = 0n;
        } else {
            i64Bits[i] = 1;
            i64[i] = BigInt(i) * 1000000n;
        }
        f32[i] = (i % 16) * 0.5;
        f64[i] = (i % 100) * 0.125;
        b[i] = i % 9 === 0 ? null : (i % 2 === 0);
        s[i] = i % 11 === 0 ? null : `item-${i}-é`;
        bin[i] = i % 13 === 0 ? null : new Uint8Array([i & 0xff, (i >> 8) & 0xff, 0x00, 0xfe]);
        dictCodes[i] = i % dictValues.length;
    }

    const nulls = {
        i32: makeBitmap(i32Bits),
        i64: makeBitmap(i64Bits),
    };

    const arrowTbl = fromColumns(
        {
            i32,
            i64,
            f32,
            f64,
            b,
            s,
            bin,
            color: { codes: dictCodes, values: dictValues },
        },
        {
            schema: [
                { name: "i32", type: ArrowType.INT32, nullable: true },
                { name: "i64", type: ArrowType.INT64, nullable: true },
                { name: "f32", type: ArrowType.FLOAT32, nullable: false },
                { name: "f64", type: ArrowType.FLOAT64, nullable: false },
                { name: "b", type: ArrowType.BOOL, nullable: true },
                { name: "s", type: ArrowType.UTF8, nullable: true },
                { name: "bin", type: ArrowType.BINARY, nullable: true },
                { name: "color", type: ArrowType.UTF8, nullable: false },
            ],
            nulls,
        },
    );
    a.eq(arrowTbl.numRows, N, "ArrowTable numRows");
    a.eq(arrowTbl.numCols, 8, "ArrowTable numCols");

    for (const comp of ["none", "lz4", "zstd"]) {
        const ipcBack = await readIPC(await writeIPC(arrowTbl, { compression: comp }));
        a.eq(ipcBack.numRows, N, `IPC (${comp}) numRows`);
        const cols = ipcBack.toColumns({ withNulls: true });
        a.eq(cols.columns.i32[1], -2499, `IPC (${comp}) i32[1]`);
        a.eq(getBit(cols.nulls.i32, 0), 0, `IPC (${comp}) i32[0] null`);
        a.eq(getBit(cols.nulls.i32, 1), 1, `IPC (${comp}) i32[1] valid`);
        a.eq(cols.columns.s[0], null, `IPC (${comp}) s[0] null`);
        a.eq(cols.columns.s[1], "item-1-é", `IPC (${comp}) s[1]`);
        a.ok(bytesEqual(cols.columns.bin[1], new Uint8Array([1, 0, 0, 0xfe])), `IPC (${comp}) bin[1]`);
        a.eq(cols.columns.bin[0], null, `IPC (${comp}) bin[0] null`);
        a.eq(cols.columns.color[3], "gold", `IPC (${comp}) color[3]`);

        const streamBack = await readStream(await writeStream(arrowTbl, { compression: comp }));
        a.eq(streamBack.numRows, N, `Stream (${comp}) numRows`);
        const sliced = streamBack.slice(100, 50).select(["i32", "color"]);
        a.eq(sliced.numRows, 50, `Stream (${comp}) slice numRows`);
        a.deep(sliced.columnNames, ["i32", "color"], `Stream (${comp}) select`);
    }

    // Cross-check Arrow data via Parquet -> DuckDB
    const pqPath = tmpDir.join("arrow_crosscheck.parquet").toString();
    const arrowCols = arrowTbl.toColumns({ withNulls: true });
    file.writeFile(
        pqPath,
        await writeParquet(arrowCols.columns, { nulls: arrowCols.nulls, compression: "zstd" }),
    );
    const q = runDuckDB([
        "-json",
        "-c",
        `SELECT COUNT(*)::INT AS n, COUNT(i32)::INT AS n_i32, SUM(i32)::BIGINT AS sum_i32, ` +
            `COUNT(bin)::INT AS n_bin, COUNT(DISTINCT color)::INT AS n_colors ` +
            `FROM read_parquet('${pqPath}')`,
    ]);
    a.eq(q.code, 0, `duckdb arrow crosscheck failed: ${q.stderr}`);
    const agg = JSON.parse(q.stdout)[0];
    a.eq(agg.n, N);
    a.eq(agg.n_i32, expectedI32Count);
    a.eq(agg.sum_i32, expectedI32Sum);
    a.eq(agg.n_bin, N - Math.ceil(N / 13));
    a.eq(agg.n_colors, 4);
});

await t.run();
