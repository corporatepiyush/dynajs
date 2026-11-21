/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:posix
/** dyna:posix — thin SYNC POSIX calls on fds, ttys, signals and pids; every failure throws PosixError (code "ENOENT", ...), never a [value, err] tuple.
 *  fd, pid, signal, flags and mode are integers checked against their range (RangeError, no wrapping); calls block the calling thread. */
declare module "dyna:posix" {
    /** A failed system call: code is the errno name ("ERRNO_<n>" when unnamed), errno the number, syscall the call, path the path argument if any. */
    class PosixError extends Error {
        constructor(errno: number, syscall?: string, path?: string);
        readonly code: string;
        readonly errno: number;
        readonly syscall: string;
        readonly path?: string;
    }
    /** open(2) with O_CLOEXEC always added; flags default O_RDONLY, mode default 0o666 (0..0o7777, umask applies). A path holding NUL is a TypeError. */
    function open(path: string, flags?: number, mode?: number): number;
    /** Reads into the bytes of `buffer` from byte `offset` (default 0) for `length` (default the rest); returns the count, 0 = EOF. A position (number or bigint >= 0) uses pread.
     *  All numbers are converted before the buffer is touched; a detached or read-only buffer is a TypeError, a range past its end a RangeError. */
    function read(fd: number, buffer: ArrayBuffer | ArrayBufferView, offset?: number, length?: number, position?: number | bigint): number;
    /** Writes bytes (a string as UTF-8; offset/length index those bytes); returns the count, which may be short.
     *  Writing fd 1 or 2 first flushes buffered print/console output. */
    function write(fd: number, data: ArrayBuffer | ArrayBufferView | string, offset?: number, length?: number, position?: number | bigint): number;
    /** Also drops this thread's read/write handlers on fd; closing fd 1 or 2 flushes buffered output first. */
    function close(fd: number): void;
    /** lseek(2); returns the new offset as a bigint when `offset` is a bigint, else a number. whence defaults to SEEK_SET. */
    function seek(fd: number, offset: number | bigint, whence?: number): number | bigint;
    /** The lowest free fd >= 3, close-on-exec. */
    function dup(fd: number): number;
    /** dup2(2): `newFd` is NOT close-on-exec; its handlers are dropped first. Returns newFd. */
    function dup2(fd: number, newFd: number): number;
    /** [readFd, writeFd], both close-on-exec. */
    function pipe(): [number, number];
    /** Never throws for a valid fd number: false for a closed fd or a non-terminal. */
    function isatty(fd: number): boolean;
    /** [columns, rows] from TIOCGWINSZ; ENOTTY when fd is not a terminal. */
    function ttyGetWinSize(fd: number): [number, number];
    /** raw (default true) enters raw mode and saves the first terminal state; false restores it. The saved state is restored at exit. */
    function ttySetRaw(fd: number, raw?: boolean): void;
    /** sig defaults to SIGTERM; 0 only probes. pid 0 and -1 (every process) are a RangeError; a negative pid names a process group. */
    function kill(pid: number, sig?: number): void;
    /** Main thread only (TypeError elsewhere); sig 1..min(NSIG-1, 63). A handler runs on the event loop with no arguments; null restores the default, "ignore" ignores it.
     *  SIGKILL and SIGSTOP throw EINVAL. Exec/Spawn children are still taken down on SIGTERM/SIGINT/SIGHUP only while those keep the default. */
    function signal(sig: number, handler: (() => void) | null | "ignore"): void;
    /** waitpid(2) on one child (pid > 0; RangeError otherwise, so Exec/Spawn children are never reaped by a wildcard). flags: WNOHANG, WUNTRACED.
     *  pid 0 means WNOHANG found nothing; code is the exit status when it exited, signal the number that killed it, else null. */
    function waitpid(pid: number, flags?: number): WaitResult;
    /** waitpid result: pid 0 when WNOHANG found nothing; code = exit status if it exited, signal = the killing signal, else null. */
    interface WaitResult {
        pid: number;
        /** The raw wait status. */
        status: number;
        code: number | null;
        signal: number | null;
    }
    /** Blocks the thread for ms (0..2^31-1, fractions allowed) in 20 ms slices; returns false when cut short by a signal that has a signal() handler (main thread).
     *  The engine interrupt (--timeout-ms, an embedder handler) is checked after each slice and throws the uncatchable interrupt. */
    function sleep(ms: number): boolean;
    /** Monotonic milliseconds since an arbitrary point, microsecond resolution; the clock of performance.now() and every timer deadline. */
    function now(): number;
    /** strerror(3) text for an errno number; unknown numbers give the platform's "Unknown error" text. */
    function strerror(errno: number): string;
    /** Calls the callback (no arguments) when fd is readable on this thread's event loop; null removes it. A live handler keeps the loop running. */
    function setReadHandler(fd: number, fn: (() => void) | null): void;
    /** Calls the callback when fd is writable on this thread's event loop; null removes it. */
    function setWriteHandler(fd: number, fn: (() => void) | null): void;
    const O_RDONLY: number;
    const O_WRONLY: number;
    const O_RDWR: number;
    const O_APPEND: number;
    const O_CREAT: number;
    const O_EXCL: number;
    const O_TRUNC: number;
    const O_NONBLOCK: number;
    const O_NOFOLLOW: number;
    const O_DIRECTORY: number;
    const O_SYNC: number;
    const O_NOCTTY: number;
    /** Always applied by open(); exported for flag arithmetic. */
    const O_CLOEXEC: number;
    const SEEK_SET: number;
    const SEEK_CUR: number;
    const SEEK_END: number;
    const WNOHANG: number;
    const WUNTRACED: number;
    const S_IFMT: number;
    const S_IFIFO: number;
    const S_IFCHR: number;
    const S_IFDIR: number;
    const S_IFBLK: number;
    const S_IFREG: number;
    const S_IFLNK: number;
    const S_IFSOCK: number;
    const S_ISUID: number;
    const S_ISGID: number;
    const S_ISVTX: number;
    const SIGHUP: number;
    const SIGINT: number;
    const SIGQUIT: number;
    const SIGILL: number;
    const SIGTRAP: number;
    const SIGABRT: number;
    const SIGBUS: number;
    const SIGFPE: number;
    const SIGKILL: number;
    const SIGUSR1: number;
    const SIGSEGV: number;
    const SIGUSR2: number;
    const SIGPIPE: number;
    const SIGALRM: number;
    const SIGTERM: number;
    const SIGCHLD: number;
    const SIGCONT: number;
    const SIGSTOP: number;
    const SIGTSTP: number;
    const SIGTTIN: number;
    const SIGTTOU: number;
    const SIGURG: number;
    const SIGXCPU: number;
    const SIGXFSZ: number;
    const SIGVTALRM: number;
    const SIGPROF: number;
    const SIGWINCH: number;
    const SIGIO: number;
    const SIGSYS: number;
}
