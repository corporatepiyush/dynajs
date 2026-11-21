// covers: c:tests/lib/kit.js
// A suite that prints a FAIL line must exit non-zero in every kit mode (TEST-KIT 2026-11-28:
// test_postgres_postgre_sql_pg printed FAIL lines and exited 0 because plain-mode end() ignored them).
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_kit_exit_codes");
import { tempDir } from "dyna:file";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { makeDirQuiet, realPathOr, removeQuiet } from "../lib/sysio.js";
import * as posix from "dyna:posix";
import { system } from "../lib/sysio.js";

const EXE = realPathOr(scriptArgs[0].replace(/[^/]*$/, "") + "../../dynajs") || "./dynajs";
const KIT = realPathOr(scriptArgs[0].replace(/[^/]*$/, "") + "../lib/kit.js");
const TMP = String(tempDir()).replace(/\/+$/, "") + "/kit-exit-" + sys.pid();
makeDirQuiet(TMP, 0o700);
let pass = 0, fail = 0;
function ok(c, m) { if (c) pass++; else { fail++; print("FAIL: " + m); } }

function run(name, body, args = []) {
    const f = TMP + "/" + name + ".js";
    file.writeFile(f, 'import { sections } from "' + KIT + '";\nconst S = sections("' + name + '");\n' + body + "\n");
    const nul = posix.open("/dev/null", posix.O_WRONLY);
    const rc = system([EXE, f, ...args], { stdout: nul, stderr: nul });
    posix.close(nul);
    removeQuiet(f);
    return rc;
}

const CASES = [
    ["clean plain suite exits 0", 'S.section("a", () => { print("ok"); });\nS.end();', [], 0],
    ["print FAIL inside a plain section", 'S.section("a", () => { print("FAIL: x"); });\nS.end();', [], 1],
    ["console.log FAIL inside a plain section", 'S.section("a", () => { console.log("FAIL: x"); });\nS.end();', [], 1],
    ["FAIL printed outside every section", 'print("FAIL: top level");\nS.section("a", () => {});\nS.end();', [], 1],
    ["bare FAIL word", 'S.section("a", () => { print("  FAIL"); });\nS.end();', [], 1],
    ["FAILED and mid-line FAIL do not count", 'S.section("a", () => { print("FAILED 0"); print("no FAIL here"); });\nS.end();', [], 0],
    ["async section printing FAIL", 'await S.section("a", async () => { await null; print("FAIL: later"); });\nS.end();', [], 1],
    ["--case mode still fails on FAIL", 'S.section("a", () => { print("FAIL: x"); });\nS.end();', ["--case", "a"], 1],
    ["--case mode clean", 'S.section("a", () => { print("ok"); });\nS.end();', ["--case", "a"], 0],
    ["print restored after end", 'S.section("a", () => {});\nS.end();\nprint("FAIL: after end is the caller\'s business");', [], 0],
];

for (const [label, body, args, want] of CASES)
    __kitS.section(label, () => {
        const rc = run("k" + (pass + fail), body, args);
        ok(want === 0 ? rc === 0 : rc !== 0, label + ": rc " + rc + ", want " + (want === 0 ? "0" : "non-zero"));
    });
removeQuiet(TMP);
print("test_kit_exit_codes: " + pass + " passed, " + fail + " failed");
if (fail) sys.exit(1);
__kitS.end();
