// covers: dyna:sys.Spawn
// Spawn stdin/stdout/stderr choices: "pipe" (stdout/stderr default), "inherit", "ignore" or an open fd; a stream not piped reads
// EOF at once and is never watched by the reactor. Oracle: bytes on a posix pipe handed to the child, and wait()'s exit code.
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_sys_spawn_stdio");
import { Spawn } from "dyna:sys";
import * as P from "dyna:posix";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function eq(a, b, what) { const x = JSON.stringify(a), y = JSON.stringify(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); }
function thrown(f) { try { f(); return null; } catch (e) { return e; } }
const dec = new TextDecoder();
function drain(r) { const b = new Uint8Array(65536); let s = "", k; while ((k = P.read(r, b)) > 0) s += dec.decode(b.subarray(0, k)); return s; }
async function all(pipe) { let s = ""; for await (const c of pipe) s += dec.decode(c); return s; }
const TMPD = makeTempDir("spawn_stdio_");
const TMP = TMPD.toString() + "/t";

await __kitS.section("stdout to an fd, stderr ignored; unpiped streams read EOF", async () => {
    const [r, w] = P.pipe();
    const p = new Spawn("/bin/sh", ["-c", "echo out; echo err >&2"], { stdout: w, stderr: "ignore" });
    P.close(w);
    eq(await p.stdout.read(new Uint8Array(8)), 0, "p.stdout reads 0 at once when not piped");
    eq(await all(p.stderr), "", "p.stderr iterates nothing when ignored");
    eq((await p.wait()).code, 0, "exit 0");
    eq(drain(r), "out\n", "stdout arrived on the fd");
    P.close(r);
});

await __kitS.section("default pipes, both to one fd, inherit", async () => {
    const p = new Spawn("/bin/sh", ["-c", "echo out; echo err >&2"]);
    eq([await all(p.stdout), await all(p.stderr)], ["out\n", "err\n"], "defaults are pipes");
    await p.wait();
    const [r, w] = P.pipe();
    const q = new Spawn("/bin/sh", ["-c", "echo a; echo b >&2"], { stdout: w, stderr: w });
    P.close(w);
    await q.wait();
    eq(drain(r).split("\n").sort().join(","), ",a,b", "both streams on one fd");
    P.close(r);
    const i = new Spawn("/bin/sh", ["-c", ":"], { stdout: "inherit", stderr: "inherit" });
    eq((await i.wait()).code, 0, "inherit runs");
    eq(await i.stdout.read(new Uint8Array(1)), 0, "inherited stdout reads EOF here");
});

await __kitS.section("stdin from an fd, pipe, ignore; input exclusivity", async () => {
    const path = TMP + ".in";
    const fd = P.open(path, P.O_RDWR | P.O_CREAT | P.O_TRUNC, 0o600);
    P.write(fd, "file-bytes");
    P.seek(fd, 0);
    const p = new Spawn("/bin/cat", [], { stdin: fd });
    eq(await all(p.stdout), "file-bytes", "stdin from a file fd");
    await p.wait();
    P.close(fd);
    const q = new Spawn("/bin/cat", [], { stdin: "pipe" });
    await q.stdin.write("piped");
    q.stdin.close();
    eq(await all(q.stdout), "piped", "stdin pipe");
    await q.wait();
    const z = new Spawn("/bin/cat", []);
    eq(await all(z.stdout), "", "default stdin is /dev/null");
    await z.wait();
    const inp = new Spawn("/bin/cat", [], { input: "in", stdin: "pipe" });
    eq(await all(inp.stdout), "in", "input with stdin \"pipe\" is allowed");
    await inp.wait();
    for (const s of ["inherit", "ignore", 0]) {
        const e = thrown(() => new Spawn("/bin/cat", [], { input: "x", stdin: s }));
        ok(e instanceof TypeError, "input with stdin " + JSON.stringify(s) + " is a TypeError: " + e);
    }

});

await __kitS.section("hostile and out-of-range options", async () => {
    const [r, w] = P.pipe();
    P.close(r); P.close(w);
    for (const key of ["stdin", "stdout", "stderr"]) {
        ok(thrown(() => new Spawn("/bin/sh", ["-c", ":"], { [key]: r })) instanceof RangeError, key + ": a closed fd is a RangeError");
        for (const v of [-1, 1.5, 2 ** 31, NaN]) ok(thrown(() => new Spawn("/bin/sh", ["-c", ":"], { [key]: v })) instanceof RangeError, key + ": " + v + " is a RangeError");
        for (const v of [1n, {}, "PIPE", "pipe\0", true]) ok(thrown(() => new Spawn("/bin/sh", ["-c", ":"], { [key]: v })) instanceof TypeError, key + ": " + (typeof v === "bigint" ? "1n" : JSON.stringify(v)) + " is a TypeError");
        ok(thrown(() => new Spawn("/bin/sh", ["-c", ":"], { get [key]() { throw new SyntaxError("g"); } })) instanceof SyntaxError, key + ": a throwing getter propagates");
    }
});

await __kitS.section("no fd leak over many redirected spawns", async () => {
    const before = P.dup(0); P.close(before);
    for (let i = 0; i < 100; i++) {
        const [r, w] = P.pipe();
        const p = new Spawn("/bin/echo", [String(i)], { stdout: w, stderr: "ignore" });
        P.close(w);
        await p.wait();
        p.close();
        const got = drain(r);
        P.close(r);
        if (got !== i + "\n") { ok(false, "spawn " + i + " lost output: " + JSON.stringify(got)); break; }
    }
    const after = P.dup(0); P.close(after);
    eq(after, before, "the lowest free fd is unchanged after 100 spawns");
});

removeAll(TMPD);
print("test_sys_spawn_stdio: " + n + " checks, " + bad + " failures");
__kitS.end();
