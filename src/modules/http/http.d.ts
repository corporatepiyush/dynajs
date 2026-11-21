/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:http
/** dyna:http — WHATWG fetch/Request/Response/Headers/FormData, HTTP servers (App, HTTPServer, HTTPServerAsync), WebSockets, SSE, header codecs.
 *  Not re-exported by dyna:net; the global fetch uses this transport, and a build without it rejects http(s) fetch with a TypeError naming "http". */
declare module "dyna:http" {
    /** A parsed Content-Type header. */
    interface ContentType {
        type: string;
        subtype: string;
        parameters: Record<string, string>;
    }
    /** Parses a Content-Type header; null when malformed. */
    function ContentTypeParse(header: string): ContentType | null;
    /** Formats a Content-Type back to a header string. */
    function ContentTypeFormat(ct: ContentType): string;
    /** Best candidate for an Accept header, or null; q=0 excludes, ties follow header order; a non-string candidate (hole too) is a TypeError naming
     *  the index. q per RFC 9110 12.4.2: BWS around "=" ok, a non-qvalue q ("abc", "2", "1.5") weighs 1, digits past the 3rd never make q 0. */
    function Negotiate(header: string, candidates: string[]): string | null;
    /** Best supported token by q-value (read as Negotiate does); "*" selects the first candidate; candidates follow Negotiate's string rule. */
    function NegotiateToken(header: string, candidates: string[]): string | null;
    /** An inclusive byte range. */
    interface ByteRange {
        start: number;
        end: number;
    }
    /** Parses a Range header against a size: "unsatisfiable" when no range fits, null when malformed. */
    function RangeParse(header: string, size: number): ByteRange[] | "unsatisfiable" | null;
    /** Parses a Cookie header; a repeated name keeps the LAST value. */
    function CookieParse(header: string): Record<string, string>;
    /** CookieSerialize options; STRICT bag (an unknown key is a TypeError naming it). */
    interface CookieOptions {
        maxAge?: number;
        domain?: string;
        path?: string;
        sameSite?: "Strict" | "Lax" | "None" | "strict" | "lax" | "none";
        secure?: boolean;
        httpOnly?: boolean;
    }
    /** Serializes a cookie; absent options emit exactly `name=value`. */
    function CookieSerialize(name: string, value: string, opts?: CookieOptions): string;
    /** True when the If-None-Match header matches the etag. */
    function ETagMatch(header: string, etag: string): boolean;
    /** One parsed multipart part. */
    interface MultipartPart {
        name: string;
        filename?: string;
        body: Uint8Array;
    }
    /** One part to format: a string `value` or a `body`. */
    interface MultipartFormatPart {
        name: string;
        value?: string;
        body?: ByteView;
        filename?: string;
    }
    /** Parses a multipart body against the boundary in the Content-Type header. */
    function MultipartParse(contentType: string, body: ByteView): MultipartPart[];
    /** Formats multipart parts with the given (or a generated) boundary. */
    function MultipartFormat(parts: MultipartFormatPart[], boundary?: string): { body: Uint8Array; contentType: string };

    /** dyna meta configuration of HTTPClient and fetch() (beyond RFC 9110/9112); strict bag (unknown key: TypeError). */
    interface HTTPClientMetaOptions {
        /** Exchanges in flight per origin (scheme, host, port) per thread, across every client and fetch(); default 64; integer 1..2^31-1 or Infinity
         *  (RangeError / TypeError). Over its OWN cap a caller waits FIFO (RFC 9112 9.4); Infinity never waits and never admits a capped caller. */
        maxPerOrigin?: number;
    }

    /** Non-blocking HTTP/1.1 client on the reactor, sharing fetch()'s pool (idle kept <= 4 s, 256 per process); usable against same-process servers.
     *  Argument errors (url, method, headers, closed client, https without tls) throw; network, framing and size errors reject. */
    class HTTPClient implements DynResource {
        /** maxBody caps the buffered response (default 16 MiB; RangeError over it); HTTPS verifies certificate and hostname against the platform
         *  trust store. opts is strict (unknown key: TypeError). */
        constructor(maxBody?: number, opts?: { dyna?: HTTPClientMetaOptions });
        /** Rejects RangeError past maxBody. A slot wait is bounded by the total deadline (20x the timeout), not the per-read timeout. */
        get(url: string, headers?: Record<string, string>): Promise<HTTPResponse>;
        /** POST with an optional body; same contract as get(). */
        post(url: string, body?: BytesInput, headers?: Record<string, string>): Promise<HTTPResponse>;
        /** Same contract as get(). A reused connection dying before any response byte retries once only for GET/HEAD/OPTIONS or an Idempotency-Key;
         *  otherwise it rejects (RFC 9110 9.2.2) and that origin's next request opens its own connection. */
        request(method: string, url: string, body?: BytesInput, headers?: Record<string, string>): Promise<HTTPResponse>;
        /** Called once per request with the RESOLVED IP between connect and the first request byte; return false or throw to refuse the connection. */
        onConnect?: (ip: string) => unknown;
        /** Per-read/per-write socket timeout in ms (0 disables); a buffered exchange is also bounded as a whole at 20x this value. */
        setTimeout(ms: number): void;
        /** Rejects this client's in-flight exchanges (slot waiters and a pending getStream read too) and closes its idle pooled connections;
         *  later requests run normally. */
        disconnect(): void;
        /** Resolves at the head (its slot freed then); body via read(), buffered up to maxBody (whole body + trailers; Content-Length over it
         *  rejects here). Framing and timeout rules: StreamedResponse.read; a stream read to the end returns its connection to the pool. */
        getStream(url: string, headers?: Record<string, string>): Promise<StreamedResponse>;
        /** Attaches a shared CookieJar (null detaches): later exchanges send its Cookie unless the call passes its own, and store each Set-Cookie. */
        useCookies(jar: CookieJar | null): void;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** The buffered response an HTTPClient promise resolves to; over https an unframed body must end with close_notify, else "truncated body". */
    interface HTTPResponse {
        status: number;
        statusText: string;
        ok: boolean;
        /** First-seen spelling (case-insensitive), trimmed; list fields join "v1, v2", Set-Cookie with "\n". A single-value field (Content-Length/-Type,
         *  Location, ETag, Date, ...) repeated differently rejects "malformed response: conflicting <name> values"; getStream/Fetcher/fetch alike. */
        headers: Record<string, string>;
        body: string;
    }

    /** getStream response: head fields plus a read(buf)/close() body; lines()/ndjson() consume it, toReadableStream(body) wraps it. */
    interface StreamedResponse {
        status: number;
        statusText: string;
        ok: boolean;
        headers: Record<string, string>;
        /** The final url of the exchange (one hop: no redirect chasing). */
        url: string;
        contentType: string;
        /** Resolves the bytes filled, 0 = end; one pending read (2nd: TypeError); running total > maxBody rejects RangeError "HTTPBodyStream: body
         *  exceeds maxBodyBytes"; truncation and framing reject here; timeout runs only while a read is pending; never blocks the JS thread. */
        read(buf: Uint8Array): Promise<number>;
        /** Cancels the exchange; a pending read settles with 0. RFC 9112 6 framing: chunked only as final coding, strict 1*HEXDIG sizes; CL + chunked
         *  or two different CLs reject "malformed response: ..."; CL with a non-chunked coding frames by CL. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** A static route table: path -> body or {status, contentType, body}; HTTPServer and HTTPServerAsync serve it off-thread. */
    type StaticRoutes = Record<string, string | { status?: number; contentType?: string; body?: string }>;

    /** HTTPServer options; the 8192-connection cap applies per reactor. */
    interface HTTPServerOptions {
        /** Default 0 (ephemeral; read `.port`); outside integer 0..65535 is a RangeError. */
        port?: number;
        /** Default all interfaces. A host with a NUL byte is a TypeError. */
        host?: string;
        /** Reactor threads start() runs (default 1, clamped to 1..64), each serving its accepted connections whole. Linux: a SO_REUSEPORT listener
         *  per reactor (helps from ~16 connections); macOS: one shared socket, so only pipelined/keep-alive loads saturating a reactor gain. */
        workers?: number;
        backlog?: number;
        routes?: StaticRoutes;
        /** Default 30000 ms. */
        requestTimeoutMs?: number;
    }
    /** HTTPServerAsync options. */
    interface HTTPServerAsyncOptions {
        /** Default 0 (ephemeral; read `.port`); outside integer 0..65535 is a RangeError. */
        port?: number;
        /** Default all interfaces. A host with a NUL byte is a TypeError. */
        host?: string;
        /** As HTTPServerOptions.workers. */
        workers?: number;
        backlog?: number;
        routes?: StaticRoutes;
        /** Default 30000 ms; restarted by a request consumed or response bytes the peer accepts. */
        idleTimeoutMs?: number;
        /** Per reactor; default 8192, 0 = unbounded. */
        maxConns?: number;
    }

    /** Static-route HTTP/1.1 server on its own reactor thread(s); binds in the constructor; a request is capped at 16 KiB (431/413).
     *  Every final response (>= 200, not 101) gets one Date line after the status line (RFC 9110 6.6.1), cached per thread, rebuilt <= 1/s. */
    class HTTPServer implements DynResource {
        constructor(opts?: HTTPServerOptions);
        /** Starts serving; a started server is a GC root (alive when its handle is dropped) until stop() or close(), as in node. */
        start(): void;
        /** Stops accepting, closes live connections, and joins every reactor thread; the server is no longer a GC root. */
        stop(): void;
        /** The bound port (the real one when constructed with port 0). */
        get port(): number;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** Static-route server multiplexing connections on background kqueue/epoll thread(s), routes served in C; a request is capped at 1 MiB.
     *  Date header as HTTPServer. */
    class HTTPServerAsync implements DynResource {
        constructor(opts?: HTTPServerAsyncOptions);
        /** Binds and starts serving; a started server is a GC root (alive when its handle is dropped) until stop() or close(), as in node. */
        start(): void;
        /** Stops accepting, closes live connections, and joins every reactor thread; the server is no longer a GC root. */
        stop(): void;
        /** The bound port (the real one when constructed with port 0). */
        get port(): number;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** App options. */
    interface AppOptions {
        /** Default 0 (ephemeral); outside integer 0..65535 is a RangeError. */
        port?: number;
        /** Default all interfaces. A host with a NUL byte is a TypeError. */
        host?: string;
        /** Default 30000 ms; restarts on a request consumed and on response bytes the peer accepts (slow downloads finish, silent peers close). */
        idleTimeoutMs?: number;
        /** Default 8192. */
        maxConns?: number;
        /** Default true: gzip for accepting clients, skipping image/video/audio/archive/woff; from 8 KiB on the io pool (reactor when the pool is busy);
         *  replies stay in request order. */
        compress?: boolean;
        /** Default false. */
        metrics?: boolean;
        /** listen(2) backlog; integer 1..65535, default 1024; the kernel caps it at somaxconn (macOS 128). */
        backlog?: number;
        /** Validated (1..64) and echoed for config parity with HTTPServer; App is single-reactor, so it sizes nothing. Default 1. */
        workers?: number;
    }
    /** App#static options. */
    interface StaticMountOptions {
        /** Default 32 MiB (413). */
        maxFileSize?: number;
        /** Allowed extensions or media types (else 403). */
        allow?: string[];
    }
    /** App#upload options. */
    interface UploadOptions {
        dir?: import("dyna:file").Path;
        /** Default 16 MiB (413). */
        maxFileSize?: number;
        allow?: string[];
    }
    /** What App#ws `upgrade` sees before the 101. */
    interface WsUpgradeRequest {
        origin: string | null;
        host: string | null;
        cookie: string | null;
        protocol: string | null;
    }
    /** App#ws handlers. */
    interface WsHandlers {
        /** Runs BEFORE the 101; a falsy return or throw answers 403 — check `origin` when cookies authenticate. */
        upgrade?: (req: WsUpgradeRequest) => unknown;
        open?: (socket: WsConn) => void;
        message?: (socket: WsConn, data: string | Uint8Array, isBinary: boolean) => void;
        close?: (socket: WsConn, code: number, reason: string) => void;
    }
    /** A dynamic-route handler. Returns string, bytes, the strict {status?, body?, contentType?, headers?} envelope (values string | string[];
     *  server-owned names are a 500) or any JSON value; thenables are awaited; a throw is a 500. */
    type AppHandler = (req: AppRequest) => unknown;

    /** Routed server: JS handlers on the event-loop thread via the shared reactor; binds at start(). Date header as HTTPServer, unless a handler sets
     *  its own Date (any case), sent instead, once. */
    class App implements DynResource {
        constructor(opts?: AppOptions);
        /** Strict JSON-RPC 2.0 endpoint (typed route: bypasses use()); a handler may return a ByteSource, ReadableStream or { stream, contentType?,
         *  status?, headers? } to reply chunked outside the envelope (a locked stream is a 500). */
        rpc(path: string, methods: Record<string, (...args: unknown[]) => unknown>): this;
        /** Document root at a prefix (exact/dynamic routes always win over it); `..` 403, dotfiles 404, no percent-decoding; O_NOFOLLOW walk + realpath
         *  check: symlinks leaving the root 403, dangling/looping 404; a renamed or replaced root is reopened by path. */
        static(prefix: string, root: import("dyna:file").Path, opts?: StaticMountOptions): this;
        /** Proxies a URL prefix to a host/port; exact and dynamic routes win over the mount. A port outside integer 1..65535 is a RangeError. A host with a NUL byte is a TypeError. */
        proxy(prefix: string, opts: { host?: string; port?: number }): this;
        /** Upload: a non-matching declared Content-Type is 415, over maxFileSize 413, refusals sent with Connection: close while draining (<= 64 MiB or 5 s).
         *  The client gets `{ok: true, id}` (id = saved basename, never the server path), or the handler's returned object as JSON. */
        upload(path: string, opts: UploadOptions, handler: (savedPath: string, meta: { size: number; contentType: string }) => object | void): this;
        /** WebSocket endpoint. */
        ws(path: string, handlers: WsHandlers): this;
        /** Server-sent events endpoint; open and close receive the stream. */
        sse(path: string, handlers: { open?: (stream: SseConn) => void; close?: (stream: SseConn) => void }): this;
        /** Pattern segments: literal, `:param` (one decoded segment) or a trailing `*rest`; first registered wins; a method mismatch is 405. */
        get(pattern: string, handler: AppHandler): this;
        /** `get` for POST. */
        post(pattern: string, handler: AppHandler): this;
        /** `get` for PUT. */
        put(pattern: string, handler: AppHandler): this;
        /** `get` for PATCH. */
        patch(pattern: string, handler: AppHandler): this;
        /** `get` for DELETE (the method name cannot be a keyword). */
        del(pattern: string, handler: AppHandler): this;
        /** Appends SYNC middleware run before matched dynamic handlers; returning { response } short-circuits; typed routes (rpc/static/ws/...) bypass it. */
        use(fn: (req: AppRequest) => { response?: unknown } | void): this;
        /** Binds and starts serving; holds the event loop and is a GC root (alive when its handle is dropped) from here until close(), as in node. */
        start(): void;
        /** The bound port (the real one when constructed with port 0). */
        get port(): number;
        /** The ctor's workers option (default 1); echoed only. */
        get workers(): number;
        /** The effective listen(2) backlog: the ctor option, or 1024. */
        get backlog(): number;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** Server-side WebSocket connection, handed to App.ws handlers. */
    interface WsConn {
        send(data: BytesInput): void;
        close(): void;
        /** Open: bytes queued on the socket, including framing and the handshake response (as Node ws bufferSize); a send passing 4 MB closes the connection.
         *  Closed: starts at 0; each later send adds its data's byte length, never sent (WHATWG WebSocket send()). */
        readonly bufferedAmount: number;
    }

    /** Server-side SSE stream, handed to the App.sse open handler. */
    interface SseConn {
        send(data: string): void;
        close(): void;
        /** As WsConn.bufferedAmount (SSE has no standard): open, bytes queued on the socket with event framing, past 4 MB closes;
         *  closed, starts at 0 and each later send adds its data's byte length, never sent. */
        readonly bufferedAmount: number;
    }

    /** The request context handed to dynamic-route handlers and `app.use` middleware. */
    interface AppRequest {
        /** The method as sent; matching is exact and case-sensitive (HEAD is not aliased to GET). */
        method: string;
        /** The raw request path (percent-encoding as received), query stripped. */
        path: string;
        /** `:param` and `*rest` captures, percent-decoded; {} when the pattern has none. */
        params: Record<string, string>;
        /** The query string, percent-decoded (`+` is a space); a bare key is "", a repeated key keeps the LAST value. */
        query: Record<string, string>;
        /** Headers with lower-cased names; list fields join with ", ", Cookie with "; "; any other duplicate is a 400 before dispatch. */
        headers: Record<string, string>;
        /** The raw body as a string; the whole request is bounded at 1 MiB (body 413, headers 431, target 414). */
        body: string;
    }

    /** WsClient handlers. */
    interface WsClientHandlers {
        open?: (ws: WsClient) => void;
        message?: (ws: WsClient, data: string | Uint8Array, isBinary: boolean) => void;
        close?: (ws: WsClient, code: number, reason: string) => void;
    }

    /** A WebSocket client. */
    class WsClient implements DynResource {
        /** Connects to the URL and dispatches open/message/close to the handlers. */
        constructor(url: string, handlers: WsClientHandlers);
        /** Text frame for a string, binary for bytes; dropped when closed. Frames sent in an open/message handler leave in one write when it returns
         *  (timer/promise sends go at once); close() still sends earlier frames first. */
        send(data: BytesInput): void;
        /** Performs polite teardown: a close frame first, then the connection. */
        close(): void;
        /** Performs polite teardown: a close frame first, then the connection. */
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** RFC 6265 in-memory per-jar store (not thread-shared) for useCookies, fetch's and Fetcher's `cookieJar`. Host-only unless Domain domain-matches
     *  (single-label ignored, no public-suffix list); default path = request dir; Secure only over https; __Secure-/__Host- enforced (6265bis 4.1.3). */
    class CookieJar implements DynResource {
        /** maxCookies 1..1000000, default 3000 (RFC 6265 6.1's minimum); when full the oldest-created cookie goes. */
        constructor(opts?: { maxCookies?: number });
        /** Applies a Set-Cookie line as if `url` sent it: Max-Age beats Expires, Max-Age <= 0 deletes, 4096+ name+value bytes ignored; a non-http(s)
         *  url, a NUL in it, or a CTL other than HTAB in the line (6265bis 5.6 step 1) stores nothing ("ignored"). */
        setCookie(url: string, setCookie: string): "stored" | "deleted" | "ignored";
        /** The Cookie header value for a request to `url` ("" when none or the url holds a NUL): longer paths first, then older cookies (RFC 6265 5.4). */
        cookieHeader(url: string): string;
        /** Stores every Set-Cookie line of a response headers object (HTTPResponse.headers joins them with "\n"); returns how many were stored (0 for a url holding a NUL).
         * Throws what a getter or Proxy trap of `headers` throws, and on out of memory; lines stored before the throw stay stored. */
        storeResponse(url: string, headers: Record<string, string>): number;
        clear(): void;
        /** Live cookies (expired ones are purged first). */
        readonly size: number;
        /** Throws TypeError when called from a getter, toString or hook inside one of this object's methods. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** WHATWG fetch subset (no credentials/integrity), redirects per RequestInit.redirect; on the reactor, no io-pool thread (DNS only); HTTPClient's pool
     *  (idle probed, never keeps the process alive) and retry rule, also when the kernel holds every byte unacked; a dropping host: fresh conns 60 s. */
    function fetch(input: string | Request, init?: RequestInit): Promise<Response>;
    /** The web-platform classes, the same objects as the globals. */
    const Request: RequestConstructor;
    const Response: ResponseConstructor;
    const Headers: HeadersConstructor;
    const AbortController: AbortControllerConstructor;
    const AbortSignal: AbortSignalConstructor;
    const FormData: FormDataConstructor;
}
