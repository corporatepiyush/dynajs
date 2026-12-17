//@dts-block @prelude
/** DynaJS types: every `dyna:*` module, the web globals and the prototype extensions (removed by --no-prototypes).
 *  Option bags are strict: an unknown key throws TypeError. Untrusted input is capped and refused, never truncated. There is no `Intl`. */

// $DYNAJS_BYTECODE_CACHE=1 caches main-script bytecode, one entry per script path, in $XDG_CACHE_HOME (or ~/.cache)/dynajs/qbc.
// Entries are TRUSTED input: read only from there when yours and 0700, never from beside a script; your own user can forge them.

// ---- Shared helper types ----

/** A byte-addressed view: a typed array of 1-byte elements, a DataView, or an ArrayBuffer.
 *  A view over a SharedArrayBuffer is a TypeError unless the API says it takes shared memory. */
type ByteView = Uint8Array | Int8Array | Uint8ClampedArray | DataView | ArrayBuffer;

/** Bytes input: a string (encoded as UTF-8) or a byte view. BORROW RULE: the buffer is on loan for the call; resize/transfer from a hook mid-call throws TypeError. */
type BytesInput = string | ByteView;

/** 4-byte typed arrays the f32 SIMD kernels accept; Int32Array/Uint32Array are BIT-CAST (raw 32-bit patterns read as IEEE floats), never converted. */
type F32Like = Float32Array | Int32Array | Uint32Array;

/** Any typed array, all element widths; DataView and ArrayBuffer are NOT included (byte-filling natives such as Random.fill refuse them). */
type AnyTypedArray = Int8Array | Uint8Array | Uint8ClampedArray | Int16Array | Uint16Array
    | Int32Array | Uint32Array | Float32Array | Float64Array | BigInt64Array | BigUint64Array;

/** Integer typed arrays: the only kinds the Atomics read-modify-write ops accept (BigInt kinds take/return BigInt). */
type AnyIntegerTypedArray = Int8Array | Uint8Array | Uint8ClampedArray | Int16Array | Uint16Array
    | Int32Array | Uint32Array | BigInt64Array | BigUint64Array;

/** A JSON value as JSON.parse (or a JSON5/NDJSON parser) returns it. */
type JSONValue = string | number | boolean | null | JSONValue[] | { [key: string]: JSONValue };

/** Decimal rounding modes (IEEE 754-2008 decimal128 names). */
type RoundingMode = "up" | "down" | "ceil" | "floor" | "halfUp" | "halfDown" | "halfEven" | "halfOdd";

/** Segment-tree fold operations. */
type SegOp = "sum" | "min" | "max";

/** A native resource: released explicitly or by the GC finalizer. */
interface DynResource {
    close(): void;
    dispose(): void;
    readonly closed: boolean;
    readonly [Symbol.dispose]: () => void;
}

/** Any value but null and undefined: what a native that applies ToObject accepts (a primitive is boxed). */
type ObjectCoercible = {};

/** An object with arbitrary string-keyed values; Object.isObject narrows to it (arrays, functions and Dates are not plain). */
type PlainObject = { [key: string]: unknown };

/** An ArrayBuffer or any view over one (typed array, DataView); a view over a SharedArrayBuffer is included unless the API refuses it. */
type BufferSourceLike = ArrayBufferView | ArrayBuffer;

/** BufferSourceLike or a SharedArrayBuffer: what natives that only read bytes accept. */
type BinarySourceLike = BufferSourceLike | SharedArrayBuffer;

/** A blob from a serialize() call. Any other typed array, DataView, SharedArrayBuffer (or view of one), string or Array
 *  is TypeError. */
type SerializedBytes = Uint8Array | ArrayBuffer;

/** Raw bytes read as-is: any typed array, ArrayBuffer or SharedArrayBuffer; a DataView is TypeError. */
type RawBytesLike = AnyTypedArray | ArrayBuffer | SharedArrayBuffer;

/** A value printed with String(): null is "null", undefined empty or skipped; a Symbol is TypeError. */
type ScalarLike = string | number | boolean | bigint | null | undefined;

/** A JSON object: string keys to JSON values (an undefined member is dropped by JSON.stringify). */
type JSONObject = { [key: string]: JSONValue | undefined };

/** Header name -> value bag of a request or response. */
type HeaderMap = Record<string, string>;

/** Environment variable name -> value bag. */
type EnvMap = Record<string, string>;

/** Element attribute name -> value bag. */
type AttrMap = Record<string, string>;

/** MIME parameter name (lowercased) -> value, as in Content-Type and Content-Disposition. */
type MimeParams = Record<string, string>;

/** Percent-decoded query or form name -> value (`+` is a space); a repeated key keeps the last value. */
type QueryMap = Record<string, string>;

/** A pixel rectangle: top-left corner and size. */
type RectLike = { x: number; y: number; width: number; height: number };

/** An event listener: a function or an object with handleEvent; the return value is ignored. */
type ListenerLike<E> = ((ev: E) => unknown) | { handleEvent(ev: E): unknown };
