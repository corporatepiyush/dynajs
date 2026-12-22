// covers: contract dyna:dns.* -- function-level spec for DNSResolver, DNSServer, RR decoding, and loopback UDP
import { describeModule, verify } from "dyna:test";
import { DNSResolver, DNSServer } from "dyna:dns";
import { UDPSocket } from "dyna:net";

const m = describeModule("dyna:dns");

// ============================================================================
// Local Loopback DNS Wire Helpers (127.0.0.1:0, zero external network)
// ============================================================================

function encodeName(name) {
    const out = [];
    const trimmed = name.endsWith(".") ? name.slice(0, -1) : name;
    if (trimmed.length > 0) {
        for (const label of trimmed.split(".")) {
            out.push(label.length);
            for (let i = 0; i < label.length; i++) {
                out.push(label.charCodeAt(i) & 0xff);
            }
        }
    }
    out.push(0);
    return new Uint8Array(out);
}

function decodeQName(pkt, offset) {
    const labels = [];
    let p = offset;
    while (p < pkt.length && pkt[p] !== 0) {
        const len = pkt[p++];
        if (len >= 64 || p + len > pkt.length) break;
        let s = "";
        for (let i = 0; i < len; i++) s += String.fromCharCode(pkt[p + i]);
        labels.push(s);
        p += len;
    }
    return { name: labels.join("."), next: p + 1 };
}

function pushU16(arr, v) {
    arr.push((v >> 8) & 0xff, v & 0xff);
}

function pushU32(arr, v) {
    arr.push((v >>> 24) & 0xff, (v >>> 16) & 0xff, (v >>> 8) & 0xff, v & 0xff);
}

function buildResponse(queryBytes, answers, opts = {}) {
    const q = new Uint8Array(queryBytes);
    const id = opts.id !== undefined ? opts.id : ((q[0] << 8) | q[1]);
    const parsed = decodeQName(q, 12);
    const qtype = (q[parsed.next] << 8) | q[parsed.next + 1];
    const qclass = (q[parsed.next + 2] << 8) | q[parsed.next + 3];
    const qnameBytes = opts.overrideQName ? encodeName(opts.overrideQName) : q.subarray(12, parsed.next);
    const rcode = opts.rcode || 0;
    const out = [];
    pushU16(out, id);
    out.push(0x81, 0x80 | (rcode & 0x0f));
    pushU16(out, 1);
    pushU16(out, answers.length);
    pushU16(out, 0);
    pushU16(out, 0);
    for (const b of qnameBytes) out.push(b);
    pushU16(out, qtype);
    pushU16(out, qclass);

    for (const rr of answers) {
        if (rr.rawName) {
            for (const b of rr.rawName) out.push(b);
        } else if (rr.name) {
            for (const b of encodeName(rr.name)) out.push(b);
        } else {
            out.push(0xc0, 0x0c);
        }
        pushU16(out, rr.type);
        pushU16(out, rr.cls || 1);
        pushU32(out, rr.ttl !== undefined ? rr.ttl : 60);
        const rdata = rr.rdata;
        pushU16(out, rdata.length);
        for (const b of rdata) out.push(b);
    }
    return new Uint8Array(out);
}

function rdataA(octets) {
    return new Uint8Array(octets);
}

function rdataAAAA(bytes16) {
    return new Uint8Array(bytes16);
}

function rdataName(name) {
    return encodeName(name);
}

function rdataMx(priority, exchange) {
    const ex = encodeName(exchange);
    const out = new Uint8Array(2 + ex.length);
    out[0] = (priority >> 8) & 0xff;
    out[1] = priority & 0xff;
    out.set(ex, 2);
    return out;
}

function rdataTxt(chunks) {
    const out = [];
    for (const c of chunks) {
        out.push(c.length & 0xff);
        for (let i = 0; i < c.length; i++) out.push(c.charCodeAt(i) & 0xff);
    }
    return new Uint8Array(out);
}

const openResources = [];
function track(res) {
    openResources.push(res);
    return res;
}

let mockSock = null;
const mockHitsByName = new Map();

m.beforeAll(() => {
    mockSock = track(new UDPSocket({ port: 0, host: "127.0.0.1" }));
    mockSock.start({
        message: (bytes, from) => {
            const q = new Uint8Array(bytes);
            if (q.length < 12) return;
            const parsed = decodeQName(q, 12);
            const qname = parsed.name.toLowerCase();
            mockHitsByName.set(qname, (mockHitsByName.get(qname) || 0) + 1);
            const qtype = (q[parsed.next] << 8) | q[parsed.next + 1];

            if (qname === "a.test" && qtype === 1) {
                const pkt = buildResponse(q, [
                    { type: 1, ttl: 120, rdata: rdataA([192, 0, 2, 10]) },
                    { type: 1, ttl: 120, rdata: rdataA([192, 0, 2, 11]) },
                ]);
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "aaaa.test" && qtype === 28) {
                const pkt = buildResponse(q, [
                    {
                        type: 28,
                        ttl: 300,
                        rdata: rdataAAAA([
                            0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
                        ]),
                    },
                ]);
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "ns.test" && qtype === 2) {
                const pkt = buildResponse(q, [
                    { type: 2, ttl: 600, rdata: rdataName("ns1.example.test") },
                    { type: 2, ttl: 600, rdata: rdataName("ns2.example.test") },
                ]);
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "cname.test" && qtype === 5) {
                const pkt = buildResponse(q, [
                    { type: 5, ttl: 90, rdata: rdataName("target.example.test") },
                ]);
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "chain.test" && qtype === 1) {
                const pkt = buildResponse(q, [
                    { name: "chain.test", type: 5, ttl: 60, rdata: rdataName("hop1.test") },
                    { name: "hop1.test", type: 5, ttl: 60, rdata: rdataName("hop2.test") },
                    { name: "hop2.test", type: 1, ttl: 60, rdata: rdataA([198, 51, 100, 7]) },
                ]);
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "longchain.test" && qtype === 1) {
                const answers = [];
                let cur = "longchain.test";
                for (let i = 1; i <= 10; i++) {
                    const next = `c${i}.test`;
                    answers.push({ name: cur, type: 5, ttl: 60, rdata: rdataName(next) });
                    cur = next;
                }
                answers.push({ name: cur, type: 1, ttl: 60, rdata: rdataA([198, 51, 100, 99]) });
                mockSock.send(buildResponse(q, answers), from.address, from.port);
                return;
            }
            if (qname === "ptr.test" && qtype === 12) {
                const pkt = buildResponse(q, [
                    { type: 12, ttl: 180, rdata: rdataName("host.example.test") },
                ]);
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "mx.test" && qtype === 15) {
                const pkt = buildResponse(q, [
                    { type: 15, ttl: 240, rdata: rdataMx(10, "mail1.example.test") },
                    { type: 15, ttl: 240, rdata: rdataMx(20, "mail2.example.test") },
                ]);
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "txt.test" && qtype === 16) {
                const pkt = buildResponse(q, [
                    { type: 16, ttl: 45, rdata: rdataTxt(["v=spf1 ", "include:example.test -all"]) },
                    { type: 16, ttl: 45, rdata: rdataTxt(["single-chunk"]) },
                ]);
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "ptrloop.test") {
                const pkt = buildResponse(q, [
                    {
                        rawName: new Uint8Array([0xc0, 0x0c]),
                        type: 5,
                        ttl: 60,
                        rdata: new Uint8Array([0xc0, 0x0c]),
                    },
                ]);
                // Corrupt answer name pointer to point at itself (offset of answer)
                const ansOff = parsed.next + 4;
                pkt[ansOff] = 0xc0 | ((ansOff >> 8) & 0x3f);
                pkt[ansOff + 1] = ansOff & 0xff;
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "truncated.test") {
                mockSock.send(new Uint8Array([q[0], q[1], 0x81, 0x80, 0, 1]), from.address, from.port);
                return;
            }
            if (qname === "spoofid.test") {
                const wrongId = (((q[0] << 8) | q[1]) ^ 0x1234) & 0xffff;
                const pkt = buildResponse(q, [
                    { type: 1, ttl: 60, rdata: rdataA([6, 6, 6, 6]) },
                ], { id: wrongId });
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "spoofq.test") {
                const pkt = buildResponse(q, [
                    { type: 1, ttl: 60, rdata: rdataA([6, 6, 6, 6]) },
                ], { overrideQName: "attacker.test" });
                mockSock.send(pkt, from.address, from.port);
                return;
            }
            if (qname === "nxdomain.test") {
                mockSock.send(buildResponse(q, [], { rcode: 3 }), from.address, from.port);
                return;
            }
            mockSock.send(buildResponse(q, [], { rcode: 0 }), from.address, from.port);
        },
    });
});

m.afterAll(() => {
    while (openResources.length > 0) {
        const res = openResources.pop();
        try { res.close(); } catch (_) {}
    }
});

// ============================================================================
// DNSResolver
// ============================================================================

m.cls("DNSResolver", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts valid option bags, enforces strict keys, and rejects invalid ranges/NULs", (a) => {
            const rDefault = new DNSResolver();
            try {
                a.expect(rDefault).toBeInstanceOf(DNSResolver);
                a.expect(rDefault.closed).toBe(false);
            } finally {
                rDefault.close();
            }

            const rFull = new DNSResolver({
                server: "127.0.0.1",
                port: mockSock.port,
                timeoutMs: 2000,
                ttl: 60,
            });
            try {
                a.expect(rFull.closed).toBe(false);
            } finally {
                rFull.close();
            }

            const rCapTtl = new DNSResolver({
                server: "127.0.0.1",
                port: mockSock.port,
                ttl: 999999,
            });
            rCapTtl.close();

            a.expect(() => DNSResolver({ server: "127.0.0.1" })).toThrow(TypeError);
            a.expect(() => new DNSResolver({ server: "127.0.0.1", unknownKey: 1 })).toThrow(TypeError);
            a.expect(() => new DNSResolver({ server: "127.0.0.1\0x" })).toThrow(TypeError);

            verify.rejectsAll(a, (bad) => new DNSResolver(bad), [
                { port: -1 },
                { port: 65536 },
                { port: 1.5 },
                { port: 2 ** 54 },
                { timeoutMs: -1 },
                { timeoutMs: 1.5 },
                { timeoutMs: 2 ** 54 },
                { ttl: -1 },
                { ttl: 1.5 },
                { ttl: 2 ** 54 },
            ], RangeError);

            verify.hostileArgs(a, (x) => {
                const r = new DNSResolver(x);
                r.close();
            });
            verify.prototypeIntegrity(a, () => {
                const r = new DNSResolver({ server: "127.0.0.1", port: mockSock.port });
                r.close();
            });
        });
    });

    c.fn("query", (t) => {
        t.it("resolves A, AAAA, NS, CNAME, PTR, MX, and TXT records via callback", async (a) => {
            const res = new DNSResolver({ server: "127.0.0.1", port: mockSock.port, timeoutMs: 2000 });
            try {
                const ask = (name, type) => new Promise((resolve, reject) => {
                    res.query(name, type, (err, recs) => {
                        if (err) reject(new Error(err));
                        else resolve(recs);
                    });
                });

                const aRecs = await ask("a.test", 1);
                a.expect(aRecs.length).toBe(2);
                a.expect(aRecs[0]).toMatchObject({ name: "a.test", type: 1, ttl: 120, address: "192.0.2.10" });
                a.expect(aRecs[1]).toMatchObject({ name: "a.test", type: 1, ttl: 120, address: "192.0.2.11" });

                const aaaaRecs = await ask("aaaa.test", 28);
                a.expect(aaaaRecs.length).toBe(1);
                a.expect(aaaaRecs[0]).toMatchObject({ name: "aaaa.test", type: 28, ttl: 300, address: "2001:db8::1" });

                const ptrRecs = await ask("ptr.test", 12);
                a.expect(ptrRecs.length).toBe(1);
                a.expect(ptrRecs[0]).toMatchObject({ name: "ptr.test", type: 12, ttl: 180, target: "host.example.test" });

                const mxRecs = await ask("mx.test", 15);
                a.expect(mxRecs.length).toBe(2);
                a.expect(mxRecs[0]).toMatchObject({ priority: 10, exchange: "mail1.example.test" });
                a.expect(mxRecs[1]).toMatchObject({ priority: 20, exchange: "mail2.example.test" });

                const txtRecs = await ask("txt.test", 16);
                a.expect(txtRecs.length).toBe(2);
                a.expect(txtRecs[0].chunks).toEqual(["v=spf1 ", "include:example.test -all"]);
                a.expect(txtRecs[1].chunks).toEqual(["single-chunk"]);
            } finally {
                res.close();
            }
        });

        t.it("validates query arguments and rejects NUL bytes and out-of-range types", (a) => {
            const res = new DNSResolver({ server: "127.0.0.1", port: mockSock.port, timeoutMs: 500 });
            try {
                a.expect(() => res.query("a\0b.test", 1, () => {})).toThrow(TypeError);
                a.expect(() => res.query(123, 1, () => {})).toThrow(TypeError);
                a.expect(() => res.query("a.test", undefined, () => {})).toThrow(TypeError);
                verify.rejectsAll(a, (badType) => res.query("a.test", badType, () => {}), [
                    0, -1, 65536, 99999, 1.5, 2 ** 54,
                ], RangeError);
                verify.hostileArgs(a, (x) => res.query(x, 1, () => {}));
            } finally {
                res.close();
            }
        });
    });

    c.fn("lookup", (t) => {
        t.it("supports promise and callback forms, default type A, CNAME chasing up to 8 hops, and TTL caching", async (a) => {
            const res = new DNSResolver({
                server: "127.0.0.1",
                port: mockSock.port,
                timeoutMs: 2000,
                ttl: 60,
            });
            try {
                const hitsBefore = mockHitsByName.get("a.test") || 0;
                const recs1 = await res.lookup("a.test");
                a.expect(recs1.length).toBe(2);
                a.expect(recs1[0].address).toBe("192.0.2.10");
                a.expect(mockHitsByName.get("a.test")).toBe(hitsBefore + 1);

                // Mutating returned records must not pollute the answer cache
                recs1[0].address = "0.0.0.0";
                const recs2 = await res.lookup("a.test");
                a.expect(mockHitsByName.get("a.test")).toBe(hitsBefore + 1);
                a.expect(recs2[0].address).toBe("192.0.2.10");

                // Callback overload returns undefined
                const cbResult = await new Promise((resolve, reject) => {
                    const ret = res.lookup("aaaa.test", 28, (err, recs) => {
                        if (err) reject(new Error(err));
                        else resolve({ ret, recs });
                    });
                    if (ret !== undefined) reject(new Error("expected undefined for callback lookup"));
                });
                a.expect(cbResult.recs[0].address).toBe("2001:db8::1");

                // CNAME chain within 8 hops resolves to final A record
                const chained = await res.lookup("chain.test", 1);
                a.expect(chained.length).toBe(1);
                a.expect(chained[0].address).toBe("198.51.100.7");

                // CNAME chain exceeding 8 hops does not resolve past cap
                const tooLong = await res.lookup("longchain.test", 1);
                a.expect(tooLong.length).toBe(0);
            } finally {
                res.close();
            }
        });

        t.it("rejects compression loops, truncated packets, spoofed IDs, and mismatched questions cleanly", async (a) => {
            const res = new DNSResolver({
                server: "127.0.0.1",
                port: mockSock.port,
                timeoutMs: 250,
            });
            try {
                // Compression pointer loop terminates safely with zero records
                const looped = await res.lookup("ptrloop.test", 1);
                a.expect(looped).toEqual([]);

                for (const name of ["truncated.test", "spoofid.test", "spoofq.test"]) {
                    await a.rejects(() => res.lookup(name, 1));
                }
                await a.rejects(() => res.lookup("nxdomain.test", 1), /rcode 3/);
            } finally {
                res.close();
            }
        });

        t.it("disables caching when ttl is 0 and rejects hostile args", async (a) => {
            const res = new DNSResolver({
                server: "127.0.0.1",
                port: mockSock.port,
                timeoutMs: 2000,
                ttl: 0,
            });
            try {
                const before = mockHitsByName.get("a.test") || 0;
                await res.lookup("a.test");
                await res.lookup("a.test");
                a.expect(mockHitsByName.get("a.test")).toBe(before + 2);

                a.expect(() => res.lookup("a\0b.test")).toThrow(TypeError);
                verify.hostileArgs(a, (x) => {
                    const p = res.lookup(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                });
            } finally {
                res.close();
            }
        });
    });

    c.fn("resolveCname", (t) => {
        t.it("returns CNAME targets and validates input", async (a) => {
            const res = new DNSResolver({ server: "127.0.0.1", port: mockSock.port, timeoutMs: 2000 });
            try {
                const cnames = await res.resolveCname("cname.test");
                a.expect(cnames).toEqual(["target.example.test"]);
                a.expect(() => res.resolveCname("bad\0.test")).toThrow(TypeError);
                verify.hostileArgs(a, (x) => {
                    const p = res.resolveCname(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                });
            } finally {
                res.close();
            }
        });
    });

    c.fn("resolveMx", (t) => {
        t.it("returns {priority, exchange} pairs and validates input", async (a) => {
            const res = new DNSResolver({ server: "127.0.0.1", port: mockSock.port, timeoutMs: 2000 });
            try {
                const mx = await res.resolveMx("mx.test");
                a.expect(mx).toEqual([
                    { priority: 10, exchange: "mail1.example.test" },
                    { priority: 20, exchange: "mail2.example.test" },
                ]);
                a.expect(() => res.resolveMx("bad\0.test")).toThrow(TypeError);
                verify.hostileArgs(a, (x) => {
                    const p = res.resolveMx(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                });
            } finally {
                res.close();
            }
        });
    });

    c.fn("resolveTxt", (t) => {
        t.it("returns chunk arrays per TXT record and validates input", async (a) => {
            const res = new DNSResolver({ server: "127.0.0.1", port: mockSock.port, timeoutMs: 2000 });
            try {
                const txt = await res.resolveTxt("txt.test");
                a.expect(txt).toEqual([
                    ["v=spf1 ", "include:example.test -all"],
                    ["single-chunk"],
                ]);
                a.expect(() => res.resolveTxt("bad\0.test")).toThrow(TypeError);
                verify.hostileArgs(a, (x) => {
                    const p = res.resolveTxt(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                });
            } finally {
                res.close();
            }
        });
    });

    c.fn("resolveNs", (t) => {
        t.it("returns nameserver hostnames and validates input", async (a) => {
            const res = new DNSResolver({ server: "127.0.0.1", port: mockSock.port, timeoutMs: 2000 });
            try {
                const ns = await res.resolveNs("ns.test");
                a.expect(ns).toEqual(["ns1.example.test", "ns2.example.test"]);
                a.expect(() => res.resolveNs("bad\0.test")).toThrow(TypeError);
                verify.hostileArgs(a, (x) => {
                    const p = res.resolveNs(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                });
            } finally {
                res.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and closed property idempotently", (a) => {
            const r1 = new DNSResolver({ server: "127.0.0.1", port: mockSock.port });
            a.expect(r1.closed).toBe(false);
            r1.close();
            a.expect(r1.closed).toBe(true);
            r1.close();
            a.expect(r1.closed).toBe(true);

            const r2 = new DNSResolver({ server: "127.0.0.1", port: mockSock.port });
            r2.dispose();
            a.expect(r2.closed).toBe(true);

            const r3 = new DNSResolver({ server: "127.0.0.1", port: mockSock.port });
            r3[Symbol.dispose]();
            a.expect(r3.closed).toBe(true);
        });
    });
});

// ============================================================================
// DNSServer
// ============================================================================

m.cls("DNSServer", (c) => {
    c.fn("constructor", (t) => {
        t.it("binds ephemeral port 0, validates option bag, and rejects bad ports/NUL hosts", (a) => {
            const srv = new DNSServer({ port: 0, host: "127.0.0.1" });
            try {
                a.expect(srv).toBeInstanceOf(DNSServer);
                a.expect(srv.port).toBeGreaterThan(0);
                a.expect(srv.closed).toBe(false);
            } finally {
                srv.close();
            }

            a.expect(() => DNSServer({ port: 0 })).toThrow(TypeError);
            a.expect(() => new DNSServer({ hostt: "127.0.0.1" })).toThrow(TypeError);
            a.expect(() => new DNSServer({ host: "127.0.0.1\0x" })).toThrow(TypeError);

            verify.rejectsAll(a, (bad) => new DNSServer(bad), [
                { port: -1 },
                { port: 65536 },
                { port: 1.5 },
                { port: 2 ** 54 },
            ], RangeError);

            verify.hostileArgs(a, (x) => {
                const s = new DNSServer(x);
                s.close();
            });
            verify.prototypeIntegrity(a, () => {
                const s = new DNSServer({ port: 0, host: "127.0.0.1" });
                s.close();
            });
        });
    });

    c.fn("start", (t) => {
        t.it("serves A records and empty/null misses over loopback to DNSResolver", async (a) => {
            const srv = new DNSServer({ port: 0, host: "127.0.0.1" });
            let res = null;
            try {
                const table = new Map([
                    ["alpha.local", "192.0.2.1"],
                    ["beta.local", "198.51.100.2"],
                ]);
                srv.start((name, type) => {
                    if (type === 1 && table.has(name)) return table.get(name);
                    return null;
                });

                res = new DNSResolver({ server: "127.0.0.1", port: srv.port, timeoutMs: 2000 });
                const r1 = await res.lookup("alpha.local", 1);
                a.expect(r1.length).toBe(1);
                a.expect(r1[0].address).toBe("192.0.2.1");

                const r2 = await res.lookup("beta.local", 1);
                a.expect(r2.length).toBe(1);
                a.expect(r2[0].address).toBe("198.51.100.2");

                const miss = await res.lookup("absent.local", 1);
                a.expect(miss).toEqual([]);
            } finally {
                if (res) res.close();
                srv.close();
            }
        });

        t.it("handles closed server and hostile args without crashing", (a) => {
            const srv = new DNSServer({ port: 0, host: "127.0.0.1" });
            try {
                verify.hostileArgs(a, (x) => srv.start(x));
            } finally {
                srv.close();
            }
            a.expect(() => srv.start(() => null)).toThrow();
        });
    });

    c.fn("port", (t) => {
        t.it("exposes the resolved bound port number", (a) => {
            const srv = new DNSServer({ port: 0, host: "127.0.0.1" });
            try {
                a.expect(typeof srv.port).toBe("number");
                a.expect(srv.port).toBeGreaterThan(0);
                a.expect(srv.port).toBeLessThanOrEqual(65535);
            } finally {
                srv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and closed property idempotently", (a) => {
            const s1 = new DNSServer({ port: 0, host: "127.0.0.1" });
            a.expect(s1.closed).toBe(false);
            s1.close();
            a.expect(s1.closed).toBe(true);
            s1.close();
            a.expect(s1.closed).toBe(true);

            const s2 = new DNSServer({ port: 0, host: "127.0.0.1" });
            s2.dispose();
            a.expect(s2.closed).toBe(true);

            const s3 = new DNSServer({ port: 0, host: "127.0.0.1" });
            s3[Symbol.dispose]();
            a.expect(s3.closed).toBe(true);
        });
    });
});

m.run();
