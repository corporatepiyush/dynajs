#include "core/dyn-meshk.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_mesh_acl: oracle failed at line %d\n", line);
    abort();
}

typedef struct {
    const uint8_t* p;
    size_t n, i;
} in_t;

static unsigned take(in_t* in)
{
    return in->i < in->n ? in->p[in->i++] : 0;
}

static unsigned below(in_t* in, unsigned m)
{
    return m ? take(in) % m : 0;
}

static const char* const USERS[] = { "alice", "bob", "carol", "dave", "erin@x.io", "f" };
static const char* const GROUPS[] = { "group:g0", "group:g1", "group:g2", "group:g3" };
static const char* const TAGS[] = { "tag:t0", "tag:t1", "tag:t2", "tag:t3" };
static const char* const HOSTS[] = { "h0", "h1", "h2" };
static const char* const HCIDR[] = { "100.64.0.0/10", "100.64.1.0/24", "100.64.0.7", "fd6d:6573:6800::/48", "10.0.0.0/8", "0.0.0.0/0", "100.64.0.0/29" };
static const char* const LITS[] = { "100.64.1.0/24", "10.0.0.0/8", "100.64.0.5", "fd6d:6573:6800::/112", "::/0" };
static const char* const AG[] = { "*", "autogroup:member", "autogroup:tagged" };
static const char* const PORTS[] = { "*", "22", "80,443", "1000-2000", "53,1-10", "0-65535", "65535" };
static const char* const PROTOS[] = { NULL, "tcp", "udp", "icmp", "6", "17", "58", "47" };
static const int PROTO_N[] = { 0, 6, 17, 1, 6, 17, 58, 47 };
enum { NU = 6, NG = 4, NT = 4, NH = 3, NR = 6 };

typedef struct {
    int ng_mem[NG][NU + NG];
    int tag_owner[NT][NU + NG];
    int host_c[NH];
    int nrules;
    int proto[NR];
    int nsrc[NR], ndst[NR];
    char src[NR][3][40];
    char dst[NR][3][64];
} model_t;

static mk_peer_t mkpeer(in_t* in, int id)
{
    mk_peer_t p;
    memset(&p, 0, sizeof p);
    p.id = (uint32_t)id;
    if (below(in, 3) == 0) {
        p.ntags = (uint8_t)(1 + below(in, 2));
        snprintf(p.tag[0], sizeof p.tag[0], "%s", TAGS[below(in, NT)]);
        snprintf(p.tag[1], sizeof p.tag[1], "%s", TAGS[below(in, NT)]);
    } else {
        const char* u = USERS[below(in, NU)];
        p.user_n = (uint8_t)strlen(u);
        memcpy(p.user, u, p.user_n);
    }
    p.ip4[0] = below(in, 4) ? 100 : 10;
    p.ip4[1] = p.ip4[0] == 100 ? 64 : 0;
    p.ip4[2] = (uint8_t)below(in, 3);
    p.ip4[3] = (uint8_t)(id + 16 * below(in, 4));
    inet_pton(AF_INET6, below(in, 4) ? "fd6d:6573:6800::" : "2001:db8::", p.ip6);
    p.ip6[15] = (uint8_t)id;
    return p;
}

static int cidr_match_ref(const char* cidr, const mk_peer_t* p)
{
    char buf[64];
    const char* sl = strchr(cidr, '/');
    struct in6_addr a6, q6;
    struct in_addr a4, q4;
    int pf, i;
    size_t an = sl ? (size_t)(sl - cidr) : strlen(cidr);
    memcpy(buf, cidr, an);
    buf[an] = 0;
    if (inet_pton(AF_INET, buf, &a4) == 1) {
        uint32_t m, x, y;
        pf = sl ? (int)strtol(sl + 1, NULL, 10) : 32;
        m = pf == 0 ? 0 : 0xFFFFFFFFu << (32 - pf);
        memcpy(&q4, p->ip4, 4);
        x = ntohl(a4.s_addr);
        y = ntohl(q4.s_addr);
        return (x & m) == (y & m);
    }
    if (inet_pton(AF_INET6, buf, &a6) != 1)
        fz_die(__LINE__);
    pf = sl ? (int)strtol(sl + 1, NULL, 10) : 128;
    memcpy(&q6, p->ip6, 16);
    for (i = 0; i < pf; i++)
        if (((a6.s6_addr[i / 8] ^ q6.s6_addr[i / 8]) >> (7 - i % 8)) & 1)
            return 0;
    return 1;
}

static int user_in_group(const model_t* m, int g, const char* user)
{
    int k;
    for (k = 0; k < NU; k++)
        if (m->ng_mem[g][k] && strcmp(USERS[k], user) == 0)
            return 1;
    for (k = 0; k < g; k++)
        if (m->ng_mem[g][NU + k] && user_in_group(m, k, user))
            return 1;
    return 0;
}

static int sel_match(const model_t* m, const char* s, const mk_peer_t* p)
{
    int i;
    if (!strcmp(s, "*"))
        return 1;
    if (!strcmp(s, "autogroup:member"))
        return p->ntags == 0;
    if (!strcmp(s, "autogroup:tagged"))
        return p->ntags != 0;
    for (i = 0; i < NG; i++)
        if (!strcmp(s, GROUPS[i]))
            return p->ntags == 0 && user_in_group(m, i, p->user);
    for (i = 0; i < NT; i++)
        if (!strcmp(s, TAGS[i])) {
            unsigned k;
            for (k = 0; k < p->ntags; k++)
                if (!strcmp(p->tag[k], s))
                    return 1;
            return 0;
        }
    for (i = 0; i < NH; i++)
        if (!strcmp(s, HOSTS[i]))
            return cidr_match_ref(HCIDR[m->host_c[i]], p);
    for (i = 0; i < NU; i++)
        if (!strcmp(s, USERS[i]))
            return p->ntags == 0 && !strcmp(p->user, s);
    return cidr_match_ref(s, p);
}

static int ports_ref(const char* spec, unsigned port)
{
    const char* c = spec;
    if (!strcmp(spec, "*"))
        return 1;
    while (*c) {
        char* e;
        unsigned lo = (unsigned)strtoul(c, &e, 10), hi = lo;
        if (*e == '-')
            hi = (unsigned)strtoul(e + 1, &e, 10);
        if (port >= lo && port <= hi)
            return 1;
        c = *e == ',' ? e + 1 : e;
    }
    return 0;
}

static int proto_ref(int rp, int proto)
{
    if (rp == 0)
        return proto == 1 || proto == 6 || proto == 17 || proto == 58;
    if (rp == 1)
        return proto == 1 || proto == 58;
    return rp == proto;
}

static int ref_allows(const model_t* m, const mk_peer_t* a, const mk_peer_t* b, int proto, unsigned port)
{
    int r, i, j;
    for (r = 0; r < m->nrules; r++) {
        int srcok = 0;
        if (!proto_ref(PROTO_N[m->proto[r]], proto))
            continue;
        for (i = 0; i < m->nsrc[r]; i++)
            srcok |= sel_match(m, m->src[r][i], a);
        if (!srcok)
            continue;
        for (j = 0; j < m->ndst[r]; j++) {
            char sel[64];
            const char* d = m->dst[r][j];
            const char* ports;
            if (d[0] == '[') {
                const char* e = strchr(d, ']');
                memcpy(sel, d + 1, (size_t)(e - d - 1));
                sel[e - d - 1] = 0;
                ports = e + 2;
            } else {
                const char* c = strrchr(d, ':');
                memcpy(sel, d, (size_t)(c - d));
                sel[c - d] = 0;
                ports = c + 1;
            }
            if (sel_match(m, sel, b) && (proto != 6 && proto != 17 ? 1 : ports_ref(ports, port)))
                return 1;
        }
    }
    return 0;
}

static size_t build_pkt(uint8_t* o, const mk_peer_t* s, const mk_peer_t* d, int v6, int proto, unsigned sport, unsigned dport, unsigned flags, unsigned icmp)
{
    size_t l4 = v6 ? 40 : 20, n;
    memset(o, 0, 128);
    if (v6) {
        o[0] = 0x60;
        o[6] = (uint8_t)proto;
        o[7] = 64;
        memcpy(o + 8, s->ip6, 16);
        memcpy(o + 24, d->ip6, 16);
    } else {
        o[0] = 0x45;
        o[8] = 64;
        o[9] = (uint8_t)proto;
        memcpy(o + 12, s->ip4, 4);
        memcpy(o + 16, d->ip4, 4);
    }
    if (proto == 6) {
        o[l4] = (uint8_t)(sport >> 8);
        o[l4 + 1] = (uint8_t)sport;
        o[l4 + 2] = (uint8_t)(dport >> 8);
        o[l4 + 3] = (uint8_t)dport;
        o[l4 + 12] = 0x50;
        o[l4 + 13] = (uint8_t)flags;
        n = l4 + 20;
    } else if (proto == 17) {
        o[l4] = (uint8_t)(sport >> 8);
        o[l4 + 1] = (uint8_t)sport;
        o[l4 + 2] = (uint8_t)(dport >> 8);
        o[l4 + 3] = (uint8_t)dport;
        o[l4 + 5] = 8;
        n = l4 + 8;
    } else {
        o[l4] = (uint8_t)icmp;
        o[l4 + 4] = (uint8_t)(sport >> 8);
        o[l4 + 5] = (uint8_t)sport;
        n = l4 + 8;
    }
    if (v6) {
        o[4] = (uint8_t)((n - 40) >> 8);
        o[5] = (uint8_t)(n - 40);
    } else {
        o[2] = (uint8_t)(n >> 8);
        o[3] = (uint8_t)n;
    }
    return n;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    in_t in = { data, size, 0 };
    model_t m;
    mk_policy_t* pol = mk_policy_new();
    const char* mem[NU + NG];
    const char* src[3];
    const char* dst[3];
    mk_peer_t nodes[6];
    int nn, i, j, r, k;
    static const unsigned PS[] = { 0, 22, 80, 443, 1500, 2000, 2001, 65535 };
    static const int PP[] = { 6, 17, 1, 58, 47 };
    if (!pol)
        return 0;
    memset(&m, 0, sizeof m);
    for (i = 0; i < NG; i++) {
        int nm = 0;
        for (k = 0; k < NU; k++)
            if ((m.ng_mem[i][k] = below(&in, 3) == 0))
                mem[nm++] = USERS[k];
        for (k = 0; k < i; k++)
            if ((m.ng_mem[i][NU + k] = below(&in, 4) == 0))
                mem[nm++] = GROUPS[k];
        if (mk_policy_group(pol, GROUPS[i], mem, (size_t)nm))
            fz_die(__LINE__);
    }
    for (i = 0; i < NT; i++) {
        int nm = 0;
        for (k = 0; k < NU; k++)
            if ((m.tag_owner[i][k] = below(&in, 2) == 0))
                mem[nm++] = USERS[k];
        if (mk_policy_tag_owner(pol, TAGS[i], mem, (size_t)nm))
            fz_die(__LINE__);
    }
    for (i = 0; i < NH; i++) {
        m.host_c[i] = (int)below(&in, 7);
        if (mk_policy_host(pol, HOSTS[i], HCIDR[m.host_c[i]]))
            fz_die(__LINE__);
    }
    m.nrules = (int)below(&in, NR + 1);
    for (r = 0; r < m.nrules; r++) {
        m.proto[r] = (int)below(&in, 8);
        m.nsrc[r] = 1 + (int)below(&in, 3);
        m.ndst[r] = 1 + (int)below(&in, 3);
        for (j = 0; j < m.nsrc[r]; j++) {
            unsigned c = below(&in, 8);
            const char* s = c < 2 ? USERS[below(&in, NU)] : c < 4 ? GROUPS[below(&in, NG)] : c < 5 ? TAGS[below(&in, NT)] : c < 6 ? HOSTS[below(&in, NH)] : c < 7 ? LITS[below(&in, 5)] : AG[below(&in, 3)];
            snprintf(m.src[r][j], sizeof m.src[r][j], "%s", s);
            src[j] = m.src[r][j];
        }
        for (j = 0; j < m.ndst[r]; j++) {
            unsigned c = below(&in, 8);
            const char* s = c < 2 ? USERS[below(&in, NU)] : c < 3 ? GROUPS[below(&in, NG)] : c < 5 ? TAGS[below(&in, NT)] : c < 6 ? HOSTS[below(&in, NH)] : c < 7 ? LITS[below(&in, 5)] : AG[below(&in, 3)];
            const char* pt = PORTS[below(&in, 7)];
            if (strchr(s, ':') && s[0] != 't' && s[0] != 'g' && s[0] != 'a')
                snprintf(m.dst[r][j], sizeof m.dst[r][j], "[%s]:%s", s, pt);
            else
                snprintf(m.dst[r][j], sizeof m.dst[r][j], "%s:%s", s, pt);
            dst[j] = m.dst[r][j];
        }
        if (mk_policy_rule(pol, PROTOS[m.proto[r]], src, (size_t)m.nsrc[r], dst, (size_t)m.ndst[r]))
            fz_die(__LINE__);
    }
    if (mk_policy_prepare(pol))
        fz_die(__LINE__);
    nn = 2 + (int)below(&in, 5);
    for (i = 0; i < nn; i++)
        nodes[i] = mkpeer(&in, i + 1);
    for (i = 0; i < nn; i++) {
        mk_filter_t *f, *g;
        uint8_t blob[8192];
        int bl;
        if (mk_policy_filter(pol, &nodes[i], &f))
            fz_die(__LINE__);
        bl = mk_filter_encode(f, blob, sizeof blob);
        if (bl < 0) {
            mk_filter_free(f);
            continue;
        }
        if (mk_filter_decode(blob, (size_t)bl, &g))
            fz_die(__LINE__);
        for (j = 0; j < nn; j++) {
            int anyr = 0, anyf = 0;
            for (k = 0; k < 5; k++) {
                int pr;
                for (pr = 0; pr < 8; pr++) {
                    int want = ref_allows(&m, &nodes[j], &nodes[i], PP[k], PS[pr]);
                    if (mk_policy_allows(pol, &nodes[j], &nodes[i], PP[k], PS[pr]) != want || mk_filter_allows(f, &nodes[j], PP[k], PS[pr]) != want
                        || mk_filter_allows(g, &nodes[j], PP[k], PS[pr]) != want)
                        fz_die(__LINE__);
                    anyr |= want;
                    anyf |= ref_allows(&m, &nodes[i], &nodes[j], PP[k], PS[pr]);
                }
            }
            if (i != j) {
                int vis = mk_policy_visible(pol, &nodes[i], &nodes[j]);
                int rv = 0, rr;
                for (r = 0; r < m.nrules && !rv; r++)
                    for (k = 0; k < 5 && !rv; k++) {
                        unsigned pr;
                        for (pr = 0; pr < 8; pr++)
                            rv |= ref_allows(&m, &nodes[i], &nodes[j], PP[k], PS[pr]) | ref_allows(&m, &nodes[j], &nodes[i], PP[k], PS[pr]);
                    }
                rr = rv;
                (void)anyr;
                (void)anyf;
                if (vis && !rr && m.nrules == 0)
                    fz_die(__LINE__);
                if (rr && !vis)
                    fz_die(__LINE__);
            }
            {
                uint8_t pk[128];
                int v6 = (int)below(&in, 2), pr = (int)below(&in, 3);
                unsigned port = PS[below(&in, 8)], flags = below(&in, 2) ? 0x02 : 0x10;
                int proto = pr == 0 ? 6 : pr == 1 ? 17 : (v6 ? 58 : 1);
                size_t n = build_pkt(pk, &nodes[j], &nodes[i], v6, proto, 4000, port, flags, v6 ? 128 : 8);
                int exp, got;
                if (proto == 6 && flags != 0x02)
                    exp = 1;
                else
                    exp = ref_allows(&m, &nodes[j], &nodes[i], proto, proto == 58 || proto == 1 ? 0 : port);
                if (proto == 58 || proto == 1)
                    exp = ref_allows(&m, &nodes[j], &nodes[i], proto, 0);
                got = mk_filter_in(f, pk, n, &nodes[j], 1000);
                if (got != exp)
                    fz_die(__LINE__);
                {
                    const mk_peer_t* o = &nodes[(j + 1) % (int)(sizeof nodes / sizeof nodes[0])];
                    if (memcmp(v6 ? o->ip6 : o->ip4, v6 ? nodes[j].ip6 : nodes[j].ip4, v6 ? 16 : 4) && mk_filter_in(f, pk, n, o, 1000))
                        fz_die(__LINE__);
                }
                if (proto == 17) {
                    uint8_t out[128], rep[128];
                    size_t on = build_pkt(out, &nodes[i], &nodes[j], v6, 17, port, 4000, 0, 0), rn;
                    mk_filter_out(f, out, on, 2000);
                    rn = build_pkt(rep, &nodes[j], &nodes[i], v6, 17, 4000, port, 0, 0);
                    if (!mk_filter_in(f, rep, rn, &nodes[j], 3000))
                        fz_die(__LINE__);
                    if (mk_filter_in(f, rep, rn, &nodes[j], 40000) != ref_allows(&m, &nodes[j], &nodes[i], 17, port))
                        fz_die(__LINE__);
                }
                if (size > 8 && in.i < size) {
                    uint8_t junk[96];
                    size_t q = below(&in, 96);
                    mk_pkt_t t;
                    memcpy(junk, data + (in.i % (size - 8)), 8);
                    for (k = 8; k < 96; k++)
                        junk[k] = data[(in.i + (size_t)k * 7) % size];
                    (void)mk_pkt_parse(junk, q, &t);
                    (void)mk_filter_in(f, junk, q, &nodes[j], 1);
                }
            }
        }
        mk_filter_free(f);
        mk_filter_free(g);
    }
    mk_policy_free(pol);
    return 0;
}
