/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:csv
/** dyna:csv — RFC 4180 CSV: in-memory parse/stringify, streaming batches, and CSVFile, a file-backed table.
 *  Cells are VERBATIM (=+-@ may run as formulas; see TO_CSV escapeFormulas). A non-object bag, unknown key, null option, non-boolean flag or NUL byte in a string option is TypeError. */
declare module "dyna:csv" {
    /** A parsed table; rows exclude the header. */
    interface CsvTable {
        headers: string[];
        rows: string[][];
        totalRows: number;
    }
    /** Parses CSV text in memory; a leading BOM is stripped and empty text is the empty table.
     *  Rows are shaped to the first row's width (short rows pad with "", long rows truncate); rows in syntax errors are 1-based. */
    function parse(text: string, opts?: {
        /** Field separator; exactly one ASCII char, not `"` / CR / LF, != quote. */
        delimiter?: string;
        /** Quote char; exactly one ASCII char, not `,` / CR / LF, != delimiter. */
        quote?: string;
        /** Default true; false parses headerless text: `headers` is [] and every row is data. */
        hasHeader?: boolean;
        /** Default false (tolerant); true throws a SyntaxError naming the row on garbage after a closing quote or an unterminated quote. */
        strict?: boolean;
    }): CsvTable;
    /** Rows to CSV text, every line ending in LF: positional rows verbatim (the header is your first row); record rows take the FIRST row's keys and a header unless hasHeader:false.
     *  Mixing forms is refused; undefined or a hole is an empty field, null prints null; output past the max string length is a RangeError. */
    function stringify(rows: ScalarLike[][] | Record<string, ScalarLike>[], opts?: {
        delimiter?: string;
        quote?: string;
        /** Default true; false suppresses the derived header of object rows. */
        hasHeader?: boolean;
    }): string;
    /** parseDataFrame / CSVFile#toDataFrame options. The first record is the header (unique names); a BOM is stripped; a blank line is skipped when the header has 2+ columns. */
    interface DataFrameReadOptions {
        /** Columns to keep, in this order (default: every column, file order); an unknown or repeated name is a TypeError. */
        columns?: string[];
        /** Forced types; others infer "f64" when every non-empty cell is decimal ([+-]d[.d][e[+-]d], as Number(); inf/nan/hex/padded are text), else "str"; empty is NaN / "".
         *  A forced f64 non-number or an i32 cell outside int32 (empty included) is a TypeError naming row, column and cell. */
        dtypes?: Record<string, "f64" | "i32" | "str">;
        /** Data rows to skip after the header (default 0). */
        offset?: number;
        /** Data rows to keep (default all). */
        limit?: number;
        delimiter?: string;
        quote?: string;
        /** Default false: short rows pad, long rows drop extra cells, text after a closing quote joins the cell, an unterminated quote runs to the end.
         *  true makes each a SyntaxError naming the record (counted from 1 at the header). */
        strict?: boolean;
    }
    /** CSV text into a DataFrame in one native pass (typed f64/i32, dictionary text); the indexed path (regular text, threads from 2 MiB) gives the same frame and errors.
     *  Empty text is a TypeError (no header); header-only text is a 0-row frame whose untyped columns are f64. */
    function parseDataFrame(text: string, opts?: DataFrameReadOptions): import("dyna:dataframe").DataFrame;
    /** A structural index from index(): cells read from the source bytes on access; rows follow parse() (first record fixes width; header when hasHeader, default true).
     *  It pins its source: a string is held, Uint8Array/ArrayBuffer copied at index() time, a Path memory-mapped read-only until collected (do not truncate it). */
    /** A dictionary-encoded column: values[codes[i]] is row i's cell. */
    interface DictColumn {
        codes: Int32Array;
        values: string[];
    }
    interface CsvIndex {
        /** Header cells, or [] with hasHeader:false. */
        readonly headers: string[];
        /** Data rows (the header row excluded). */
        readonly rowCount: number;
        /** The width fixed by the first record. */
        readonly columnCount: number;
        /** One cell; `column` is an index or a header name (TypeError when unknown); a row outside 0..rowCount-1 is a RangeError. */
        get(row: number, column: number | string): string;
        /** One row, padded or truncated to columnCount. */
        row(row: number): string[];
        /** No dtype: string[]; "f64" as Number() (decimal only, empty NaN); "i32"/"i64" decimal integers; "dict" {codes, values} (distinct cells, first-appearance order).
         *  A cell that does not fit is a TypeError naming row, column and text; columns of 128 Ki rows or more convert on several threads. */
        column(column: number | string): string[];
        column(column: number | string, dtype: "f64"): Float64Array;
        column(column: number | string, dtype: "i32"): Int32Array;
        column(column: number | string, dtype: "i64"): BigInt64Array;
        column(column: number | string, dtype: "dict"): DictColumn;
    }
    /** Indexes text, bytes or a file without a string per cell (SIMD, threads from 2 MiB); parse()'s dialect, BOM and strict rules; sources up to 4 GiB (else RangeError); any typed array is read as bytes, a DataView is TypeError.
     *  A Path is memory-mapped: truncating it from another process during a read or edit can kill the process with SIGBUS (copy it first if writers may shrink it). */
    function index(source: string | AllowSharedBufferSource | import("dyna:file").Path, opts?: {
        delimiter?: string;
        quote?: string;
        /** Default true. */
        hasHeader?: boolean;
        /** Default false. */
        strict?: boolean;
    }): CsvIndex;
    /** A file-backed table: each method load-modify-stores the bound file; writes are atomic whole-file replacements.
     *  A Path is memory-mapped: truncating it from another process during a read or edit can kill the process with SIGBUS. */
    class CSVFile implements DynResource {
        /** Binds the path; touches no disk until a method runs. */
        constructor(path: import("dyna:file").Path);
        /** Creates the file from headers and optional rows; every header must be a string (a hole included, TypeError naming the index). */
        create(opts: { headers: string[]; rows?: (string | number)[][]; overwrite?: boolean }): { path: import("dyna:file").Path; rows: number };
        /** offset/limit/columns (strings only, like create's headers); delimiter/quote set the input dialect (mutators always write the comma/quote pair). */
        read(opts?: { offset?: number; limit?: number; columns?: string[]; strict?: boolean; delimiter?: string; quote?: string }): CsvTable;
        /** Appends rows ({rows}: positional arrays or objects keyed by header); a bare array is ONE positional row, truncated to the header's width (only those cells are read). */
        addRow(opts: { rows: ScalarLike[][] | Record<string, ScalarLike>[]; strict?: boolean; durable?: boolean } | ScalarLike[]): { added: number; totalRows: number };
        /** Sets one cell. */
        updateCell(opts: { row: number; column?: string; columnIndex?: number; value: string; strict?: boolean; durable?: boolean }): { row: number; column: string; value: string };
        /** Removes the data row at `row`; `removed` echoes the removed row's index. */
        removeRow(opts: { row: number; strict?: boolean; durable?: boolean }): { removed: number; totalRows: number };
        /** Appends a column, filling rows with defaultValue. */
        addColumn(opts: { column: string; defaultValue?: string; strict?: boolean; durable?: boolean }): { column: string; totalColumns: number };
        /** Drops the named or indexed column. */
        removeColumn(opts: { column?: string; columnIndex?: number; strict?: boolean; durable?: boolean }): { removedIndex: number; totalColumns: number };
        /** Renames a column; a no-op when names match. */
        renameColumn(opts: { oldName: string; newName: string; strict?: boolean; durable?: boolean }): { oldName: string; newName: string };
        /** One column's values over a [start, end) window -- or its {offset, limit} alias (never both forms); the default 1000-row window cap is raised with maxRows. */
        readColumnValuesRange(opts: { column: string; start?: number; end?: number; offset?: number; limit?: number; maxRows?: number; strict?: boolean }): (string | number)[];
        /** Rows [start, end) as arrays; default is a single row. Accepts {offset, limit} instead of {start, end} (never both); the default 100-row cap is raised with maxRows. */
        readRowRange(opts?: { start?: number; end?: number; offset?: number; limit?: number; maxRows?: number; strict?: boolean }): { headers: string[]; rows: string[][] };
        /** Projects columns over a [start, end) window, capped at 100 rows ({offset, limit} alias accepted, never both forms; maxRows raises the cap). */
        selectColumnRange(opts: { columns: string[]; start?: number; end?: number; offset?: number; limit?: number; maxRows?: number; strict?: boolean }): { columns: string[]; rows: string[][] };
        /** Batches {headers, rows, offset, totalRows} of at most `batch` rows (default 1000, max 100000); parsed once at the first next() (later file changes are unseen). */
        rows(opts?: { batch?: number; delimiter?: string; quote?: string; strict?: boolean }): AsyncIterableIterator<CsvTable & { offset: number }>;
        /** Reads the file into a DataFrame with parseDataFrame's options and rules. */
        toDataFrame(opts?: DataFrameReadOptions): import("dyna:dataframe").DataFrame;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
