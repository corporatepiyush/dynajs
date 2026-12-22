// covers: contract dyna:parquet.* -- Apache Parquet reader/writer, metadata, types, codecs, dictionary, row groups, DataFrame interop, adversarial traps
import { describeModule, verify } from "dyna:test";
import {
    ParquetCodec,
    ParquetType,
    ParquetReader,
    ParquetTable,
    readParquetMetadata,
    readParquet,
    writeParquet,
} from "dyna:parquet";
import { DataFrame } from "dyna:dataframe";

const m = describeModule("dyna:parquet");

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

m.fn("ParquetCodec", (t) => {
    t.it("exposes frozen codec enum constants", (a) => {
        a.expect(Object.isFrozen(ParquetCodec)).toBe(true);
        a.expect(ParquetCodec.UNCOMPRESSED).toBe(0);
        a.expect(ParquetCodec.SNAPPY).toBe(1);
        a.expect(ParquetCodec.GZIP).toBe(2);
        a.expect(ParquetCodec.ZSTD).toBe(6);
        a.expect(ParquetCodec.LZ4_RAW).toBe(7);
        a.expect(() => { ParquetCodec.SNAPPY = 99; }).toThrow(TypeError);
    });
});

m.fn("ParquetType", (t) => {
    t.it("exposes frozen physical type enum constants", (a) => {
        a.expect(Object.isFrozen(ParquetType)).toBe(true);
        a.expect(ParquetType.BOOLEAN).toBe(0);
        a.expect(ParquetType.INT32).toBe(1);
        a.expect(ParquetType.INT64).toBe(2);
        a.expect(ParquetType.FLOAT).toBe(4);
        a.expect(ParquetType.DOUBLE).toBe(5);
        a.expect(ParquetType.BYTE_ARRAY).toBe(6);
        a.expect(ParquetType.FIXED_LEN_BYTE_ARRAY).toBe(7);
        a.expect(() => { ParquetType.INT32 = 99; }).toThrow(TypeError);
    });
});

m.fn("writeParquet", (t) => {
    t.it("roundtrips all physical and logical types without nulls", async (a) => {
        const uuid0 = new Uint8Array(16);
        const uuid1 = new Uint8Array(16);
        const uuid2 = new Uint8Array(16);
        for (let i = 0; i < 16; i++) {
            uuid0[i] = i;
            uuid1[i] = 16 + i;
            uuid2[i] = 32 + i;
        }
        const fix0 = new Uint8Array([1, 2, 3, 4]);
        const fix1 = new Uint8Array([5, 6, 7, 8]);
        const fix2 = new Uint8Array([9, 10, 11, 12]);
        const raw0 = new Uint8Array([0xDE, 0xAD]);
        const raw1 = new Uint8Array([]);
        const raw2 = new Uint8Array([0xBE, 0xEF, 0x01]);

        const buf = await writeParquet({
            b: [true, false, true],
            i32: new Int32Array([-100, 0, 2147483647]),
            i64: new BigInt64Array([-9000000000000n, 0n, 9000000000000n]),
            f32: new Float32Array([1.5, -2.25, 0.0]),
            f64: new Float64Array([Math.PI, -0.0, 1e100]),
            str: ["hello", "", "parquet-\u00e9"],
            bin: [raw0, raw1, raw2],
            fix: [fix0, fix1, fix2],
            dt: new Int32Array([19000, 19001, 19002]),
            ts: new BigInt64Array([1700000000000n, 1700000001000n, 1700000002000n]),
            js: ['{"a":1}', "[1,2]", '"ok"'],
            uid: [uuid0, uuid1, uuid2],
            u8: new Uint8Array([0, 127, 255]),
            i8: new Int8Array([-128, 0, 127]),
            u16: new Uint16Array([0, 1000, 65535]),
            i16: new Int16Array([-32768, 0, 32767]),
            u32: new Uint32Array([0, 42, 4000000000]),
            u64: new BigUint64Array([0n, 123n, 18000000000000000000n]),
        }, {
            schema: [
                { name: "fix", physicalType: "FIXED_LEN_BYTE_ARRAY", fixedLen: 4 },
                { name: "dt", physicalType: ParquetType.INT32, logicalType: "DATE" },
                { name: "ts", physicalType: "INT64", logicalType: "TIMESTAMP_MS" },
                { name: "js", physicalType: "BYTE_ARRAY", logicalType: "JSON" },
                { name: "uid", physicalType: "FIXED_LEN_BYTE_ARRAY", logicalType: "UUID", fixedLen: 16 },
            ],
        });

        a.expect(buf instanceof Uint8Array).toBe(true);
        a.expect(buf.length > 12).toBe(true);
        // Magic bytes PAR1 at head and tail
        a.expect(buf[0]).toBe(0x50);
        a.expect(buf[1]).toBe(0x41);
        a.expect(buf[2]).toBe(0x52);
        a.expect(buf[3]).toBe(0x31);
        a.expect(buf[buf.length - 4]).toBe(0x50);
        a.expect(buf[buf.length - 3]).toBe(0x41);
        a.expect(buf[buf.length - 2]).toBe(0x52);
        a.expect(buf[buf.length - 1]).toBe(0x31);

        const meta = readParquetMetadata(buf);
        a.expect(meta.version).toBe(1);
        a.expect(meta.numRows).toBe(3);
        a.expect(meta.numRowGroups).toBe(1);
        a.expect(meta.schema.length).toBe(18);

        const byName = Object.create(null);
        for (const s of meta.schema) byName[s.name] = s;
        a.expect(byName.b.physicalType).toBe("BOOLEAN");
        a.expect(byName.i32.physicalType).toBe("INT32");
        a.expect(byName.i64.physicalType).toBe("INT64");
        a.expect(byName.f32.physicalType).toBe("FLOAT");
        a.expect(byName.f64.physicalType).toBe("DOUBLE");
        a.expect(byName.str.physicalType).toBe("BYTE_ARRAY");
        a.expect(byName.str.logicalType).toBe("UTF8");
        a.expect(byName.bin.physicalType).toBe("BYTE_ARRAY");
        a.expect(byName.bin.logicalType).toBe(null);
        a.expect(byName.fix.physicalType).toBe("FIXED_LEN_BYTE_ARRAY");
        a.expect(byName.fix.fixedLen).toBe(4);
        a.expect(byName.dt.logicalType).toBe("DATE");
        a.expect(byName.ts.logicalType).toBe("TIMESTAMP_MS");
        a.expect(byName.js.logicalType).toBe("JSON");
        a.expect(byName.uid.logicalType).toBe("UUID");
        a.expect(byName.uid.fixedLen).toBe(16);

        const tbl = await readParquet(buf);
        a.expect(tbl instanceof ParquetTable).toBe(true);
        a.expect(tbl.numRows).toBe(3);
        a.expect(tbl.numCols).toBe(18);
        a.expect(tbl.columns.b).toEqual([true, false, true]);
        a.expect(Array.from(tbl.columns.i32)).toEqual([-100, 0, 2147483647]);
        a.expect(Array.from(tbl.columns.i64)).toEqual([-9000000000000n, 0n, 9000000000000n]);
        a.expect(Array.from(tbl.columns.f32)).toEqual([1.5, -2.25, 0.0]);
        a.expect(tbl.columns.f64[0]).toBe(Math.PI);
        a.expect(tbl.columns.f64[2]).toBe(1e100);
        a.expect(tbl.columns.str).toEqual(["hello", "", "parquet-\u00e9"]);
        a.expect(bytesEqual(tbl.columns.bin[0], raw0)).toBe(true);
        a.expect(bytesEqual(tbl.columns.bin[1], raw1)).toBe(true);
        a.expect(bytesEqual(tbl.columns.bin[2], raw2)).toBe(true);
        a.expect(bytesEqual(tbl.columns.fix[0], fix0)).toBe(true);
        a.expect(bytesEqual(tbl.columns.fix[2], fix2)).toBe(true);
        a.expect(Array.from(tbl.columns.dt)).toEqual([19000, 19001, 19002]);
        a.expect(Array.from(tbl.columns.ts)).toEqual([1700000000000n, 1700000001000n, 1700000002000n]);
        a.expect(tbl.columns.js).toEqual(['{"a":1}', "[1,2]", '"ok"']);
        a.expect(bytesEqual(tbl.columns.uid[1], uuid1)).toBe(true);
        a.expect(tbl.columns.u8 instanceof Uint8Array).toBe(true);
        a.expect(Array.from(tbl.columns.u8)).toEqual([0, 127, 255]);
        a.expect(tbl.columns.i8 instanceof Int8Array).toBe(true);
        a.expect(Array.from(tbl.columns.i8)).toEqual([-128, 0, 127]);
        a.expect(tbl.columns.u16 instanceof Uint16Array).toBe(true);
        a.expect(Array.from(tbl.columns.u16)).toEqual([0, 1000, 65535]);
        a.expect(tbl.columns.i16 instanceof Int16Array).toBe(true);
        a.expect(Array.from(tbl.columns.i16)).toEqual([-32768, 0, 32767]);
        a.expect(tbl.columns.u32 instanceof Uint32Array).toBe(true);
        a.expect(Array.from(tbl.columns.u32)).toEqual([0, 42, 4000000000]);
        a.expect(tbl.columns.u64 instanceof BigUint64Array).toBe(true);
        a.expect(Array.from(tbl.columns.u64)).toEqual([0n, 123n, 18000000000000000000n]);
    });

    t.it("roundtrips nullable columns via JS null arrays and validity bitmaps", async (a) => {
        const i32Nulls = makeBitmap([1, 0, 1, 0, 1]);
        const f64Nulls = makeBitmap([0, 1, 1, 1, 0]);
        const buf = await writeParquet({
            id: new Int32Array([10, 999, 30, 999, 50]),
            score: new Float64Array([0.0, 1.5, 2.5, 3.5, 0.0]),
            flag: [true, null, false, null, true],
            name: ["a", null, "c", "d", null],
            fix: [new Uint8Array([1, 2]), null, new Uint8Array([3, 4]), null, new Uint8Array([5, 6])],
        }, {
            schema: [
                { name: "fix", physicalType: "FIXED_LEN_BYTE_ARRAY", fixedLen: 2 },
            ],
            nulls: {
                id: i32Nulls,
                score: f64Nulls,
            },
        });

        const meta = readParquetMetadata(buf);
        const rgCols = Object.create(null);
        for (const c of meta.rowGroups[0].columns) rgCols[c.name] = c;
        a.expect(rgCols.id.nullCount).toBe(2);
        a.expect(rgCols.score.nullCount).toBe(2);
        a.expect(rgCols.flag.nullCount).toBe(2);
        a.expect(rgCols.name.nullCount).toBe(2);
        a.expect(rgCols.fix.nullCount).toBe(2);

        const tbl = await readParquet(buf);
        a.expect(tbl.numRows).toBe(5);
        a.expect(tbl.nulls.id instanceof Uint8Array).toBe(true);
        a.expect(getBit(tbl.nulls.id, 0)).toBe(1);
        a.expect(getBit(tbl.nulls.id, 1)).toBe(0);
        a.expect(getBit(tbl.nulls.id, 2)).toBe(1);
        a.expect(getBit(tbl.nulls.id, 3)).toBe(0);
        a.expect(getBit(tbl.nulls.id, 4)).toBe(1);

        a.expect(tbl.columns.flag).toEqual([true, null, false, null, true]);
        a.expect(tbl.columns.name).toEqual(["a", null, "c", "d", null]);
        a.expect(tbl.columns.fix[1]).toBe(null);
        a.expect(bytesEqual(tbl.columns.fix[2], new Uint8Array([3, 4]))).toBe(true);

        const rows = tbl.toRows();
        a.expect(rows.length).toBe(5);
        a.expect(rows[0].id).toBe(10);
        a.expect(rows[0].score).toBe(null);
        a.expect(rows[0].flag).toBe(true);
        a.expect(rows[0].name).toBe("a");
        a.expect(rows[1].id).toBe(null);
        a.expect(rows[1].score).toBe(1.5);
        a.expect(rows[1].flag).toBe(null);
        a.expect(rows[1].name).toBe(null);
        a.expect(rows[1].fix).toBe(null);
        a.expect(rows[4].id).toBe(50);
        a.expect(rows[4].score).toBe(null);
        a.expect(rows[4].name).toBe(null);
    });

    t.it("supports dictionary column inputs { codes, values } and dictionary encoding", async (a) => {
        const n = 200;
        const codes = new Int32Array(n);
        const vals = ["alpha", "beta", "gamma", "delta"];
        const nums = new Int32Array(n);
        for (let i = 0; i < n; i++) {
            codes[i] = i % vals.length;
            nums[i] = (i % 5) * 10;
        }
        const buf = await writeParquet({
            cat: { codes, values: vals },
            bucket: nums,
        }, {
            dictionary: true,
            compression: "snappy",
        });

        const tbl = await readParquet(buf);
        a.expect(tbl.numRows).toBe(n);
        for (let i = 0; i < n; i++) {
            a.expect(tbl.columns.cat[i]).toBe(vals[i % vals.length]);
            a.expect(tbl.columns.bucket[i]).toBe((i % 5) * 10);
        }
    });

    t.it("interoperates directly with DataFrame.TO_COLUMNS() and new DataFrame(tbl.toColumns())", async (a) => {
        const df = new DataFrame({
            id: new Int32Array([1, 2, 3, 4]),
            price: new Float64Array([9.99, 19.5, 4.25, 100.0]),
            qty: new Uint8Array([1, 2, 5, 10]),
            sku: ["apple", "banana", "apple", "cherry"],
        });

        const bytes = await writeParquet(df.TO_COLUMNS(), { compression: "lz4_raw", dictionary: true });
        const tbl = await readParquet(bytes);
        const df2 = new DataFrame(tbl.toColumns());

        a.expect(df2.ROWS).toBe(4);
        a.expect(df2.COLS).toBe(4);
        a.expect(df2.COLUMNS).toEqual(["id", "price", "qty", "sku"]);
        a.expect(df2.SUM("price")).toBeCloseTo(df.SUM("price"), 1e-12);
        a.expect(df2.SUM("id")).toBe(10);
        a.expect(df2.SUM("qty")).toBe(18);
        a.expect(df2.TO_COLUMNS().sku).toEqual(["apple", "banana", "apple", "cherry"]);
    });

    t.it("supports all compression codecs (uncompressed, snappy, gzip, lz4_raw, and zstd if enabled)", async (a) => {
        const cols = {
            k: new Int32Array(128).map((_, i) => i % 7),
            v: new Float64Array(128).map((_, i) => i * 0.5),
            s: Array.from({ length: 128 }, (_, i) => `row-${i % 10}`),
        };
        const requiredCodecs = ["uncompressed", "snappy", "gzip", "lz4_raw"];
        for (const codec of requiredCodecs) {
            const buf = await writeParquet(cols, { compression: codec });
            const meta = readParquetMetadata(buf);
            a.expect(meta.rowGroups[0].columns[0].codec).toBe(codec);
            const tbl = await readParquet(buf);
            a.expect(tbl.numRows).toBe(128);
            a.expect(tbl.columns.k[127]).toBe(127 % 7);
            a.expect(tbl.columns.v[100]).toBe(50.0);
            a.expect(tbl.columns.s[42]).toBe("row-2");
        }

        // Numeric enum codec
        const snappyEnum = await writeParquet(cols, { compression: ParquetCodec.SNAPPY });
        a.expect(readParquetMetadata(snappyEnum).rowGroups[0].columns[0].codec).toBe("snappy");

        // ZSTD if built with CONFIG_ZSTD
        try {
            const zbuf = await writeParquet(cols, { compression: "zstd" });
            a.expect(readParquetMetadata(zbuf).rowGroups[0].columns[0].codec).toBe("zstd");
            const ztbl = await readParquet(zbuf);
            a.expect(ztbl.numRows).toBe(128);
            a.expect(ztbl.columns.s[99]).toBe("row-9");
        } catch (e) {
            a.expect(e instanceof TypeError).toBe(true);
        }
    });

    t.it("handles empty tables and zero-row schemas", async (a) => {
        const empty = await writeParquet({});
        const em = readParquetMetadata(empty);
        a.expect(em.numRows).toBe(0);
        a.expect(em.numRowGroups).toBe(0);
        a.expect(em.schema).toEqual([]);
        const et = await readParquet(empty);
        a.expect(et.numRows).toBe(0);
        a.expect(et.numCols).toBe(0);
        a.expect(et.toRows()).toEqual([]);

        const zeroRows = await writeParquet({
            a: new Int32Array(0),
            b: [],
        }, {
            schema: [{ name: "b", physicalType: "BYTE_ARRAY", logicalType: "UTF8" }],
        });
        const zt = await readParquet(zeroRows);
        a.expect(zt.numRows).toBe(0);
        a.expect(zt.numCols).toBe(2);
        a.expect(zt.columns.a instanceof Int32Array).toBe(true);
        a.expect(zt.columns.a.length).toBe(0);
        a.expect(zt.columns.b).toEqual([]);
        a.expect(zt.toRows()).toEqual([]);
    });
});

m.fn("readParquet", (t) => {
    t.it("supports multi-row-group files, column projection, and row-group pruning", async (a) => {
        const n = 25;
        const buf = await writeParquet({
            id: new Int32Array(n).map((_, i) => i),
            val: new Float64Array(n).map((_, i) => i * 10),
            tag: Array.from({ length: n }, (_, i) => `t${i}`),
        }, {
            rowGroupSize: 10,
            compression: "gzip",
        });

        const meta = readParquetMetadata(buf);
        a.expect(meta.numRows).toBe(25);
        a.expect(meta.numRowGroups).toBe(3);
        a.expect(meta.rowGroups[0].numRows).toBe(10);
        a.expect(meta.rowGroups[1].numRows).toBe(10);
        a.expect(meta.rowGroups[2].numRows).toBe(5);

        // Column projection in custom order
        const proj = await readParquet(buf, { columns: ["tag", "id"] });
        a.expect(proj.numRows).toBe(25);
        a.expect(proj.numCols).toBe(2);
        a.expect(proj.columnNames).toEqual(["tag", "id"]);
        a.expect(proj.columns.val).toBe(undefined);
        a.expect(proj.columns.tag[24]).toBe("t24");
        a.expect(proj.columns.id[24]).toBe(24);

        // Row-group pruning
        const pruned = await readParquet(buf, { rowGroups: [0, 2], columns: ["id"] });
        a.expect(pruned.numRows).toBe(15);
        a.expect(Array.from(pruned.columns.id)).toEqual([
            0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
            20, 21, 22, 23, 24,
        ]);

        // Empty rowGroups selection -> 0 rows
        const none = await readParquet(buf, { rowGroups: [] });
        a.expect(none.numRows).toBe(0);
        a.expect(none.numCols).toBe(3);

        // ArrayBuffer and sliced Uint8Array subarray views
        const ab = buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength);
        a.expect((await readParquet(ab)).numRows).toBe(25);

        const padded = new Uint8Array(buf.length + 16);
        padded.set(buf, 7);
        const sub = padded.subarray(7, 7 + buf.length);
        a.expect((await readParquet(sub)).numRows).toBe(25);
    });
});

m.cls("ParquetReader", (c) => {
    c.fn("constructor", (t) => {
        t.it("copies buffer, validates metadata, and exposes getters", async (a) => {
            const buf = await writeParquet({
                x: new Int32Array([1, 2, 3, 4, 5, 6]),
                y: ["a", "b", "c", "d", "e", "f"],
            }, { rowGroupSize: 2 });

            const reader = new ParquetReader(buf);
            // Mutate original buffer after construction to prove defensive copy
            buf.fill(0);

            a.expect(reader.numRows).toBe(6);
            a.expect(reader.numRowGroups).toBe(3);
            a.expect(reader.schema.length).toBe(2);
            a.expect(reader.metadata.numRows).toBe(6);
            a.expect(reader.metadata.numRowGroups).toBe(3);

            const full = await reader.read();
            a.expect(Array.from(full.columns.x)).toEqual([1, 2, 3, 4, 5, 6]);
            a.expect(full.columns.y).toEqual(["a", "b", "c", "d", "e", "f"]);
        });

        t.it("requires new and rejects direct ParquetTable construction", async (a) => {
            const buf = await writeParquet({ x: new Int32Array([1]) });
            a.expect(() => ParquetReader(buf)).toThrow(TypeError);
            a.expect(() => new ParquetTable()).toThrow(TypeError);
        });
    });

    c.fn("readRowGroup", (t) => {
        t.it("reads individual row groups with optional column projection", async (a) => {
            const buf = await writeParquet({
                id: new Int32Array([10, 20, 30, 40, 50]),
                lbl: ["p", "q", "r", "s", "t"],
            }, { rowGroupSize: 2 });

            const reader = new ParquetReader(buf);
            const rg0 = await reader.readRowGroup(0);
            a.expect(rg0.numRows).toBe(2);
            a.expect(Array.from(rg0.columns.id)).toEqual([10, 20]);

            const rg1 = await reader.readRowGroup(1, { columns: ["lbl"] });
            a.expect(rg1.numRows).toBe(2);
            a.expect(rg1.columnNames).toEqual(["lbl"]);
            a.expect(rg1.columns.lbl).toEqual(["r", "s"]);

            const rg2 = await reader.readRowGroup(2);
            a.expect(rg2.numRows).toBe(1);
            a.expect(Array.from(rg2.columns.id)).toEqual([50]);

            await a.rejects(() => reader.readRowGroup(-1), RangeError);
            await a.rejects(() => reader.readRowGroup(3), RangeError);
            await a.rejects(() => reader.readRowGroup(1.5), RangeError);
            await a.rejects(() => reader.readRowGroup("0"), TypeError);
            await a.rejects(() => reader.readRowGroup(0, { rowGroups: [0] }), TypeError);
        });
    });
});

m.fn("adversarial", (t) => {
    t.it("rejects unknown option keys on all entry points (dyn_opts_strict)", async (a) => {
        const buf = await writeParquet({ x: new Int32Array([1, 2]) });
        const reader = new ParquetReader(buf);

        a.expect(() => readParquetMetadata(buf, { bogus: 1 })).toThrow(TypeError);
        await a.rejects(() => readParquet(buf, { bogus: 1 }), TypeError);
        await a.rejects(() => reader.read({ bogus: 1 }), TypeError);
        await a.rejects(() => reader.readRowGroup(0, { bogus: 1 }), TypeError);
        await a.rejects(() => writeParquet({ x: new Int32Array([1]) }, { bogus: 1 }), TypeError);
        await a.rejects(() => writeParquet({ x: new Int32Array([1]) }, {
            schema: [{ name: "x", bogus: 1 }],
        }), TypeError);
    });

    t.it("rejects NUL bytes in column names and option strings", async (a) => {
        const buf = await writeParquet({ x: new Int32Array([1, 2]) });
        await a.rejects(() => writeParquet({ "a\0b": new Int32Array([1]) }), TypeError);
        await a.rejects(() => readParquet(buf, { columns: ["x\0"] }), TypeError);
        await a.rejects(() => writeParquet({ x: new Int32Array([1]) }, { compression: "snappy\0" }), TypeError);
        await a.rejects(() => writeParquet({ x: new Int32Array([1]) }, {
            schema: [{ name: "x", physicalType: "INT32\0" }],
        }), TypeError);
        await a.rejects(() => writeParquet({ x: new Int32Array([1]) }, {
            schema: [{ name: "x", logicalType: "DATE\0" }],
        }), TypeError);
    });

    t.it("rejects SharedArrayBuffer views everywhere", async (a) => {
        if (typeof SharedArrayBuffer === "undefined") return;
        const sab = new SharedArrayBuffer(32);
        const u8 = new Uint8Array(sab);
        const i32 = new Int32Array(sab);
        const valid = await writeParquet({ x: new Int32Array([1, 2]) });
        const sabCopy = new SharedArrayBuffer(valid.length);
        const sabView = new Uint8Array(sabCopy);
        sabView.set(valid);

        a.expect(() => readParquetMetadata(sabCopy)).toThrow(TypeError);
        a.expect(() => readParquetMetadata(sabView)).toThrow(TypeError);
        await a.rejects(() => readParquet(sabView), TypeError);
        a.expect(() => new ParquetReader(sabView)).toThrow(TypeError);
        await a.rejects(() => writeParquet({ x: i32 }), TypeError);
        await a.rejects(() => writeParquet({ x: new Int32Array([1, 2]) }, { nulls: { x: u8 } }), TypeError);
        await a.rejects(() => writeParquet({ b: [u8] }), TypeError);
        await a.rejects(() => writeParquet({ d: { codes: i32, values: ["a"] } }), TypeError);
    });

    t.it("rejects malformed, truncated, and bad-magic Parquet buffers", async (a) => {
        const valid = await writeParquet({ x: new Int32Array([1, 2, 3, 4]) });
        const badInputs = [
            new Uint8Array(0),
            new Uint8Array([0x50, 0x41, 0x52, 0x31]),
            new Uint8Array(12),
            valid.slice(0, valid.length - 1),
            valid.slice(0, 12),
        ];
        // Corrupt header magic
        const badHead = valid.slice();
        badHead[0] = 0x00;
        badInputs.push(badHead);
        // Corrupt footer magic
        const badTail = valid.slice();
        badTail[badTail.length - 1] = 0x00;
        badInputs.push(badTail);
        // Corrupt footer length to huge value
        const badLen = valid.slice();
        badLen[badLen.length - 5] = 0xFF;
        badLen[badLen.length - 6] = 0xFF;
        badInputs.push(badLen);

        for (const bad of badInputs) {
            a.expect(() => readParquetMetadata(bad)).toThrow(Error);
            await a.rejects(() => readParquet(bad), Error);
            a.expect(() => new ParquetReader(bad)).toThrow(Error);
        }
    });

    t.it("enforces maxBytes cap and validates writeParquet invariants", async (a) => {
        const big = await writeParquet({
            x: new Float64Array(4096).map((_, i) => i),
        }, { compression: "gzip" });
        await a.rejects(() => readParquet(big, { maxBytes: 128 }), RangeError);
        await a.rejects(() => readParquet(big, { maxBytes: 0 }), RangeError);
        await a.rejects(() => readParquet(big, { maxBytes: -10 }), RangeError);

        // Mismatched column lengths
        await a.rejects(() => writeParquet({
            a: new Int32Array([1, 2]),
            b: new Int32Array([1]),
        }), RangeError);

        // Null in explicitly non-nullable column
        await a.rejects(() => writeParquet({
            s: ["a", null],
        }, {
            schema: [{ name: "s", nullable: false }],
        }), TypeError);

        // Short validity bitmap
        await a.rejects(() => writeParquet({
            a: new Int32Array(16),
        }, {
            nulls: { a: new Uint8Array(1) },
        }), RangeError);
    });

    t.it("handles hostile getters, Proxies, and survives GC pressure", async (a) => {
        const boom = new Error("hostile-boom");
        const hostileCols = Object.defineProperty({}, "x", {
            enumerable: true,
            get() { throw boom; },
        });
        await a.rejects(() => writeParquet(hostileCols), "hostile-boom");

        const proxyOpts = new Proxy({}, {
            ownKeys() { throw boom; },
        });
        const buf = await writeParquet({ x: new Int32Array([1, 2, 3]) });
        await a.rejects(() => readParquet(buf, proxyOpts), "hostile-boom");

        const hostileArr = [1, 2, 3];
        Object.defineProperty(hostileArr, 1, {
            enumerable: true,
            get() { throw boom; },
        });
        await a.rejects(() => writeParquet({ x: hostileArr }), "hostile-boom");

        // GC survival across repeated cycles
        const readers = [];
        for (let i = 0; i < 64; i++) {
            const b = await writeParquet({
                k: new Int32Array([i, i + 1, i + 2]),
                s: [`k${i}`, null, `v${i}`],
            }, { compression: "snappy", rowGroupSize: 2 });
            const r = new ParquetReader(b);
            readers.push(r);
            const t1 = await r.read();
            a.expect(t1.toRows()[0].k).toBe(i);
            a.expect(t1.toRows()[1].s).toBe(null);
        }
        if (typeof gc === "function") gc();
        for (let i = 0; i < readers.length; i++) {
            const rg = await readers[i].readRowGroup(0);
            a.expect(rg.columns.k[0]).toBe(i);
            a.expect(rg.columns.s[1]).toBe(null);
        }

        const beforeProto = Object.keys(Object.prototype);
        const b = await writeParquet({ a: new Int32Array([1, 2]), b: ["x", "y"] });
        const t0 = await readParquet(b);
        t0.toColumns();
        t0.toRows();
        readParquetMetadata(b);
        a.expect(Object.keys(Object.prototype)).toEqual(beforeProto);
    });

    t.it("security regressions: BigInt bounds, Float64->int UB, UAF detach guards", async (a) => {
        // Out-of-range BigInt throws RangeError
        await a.rejects(() => writeParquet({ x: [1n << 64n] }, { schema: [{ name: "x", physicalType: "INT64" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: [-(1n << 63n) - 1n] }, { schema: [{ name: "x", physicalType: "INT64" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: [1n << 63n] }, { schema: [{ name: "x", physicalType: "INT64" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: [-1n] }, { schema: [{ name: "x", physicalType: "INT64", logicalType: "UINT64" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: [1n << 64n] }, { schema: [{ name: "x", physicalType: "INT64", logicalType: "UINT64" }] }), RangeError);

        // Float64Array -> INT32 / INT64 rejects NaN, Infinity, and overflow cleanly (no UBSan float-cast-overflow)
        await a.rejects(() => writeParquet({ x: new Float64Array([NaN]) }, { schema: [{ name: "x", physicalType: "INT32" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: new Float64Array([Infinity]) }, { schema: [{ name: "x", physicalType: "INT32" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: new Float64Array([1e12]) }, { schema: [{ name: "x", physicalType: "INT32" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: new Float64Array([NaN]) }, { schema: [{ name: "x", physicalType: "INT64" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: new Float64Array([Infinity]) }, { schema: [{ name: "x", physicalType: "INT64" }] }), RangeError);
        await a.rejects(() => writeParquet({ x: new Float64Array([1e20]) }, { schema: [{ name: "x", physicalType: "INT64" }] }), RangeError);

        if (typeof ArrayBuffer.prototype.transfer === "function") {
            // Hostile options getter detaching bytes.buffer in readParquet throws TypeError (no UAF)
            const raw = await writeParquet({ x: new Int32Array([1, 2, 3]) });
            const opts = {};
            Object.defineProperty(opts, "maxBytes", {
                enumerable: true,
                get() {
                    if (raw.buffer.byteLength > 0)
                        raw.buffer.transfer();
                    return 1024 * 1024;
                },
            });
            await a.rejects(() => readParquet(raw, opts), TypeError);

            // Hostile dict values getter detaching codes.buffer in writeParquet throws TypeError (no UAF)
            const codes = new Int32Array([0, 1]);
            const vals = ["a", "b"];
            const valsProxy = new Proxy(vals, {
                get(target, prop, receiver) {
                    if (prop === "0" && codes.buffer.byteLength > 0)
                        codes.buffer.transfer();
                    return Reflect.get(target, prop, receiver);
                },
            });
            await a.rejects(() => writeParquet({ s: { codes, values: valsProxy } }), TypeError);
        }
    });
});

await m.run();
