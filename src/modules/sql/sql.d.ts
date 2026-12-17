/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:sql
/** dyna:sql — builds SQL from immutable expression objects and compiles it for one dialect; no database access.
 *  Where a column or table is expected a string is one quoted name (never split on "."); elsewhere it is a bound value. */
declare module "dyna:sql" {
    /** "?" placeholders and backtick quoting for sqlite and mysql; "$n" and double quotes for postgres. */
    type SqlDialect = "postgres" | "sqlite" | "mysql";
    /** A bound value; objects other than Uint8Array are refused (JSON.stringify them, toISOString dates). */
    type SqlValue = null | boolean | number | bigint | string | Uint8Array;
    /** An opaque SQL fragment made by this module; plain objects shaped like one are never read as SQL. */
    interface SqlExpr { readonly __sqlExpr: unique symbol }
    /** A column or table: one quoted name, or an expression such as id("t", "c"). */
    type SqlName = string | SqlExpr | SqlSelect;
    /** A value position: an expression stays SQL, anything else is bound. */
    type SqlOperand = SqlValue | SqlExpr | SqlSelect;
    type SqlOperator = "=" | "<>" | "!=" | "<" | "<=" | ">" | ">=" | "like" | "not like" | "ilike" | "not ilike"
        | "+" | "-" | "*" | "/" | "%" | "||";
    /** The text for db.query(sql, params); params are in placeholder order. */
    interface SqlCompiled { sql: string; params: SqlValue[] }
    /** Methods return a new statement and never change this one. compile() throws TypeError or RangeError. */
    interface SqlSelect {
        distinct(): SqlSelect;
        from(table: SqlName): SqlSelect;
        join(table: SqlName, on: SqlExpr): SqlSelect;
        leftJoin(table: SqlName, on: SqlExpr): SqlSelect;
        /** Repeated calls are joined with AND. */
        where(condition: SqlExpr): SqlSelect;
        groupBy(...columns: SqlName[]): SqlSelect;
        having(condition: SqlExpr): SqlSelect;
        orderBy(column: SqlName, direction?: "asc" | "desc"): SqlSelect;
        limit(count: number): SqlSelect;
        offset(count: number): SqlSelect;
        compile(dialect: SqlDialect): SqlCompiled;
    }
    interface SqlInsert {
        /** Called once; every row is a plain object with the same columns (own enumerable keys). */
        values(rows: Record<string, SqlOperand> | Record<string, SqlOperand>[]): SqlInsert;
        /** No columns means "*"; mysql has no RETURNING. */
        returning(...columns: SqlName[]): SqlInsert;
        compile(dialect: SqlDialect): SqlCompiled;
    }
    interface SqlUpdate {
        set(changes: Record<string, SqlOperand>): SqlUpdate;
        where(condition: SqlExpr): SqlUpdate;
        /** compile() refuses a statement with neither where() nor allRows(); a blank condition does not count. */
        allRows(): SqlUpdate;
        returning(...columns: SqlName[]): SqlUpdate;
        compile(dialect: SqlDialect): SqlCompiled;
    }
    interface SqlDelete {
        where(condition: SqlExpr): SqlDelete;
        allRows(): SqlDelete;
        returning(...columns: SqlName[]): SqlDelete;
        compile(dialect: SqlDialect): SqlCompiled;
    }
    /** SELECT of the columns, or "*" with none. */
    function select(...columns: SqlName[]): SqlSelect;
    function insertInto(table: SqlName): SqlInsert;
    function update(table: SqlName): SqlUpdate;
    function deleteFrom(table: SqlName): SqlDelete;
    /** A qualified name, one argument per part; a last part "*" is the star (a bare "*" string is a column name). */
    function id(...parts: string[]): SqlExpr;
    /** A bound value where a column would be expected. */
    function val(value: SqlValue): SqlExpr;
    function op(left: SqlName, operator: "is" | "is not", right: null): SqlExpr;
    /** An empty list makes "in" false and "not in" true. */
    function op(left: SqlName, operator: "in" | "not in", right: SqlOperand[] | SqlSelect): SqlExpr;
    function op(left: SqlName, operator: SqlOperator, right: Exclude<SqlOperand, null>): SqlExpr;
    function and(first: SqlExpr, ...rest: SqlExpr[]): SqlExpr;
    function or(first: SqlExpr, ...rest: SqlExpr[]): SqlExpr;
    function not(condition: SqlExpr): SqlExpr;
    /** A function call; the name must match [A-Za-z_][A-Za-z0-9_]* and strings in args are values. */
    function fn(name: string, ...args: SqlOperand[]): SqlExpr;
    function exists(query: SqlSelect): SqlExpr;
    /** expr AS "name", for columns and for tables in from()/join(). */
    function alias(expr: SqlName, name: string): SqlExpr;
    /** The only way to write SQL text; the text is NOT escaped, so never build it from outside input. */
    function unsafeRaw(text: string): SqlExpr;
    /** Tagged form: each ${} is bound (or an expression). compile() refuses placeholder text: "?" (sqlite, mysql) or
     *  "$1" (postgres), even quoted; ":a" "@a" "$a" "#a" (sqlite) outside quotes. Pass such values as ${}. */
    function unsafeRaw(text: TemplateStringsArray, ...values: SqlOperand[]): SqlExpr;

    // Q2: Declarative schema catalog & structural diff.
    type SqlMigrationDialect = "sqlite" | "postgres";
    type SqlReferenceAction = "NO ACTION" | "RESTRICT" | "CASCADE" | "SET NULL" | "SET DEFAULT";

    interface SqlColumnRef {
        table: string;
        column: string;
        onDelete?: SqlReferenceAction;
        onUpdate?: SqlReferenceAction;
    }

    interface SqlColumnDef {
        type: string;
        nullable?: boolean;
        primaryKey?: boolean;
        unique?: boolean;
        autoincrement?: boolean;
        default?: string | number | boolean | null | SqlExpr;
        references?: SqlColumnRef;
    }

    interface SqlIndexDef {
        name?: string;
        columns: string[];
        unique?: boolean;
        where?: string | SqlExpr;
    }

    interface SqlForeignKeyDef {
        name?: string;
        columns: string[];
        refTable: string;
        refColumns: string[];
        onDelete?: SqlReferenceAction;
        onUpdate?: SqlReferenceAction;
    }

    interface SqlCheckDef {
        name?: string;
        expr: string | SqlExpr;
    }

    interface SqlTableDef {
        columns: Record<string, SqlColumnDef>;
        primaryKey?: string[];
        indexes?: SqlIndexDef[];
        foreignKeys?: SqlForeignKeyDef[];
        checks?: SqlCheckDef[];
    }

    interface SqlSchema {
        schema?: string;
        tables: Record<string, SqlTableDef>;
    }

    type SqlDiffOpKind =
        | "createTable"
        | "dropTable"
        | "addColumn"
        | "dropColumn"
        | "alterColumn"
        | "rebuildTable"
        | "createIndex"
        | "dropIndex"
        | "addForeignKey"
        | "dropForeignKey"
        | "addCheck"
        | "dropCheck";

    interface SqlDiffOp {
        kind: SqlDiffOpKind;
        table: string;
        name?: string;
        destructive: boolean;
    }

    interface SqlDiffResult {
        dialect: SqlMigrationDialect;
        up: string[];
        down: string[];
        ops: SqlDiffOp[];
        destructive: boolean;
        requiresForeignKeysOff: boolean;
    }

    interface SqlDiffOptions {
        dialect: SqlMigrationDialect;
        allowDestructive?: boolean;
    }

    /** Computes deterministic ordered UP and DOWN DDL statements transforming `fromSchema` into `toSchema`. */
    function diffSchema(fromSchema: SqlSchema, toSchema: SqlSchema, options: SqlDiffOptions): SqlDiffResult;

    // Q3: Introspection, transactional migration history, rollback & schema sync.
    interface SqlDatabaseClient {
        query(sql: string, params?: unknown[]): unknown | Promise<unknown>;
        exec?(sql: string): unknown | Promise<unknown>;
        execMany?(sql: string): unknown | Promise<unknown>;
    }

    interface SqlIntrospectOptions {
        dialect: SqlMigrationDialect;
        schema?: string;
    }

    interface SqlMigration {
        id: string;
        name: string;
        up: string | string[];
        down?: string | string[];
        requiresForeignKeysOff?: boolean;
    }

    interface SqlMigrationRecord {
        id: string;
        name: string;
        checksum: string;
        appliedAt: string;
    }

    interface SqlMigrateOptions {
        dialect: SqlMigrationDialect;
        schema?: string;
        historyTable?: string;
        allowDestructive?: boolean;
        lockId?: number;
        dryRun?: boolean;
        steps?: number;
    }

    interface SqlMigrateResult {
        applied: SqlMigrationRecord[];
        rolledBack: SqlMigrationRecord[];
        plan?: string[];
        diff?: SqlDiffResult;
    }

    /** Computes the canonical SHA-256 hex checksum of a migration's up and down SQL statements. */
    function migrationChecksum(migration: { up: string | string[]; down?: string | string[] }): string;
    function migrationChecksum(up: string | string[], down?: string | string[]): string;
    /** Introspects live SQLite or PostgreSQL tables, columns, indexes, foreign keys, and checks into a SqlSchema. */
    function introspectSchema(db: SqlDatabaseClient, options: SqlIntrospectOptions): Promise<SqlSchema>;
    /** Applies unapplied migrations inside an exclusive / advisory-locked transaction with checksum verification. */
    function migrate(db: SqlDatabaseClient, migrations: SqlMigration[], options: SqlMigrateOptions): Promise<SqlMigrateResult>;
    /** Rolls back the last `steps` (default 1) applied migrations in reverse order inside a single transaction. */
    function rollback(db: SqlDatabaseClient, migrationsOrOptions: SqlMigration[] | SqlMigrateOptions, options?: SqlMigrateOptions): Promise<SqlMigrateResult>;
    /** Introspects the live database, diffs against `targetSchema`, and applies the migration atomically. */
    function syncSchema(db: SqlDatabaseClient, targetSchema: SqlSchema, options: SqlMigrateOptions): Promise<SqlMigrateResult>;
}
