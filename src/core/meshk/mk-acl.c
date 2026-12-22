#include "mk-acl.h"

#include <arpa/inet.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

enum { ACL_MAX_STEPS = 1 << 18 };

typedef struct {
    uint32_t off;
    uint16_t n;
} sref_t;

typedef struct {
    sref_t name;
    sref_t* mem;
    size_t n, cap;
} list_t;

typedef struct {
    sref_t name;
    mk_atom_t cidr;
} host_t;

typedef struct {
    uint8_t proto;
    sref_t *src, *dst;
    size_t nsrc, ndst;
} rrule_t;

typedef struct {
    uint32_t atom_off, atom_n;
    uint8_t nports;
    uint16_t ports[MK_ACL_MAX_PORTS][2];
} pdst_t;

typedef struct {
    uint8_t proto;
    uint32_t src_off, src_n, dst_off, dst_n;
} prule_t;

struct mk_policy {
    char* pool;
    size_t pool_n, pool_cap;
    list_t *groups, *tags;
    size_t ngroups, capgroups, ntags, captags;
    host_t* hosts;
    size_t nhosts, caphosts;
    rrule_t* rules;
    size_t nrules, caprules;
    mk_atom_t* atoms;
    size_t natoms, capatoms;
    unsigned steps;
    pdst_t* dsts;
    size_t ndsts, capdsts;
    prule_t* prules;
    size_t nprules;
    int prepared;
    char err[160];
};

typedef struct {
    uint64_t exp;
    uint16_t rport, lport;
    uint8_t proto, v6;
    uint8_t ip[16];
} ct_t;

enum { CT_N = 1024, CT_UDP_MS = 30000, CT_ECHO_MS = 10000 };

struct mk_filter {
    mk_frule_t* rules;
    size_t n, cap;
    mk_atom_t* atoms;
    size_t na, capa;
    int allow_all;
    ct_t* ct;
};

static int vgrow(void** a, size_t* cap, size_t need, size_t esz)
{
    size_t nc;
    void* p;
    if (need <= *cap)
        return 0;
    nc = *cap ? *cap * 2 : 8;
    while (nc < need)
        nc *= 2;
    p = mk_realloc_arr(*a, nc, esz);
    if (!p)
        return -1;
    *a = p;
    *cap = nc;
    return 0;
}

static int fail(mk_policy_t* p, int rc, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

static int fail(mk_policy_t* p, int rc, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->err, sizeof p->err, fmt, ap);
    va_end(ap);
    return rc;
}

const char* mk_policy_errmsg(const mk_policy_t* p)
{
    return p->err;
}

mk_policy_t* mk_policy_new(void)
{
    return (mk_policy_t*)calloc(1, sizeof(mk_policy_t));
}

static void list_free(list_t* l, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        free(l[i].mem);
    free(l);
}

void mk_policy_free(mk_policy_t* p)
{
    size_t i;
    if (!p)
        return;
    list_free(p->groups, p->ngroups);
    list_free(p->tags, p->ntags);
    for (i = 0; i < p->nrules; i++) {
        free(p->rules[i].src);
        free(p->rules[i].dst);
    }
    free(p->rules);
    free(p->hosts);
    free(p->atoms);
    free(p->dsts);
    free(p->prules);
    free(p->pool);
    free(p);
}

static int pool_add(mk_policy_t* p, const char* s, size_t n, sref_t* r)
{
    if (n > 0xFFFF || vgrow((void**)&p->pool, &p->pool_cap, p->pool_n + n + 1, 1))
        return -1;
    memcpy(p->pool + p->pool_n, s, n);
    p->pool[p->pool_n + n] = 0;
    r->off = (uint32_t)p->pool_n;
    r->n = (uint16_t)n;
    p->pool_n += n + 1;
    return 0;
}

static const char* pstr(const mk_policy_t* p, sref_t r)
{
    return p->pool + r.off;
}

static int printable_str(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if ((uint8_t)s[i] < 0x21 || (uint8_t)s[i] > 0x7e)
            return 0;
    return 1;
}

static int ident_ok(const char* s, size_t n)
{
    size_t i;
    if (n == 0 || n > 56)
        return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
            return 0;
    }
    return 1;
}

static int has_prefix(const char* s, const char* pre)
{
    return strncmp(s, pre, strlen(pre)) == 0;
}

static int member_ok(const char* s)
{
    size_t n = strlen(s);
    if (n == 0 || n > MK_USER_MAX || !printable_str(s, n))
        return 0;
    if (has_prefix(s, "group:"))
        return ident_ok(s + 6, n - 6);
    return strchr(s, ':') == NULL && strchr(s, '*') == NULL;
}

static int list_add(mk_policy_t* p, list_t** arr, size_t* n, size_t* cap, const char* name, const char* const* mem, size_t nm, const char* what)
{
    list_t* l;
    size_t i;
    for (i = 0; i < *n; i++)
        if (strcmp(pstr(p, (*arr)[i].name), name) == 0)
            return fail(p, MK_E_FORMAT, "duplicate %s", what);
    if (nm > MK_ACL_MAX_SEL)
        return fail(p, MK_E_LIMIT, "too many members in %s", name);
    for (i = 0; i < nm; i++)
        if (!member_ok(mem[i]))
            return fail(p, MK_E_FORMAT, "bad member in %s", name);
    if (vgrow((void**)arr, cap, *n + 1, sizeof **arr))
        return MK_E_NOMEM;
    l = &(*arr)[*n];
    memset(l, 0, sizeof *l);
    if (pool_add(p, name, strlen(name), &l->name))
        return MK_E_NOMEM;
    if (nm && !(l->mem = (sref_t*)calloc(nm, sizeof(sref_t))))
        return MK_E_NOMEM;
    l->cap = l->n = nm;
    for (i = 0; i < nm; i++)
        if (pool_add(p, mem[i], strlen(mem[i]), &l->mem[i])) {
            free(l->mem);
            l->mem = NULL;
            return MK_E_NOMEM;
        }
    (*n)++;
    p->prepared = 0;
    return 0;
}

int mk_policy_group(mk_policy_t* p, const char* name, const char* const* members, size_t n)
{
    if (!has_prefix(name, "group:") || !ident_ok(name + 6, strlen(name) - 6))
        return fail(p, MK_E_FORMAT, "bad group name %s", name);
    return list_add(p, &p->groups, &p->ngroups, &p->capgroups, name, members, n, "group");
}

int mk_policy_tag_owner(mk_policy_t* p, const char* tag, const char* const* owners, size_t n)
{
    if (!has_prefix(tag, "tag:") || strlen(tag) - 4 > MK_TAGNAME_MAX - 4 || !ident_ok(tag + 4, strlen(tag) - 4))
        return fail(p, MK_E_FORMAT, "bad tag name %s", tag);
    return list_add(p, &p->tags, &p->ntags, &p->captags, tag, owners, n, "tag");
}

static uint8_t mask_byte(unsigned bits)
{
    return bits >= 8 ? 0xFF : (uint8_t)(0xFF00u >> bits);
}

int mk_cidr_parse(const char* s, size_t n, uint8_t* v6, uint8_t addr[16], uint8_t* prefix)
{
    char buf[64];
    const char* sl = (const char*)memchr(s, '/', n);
    size_t an = sl ? (size_t)(sl - s) : n, i;
    unsigned pf = 0, max;
    struct in_addr a4;
    struct in6_addr a6;
    if (an == 0 || an > 45)
        return -1;
    memcpy(buf, s, an);
    buf[an] = 0;
    memset(addr, 0, 16);
    if (inet_pton(AF_INET, buf, &a4) == 1) {
        *v6 = 0;
        memcpy(addr, &a4, 4);
        max = 32;
    } else if (inet_pton(AF_INET6, buf, &a6) == 1) {
        *v6 = 1;
        memcpy(addr, &a6, 16);
        max = 128;
    } else
        return -1;
    if (sl) {
        size_t pn = n - an - 1;
        if (pn == 0 || pn > 3)
            return -1;
        for (i = 0; i < pn; i++) {
            if (sl[1 + i] < '0' || sl[1 + i] > '9')
                return -1;
            pf = pf * 10 + (unsigned)(sl[1 + i] - '0');
        }
        if (pf > max || (pn > 1 && sl[1] == '0'))
            return -1;
    } else
        pf = max;
    for (i = 0; i < (*v6 ? 16u : 4u); i++) {
        unsigned bits = pf > i * 8 ? pf - (unsigned)i * 8 : 0;
        addr[i] &= mask_byte(bits);
    }
    *prefix = (uint8_t)pf;
    return 0;
}

int mk_cidr_has(const mk_atom_t* a, const mk_peer_t* p)
{
    const uint8_t* ip = a->v6 ? p->ip6 : p->ip4;
    unsigned i, full = a->prefix / 8u, rem = a->prefix % 8u;
    for (i = 0; i < full; i++)
        if (ip[i] != a->addr[i])
            return 0;
    return rem == 0 || ((ip[full] ^ a->addr[full]) & mask_byte(rem)) == 0;
}

int mk_policy_host(mk_policy_t* p, const char* name, const char* cidr)
{
    host_t* h;
    size_t i;
    if (!ident_ok(name, strlen(name)))
        return fail(p, MK_E_FORMAT, "bad host name %s", name);
    for (i = 0; i < p->nhosts; i++)
        if (strcmp(pstr(p, p->hosts[i].name), name) == 0)
            return fail(p, MK_E_FORMAT, "duplicate host %s", name);
    if (vgrow((void**)&p->hosts, &p->caphosts, p->nhosts + 1, sizeof *p->hosts))
        return MK_E_NOMEM;
    h = &p->hosts[p->nhosts];
    memset(h, 0, sizeof *h);
    h->cidr.kind = MK_A_CIDR;
    if (mk_cidr_parse(cidr, strlen(cidr), &h->cidr.v6, h->cidr.addr, &h->cidr.prefix))
        return fail(p, MK_E_FORMAT, "bad address for host %s", name);
    if (pool_add(p, name, strlen(name), &h->name))
        return MK_E_NOMEM;
    p->nhosts++;
    p->prepared = 0;
    return 0;
}

int mk_proto_parse(const char* s, int* proto)
{
    unsigned v = 0, i;
    if (!s || !*s || strcmp(s, "*") == 0 || strcmp(s, "any") == 0) {
        *proto = MK_P_ANY;
        return 0;
    }
    if (strcmp(s, "tcp") == 0) {
        *proto = MK_P_TCP;
        return 0;
    }
    if (strcmp(s, "udp") == 0) {
        *proto = MK_P_UDP;
        return 0;
    }
    if (strcmp(s, "icmp") == 0) {
        *proto = MK_P_ICMP;
        return 0;
    }
    if (strcmp(s, "icmp6") == 0) {
        *proto = MK_P_ICMP6;
        return 0;
    }
    if (strlen(s) > 3)
        return -1;
    for (i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        v = v * 10 + (unsigned)(s[i] - '0');
    }
    if (v < 1 || v > 255 || (s[0] == '0'))
        return -1;
    *proto = (int)v;
    return 0;
}

int mk_policy_rule(mk_policy_t* p, const char* proto, const char* const* src, size_t nsrc, const char* const* dst, size_t ndst)
{
    rrule_t* r;
    size_t i;
    int pr;
    if (mk_proto_parse(proto, &pr))
        return fail(p, MK_E_FORMAT, "bad protocol %s", proto);
    if (nsrc == 0 || ndst == 0 || nsrc > MK_ACL_MAX_SEL || ndst > MK_ACL_MAX_SEL || p->nrules >= MK_ACL_MAX_RULES)
        return fail(p, MK_E_LIMIT, "rule needs 1..%s sources and destinations", "256");
    for (i = 0; i < nsrc; i++)
        if (strlen(src[i]) == 0 || strlen(src[i]) > 80 || !printable_str(src[i], strlen(src[i])))
            return fail(p, MK_E_FORMAT, "bad source %s", src[i]);
    for (i = 0; i < ndst; i++)
        if (strlen(dst[i]) == 0 || strlen(dst[i]) > 120 || !printable_str(dst[i], strlen(dst[i])))
            return fail(p, MK_E_FORMAT, "bad destination %s", dst[i]);
    if (vgrow((void**)&p->rules, &p->caprules, p->nrules + 1, sizeof *p->rules))
        return MK_E_NOMEM;
    r = &p->rules[p->nrules];
    memset(r, 0, sizeof *r);
    r->proto = (uint8_t)pr;
    r->src = (sref_t*)calloc(nsrc, sizeof(sref_t));
    r->dst = (sref_t*)calloc(ndst, sizeof(sref_t));
    if (!r->src || !r->dst) {
        free(r->src);
        free(r->dst);
        r->src = r->dst = NULL;
        return MK_E_NOMEM;
    }
    r->nsrc = nsrc;
    r->ndst = ndst;
    for (i = 0; i < nsrc + ndst; i++) {
        const char* s = i < nsrc ? src[i] : dst[i - nsrc];
        if (pool_add(p, s, strlen(s), i < nsrc ? &r->src[i] : &r->dst[i - nsrc])) {
            free(r->src);
            free(r->dst);
            r->src = r->dst = NULL;
            return MK_E_NOMEM;
        }
    }
    p->nrules++;
    p->prepared = 0;
    return 0;
}

static int atom_push(mk_policy_t* p, const mk_atom_t* a)
{
    if (p->natoms >= MK_ACL_MAX_ATOMS)
        return fail(p, MK_E_LIMIT, "policy expands to more than %s selectors", "8192");
    if (vgrow((void**)&p->atoms, &p->capatoms, p->natoms + 1, sizeof *p->atoms))
        return MK_E_NOMEM;
    p->atoms[p->natoms++] = *a;
    return 0;
}

static int resolve(mk_policy_t* p, const char* s, int depth)
{
    mk_atom_t a;
    size_t i, n = strlen(s);
    memset(&a, 0, sizeof a);
    if (++p->steps > ACL_MAX_STEPS)
        return fail(p, MK_E_LIMIT, "group expansion too large at %s", s);
    if (strcmp(s, "*") == 0) {
        a.kind = MK_A_ANY;
        return atom_push(p, &a);
    }
    if (has_prefix(s, "group:")) {
        for (i = 0; i < p->ngroups; i++)
            if (strcmp(pstr(p, p->groups[i].name), s) == 0) {
                size_t j;
                if (depth >= MK_ACL_MAX_DEPTH)
                    return fail(p, MK_E_LIMIT, "group nesting too deep at %s", s);
                for (j = 0; j < p->groups[i].n; j++) {
                    int rc = resolve(p, pstr(p, p->groups[i].mem[j]), depth + 1);
                    if (rc)
                        return rc;
                }
                return 0;
            }
        return fail(p, MK_E_FORMAT, "undefined %s", s);
    }
    if (has_prefix(s, "tag:")) {
        for (i = 0; i < p->ntags; i++)
            if (strcmp(pstr(p, p->tags[i].name), s) == 0) {
                a.kind = MK_A_TAG;
                a.sn = (uint8_t)n;
                memcpy(a.s, s, n);
                return atom_push(p, &a);
            }
        return fail(p, MK_E_FORMAT, "undefined %s", s);
    }
    if (strcmp(s, "autogroup:member") == 0 || strcmp(s, "autogroup:tagged") == 0) {
        a.kind = s[10] == 'm' ? MK_A_MEMBER : MK_A_TAGGED;
        return atom_push(p, &a);
    }
    if (strchr(s, ':') && !mk_cidr_parse(s, n, &a.v6, a.addr, &a.prefix)) {
        a.kind = MK_A_CIDR;
        return atom_push(p, &a);
    }
    if (strchr(s, ':'))
        return fail(p, MK_E_FORMAT, "bad selector %s", s);
    for (i = 0; i < p->nhosts; i++)
        if (strcmp(pstr(p, p->hosts[i].name), s) == 0)
            return atom_push(p, &p->hosts[i].cidr);
    if (!mk_cidr_parse(s, n, &a.v6, a.addr, &a.prefix)) {
        a.kind = MK_A_CIDR;
        return atom_push(p, &a);
    }
    if (n > MK_USER_MAX || strpbrk(s, "*/") || (strchr(s, '.') && strspn(s, "0123456789.") == n))
        return fail(p, MK_E_FORMAT, "bad selector %s", s);
    a.kind = MK_A_USER;
    a.sn = (uint8_t)n;
    memcpy(a.s, s, n);
    return atom_push(p, &a);
}

static int ports_parse(const char* s, size_t n, pdst_t* d)
{
    size_t i = 0;
    d->nports = 0;
    if (n == 1 && s[0] == '*') {
        d->ports[0][0] = 0;
        d->ports[0][1] = 65535;
        d->nports = 1;
        return 0;
    }
    while (i < n) {
        unsigned lo = 0, hi, digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9' && digits < 6) {
            lo = lo * 10 + (unsigned)(s[i++] - '0');
            digits++;
        }
        if (digits == 0 || digits > 5 || lo > 65535)
            return -1;
        hi = lo;
        if (i < n && s[i] == '-') {
            i++;
            hi = 0;
            digits = 0;
            while (i < n && s[i] >= '0' && s[i] <= '9' && digits < 6) {
                hi = hi * 10 + (unsigned)(s[i++] - '0');
                digits++;
            }
            if (digits == 0 || digits > 5 || hi > 65535 || hi < lo)
                return -1;
        }
        if (d->nports >= MK_ACL_MAX_PORTS)
            return -1;
        d->ports[d->nports][0] = (uint16_t)lo;
        d->ports[d->nports][1] = (uint16_t)hi;
        d->nports++;
        if (i < n) {
            if (s[i] != ',' || i + 1 == n)
                return -1;
            i++;
        }
    }
    return d->nports ? 0 : -1;
}

static int dst_split(const char* s, char* sel, size_t selcap, const char** ports)
{
    size_t n = strlen(s), k;
    const char* c;
    if (s[0] == '[') {
        const char* e = strchr(s, ']');
        if (!e || e[1] != ':' || (size_t)(e - s) - 1 >= selcap || !memchr(s + 1, ':', (size_t)(e - s) - 1))
            return -1;
        k = (size_t)(e - s) - 1;
        memcpy(sel, s + 1, k);
        sel[k] = 0;
        *ports = e + 2;
        return 0;
    }
    c = strrchr(s, ':');
    if (!c)
        return -1;
    k = (size_t)(c - s);
    if (k == 0 || k >= selcap || n == k + 1)
        return -1;
    memcpy(sel, s, k);
    sel[k] = 0;
    *ports = c + 1;
    return 0;
}

int mk_policy_prepare(mk_policy_t* p)
{
    size_t i, j;
    p->natoms = p->ndsts = p->nprules = p->steps = 0;
    p->prepared = 0;
    free(p->prules);
    p->prules = (prule_t*)calloc(p->nrules ? p->nrules : 1, sizeof(prule_t));
    if (!p->prules)
        return MK_E_NOMEM;
    for (i = 0; i < p->nrules; i++) {
        rrule_t* r = &p->rules[i];
        prule_t* pr = &p->prules[p->nprules];
        pr->proto = r->proto;
        pr->src_off = (uint32_t)p->natoms;
        for (j = 0; j < r->nsrc; j++) {
            int rc = resolve(p, pstr(p, r->src[j]), 0);
            if (rc)
                return rc;
        }
        pr->src_n = (uint32_t)(p->natoms - pr->src_off);
        pr->dst_off = (uint32_t)p->ndsts;
        for (j = 0; j < r->ndst; j++) {
            char sel[96];
            const char* ports;
            pdst_t d;
            int rc;
            memset(&d, 0, sizeof d);
            if (dst_split(pstr(p, r->dst[j]), sel, sizeof sel, &ports))
                return fail(p, MK_E_FORMAT, "destination needs selector:ports: %s", pstr(p, r->dst[j]));
            if (ports_parse(ports, strlen(ports), &d))
                return fail(p, MK_E_FORMAT, "bad ports in %s", pstr(p, r->dst[j]));
            d.atom_off = (uint32_t)p->natoms;
            rc = resolve(p, sel, 0);
            if (rc)
                return rc;
            d.atom_n = (uint32_t)(p->natoms - d.atom_off);
            if (vgrow((void**)&p->dsts, &p->capdsts, p->ndsts + 1, sizeof *p->dsts))
                return MK_E_NOMEM;
            p->dsts[p->ndsts++] = d;
        }
        pr->dst_n = (uint32_t)(p->ndsts - pr->dst_off);
        p->nprules++;
    }
    p->prepared = 1;
    return 0;
}

static int atom_match(const mk_atom_t* a, const mk_peer_t* p)
{
    unsigned i;
    switch (a->kind) {
    case MK_A_ANY:
        return 1;
    case MK_A_USER:
        return p->ntags == 0 && p->user_n == a->sn && memcmp(p->user, a->s, a->sn) == 0;
    case MK_A_TAG:
        for (i = 0; i < p->ntags; i++)
            if (strlen(p->tag[i]) == a->sn && memcmp(p->tag[i], a->s, a->sn) == 0)
                return 1;
        return 0;
    case MK_A_MEMBER:
        return p->ntags == 0;
    case MK_A_TAGGED:
        return p->ntags != 0;
    case MK_A_CIDR:
        return mk_cidr_has(a, p);
    default:
        return 0;
    }
}

static int any_match(const mk_atom_t* a, size_t n, const mk_peer_t* p)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (atom_match(&a[i], p))
            return 1;
    return 0;
}

static int proto_ok(int rp, int proto)
{
    if (rp == MK_P_ANY)
        return proto == MK_P_TCP || proto == MK_P_UDP || proto == MK_P_ICMP || proto == MK_P_ICMP6;
    if (rp == MK_P_ICMP)
        return proto == MK_P_ICMP || proto == MK_P_ICMP6;
    return rp == proto;
}

static int port_ok(const uint16_t ports[][2], unsigned n, int proto, unsigned port)
{
    unsigned i;
    if (proto != MK_P_TCP && proto != MK_P_UDP)
        return 1;
    for (i = 0; i < n; i++)
        if (port >= ports[i][0] && port <= ports[i][1])
            return 1;
    return 0;
}

static int in_group(const mk_policy_t* p, const char* group, const char* user, int depth, unsigned* steps)
{
    size_t g, m;
    if (depth > MK_ACL_MAX_DEPTH || ++*steps > ACL_MAX_STEPS)
        return -1;
    for (g = 0; g < p->ngroups; g++) {
        if (strcmp(pstr(p, p->groups[g].name), group))
            continue;
        for (m = 0; m < p->groups[g].n; m++) {
            const char* mem = pstr(p, p->groups[g].mem[m]);
            int rc = has_prefix(mem, "group:") ? in_group(p, mem, user, depth + 1, steps) : strcmp(mem, user) == 0;
            if (rc)
                return rc;
        }
    }
    return 0;
}

int mk_policy_tag_ok(const mk_policy_t* p, const char* user, const char* tag)
{
    size_t i, j;
    unsigned steps = 0;
    for (i = 0; i < p->ntags; i++) {
        if (strcmp(pstr(p, p->tags[i].name), tag))
            continue;
        for (j = 0; j < p->tags[i].n; j++) {
            const char* o = pstr(p, p->tags[i].mem[j]);
            if (strcmp(o, user) == 0)
                return 1;
            if (has_prefix(o, "group:") && in_group(p, o, user, 1, &steps) == 1)
                return 1;
        }
        return 0;
    }
    return 0;
}

static int one_way(const mk_policy_t* p, const mk_peer_t* a, const mk_peer_t* b)
{
    size_t i, j;
    for (i = 0; i < p->nprules; i++) {
        const prule_t* r = &p->prules[i];
        if (!any_match(p->atoms + r->src_off, r->src_n, a))
            continue;
        for (j = 0; j < r->dst_n; j++) {
            const pdst_t* d = &p->dsts[r->dst_off + j];
            if (any_match(p->atoms + d->atom_off, d->atom_n, b))
                return 1;
        }
    }
    return 0;
}

int mk_policy_visible(const mk_policy_t* p, const mk_peer_t* a, const mk_peer_t* b)
{
    return p->prepared && (one_way(p, a, b) || one_way(p, b, a));
}

int mk_policy_allows(const mk_policy_t* p, const mk_peer_t* src, const mk_peer_t* dst, int proto, unsigned port)
{
    size_t i, j;
    if (!p->prepared)
        return 0;
    for (i = 0; i < p->nprules; i++) {
        const prule_t* r = &p->prules[i];
        if (!proto_ok(r->proto, proto) || !any_match(p->atoms + r->src_off, r->src_n, src))
            continue;
        for (j = 0; j < r->dst_n; j++) {
            const pdst_t* d = &p->dsts[r->dst_off + j];
            if (any_match(p->atoms + d->atom_off, d->atom_n, dst) && port_ok(d->ports, d->nports, proto, port))
                return 1;
        }
    }
    return 0;
}

static int filter_rule(mk_filter_t* f, uint8_t proto, const uint16_t ports[][2], unsigned np, const mk_atom_t* a, size_t na)
{
    mk_frule_t* r;
    if (f->n >= MK_ACL_MAX_RULES || f->na + na > MK_ACL_MAX_ATOMS)
        return MK_E_LIMIT;
    if (vgrow((void**)&f->rules, &f->cap, f->n + 1, sizeof *f->rules) || vgrow((void**)&f->atoms, &f->capa, f->na + na + 1, sizeof *f->atoms))
        return MK_E_NOMEM;
    r = &f->rules[f->n++];
    memset(r, 0, sizeof *r);
    r->proto = proto;
    r->nports = (uint8_t)np;
    if (np)
        memcpy(r->ports, ports, np * sizeof r->ports[0]);
    r->atom_off = (uint32_t)f->na;
    r->atom_n = (uint32_t)na;
    if (na)
        memcpy(f->atoms + f->na, a, na * sizeof *a);
    f->na += na;
    return 0;
}

int mk_policy_filter(const mk_policy_t* p, const mk_peer_t* dst, mk_filter_t** out)
{
    mk_filter_t* f;
    size_t i, j;
    *out = NULL;
    if (!p->prepared)
        return MK_E_STATE;
    f = (mk_filter_t*)calloc(1, sizeof *f);
    if (!f)
        return MK_E_NOMEM;
    for (i = 0; i < p->nprules; i++) {
        const prule_t* r = &p->prules[i];
        for (j = 0; j < r->dst_n; j++) {
            const pdst_t* d = &p->dsts[r->dst_off + j];
            if (r->src_n && any_match(p->atoms + d->atom_off, d->atom_n, dst)) {
                int rc = filter_rule(f, r->proto, d->ports, d->nports, p->atoms + r->src_off, r->src_n);
                if (rc) {
                    mk_filter_free(f);
                    return rc;
                }
            }
        }
    }
    *out = f;
    return 0;
}

int mk_policy_filter_allow_all(mk_filter_t** out)
{
    mk_filter_t* f = (mk_filter_t*)calloc(1, sizeof *f);
    if (!f)
        return MK_E_NOMEM;
    f->allow_all = 1;
    *out = f;
    return 0;
}

void mk_filter_free(mk_filter_t* f)
{
    if (!f)
        return;
    free(f->rules);
    free(f->atoms);
    free(f->ct);
    free(f);
}

size_t mk_filter_nrules(const mk_filter_t* f)
{
    return f->n;
}

int mk_filter_allows(const mk_filter_t* f, const mk_peer_t* src, int proto, unsigned port)
{
    size_t i;
    if (f->allow_all)
        return 1;
    for (i = 0; i < f->n; i++) {
        const mk_frule_t* r = &f->rules[i];
        if (proto_ok(r->proto, proto) && port_ok(r->ports, r->nports, proto, port) && any_match(f->atoms + r->atom_off, r->atom_n, src))
            return 1;
    }
    return 0;
}

static void put16(uint8_t* p, size_t* o, size_t cap, unsigned v, int* err)
{
    if (*o + 2 > cap) {
        *err = 1;
        return;
    }
    rtc_wr16(p + *o, v);
    *o += 2;
}

static void put8(uint8_t* p, size_t* o, size_t cap, unsigned v, int* err)
{
    if (*o + 1 > cap) {
        *err = 1;
        return;
    }
    p[(*o)++] = (uint8_t)v;
}

int mk_filter_encode(const mk_filter_t* f, uint8_t* out, size_t cap)
{
    size_t o = 0, i, j, k;
    int err = 0;
    if (f->allow_all) {
        put16(out, &o, cap, 0xFFFF, &err);
        return err ? MK_E_FULL : (int)o;
    }
    put16(out, &o, cap, (unsigned)f->n, &err);
    for (i = 0; i < f->n && !err; i++) {
        const mk_frule_t* r = &f->rules[i];
        put8(out, &o, cap, r->proto, &err);
        put8(out, &o, cap, r->nports, &err);
        for (j = 0; j < r->nports; j++) {
            put16(out, &o, cap, r->ports[j][0], &err);
            put16(out, &o, cap, r->ports[j][1], &err);
        }
        put16(out, &o, cap, r->atom_n, &err);
        for (j = 0; j < r->atom_n && !err; j++) {
            const mk_atom_t* a = &f->atoms[r->atom_off + j];
            put8(out, &o, cap, a->kind, &err);
            if (a->kind == MK_A_USER || a->kind == MK_A_TAG) {
                put8(out, &o, cap, a->sn, &err);
                if (o + a->sn > cap)
                    err = 1;
                else {
                    memcpy(out + o, a->s, a->sn);
                    o += a->sn;
                }
            } else if (a->kind == MK_A_CIDR) {
                size_t al = a->v6 ? 16u : 4u;
                put8(out, &o, cap, a->v6, &err);
                put8(out, &o, cap, a->prefix, &err);
                if (o + al > cap)
                    err = 1;
                else {
                    for (k = 0; k < al; k++)
                        out[o + k] = a->addr[k];
                    o += al;
                }
            }
        }
    }
    return err ? MK_E_FULL : (int)o;
}

int mk_filter_decode(const uint8_t* b, size_t n, mk_filter_t** out)
{
    mk_filter_t* f;
    size_t o = 0, i, j;
    unsigned nr;
    int rc = MK_E_FORMAT;
    *out = NULL;
    if (n < 2)
        return MK_E_FORMAT;
    nr = rtc_rd16(b);
    o = 2;
    f = (mk_filter_t*)calloc(1, sizeof *f);
    if (!f)
        return MK_E_NOMEM;
    if (nr == 0xFFFF) {
        if (n != 2)
            goto bad;
        f->allow_all = 1;
        *out = f;
        return 0;
    }
    if (nr > MK_ACL_MAX_RULES)
        goto bad;
    for (i = 0; i < nr; i++) {
        mk_frule_t r;
        unsigned na;
        memset(&r, 0, sizeof r);
        if (o + 2 > n)
            goto bad;
        r.proto = b[o++];
        r.nports = b[o++];
        if (r.nports > MK_ACL_MAX_PORTS || o + (size_t)r.nports * 4 + 2 > n)
            goto bad;
        for (j = 0; j < r.nports; j++) {
            r.ports[j][0] = (uint16_t)rtc_rd16(b + o);
            r.ports[j][1] = (uint16_t)rtc_rd16(b + o + 2);
            o += 4;
            if (r.ports[j][0] > r.ports[j][1])
                goto bad;
        }
        na = rtc_rd16(b + o);
        o += 2;
        if (f->na + na > MK_ACL_MAX_ATOMS)
            goto bad;
        r.atom_off = (uint32_t)f->na;
        r.atom_n = na;
        if (vgrow((void**)&f->rules, &f->cap, f->n + 1, sizeof *f->rules) || vgrow((void**)&f->atoms, &f->capa, f->na + na + 1, sizeof *f->atoms)) {
            rc = MK_E_NOMEM;
            goto bad;
        }
        for (j = 0; j < na; j++) {
            mk_atom_t* a = &f->atoms[f->na + j];
            unsigned al;
            memset(a, 0, sizeof *a);
            if (o + 1 > n)
                goto bad;
            a->kind = b[o++];
            switch (a->kind) {
            case MK_A_ANY:
            case MK_A_MEMBER:
            case MK_A_TAGGED:
                break;
            case MK_A_USER:
            case MK_A_TAG:
                if (o + 1 > n)
                    goto bad;
                a->sn = b[o++];
                if (a->sn == 0 || a->sn > (a->kind == MK_A_TAG ? MK_TAGNAME_MAX : MK_USER_MAX) || o + a->sn > n || !printable_str((const char*)b + o, a->sn))
                    goto bad;
                memcpy(a->s, b + o, a->sn);
                o += a->sn;
                break;
            case MK_A_CIDR: {
                uint8_t v6, pf, tmp[16];
                if (o + 2 > n)
                    goto bad;
                v6 = b[o++];
                pf = b[o++];
                al = v6 ? 16u : 4u;
                if (v6 > 1 || pf > al * 8 || o + al > n)
                    goto bad;
                memset(tmp, 0, 16);
                memcpy(tmp, b + o, al);
                o += al;
                {
                    unsigned q;
                    for (q = 0; q < al; q++) {
                        unsigned bits = pf > q * 8 ? pf - q * 8 : 0;
                        if (tmp[q] & (uint8_t)~mask_byte(bits))
                            goto bad;
                    }
                }
                a->v6 = v6;
                a->prefix = pf;
                memcpy(a->addr, tmp, 16);
                break;
            }
            default:
                goto bad;
            }
        }
        f->na += na;
        f->rules[f->n++] = r;
    }
    if (o != n)
        goto bad;
    *out = f;
    return 0;
bad:
    mk_filter_free(f);
    return rc;
}

int mk_pkt_parse(const uint8_t* ip, size_t n, mk_pkt_t* pk)
{
    size_t l4, hl;
    unsigned proto;
    memset(pk, 0, sizeof *pk);
    if (n < 20)
        return -1;
    if ((ip[0] >> 4) == 4) {
        unsigned tl, fo;
        hl = (size_t)(ip[0] & 15) * 4;
        tl = rtc_rd16(ip + 2);
        if (hl < 20 || tl < hl || tl > n)
            return -1;
        n = tl;
        fo = rtc_rd16(ip + 6);
        pk->frag = (fo & 0x1FFF) ? 2 : (fo & 0x2000) ? 1 : 0;
        proto = ip[9];
        memcpy(pk->src, ip + 12, 4);
        memcpy(pk->dst, ip + 16, 4);
        l4 = hl;
    } else if ((ip[0] >> 4) == 6) {
        unsigned nh, pl, hops = 0;
        if (n < 40)
            return -1;
        pl = rtc_rd16(ip + 4);
        if (pl + 40 > n)
            return -1;
        n = 40 + (size_t)pl;
        pk->v6 = 1;
        memcpy(pk->src, ip + 8, 16);
        memcpy(pk->dst, ip + 24, 16);
        nh = ip[6];
        l4 = 40;
        while ((nh == 0 || nh == 43 || nh == 60 || nh == 44) && hops++ < 6) {
            unsigned el;
            if (l4 + 8 > n)
                return -1;
            if (nh == 44) {
                if (rtc_rd16(ip + l4 + 2) & 0xFFF8u)
                    pk->frag = 2;
                else if ((rtc_rd16(ip + l4 + 2) & 1u) && pk->frag != 2)
                    pk->frag = 1;
                el = 8;
            } else
                el = ((unsigned)ip[l4 + 1] + 1) * 8;
            nh = ip[l4];
            l4 += el;
        }
        if (nh == 0 || nh == 43 || nh == 60 || nh == 44)
            return -1;
        proto = nh;
    } else
        return -1;
    pk->proto = (uint8_t)proto;
    if (pk->frag == 2)
        return 0;
    if (proto == MK_P_TCP) {
        if (l4 + 14 > n)
            return -1;
        pk->sport = (uint16_t)rtc_rd16(ip + l4);
        pk->dport = (uint16_t)rtc_rd16(ip + l4 + 2);
        pk->tcp_flags = ip[l4 + 13];
    } else if (proto == MK_P_UDP) {
        if (l4 + 8 > n)
            return -1;
        pk->sport = (uint16_t)rtc_rd16(ip + l4);
        pk->dport = (uint16_t)rtc_rd16(ip + l4 + 2);
    } else if (proto == MK_P_ICMP || proto == MK_P_ICMP6) {
        if (l4 + 8 > n)
            return -1;
        pk->icmp_type = ip[l4];
        pk->sport = (uint16_t)rtc_rd16(ip + l4 + 4);
    }
    return 0;
}

static unsigned ct_hash(int proto, const uint8_t* ip, unsigned rport, unsigned lport, int v6)
{
    uint32_t h = 2166136261u ^ (uint32_t)proto;
    unsigned i;
    for (i = 0; i < (v6 ? 16u : 4u); i++)
        h = (h ^ ip[i]) * 16777619u;
    h = (h ^ rport) * 16777619u;
    h = (h ^ lport) * 16777619u;
    return h & (CT_N - 1);
}

static int echo_req(const mk_pkt_t* pk)
{
    return (pk->proto == MK_P_ICMP && pk->icmp_type == 8) || (pk->proto == MK_P_ICMP6 && pk->icmp_type == 128);
}

static int echo_rep(const mk_pkt_t* pk)
{
    return (pk->proto == MK_P_ICMP && pk->icmp_type == 0) || (pk->proto == MK_P_ICMP6 && pk->icmp_type == 129);
}

void mk_filter_out(mk_filter_t* f, const uint8_t* ip, size_t n, uint64_t now_ms)
{
    mk_pkt_t pk;
    unsigned rport, lport, h;
    ct_t* e;
    if (f->allow_all || mk_pkt_parse(ip, n, &pk) || pk.frag == 2)
        return;
    if (pk.proto == MK_P_UDP) {
        rport = pk.dport;
        lport = pk.sport;
    } else if (echo_req(&pk)) {
        rport = pk.sport;
        lport = 0;
    } else
        return;
    if (!f->ct && !(f->ct = (ct_t*)calloc(CT_N, sizeof(ct_t))))
        return;
    h = ct_hash(pk.proto, pk.dst, rport, lport, pk.v6);
    e = &f->ct[h];
    e->exp = now_ms + (pk.proto == MK_P_UDP ? CT_UDP_MS : CT_ECHO_MS);
    e->rport = (uint16_t)rport;
    e->lport = (uint16_t)lport;
    e->proto = pk.proto;
    e->v6 = pk.v6;
    memcpy(e->ip, pk.dst, 16);
}

static int ct_hit(const mk_filter_t* f, const mk_pkt_t* pk, unsigned rport, unsigned lport, uint64_t now_ms)
{
    const ct_t* e;
    if (!f->ct)
        return 0;
    e = &f->ct[ct_hash(pk->proto == MK_P_ICMP6 ? MK_P_ICMP6 : pk->proto, pk->src, rport, lport, pk->v6)];
    return e->exp > now_ms && e->proto == pk->proto && e->v6 == pk->v6 && e->rport == rport && e->lport == lport
        && memcmp(e->ip, pk->src, pk->v6 ? 16u : 4u) == 0;
}

int mk_filter_in(mk_filter_t* f, const uint8_t* ip, size_t n, const mk_peer_t* src, uint64_t now_ms)
{
    mk_pkt_t pk;
    if (mk_pkt_parse(ip, n, &pk) || pk.frag == 2 || memcmp(pk.src, pk.v6 ? src->ip6 : src->ip4, pk.v6 ? 16 : 4) != 0)
        return 0;
    if (f->allow_all)
        return 1;
    switch (pk.proto) {
    case MK_P_TCP:
        if ((pk.tcp_flags & 0x12) == 0x02)
            return mk_filter_allows(f, src, MK_P_TCP, pk.dport);
        return 1;
    case MK_P_UDP:
        return ct_hit(f, &pk, pk.sport, pk.dport, now_ms) || mk_filter_allows(f, src, MK_P_UDP, pk.dport);
    case MK_P_ICMP:
    case MK_P_ICMP6:
        if (echo_req(&pk))
            return mk_filter_allows(f, src, (int)pk.proto, 0);
        if (echo_rep(&pk))
            return ct_hit(f, &pk, pk.sport, 0, now_ms);
        if (pk.proto == MK_P_ICMP)
            return pk.icmp_type == 3 || pk.icmp_type == 11 || pk.icmp_type == 12;
        return pk.icmp_type >= 1 && pk.icmp_type <= 4;
    default:
        return 0;
    }
}
