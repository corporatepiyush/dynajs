#include "mk-names.h"
#include "mk-wire.h"

#include <stdio.h>
#include <stdlib.h>

#include "../dyn-dns.h"

enum { C_NAME, C_IP4, C_IP6, C_ID, C_N };
#define NONE 0xFFFFFFFFu

typedef struct {
    uint32_t id, nx[C_N];
    uint8_t ip4[4], ip6[16];
    uint8_t used, nn;
    char name[MK_NAME_MAX + 1];
} ent_t;

struct mk_names {
    char domain[MK_NAME_MAX + 1];
    size_t dn;
    ent_t* e;
    size_t n, cap, live;
    uint32_t free_head;
    uint32_t* b[C_N];
    size_t nb;
};

static uint32_t fnv(const uint8_t* p, size_t n, int lower)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (lower && c >= 'A' && c <= 'Z')
            c = (uint8_t)(c + 32);
        h = (h ^ c) * 16777619u;
    }
    return h;
}

static uint32_t hent(const ent_t* e, int c)
{
    switch (c) {
    case C_NAME:
        return fnv((const uint8_t*)e->name, e->nn, 1);
    case C_IP4:
        return fnv(e->ip4, 4, 0);
    case C_IP6:
        return fnv(e->ip6, 16, 0);
    default:
        return e->id * 2654435761u;
    }
}

int mk_domain_ok(const char* d)
{
    size_t i, n = strlen(d);
    if (n == 0 || n > MK_NAME_MAX || d[0] == '.' || d[n - 1] == '.')
        return 0;
    for (i = 0; i < n; i++) {
        char c = d[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.'))
            return 0;
        if (c == '.' && d[i + 1] == '.')
            return 0;
    }
    return 1;
}

size_t mk_name_sanitize(const char* in, size_t n, char out[MK_NAME_MAX + 1])
{
    size_t i, o = 0;
    for (i = 0; i < n && o < MK_NAME_MAX; i++) {
        char c = in[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            out[o++] = c;
        else if ((c == '-' || c == '_' || c == ' ' || c == '.') && o > 0 && out[o - 1] != '-')
            out[o++] = '-';
    }
    while (o > 0 && out[o - 1] == '-')
        o--;
    if (o == 0) {
        memcpy(out, "node", 4);
        o = 4;
    }
    out[o] = 0;
    return o;
}

mk_names_t* mk_names_new(const char* domain)
{
    mk_names_t* t;
    if (!mk_domain_ok(domain))
        return NULL;
    t = (mk_names_t*)calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->dn = strlen(domain);
    memcpy(t->domain, domain, t->dn + 1);
    t->free_head = NONE;
    return t;
}

void mk_names_free(mk_names_t* t)
{
    int c;
    if (!t)
        return;
    for (c = 0; c < C_N; c++)
        free(t->b[c]);
    free(t->e);
    free(t);
}

size_t mk_names_count(const mk_names_t* t)
{
    return t->live;
}

const char* mk_names_domain(const mk_names_t* t)
{
    return t->domain;
}

static void attach(mk_names_t* t, uint32_t idx)
{
    ent_t* e = &t->e[idx];
    int c;
    for (c = 0; c < C_N; c++) {
        uint32_t h = hent(e, c) & (uint32_t)(t->nb - 1);
        e->nx[c] = t->b[c][h];
        t->b[c][h] = idx;
    }
}

static void detach(mk_names_t* t, uint32_t idx)
{
    ent_t* e = &t->e[idx];
    int c;
    for (c = 0; c < C_N; c++) {
        uint32_t* pp = &t->b[c][hent(e, c) & (uint32_t)(t->nb - 1)];
        while (*pp != NONE && *pp != idx)
            pp = &t->e[*pp].nx[c];
        if (*pp == idx)
            *pp = e->nx[c];
    }
}

static int rebuild(mk_names_t* t, size_t nb)
{
    uint32_t* nbk[C_N];
    size_t i;
    int c;
    for (c = 0; c < C_N; c++) {
        nbk[c] = (uint32_t*)malloc(nb * sizeof(uint32_t));
        if (!nbk[c]) {
            while (c-- > 0)
                free(nbk[c]);
            return -1;
        }
        for (i = 0; i < nb; i++)
            nbk[c][i] = NONE;
    }
    for (c = 0; c < C_N; c++) {
        free(t->b[c]);
        t->b[c] = nbk[c];
    }
    t->nb = nb;
    for (i = 0; i < t->n; i++)
        if (t->e[i].used)
            attach(t, (uint32_t)i);
    return 0;
}

static uint32_t find_id(const mk_names_t* t, uint32_t id)
{
    uint32_t i;
    if (!t->nb)
        return NONE;
    for (i = t->b[C_ID][(id * 2654435761u) & (uint32_t)(t->nb - 1)]; i != NONE; i = t->e[i].nx[C_ID])
        if (t->e[i].id == id)
            return i;
    return NONE;
}

static int name_ok(const char* s, size_t n)
{
    size_t i;
    if (n == 0 || n > MK_NAME_MAX)
        return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return 0;
    }
    return s[0] != '-' && s[n - 1] != '-';
}

int mk_names_set(mk_names_t* t, uint32_t id, const char* name, const uint8_t ip4[4], const uint8_t ip6[16])
{
    uint32_t idx = find_id(t, id);
    size_t n = strlen(name);
    ent_t* e;
    uint32_t owner;
    if (!name_ok(name, n) || (!mk_names_find(t, name, n, &owner, NULL, NULL) && owner != id))
        return MK_E_NAME;
    if (!t->nb || (idx == NONE && (t->live + 1) * 2 > t->nb))
        if (rebuild(t, t->nb ? t->nb * 2 : 64))
            return MK_E_NOMEM;
    if (idx != NONE)
        detach(t, idx);
    else {
        if (t->free_head != NONE) {
            idx = t->free_head;
            t->free_head = t->e[idx].nx[0];
        } else {
            if (t->n == t->cap) {
                size_t nc = t->cap ? t->cap * 2 : 16;
                ent_t* ne = (ent_t*)realloc(t->e, nc * sizeof *ne);
                if (!ne)
                    return MK_E_NOMEM;
                t->e = ne;
                t->cap = nc;
            }
            idx = (uint32_t)t->n++;
        }
        t->live++;
    }
    e = &t->e[idx];
    memset(e, 0, sizeof *e);
    e->used = 1;
    e->id = id;
    e->nn = (uint8_t)n;
    memcpy(e->name, name, n + 1);
    memcpy(e->ip4, ip4, 4);
    memcpy(e->ip6, ip6, 16);
    attach(t, idx);
    return 0;
}

int mk_names_del(mk_names_t* t, uint32_t id)
{
    uint32_t idx = find_id(t, id);
    if (idx == NONE)
        return -1;
    detach(t, idx);
    t->e[idx].used = 0;
    t->e[idx].nx[0] = t->free_head;
    t->free_head = idx;
    t->live--;
    return 0;
}

static const ent_t* by_name(const mk_names_t* t, const char* s, size_t n)
{
    uint32_t i;
    ent_t probe;
    if (!t->nb)
        return NULL;
    memcpy(probe.name, s, n < MK_NAME_MAX ? n : MK_NAME_MAX);
    probe.nn = (uint8_t)(n < MK_NAME_MAX ? n : MK_NAME_MAX);
    for (i = t->b[C_NAME][hent(&probe, C_NAME) & (uint32_t)(t->nb - 1)]; i != NONE; i = t->e[i].nx[C_NAME]) {
        const ent_t* e = &t->e[i];
        size_t k;
        if (e->nn != n)
            continue;
        for (k = 0; k < n; k++) {
            char c = s[k];
            if (c >= 'A' && c <= 'Z')
                c = (char)(c + 32);
            if (c != e->name[k])
                break;
        }
        if (k == n)
            return e;
    }
    return NULL;
}

static const ent_t* by_ip4(const mk_names_t* t, const uint8_t* ip)
{
    uint32_t i;
    if (!t->nb)
        return NULL;
    for (i = t->b[C_IP4][fnv(ip, 4, 0) & (uint32_t)(t->nb - 1)]; i != NONE; i = t->e[i].nx[C_IP4])
        if (memcmp(t->e[i].ip4, ip, 4) == 0)
            return &t->e[i];
    return NULL;
}

static const ent_t* by_ip6(const mk_names_t* t, const uint8_t* ip)
{
    uint32_t i;
    if (!t->nb)
        return NULL;
    for (i = t->b[C_IP6][fnv(ip, 16, 0) & (uint32_t)(t->nb - 1)]; i != NONE; i = t->e[i].nx[C_IP6])
        if (memcmp(t->e[i].ip6, ip, 16) == 0)
            return &t->e[i];
    return NULL;
}

static int in_domain(const mk_names_t* t, const char* s, size_t n, size_t* hostn)
{
    size_t i;
    if (n && s[n - 1] == '.')
        n--;
    if (n == 0)
        return 0;
    if (n > t->dn + 1 && s[n - t->dn - 1] == '.') {
        for (i = 0; i < t->dn; i++) {
            char c = s[n - t->dn + i];
            if (c >= 'A' && c <= 'Z')
                c = (char)(c + 32);
            if (c != t->domain[i])
                return 0;
        }
        *hostn = n - t->dn - 1;
        return 1;
    }
    if (memchr(s, '.', n))
        return 0;
    *hostn = n;
    return 1;
}

int mk_names_find(const mk_names_t* t, const char* name, size_t n, uint32_t* id, uint8_t ip4[4], uint8_t ip6[16])
{
    size_t hn;
    const ent_t* e;
    if (!in_domain(t, name, n, &hn) || hn == 0 || memchr(name, '.', hn) || !(e = by_name(t, name, hn)))
        return -1;
    if (id)
        *id = e->id;
    if (ip4)
        memcpy(ip4, e->ip4, 4);
    if (ip6)
        memcpy(ip6, e->ip6, 16);
    return 0;
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int ci_suffix(const char* s, size_t n, const char* suf)
{
    size_t k = strlen(suf), i;
    if (n < k)
        return 0;
    for (i = 0; i < k; i++) {
        char c = s[n - k + i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
        if (c != suf[i])
            return 0;
    }
    return 1;
}

static int ptr4(const char* s, size_t n, uint8_t ip[4])
{
    unsigned part[4], np = 0, v = 0, d = 0;
    size_t i;
    for (i = 0; i < n - 13; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9') {
            v = v * 10 + (unsigned)(c - '0');
            d++;
            if (d > 3 || v > 255)
                return -1;
        } else if (c == '.') {
            if (d == 0 || np >= 3)
                return -1;
            part[np++] = v;
            v = d = 0;
        } else
            return -1;
    }
    if (d == 0 || np != 3)
        return -1;
    part[3] = v;
    for (i = 0; i < 4; i++)
        ip[i] = (uint8_t)part[3 - i];
    return 0;
}

static int ptr6(const char* s, size_t n, uint8_t ip[16])
{
    size_t i;
    if (n != 72)
        return -1;
    for (i = 0; i < 32; i++) {
        int h = hexv(s[i * 2]);
        size_t b = 15 - i / 2;
        if (h < 0 || s[i * 2 + 1] != '.')
            return -1;
        if (i % 2 == 0)
            ip[b] = (uint8_t)h;
        else
            ip[b] = (uint8_t)(ip[b] | (h << 4));
    }
    return 0;
}

static int labels_plain(const uint8_t* q)
{
    size_t p, k;
    for (p = DYN_DNS_HDR_LEN; q[p]; p += 1u + q[p])
        for (k = 1; k <= q[p]; k++)
            if (!q[p + k] || q[p + k] == '.')
                return 0;
    return 1;
}

static int answer_rr(uint8_t* out, size_t cap, size_t* off, unsigned type, const uint8_t* rd, unsigned rn, unsigned* cnt)
{
    int r = dyn_dns_add_answer(out, cap, *off, (uint16_t)type, MK_DNS_TTL, rd, (uint16_t)rn);
    if (r < 0)
        return -1;
    *off = (size_t)r;
    (*cnt)++;
    return 0;
}

int mk_names_answer(const mk_names_t* t, const uint8_t* q, size_t qn, uint8_t* out, size_t cap)
{
    dyn_dns_hdr_t h;
    char qname[DYN_DNS_MAX_NAME + 1];
    int after, off, rcode = 0;
    unsigned qtype, qclass, cnt = 0;
    size_t hn, o, nl;
    const ent_t* e = NULL;
    if (dyn_dns_hdr_decode(q, qn, &h) < 0 || (h.flags & 0x8000) || h.qdcount != 1)
        return 0;
    after = dyn_dns_name_decode(q, qn, DYN_DNS_HDR_LEN, qname, sizeof qname);
    if (after < 0 || (size_t)after + 4 > qn)
        return 0;
    qtype = (unsigned)(q[after] << 8 | q[after + 1]);
    qclass = (unsigned)(q[after + 2] << 8 | q[after + 3]);
    nl = strlen(qname);
    if (((h.flags >> 11) & 15) != 0)
        rcode = 4;
    else if ((qclass != DYN_DNS_C_IN && qclass != 255) || !labels_plain(q))
        rcode = 5;
    else if (ci_suffix(qname, nl, ".in-addr.arpa") && nl > 13) {
        uint8_t ip[4];
        if (ptr4(qname, nl, ip) < 0)
            rcode = 1;
        else if (!(e = by_ip4(t, ip)))
            rcode = (ip[0] == 100 && (ip[1] & 0xC0) == 64) ? 3 : 5;
    } else if (ci_suffix(qname, nl, ".ip6.arpa") && nl > 9) {
        uint8_t ip[16];
        if (ptr6(qname, nl, ip) < 0)
            rcode = 1;
        else if (!(e = by_ip6(t, ip)))
            rcode = (ip[0] == 0xfd) ? 3 : 5;
    } else if (!in_domain(t, qname, nl, &hn))
        rcode = 5;
    else if (hn == 0 || memchr(qname, '.', hn) || !(e = by_name(t, qname, hn)))
        rcode = 3;
    off = dyn_dns_begin_response(q, qn, rcode, out, cap);
    if (off < 0)
        return 0;
    o = (size_t)off;
    out[2] = (uint8_t)(out[2] | 0x04);
    if (e && rcode == 0) {
        int ptr = ci_suffix(qname, nl, ".arpa");
        if (ptr && (qtype == DYN_DNS_T_PTR || qtype == 255)) {
            uint8_t nm[MK_NAME_MAX * 2 + 4];
            char fq[MK_NAME_MAX * 2 + 4];
            int k = snprintf(fq, sizeof fq, "%s.%s", e->name, t->domain);
            k = k > 0 ? dyn_dns_name_encode(fq, nm, sizeof nm) : -1;
            if (k < 0 || answer_rr(out, cap, &o, DYN_DNS_T_PTR, nm, (unsigned)k, &cnt))
                return 0;
        } else if (!ptr) {
            if ((qtype == DYN_DNS_T_A || qtype == 255) && answer_rr(out, cap, &o, DYN_DNS_T_A, e->ip4, 4, &cnt))
                return 0;
            if ((qtype == DYN_DNS_T_AAAA || qtype == 255) && answer_rr(out, cap, &o, DYN_DNS_T_AAAA, e->ip6, 16, &cnt))
                return 0;
        }
    }
    dyn_dns_set_ancount(out, (uint16_t)cnt);
    return (int)o;
}
