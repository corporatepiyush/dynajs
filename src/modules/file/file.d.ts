/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:file
/** dyna:file — the filesystem: Path values, whole-file and buffered IO, atomic writes, locks, watchers, globs, temp files, platform directories. */
declare module "dyna:file" {
    /** A path argument: a Path, or a string converted exactly as new Path(s). */
    type PathLike = string | Path;
    /** writeFile options. */
    interface WriteFileOptions {
        append?: boolean;
        /** Temp file beside the target, sync (see fsync), rename over it, sync the directory: readers and crashes see old or new, never a mix (not with append: TypeError).
         *  A NEW inode (open handles and hard links keep the old data) with the target's mode bits, not its owner; a symlink's target is replaced; failure leaves it untouched. */
        atomic?: boolean;
        /** With {atomic} only (else TypeError), default true: sync file and directory (F_FULLFSYNC on Darwin, about 10 ms).
         *  false: no sync; still atomic for readers and process crashes, not across power loss. */
        fsync?: boolean;
        /** A string payload is written as WTF-8: a lone surrogate keeps its 3-byte form (ED A0..BF xx) instead of U+FFFD; readFile {wtf8} returns the same string. */
        wtf8?: boolean;
    }
    type WatchEventKind = "change" | "add" | "addDir" | "unlink" | "unlinkDir";
    /** One watcher event; path is a plain string. */
    interface WatchEvent {
        path: string;
        kind: WatchEventKind;
    }
    /** Watcher options; must be an object when given (else TypeError). */
    interface WatcherOptions {
        recursive?: boolean;
        /** Quiet time before a rescan; default 50; coerced to a number; outside 0..2**31-1 or NaN is a RangeError. */
        debounceMs?: number;
        /** Not an array of strings: TypeError. */
        ignore?: string[];
    }
    /** An immutable, refcounted handle over one normalized path. Every dyna:file path parameter (PathLike) takes a Path or a string (converted as new Path(s)); else TypeError. */
    class Path {
        /** Joins and normalizes (1+ segments). An absolute result's parent is canonicalized by realpath(3) (/tmp/x -> /private/tmp/x on macOS; a missing parent stays as joined),
         *  the last component is never followed (unless the parent is "/"); every returned Path gets this; join()/resolve() are lexical; relative paths are untouched. */
        constructor(first: PathLike, ...segments: PathLike[]);
        /** Current working directory. */
        static cwd(): Path;
        /** $HOME, else the passwd entry (empty counts as unset); InternalError when neither exists. */
        static home(): Path;
        /** $TMPDIR, else /tmp, trailing slash stripped. */
        static temp(): Path;
        /** True when `v` is a Path. */
        static isPath(v: unknown): v is Path;
        /** "/" on this platform. */
        static readonly sep: string;
        /** ":" on this platform. */
        static readonly delimiter: string;
        /** The parent directory as a new Path. */
        get dirname(): Path;
        /** The final component as a string. */
        get basename(): string;
        /** The extension, including the dot. */
        get extname(): string;
        /** Whether the path is absolute. */
        get isAbsolute(): boolean;
        /** `this` leads, then the arguments; returns a new Path. */
        join(...segments: PathLike[]): Path;
        /** join resolving `.`/`..` LEXICALLY (an absolute argument rebases; no filesystem access; NUL: TypeError), without a trailing slash. A relative result stays relative
         *  (never rooted at "/" or the cwd): Path("a").resolve("../../b") is "../b", an empty result is ".". */
        resolve(...segments: PathLike[]): Path;
        /** The relative path from `this` to `other`; a relative side is taken against the current directory. */
        relativeTo(other: PathLike): Path;
        /** Byte equality of the normalized forms; false for a non-Path argument. */
        equals(other: unknown): boolean;
        /** Basename with the given suffix removed. */
        basenameWithout(suffix: string): string;
        toString(): string;
        toJSON(): string;
    }

    /** stat/lstat result. */
    interface Stat {
        size: number;
        mode: number;
        isDir: boolean;
        isFile: boolean;
        isSymlink: boolean;
        mtimeMs: number;
        atimeMs: number;
        ctimeMs: number;
        uid: number;
        gid: number;
        ino: number;
        nlink: number;
    }

    /** A web File (globalThis.File, not this module's File) over the file at path: name is the last path component, type "", size from stat; bytes are read when a method asks.
     *  A path holding NUL is a TypeError; a missing file throws. Reads fail with NotReadableError once the file's identity, size or mtime changed (File API snapshot). */
    function openAsBlob(path: string): globalThis.File;

    /** The pull shape lines() and dyna:json ndjson() also take: read(buf) resolves the bytes filled, 0 = EOF; close() is called at EOF or break. */
    interface LineSource {
        read(buf: Uint8Array): Promise<number>;
        close?(): void;
    }
    /** encoding: only "utf-8" (else TypeError); batch: yield string[], every complete line of one source read (never empty, at most 65536). */
    interface LinesOptions {
        encoding?: string;
        batch?: boolean;
    }
    /** Lines of a ReadableStream (locked until the end) or LineSource, split in C across any chunk boundary: CRLF stripped, empty lines and an unterminated last line kept.
     *  `break` cancels the source; a bad read() count is a RangeError, next() while a read is pending a TypeError; reads at most 64 KiB. */
    function lines(src: LineSource | ReadableStream<BufferSource | string>, opts?: LinesOptions & { batch?: false }): AsyncIterableIterator<string>;
    function lines(src: LineSource | ReadableStream<BufferSource | string>, opts: LinesOptions & { batch: true }): AsyncIterableIterator<string[]>;

    /** A handle over one path; every method is the free function with the path supplied once. */
    class File {
        /** Accepts a Path or a string. */
        constructor(path: PathLike);
        readonly path: Path;
        /** Whole file as a string; invalid UTF-8 becomes U+FFFD. */
        readText(): string;
        /** Whole file as a Uint8Array. */
        readBytes(): Uint8Array;
        /** Write string or bytes; {append:true} appends; returns the byte count. */
        writeText(data: BufferSource | string, opts?: { append?: boolean }): number;
        /** Alias of writeText. */
        writeBytes(data: BufferSource | string, opts?: { append?: boolean }): number;
        /** writeText with append supplied. */
        append(data: BufferSource | string): number;
        /** File metadata, following symlinks (lstat() describes the link itself). */
        stat(): Stat;
        lstat(): Stat;
        /** Boolean; never throws. */
        exists(): boolean;
        /** Unlink the file or empty directory. */
        remove(): void;
        /** The resolved Path. */
        realPath(): Path;
        /** Change permissions. */
        chmod(mode: number): void;
        /** move() of this file; on success the handle names the new location. */
        moveTo(dest: PathLike): this;
        /** Byte copy to a new File; refuses an existing destination unless `{overwrite: true}`. */
        copyTo(dest: PathLike, opts?: { overwrite?: boolean }): File;
        /** Byte stream (chunks <= 64 KiB, BYOB) opened at first read (ENOENT, or ENXIO for a dry writerless FIFO, errors it); fd closes at EOF/cancel/error/GC.
         *  pipeTo(writable()) copies in C; onto itself: TypeError. tee or your own loop writing the file being read is unguarded: it can fill the disk or cut the file. */
        readable(): ReadableStream<Uint8Array>;
        /** Opens at the first non-empty write or close() (truncates unless append; abort() before leaves it; a pipe still reading it: TypeError; a FIFO
         *  with no reader: ENXIO). BufferSource or string; bufferSize 4 KiB..64 MiB (128 KiB); big chunks writev uncopied; errors are sticky. */
        writable(opts?: { append?: boolean; bufferSize?: number }): WritableStream<BufferSource | string>;
        /** Opens a buffered FileReader on this file. */
        reader(opts?: { bufferSize?: number }): FileReader;
        /** Opens a buffered FileWriter; `append` adds to the end, `preallocate` reserves bytes up front. */
        writer(opts?: { bufferSize?: number; preallocate?: number; append?: boolean }): FileWriter;
        toString(): string;
        toJSON(): string;
    }

    /** Buffered sequential reader. read/readLine/readAll are STRING paths (UTF-8, invalid bytes become U+FFFD); readInto/readBytes are raw BYTE paths. */
    class FileReader implements DynResource {
        /** bufferSize defaults to 128 KiB (clamped to 4 KiB..64 MiB). Never blocks in open: a named FIFO with no writer and no data throws ENXIO. */
        constructor(path: PathLike, opts?: { bufferSize?: number });
        /** Up to `n` bytes as a string, "" at EOF; `n` omitted, negative or at least 2**53 (Infinity) reads all, NaN reads none. */
        read(n?: number): string;
        /** The next line without its trailing newline; null at a clean EOF. */
        readLine(): string | null;
        /** The rest of the file. */
        readAll(): string;
        /** Copies up to `buf.length` raw bytes into `buf`; returns the count, 0 = EOF. No UTF-8 repair. */
        readInto(buf: WritableBufferSource): number;
        /** Up to `n` raw bytes as a fresh Uint8Array (empty at EOF); `n` omitted reads all. */
        readBytes(n?: number): Uint8Array;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Buffered sequential writer; flushes buffered bytes on teardown. */
    class FileWriter implements DynResource {
        /** bufferSize defaults to 128 KiB; `append` adds to the end; `preallocate` reserves bytes up front.
         *  Never blocks in open: a FIFO with no reader throws ENXIO. */
        constructor(path: PathLike, opts?: { bufferSize?: number; preallocate?: number; append?: boolean });
        /** Accepts a string, ArrayBuffer, or any TypedArray/DataView; returns bytes accepted. */
        write(data: BufferSource | string): number;
        /** Push buffered bytes to the fd. */
        flush(): void;
        /** Flush then durable-sync (F_FULLFSYNC on Darwin). */
        sync(): void;
        /** Flushes, closes, then throws (with .code) if the flush failed; a buffer not flushed before sys.exit() is lost. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** An advisory exclusive lock via flock(2). */
    class FileLock implements DynResource {
        /** `retry` extra attempts (default 0: fail at once when held), spaced `retryMs` apart (default 100); non-finite or negative is a RangeError. */
        constructor(path: PathLike, opts?: { retry?: number; retryMs?: number });
        /** Calls fn, then releases the lock no matter what fn did; the lock is consumed. */
        withLock<T>(fn: () => T): T;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Kernel-event watching (kqueue/inotify); events reach the start() callback and async iteration. `ignore` patterns match like Glob (braces expand, over 4096
     *  alternatives: RangeError) against the relative path and the bare name. */
    class Watcher implements DynResource {
        constructor(path: PathLike, opts?: WatcherOptions);
        /** Arms the watch; a restart reopens the event stream a stop() ended; throws when already started, keeping the first callback. An exception from cb is dropped. */
        start(cb?: (event: WatchEvent) => void): void;
        /** Halts the watch and ends the stream: buffered events still drain through next(), then { done: true }. Idempotent; start() may follow. */
        stop(): void;
        /** One async pull: a Promise of { value, done }; a parked pull resolves done on stop()/close(). */
        next(): Promise<{ value: WatchEvent; done: false } | { value: undefined; done: true }>;
        /** What a for-await `break` calls: ends the iteration now (buffered events dropped) and stops the watch. */
        return(): Promise<{ value: undefined; done: true }>;
        /** The watcher itself, so `for await (const ev of w)` works. */
        [Symbol.asyncIterator](): AsyncIterator<WatchEvent>;
        /** `{ entries, directories, events, truncated, debounceMs }`. */
        stats(): { entries: number; directories: number; events: number; truncated: boolean; debounceMs: number };
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** A compiled glob for LEXICAL whole-path matching: braces expand as glob() (over 4096: RangeError); `*`, `**` and `?` all cross `/`, no leading-dot rule;
     *  a `**` followed by `/` needs that slash, so the recursive .tmp pattern misses a top-level a.tmp that `*.tmp` matches. */
    class Glob {
        constructor(pattern: string);
        /** Lexical match only, no filesystem access; a string is matched as written, a NUL in it or in a pattern is a TypeError. */
        matches(path: PathLike): boolean;
        /** One-shot `new Glob(pattern).matches(path)`; a Path contributes its normalised bytes, a string is used verbatim. */
        static match(path: PathLike, pattern: string): boolean;
        /** The glob() walk with an optional cwd; returns matching Paths. */
        expand(cwd?: PathLike): Path[];
        /** The subset of the array matching the pattern. */
        filter<T extends PathLike>(paths: T[]): T[];
        readonly pattern: string;
        /** True when the pattern has `*`, `?`, `[` or a brace group that expands to more than one alternative. */
        readonly hasWildcard: boolean;
    }

    /** Whole file as a string (invalid UTF-8 becomes U+FFFD); `{bytes: true}` returns a Uint8Array. Symlinks anywhere in the path are followed.
     *  `{wtf8: true}`: WTF-8 surrogate code points (ED A0..BF xx) become lone UTF-16 units, other ill-formed bytes U+FFFD (with bytes: TypeError). */
    function readFile(path: PathLike, opts: { bytes: true }): Uint8Array;
    function readFile(path: PathLike, opts?: { bytes?: false; wtf8?: boolean }): string;
    function readFile(path: PathLike, opts?: { bytes?: boolean; wtf8?: boolean }): string | Uint8Array;
    /** Whole file as a Uint8Array; same as `readFile(path, {bytes: true})`. */
    function readBytes(path: PathLike): Uint8Array;
    /** Writes a string (well-formed UTF-8: lone surrogate -> U+FFFD, unless {wtf8}) or bytes; O_CREAT, truncate unless append; returns the byte count; undefined/null: TypeError.
     *  {atomic} never exposes a half-written file (see WriteFileOptions). */
    function writeFile(path: PathLike, data: BufferSource | string, opts?: WriteFileOptions): number;
    /** Promise twins of readFile/readBytes/writeFile, the 14 path calls (stat..chmod, same results and errors), open(), reader(), writer(); I/O and UTF-8 repair on the I/O pool.
     *  Argument errors throw synchronously; I/O errors reject with the sync error shape; a pending request rejects at engine shutdown. */
    namespace async {
        /** A relative path resolves against the cwd when the pool runs, not at the call; with no I/O reactor it rejects InternalError (no disk I/O on the JS thread). */
        function readFile(path: PathLike, opts: { bytes: true }): Promise<Uint8Array>;
        function readFile(path: PathLike, opts?: { bytes?: false; wtf8?: boolean }): Promise<string>;
        function readFile(path: PathLike, opts?: { bytes?: boolean; wtf8?: boolean }): Promise<string | Uint8Array>;
        function readBytes(path: PathLike): Promise<Uint8Array>;
        /** Un-awaited requests run in parallel, unordered, last finish wins; an atomic write is one whole payload, plain writes to one path may interleave. */
        function writeFile(path: PathLike, data: BufferSource | string, opts?: WriteFileOptions): Promise<number>;
        /** Sync stat stays (about 3x faster on a warm cache) but blocks the JS thread on a slow or network filesystem: use this there. */
        function stat(path: PathLike): Promise<Stat>;
        function lstat(path: PathLike): Promise<Stat>;
        function exists(path: PathLike): Promise<boolean>;
        function readDir(path: PathLike): Promise<{ name: string; isDir: boolean; isFile: boolean; isSymlink: boolean }[]>;
        function makeDir(path: PathLike, opts?: { recursive?: boolean; mode?: number }): Promise<void>;
        function remove(path: PathLike): Promise<void>;
        function removeAll(path: PathLike): Promise<void>;
        function rename(from: PathLike, to: PathLike): Promise<void>;
        function copyFile(from: PathLike, to: PathLike, opts?: { overwrite?: boolean }): Promise<number>;
        function move(from: PathLike, to: PathLike): Promise<void>;
        function symlink(target: string, linkpath: PathLike): Promise<void>;
        function readLink(path: PathLike): Promise<string>;
        function realPath(path: PathLike): Promise<Path>;
        function chmod(path: PathLike, mode: number): Promise<void>;
        /** flags "r" (default) | "r+" | "w" | "w+" | "wx" | "a" | "a+", O_CLOEXEC always; mode 0..0o7777 (default 0o666, else RangeError) for a created file. */
        function open(path: PathLike, opts?: { flags?: "r" | "r+" | "w" | "w+" | "wx" | "a" | "a+"; mode?: number }): Promise<FileHandle>;
        /** An open fd from open(): its calls run one at a time on the I/O pool in call order; after close() every call rejects EBADF.
         *  Dropped unclosed, GC closes the fd on the JS thread; at engine shutdown queued calls reject and the fd closes after the in-flight one. */
        interface FileHandle {
            /** Up to n bytes (default 65536, 0..2^30 else RangeError), short only at EOF; pos reads there without moving the cursor. */
            read(n?: number, pos?: number): Promise<Uint8Array>;
            /** Fills view (copied in at completion: only what still fits a shrunk view; a detached view rejects TypeError); resolves the count. */
            read(view: WritableBufferSource, pos?: number): Promise<number>;
            /** Writes all of data (copied at the call); pos writes there without moving the cursor (O_APPEND handles write at the end). */
            write(data: BufferSource | string, pos?: number): Promise<number>;
            /** Sync lseek, whence "set" (default) | "cur" | "end"; returns the new offset; TypeError while a call is queued or in flight. */
            seek(offset: number, whence?: "set" | "cur" | "end"): number;
            /** F_FULLFSYNC on Darwin (fsync where refused), fsync elsewhere. */
            sync(): Promise<void>;
            stat(): Promise<Stat>;
            /** Runs after the queued calls; a second close() resolves at once. */
            close(): Promise<void>;
            readonly closed: boolean;
            [Symbol.asyncDispose](): Promise<void>;
        }
        /** Buffered FileReader twin; bufferSize as FileReader (128 KiB, clamped 4 KiB..64 MiB); open, fills and close run on the I/O pool.
         *  With nothing queued, a line or read(n) already buffered settles on the JS thread (tens of ns vs a ~4 us pool hop, measured). */
        function reader(path: PathLike, opts?: { bufferSize?: number }): Promise<AsyncFileReader>;
        /** Buffered FileWriter twin (mode 0644, truncates unless append); preallocate reserves bytes, failure ignored.
         *  With nothing queued, a write that fits the buffer is copied on the JS thread; flushes and larger writes run on the I/O pool. */
        function writer(path: PathLike, opts?: { bufferSize?: number; preallocate?: number; append?: boolean }): Promise<AsyncFileWriter>;
        /** Calls queue in order; strings repair invalid UTF-8 to U+FFFD; after close, reads reject EBADF and next/return resolve done. */
        interface AsyncFileReader {
            /** Up to n bytes (0..2^30 else RangeError) as a string, "" at EOF; n omitted reads all, over 2^30 rejects RangeError. */
            read(n?: number): Promise<string>;
            /** The rest of the file; over 2^30 bytes rejects RangeError. */
            readAll(): Promise<string>;
            /** The next line without \n or \r\n; null at a clean EOF; a line over 2^30 bytes rejects RangeError. */
            readLine(): Promise<string | null>;
            /** Fills view with raw bytes (copied in at completion, only what still fits; detached rejects TypeError); resolves the count, 0 = EOF. */
            readInto(view: WritableBufferSource): Promise<number>;
            /** Up to n raw bytes (0..2^30 else RangeError); n omitted reads all. */
            readBytes(n?: number): Promise<Uint8Array>;
            /** The next line as an iterator result; done at EOF. */
            next(): Promise<IteratorResult<string, undefined>>;
            /** Closes the reader (for-await break calls it); resolves done. */
            return(): Promise<IteratorResult<string, undefined>>;
            lines(): AsyncFileReader;
            [Symbol.asyncIterator](): AsyncFileReader;
            /** Runs after the queued calls; a second close() resolves at once. */
            close(): Promise<void>;
            readonly closed: boolean;
            [Symbol.asyncDispose](): Promise<void>;
        }
        /** Calls queue in order; buffered bytes are flushed at close, at runtime teardown and when collected; after close, calls reject EBADF. */
        interface AsyncFileWriter {
            /** Copies data at the call; resolves bytes accepted; data of at least bufferSize goes straight to the fd. */
            write(data: BufferSource | string): Promise<number>;
            /** Pushes buffered bytes to the fd. */
            flush(): Promise<void>;
            /** Flush then F_FULLFSYNC on Darwin (fsync where refused), fsync elsewhere. */
            sync(): Promise<void>;
            /** Flushes then closes after the queued calls; a second close() resolves at once. */
            close(): Promise<void>;
            readonly closed: boolean;
            [Symbol.asyncDispose](): Promise<void>;
        }
    }

    /** Follows the final component. */
    function stat(path: PathLike): Stat;
    /** Does not follow the final component. */
    function lstat(path: PathLike): Stat;
    /** Boolean; never throws; uses lstat, so a dangling symlink reports true. */
    function exists(path: PathLike): boolean;

    /** Sorted entries; `.`/`..` excluded. */
    function readDir(path: PathLike): { name: string; isDir: boolean; isFile: boolean; isSymlink: boolean }[];
    /** Create a directory; recursive creates missing parents. */
    function makeDir(path: PathLike, opts?: { recursive?: boolean; mode?: number }): void;
    /** Unlink a file or an empty directory. */
    function remove(path: PathLike): void;
    /** Recursive, symlink-safe removal; a missing path is a no-op. */
    function removeAll(path: PathLike): void;
    /** rename(2). */
    function rename(from: PathLike, to: PathLike): void;
    /** Byte copy through the kernel; refusing an existing destination is the default. Returns the source byte count. */
    function copyFile(from: PathLike, to: PathLike, opts?: { overwrite?: boolean }): number;
    /** rename(2), falling back to copy-then-unlink across filesystems; refuses a destination that resolves to the same file (TypeError). */
    function move(from: PathLike, to: PathLike): void;
    /** MIME type from magic bytes, not the extension; a path that is not a regular file throws (it never blocks on a FIFO). */
    function sniffType(pathOrBytes: PathLike | ByteSource): string;

    /** Creates the link; the link location is a Path or a string (converted like new Path), the target is stored verbatim; a target with an embedded NUL is a TypeError. */
    function symlink(target: string, linkpath: PathLike): void;
    /** The stored target verbatim, as a string. */
    function readLink(path: PathLike): string;
    /** The fully resolved path as a Path. */
    function realPath(path: PathLike): Path;
    /** Changes permissions. */
    function chmod(path: PathLike, mode: number): void;

    /** Walks the filesystem: sorted unique Paths; `*` one segment, `**` any (never through symlinked dirs), `?`, `[a-z]`, `[!x]`; dotfiles only when the segment starts with `.`.
     *  Braces expand first as in bash (nested, empty alternatives; `{x}`, unbalanced `{`, `{1..3}`, `{` in [..] stay literal; > 4096: RangeError); results are RELATIVE to cwd. */
    function glob(pattern: string, opts?: { cwd?: PathLike }): Path[];

    /** The system temp directory as a Path. */
    function tempDir(): Path;
    /** mkdtemp under the temp dir; the prefix is a plain name fragment (a slash, a leading `.` or more than 200 bytes is a RangeError). */
    function makeTempDir(prefix?: string): Path;
    /** mkstemp: a new empty file (O_CREAT|O_EXCL, mode 0600: never an existing file, owner-only); returns its path. */
    function makeTempFile(prefix?: string): Path;
    /** Per-user platform data directory, under Path.home()'s directory unless an XDG variable applies. */
    function dataDir(app?: string): Path;
    /** Per-user platform config directory. */
    function configDir(app?: string): Path;
    /** Per-user platform cache directory. */
    function cacheDir(app?: string): Path;
    /** System-wide data directory variant. */
    function dataDirSite(app?: string): Path;
    function configDirSite(app?: string): Path;
    function cacheDirSite(app?: string): Path;
}
