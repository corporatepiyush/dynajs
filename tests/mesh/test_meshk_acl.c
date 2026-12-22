// covers: c:src/core/meshk/mk-acl.c -- mesh ACL compiler and packet filter against a reference model
/*
 * test_meshk_acl.c -- dyna:mesh identity ACLs (src/core/meshk/mk-acl.c): policy parse, per-node filter, packet verdicts.
 *  1. Hand cases: default deny, direction, ports and ranges, protocols, user vs tag vs group vs autogroup vs host vs CIDR
 *     selectors, tagged nodes never match user selectors, nested groups, every parse error with its message.
 *  2. Packet parser and verdicts: IPv4 and IPv6 (extension headers, fragments, truncation), TCP SYN-only filtering, UDP and
 *     ICMP echo return traffic through the flow table and its expiry.
 *  3. The oracle (src/fuzz/fuzz_mesh_acl.c: a string-level reference evaluator over random policies, nodes and packets)
 *     run on random and mutated inputs; filter blobs encode/decode canonically.
 */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../src/core/dyn-meshk.h"
#include "../lib/dyn-fuzzkit.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static int checks;
#define CHECK(c, ...) do { checks++; FK_CHECK(c, __VA_ARGS__); } while (0)

static mk_peer_t user_node(const char* user, const char* ip4, const char* ip6)
{
    mk_peer_t p;
    memset(&p, 0, sizeof p);
    p.user_n = (uint8_t)strlen(user);
    memcpy(p.user, user, p.user_n);
    inet_pton(AF_INET, ip4, p.ip4);
    inet_pton(AF_INET6, ip6, p.ip6);
    return p;
}

static mk_peer_t tag_node(const char* tag, const char* ip4)
{
    mk_peer_t p = user_node("", ip4, "fd6d:6573:6800::9");
    p.ntags = 1;
    snprintf(p.tag[0], sizeof p.tag[0], "%s", tag);
    return p;
}

static size_t pkt4(uint8_t* o, const mk_peer_t* s, const mk_peer_t* d, int proto, unsigned sport, unsigned dport, unsigned flags, unsigned icmp)
{
    size_t n = proto == 6 ? 40 : 28;
    memset(o, 0, 64);
    o[0] = 0x45;
    o[2] = 0;
    o[3] = (uint8_t)n;
    o[8] = 64;
    o[9] = (uint8_t)proto;
    memcpy(o + 12, s->ip4, 4);
    memcpy(o + 16, d->ip4, 4);
    o[20] = (uint8_t)(proto == 6 || proto == 17 ? sport >> 8 : icmp);
    o[21] = (uint8_t)sport;
    if (proto == 6 || proto == 17) {
        o[22] = (uint8_t)(dport >> 8);
        o[23] = (uint8_t)dport;
    } else {
        o[24] = (uint8_t)(sport >> 8);
        o[25] = (uint8_t)sport;
    }
    if (proto == 6) {
        o[32] = 0x50;
        o[33] = (uint8_t)flags;
    }
    return n;
}

static mk_policy_t* pol_of(const char* proto, const char* src, const char* dst)
{
    mk_policy_t* p = mk_policy_new();
    const char* g0[] = { "alice", "bob" };
    const char* g1[] = { "carol", "group:dev" };
    const char* own[] = { "group:dev" };
    const char* s[] = { src };
    const char* d[] = { dst };
    mk_policy_group(p, "group:dev", g0, 2);
    mk_policy_group(p, "group:ops", g1, 2);
    mk_policy_tag_owner(p, "tag:srv", own, 1);
    mk_policy_tag_owner(p, "tag:ci", own, 1);
    mk_policy_host(p, "db", "100.64.0.7");
    mk_policy_host(p, "lan", "10.0.0.0/8");
    if (mk_policy_rule(p, proto, s, 1, d, 1) || mk_policy_prepare(p)) {
        FK_CHECK(0, "pol_of(%s,%s,%s): %s", proto ? proto : "-", src, dst, mk_policy_errmsg(p));
        mk_policy_free(p);
        return NULL;
    }
    return p;
}

static int allows(const char* proto, const char* src, const char* dst, const mk_peer_t* a, const mk_peer_t* b, int pr, unsigned port)
{
    mk_policy_t* p = pol_of(proto, src, dst);
    mk_filter_t* f;
    int x, y;
    if (!p)
        return -1;
    x = mk_policy_allows(p, a, b, pr, port);
    mk_policy_filter(p, b, &f);
    y = mk_filter_allows(f, a, pr, port);
    CHECK(x == y, "policy and compiled filter disagree for %s -> %s", src, dst);
    mk_filter_free(f);
    mk_policy_free(p);
    return x;
}

static void t_selectors(void)
{
    mk_peer_t alice = user_node("alice", "100.64.0.1", "fd6d:6573:6800::1"), bob = user_node("bob", "100.64.0.2", "fd6d:6573:6800::2"),
              carol = user_node("carol", "100.64.0.3", "fd6d:6573:6800::3"), srv = tag_node("tag:srv", "100.64.0.7"), ci = tag_node("tag:ci", "100.64.0.8"),
              lan = user_node("zed", "10.1.2.3", "fd6d:6573:6800::5");
    CHECK(allows(NULL, "alice", "tag:srv:22", &alice, &srv, 6, 22) == 1, "user -> tag");
    CHECK(allows(NULL, "alice", "tag:srv:22", &bob, &srv, 6, 22) == 0, "other user");
    CHECK(allows(NULL, "alice", "tag:srv:22", &alice, &srv, 6, 23) == 0, "other port");
    CHECK(allows(NULL, "alice", "tag:srv:22", &srv, &alice, 6, 22) == 0, "no reverse direction");
    CHECK(allows(NULL, "alice", "tag:srv:22", &alice, &ci, 6, 22) == 0, "other tag");
    CHECK(allows(NULL, "group:dev", "tag:srv:*", &bob, &srv, 17, 9999) == 1, "group member, all ports");
    CHECK(allows(NULL, "group:dev", "tag:srv:*", &carol, &srv, 17, 9999) == 0, "non member");
    CHECK(allows(NULL, "group:ops", "tag:srv:80", &alice, &srv, 6, 80) == 1, "nested group");
    CHECK(allows(NULL, "tag:ci", "alice:443", &ci, &alice, 6, 443) == 1, "tag -> user");
    CHECK(allows(NULL, "tag:ci", "alice:443", &srv, &alice, 6, 443) == 0, "tag mismatch");
    CHECK(allows(NULL, "alice", "alice:1", &alice, &srv, 6, 1) == 0, "user selector never matches a tagged node");
    CHECK(allows(NULL, "tag:srv", "tag:ci:*", &srv, &ci, 6, 1) == 1, "tag -> tag");
    CHECK(allows(NULL, "*", "tag:srv:22", &lan, &srv, 6, 22) == 1, "star source");
    CHECK(allows(NULL, "autogroup:member", "tag:srv:22", &lan, &srv, 6, 22) == 1, "autogroup:member");
    CHECK(allows(NULL, "autogroup:member", "tag:srv:22", &ci, &srv, 6, 22) == 0, "member excludes tagged");
    CHECK(allows(NULL, "autogroup:tagged", "alice:22", &ci, &alice, 6, 22) == 1, "autogroup:tagged");
    CHECK(allows(NULL, "autogroup:tagged", "alice:22", &bob, &alice, 6, 22) == 0, "tagged excludes members");
    CHECK(allows(NULL, "db", "alice:22", &srv, &alice, 6, 22) == 1, "host alias source");
    CHECK(allows(NULL, "lan", "alice:22", &lan, &alice, 6, 22) == 1, "host cidr source");
    CHECK(allows(NULL, "lan", "alice:22", &bob, &alice, 6, 22) == 0, "host cidr mismatch");
    CHECK(allows(NULL, "10.0.0.0/8", "alice:22", &lan, &alice, 6, 22) == 1, "cidr literal source");
    CHECK(allows(NULL, "bob", "100.64.0.1:22", &bob, &alice, 6, 22) == 1, "ip destination");
    CHECK(allows(NULL, "bob", "100.64.0.0/29:22", &bob, &alice, 6, 22) == 1, "cidr destination");
    CHECK(allows(NULL, "bob", "100.64.0.0/32:22", &bob, &alice, 6, 22) == 0, "cidr destination miss");
    {
        mk_peer_t far = user_node("far", "100.64.0.9", "fd6d:6573:6800::9");
        CHECK(allows(NULL, "bob", "100.64.0.0/29:22", &bob, &far, 6, 22) == 0 && allows(NULL, "bob", "100.64.0.0/28:22", &bob, &far, 6, 22) == 1, "partial-byte prefix");
    }
    CHECK(allows(NULL, "bob", "[fd6d:6573:6800::/48]:22", &bob, &alice, 6, 22) == 1, "v6 cidr destination");
    CHECK(allows(NULL, "fd6d:6573:6800::2", "alice:22", &bob, &alice, 6, 22) == 1, "v6 literal source");
    CHECK(allows(NULL, "bob", "alice:22,80,1000-2000", &bob, &alice, 6, 1500) == 1, "range hit");
    CHECK(allows(NULL, "bob", "alice:22,80,1000-2000", &bob, &alice, 6, 2001) == 0, "range miss");
    CHECK(allows(NULL, "bob", "alice:22,80,1000-2000", &bob, &alice, 6, 999) == 0, "range low miss");
    CHECK(allows(NULL, "bob", "alice:0-65535", &bob, &alice, 6, 0) == 1, "full range");
    CHECK(allows("tcp", "bob", "alice:*", &bob, &alice, 17, 5) == 0, "tcp rule vs udp");
    CHECK(allows("tcp", "bob", "alice:*", &bob, &alice, 6, 5) == 1, "tcp rule vs tcp");
    CHECK(allows("udp", "bob", "alice:*", &bob, &alice, 17, 5) == 1, "udp rule");
    CHECK(allows("icmp", "bob", "alice:*", &bob, &alice, 1, 0) == 1 && allows("icmp", "bob", "alice:*", &bob, &alice, 58, 0) == 1, "icmp covers v4 and v6");
    CHECK(allows("icmp", "bob", "alice:*", &bob, &alice, 6, 22) == 0, "icmp rule vs tcp");
    CHECK(allows(NULL, "bob", "alice:*", &bob, &alice, 47, 0) == 0, "any does not include GRE");
    CHECK(allows("47", "bob", "alice:*", &bob, &alice, 47, 0) == 1, "numeric protocol");
    CHECK(allows("*", "bob", "alice:*", &bob, &alice, 1, 0) == 1, "star protocol");
}

static void t_errors(void)
{
    static const struct {
        const char* proto;
        const char* src;
        const char* dst;
        const char* want;
    } E[] = {
        { NULL, "group:nope", "alice:22", "undefined group:nope" },
        { NULL, "tag:nope", "alice:22", "undefined tag:nope" },
        { NULL, "alice", "alice", "destination needs selector:ports" },
        { NULL, "alice", "alice:", "destination needs selector:ports" },
        { NULL, "alice", "alice:0-", "bad ports" },
        { NULL, "alice", "alice:5-2", "bad ports" },
        { NULL, "alice", "alice:70000", "bad ports" },
        { NULL, "alice", "alice:1,2,3,4,5,6,7,8,9", "bad ports" },
        { NULL, "alice", "alice:22,", "bad ports" },
        { NULL, "alice", "alice:a", "bad ports" },
        { NULL, "autogroup:admin", "alice:22", "bad selector" },
        { NULL, "a:b", "alice:22", "bad selector" },
        { NULL, "al*ce", "alice:22", "bad selector" },
        { "bogus", "alice", "alice:22", "bad protocol" },
        { "0", "alice", "alice:22", "bad protocol" },
        { "256", "alice", "alice:22", "bad protocol" },
        { NULL, "alice", "[::1:22", "destination needs" },
        { NULL, "alice", "[zz]:22", "destination needs" },
    };
    unsigned i;
    for (i = 0; i < sizeof E / sizeof E[0]; i++) {
        mk_policy_t* p = mk_policy_new();
        const char* own[] = { "alice" };
        const char* s[1], *d[1];
        int rc;
        s[0] = E[i].src;
        d[0] = E[i].dst;
        mk_policy_tag_owner(p, "tag:srv", own, 1);
        rc = mk_policy_rule(p, E[i].proto, s, 1, d, 1);
        if (rc == 0)
            rc = mk_policy_prepare(p);
        CHECK(rc != 0 && strstr(mk_policy_errmsg(p), E[i].want) != NULL, "case %u (%s -> %s): rc %d msg '%s'", i, E[i].src, E[i].dst, rc, mk_policy_errmsg(p));
        mk_policy_free(p);
    }
    {
        mk_policy_t* p = mk_policy_new();
        const char* a[] = { "group:b" }, *b[] = { "group:a" }, *s[] = { "group:a" }, *d[] = { "alice:1" };
        CHECK(mk_policy_group(p, "group:a", a, 1) == 0 && mk_policy_group(p, "group:b", b, 1) == 0, "cyclic groups define");
        CHECK(mk_policy_rule(p, NULL, s, 1, d, 1) == 0 && mk_policy_prepare(p) != 0 && strstr(mk_policy_errmsg(p), "too deep"), "cyclic groups rejected: %s", mk_policy_errmsg(p));
        CHECK(mk_policy_group(p, "group:a", a, 1) != 0, "duplicate group");
        CHECK(mk_policy_group(p, "grp:a", a, 1) != 0 && mk_policy_group(p, "group:", a, 1) != 0, "bad group names");
        CHECK(mk_policy_host(p, "x", "300.1.1.1") != 0 && mk_policy_host(p, "x", "10.0.0.0/33") != 0 && mk_policy_host(p, "x", "10.0.0.0/") != 0 && mk_policy_host(p, "x", "10.0.0.0/08") != 0, "bad host cidr");
        CHECK(mk_policy_tag_owner(p, "srv", a, 1) != 0, "tag needs the tag: prefix");
        mk_policy_free(p);
    }
    {
        mk_policy_t* p = mk_policy_new();
        mk_peer_t a = user_node("alice", "100.64.0.1", "fd6d:6573:6800::1");
        CHECK(mk_policy_allows(p, &a, &a, 6, 22) == 0, "unprepared policy allows");
        CHECK(mk_policy_prepare(p) == 0 && mk_policy_allows(p, &a, &a, 6, 22) == 0 && !mk_policy_visible(p, &a, &a), "empty policy denies all");
        mk_policy_free(p);
    }
    {
        mk_policy_t* p = mk_policy_new();
        char big[16][16];
        const char* src[MK_ACL_MAX_SEL + 1];
        const char* d[1] = { "alice:1" };
        unsigned i2;
        (void)big;
        for (i2 = 0; i2 < MK_ACL_MAX_SEL + 1; i2++)
            src[i2] = "alice";
        CHECK(mk_policy_rule(p, NULL, src, MK_ACL_MAX_SEL + 1, d, 1) != 0, "257 sources");
        CHECK(mk_policy_rule(p, NULL, src, MK_ACL_MAX_SEL, d, 1) == 0, "256 sources");
        mk_policy_free(p);
    }
    {
        mk_policy_t* p = mk_policy_new();
        static const char* names[4] = { "group:g0", "group:g1", "group:g2", "group:g3" };
        const char* mem[256];
        static const char* s[1] = { "group:g0" };
        static const char* d[1] = { "*:1" };
        int i, j;
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 256; j++)
                mem[j] = names[i + 1];
            mk_policy_group(p, names[i], mem, 256);
        }
        mk_policy_group(p, names[3], mem, 0);
        mk_policy_rule(p, NULL, s, 1, d, 1);
        CHECK(mk_policy_prepare(p) == MK_E_LIMIT, "16 million empty group expansions were walked");
        mk_policy_free(p);
    }
}

static void t_packets(void)
{
    mk_peer_t a = user_node("alice", "100.64.0.1", "fd6d:6573:6800::1"), b = user_node("bob", "100.64.0.2", "fd6d:6573:6800::2");
    mk_policy_t* p = pol_of("tcp", "alice", "bob:22");
    mk_policy_t* pu = pol_of("udp", "alice", "bob:53");
    mk_policy_t* pi = pol_of("icmp", "alice", "bob:*");
    mk_filter_t *f, *fu, *fi;
    uint8_t pk[128];
    size_t n;
    mk_pkt_t t;
    mk_policy_filter(p, &b, &f);
    mk_policy_filter(pu, &b, &fu);
    mk_policy_filter(pi, &b, &fi);
    n = pkt4(pk, &a, &b, 6, 4000, 22, 0x02, 0);
    CHECK(mk_pkt_parse(pk, n, &t) == 0 && t.proto == 6 && t.sport == 4000 && t.dport == 22 && t.tcp_flags == 2 && !t.v6, "tcp parse");
    CHECK(mk_filter_in(f, pk, n, &a, 0) == 1, "syn to an allowed port");
    n = pkt4(pk, &b, &b, 6, 4000, 22, 0x02, 0);
    CHECK(mk_filter_in(f, pk, n, &b, 0) == 0, "syn from a user without a rule");
    n = pkt4(pk, &a, &b, 6, 4000, 23, 0x02, 0);
    CHECK(mk_filter_in(f, pk, n, &a, 0) == 0, "syn to a closed port");
    n = pkt4(pk, &a, &b, 6, 4000, 23, 0x12, 0);
    CHECK(mk_filter_in(f, pk, n, &a, 0) == 1, "syn-ack passes (return traffic)");
    n = pkt4(pk, &b, &b, 6, 4000, 23, 0x10, 0);
    CHECK(mk_filter_in(f, pk, n, &b, 0) == 1, "established segment passes");
    n = pkt4(pk, &a, &b, 17, 4000, 22, 0, 0);
    CHECK(mk_filter_in(f, pk, n, &a, 0) == 0, "udp under a tcp rule");
    CHECK(mk_filter_in(f, pk, 0, &a, 0) == 0 && mk_filter_in(f, pk, 19, &a, 0) == 0 && mk_filter_in(f, pk, 27, &a, 0) == 0, "short packets");
    pk[0] = 0x55;
    CHECK(mk_filter_in(f, pk, n, &a, 0) == 0, "bad ihl");
    n = pkt4(pk, &a, &b, 17, 4000, 53, 0, 0);
    pk[3] = 0xFF;
    CHECK(mk_pkt_parse(pk, n, &t) != 0, "total length past the buffer");
    n = pkt4(pk, &a, &b, 17, 4000, 53, 0, 0);
    pk[6] = 0x00;
    pk[7] = 0x08;
    CHECK(mk_pkt_parse(pk, n, &t) == 0 && t.frag == 2 && mk_filter_in(fu, pk, n, &a, 0) == 0, "non-first fragment dropped");
    n = pkt4(pk, &a, &b, 17, 4000, 53, 0, 0);
    CHECK(mk_filter_in(fu, pk, n, &a, 0) == 1, "udp to an allowed port");
    n = pkt4(pk, &b, &a, 17, 53, 4000, 0, 0);
    CHECK(mk_filter_in(fu, pk, n, &b, 0) == 0, "udp reply without a flow");
    {
        uint8_t out[64];
        size_t on = pkt4(out, &b, &a, 17, 4000, 5000, 0, 0);
        mk_filter_out(fu, out, on, 1000);
        n = pkt4(pk, &a, &b, 17, 5000, 4000, 0, 0);
        CHECK(mk_filter_in(fu, pk, n, &a, 1500) == 1, "udp reply through the flow table");
        CHECK(mk_filter_in(fu, pk, n, &a, 1000 + 30001) == 0, "udp flow expired");
        n = pkt4(pk, &a, &b, 17, 5001, 4000, 0, 0);
        CHECK(mk_filter_in(fu, pk, n, &a, 1500) == 0, "udp reply from another port");
        n = pkt4(pk, &b, &b, 17, 5000, 4000, 0, 0);
        CHECK(mk_filter_in(fu, pk, n, &b, 1500) == 0, "udp reply from another host");
    }
    n = pkt4(pk, &a, &b, 1, 7, 0, 0, 8);
    CHECK(mk_filter_in(fi, pk, n, &a, 0) == 1, "echo request");
    n = pkt4(pk, &b, &b, 1, 7, 0, 0, 8);
    CHECK(mk_filter_in(fi, pk, n, &b, 0) == 0, "echo request from a user without a rule");
    n = pkt4(pk, &a, &b, 1, 7, 0, 0, 8);
    n = pkt4(pk, &a, &b, 1, 7, 0, 0, 0);
    CHECK(mk_filter_in(fi, pk, n, &a, 0) == 0, "unsolicited echo reply");
    {
        uint8_t out[64];
        size_t on = pkt4(out, &b, &a, 1, 7, 0, 0, 8);
        mk_filter_out(fi, out, on, 100);
        CHECK(mk_filter_in(fi, pk, n, &a, 200) == 1, "echo reply to our request");
        n = pkt4(pk, &a, &b, 1, 8, 0, 0, 0);
        CHECK(mk_filter_in(fi, pk, n, &a, 200) == 0, "echo reply with another id");
    }
    n = pkt4(pk, &a, &b, 1, 0, 0, 0, 3);
    CHECK(mk_filter_in(fi, pk, n, &a, 0) == 1, "icmp error passes");
    n = pkt4(pk, &a, &b, 1, 0, 0, 0, 13);
    CHECK(mk_filter_in(fi, pk, n, &a, 0) == 0, "icmp timestamp dropped");
    {
        uint8_t v6[80];
        memset(v6, 0, sizeof v6);
        v6[0] = 0x60;
        v6[4] = 0;
        v6[5] = 28;
        v6[6] = 0;
        v6[7] = 64;
        memcpy(v6 + 8, a.ip6, 16);
        memcpy(v6 + 24, b.ip6, 16);
        v6[40] = 17;
        v6[41] = 0;
        v6[48] = 0x0F;
        v6[49] = 0xA0;
        v6[50] = 0;
        v6[51] = 53;
        CHECK(mk_pkt_parse(v6, 76, &t) == 0 && t.v6 && t.proto == 17 && t.dport == 53, "v6 hop-by-hop then udp");
        CHECK(mk_filter_in(fu, v6, 76, &a, 0) == 1, "v6 udp allowed");
        v6[40] = 44;
        CHECK(mk_pkt_parse(v6, 76, &t) == 0, "fragment header parses");
        v6[40] = 0;
        v6[41] = 200;
        CHECK(mk_pkt_parse(v6, 76, &t) != 0, "extension header past the end");
        v6[0] = 0x70;
        CHECK(mk_pkt_parse(v6, 76, &t) != 0, "bad version");
        /* offset 8, then bytes that look like a first fragment header and a udp datagram: all of it is fragment data */
        memset(v6, 0, sizeof v6);
        v6[0] = 0x60;
        v6[5] = 36;
        v6[6] = 44;
        memcpy(v6 + 8, a.ip6, 16);
        memcpy(v6 + 24, b.ip6, 16);
        v6[40] = 44;
        v6[43] = 0x08;
        v6[48] = 17;
        v6[51] = 0x01;
        v6[59] = 53;
        CHECK(mk_pkt_parse(v6, 76, &t) == 0 && t.frag == 2 && mk_filter_in(fu, v6, 76, &a, 0) == 0, "a second fragment header cannot undo a non-first fragment");
    }
    mk_filter_free(f);
    mk_filter_free(fu);
    mk_filter_free(fi);
    mk_policy_free(p);
    mk_policy_free(pu);
    mk_policy_free(pi);
    {
        mk_filter_t* all;
        CHECK(mk_policy_filter_allow_all(&all) == 0, "allow all");
        n = pkt4(pk, &a, &b, 17, 1, 2, 0, 0);
        CHECK(mk_filter_in(all, pk, n, &a, 0) == 1 && mk_filter_in(all, pk, 5, &a, 0) == 0, "allow-all verdict still rejects garbage");
        mk_filter_free(all);
    }
}

static void t_blobs(void)
{
    fk_rng_t r = fk_stream("blobs");
    unsigned long it, N = fk_iters(3000);
    uint8_t b[2048];
    for (it = 0; it < N; it++) {
        size_t n = fk_size(&r, sizeof b);
        mk_filter_t* f;
        fk_bytes(&r, b, n);
        if (n > 2 && fk_chance(&r, 70)) {
            b[0] = 0;
            b[1] = (uint8_t)fk_below(&r, 3);
        }
        if (mk_filter_decode(b, n, &f) == 0) {
            uint8_t o[2048];
            int k = mk_filter_encode(f, o, sizeof o);
            CHECK(k == (int)n && !memcmp(o, b, n), "filter blob not canonical");
            CHECK(mk_filter_encode(f, o, n ? n - 1 : 0) < 0, "encode into a short buffer");
            mk_filter_free(f);
        }
    }
}

static void t_oracle(void)
{
    fk_rng_t r = fk_stream("oracle");
    unsigned long it, N = fk_iters(1500);
    uint8_t b[600];
    for (it = 0; it < N; it++) {
        size_t n = 100 + fk_below(&r, 500);
        fk_bytes(&r, b, n);
        LLVMFuzzerTestOneInput(b, n);
        if (it % 3 == 0) {
            fk_mutate(&r, b, n, 1 + fk_below(&r, 3));
            LLVMFuzzerTestOneInput(b, n);
        }
    }
}

/* the sender's address is part of its identity: a packet claiming another source is dropped */
static void t_spoof(void)
{
    mk_peer_t alice = user_node("alice", "100.64.0.1", "fd6d:6573:6800::1"), bob = user_node("bob", "100.64.0.2", "fd6d:6573:6800::2"), srv = tag_node("tag:srv", "100.64.0.7");
    mk_policy_t* p = pol_of(NULL, "alice", "tag:srv:22");
    mk_policy_t* none = mk_policy_new();
    mk_filter_t *f = NULL, *fa = NULL, *all = NULL;
    uint8_t pk[64];
    size_t n;
    CHECK(mk_policy_filter(p, &srv, &f) == 0 && mk_policy_prepare(none) == 0 && mk_policy_filter(none, &alice, &fa) == 0 && mk_policy_filter_allow_all(&all) == 0, "filters");
    n = pkt4(pk, &alice, &srv, 6, 4000, 22, 2, 0);
    CHECK(mk_filter_in(f, pk, n, &alice, 0) == 1, "own address");
    n = pkt4(pk, &bob, &srv, 6, 4000, 22, 2, 0);
    CHECK(mk_filter_in(f, pk, n, &alice, 0) == 0, "alice sends from bob's address");
    CHECK(mk_filter_in(all, pk, n, &alice, 0) == 0, "allow-all accepts a spoofed source");
    n = pkt4(pk, &alice, &bob, 17, 1000, 53, 0, 0);
    mk_filter_out(fa, pk, n, 100);
    n = pkt4(pk, &bob, &alice, 17, 53, 1000, 0, 0);
    CHECK(mk_filter_in(fa, pk, n, &srv, 200) == 0, "a third peer rides the flow to bob");
    CHECK(mk_filter_in(fa, pk, n, &bob, 200) == 1, "bob's reply");
    mk_filter_free(f);
    mk_filter_free(fa);
    mk_filter_free(all);
    mk_policy_free(p);
    mk_policy_free(none);
}

static void t_typos(void)
{
    static const char* bad[] = { "10.0.0.0/33:1", "10.0.0.0/:1", "10.0.0.256:1", "1.2.3:1", "10.0.0.1/08:1", "host/24:1", "10.0.0.0.0:1", "100.64.0.:1" };
    size_t i;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        mk_policy_t* p = mk_policy_new();
        const char* s[1] = { "alice" };
        const char* d[1] = { bad[i] };
        CHECK(mk_policy_rule(p, NULL, s, 1, d, 1) != 0 || mk_policy_prepare(p) != 0, "mistyped address '%s' accepted as a user name", bad[i]);
        mk_policy_free(p);
    }
    {
        mk_policy_t* p = mk_policy_new();
        static const char* inner[1] = { "alice" };
        static const char* mid[1] = { "group:inner" };
        static const char* outer[1] = { "group:mid" };
        static const char* a[1] = { "group:a" };
        static const char* b[1] = { "group:b" };
        mk_policy_group(p, "group:inner", inner, 1);
        mk_policy_group(p, "group:mid", mid, 1);
        mk_policy_tag_owner(p, "tag:srv", outer, 1);
        CHECK(mk_policy_tag_ok(p, "alice", "tag:srv") == 1, "a nested group owner is not recognised");
        CHECK(mk_policy_tag_ok(p, "bob", "tag:srv") == 0, "a non member owns the tag");
        mk_policy_group(p, "group:a", b, 1);
        mk_policy_group(p, "group:b", a, 1);
        mk_policy_tag_owner(p, "tag:x", a, 1);
        CHECK(mk_policy_tag_ok(p, "alice", "tag:x") == 0, "a group cycle owns a tag");
        mk_policy_free(p);
    }
}

int main(void)
{
    fk_init("test_meshk_acl");
    if (fk_only("selectors"))
        t_selectors();
    if (fk_only("errors"))
        t_errors();
    if (fk_only("packets"))
        t_packets();
    if (fk_only("blobs"))
        t_blobs();
    if (fk_only("oracle"))
        t_oracle();
    if (fk_only("spoof"))
        t_spoof();
    if (fk_only("typos"))
        t_typos();
    printf("test_meshk_acl: %d checks\n", checks);
    return fk_done("test_meshk_acl");
}
