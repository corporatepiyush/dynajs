// covers: dyna:sys.Exec
// stdin/stdout/stderr redirection (replaces os.exec's stdin/stdout/stderr fd options): "pipe" (stdout/stderr default, captured),
// "inherit", "ignore" (/dev/null) or an open fd of this process; input is exclusive with stdin. Oracle: what arrives on a
// posix pipe the child was handed, and the child's own view of its fds (/bin/sh tests).
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_sys_exec_stdio");
import { Exec } from "dyna:sys";
import * as P from "dyna:posix";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function eq(a, b, what) { const x = JSON.stringify(a), y = JSON.stringify(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); }
function thrown(f) { try { f(); return null; } catch (e) { return e; } }
const dec = new TextDecoder();
function drain(r) { const b = new Uint8Array(65536); let s = "", k; while ((k = P.read(r, b)) > 0) s += dec.decode(b.subarray(0, k)); return s; }
const TMPD = makeTempDir("exec_stdio_");
const TMP = TMPD.toString() + "/t";

__kitS.section("stdout and stderr to an fd, ignore, inherit", () => {
    const [r, w] = P.pipe();
    const res = Exec("/bin/sh", ["-c", "echo out; echo err >&2"], { stdout: w, stderr: "ignore" });
    P.close(w);
    eq([res.code, res.stdout, res.stderr], [0, "", ""], "redirected streams leave the result fields empty");
    eq(drain(r), "out\n", "stdout arrived on the pipe");
    P.close(r);
    const [r2, w2] = P.pipe();
    Exec("/bin/sh", ["-c", "echo out; echo err >&2"], { stdout: w2, stderr: w2 });
    P.close(w2);
    eq(drain(r2).split("\n").sort().join(","), ",err,out", "both streams on one fd");
    P.close(r2);
    const both = Exec("/bin/sh", ["-c", "echo out; echo err >&2"], { stdout: "pipe", stderr: "pipe" });
    eq([both.stdout, both.stderr], ["out\n", "err\n"], "explicit pipe is the default capture");
    const ign = Exec("/bin/sh", ["-c", "echo out; echo err >&2; ls -l /dev/fd/1 /dev/fd/2 >/dev/null; [ -c /dev/fd/1 ] && echo nullok >&2"], { stdout: "ignore" });
    eq([ign.stdout, ign.stderr], ["", "err\nnullok\n"], "ignore sends stdout to /dev/null (a character device)");
    const inh = Exec("/bin/sh", ["-c", "[ -p /dev/fd/1 ] && echo pipe-inherited >&2"], { stdout: "inherit" });
    ok(inh.stdout === "" && inh.code !== null, "inherit leaves the result empty: " + JSON.stringify(inh));
});

__kitS.section("swapping and fd numbers below 3", () => {
    const [ro, wo] = P.pipe(), [re, we] = P.pipe();
    const saved1 = P.dup(1), saved2 = P.dup(2);
    P.dup2(wo, 1); P.dup2(we, 2);
    let res;
    try { res = Exec("/bin/sh", ["-c", "echo to-out; echo to-err >&2"], { stdout: 2, stderr: 1 }); }
    finally { P.dup2(saved1, 1); P.dup2(saved2, 2); P.close(saved1); P.close(saved2); }
    P.close(wo); P.close(we);
    eq([res.code, drain(ro), drain(re)], [0, "to-err\n", "to-out\n"], "stdout: 2 with stderr: 1 swaps the streams");
    P.close(ro); P.close(re);
    const [r, w] = P.pipe();
    P.write(w, "piped-in");
    P.close(w);
    const low = Exec("/bin/cat", [], { stdin: r, stdout: "pipe", timeoutMs: 10000 });
    eq([low.code, low.stdout], [0, "piped-in"], "stdin from a pipe fd whose writer is closed reads to EOF");
    P.close(r);
});

__kitS.section("stdin from an fd, inherit, ignore and input", () => {
    const path = TMP + ".in";
    const fd = P.open(path, P.O_RDWR | P.O_CREAT | P.O_TRUNC, 0o600);
    P.write(fd, "from-file\n");
    P.seek(fd, 0);
    eq(Exec("/bin/cat", [], { stdin: fd }).stdout, "from-file\n", "stdin from a file fd");
    P.close(fd);
    eq(Exec("/bin/cat", []).stdout, "", "default stdin is /dev/null");
    eq(Exec("/bin/cat", [], { stdin: "ignore" }).stdout, "", "ignore is /dev/null");
    eq(Exec("/bin/cat", [], { input: "abc" }).stdout, "abc", "input still works");
    for (const s of ["inherit", "ignore", 0]) {
        const e = thrown(() => Exec("/bin/cat", [], { input: "x", stdin: s }));
        ok(e instanceof TypeError && /exclusive/.test(e.message), "input with stdin " + JSON.stringify(s) + " is a TypeError: " + e);
    }
    const e = thrown(() => Exec("/bin/cat", [], { stdin: "pipe" }));
    ok(e instanceof TypeError, "Exec stdin \"pipe\" is a TypeError (use input): " + e);
    Exec("/bin/rm", ["-f", path]);
});

__kitS.section("hostile and out-of-range options", () => {
    const [r, w] = P.pipe();
    P.close(r); P.close(w);
    for (const key of ["stdin", "stdout", "stderr"]) {
        const e1 = thrown(() => Exec("/bin/sh", ["-c", ":"], { [key]: r }));
        ok(e1 instanceof RangeError && /not open|open fd/.test(e1.message), key + ": a closed fd is a RangeError: " + e1);
        for (const v of [-1, 1.5, 2 ** 31, NaN, Infinity]) ok(thrown(() => Exec("/bin/sh", ["-c", ":"], { [key]: v })) instanceof RangeError, key + ": " + v + " is a RangeError");
        for (const v of [1n, {}, [], true, "PIPE", "", "inherit\0", { valueOf() { return 1; } }]) ok(thrown(() => Exec("/bin/sh", ["-c", ":"], { [key]: v })) instanceof TypeError, key + ": " + String(typeof v === "bigint" ? v + "n" : JSON.stringify(v)) + " is a TypeError");
        const g = thrown(() => Exec("/bin/sh", ["-c", ":"], { get [key]() { throw new SyntaxError("getter"); } }));
        ok(g instanceof SyntaxError, key + ": a throwing getter propagates");
        let reads = 0;
        const px = new Proxy({}, { get(t, k) { if (k === key) reads++; return k === key ? "ignore" : undefined; } });
        ok(Exec("/bin/sh", ["-c", ":"], px).code === 0 && reads === 1, key + ": a Proxy options object is read once per key (" + reads + ")");
    }
    let spawned = false;
    const marker = TMP + ".spawned";
    const e = thrown(() => Exec("/bin/sh", ["-c", "touch \"$0\"", marker], { stdout: "nope" }));
    spawned = Exec("/bin/sh", ["-c", "[ -e \"$0\" ] && echo yes || echo no", marker]).stdout.trim() === "yes";
    ok(e instanceof TypeError && !spawned, "a bad option throws before any child is spawned");
});

__kitS.section("no fd leaks across many redirected runs", () => {
    const before = P.dup(0); P.close(before);
    for (let i = 0; i < 200; i++) {
        const [r, w] = P.pipe();
        Exec("/bin/echo", [String(i)], { stdout: w, stderr: "ignore", stdin: "ignore" });
        P.close(w);
        if (drain(r) !== i + "\n") { ok(false, "run " + i + " lost its output"); break; }
        P.close(r);
    }
    const after = P.dup(0); P.close(after);
    eq(after, before, "the lowest free fd is unchanged after 200 runs");
});

removeAll(TMPD);
print("test_sys_exec_stdio: " + n + " checks, " + bad + " failures");
__kitS.end();
