/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:dns
/** dyna:dns — a UDP DNS client (resolver) and server. Answers are untrusted: every decoder bounds what a peer can make it allocate.
 *  Split out of dyna:net as a clean break (B1e). */
declare module "dyna:dns" {
    /** One answer record (name, type, ttl always set); payload by type: A/AAAA address, CNAME/NS/PTR target, MX priority + exchange, TXT chunks. */
    interface DNSRecord {
        readonly name: string;
        readonly type: number;
        readonly ttl: number;
        readonly address?: string;
        readonly target?: string;
        readonly priority?: number;
        readonly exchange?: string;
        readonly chunks?: string[];
    }
    interface DNSResolverOptions {
        /** IPv4 literal; a NUL is a TypeError, as is any option of the wrong type; a number past 2^53 or with a fraction is a RangeError. */
        server?: string;
        port?: number;
        /** Must fit uint32 (else RangeError). */
        timeoutMs?: number;
        /** Answer-cache cap in seconds (1..86400, larger is capped; absent or 0 disables; negative is a RangeError): hits return a fresh deep copy; no single-flight. */
        ttl?: number;
    }
    /** Node-style completion: (err, records). */
    type DNSCallback = (err: string | null, records: DNSRecord[] | undefined) => void;
    interface DNSMx {
        priority: number;
        exchange: string;
    }
    /** A UDP DNS client; answers are matched by connected socket, CSPRNG query ID and echoed question.
     *  A GC root while any query is in flight (a dropped handle still settles); collectable once idle. */
    class DNSResolver implements DynResource {
        constructor(opts?: DNSResolverOptions);
        /** Queries a name; `type` is the record type (A is 1). A non-string or NUL name is a TypeError here and in lookup/resolve*. */
        query(name: string, type: number, callback?: DNSCallback): void;
        /** Decoded answers (type default A), following a CNAME chain in the answer up to 8 hops: the final name's records of `type`. With a callback: undefined. */
        lookup(name: string, callback?: DNSCallback): Promise<DNSRecord[]> | undefined;
        lookup(name: string, type: number, callback?: DNSCallback): Promise<DNSRecord[]> | undefined;
        /** Sugar over lookup(name, 5): the chain targets. */
        resolveCname(name: string): Promise<string[]>;
        /** Sugar over lookup(name, 15): {priority, exchange} pairs. */
        resolveMx(name: string): Promise<DNSMx[]>;
        /** Sugar over lookup(name, 16): one chunk array per record. */
        resolveTxt(name: string): Promise<string[][]>;
        /** Sugar over lookup(name, 2): the nameservers. */
        resolveNs(name: string): Promise<string[]>;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** A UDP DNS server with an amplification cap and a per-source token bucket. */
    class DNSServer implements DynResource {
        /** A port outside integer 0..65535 is a RangeError; a host with a NUL byte is a TypeError. */
        constructor(opts?: { port?: number; host?: string });
        /** The handler maps (name, type) to an address string or null (no answer); a started server is a GC root until close(), as in node. */
        start(handler: (name: string, type: number) => string | null): void;
        /** The bound port (resolved when constructed with port 0). */
        readonly port: number;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

}
