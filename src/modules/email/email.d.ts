/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:email
/** dyna:email — RFC 5322 / 6532 (SMTPUTF8), MIME (RFC 2045-2049, 2047, 2231) and RFC 8601 Authentication-Results.
 *  Pure CPU (no I/O); message parsing, composition, and quoted-printable codecs run off-thread on the global worker pool and return Promises. Option bags are strict; untrusted inputs are capped and refused. */
declare module "dyna:email" {
    interface EmailAddress {
        name?: string;
        /** Normalized "local@domain" (UTF-8 allowed under SMTPUTF8); no CR, LF or NUL. */
        address: string;
        readonly local?: string;
        readonly domain?: string;
        /** True when `name` itself looks like an email address (display-name spoofing indicator). */
        readonly nameLooksLikeAddress?: boolean;
    }

    interface EmailHeader {
        name: string;
        /** Unfolded header value (CRLF+WSP collapsed to a single space). */
        value: string;
    }

    type TransferEncoding = "7bit" | "8bit" | "binary" | "quoted-printable" | "base64";

    type EmailAnomalyCode =
        | "DUPLICATE_SINGLETON_HEADER"
        | "BARE_CR_OR_LF"
        | "NON_ASCII_HEADER_WITHOUT_RFC2047"
        | "UNSAFE_FILENAME"
        | "UNTERMINATED_MULTIPART"
        | "UNKNOWN_CHARSET"
        | "INVALID_TRANSFER_ENCODING"
        | "EXTERNAL_BODY_IGNORED"
        | "MALFORMED_HEADER";

    interface EmailAnomaly {
        code: EmailAnomalyCode;
        header?: string;
        partPath?: string;
        message: string;
    }

    interface EmailPart {
        /** Dotted MIME part path ("1", "1.2", ...), matching dyna:imap BODYSTRUCTURE addressing. */
        partPath: string;
        contentType: string;
        params: MimeParams;
        disposition: "inline" | "attachment" | null;
        dispositionParams: MimeParams;
        /** Raw RFC 2231 / Content-Type filename as declared by the sender (UNTRUSTED: may contain "..", "/" or bidi chars). */
        rawFilename: string | null;
        /** Sanitized basename safe for display/storage: strips path separators, leading dots, controls and Bidi_Control; null if empty. */
        safeFilename: string | null;
        contentId: string | null;
        encoding: TransferEncoding | string;
        headers: EmailHeader[];
        body: Uint8Array;
        text: string | null;
        children: EmailPart[];
    }

    interface EmailAttachment {
        partPath: string;
        rawFilename: string | null;
        safeFilename: string | null;
        contentType: string;
        disposition: "inline" | "attachment";
        contentId: string | null;
        size: number;
        content: Uint8Array;
    }

    interface ParsedEmail {
        headers: EmailHeader[];
        /** Lowercased header name -> values in wire order (preserves repeated headers such as Received). */
        headerMap: Record<string, string[]>;
        /** Byte offset in the input where the top-level header block ends (for DKIM/raw-header inspection). */
        headerEndOffset: number;
        /** The Message-ID as written, with its angle brackets. */
        messageId: string | null;
        date: number | null;
        subject: string;
        from: EmailAddress[];
        sender: EmailAddress | null;
        replyTo: EmailAddress[];
        to: EmailAddress[];
        cc: EmailAddress[];
        inReplyTo: string[];
        references: string[];
        text: string | null;
        html: string | null;
        attachments: EmailAttachment[];
        root: EmailPart;
        /** Non-fatal structural or security anomalies detected during lenient parsing (empty when clean). */
        anomalies: EmailAnomaly[];
    }

    /** dyna meta caps for untrusted messages; unknown keys throw TypeError, out-of-range values RangeError. */
    interface EmailParseMetaOptions {
        /** Max raw message size in bytes, 1024..2^30; default 64 MiB. */
        maxMessageBytes?: number;
        /** Max total decoded bytes across all leaf parts, 1024..2^30; default 128 MiB. */
        maxDecodedBytes?: number;
        /** Max MIME nesting depth, 1..64; default 16. */
        maxDepth?: number;
        /** Max total MIME parts, 1..65536; default 1024. */
        maxParts?: number;
        /** Max headers per MIME entity, 1..65536; default 1024. */
        maxHeaders?: number;
        /** Max RFC 2047 encoded-word decodes per message, 1..65536; default 4096. */
        maxEncodedWords?: number;
    }

    interface EmailParseOptions {
        /** Decode leaf part bodies (default true); false parses MIME structure and headers only. */
        decodeBodies?: boolean;
        /** Refuse any EmailAnomaly as EmailError instead of recording it (default false). */
        strict?: boolean;
        dyna?: EmailParseMetaOptions;
    }

    interface EmailStreamPart {
        partPath: string;
        contentType: string;
        params: MimeParams;
        disposition: "inline" | "attachment" | null;
        rawFilename: string | null;
        safeFilename: string | null;
        contentId: string | null;
        encoding: TransferEncoding | string;
        headers: EmailHeader[];
        /** Decoded body stream; unread bytes are auto-drained when advancing the iterator. */
        readonly body: ReadableStream<Uint8Array>;
        bytes(): Promise<Uint8Array>;
        text(): Promise<string>;
        drain(): Promise<void>;
    }

    interface EmailComposeAttachment {
        /** Basename only; "/" "\" NUL or control chars throw TypeError. */
        filename: string;
        content: ByteSource | string;
        contentType?: string;
        disposition?: "attachment" | "inline";
        contentId?: string;
        encoding?: TransferEncoding;
    }

    /** Outgoing message headers/body. `bcc` is intentionally omitted here to prevent header leakage; use composeEnvelope(). */
    interface EmailComposeInput {
        from: EmailAddress | string;
        to?: EmailAddress | string | (EmailAddress | string)[];
        cc?: EmailAddress | string | (EmailAddress | string)[];
        replyTo?: EmailAddress | string | (EmailAddress | string)[];
        subject?: string;
        messageId?: string;
        date?: Date | number;
        inReplyTo?: string;
        references?: string | string[];
        /** Extra top-level headers; Bcc, MIME-Version, Content-Type, Content-Transfer-Encoding and CR/LF/NUL throw TypeError. */
        headers?: HeaderMap | [string, string][];
        text?: string;
        html?: string;
        attachments?: EmailComposeAttachment[];
    }

    interface EmailEnvelopeInput extends EmailComposeInput {
        /** Envelope-only recipients; NEVER written into RFC 5322 headers. */
        bcc?: EmailAddress | string | (EmailAddress | string)[];
        /** Override SMTP MAIL FROM reverse-path ("" for null bounce sender); default `from`'s address. */
        envelopeFrom?: string;
    }

    interface EmailBuildOptions {
        /** Emit UTF-8 headers directly (RFC 6532 SMTPUTF8) instead of RFC 2047 encoding; default false. */
        utf8Headers?: boolean;
        /** Deterministic boundary prefix for tests (1..40 ASCII token chars); default CSPRNG. */
        boundaryPrefix?: string;
        /** Max folded header line length, 64..998; default 78. */
        lineLength?: number;
    }

    /** One parsed RFC 8601 Authentication-Results entry. */
    interface AuthResultEntry {
        method: string;
        result: string;
        reason?: string;
        props: Record<string, string>;
    }

    interface AuthResultsHeader {
        authservId: string;
        version?: number;
        results: AuthResultEntry[];
    }

    class EmailError extends Error {
        readonly code: "EMAIL_SYNTAX" | "EMAIL_LIMIT" | "EMAIL_ENCODING" | "EMAIL_HEADER" | "EMAIL_ANOMALY";
        readonly offset?: number;
    }

    /** Parses a raw RFC 5322 / MIME message on the worker pool. Copies input if SharedArrayBuffer. */
    function parse(raw: AllowSharedBufferSource | string, opts?: EmailParseOptions): Promise<ParsedEmail>;

    /** Parses only the top-level header block (stops at CRLFCRLF / LFLF) on the worker pool. */
    function parseHeaders(raw: AllowSharedBufferSource | string, opts?: { maxHeaderBytes?: number; maxHeaders?: number; strict?: boolean }): Promise<EmailHeader[]>;

    /** Reads the stream (bounded by maxMessageBytes) and yields each leaf MIME part; the message is held in memory while it runs. */
    function parseStream(src: ReadableStream<Uint8Array>, opts?: EmailParseOptions): AsyncIterableIterator<EmailStreamPart>;

    /** Builds a CRLF-terminated RFC 5322 + MIME message on the worker pool (ready for dyna:dkim.sign()). */
    function compose(msg: EmailComposeInput, opts?: EmailBuildOptions): Promise<Uint8Array>;

    /** Builds both the SMTP envelope (`from`, deduplicated `to` including `bcc`) and the wire message (`data` without `Bcc:`) on the worker pool,
     *  directly consumable by dyna:smtp SmtpClient.send(). */
    function composeEnvelope(msg: EmailEnvelopeInput, opts?: EmailBuildOptions): Promise<{ from: string; to: string[]; data: Uint8Array }>;

    /** Computes reply headers (`subject`, `inReplyTo`, `references`, `to`, `cc`) from an incoming ParsedEmail. */
    function replyHeaders(
        original: ParsedEmail,
        opts?: { replyAll?: boolean; selfAddresses?: readonly string[] },
    ): { subject: string; inReplyTo: string | undefined; references: string[]; to: EmailAddress[]; cc: EmailAddress[] };

    /** Parses an RFC 8601 Authentication-Results header (SPF, DKIM, DMARC, ARC). */
    function parseAuthResults(header: string): AuthResultsHeader;

    function parseAddressList(header: string): EmailAddress[];
    function formatAddress(addr: EmailAddress | string, opts?: { utf8?: boolean }): string;
    function formatAddressList(addrs: (EmailAddress | string)[], opts?: { utf8?: boolean }): string;

    function decodeWord(header: string): string;
    function encodeWord(text: string, opts?: { encoding?: "Q" | "B" }): string;

    function quotedPrintableEncode(data: ByteSource | string, opts?: { header?: boolean; maxLineLength?: number }): Promise<Uint8Array>;
    function quotedPrintableEncodeInto(data: ByteSource | string, out: WritableBufferSource, opts?: { header?: boolean; maxLineLength?: number }): Promise<number>;
    function quotedPrintableDecode(data: ByteSource | string, opts?: { header?: boolean; maxOutputBytes?: number }): Promise<Uint8Array>;
    function quotedPrintableDecodeInto(data: ByteSource | string, out: WritableBufferSource, opts?: { header?: boolean }): Promise<number>;

    /** A fresh "<random@domain>" Message-ID. */
    function generateMessageId(domain: string): string;
}
