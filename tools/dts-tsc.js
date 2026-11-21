import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { makeDirQuiet, readOrNull, statOk } from "../tests/lib/sysio.js";
import { system } from "../tests/lib/sysio.js";

const CASES = [
    { dts: "src/modules/docdb/docdb.d.ts", deps: ["src/modules/serialize/serialize.d.ts"], test: "tests/types/docdb/docdb_types.ts" },
];
const TSC = ["/opt/homebrew/bin/tsc", "/usr/local/bin/tsc", "/usr/bin/tsc"].find((p) => statOk(p));
if (!TSC) { print("dts-tsc: SKIP (tsc not installed) ALL-SKIP"); sys.exit(0); }
const cwd = sys.cwd();
const dir = cwd + "/.obj-dts-tsc";
makeDirQuiet(dir, 0o755);
let bad = 0;
for (const c of CASES) {
    const cfg = { compilerOptions: { strict: true, noEmit: true, target: "es2022", module: "es2022", moduleResolution: "bundler",
        lib: ["es2023", "esnext.asynciterable", "esnext.disposable"], types: [] },
        files: ["src/types/prelude.d.ts", ...c.deps, c.dts, c.test].map((f) => cwd + "/" + f) };
    file.writeFile(dir + "/tsconfig.json", JSON.stringify(cfg));
    const rc = system(["sh", "-c", TSC + " -p " + dir + "/tsconfig.json > " + dir + "/out.txt 2>&1"]);
    const text = readOrNull(dir + "/out.txt") || "";
    if (rc !== 0 || /error TS/.test(text)) { bad++; print("dts-tsc: FAIL " + c.test + "\n" + text); }
    else print("dts-tsc: ok " + c.test);
}
sys.exit(bad ? 1 : 0);
