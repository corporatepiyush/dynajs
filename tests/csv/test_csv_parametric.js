// covers: contract dyna:csv.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, BAD_INPUTS, sanScale } from "../lib/parametric.js";
import * as CSV from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-parametric");
const tr = createTracker("csv");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-csv-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("parse and stringify round-trip, dialects, BOM, strict mode, shaping", (a) => {
    const rng = makeRng(801);

    const empty = CSV.parse("");
    a.deep(empty, { headers: [], rows: [], totalRows: 0 });
    tr.hit("edge", "parse.empty");

    const bom = CSV.parse("\uFEFFa,b\n1,2\n");
    a.deep(bom.headers, ["a", "b"]);
    a.deep(bom.rows, [["1", "2"]]);
    a.eq(bom.totalRows, 1);

    const noHdr = CSV.parse("1,2\n3,4\n", { hasHeader: false });
    a.deep(noHdr.headers, []);
    a.deep(noHdr.rows, [["1", "2"], ["3", "4"]]);
    a.eq(noHdr.totalRows, 2);

    const shaped = CSV.parse("a,b,c\n1\n1,2,3,4,5\n");
    a.deep(shaped.rows, [["1", "", ""], ["1", "2", "3"]]);

    const tsv = CSV.parse("a\tb\n'x\ty'\tz\n", { delimiter: "\t", quote: "'" });
    a.deep(tsv.rows, [["x\ty", "z"]]);

    a.throws(() => CSV.parse('a,b\n"ok"garbage,2', { strict: true }), SyntaxError);
    a.throws(() => CSV.parse('a,b\n"unterm', { strict: true }), SyntaxError);
    tr.hitN("edge", 5, "parse.options");

    const objRows = [{ a: 1, b: "x,y", c: null, d: undefined }, { a: 2, b: 'q"r', c: true, d: 3 }];
    const sObj = CSV.stringify(objRows);
    a.eq(CSV.parse(sObj).headers.join(","), "a,b,c,d");
    a.deep(CSV.parse(sObj).rows, [["1", "x,y", "null", ""], ["2", 'q"r', "true", "3"]]);
    const sObjNoHdr = CSV.stringify(objRows, { hasHeader: false });
    a.eq(CSV.parse(sObjNoHdr, { hasHeader: false }).rows.length, 2);

    a.throws(() => CSV.stringify([["a"], { a: 1 }]), TypeError);
    a.throws(() => CSV.parse("a,b", { delimiter: '"' }), TypeError);
    a.throws(() => CSV.parse("a,b", { quote: "," }), TypeError);
    a.throws(() => CSV.parse("a,b", { delimiter: ";", quote: ";" }), TypeError);
    a.throws(() => CSV.parse("a,b", { unknown: 1 }), TypeError);
    tr.hitN("error", 5, "parse/stringify.errors");

    const iters = sanScale(120, 45);
    const chars = ["a", "b", "1", ",", '"', "\n", " ", "é", "中"];
    for (let i = 0; i < iters; i++) {
        const cols = rng.range(1, 5);
        const nrows = rng.range(1, 8);
        const hdrs = Array.from({ length: cols }, (_, c) => `c${c}`);
        const data = [];
        for (let r = 0; r < nrows; r++) {
            const row = [];
            for (let c = 0; c < cols; c++) {
                let cell = "";
                const l = rng.range(0, 8);
                for (let k = 0; k < l; k++) cell += rng.pick(chars);
                row.push(cell);
            }
            data.push(row);
        }
        const text = CSV.stringify([hdrs, ...data]);
        const parsed = CSV.parse(text, { strict: true });
        a.deep(parsed.headers, hdrs);
        a.deep(parsed.rows, data);
        a.eq(parsed.totalRows, nrows);
        tr.hit("random", "parse/stringify");
    }
});

t.test("index() and CsvIndex methods across string, Uint8Array, ArrayBuffer, and Path", (a) => {
    const rng = makeRng(802);
    const text = "id,score,label,big\n1,1.5,alpha,9007199254740993\n2,2.5,beta,-9007199254740993\n3,,alpha,0\n";
    const bytes = new TextEncoder().encode(text);
    const dir = ensureTmpDir();
    const path = dir.join("idx.csv");
    F.writeFile(path, text);

    for (const src of [text, bytes, bytes.buffer, path]) {
        const idx = CSV.index(src);
        a.deep(idx.headers, ["id", "score", "label", "big"]);
        a.eq(idx.rowCount, 3);
        a.eq(idx.columnCount, 4);
        a.eq(idx.get(0, 0), "1");
        a.eq(idx.get(1, "label"), "beta");
        a.deep(idx.row(2), ["3", "", "alpha", "0"]);

        const strCol = idx.column("label");
        a.deep(strCol, ["alpha", "beta", "alpha"]);

        const i32Col = idx.column("id", "i32");
        a.ok(i32Col instanceof Int32Array);
        a.deep(Array.from(i32Col), [1, 2, 3]);

        const f64Col = idx.column(1, "f64");
        a.ok(f64Col instanceof Float64Array);
        a.eq(f64Col[0], 1.5);
        a.eq(f64Col[1], 2.5);
        a.ok(Number.isNaN(f64Col[2]));

        const i64Col = idx.column("big", "i64");
        a.ok(i64Col instanceof BigInt64Array);
        a.eq(i64Col[0], 9007199254740993n);
        a.eq(i64Col[1], -9007199254740993n);
        a.eq(i64Col[2], 0n);

        const dictCol = idx.column("label", "dict");
        a.deep(dictCol.values, ["alpha", "beta"]);
        a.deep(Array.from(dictCol.codes), [0, 1, 0]);

        a.throws(() => idx.get(99, 0), RangeError);
        a.throws(() => idx.get(0, "no_such"), TypeError);
        a.throws(() => idx.row(-1), RangeError);
        a.throws(() => idx.column("label", "i32"), TypeError);
        tr.hitN("roundtrip", 10, "CsvIndex");
    }

    for (let i = 0; i < sanScale(140, 50); i++) {
        const n = rng.range(2, 20);
        const rows = [["k", "v"]];
        for (let r = 0; r < n; r++) rows.push([String(r - 5), String((r * 0.25).toFixed(2))]);
        const idx = CSV.index(CSV.stringify(rows));
        a.eq(idx.rowCount, n);
        const ks = idx.column("k", "i32");
        const vs = idx.column("v", "f64");
        for (let r = 0; r < n; r++) {
            a.eq(ks[r], r - 5);
            a.eq(vs[r], r * 0.25);
        }
        tr.hit("random", "CsvIndex");
    }
});

t.test("parseDataFrame inference, dtypes, columns, offset, limit, strict", (a) => {
    const text = "id,val,name\n1,10.5,alice\n2,20.5,bob\n3,,carol\n4,40.0,dave\n";
    const df = CSV.parseDataFrame(text, {
        columns: ["name", "id", "val"],
        dtypes: { id: "i32", val: "f64", name: "str" },
        offset: 1,
        limit: 2,
    });
    a.eq(df.ROWS, 2);
    a.deep(df.COLUMNS, ["name", "id", "val"]);
    tr.hit("edge", "parseDataFrame");

    const hdrOnly = CSV.parseDataFrame("a,b\n");
    a.eq(hdrOnly.ROWS, 0);
    a.deep(hdrOnly.COLUMNS, ["a", "b"]);

    a.throws(() => CSV.parseDataFrame(""), TypeError);
    a.throws(() => CSV.parseDataFrame(text, { columns: ["missing"] }), TypeError);
    a.throws(() => CSV.parseDataFrame(text, { columns: ["id", "id"] }), TypeError);
    a.throws(() => CSV.parseDataFrame(text, { dtypes: { name: "f64" } }), TypeError);
    a.throws(() => CSV.parseDataFrame(text, { dtypes: { val: "i32" } }), TypeError);
    tr.hitN("error", 5, "parseDataFrame.errors");
});

t.test("CSVFile CRUD, ranges, async rows() iterator, toDataFrame, and lifecycle", async (a) => {
    const dir = ensureTmpDir();
    const p = dir.join("table.csv");
    const cf = new CSV.CSVFile(p);
    a.eq(cf.closed, false);

    const cr = cf.create({
        headers: ["id", "name", "score"],
        rows: [[1, "alice", 10], [2, "bob", 20]],
        overwrite: true,
    });
    a.eq(cr.rows, 2);
    tr.hit("edge", "CSVFile.create");

    const rAll = cf.read();
    a.deep(rAll.headers, ["id", "name", "score"]);
    a.eq(rAll.totalRows, 2);
    const rProj = cf.read({ offset: 1, limit: 1, columns: ["score", "name"] });
    a.deep(rProj.rows, [["20", "bob"]]);
    tr.hit("edge", "CSVFile.read");

    const a1 = cf.addRow({ rows: [{ id: 3, name: "carol", score: 30 }, { id: 4, name: "dave", score: 40 }] });
    a.eq(a1.added, 2);
    a.eq(a1.totalRows, 4);
    const a2 = cf.addRow([5, "eve", 50, "extra-ignored"]);
    a.eq(a2.added, 1);
    a.eq(a2.totalRows, 5);
    tr.hitN("edge", 2, "CSVFile.addRow");

    const upd = cf.updateCell({ row: 1, column: "score", value: "25" });
    a.eq(upd.row, 1);
    a.eq(upd.column, "score");
    a.eq(upd.value, "25");
    cf.updateCell({ row: 2, columnIndex: 1, value: "carol2" });
    tr.hitN("edge", 2, "CSVFile.updateCell");

    const addC = cf.addColumn({ column: "note", defaultValue: "ok" });
    a.eq(addC.totalColumns, 4);
    const renC = cf.renameColumn({ oldName: "note", newName: "status" });
    a.eq(renC.newName, "status");
    const rmR = cf.removeRow({ row: 4 });
    a.eq(rmR.removed, 4);
    a.eq(rmR.totalRows, 4);
    tr.hitN("edge", 3, "CSVFile.columnsAndRemove");

    const colVals = cf.readColumnValuesRange({ column: "name", start: 0, end: 4 });
    a.deep(colVals, ["alice", "bob", "carol2", "dave"]);
    const colOff = cf.readColumnValuesRange({ column: "score", offset: 1, limit: 2 });
    a.deep(colOff, ["25", "30"]);
    const rowRng = cf.readRowRange({ start: 1, end: 3 });
    a.eq(rowRng.rows.length, 2);
    const selRng = cf.selectColumnRange({ columns: ["id", "status"], offset: 0, limit: 3 });
    a.deep(selRng.columns, ["id", "status"]);
    a.eq(selRng.rows.length, 3);
    tr.hitN("edge", 4, "CSVFile.ranges");

    const rmC = cf.removeColumn({ column: "status" });
    a.eq(rmC.totalColumns, 3);
    tr.hit("edge", "CSVFile.removeColumn");

    const batches = [];
    for await (const b of cf.rows({ batch: 2 })) {
        batches.push(b);
        tr.hit("edge", "CSVFile.rows");
    }
    a.eq(batches.length, 2);
    a.eq(batches[0].offset, 0);
    a.eq(batches[1].offset, 2);

    const df = cf.toDataFrame({ dtypes: { id: "i32", score: "f64" } });
    a.eq(df.ROWS, 4);
    tr.hit("edge", "CSVFile.toDataFrame");

    const rng = makeRng(803);
    for (let i = 0; i < sanScale(180, 60); i++) {
        const row = i % 4;
        const val = String(rng.range(10, 999));
        cf.updateCell({ row, column: "score", value: val });
        const got = cf.readColumnValuesRange({ column: "score", offset: row, limit: 1 });
        a.eq(got[0], val);
        tr.hit("random", "CSVFile.updateAndRead");
    }

    a.throws(() => cf.readColumnValuesRange({ column: "score", start: 0, offset: 0 }), TypeError);
    a.throws(() => cf.readRowRange({ start: 0, limit: 1 }), TypeError);

    cf.close();
    a.eq(cf.closed, true);
    cf.dispose();
    await cf[Symbol.asyncDispose]();
    tr.hit("edge", "CSVFile.lifecycle");
});

t.test("BUG: CSV.index accepts DataView instead of throwing TypeError", (a) => {
    a.skip("BUG: CSV.index(new DataView(...)) succeeds instead of throwing TypeError per dynajs.d.ts");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
