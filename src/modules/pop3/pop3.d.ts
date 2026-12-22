/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:pop3
/** dyna:pop3 — POP3 client (RFC 1939, CAPA 2449, STLS 2595, AUTH 5034, UTF8 6856): STLS/implicit TLS, SASL, APOP opt-in, pipelining.
 *  Response parsing, dot-unstuffing, listings and SASL run on the pool (--io-threads 0: inline); objects and TLS records on the JS thread. */
declare module "dyna:pop3" {
    /** Pop3Client options; unknown keys throw TypeError; strings with NUL, CR, LF or lone surrogates throw TypeError. */
    interface Pop3Options {
        host: string;
        /** Default 110, or 995 with tls "implicit". */
        port?: number;
        /** Default "starttls": STLS required (POP3_TLS when CAPA lacks it or bytes follow +OK); "none" never upgrades. */
        tls?: "starttls" | "implicit" | "none";
        /** CA PEM file pinned for TLS; default the system trust store with hostname checking. */
        ca?: string;
        /** TLS SNI and certificate name; default host. */
        servername?: string;
        /** Required with pass or token (TypeError); USER/APOP need no SP, ASCII unless CAPA "UTF8 USER". */
        user: string;
        pass?: string;
        /** OAuth 2.0 bearer token: OAUTHBEARER (RFC 7628), else XOAUTH2. */
        token?: string;
        authzid?: string;
        /** Default all but APOP; order SCRAM-SHA-256, -512, -1, PLAIN, LOGIN (CAPA SASL), APOP (greeting timestamp), USER/PASS; [] throws RangeError. */
        mechanisms?: ("SCRAM-SHA-256" | "SCRAM-SHA-512" | "SCRAM-SHA-1" | "PLAIN" | "LOGIN" | "OAUTHBEARER" | "XOAUTH2" | "USER" | "APOP")[];
        /** Allow any credentials (SCRAM and APOP included) without TLS; default false (POP3_AUTH, nothing sent). */
        insecureAuth?: boolean;
        /** Connect, greeting, STLS and authentication deadline in ms, 1..3600000; default 10000 (POP3_TIMEOUT). */
        connectTimeoutMs?: number;
        /** Per-response deadline in ms, 1..3600000; default 120000; any inbound data resets it (POP3_TIMEOUT). */
        commandTimeoutMs?: number;
        /** SCRAM iteration cap, 4096..1000000; default 1000000 (POP3_AUTH above it). */
        scramMaxIterations?: number;
        /** lineBytes: status and listing lines without CRLF, 512..16 MiB, default 8192; messageBytes: unstuffed multi-line body, 1024..2^31-1, default 64 MiB (POP3_PROTOCOL). */
        limits?: { lineBytes?: number; messageBytes?: number };
        /** pipelining (default true) when CAPA has PIPELINING; utf8 (default true) sends UTF8 when offered. */
        dyna?: { pipelining?: boolean; utf8?: boolean };
    }
    interface Pop3Error extends Error {
        code: "POP3_ERR" | "POP3_AUTH" | "POP3_TLS" | "POP3_PROTOCOL" | "POP3_CONNECTION" | "POP3_TIMEOUT" | "POP3_CLOSED" | "POP3_LOCAL";
        /** RFC 2449 extended code such as "IN-USE", "LOGIN-DELAY", "SYS/TEMP", "AUTH"; only when CAPA has RESP-CODES (AUTH-RESP-CODE for auth). */
        responseCode?: string;
        /** Server text after +OK or -ERR. */
        text?: string;
    }
    /** One connection; commands queue FIFO and pipeline after login when CAPA has PIPELINING; argument errors throw, server and wire errors reject Pop3Error. */
    class Pop3Client implements AsyncDynResource {
        constructor(options: Pop3Options);
        /** Greeting, CAPA, STLS, CAPA, UTF8, AUTH/APOP/USER+PASS, CAPA; idempotent; commands queue until it resolves, before it they reject POP3_CLOSED. */
        connect(): Promise<void>;
        /** Upper-cased CAPA tags to their arguments; null before CAPA or when the server lacks it; refreshed after STLS and login. */
        readonly capabilities: Readonly<Record<string, readonly string[]>> | null;
        /** Message count and maildrop size in octets. */
        stat(): Promise<{ count: number; size: number }>;
        /** msg 1..2^32-1 (number only: TypeError otherwise, RangeError out of range). */
        list(): Promise<{ msg: number; size: number }[]>;
        list(msg: number): Promise<{ msg: number; size: number }>;
        /** Unique ids are 1..70 printable ASCII octets. */
        uidl(): Promise<{ msg: number; uid: string }[]>;
        uidl(msg: number): Promise<{ msg: number; uid: string }>;
        /** Dot-unstuffed message octets, CRLF line ends kept; over limits.messageBytes is POP3_PROTOCOL. */
        retr(msg: number): Promise<Uint8Array>;
        /** retr as a byte stream (commandTimeoutMs is an idle limit): over 64 KiB unread pauses the socket, later replies wait; cancel/abort discards the rest.
         *  Errors the stream with Pop3Error (messageBytes applies); close() gives an unread stream commandTimeoutMs. */
        retrStream(msg: number, options?: { signal?: AbortSignal }): ReadableStream<Uint8Array>;
        /** Header, blank line and the first lines (0..2^32-1) of the body. */
        top(msg: number, lines: number): Promise<Uint8Array>;
        /** RFC 6856 LANG: the server's languages; with a range ("*" or an RFC 4647 basic range, else RangeError) sets the language of response text. */
        lang(): Promise<{ tag: string; description: string }[]>;
        lang(range: string): Promise<{ tag: string; text: string }>;
        /** Marks for deletion; applied only when close() gets +OK to QUIT. */
        dele(msg: number): Promise<void>;
        noop(): Promise<void>;
        /** Unmarks every DELE of this session. */
        rset(): Promise<void>;
        stats(): { commands: number; bytesIn: number; bytesOut: number };
        /** QUIT, commits DELE; rejects POP3_ERR on -ERR, POP3_CONNECTION when the link drops first; unsent commands reject POP3_CLOSED. */
        close(): Promise<void>;
        [Symbol.asyncDispose](): Promise<void>;
        /** Immediate close without QUIT: DELE marks are discarded by the server; pending work rejects POP3_CLOSED. */
        dispose(): void;
        [Symbol.dispose](): void;
        readonly closed: boolean;
    }
}
