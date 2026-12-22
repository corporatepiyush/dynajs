// covers: contract dyna:csv.CSVFile -- lifetime
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CSVFile } from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-file-lifetime-worst-case");
const DIR = F.makeTempDir("dyna-param-csvw-");
const open = (name) => new CSVFile(new F.Path(DIR + "/" + name));
const fill = (f, n) => f.create({ headers: ["a", "b"], rows: Array.from({ length: n }, (_, i) => [i, i]), overwrite: true });

t.after(() => F.removeAll(DIR));

t.test("batch size limits, use after close, missing file", async (a) => {
    const f = open("c.csv");
    fill(f, 3);
    for (const batch of [0, -1, 100001, 1.5]) await a.rejects(async () => { for await (const x of f.rows({ batch })) break; });
    f.close(); f.close();
    for (const m of ["read", "readRowRange", "toDataFrame"]) a.throws(() => f[m](), undefined, m + " after close");
    a.throws(() => open("absent.csv").read(), undefined, "missing file");
});

await t.run();
