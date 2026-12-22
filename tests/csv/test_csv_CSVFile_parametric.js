// covers: contract dyna:csv.CSVFile -- CSVFile mutators and parseDataFrame against an in-memory table model
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as C from "dyna:csv";
import { Path } from "dyna:file";
import * as sys from "dyna:sys";

const t = suite("csv-file-parametric-CSVFile");
const DIR = (sys.getEnv("TMPDIR") || "/tmp") + "/csv-file-" + sys.pid();
const CELLS = ["", "a", "b,c", "q\"uote", "line\nbreak", " sp ", "é中", "0", "-1.5", "x;y"];
// one saved step: the operation and the words every choice inside it is taken from
const full = (next, n) => Array.from({ length: n }, () => CELLS[1 + (next() % (CELLS.length - 1))]);
const feed = (list) => { let i = 0; return () => list[i++ % list.length]; };

t.test("random mutation sequences leave the file equal to the model", (a) => {
    sys.exec("mkdir", ["-p", DIR]);
    for (const [i, words] of inputs("csv/file_sessions", sanScale(120, 25), (rng) => Array.from({ length: 400 }, () => rng.u32())).entries()) {
        const next32 = feed(words), int = (n) => (n <= 1 ? 0 : next32() % n);
        const f = new C.CSVFile(new Path(DIR + "/t" + i + ".csv"));
        let headers = Array.from({ length: 2 + int(3) }, (_, k) => "h" + k), rows = Array.from({ length: int(5) }, () => full(next32, headers.length)), next = headers.length;
        a.eq(f.create({ headers, rows }).rows, rows.length);
        const trace = [];
        for (let step = 0; step < 14; step++) {
            const op = int(6);
            try {
                if (op === 0) { const add = [full(next32, headers.length), full(next32, headers.length)]; f.addRow({ rows: add }); rows.push(...add); }
                else if (op === 1 && rows.length) { const r = int(rows.length), c = int(headers.length), v = CELLS[1 + int(CELLS.length - 1)]; f.updateCell({ row: r, column: headers[c], value: v }); rows[r][c] = v; }
                else if (op === 2 && rows.length) { const r = int(rows.length); a.eq(f.removeRow({ row: r }).totalRows, rows.length - 1); rows.splice(r, 1); }
                else if (op === 3) { const name = "h" + next++; f.addColumn({ column: name, defaultValue: "d" }); headers.push(name); rows.forEach((r) => r.push("d")); }
                else if (op === 4 && headers.length > 2) { const c = int(headers.length); f.removeColumn({ column: headers[c] }); headers.splice(c, 1); rows.forEach((r) => r.splice(c, 1)); }
                else if (op === 5) { const c = int(headers.length), name = "h" + next++; f.renameColumn({ oldName: headers[c], newName: name }); headers[c] = name; }
                else continue;
            } catch (e) { a.ok(false, "op " + op + " after " + trace + ": " + e.message); break; }
            trace.push(op);
            const got = f.read();
            a.deep(got.headers, headers, "headers after " + trace);
            a.deep(got.rows, rows, "rows after " + trace);
            const s = int(rows.length + 1), e = s + int(rows.length - s + 1);
            if (e > s) {
                a.deep(f.readRowRange({ start: s, end: e }).rows, rows.slice(s, e), "range " + s + ".." + e);
                a.deep(f.selectColumnRange({ columns: [headers[1], headers[0]], start: s, end: e }).rows, rows.slice(s, e).map((r) => [r[1], r[0]]));
                a.deep(f.readRowRange({ offset: s, limit: e - s }).rows, rows.slice(s, e), "offset/limit alias");
            }
        }
        f.close();
        a.eq(f.closed, true);
    }
});

await t.run();
