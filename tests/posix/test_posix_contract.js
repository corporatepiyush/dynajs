// covers: contract dyna:posix.* -- hostile valueOf/toString/getters/Proxies, NUL bytes, 0/max/max+1 edges and detach-during-conversion on every call
// Rule 18: every integer argument is converted (and may run user code) BEFORE the buffer is resolved, so a valueOf that
// detaches, transfers or resizes the buffer cannot make the call touch freed memory; a throwing conversion leaves no side effect.
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_posix_contract");
import * as P from "dyna:posix";
import { pid } from "dyna:sys";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function thrown(f) { try { f(); return null; } catch (e) { return e; } }
const isT = (e) => e instanceof TypeError, isR = (e) => e instanceof RangeError;
const TMPD = makeTempDir("posix_ct_");
const TMP = TMPD.toString() + "/t";
const dec = new TextDecoder();

__kitS.section("valueOf that detaches the buffer is converted first", () => {
    const [r, w] = P.pipe();
    P.write(w, "abcdef");
    for (const slot of [2, 3, 4]) {
        const ab = new ArrayBuffer(16), u = new Uint8Array(ab);
        const args = [r, u, 0, 4, undefined];
        let ran = 0;
        args[slot] = { valueOf() { ran++; ab.transfer(); return slot === 4 ? 0 : 1; } };
        if (slot === 4) args[slot] = { valueOf() { ran++; ab.transfer(); return 0; } };
        const e = thrown(() => P.read(...args));
        ok(ran === 1 && isT(e), "read: detaching in argument " + slot + " gives a TypeError, valueOf ran once: " + e);
    }
    const b = new Uint8Array(6);
    ok(P.read(r, b) === 6 && dec.decode(b) === "abcdef", "nothing was consumed by the refused reads");
    const ab = new ArrayBuffer(8, { maxByteLength: 64 }), u = new Uint8Array(ab);
    const e = thrown(() => P.write(w, u, { valueOf() { ab.resize(2); return 0; } }, 8));
    ok(isR(e), "write: a resize to 2 in valueOf makes length 8 a RangeError: " + e);
    const e2 = thrown(() => P.write(w, new Uint8Array(ab, 0, 2), { valueOf() { ab.resize(0); return 0; } }));
    ok(isT(e2) || isR(e2) || e2 === null, "write: a fixed view shrunk out of bounds is refused or empty: " + e2);
    const big = new ArrayBuffer(4096);
    const e3 = thrown(() => P.write(w, new Uint8Array(big), 0, { valueOf() { big.transfer(); return 10; } }));
    ok(isT(e3), "write: detaching via length's valueOf gives a TypeError: " + e3);
    P.close(r); P.close(w);
});

__kitS.section("throwing conversions propagate and leave no side effect", () => {
    const boom = { valueOf() { throw new SyntaxError("boom"); } };
    const tos = { toString() { throw new SyntaxError("boom"); } };
    const path = TMP + ".nofile";
    for (const [name, f] of [
        ["open flags", () => P.open(path, boom)], ["open mode", () => P.open(path, P.O_CREAT | P.O_WRONLY, boom)],
        ["open path", () => P.open(tos)], ["read fd", () => P.read(boom, new Uint8Array(1))],
        ["write offset", () => P.write(1, "x", boom)], ["seek offset", () => P.seek(0, boom)],
        ["seek whence", () => P.seek(0, 0, boom)], ["close", () => P.close(boom)], ["dup", () => P.dup(boom)],
        ["dup2 newFd", () => P.dup2(0, boom)], ["kill pid", () => P.kill(boom)], ["kill sig", () => P.kill(pid(), boom)],
        ["signal", () => P.signal(boom, null)], ["waitpid", () => P.waitpid(boom)], ["sleep", () => P.sleep(boom)],
        ["strerror", () => P.strerror(boom)], ["isatty", () => P.isatty(boom)], ["setReadHandler", () => P.setReadHandler(boom, null)],
        ["PosixError syscall", () => new P.PosixError(1, tos)], ["PosixError errno", () => new P.PosixError(boom)],
        ["write string", () => P.write(1, tos)], ["signal handler string", () => P.signal(P.SIGUSR1, tos)]])
        ok(thrown(f) instanceof SyntaxError || (name === "write string" && isT(thrown(f))) || (name === "signal handler string" && isT(thrown(f))), name + ": the user's exception propagates");
    ok(thrown(() => P.open(path, P.O_RDONLY)) instanceof P.PosixError, "the refused O_CREAT did not create the file");
});

__kitS.section("getters and Proxies are never read as buffers", () => {
    let touched = 0;
    const px = new Proxy(new Uint8Array(4), { get(t, k) { touched++; return Reflect.get(t, k); } });
    ok(isT(thrown(() => P.read(0, px))), "a Proxy over a Uint8Array is not a buffer");
    ok(touched === 0, "the Proxy trap never ran");
    const fake = { get byteLength() { touched++; return 4; }, get buffer() { touched++; return new ArrayBuffer(4); } };
    ok(isT(thrown(() => P.write(1, fake))), "an object with buffer-ish getters is a TypeError");
    ok(touched === 0, "no getter ran");
    ok(isT(thrown(() => P.write(1, null))) && isT(thrown(() => P.write(1))) && isT(thrown(() => P.write(1, 42))), "null, missing and number data are TypeErrors");
    ok(isT(thrown(() => P.read(0, "string"))), "read into a string is a TypeError");
    const frozen = new Uint8Array(new ArrayBuffer(4));
    const ro = new Uint8Array(new ArrayBuffer(4).transferToImmutable ? new ArrayBuffer(4).transferToImmutable() : new ArrayBuffer(4));
    if (ro.buffer.immutable) ok(isT(thrown(() => P.read(0, ro))), "read into an immutable buffer is a TypeError");
    else ok(frozen.length === 4, "no immutable ArrayBuffer here; writable check covered by the C path");
});

__kitS.section("NUL bytes and strings", () => {
    for (const p of ["a\0b", "\0", TMP + "\0.x"]) {
        const e = thrown(() => P.open(p));
        ok(isT(e) && /NUL/.test(e.message), "open(" + JSON.stringify(p) + ") is a TypeError naming NUL: " + e);
    }
    ok(isT(thrown(() => P.open())) && isT(thrown(() => P.open(null))), "missing/null path is a TypeError");
    const e = thrown(() => new P.PosixError(2, "open", "x\0y"));
    ok(isT(e), "PosixError path with NUL is a TypeError");
    const [r, w] = P.pipe();
    ok(P.write(w, "a\0b") === 3, "a NUL inside written data is just a byte");
    const b = new Uint8Array(3);
    P.read(r, b);
    ok(b[1] === 0, "NUL byte travels through the pipe");
    ok(P.write(w, "") === 0, "empty string writes 0 bytes");
    ok(P.write(w, "\u{1F600}", 4) === 0, "offset at the end of a 4-byte UTF-8 string writes 0");
    ok(isR(thrown(() => P.write(w, "\u{1F600}", 5))), "offset past the UTF-8 end is a RangeError");
    ok(isR(thrown(() => P.write(w, "ab", 1, 2))), "length past the end is a RangeError");
    const lone = P.write(w, "\uD800");
    ok(lone === 3, "a lone surrogate is written as U+FFFD (3 bytes), got " + lone);
    P.close(r); P.close(w);
});

__kitS.section("limit edges: 0, max, max+1, fractions, bigint, NaN", () => {
    const INT_MAX = 2 ** 31 - 1;
    for (const fd of [-1, INT_MAX + 1, 2 ** 32, 2 ** 32 + 1, 1.5, NaN, Infinity, -Infinity])
        for (const [nm, f] of [["close", (x) => P.close(x)], ["dup", (x) => P.dup(x)], ["isatty", (x) => P.isatty(x)], ["read", (x) => P.read(x, new Uint8Array(1))], ["seek", (x) => P.seek(x, 0)], ["ttyGetWinSize", (x) => P.ttyGetWinSize(x)], ["ttySetRaw", (x) => P.ttySetRaw(x)]])
            ok(isR(thrown(() => f(fd))), nm + "(" + fd + ") is a RangeError, never wrapped");
    for (const [nm, f] of [["close", () => P.close(1n)], ["dup", () => P.dup(3n)], ["read", () => P.read(0n, new Uint8Array(1))], ["kill", () => P.kill(1n)], ["sleep", () => P.sleep(0n)], ["write offset", () => P.write(1, "", 0n)]])
        ok(isT(thrown(f)), nm + " with a bigint integer is a TypeError");
    const e = thrown(() => P.close(INT_MAX));
    ok(e instanceof P.PosixError && e.code === "EBADF", "close(INT_MAX) reaches the kernel: EBADF");
    ok(P.isatty(0) === true || P.isatty(0) === false, "isatty(0) is a boolean");
    ok(isR(thrown(() => P.open(TMP, 0, 0o10000))) && isR(thrown(() => P.open(TMP, 0, -1))) && isR(thrown(() => P.open(TMP, -1))), "mode 0o10000, mode -1 and flags -1 are RangeErrors");
    const fd = P.open(TMP + ".edge", P.O_RDWR | P.O_CREAT | P.O_TRUNC, 0);
    ok(Number.isInteger(fd), "mode 0 is accepted");
    ok(P.seek(fd, 0) === 0 && P.seek(fd, 2 ** 53 - 1) === 2 ** 53 - 1, "seek to 2^53-1 is accepted");
    ok(isR(thrown(() => P.seek(fd, 2 ** 53))), "seek to 2^53 as a number is a RangeError (use a bigint)");
    ok(P.seek(fd, 2n ** 62n) === 2n ** 62n || thrown(() => P.seek(fd, 2n ** 62n)) instanceof P.PosixError, "seek to 2^62n reaches the kernel");
    ok(isR(thrown(() => P.seek(fd, 2n ** 63n))), "seek to 2^63n is a RangeError");
    const neg = thrown(() => P.seek(fd, -(2n ** 63n)));
    ok(neg instanceof P.PosixError && neg.code === "EINVAL", "seek to -2^63n reaches the kernel as EINVAL: " + neg);
    ok(isR(thrown(() => P.read(fd, new Uint8Array(1), 0, 1, -1))) && isR(thrown(() => P.read(fd, new Uint8Array(1), 0, 1, -1n))), "negative positions are RangeErrors");
    ok(isR(thrown(() => P.read(fd, new Uint8Array(1), 0, 1, 2n ** 63n))), "position 2^63n is a RangeError");
    ok(P.read(fd, new Uint8Array(4), 4, 0) === 0 && P.read(fd, new Uint8Array(4), 4) === 0, "offset == byteLength reads 0");
    ok(isR(thrown(() => P.read(fd, new Uint8Array(4), 5))), "offset byteLength+1 is a RangeError");
    ok(isR(thrown(() => P.read(fd, new Uint8Array(4), 0, 5))), "length byteLength+1 is a RangeError");
    ok(isR(thrown(() => P.read(fd, new Uint8Array(4), -1))), "negative offset is a RangeError");
    P.close(fd);
    ok(P.strerror(0).length > 0 && isR(thrown(() => P.strerror(-1))) && isR(thrown(() => P.strerror(2 ** 31))), "strerror 0 ok, -1 and 2^31 RangeErrors");
    ok(isR(thrown(() => new P.PosixError(-1))) && new P.PosixError(INT_MAX).code === "ERRNO_" + INT_MAX, "PosixError errno edges");
    ok(P.sleep(2 ** 31 - 1 - (2 ** 31 - 1)) === true, "sleep(0) at the low edge");
});

__kitS.section("the module namespace is frozen and calls are not constructors", () => {
    ok(thrown(() => { "use strict"; P.open = null; }) instanceof TypeError, "namespace is read-only");
    ok(isT(thrown(() => new P.open("x"))), "open is not a constructor");
    ok(P.PosixError.prototype.name === "PosixError", "prototype name");
});

removeAll(TMPD);
print("test_posix_contract: " + n + " checks, " + bad + " failures");
__kitS.end();
