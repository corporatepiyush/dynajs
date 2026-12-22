/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:pty
/** dyna:pty — child on a pseudo-terminal, no shell (argv array), driven asynchronously.
 * The child runs with this process's privileges. */
declare module "dyna:pty" {
    /** Options for `spawn`. Argument and limit violations throw synchronously (TypeError, RangeError); a failed spawn or exec rejects. */
    interface PtyOptions {
        /** Arguments after the command (no shell). At most 65534; total argv + env bytes at most 1 MiB (RangeError beyond). */
        args?: string[];
        /** Working directory of the child; a missing directory rejects with code "ENOENT". */
        cwd?: string;
        /** The child's entire environment (string values, at most 8192 entries, no NUL); default: this process's. PATH lookup of the command uses it ("/usr/bin:/bin" if absent). */
        env?: Record<string, string>;
        /** TERM when `env` has none; default "xterm-256color". */
        term?: string;
        /** Columns, 1..65535; default 80. */
        cols?: number;
        /** Rows, 1..65535; default 24. */
        rows?: number;
        /** Pixel width reported by TIOCGWINSZ, 0..65535; default 0. */
        pixelWidth?: number;
        /** Pixel height, 0..65535; default 0. */
        pixelHeight?: number;
        /** Start with the slave in raw mode (no echo, no line editing, no signal keys, no output translation); default false (cooked). */
        raw?: boolean;
        /** Bytes read ahead before the child blocks (backpressure), 1..2^30; default 1 MiB.
         * macOS: a child cannot finish exiting until its output is drained, so keep reading or `close()`. */
        maxBuffer?: number;
        /** Bytes of unwritten input one Pty queues, 1..2^30; default 1 MiB. A `write` that does not fit rejects with RangeError (code "ENOBUFS") and sends nothing. */
        maxWrite?: number;
        /** After `close()`: ms before SIGKILL follows the SIGHUP, 0..60000 (0 = SIGKILL at once); default 2000. */
        closeGraceMs?: number;
    }
    /** How a child ended: `code` is null when a signal ended it, `signal` is its name ("SIGINT"). */
    interface PtyExit {
        code: number | null;
        signal: string | null;
    }
    /** A running child and its pty master; created by `spawn`, never by `new`. Iterating yields output chunks until hangup. */
    class Pty implements AsyncIterableIterator<Uint8Array> {
        private constructor();
        /** The child's pid. */
        readonly pid: number;
        /** True after `close()`; read, write, resize, size and mode then throw TypeError. */
        readonly closed: boolean;
        /** True once the child has been reaped. */
        readonly exited: boolean;
        /** Current window size as the child sees it. */
        readonly size: { cols: number; rows: number; pixelWidth: number; pixelHeight: number };
        /** Line-discipline flags of the slave right now (a child switching to raw mode flips them). */
        readonly mode: { canonical: boolean; echo: boolean; signals: boolean; output: boolean };
        /** Reads up to buf.length bytes into a byte view; resolves 0 at hangup (every slave fd closed or leader exited; EIO on Linux too).
         * One read at a time (TypeError otherwise); pending at `close()` rejects. A read error repeats on later reads, except ENOMEM (transient). */
        read(buf: Uint8Array): Promise<number>;
        /** The same as `read` into a fresh chunk of at most 64 KiB: `{ done: true }` at hangup. */
        next(): Promise<IteratorResult<Uint8Array, undefined>>;
        /** Ends iteration without closing the pty. */
        return(): Promise<IteratorResult<Uint8Array, undefined>>;
        /** Sends the string (UTF-8) or bytes in call order, NULs included; resolves when the kernel has taken all of them. Rejects with code "EIO" after hangup. */
        write(data: string | Uint8Array): Promise<void>;
        /** TIOCSWINSZ: cols and rows 1..65535, pixels 0..65535 (RangeError otherwise); the child gets SIGWINCH. Synchronous, no I/O wait. */
        resize(cols: number, rows: number, pixelWidth?: number, pixelHeight?: number): void;
        /** Signals the child's process group by name ("SIGINT", "INT") or number 1..31; default SIGTERM; false if exited.
         * A ^C byte written to a cooked pty raises SIGINT through the line discipline instead. */
        kill(signal?: string | number): boolean;
        /** Resolves with the exit status once the child is reaped; repeated calls share one promise. */
        wait(): Promise<PtyExit>;
        /** Closes the master (child gets SIGHUP), aborts pending reads/writes, SIGKILLs after `closeGraceMs`; resolves when reaped; idempotent.
         * A Pty dropped without close() is killed and reaped on GC; every live child is killed at process exit. */
        close(): Promise<PtyExit>;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<PtyExit>;
        [Symbol.asyncIterator](): this;
    }
    /** Starts `command` (PATH lookup unless it contains "/") as session leader on the pty, every other fd closed; resolves once exec succeeded, else rejects with code "ENOENT", "EACCES", ...
     * Keeps the event loop alive until the child is reaped and the master is closed or at hangup. */
    function spawn(command: string, options?: PtyOptions): Promise<Pty>;
}
