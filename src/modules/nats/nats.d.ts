/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:nats
/** dyna:nats — a NATS wire protocol client over TCP/TLS with pub/sub, headers,
 *  queue groups, request/reply, async iteration, and subject wildcard matching. */
declare module "dyna:nats" {
    /** NATS client configuration options. */
    interface NATSClientOptions {
        url?: string;
        host?: string;
        port?: number;
        /** Upgrade to TLS after server INFO (default false, or true for tls:// URLs). */
        tls?: boolean;
        /** CA certificate PEM file path for TLS verification. */
        ca?: string;
        /** Client certificate PEM file path for mTLS. */
        cert?: string;
        /** Client private key PEM file path for mTLS. */
        key?: string;
        /** Skip TLS certificate verification when true (default false). */
        insecure?: boolean;
        /** Optional client name sent in CONNECT. */
        name?: string;
        /** Authentication token sent in CONNECT. */
        token?: string;
        /** Username sent in CONNECT. */
        user?: string;
        /** Password sent in CONNECT. */
        pass?: string;
        /** Advertise NATS/1.0 header support in CONNECT (default true). */
        headers?: boolean;
        /** Advertise 503 No Responders support in CONNECT (default true). */
        noResponders?: boolean;
        /** Receive messages published by this same connection (default true). */
        echo?: boolean;
        /** Connection and handshake timeout in milliseconds (default 10000; 0 disables). */
        connectTimeoutMs?: number;
        /** Maximum payload size in bytes (default 1 MiB, capped by server INFO.max_payload). */
        maxPayload?: number;
    }

    /** Server INFO metadata returned by NATSClient.connect(). */
    interface NATSServerInfo {
        serverId?: string;
        version?: string;
        maxPayload?: number;
        headers?: boolean;
        tlsRequired?: boolean;
    }

    /** Options for publish(). */
    interface NATSPublishOptions {
        reply?: string;
        headers?: Record<string, string | string[]>;
    }

    /** Options for subscribe(). */
    interface NATSSubscribeOptions {
        queue?: string;
        max?: number;
        callback?: (msg: NATSMessage) => void;
        /** Maximum queued unread bytes before pausing recv and signaling slow consumer (default 4 MiB). */
        maxPendingBytes?: number;
    }

    /** Options for request(). */
    interface NATSRequestOptions {
        timeoutMs?: number;
        headers?: Record<string, string | string[]>;
    }

    /** A message delivered from a NATS server via MSG or HMSG. */
    interface NATSMessage {
        subject: string;
        sid: number;
        reply?: string;
        data: Uint8Array;
        headers?: Record<string, string[]>;
        status?: number;
        description?: string;
        respond?(payload?: string | ByteSource, opts?: NATSPublishOptions): void;
    }

    /** Error thrown or rejected by NATS operations. */
    class NATSError extends Error {
        readonly code: string;
        constructor(message?: string, code?: string);
    }

    /** Active NATS subscription supporting both callbacks and async iteration. */
    interface NATSSubscription extends AsyncIterableIterator<NATSMessage> {
        readonly sid: number;
        readonly subject: string;
        readonly queue: string | undefined;
        readonly closed: boolean;
        /** Unsubscribes immediately, or auto-unsubscribes after receiving max total messages. */
        unsubscribe(max?: number): void;
        /** Unsubscribes and flushes pending messages before closing the subscription. */
        drain(): Promise<void>;
    }

    /** A NATS wire protocol client. */
    class NATSClient implements DynResource {
        constructor(url: string, opts?: NATSClientOptions);
        constructor(opts?: NATSClientOptions);
        /** Connects to the NATS server, completes INFO/TLS/CONNECT/PING handshake, and resolves server info. */
        connect(): Promise<NATSServerInfo>;
        /** Publishes a message (PUB or HPUB) to a concrete subject. */
        publish(subject: string, payload?: string | ByteSource, opts?: NATSPublishOptions): void;
        /** Subscribes to a subject pattern with an optional queue group, max count, or callback. */
        subscribe(subject: string, callback: (msg: NATSMessage) => void): NATSSubscription;
        subscribe(subject: string, opts?: NATSSubscribeOptions, callback?: (msg: NATSMessage) => void): NATSSubscription;
        /** Sends a request to subject with a unique _INBOX reply and awaits a single reply message. */
        request(subject: string, payload?: string | ByteSource, opts?: NATSRequestOptions): Promise<NATSMessage>;
        /** Sends PING and resolves when the server replies with PONG. */
        flush(): Promise<void>;
        /** Unsubscribes all subscriptions, flushes in-flight messages, and closes the connection. */
        drain(): Promise<void>;
        /** Registers an "error" or "close" listener; returns this. */
        on(event: "error" | "close", handler: (err?: unknown) => void): this;
        /** Removes an "error" or "close" listener; returns this. */
        off(event: "error" | "close", handler?: (err?: unknown) => void): this;
        readonly connected: boolean;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Returns true if a concrete NATS subject matches a subscription wildcard pattern. */
    function subjectMatch(pattern: string, subject: string): boolean;
    /** Returns true if subject is a valid concrete NATS subject (no wildcards or whitespace). */
    function isValidSubject(subject: string): boolean;
    /** Returns true if pattern is a valid NATS subscription pattern (* whole token, > final token). */
    function isValidPattern(pattern: string): boolean;
}
