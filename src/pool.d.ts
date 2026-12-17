/// <reference path="../src/types/prelude.d.ts" />
//@dts-block */src/pool.js
/** src/pool.js — PgPool and RedisPool: pure-JS pooling over the dyna:postgres and dyna:redis clients, shipped as a source file, NOT a builtin.
 *  Import by relative path (`import { PgPool } from "./src/pool.js"`); the wildcard module name below matches every such spelling. */
declare module "*/src/pool.js" {
    /** Connection-pool options shared by PgPool and RedisPool. */
    interface PoolOptions {
        /** Max simultaneous connections; the pool refuses to grow past this. */
        size?: number;
        /** Idle connections are evicted after this many milliseconds (0 = never). */
        idleMs?: number;
        /** How long acquire() waits for a free connection before timing out. */
        acquireTimeoutMs?: number;
    }
    /** Every PostgreSQL option reaches the client unchanged; an unknown key rejects acquire() with TypeError, a non-object bag throws it.
     *  `ca` is pinned by every pooled connection (same contract as PostgreSQL's `ca`). */
    type PgPoolOptions = PoolOptions & import("dyna:postgres").PostgreSQLOptions & {
        /** Alias of statementCacheSize; both together are refused. */
        stmtCacheMax?: number;
    };
    /** A bounded pool of PostgreSQL clients (size 4, idleMs 30000, acquireTimeoutMs 5000); query/pipeline auto acquire-release, with(fn) pins one client; release() ignores a connection already free. */
    class PgPool {
        constructor(opts?: PgPoolOptions);
        readonly stats: { total: number; free: number; used: number; waiting: number; closed: boolean };
        query(sql: string, params?: unknown[], opts?: { maxRows?: number }): Promise<unknown>;
        /** One round trip; after a failed member the server skips the rest, and a later re-run re-prepares. */
        pipeline(stmts: [string, ...unknown[]][]): Promise<unknown[]>;
        /** Pins one client from the pool for a transaction or multi-step flow. */
        with<T>(fn: (client: import("dyna:postgres").PostgreSQL) => Promise<T>): Promise<T>;
        close(): Promise<void>;
    }
    /** Every Redis option reaches the client unchanged (`ca`, `db`, timeouts); unknown keys and non-object bags as PgPool. */
    type RedisPoolOptions = Pick<PoolOptions, "size" | "acquireTimeoutMs"> & import("dyna:redis").RedisOptions & {
        /** Alias of username; both together are refused. */
        user?: string;
    };
    /** A bounded pool of Redis clients (size 4, acquireTimeoutMs 5000); the ACL user is `username` or `user`; a failed command retires its connection. */
    class RedisPool {
        constructor(opts?: RedisPoolOptions);
        readonly stats: { total: number; free: number; used: number; waiting: number; closed: boolean };
        command(command: string, ...args: (string | number | Uint8Array | ArrayBuffer)[]): Promise<unknown>;
        pipeline(commands: (string | number | Uint8Array | ArrayBuffer)[][]): Promise<unknown[]>;
        close(): Promise<void>;
    }
}

