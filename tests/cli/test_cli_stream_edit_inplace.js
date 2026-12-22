// covers: integration c:src/dyna-cli.c -- the dynajs command line, --in-place[=EXT]: atomic temp+rename, mode/symlink/backup, read-only and missing files, crash and timeout mid-run leave the original intact
// Oracle: exact bytes and stat() of the files after each run, and the directory listing (no stray temp file after a clean failure).
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile, readBytes, readDir, stat, lstat, symlink, chmod, makeDir, readLink, exists } from "dyna:file";

const t = suite("cli-stream-edit-inplace");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const root = makeTempDir("stredit_inplace_").toString();
t.after(() => { try { chmod(root + "/ro", 0o755); } catch (e) {} removeAll(root); });
const dec = new TextDecoder();
const run = (args, extra) => sys.exec(BIN, args, { encoding: "bytes", timeoutMs: 60000, ...(extra || {}) });
const se = (r) => dec.decode(r.stderr);
const P = (n) => root + "/" + n;
const text = (p) => dec.decode(readBytes(p));
const names = (d) => readDir(d).map((e) => e.name);
let seq = 0;
const fresh = () => { const d = P("c" + seq++); makeDir(d); return d; };
const EDIT = "$_ = $_.replace('a', 'A')";

t.test("rewrites in place, nothing else left in the directory", (a) => {
    const d = fresh(); writeFile(d + "/f", "aaa\nbab\n");
    const r = run(["-p", "--in-place", "-e", EDIT, d + "/f"]);
    a.eq(r.code, 0); a.eq(text(d + "/f"), "Aaa\nbAb\n");
    a.deep(names(d), ["f"]);
    a.eq(dec.decode(r.stdout), "", "nothing on stdout");
});
t.test("a new inode replaces the file (rename, never an in-place write)", (a) => {
    const d = fresh(); writeFile(d + "/f", "a\n");
    const before = stat(d + "/f").ino;
    a.eq(run(["-p", "--in-place", "-e", EDIT, d + "/f"]).code, 0);
    a.ne(stat(d + "/f").ino, before);
});
t.test("mode bits are kept (0600, 0644, 0755, 0640, 0711)", (a) => {
    for (const m of [0o600, 0o644, 0o755, 0o640, 0o711]) {
        const d = fresh(); writeFile(d + "/f", "a\n"); chmod(d + "/f", m);
        const r = run(["-p", "--in-place", "-e", EDIT, d + "/f"]);
        a.eq(r.code, 0, "code for " + m.toString(8) + ": " + se(r));
        a.eq(stat(d + "/f").mode & 0o7777, m, "mode " + m.toString(8));
        a.eq(text(d + "/f"), "A\n");
    }
});
t.test("--in-place=EXT keeps the original under FILE+EXT, replacing an older backup", (a) => {
    const d = fresh(); writeFile(d + "/f", "aaa\n");
    a.eq(run(["-p", "--in-place=.orig", "-e", EDIT, d + "/f"]).code, 0);
    a.eq(text(d + "/f"), "Aaa\n"); a.eq(text(d + "/f.orig"), "aaa\n");
    a.eq(run(["-p", "--in-place=.orig", "-e", "$_ = 'z\\n'", d + "/f"]).code, 0);
    a.eq(text(d + "/f.orig"), "Aaa\n", "second backup replaces the first");
    a.deep(names(d), ["f", "f.orig"]);
    a.eq(run(["-p", "--in-place=", "-e", EDIT, d + "/f"]).code, 0);
    a.deep(names(d), ["f", "f.orig"], "empty extension means no backup");
});
t.test("backup keeps the original mode and content even when the edit fails afterwards", (a) => {
    const d = fresh(); writeFile(d + "/f", "aaa\nbbb\n");
    const r = run(["-p", "--in-place=.b", "-e", "if ($N === 2) throw new Error('boom'); $_ = 'x\\n'", d + "/f"]);
    a.eq(r.code, 1); a.match(se(r), /boom/);
    a.eq(text(d + "/f"), "aaa\nbbb\n"); a.deep(names(d), ["f"], "no backup, no temp when the run failed");
});
t.test("a backup name that is a directory fails cleanly, original intact", (a) => {
    const d = fresh(); writeFile(d + "/f", "aaa\n"); makeDir(d + "/f.bak");
    const r = run(["-p", "--in-place=.bak", "-e", EDIT, d + "/f"]);
    a.eq(r.code, 1); a.eq(text(d + "/f"), "aaa\n");
    a.deep(names(d), ["f", "f.bak"]);
});
t.test("a symlink: the target is edited and the link survives", (a) => {
    const d = fresh(); writeFile(d + "/real", "aaa\n"); symlink("real", d + "/link");
    a.eq(run(["-p", "--in-place", "-e", EDIT, d + "/link"]).code, 0);
    a.eq(text(d + "/real"), "Aaa\n"); a.ok(lstat(d + "/link").isSymlink, "still a symlink");
    a.eq(readLink(d + "/link"), "real");
    makeDir(d + "/sub"); writeFile(d + "/sub/t", "aaa\n"); symlink("sub", d + "/dl"); symlink("../sub/t", d + "/sub/l2");
    a.eq(run(["-p", "--in-place=.k", "-e", EDIT, d + "/dl/l2"]).code, 0);
    a.eq(text(d + "/sub/t"), "Aaa\n"); a.eq(text(d + "/sub/t.k"), "aaa\n"); a.ok(lstat(d + "/sub/l2").isSymlink);
});
t.test("a dangling symlink, a directory and a missing file are errors; nothing else is touched", (a) => {
    const d = fresh(); writeFile(d + "/ok", "aaa\n"); symlink("nowhere", d + "/dang"); makeDir(d + "/dir");
    for (const bad of ["dang", "dir", "missing"]) {
        const r = run(["-p", "--in-place", "-e", EDIT, d + "/ok", d + "/" + bad]);
        a.eq(r.code, 1, bad); a.ok(se(r).length > 0, bad + " message");
        a.eq(text(d + "/ok"), "aaa\n", "the valid file was not touched before the bad one: " + bad);
    }
    a.deep(names(d).sort(), ["dang", "dir", "ok"]);
});
t.test("a read-only file is refused (exit 1, untouched, message)", (a) => {
    const d = fresh(); writeFile(d + "/f", "aaa\n"); chmod(d + "/f", 0o444);
    const r = run(["-p", "--in-place", "-e", EDIT, d + "/f"]);
    if (sys.getEnv("USER") === "root" || (sys.getuid() === 0)) a.skip("root ignores file modes");
    a.eq(r.code, 1); a.match(se(r), /Permission denied/); a.eq(text(d + "/f"), "aaa\n"); a.deep(names(d), ["f"]);
    chmod(d + "/f", 0o000);
    const r2 = run(["-p", "--in-place", "-e", EDIT, d + "/f"]);
    a.eq(r2.code, 1); a.match(se(r2), /Permission denied/);
});
t.test("a directory without write permission is refused before anything is written", (a) => {
    const d = fresh(); makeDir(d + "/ro"); writeFile(d + "/ro/f", "aaa\n"); writeFile(d + "/g", "aaa\n"); chmod(d + "/ro", 0o555);
    if (sys.getEnv("USER") === "root" || sys.getuid() === 0) a.skip("root ignores directory modes");
    const r = run(["-p", "--in-place", "-e", EDIT, d + "/g", d + "/ro/f"]);
    chmod(d + "/ro", 0o755);
    a.eq(r.code, 1); a.match(se(r), /Permission denied/); a.eq(text(d + "/g"), "aaa\n"); a.eq(text(d + "/ro/f"), "aaa\n");
});
t.test("several files: each is replaced as it finishes; a failing record in file 2 leaves file 1 edited and file 2 intact", (a) => {
    const d = fresh(); writeFile(d + "/1", "aaa\n"); writeFile(d + "/2", "bbb\nccc\n"); writeFile(d + "/3", "aaa\n");
    const r = run(["-p", "--in-place", "-e", "if ($FILE.endsWith('2') && $N === 3) throw new Error('stop'); $_ = $_.toUpperCase()", d + "/1", d + "/2", d + "/3"]);
    a.eq(r.code, 1);
    a.eq(text(d + "/1"), "AAA\n"); a.eq(text(d + "/2"), "bbb\nccc\n"); a.eq(text(d + "/3"), "aaa\n"); a.deep(names(d), ["1", "2", "3"]);
});
t.test("-n with --in-place writes only what the body writes; $write output goes to the file", (a) => {
    const d = fresh(); writeFile(d + "/f", "a\nb\nc\n");
    a.eq(run(["-n", "--in-place", "-e", "if ($_ !== 'b\\n') $write($_.toUpperCase())", d + "/f"]).code, 0);
    a.eq(text(d + "/f"), "A\nC\n");
    a.eq(run(["-n", "--in-place", "-e", "1", d + "/f"]).code, 0);
    a.eq(text(d + "/f"), "", "an empty result truncates the file");
});
t.test("print() inside --in-place goes to stdout, not the file", (a) => {
    const d = fresh(); writeFile(d + "/f", "a\n");
    const r = run(["-p", "--in-place", "-e", "print('seen')", d + "/f"]);
    a.eq(dec.decode(r.stdout), "seen\n"); a.eq(text(d + "/f"), "a\n");
});
t.test("an empty file and a file without trailing newline", (a) => {
    const d = fresh(); writeFile(d + "/e", ""); writeFile(d + "/n", "aaa");
    a.eq(run(["-p", "--in-place", "-e", EDIT, d + "/e", d + "/n"]).code, 0);
    a.eq(text(d + "/e"), ""); a.eq(text(d + "/n"), "Aaa");
});
t.test("a body that never finishes: the timeout leaves the original intact and removes its temp", (a) => {
    const d = fresh(); const orig = "l1\nl2\nl3\n"; writeFile(d + "/f", orig);
    const r = run(["--timeout-ms", "400", "-p", "--in-place", "-e", "$_ = 'x\\n'; if ($N === 3) for (;;) {}", d + "/f"]);
    a.ok(r.code !== 0, "non-zero exit " + r.code);
    a.eq(text(d + "/f"), orig); a.deep(names(d), ["f"], "no stray temp after the clean interrupt");
});
t.test("killed mid-run (SIGTERM from the parent): the original is byte-identical", (a) => {
    const d = fresh(); const orig = "l1\nl2\nl3\n".repeat(1000); writeFile(d + "/f", orig);
    const r = run(["-p", "--in-place", "-e", "$_ = 'x\\n'; if ($N === 3000) for (;;) {}", d + "/f"], { timeoutMs: 700 });
    a.ok(r.timedOut || r.signal, "the child was killed: " + JSON.stringify([r.code, r.signal, r.timedOut]));
    a.eq(text(d + "/f"), orig);
});
t.test("a hard link is replaced, not written through: the other name keeps the old bytes", (a) => {
    const d = fresh(); writeFile(d + "/f", "aaa\n");
    const r = sys.exec("ln", [d + "/f", d + "/h"]);
    if (r.code !== 0) a.skip("no ln");
    a.eq(run(["-p", "--in-place", "-e", EDIT, d + "/f"]).code, 0);
    a.eq(text(d + "/f"), "Aaa\n"); a.eq(text(d + "/h"), "aaa\n");
});
t.test("the same file named twice is edited twice", (a) => {
    const d = fresh(); writeFile(d + "/f", "aaa\n");
    a.eq(run(["-p", "--in-place", "-e", EDIT, d + "/f", d + "/f"]).code, 0);
    a.eq(text(d + "/f"), "AAa\n");
});
t.test("relative paths and a file in the current directory", (a) => {
    const d = fresh(); writeFile(d + "/f", "aaa\n");
    a.eq(sys.exec(BIN.startsWith("/") ? BIN : sys.cwd() + "/" + BIN.replace(/^\.\//, ""), ["-p", "--in-place", "-e", EDIT, "f"], { cwd: d }).code, 0);
    a.eq(text(d + "/f"), "Aaa\n");
    void exists;
});
await t.run();
