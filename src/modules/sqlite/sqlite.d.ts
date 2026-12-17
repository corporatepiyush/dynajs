/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:sqlite
/** dyna:sqlite — an embedded SQLite handle over the linked libsqlite3.
 *  Split out of dyna:net as a clean break: dyna:net no longer exports SQLite. Absent from builds without SQLite. */
declare module "dyna:sqlite" {
    /** SQLite options. */
    interface SQLiteOptions {
        readonly?: boolean;
        bigint?: boolean;
        /** Default true: writable file DBs enable WAL + synchronous=NORMAL when allowed; false keeps rollback journal. */
        wal?: boolean;
        /** Opt-in SQLite mmap_size in bytes (0..256 GiB, default 0). */
        mmapSize?: number;
    }
    /** Query options. */
    interface SQLiteQueryOptions {
        /** Maximum number of rows to materialize (0 = unlimited). */
        maxRows?: number;
    }
    /** A column value: INTEGER Number (BigInt with bigint option), REAL Number, TEXT string, BLOB Uint8Array, NULL null. */
    type SQLiteValue = number | bigint | string | Uint8Array | null;
    /** One result row by column name. */
    type SQLiteRow = Record<string, SQLiteValue>;
    /** Serialized off-thread async view over a SQLite handle. */
    interface SQLiteAsync {
        /** Runs a query off-thread on the serialized per-handle queue and returns all rows. */
        query(sql: string, params?: unknown[], opts?: SQLiteQueryOptions): Promise<SQLiteRow[]>;
        /** Runs a query off-thread on the serialized per-handle queue and returns the first row or null. */
        queryOne(sql: string, params?: unknown[], opts?: SQLiteQueryOptions): Promise<SQLiteRow | null>;
        /** Runs a statement off-thread on the serialized per-handle queue and returns rows changed. */
        exec(sql: string, params?: unknown[]): Promise<number>;
        /** Runs a batch off-thread inside a savepoint on the serialized per-handle queue and returns total rows changed. */
        execMany(sql: string, rows: unknown[][]): Promise<number>;
        /** Closes the handle asynchronously, rejecting queued jobs and waiting for any in-flight job to finish. */
        close(): Promise<void>;
    }
    /** A SQLite handle (defensive mode, trusted_schema off); values are bound; --timeout-ms interrupts execution. */
    class SQLite implements DynResource {
        constructor(path: string | import("dyna:file").Path, opts?: SQLiteOptions);
        /** Runs a statement and returns one object per row; duplicate column names collapse to the last one. */
        query(sql: string, params?: unknown[], opts?: SQLiteQueryOptions): SQLiteRow[];
        /** Runs a statement and returns the first row, or null if no rows match. */
        queryOne(sql: string, params?: unknown[]): SQLiteRow | null;
        /** Runs a statement without result rows; returns the number of rows changed. */
        exec(sql: string, params?: unknown[]): number;
        /** Runs one statement per parameter row inside a savepoint and returns total rows changed. */
        execMany(sql: string, rows: unknown[][]): number;
        /** Runs a synchronous callback in a BEGIN/SAVEPOINT transaction; commits on return, rolls back on throw. */
        transaction<T>(fn: () => T): T;
        /** Off-thread async operations serialized per handle. */
        readonly async: SQLiteAsync;
        /** Async disposal alias for async.close. */
        [Symbol.asyncDispose](): Promise<void>;
        /** The rowid of the most recent successful INSERT. */
        readonly lastInsertRowId: number;
        /** The linked library's version, read at runtime. */
        readonly version: string;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }
}
