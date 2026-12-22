/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:arrow
/** dyna:arrow — Apache Arrow columnar tables and IPC File/Stream serialization (uncompressed, LZ4, Zstd).
 *  Interoperates directly with dyna:dataframe via TypedArrays, string arrays, and {codes, values} dictionaries. */
declare module "dyna:arrow" {
    /** Canonical Arrow column type name. */
    type ArrowTypeValue =
        | "null"
        | "bool"
        | "int8"
        | "int16"
        | "int32"
        | "int64"
        | "uint8"
        | "uint16"
        | "uint32"
        | "uint64"
        | "float32"
        | "float64"
        | "utf8"
        | "large_utf8"
        | "binary"
        | "large_binary"
        | "date32"
        | "date64"
        | "timestamp";

    /** Arrow timestamp resolution unit. */
    type ArrowTimeUnit = "s" | "ms" | "us" | "ns";

    /** Arrow IPC buffer compression codec. */
    type ArrowCompression = "none" | "lz4" | "zstd";

    /** Frozen map of canonical ArrowType string constants. */
    const ArrowType: Readonly<{
        NULL: "null";
        BOOL: "bool";
        INT8: "int8";
        INT16: "int16";
        INT32: "int32";
        INT64: "int64";
        UINT8: "uint8";
        UINT16: "uint16";
        UINT32: "uint32";
        UINT64: "uint64";
        FLOAT32: "float32";
        FLOAT64: "float64";
        UTF8: "utf8";
        LARGE_UTF8: "large_utf8";
        BINARY: "binary";
        LARGE_BINARY: "large_binary";
        DATE32: "date32";
        DATE64: "date64";
        TIMESTAMP: "timestamp";
    }>;

    /** Single field entry in an Arrow schema. */
    interface ArrowField {
        name: string;
        type: ArrowTypeValue;
        nullable?: boolean;
        unit?: ArrowTimeUnit | "second" | "millisecond" | "microsecond" | "nanosecond";
        timezone?: string;
    }

    /** Schema field returned by ArrowTable.schema. */
    interface ArrowSchemaField {
        name: string;
        type: ArrowTypeValue;
        nullable: boolean;
        unit?: ArrowTimeUnit;
        timezone?: string;
    }

    /** Dictionary-encoded string column compatible with DataFrame. */
    interface ArrowDictColumn {
        codes: Int32Array;
        values: string[];
    }

    /** Supported column input container for fromColumns / writeIPC / writeStream. */
    type ArrowColumnInput =
        | Int8Array
        | Uint8Array
        | Uint8ClampedArray
        | Int16Array
        | Uint16Array
        | Int32Array
        | Uint32Array
        | BigInt64Array
        | BigUint64Array
        | Float32Array
        | Float64Array
        | (number | bigint | string | boolean | ByteSource | null | undefined)[]
        | ArrowDictColumn;

    /** Columnar data object mapping column names to arrays or TypedArrays. */
    type ArrowColumnsInput = Record<string, ArrowColumnInput>;

    /** Materialized column output from ArrowTable.toColumns(). */
    type ArrowColumnOutput =
        | Int8Array
        | Uint8Array
        | Int16Array
        | Uint16Array
        | Int32Array
        | Uint32Array
        | BigInt64Array
        | BigUint64Array
        | Float32Array
        | Float64Array
        | (number | null)[]
        | (bigint | null)[]
        | (string | null)[]
        | (boolean | null)[]
        | (Uint8Array | null)[]
        | null[];

    /** Options for fromColumns(). */
    interface ArrowFromColumnsOptions {
        schema?: ArrowField[];
        nulls?: Record<string, ByteSource>;
    }

    /** Options for ArrowTable.toColumns(). */
    interface ArrowToColumnsOptions {
        withNulls?: boolean;
        typedArrays?: boolean;
    }

    /** Result of ArrowTable.toColumns({ withNulls: true }). */
    interface ArrowColumnsWithNulls {
        columns: Record<string, ArrowColumnOutput>;
        nulls: Record<string, Uint8Array>;
    }

    /** Options for readIPC() and readStream(). */
    interface ArrowReadOptions {
        maxBytes?: number;
    }

    /** Options for ArrowTable.toIPC() and ArrowTable.toStream(). */
    interface ArrowEncodeOptions {
        compression?: ArrowCompression;
    }

    /** Options for writeIPC() and writeStream(). */
    interface ArrowWriteOptions extends ArrowFromColumnsOptions, ArrowEncodeOptions {}

    /** Immutable in-memory Apache Arrow table composed of zero or more record batches. */
    class ArrowTable {
        /** Total number of rows across all record batches. */
        readonly numRows: number;
        /** Number of columns in the schema. */
        readonly numCols: number;
        /** Number of record batches in the table. */
        readonly numBatches: number;
        /** Copy of the table's schema fields. */
        readonly schema: ArrowSchemaField[];
        /** Column names in schema order. */
        readonly columnNames: string[];
        /** Materializes columns as TypedArrays or JS arrays; withNulls returns { columns, nulls }. */
        toColumns(opts?: { withNulls?: false; typedArrays?: boolean }): Record<string, ArrowColumnOutput>;
        toColumns(opts: { withNulls: true; typedArrays?: boolean }): ArrowColumnsWithNulls;
        toColumns(opts?: ArrowToColumnsOptions): Record<string, ArrowColumnOutput> | ArrowColumnsWithNulls;
        /** Materializes all rows as plain objects with null for missing values. */
        toRows(): Record<string, number | bigint | string | boolean | Uint8Array | null>[];
        /** Returns a new table covering rows [offset, offset + length). */
        slice(offset: number, length?: number): ArrowTable;
        /** Returns a new table projecting only the named columns in order. */
        select(names: string[]): ArrowTable;
        /** Concatenates another table with an identical schema into a new table. */
        concat(other: ArrowTable): ArrowTable;
        /** Serializes this table to the Arrow IPC File (ARROW1) format. */
        toIPC(opts?: ArrowEncodeOptions): Promise<Uint8Array>;
        /** Serializes this table to the Arrow IPC Stream format. */
        toStream(opts?: ArrowEncodeOptions): Promise<Uint8Array>;
    }

    /** Builds an ArrowTable from plain columns with optional explicit schema and validity bitmaps. */
    function fromColumns(columns: ArrowColumnsInput, opts?: ArrowFromColumnsOptions): ArrowTable;
    /** Decodes an Arrow IPC File (ARROW1) buffer into an ArrowTable. */
    function readIPC(bytes: ByteSource, opts?: ArrowReadOptions): Promise<ArrowTable>;
    /** Encodes an ArrowTable or plain columns object to the Arrow IPC File (ARROW1) format. */
    function writeIPC(tableOrCols: ArrowTable | ArrowColumnsInput, opts?: ArrowWriteOptions): Promise<Uint8Array>;
    /** Decodes an Arrow IPC Stream buffer into an ArrowTable. */
    function readStream(bytes: ByteSource, opts?: ArrowReadOptions): Promise<ArrowTable>;
    /** Encodes an ArrowTable or plain columns object to the Arrow IPC Stream format. */
    function writeStream(tableOrCols: ArrowTable | ArrowColumnsInput, opts?: ArrowWriteOptions): Promise<Uint8Array>;
}
