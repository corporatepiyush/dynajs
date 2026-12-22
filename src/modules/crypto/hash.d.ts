/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:hash
/** dyna:hash — digests and checksums, one-shot or streaming (Hasher): md5, SHA-1/2/3, Keccak, SHAKE, BLAKE2/3, crc32 (hardware-accelerated), xxHash. */
declare module "dyna:hash" {
    /** Keyed options: blake2b keys are 0..64 bytes, blake2s 0..32; an EMPTY key is legal and means unkeyed (RFC 7693). */
    interface Blk2Opts {
        key?: ByteSource | string;
        length?: number;
    }
    /** blake3 keys are exactly 32 bytes; {context} (alias {deriveKey}) runs derive-key mode, whose output is exactly 32 bytes. */
    interface Blk3Opts {
        key?: ByteSource | string;
        length?: number;
        context?: string;
        deriveKey?: string;
    }
    /** md5 (RFC 1321). */
    function md5(data: ByteSource | string): Uint8Array;
    function md5Hex(data: ByteSource | string): string;
    /** SHA-1 (FIPS 180-4). */
    function sha1(data: ByteSource | string): Uint8Array;
    function sha1Hex(data: ByteSource | string): string;
    /** SHA-224. */
    function sha224(data: ByteSource | string): Uint8Array;
    function sha224Hex(data: ByteSource | string): string;
    /** SHA-256, the engine's default digest. */
    function sha256(data: ByteSource | string): Uint8Array;
    function sha256Hex(data: ByteSource | string): string;
    /** SHA-384. */
    function sha384(data: ByteSource | string): Uint8Array;
    function sha384Hex(data: ByteSource | string): string;
    /** SHA-512. */
    function sha512(data: ByteSource | string): Uint8Array;
    function sha512Hex(data: ByteSource | string): string;
    /** IEEE 802.3 CRC-32 as a non-negative number. */
    function crc32(data: ByteSource | string): number;
    /** CRC-32C (Castagnoli polynomial). */
    function crc32c(data: ByteSource | string): number;
    /** Adler-32 (RFC 1950), the zlib stream checksum. */
    function adler32(data: ByteSource | string): number;
    /** Content-defined chunk END offsets (FastCDC gear hash with normalised masks); defaults min 2048, avg 8192 (a power of two), max 65536.
     *  Inserting bytes moves only the chunk boundaries near the edit. */
    function cdcChunks(data: ByteSource | string, opts?: { min?: number; avg?: number; max?: number }): Uint32Array;
    /** FIPS 202 SHA-3, 224..512 bits. */
    function sha3_224(data: ByteSource | string): Uint8Array;
    function sha3_224Hex(data: ByteSource | string): string;
    function sha3_256(data: ByteSource | string): Uint8Array;
    function sha3_256Hex(data: ByteSource | string): string;
    function sha3_384(data: ByteSource | string): Uint8Array;
    function sha3_384Hex(data: ByteSource | string): string;
    function sha3_512(data: ByteSource | string): Uint8Array;
    function sha3_512Hex(data: ByteSource | string): string;
    /** Original Keccak padding, the form Ethereum uses. */
    function keccak256(data: ByteSource | string): Uint8Array;
    function keccak256Hex(data: ByteSource | string): string;
    /** shake128 extensible output; length 1..2^20 bytes. */
    function shake128(data: ByteSource | string, length?: number): Uint8Array;
    function shake128Hex(data: ByteSource | string, length?: number): string;
    function shake256(data: ByteSource | string, length?: number): Uint8Array;
    function shake256Hex(data: ByteSource | string, length?: number): string;
    /** blake3 Merkle-tree hash; length 1..2^20 bytes; an options object in the second position carries {key} / {context}. */
    function blake3(data: ByteSource | string, length?: number, opts?: never): Uint8Array;
    function blake3(data: ByteSource | string, opts?: Blk3Opts): Uint8Array;
    function blake3Hex(data: ByteSource | string, length?: number, opts?: never): string;
    function blake3Hex(data: ByteSource | string, opts?: Blk3Opts): string;
    /** blake2b; 1..64 bytes.: {key}. */
    function blake2b(data: ByteSource | string, length?: number, opts?: never): Uint8Array;
    function blake2b(data: ByteSource | string, opts?: Blk2Opts): Uint8Array;
    function blake2bHex(data: ByteSource | string, length?: number, opts?: never): string;
    function blake2bHex(data: ByteSource | string, opts?: Blk2Opts): string;
    /** blake2s; 1..32 bytes.: {key}. */
    function blake2s(data: ByteSource | string, length?: number, opts?: never): Uint8Array;
    function blake2s(data: ByteSource | string, opts?: Blk2Opts): Uint8Array;
    function blake2sHex(data: ByteSource | string, length?: number, opts?: never): string;
    function blake2sHex(data: ByteSource | string, opts?: Blk2Opts): string;
    /** murmur3_128; the second argument is a seed, not a length. */
    function murmur3_128(data: ByteSource | string, seed?: number): Uint8Array;
    function murmur3_128Hex(data: ByteSource | string, seed?: number): string;
    /** 32-bit xxHash as a number. */
    function xxHash32(data: ByteSource | string, seed?: number): number;
    /** 64-bit xxHash as 16 hex characters by default; {as: "bigint" | "bytes"} returns the exact value or its little-endian bytes. */
    function xxHash64(data: ByteSource | string, seed?: number, opts?: { as?: "hex" | "bigint" | "bytes" }): string | bigint | Uint8Array;
    /** XXH3-64 (default secret), the modern cousin of xxHash64; NOT a security primitive. */
    function xxh3_64(data: ByteSource | string, seed?: number, opts?: { as?: "hex" | "bigint" | "bytes" }): string | bigint | Uint8Array;

    /** Streaming digest over every one-shot algorithm name ("sha256", "blake3", ...); {length} sizes the extensible-output ones (shake*, blake2*, blake3). */
    class Hasher implements DynResource {
        constructor(algorithm: string, opts?: { length?: number });
        /** Absorbs bytes; returns this for chaining. */
        update(data: ByteSource | string): this;
        /** Finalizes a copy; the stream stays usable. */
        digest(): Uint8Array;
        /** The same as a hex string. */
        digestHex(): string;
        /** Finalizes a copy into the caller's buffer and returns the byte count; RangeError when it is smaller than digestSize; the hasher stays usable. */
        digestInto(buf: Uint8Array): number;
        /** Returns the hasher to its initial state. */
        reset(): void;
        readonly algorithm: string;
        readonly digestSize: number;
        /** Releases the native state early (idempotent); every method and getter throws TypeError afterwards. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}