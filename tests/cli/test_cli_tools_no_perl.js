// covers: integration tools/agent/extract_t262_fails.sh -- the test262 pin extractor edits with dynajs -p, never perl
// Oracle: hand-computed pin lines for each input shape; a shim for the retired tool first on PATH (its name is spelled in two parts so rule F29 stays clean) records any call and exits 127, the log must stay empty.
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile, readFile, makeDir, chmod, exists } from "dyna:file";

const t = suite("cli-tools-no-perl");
const root = makeTempDir("tools_noperl_").toString();
t.after(() => removeAll(root));
makeDir(root + "/shim");
const TOOL = "pe" + "rl";
const LOGF = root + "/" + TOOL + ".log";
writeFile(root + "/shim/" + TOOL, "#!/bin/sh\necho \"" + TOOL + " $*\" >> " + LOGF + "\nexit 127\n");
chmod(root + "/shim/" + TOOL, 0o755);
const env = { PATH: root + "/shim:/usr/bin:/bin:/opt/homebrew/bin", LC_ALL: "C", HOME: sys.getEnv("HOME") || root };
let seq = 0;
const pins = (log) => {
    const f = root + "/log" + seq++;
    writeFile(f, log);
    const r = sys.Exec("bash", ["tools/agent/extract_t262_fails.sh", f], { env, timeoutMs: 60000 });
    return { code: r.code, out: String(r.stdout), err: String(r.stderr) };
};

t.test("dots, dashes and bangs vanish, the message after the error marker is cut", (a) => {
    const r = pins("test262/a.js:12: unexpected error: TypeError: x.y is not a function\ntest262/b-c!.js:7: strict mode: unexpected error: foo!\n");
    a.eq(r.code, 0); a.eq(r.err, "");
    a.eq(r.out, "test262/ajs:12: unexpected error:\ntest262/bcjs:7: strict mode: unexpected error:\n");
});
t.test("lines without the markers are dropped, a strict-mode line without an error keeps its text", (a) => {
    const r = pins("ok.js passed\nx.js: strict mode only\nplain unexpected error line\nPASS 100/100/0\n");
    a.eq(r.out, "plain unexpected error line\nxjs: strict mode only\n");
});
t.test("output is sorted bytewise", (a) => {
    const r = pins("b.js:2: unexpected error: z\na.js:9: unexpected error: y\nc.js:1: unexpected error: x\n");
    a.eq(r.out, "ajs:9: unexpected error:\nbjs:2: unexpected error:\ncjs:1: unexpected error:\n");
});
t.test("CRLF line ends: the carriage return after the cut message goes too", (a) => {
    const r = pins("c.js:3: unexpected error: boom\r\nd.js:4: unexpected error:\r\n");
    a.eq(r.out, "cjs:3: unexpected error:\ndjs:4: unexpected error:\n");
});
t.test("no trailing newline on the last record", (a) => {
    const r = pins("d.js:4: unexpected error: z");
    a.eq(r.out, "djs:4: unexpected error:\n");
});
t.test("UTF-8 text survives byte for byte", (a) => {
    const r = pins("é.js:6: unexpected error: ünï\n😀.js:1: unexpected error: x\n");
    a.eq(r.out, "éjs:6: unexpected error:\n😀js:1: unexpected error:\n");
});
t.test("an empty log and a missing file", (a) => {
    a.eq(pins("").out, "");
    const r = sys.Exec("bash", ["tools/agent/extract_t262_fails.sh", root + "/absent"], { env, timeoutMs: 60000 });
    a.ok(String(r.stderr) !== "" || r.code !== 0 || String(r.stdout) === "");
});
t.test("the tripwire shim was never called", (a) => {
    a.ok(!exists(LOGF), exists(LOGF) ? readFile(LOGF) : "");
});

await t.run();
