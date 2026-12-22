// covers: contract dyna:arrow.* -- Apache Arrow columnar tables, IPC file & stream codecs, compression, DataFrame interop, nulls, adversarial inputs, GC
import { describeModule, expect } from "dyna:test";
import {
    ArrowType,
    ArrowTable,
    fromColumns,
    readIPC,
    writeIPC,
    readStream,
    writeStream,
} from "dyna:arrow";
import { DataFrame } from "dyna:dataframe";

const m = describeModule("dyna:arrow");
{
    m.fn("ArrowType", (t) => {
        t.it("frozen enum with all 19 canonical types", () => {
            expect(Object.isFrozen(ArrowType)).toBe(true);
            expect(ArrowType.NULL).toBe("null");
            expect(ArrowType.BOOL).toBe("bool");
            expect(ArrowType.INT8).toBe("int8");
            expect(ArrowType.INT16).toBe("int16");
            expect(ArrowType.INT32).toBe("int32");
            expect(ArrowType.INT64).toBe("int64");
            expect(ArrowType.UINT8).toBe("uint8");
            expect(ArrowType.UINT16).toBe("uint16");
            expect(ArrowType.UINT32).toBe("uint32");
            expect(ArrowType.UINT64).toBe("uint64");
            expect(ArrowType.FLOAT32).toBe("float32");
            expect(ArrowType.FLOAT64).toBe("float64");
            expect(ArrowType.UTF8).toBe("utf8");
            expect(ArrowType.LARGE_UTF8).toBe("large_utf8");
            expect(ArrowType.BINARY).toBe("binary");
            expect(ArrowType.LARGE_BINARY).toBe("large_binary");
            expect(ArrowType.DATE32).toBe("date32");
            expect(ArrowType.DATE64).toBe("date64");
            expect(ArrowType.TIMESTAMP).toBe("timestamp");
            expect(Object.keys(ArrowType).length).toBe(19);
        });
    });

    m.cls("ArrowTable", (c) => {
        c.fn("constructor", (t) => {
            t.it("direct construction throws TypeError", () => {
                expect(() => new ArrowTable()).toThrow(TypeError);
            });
        });

        c.fn("toColumns", (t) => {
            t.it("all 19 Arrow types round-trip without nulls", () => {
                const b0 = new Uint8Array([1, 2, 3]);
                const b1 = new Uint8Array([255, 0, 128]);
                const tbl = fromColumns(
                    {
                        c_null: [null, null],
                        c_bool: [true, false],
                        c_i8: new Int8Array([-128, 127]),
                        c_i16: new Int16Array([-32768, 32767]),
                        c_i32: new Int32Array([-100000, 100000]),
                        c_i64: new BigInt64Array([-9000000000000n, 9000000000000n]),
                        c_u8: new Uint8Array([0, 255]),
                        c_u16: new Uint16Array([0, 65535]),
                        c_u32: new Uint32Array([0, 4000000000]),
                        c_u64: new BigUint64Array([0n, 18446744073709551615n]),
                        c_f32: new Float32Array([1.5, -2.25]),
                        c_f64: new Float64Array([3.141592653589793, -0.5]),
                        c_utf8: ["hello", "world 🌍"],
                        c_lutf8: ["large-a", "large-b"],
                        c_bin: [b0, b1],
                        c_lbin: [b1, b0],
                        c_d32: new Int32Array([19000, 19001]),
                        c_d64: new BigInt64Array([1700000000000n, 1700086400000n]),
                        c_ts: new BigInt64Array([1700000000000000n, 1700000001000000n]),
                    },
                    {
                        schema: [
                            { name: "c_null", type: ArrowType.NULL },
                            { name: "c_bool", type: ArrowType.BOOL },
                            { name: "c_i8", type: ArrowType.INT8 },
                            { name: "c_i16", type: ArrowType.INT16 },
                            { name: "c_i32", type: ArrowType.INT32 },
                            { name: "c_i64", type: ArrowType.INT64 },
                            { name: "c_u8", type: ArrowType.UINT8 },
                            { name: "c_u16", type: ArrowType.UINT16 },
                            { name: "c_u32", type: ArrowType.UINT32 },
                            { name: "c_u64", type: ArrowType.UINT64 },
                            { name: "c_f32", type: ArrowType.FLOAT32 },
                            { name: "c_f64", type: ArrowType.FLOAT64 },
                            { name: "c_utf8", type: ArrowType.UTF8 },
                            { name: "c_lutf8", type: ArrowType.LARGE_UTF8 },
                            { name: "c_bin", type: ArrowType.BINARY },
                            { name: "c_lbin", type: ArrowType.LARGE_BINARY },
                            { name: "c_d32", type: ArrowType.DATE32 },
                            { name: "c_d64", type: ArrowType.DATE64 },
                            { name: "c_ts", type: ArrowType.TIMESTAMP, unit: "us", timezone: "UTC" },
                        ],
                    }
                );
                expect(tbl.numRows).toBe(2);
                expect(tbl.numCols).toBe(19);
                expect(tbl.numBatches).toBe(1);
                expect(tbl.columnNames.length).toBe(19);
                const tsField = tbl.schema.find((f) => f.name === "c_ts");
                expect(tsField.unit).toBe("us");
                expect(tsField.timezone).toBe("UTC");

                const cols = tbl.toColumns();
                expect(cols.c_null).toEqual([null, null]);
                expect(cols.c_bool).toEqual([true, false]);
                expect(cols.c_i8 instanceof Int8Array).toBe(true);
                expect(Array.from(cols.c_i8)).toEqual([-128, 127]);
                expect(Array.from(cols.c_i16)).toEqual([-32768, 32767]);
                expect(Array.from(cols.c_i32)).toEqual([-100000, 100000]);
                expect(cols.c_i64 instanceof BigInt64Array).toBe(true);
                expect(cols.c_i64[0]).toBe(-9000000000000n);
                expect(Array.from(cols.c_u8)).toEqual([0, 255]);
                expect(Array.from(cols.c_u16)).toEqual([0, 65535]);
                expect(Array.from(cols.c_u32)).toEqual([0, 4000000000]);
                expect(cols.c_u64 instanceof BigUint64Array).toBe(true);
                expect(cols.c_u64[1]).toBe(18446744073709551615n);
                expect(cols.c_f32 instanceof Float32Array).toBe(true);
                expect(cols.c_f32[0]).toBe(1.5);
                expect(cols.c_f64 instanceof Float64Array).toBe(true);
                expect(cols.c_f64[0]).toBe(3.141592653589793);
                expect(cols.c_utf8).toEqual(["hello", "world 🌍"]);
                expect(cols.c_lutf8).toEqual(["large-a", "large-b"]);
                expect(Array.from(cols.c_bin[0])).toEqual([1, 2, 3]);
                expect(Array.from(cols.c_lbin[0])).toEqual([255, 0, 128]);
                expect(Array.from(cols.c_d32)).toEqual([19000, 19001]);
                expect(cols.c_d64[1]).toBe(1700086400000n);
                expect(cols.c_ts[0]).toBe(1700000000000000n);
            });

            t.it("nulls via JS arrays and via explicit validity bitmaps", () => {
                // Validity bitmap LSB-first: bits 0,2 valid (0b101 = 5), bit 1 null
                const bm = new Uint8Array([0b00000101]);
                const tbl = fromColumns(
                    {
                        a: new Int32Array([10, 999, 30]),
                        b: ["x", null, "z"],
                        c: [true, null, false],
                    },
                    { nulls: { a: bm } }
                );
                const cols = tbl.toColumns();
                expect(cols.a).toEqual([10, null, 30]);
                expect(cols.b).toEqual(["x", null, "z"]);
                expect(cols.c).toEqual([true, null, false]);

                const withN = tbl.toColumns({ withNulls: true });
                expect(withN.columns.a instanceof Int32Array).toBe(true);
                expect(withN.columns.a[0]).toBe(10);
                expect(withN.columns.a[2]).toBe(30);
                expect(withN.nulls.a instanceof Uint8Array).toBe(true);
                expect(withN.nulls.a[0] & 0x07).toBe(0b101);
                expect(withN.nulls.b[0] & 0x07).toBe(0b101);
            });

            t.it("DataFrame interop both directions", () => {
                const df = new DataFrame({
                    id: new Int32Array([1, 2, 3]),
                    score: new Float64Array([9.5, 8.25, 7.0]),
                    tag: ["alpha", "beta", "alpha"],
                });
                const tbl = fromColumns(df.TO_COLUMNS());
                expect(tbl.numRows).toBe(3);
                expect(tbl.numCols).toBe(3);
                const back = new DataFrame(tbl.toColumns());
                expect(back.ROWS).toBe(3);
                expect(back.COLS).toBe(3);
                expect(back.SUM("score")).toBe(24.75);
                expect(back.TO_COLUMNS().tag).toEqual(["alpha", "beta", "alpha"]);

                // Dictionary-encoded string column { codes, values }
                const dictTbl = fromColumns({
                    label: { codes: new Int32Array([0, 1, -1, 0]), values: ["foo", "bar"] },
                });
                expect(dictTbl.toColumns().label).toEqual(["foo", "bar", null, "foo"]);
            });
        });

        c.fn("toRows", (t) => {
            t.it("materializes rows across types with nulls", () => {
                const tbl = fromColumns(
                    {
                        id: [1, null, 3],
                        name: ["a", "b", null],
                    },
                    {
                        schema: [
                            { name: "id", type: ArrowType.INT32 },
                            { name: "name", type: ArrowType.UTF8 },
                        ],
                    }
                );
                expect(tbl.toRows()).toEqual([
                    { id: 1, name: "a" },
                    { id: null, name: "b" },
                    { id: 3, name: null },
                ]);
            });
        });

        c.fn("slice", (t) => {
            t.it("slices single-batch and multi-batch tables", () => {
                const t1 = fromColumns({ x: new Int32Array([0, 1, 2]) });
                const t2 = fromColumns({ x: new Int32Array([3, 4, 5, 6]) });
                const cat = t1.concat(t2);
                expect(cat.numBatches).toBe(2);
                expect(cat.numRows).toBe(7);

                const mid = cat.slice(2, 3);
                expect(mid.numRows).toBe(3);
                expect(Array.from(mid.toColumns().x)).toEqual([2, 3, 4]);

                const tail = cat.slice(5);
                expect(Array.from(tail.toColumns().x)).toEqual([5, 6]);

                const empty = cat.slice(100, 10);
                expect(empty.numRows).toBe(0);
                expect(empty.toRows()).toEqual([]);

                expect(() => cat.slice(-1)).toThrow(RangeError);
                expect(() => cat.slice(0, -1)).toThrow(RangeError);
                expect(() => cat.slice("0")).toThrow(TypeError);
            });
        });

        c.fn("select", (t) => {
            t.it("projects and reorders columns", () => {
                const tbl = fromColumns({
                    a: new Int32Array([1, 2]),
                    b: ["x", "y"],
                    c: new Float64Array([1.5, 2.5]),
                });
                const sub = tbl.select(["c", "a"]);
                expect(sub.columnNames).toEqual(["c", "a"]);
                expect(sub.toRows()).toEqual([
                    { c: 1.5, a: 1 },
                    { c: 2.5, a: 2 },
                ]);
                expect(() => tbl.select(["missing"])).toThrow(RangeError);
                expect(() => tbl.select("a")).toThrow(TypeError);
            });
        });

        c.fn("concat", (t) => {
            t.it("concatenates matching schemas and rejects mismatches", () => {
                const a = fromColumns({ k: new Int32Array([1, 2]), v: ["a", "b"] });
                const b = fromColumns({ k: new Int32Array([3]), v: ["c"] });
                const ab = a.concat(b);
                expect(ab.numRows).toBe(3);
                expect(ab.numBatches).toBe(2);
                expect(Array.from(ab.toColumns().k)).toEqual([1, 2, 3]);
                expect(ab.toColumns().v).toEqual(["a", "b", "c"]);

                const bad = fromColumns({ k: new Float64Array([1]), v: ["a"] });
                expect(() => a.concat(bad)).toThrow(RangeError);
                expect(() => a.concat({})).toThrow(TypeError);
            });
        });

        c.fn("toIPC", (t) => {
            t.it("round-trips uncompressed and lz4 IPC files", async () => {
                const tbl = fromColumns({
                    i: new Int32Array([1, 2, 3, 4, 5, 6, 7, 8]),
                    f: new Float64Array([0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8]),
                    s: ["aa", "bb", "cc", null, "ee", "ff", "gg", "hh"],
                });
                const raw = await tbl.toIPC();
                expect(raw instanceof Uint8Array).toBe(true);
                expect(raw[0]).toBe(0x41); // 'A'
                expect(raw[1]).toBe(0x52); // 'R'
                expect(raw[2]).toBe(0x52); // 'R'
                expect(raw[3]).toBe(0x4f); // 'O'
                expect(raw[4]).toBe(0x57); // 'W'
                expect(raw[5]).toBe(0x31); // '1'
                const back = await readIPC(raw);
                expect(back.toRows()).toEqual(tbl.toRows());

                const lz4 = await tbl.toIPC({ compression: "lz4" });
                const backLz4 = await readIPC(lz4);
                expect(backLz4.toRows()).toEqual(tbl.toRows());
            });

            t.it("zstd compression round-trips if compiled in, else throws TypeError", async () => {
                const tbl = fromColumns({ x: new Int32Array([1, 2, 3, 4]) });
                let bytes = null;
                let unsupported = false;
                try {
                    bytes = await tbl.toIPC({ compression: "zstd" });
                } catch (e) {
                    expect(e instanceof TypeError).toBe(true);
                    unsupported = true;
                }
                if (!unsupported) {
                    const back = await readIPC(bytes);
                    expect(Array.from(back.toColumns().x)).toEqual([1, 2, 3, 4]);
                }
            });
        });

        c.fn("toStream", (t) => {
            t.it("round-trips multi-batch stream with none and lz4", async () => {
                const a = fromColumns({ n: new Int32Array([1, 2]), s: ["x", "y"] });
                const b = fromColumns({ n: new Int32Array([3, 4]), s: [null, "z"] });
                const multi = a.concat(b);
                const stNone = await multi.toStream({ compression: "none" });
                const backNone = await readStream(stNone);
                expect(backNone.numBatches).toBe(2);
                expect(backNone.toRows()).toEqual(multi.toRows());

                const stLz4 = await multi.toStream({ compression: "lz4" });
                const backLz4 = await readStream(stLz4);
                expect(backLz4.numBatches).toBe(2);
                expect(backLz4.toRows()).toEqual(multi.toRows());
            });
        });
    });

    m.fn("fromColumns", (t) => {
        t.it("empty 0-row and 0-column tables round-trip through IPC and Stream", async () => {
            const emptyCols = fromColumns({});
            expect(emptyCols.numRows).toBe(0);
            expect(emptyCols.numCols).toBe(0);
            expect(emptyCols.toRows()).toEqual([]);

            const zeroRows = fromColumns(
                { a: new Int32Array(0), b: [] },
                {
                    schema: [
                        { name: "a", type: ArrowType.INT32 },
                        { name: "b", type: ArrowType.UTF8 },
                    ],
                }
            );
            expect(zeroRows.numRows).toBe(0);
            expect(zeroRows.numCols).toBe(2);
            const ipcBack = await readIPC(await writeIPC(zeroRows));
            expect(ipcBack.numRows).toBe(0);
            expect(ipcBack.columnNames).toEqual(["a", "b"]);
            const stBack = await readStream(await writeStream(zeroRows));
            expect(stBack.numRows).toBe(0);
            expect(stBack.columnNames).toEqual(["a", "b"]);
        });

        t.it("rejects non-nullable column with nulls and length mismatch", () => {
            expect(() =>
                fromColumns(
                    { a: [1, null, 3] },
                    { schema: [{ name: "a", type: ArrowType.INT32, nullable: false }] }
                )
            ).toThrow(TypeError);
            expect(() =>
                fromColumns({ a: new Int32Array([1, 2]), b: new Int32Array([1]) })
            ).toThrow(RangeError);
        });
    });

    m.fn("writeIPC", (t) => {
        t.it("accepts both ArrowTable and plain columns object", async () => {
            const bytes = await writeIPC(
                { a: new Int32Array([7, 8, 9]), b: ["p", "q", "r"] },
                { compression: "lz4" }
            );
            const back = await readIPC(bytes);
            expect(back.toRows()).toEqual([
                { a: 7, b: "p" },
                { a: 8, b: "q" },
                { a: 9, b: "r" },
            ]);
            await expect(writeIPC(back, { schema: [] })).toReject(TypeError);
        });
    });

    m.fn("writeStream", (t) => {
        t.it("accepts plain columns object with explicit schema", async () => {
            const bytes = await writeStream(
                { ts: [1000n, 2000n] },
                { schema: [{ name: "ts", type: ArrowType.TIMESTAMP, unit: "ms" }] }
            );
            const back = await readStream(bytes);
            expect(back.schema[0].unit).toBe("ms");
            expect(back.toColumns().ts[1]).toBe(2000n);
        });
    });

    m.fn("readIPC", (t) => {
        t.it("rejects malformed, truncated, SAB, and maxBytes-exceeding buffers", async () => {
            await expect(readIPC(new Uint8Array(0))).toReject();
            await expect(readIPC(new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]))).toReject();

            const valid = await writeIPC({ x: new Float64Array(1000) });
            // Truncated IPC buffer
            await expect(readIPC(valid.subarray(0, valid.length - 4))).toReject();
            // maxBytes cap
            await expect(readIPC(valid, { maxBytes: 128 })).toReject(RangeError);

            // SharedArrayBuffer rejection
            if (typeof SharedArrayBuffer !== "undefined") {
                const sab = new SharedArrayBuffer(16);
                const view = new Uint8Array(sab);
                await expect(readIPC(view)).toReject(TypeError);
                await expect(readStream(view)).toReject(TypeError);
                expect(() => fromColumns({ x: new Int32Array(sab) })).toThrow(TypeError);
                expect(() =>
                    fromColumns({ x: new Int32Array([1, 2]) }, { nulls: { x: view } })
                ).toThrow(TypeError);
            }
        });
    });

    m.fn("readStream", (t) => {
        t.it("rejects unknown options, NUL bytes, hostile getters/Proxies, and survives GC", async () => {
            const tbl = fromColumns({ a: new Int32Array([1, 2, 3]) });
            const st = await tbl.toStream();
            const ipcBytes = await tbl.toIPC();

            // Unknown option keys
            expect(() => fromColumns({ a: [1] }, { bogus: true })).toThrow(TypeError);
            expect(() =>
                fromColumns({ a: [1] }, { schema: [{ name: "a", type: "int32", extra: 1 }] })
            ).toThrow(TypeError);
            expect(() => tbl.toColumns({ bogus: 1 })).toThrow(TypeError);
            await expect(tbl.toIPC({ bogus: 1 })).toReject(TypeError);
            await expect(tbl.toStream({ bogus: 1 })).toReject(TypeError);
            await expect(readIPC(ipcBytes, { bogus: 1 })).toReject(TypeError);
            await expect(readStream(st, { bogus: 1 })).toReject(TypeError);
            await expect(writeIPC(tbl, { bogus: 1 })).toReject(TypeError);
            await expect(writeStream(tbl, { bogus: 1 })).toReject(TypeError);

            // NUL bytes in column names and option strings
            expect(() => fromColumns({ "a\0b": new Int32Array([1]) })).toThrow(TypeError);
            expect(() =>
                fromColumns({ a: [1] }, { schema: [{ name: "a\0b", type: "int32" }] })
            ).toThrow(TypeError);
            expect(() =>
                fromColumns(
                    { a: [1n] },
                    { schema: [{ name: "a", type: "timestamp", timezone: "UTC\0bad" }] }
                )
            ).toThrow(TypeError);
            expect(() => tbl.select(["a\0"])).toThrow(TypeError);
            await expect(tbl.toIPC({ compression: "none\0" })).toReject(TypeError);

            // Hostile getter / Proxy
            const hostileCols = {};
            Object.defineProperty(hostileCols, "boom", {
                enumerable: true,
                get() {
                    throw new Error("getter-boom");
                },
            });
            expect(() => fromColumns(hostileCols)).toThrow("getter-boom");

            const hostileProxy = new Proxy(
                { a: new Int32Array([1]) },
                {
                    get() {
                        throw new Error("proxy-boom");
                    },
                }
            );
            expect(() => fromColumns(hostileProxy)).toThrow("proxy-boom");

            // GC survival across many allocations
            const keep = [];
            for (let i = 0; i < 64; i++) {
                const t2 = await readStream(st);
                keep.push(t2.slice(0, 2));
            }
            if (typeof globalThis.gc === "function")
                globalThis.gc();
            expect(keep.length).toBe(64);
            expect(Array.from(keep[63].toColumns().a)).toEqual([1, 2]);
        });

        t.it("security regressions: proxy length overflow, BigInt bounds, empty IPC, zero-row validation, detached dict", async () => {
            // Proxy with huge length rejected cleanly (no off_sz wraparound)
            const hugeProxy = new Proxy([], {
                get(target, prop) {
                    if (prop === "length") return 2 ** 61;
                    return target[prop];
                },
            });
            expect(() => fromColumns({ s: hugeProxy }, { schema: [{ name: "s", type: "utf8" }] })).toThrow(RangeError);
            expect(() => fromColumns({ s: hugeProxy }, { schema: [{ name: "s", type: "large_utf8" }] })).toThrow(RangeError);

            // Out-of-range BigInt throws RangeError instead of silent mod-2^64 wrap
            expect(() => fromColumns({ a: [1n << 64n] }, { schema: [{ name: "a", type: "int64" }] })).toThrow(RangeError);
            expect(() => fromColumns({ a: [1n << 63n] }, { schema: [{ name: "a", type: "int64" }] })).toThrow(RangeError);
            expect(() => fromColumns({ a: [-(1n << 63n) - 1n] }, { schema: [{ name: "a", type: "int64" }] })).toThrow(RangeError);
            expect(() => fromColumns({ a: [-1n] }, { schema: [{ name: "a", type: "uint64" }] })).toThrow(RangeError);
            expect(() => fromColumns({ a: [1n << 64n] }, { schema: [{ name: "a", type: "uint64" }] })).toThrow(RangeError);
            // Boundary BigInts succeed
            const okBig = fromColumns(
                { i: [-(1n << 63n), (1n << 63n) - 1n], u: [0n, (1n << 64n) - 1n] },
                { schema: [{ name: "i", type: "int64" }, { name: "u", type: "uint64" }] }
            );
            expect(okBig.toRows()).toEqual([
                { i: -(1n << 63n), u: 0n },
                { i: (1n << 63n) - 1n, u: (1n << 64n) - 1n },
            ]);

            // Empty Uint8Array(0) throws SyntaxError in readIPC and readStream
            await expect(readIPC(new Uint8Array(0))).toReject(SyntaxError);
            await expect(readStream(new Uint8Array(0))).toReject(SyntaxError);

            // Zero-row fromColumns validates column types and options.nulls
            expect(() => fromColumns({ a: new Float64Array(0) }, { schema: [{ name: "a", type: "int32" }] })).toThrow(TypeError);
            expect(() => fromColumns({ a: new Int32Array(0) }, { nulls: { a: "not-a-buffer" } })).toThrow(TypeError);

            // Hostile dict values getter detaching codes.buffer does not UAF
            if (typeof ArrayBuffer.prototype.transfer === "function") {
                const codes = new Int32Array([0, 1]);
                const vals = ["a", "b"];
                let detachRefused = false;
                const valsProxy = new Proxy(vals, {
                    get(target, prop, receiver) {
                        if (prop === "0" && codes.buffer.byteLength > 0) {
                            try { codes.buffer.transfer(); } catch (e) { detachRefused = e instanceof TypeError; }
                        }
                        return Reflect.get(target, prop, receiver);
                    },
                });
                const dt = fromColumns({ s: { codes, values: valsProxy } }, { schema: [{ name: "s", type: "utf8" }] });
                expect(dt.toColumns().s).toEqual(["a", "b"]);
                expect(detachRefused).toBe(true);
            }
        });
    });
}

await m.run();
