/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:parquet
/** dyna:parquet — native Apache Parquet v1/v2 reader and writer over columnar TypedArrays,
 *  dictionary columns, validity bitmaps, row-group pruning, column projection, and page compression. */
declare module "dyna:parquet" {
    /** Supported Parquet page compression codec names. */
    type ParquetCompression = "uncompressed" | "snappy" | "gzip" | "zstd" | "lz4_raw";

    /** Parquet physical storage type names. */
    type ParquetPhysicalTypeName =
        | "BOOLEAN"
        | "INT32"
        | "INT64"
        | "FLOAT"
        | "DOUBLE"
        | "BYTE_ARRAY"
        | "FIXED_LEN_BYTE_ARRAY";

    /** Parquet logical type annotations. */
    type ParquetLogicalTypeName =
        | "UTF8"
        | "DATE"
        | "TIMESTAMP_MS"
        | "TIMESTAMP_US"
        | "TIMESTAMP_NS"
        | "JSON"
        | "UUID"
        | "INT8"
        | "INT16"
        | "INT32"
        | "INT64"
        | "UINT8"
        | "UINT16"
        | "UINT32"
        | "UINT64";

    /** Frozen numeric Parquet compression codec enum matching Parquet Thrift CompressionCodec. */
    const ParquetCodec: Readonly<{
        UNCOMPRESSED: 0;
        SNAPPY: 1;
        GZIP: 2;
        ZSTD: 6;
        LZ4_RAW: 7;
    }>;

    /** Frozen numeric Parquet physical type enum matching Parquet Thrift Type. */
    const ParquetType: Readonly<{
        BOOLEAN: 0;
        INT32: 1;
        INT64: 2;
        FLOAT: 4;
        DOUBLE: 5;
        BYTE_ARRAY: 6;
        FIXED_LEN_BYTE_ARRAY: 7;
    }>;

    /** Schema description for a single Parquet column. */
    interface ParquetColumnSchema {
        name: string;
        physicalType: ParquetPhysicalTypeName;
        logicalType: ParquetLogicalTypeName | null;
        nullable: boolean;
        fixedLen: number;
    }

    /** Optional per-column schema override passed to writeParquet. */
    interface ParquetColumnSchemaInput {
        name: string;
        physicalType?: ParquetPhysicalTypeName | number;
        logicalType?: ParquetLogicalTypeName | null;
        nullable?: boolean;
        fixedLen?: number;
    }

    /** Metadata for one column chunk within a row group. */
    interface ParquetColumnChunkMetadata {
        name: string;
        codec: ParquetCompression;
        compressedSize: number;
        uncompressedSize: number;
        numValues: number;
        nullCount: number | null;
    }

    /** Metadata for one Parquet row group. */
    interface ParquetRowGroupMetadata {
        numRows: number;
        columns: ParquetColumnChunkMetadata[];
    }

    /** File-level Parquet footer metadata returned by readParquetMetadata and ParquetReader.metadata. */
    interface ParquetMetadata {
        version: number;
        numRows: number;
        numRowGroups: number;
        schema: ParquetColumnSchema[];
        rowGroups: ParquetRowGroupMetadata[];
    }

    /** Decoded column value container returned inside ParquetTable.columns and toColumns(). */
    type ParquetColumnValues =
        | Int8Array
        | Uint8Array
        | Int16Array
        | Uint16Array
        | Int32Array
        | Uint32Array
        | Float32Array
        | Float64Array
        | BigInt64Array
        | BigUint64Array
        | (boolean | null)[]
        | (string | null)[]
        | (Uint8Array | null)[];

    /** Dictionary-encoded string column input compatible with DataFrame and dyna:csv. */
    interface ParquetDictColumnInput {
        codes: Int32Array;
        values: string[];
    }

    /** Column input accepted by writeParquet (directly compatible with DataFrame.TO_COLUMNS()). */
    type ParquetColumnInput =
        | Int8Array
        | Uint8Array
        | Uint8ClampedArray
        | Int16Array
        | Uint16Array
        | Int32Array
        | Uint32Array
        | Float32Array
        | Float64Array
        | BigInt64Array
        | BigUint64Array
        | (boolean | null | undefined)[]
        | (number | null | undefined)[]
        | (bigint | null | undefined)[]
        | (string | null | undefined)[]
        | (ByteSource | null | undefined)[]
        | ParquetDictColumnInput;

    /** Options for readParquet and ParquetReader.read. */
    interface ParquetReadOptions {
        /** Subset of column names to decode in the requested order. */
        columns?: string[];
        /** Zero-based row-group indices to decode. */
        rowGroups?: number[];
        /** Maximum total decompressed/decoded memory budget in bytes (default 256 MiB). */
        maxBytes?: number;
    }

    /** Options for ParquetReader.readRowGroup. */
    interface ParquetReadRowGroupOptions {
        /** Subset of column names to decode in the requested order. */
        columns?: string[];
        /** Maximum total decompressed/decoded memory budget in bytes (default 256 MiB). */
        maxBytes?: number;
    }

    /** Options for writeParquet. */
    interface ParquetWriteOptions {
        /** Explicit physical/logical type, nullability, and fixedLen overrides by column name. */
        schema?: ParquetColumnSchemaInput[];
        /** Per-column LSB-first validity bitmaps (1 = valid, 0 = null, ceil(nrows / 8) bytes). */
        nulls?: Record<string, ByteSource | null | undefined>;
        /** Page compression codec name or ParquetCodec enum value (default "uncompressed"). */
        compression?: ParquetCompression | number;
        /** Maximum rows per row group (default 65536). */
        rowGroupSize?: number;
        /** Enable RLE dictionary encoding for eligible columns (default false). */
        dictionary?: boolean;
    }

    /** Decoded columnar Parquet table returned by readParquet and ParquetReader. */
    class ParquetTable {
        readonly numRows: number;
        readonly numCols: number;
        readonly columnNames: string[];
        readonly schema: ParquetColumnSchema[];
        readonly columns: Record<string, ParquetColumnValues>;
        /** Per-column LSB-first validity bitmap (1 = valid, 0 = null), or null when non-nullable. */
        readonly nulls: Record<string, Uint8Array | null>;
        /** Returns a fresh column map compatible with new DataFrame(tbl.toColumns()). */
        toColumns(): Record<string, ParquetColumnValues>;
        /** Materializes rows as plain objects with null substituted at invalid bitmap positions. */
        toRows(): Record<string, boolean | number | bigint | string | Uint8Array | null>[];
    }

    /** Reusable Parquet reader wrapping an owned, metadata-validated copy of a Parquet buffer. */
    class ParquetReader {
        constructor(bytes: ByteSource | ArrayBuffer);
        /** Fresh copy of the parsed file-level Parquet metadata. */
        readonly metadata: ParquetMetadata;
        /** Total number of rows across all row groups. */
        readonly numRows: number;
        /** Total number of row groups in the file. */
        readonly numRowGroups: number;
        /** Fresh copy of the file schema column list. */
        readonly schema: ParquetColumnSchema[];
        /** Decodes all or selected columns and row groups into a ParquetTable. */
        read(opts?: ParquetReadOptions): Promise<ParquetTable>;
        /** Decodes a single zero-based row group into a ParquetTable. */
        readRowGroup(index: number, opts?: ParquetReadRowGroupOptions): Promise<ParquetTable>;
    }

    /** Reads Parquet footer metadata without decoding column data pages. */
    function readParquetMetadata(bytes: ByteSource | ArrayBuffer, opts?: Record<string, never>): ParquetMetadata;

    /** Decodes a Parquet v1/v2 buffer into a columnar ParquetTable. */
    function readParquet(bytes: ByteSource | ArrayBuffer, opts?: ParquetReadOptions): Promise<ParquetTable>;

    /** Serializes columnar data into a Parquet v1 Uint8Array buffer. */
    function writeParquet(columns: Record<string, ParquetColumnInput>, opts?: ParquetWriteOptions): Promise<Uint8Array>;
}
