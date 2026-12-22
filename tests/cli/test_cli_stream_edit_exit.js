// covers: integration c:src/dyna-cli.c -- the dynajs command line, exit status of a stream edit whose failure happens after the last record
// Oracle: the same body under plain -e: a thrown microtask or a --timeout-ms expiry in the event loop exits 1 in both.
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile } from "dyna:file";

const t = suite("cli-stream-edit-exit");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const root = makeTempDir("stredit_exit_").toString();
t.after(() => removeAll(root));
writeFile(root + "/in", "a\nb\n");

const LATE = [
    ["a thrown microtask", [], "queueMicrotask(() => { throw new Error('late'); })"],
    ["a deadline in the event loop", ["--timeout-ms", "300"], "setTimeout(() => {}, 5000)"],
];
for (const [name, flags, body] of LATE) {
    t.test(name + " after the last record fails the run", (a) => {
        const plain = sys.exec(BIN, [...flags, "-e", body], { timeoutMs: 60000 });
        const edit = sys.exec(BIN, [...flags, "-n", "-e", body, root + "/in"], { timeoutMs: 60000 });
        a.eq(plain.code, 1);
        a.eq(edit.code, 1);
    });
}

await t.run();
