// covers: dyna:file.FileWriter dyna:file.FileReader dyna:file.FileLock dyna:file.Glob dyna:file.Path dyna:file.copyFile dyna:file.sniffType dyna:file.readFile
// Non-regular files are refused without blocking and with their own error; a failed flush is not lost at close; Glob matches strings as written.
// Mutants: close() back to the common method; readFile/copyFile/sniffType without O_NONBLOCK (hang); slurp errno from the stale value.
import { FileWriter, FileReader, FileLock, Glob, Path, copyFile, sniffType, readFile, writeFile, makeTempDir, removeAll, async } from "dyna:file";
import { Exec } from "dyna:sys";
import { suite } from "../lib/kit.js";

const t = suite("file-robustness");
const dir = String(makeTempDir("robust"));
const fifo = dir + "/fifo", plain = dir + "/plain";
Exec("mkfifo", [fifo]);
writeFile(plain, "abcdef");
const code = (f) => { try { f(); return "no error"; } catch (e) { return e.code || e.name; } };

t.test("close reports a failed flush", (a) => {
    const script = dir + "/w.mjs";
    writeFile(script, `import { FileWriter } from "dyna:file";
const w = new FileWriter(${JSON.stringify(dir + "/big")}, { bufferSize: 65536 });
w.write("x".repeat(4000));
let out = "no error";
try { w.close(); } catch (e) { out = e.code || e.name; }
w.close();
console.log(out, w.closed);`);
    const r = Exec("/bin/sh", ["-c", "trap '' XFSZ; ulimit -f 1; exec ./dynajs " + script]);
    a.eq(String(r.stdout).trim(), "EFBIG true");
});

t.test("close of a healthy writer", (a) => {
    const w = new FileWriter(dir + "/ok");
    w.write("hello");
    w.close();
    w.dispose();
    a.eq(String(readFile(dir + "/ok")), "hello");
    {
        const v = new FileWriter(dir + "/ok2");
        v.write("s");
        v[Symbol.dispose]();
        a.eq(String(readFile(dir + "/ok2")), "s");
    }
});

t.test("a peerless FIFO is refused at once", (a) => {
    a.eq(code(() => readFile(fifo)), "EINVAL", "readFile");
    a.eq(code(() => sniffType(fifo)), "EINVAL", "sniffType");
    a.throws(() => copyFile(fifo, dir + "/copy"), /not a regular file/, "copyFile from");
    a.eq(code(() => copyFile(plain, fifo, { overwrite: true })), "ENXIO", "copyFile onto");
});

t.test("async readFile of a FIFO rejects", async (a) => {
    await a.rejects(async.readFile(fifo), /fifo|EINVAL|invalid/i);
}, { timeoutMs: 3000 });

t.test("non-regular readFile errno is its own", (a) => {
    code(() => readFile(dir + "/missing"));
    a.eq(code(() => readFile("/dev/null")), "EINVAL");
    a.eq(code(() => readFile(dir)), "EISDIR");
    a.eq(code(() => sniffType(dir)), "EISDIR");
    a.eq(code(() => new FileReader(dir)), "EISDIR");
});

t.test("read counts", (a) => {
    const read = (n) => { const r = new FileReader(plain); const s = r.read(n); r.close(); return s; };
    for (const n of [undefined, -1, Infinity, 2 ** 53, 2 ** 64, -Infinity]) a.eq(read(n), "abcdef", String(n));
    for (const n of [0, NaN]) a.eq(read(n), "", String(n));
    a.eq(read(2), "ab");
    a.eq(read(2.9), "ab");
});

t.test("FileLock retry values", (a) => {
    for (const k of ["retry", "retryMs"])
        for (const v of [Infinity, -Infinity, NaN, -1]) a.throws(() => new FileLock(dir + "/l", { [k]: v }), RangeError, k + " " + v);
    new FileLock(dir + "/l", { retry: 1, retryMs: 0 }).close();
});

t.test("Glob matches strings as written and refuses NUL", (a) => {
    const g = new Glob("/zz/*");
    a.ok(g.matches("/zz/x"), "matches");
    a.deep(g.filter(["/zz/x", "/var/x"]), ["/zz/x"]);
    a.ok(Glob.match("/zz/x", "/zz/*"), "static");
    a.throws(() => new Glob("a\0zzz"), TypeError, "ctor");
    a.throws(() => g.matches("/zz/x\0y"), TypeError, "matches");
    a.throws(() => g.filter(["/zz/x\0y"]), TypeError, "filter");
    a.throws(() => Glob.match("a\0", "a"), TypeError, "match path");
    a.throws(() => Glob.match("a", "a\0b"), TypeError, "match pattern");
    a.ok(g.matches(new Path("/nonexistent/x")) === false, "Path argument");
});

t.after(() => removeAll(dir));
await t.run();
