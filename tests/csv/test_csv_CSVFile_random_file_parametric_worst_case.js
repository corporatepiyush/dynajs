// covers: contract dyna:csv.CSVFile -- random file
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError } from "../lib/worstcase.js";
import { CSVFile } from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-file-random-file-worst-case");
const DIR = F.makeTempDir("dyna-param-csvw-");
const open = (name) => new CSVFile(new F.Path(DIR + "/" + name));
const fill = (f, n) => f.create({ headers: ["a", "b"], rows: Array.from({ length: n }, (_, i) => [i, i]), overwrite: true });

t.after(() => F.removeAll(DIR));

t.test("random bytes as a file read or throw, never crash", (a) => {
    for (const s of inputs("csv_file/soup", sanScale(400, 80), (rng) => {
        const A = ["a", ",", "\"", "\n", "\r", " ", "é", "\0", ";", "\uFEFF"], H = [""];
        let s = H[rng.int(H.length)];
        for (let n = 0 + rng.int(60); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) {
        F.writeFile(DIR + "/r.csv", s);
        const f = open("r.csv");
        for (const op of [() => f.read(), () => f.read({ strict: true }), () => f.addColumn({ column: "n" + i }), () => f.removeRow({ row: 0 }), () => f.toDataFrame()]) returnsOrThrowsError(a, op, JSON.stringify(s));
        f.close();
    }
});

await t.run();
