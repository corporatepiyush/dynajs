// covers: contract dyna:netip.* -- function-level spec for IPv4/IPv6 parsing, classification, and Prefix CIDR ops
import { describeModule, verify } from "dyna:test";
import {
    parseAddr,
    parsePrefix,
    contains,
    masked,
    canonical,
    isValid,
    compareAddr,
    isLoopback,
    isPrivate,
    isMulticast,
    isUnspecified,
    isLinkLocalUnicast,
    isGlobalUnicast,
    isLinkLocalMulticast,
    Prefix,
} from "dyna:netip";

const m = describeModule("dyna:netip");

const ipv4Gen = {
    generate(rng) {
        return `${rng.int(0, 255)}.${rng.int(0, 255)}.${rng.int(0, 255)}.${rng.int(0, 255)}`;
    },
    shrink(v) {
        if (v === "0.0.0.0") return [];
        return ["0.0.0.0", "127.0.0.1"];
    },
};

const ipv6Gen = {
    generate(rng) {
        const parts = [];
        for (let i = 0; i < 8; i++) {
            const val = rng.bool(0.35) ? 0 : rng.int(0, 0xffff);
            const hex = val.toString(16);
            parts.push(rng.bool(0.3) ? hex.toUpperCase() : hex);
        }
        return parts.join(":");
    },
    shrink(v) {
        if (v === "::") return [];
        return ["::", "::1"];
    },
};

const anyAddrGen = {
    generate(rng) {
        if (rng.bool(0.5)) return ipv4Gen.generate(rng);
        if (rng.bool(0.2)) return `::ffff:${ipv4Gen.generate(rng)}`;
        return ipv6Gen.generate(rng);
    },
    shrink(v) {
        if (v === "0.0.0.0") return [];
        return ["0.0.0.0", "::"];
    },
};

const cidrGen = {
    generate(rng) {
        if (rng.bool(0.5)) {
            return `${ipv4Gen.generate(rng)}/${rng.int(0, 32)}`;
        }
        return `${canonical(ipv6Gen.generate(rng))}/${rng.int(0, 128)}`;
    },
    shrink() {
        return ["0.0.0.0/0", "::/0"];
    },
};

const MALFORMED_ADDRS = [
    "",
    " ",
    "1.2.3",
    "1.2.3.4.5",
    "256.0.0.1",
    "1.2.3.999",
    "-1.0.0.1",
    "01.2.3.4",
    "1.02.3.4",
    "1.2.3.4:80",
    "1.2.3.4/24",
    "127.0.0.1 ",
    " 127.0.0.1",
    "127.0.0.1\0",
    "127.0.0.1\n",
    ":::",
    "2001:db8:::1",
    "2001::db8::1",
    "2001:db8::12345",
    "gggg::1",
    "1:2:3:4:5:6:7:8:9",
    "::ffff:256.0.0.1",
    "[::1]",
    "::1\0x",
];

const MALFORMED_CIDRS = [
    "",
    " ",
    "10.0.0.1",
    "10.0.0.1/",
    "10.0.0.1/33",
    "10.0.0.1/-1",
    "10.0.0.1/abc",
    "10.0.0.1/24/8",
    "10.0.0.1/24 ",
    "10.0.0.1/24\0",
    "::1",
    "::1/",
    "::1/129",
    "::1/-1",
    "256.0.0.1/24",
    "not-an-ip/16",
    "/24",
];

// ============================================================================
// Parsing & Canonical Formatting
// ============================================================================

m.fn("parseAddr", (t) => {
    t.it("parses IPv4, IPv6, and 4-in-6 addresses into exact bytes and canonical text", (a) => {
        const v4 = parseAddr("192.168.1.42");
        a.expect(v4.is4).toBe(true);
        a.expect(v4.is6).toBe(false);
        a.expect(v4.bytes).toBeInstanceOf(Uint8Array);
        a.expect(v4.bytes).toEqual(new Uint8Array([192, 168, 1, 42]));
        a.expect(v4.string).toBe("192.168.1.42");

        const v6 = parseAddr("2001:0DB8:0000:0000:0000:0000:0000:0001");
        a.expect(v6.is4).toBe(false);
        a.expect(v6.is6).toBe(true);
        a.expect(v6.bytes).toBeInstanceOf(Uint8Array);
        a.expect(v6.bytes.length).toBe(16);
        a.expect(v6.bytes[0]).toBe(0x20);
        a.expect(v6.bytes[1]).toBe(0x01);
        a.expect(v6.bytes[2]).toBe(0x0d);
        a.expect(v6.bytes[3]).toBe(0xb8);
        a.expect(v6.bytes[15]).toBe(0x01);
        a.expect(v6.string).toBe("2001:db8::1");

        const v4in6 = parseAddr("::ffff:c000:0280");
        a.expect(v4in6.is4).toBe(false);
        a.expect(v4in6.is6).toBe(true);
        a.expect(v4in6.bytes).toEqual(new Uint8Array([
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 192, 0, 2, 128,
        ]));
        a.expect(v4in6.string).toBe("::ffff:192.0.2.128");

        const zero4 = parseAddr("0.0.0.0");
        a.expect(zero4.bytes).toEqual(new Uint8Array([0, 0, 0, 0]));
        a.expect(zero4.string).toBe("0.0.0.0");

        const zero6 = parseAddr("::");
        a.expect(zero6.bytes).toEqual(new Uint8Array(16));
        a.expect(zero6.string).toBe("::");
    });

    t.it("roundtrips generated IPv4 and IPv6 addresses through canonical text and bytes", (a) => {
        verify.roundtrip(a, {
            gen: anyAddrGen,
            trials: 80,
            seed: 4101,
            encode: (addr) => parseAddr(addr).string,
            decode: (s) => parseAddr(s).string,
            compare: (got, want) => got === canonical(want),
        });
        verify.roundtrip(a, {
            gen: ipv4Gen,
            trials: 60,
            seed: 4102,
            encode: (addr) => parseAddr(addr).bytes,
            decode: (bytes) => `${bytes[0]}.${bytes[1]}.${bytes[2]}.${bytes[3]}`,
        });
    });

    t.it("rejects malformed addresses, hostile args, and preserves prototype integrity", (a) => {
        verify.rejectsAll(a, (bad) => parseAddr(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => parseAddr(x));
        verify.prototypeIntegrity(a, () => {
            parseAddr("2001:db8::1");
            parseAddr("10.0.0.1");
        });
    });
});

m.fn("parsePrefix", (t) => {
    t.it("parses IPv4 and IPv6 CIDR prefixes and formats addr canonically", (a) => {
        a.expect(parsePrefix("192.168.1.5/24")).toEqual({ addr: "192.168.1.5", bits: 24 });
        a.expect(parsePrefix("0.0.0.0/0")).toEqual({ addr: "0.0.0.0", bits: 0 });
        a.expect(parsePrefix("255.255.255.255/32")).toEqual({ addr: "255.255.255.255", bits: 32 });
        a.expect(parsePrefix("2001:0DB8:0000::1/64")).toEqual({ addr: "2001:db8::1", bits: 64 });
        a.expect(parsePrefix("::/0")).toEqual({ addr: "::", bits: 0 });
        a.expect(parsePrefix("::1/128")).toEqual({ addr: "::1", bits: 128 });
        a.expect(parsePrefix("::ffff:c000:0201/120")).toEqual({ addr: "::ffff:192.0.2.1", bits: 120 });
    });

    t.it("roundtrips generated CIDR prefixes", (a) => {
        verify.roundtrip(a, {
            gen: cidrGen,
            trials: 80,
            seed: 4201,
            encode: (cidr) => {
                const p = parsePrefix(cidr);
                return `${p.addr}/${p.bits}`;
            },
            decode: (s) => {
                const p = parsePrefix(s);
                return `${p.addr}/${p.bits}`;
            },
        });
    });

    t.it("rejects malformed CIDRs, hostile args, and preserves prototype integrity", (a) => {
        verify.rejectsAll(a, (bad) => parsePrefix(bad), MALFORMED_CIDRS, TypeError);
        verify.hostileArgs(a, (x) => parsePrefix(x));
        verify.prototypeIntegrity(a, () => {
            parsePrefix("10.0.0.0/8");
        });
    });
});

m.fn("canonical", (t) => {
    t.param("RFC 5952 canonical formatting matrix", [
        { input: "0.0.0.0", want: "0.0.0.0" },
        { input: "192.0.2.1", want: "192.0.2.1" },
        { input: "0:0:0:0:0:0:0:0", want: "::" },
        { input: "0:0:0:0:0:0:0:1", want: "::1" },
        { input: "2001:0db8:0000:0000:0000:0000:0000:0001", want: "2001:db8::1" },
        { input: "2001:db8:0:1:1:1:1:1", want: "2001:db8:0:1:1:1:1:1" },
        { input: "2001:db8:0:0:1:0:0:1", want: "2001:db8::1:0:0:1" },
        { input: "2001:0:0:1:0:0:0:1", want: "2001:0:0:1::1" },
        { input: "2001:DB8::ABCD:EF01", want: "2001:db8::abcd:ef01" },
        { input: "::ffff:c000:0280", want: "::ffff:192.0.2.128" },
        { input: "0:0:0:0:0:ffff:192.0.2.1", want: "::ffff:192.0.2.1" },
        { input: "fe80:0000:0000:0000::1", want: "fe80::1" },
    ], (a, row) => {
        a.expect(canonical(row.input)).toBe(row.want);
    });

    t.it("is idempotent on arbitrary valid IPv4/IPv6 addresses", (a) => {
        verify.idempotent(a, {
            fn: (addr) => canonical(addr),
            gen: anyAddrGen,
            trials: 80,
            seed: 4301,
        });
    });

    t.it("rejects malformed inputs, hostile args, and preserves prototype integrity", (a) => {
        verify.rejectsAll(a, (bad) => canonical(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => canonical(x));
        verify.prototypeIntegrity(a, () => {
            canonical("2001:0DB8::1");
        });
    });
});

m.fn("isValid", (t) => {
    t.param("validity matrix", [
        { input: "0.0.0.0", ok: true },
        { input: "127.0.0.1", ok: true },
        { input: "255.255.255.255", ok: true },
        { input: "::", ok: true },
        { input: "::1", ok: true },
        { input: "2001:db8::1", ok: true },
        { input: "::ffff:192.0.2.1", ok: true },
        { input: "", ok: false },
        { input: "256.0.0.1", ok: false },
        { input: "01.2.3.4", ok: false },
        { input: "1.2.3.4/24", ok: false },
        { input: "1.2.3.4:80", ok: false },
        { input: "2001::db8::1", ok: false },
        { input: "127.0.0.1\0", ok: false },
    ], (a, row) => {
        a.expect(isValid(row.input)).toBe(row.ok);
    });

    t.it("handles hostile args and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => isValid(x));
        verify.prototypeIntegrity(a, () => {
            isValid("127.0.0.1");
            isValid("invalid");
        });
    });
});

// ============================================================================
// Ordering & CIDR Operations
// ============================================================================

m.fn("compareAddr", (t) => {
    t.it("satisfies total order axioms across IPv4, IPv6, and 4-in-6 addresses", (a) => {
        verify.order(a, {
            compare: (x, y) => compareAddr(x, y),
            gen: anyAddrGen,
            trials: 80,
            seed: 4401,
        });
    });

    t.param("ordering vectors", [
        { a: "0.0.0.0", b: "0.0.0.1", want: -1 },
        { a: "10.0.0.1", b: "10.0.0.1", want: 0 },
        { a: "192.168.1.2", b: "192.168.1.1", want: 1 },
        { a: "255.255.255.255", b: "::", want: -1 },
        { a: "::", b: "0.0.0.0", want: 1 },
        { a: "2001:0db8::0001", b: "2001:db8::1", want: 0 },
        { a: "::ffff:192.0.2.1", b: "::ffff:c000:0201", want: 0 },
        { a: "::1", b: "::2", want: -1 },
        { a: "fe80::1", b: "2001:db8::1", want: 1 },
    ], (a, row) => {
        a.expect(compareAddr(row.a, row.b)).toBe(row.want);
    });

    t.it("rejects malformed inputs, hostile args, and preserves prototype integrity", (a) => {
        verify.rejectsAll(a, (bad) => compareAddr(bad, "127.0.0.1"), MALFORMED_ADDRS, TypeError);
        verify.rejectsAll(a, (bad) => compareAddr("127.0.0.1", bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => compareAddr(x, "127.0.0.1"));
        verify.hostileArgs(a, (x) => compareAddr("127.0.0.1", x));
        verify.prototypeIntegrity(a, () => {
            compareAddr("10.0.0.1", "::1");
        });
    });
});

m.fn("contains", (t) => {
    t.param("CIDR containment matrix", [
        { cidr: "0.0.0.0/0", addr: "192.168.1.1", want: true },
        { cidr: "0.0.0.0/0", addr: "::1", want: false },
        { cidr: "::/0", addr: "2001:db8::1", want: true },
        { cidr: "::/0", addr: "127.0.0.1", want: false },
        { cidr: "192.168.1.0/24", addr: "192.168.1.0", want: true },
        { cidr: "192.168.1.0/24", addr: "192.168.1.255", want: true },
        { cidr: "192.168.1.0/24", addr: "192.168.2.0", want: false },
        { cidr: "192.168.1.0/24", addr: "192.168.0.255", want: false },
        { cidr: "10.0.0.5/32", addr: "10.0.0.5", want: true },
        { cidr: "10.0.0.5/32", addr: "10.0.0.6", want: false },
        { cidr: "10.0.0.0/8", addr: "::ffff:10.0.0.1", want: false },
        { cidr: "::ffff:10.0.0.0/104", addr: "::ffff:10.1.2.3", want: true },
        { cidr: "::ffff:10.0.0.0/104", addr: "10.1.2.3", want: false },
        { cidr: "2001:db8::/32", addr: "2001:db8:ffff::1", want: true },
        { cidr: "2001:db8::/32", addr: "2001:db9::1", want: false },
        { cidr: "2001:db8::1/128", addr: "2001:db8::1", want: true },
        { cidr: "2001:db8::1/128", addr: "2001:db8::2", want: false },
    ], (a, row) => {
        a.expect(contains(row.cidr, row.addr)).toBe(row.want);
    });

    t.it("rejects malformed prefix or address, hostile args, and preserves prototype integrity", (a) => {
        verify.rejectsAll(a, (bad) => contains(bad, "10.0.0.1"), MALFORMED_CIDRS, TypeError);
        verify.rejectsAll(a, (bad) => contains("10.0.0.0/8", bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => contains(x, "10.0.0.1"));
        verify.hostileArgs(a, (x) => contains("10.0.0.0/8", x));
        verify.prototypeIntegrity(a, () => {
            contains("10.0.0.0/8", "10.1.2.3");
        });
    });
});

m.fn("masked", (t) => {
    t.param("network masking matrix", [
        { cidr: "192.168.1.42/24", want: "192.168.1.0" },
        { cidr: "192.168.1.42/0", want: "0.0.0.0" },
        { cidr: "192.168.1.42/32", want: "192.168.1.42" },
        { cidr: "192.168.1.255/23", want: "192.168.0.0" },
        { cidr: "255.255.255.255/1", want: "128.0.0.0" },
        { cidr: "2001:db8:abcd:ef01::dead/48", want: "2001:db8:abcd::" },
        { cidr: "2001:db8:abcd:ef01::dead/64", want: "2001:db8:abcd:ef01::" },
        { cidr: "2001:db8::dead/0", want: "::" },
        { cidr: "2001:db8::dead/128", want: "2001:db8::dead" },
        { cidr: "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff/127", want: "ffff:ffff:ffff:ffff:ffff:ffff:ffff:fffe" },
    ], (a, row) => {
        a.expect(masked(row.cidr)).toBe(row.want);
    });

    t.it("is idempotent when re-applied with the same prefix length", (a) => {
        verify.idempotent(a, {
            fn: (cidr) => {
                const { bits } = parsePrefix(cidr);
                return `${masked(cidr)}/${bits}`;
            },
            gen: cidrGen,
            trials: 80,
            seed: 4501,
        });
    });

    t.it("rejects malformed CIDRs, hostile args, and preserves prototype integrity", (a) => {
        verify.rejectsAll(a, (bad) => masked(bad), MALFORMED_CIDRS, TypeError);
        verify.hostileArgs(a, (x) => masked(x));
        verify.prototypeIntegrity(a, () => {
            masked("192.168.1.99/24");
        });
    });
});

// ============================================================================
// Address Classification Predicates
// ============================================================================

m.fn("isLoopback", (t) => {
    t.param("loopback matrix", [
        { addr: "127.0.0.0", want: true },
        { addr: "127.0.0.1", want: true },
        { addr: "127.255.255.255", want: true },
        { addr: "::1", want: true },
        { addr: "0:0:0:0:0:0:0:1", want: true },
        { addr: "126.255.255.255", want: false },
        { addr: "128.0.0.0", want: false },
        { addr: "::", want: false },
        { addr: "::2", want: false },
        { addr: "::ffff:127.0.0.1", want: true },
    ], (a, row) => {
        a.expect(isLoopback(row.addr)).toBe(row.want);
    });

    t.it("rejects malformed inputs and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => isLoopback(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => isLoopback(x));
        verify.prototypeIntegrity(a, () => { isLoopback("127.0.0.1"); });
    });
});

m.fn("isPrivate", (t) => {
    t.param("private address matrix (RFC 1918 and fc00::/7)", [
        { addr: "10.0.0.0", want: true },
        { addr: "10.255.255.255", want: true },
        { addr: "172.16.0.0", want: true },
        { addr: "172.31.255.255", want: true },
        { addr: "192.168.0.0", want: true },
        { addr: "192.168.255.255", want: true },
        { addr: "fc00::", want: true },
        { addr: "fd12:3456:789a::1", want: true },
        { addr: "9.255.255.255", want: false },
        { addr: "11.0.0.0", want: false },
        { addr: "172.15.255.255", want: false },
        { addr: "172.32.0.0", want: false },
        { addr: "192.167.255.255", want: false },
        { addr: "192.169.0.0", want: false },
        { addr: "fbff::1", want: false },
        { addr: "fe00::1", want: false },
        { addr: "8.8.8.8", want: false },
    ], (a, row) => {
        a.expect(isPrivate(row.addr)).toBe(row.want);
    });

    t.it("rejects malformed inputs and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => isPrivate(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => isPrivate(x));
        verify.prototypeIntegrity(a, () => { isPrivate("10.0.0.1"); });
    });
});

m.fn("isMulticast", (t) => {
    t.param("multicast matrix (224.0.0.0/4 and ff00::/8)", [
        { addr: "224.0.0.0", want: true },
        { addr: "224.0.0.1", want: true },
        { addr: "239.255.255.255", want: true },
        { addr: "ff00::", want: true },
        { addr: "ff02::1", want: true },
        { addr: "ffff:ffff::1", want: true },
        { addr: "223.255.255.255", want: false },
        { addr: "240.0.0.0", want: false },
        { addr: "feff::1", want: false },
        { addr: "127.0.0.1", want: false },
    ], (a, row) => {
        a.expect(isMulticast(row.addr)).toBe(row.want);
    });

    t.it("rejects malformed inputs and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => isMulticast(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => isMulticast(x));
        verify.prototypeIntegrity(a, () => { isMulticast("224.0.0.1"); });
    });
});

m.fn("isUnspecified", (t) => {
    t.param("unspecified matrix (0.0.0.0 and ::)", [
        { addr: "0.0.0.0", want: true },
        { addr: "::", want: true },
        { addr: "0:0:0:0:0:0:0:0", want: true },
        { addr: "0.0.0.1", want: false },
        { addr: "::1", want: false },
        { addr: "::ffff:0.0.0.0", want: false },
    ], (a, row) => {
        a.expect(isUnspecified(row.addr)).toBe(row.want);
    });

    t.it("rejects malformed inputs and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => isUnspecified(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => isUnspecified(x));
        verify.prototypeIntegrity(a, () => { isUnspecified("0.0.0.0"); });
    });
});

m.fn("isLinkLocalUnicast", (t) => {
    t.param("link-local unicast matrix (169.254.0.0/16 and fe80::/10)", [
        { addr: "169.254.0.0", want: true },
        { addr: "169.254.1.2", want: true },
        { addr: "169.254.255.255", want: true },
        { addr: "fe80::", want: true },
        { addr: "fe80::1", want: true },
        { addr: "febf:ffff::1", want: true },
        { addr: "169.253.255.255", want: false },
        { addr: "169.255.0.0", want: false },
        { addr: "fe7f::1", want: false },
        { addr: "fec0::1", want: false },
    ], (a, row) => {
        a.expect(isLinkLocalUnicast(row.addr)).toBe(row.want);
    });

    t.it("rejects malformed inputs and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => isLinkLocalUnicast(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => isLinkLocalUnicast(x));
        verify.prototypeIntegrity(a, () => { isLinkLocalUnicast("fe80::1"); });
    });
});

m.fn("isGlobalUnicast", (t) => {
    t.param("global unicast matrix", [
        { addr: "8.8.8.8", want: true },
        { addr: "1.1.1.1", want: true },
        { addr: "10.0.0.1", want: true },
        { addr: "2001:db8::1", want: true },
        { addr: "fc00::1", want: true },
        { addr: "0.0.0.0", want: false },
        { addr: "::", want: false },
        { addr: "127.0.0.1", want: false },
        { addr: "::1", want: false },
        { addr: "224.0.0.1", want: false },
        { addr: "ff02::1", want: false },
        { addr: "169.254.1.1", want: false },
        { addr: "fe80::1", want: false },
    ], (a, row) => {
        a.expect(isGlobalUnicast(row.addr)).toBe(row.want);
    });

    t.it("rejects malformed inputs and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => isGlobalUnicast(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => isGlobalUnicast(x));
        verify.prototypeIntegrity(a, () => { isGlobalUnicast("8.8.8.8"); });
    });
});

m.fn("isLinkLocalMulticast", (t) => {
    t.param("link-local multicast matrix (224.0.0.0/24 and ff02::/16)", [
        { addr: "224.0.0.0", want: true },
        { addr: "224.0.0.251", want: true },
        { addr: "224.0.0.255", want: true },
        { addr: "ff02::1", want: true },
        { addr: "ff02::fb", want: true },
        { addr: "224.0.1.0", want: false },
        { addr: "239.0.0.1", want: false },
        { addr: "ff01::1", want: false },
        { addr: "ff05::1", want: false },
        { addr: "127.0.0.1", want: false },
    ], (a, row) => {
        a.expect(isLinkLocalMulticast(row.addr)).toBe(row.want);
    });

    t.it("rejects malformed inputs and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => isLinkLocalMulticast(bad), MALFORMED_ADDRS, TypeError);
        verify.hostileArgs(a, (x) => isLinkLocalMulticast(x));
        verify.prototypeIntegrity(a, () => { isLinkLocalMulticast("ff02::1"); });
    });
});

// ============================================================================
// Prefix Class
// ============================================================================

m.cls("Prefix", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs compiled IPv4 and IPv6 prefixes with masked, bits, and isIPv4 properties", (a) => {
            const p4 = new Prefix("192.168.1.99/24");
            a.expect(p4).toBeInstanceOf(Prefix);
            a.expect(p4.masked).toBe("192.168.1.0");
            a.expect(p4.bits).toBe(24);
            a.expect(p4.isIPv4).toBe(true);

            const p6 = new Prefix("2001:0DB8:ABCD::DEAD/48");
            a.expect(p6).toBeInstanceOf(Prefix);
            a.expect(p6.masked).toBe("2001:db8:abcd::");
            a.expect(p6.bits).toBe(48);
            a.expect(p6.isIPv4).toBe(false);

            const p0 = new Prefix("0.0.0.0/0");
            a.expect(p0.masked).toBe("0.0.0.0");
            a.expect(p0.bits).toBe(0);
            a.expect(p0.isIPv4).toBe(true);

            const p128 = new Prefix("::1/128");
            a.expect(p128.masked).toBe("::1");
            a.expect(p128.bits).toBe(128);
            a.expect(p128.isIPv4).toBe(false);
        });

        t.it("requires new, rejects malformed CIDRs, hostile args, and preserves prototype integrity", (a) => {
            a.expect(() => Prefix("10.0.0.0/8")).toThrow(TypeError);
            verify.rejectsAll(a, (bad) => new Prefix(bad), MALFORMED_CIDRS, TypeError);
            verify.hostileArgs(a, (x) => new Prefix(x));
            verify.prototypeIntegrity(a, () => {
                const p = new Prefix("10.0.0.0/8");
                a.expect(p.bits).toBe(8);
            });
        });
    });

    c.fn("contains", (t) => {
        t.it("matches addresses inside prefix, returns false for unparseable strings, and agrees with contains()", (a) => {
            const p4 = new Prefix("10.20.0.0/16");
            a.expect(p4.contains("10.20.0.0")).toBe(true);
            a.expect(p4.contains("10.20.255.255")).toBe(true);
            a.expect(p4.contains("10.21.0.0")).toBe(false);
            a.expect(p4.contains("::ffff:10.20.0.1")).toBe(false);
            a.expect(p4.contains("not-an-ip")).toBe(false);
            a.expect(p4.contains("")).toBe(false);
            a.expect(p4.contains("10.20.0.1\0")).toBe(false);

            const p6 = new Prefix("2001:db8::/32");
            a.expect(p6.contains("2001:db8::1")).toBe(true);
            a.expect(p6.contains("2001:db9::1")).toBe(false);
            a.expect(p6.contains("10.20.0.1")).toBe(false);
            a.expect(p6.contains("garbage")).toBe(false);

            verify.differential(a, {
                gen: anyAddrGen,
                trials: 80,
                seed: 4601,
                impl: (addr) => p4.contains(addr),
                oracle: (addr) => contains("10.20.0.0/16", addr),
            });
        });

        t.it("handles hostile args", (a) => {
            const p = new Prefix("10.0.0.0/8");
            verify.hostileArgs(a, (x) => p.contains(x));
        });
    });

    c.fn("overlaps", (t) => {
        t.it("detects overlapping, disjoint, nested, and cross-family prefixes symmetrically", (a) => {
            const net8 = new Prefix("10.0.0.0/8");
            const net16 = new Prefix("10.1.0.0/16");
            const net16b = new Prefix("10.2.0.0/16");
            const all4 = new Prefix("0.0.0.0/0");
            const all6 = new Prefix("::/0");
            const v6a = new Prefix("2001:db8::/32");
            const v6b = new Prefix("2001:db8:1::/48");
            const v6c = new Prefix("2001:db9::/32");

            a.expect(net8.overlaps(net8)).toBe(true);
            a.expect(net8.overlaps(net16)).toBe(true);
            a.expect(net16.overlaps(net8)).toBe(true);
            a.expect(net16.overlaps(net16b)).toBe(false);
            a.expect(net16b.overlaps(net16)).toBe(false);
            a.expect(all4.overlaps(net16)).toBe(true);
            a.expect(all4.overlaps(all6)).toBe(false);
            a.expect(all6.overlaps(all4)).toBe(false);
            a.expect(v6a.overlaps(v6b)).toBe(true);
            a.expect(v6b.overlaps(v6a)).toBe(true);
            a.expect(v6a.overlaps(v6c)).toBe(false);
            a.expect(all6.overlaps(v6c)).toBe(true);
        });

        t.it("rejects non-Prefix arguments and hostile args", (a) => {
            const p = new Prefix("10.0.0.0/8");
            verify.rejectsAll(a, (bad) => p.overlaps(bad), [
                null, undefined, "10.0.0.0/8", 42, {}, [],
            ], TypeError);
            verify.hostileArgs(a, (x) => p.overlaps(x));
        });
    });

    c.fn("masked", (t) => {
        t.it("matches masked() across generated IPv4 and IPv6 prefixes", (a) => {
            verify.differential(a, {
                gen: cidrGen,
                trials: 60,
                seed: 4701,
                impl: (cidr) => new Prefix(cidr).masked,
                oracle: (cidr) => masked(cidr),
            });
        });
    });

    c.fn("bits", (t) => {
        t.it("matches parsePrefix().bits across generated IPv4 and IPv6 prefixes", (a) => {
            verify.differential(a, {
                gen: cidrGen,
                trials: 60,
                seed: 4702,
                impl: (cidr) => new Prefix(cidr).bits,
                oracle: (cidr) => parsePrefix(cidr).bits,
            });
        });
    });

    c.fn("isIPv4", (t) => {
        t.it("distinguishes IPv4 prefixes from IPv6 and 4-in-6 prefixes", (a) => {
            a.expect(new Prefix("10.0.0.0/8").isIPv4).toBe(true);
            a.expect(new Prefix("0.0.0.0/0").isIPv4).toBe(true);
            a.expect(new Prefix("::/0").isIPv4).toBe(false);
            a.expect(new Prefix("::ffff:10.0.0.0/104").isIPv4).toBe(false);
        });
    });
});

m.run();
