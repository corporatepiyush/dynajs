// covers: contract dyna:posix.* -- spec for PosixError, fd I/O, seek, dup, pipe, tty, kill, signal, waitpid, constants
import {
    PosixError,
    open,
    read,
    write,
    close,
    seek,
    dup,
    dup2,
    pipe,
    isatty,
    ttyGetWinSize,
    ttySetRaw,
    kill,
    signal,
    waitpid,
    sleep,
    now,
    strerror,
    setReadHandler,
    setWriteHandler,
    O_RDONLY,
    O_WRONLY,
    O_RDWR,
    O_APPEND,
    O_CREAT,
    O_EXCL,
    O_TRUNC,
    O_NONBLOCK,
    O_NOFOLLOW,
    O_DIRECTORY,
    O_SYNC,
    O_NOCTTY,
    O_CLOEXEC,
    SEEK_SET,
    SEEK_CUR,
    SEEK_END,
    WNOHANG,
    WUNTRACED,
    S_IFMT,
    S_IFIFO,
    S_IFCHR,
    S_IFDIR,
    S_IFBLK,
    S_IFREG,
    S_IFLNK,
    S_IFSOCK,
    S_ISUID,
    S_ISGID,
    S_ISVTX,
    SIGHUP,
    SIGINT,
    SIGQUIT,
    SIGILL,
    SIGTRAP,
    SIGABRT,
    SIGBUS,
    SIGFPE,
    SIGKILL,
    SIGUSR1,
    SIGSEGV,
    SIGUSR2,
    SIGPIPE,
    SIGALRM,
    SIGTERM,
    SIGCHLD,
    SIGCONT,
    SIGSTOP,
    SIGTSTP,
    SIGTTIN,
    SIGTTOU,
    SIGURG,
    SIGXCPU,
    SIGXFSZ,
    SIGVTALRM,
    SIGPROF,
    SIGWINCH,
    SIGIO,
    SIGSYS,
} from "dyna:posix";
import { makeTempDir, removeAll, makeDir, symlink } from "dyna:file";
import { pid as getPid } from "dyna:sys";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:posix");
const selfPid = getPid();
const enc = new TextEncoder();
const dec = new TextDecoder();

let tmpDir = null;
let fileSeq = 0;

function nextPath(name) {
    return `${tmpDir.toString()}/${name}_${++fileSeq}`;
}

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-posix-fn-spec-");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

// ============================================================================
// PosixError
// ============================================================================
m.cls("PosixError", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs PosixError with errno, code, syscall, and optional path", (a) => {
            const err = new PosixError(2, "open", "/no/such/file");
            a.expect(err).toBeInstanceOf(Error);
            a.expect(err).toBeInstanceOf(PosixError);
            a.expect(err.errno).toBe(2);
            a.expect(err.code).toBe("ENOENT");
            a.expect(err.syscall).toBe("open");
            a.expect(err.path).toBe("/no/such/file");
            a.expect(err.message.length).toBeGreaterThan(0);

            const errNoPath = new PosixError(9, "read");
            a.expect(errNoPath.errno).toBe(9);
            a.expect(errNoPath.code).toBe("EBADF");
            a.expect(errNoPath.syscall).toBe("read");
            a.expect(errNoPath.path).toBeUndefined();

            const errUnnamed = new PosixError(999999, "custom");
            a.expect(errUnnamed.errno).toBe(999999);
            a.expect(errUnnamed.code).toBe("ERRNO_999999");

            verify.prototypeIntegrity(a, () => {
                const e = new PosixError(22, "seek");
                a.expect(e.code).toBe("EINVAL");
            });
        });
    });
});

// ============================================================================
// open, read, write, close
// ============================================================================
m.fn("open", (t) => {
    t.it("opens files with flags/mode, enforces O_EXCL/O_DIRECTORY/O_NOFOLLOW, and rejects NUL paths", (a) => {
        const p = nextPath("open_basic");
        const fd = open(p, O_RDWR | O_CREAT | O_EXCL, 0o644);
        try {
            a.expect(fd).toBeGreaterThanOrEqual(3);
            a.expect(isatty(fd)).toBe(false);
        } finally {
            close(fd);
        }

        // O_EXCL on existing file throws PosixError EEXIST.
        let exclErr = null;
        try {
            open(p, O_RDWR | O_CREAT | O_EXCL, 0o644);
        } catch (err) {
            exclErr = err;
        }
        a.expect(exclErr).toBeInstanceOf(PosixError);
        a.expect(exclErr.code).toBe("EEXIST");
        a.expect(exclErr.syscall).toBe("open");
        a.expect(exclErr.path).toBe(p);

        // Missing file throws ENOENT.
        let missingErr = null;
        try {
            open(nextPath("missing"), O_RDONLY);
        } catch (err) {
            missingErr = err;
        }
        a.expect(missingErr).toBeInstanceOf(PosixError);
        a.expect(missingErr.code).toBe("ENOENT");

        // O_DIRECTORY on a directory succeeds, on a file fails with ENOTDIR.
        const sub = nextPath("dir");
        makeDir(sub);
        const dfd = open(sub, O_RDONLY | O_DIRECTORY);
        close(dfd);
        let notDirErr = null;
        try {
            open(p, O_RDONLY | O_DIRECTORY);
        } catch (err) {
            notDirErr = err;
        }
        a.expect(notDirErr).toBeInstanceOf(PosixError);
        a.expect(notDirErr.code).toBe("ENOTDIR");

        // O_NOFOLLOW rejects a symlink.
        const lnk = nextPath("link");
        symlink(p, lnk);
        let loopErr = null;
        try {
            open(lnk, O_RDONLY | O_NOFOLLOW);
        } catch (err) {
            loopErr = err;
        }
        a.expect(loopErr).toBeInstanceOf(PosixError);
        a.expect(loopErr.code).toBe("ELOOP");

        // NUL byte in path throws TypeError; out-of-range mode throws RangeError.
        a.expect(() => open(`${p}\0bad`, O_RDONLY)).toThrow(TypeError);
        a.expect(() => open(p, O_RDONLY, -1)).toThrow(RangeError);
        a.expect(() => open(p, O_RDONLY, 0o10000)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => open(x));
    });
});

m.fn("read_write_close", (t) => {
    t.it("reads and writes strings, byte views, slices, and positional pread/pwrite", (a) => {
        const p = nextPath("rw_test");
        const fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0o600);
        try {
            const w1 = write(fd, "hello world!");
            a.expect(w1).toBe(12);

            // Slice write with UTF-8 string offset/length.
            const w2 = write(fd, "XX__END__YY", 2, 7);
            a.expect(w2).toBe(7);

            // Positional pwrite does not alter file cursor (currently at 19).
            const pw = write(fd, enc.encode("WORLD"), 0, 5, 6);
            a.expect(pw).toBe(5);
            a.expect(seek(fd, 0, SEEK_CUR)).toBe(19);

            // Positional pread with number and bigint positions preserves cursor.
            const pbuf = new Uint8Array(5);
            const pr1 = read(fd, pbuf, 0, 5, 6);
            a.expect(pr1).toBe(5);
            a.expect(dec.decode(pbuf)).toBe("WORLD");
            a.expect(seek(fd, 0, SEEK_CUR)).toBe(19);

            const pbuf2 = new Uint8Array(7);
            const pr2 = read(fd, pbuf2, 0, 7, 12n);
            a.expect(pr2).toBe(7);
            a.expect(dec.decode(pbuf2)).toBe("__END__");

            // Seek to start and read into offset slice of buffer.
            a.expect(seek(fd, 0, SEEK_SET)).toBe(0);
            const full = new Uint8Array(24);
            full.fill(0x2e);
            const n = read(fd, full, 2, 19);
            a.expect(n).toBe(19);
            a.expect(dec.decode(full.subarray(2, 21))).toBe("hello WORLD!__END__");
            a.expect(full[0]).toBe(0x2e);
            a.expect(full[21]).toBe(0x2e);

            // EOF returns 0.
            a.expect(read(fd, pbuf)).toBe(0);

            // Range and type checks on read/write.
            a.expect(() => read(fd, pbuf, 10, 1)).toThrow(RangeError);
            a.expect(() => read(fd, pbuf, 0, 10)).toThrow(RangeError);
            a.expect(() => read(fd, pbuf, 0, 1, -1)).toThrow(RangeError);
            a.expect(() => read(fd, "not-a-buffer")).toThrow(TypeError);
            a.expect(() => write(fd, pbuf, 10, 1)).toThrow(RangeError);
            a.expect(() => write(fd, pbuf, 0, 1, -1)).toThrow(RangeError);
            a.expect(() => read(-1, pbuf)).toThrow(RangeError);
            a.expect(() => write(-1, "x")).toThrow(RangeError);
        } finally {
            close(fd);
        }

        // Closing again throws EBADF.
        let ebadf = null;
        try {
            close(fd);
        } catch (err) {
            ebadf = err;
        }
        a.expect(ebadf).toBeInstanceOf(PosixError);
        a.expect(ebadf.code).toBe("EBADF");

        // O_APPEND always appends at end.
        const afd = open(p, O_WRONLY | O_APPEND);
        try {
            a.expect(write(afd, "!")).toBe(1);
        } finally {
            close(afd);
        }
        const rfd = open(p, O_RDONLY);
        try {
            const out = new Uint8Array(32);
            const got = read(rfd, out);
            a.expect(got).toBe(20);
            a.expect(dec.decode(out.subarray(0, got))).toBe("hello WORLD!__END__!");
        } finally {
            close(rfd);
        }

        a.expect(() => close(-1)).toThrow(RangeError);
        a.expect(() => close(NaN)).toThrow(RangeError);
        a.expect(() => close("bad")).toThrow(RangeError);
        a.expect(() => close(2147483648)).toThrow(RangeError);
    });
});

// ============================================================================
// seek
// ============================================================================
m.fn("seek", (t) => {
    t.it("seeks with SEEK_SET, SEEK_CUR, SEEK_END and matches number/bigint return type", (a) => {
        const p = nextPath("seek_test");
        const fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0o600);
        try {
            write(fd, "0123456789");
            a.expect(seek(fd, 0)).toBe(0);
            a.expect(typeof seek(fd, 3, SEEK_SET)).toBe("number");
            a.expect(seek(fd, 2, SEEK_CUR)).toBe(5);
            a.expect(seek(fd, -2, SEEK_END)).toBe(8);

            const bigPos = seek(fd, 4n, SEEK_SET);
            a.expect(typeof bigPos).toBe("bigint");
            a.expect(bigPos).toBe(4n);
            a.expect(seek(fd, 3n, SEEK_CUR)).toBe(7n);
            a.expect(seek(fd, 0n, SEEK_END)).toBe(10n);

            // Seeking before 0 throws EINVAL.
            let einval = null;
            try {
                seek(fd, -1, SEEK_SET);
            } catch (err) {
                einval = err;
            }
            a.expect(einval).toBeInstanceOf(PosixError);
            a.expect(einval.code).toBe("EINVAL");
        } finally {
            close(fd);
        }
        a.expect(() => seek(-1, 0, SEEK_SET)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => seek(x, 0));
    });
});

// ============================================================================
// dup and dup2
// ============================================================================
m.fn("dup_dup2", (t) => {
    t.it("duplicates descriptors sharing offset and supports dup2 target replacement", (a) => {
        const p = nextPath("dup_test");
        const fd1 = open(p, O_RDWR | O_CREAT | O_TRUNC, 0o600);
        let fd2 = -1;
        let fd3 = -1;
        try {
            write(fd1, "abcdef");
            seek(fd1, 0, SEEK_SET);

            fd2 = dup(fd1);
            a.expect(fd2).toBeGreaterThanOrEqual(3);
            a.expect(fd2).not.toBe(fd1);

            // Reading from fd2 advances fd1's shared file offset.
            const b1 = new Uint8Array(2);
            a.expect(read(fd2, b1)).toBe(2);
            a.expect(dec.decode(b1)).toBe("ab");
            a.expect(seek(fd1, 0, SEEK_CUR)).toBe(2);

            // dup2 onto an open fd replaces it cleanly.
            const pOther = nextPath("dup_other");
            fd3 = open(pOther, O_RDWR | O_CREAT | O_TRUNC, 0o600);
            const ret = dup2(fd1, fd3);
            a.expect(ret).toBe(fd3);
            const b2 = new Uint8Array(4);
            a.expect(read(fd3, b2)).toBe(4);
            a.expect(dec.decode(b2)).toBe("cdef");
        } finally {
            if (fd3 >= 0) close(fd3);
            if (fd2 >= 0) close(fd2);
            close(fd1);
        }

        a.expect(() => dup(-1)).toThrow(RangeError);
        a.expect(() => dup2(-1, 5)).toThrow(RangeError);
        a.expect(() => dup2(0, -1)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => dup(x));
    });
});

// ============================================================================
// pipe, setReadHandler, setWriteHandler
// ============================================================================
m.fn("pipe_and_handlers", (t) => {
    t.it("creates a pipe, transfers bytes, reports ESPIPE on seek, and fires read/write handlers", async (a) => {
        const [rfd, wfd] = pipe();
        try {
            a.expect(rfd).toBeGreaterThanOrEqual(3);
            a.expect(wfd).toBeGreaterThanOrEqual(3);
            a.expect(isatty(rfd)).toBe(false);
            a.expect(isatty(wfd)).toBe(false);

            // Seeking on a pipe throws ESPIPE.
            let espipe = null;
            try {
                seek(rfd, 0, SEEK_CUR);
            } catch (err) {
                espipe = err;
            }
            a.expect(espipe).toBeInstanceOf(PosixError);
            a.expect(espipe.code).toBe("ESPIPE");

            // Event-loop write handler fires when pipe is writable.
            await new Promise((resolve) => {
                setWriteHandler(wfd, () => {
                    setWriteHandler(wfd, null);
                    write(wfd, "ping-pipe");
                    resolve();
                });
            });

            // Event-loop read handler fires when bytes are available.
            const received = await new Promise((resolve) => {
                setReadHandler(rfd, () => {
                    setReadHandler(rfd, null);
                    const buf = new Uint8Array(32);
                    const n = read(rfd, buf);
                    resolve(dec.decode(buf.subarray(0, n)));
                });
            });
            a.expect(received).toBe("ping-pipe");

            a.expect(() => setReadHandler(-1, null)).toThrow(RangeError);
            a.expect(() => setWriteHandler(-1, null)).toThrow(RangeError);
            a.expect(() => setReadHandler(rfd, "bad")).toThrow(TypeError);
            a.expect(() => setWriteHandler(wfd, 123)).toThrow(TypeError);
        } finally {
            setReadHandler(rfd, null);
            setWriteHandler(wfd, null);
            close(wfd);
            // EOF after write end closes.
            const eofBuf = new Uint8Array(8);
            a.expect(read(rfd, eofBuf)).toBe(0);
            close(rfd);
        }
    });
});

// ============================================================================
// isatty, ttyGetWinSize, ttySetRaw
// ============================================================================
m.fn("tty_helpers", (t) => {
    t.it("reports isatty=false and ENOTTY for non-terminal fds and validates fd ranges", (a) => {
        const [rfd, wfd] = pipe();
        try {
            a.expect(isatty(rfd)).toBe(false);
            a.expect(isatty(99999)).toBe(false);

            let winErr = null;
            try {
                ttyGetWinSize(rfd);
            } catch (err) {
                winErr = err;
            }
            a.expect(winErr).toBeInstanceOf(PosixError);
            a.expect(winErr.code).toBe("ENOTTY");

            let rawErr = null;
            try {
                ttySetRaw(rfd, true);
            } catch (err) {
                rawErr = err;
            }
            a.expect(rawErr).toBeInstanceOf(PosixError);
            a.expect(rawErr.code).toBe("ENOTTY");

            let restoreErr = null;
            try {
                ttySetRaw(rfd, false);
            } catch (err) {
                restoreErr = err;
            }
            a.expect(restoreErr).toBeInstanceOf(PosixError);
            a.expect(restoreErr.code).toBe("ENOTTY");
        } finally {
            close(rfd);
            close(wfd);
        }

        a.expect(() => isatty(-1)).toThrow(RangeError);
        a.expect(() => ttyGetWinSize(-1)).toThrow(RangeError);
        a.expect(() => ttySetRaw(-1, true)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => isatty(x));
    });
});

// ============================================================================
// kill and signal
// ============================================================================
m.fn("kill_and_signal", (t) => {
    t.it("probes self with sig 0, handles SIGUSR1 via signal(), and rejects dangerous/invalid args", async (a) => {
        // Signal 0 only probes process existence (never fatal).
        kill(selfPid, 0);

        // pid 0 and -1 are rejected with RangeError to prevent broadcast kills.
        a.expect(() => kill(0, 0)).toThrow(RangeError);
        a.expect(() => kill(-1, 0)).toThrow(RangeError);

        // SIGKILL and SIGSTOP cannot be caught or ignored (EINVAL).
        for (const uncatchable of [SIGKILL, SIGSTOP]) {
            let err = null;
            try {
                signal(uncatchable, () => {});
            } catch (e) {
                err = e;
            }
            a.expect(err).toBeInstanceOf(PosixError);
            a.expect(err.code).toBe("EINVAL");
        }

        a.expect(() => signal(0, null)).toThrow(RangeError);
        a.expect(() => signal(-1, null)).toThrow(RangeError);
        a.expect(() => signal(SIGUSR1, "invalid")).toThrow(TypeError);

        // Install a safe non-fatal SIGUSR1 handler, trigger it, then test ignore and restore.
        try {
            let fired = 0;
            const gotSig = new Promise((resolve) => {
                signal(SIGUSR1, () => {
                    fired++;
                    resolve();
                });
            });
            kill(selfPid, SIGUSR1);
            await gotSig;
            a.expect(fired).toBe(1);

            // "ignore" drops SIGUSR1 safely without terminating.
            signal(SIGUSR1, "ignore");
            kill(selfPid, SIGUSR1);
            await new Promise((r) => setTimeout(r, 5));
            a.expect(fired).toBe(1);
        } finally {
            signal(SIGUSR1, null);
        }
    });
});

// ============================================================================
// waitpid
// ============================================================================
m.fn("waitpid", (t) => {
    t.it("rejects non-positive pids with RangeError and non-child pids with ECHILD", (a) => {
        a.expect(() => waitpid(0, WNOHANG)).toThrow(RangeError);
        a.expect(() => waitpid(-1, WNOHANG)).toThrow(RangeError);
        a.expect(() => waitpid(selfPid, WNOHANG | WUNTRACED)).toThrow(PosixError);

        let echild = null;
        try {
            waitpid(selfPid, WNOHANG);
        } catch (err) {
            echild = err;
        }
        a.expect(echild).toBeInstanceOf(PosixError);
        a.expect(echild.code).toBe("ECHILD");
        verify.hostileArgs(a, (x) => waitpid(x));
    });
});

// ============================================================================
// sleep, now, strerror
// ============================================================================
m.fn("sleep_now_strerror", (t) => {
    t.it("provides monotonic now(), synchronous sleep(), and strerror() descriptions", (a) => {
        const t1 = now();
        a.expect(typeof t1).toBe("number");
        a.expect(Number.isFinite(t1)).toBe(true);
        a.expect(t1).toBeGreaterThanOrEqual(0);

        a.expect(sleep(0)).toBe(true);
        a.expect(sleep(1)).toBe(true);

        const t2 = now();
        a.expect(t2).toBeGreaterThanOrEqual(t1);

        a.expect(() => sleep(-1)).toThrow(RangeError);
        a.expect(() => sleep(NaN)).toThrow(RangeError);
        a.expect(() => sleep(Infinity)).toThrow(RangeError);

        const msgEnoent = strerror(2);
        a.expect(typeof msgEnoent).toBe("string");
        a.expect(msgEnoent.length).toBeGreaterThan(0);
        const msgUnknown = strerror(999999);
        a.expect(typeof msgUnknown).toBe("string");
        a.expect(msgUnknown.length).toBeGreaterThan(0);

        verify.hostileArgs(a, (x) => strerror(x));
        verify.prototypeIntegrity(a, () => {
            a.expect(typeof now()).toBe("number");
        });
    });
});

// ============================================================================
// Constants
// ============================================================================
m.fn("constants", (t) => {
    t.it("exports all open, seek, wait, mode-bit, and signal constants as finite integers", (a) => {
        const openFlags = [
            O_RDONLY, O_WRONLY, O_RDWR, O_APPEND, O_CREAT, O_EXCL, O_TRUNC,
            O_NONBLOCK, O_NOFOLLOW, O_DIRECTORY, O_SYNC, O_NOCTTY, O_CLOEXEC,
        ];
        for (const c of openFlags) {
            a.expect(Number.isInteger(c)).toBe(true);
        }

        a.expect(SEEK_SET).toBe(0);
        a.expect(SEEK_CUR).toBe(1);
        a.expect(SEEK_END).toBe(2);
        a.expect(Number.isInteger(WNOHANG)).toBe(true);
        a.expect(Number.isInteger(WUNTRACED)).toBe(true);

        const modeBits = [
            S_IFMT, S_IFIFO, S_IFCHR, S_IFDIR, S_IFBLK, S_IFREG, S_IFLNK, S_IFSOCK,
            S_ISUID, S_ISGID, S_ISVTX,
        ];
        for (const c of modeBits) {
            a.expect(Number.isInteger(c)).toBe(true);
            a.expect(c).toBeGreaterThan(0);
        }

        const sigs = [
            SIGHUP, SIGINT, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGBUS, SIGFPE,
            SIGKILL, SIGUSR1, SIGSEGV, SIGUSR2, SIGPIPE, SIGALRM, SIGTERM, SIGCHLD,
            SIGCONT, SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU, SIGURG, SIGXCPU, SIGXFSZ,
            SIGVTALRM, SIGPROF, SIGWINCH, SIGIO, SIGSYS,
        ];
        for (const s of sigs) {
            a.expect(Number.isInteger(s)).toBe(true);
            a.expect(s).toBeGreaterThan(0);
        }
    });
});

m.run();
