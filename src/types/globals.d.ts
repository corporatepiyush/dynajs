//@dts-block @globals-1

/** dyna:mathx — the math toolbox: constants, special functions, combinatorics, number theory, bit ops, linear algebra, and `stats` reductions.
 *  Statistics come in three layers: Array.prototype conveniences, mathx.stats (compensated sums, Float64Array fast path), DataFrame verbs (columnar, masked, histograms). */

//@dts-block @globals-2
// ---- std / os compatibility modules, WHATWG globals, and core prototype extensions ----

//@dts-block @globals-3

// ---- WHATWG globals (Fetch, DOM AbortSignal, XHR FormData). Oracle: WPT via tools/wpt.js (fetch/api/{headers,request,response,body}, xhr/formdata) with tests/wpt-expectations.tsv; AbortSignal by tests/net/test_fetch_abort_signal_spec.js.
// Spec first (owner rule 12). Known omissions (missing surface, not deviations): Event/EventTarget, Response/Request textStream (WPT body/textstream, a proposal). AbortSignal default reasons are DOMException AbortError/TimeoutError.
// Deviations kept on purpose (server runtime, matching Deno/undici): no browser header guards (forbidden request/response header names, no-cors safelist filtering, Set-Cookie on Response headers is allowed);
// the init dictionaries are STRICT (an unknown key throws TypeError naming the valid set; WebIDL would ignore it); fetch() adds timeout/onConnect/cookieJar; ResponseInit adds url; a FormData value may also be a byte buffer
// (Uint8Array/ArrayBuffer, sent as a file part, the filename reaches the part); redirect "manual" returns the 3xx response itself (type "basic", not "opaqueredirect"); a cross-origin redirect strips Authorization, Cookie and Proxy-Authorization (the spec strips Authorization only).

/** Identity for `using` disposal; `await using` awaits each [Symbol.asyncDispose] (or [Symbol.dispose]) result once per record, a null record at most one tick. */
interface SymbolConstructor {
    readonly dispose: symbol;
    readonly asyncDispose: symbol;
}

/** WHATWG AbortSignal; not constructible (TypeError). Default reasons are DOMExceptions: AbortError "signal is aborted without reason", TimeoutError "signal timed out".
 *  Abort order: reason, dependents marked aborted, own listeners (onabort at its first-assignment slot), dependents' listeners; a throwing listener is rethrown in a microtask. */
interface AbortSignal {
    readonly aborted: boolean;
    readonly reason: unknown;
    onabort: ((this: AbortSignal, ev: AbortEventLike) => void) | null;
    /** Only "abort" is stored; a duplicate (same callback and capture) is ignored; a listener added after the abort never runs; an aborted options.signal removes it. */
    addEventListener(type: "abort", listener: AbortListener | null, options?: boolean | AddEventListenerOptionsLike): void;
    removeEventListener(type: "abort", listener: AbortListener | null, options?: boolean | EventListenerOptionsLike): void;
    throwIfAborted(): void;
}
interface AbortSignalConstructor {
    abort(reason?: unknown): AbortSignal;
    /** Aborts with a TimeoutError after `delayMs` (negative or non-finite: TypeError). Its timer keeps the process alive only while it has a listener
     *  or a dependent signal. */
    timeout(delayMs: number): AbortSignal;
    /** A dependent signal: aborted at once if a source is (first such reason), else on the first source abort; a non-AbortSignal element is a TypeError. */
    any(signals: Iterable<AbortSignal>): AbortSignal;
}
declare const AbortSignal: AbortSignalConstructor;
/** A plain-object event (there is no Event class): target and currentTarget are the object that dispatched it. */
interface EventLike<T> {
    readonly type: string;
    readonly target: T;
    readonly currentTarget: T;
}
/** The abort event. */
interface AbortEventLike extends EventLike<AbortSignal> {}
type AbortListener = ListenerLike<AbortEventLike>;
/** WHATWG EventListenerOptions. */
interface EventListenerOptionsLike {
    capture?: boolean;
}
/** WHATWG AddEventListenerOptions. */
interface AddEventListenerOptionsLike extends EventListenerOptionsLike {
    once?: boolean;
    passive?: boolean;
    signal?: AbortSignal;
}

/** WHATWG AbortController: abort() fires its `signal`. */
interface AbortController {
    readonly signal: AbortSignal;
    abort(reason?: unknown): void;
}
interface AbortControllerConstructor {
    new (): AbortController;
}
declare const AbortController: AbortControllerConstructor;

type HeadersInit = Headers | [string, string][] | Iterable<Iterable<string>> | Record<string, string>;
/** WHATWG Headers. Names are HTTP tokens; values with NUL/CR/LF or a code point above U+00FF are a TypeError; values are trimmed of HTTP whitespace.
 *  Repeats join with ", "; iteration is lower-cased, sorted, combined and live per next(). fetch()/error()/redirect() headers are immutable (TypeError on append/set/delete). */
interface Headers {
    append(name: string, value: string): void;
    delete(name: string): void;
    get(name: string): string | null;
    /** Each set-cookie value separately; iteration also yields one entry per set-cookie value. */
    getSetCookie(): string[];
    has(name: string): boolean;
    set(name: string, value: string): void;
    forEach(cb: (value: string, key: string, parent: Headers) => void, thisArg?: unknown): void;
    keys(): IterableIterator<string>;
    values(): IterableIterator<string>;
    entries(): IterableIterator<[string, string]>;
    [Symbol.iterator](): IterableIterator<[string, string]>;
}
interface HeadersConstructor {
    /** Pairs must have exactly 2 items, a record takes own enumerable string keys (a Symbol key: TypeError); all converted before any is added. */
    new (init?: HeadersInit): Headers;
}
declare const Headers: HeadersConstructor;

/** WHATWG FormData. Names/string values are USVStrings (lone surrogate -> U+FFFD), other non-buffer values String()-ed; iteration is live per next().
 *  Extension: a Uint8Array/ArrayBuffer value is sent as a file part; a filename with a string value is a TypeError (WebIDL picks the Blob overload). */
interface FormData {
    /** A Blob is stored as a File (named filename, else "blob" or its File name), sent with its type (else application/octet-stream); buffers stay bytes. */
    append(name: string, value: FormDataInputLike, filename?: string): void;
    delete(name: string): void;
    get(name: string): FormDataEntryLike | null;
    getAll(name: string): FormDataEntryLike[];
    has(name: string): boolean;
    set(name: string, value: FormDataInputLike, filename?: string): void;
    forEach(cb: (value: FormDataEntryLike, key: string, parent: FormData) => void, thisArg?: unknown): void;
    keys(): IterableIterator<string>;
    values(): IterableIterator<FormDataEntryLike>;
    entries(): IterableIterator<[string, FormDataEntryLike]>;
    [Symbol.iterator](): IterableIterator<[string, FormDataEntryLike]>;
}
/** A value FormData#append/set accepts by type (any other non-buffer value is String()-ed). */
type FormDataInputLike = string | AllowSharedBufferSource | Blob;
/** A value FormData reads back: a Blob input comes back as a File, a buffer as itself. */
type FormDataEntryLike = string | File | AllowSharedBufferSource;
interface FormDataConstructor {
    /** Takes no form: any argument other than undefined is a TypeError (there is no HTMLFormElement). */
    new (): FormData;
}
declare const FormData: FormDataConstructor;

/** dyna:http WsClient (same constructor); present only with the "http" module; a wss:// URL without the "tls" module is a TypeError naming "tls". */
declare const WebSocket: typeof import("dyna:http").WsClient;

/** Global WebRTC classes: the same objects dyna:webrtc exports, installed on first use (TLS builds only). */
declare const RTCPeerConnection: typeof import("dyna:webrtc").RTCPeerConnection;
declare const RTCDataChannel: typeof import("dyna:webrtc").RTCDataChannel;
declare const RTCIceCandidate: typeof import("dyna:webrtc").RTCIceCandidate;
declare const RTCSessionDescription: typeof import("dyna:webrtc").RTCSessionDescription;
declare const RTCCertificate: typeof import("dyna:webrtc").RTCCertificate;
declare const RTCRtpTransceiver: typeof import("dyna:webrtc").RTCRtpTransceiver;
declare const RTCRtpSender: typeof import("dyna:webrtc").RTCRtpSender;
declare const RTCRtpReceiver: typeof import("dyna:webrtc").RTCRtpReceiver;
declare const MediaStream: typeof import("dyna:webrtc").MediaStream;
declare const MediaStreamTrack: typeof import("dyna:webrtc").MediaStreamTrack;

/** Options for fetch() and new Request() (WebIDL RequestInit; members are read in lexicographic order; enum members are validated with a TypeError). */
interface RequestInit {
    /** Extracted at construction: string (text/plain;charset=UTF-8), buffer copy (a view over a SharedArrayBuffer: TypeError), Blob (its type), URLSearchParams (urlencoded), FormData (multipart, serialized now),
     *  ReadableStream (duplex "half"; locked/disturbed: TypeError; fetch() reads it whole), else String(body). Content-type only if absent; GET/HEAD with a body: TypeError. */
    body?: unknown;
    cache?: "default" | "no-store" | "reload" | "no-cache" | "force-cache" | "only-if-cached";
    credentials?: "omit" | "same-origin" | "include";
    /** Only "half"; required when body is a ReadableStream. */
    duplex?: "half";
    headers?: HeadersInit;
    integrity?: string;
    keepalive?: boolean;
    /** An HTTP token (else TypeError); CONNECT/TRACE/TRACK are a TypeError; DELETE GET HEAD OPTIONS POST PUT are upper-cased case-insensitively, others kept. */
    method?: string;
    /** "navigate" is a TypeError. "no-cors" allows only GET, HEAD and POST. */
    mode?: "cors" | "same-origin" | "no-cors" | "navigate";
    priority?: "high" | "low" | "auto";
    /** "follow" (default; at most 20; only 301/302/303/307/308 with Location; 301/302 POST and 303 non-HEAD become GET without body and Content-*;
     *  auth/cookie headers dropped off-origin), "manual" (return the 3xx) or "error" (reject). */
    redirect?: "follow" | "manual" | "error";
    /** "" means no referrer; otherwise a URL (TypeError if it does not parse). Recorded only: fetch() sends no Referer header from it. */
    referrer?: string;
    referrerPolicy?: "" | "no-referrer" | "no-referrer-when-downgrade" | "same-origin" | "origin" | "strict-origin" | "origin-when-cross-origin" | "strict-origin-when-cross-origin" | "unsafe-url";
    signal?: AbortSignal | null;
    /** Must be null or undefined (TypeError otherwise). */
    window?: null;
    /** Milliseconds until the fetch fails; bounds the WHOLE exchange (connect + body). fetch() only. */
    timeout?: number;
    /** Connect hook as HTTPClient.onConnect: resolved IP; return false or throw to refuse. fetch() only. */
    onConnect?: (ip: string) => unknown;
    /** A dyna:http CookieJar: sent and filled on every hop (fetch() only; an explicit Cookie header wins over it). */
    cookieJar?: import("dyna:http").CookieJar;
    /** dyna meta configuration (fetch() only): see HTTPClientMetaOptions; held for every redirect hop. An invalid bag rejects (TypeError or RangeError). */
    dyna?: import("dyna:http").HTTPClientMetaOptions;
}
/** WHATWG Request. Relative URLs resolve against globalThis.location.href when set; an invalid URL or one with credentials is a TypeError.
 *  new Request(request, init) copies; taking the input's body marks it used (TypeError if already unusable). */
interface Request {
    /** The body as a byte ReadableStream, or null. */
    readonly body: ReadableStream<Uint8Array> | null;
    readonly bodyUsed: boolean;
    arrayBuffer(): Promise<ArrayBuffer>;
    bytes(): Promise<Uint8Array>;
    json(): Promise<unknown>;
    /** The body bytes as a Blob whose type is the Content-Type header ("" when absent). */
    blob(): Promise<Blob>;
    /** multipart/form-data (UTF-8 fields, no BOM; file parts become Files typed by Content-Type, else text/plain) or urlencoded (UTF-8 whatever the charset, a leading "?" kept).
     *  Any other MIME type, a missing boundary or a malformed body rejects with TypeError. */
    formData(): Promise<FormData>;
    readonly method: string;
    readonly url: string;
    readonly headers: Headers;
    readonly destination: "";
    /** "about:client" by default, "" for no referrer, else the parsed URL. */
    readonly referrer: string;
    readonly referrerPolicy: string;
    readonly mode: "cors" | "same-origin" | "no-cors";
    readonly credentials: "omit" | "same-origin" | "include";
    readonly cache: string;
    readonly redirect: "follow" | "manual" | "error";
    readonly integrity: string;
    readonly keepalive: boolean;
    readonly isReloadNavigation: false;
    readonly isHistoryNavigation: false;
    /** Always an AbortSignal: a new signal that follows init.signal (or the input Request's signal), created at first access. */
    readonly signal: AbortSignal;
    readonly duplex: "half";
    /** TypeError when the body is unusable; a stream body is tee()d. */
    clone(): Request;
    text(): Promise<string>;
}
interface RequestConstructor {
    new (input: string | URL | Request, init?: RequestInit): Request;
}
declare const Request: RequestConstructor;

/** Options for new Response() and Response.json(). */
interface ResponseInit {
    /** WebIDL unsigned short, then 200..599 or RangeError. */
    status?: number;
    /** Default "" (Fetch spec). Must be a reason-phrase (tab, space, visible ASCII or U+0080..U+00FF) or TypeError. */
    statusText?: string;
    headers?: HeadersInit;
    /** Extension: the value of Response.url. */
    url?: string;
}
/** WHATWG Response. A body with a null-body status (101, 103, 204, 205, 304) is a TypeError.
 *  Readers on a null body resolve empty ("" / empty bytes; json() rejects SyntaxError) and never mark it used. */
interface Response {
    arrayBuffer(): Promise<ArrayBuffer>;
    bytes(): Promise<Uint8Array>;
    json(): Promise<unknown>;
    /** The body bytes as a Blob whose type is the Content-Type header ("" when absent). */
    blob(): Promise<Blob>;
    /** multipart/form-data (UTF-8 fields, no BOM; file parts become Files typed by Content-Type, else text/plain) or urlencoded (UTF-8 whatever the charset, a leading "?" kept).
     *  Any other MIME type, a missing boundary or a malformed body rejects with TypeError. */
    formData(): Promise<FormData>;
    /** "default" (constructed), "basic" (from fetch()), "error" (Response.error()). */
    readonly type: "default" | "basic" | "error" | "opaqueredirect";
    readonly url: string;
    /** True when fetch() followed at least one redirect. */
    readonly redirected: boolean;
    readonly status: number;
    readonly ok: boolean;
    readonly statusText: string;
    readonly headers: Headers;
    /** Byte ReadableStream (null for a null body), made at first access; then the readers go through it: locked or read-from rejects TypeError, chunks must be Uint8Array.
     *  fetch() buffers the whole response first, so this streams buffered bytes. */
    readonly body: ReadableStream<Uint8Array> | null;
    /** True after a body method ran or once the body stream was read from or canceled. */
    readonly bodyUsed: boolean;
    /** A stream body is tee()d: this response keeps one branch, the clone gets the other. TypeError once used or while the body stream is locked. Headers keep their guard. */
    clone(): Response;
    /** UTF-8 decode of the bytes (a leading BOM is dropped; invalid sequences become U+FFFD). */
    text(): Promise<string>;
}
interface ResponseConstructor {
    /** body: see RequestInit.body (no duplex needed for a ReadableStream). */
    new (body?: unknown, init?: ResponseInit): Response;
    /** A network-error response: type "error", status 0, statusText "", immutable empty headers, null body. */
    error(): Response;
    /** A redirect to the parsed URL (TypeError if invalid) with immutable headers holding Location; status 301, 302 (default), 303, 307 or 308, else RangeError. */
    redirect(url: string | URL, status?: number): Response;
    /** JSON.stringify(data) as UTF-8 with content-type "application/json" (unless init.headers sets one); TypeError when data does not serialize. */
    json(data: unknown, init?: ResponseInit): Response;
}
declare const Response: ResponseConstructor;

/** W3C Blob. String parts are USVStrings (lone surrogate -> U+FFFD) as UTF-8; a SharedArrayBuffer part is a TypeError; slice() never copies bytes.
 *  Read results and stream() chunks count toward the engine heap, not the native ledger (no false OOM under setNativeMemoryLimit). */
interface Blob {
    readonly size: number;
    readonly type: string;
    /** start/end are clamped long long, negative values count from the end; contentType is normalized like type. Always returns a Blob (never a File). */
    slice(start?: number, end?: number, contentType?: string): Blob;
    /** A byte stream of fresh 64 KiB chunks (or filling a BYOB reader's buffer in place); it keeps the bytes alive, so the Blob may be collected while read. */
    stream(): ReadableStream<Uint8Array>;
    /** stream() piped through a TextDecoderStream (UTF-8, ignoring any charset in type). */
    textStream(): ReadableStream<string>;
    /** UTF-8 decode (a leading BOM is dropped, invalid bytes become U+FFFD); an all-ASCII blob is copied straight into a one-byte string. */
    text(): Promise<string>;
    arrayBuffer(): Promise<ArrayBuffer>;
    bytes(): Promise<Uint8Array>;
}
interface BlobPropertyBag {
    /** A char outside U+0020..U+007E makes it "", else ASCII-lowercased. */
    type?: string;
    /** "transparent" (default) keeps line ends; "native" turns CRLF/CR/LF in string parts into "\n" ("\r\n" on Windows); anything else: TypeError. */
    endings?: "transparent" | "native";
}
interface BlobConstructor {
    readonly prototype: Blob;
    /** blobParts is a sequence of parts: a string (itself iterable) is a TypeError. */
    new (blobParts?: Iterable<BlobPartLike> & object, options?: BlobPropertyBag): Blob;
}
/** A Blob/File part: a buffer, a view, another Blob or a string (a SharedArrayBuffer or a view over one is a TypeError). */
type BlobPartLike = BufferSource | Blob | string;
declare const Blob: BlobConstructor;

/** W3C File: a Blob with a name and lastModified (ms since epoch; default the construction time). The name is kept as given. */
interface File extends Blob {
    readonly name: string;
    readonly lastModified: number;
    readonly webkitRelativePath: string;
}
interface FilePropertyBag extends BlobPropertyBag {
    lastModified?: number;
}
interface FileConstructor {
    readonly prototype: File;
    /** fileBits undefined is accepted as no parts (WebIDL makes the sequence required); a string is a TypeError. */
    new (fileBits: (Iterable<BlobPartLike> & object) | undefined, fileName: string, options?: FilePropertyBag): File;
}
declare const File: FileConstructor;

/** W3C FileReader: readAs* queues loadstart, progress (non-empty blob only), then load|error + loadend; readAs* while LOADING throws InvalidStateError.
 *  abort() fires abort + loadend synchronously; a read started in an abort/load listener suppresses the old loadend. Events are plain objects (no Event global). */
interface FileReader {
    readonly readyState: 0 | 1 | 2;
    readonly result: string | ArrayBuffer | null;
    readonly error: DOMException | null;
    readonly EMPTY: 0;
    readonly LOADING: 1;
    readonly DONE: 2;
    onloadstart: ((ev: ProgressEventLike) => unknown) | null;
    onprogress: ((ev: ProgressEventLike) => unknown) | null;
    onload: ((ev: ProgressEventLike) => unknown) | null;
    onabort: ((ev: ProgressEventLike) => unknown) | null;
    onerror: ((ev: ProgressEventLike) => unknown) | null;
    onloadend: ((ev: ProgressEventLike) => unknown) | null;
    readAsArrayBuffer(blob: Blob): void;
    readAsBinaryString(blob: Blob): void;
    /** Charset: a BOM (UTF-8, UTF-16BE/LE), then `encoding`, then blob.type's charset, then UTF-8. */
    readAsText(blob: Blob, encoding?: string): void;
    /** "data:<type or application/octet-stream>;base64,<base64>". */
    readAsDataURL(blob: Blob): void;
    abort(): void;
    /** Only the six FileReader event types are dispatched; options capture and once; pending microtasks run after each listener. */
    addEventListener(type: string, listener: FileReaderListener | null, options?: boolean | Pick<AddEventListenerOptionsLike, "capture" | "once">): void;
    removeEventListener(type: string, listener: FileReaderListener | null, options?: boolean | EventListenerOptionsLike): void;
}
type FileReaderListener = ListenerLike<ProgressEventLike>;
interface ProgressEventLike extends EventLike<FileReader> {
    readonly loaded: number;
    readonly total: number;
    readonly lengthComputable: boolean;
    readonly isTrusted: boolean;
}
interface FileReaderConstructor {
    readonly prototype: FileReader;
    new (): FileReader;
    readonly EMPTY: 0;
    readonly LOADING: 1;
    readonly DONE: 2;
}
declare const FileReader: FileReaderConstructor;

/** WebIDL DOMException: Error.prototype is the prototype's prototype; code is the legacy code for the name (0 if none); the 25 *_ERR constants sit on both.
 *  Lazy global (created on first access); AbortSignal throws AbortError/TimeoutError, structuredClone and stream transfer DataCloneError. */
interface DOMException extends Error {
    readonly name: string;
    readonly message: string;
    readonly code: number;
}
interface DOMExceptionConstructor {
    readonly prototype: DOMException;
    new (message?: string, name?: string): DOMException;
}
declare var DOMException: DOMExceptionConstructor;

/** WHATWG URL with parse/canParse/join statics; core (every build) and the same object as dyna:url's export in every context and Worker. */
declare const URL: typeof import("dyna:url").URL & {
    /** "blob:<location.origin or null>/<uuid v4>"; the Blob is kept in a per-context Map until revokeObjectURL (fetch does not resolve blob: URLs). TypeError for a non-Blob. */
    createObjectURL(blob: Blob): string;
    revokeObjectURL(url: string): void;
};
type URL = import("dyna:url").URL;
/** WHATWG URLSearchParams; core (every build) and the same class as dyna:url's export in every context and Worker. */
declare const URLSearchParams: typeof import("dyna:url").URLSearchParams;

/** dyna:http's fetch (redirect/credential notes there); Request/Response/FormData are core, URLs parse natively (never via globalThis.URL). A bad body rejects, never throws.
 *  No "http" module: a network fetch rejects TypeError naming "http"; no "tls" module: https (also via redirect) rejects TypeError naming "tls". */
declare const fetch: typeof import("dyna:http").fetch;

/** WHATWG UTF-8 encoder: a lone surrogate becomes U+FFFD (EF BF BD); dyna:bytes' Text#toBytes keeps it as WTF-8. */
declare class TextEncoder {
    constructor();
    readonly encoding: string;
    encode(input?: string): Uint8Array;
    encodeInto(input: string, dest: Uint8Array): { read: number; written: number };
}
declare class TextDecoder {
    /** Every WHATWG Encoding label (default "utf-8"; trimmed, ASCII case-insensitive; .encoding canonical): utf-8, utf-16le/be ("utf-16" = le), 28 single-byte (latin1/ascii =
     *  windows-1252), gbk, gb18030 (2022), big5, euc-jp, iso-2022-jp, shift_jis, euc-kr, x-user-defined; others RangeError. A BOM is stripped for utf-8/16 unless ignoreBOM. */
    constructor(encoding?: string, opts?: { fatal?: boolean; ignoreBOM?: boolean });
    readonly encoding: string;
    readonly fatal: boolean;
    readonly ignoreBOM: boolean;
    /** {stream: true} continues the decoder's stream (an incomplete tail, iso-2022-jp mode and a utf-16 lead unit carry over); without it the call is FINAL:
     *  an unterminated tail becomes U+FFFD, or a TypeError when fatal. */
    decode(buffer?: AllowSharedBufferSource, options?: { stream?: boolean }): string;
}

/** WHATWG Streams, Encoding and Compression streams: 17 lazy native globals, registered per realm on first access; spec step order, WebIDL dictionary members read sorted.
 *  Callback results adopt into a new promise (settle 2 microtasks later); stream cycles are collectable; transferable via Worker postMessage. */
type QueuingStrategySize<T = unknown> = (chunk: T) => number;
interface QueuingStrategy<T = unknown> {
    /** Non-negative, not NaN; default 1 (0 for byte streams' readable side). */
    highWaterMark?: number;
    /** Chunk weight; must return a finite non-negative number or the stream errors. Not allowed on byte streams. */
    size?: QueuingStrategySize<T>;
}
interface UnderlyingSource<R = unknown> {
    /** Runs once, synchronously in the constructor; a returned promise delays the first pull. */
    start?(controller: ReadableStreamDefaultController<R> | ReadableByteStreamController): unknown;
    /** Called while desiredSize > 0 and again after each returned promise settles, never concurrently. */
    pull?(controller: ReadableStreamDefaultController<R> | ReadableByteStreamController): unknown;
    /** Called once on cancel with the reason; its rejection rejects cancel(). */
    cancel?(reason?: unknown): unknown;
    /** "bytes" makes a byte stream (ReadableByteStreamController, BYOB readers). */
    /** "owning" (Streams, tentative): enqueue(chunk, {transfer}) structured-clones the chunk with that transfer list; a non-empty transfer on any other stream is a TypeError. */
    type?: "bytes" | "owning";
    /** Byte streams only: a default reader's pull gets a byobRequest of this many bytes. */
    autoAllocateChunkSize?: number;
}
interface ReadableStreamReadResult<T> { done: boolean; value: T | undefined; }
interface ReadableStreamGetReaderOptions { mode?: "byob"; }
interface ReadableStreamIteratorOptions { preventCancel?: boolean; }
interface StreamPipeOptions {
    preventClose?: boolean;
    preventAbort?: boolean;
    preventCancel?: boolean;
    /** Aborting it shuts the pipe down with the signal's reason (abort/cancel the ends unless prevented). */
    signal?: AbortSignal;
}
interface ReadableWritablePair<R = unknown, W = unknown> { readable: ReadableStream<R>; writable: WritableStream<W>; }
/** WHATWG ReadableStream, async-iterable. dyna:file readable() -> writable() pipes take a native fast path. */
declare class ReadableStream<R = unknown> {
    constructor(underlyingSource?: UnderlyingSource<R>, strategy?: QueuingStrategy<R>);
    /** From an async iterable or a sync iterable (Symbol.asyncIterator first); cancel() calls the iterator's return(). */
    static from<T>(asyncIterable: AsyncIterable<T> | Iterable<T>): ReadableStream<T>;
    readonly locked: boolean;
    cancel(reason?: unknown): Promise<void>;
    getReader(): ReadableStreamDefaultReader<R>;
    /** BYOB readers exist only for byte streams (TypeError otherwise). */
    getReader(options: { mode: "byob" }): ReadableStreamBYOBReader;
    pipeThrough<T>(transform: ReadableWritablePair<T, R>, options?: StreamPipeOptions): ReadableStream<T>;
    /** Each chunk write is queued as a microtask after its read (spec order). */
    pipeTo(destination: WritableStream<R>, options?: StreamPipeOptions): Promise<void>;
    /** Two branches; the source is canceled only when both are, with the reason [reason1, reason2]. Byte streams tee into byte streams, and branch 2 gets copies of the chunks. */
    tee(): [ReadableStream<R>, ReadableStream<R>];
    /** Locks the stream; breaking out of for-await cancels it unless preventCancel. */
    values(options?: ReadableStreamIteratorOptions): AsyncIterableIterator<R>;
    [Symbol.asyncIterator](options?: ReadableStreamIteratorOptions): AsyncIterableIterator<R>;
}
declare class ReadableStreamDefaultReader<R = unknown> {
    constructor(stream: ReadableStream<R>);
    readonly closed: Promise<void>;
    cancel(reason?: unknown): Promise<void>;
    read(): Promise<ReadableStreamReadResult<R>>;
    /** Pending reads reject with a TypeError. */
    releaseLock(): void;
}
declare class ReadableStreamBYOBReader {
    constructor(stream: ReadableStream<Uint8Array>);
    readonly closed: Promise<void>;
    cancel(reason?: unknown): Promise<void>;
    /** view's buffer is TRANSFERRED (view detached); resolves a same-type view over the moved buffer; waits for min elements (default 1) unless closed. */
    read<T extends ArrayBufferView>(view: T, options?: { min?: number }): Promise<ReadableStreamReadResult<T>>;
    releaseLock(): void;
}
declare class ReadableStreamDefaultController<R = unknown> {
    /** Not constructible (TypeError). */
    private constructor();
    readonly desiredSize: number | null;
    close(): void;
    enqueue(chunk?: R): void;
    error(e?: unknown): void;
}
declare class ReadableByteStreamController {
    private constructor();
    /** The pending BYOB (or autoAllocateChunkSize) request, else null. */
    readonly byobRequest: ReadableStreamBYOBRequest | null;
    readonly desiredSize: number | null;
    close(): void;
    /** The chunk's buffer is transferred into the stream (detached for the caller). */
    enqueue(chunk: ArrayBufferView): void;
    error(e?: unknown): void;
}
declare class ReadableStreamBYOBRequest {
    private constructor();
    readonly view: Uint8Array | null;
    /** bytesWritten bytes were written into view (0 only after close). */
    respond(bytesWritten: number): void;
    /** Same buffer region, possibly a transferred buffer of the same capacity. */
    respondWithNewView(view: ArrayBufferView): void;
}
interface UnderlyingSink<W = unknown> {
    start?(controller: WritableStreamDefaultController): unknown;
    /** One write at a time; a rejection errors the stream. */
    write?(chunk: W, controller: WritableStreamDefaultController): unknown;
    close?(): unknown;
    abort?(reason?: unknown): unknown;
    type?: undefined;
}
/** WHATWG WritableStream. */
declare class WritableStream<W = unknown> {
    constructor(underlyingSink?: UnderlyingSink<W>, strategy?: QueuingStrategy<W>);
    readonly locked: boolean;
    abort(reason?: unknown): Promise<void>;
    close(): Promise<void>;
    getWriter(): WritableStreamDefaultWriter<W>;
}
declare class WritableStreamDefaultWriter<W = unknown> {
    constructor(stream: WritableStream<W>);
    readonly closed: Promise<void>;
    readonly desiredSize: number | null;
    /** Resolves when desiredSize > 0 (backpressure released). */
    readonly ready: Promise<void>;
    abort(reason?: unknown): Promise<void>;
    close(): Promise<void>;
    releaseLock(): void;
    write(chunk?: W): Promise<void>;
}
declare class WritableStreamDefaultController {
    private constructor();
    /** Aborted when the stream is aborted, with the abort reason. */
    readonly signal: AbortSignal;
    error(e?: unknown): void;
}
interface Transformer<I = unknown, O = unknown> {
    start?(controller: TransformStreamDefaultController<O>): unknown;
    /** Default: enqueue the chunk unchanged. */
    transform?(chunk: I, controller: TransformStreamDefaultController<O>): unknown;
    flush?(controller: TransformStreamDefaultController<O>): unknown;
    /** Called when the readable side is canceled or the writable side aborted. */
    cancel?(reason?: unknown): unknown;
    readableType?: undefined;
    writableType?: undefined;
}
/** WHATWG TransformStream: writes wait while the readable side is full (initial backpressure: the readable strategy defaults to highWaterMark 0). */
declare class TransformStream<I = unknown, O = unknown> {
    constructor(transformer?: Transformer<I, O>, writableStrategy?: QueuingStrategy<I>, readableStrategy?: QueuingStrategy<O>);
    readonly readable: ReadableStream<O>;
    readonly writable: WritableStream<I>;
}
declare class TransformStreamDefaultController<O = unknown> {
    private constructor();
    readonly desiredSize: number | null;
    enqueue(chunk?: O): void;
    error(reason?: unknown): void;
    terminate(): void;
}
/** Weighs chunks by chunk.byteLength. */
declare class ByteLengthQueuingStrategy {
    constructor(init: { highWaterMark: number });
    readonly highWaterMark: number;
    /** The same function for every instance; its name is "size". */
    readonly size: (chunk: ArrayBufferView) => number;
}
/** Weighs every chunk as 1. */
declare class CountQueuingStrategy {
    constructor(init: { highWaterMark: number });
    readonly highWaterMark: number;
    readonly size: (chunk?: unknown) => 1;
}
/** Strings in, UTF-8 Uint8Array chunks out; a surrogate pair split across chunks is joined, a lone surrogate becomes U+FFFD. */
declare class TextEncoderStream {
    constructor();
    readonly encoding: "utf-8";
    readonly readable: ReadableStream<Uint8Array>;
    readonly writable: WritableStream<string>;
}
/** BufferSource chunks in, strings out; multi-byte sequences split across chunks are joined. Labels as TextDecoder; fatal makes invalid input error the stream with a TypeError. */
declare class TextDecoderStream {
    constructor(label?: string, options?: { fatal?: boolean; ignoreBOM?: boolean });
    readonly encoding: string;
    readonly fatal: boolean;
    readonly ignoreBOM: boolean;
    readonly readable: ReadableStream<string>;
    readonly writable: WritableStream<BufferSource>;
}
/** deflate = zlib (RFC 1950), deflate-raw (RFC 1951), gzip (RFC 1952), brotli (RFC 7932, darwin only), zstd (RFC 8878 + checksum, level 3, libzstd builds),
 *  lz4 (frame, 64 KiB independent blocks, level 1, checksum verified); case-sensitive; unknown or not built: TypeError. Output never depends on input chunking. */
type CompressionFormat = "deflate" | "deflate-raw" | "gzip" | "brotli" | "zstd" | "lz4";
/** Synchronous native codecs. DEFLATE formats: zlib level-6 equivalent, 32 KiB window; input is held until 16 KiB + 269 bytes or close (a short write emits nothing yet).
 *  Memory per stream: ~1 KB idle, ~49 KB while under 16 KiB is buffered, then ~240 KB until close. */
declare class CompressionStream {
    constructor(format: CompressionFormat);
    readonly readable: ReadableStream<Uint8Array>;
    readonly writable: WritableStream<BufferSource>;
}
/** Corrupt input, a checksum mismatch or truncation errors both sides (TypeError); trailing data is a TypeError after the decoded prefix. At most 96 KiB per chunk, none empty.
 *  gzip follows node zlib.gunzip (owner choice, WPT trailing-junk fails): 0x00 after a trailer ends decoding; any other byte must start a complete valid member. */
declare class DecompressionStream {
    /** Memory: ~1.2 KB until the first compressed byte, then a 51 KB table block plus a history buffer growing 1 KiB..128 KiB. */
    constructor(format: CompressionFormat);
    readonly readable: ReadableStream<Uint8Array>;
    readonly writable: WritableStream<BufferSource>;
}

interface Performance {
    now(): number;
}
declare const performance: Performance;

/** Each call flushes buffered dyna:sys stdout()/stderr() bytes, then formats and writes unbuffered (call order kept).
 *  log/info/debug go to stdout; trace/warn/error/assert to stderr. */
interface Console {
    log(...args: unknown[]): void;
    info(...args: unknown[]): void;
    debug(...args: unknown[]): void;
    trace(...args: unknown[]): void;
    warn(...args: unknown[]): void;
    error(...args: unknown[]): void;
    assert(cond: unknown, ...args: unknown[]): void;
}
declare const console: Console;

/** Prints values to stdout. */
declare function print(...args: unknown[]): void;

/** The engine's own argument vector. */
declare const scriptArgs: string[];

/** Numeric ids. A setTimeout delay is a minimum on monotonic time (microsecond deadlines, never early); waits under 1 s bypass OS timer coalescing
 *  (setTimeout(1) fires ~1.02 ms after arming), 1 s or more keep the OS leeway. setInterval periods are not rounded (no drift). */
declare function setTimeout<A extends unknown[]>(cb: (...args: A) => unknown, ms?: number, ...args: A): number;
/** Ids are numbers; any other value, or an unknown id, is ignored. */
declare function clearTimeout(id?: unknown): void;
declare function setInterval<A extends unknown[]>(cb: (...args: A) => unknown, ms?: number, ...args: A): number;
declare function clearInterval(id?: unknown): void;

/** Microtask scheduling: the callback runs before the next macrotask. */
declare function queueMicrotask(callback: () => void): void;

/** WHATWG base64 over LATIN-1 STRINGS, not UTF-8: btoa("é") is "6Q==" and chars above U+00FF throw; use dyna:encoding's Base64* for bytes. */
declare function atob(data: string): string;
declare function btoa(data: string): string;

/** The element type of an iterable or iterator. */
type IteratedLike<X> = X extends Iterable<infer U> ? U : X extends Iterator<infer U2> ? U2 : unknown;

/** The base Iterator constructor; Iterator.prototype carries the ES2025 helpers plus engine extras, so every runtime iterator chains map/filter/take/... */
interface IteratorConstructor {
    /** Wraps any iterable or iterator in the helper-equipped iterator. */
    from<T>(objects: Iterable<T> | Iterator<T>): IteratorObject<T>;
    /** Concatenates iterables into one iterator (ES2025 Iterator.concat). */
    concat<T>(...items: (Iterable<T> | Iterator<T>)[]): IteratorObject<T>;
    /** Zips iterables into arrays; mode "shortest" (default), "longest" (pads from `padding`, else undefined) or "strict" (unequal lengths throw).
     *  The result is an Iterator Helper: return() closes every open input, last to first. */
    zip<T extends readonly (Iterable<unknown> | Iterator<unknown>)[]>(iterables: T, options?: { mode?: "shortest" | "longest" | "strict"; padding?: Iterable<unknown> }): IteratorObject<{ [K in keyof T]: IteratedLike<T[K]> }>;
    /** Zips an object's enumerable own iterables (undefined values skipped) into null-prototype objects with the same keys; padding is keyed. */
    zipKeyed<O extends Record<string, Iterable<unknown> | Iterator<unknown>>>(iterables: O, options?: { mode?: "shortest" | "longest" | "strict"; padding?: Partial<Record<keyof O, unknown>> }): IteratorObject<{ [K in keyof O]: IteratedLike<O[K]> }>;
    /** start + step*i toward end, end exclusive unless inclusive (proposal-iterator.range); step defaults to 1 or -1; NaN, infinite start/step or step 0: RangeError. */
    range(start: number, end: number, optionOrStep?: number | { step?: number; inclusive?: boolean }): IteratorObject<number>;
    /** BigInt form of range; end may also be Infinity or -Infinity. */
    range(start: bigint, end: bigint | number, optionOrStep?: bigint | { step?: bigint; inclusive?: boolean }): IteratorObject<bigint>;
}
declare const Iterator: IteratorConstructor;

/** The helper-equipped iterator shape every runtime iterator has. */
interface IteratorObject<T, TReturn = unknown, TNext = unknown> extends Iterator<T, TReturn, TNext> {
    [Symbol.iterator](): IteratorObject<T, TReturn, TNext>;
    map<U>(fn: (value: T) => U): IteratorObject<U, TReturn, TNext>;
    filter(fn: (value: T) => boolean): IteratorObject<T, TReturn, TNext>;
    take(n: number): IteratorObject<T, TReturn, TNext>;
    drop(n: number): IteratorObject<T, TReturn, TNext>;
    flatMap<U>(fn: (value: T) => Iterable<U> | Iterator<U>): IteratorObject<U, TReturn, TNext>;
    takeWhile(pred: (value: T) => boolean): IteratorObject<T, TReturn, TNext>;
    dropWhile(pred: (value: T) => boolean): IteratorObject<T, TReturn, TNext>;
    scan<R>(fn: (acc: R, value: T) => R, seed: R): IteratorObject<R, TReturn, TNext>;
    intersperse(v: T): IteratorObject<T, TReturn, TNext>;
    compact(): IteratorObject<NonNullable<T>, TReturn, TNext>;
    dropRepeats(): IteratorObject<T, TReturn, TNext>;
    dropRepeatsWith(eq: (a: T, b: T) => boolean): IteratorObject<T, TReturn, TNext>;
    dropRepeatsBy<K>(key: (value: T) => K): IteratorObject<T, TReturn, TNext>;
    /** Full sliding windows of size n (windows(n) with a coerced size); n < 1 throws RangeError. */
    aperture(n: number): IteratorObject<T[], TReturn, TNext>;
    /** Consecutive arrays of n values, the last one shorter (chunks(n) with a coerced size); n < 1 throws RangeError. */
    splitEvery(n: number): IteratorObject<T[], TReturn, TNext>;
    /** Consecutive arrays of size values, the last one shorter (TC39 proposal-iterator-chunking); size must be an integral number in 1..2^32-1. */
    chunks(size: number): IteratorObject<T[], TReturn, TNext>;
    /** Overlapping arrays of size values; "allow-partial" yields one short window when the source has fewer values (TC39 proposal-iterator-chunking). */
    windows(size: number, undersized?: "only-full" | "allow-partial"): IteratorObject<T[], TReturn, TNext>;
    /** Yields [index, value] pairs. */
    withIndex(): IteratorObject<[number, T], TReturn, TNext>;
    /** Alias of withIndex. */
    enumerate(): IteratorObject<[number, T], TReturn, TNext>;
    /** Flattens one level of iterables; a primitive value throws TypeError (flatMap with the identity). */
    flat(): IteratorObject<T extends Iterable<infer U> ? U : never, TReturn, TNext>;
    /** Repeats the source forever, buffering one pass; an empty source yields nothing. */
    cycle(): IteratorObject<T, TReturn, TNext>;
    /** Yields the first value and then every step-th one; step < 1 or NaN throws RangeError. */
    stepBy(step: number): IteratorObject<T, TReturn, TNext>;
    /** Calls fn(value, index) for each value and yields the value unchanged. */
    tap(fn: (value: T, index: number) => void): IteratorObject<T, TReturn, TNext>;
    zipWith<U, R>(fn: (a: T, b: U) => R, other: Iterable<U>): IteratorObject<R, TReturn, TNext>;
    pluck<K extends keyof T>(key: K): IteratorObject<T[K], TReturn, TNext>;
    tee(n?: number): IteratorObject<T, TReturn, TNext>[];
    unique(): IteratorObject<T, TReturn, TNext>;
    uniq(): IteratorObject<T, TReturn, TNext>;
    uniqBy<K>(key: (value: T) => K): IteratorObject<T, TReturn, TNext>;
    /** Materializes the iterator (ES2025 Iterator.prototype.toArray). */
    toArray(): T[];
    forEach(fn: (value: T) => void): void;
    reduce<R>(fn: (acc: R, value: T) => R, seed: R): R;
    reduce(fn: (acc: T, value: T) => T): T;
    some(pred: (value: T) => boolean): boolean;
    every(pred: (value: T) => boolean): boolean;
    find(pred: (value: T) => boolean): T | undefined;
    findIndex(pred: (value: T) => boolean): number;
    includes(value: T): boolean;
    count(pred?: (value: T) => boolean): number;
    first(): T | undefined;
    head(): T | undefined;
    last(): T | undefined;
    nth(i: number): T | undefined;
    init(): IteratorObject<T, TReturn, TNext>;
    tail(): IteratorObject<T, TReturn, TNext>;
    sum(): number;
    average(): number;
    mean(): number;
    product(): number;
    min(): T | undefined;
    max(): T | undefined;
    none(pred: (value: T) => boolean): boolean;
    any(pred: (value: T) => boolean): boolean;
    all(pred: (value: T) => boolean): boolean;
    countBy<K extends string | number>(key: (value: T) => K): Record<K, number>;
    indexBy<K extends string | number>(key: (value: T) => K): Record<K, T>;
    groupBy<K extends string | number>(key: (value: T) => K): Record<K, T[]>;
    reduceBy<K extends string | number, R>(fn: (acc: R, value: T) => R, seed: R, key: (value: T) => K): Record<K, R>;
    /** [values where fn(value, index) is truthy, the rest]. */
    partition(fn: (value: T, index: number) => unknown): [T[], T[]];
    /** Collects the values into a Set. */
    toSet(): Set<T>;
    /** Collects [key, value] entries into a Map; a non-object entry throws TypeError. */
    toMap<K, V>(this: IteratorObject<readonly [K, V]>): Map<K, V>;
    /** Joins like Array.prototype.join: separator defaults to ",", undefined and null become "". */
    join(separator?: string): string;
    /** The first value whose key fn(value, index) is smallest under the < operator (strings compare as strings). */
    minBy<K>(fn: (value: T, index: number) => K): T | undefined;
    /** The first value whose key fn(value, index) is largest under the < operator. */
    maxBy<K>(fn: (value: T, index: number) => K): T | undefined;
}

/** ES2025 half-precision (binary16) typed array. */
declare const Float16Array: Float16ArrayConstructor;
interface Float16ArrayConstructor {
    readonly prototype: Float16Array;
    readonly BYTES_PER_ELEMENT: number;
    new (length?: number): Float16Array;
    new (array: ArrayLike<number> | Iterable<number>): Float16Array;
    new (buffer: ArrayBufferLike, byteOffset?: number, length?: number): Float16Array;
    of(...items: number[]): Float16Array;
    from(arrayLike: ArrayLike<number>): Float16Array;
    from<T>(arrayLike: ArrayLike<T>, mapFn: (v: T, i: number) => number): Float16Array;
    from(source: Iterable<number>, mapFn?: (v: number, i: number) => number): Float16Array;
}
interface Float16Array {
    readonly length: number;
    readonly buffer: ArrayBufferLike;
    readonly byteOffset: number;
    readonly byteLength: number;
    [index: number]: number;
    at(index: number): number | undefined;
    set(array: ArrayLike<number>, offset?: number): void;
    subarray(start?: number, end?: number): Float16Array;
    slice(start?: number, end?: number): Float16Array;
    map(fn: (value: number, index: number, array: Float16Array) => number): Float16Array;
    forEach(fn: (value: number, index: number, array: Float16Array) => void): void;
    fill(value: number, start?: number, end?: number): this;
    copyWithin(target: number, start?: number, end?: number): this;
    reverse(): this;
    sort(compareFn?: (a: number, b: number) => number): this;
    /** The element count is captured before `separator` is coerced, so a detach inside a separator toString still emits the remaining separators. */
    join(separator?: string): string;
    indexOf(value: number, fromIndex?: number): number;
    lastIndexOf(value: number, fromIndex?: number): number;
    includes(value: number, fromIndex?: number): boolean;
    every(fn: (value: number) => boolean): boolean;
    some(fn: (value: number) => boolean): boolean;
    find(fn: (value: number) => boolean): number | undefined;
    findIndex(fn: (value: number) => boolean): number;
    filter(fn: (value: number) => boolean): Float16Array;
    reduce<U>(fn: (acc: U, value: number, index: number, array: Float16Array) => U, seed: U): U;
    reduce(fn: (acc: number, value: number, index: number, array: Float16Array) => number): number;
    keys(): IterableIterator<number>;
    values(): IterableIterator<number>;
    entries(): IterableIterator<[number, number]>;
    [Symbol.iterator](): IterableIterator<number>;
}

/** `using`/`await using`: reverse-order disposal at any scope exit; the method is read once at the declaration (non-object/missing: TypeError); null/undefined skipped.
 *  Errors chain as SuppressedError(error = new, suppressed = previous). Not at script/eval top level or directly in a case clause. Iterator disposal calls return(). */
interface SuppressedError extends Error {
    /** `any` on purpose: lib.esnext.disposable merges this interface and requires the same type. */
    error: any;
    suppressed: any;
}
interface SuppressedErrorConstructor {
    readonly prototype: SuppressedError;
    new (error?: unknown, suppressed?: unknown, message?: string): SuppressedError;
}
declare var SuppressedError: SuppressedErrorConstructor;

interface DisposableStack {
    /** Registers a resource whose [Symbol.dispose] runs at stack disposal; null/undefined pass through. */
    use<T>(value: T): T;
    /** Registers a non-resource value with an explicit disposer. */
    adopt<T>(value: T, onDispose: (value: T) => void): T;
    /** Registers a bare callback to run at disposal. */
    defer(onDispose: () => void): void;
    /** Moves the captured callbacks to a fresh stack and returns it. */
    move(): DisposableStack;
    dispose(): void;
    readonly disposed: boolean;
    [Symbol.dispose](): void;
}
interface DisposableStackConstructor {
    readonly prototype: DisposableStack;
    new (): DisposableStack;
}
declare var DisposableStack: DisposableStackConstructor;

interface AsyncDisposableStack {
    /** Registers a resource whose [Symbol.asyncDispose] (or [Symbol.dispose]) runs at stack disposal; null/undefined pass through. */
    use<T>(value: T): T;
    adopt<T>(value: T, onDispose: (value: T) => void): T;
    defer(onDispose: () => void | Promise<void>): void;
    move(): AsyncDisposableStack;
    disposeAsync(): Promise<void>;
    readonly disposed: boolean;
    [Symbol.asyncDispose](): Promise<void>;
}
interface AsyncDisposableStackConstructor {
    readonly prototype: AsyncDisposableStack;
    new (): AsyncDisposableStack;
}
declare var AsyncDisposableStack: AsyncDisposableStackConstructor;

/** Engine error for internal invariant failures and out-of-memory ("out of memory"; never null).
 * When the error object itself cannot be allocated, a per-realm preallocated instance is thrown (shared, mutable). */
interface InternalError extends Error {
    name: "InternalError";
}
declare const InternalError: {
    readonly prototype: InternalError;
    new (message?: string): InternalError;
};

/** A native optic: a reusable, composable getter/setter over one focus (property, index, path, or custom pair); view/set/over never mutate the source. */
interface Lens<S = unknown, A = unknown> {
    /** Reads the focus (undefined when absent). */
    view(source: S): A | undefined;
    /** A copy of source with the focus set. */
    set(value: A, source: S): S;
    /** A copy of source with the focus transformed. */
    over(fn: (value: A) => A, source: S): S;
}
declare const Lens: {
    readonly prototype: Lens;
    /** Builds a custom lens from a getter and an immutable setter set(value, source) -> updated source. */
    new <S, A>(get: (source: S) => A, set: (value: A, source: S) => S): Lens<S, A>;
    <S, A>(get: (source: S) => A, set: (value: A, source: S) => S): Lens<S, A>;
    /** A lens over one property (a string, number or symbol key); view of a nil source is a TypeError. Without type arguments the lens is Lens<unknown, unknown>. */
    prop<S extends ObjectCoercible, K extends keyof S>(name: K): Lens<S, S[K]>;
    prop(name: PropertyKey): Lens;
    /** A lens over one array index (preserves the array shape); a negative index views undefined. */
    index<S extends readonly unknown[]>(index: number): Lens<S, S[number]>;
    index(index: number): Lens;
    /** A lens over a nested path: "a.b.c" (dotted) or ["a", "b", "c"]; S and A are the caller's claim. */
    path<S = unknown, A = unknown>(path: PathSpecLike): Lens<S, A>;
    /** Builds a custom lens (same as the constructor). */
    lens<S, A>(get: (source: S) => A, set: (value: A, source: S) => S): Lens<S, A>;
    /** Reads through the lens. */
    view<S, A>(lens: Lens<S, A>, source: S): A | undefined;
    /** Sets through the lens (immutable copy). */
    set<S, A>(lens: Lens<S, A>, value: A, source: S): S;
    /** Transforms through the lens (immutable copy). */
    over<S, A>(lens: Lens<S, A>, fn: (value: A) => A, source: S): S;
};

/** @internal Loads and evaluates a script file into global scope (bootstrap helper; use import instead). */
declare function __loadScript(filename: string): unknown;


/** A worker port: the object Worker constructs, and Worker.parent inside a worker. */
interface Worker {
    /** Structured clone; transfer (array or { transfer }) detaches the listed buffers, streams and MessagePorts on the sender. After terminate: a no-op. */
    postMessage(value: unknown, transfer?: readonly (TransferableLike | ArrayBufferView | MessagePort)[] | { transfer?: readonly (TransferableLike | ArrayBufferView | MessagePort)[] }): void;
    /** A live message port keeps the process alive even after the worker exits; set to null to release it. After terminate: stored, never called. */
    onmessage: ((ev: { data: unknown; ports: MessagePort[] }) => void) | null;
    /** Uncaught error in the worker (load, handler, timer); only on a Worker made by this thread (else TypeError). ev.error is a rebuilt Error; preventDefault() silences the stderr report. */
    onerror: ((ev: { type: "error"; message: string; filename: string; lineno: number; colno: number; error: Error; defaultPrevented: boolean; preventDefault(): void }) => void) | null;
    /** Stops the worker thread at its next interrupt poll (busy loops, microtask loops and timers included; a blocking native call or Atomics.wait is not woken). Idempotent; later messages are dropped. */
    terminate(): void;
}
/** A worker thread: a separate runtime and heap exchanging messages. Main thread only (TypeError inside a worker).
 *  script: a path resolved like an import from the caller (missing or NUL-bearing: TypeError). parent: the port back inside a worker, null on the main thread. */
declare const Worker: {
    /** options.eval: true runs script as the source of an ES module instead of a path; other options are ignored. */
    new (script: string, options?: { eval?: boolean } | unknown): Worker;
    readonly parent: Worker | null;
};

/** One end of a MessageChannel, usable on any thread after it is transferred in a postMessage transfer list. */
interface MessagePort {
    /** Structured clone; a port listed in transfer arrives as a new port in the receiver (anywhere in the value) and is detached here (DataCloneError for a duplicate, closed, self or peer port). */
    postMessage(value: unknown, transfer?: readonly (TransferableLike | ArrayBufferView | MessagePort)[] | { transfer?: readonly (TransferableLike | ArrayBufferView | MessagePort)[] }): void;
    /** Setting a function starts delivery and keeps the port, and while the process has other work the loop, alive; null releases. No addEventListener. */
    onmessage: ((ev: { data: unknown; ports: MessagePort[] }) => void) | null;
    /** No-op (delivery starts when onmessage is set). */
    start(): void;
    /** Releases the port; later posts are no-ops. The peer is not notified. */
    close(): void;
}
declare const MessagePort: { readonly prototype: MessagePort; new (): never };
/** Two entangled ports; port1 and port2 are read-only own properties (web: prototype getters). */
declare class MessageChannel {
    readonly port1: MessagePort;
    readonly port2: MessagePort;
}

/** Bounded pool of worker threads running one function or module per task; main thread only. An open pool keeps the process alive: call close(). */
declare class WorkerPool {
    /** size: threads 1..256 (default 4); maxQueue: waiting tasks (default 1024, run rejects RangeError beyond). */
    constructor(options?: { size?: number; maxQueue?: number });
    readonly size: number;
    readonly pending: number;
    readonly active: number;
    /** task: a function (its source text runs in a worker: no closures, no native or bound functions) or a module specifier whose default export is called. args and the result are structured-cloned; a throw rejects with a rebuilt Error (name, message, stack). */
    run(task: string | ((...args: any[]) => unknown), ...args: unknown[]): Promise<unknown>;
    /** Refuses new tasks, finishes queued and running ones, then ends the threads; the same promise on every call. */
    close(): Promise<void>;
    /** Rejects every queued and running task and ends the threads now. */
    terminate(): Promise<void>;
}

/** Only with --test-hooks (absent otherwise, also in workers): forces a full GC cycle. */
declare function gc(): void;
/** Only with --test-hooks: evaluates src as a global script (with { async: true } the result is a promise of { value }); backtrace_barrier hides the frames below it,
 *  async returns a promise of the completion value. */
declare function evalScript(src: string, options?: { backtrace_barrier?: boolean; async?: boolean }): unknown;
/** Only with --test-hooks: reads and evaluates the file at path as a global script; throws when it cannot be read. */
declare function loadScript(path: string): unknown;

/** Resolves after `ms` milliseconds without blocking the event loop (dyna:posix sleep is the blocking form); never before `ms` full milliseconds of monotonic time have passed. */
declare function sleep(ms: number): Promise<void>;

/** Structured deep copy (HTML structuredClone) with an optional transfer list; failures are DataCloneError DOMExceptions. Same function as dyna:serialize's. */
declare function structuredClone(value: unknown, options?: { transfer?: Iterable<TransferableLike> }): unknown;
/** What structuredClone moves instead of copying: an ArrayBuffer (detached after) or a stream; a view is a DataCloneError. */
type TransferableLike = ArrayBuffer | ReadableStream | WritableStream | TransformStream;

/* ---- Atomics (built-in, includes one non-standard extension) ------ */

/** Atomics: read-modify-write ops take INTEGER typed arrays over a SharedArrayBuffer; BigInt64/BigUint64 use BigInt values; `index` is an element index. */
interface Atomics {
    /** `ta[index] += value`; returns the OLD value. */
    add(ta: AnyIntegerTypedArray, index: number, value: number): number;
    /** `ta[index] &= value`; returns the OLD value. */
    and(ta: AnyIntegerTypedArray, index: number, value: number): number;
    /** `ta[index] |= value`; returns the OLD value. */
    or(ta: AnyIntegerTypedArray, index: number, value: number): number;
    /** `ta[index] -= value`; returns the OLD value. */
    sub(ta: AnyIntegerTypedArray, index: number, value: number): number;
    /** `ta[index] ^= value`; returns the OLD value. */
    xor(ta: AnyIntegerTypedArray, index: number, value: number): number;
    /** `ta[index] = value`; returns the OLD value. */
    exchange(ta: AnyIntegerTypedArray, index: number, value: number): number;
    /** Writes `replacement` only when the current value === `expected`; returns the OLD value. */
    compareExchange(ta: AnyIntegerTypedArray, index: number,
        expectedValue: number, replacementValue: number): number;
    /** Atomic load; returns `ta[index]`. */
    load(ta: AnyIntegerTypedArray, index: number): number;
    /** Atomic store; returns `value`. */
    store(ta: AnyIntegerTypedArray, index: number, value: number): number;
    /** True for element sizes 1/2/4/8. */
    isLockFree(size: number): boolean;
    /** NON-STANDARD spin hint: one CPU pause instruction (x86 PAUSE, arm64 YIELD) per call; the argument is validated but is not a loop count. */
    pause(iterations?: number): undefined;
    /** Blocks until notified, the value changes, or `timeout` ms: "ok" | "timed-out" | "not-equal". Int32Array/BigInt64Array only; the main thread cannot block (TypeError). */
    wait(ta: Int32Array | BigInt64Array, index: number,
        value: number, timeout?: number): "ok" | "timed-out" | "not-equal";
    /** Wakes at most `count` (default all) waiters on ta[index]; returns the number woken. */
    notify(ta: AnyIntegerTypedArray, index: number, count?: number): number;
}

/* ---- core prototype extensions (project additions) --------------- */

/** String.prototype extensions (absent under --no-prototypes). */
interface String {
    /** A lazy Iterator over the string's CODE POINTS (an astral character is one entry); composes with map/filter/take/toArray. */
    lazy(): Iterator<string>;
    /** True when the string is empty. */
    isEmpty(): boolean;
    /** Strips a leading prefix when present. */
    trimPrefix(prefix: string): string;
    /** Strips a trailing suffix when present. */
    trimSuffix(suffix: string): string;
    /** Strips every character in `chars` from both ends. */
    trimChars(chars: string): string;
    /** True when any code unit of `set` occurs. */
    containsAny(set: string): boolean;
    /** The first position of any code unit of `set`, or -1. */
    indexOfAny(set: string): number;
    /** Every position where `sub` occurs, ascending, counting overlaps. */
    indexOfAll(sub: string): number[];
    /** ASCII-only case-insensitive equality (only 'A'..'Z' fold; non-ASCII pairs compare unequal). */
    equalsIgnoreCase(other: string): boolean;
    /** Code-point comparison after NFC normalization; `locales`/`options` accepted and ignored (no ICU collation). */
    localeCompare(that: string, locales?: string | string[], options?: Intl.CollatorOptions): number;
    /** Byte-wise comparison, -1, 0, or 1. */
    compareBytes(other: string): number;
    /** Splits into at most n pieces. */
    splitN(sep: string, n: number): string[];
    /** True when the string is empty or all whitespace. */
    isBlank(): boolean;
    /** The first n characters, or "". */
    first(n?: number): string;
    /** The last n characters, or "". */
    last(n?: number): string;
    /** Characters from `from` (inclusive) to `to` (exclusive). */
    from(from: number, to?: number): string;
    /** Characters up to `to` (exclusive). */
    to(to: number): string;
    /** The code points as an array. */
    chars(): string[];
    /** The UTF-8 byte values as an array. */
    codes(): number[];
    /** The reversed string. */
    reverse(): string;
    /** A new string with `text` inserted at index `i` (default end). */
    insert(text: string, i?: number): string;
    /** Removes the first occurrence of `text`. */
    remove(text: string): string;
    /** Removes every occurrence of `text`. */
    removeAll(text: string): string;
    /** Collapses internal whitespace runs and trims. */
    compact(): string;
    /** Caesar-shifts each ASCII letter by n (default 0). */
    shift(n?: number): string;
    /** Center-pads to `len` with `padding`. */
    pad(len: number, padding?: string): string;
    /** Uppercases the first character (each word when `all`); lowercases the rest when `lower`. */
    capitalize(lower?: boolean, all?: boolean): string;
    /** CamelCase to snake_case. */
    underscore(): string;
    /** CamelCase to dash-separated. */
    dasherize(): string;
    /** Underscores/dashes to spaces. */
    spacify(): string;
    /** snake_case/dash-case to UpperCamelCase (`upper` true, default) or lowerCamelCase. */
    camelize(upper?: boolean): string;
    /** Truncates to `len` characters from `from` ("left" | "middle" | "right", default right) with `ellipsis`. */
    truncate(len: number, from?: "left" | "middle" | "right", ellipsis?: string): string;
    /** Truncates at a word boundary within `len`; same `from`/`ellipsis` options as truncate. */
    truncateOnWord(len: number, from?: "left" | "middle" | "right", ellipsis?: string): string;
    /** Escapes the five HTML-significant characters & < > " ' (as &amp; &lt; &gt; &quot; &#39;), so the result is safe in element content and inside a quoted attribute value. */
    escapeHTML(): string;
    /** Unescapes HTML entities. */
    unescapeHTML(): string;
    /** Strips HTML tags. */
    stripTags(): string;
    /** The number of occurrences of `sub`. */
    count(sub: string): number;
    /** C strtod/strtoll semantics (leading whitespace, inf/nan, 0x; `base` 2..36 = integer form), NOT JS Number(); NaN when nothing parses. */
    toNumber(base?: number): number;
    /** snake_case to a human label. */
    humanize(): string;
    /** Title-cases words. */
    titleize(): string;
    /** Converts to a URL-friendly slug. */
    parameterize(): string;
    /** A naive plural form. */
    pluralize(): string;
    /** A naive singular form. */
    singularize(): string;
    /** Removes every element with tag `tagName` (all elements when omitted), content included. */
    removeTags(tagName?: string): string;
    /** Calls fn for each character. */
    forEach(fn: (ch: string) => void): void;
    /** Brace formatting: {0}/{name} from args; {{ }} escape; a {name} reads OWN properties only, and an unknown name renders empty. */
    format(...args: unknown[]): string;
    /** The words of the string. */
    words(): string[];
    /** The lines of the string. */
    lines(): string[];
    /** Base64 encodes the string's UTF-8 bytes. */
    encodeBase64(): string;
    /** Base64 decodes to a string. */
    decodeBase64(): string;
    /** Percent-encodes (encodeURI; encodeURIComponent when `param`). */
    escapeURL(param?: boolean): string;
    /** Percent-decodes: decodeURIComponent by default; a truthy `param` (partial) selects decodeURI, which keeps reserved escapes. */
    unescapeURL(param?: boolean): string;
    /** Strips ANSI escape sequences. */
    stripAnsi(): string;
    /** Columns by dyna:unicode's Unicode 18 rules after dropping ANSI escapes; tabs and line breaks count 0.
     *  A lone surrogate reads as U+FFFD; ambiguousAsWide counts East Asian Ambiguous and U+FFFD as 2. */
    displayWidth(options?: { ambiguousAsWide?: boolean }): number;
    /** Wraps the string to `width` columns with ANSI; clusters (UAX #29) are never split and escapes end a cluster. */
    wrapAnsi(width: number, options?: { hard?: boolean; trim?: boolean }): string;
    /** The extended grapheme clusters (UAX #29, Unicode 18) as an array; CR LF is one cluster. */
    graphemes(): string[];
    /** True when the string's UTF-8 encoding is well-formed. */
    isWellFormed(): boolean;
    /** Replaces lone surrogates with U+FFFD. */
    toWellFormed(): string;
}

/** The Ramda transformer protocol Array#transduce drives: step and result are called, init is not. */
interface TransformerLike<A = unknown, T = unknown, R = A> {
    "@@transducer/init"?(): A;
    "@@transducer/step"(acc: A, value: T): A | ReducedLike<A>;
    "@@transducer/result"(acc: A): R;
}
/** A transformer with init, as Array#into needs for its target and for what the transducer returns (init seeds the accumulator). */
interface InitTransformerLike<A = unknown, T = unknown, R = A> extends TransformerLike<A, T, R> {
    "@@transducer/init"(): A;
}
/** A step result that stops the reduction early (truthy @@transducer/reduced). */
interface ReducedLike<A = unknown> {
    "@@transducer/reduced": true;
    "@@transducer/value": A;
}
/** Wraps the next transformer: the result consumes T, the wrapped one U. */
type TransducerLike<T, U, A, R> = (next: TransformerLike<A, U, R>) => TransformerLike<A, T, R>;
/** The transducer shape Array#into takes: both transformers carry init. */
type InitTransducerLike<T, U, A, R> = (next: InitTransformerLike<A, U, R>) => InitTransformerLike<A, T, R>;
/** An applicative type representative: Array, Array.of, a function, or an object with `of` or "fantasy-land/of"; results need ap or be arrays. */
type ApplicativeTypeRep = ((value: never) => unknown) | { of(value: never): unknown } | { "fantasy-land/of"(value: never): unknown };
/** Array and Array.of: the applicative sequence/traverse combine element arrays with. */
type ArrayApplicative = ArrayConstructor | ArrayConstructor["of"];

/** Array.prototype extensions (absent under --no-prototypes). */
interface Array<T> {
    /** True when the array is empty. */
    isEmpty(): boolean;
    /** The first element, or undefined. */
    first(): T | undefined;
    /** The last element, or undefined. */
    last(): T | undefined;
    /** The sum of numeric elements. */
    sum(): number;
    /** The mean of numeric elements -- the canonical spelling of the pair. */
    average(): number;
    /** LEGACY alias of average; prefer average. */
    mean(): number;
    /** Removes null/undefined elements. */
    compact(): NonNullable<T>[];
    /** The number of elements matching `value`, a predicate, or a RegExp; all elements when omitted. */
    count(matcher?: T | ((v: T) => boolean) | RegExp): number;
    /** True when no element satisfies the predicate. */
    none(pred: (v: T) => boolean): boolean;
    /** True when any element satisfies the predicate. */
    any(pred: (v: T) => boolean): boolean;
    /** True when every element satisfies the predicate. */
    all(pred: (v: T) => boolean): boolean;
    /** The minimum element, by mapper or property key (default identity). */
    min(map?: ((v: T) => number) | keyof T): T;
    /** The maximum element, by mapper or property key (default identity). */
    max(map?: ((v: T) => number) | keyof T): T;
    /** The first n elements. */
    take(n: number): T[];
    /** Everything after the first n elements. Fixed-size groups have no Array method: `arr.values().chunks(n).toArray()` (and `windows(n)` for sliding ones). */
    drop(n: number): T[];
    /** The last n elements. */
    takeLast(n: number): T[];
    /** Everything except the last n elements. */
    dropLast(n: number): T[];
    /** A NEW array stably sorted by key (receiver unchanged): numbers numerically (NaN last), strings by UTF-8 bytes, numbers before strings. */
    sortBy<K>(key: (v: T) => K): T[];
    /** The index of `value` in a sorted array by binary search, or -1 when absent; `comparator` must match the array's sort order. */
    sortedIndexOf(value: T, comparator?: (a: T, b: T) => number): number;
    /** Groups elements by a key function into a Record. */
    groupBy<K extends string | number>(key: (v: T) => K): Record<K, T[]>;
    /** A fresh array in random order from the GLOBAL RNG; use a dyna:random Random for reproducible shuffles. */
    shuffle(): T[];
    /** n random elements without replacement (global RNG, as shuffle). */
    sample(n?: number): T[];
    /** The distinct elements, first occurrence kept; `map` picks the dedup key. */
    unique(map?: ((v: T) => unknown) | keyof T): T[];
    /** LEGACY alias of unique; prefer unique. */
    uniq(map?: ((v: T) => unknown) | keyof T): T[];
    /** The distinct elements by a key function. */
    uniqBy<K>(key: (v: T) => K): T[];
    /** The elements present in both arrays. Canonical spelling of the pair. */
    intersect(other: T[]): T[];
    /** LEGACY alias of intersect; prefer intersect. */
    intersection(other: T[]): T[];
    /** The elements of this array not in `other`. */
    difference(other: T[]): T[];
    /** A copy without elements present in `other`. */
    without(other: T[]): T[];
    /** The union of this array with `other`. */
    union(other: T[]): T[];
    /** [passing, failing] by predicate. */
    partition(pred: (v: T) => boolean): [T[], T[]];
    /** The values of a property per element. */
    pluck<K extends keyof T>(key: K): T[K][];
    /** Zips with another array into pairs. */
    zip<U>(other: U[]): [T, U][];
    zipWith<U, R>(fn: (a: T, b: U) => R, other: U[]): R[];
    /** Inserts `v` between every pair of elements. */
    intersperse(v: T): T[];
    /** Recursive flatten, guarded to a depth of 512 (deeper nesting is emitted as-is). */
    flatten(): T extends unknown[] ? T[number][] : T[];
    /** The matrix transpose (array of arrays). */
    transpose(): T[][];
    /** The Cartesian product with another array. */
    xprod<U>(other: U[]): [T, U][];
    /** Sliding windows of size n. n === 0 yields len+1 empty windows; n < 0 throws RangeError. */
    aperture(n: number): T[][];
    /** Chunks of exactly n elements (last may be short). */
    splitEvery(n: number): T[][];
    /** Splits at the given index into [left, right]. */
    splitAt(i: number): [T[], T[]];
    /** A copy with index i set to fn(a[i]). */
    adjust(i: number, fn: (v: T) => T): T[];
    /** A copy with index i set to `v`. */
    update(i: number, v: T): T[];
    /** Moves the element at from to to. */
    move(from: number, to: number): T[];
    /** Swaps two elements. */
    swap(i: number, j: number): T[];
    /** The element at i, or undefined. */
    nth(i: number): T | undefined;
    /** Everything except the last element. */
    init(): T[];
    /** Everything except the first element. */
    tail(): T[];
    /** The first element (LEGACY alias of first). */
    head(): T | undefined;
    takeWhile(pred: (v: T) => boolean): T[];
    dropWhile(pred: (v: T) => boolean): T[];
    takeLastWhile(pred: (v: T) => boolean): T[];
    dropLastWhile(pred: (v: T) => boolean): T[];
    /** Appends one element. */
    append(v: T): T[];
    /** Prepends one element. */
    prepend(v: T): T[];
    /** The elements failing the predicate. */
    reject(pred: (v: T) => boolean): T[];
    /** A copy with `v` inserted at `i`. */
    insert(i: number, v: T): T[];
    insertAll(i: number, values: T[]): T[];
    /** A copy with the element at `i` removed. */
    removeAt(i: number): T[];
    /** An object mapping this[i] (as key) to values[i]. */
    zipObj<U>(values: U[]): Record<string, U>;
    /** An object from [key, value] pairs. */
    fromPairs(): Record<string, T>;
    /** The median numeric element. */
    median(): number;
    /** The product of numeric elements. */
    product(): number;
    /** Running accumulation: [x0, f(x0,x1), ...]. */
    scan<R>(fn: (acc: R, v: T) => R, seed: R): R[];
    /** Counts elements per key. */
    countBy<K extends string | number>(key: (v: T) => K): Record<K, number>;
    /** Indexes elements by a key. */
    indexBy<K extends string | number>(key: (v: T) => K): Record<K, T>;
    /** A copy without the elements equal to `value`. */
    remove(value: T): T[];
    /** Removes every occurrence of `value`. */
    exclude(value: T): T[];
    /** Removes `count` elements starting at `from` (second argument is a COUNT, not an end index; clamped). */
    removeRange(from: number, count: number): T[];
    /** Splits at the first index where pred changes. */
    splitWhen(pred: (v: T) => boolean): [T[], T[]];
    /** Keeps the elements for which `pred(a, b)` holds for some b in `other`. */
    innerJoin(pred: (a: T, b: T) => boolean, other: T[]): T[];
    /** True when the array starts with the given prefix. */
    startsWith(prefix: T[]): boolean;
    endsWith(suffix: T[]): boolean;
    /** Flattens nested arrays exactly one level (NOT the recursive flatten). */
    unnest(): T[];
    /** Drops consecutive duplicates. */
    dropRepeats(): T[];
    dropRepeatsWith(eq: (a: T, b: T) => boolean): T[];
    dropRepeatsBy<K>(key: (v: T) => K): T[];
    /** Sorts by an array of comparators. */
    sortWith(comparators: ((a: T, b: T) => number)[]): T[];
    /** Union with a custom equality. */
    unionWith(eq: (a: T, b: T) => boolean, other: T[]): T[];
    differenceWith(eq: (a: T, b: T) => boolean, other: T[]): T[];
    /** Elements in exactly one of the arrays. */
    symmetricDifference(other: T[]): T[];
    symmetricDifferenceWith(eq: (a: T, b: T) => boolean, other: T[]): T[];
    /** Reduces per key. */
    reduceBy<K extends string | number, R>(fn: (acc: R, v: T) => R, seed: R, key: (v: T) => K): Record<K, R>;
    /** Reduces through a transducer (Ramda transformer protocol); `fn` is the base step or a transformer, `seed` the accumulator. */
    transduce<A, U, R = A>(xf: TransducerLike<T, U, A, R>, fn: ((acc: A, value: U) => A) | TransformerLike<A, U, R>, seed: A): R;
    /** Reduces into an array, string, object or transformer target; the target's init value seeds the accumulator. */
    into<U>(target: U[], xf: InitTransducerLike<T, U, U[], U[]>): U[];
    into(target: string, xf: InitTransducerLike<T, string, string, string>): string;
    into(target: PlainObject, xf: InitTransducerLike<T, unknown, PlainObject, PlainObject>): PlainObject;
    into<A, U, R>(target: InitTransformerLike<A, U, R>, xf: InitTransducerLike<T, U, A, R>): R;
    /** Array of arrays to the cartesian combinations: F is Array (or Array.of); another applicative gives an `unknown` result. */
    sequence<U>(this: readonly (readonly U[])[], F: ArrayApplicative): U[][];
    sequence(F: ApplicativeTypeRep): unknown;
    /** Maps each element to an applicative value, then sequences: F first, then fn. */
    traverse<U>(F: ArrayApplicative, fn: (value: T) => readonly U[]): U[][];
    traverse(F: ApplicativeTypeRep, fn: (value: T) => unknown): unknown;
    /** Index-aware map from `startIndex`; `loop` wraps around to index 0. */
    mapFromIndex<R>(startIndex: number, fn: (v: T, i: number) => R, context?: unknown): R[];
    mapFromIndex<R>(startIndex: number, loop: boolean, fn: (v: T, i: number) => R, context?: unknown): R[];
    forEachFromIndex(startIndex: number, fn: (v: T, i: number) => void, context?: unknown): void;
    forEachFromIndex(startIndex: number, loop: boolean, fn: (v: T, i: number) => void, context?: unknown): void;
    filterFromIndex(startIndex: number, fn: (v: T, i: number) => boolean, context?: unknown): T[];
    filterFromIndex(startIndex: number, loop: boolean, fn: (v: T, i: number) => boolean, context?: unknown): T[];
    findFromIndex(startIndex: number, fn: (v: T, i: number) => boolean, context?: unknown): T | undefined;
    findFromIndex(startIndex: number, loop: boolean, fn: (v: T, i: number) => boolean, context?: unknown): T | undefined;
    findIndexFromIndex(startIndex: number, fn: (v: T, i: number) => boolean, context?: unknown): number;
    findIndexFromIndex(startIndex: number, loop: boolean, fn: (v: T, i: number) => boolean, context?: unknown): number;
    someFromIndex(startIndex: number, fn: (v: T, i: number) => boolean, context?: unknown): boolean;
    someFromIndex(startIndex: number, loop: boolean, fn: (v: T, i: number) => boolean, context?: unknown): boolean;
    everyFromIndex(startIndex: number, fn: (v: T, i: number) => boolean, context?: unknown): boolean;
    everyFromIndex(startIndex: number, loop: boolean, fn: (v: T, i: number) => boolean, context?: unknown): boolean;
    reduceFromIndex<R>(startIndex: number, fn: (acc: R, v: T, i: number) => R, seed?: R): R;
    reduceRightFromIndex<R>(startIndex: number, fn: (acc: R, v: T, i: number) => R, seed?: R): R;
    /** A lazy Iterator over the array's elements; composes with the Iterator helpers. */
    lazy(): Iterator<T>;
}

/** Array static extensions. */
interface ArrayConstructor {
    /** Repeats `value` n times. */
    repeat<T>(value: T, n: number): T[];
    /** Creates an array from an async iterable. */
    fromAsync<T>(iterable: AsyncIterable<T> | Iterable<T | PromiseLike<T>>): Promise<T[]>;
}

/** Map.prototype extensions (get-or-insert). */
interface Map<K, V> {
    /** The stored value for `key`, inserting `value` (default undefined) when absent. */
    getOrInsert(key: K, value?: V): V;
    /** The stored value for `key`, inserting `fn(key)` when absent. */
    getOrInsertComputed(key: K, fn: (key: K) => V): V;
}

/** Set static extensions. */
interface SetConstructor {
    /** Groups the iterable into a Map of key -> values array in input order. */
    groupBy<K, T>(items: Iterable<T>, fn: (value: T) => K): Map<K, T[]>;
}

/** Number.prototype extensions (absent under --no-prototypes). */
interface Number {
    abs(): number;
    sqrt(): number;
    exp(): number;
    sin(): number;
    cos(): number;
    tan(): number;
    asin(): number;
    acos(): number;
    atan(): number;
    negate(): number;
    inc(): number;
    dec(): number;
    add(other: number): number;
    subtract(other: number): number;
    multiply(other: number): number;
    divide(other: number): number;
    modulo(other: number): number;
    pow(other: number): number;
    gt(other: number): boolean;
    gte(other: number): boolean;
    lt(other: number): boolean;
    lte(other: number): boolean;
    isInteger(): boolean;
    isOdd(): boolean;
    isEven(): boolean;
    isMultipleOf(other: number): boolean;
    /** Integer modulo in [0, other); NaN unless both are integers and `other` >= 1. */
    mathMod(other: number): number;
    clamp(lo: number, hi: number): number;
    /** The logarithm in base `base` (default e). */
    log(base?: number): number;
    /** Rounds half away from zero to `precision` decimal places (negative: tens/hundreds). */
    round(precision?: number): number;
    ceil(precision?: number): number;
    floor(precision?: number): number;
    /** The character for this code point. */
    chr(): string;
    /** Zero-pads to `place` digits (above 65536 is clamped); `sign` forces the sign; `base` is 2..36. */
    pad(place?: number, sign?: boolean, base?: number): string;
    /** The number as lowercase hex, zero-padded to `place` digits (same 65536 clamp). */
    hex(place?: number): string;
    /** Locale-style grouping formatting: place, thousands separator, decimal separator. */
    format(place?: number, thousands?: string, decimal?: string): string;
    /** A compact human abbreviation (1.2k, 3.4m; lowercase k/m/b/t). */
    abbr(precision?: number): string;
    /** SI-prefixed magnitude. */
    metric(precision?: number): string;
    /** Byte-count formatting. */
    bytes(precision?: number): string;
    /** 1st, 2nd, 3rd, ... */
    ordinalize(): string;
    /** The number formatted as a duration. */
    duration(): string;
    /** Calls fn(i) n times; returns the results (fn defaults to identity). */
    times<R = number>(fn?: (i: number) => R): R[];
    /** Iterates from this number up to `end` inclusive by `step`; returns the results, mapped by `fn` when given. */
    upto<R = number>(end: number, step?: number, fn?: (value: number, index: number) => R): R[];
    /** Iterates from this number down to `end` inclusive by `step`; returns the results, mapped by `fn` when given. */
    downto<R = number>(end: number, step?: number, fn?: (value: number, index: number) => R): R[];
}

/** Number static extensions. */
interface NumberConstructor {
    /** An ARRAY of numbers [start, end), EXCLUSIVE of end; mathx.linspace is the inclusive n-point grid. */
    range(start: number, end?: number, step?: number): number[];
}

/** A path: a dotted string ("a.0.b") or an array of keys. */
type PathSpecLike = string | readonly PropertyKey[];

/** A dotted string split into its literal segments. */
type SplitDotsLike<S extends string> = S extends `${infer H}.${infer R}` ? [H, ...SplitDotsLike<R>] : [S];

/** The value at a literal path of T; `unknown` when a step is not a known key or the path is not a literal. */
type PathValueLike<T, P extends PathSpecLike> = P extends string ? (string extends P ? unknown : PathValueLike<T, SplitDotsLike<P>>)
    : number extends P["length"] ? unknown
    : P extends readonly [infer H, ...infer R extends readonly PropertyKey[]]
        ? (H extends keyof NonNullable<T> ? PathValueLike<NonNullable<T>[H], R>
            : H extends `${infer N extends number}` ? (N extends keyof NonNullable<T> ? PathValueLike<NonNullable<T>[N], R> : unknown) : unknown)
        : T;

/** The copy a path update returns: arrays stay arrays, other objects gain string keys, anything else becomes a plain object. */
type UpdatedLike<T> = T extends readonly unknown[] ? T : T extends object ? T & PlainObject : PlainObject;

/** Built-in objects Object.mergeDeep* replaces as a whole instead of merging. */
type BuiltinObjectLike = Map<unknown, unknown> | Set<unknown> | WeakMap<object, unknown> | WeakSet<object> | Date | RegExp | Error | Promise<unknown>;

/** True for an array, a function, a built-in object or a non-object: the values Object.mergeDeep* and evolve replace instead of merging. */
type OpaqueLike<T> = T extends readonly unknown[] | ((...args: never[]) => unknown) | BuiltinObjectLike ? true : T extends object ? false : true;

/** Object.mergeDeepRight(A, B): plain objects merge key by key, any other B value replaces A's. */
type MergeDeepLike<A, B> = OpaqueLike<A> extends true ? B : OpaqueLike<B> extends true ? B
    : Omit<A, keyof B> & { [K in keyof B]: K extends keyof A ? MergeDeepLike<A[K], B[K]> : B[K] };

/** The [key, value] pairs Object.toPairs yields: index strings for arrays and strings, nothing for other primitives. */
type ObjectEntryLike<T> = T extends string ? [string, string] : T extends number | boolean | bigint | symbol ? never
    : T extends readonly (infer U)[] ? [string, U]
    : { [K in keyof T & (string | number)]-?: [`${K}`, T[K]] }[keyof T & (string | number)];

/** Object.evolve spec: a transform per key, or a nested spec for a plain-object value. */
type EvolutionLike<T> = { [K in keyof T]?: ((value: T[K]) => unknown) | (OpaqueLike<T[K]> extends true ? never : EvolutionLike<T[K]>) };

/** What Object.evolve returns: each transformed key takes the transform's result, untouched keys stay. */
type EvolvedLike<T, E> = { [K in keyof T]: K extends keyof E
    ? (E[K] extends (value: never) => infer R ? R : OpaqueLike<T[K]> extends true ? T[K] : EvolvedLike<T[K], E[K]>)
    : T[K] };

/** A constructor or callable usable as the type tag of Object.propIs (BigInt and Symbol included). */
type PropIsTagLike = ((...args: never[]) => unknown) | (abstract new (...args: never[]) => unknown);

/** Object static extensions: functional helpers over plain objects (pick, omit, path, merge, ...). Primitives are boxed (ToObject); null/undefined is a TypeError unless noted. Class instances are read as their own enumerable properties. */
interface ObjectConstructor {
    /** True for a plain object only: false for arrays, functions, Dates, Maps and null. */
    isObject(v: unknown): v is PlainObject;
    isArray(v: unknown): v is unknown[];
    isBoolean(v: unknown): v is boolean;
    isNumber(v: unknown): v is number;
    isString(v: unknown): v is string;
    isFunction(v: unknown): v is (...args: unknown[]) => unknown;
    isDate(v: unknown): v is Date;
    isRegExp(v: unknown): v is RegExp;
    isError(v: unknown): v is Error;
    isSet(v: unknown): v is Set<unknown>;
    isMap(v: unknown): v is Map<unknown, unknown>;
    isArguments(v: unknown): v is IArguments;
    isNil(v: unknown): v is null | undefined;
    isNotNil<V>(v: V): v is NonNullable<V>;
    /** A short type name: "String", "Number", "Object", ... */
    type(v: unknown): string;
    /** `def` when value is null, undefined or NaN, else `value`. */
    defaultTo<T, V>(def: T, value: V): T | NonNullable<V>;
    /** The number of own enumerable properties. */
    size(obj: ObjectCoercible): number;
    isEmpty(obj: ObjectCoercible): boolean;
    /** Swaps keys and values (values become strings; a later duplicate wins). Canonical spelling of the pair. */
    invert(obj: ObjectCoercible): Record<string, string>;
    /** LEGACY alias of invert; prefer invert. */
    invertObj(obj: ObjectCoercible): Record<string, string>;
    objOf<K extends string | number, V>(key: K, value: V): { [P in K]: V };
    /** An object of the picked keys; keys the object lacks are skipped, symbol keys never match. */
    pick<T extends ObjectCoercible, K extends string | number>(keys: readonly K[], obj: T): Pick<T, K & keyof T>;
    /** An object without the given keys. */
    omit<T extends ObjectCoercible, K extends string | number>(keys: readonly K[], obj: T): Omit<T, K>;
    pickBy<T extends ObjectCoercible>(pred: (value: T[keyof T], key: string) => boolean, obj: T): Partial<T>;
    /** [key, value] pairs of the own enumerable string keys. */
    toPairs<T extends ObjectCoercible>(obj: T): ObjectEntryLike<T>[];
    /** An object from [key, value] pairs; keys are stringified. */
    fromPairs<V>(pairs: readonly (readonly [string | number, V])[]): Record<string, V>;
    /** A copy with a property set. */
    assoc<K extends string | number, V, T extends ObjectCoercible>(key: K, value: V, obj: T): Omit<T, K> & { [P in K]: V };
    /** A copy with a property removed (key first, then the object). */
    dissoc<K extends string | number, T extends ObjectCoercible>(key: K, obj: T): Omit<T, K>;
    /** Calls fn with obj and returns obj. */
    tap<T>(fn: (v: T) => void, value: T): T;
    /** A deep clone (a cyclic structure throws RangeError). */
    clone<T>(value: T): T;
    /** Deep structural equality; a cyclic operand overflows the C stack with a RangeError (as clone). */
    equals(a: unknown, b: unknown): boolean;
    /** Object.is identity. */
    identical(a: unknown, b: unknown): boolean;
    /** The value at a key. */
    prop<K extends keyof T, T extends ObjectCoercible>(key: K, obj: T): T[K];
    prop(key: PropertyKey, obj: ObjectCoercible): unknown;
    /** `def` only when the value is undefined (null and NaN are kept). */
    propOr<D, K extends keyof T, T extends ObjectCoercible>(def: D, key: K, obj: T): Exclude<T[K], undefined> | D;
    propOr<D>(def: D, key: PropertyKey, obj: ObjectCoercible): unknown;
    /** The values at several keys. */
    props<K extends keyof T, T extends ObjectCoercible>(keys: readonly K[], obj: T): T[K][];
    props(keys: readonly PropertyKey[], obj: ObjectCoercible): unknown[];
    /** The value at a nested path (a dotted string or keys), or undefined; a nil obj gives undefined. */
    path<T, const P extends PathSpecLike>(path: P, obj: T): PathValueLike<T, P> | undefined;
    /** `def` only when the value at the path is undefined. */
    pathOr<D, T, const P extends PathSpecLike>(def: D, path: P, obj: T): Exclude<PathValueLike<T, P>, undefined> | D;
    /** Values at several paths. */
    paths(paths: readonly PathSpecLike[], obj: unknown): unknown[];
    /** A copy with a nested path set (a nil obj starts a new object). */
    assocPath<T>(path: PathSpecLike, value: unknown, obj: T): UpdatedLike<T>;
    /** A copy with a nested path removed; non-objects and nil are returned as they are. */
    dissocPath<T>(path: PathSpecLike, obj: T): T extends object ? UpdatedLike<T> : T;
    hasPath(path: PathSpecLike, obj: unknown): boolean;
    /** True when the key is an own property; false for a nil obj. */
    has(key: PropertyKey, obj: unknown): boolean;
    /** True when the key is present anywhere on the chain. */
    hasIn(key: PropertyKey, obj: unknown): boolean;
    keysIn(obj: ObjectCoercible): string[];
    valuesIn(obj: ObjectCoercible): unknown[];
    /** Deep-equals `value` against the property; any value is accepted. */
    propEq(value: unknown, key: PropertyKey, obj: ObjectCoercible): boolean;
    eqProps(key: PropertyKey, a: ObjectCoercible, b: ObjectCoercible): boolean;
    pathEq(value: unknown, path: PathSpecLike, obj: unknown): boolean;
    /** True when obj satisfies every {key: predicate}; a key obj lacks gets undefined. */
    where<T extends ObjectCoercible>(spec: { [K in keyof T]?: (value: T[K]) => boolean } & Record<string, (value: never) => boolean>, obj: T): boolean;
    /** True when obj matches the {key: value} spec (deep equality per key; a mismatch is false, never an error). */
    whereEq(spec: ObjectCoercible, obj: ObjectCoercible): boolean;
    /** Shallow merge where b's keys win; mergeLeft is the first-wins variant. */
    mergeRight<A extends ObjectCoercible, B extends ObjectCoercible>(a: A, b: B): Omit<A, keyof B> & B;
    /** LEGACY alias of mergeRight; prefer mergeRight. */
    merge<A extends ObjectCoercible, B extends ObjectCoercible>(a: A, b: B): Omit<A, keyof B> & B;
    mergeLeft<A extends ObjectCoercible, B extends ObjectCoercible>(a: A, b: B): Omit<B, keyof A> & A;
    /** Deep merge: plain-object values merge; arrays, built-ins (Map, Date, ...) and other values are replaced by b's (mergeDeepLeft: a's win). */
    mergeDeepRight<A extends ObjectCoercible, B extends ObjectCoercible>(a: A, b: B): MergeDeepLike<A, B>;
    mergeDeepLeft<A extends ObjectCoercible, B extends ObjectCoercible>(a: A, b: B): MergeDeepLike<B, A>;
    get<T, const P extends PathSpecLike>(obj: T, path: P): PathValueLike<T, P> | undefined;
    /** Sets a path IN PLACE and returns `obj`; only OWN properties are walked or created, so a path can never reach a prototype. A nil obj is returned as it is. */
    set<T>(obj: T, path: PathSpecLike, value: unknown): T;
    /** A copy of obj plus the keys of `defaults` it lacks; a key obj has wins even when undefined or null. */
    defaults<T extends ObjectCoercible, D extends ObjectCoercible>(obj: T, defaults: D): Omit<D, keyof T> & T;
    /** A copy with each key's function applied (a nested spec recurses; a non-function value leaves the key). */
    evolve<T extends ObjectCoercible, const E extends EvolutionLike<T>>(transformations: E, obj: T): EvolvedLike<T, E>;
    /** An array argument gives an index-keyed plain object, not an array. */
    mapObjIndexed<T extends ObjectCoercible, R>(fn: (value: T[keyof T], key: string, obj: T) => R, obj: T): T extends readonly unknown[] ? { [index: string]: R } : { [K in keyof T]: R };
    /** Calls fn per own enumerable key and returns obj (a primitive comes back boxed). */
    forEachObjIndexed<T extends ObjectCoercible>(fn: (value: T[keyof T], key: string, obj: T) => void, obj: T): T extends object ? T : object;
    /** A copy with keys transformed by fn (a later duplicate wins). */
    mapKeys<T extends ObjectCoercible>(fn: (key: string) => string, obj: T): Record<string, T[keyof T]>;
    /** Merge calling fn(a, b) for keys in both. */
    mergeWith<A extends ObjectCoercible, B extends ObjectCoercible, R>(fn: (a: A[keyof A & keyof B], b: B[keyof A & keyof B]) => R, a: A, b: B): Omit<A, keyof B> & Omit<B, keyof A> & { [K in keyof A & keyof B]: R };
    mergeWithKey<A extends ObjectCoercible, B extends ObjectCoercible, R>(fn: (key: keyof A & keyof B & string, a: A[keyof A & keyof B], b: B[keyof A & keyof B]) => R, a: A, b: B): Omit<A, keyof B> & Omit<B, keyof A> & { [K in keyof A & keyof B]: R };
    /** A copy with one key transformed; an absent key leaves the object unchanged. */
    modify<K extends keyof T & string, T extends ObjectCoercible, R>(key: K, fn: (v: T[K]) => R, obj: T): Omit<T, K> & { [P in K]: R };
    modify(key: string, fn: (v: unknown) => unknown, obj: ObjectCoercible): PlainObject;
    /** A copy with the value at a path transformed; nil and non-objects are returned as they are. */
    modifyPath<T>(path: PathSpecLike, fn: (v: unknown) => unknown, obj: T): T extends object ? UpdatedLike<T> : T;
    /** pick including absent keys as undefined. */
    pickAll<K extends string, T extends ObjectCoercible>(keys: readonly K[], obj: T): { [P in K]: P extends keyof T ? T[P] : undefined };
    /** Projects each object onto the given keys (absent keys skipped). */
    project<T extends ObjectCoercible, K extends string | number>(keys: readonly K[], objs: readonly T[]): Pick<T, K & keyof T>[];
    propSatisfies<T extends ObjectCoercible, K extends PropertyKey>(pred: (v: K extends keyof T ? T[K] : undefined) => boolean, key: K, obj: T): boolean;
    pathSatisfies<T, const P extends PathSpecLike>(pred: (v: PathValueLike<T, P> | undefined) => boolean, path: P, obj: T): boolean;
    /** True when obj satisfies any of the where spec's predicates. */
    whereAny<T extends ObjectCoercible>(spec: { [K in keyof T]?: (value: T[K]) => boolean } & Record<string, (value: never) => boolean>, obj: T): boolean;
    /** A copy with keys renamed per {old: new}. */
    renameKeys<const M extends { readonly [oldKey: string]: string }, T extends ObjectCoercible>(map: M, obj: T): { [K in keyof T as K extends keyof M ? M[K] : K]: T[K] };
    /** instanceof against `type`, or the primitive's own kind (propIs(Number, "a", {a: 1}) is true); a non-callable type is a TypeError. */
    propIs(type: PropIsTagLike, key: PropertyKey, obj: ObjectCoercible): boolean;
    /** Groups items (a sequence, any iterable) by key(item, index) into a null-prototype object. */
    groupBy<T, K extends PropertyKey>(items: Iterable<T>, key: (item: T, index: number) => K): Partial<Record<K, T[]>>;
}

/* Legacy accessors live on Object.prototype, not the constructor. */
interface Object {
    __defineGetter__(property: string, getter: (this: unknown) => unknown): void;
    __defineSetter__(property: string, setter: (this: unknown, value: unknown) => void): void;
    __lookupGetter__(property: string): ((this: unknown) => unknown) | undefined;
    __lookupSetter__(property: string): ((this: unknown, value: unknown) => void) | undefined;
}

/** A calendar duration for Date#advance and Date#rewind; an absent field is 0. */
interface DateDeltaLike {
    years?: number;
    months?: number;
    weeks?: number;
    days?: number;
    hours?: number;
    minutes?: number;
    seconds?: number;
    milliseconds?: number;
}

/** Date.prototype extensions (absent under --no-prototypes). */
interface Date {
    isValid(): boolean;
    isToday(): boolean;
    isYesterday(): boolean;
    isTomorrow(): boolean;
    isFuture(): boolean;
    isPast(): boolean;
    isWeekday(): boolean;
    isWeekend(): boolean;
    isLeapYear(): boolean;
    isSunday(): boolean;
    isMonday(): boolean;
    isTuesday(): boolean;
    isWednesday(): boolean;
    isThursday(): boolean;
    isFriday(): boolean;
    isSaturday(): boolean;
    isJanuary(): boolean;
    isFebruary(): boolean;
    isMarch(): boolean;
    isApril(): boolean;
    isMay(): boolean;
    isJune(): boolean;
    isJuly(): boolean;
    isAugust(): boolean;
    isSeptember(): boolean;
    isOctober(): boolean;
    isNovember(): boolean;
    isDecember(): boolean;
    getWeekday(): number;
    getISOWeek(): number;
    daysInMonth(): number;
    isBefore(other: Date): boolean;
    isAfter(other: Date): boolean;
    isBetween(a: Date, b: Date): boolean;
    millisecondsSince(other: Date): number;
    millisecondsUntil(other: Date): number;
    millisecondsAgo(): number;
    millisecondsFromNow(): number;
    secondsSince(other: Date): number;
    secondsUntil(other: Date): number;
    secondsAgo(): number;
    secondsFromNow(): number;
    minutesSince(other: Date): number;
    minutesUntil(other: Date): number;
    minutesAgo(): number;
    minutesFromNow(): number;
    hoursSince(other: Date): number;
    hoursUntil(other: Date): number;
    hoursAgo(): number;
    hoursFromNow(): number;
    daysSince(other: Date): number;
    daysUntil(other: Date): number;
    daysAgo(): number;
    daysFromNow(): number;
    weeksSince(other: Date): number;
    weeksUntil(other: Date): number;
    weeksAgo(): number;
    weeksFromNow(): number;
    monthsSince(other: Date): number;
    monthsUntil(other: Date): number;
    monthsAgo(): number;
    monthsFromNow(): number;
    yearsSince(other: Date): number;
    yearsUntil(other: Date): number;
    yearsAgo(): number;
    yearsFromNow(): number;
    addMilliseconds(n: number): Date;
    addSeconds(n: number): Date;
    addMinutes(n: number): Date;
    addHours(n: number): Date;
    addDays(n: number): Date;
    addWeeks(n: number): Date;
    addMonths(n: number): Date;
    addYears(n: number): Date;
    beginningOfDay(): Date;
    endOfDay(): Date;
    beginningOfWeek(): Date;
    endOfWeek(): Date;
    beginningOfMonth(): Date;
    endOfMonth(): Date;
    beginningOfYear(): Date;
    endOfYear(): Date;
    /** Adds a duration: years to days by the local calendar, hours to milliseconds as elapsed time. Only these 8 keys are read, via ToNumber. */
    advance(delta: DateDeltaLike): Date;
    /** Subtracts a duration (same fields as advance). */
    rewind(delta: DateDeltaLike): Date;
    clone(): Date;
    /** Formats with a layout string. */
    format(layout: string): string;
    /** A relative phrase like "3 days ago". */
    relative(): string;
    /** The ISO 8601 string. */
    iso(): string;
    /** Legacy year accessors and GMT alias. */
    getYear(): number;
    setYear(year: number): number;
    toGMTString(): string;
}

/** RegExp static extensions. */
interface RegExpConstructor {
    /** Escapes a literal string for use in a RegExp. */
    escape(text: string): string;
    /** The last successful built-in match in this realm (only `input` is settable); read via a subclass or after a subclass match: TypeError. */
    lastMatch: string; lastParen: string; leftContext: string; rightContext: string; input: string;
    /** Aliases (`$_` input, `$&` lastMatch, `$+` lastParen, `` $` `` leftContext, `$'` rightContext) and `$1`-`$9`, the first nine groups. */
    "$_": string; "$&": string; "$+": string; "$`": string; "$'": string; $1: string; $2: string; $3: string; $4: string; $5: string; $6: string; $7: string; $8: string; $9: string;
}

/** Promise static extensions (await-dictionary). */
interface PromiseConstructor {
    /** Promise.all over an object's enumerable own properties; resolves to a null-prototype object with the same keys. */
    allKeyed<T extends object>(promises: T): Promise<{ [K in keyof T]: Awaited<T[K]> }>;
    /** Promise.allSettled over an object's enumerable own properties, keyed the same way. */
    allSettledKeyed<T extends object>(promises: T): Promise<{ [K in keyof T]: PromiseSettledResult<Awaited<T[K]>> }>;
}

/** Immutable ArrayBuffers: no write through any view succeeds, and the buffer cannot be detached, resized or transferred. */
interface ArrayBuffer {
    /** Whether this buffer is immutable. */
    readonly immutable: boolean;
    /** Moves the contents (optionally resized) into a new immutable buffer and detaches this one. */
    transferToImmutable(newLength?: number): ArrayBuffer;
    /** Copies bytes [start, end) into a new immutable buffer; this buffer is left as it is. */
    sliceToImmutable(start?: number, end?: number): ArrayBuffer;
}

/** RegExp extensions. No match step limit: backtracking runs until done or --timeout-ms interrupts (uncatchable); the backtrack stack caps at 256 MB, then
 *  InternalError("out of memory in regexp execution"). Greedy X* or X+ over one char matcher: O(1) stack; other repeats 24 B/iteration (64 B two-way alternation). */
interface RegExp {
    /** Whether the v flag is set. */
    readonly unicodeSets: boolean;
}
