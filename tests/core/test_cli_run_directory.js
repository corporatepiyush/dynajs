// covers: c:src/dyna-io.c -- running a directory as the script reports the directory, not a stale errno from an earlier probe
// Mutant (red): read errno after a successful fstat instead of choosing EISDIR.
import { args, Exec } from "dyna:sys";
import { makeTempDir, removeAll } from "dyna:file";
import { suite } from "../lib/kit.js";

const BIN = args()[0].startsWith("/") ? args()[0] : String(Exec("pwd", []).stdout).trim() + "/" + args()[0];
const t = suite("cli_run_directory");
const root = makeTempDir("run-dir-");
t.after(() => removeAll(root));

t.test("a directory given as the script says it is a directory", (a) => {
    const r = Exec(BIN, [String(root)], { timeoutMs: 20000 });
    a.ne(r.code, 0, "exit code");
    a.match(String(r.stderr), /Is a directory/, "message names the directory");
    a.ok(!/No such file/.test(String(r.stderr)), "no stale ENOENT");
});
t.test("a missing path still says no such file", (a) => {
    const r = Exec(BIN, [`${root}/missing.js`], { timeoutMs: 20000 });
    a.ne(r.code, 0, "exit code");
    a.match(String(r.stderr), /No such file/, "message");
});
await t.run();
