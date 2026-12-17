/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:smpp
/** dyna:smpp — SMPP 3.4/5.0 ESME client: bind, windowed submit/query/cancel/replace, deliveries, UDH/SAR, TLS.
 *  Framing, codecs, and reassembly run on the pool. NIST SP 800-63B rates SMS OTPs RESTRICTED. */
declare module "dyna:smpp" {
    interface SmppAddress {
        /** 1..20 printable ASCII (0 only for from); ton 0..255 default 0, npi 0..255 default 1. */
        addr: string;
        ton?: number;
        npi?: number;
    }
    /** Unknown keys or invalid C-Octet strings throw TypeError; over-long values throw RangeError. */
    interface SmppOptions {
        host: string;
        /** Required with tls (providers use different TLS ports); default 2775 with tls false. */
        port?: number;
        /** Default true (no plaintext fallback, SMPP_TLS); { ca } pins CA PEM, servername sets SNI; false = plaintext. */
        tls?: boolean | { ca?: string; servername?: string };
        /** system_id 1..15 and password 0..8 printable ASCII octets; password is required ("" allowed). */
        systemId: string;
        password: string;
        /** system_type 0..12 and address_range 0..40 octets; addrTon, addrNpi 0..255 default 0. */
        systemType?: string;
        addressRange?: string;
        addrTon?: number;
        addrNpi?: number;
        /** Default "transceiver"; "receiver"/"transceiver" require onDeliver; receiver rejects writes with SMPP_STATE. */
        mode?: "transmitter" | "receiver" | "transceiver";
        /** interface_version in the bind: "3.4" (0x34, default) or "5.0" (0x50). */
        version?: "3.4" | "5.0";
        /** In-flight PDU window, 1..65536 (default 10); sequence numbers 1..0x7FFFFFFF never collide in flight. */
        window?: number;
        /** Pending submit/query/cancel/replace commands, 1..1000000; default 10000; one more rejects SMPP_QUEUE. */
        maxQueue?: number;
        /** Connect, TLS and bind deadline in ms, 1..3600000; default 10000 (SMPP_TIMEOUT). */
        connectTimeoutMs?: number;
        /** Per-PDU deadline ms, 1..3600000 (default 30000); expiry rejects SMPP_TIMEOUT with uncertain true. */
        responseTimeoutMs?: number;
        /** Idle ms before an enquire_link, 0 (off)..3600000; default 30000; an unanswered one closes with SMPP_TIMEOUT. */
        enquireLinkMs?: number;
        /** Retry ESME_RTHROTTLED/RMSGQFUL: retries 0..100 (5), baseMs 1..60000 (100), maxMs (5000); then SMPP_THROTTLED. */
        throttle?: { retries?: number; baseMs?: number; maxMs?: number };
        /** "unpacked" (default: 1 septet/octet) or "packed" 7-bit DC 0 (UDH parts carry 3GPP TS 23.040 fill bits). */
        gsm7?: "unpacked" | "packed";
        /** Default alphabet of data_coding 0 in deliveries: "gsm7" (default), "latin1" or "ascii". */
        smscAlphabet?: "gsm7" | "latin1" | "ascii";
        /** pduBytes 1K..1M (64K), segments 1..255 (255), pendingDeliveries 1..65536 (256),
         *  reassemblyMessages 1..65536 (256), reassemblyBytes 1K..2G-1 (4 MiB), reassemblyMs 1s..24h (600s). */
        limits?: { pduBytes?: number; segments?: number; pendingDeliveries?: number; reassemblyMessages?: number; reassemblyBytes?: number; reassemblyMs?: number };
        /** Called on JS thread per delivery/reassembled message; thenable delays resp; throw sends error.status or 8. */
        onDeliver?: (d: SmppDelivery) => void | Promise<void>;
        /** Called once when the session ends; the error is absent for a local close() and for an unbind from the SMSC. */
        onClose?: (error?: SmppError) => void;
    }
    interface SmppReceipt {
        /** Message id of the submit_sm_resp; parsed from "id:...", else the receipted_message_id TLV (0x001E). */
        id: string;
        /** stat: field (DELIVRD, EXPIRED, DELETED, UNDELIVRD, ACCEPTD, UNKNOWN, REJECTD) or the message_state TLV name. */
        stat?: string;
        sub?: number;
        dlvrd?: number;
        submitDate?: string;
        doneDate?: string;
        err?: string;
        /** First 20 octets of the original text as sent by the SMSC. */
        text?: string;
        /** message_state TLV (0x0427) 0..9 when present. */
        state?: number;
        /** network_error_code TLV (0x0423): type 1..3 and 16-bit code. */
        networkError?: { type: number; code: number };
    }
    interface SmppDelivery {
        sequence: number;
        from: SmppAddress;
        to: SmppAddress;
        serviceType: string;
        /** esm_class and data_coding as received; text decoded per data_coding unless binary (data then). */
        esmClass: number;
        dataCoding: number;
        encoding: "gsm7" | "ascii" | "latin1" | "ucs2" | "binary";
        text?: string;
        data?: Uint8Array;
        /** Concatenated UDH/SAR part counts; partial true when reassembly timeout delivered an incomplete message. */
        parts?: number;
        totalParts?: number;
        partial?: boolean;
        /** Present for esm_class MC delivery receipts (bit 2); text and receipt hold the raw and parsed forms. */
        receipt?: SmppReceipt;
        tlvs: { tag: number; value: Uint8Array }[];
    }
    interface SmppSubmit {
        /** "+digits" -> ton 1/npi 1, digits -> ton 0/npi 1, other ASCII (<=20) -> ton 5/npi 0; or { addr, ton, npi }. */
        from: string | SmppAddress;
        to: string | SmppAddress;
        /** Exactly one of text (<=262144 UTF-8 bytes, no lone surrogates) or data (<=262144 bytes, DC 4 by default). */
        text?: string;
        data?: Uint8Array | ArrayBuffer;
        /** Default "auto" (GSM 03.38 else UCS-2); explicit modes reject SMPP_ENCODING on unencodable chars. */
        encoding?: "auto" | "gsm7" | "ucs2" | "latin1" | "ascii";
        /** Default "udh" (153 septets / 134 octets + 6-octet UDH), "sar" (SAR TLVs), or "payload" (<=65535 octets). */
        concat?: "udh" | "sar" | "payload";
        /** service_type 0..5 octets. */
        serviceType?: string;
        priority?: number;
        protocolId?: number;
        /** registered_delivery octet 0..255 (bit 0-1 receipt, bit 2-4 intermediate). */
        registeredDelivery?: number;
        replaceIfPresent?: boolean;
        /** Absolute UTC Date or epoch ms, 2000-01-01..2099-12-31, one-second resolution. */
        scheduleAt?: Date | number;
        /** Relative validity in ms, 1000..2678400000 (31 days); mutually exclusive with expiresAt (Date or epoch ms). */
        validityMs?: number;
        expiresAt?: Date | number;
        mode?: "default" | "datagram" | "forward" | "storeForward";
        /** Overrides data_coding 0..255; udhi true marks data with its own UDH (<=140 octets, no splitting). */
        dataCoding?: number;
        udhi?: boolean;
        /** Up to 32 TLVs (<=1024 octets each); message_payload and SAR tags are client-managed (RangeError). */
        tlvs?: { tag: number; value: Uint8Array | ArrayBuffer | string }[];
    }
    interface SmppSubmitResult {
        /** message_id of the first segment. */
        messageId: string;
        messageIds: string[];
        segments: number;
        encoding: "gsm7" | "ascii" | "latin1" | "ucs2" | "binary";
        /** Per segment: sequence number, message id and the congestion_state TLV (0..100) when sent. */
        parts: { sequence: number; messageId?: string; congestion?: number; code?: string; status?: number }[];
    }
    interface SmppError extends Error {
        code: "SMPP_ERR" | "SMPP_BIND" | "SMPP_TLS" | "SMPP_PROTOCOL" | "SMPP_CONNECTION" | "SMPP_TIMEOUT" | "SMPP_CLOSED" | "SMPP_THROTTLED" | "SMPP_QUEUE" | "SMPP_ENCODING" | "SMPP_STATE" | "SMPP_LOCAL";
        /** command_status of a refusal (SMPP_ERR, SMPP_BIND, SMPP_THROTTLED) and its ESME_* name when known. */
        status?: number;
        statusName?: string;
        /** true when a timeout or a lost connection leaves it unknown whether the SMSC accepted the PDU. */
        uncertain?: boolean;
        /** submit only: the per-segment outcome; a multipart message can be partly accepted. */
        parts?: SmppSubmitResult["parts"];
    }
    /** Argument errors throw; SMSC/wire failures reject SmppError; commands queue FIFO after connect(). */
    class SmppClient implements DynResource {
        constructor(options: SmppOptions);
        /** TCP, TLS (default), bind; idempotent; failure rejects SMPP_BIND/TLS/CONNECTION/TIMEOUT and closes. */
        connect(): Promise<{ systemId: string; version: "3.4" | "5.0" }>;
        /** submit_sm; splits up to limits.segments (else SMPP_ENCODING); retries throttle; rejects if any segment fails. */
        submit(message: SmppSubmit): Promise<SmppSubmitResult>;
        /** submit_multi to 1..255 addresses or { dl } lists; single segment only; unsuccess lists refused targets. */
        submitMulti(message: Omit<SmppSubmit, "to" | "concat"> & { to: (string | SmppAddress | { dl: string })[] }): Promise<{ messageId: string; unsuccess: (SmppAddress & { status: number })[] }>;
        /** query_sm: state 0..9 (stateName for known) and error code of a message id (1..64 octets). */
        query(messageId: string, from: string | SmppAddress): Promise<{ messageId: string; finalDate: string | null; state: number; stateName?: string; errorCode: number }>;
        /** cancel_sm by messageId (+from) or by from, to and serviceType. */
        cancel(o: { messageId?: string; serviceType?: string; from: string | SmppAddress; to?: string | SmppAddress }): Promise<void>;
        /** replace_sm: <=1024 UTF-8 octets fitting one 160-septet GSM 03.38 segment (else SMPP_ENCODING). */
        replace(o: { messageId: string; from: string | SmppAddress; text: string; scheduleAt?: Date | number; validityMs?: number; expiresAt?: Date | number; registeredDelivery?: number; defaultMsgId?: number }): Promise<void>;
        /** enquire_link round trip; works in every bound mode. */
        enquire(): Promise<void>;
        stats(): { submitted: number; responses: number; delivered: number; receipts: number; throttled: number; timeouts: number; unmatched: number; alerts: number; inFlight: number; pending: number; bytesIn: number; bytesOut: number; congestion: number | null; reassemblyEvicted: number; reassemblyDuplicates: number; reassemblyExpired: number };
        /** Rejects queued commands (SMPP_CLOSED), drains in-flight, sends unbind (<=2x responseTimeoutMs), closes. */
        close(): Promise<void>;
        [Symbol.asyncDispose](): Promise<void>;
        /** Immediate close without unbind; pending work rejects SMPP_CLOSED. */
        dispose(): void;
        [Symbol.dispose](): void;
        readonly closed: boolean;
        readonly state: "idle" | "connecting" | "binding" | "bound" | "unbinding" | "closed";
    }
}
