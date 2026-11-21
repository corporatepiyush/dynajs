// covers: c:tests/api/test_contract_traps.js
// F-SIGFUZZ-CWD regression: test_contract_traps.js created an empty ./a in its cwd (file.writeFile with a
// derived PathLike "a"), which run2's stray-file check saw in the repo root. Run it as a child whose cwd is an empty dir:
// it must pass and leave that dir empty. Mutation: valueFor's PathLike arm and the chDir into the temp dir removed -> ./a.
import { suite } from "../lib/kit.js";
import { Exec, cwd, getEnv } from "dyna:sys";
import { makeTempDir, readDir, removeAll } from "dyna:file";

const t = suite("test_contract_traps_cwd");
const root = cwd();
const BIN0 = getEnv("DYNAJS") || "./dynajs";
const BIN = BIN0.startsWith("/") ? BIN0 : root + "/" + BIN0.replace(/^\.\//, "");

t.test("the traps suite leaves its cwd untouched", (a) => {
    const empty = makeTempDir("traps-cwd-");
    const tmp = makeTempDir("traps-tmp-");
    try {
        const r = Exec(BIN, [root + "/tests/api/test_contract_traps.js"], { cwd: empty.toString(), env: { TMPDIR: tmp.toString() }, extendEnv: true, timeoutMs: 120000 });
        a.eq(r.code, 0, "the traps suite passes from a foreign cwd: " + String(r.stdout).slice(-400) + String(r.stderr).slice(-400));
        a.eq(readDir(empty).map((e) => e.name).join(","), "", "nothing was created in the cwd");
    } finally {
        removeAll(empty);
        removeAll(tmp);
    }
});

await t.run();
