/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:imap
/** dyna:imap — IMAP4rev2 client (RFC 9051), rev1 fallback: STARTTLS/implicit TLS, SASL, pipelining, LITERAL+, CONDSTORE, QRESYNC, IDLE, ESEARCH, MOVE, UIDPLUS, streamed download.
 *  Parse, command build and SASL run on the pool (--io-threads 0: inline, top of the callback stack); objects, mailbox names and TLS records on the JS thread. */
declare module "dyna:imap" {
    /** ImapClient options; unknown keys throw TypeError; strings with NUL, CR or LF throw TypeError. */
    interface ImapOptions {
        host: string;
        /** Default 143, or 993 with tls "implicit". */
        port?: number;
        /** Default "starttls" (required: IMAP_TLS when not offered, PREAUTH in cleartext or bytes after OK); "none" never upgrades. */
        tls?: "starttls" | "implicit" | "none";
        /** CA PEM file pinned for TLS; default the system trust store with hostname checking. */
        ca?: string;
        /** TLS SNI and certificate name; default host. */
        servername?: string;
        /** Login identity; needs pass or token. */
        user?: string;
        pass?: string;
        /** OAuth 2.0 bearer token: OAUTHBEARER (RFC 7628), else XOAUTH2. */
        token?: string;
        authzid?: string;
        /** Default all; preference SCRAM-SHA-256, -512, -1, PLAIN, then the LOGIN command unless LOGINDISABLED; [] throws RangeError. */
        mechanisms?: ("SCRAM-SHA-256" | "SCRAM-SHA-512" | "SCRAM-SHA-1" | "PLAIN" | "LOGIN" | "OAUTHBEARER" | "XOAUTH2")[];
        /** Allow any authentication (SCRAM included: STARTTLS strip, offline guessing) without TLS; default false (IMAP_AUTH, nothing sent). */
        insecureAuth?: boolean;
        /** ENABLE after login when offered (IMAP4rev2 too when both revisions are); default ["CONDSTORE", "UTF8=ACCEPT"];
         *  QRESYNC (opt-in) implies CONDSTORE and turns EXPUNGE into VANISHED (vanished events; expunge() then resolves UIDs). */
        enable?: ("CONDSTORE" | "QRESYNC" | "UTF8=ACCEPT")[];
        /** IDLE re-issue period in ms, 1000..1740000 (under the 29-minute server timeout, RFC 2177); default 1680000. */
        idleRefreshMs?: number;
        /** Sent with ID (RFC 2971) when offered: at most 30 fields, keys 1..30 octets, values at most 1024, no NUL/CR/LF (RangeError). */
        clientId?: Record<string, string>;
        /** Connect, greeting, STARTTLS, AUTH and ENABLE deadline in ms, 1..3600000; default 10000 (IMAP_TIMEOUT). */
        connectTimeoutMs?: number;
        /** Tagged-completion deadline in ms, 1..3600000; default 120000; any inbound data resets it (IMAP_TIMEOUT). */
        commandTimeoutMs?: number;
        /** SCRAM iteration cap, 4096..mailk max; default the max (IMAP_AUTH above it). */
        scramMaxIterations?: number;
        /** Parser caps; defaults line 65536 without CRLF (1024..16 MiB), literal 64 MiB (0..4 GiB), response 128 MiB, depth 64 (1..1024), items 1e6. */
        limits?: { lineBytes?: number; literalBytes?: number; responseBytes?: number; depth?: number; items?: number };
        /** Meta config turning off costly features (full spec by default); nulInLiterals (default false) accepts NUL in {n} literals. */
        dyna?: { pipelining?: boolean; condstore?: boolean; literalPlus?: boolean; binary?: boolean; nulInLiterals?: boolean };
    }
    interface ImapMailbox {
        /** Decoded name (canonical mUTF-7 or UTF-8, else the raw wire name); "INBOX" is case-normalised. */
        name: string;
        delimiter: string | null;
        /** Attributes as sent, e.g. "\\HasNoChildren", "\\Noselect". */
        flags: string[];
        specialUse: "\\All" | "\\Archive" | "\\Drafts" | "\\Flagged" | "\\Junk" | "\\Sent" | "\\Trash" | null;
        oldName?: string;
        childInfo?: string[];
        /** From LIST-STATUS, or a STATUS reply in the same LIST. */
        status?: ImapStatus;
    }
    interface ImapStatus {
        messages?: number;
        unseen?: number;
        uidNext?: number;
        uidValidity?: number;
        deleted?: number;
        size?: bigint;
        highestModseq?: bigint;
    }
    interface ImapSelected {
        name: string;
        readOnly: boolean;
        exists: number;
        uidValidity: number;
        uidNext: number;
        flags: string[];
        permanentFlags: string[];
        /** null with NOMODSEQ or without CONDSTORE. */
        highestModseq: bigint | null;
        /** select with qresync only: UIDs from VANISHED (EARLIER), ascending as sent, at most limits.items (else IMAP_PROTOCOL). */
        vanished?: Uint32Array;
    }
    interface ImapAddress {
        name: string | null;
        mailbox: string | null;
        host: string | null;
        /** "mailbox@host"; null for a group marker. */
        address: string | null;
    }
    interface ImapEnvelope {
        date: string | null;
        subject: string | null;
        from: ImapAddress[];
        sender: ImapAddress[];
        replyTo: ImapAddress[];
        to: ImapAddress[];
        cc: ImapAddress[];
        bcc: ImapAddress[];
        inReplyTo: string | null;
        messageId: string | null;
    }
    interface ImapBodyPart {
        /** "1", "1.2"; "" for the top part; multipart parts have encoding "" and size 0. */
        part: string;
        /** Lowercase, e.g. "text", "multipart". */
        type: string;
        subtype: string;
        /** Keys lowercased. */
        params: MimeParams;
        id: string | null;
        description: string | null;
        encoding: string;
        size: number;
        lines?: number;
        md5?: string | null;
        disposition?: { type: string; params: MimeParams } | null;
        language?: string[] | null;
        location?: string | null;
        /** message/rfc822 only. */
        envelope?: ImapEnvelope;
        childNodes?: ImapBodyPart[];
    }
    interface ImapMessage {
        seq: number;
        uid?: number;
        flags?: string[];
        /** INTERNALDATE in epoch ms. */
        internalDate?: number;
        size?: number;
        modseq?: bigint;
        envelope?: ImapEnvelope;
        bodyStructure?: ImapBodyPart;
        /** Keyed by section spec, plus "<origin>" for a partial: "", "HEADER", "1.2", "1<100>"; bytes copied; NIL is null;
         *  RFC822* map to "", "HEADER", "TEXT". */
        sections?: Record<string, Uint8Array | null>;
        binarySize?: Record<string, number>;
        /** Unknown attributes (e.g. X-GM-LABELS) as parsed values. */
        extra?: Record<string, ImapValue>;
    }
    /** A generic parsed value: text, number (BigInt past 2^53), NIL null, literal8 bytes or a list. */
    type ImapValue = string | number | bigint | null | Uint8Array | ImapValue[];
    /** Numbers 1..2^32-1 (sorted, deduplicated), an RFC 9051 sequence-set string such as "1:5,9:*", or "$" alone:
     *  the result saved by search({save: true}) (RFC 5182; a server without SEARCHRES refuses it). */
    type ImapSeq = number | string | Uint32Array | number[];
    interface ImapFetchQuery {
        uid?: boolean;
        flags?: boolean;
        envelope?: boolean;
        bodyStructure?: boolean;
        internalDate?: boolean;
        size?: boolean;
        /** At most 64; BODY.PEEK[section]<origin.count> (peek default true), BINARY with binary: true;
         *  origin 0..4294967295, count 1..2^53-1 (RangeError); one spec and origin with another count or binary shares its key (TypeError). */
        sections?: (string | { section: string; partial?: [number, number]; peek?: boolean; binary?: boolean })[];
        /** CONDSTORE CHANGEDSINCE (else IMAP_LOCAL); adds MODSEQ. */
        changedSince?: bigint | number;
        /** QRESYNC VANISHED modifier: needs uid and changedSince (TypeError) and QRESYNC enabled (IMAP_LOCAL);
         *  expunged UIDs arrive as onEvent { type: "vanished", earlier: true }. */
        vanished?: boolean;
    }
    /** One criterion per object; nesting at most 32 deep; non-ASCII strings send CHARSET UTF-8 unless UTF8=ACCEPT is enabled. */
    type ImapSearch =
        | { all: true }
        | { seq: ImapSeq } | { uid: ImapSeq }
        | { flag: string; not?: boolean }
        | { header: string; value: string } | { from: string } | { to: string } | { cc: string } | { subject: string } | { body: string } | { text: string }
        | { since: Date } | { before: Date } | { on: Date } | { sentSince: Date } | { sentBefore: Date }
        | { larger: number } | { smaller: number }
        /** CONDSTORE (IMAP_LOCAL without it, at any nesting depth). */
        | { modseq: bigint | number }
        | { and: ImapSearch[] } | { or: [ImapSearch, ImapSearch] } | { not: ImapSearch };
    interface ImapSearchResult {
        /** Ascending; UIDs when uid was set. */
        all: Uint32Array;
        min?: number;
        max?: number;
        count: number;
        modseq?: bigint;
    }
    type ImapEvent =
        | { type: "exists"; count: number }
        | { type: "expunge"; seq: number }
        | { type: "vanished"; uids: Uint32Array; earlier: boolean }
        | { type: "fetch"; message: ImapMessage }
        | { type: "alert"; text: string }
        | { type: "bye"; text: string };
    /** RFC 7162 QRESYNC parameters; knownUids and seqMatch take no "*" (TypeError), seqMatch sets ascending (RangeError). */
    interface ImapQresync {
        /** 1..4294967295. */
        uidValidity: number;
        /** 1..2^63-1. */
        modseq: bigint | number;
        knownUids?: ImapSeq;
        seqMatch?: { seqs: ImapSeq; uids: ImapSeq };
    }
    /** One IDLE session: refreshed (DONE, IDLE) every idleRefreshMs; commandTimeoutMs does not apply while idling. */
    interface ImapIdle {
        /** Sends DONE; resolves when IDLE completes or at once if not yet sent. */
        done(): Promise<void>;
        /** Resolves after done() or close(); rejects ImapError on NO/BAD, a server ending IDLE unasked (IMAP_PROTOCOL), dispose or a dropped connection. */
        readonly ended: Promise<void>;
        readonly active: boolean;
    }
    interface ImapError extends Error {
        code: "IMAP_NO" | "IMAP_BAD" | "IMAP_AUTH" | "IMAP_TLS" | "IMAP_PROTOCOL" | "IMAP_CONNECTION" | "IMAP_TIMEOUT" | "IMAP_CLOSED" | "IMAP_LOCAL";
        /** resp-text-code name, e.g. "TRYCREATE", "OVERQUOTA". */
        responseCode?: string;
        text?: string;
    }
    /** One connection; commands queue FIFO and pipeline where RFC 9051 5.5 allows; argument errors throw, server and wire errors reject ImapError.
     *  Capability-dependent forms and IMAP_LOCAL gates use the post-login capabilities: calls made while connecting wait for them. */
    class ImapClient implements AsyncDynResource {
        constructor(options: ImapOptions);
        /** Greeting, STARTTLS, CAPABILITY, AUTHENTICATE or LOGIN, ENABLE, ID; idempotent; commands before it reject IMAP_CLOSED. */
        connect(): Promise<void>;
        /** Upper-cased names; refreshed after STARTTLS and login. */
        readonly capabilities: ReadonlySet<string>;
        readonly selected: ImapSelected | null;
        /** IMAP_LOCAL without NAMESPACE or IMAP4rev2. */
        namespaces(): Promise<{ personal: [string, string | null][]; other: [string, string | null][]; shared: [string, string | null][] }>;
        /** LIST-EXTENDED (SUBSCRIBED, RETURN SPECIAL-USE/STATUS) when offered, else LIST or LSUB; reference "" and pattern "*" by default. */
        list(reference?: string, pattern?: string, opts?: { subscribed?: boolean; status?: (keyof ImapStatus)[]; specialUse?: boolean }): Promise<ImapMailbox[]>;
        /** Default items messages, uidNext, uidValidity, unseen; size needs STATUS=SIZE or IMAP4rev2, highestModseq CONDSTORE
         *  (IMAP_LOCAL; the same for list status with LIST-STATUS). */
        status(mailbox: string, items?: (keyof ImapStatus)[]): Promise<ImapStatus>;
        /** specialUse sends CREATE (USE (...)) (RFC 6154); IMAP_LOCAL without CREATE-SPECIAL-USE. */
        create(mailbox: string, opts?: { specialUse?: "\\All" | "\\Archive" | "\\Drafts" | "\\Flagged" | "\\Junk" | "\\Sent" | "\\Trash" }): Promise<void>;
        delete(mailbox: string): Promise<void>;
        rename(from: string, to: string): Promise<void>;
        subscribe(mailbox: string): Promise<void>;
        unsubscribe(mailbox: string): Promise<void>;
        /** SELECT, or EXAMINE with readOnly; condstore adds (CONDSTORE) when not ENABLEd, IMAP_LOCAL without CONDSTORE or meta.condstore;
         *  qresync (RFC 7162 3.2.5) needs QRESYNC enabled (IMAP_LOCAL); FETCH replies go to onEvent, VANISHED (EARLIER) to vanished. */
        select(mailbox: string, opts?: { readOnly?: boolean; condstore?: boolean; qresync?: ImapQresync }): Promise<ImapSelected>;
        /** IMAP_LOCAL without IMAP4rev2 or UNSELECT. */
        unselect(): Promise<void>;
        /** Yields each message as its response is parsed; return() drops later results, the command still completes. */
        fetch(seq: ImapSeq, query: ImapFetchQuery): AsyncIterableIterator<ImapMessage>;
        /** ESEARCH RETURN (MIN MAX COUNT ALL) when offered, else SEARCH; save needs SEARCHRES and ESEARCH (IMAP_LOCAL). */
        search(query: ImapSearch, opts?: { uid?: boolean; charset?: "UTF-8"; save?: boolean }): Promise<ImapSearchResult>;
        /** STORE [+-]FLAGS[.SILENT]; unchangedSince needs CONDSTORE (IMAP_LOCAL), modified is then the MODIFIED set, else empty. */
        store(seq: ImapSeq, op: "add" | "remove" | "set", flags: string[], opts?: { uid?: boolean; silent?: boolean; unchangedSince?: bigint | number }): Promise<{ modified: Uint32Array }>;
        /** COPYUID result, or null without UIDPLUS; sets of different size are IMAP_PROTOCOL. */
        copy(seq: ImapSeq, to: string, opts?: { uid?: boolean }): Promise<{ uidValidity: number; source: Uint32Array; dest: Uint32Array } | null>;
        /** Without MOVE: COPY, UID STORE +FLAGS.SILENT (\Deleted), UID EXPUNGE as one unit (needs UIDPLUS, else IMAP_LOCAL). */
        move(seq: ImapSeq, to: string, opts?: { uid?: boolean }): Promise<{ uidValidity: number; source: Uint32Array; dest: Uint32Array } | null>;
        /** LITERAL+/- or a synchronizing literal; binary sends literal8 (BINARY); date sent as UTC; APPENDUID or null. */
        append(mailbox: string, message: string | AllowSharedBufferSource, opts?: { flags?: string[]; date?: Date; binary?: boolean }): Promise<{ uidValidity: number; uid: number } | null>;
        /** EXPUNGE, or UID EXPUNGE of uids (UIDPLUS, else IMAP_LOCAL); resolves the expunged sequence numbers,
         *  or with QRESYNC enabled the VANISHED UIDs (at most limits.items, else IMAP_PROTOCOL). */
        expunge(uids?: ImapSeq): Promise<Uint32Array>;
        noop(): Promise<void>;
        /** IDLE (RFC 2177; IMAP_LOCAL without IDLE or IMAP4rev2) once the queue drains; resolves at "+"; events stream to onEvent.
         *  A later command sends DONE, runs, then IDLE resumes; a second call while active returns the same promise. */
        idle(): Promise<ImapIdle>;
        /** BODY.PEEK/BODY/BINARY[section]<off.chunkBytes> per pull (first by seq, then UID FETCH); memory ~3 chunks; chunkBytes 1..min(literalBytes, 64 MiB),
         *  default 1 MiB; IMAP_LOCAL: binary without BINARY/IMAP4rev2, mailbox changed, past octet 2^32-1; IMAP_NO: no data; IMAP_PROTOCOL: bad reply. */
        download(seq: number, section?: string, opts?: { uid?: boolean; binary?: boolean; peek?: boolean; chunkBytes?: number }): ReadableStream<Uint8Array>;
        /** Unsolicited data outside a fetch; a throwing handler is ignored, an uncatchable one closes the client. */
        onEvent: ((e: ImapEvent) => void) | null;
        /** rtt percentiles in us over the last 1024 commands. */
        stats(): { commands: number; bytesIn: number; bytesOut: number; rttP50Us: number; rttP99Us: number };
        /** LOGOUT then close; unsent commands reject IMAP_CLOSED, sent ones complete or reject IMAP_CLOSED; a second call returns the first promise. */
        close(): Promise<void>;
        [Symbol.asyncDispose](): Promise<void>;
        /** Immediate close without LOGOUT; pending work rejects IMAP_CLOSED; close() afterwards resolves; throws TypeError from a getter or hook inside a method. */
        dispose(): void;
        [Symbol.dispose](): void;
        readonly closed: boolean;
    }
    /** Modified UTF-7 (RFC 9051 5.1.3), or UTF-8 unchanged with utf8; NUL or lone surrogates throw TypeError. */
    function encodeMailboxName(name: string, utf8?: boolean): string;
    /** Canonical modified UTF-7 only (or UTF-8 with utf8); anything else throws TypeError. */
    function decodeMailboxName(wire: string, utf8?: boolean): string;
}
