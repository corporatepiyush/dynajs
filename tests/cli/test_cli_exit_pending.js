// covers: integration c:src/dyna-cli.c c:src/dyna-stredit.inc.c -- the dynajs command line, exit paths with io-pool jobs still queued, and a closed stdout pipe in stream-edit mode
// Oracle: exit status (a pool worker inside OpenSSL must not crash at exit: OPENSSL_cleanup is not an atexit handler) and wall time of the child (an uncaught error must exit like sys.exit, never wait for the queue to drain) and the shell's PIPESTATUS (sed, awk and cat die silently by SIGPIPE: 141).
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile } from "dyna:file";

const t = suite("cli-exit-pending");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const root = makeTempDir("exit_pending_").toString();
t.after(() => removeAll(root));
const dec = new TextDecoder();

const queued = (tail) => `
import { offload } from "dyna:async";
import { scrypt } from "dyna:crypto";
const E = new TextEncoder();
for (let i = 0; i < 60; i++) offload(scrypt, E.encode("pw" + i), E.encode("salt"), { N: 1 << 16, r: 8, p: 1, keyLen: 32 }).catch(() => {});
${tail}
`;

for (const [label, tail, rc] of [["uncaught throw", 'throw new Error("boom");', 1], ["sys.exit", 'import("dyna:sys").then((s) => s.exit(3));', 3], ["unhandled rejection", 'Promise.reject(new Error("rej"));', 1]]) {
    t.test(label + " with 60 queued pool jobs exits without draining the queue", (a) => {
        const f = root + "/q" + rc + label.length + ".js";
        writeFile(f, queued(tail));
        const t0 = Date.now();
        const r = sys.exec(BIN, ["--io-threads", "1", f], { timeoutMs: 120000 });
        const ms = Date.now() - t0;
        a.eq(r.code, rc, label + " status; stderr " + String(r.stderr).slice(0, 200));
        a.ok(ms < 2500, label + " took " + ms + " ms: the exit waited for the queued pool jobs");
    });
}

t.test("exit while a pool worker is inside OpenSSL never dies by a signal (100 runs)", (a) => {
    const f = root + "/race.js";
    writeFile(f, queued("import(\"dyna:sys\").then((s) => s.exit(3));"));
    const bad = [];
    for (let i = 0; i < 100; i++) {
        const r = sys.exec(BIN, ["--io-threads", "1", f], { timeoutMs: 120000 });
        if (r.code !== 3) bad.push(i + ":" + r.code);
    }
    a.eq(bad.join(" "), "", "runs that did not exit 3 (null = killed by a signal)");
});

t.test("stream edit: a reader that closes the pipe early ends the writer silently by SIGPIPE", (a) => {
    const sh = sys.which("bash");
    if (!sh) a.skip("no bash");
    const r = sys.exec(sh, ["-c", `yes abc | head -c 30000000 | '${BIN}' -p -e '' 2>${root}/err | head -1 >/dev/null; echo "\${PIPESTATUS[*]}"`], { timeoutMs: 60000 });
    const st = dec.decode(r.stdout instanceof Uint8Array ? r.stdout : new TextEncoder().encode(r.stdout)).trim().split(" ");
    a.eq(st[2], "141", "the dynajs stage must die by SIGPIPE (141), statuses " + st.join(","));
    const err = sys.exec("cat", [root + "/err"], {}).stdout;
    a.eq(String(err), "", "no 'write failed' noise on stderr");
});

await t.run();
