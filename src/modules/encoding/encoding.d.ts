/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:encoding
/** dyna:encoding — byte<->text codecs (hex, base64/32/58/85, varints), charset detection, JSON5, stable JSON, JSONPath, QR codes.
 *  These are BYTE codecs; the global atob/btoa are latin-1 STRING codecs and give different answers, so never mix the two families. */
declare module "dyna:encoding" {

    /** Lowercase hex string, SIMD-accelerated. */
    function hexEncode(data: ByteSource | string): string;
    /** Hex text into a caller buffer; returns the 2*n bytes written; `out` needs 2*n bytes (RangeError, nothing written); overlap refuses. */
    function hexEncodeInto(data: ByteSource | string, out: ByteSource): number;
    /** Returns a Uint8Array; throws SyntaxError on odd length or an invalid digit. */
    function hexDecode(text: string): Uint8Array;
    /** Decodes hex into a caller buffer; returns bytes written; `out` needs text.length/2 bytes or RangeError. */
    function hexDecodeInto(text: string, out: ByteSource): number;
    /** RFC 4648 base64 (`+/`, padded) over BYTES: base64Encode(utf8 "é") is "w6k=" while the latin-1 btoa("é") is "6Q==". */
    function base64Encode(data: ByteSource | string): string;
    /** Base64 text into a caller buffer; returns the byte count; `out` needs 4*ceil(n/3) bytes or RangeError. */
    function base64EncodeInto(data: ByteSource | string, out: ByteSource): number;
    /** Byte-level RFC 4648 decode (not interchangeable with atob output). */
    function base64Decode(text: string): Uint8Array;
    /** Decodes base64 into a caller buffer; returns the byte count; `out` needs 3*(text.length/4) bytes or RangeError. */
    function base64DecodeInto(text: string, out: ByteSource): number;
    /** RFC 4648 section 5 base64url (no padding). */
    function base64URLEncode(data: ByteSource | string): string;
    /** Unpadded base64url text into a caller buffer; `out` needs 4*ceil(n/3) bytes or RangeError (up to 3 bytes past the count are scratch). */
    function base64UrlEncodeInto(data: ByteSource | string, out: ByteSource): number;
    /** A length of `4k+1` throws `SyntaxError` (no byte count encodes to that many characters), and a stray `+`/`/` is rejected. */
    function base64URLDecode(text: string): Uint8Array;
    /** Decodes base64url into a caller buffer; `out` needs 3*((text.length+3)/4) bytes or RangeError. */
    function base64UrlDecodeInto(text: string, out: ByteSource): number;
    /** RFC 4648 base32, `=` padded. */
    function base32Encode(data: ByteSource | string): string;
    /** Base32 text into a caller buffer; `out` needs ((n+4)/5)*8 bytes or RangeError. */
    function base32EncodeInto(data: ByteSource | string, out: ByteSource): number;
    /** Throws `SyntaxError` on invalid input. */
    function base32Decode(text: string): Uint8Array;
    /** Decodes padded base32 (length % 8 == 0) into a caller buffer; `out` needs (text.length/8)*5 bytes or RangeError. */
    function base32DecodeInto(text: string, out: ByteSource): number;
    /** Extended-hex base32. */
    function base32HexEncode(data: ByteSource | string): string;
    /** Base32hex text into a caller buffer; capacity as base32EncodeInto. */
    function base32HexEncodeInto(data: ByteSource | string, out: ByteSource): number;
    function base32HexDecode(text: string): Uint8Array;
    /** base32hex into a caller-owned buffer; capacity as base32DecodeInto. */
    function base32HexDecodeInto(text: string, out: ByteSource): number;
    /** Adobe-less ascii85 with the `z` shorthand. */
    function base85Encode(data: ByteSource | string): string;
    /** Ascii85 text into a caller buffer; `out` needs ((n+3)/4)*5 bytes or RangeError. */
    function base85EncodeInto(data: ByteSource | string, out: ByteSource): number;
    /** Skips whitespace (space/tab/CR/LF/VT/FF) for line-wrapped formats. */
    function base85Decode(text: string): Uint8Array;
    /** Decodes ascii85 into a caller buffer; `out` needs 4*text.length bytes or RangeError. */
    function base85DecodeInto(text: string, out: ByteSource): number;
    /** Bitcoin base58; leading zero bytes become leading `1`s. */
    function base58Encode(data: ByteSource | string): string;
    /** Base58 text into a caller buffer, zero-allocation; `out` needs (n*8)/5+1 bytes; input over 4096 bytes refuses (the codec is quadratic). */
    function base58EncodeInto(data: ByteSource | string, out: ByteSource): number;
    /** Throws `SyntaxError` on a character outside the alphabet. */
    function base58Decode(text: string): Uint8Array;
    /** Decodes base58 into a caller buffer; `out` needs text.length bytes or RangeError. */
    function base58DecodeInto(text: string, out: ByteSource): number;
    /** Base58 with a double-SHA256 checksum appended. */
    function base58CheckEncode(data: ByteSource | string): string;
    /** Base58check text into a caller buffer; `out` needs ((n+4)*8)/5+1 bytes or RangeError. */
    function base58CheckEncodeInto(data: ByteSource | string, out: ByteSource): number;
    /** Throws `SyntaxError` when the checksum does not match or the input is too short to carry one. */
    function base58CheckDecode(text: string): Uint8Array;
    /** base58check into a caller-owned buffer; capacity as base58DecodeInto. */
    function base58CheckDecodeInto(text: string, out: ByteSource): number;
    /** Encode in a caller-supplied alphabet of 2..255 distinct ASCII characters; anything else is a RangeError. */
    function baseXEncode(data: ByteSource | string, alphabet: string): string;
    /** Decodes text written in a custom `alphabet`. */
    function baseXDecode(text: string, alphabet: string): Uint8Array;
    /** LEB128 varint encoding of a non-negative value. */
    function putUvarint(value: number | bigint): Uint8Array;
    /** Zigzag-encoded signed LEB128. */
    function putVarint(value: number | bigint): Uint8Array;
    /** Decodes; returns [value, bytesRead]; magnitude is bigint when it exceeds 2^53-1. */
    function uvarint(buf: ByteSource): [number | bigint, number];
    /** Decodes a signed varint as [value, bytesRead]; uvarint is the unsigned form. */
    function varint(buf: ByteSource): [number | bigint, number];
    /** Writes the varint at `offset` and returns the NEW END offset; a buffer too small throws RangeError and writes nothing (at most 10 bytes per value); offset is a non-negative integer. */
    function appendUvarint(buf: ByteSource, value: number | bigint, offset?: number): number;
    /** The varint value at `offset` without the tuple: Number up to 2^53-1, BigInt above; truncated input returns 0, 64-bit overflow throws RangeError. */
    function uvarintAt(buf: ByteSource, offset?: number): number | bigint;
    /** varintAt: the zigzag signed form of uvarintAt. */
    function varintAt(buf: ByteSource, offset?: number): number | bigint;

    /** Charset detection options. */
    interface DetectOptions {
        fallback?: string;
        allowList?: string[];
    }
    /** Deterministic charset detection over a byte view; throws TypeError when allowList excludes the verdict. */
    function detectEncoding(data: ByteSource, opts?: DetectOptions): string;

    /** JSON5 superset parsing; depth capped at 256 (RangeError). JSON Pointer/Patch live in dyna:json. */
    function json5Parse(text: string): JSONValue;
    /** JSON5 output with unquoted keys and NaN/Infinity literals; indent clamped to 0-10 (a fraction truncates, as in JSON.stringify). */
    function json5Stringify(value: unknown, opts?: { indent?: number }): string;
    /** RFC 8785 canonical JSON; NaN/Infinity rejected. The canonical form is always compact, so `indent` is accepted and ignored. */
    function stableStringify(value: unknown, opts?: { indent?: number }): string;

    /** A compiled RFC 9535 JSONPath: the PATTERN query language (wildcards, filters, `$..x`); use dyna:json's Pointer for one exact address. */
    class JSONPath {
        /** Compiles the expression once and reuses it; a syntax error or an expression longer than 4096 bytes throws. */
        constructor(expression: string);
        /** Every match. */
        all(value: unknown): unknown[];
        /** The first match, or undefined when none. */
        first(value: unknown): unknown;
        /** Normalized path strings like $['store']['book'][0]['author']. */
        paths(value: unknown): string[];
    }

    /** QR options: ecc L/M/Q/H, version 1-40, mask 0-7. */
    interface QROptions {
        ecc?: "L" | "M" | "Q" | "H";
        /** Integer 1..40, else RangeError. */
        version?: number;
        /** Integer 0..7, else RangeError. */
        mask?: number;
    }
    /** Renders a QR symbol; a symbol holds at most 2953 bytes. */
    function qrEncode(text: string, opts?: QROptions): { version: number; size: number; modules: Uint8Array };
    /** The same symbol as text with two half-blocks per cell. */
    function qrToString(text: string, opts?: QROptions): string;
}
