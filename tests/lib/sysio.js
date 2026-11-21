// tests/lib/sysio.js -- the few sync helpers suites and tools need after leaving the QuickJS std/os modules (P-POSIX phase B).
// Each keeps the result shape the old call site relied on; everything else uses dyna:file / dyna:sys / dyna:posix directly.
import * as file from "dyna:file";
import * as posix from "dyna:posix";
import { Exec } from "dyna:sys";

// std.loadFile(path): the text, or null when it cannot be read.
export function readOrNull(path) {
    try { return file.readFile(path); } catch (e) { return null; }
}
// os.remove(path) as a statement: unlink a file or an empty directory, ignoring a failure.
export function removeQuiet(path) {
    try { file.remove(path); } catch (e) { }
}
// os.mkdir(path, mode) as a statement: create one directory, ignoring a failure (EEXIST included).
export function makeDirQuiet(path, mode) {
    try { file.makeDir(path, mode === undefined ? {} : { mode }); } catch (e) { }
}
// os.realpath(path)[0]: the canonical path, "" when it cannot be resolved.
export function realPathOr(path) {
    try { return String(file.realPath(path)); } catch (e) { return ""; }
}
// os.stat(path)[1] === 0: stat (following symlinks) succeeds.
export function statOk(path) {
    try { file.stat(path); return true; } catch (e) { return false; }
}
// std.out/std.err puts: every byte of data (a string goes as UTF-8) to fd, retrying short writes; fd 1/2 flush print/console first.
export function writeAll(fd, data) {
    const b = typeof data === "string" ? new TextEncoder().encode(data) : data instanceof Uint8Array ? data : new TextEncoder().encode(String(data));
    let off = 0;
    while (off < b.length) {
        try { off += posix.write(fd, b, off); }
        catch (e) { if (e.code !== "EINTR" && e.code !== "EAGAIN") throw e; if (e.code === "EAGAIN") posix.sleep(1); }
    }
}
export const writeOut = (data) => writeAll(1, data);
export const writeErr = (data) => writeAll(2, data);
// std.fdopen(fd, "r").readAsString(): read fd to EOF as UTF-8 text (fd stays open).
export function readFdText(fd) {
    const parts = [], buf = new Uint8Array(65536);
    for (;;) {
        let n;
        try { n = posix.read(fd, buf); } catch (e) { if (e.code === "EINTR") continue; throw e; }
        if (n === 0) break;
        parts.push(buf.slice(0, n));
    }
    let len = 0;
    for (const p of parts) len += p.length;
    const all = new Uint8Array(len);
    len = 0;
    for (const p of parts) { all.set(p, len); len += p.length; }
    return new TextDecoder().decode(all);
}
// os.exec(argv, {block: true}) status: run argv with this process's stdin/stdout/stderr (or the fds given) and return the exit
// code, -signal when a signal killed it, 127 when it cannot be started. opts: cwd, env (replaces the environment), stdin/stdout/stderr fds.
export function system(argv, opts = {}) {
    const o = { stdin: opts.stdin ?? "inherit", stdout: opts.stdout ?? "inherit", stderr: opts.stderr ?? "inherit" };
    if (opts.cwd !== undefined) o.cwd = opts.cwd;
    if (opts.env !== undefined) o.env = opts.env;
    let r;
    try { r = Exec(String(argv[0]), argv.slice(1).map(String), o); } catch (e) { return 127; }
    if (r.code !== null) return r.code;
    return r.signal && typeof posix[r.signal] === "number" ? -posix[r.signal] : -1;
}
// os.readdir(path)[0]: the entry names with "." and "..", [] when the directory cannot be read.
export function readDirNames(path) {
    try { return [".", "..", ...file.readDir(path).map((e) => e.name)]; } catch (e) { return []; }
}
