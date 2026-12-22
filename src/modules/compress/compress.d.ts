/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:compress
/** dyna:compress — one-shot codecs (zstd, brotli, gzip, deflate, snappy, LZ4), tar and zip archives, and reusable Compressor/Dictionary objects. null or wrong-typed options and names holding NUL are TypeError.
 *  Decompressors take maxOutputBytes (1..1 GiB, exact; exceeding it is a RangeError) and refuse trailing bytes, so bombs fail deterministically. */
declare module "dyna:compress" {
    /** Decompressor options: asString decodes the output as UTF-8; maxOutputBytes (1..1 GiB) lowers the per-call output cap. */
    interface DecompressOptions {
        asString?: boolean;
        maxOutputBytes?: number;
    }
    /** inflate options: format "raw" (default) or "zlib" (RFC 1950 framing); anything else is a TypeError. */
    interface InflateOptions {
        asString?: boolean;
        maxOutputBytes?: number;
        format?: "raw" | "zlib";
    }
    /** DecompressOptions selecting a string result. */
    interface DecompressStringOptions {
        asString: true;
        maxOutputBytes?: number;
    }
    /** InflateOptions selecting a string result. */
    interface InflateStringOptions {
        asString: true;
        maxOutputBytes?: number;
        format?: "raw" | "zlib";
    }
    /** Zstandard compression; level 1..22. Frames carry a content checksum (4 bytes; `checksum: false` omits it), so unzstd refuses a corrupted body. */
    function zstd(data: ByteSource | string, opts?: { level?: number; checksum?: boolean }): Uint8Array;
    /** Zstandard decompression; malformed input is refused. Output is capped at 1 GiB per call; an over-cap stream is refused, never truncated. */
    function unzstd(data: ByteSource, opts: DecompressStringOptions): string;
    function unzstd(data: ByteSource, opts?: DecompressOptions & { asString?: false }): Uint8Array;
    function unzstd(data: ByteSource, opts?: DecompressOptions): Uint8Array | string;
    /** Brotli, level 0..11; on macOS the system codec has one fixed effort, so `level` is validated and otherwise ignored. */
    function brotli(data: ByteSource | string, opts?: { level?: number }): Uint8Array;
    /** Brotli decompression. */
    function unbrotli(data: ByteSource, opts: DecompressStringOptions): string;
    function unbrotli(data: ByteSource, opts?: DecompressOptions & { asString?: false }): Uint8Array;
    function unbrotli(data: ByteSource, opts?: DecompressOptions): Uint8Array | string;
    /** Snappy block compression. */
    function snappy(data: ByteSource | string): Uint8Array;
    /** Snappy block decompression. */
    function unsnappy(data: ByteSource, opts: DecompressStringOptions): string;
    function unsnappy(data: ByteSource, opts?: DecompressOptions & { asString?: false }): Uint8Array;
    function unsnappy(data: ByteSource, opts?: DecompressOptions): Uint8Array | string;
    /** Raw LZ4 block (no header); `dict` seeds the match window; level 1..12 (clamped by the codec). */
    function lz4Compress(data: ByteSource | string, opts?: { level?: number; dict?: ByteSource | string }): Uint8Array;
    /** Raw LZ4 block decompression; `dict` must be the dictionary used at compress time. */
    function lz4Decompress(data: ByteSource, opts?: { level?: number; dict?: ByteSource | string; maxOutputBytes?: number }): Uint8Array;
    /** LZ4 frame format with optional content checksum. */
    function lz4Frame(data: ByteSource | string, opts?: { level?: number; checksum?: boolean }): Uint8Array;
    /** LZ4 frame decompression; a bad checksum or structure is refused. */
    function lz4Unframe(data: ByteSource, opts: DecompressStringOptions): string;
    function lz4Unframe(data: ByteSource, opts?: DecompressOptions & { asString?: false }): Uint8Array;
    function lz4Unframe(data: ByteSource, opts?: DecompressOptions): Uint8Array | string;
    /** RFC 1952 gzip. level default 6 (int32: <=0 clamps to 1, >9 clamps to 9; NaN/non-int32 throws RangeError); 1..5 greedy (fixed Huffman under 8 KiB), 6..9 lazy (chains 128..4096).
     *  6..9 code each 16384-token block stored, fixed or dynamic, whichever is smallest (incompressible: 5 bytes per 64 KiB); 1..5 one block. Output keeps 16 bytes of slack. */
    function gzip(data: ByteSource | string, level?: number): Uint8Array;
    /** gzip with the level in an options bag (same encoder as the positional form); a non-number level is a TypeError, absent means level 6. */
    function gzip(data: ByteSource | string, opts?: { level?: number }): Uint8Array;
    /** RFC 1952 gzip, inverse of gzip above; CRC32 + ISIZE validated, a corrupted stream is refused. */
    function gunzip(data: ByteSource, opts: DecompressStringOptions): string;
    function gunzip(data: ByteSource, opts?: DecompressOptions & { asString?: false }): Uint8Array;
    function gunzip(data: ByteSource, opts?: DecompressOptions): Uint8Array | string;

    /** Worst-case compressed size of `n` input bytes for one codec, so an output buffer can be allocated once. */
    function compressBound(n: number, opts: { algo: CompressorAlgo }): number;

    /** ustar archive entry for packing. */
    interface TarEntry {
        name: string;
        data?: ByteSource | string;
        /** "file" or "directory" (link types are refused); absent means "directory" iff there is no data. */
        type?: string;
        mode?: number;
        mtime?: number;
    }
    /** Metadata record read from an archive. */
    interface TarRecord {
        name: string;
        size: number;
        mtime: number;
        mode: number;
        type: "file" | "directory" | "symlink" | "link" | "device" | "fifo";
        linkname?: string;
        data?: Uint8Array;
    }
    /** Writes a ustar archive. Names must be relative, <= 4096 bytes, with no NUL or `..` component (tarList/tarExtract apply the same gate unless allowUnsafeNames). */
    function tarPack(entries: TarEntry[]): Uint8Array;
    /** Reads archive metadata; `allowUnsafeNames` lifts the safe-name check. */
    function tarList(bytes: ByteSource, opts?: { allowUnsafeNames?: boolean }): TarRecord[];
    /** The tarList records with `data` added to every non-directory entry. */
    function tarExtract(bytes: ByteSource, opts?: { allowUnsafeNames?: boolean }): TarRecord[];

    /** Options for tarUnpackStream: allowUnsafeNames lifts safe-name validation; maxEntryBytes (1..1 GiB) caps each entry. */
    interface TarUnpackStreamOptions {
        allowUnsafeNames?: boolean;
        maxEntryBytes?: number;
    }
    /** Streamed tar archive entry yielded by tarUnpackStream; unread body bytes are auto-drained when advancing. */
    interface TarStreamEntry {
        name: string;
        size: number;
        mtime: number;
        mode: number;
        type: TarRecord["type"];
        linkname?: string;
        body: ReadableStream<Uint8Array>;
        bytes(): Promise<Uint8Array>;
        text(): Promise<string>;
        drain(): Promise<void>;
    }
    /** Streaming tar entry input for tarPackStream; size is required when data is a ReadableStream. */
    interface TarStreamEntryInput {
        name: string;
        type?: "file" | "directory";
        mode?: number;
        mtime?: number;
        size?: number;
        data?: ByteSource | string | ReadableStream<Uint8Array>;
    }
    /** Streams entries from a tar ReadableStream in O(1) memory with ustar and PAX support; rejects truncated or unsafe archives. */
    function tarUnpackStream(src: ReadableStream<Uint8Array>, opts?: TarUnpackStreamOptions): AsyncIterableIterator<TarStreamEntry>;
    /** Encodes an iterable or async iterable of tar entries into a ustar/PAX ReadableStream without buffering entry streams. */
    function tarPackStream(entries: Iterable<TarStreamEntryInput> | AsyncIterable<TarStreamEntryInput>): ReadableStream<Uint8Array>;

    /** Zip entry to pack: optional method, mtime (unix s), mode (default 0644), comment; "deflate" is ADVISORY — a member that would not shrink is stored. */
    interface ZipEntry {
        name: string;
        data: ByteSource | string;
        method?: "deflate" | "store";
        mtime?: number;
        mode?: number;
        comment?: string;
    }
    /** Central-directory listing record (mtime in unix seconds, 0 = none). */
    interface ZipRecord {
        name: string;
        size: number;
        mtime: number;
        mode: number;
        comment: string;
        type: string;
        compressedSize: number;
        crc32: number;
        method: string;
    }
    /** Zip member with its bytes (zipExtractAll/zipReadAt shape). */
    interface ZipMember extends ZipRecord {
        data: Uint8Array;
    }
    /** Writes a zip archive; method "deflate" or "store". */
    function zipPack(entries: ZipEntry[], opts?: { method?: "deflate" | "store" }): Uint8Array;
    /** Central-directory listing. Lists exactly the number of entries the end record declares; a directory holding more is a SyntaxError. */
    function zipList(bytes: ByteSource, opts?: { allowUnsafeNames?: boolean }): ZipRecord[];
    /** Extracts one member by exact name (CRC and size verified); each call walks the directory, so use zipExtractAll to read every member. */
    function zipRead(bytes: ByteSource, name: string, opts?: { allowUnsafeNames?: boolean }): Uint8Array;
    /** Entry by-index in central-directory order; out of range is a RangeError. */
    function zipReadAt(bytes: ByteSource, index: number, opts?: { allowUnsafeNames?: boolean }): ZipMember;
    /** Options of zipExtractAll. */
    interface ZipExtractOptions {
        /** Destination directory (string or Path); absent = no writes. */
        dir?: string | import("dyna:file").Path;
        /** Opt-in escape: names containing `..` are then written OUTSIDE `dir`; without it such archives are refused. */
        allowUnsafeNames?: boolean;
    }
    /** Every member with its bytes; given a destination, also written under it. ALL OR NOTHING: names, sizes and CRCs are validated before any file is created.
     *  Refused: absolute names, backslashes, NUL, `..`, symlinks under the destination; output is capped at 1 GiB across all members and per member. */
    function zipExtractAll(bytes: ByteSource, dir?: string | import("dyna:file").Path | ZipExtractOptions, opts?: ZipExtractOptions): ZipMember[];
    /** Raw DEFLATE (RFC 1951), the zipPack encoder; level 1..12 as gzip (default 6, 10..12 = 9), else RangeError. format "zlib" adds RFC 1950 framing: 0x78, FLEVEL as zlib
     *  (1 -> 0x01, 2..5 -> 0x5e, 6 -> 0x9c, 7+ -> 0xda), big-endian Adler-32 after the body; "raw" is the default, anything else a TypeError. */
    function deflate(data: ByteSource | string, opts?: { level?: number; format?: "raw" | "zlib" }): Uint8Array;
    /** Raw DEFLATE (RFC 1951) inflate; trailing bytes are refused; output capped at 1 GiB per call or maxOutputBytes. format "zlib": any CINFO 0..7; a bad header, FDICT
     *  (unsupported), a missing or extra trailer byte or an Adler-32 mismatch is a SyntaxError naming the fault. */
    function inflate(data: ByteSource, opts: InflateStringOptions): string;
    function inflate(data: ByteSource, opts?: InflateOptions & { asString?: false }): Uint8Array;
    function inflate(data: ByteSource, opts?: InflateOptions): Uint8Array | string;

    /** The codec names Compressor accepts. */
    type CompressorAlgo = "gzip" | "lz4" | "lz4frame" | "zstd" | "brotli" | "snappy";
    /** A compiled codec: configuration and codec scratch owned once and reused across calls; prefer it to the one-shots for many buffers. */
    class Compressor implements DynResource {
        /** `algo` defaults to "lz4"; `level` follows that codec's one-shot bounds and default; `checksum` is lz4frame-only, `dict` lz4-only. */
        constructor(opts?: { algo?: CompressorAlgo; level?: number; checksum?: boolean; dict?: ByteSource | string });
        /** Compresses one buffer with this object's configuration. */
        compress(data: ByteSource | string): Uint8Array;
        /** Decompresses one buffer; `maxOutputBytes` lowers the output cap for this call. */
        decompress(data: ByteSource, opts: DecompressStringOptions): string;
        decompress(data: ByteSource, opts?: DecompressOptions & { asString?: false }): Uint8Array;
        decompress(data: ByteSource, opts?: DecompressOptions): Uint8Array | string;
        /** The configured codec name. */
        readonly algo: CompressorAlgo;
        /** CRC-32C of the dictionary, or null when none is set. */
        readonly dictId: number | null;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Aho-Corasick automaton replacing known phrases with codes. */
    class Dictionary implements DynResource {
        /** The automaton is compiled here from non-empty phrases; it pays off when payloads are built from a fixed vocabulary. */
        constructor(phrases: string[]);
        /** Compresses one buffer with this object's configuration. */
        compress(data: ByteSource | string): Uint8Array;
        /** Decompresses one buffer; `maxOutputBytes` lowers the output cap for this call. */
        decompress(data: ByteSource, opts?: { maxOutputBytes?: number }): Uint8Array;
        /** A stable hash of the phrase list. */
        readonly id: number;
        /** The number of phrases. */
        readonly size: number;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
