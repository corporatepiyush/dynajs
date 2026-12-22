// covers: contract dyna:arrow.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as AR from "dyna:arrow";

const t = suite("arrow-parametric");
const tr = createTracker("arrow");

t.test("ArrowType constants, fromColumns, ArrowTable ops, IPC File & Stream round-trip with compressions", async (a) => {
    a.eq(AR.ArrowType.INT32, "int32");
    a.eq(AR.ArrowType.FLOAT64, "float64");
    a.eq(AR.ArrowType.UTF8, "utf8");
    a.eq(AR.ArrowType.TIMESTAMP, "timestamp");

    const cols = {
        b: [true, false, null, true],
        i8: new Int8Array([-10, 0, 10, 127]),
        i32: new Int32Array([1, 2, 3, 4]),
        i64: new BigInt64Array([100n, -200n, 300n, 400n]),
        u32: new Uint32Array([10, 20, 30, 40]),
        f32: new Float32Array([1.5, 2.5, 3.5, 4.5]),
        f64: new Float64Array([0.1, 0.2, 0.3, 0.4]),
        str: ["alpha", null, "café", "日本語"],
        dict: { codes: new Int32Array([0, 1, 0, 1]), values: ["x", "y"] },
        bin: [new Uint8Array([1, 2]), new Uint8Array([3]), null, new Uint8Array([4, 5, 6])],
    };

    const tbl = AR.fromColumns(cols);
    a.eq(tbl.numRows, 4);
    a.eq(tbl.numCols, 10);
    a.ok(tbl.numBatches >= 1);
    a.eq(tbl.columnNames.length, 10);
    a.eq(tbl.schema.length, 10);

    const rows = tbl.toRows();
    a.eq(rows.length, 4);
    a.eq(rows[2].b, null);
    a.eq(rows[1].str, null);
    a.eq(rows[3].str, "日本語");

    const withNulls = tbl.toColumns({ withNulls: true });
    a.ok(withNulls.columns && withNulls.nulls);
    const sl = tbl.slice(1, 2);
    a.eq(sl.numRows, 2);
    const sel = tbl.select(["str", "i32"]);
    a.deep(sel.columnNames, ["str", "i32"]);
    const conc = sel.concat(sel);
    a.eq(conc.numRows, 8);

    for (const compression of ["none", "lz4", "zstd"]) {
        const ipc = await tbl.toIPC({ compression });
        const fromIpc = await AR.readIPC(ipc);
        a.eq(fromIpc.numRows, 4);
        a.deep(fromIpc.toRows(), rows);

        const strm = await tbl.toStream({ compression });
        const fromStrm = await AR.readStream(strm);
        a.eq(fromStrm.numRows, 4);
        a.deep(fromStrm.toRows(), rows);

        const ipc2 = await AR.writeIPC(cols, { compression });
        a.eq((await AR.readIPC(ipc2)).numRows, 4);
        const strm2 = await AR.writeStream(cols, { compression });
        a.eq((await AR.readStream(strm2)).numRows, 4);
        tr.hitN("roundtrip", 4, `arrow.${compression}`);
    }

    const explicit = AR.fromColumns({ ts: new BigInt64Array([1000n, 2000n]), d: new Int32Array([10, 20]) }, {
        schema: [
            { name: "ts", type: "timestamp", unit: "ms", timezone: "UTC", nullable: false },
            { name: "d", type: "date32", nullable: false },
        ],
    });
    a.eq(explicit.schema[0].type, "timestamp");
    a.eq(explicit.schema[0].unit, "ms");

    await a.rejects(() => AR.readIPC(new Uint8Array([1, 2, 3, 4])), Error);
    await a.rejects(() => AR.readStream(new Uint8Array([1, 2, 3, 4])), Error);
    tr.hitN("edge", 16, "arrow.core");

    const rng = makeRng(5201);
    const iters = sanScale(160, 55);
    for (let i = 0; i < iters; i++) {
        const n = rng.range(1, 25);
        const a32 = new Int32Array(n), af = new Float64Array(n), as = [];
        for (let k = 0; k < n; k++) {
            a32[k] = rng.range(-10000, 10000);
            af[k] = (rng.float() - 0.5) * 1000;
            as.push(rng.bool() ? null : rng.ascii(rng.range(0, 12)));
        }
        const comp = rng.pick(["none", "lz4", "zstd"]);
        const buf = i % 2 === 0
            ? await AR.writeIPC({ a: a32, f: af, s: as }, { compression: comp })
            : await AR.writeStream({ a: a32, f: af, s: as }, { compression: comp });
        const dec = i % 2 === 0 ? await AR.readIPC(buf) : await AR.readStream(buf);
        a.eq(dec.numRows, n);
        const outCols = dec.toColumns();
        a.deep(Array.from(outCols.a), Array.from(a32));
        a.deep(Array.from(outCols.f), Array.from(af));
        a.deep(outCols.s, as);
        tr.hitN("random", 3, "arrow.roundtrip");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
