/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:grpc
/** dyna:grpc — a native HTTP/2 gRPC client and server over TCP/Unix sockets with TLS/ALPN "h2",
 *  cleartext h2c, HPACK, gzip/deflate compression, deadlines, metadata, and all four RPC patterns. */
declare module "dyna:grpc" {
    /** gRPC compression encoding. */
    type GrpcEncoding = "identity" | "gzip" | "deflate";

    /** gRPC RPC method kind. */
    type GrpcMethodKind = "unary" | "serverStream" | "clientStream" | "bidiStream";

    /** Optional message serializer/deserializer (e.g. wrapping dyna:protobuf Proto.encode/Proto.decode). */
    interface GrpcCodec<TReq = Uint8Array, TRes = Uint8Array> {
        encode(value: TReq): ByteSource;
        decode(bytes: Uint8Array): TRes;
    }

    /** Frozen gRPC status code map (0..16) with statusName(code) helper. */
    const GrpcStatus: Readonly<{
        OK: 0;
        CANCELLED: 1;
        UNKNOWN: 2;
        INVALID_ARGUMENT: 3;
        DEADLINE_EXCEEDED: 4;
        NOT_FOUND: 5;
        ALREADY_EXISTS: 6;
        PERMISSION_DENIED: 7;
        RESOURCE_EXHAUSTED: 8;
        FAILED_PRECONDITION: 9;
        ABORTED: 10;
        OUT_OF_RANGE: 11;
        UNIMPLEMENTED: 12;
        INTERNAL: 13;
        UNAVAILABLE: 14;
        DATA_LOSS: 15;
        UNAUTHENTICATED: 16;
        statusName(code: number): string;
    }>;

    /** Case-validated gRPC metadata map supporting ASCII values and binary *-bin values. */
    class GrpcMetadata {
        constructor(init?: GrpcMetadata | Record<string, string | ByteSource | (string | ByteSource)[]> | [string, string | ByteSource][]);
        /** Replaces all values for key with value; returns this. */
        set(key: string, value: string | ByteSource): this;
        /** Appends value for key; returns this. */
        add(key: string, value: string | ByteSource): this;
        /** Returns all values for key (strings for ASCII keys, Uint8Arrays for *-bin keys). */
        get(key: string): (string | Uint8Array)[];
        /** Returns the first value for key, or undefined. */
        getFirst(key: string): string | Uint8Array | undefined;
        /** Returns true if key is present. */
        has(key: string): boolean;
        /** Removes all entries for key; returns true if any were removed. */
        delete(key: string): boolean;
        /** Returns unique keys in insertion order. */
        keys(): string[];
        /** Returns all [key, value] entries. */
        entries(): [string, string | Uint8Array][];
        /** Returns a deep copy of this metadata map. */
        clone(): GrpcMetadata;
        readonly size: number;
    }

    /** Error thrown or rejected by gRPC calls with status code, details, and trailing metadata. */
    class GrpcError extends Error {
        readonly code: number;
        readonly statusName: string;
        readonly details: string;
        readonly metadata: GrpcMetadata;
        constructor(code: number, details?: string, metadata?: GrpcMetadata);
    }

    /** Options for new GrpcClient(target, opts). */
    interface GrpcClientOptions {
        /** Enable TLS with ALPN "h2" (auto-enabled for https:// targets). */
        tls?: boolean;
        /** CA certificate PEM file path for TLS verification. */
        ca?: string;
        /** Client certificate PEM file path for mTLS. */
        cert?: string;
        /** Client private key PEM file path for mTLS. */
        key?: string;
        /** Skip TLS certificate verification when true (default false). */
        insecure?: boolean;
        /** Override the HTTP/2 :authority pseudo-header. */
        authority?: string;
        /** Maximum incoming/outgoing message size in bytes (default 4 MiB). */
        maxMessageBytes?: number;
        /** TCP/TLS connect timeout in milliseconds (default 10000). */
        connectTimeoutMs?: number;
        /** Default per-RPC timeout in milliseconds (default 0, disabled). */
        defaultTimeoutMs?: number;
        /** Default outgoing message compression (default "identity"). */
        encoding?: GrpcEncoding;
    }

    /** Per-call options for GrpcClient RPC methods. */
    interface GrpcCallOptions<TReq = Uint8Array, TRes = Uint8Array> {
        metadata?: GrpcMetadata;
        timeoutMs?: number;
        encoding?: GrpcEncoding;
        codec?: GrpcCodec<TReq, TRes>;
    }

    /** Result of a unary or client-streaming RPC. */
    interface GrpcUnaryResponse<TRes = Uint8Array> {
        message: TRes;
        headers: GrpcMetadata;
        trailers: GrpcMetadata;
        status: number;
    }

    /** Readable async stream returned by GrpcClient.serverStream(). */
    class GrpcReadableStream<TRes = Uint8Array> implements AsyncIterableIterator<TRes>, DynResource {
        next(): Promise<IteratorResult<TRes>>;
        return(): Promise<IteratorResult<TRes>>;
        [Symbol.asyncIterator](): this;
        readonly headers: Promise<GrpcMetadata>;
        readonly trailers: Promise<GrpcMetadata>;
        /** True once cancelled, finished, or detached from a closed client. */
        readonly closed: boolean;
        cancel(): void;
        close(): void;
        /** Alias for cancel(); idempotent synchronous teardown. */
        dispose(): void;
        /** Calls cancel() on scope exit (`using`). */
        [Symbol.dispose](): void;
        /** Cancels the stream and resolves once complete (`await using`). */
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Writable call handle returned by GrpcClient.clientStream(). */
    class GrpcWritableCall<TReq = Uint8Array, TRes = Uint8Array> implements DynResource {
        send(message: TReq): Promise<void>;
        end(): Promise<GrpcUnaryResponse<TRes>>;
        /** True once cancelled, finished, or detached from a closed client. */
        readonly closed: boolean;
        cancel(): void;
        close(): void;
        /** Alias for cancel(); idempotent synchronous teardown. */
        dispose(): void;
        /** Calls cancel() on scope exit (`using`). */
        [Symbol.dispose](): void;
        /** Cancels the call and resolves once complete (`await using`). */
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Bidirectional stream returned by GrpcClient.bidiStream(). */
    class GrpcBidiStream<TReq = Uint8Array, TRes = Uint8Array> implements AsyncIterableIterator<TRes>, DynResource {
        next(): Promise<IteratorResult<TRes>>;
        return(): Promise<IteratorResult<TRes>>;
        [Symbol.asyncIterator](): this;
        send(message: TReq): Promise<void>;
        end(): void;
        readonly headers: Promise<GrpcMetadata>;
        readonly trailers: Promise<GrpcMetadata>;
        /** True once cancelled, finished, or detached from a closed client. */
        readonly closed: boolean;
        cancel(): void;
        close(): void;
        /** Alias for cancel(); idempotent synchronous teardown. */
        dispose(): void;
        /** Calls cancel() on scope exit (`using`). */
        [Symbol.dispose](): void;
        /** Cancels the stream and resolves once complete (`await using`). */
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Native HTTP/2 gRPC client supporting unary, server-streaming, client-streaming, and bidi RPCs. */
    class GrpcClient implements DynResource {
        constructor(target: string, opts?: GrpcClientOptions);
        unary<TReq = ByteSource, TRes = Uint8Array>(path: string, request: TReq, opts?: GrpcCallOptions<TReq, TRes>): Promise<GrpcUnaryResponse<TRes>>;
        serverStream<TReq = ByteSource, TRes = Uint8Array>(path: string, request: TReq, opts?: GrpcCallOptions<TReq, TRes>): GrpcReadableStream<TRes>;
        clientStream<TReq = ByteSource, TRes = Uint8Array>(path: string, opts?: GrpcCallOptions<TReq, TRes>): GrpcWritableCall<TReq, TRes>;
        bidiStream<TReq = ByteSource, TRes = Uint8Array>(path: string, opts?: GrpcCallOptions<TReq, TRes>): GrpcBidiStream<TReq, TRes>;
        readonly ready: boolean;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** TLS options for GrpcServer. */
    interface GrpcServerTlsOptions {
        cert: string;
        key: string;
        ca?: string;
        requestCert?: boolean;
    }

    /** Options for new GrpcServer(opts). */
    interface GrpcServerOptions {
        tls?: GrpcServerTlsOptions;
        maxMessageBytes?: number;
        maxConcurrentStreams?: number;
        /** Maximum simultaneous client connections (default 4096). */
        maxConnections?: number;
        /** HTTP/2 preface + initial SETTINGS deadline in milliseconds (default 10000). */
        prefaceTimeoutMs?: number;
        /** Idle connection timeout in milliseconds when 0 active streams (default 60000). */
        idleTimeoutMs?: number;
        encoding?: GrpcEncoding;
    }

    /** Context object passed to GrpcServer RPC handlers. */
    interface GrpcServerContext {
        readonly path: string;
        readonly metadata: GrpcMetadata;
        readonly deadlineMs: number;
        readonly cancelled: boolean;
        sendHeaders(metadata?: GrpcMetadata): void;
        setTrailers(metadata: GrpcMetadata): void;
    }

    /** Server-side stream handle for serverStream, clientStream, and bidiStream handlers. */
    interface GrpcServerStream<TReq = Uint8Array, TRes = ByteSource> extends AsyncIterableIterator<TReq> {
        send(message: TRes): Promise<void>;
    }

    /** Method descriptor entry for GrpcServer.addService(). */
    interface GrpcServiceMethod {
        kind?: GrpcMethodKind;
        handler: (...args: any[]) => any;
        codec?: GrpcCodec<any, any>;
    }

    /** Bound address returned by GrpcServer.listen() and GrpcServer.address. */
    interface GrpcAddress {
        host: string;
        port: number;
    }

    /** Native HTTP/2 gRPC server supporting TLS (ALPN "h2") and cleartext h2c. */
    class GrpcServer implements DynResource {
        constructor(opts?: GrpcServerOptions);
        register(path: string, kind: GrpcMethodKind, handler: (...args: any[]) => any, opts?: { codec?: GrpcCodec<any, any> }): this;
        addService(serviceName: string, methods: Record<string, ((...args: any[]) => any) | GrpcServiceMethod>): this;
        listen(port?: number, host?: string): Promise<GrpcAddress>;
        listen(opts: { host?: string; port?: number; path?: string }): Promise<GrpcAddress>;
        readonly port: number;
        readonly address: GrpcAddress | null;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Decoded gRPC length-prefixed message frame. */
    interface GrpcFrame {
        compressed: boolean;
        payload: Uint8Array;
        bytesConsumed: number;
    }

    /** Encodes payload into a 5-byte gRPC Length-Prefixed Message frame. */
    function encodeFrame(payload: ByteSource, compressed?: boolean): Uint8Array;
    /** Decodes one gRPC Length-Prefixed Message frame, or returns null if incomplete. */
    function decodeFrame(bytes: ByteSource, maxMessageBytes?: number): GrpcFrame | null;
    /** Formats a positive timeout in milliseconds as a grpc-timeout header value. */
    function encodeTimeout(ms: number): string;
    /** Parses a grpc-timeout header value into milliseconds. */
    function decodeTimeout(header: string): number;
}
