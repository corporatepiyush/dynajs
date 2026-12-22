// covers: contract dyna:csv.* -- function-level contract, RFC 4180 roundtrip property, stateful CSVFile model, CsvIndex, hostile args, and prototype integrity
import { describeModule, gen, match, verify } from "dyna:test";
import { parse, stringify, parseDataFrame, index, CSVFile } from "dyna:csv";
import { makeTempDir, removeAll, writeFile, exists } from "dyna:file";

const m = describeModule("dyna:csv");

const csvCellGen = {
    generate(rng) {
        const pool = [
            "", "a", "hello", "123", "3.14", "a,b", "say \"hi\"",
            "line1\nline2", "cr\rhere", "crlf\r\nend", "  padded  ",
            "café", "日本語", "comma, \"quote\"\nnewline",
        ];
        if (rng.bool(0.55)) return rng.pick(pool);
        return rng.ascii(0, 12);
    },
    shrink(v) {
        if (typeof v !== "string" || v.length === 0) return [];
        const out = [""];
        if (v.length > 1) out.push(v.slice(0, Math.floor(v.length / 2)), v.slice(1));
        return out;
    },
};

const csvMatrixGen = {
    generate(rng) {
        const cols = rng.int(1, 5);
        const rows = rng.int(1, 6);
        const table = [];
        for (let r = 0; r < rows; r++) {
            const row = [];
            for (let c = 0; c < cols; c++) row.push(csvCellGen.generate(rng));
            table.push(row);
        }
        return table;
    },
    shrink(mat) {
        if (!Array.isArray(mat) || mat.length <= 1) return [];
        return [mat.slice(0, 1), mat.slice(0, Math.floor(mat.length / 2))];
    },
};

function refStringify(rows, delim = ",", quote = "\"") {
    const esc = (cell) => {
        const s = cell === undefined ? "" : String(cell);
        if (s.includes(delim) || s.includes(quote) || s.includes("\n") || s.includes("\r")) {
            return quote + s.split(quote).join(quote + quote) + quote;
        }
        return s;
    };
    return rows.map((r) => r.map(esc).join(delim) + "\n").join("");
}

m.fn("parse", (t) => {
    t.it("parses RFC 4180 headers, quoted fields, embedded commas/quotes/newlines, CRLF, and strips BOM", (a) => {
        const text = "\uFEFFname,bio,score\r\n\"Ada, L.\",\"said \"\"hi\"\"\nline2\",99\r\nBob,plain,42\r\n";
        const tbl = parse(text);
        a.expect(tbl).toEqual({
            headers: ["name", "bio", "score"],
            rows: [
                ["Ada, L.", "said \"hi\"\nline2", "99"],
                ["Bob", "plain", "42"],
            ],
            totalRows: 2,
        });
    });

    t.it("returns empty table on empty text or BOM-only text", (a) => {
        a.expect(parse("")).toEqual({ headers: [], rows: [], totalRows: 0 });
        a.expect(parse("\uFEFF")).toEqual({ headers: [], rows: [], totalRows: 0 });
    });

    t.param("dialect and shaping matrix", [
        { text: "a;b\n1;2\n", opts: { delimiter: ";" }, headers: ["a", "b"], rows: [["1", "2"]] },
        { text: "a\tb\n1\t2\n", opts: { delimiter: "\t" }, headers: ["a", "b"], rows: [["1", "2"]] },
        { text: "a|b\n'x|y'|'z''w'\n", opts: { delimiter: "|", quote: "'" }, headers: ["a", "b"], rows: [["x|y", "z'w"]] },
        { text: "1,2\n3,4\n", opts: { hasHeader: false }, headers: [], rows: [["1", "2"], ["3", "4"]] },
        { text: "a,b,c\n1\n1,2,3,4,5\n", opts: {}, headers: ["a", "b", "c"], rows: [["1", "", ""], ["1", "2", "3"]] },
    ], (a, row) => {
        const res = parse(row.text, row.opts);
        a.expect(res.headers).toEqual(row.headers);
        a.expect(res.rows).toEqual(row.rows);
        a.expect(res.totalRows).toBe(row.rows.length);
    });

    t.it("enforces strict mode SyntaxError with 1-based row number and tolerates in non-strict mode", (a) => {
        const unterminated = "a,b\n\"unterminated,2";
        const trailing = "a,b\n\"ok\"garbage,2\n";
        a.expect(() => parse(unterminated, { strict: true })).toThrow({ type: SyntaxError, message: /2/ });
        a.expect(() => parse(trailing, { strict: true })).toThrow({ type: SyntaxError, message: /2/ });
        a.expect(parse(unterminated, { strict: false }).totalRows).toBe(1);
        a.expect(parse(trailing, { strict: false }).totalRows).toBeGreaterThanOrEqual(1);
    });

    t.it("rejects invalid option bags, unknown keys, null options, NUL bytes, and bad delimiters", (a) => {
        verify.boundaries(a, [
            () => parse("a,b\n1,2", { bogus: true }),
            () => parse("a,b\n1,2", null),
            () => parse("a,b\n1,2", { delimiter: ",," }),
            () => parse("a,b\n1,2", { delimiter: "\"" }),
            () => parse("a,b\n1,2", { delimiter: "\0" }),
            () => parse("a,b\n1,2", { quote: "," }),
            () => parse("a,b\n1,2", { delimiter: ";", quote: ";" }),
            () => parse("a,b\n1,2", { hasHeader: 1 }),
            () => parse("a,b\n1,2", { strict: "yes" }),
        ], (call) => {
            a.expect(call).toThrow(TypeError);
        });
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => parse(x));
        verify.hostileArgs(a, (x) => parse("a,b\n1,2\n", x));
        verify.prototypeIntegrity(a, () => {
            parse("a,b\n1,2\n3,4\n");
        });
    });
});

m.fn("stringify", (t) => {
    t.it("serializes positional rows, record rows, undefined/holes/null, and custom dialects", (a) => {
        a.expect(stringify([["a", "b"], [1, 2]])).toBe("a,b\n1,2\n");
        a.expect(stringify([{ x: "hi,there", y: 7 }, { x: "q\"u", y: null }])).toBe(
            "x,y\n\"hi,there\",7\n\"q\"\"u\",null\n"
        );
        a.expect(stringify([{ x: 1, y: 2 }], { hasHeader: false })).toBe("1,2\n");
        const sparse = new Array(3);
        sparse[0] = "k";
        sparse[2] = undefined;
        a.expect(stringify([sparse])).toBe("k,,\n");
        a.expect(stringify([["a;b", "c'd"]], { delimiter: ";", quote: "'" })).toBe("'a;b';'c''d'\n");
        a.expect(stringify([])).toBe("");
    });

    t.it("refuses mixed positional and object rows and invalid options", (a) => {
        a.expect(() => stringify([["a"], { a: 1 }])).toThrow(TypeError);
        a.expect(() => stringify([{ a: 1 }, ["a"]])).toThrow(TypeError);
        a.expect(() => stringify([["a"]], { unknownKey: 1 })).toThrow(TypeError);
    });

    t.property("RFC 4180 roundtrip: parse(stringify(rows), { hasHeader: false }) === rows",
        { seed: 20260418, trials: 80, shrink: true },
        [csvMatrixGen],
        (a, rows) => {
            const text = stringify(rows);
            const parsed = parse(text, { hasHeader: false, strict: true });
            a.deep(parsed.rows, rows);
        }
    );

    t.it("matches reference RFC 4180 serializer differentially", (a) => {
        verify.differential(a, {
            impl: (rows) => stringify(rows),
            oracle: (rows) => refStringify(rows),
            gen: csvMatrixGen,
            trials: 60,
            seed: 4242,
        });
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => stringify(x));
        verify.prototypeIntegrity(a, () => {
            stringify([{ a: "1", b: "2,3" }]);
        });
    });
});

m.fn("parseDataFrame", (t) => {
    t.it("infers f64 and str columns, supports forced dtypes, columns projection, offset, and limit", (a) => {
        const text = "\uFEFFid,score,tag,note\n1,9.5,alpha,ok\n2,,beta,0x10\n3,7.25,gamma,NaN\n";
        const df = parseDataFrame(text, {
            columns: ["tag", "id", "score", "note"],
            dtypes: { id: "i32", score: "f64", tag: "str" },
        });
        a.expect(df.COLUMNS).toEqual(["tag", "id", "score", "note"]);
        a.expect(df.ROWS).toBe(3);
        const cols = df.TO_COLUMNS();
        a.expect(Array.from(cols.id)).toEqual([1, 2, 3]);
        const scores = cols.score;
        a.expect(scores[0]).toBeCloseTo(9.5, 6);
        a.expect(scores[1]).toBeNaN();
        a.expect(scores[2]).toBeCloseTo(7.25, 6);

        const sliced = parseDataFrame(text, { offset: 1, limit: 1 });
        a.expect(sliced.ROWS).toBe(1);
    });

    t.it("handles header-only text as 0-row frame and rejects empty text, bad dtypes, unknown/dup columns, and strict errors", (a) => {
        const emptyFrame = parseDataFrame("a,b\n");
        a.expect(emptyFrame.ROWS).toBe(0);
        a.expect(emptyFrame.COLUMNS).toEqual(["a", "b"]);

        a.expect(() => parseDataFrame("")).toThrow(TypeError);
        a.expect(() => parseDataFrame("a,b\n1,2\n", { columns: ["missing"] })).toThrow(TypeError);
        a.expect(() => parseDataFrame("a,b\n1,2\n", { columns: ["a", "a"] })).toThrow(TypeError);
        a.expect(() => parseDataFrame("n\nnotnum\n", { dtypes: { n: "f64" } })).toThrow(TypeError);
        a.expect(() => parseDataFrame("n\n\n", { dtypes: { n: "i32" } })).toThrow(TypeError);
        a.expect(() => parseDataFrame("n\n2147483648\n", { dtypes: { n: "i32" } })).toThrow(TypeError);
        a.expect(() => parseDataFrame("a,b\n1\n", { strict: true })).toThrow(SyntaxError);
        a.expect(() => parseDataFrame("a,b\n\"unterminated", { strict: true })).toThrow(SyntaxError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => parseDataFrame(x));
        verify.prototypeIntegrity(a, () => {
            parseDataFrame("a,b\n1,2\n");
        });
    });
});

m.fn("index", (t) => {
    let dir;
    t.beforeAll(() => { dir = makeTempDir("dyna-csv-idx-"); });
    t.afterAll(() => { if (dir) removeAll(dir); });

    t.it("indexes string, Uint8Array, ArrayBuffer, and Path sources identically", (a) => {
        const text = "\uFEFFk,v\nalpha,10\nbeta,20\n";
        const bytes = new TextEncoder().encode(text);
        const p = dir.join("sample.csv");
        writeFile(p, text);

        const idxStr = index(text);
        const idxU8 = index(bytes);
        const idxAb = index(bytes.buffer);
        const idxPath = index(p);

        for (const ix of [idxStr, idxU8, idxAb, idxPath]) {
            a.expect(ix.headers).toEqual(["k", "v"]);
            a.expect(ix.rowCount).toBe(2);
            a.expect(ix.columnCount).toBe(2);
            a.expect(ix.get(0, "k")).toBe("alpha");
            a.expect(ix.get(1, 1)).toBe("20");
        }
    });

    t.it("takes a DataView as bytes (AllowSharedBufferSource); rejects invalid options and strict syntax errors", (a) => {
        const text = new TextEncoder().encode("a,b\n1,2\n");
        const dv = new DataView(text.buffer, text.byteOffset, text.byteLength);
        a.expect(() => index(dv)).not.toThrow();
        a.expect(index(dv).rows).toBe(index(text).rows);
        a.expect(() => index(5)).toThrow(TypeError);
        a.expect(() => index("a,b\n\"bad", { strict: true })).toThrow(SyntaxError);
        a.expect(() => index("a,b\n1,2\n", { bogus: 1 })).toThrow(TypeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => index(x));
        verify.prototypeIntegrity(a, () => {
            index("a,b\n1,2\n");
        });
    });
});

m.cls("CsvIndex", (c) => {
    const sample = "name,age,big,tag\nAlice,30,9007199254740991,eng\nBob,25,-42,ops\nCara,,0,eng\n";

    c.fn("headers", (t) => {
        t.it("returns header array or [] when hasHeader is false", (a) => {
            a.expect(index(sample).headers).toEqual(["name", "age", "big", "tag"]);
            a.expect(index("1,2\n3,4\n", { hasHeader: false }).headers).toEqual([]);
        });
    });

    c.fn("rowCount", (t) => {
        t.it("counts data rows excluding header", (a) => {
            a.expect(index(sample).rowCount).toBe(3);
            a.expect(index("1,2\n3,4\n", { hasHeader: false }).rowCount).toBe(2);
            a.expect(index("").rowCount).toBe(0);
        });
    });

    c.fn("columnCount", (t) => {
        t.it("reflects width fixed by first record", (a) => {
            a.expect(index(sample).columnCount).toBe(4);
            a.expect(index("").columnCount).toBe(0);
        });
    });

    c.fn("get", (t) => {
        t.it("fetches cells by index or header name and throws on invalid row/column", (a) => {
            const ix = index(sample);
            a.expect(ix.get(0, 0)).toBe("Alice");
            a.expect(ix.get(1, "age")).toBe("25");
            a.expect(ix.get(2, "age")).toBe("");
            a.expect(() => ix.get(-1, 0)).toThrow(RangeError);
            a.expect(() => ix.get(3, 0)).toThrow(RangeError);
            a.expect(() => ix.get(0, "unknown")).toThrow(TypeError);
            a.expect(() => ix.get(0, 99)).toThrow();
        });
    });

    c.fn("row", (t) => {
        t.it("returns padded/truncated row arrays and throws RangeError out of bounds", (a) => {
            const ix = index("a,b,c\n1\n1,2,3,4\n");
            a.expect(ix.row(0)).toEqual(["1", "", ""]);
            a.expect(ix.row(1)).toEqual(["1", "2", "3"]);
            a.expect(() => ix.row(-1)).toThrow(RangeError);
            a.expect(() => ix.row(2)).toThrow(RangeError);
        });
    });

    c.fn("column", (t) => {
        t.it("extracts string[], f64, i32, i64, and dict columns and rejects invalid coercions", (a) => {
            const ix = index(sample);
            a.expect(ix.column("name")).toEqual(["Alice", "Bob", "Cara"]);

            const f64 = ix.column("age", "f64");
            a.expect(f64).toBeInstanceOf(Float64Array);
            a.expect(f64[0]).toBe(30);
            a.expect(f64[1]).toBe(25);
            a.expect(f64[2]).toBeNaN();

            const i64 = ix.column("big", "i64");
            a.expect(i64).toBeInstanceOf(BigInt64Array);
            a.expect(i64[0]).toBe(9007199254740991n);
            a.expect(i64[1]).toBe(-42n);
            a.expect(i64[2]).toBe(0n);

            const dict = ix.column("tag", "dict");
            a.expect(dict.values).toEqual(["eng", "ops"]);
            a.expect(Array.from(dict.codes)).toEqual([0, 1, 0]);

            const ixInt = index("n\n10\n-20\n30\n");
            const i32 = ixInt.column(0, "i32");
            a.expect(i32).toBeInstanceOf(Int32Array);
            a.expect(Array.from(i32)).toEqual([10, -20, 30]);

            a.expect(() => ix.column("name", "f64")).toThrow(TypeError);
            a.expect(() => ix.column("age", "i32")).toThrow(TypeError);
            a.expect(() => ix.column("missing")).toThrow(TypeError);
        });
    });
});

m.cls("CSVFile", (c) => {
    let dir;
    c.beforeAll(() => { dir = makeTempDir("dyna-csv-file-spec-"); });
    c.afterAll(() => { if (dir) removeAll(dir); });

    c.fn("constructor", (t) => {
        t.it("binds a Path lazily without creating a file on disk and rejects hostile args", (a) => {
            const p = dir.join("lazy.csv");
            const f = new CSVFile(p);
            a.expect(exists(p)).toBe(false);
            a.expect(f.closed).toBe(false);
            f.close();
            verify.hostileArgs(a, (x) => new CSVFile(x));
        });
    });

    c.fn("create", (t) => {
        t.it("creates a CSV file, enforces overwrite=false, validates headers and row widths", (a) => {
            const p = dir.join("create.csv");
            const f = new CSVFile(p);
            const res = f.create({ headers: ["id", "name"], rows: [[1, "Ada"], [2, "Bob"]] });
            a.expect(res.rows).toBe(2);
            a.expect(exists(p)).toBe(true);
            a.expect(() => f.create({ headers: ["x"] })).toThrow();
            const ow = f.create({ headers: ["k"], rows: [["v"]], overwrite: true });
            a.expect(ow.rows).toBe(1);
            a.expect(f.read().headers).toEqual(["k"]);

            const bad = new CSVFile(dir.join("bad_create.csv"));
            a.expect(() => bad.create({ headers: [] })).toThrow();
            const holeHeaders = ["a", , "c"];
            a.expect(() => bad.create({ headers: holeHeaders })).toThrow(TypeError);
            a.expect(() => bad.create({ headers: ["a", "b"], rows: [["only1"]] })).toThrow();
            f.close();
            bad.close();
        });
    });

    c.fn("read", (t) => {
        t.it("reads full table, supports offset/limit/columns projection and custom input dialect", (a) => {
            const p = dir.join("read.csv");
            const f = new CSVFile(p);
            f.create({
                headers: ["a", "b", "c"],
                rows: [["1", "2", "3"], ["4", "5", "6"], ["7", "8", "9"]],
            });
            a.expect(f.read()).toEqual({
                headers: ["a", "b", "c"],
                rows: [["1", "2", "3"], ["4", "5", "6"], ["7", "8", "9"]],
                totalRows: 3,
            });
            const page = f.read({ offset: 1, limit: 1, columns: ["c", "a"] });
            a.expect(page).toEqual({
                headers: ["c", "a"],
                rows: [["6", "4"]],
                totalRows: 3,
            });
            a.expect(() => f.read({ columns: ["nope"] })).toThrow();
            f.close();

            const semi = dir.join("semi.csv");
            writeFile(semi, "x;y\n1;2\n");
            const fs = new CSVFile(semi);
            a.expect(fs.read({ delimiter: ";" }).rows).toEqual([["1", "2"]]);
            fs.close();
        });
    });

    c.fn("addRow", (t) => {
        t.it("appends positional rows, object rows, and bare single array (truncated to header width)", (a) => {
            const f = new CSVFile(dir.join("addrow.csv"));
            f.create({ headers: ["a", "b"], rows: [["1", "2"]] });
            a.expect(f.addRow({ rows: [["3", "4"]] })).toEqual({ added: 1, totalRows: 2 });
            a.expect(f.addRow({ rows: [{ b: "6", a: "5" }] })).toEqual({ added: 1, totalRows: 3 });
            a.expect(f.addRow(["7", "8", "extra_ignored"])).toEqual({ added: 1, totalRows: 4 });
            a.expect(f.read().rows).toEqual([["1", "2"], ["3", "4"], ["5", "6"], ["7", "8"]]);
            verify.hostileArgs(a, (x) => f.addRow(x));
            f.close();
        });
    });

    c.fn("updateCell", (t) => {
        t.it("updates a cell by column name or columnIndex and rejects out-of-range coordinates", (a) => {
            const f = new CSVFile(dir.join("updatecell.csv"));
            f.create({ headers: ["k", "v"], rows: [["a", "1"], ["b", "2"]] });
            a.expect(f.updateCell({ row: 0, column: "v", value: "10" })).toEqual({ row: 0, column: "v", value: "10" });
            a.expect(f.updateCell({ row: 1, columnIndex: 0, value: "B" })).toEqual({ row: 1, column: "k", value: "B" });
            a.expect(f.read().rows).toEqual([["a", "10"], ["B", "2"]]);
            a.expect(() => f.updateCell({ row: 5, column: "v", value: "x" })).toThrow();
            a.expect(() => f.updateCell({ row: 0, column: "missing", value: "x" })).toThrow();
            f.close();
        });
    });

    c.fn("removeRow", (t) => {
        t.it("removes row at index and rejects out-of-range index", (a) => {
            const f = new CSVFile(dir.join("removerow.csv"));
            f.create({ headers: ["x"], rows: [["r0"], ["r1"], ["r2"]] });
            a.expect(f.removeRow({ row: 1 })).toEqual({ removed: 1, totalRows: 2 });
            a.expect(f.read().rows).toEqual([["r0"], ["r2"]]);
            a.expect(() => f.removeRow({ row: 9 })).toThrow();
            f.close();
        });
    });

    c.fn("addColumn", (t) => {
        t.it("appends a column filled with defaultValue and rejects duplicates", (a) => {
            const f = new CSVFile(dir.join("addcol.csv"));
            f.create({ headers: ["a"], rows: [["1"], ["2"]] });
            a.expect(f.addColumn({ column: "b", defaultValue: "0" })).toEqual({ column: "b", totalColumns: 2 });
            a.expect(f.read()).toEqual({ headers: ["a", "b"], rows: [["1", "0"], ["2", "0"]], totalRows: 2 });
            a.expect(() => f.addColumn({ column: "b" })).toThrow();
            f.close();
        });
    });

    c.fn("removeColumn", (t) => {
        t.it("drops a column by name or columnIndex and rejects unknown column", (a) => {
            const f = new CSVFile(dir.join("remcol.csv"));
            f.create({ headers: ["a", "b", "c"], rows: [["1", "2", "3"]] });
            a.expect(f.removeColumn({ column: "b" })).toEqual({ removedIndex: 1, totalColumns: 2 });
            a.expect(f.removeColumn({ columnIndex: 0 })).toEqual({ removedIndex: 0, totalColumns: 1 });
            a.expect(f.read()).toEqual({ headers: ["c"], rows: [["3"]], totalRows: 1 });
            a.expect(() => f.removeColumn({ column: "nope" })).toThrow();
            f.close();
        });
    });

    c.fn("renameColumn", (t) => {
        t.it("renames a column, allows same-name no-op, and rejects unknown or colliding names", (a) => {
            const f = new CSVFile(dir.join("rencol.csv"));
            f.create({ headers: ["a", "b"], rows: [["1", "2"]] });
            a.expect(f.renameColumn({ oldName: "a", newName: "alpha" })).toEqual({ oldName: "a", newName: "alpha" });
            a.expect(f.renameColumn({ oldName: "b", newName: "b" })).toEqual({ oldName: "b", newName: "b" });
            a.expect(f.read().headers).toEqual(["alpha", "b"]);
            a.expect(() => f.renameColumn({ oldName: "alpha", newName: "b" })).toThrow();
            a.expect(() => f.renameColumn({ oldName: "missing", newName: "z" })).toThrow();
            f.close();
        });
    });

    c.fn("readColumnValuesRange", (t) => {
        t.it("reads column slices via start/end or offset/limit and rejects mixing both forms", (a) => {
            const f = new CSVFile(dir.join("colrange.csv"));
            f.create({ headers: ["k", "v"], rows: [["a", "10"], ["b", "20"], ["c", "30"], ["d", "40"]] });
            a.expect(f.readColumnValuesRange({ column: "v", start: 1, end: 3 })).toEqual(["20", "30"]);
            a.expect(f.readColumnValuesRange({ column: "k", offset: 2, limit: 2 })).toEqual(["c", "d"]);
            a.expect(() => f.readColumnValuesRange({ column: "k", start: 0, offset: 0 })).toThrow(TypeError);
            f.close();
        });
    });

    c.fn("readRowRange", (t) => {
        t.it("reads row windows via default, start/end, or offset/limit and rejects mixing both forms", (a) => {
            const f = new CSVFile(dir.join("rowrange.csv"));
            f.create({ headers: ["x", "y"], rows: [["1", "a"], ["2", "b"], ["3", "c"]] });
            a.expect(f.readRowRange()).toEqual({ headers: ["x", "y"], rows: [["1", "a"]] });
            a.expect(f.readRowRange({ start: 1, end: 3 })).toEqual({ headers: ["x", "y"], rows: [["2", "b"], ["3", "c"]] });
            a.expect(f.readRowRange({ offset: 1, limit: 1 })).toEqual({ headers: ["x", "y"], rows: [["2", "b"]] });
            a.expect(() => f.readRowRange({ start: 0, limit: 1 })).toThrow(TypeError);
            f.close();
        });
    });

    c.fn("selectColumnRange", (t) => {
        t.it("projects selected columns over a window and rejects mixing start/end with offset/limit", (a) => {
            const f = new CSVFile(dir.join("selcolrange.csv"));
            f.create({ headers: ["a", "b", "c"], rows: [["1", "2", "3"], ["4", "5", "6"], ["7", "8", "9"]] });
            a.expect(f.selectColumnRange({ columns: ["c", "a"], start: 0, end: 2 })).toEqual({
                columns: ["c", "a"],
                rows: [["3", "1"], ["6", "4"]],
            });
            a.expect(f.selectColumnRange({ columns: ["b"], offset: 1, limit: 2 })).toEqual({
                columns: ["b"],
                rows: [["5"], ["8"]],
            });
            a.expect(() => f.selectColumnRange({ columns: ["a"], end: 2, offset: 0 })).toThrow(TypeError);
            f.close();
        });
    });

    c.fn("rows", (t) => {
        t.it("streams batches asynchronously and snapshots file state at first next()", async (a) => {
            const f = new CSVFile(dir.join("stream.csv"));
            f.create({
                headers: ["id"],
                rows: [["0"], ["1"], ["2"], ["3"], ["4"]],
            });
            const batches = [];
            const it = f.rows({ batch: 2 });
            const first = await it.next();
            a.expect(first.done).toBe(false);
            batches.push(first.value);
            // Mutate file after first next(); iterator must keep original snapshot.
            f.addRow(["999"]);
            for await (const b of it) batches.push(b);
            a.expect(batches).toEqual([
                { headers: ["id"], rows: [["0"], ["1"]], offset: 0, totalRows: 5 },
                { headers: ["id"], rows: [["2"], ["3"]], offset: 2, totalRows: 5 },
                { headers: ["id"], rows: [["4"]], offset: 4, totalRows: 5 },
            ]);
            f.close();
        });
    });

    c.fn("toDataFrame", (t) => {
        t.it("reads file into DataFrame matching parseDataFrame options", (a) => {
            const f = new CSVFile(dir.join("todf.csv"));
            f.create({ headers: ["id", "val"], rows: [[1, "10.5"], [2, "20.5"]] });
            const df = f.toDataFrame({ dtypes: { id: "i32", val: "f64" } });
            a.expect(df.ROWS).toBe(2);
            const cols = df.TO_COLUMNS();
            a.expect(Array.from(cols.id)).toEqual([1, 2]);
            a.expect(Array.from(cols.val)).toEqual([10.5, 20.5]);
            f.close();
        });
    });

    c.fn("close", (t) => {
        t.it("marks handle closed and is idempotent", (a) => {
            const f = new CSVFile(dir.join("close.csv"));
            a.expect(f.closed).toBe(false);
            f.close();
            a.expect(f.closed).toBe(true);
            f.close();
            a.expect(f.closed).toBe(true);
        });
    });

    c.fn("dispose", (t) => {
        t.it("closes handle via dispose()", (a) => {
            const f = new CSVFile(dir.join("dispose.csv"));
            f.dispose();
            a.expect(f.closed).toBe(true);
        });
    });

    c.fn("closed", (t) => {
        t.it("reflects open/closed lifecycle state", (a) => {
            const f = new CSVFile(dir.join("closed.csv"));
            a.expect(f.closed).toBe(false);
            f.close();
            a.expect(f.closed).toBe(true);
        });
    });

    c.fn("Symbol.dispose", (t) => {
        t.it("supports explicit resource management via Symbol.dispose", (a) => {
            let ref;
            {
                using f = new CSVFile(dir.join("symdispose.csv"));
                ref = f;
                a.expect(f.closed).toBe(false);
            }
            a.expect(ref.closed).toBe(true);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("verifies stateful CSVFile mutations against an in-memory table model", (a) => {
            const smDir = makeTempDir("dyna-csv-sm-");
            let seq = 0;
            const opened = [];
            try {
                verify.stateMachine(a, {
                    create() {
                        const f = new CSVFile(smDir.join(`t_${seq++}.csv`));
                        f.create({ headers: ["c0", "c1"], rows: [["init0", "init1"]] });
                        opened.push(f);
                        return f;
                    },
                    model() {
                        return { headers: ["c0", "c1"], rows: [["init0", "init1"]], nextCol: 2 };
                    },
                    trials: 8,
                    steps: 16,
                    seed: 9001,
                    commands: [
                        {
                            name: "addRow",
                            run(sut, ref, rng, asrt) {
                                const row = ref.headers.map((_, i) => `v${rng.int(0, 50)}_${i}`);
                                const res = sut.addRow({ rows: [row] });
                                ref.rows.push(row);
                                asrt.eq(res.added, 1);
                                asrt.eq(res.totalRows, ref.rows.length);
                            },
                        },
                        {
                            name: "updateCell",
                            run(sut, ref, rng, asrt) {
                                if (ref.rows.length === 0) return;
                                const r = rng.int(0, ref.rows.length - 1);
                                const ci = rng.int(0, ref.headers.length - 1);
                                const val = rng.bool(0.3) ? `q,"${rng.int(0, 9)}"` : `u${rng.int(0, 99)}`;
                                const res = sut.updateCell({ row: r, column: ref.headers[ci], value: val });
                                ref.rows[r][ci] = val;
                                asrt.eq(res.value, val);
                            },
                        },
                        {
                            name: "removeRow",
                            run(sut, ref, rng, asrt) {
                                if (ref.rows.length === 0) return;
                                const r = rng.int(0, ref.rows.length - 1);
                                const res = sut.removeRow({ row: r });
                                ref.rows.splice(r, 1);
                                asrt.eq(res.removed, r);
                                asrt.eq(res.totalRows, ref.rows.length);
                            },
                        },
                        {
                            name: "addColumn",
                            run(sut, ref, rng, asrt) {
                                if (ref.headers.length >= 6) return;
                                const name = `c${ref.nextCol++}`;
                                const def = `d${rng.int(0, 9)}`;
                                const res = sut.addColumn({ column: name, defaultValue: def });
                                ref.headers.push(name);
                                for (const row of ref.rows) row.push(def);
                                asrt.eq(res.totalColumns, ref.headers.length);
                            },
                        },
                        {
                            name: "removeColumn",
                            run(sut, ref, rng, asrt) {
                                if (ref.headers.length <= 1) return;
                                const ci = rng.int(0, ref.headers.length - 1);
                                const res = sut.removeColumn({ columnIndex: ci });
                                ref.headers.splice(ci, 1);
                                for (const row of ref.rows) row.splice(ci, 1);
                                asrt.eq(res.removedIndex, ci);
                                asrt.eq(res.totalColumns, ref.headers.length);
                            },
                        },
                        {
                            name: "renameColumn",
                            run(sut, ref, rng, asrt) {
                                const ci = rng.int(0, ref.headers.length - 1);
                                const oldName = ref.headers[ci];
                                const newName = `r${ref.nextCol++}`;
                                const res = sut.renameColumn({ oldName, newName });
                                ref.headers[ci] = newName;
                                asrt.eq(res.newName, newName);
                            },
                        },
                    ],
                    invariant(sut, ref, asrt) {
                        const got = sut.read();
                        asrt.deep(got.headers, ref.headers);
                        asrt.deep(got.rows, ref.rows);
                        asrt.eq(got.totalRows, ref.rows.length);
                    },
                });
            } finally {
                for (const f of opened) {
                    try { f.close(); } catch {}
                }
                removeAll(smDir);
            }
        });

        t.it("rejects operations after close() and tolerates double close()", (a) => {
            const cDir = makeTempDir("dyna-csv-close-");
            try {
                const p = cDir.join("closed.csv");
                writeFile(p, "a,b\n1,2\n");
                const f = new CSVFile(p);
                a.expect(f.read().totalRows).toBe(1);
                f.close();
                f.close();
                a.expect(() => f.read()).toThrow(Error);
                a.expect(() => f.appendRow({ values: ["3", "4"] })).toThrow(Error);
            } finally {
                removeAll(cDir);
            }
        });
    });
});

m.run();
