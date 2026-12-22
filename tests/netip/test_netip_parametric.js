// covers: contract dyna:netip.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as N from "dyna:netip";

const t = suite("netip-parametric");
const tr = createTracker("netip");

t.test("parseAddr, canonical, isValid, compareAddr, classification predicates", (a) => {
    const p4 = N.parseAddr("192.168.1.1");
    a.eq(p4.is4, true);
    a.eq(p4.is6, false);
    a.eq(p4.bytes.length, 4);
    a.eq(p4.string, "192.168.1.1");

    const p6 = N.parseAddr("2001:0db8:0000:0000::1");
    a.eq(p6.is4, false);
    a.eq(p6.is6, true);
    a.eq(p6.bytes.length, 16);
    a.eq(p6.string, "2001:db8::1");
    a.eq(N.canonical("2001:0DB8:0000:0000:0000:0000:0000:0001"), "2001:db8::1");
    a.eq(N.canonical("::ffff:192.0.2.1"), "::ffff:192.0.2.1");

    a.eq(N.isValid("127.0.0.1"), true);
    a.eq(N.isValid("::1"), true);
    a.eq(N.isValid("999.0.0.1"), false);
    a.eq(N.isValid("not-an-ip"), false);

    a.eq(N.compareAddr("10.0.0.1", "10.0.0.2"), -1);
    a.eq(N.compareAddr("255.255.255.255", "::"), -1, "IPv4 sorts before IPv6");
    a.eq(N.compareAddr("::1", "::1"), 0);
    a.eq(N.compareAddr("::2", "::1"), 1);

    a.eq(N.isLoopback("127.0.0.1"), true);
    a.eq(N.isLoopback("::1"), true);
    a.eq(N.isLoopback("8.8.8.8"), false);
    a.eq(N.isPrivate("10.1.2.3"), true);
    a.eq(N.isPrivate("172.16.0.1"), true);
    a.eq(N.isPrivate("192.168.0.1"), true);
    a.eq(N.isPrivate("fc00::1"), true);
    a.eq(N.isPrivate("8.8.8.8"), false);
    a.eq(N.isMulticast("224.0.0.1"), true);
    a.eq(N.isMulticast("ff02::1"), true);
    a.eq(N.isUnspecified("0.0.0.0"), true);
    a.eq(N.isUnspecified("::"), true);
    a.eq(N.isLinkLocalUnicast("169.254.1.1"), true);
    a.eq(N.isLinkLocalUnicast("fe80::1"), true);
    a.eq(N.isGlobalUnicast("8.8.8.8"), true);
    a.eq(N.isGlobalUnicast("2001:db8::1"), true);
    a.eq(N.isGlobalUnicast("127.0.0.1"), false);
    a.eq(N.isLinkLocalMulticast("224.0.0.251"), true);
    a.eq(N.isLinkLocalMulticast("ff02::1"), true);
    a.eq(N.isLinkLocalMulticast("239.0.0.1"), false);

    a.throws(() => N.parseAddr("invalid"), TypeError);
    a.throws(() => N.parsePrefix("10.0.0.1/33"), TypeError);
    a.throws(() => N.contains("bad", "1.2.3.4"), TypeError);
    a.throws(() => N.masked("bad"), TypeError);
    tr.hitN("edge", 32, "netip.core");
});

t.test("parsePrefix, contains, masked, Prefix class, and randomized CIDR invariants", (a) => {
    const pr = N.parsePrefix("192.168.1.55/24");
    a.eq(pr.bits, 24);
    a.eq(N.masked("192.168.1.55/24"), "192.168.1.0");
    a.eq(N.contains("192.168.1.0/24", "192.168.1.254"), true);
    a.eq(N.contains("192.168.1.0/24", "192.168.2.1"), false);

    const p4a = new N.Prefix("10.0.0.0/8");
    const p4b = new N.Prefix("10.20.0.0/16");
    const p4c = new N.Prefix("192.168.0.0/16");
    const p6a = new N.Prefix("2001:db8::/32");
    a.eq(p4a.masked, "10.0.0.0");
    a.eq(p4a.bits, 8);
    a.eq(p4a.isIPv4, true);
    a.eq(p6a.isIPv4, false);
    a.eq(p4a.contains("10.1.2.3"), true);
    a.eq(p4a.contains("not-an-ip"), false);
    a.eq(p4a.overlaps(p4b), true);
    a.eq(p4b.overlaps(p4a), true);
    a.eq(p4a.overlaps(p4c), false);
    a.eq(p4a.overlaps(p6a), false);
    tr.hitN("edge", 14, "Prefix");

    const rng = makeRng(3101);
    const iters = sanScale(180, 70);
    for (let i = 0; i < iters; i++) {
        const b0 = rng.int(256), b1 = rng.int(256), b2 = rng.int(256), b3 = rng.int(256);
        const ip = `${b0}.${b1}.${b2}.${b3}`;
        const parsed = N.parseAddr(ip);
        a.eq(parsed.string, ip);
        a.eq(parsed.bytes[0], b0);
        a.eq(parsed.bytes[3], b3);

        const bits = rng.range(0, 32);
        const cidr = `${ip}/${bits}`;
        const pfx = new N.Prefix(cidr);
        a.eq(pfx.bits, bits);
        a.eq(pfx.masked, N.masked(cidr));
        a.eq(pfx.contains(ip), true, "prefix always contains its own address");
        a.eq(pfx.contains(pfx.masked), true, "prefix always contains its masked network");
        a.eq(N.contains(cidr, ip), true);
        a.eq(pfx.overlaps(pfx), true);
        tr.hitN("random", 3, "netip.cidr");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
