// covers: c:src/dyna-stredit.inc.c
// A termination signal during `-p --in-place` removes the temp file, leaves the target as it was and still kills
// with that signal; an ignored signal stays ignored.
// Mutants: no handler; handler that does not unlink; ignored signals hooked too.
import { makeTempDir, removeAll, writeFile, readFile, readDir, exists } from "dyna:file";
import { exec, Spawn, args } from "dyna:sys";
import { signal, SIGINT, SIGQUIT, SIGHUP } from "dyna:posix";
import { suite } from "../lib/kit.js";

const t = suite("cli-inplace-signal");
for (const sig of [SIGINT, SIGQUIT, SIGHUP]) signal(sig, null);
const dir = String(makeTempDir("inplace-sig"));
const DYN = args()[0];
const target = dir + "/f";
const list = () => String(exec("ls", ["-A", dir]).stdout).trim().split("\n").join(" ");
const WAIT = `i=0; while [ $i -lt 1000 ] && ! ls "$2"/.dynajs-edit-* >/dev/null 2>&1; do i=$((i+1)); sleep 0.01; done; ls "$2"/.dynajs-edit-* >/dev/null 2>&1 || echo no-temp >&2`;
const sh = (body) => {
    writeFile(target, "one\ntwo\n");
    const r = exec("/bin/sh", ["-c", body, DYN, target, dir], { timeoutMs: 30000 });
    return { code: r.code, signal: r.signal, err: String(r.stderr), hung: r.timedOut };
};

const temp = () => readDir(dir).some((e) => e.name.startsWith(".dynajs-edit-"));

t.test("TERM, INT, HUP and QUIT remove the temp file", async (a) => {
    for (const name of ["TERM", "INT", "HUP", "QUIT"]) {
        writeFile(target, "one\ntwo\n");
        const p = new Spawn(DYN, ["-p", "--in-place", "-e", "for(;;){}", target], { timeoutMs: 20000 });
        for (let i = 0; i < 2000 && !temp(); i++) await new Promise((res) => setTimeout(res, 5));
        a.eq(temp(), true, name + " temp seen before the kill");
        p.kill(name);
        const r = await p.wait();
        p.close();
        a.eq(r.timedOut, false, name + " returned");
        a.eq(r.signal, "SIG" + name, name + " still dies by the signal");
        a.eq(list(), "f", name + " leaves only the target");
        a.eq(String(readFile(target)), "one\ntwo\n", name + " target intact");
    }
}, { timeoutMs: 100000 });

t.test("SIGXFSZ from a file size limit removes the temp file", (a) => {
    const r = sh(`ulimit -c 0; ulimit -f 1; "$0" -p --in-place -e '$_ = "z".repeat(1 << 20)' "$1"; exit $?`);
    a.eq(r.hung, false, "returned");
    a.eq(r.code !== 0, true, "failed");
    a.eq(list(), "f", "leaves only the target");
    a.eq(String(readFile(target)), "one\ntwo\n");
});

t.test("a child spawned while editing is still taken down", async (a) => {
    const side = String(makeTempDir("inplace-sig-side")), mark = side + "/pid", worker = side + "/w.mjs";
    writeFile(worker, `import { exec } from "dyna:sys";
exec("/bin/sh", ["-c", "echo \$\$ > ${mark}.tmp; mv ${mark}.tmp ${mark}; exec sleep 30"]);`);
    writeFile(target, "one\ntwo\n");
    const p = new Spawn(DYN, ["-p", "--in-place", "-e", `if ($N === 1) { new Worker("${worker}"); for (;;) {} }`, target], { timeoutMs: 20000 });
    for (let i = 0; i < 2000 && !exists(mark); i++) await new Promise((res) => setTimeout(res, 5));
    a.eq(exists(mark), true, "the child started");
    const pid = String(readFile(mark)).trim();
    p.kill("TERM");
    const r = await p.wait();
    p.close();
    a.eq(r.signal, "SIGTERM");
    a.eq(list(), "f", "temp removed");
    const alive = () => exec("/bin/sh", ["-c", "kill -0 " + pid]).code === 0;
    for (let i = 0; i < 400 && alive(); i++) await new Promise((res) => setTimeout(res, 5));
    a.eq(alive(), false, "the child is gone");
    if (alive()) exec("/bin/sh", ["-c", "kill -9 " + pid]);
    removeAll(side);
}, { timeoutMs: 40000 });

t.test("an ignored signal stays ignored and the edit completes", (a) => {
    const body = `var e = Date.now() + 600; while (Date.now() < e) {} $_ = $_.toUpperCase()`;
    const r = sh(`trap "" TERM INT; "$0" -p --in-place -e '${body}' "$1" & p=$!; ${WAIT}; kill -TERM $p; kill -INT $p; wait $p; exit $?`);
    a.eq(r.code, 0, r.err);
    a.eq(String(readFile(target)), "ONE\nTWO\n");
    a.eq(list(), "f");
});

t.after(() => removeAll(dir));
await t.run();
