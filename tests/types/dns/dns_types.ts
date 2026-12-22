// tests/types/dns: compile-time contract of src/modules/dns/dns.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { DNSResolver, DNSResolverOptions, DNSMx, DNSRecord, DNSCallback } from "dyna:dns";

async function main() {
    const o: DNSResolverOptions = { server: "1.1.1.1", port: 53, timeoutMs: 1000, ttl: 60 };
    const r = new DNSResolver(o);
    const mx: DNSMx[] = await r.resolveMx("example.com");
    mx[0].exchange.toUpperCase();
    const cb: DNSCallback = (err, recs) => { if (!err && recs) recs[0].ttl.toFixed(); };
    r.query("example.com", 1, cb);
    const recs: DNSRecord[] | undefined = await r.lookup("example.com", 28);
    // @ts-expect-error unknown resolver option
    new DNSResolver({ retries: 3 });
    // @ts-expect-error the callback error is a string or null
    r.query("x", 1, (err: Error) => {});
    void recs;
}
void main;
