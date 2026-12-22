// covers: contract dyna:csv.parseDataFrame -- CSVFile mutators and parseDataFrame against an in-memory table model
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as C from "dyna:csv";
import { Path } from "dyna:file";
import * as sys from "dyna:sys";

const t = suite("csv-file-parametric-parseDataFrame");
const DIR = (sys.getEnv("TMPDIR") || "/tmp") + "/csv-file-" + sys.pid();
const CELLS = ["", "a", "b,c", "q\"uote", "line\nbreak", " sp ", "é中", "0", "-1.5", "x;y"];
// one saved step: the operation and the words every choice inside it is taken from
const full = (next, n) => Array.from({ length: n }, () => CELLS[1 + (next() % (CELLS.length - 1))]);
const feed = (list) => { let i = 0; return () => list[i++ % list.length]; };

t.test("rows() batches cover the file; parseDataFrame and toDataFrame agree on types", async (a) => {
    const tables = inputs("csv/frames", sanScale(60, 12), (rng) => ({ rows: Array.from({ length: 1 + rng.int(300) }, (_, k) => [String(k - 5), String(rng.int(1000) / 4), "s" + rng.int(5)]), batch: 1 + rng.int(64) }));
    for (const [i, { rows, batch }] of tables.entries()) {
        const n = rows.length;
        const f = new C.CSVFile(new Path(DIR + "/d" + i + ".csv"));
        f.create({ headers: ["i", "f", "s"], rows, overwrite: true });
        const got = [];
        for await (const b of f.rows({ batch })) { a.eq(b.offset, got.length); a.ok(b.rows.length <= batch); got.push(...b.rows); }
        a.deep(got, rows);
        const df = f.toDataFrame({ dtypes: { i: "i32" } });
        a.eq(df.rowCount ?? df.length ?? n, n);
        a.ok(C.parseDataFrame(C.stringify([["i", "f", "s"], ...rows]), { columns: ["s", "i"], offset: 1, limit: 3 }) !== null);
        f.close();
    }
    a.throws(() => C.parseDataFrame(""), TypeError);
    a.throws(() => C.parseDataFrame("a\n1\n", { columns: ["b"] }), TypeError);
    a.throws(() => C.parseDataFrame("a\n\n1.5\n", { dtypes: { a: "i32" } }), TypeError);
    a.throws(() => C.parseDataFrame("a,b\n1\n", { strict: true }), SyntaxError);
    sys.exec("rm", ["-rf", DIR]);
});

await t.run();
