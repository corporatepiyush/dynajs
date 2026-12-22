// covers: contract dyna:parquet.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as PQ from "dyna:parquet";

const t = suite("parquet-parametric");
const tr = createTracker("parquet");

t.test("ParquetCodec/ParquetType enums, writeParquet, readParquet, readParquetMetadata, ParquetReader, ParquetTable", async (a) => {
    a.eq(PQ.ParquetCodec.UNCOMPRESSED, 0);
    a.eq(PQ.ParquetCodec.SNAPPY, 1);
    a.eq(PQ.ParquetCodec.GZIP, 2);
    a.eq(PQ.ParquetCodec.ZSTD, 6);
    a.eq(PQ.ParquetCodec.LZ4_RAW, 7);
    a.eq(PQ.ParquetType.INT32, 1);
    a.eq(PQ.ParquetType.DOUBLE, 5);

    const cols = {
        flag: [true, false, true, null, false, true],
        i32: new Int32Array([10, -20, 30, 40, -50, 60]),
        i64: new BigInt64Array([1n, 2n, 3n, 4n, 5n, 6n]),
        f32: new Float32Array([1.5, 2.5, 3.5, 4.5, 5.5, 6.5]),
        f64: new Float64Array([0.1, 0.2, 0.3, 0.4, 0.5, 0.6]),
        name: ["alpha", "beta", null, "alpha", "gamma", "beta"],
        dict: { codes: new Int32Array([0, 1, 0, 1, 0, 1]), values: ["catA", "catB"] },
    };

    const codecs = ["uncompressed", "snappy", "gzip", "zstd", "lz4_raw"];
    for (const compression of codecs) {
        for (const dictionary of [false, true]) {
            const bytes = await PQ.writeParquet(cols, { compression, dictionary, rowGroupSize: 3 });
            const meta = PQ.readParquetMetadata(bytes);
            a.eq(meta.numRows, 6);
            a.eq(meta.numRowGroups, 2);
            a.eq(meta.schema.length, 7);

            const tbl = await PQ.readParquet(bytes);
            a.eq(tbl.numRows, 6);
            a.eq(tbl.numCols, 7);
            a.deep(Array.from(tbl.columns.i32), Array.from(cols.i32));
            a.deep(tbl.columns.name, cols.name);
            a.eq(tbl.toRows().length, 6);
            a.eq(tbl.toRows()[2].name, null);
            a.eq(tbl.toColumns().i32.length, 6);

            const reader = new PQ.ParquetReader(bytes);
            a.eq(reader.numRows, 6);
            a.eq(reader.numRowGroups, 2);
            a.eq(reader.schema.length, 7);
            a.eq(reader.metadata.numRows, 6);

            const proj = await reader.read({ columns: ["name", "i32"], rowGroups: [1] });
            a.eq(proj.numRows, 3);
            a.deep(proj.columnNames, ["name", "i32"]);
            a.deep(Array.from(proj.columns.i32), [40, -50, 60]);

            const rg0 = await reader.readRowGroup(0, { columns: ["f64"] });
            a.eq(rg0.numRows, 3);
            a.near(rg0.columns.f64[0], 0.1, 1e-12);
            tr.hitN("roundtrip", 4, `parquet.${compression}.${dictionary}`);
        }
    }

    a.throws(() => PQ.readParquetMetadata(new Uint8Array([1, 2, 3, 4])), Error);
    await a.rejects(() => PQ.readParquet(new Uint8Array([1, 2, 3, 4])), Error);
    tr.hitN("error", 2, "parquet.errors");

    const rng = makeRng(5301);
    const iters = sanScale(160, 55);
    for (let i = 0; i < iters; i++) {
        const n = rng.range(2, 24);
        const a32 = new Int32Array(n), af = new Float64Array(n), as = [];
        for (let k = 0; k < n; k++) {
            a32[k] = rng.range(-10000, 10000);
            af[k] = (rng.float() - 0.5) * 100;
            as.push(rng.bool() ? null : rng.pick(["foo", "bar", "baz", "qux"]));
        }
        const comp = rng.pick(codecs);
        const raw = await PQ.writeParquet({ k: a32, v: af, s: as }, { compression: comp, dictionary: rng.bool(), rowGroupSize: rng.range(4, 16) });
        const dec = await PQ.readParquet(raw);
        a.eq(dec.numRows, n);
        a.deep(Array.from(dec.columns.k), Array.from(a32));
        a.deep(Array.from(dec.columns.v), Array.from(af));
        a.deep(dec.toRows().map((r) => r.s), as);
        tr.hitN("random", 3, "parquet.roundtrip");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
