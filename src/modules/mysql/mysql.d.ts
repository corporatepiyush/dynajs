/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:mysql
/** dyna:mysql — a MySQL 8/9 wire protocol client over TCP/Unix sockets with TLS, caching_sha2_password,
 *  prepared statement LRU cache, binary row decoding, and cursor-based async streaming. */
declare module "dyna:mysql" {
    /** MySQL client options. */
    interface MySQLOptions {
        url?: string;
        host?: string;
        path?: string;
        port?: number;
        user?: string;
        password?: string;
        database?: string;
        /** Enable TLS via SSLRequest; fails closed if the server does not advertise CLIENT_SSL. */
        tls?: boolean;
        /** CA certificate PEM file path for TLS verification; requires tls: true. */
        ca?: string;
        /** Skip TLS certificate verification when true (default false). */
        insecure?: boolean;
        /** Allow mysql_native_password over plaintext TCP when true (default false). */
        insecureAuth?: boolean;
        /** Return rows as arrays instead of objects when true (default false). */
        raw?: boolean;
        /** Return LONGLONG columns as BigInt (default false; out-of-safe-range values still become BigInt). */
        bigint?: boolean;
        /** Date/datetime/timestamp decoding: "string" (default, ISO-8601) or "date" (UTC Date). */
        dates?: "string" | "date";
        /** JSON column decoding: "parse" (default, JSON.parse) or "string". */
        json?: "string" | "parse";
        /** Prepared-statement LRU cache capacity (default 64; 0 disables caching). */
        statementCacheSize?: number;
        /** Maximum incoming wire message size in bytes (default 64 MiB). */
        maxMessageBytes?: number;
        /** Maximum accumulated result size in bytes per query (default 64 MiB). */
        maxResultBytes?: number;
        /** Maximum queued in-flight commands (default 1024). */
        maxPending?: number;
        /** Per-query timeout in milliseconds (default 0, disabled). */
        queryTimeoutMs?: number;
        /** Connection and handshake timeout in milliseconds (default 10000). */
        connectTimeoutMs?: number;
    }

    /** Column metadata returned in MySQLResult.fields. */
    interface MySQLField {
        name: string;
        orgName: string;
        table: string;
        orgTable: string;
        schema: string;
        type: number;
        flags: number;
        charset: number;
        decimals: number;
    }

    /** Result of query() or execute(). */
    interface MySQLResult {
        rows: (Record<string, unknown> | unknown[])[];
        fields: MySQLField[];
        affectedRows: number;
        insertId: number | bigint;
        warningCount: number;
        info: string;
    }

    /** Error thrown or rejected by MySQL operations. */
    class MySQLError extends Error {
        readonly code: string;
        readonly errno: number;
        readonly sqlState: string;
        constructor(message?: string, errno?: number, sqlState?: string, code?: string);
    }

    /** A MySQL 8/9 client; parameters are bound via the binary prepared-statement protocol, never interpolated. */
    class MySQL implements DynResource {
        constructor(url: string, opts?: MySQLOptions);
        constructor(opts?: MySQLOptions);
        /** Executes SQL via COM_QUERY when no params are given, or binary prepared statement when params are provided. */
        query(sql: string, params?: unknown[], opts?: { maxRows?: number }): Promise<MySQLResult>;
        /** Always executes SQL via the binary prepared-statement protocol (COM_STMT_PREPARE + COM_STMT_EXECUTE). */
        execute(sql: string, params?: unknown[], opts?: { maxRows?: number }): Promise<MySQLResult>;
        /** Streams rows lazily via server-side read-only cursor (COM_STMT_FETCH); breaking early closes the statement. */
        queryIter(sql: string, params?: unknown[], opts?: { batch?: number; maxRows?: number }): AsyncIterableIterator<Record<string, unknown> | unknown[]>;
        /** Sends COM_PING and resolves when the server replies OK. */
        ping(): Promise<void>;
        /** Sends COM_RESET_CONNECTION and clears the prepared-statement cache. */
        reset(): Promise<void>;
        /** Begins a transaction (BEGIN). */
        begin(): Promise<void>;
        /** Commits the current transaction (COMMIT). */
        commit(): Promise<void>;
        /** Rolls back the current transaction (ROLLBACK). */
        rollback(): Promise<void>;
        /** Creates a named savepoint (identifier validated). */
        savepoint(name: string): Promise<void>;
        /** Rolls back to a named savepoint (identifier validated). */
        rollbackTo(name: string): Promise<void>;
        /** Releases a named savepoint (identifier validated). */
        releaseSavepoint(name: string): Promise<void>;
        /** Registers an "error" or "notice" listener; returns this. */
        on(event: "error" | "notice", handler: (data: unknown) => void): this;
        /** Removes an "error" or "notice" listener; returns this. */
        off(event: "error" | "notice", handler?: (data: unknown) => void): this;
        readonly ready: boolean;
        readonly connectionId: number;
        readonly serverVersion: string;
        readonly inTransaction: boolean;
        readonly statementCache: number;
        readonly pending: number;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
