// covers: integration dyna:posix.open dyna:posix.read dyna:posix.write dyna:posix.close dyna:posix.seek dyna:posix.dup dyna:posix.dup2 dyna:posix.pipe dyna:posix.isatty dyna:posix.ttyGetWinSize dyna:posix.ttySetRaw dyna:posix.strerror dyna:posix.PosixError -- fd round trips through pipes and files, errno names, close-on-exec
// Oracle: the bytes written come back unchanged, lseek's own answer agrees, and every
// failure is a PosixError (FD_CLOEXEC itself is checked by fcntl in tests/posix/test_posix_isweep.c) whose code/errno/syscall/path name the call; nothing returns a [value, err] tuple.
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_posix_fd");
import * as P from "dyna:posix";
import { Exec } from "dyna:sys";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function eq(a, b, what) { const j = (v) => JSON.stringify(v, (k, x) => typeof x === "bigint" ? x + "n" : x); const x = j(a), y = j(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); }
function thrown(f) { try { f(); return null; } catch (e) { return e; } }
const TMPD = makeTempDir("posix_fd_");
const TMP = TMPD.toString() + "/t";
const dec = new TextDecoder();

__kitS.section("pipe round trip with strings and views", () => {
    const [r, w] = P.pipe();
    ok(Number.isInteger(r) && Number.isInteger(w) && r !== w && r >= 3 && w >= 3, "pipe gives two fds >= 3");
    eq(P.write(w, "héllo"), 6, "a string is written as UTF-8 (6 bytes)");
    eq(P.write(w, "abcdef", 2, 3), 3, "offset/length index the UTF-8 bytes");
    const big = new Uint8Array(16);
    eq(P.write(w, new Uint8Array([1, 2, 3, 4]).subarray(1)), 3, "a subarray writes its own window");
    eq(P.read(r, big), 12, "read returns what is buffered");
    eq(dec.decode(big.subarray(0, 9)), "héllocde", "bytes come back in order");
    eq([...big.subarray(9, 12)], [2, 3, 4], "subarray bytes");
    const dv = new DataView(new ArrayBuffer(8), 2, 4);
    P.write(w, "WXYZ");
    eq(P.read(r, dv), 4, "read into a DataView window");
    eq(dec.decode(new Uint8Array(dv.buffer, 2, 4)), "WXYZ", "DataView window filled at its offset");
    P.write(w, "12345");
    const ab = new ArrayBuffer(10);
    eq(P.read(r, ab, 3, 2), 2, "read into an ArrayBuffer at offset 3 length 2");
    eq(dec.decode(new Uint8Array(ab, 3, 2)), "12", "ArrayBuffer filled at its offset");
    eq(P.read(r, new Uint8Array(0)), 0, "zero-length read returns 0 without blocking");
    P.close(w);
    const rest = new Uint8Array(8);
    eq(P.read(r, rest), 3, "the rest after the writer closed");
    eq(P.read(r, rest), 0, "EOF reads 0");
    P.close(r);
    const e = thrown(() => P.close(r));
    ok(e instanceof P.PosixError && e.code === "EBADF" && e.syscall === "close", "double close is EBADF: " + e);
});

__kitS.section("files: open flags, positioned I/O, seek with number and bigint", () => {
    const path = TMP + ".bin";
    const fd = P.open(path, P.O_RDWR | P.O_CREAT | P.O_TRUNC, 0o600);
    eq(P.write(fd, "0123456789"), 10, "write 10 bytes");
    eq(P.seek(fd, 0, P.SEEK_CUR), 10, "offset after write");
    eq(P.seek(fd, 2n, P.SEEK_SET), 2n, "bigint offset gives a bigint");
    const b = new Uint8Array(3);
    eq(P.read(fd, b), 3, "read after seek");
    eq(dec.decode(b), "234", "read from offset 2");
    eq(P.read(fd, b, 0, 2, 7), 2, "pread at position 7");
    eq(dec.decode(b.subarray(0, 2)), "78", "pread bytes");
    eq(P.seek(fd, 0, P.SEEK_CUR), 5, "pread leaves the offset alone");
    eq(P.write(fd, "AB", 0, 2, 8n), 2, "pwrite at bigint position 8");
    eq(P.seek(fd, -1, P.SEEK_END), 9, "SEEK_END with a negative offset");
    eq(P.read(fd, b, 0, 1), 1, "read last byte");
    eq(dec.decode(b.subarray(0, 1)), "B", "pwrite landed");
    const e = thrown(() => P.seek(fd, -100, P.SEEK_SET));
    ok(e instanceof P.PosixError && e.code === "EINVAL" && e.syscall === "seek", "seek before 0 is EINVAL: " + e);
    P.close(fd);
    const rd = P.open(path);
    const all = new Uint8Array(16);
    eq(dec.decode(all.subarray(0, P.read(rd, all))), "01234567AB", "O_RDONLY default reads the file");
    const we = thrown(() => P.write(rd, "x"));
    ok(we instanceof P.PosixError && we.code === "EBADF", "write on O_RDONLY is EBADF: " + we);
    P.close(rd);
    const ex = thrown(() => P.open(path, P.O_WRONLY | P.O_CREAT | P.O_EXCL));
    ok(ex instanceof P.PosixError && ex.code === "EEXIST" && ex.path === path && ex.syscall === "open", "O_EXCL on an existing file is EEXIST with the path: " + ex);
    const nf = thrown(() => P.open(TMP + ".missing"));
    ok(nf instanceof P.PosixError && nf instanceof Error && nf.code === "ENOENT" && nf.errno > 0 && nf.name === "PosixError", "missing file: ENOENT PosixError");
    ok(nf.message.includes("ENOENT") && nf.message.includes("posix.open") && nf.message.includes(".missing"), "message names call, path and code: " + nf.message);
    const dir = thrown(() => P.open(path, P.O_RDONLY | P.O_DIRECTORY));
    ok(dir instanceof P.PosixError && dir.code === "ENOTDIR", "O_DIRECTORY on a file is ENOTDIR: " + dir);
    Exec("/bin/rm", ["-f", path]);
});

__kitS.section("dup and dup2", () => {
    const [r, w] = P.pipe();
    const d = P.dup(w);
    ok(d >= 3 && d !== w, "dup gives a new fd >= 3");
    P.write(d, "via-dup");
    const target = P.dup(r);
    eq(P.dup2(w, target), target, "dup2 returns newFd");
    P.write(target, "+dup2");
    P.close(w); P.close(d); P.close(target);
    const b = new Uint8Array(32);
    eq(dec.decode(b.subarray(0, P.read(r, b))), "via-dup+dup2", "both duplicates write to the same pipe");
    P.close(r);
    const e = thrown(() => P.dup(r));
    ok(e instanceof P.PosixError && e.code === "EBADF" && e.syscall === "dup", "dup of a closed fd is EBADF");
    const e2 = thrown(() => P.dup2(r, 60));
    ok(e2 instanceof P.PosixError && e2.code === "EBADF" && e2.syscall === "dup2", "dup2 of a closed fd is EBADF");
});

__kitS.section("isatty, ttyGetWinSize and ttySetRaw on non-terminals", () => {
    const [r, w] = P.pipe();
    eq(P.isatty(r), false, "a pipe is not a tty");
    P.close(r); P.close(w);
    eq(P.isatty(r), false, "a closed fd is not a tty (no throw)");
    eq(P.isatty(2147483647), false, "INT_MAX fd is not a tty");
    const [r2, w2] = P.pipe();
    const e = thrown(() => P.ttyGetWinSize(r2));
    ok(e instanceof P.PosixError && e.code === "ENOTTY" && e.syscall === "ttyGetWinSize", "ttyGetWinSize on a pipe is ENOTTY: " + e);
    const e2 = thrown(() => P.ttySetRaw(r2));
    ok(e2 instanceof P.PosixError && e2.code === "ENOTTY" && e2.syscall === "ttySetRaw", "ttySetRaw on a pipe is ENOTTY: " + e2);
    const e3 = thrown(() => P.ttySetRaw(r2, false));
    ok(e3 === null || e3 instanceof P.PosixError, "restore without a saved state is harmless or a PosixError");
    P.close(r2); P.close(w2);
});

__kitS.section("strerror and PosixError construction", () => {
    ok(/no such file/i.test(P.strerror(2)), "strerror(ENOENT): " + P.strerror(2));
    ok(typeof P.strerror(99999) === "string" && P.strerror(99999).length > 0, "unknown errno has text");
    const e = new P.PosixError(2, "stat", "/x");
    ok(e instanceof Error && e instanceof P.PosixError, "constructible");
    eq([e.code, e.errno, e.syscall, e.path], ["ENOENT", 2, "stat", "/x"], "fields");
    const f = P.PosixError(13);
    eq([f.code, f.errno], ["EACCES", 13], "callable without new");
    eq(new P.PosixError(99999).code, "ERRNO_99999", "unnamed errno");
    const thrownErr = thrown(() => P.open(TMP + ".nostack"));
    ok(typeof thrownErr.stack === "string" && thrownErr.stack.includes("test_posix_fd.js"), "a thrown PosixError carries the JS stack");
    class Sub extends P.PosixError {}
    const s = new Sub(1, "x");
    ok(s instanceof Sub && s instanceof P.PosixError && s.code === "EPERM", "subclassable");
    ok(Object.getPrototypeOf(P.PosixError.prototype) === Error.prototype, "prototype chain reaches Error.prototype");
});

__kitS.section("constants", () => {
    for (const k of ["O_RDONLY", "O_WRONLY", "O_RDWR", "O_APPEND", "O_CREAT", "O_EXCL", "O_TRUNC", "O_NONBLOCK", "O_NOFOLLOW", "O_DIRECTORY", "O_SYNC", "O_NOCTTY", "O_CLOEXEC", "SEEK_SET", "SEEK_CUR", "SEEK_END", "WNOHANG", "WUNTRACED", "S_IFMT", "S_IFREG", "S_IFDIR", "SIGINT", "SIGTERM", "SIGKILL", "SIGUSR1", "SIGCHLD", "SIGWINCH"])
        ok(Number.isInteger(P[k]), k + " is an integer");
    eq([P.SEEK_SET, P.SEEK_CUR, P.SEEK_END, P.SIGINT, P.SIGKILL, P.SIGTERM], [0, 1, 2, 2, 9, 15], "POSIX-fixed values");
    eq(P.S_IFREG & P.S_IFMT, P.S_IFREG, "S_IFREG within S_IFMT");
});

removeAll(TMPD);
print("test_posix_fd: " + n + " checks, " + bad + " failures");
__kitS.end();
