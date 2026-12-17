#include "mk-coord.h"

#include "../dyn-wgcrypto.h"

#include <stdio.h>
#include <stdlib.h>

enum { K_UPSERT = 1, K_REMOVE = 2, ID_SLOT_MASK = 0xFFFFFF };

typedef struct {
    uint8_t pub[32], fp[32];
    char name[MK_NAME_MAX + 1];
    uint64_t mver, expiry, offline_ms, born;
    rtc_addr* ep;
    uint32_t next_free;
    uint16_t user, tag[MK_NODE_TAGS];
    uint8_t alive, online, expired, eph, ntags, nep;
} cnode_t;

typedef struct {
    uint8_t hash[32];
    uint16_t user, tag[MK_NODE_TAGS];
    uint8_t ntags, reusable, ephemeral, used, revoked;
    uint64_t expires;
} akey_t;

typedef struct {
    uint32_t id;
    uint8_t kind;
    uint64_t ver;
} chg_t;

typedef struct {
    uint64_t a, b;
    uint64_t pol;
    uint8_t v, set;
} vc_t;

enum { VC_N = 4096, STR_MAX = 64 };

struct mk_coord {
    char domain[MK_NAME_MAX + 1];
    uint32_t max_nodes;
    uint64_t eph_ms, ttl_ms;
    cnode_t* n;
    uint8_t* gen;
    uint32_t nslots, cap, free_head, live;
    uint32_t* pidx;
    size_t pcap;
    uint64_t seed;
    char (*strs)[STR_MAX];
    uint32_t nstrs, capstrs;
    uint32_t* sidx;
    size_t scap;
    akey_t* keys;
    size_t nkeys, capkeys;
    uint32_t* kidx;
    size_t kcap;
    chg_t* log;
    uint64_t log_n, ver, pol_ver, births;
    mk_policy_t* pol;
    mk_names_t* names;
    uint32_t nhint[1024][2];
    vc_t vc[VC_N];
};

void mk_ip_of(uint32_t slot, uint8_t ip4[4], uint8_t ip6[16])
{
    uint32_t idx = slot + 2, v;
    if (idx >= 0x246464u)
        idx++;
    v = 0x64400000u + idx;
    rtc_wr32(ip4, v);
    memset(ip6, 0, 16);
    ip6[0] = 0xfd;
    ip6[1] = 0x6d;
    ip6[2] = 0x65;
    ip6[3] = 0x73;
    ip6[4] = 0x68;
    rtc_wr32(ip6 + 12, idx);
}

static uint32_t slot_of(const mk_coord_t* c, uint32_t id)
{
    uint32_t s = id & ID_SLOT_MASK;
    if (s == 0 || s > c->nslots)
        return 0xFFFFFFFFu;
    s--;
    return c->n[s].alive && c->gen[s] == (uint8_t)(id >> 24) ? s : 0xFFFFFFFFu;
}

static uint32_t id_of(const mk_coord_t* c, uint32_t slot)
{
    return ((uint32_t)c->gen[slot] << 24) | (slot + 1);
}

static uint64_t pkey(const mk_coord_t* c, const uint8_t* pub)
{
    uint64_t k = rtc_rd64(pub) ^ c->seed;
    k ^= k >> 32;
    k *= 0x9E3779B97F4A7C15ULL;
    return k ^ (k >> 29);
}

static int pidx_grow(mk_coord_t* c)
{
    size_t nc = c->pcap ? c->pcap * 2 : 1024, i;
    uint32_t* np = (uint32_t*)mk_calloc_arr(nc, sizeof(uint32_t));
    if (!np)
        return -1;
    for (i = 0; i < c->nslots; i++)
        if (c->n[i].alive) {
            size_t h = pkey(c, c->n[i].pub) & (nc - 1);
            while (np[h])
                h = (h + 1) & (nc - 1);
            np[h] = (uint32_t)i + 1;
        }
    free(c->pidx);
    c->pidx = np;
    c->pcap = nc;
    return 0;
}

static uint32_t pfind(const mk_coord_t* c, const uint8_t* pub)
{
    size_t h;
    if (!c->pcap)
        return 0xFFFFFFFFu;
    h = pkey(c, pub) & (c->pcap - 1);
    while (c->pidx[h]) {
        uint32_t s = c->pidx[h] - 1;
        if (mk_ct_eq(c->n[s].pub, pub, 32))
            return s;
        h = (h + 1) & (c->pcap - 1);
    }
    return 0xFFFFFFFFu;
}

static void pinsert(mk_coord_t* c, uint32_t slot)
{
    size_t h = pkey(c, c->n[slot].pub) & (c->pcap - 1);
    while (c->pidx[h])
        h = (h + 1) & (c->pcap - 1);
    c->pidx[h] = slot + 1;
}

static void pdelete(mk_coord_t* c, uint32_t slot)
{
    size_t h = pkey(c, c->n[slot].pub) & (c->pcap - 1), j, k;
    while (c->pidx[h] != slot + 1)
        h = (h + 1) & (c->pcap - 1);
    c->pidx[h] = 0;
    j = h;
    for (;;) {
        j = (j + 1) & (c->pcap - 1);
        if (!c->pidx[j])
            break;
        k = pkey(c, c->n[c->pidx[j] - 1].pub) & (c->pcap - 1);
        if ((j > h && (k <= h || k > j)) || (j < h && (k <= h && k > j))) {
            c->pidx[h] = c->pidx[j];
            c->pidx[j] = 0;
            h = j;
        }
    }
}

static uint16_t intern(mk_coord_t* c, const char* s, size_t n, int* err)
{
    uint32_t h = 2166136261u;
    size_t i, m;
    for (i = 0; i < n; i++)
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    if (c->nstrs * 2 + 2 > c->scap) {
        size_t nc = c->scap ? c->scap * 2 : 64;
        uint32_t* ns = (uint32_t*)mk_calloc_arr(nc, sizeof(uint32_t));
        if (!ns) {
            *err = 1;
            return 0;
        }
        for (i = 0; i < c->nstrs; i++) {
            uint32_t g = 2166136261u;
            size_t k, l = strlen(c->strs[i]);
            for (k = 0; k < l; k++)
                g = (g ^ (uint8_t)c->strs[i][k]) * 16777619u;
            m = g & (nc - 1);
            while (ns[m])
                m = (m + 1) & (nc - 1);
            ns[m] = (uint32_t)i + 1;
        }
        free(c->sidx);
        c->sidx = ns;
        c->scap = nc;
    }
    m = h & (c->scap - 1);
    while (c->sidx[m]) {
        const char* t = c->strs[c->sidx[m] - 1];
        if (strlen(t) == n && memcmp(t, s, n) == 0)
            return (uint16_t)(c->sidx[m] - 1);
        m = (m + 1) & (c->scap - 1);
    }
    if (c->nstrs >= 0xFFFF || n >= STR_MAX) {
        *err = 1;
        return 0;
    }
    if (c->nstrs == c->capstrs) {
        size_t nc = c->capstrs ? c->capstrs * 2 : 32;
        char(*np)[STR_MAX] = (char(*)[STR_MAX])mk_realloc_arr(c->strs, nc, STR_MAX);
        if (!np) {
            *err = 1;
            return 0;
        }
        c->strs = np;
        c->capstrs = (uint32_t)nc;
    }
    memcpy(c->strs[c->nstrs], s, n);
    c->strs[c->nstrs][n] = 0;
    c->sidx[m] = c->nstrs + 1;
    return (uint16_t)c->nstrs++;
}

mk_coord_t* mk_coord_new(const mk_coord_cfg_t* cfg)
{
    mk_coord_t* c = (mk_coord_t*)calloc(1, sizeof *c);
    const char* d = cfg && cfg->domain ? cfg->domain : "mesh";
    if (!c)
        return NULL;
    c->log = (chg_t*)calloc(MK_LOG_CAP, sizeof(chg_t));
    c->names = mk_names_new(d);
    if (!c->log || !c->names || (!(c->seed = cfg ? cfg->seed : 0) && wg_random((uint8_t*)&c->seed, sizeof c->seed) < 0)) {
        mk_coord_free(c);
        return NULL;
    }
    snprintf(c->domain, sizeof c->domain, "%s", d);
    c->max_nodes = cfg && cfg->max_nodes && cfg->max_nodes < MK_COORD_MAX_NODES ? cfg->max_nodes : MK_COORD_MAX_NODES;
    c->eph_ms = cfg ? cfg->ephemeral_ms : 0;
    c->ttl_ms = cfg ? cfg->key_ttl_ms : 0;
    c->free_head = 0xFFFFFFFFu;
    c->ver = 1;
    c->pol_ver = 1;
    return c;
}

void mk_coord_free(mk_coord_t* c)
{
    uint32_t i;
    if (!c)
        return;
    for (i = 0; i < c->nslots; i++)
        free(c->n[i].ep);
    free(c->n);
    free(c->gen);
    free(c->pidx);
    free(c->strs);
    free(c->sidx);
    free(c->keys);
    free(c->kidx);
    free(c->log);
    mk_names_free(c->names);
    free(c);
}

void mk_cursor_init(mk_cursor_t* cur)
{
    memset(cur, 0, sizeof *cur);
}

int mk_coord_set_policy(mk_coord_t* c, mk_policy_t* p)
{
    c->pol = p;
    c->pol_ver++;
    c->ver++;
    return 0;
}

static void log_add(mk_coord_t* c, uint32_t id, int kind)
{
    chg_t* e = &c->log[c->log_n % MK_LOG_CAP];
    e->id = id;
    e->kind = (uint8_t)kind;
    e->ver = ++c->ver;
    c->log_n++;
}

static void touch(mk_coord_t* c, uint32_t slot)
{
    log_add(c, id_of(c, slot), K_UPSERT);
    c->n[slot].mver = c->ver;
}

static void fill_ident(const mk_coord_t* c, uint32_t slot, mk_peer_t* p)
{
    const cnode_t* n = &c->n[slot];
    unsigned i;
    memset(p, 0, sizeof *p);
    p->id = id_of(c, slot);
    p->flags = (uint8_t)((n->online ? MK_PF_ONLINE : 0) | (n->expired ? MK_PF_EXPIRED : 0));
    memcpy(p->pub, n->pub, 32);
    memcpy(p->fp, n->fp, 32);
    mk_ip_of(slot, p->ip4, p->ip6);
    p->name_n = (uint8_t)strlen(n->name);
    memcpy(p->name, n->name, p->name_n);
    if (n->ntags == 0) {
        p->user_n = (uint8_t)strlen(c->strs[n->user]);
        memcpy(p->user, c->strs[n->user], p->user_n);
    }
    p->ntags = n->ntags;
    for (i = 0; i < n->ntags; i++)
        snprintf(p->tag[i], sizeof p->tag[i], "%s", c->strs[n->tag[i]]);
}

static void fill_peer(const mk_coord_t* c, uint32_t slot, mk_peer_t* p)
{
    const cnode_t* n = &c->n[slot];
    fill_ident(c, slot, p);
    p->nep = n->nep;
    if (n->nep)
        memcpy(p->ep, n->ep, n->nep * sizeof(rtc_addr));
}

static int visible(mk_coord_t* c, uint32_t sa, uint32_t sb)
{
    uint32_t a = id_of(c, sa), b = id_of(c, sb), lo = a < b ? a : b, hi = a < b ? b : a;
    vc_t* e = &c->vc[((lo * 2654435761u) ^ (hi * 40503u)) & (VC_N - 1)];
    mk_peer_t pa, pb;
    uint64_t born_lo, born_hi;
    if (!c->pol)
        return 1;
    born_lo = c->n[a < b ? sa : sb].born;
    born_hi = c->n[a < b ? sb : sa].born;
    if (e->set && e->a == born_lo && e->b == born_hi && e->pol == c->pol_ver)
        return e->v;
    fill_ident(c, sa, &pa);
    fill_ident(c, sb, &pb);
    e->v = (uint8_t)mk_policy_visible(c->pol, &pa, &pb);
    e->a = born_lo;
    e->b = born_hi;
    e->pol = c->pol_ver;
    e->set = 1;
    return e->v;
}

static void key_hash(const uint8_t key[32], uint8_t out[32])
{
    static const uint8_t lbl[] = "dyna-mesh-authkey-v1";
    wg_hash2(out, lbl, sizeof lbl - 1, key, 32);
}

static akey_t* key_find(mk_coord_t* c, const uint8_t hash[32])
{
    size_t h;
    if (!c->kcap)
        return NULL;
    h = (rtc_rd64(hash) ^ c->seed) & (c->kcap - 1);
    while (c->kidx[h]) {
        akey_t* k = &c->keys[c->kidx[h] - 1];
        if (mk_ct_eq(k->hash, hash, 32))
            return k;
        h = (h + 1) & (c->kcap - 1);
    }
    return NULL;
}

int mk_coord_authkey_add(mk_coord_t* c, const uint8_t key[32], const char* user, const char* const* tags, size_t ntags, int reusable, int ephemeral, uint64_t expires_ms)
{
    akey_t k;
    uint8_t h[32];
    size_t i, hh;
    int err = 0;
    if (mk_key_zero(key) || !user || strlen(user) > MK_USER_MAX || !mk_printable(user, strlen(user)) || ntags > MK_NODE_TAGS)
        return MK_E_FORMAT;
    if (strlen(user) == 0 && ntags == 0)
        return MK_E_FORMAT;
    key_hash(key, h);
    if (key_find(c, h))
        return MK_E_STATE;
    memset(&k, 0, sizeof k);
    memcpy(k.hash, h, 32);
    k.user = intern(c, user, strlen(user), &err);
    for (i = 0; i < ntags && !err; i++) {
        size_t l = strlen(tags[i]);
        if (l < 5 || l > MK_TAGNAME_MAX || strncmp(tags[i], "tag:", 4) != 0 || !mk_printable(tags[i], l))
            return MK_E_FORMAT;
        if (c->pol && !mk_policy_tag_ok(c->pol, user, tags[i]))
            return MK_E_AUTH;
        k.tag[i] = intern(c, tags[i], l, &err);
    }
    if (err)
        return MK_E_NOMEM;
    k.ntags = (uint8_t)ntags;
    k.reusable = (uint8_t)!!reusable;
    k.ephemeral = (uint8_t)!!ephemeral;
    k.expires = expires_ms;
    if (c->nkeys + 1 > c->capkeys) {
        size_t nc = c->capkeys ? c->capkeys * 2 : 16;
        akey_t* nk = (akey_t*)realloc(c->keys, nc * sizeof *nk);
        if (!nk)
            return MK_E_NOMEM;
        c->keys = nk;
        c->capkeys = nc;
    }
    if ((c->nkeys + 1) * 2 > c->kcap) {
        size_t nc = c->kcap ? c->kcap * 2 : 32;
        uint32_t* ni = (uint32_t*)mk_calloc_arr(nc, sizeof(uint32_t));
        if (!ni)
            return MK_E_NOMEM;
        for (i = 0; i < c->nkeys; i++) {
            hh = (rtc_rd64(c->keys[i].hash) ^ c->seed) & (nc - 1);
            while (ni[hh])
                hh = (hh + 1) & (nc - 1);
            ni[hh] = (uint32_t)i + 1;
        }
        free(c->kidx);
        c->kidx = ni;
        c->kcap = nc;
    }
    c->keys[c->nkeys++] = k;
    hh = (rtc_rd64(k.hash) ^ c->seed) & (c->kcap - 1);
    while (c->kidx[hh])
        hh = (hh + 1) & (c->kcap - 1);
    c->kidx[hh] = (uint32_t)c->nkeys;
    return 0;
}

int mk_coord_authkey_revoke(mk_coord_t* c, const uint8_t key[32])
{
    uint8_t h[32];
    akey_t* k;
    key_hash(key, h);
    k = key_find(c, h);
    if (!k)
        return MK_E_STATE;
    k->revoked = 1;
    return 0;
}

static int set_eps(mk_coord_t* c, uint32_t slot, const rtc_addr* ep, unsigned n)
{
    cnode_t* nd = &c->n[slot];
    rtc_addr* ne = NULL;
    unsigned i;
    if (n > MK_MAX_EPS)
        return MK_E_LIMIT;
    for (i = 0; i < n; i++)
        if ((ep[i].fam != 4 && ep[i].fam != 6) || ep[i].port == 0)
            return MK_E_FORMAT;
    if (n) {
        ne = (rtc_addr*)malloc(n * sizeof *ne);
        if (!ne)
            return MK_E_NOMEM;
        memcpy(ne, ep, n * sizeof *ne);
    }
    free(nd->ep);
    nd->ep = ne;
    nd->nep = (uint8_t)n;
    return 0;
}

static void uniq_name(mk_coord_t* c, const char* want, size_t wn, char out[MK_NAME_MAX + 1])
{
    char base[MK_NAME_MAX + 1];
    size_t bn = mk_name_sanitize(want, wn, base), k = 2, ol;
    uint32_t tag = 2166136261u, *hint;
    size_t hi;
    memcpy(out, base, bn + 1);
    for (hi = 0; hi < bn; hi++)
        tag = (tag ^ (uint8_t)base[hi]) * 16777619u;
    hint = c->nhint[tag & 1023];
    ol = bn;
    if (hint[0] == tag && hint[1] > 2)
        k = hint[1];
    else if (mk_names_find(c->names, out, ol, NULL, NULL, NULL) != 0)
        return;
    while (mk_names_find(c->names, out, ol, NULL, NULL, NULL) == 0) {
        char suf[16];
        int sl = snprintf(suf, sizeof suf, "-%zu", k++);
        size_t keep = bn + (size_t)sl > MK_NAME_MAX ? MK_NAME_MAX - (size_t)sl : bn;
        memcpy(out, base, keep);
        memcpy(out + keep, suf, (size_t)sl + 1);
        ol = keep + (size_t)sl;
    }
    hint[0] = tag;
    hint[1] = (uint32_t)k;
}

static void fill_registered(const mk_coord_t* c, uint32_t slot, mk_registered_t* out)
{
    memset(out, 0, sizeof *out);
    out->id = id_of(c, slot);
    mk_ip_of(slot, out->ip4, out->ip6);
    out->domain_n = (uint8_t)strlen(c->domain);
    memcpy(out->domain, c->domain, out->domain_n);
    out->version = c->ver;
    out->expiry_ms = c->n[slot].expiry;
}

int mk_coord_register(mk_coord_t* c, const mk_auth_t* who, const mk_register_t* reg, uint64_t now_ms, mk_registered_t* out, int* code)
{
    const uint8_t* pub = who->x_pub;
    uint32_t slot;
    uint8_t h[32];
    akey_t* k;
    cnode_t* nd;
    int rc;
    unsigned i;
    *code = 0;
    if (!who->ok) {
        *code = MK_ERR_AUTH;
        return MK_E_AUTH;
    }
    slot = pfind(c, pub);
    if (mk_key_zero(pub)) {
        *code = MK_ERR_BAD_REQUEST;
        return MK_E_FORMAT;
    }
    if (slot != 0xFFFFFFFFu) {
        nd = &c->n[slot];
        if (!mk_ct_eq(nd->fp, who->fp, 32)) {
            *code = MK_ERR_AUTH;
            return MK_E_AUTH;
        }
        if (nd->expired || (nd->expiry && now_ms >= nd->expiry)) {
            *code = MK_ERR_EXPIRED;
            return MK_E_AUTH;
        }
        if (reg->nep && (rc = set_eps(c, slot, reg->ep, reg->nep)) != 0) {
            *code = MK_ERR_BAD_REQUEST;
            return rc;
        }
        nd->online = 1;
        nd->offline_ms = 0;
        touch(c, slot);
        fill_registered(c, slot, out);
        return 0;
    }
    key_hash(reg->authkey, h);
    k = key_find(c, h);
    if (!k || k->revoked || (k->expires && now_ms >= k->expires) || (!k->reusable && k->used)) {
        *code = MK_ERR_AUTH;
        return MK_E_AUTH;
    }
    if (c->live >= c->max_nodes) {
        *code = MK_ERR_LIMIT;
        return MK_E_LIMIT;
    }
    if (!c->pcap || (size_t)(c->live + 1) * 2 > c->pcap)
        if (pidx_grow(c)) {
            *code = MK_ERR_INTERNAL;
            return MK_E_NOMEM;
        }
    if (c->free_head != 0xFFFFFFFFu) {
        slot = c->free_head;
        c->free_head = c->n[slot].next_free;
    } else {
        if (c->nslots == c->cap) {
            size_t nc = c->cap ? c->cap * 2 : 64;
            cnode_t* nn = (cnode_t*)realloc(c->n, nc * sizeof *nn);
            uint8_t* ng;
            if (!nn) {
                *code = MK_ERR_INTERNAL;
                return MK_E_NOMEM;
            }
            c->n = nn;
            ng = (uint8_t*)mk_realloc_arr(c->gen, nc, 1);
            if (!ng) {
                *code = MK_ERR_INTERNAL;
                return MK_E_NOMEM;
            }
            c->gen = ng;
            memset(ng + c->cap, 0, nc - c->cap);
            c->cap = (uint32_t)nc;
        }
        slot = c->nslots++;
    }
    nd = &c->n[slot];
    memset(nd, 0, sizeof *nd);
    memcpy(nd->pub, pub, 32);
    memcpy(nd->fp, who->fp, 32);
    uniq_name(c, reg->name, reg->name_n, nd->name);
    nd->user = k->user;
    nd->ntags = k->ntags;
    for (i = 0; i < k->ntags; i++)
        nd->tag[i] = k->tag[i];
    nd->eph = k->ephemeral;
    nd->born = ++c->births;
    nd->alive = 1;
    nd->online = 1;
    nd->expiry = !c->ttl_ms ? 0 : c->ttl_ms > UINT64_MAX - now_ms ? UINT64_MAX : now_ms + c->ttl_ms;
    if (reg->nep && (rc = set_eps(c, slot, reg->ep, reg->nep)) != 0) {
        nd->alive = 0;
        nd->next_free = c->free_head;
        c->free_head = slot;
        *code = MK_ERR_BAD_REQUEST;
        return rc;
    }
    {
        uint8_t ip4[4], ip6[16];
        mk_ip_of(slot, ip4, ip6);
        rc = mk_names_set(c->names, id_of(c, slot), nd->name, ip4, ip6);
        if (rc) {
            free(nd->ep);
            nd->ep = NULL;
            nd->alive = 0;
            nd->next_free = c->free_head;
            c->free_head = slot;
            *code = MK_ERR_INTERNAL;
            return rc;
        }
    }
    pinsert(c, slot);
    k->used = 1;
    c->live++;
    touch(c, slot);
    fill_registered(c, slot, out);
    return 0;
}

int mk_coord_remove(mk_coord_t* c, uint32_t id)
{
    uint32_t slot = slot_of(c, id);
    cnode_t* nd;
    if (slot == 0xFFFFFFFFu)
        return MK_E_STATE;
    nd = &c->n[slot];
    pdelete(c, slot);
    mk_names_del(c->names, id);
    free(nd->ep);
    nd->ep = NULL;
    nd->alive = 0;
    nd->online = 0;
    mk_wipe(nd->pub, 32);
    c->gen[slot]++;
    nd->next_free = c->free_head;
    c->free_head = slot;
    c->live--;
    log_add(c, id, K_REMOVE);
    return 0;
}

int mk_coord_set_eps(mk_coord_t* c, uint32_t id, const rtc_addr* ep, unsigned n)
{
    uint32_t slot = slot_of(c, id);
    int rc;
    if (slot == 0xFFFFFFFFu)
        return MK_E_STATE;
    rc = set_eps(c, slot, ep, n);
    if (rc == 0)
        touch(c, slot);
    return rc;
}

int mk_coord_set_online(mk_coord_t* c, uint32_t id, int online, uint64_t now_ms)
{
    uint32_t slot = slot_of(c, id);
    cnode_t* nd;
    if (slot == 0xFFFFFFFFu)
        return MK_E_STATE;
    nd = &c->n[slot];
    if (nd->online == (uint8_t)!!online)
        return 0;
    nd->online = (uint8_t)!!online;
    nd->offline_ms = online ? 0 : now_ms;
    touch(c, slot);
    return 0;
}

int mk_coord_rotate(mk_coord_t* c, const mk_auth_t* old, const mk_auth_t* fresh)
{
    uint32_t slot;
    if (!old->ok || !fresh->ok)
        return MK_E_AUTH;
    slot = pfind(c, old->x_pub);
    if (slot == 0xFFFFFFFFu)
        return MK_E_STATE;
    if (!mk_ct_eq(c->n[slot].fp, old->fp, 32))
        return MK_E_AUTH;
    if (mk_key_zero(fresh->x_pub) || pfind(c, fresh->x_pub) != 0xFFFFFFFFu)
        return MK_E_FORMAT;
    pdelete(c, slot);
    memcpy(c->n[slot].pub, fresh->x_pub, 32);
    memcpy(c->n[slot].fp, fresh->fp, 32);
    pinsert(c, slot);
    touch(c, slot);
    return 0;
}

int mk_coord_tick(mk_coord_t* c, uint64_t now_ms)
{
    uint32_t i, changes = 0;
    for (i = 0; i < c->nslots; i++) {
        cnode_t* nd = &c->n[i];
        if (!nd->alive)
            continue;
        if (nd->expiry && now_ms >= nd->expiry && !nd->expired) {
            nd->expired = 1;
            if (nd->online)
                nd->offline_ms = now_ms;
            nd->online = 0;
            touch(c, i);
            changes++;
        } else if (nd->eph && !nd->online && c->eph_ms && now_ms >= nd->offline_ms && now_ms - nd->offline_ms >= c->eph_ms) {
            mk_coord_remove(c, id_of(c, i));
            changes++;
        }
    }
    return (int)changes;
}

uint32_t mk_coord_find_pub(const mk_coord_t* c, const uint8_t pub[32])
{
    uint32_t s = pfind(c, pub);
    return s == 0xFFFFFFFFu ? 0 : id_of(c, s);
}

int mk_coord_get(const mk_coord_t* c, uint32_t id, mk_peer_t* out)
{
    uint32_t slot = slot_of(c, id);
    if (slot == 0xFFFFFFFFu)
        return MK_E_STATE;
    fill_peer(c, slot, out);
    return 0;
}

int mk_coord_next(const mk_coord_t* c, size_t* cursor, mk_peer_t* out)
{
    size_t s;
    if (!c || !cursor || !out)
        return 0;
    for (s = *cursor; s < c->nslots; s++) {
        if (c->n[s].alive) {
            fill_peer(c, (uint32_t)s, out);
            *cursor = s + 1;
            return 1;
        }
    }
    *cursor = c->nslots;
    return 0;
}

uint32_t mk_coord_count(const mk_coord_t* c)
{
    return c->live;
}

const char* mk_coord_domain(const mk_coord_t* c)
{
    return c ? c->domain : "";
}

uint64_t mk_coord_version(const mk_coord_t* c)
{
    return c->ver;
}

uint64_t mk_coord_pol_version(const mk_coord_t* c)
{
    return c->pol_ver;
}

int mk_coord_dns(const mk_coord_t* c, const uint8_t* q, size_t qn, uint8_t* out, size_t cap)
{
    return mk_names_answer(c->names, q, qn, out, cap);
}

int mk_coord_resolve(const mk_coord_t* c, const char* name, size_t n, uint32_t* id, uint8_t ip4[4], uint8_t ip6[16], char out_name[MK_NAME_MAX + 1])
{
    uint32_t nid = 0, s;
    if (!c || !name || !n)
        return MK_E_FORMAT;
    if (mk_names_find(c->names, name, n, &nid, ip4, ip6) != 0)
        return MK_E_STATE;
    s = slot_of(c, nid);
    if (s == 0xFFFFFFFFu)
        return MK_E_STATE;
    if (id)
        *id = nid;
    if (out_name)
        snprintf(out_name, MK_NAME_MAX + 1, "%s", c->n[s].name);
    return MK_E_OK;
}

int mk_coord_can_relay(mk_coord_t* c, uint32_t a, uint32_t b)
{
    uint32_t sa = slot_of(c, a), sb = slot_of(c, b);
    if (sa == 0xFFFFFFFFu || sb == 0xFFFFFFFFu || sa == sb || c->n[sa].expired || c->n[sb].expired)
        return 0;
    return visible(c, sa, sb);
}

int mk_coord_filter_msg(const mk_coord_t* c, uint32_t id, uint8_t* out, size_t cap)
{
    uint32_t slot = slot_of(c, id);
    mk_filter_t* f = NULL;
    mk_peer_t me;
    int rc;
    if (slot == 0xFFFFFFFFu || cap < 16)
        return MK_E_STATE;
    if (cap > MK_MSG_MAX)
        cap = MK_MSG_MAX;
    if (c->pol) {
        fill_ident(c, slot, &me);
        rc = mk_policy_filter(c->pol, &me, &f);
    } else
        rc = mk_policy_filter_allow_all(&f);
    if (rc)
        return rc;
    out[0] = MK_M_FILTER;
    rtc_wr64(out + 1, c->pol_ver);
    rc = mk_filter_encode(f, out + 9, cap - 9);
    mk_filter_free(f);
    return rc < 0 ? rc : rc + 9;
}

int mk_coord_netmap(mk_coord_t* c, uint32_t self_id, mk_cursor_t* cur, uint8_t* out, size_t cap)
{
    uint32_t self = slot_of(c, self_id), removed[MK_CHUNK_REMOVED], nrem = 0;
    mk_w_t w;
    unsigned np = 0;
    uint8_t flags = 0;
    mk_peer_t p;
    if (self == 0xFFFFFFFFu)
        return MK_E_STATE;
    if (cap < MK_NETMAP_MIN_CAP)
        return MK_E_FULL;
    if (cur->state == MK_CUR_DELTA && (cur->pol_ver != c->pol_ver || c->log_n - cur->pos > MK_LOG_CAP))
        cur->state = MK_CUR_NEW;
    mk_w_init(&w, out, cap);
    if (cur->state == MK_CUR_NEW) {
        cur->state = MK_CUR_FULL;
        cur->scan = 0;
        cur->target = c->ver;
        cur->target_pos = c->log_n;
        cur->pol_ver = c->pol_ver;
        flags = MK_NM_RESET;
    }
    if (cur->state == MK_CUR_FULL) {
        mk_netmap_begin(&w, flags, cur->target);
        while (cur->scan < c->nslots && np < MK_CHUNK_PEERS && w.n + MK_NM_RESERVE < cap) {
            uint32_t s = cur->scan++;
            if (c->n[s].alive && s != self && visible(c, self, s)) {
                fill_peer(c, s, &p);
                if (mk_netmap_add_peer(&w, &p))
                    return MK_E_FULL;
                np++;
            }
        }
        if (cur->scan >= c->nslots) {
            out[1] = (uint8_t)(out[1] | MK_NM_LAST);
            cur->state = MK_CUR_DELTA;
            cur->pos = cur->target_pos;
            cur->ver = cur->target;
        }
        return mk_netmap_end(&w);
    }
    mk_netmap_begin(&w, MK_NM_LAST, cur->ver);
    while (cur->pos < c->log_n && np < MK_CHUNK_PEERS && nrem < MK_CHUNK_REMOVED && w.n + 4u * nrem + MK_NM_RESERVE < cap) {
        const chg_t* e = &c->log[cur->pos % MK_LOG_CAP];
        uint32_t s;
        cur->pos++;
        cur->ver = e->ver;
        if (e->kind == K_REMOVE) {
            removed[nrem++] = e->id;
            continue;
        }
        s = slot_of(c, e->id);
        if (s != 0xFFFFFFFFu && s != self && c->n[s].mver == e->ver && visible(c, self, s)) {
            fill_peer(c, s, &p);
            if (mk_netmap_add_peer(&w, &p))
                return MK_E_FULL;
            np++;
        }
    }
    {
        uint32_t i;
        for (i = 0; i < nrem; i++)
            mk_netmap_add_removed(&w, removed[i]);
    }
    if (np == 0 && nrem == 0)
        return 0;
    if (cur->pos < c->log_n)
        out[1] = 0;
    rtc_wr64(out + 2, cur->ver);
    return mk_netmap_end(&w);
}

static const uint8_t k_coord_snap_magic[4] = { 'M', 'K', 'C', 'S' };
static const uint8_t k_coord_snap_lbl[] = "dyna-mesh-coord-snap-v1";
enum { COORD_SNAP_VER = 1, COORD_SNAP_TAG = 16 };

typedef struct {
    uint8_t* p;
    size_t n;
    size_t cap;
    int err;
} snap_buf_t;

static void sb_grow(snap_buf_t* b, size_t add)
{
    size_t need;
    if (b->err)
        return;
    if (add > SIZE_MAX - b->n) {
        b->err = 1;
        return;
    }
    need = b->n + add;
    if (need <= b->cap)
        return;
    {
        size_t nc = b->cap ? b->cap * 2 : 512;
        uint8_t* np;
        while (nc < need) {
            if (nc > SIZE_MAX / 2) {
                nc = need;
                break;
            }
            nc *= 2;
        }
        np = (uint8_t*)realloc(b->p, nc);
        if (!np) {
            b->err = 1;
            return;
        }
        b->p = np;
        b->cap = nc;
    }
}

static void sb_bytes(snap_buf_t* b, const void* src, size_t len)
{
    sb_grow(b, len);
    if (!b->err && len)
        memcpy(b->p + b->n, src, len);
    if (!b->err)
        b->n += len;
}

static void sb_u8(snap_buf_t* b, uint8_t v)
{
    sb_bytes(b, &v, 1);
}

static void sb_u16(snap_buf_t* b, uint16_t v)
{
    uint8_t t[2];
    rtc_wr16(t, v);
    sb_bytes(b, t, sizeof t);
}

static void sb_u32(snap_buf_t* b, uint32_t v)
{
    uint8_t t[4];
    rtc_wr32(t, v);
    sb_bytes(b, t, sizeof t);
}

static void sb_u64(snap_buf_t* b, uint64_t v)
{
    uint8_t t[8];
    rtc_wr64(t, v);
    sb_bytes(b, t, sizeof t);
}

typedef struct {
    const uint8_t* p;
    size_t pos;
    size_t end;
} snap_rd_t;

static int sr_take(snap_rd_t* r, void* dst, size_t len)
{
    if (len > r->end - r->pos)
        return -1;
    if (len && dst)
        memcpy(dst, r->p + r->pos, len);
    r->pos += len;
    return 0;
}

static int sr_u8(snap_rd_t* r, uint8_t* out)
{
    return sr_take(r, out, 1);
}

static int sr_u16(snap_rd_t* r, uint16_t* out)
{
    uint8_t t[2];
    if (sr_take(r, t, 2) != 0)
        return -1;
    *out = rtc_rd16(t);
    return 0;
}

static int sr_u32(snap_rd_t* r, uint32_t* out)
{
    uint8_t t[4];
    if (sr_take(r, t, 4) != 0)
        return -1;
    *out = rtc_rd32(t);
    return 0;
}

static int sr_u64(snap_rd_t* r, uint64_t* out)
{
    uint8_t t[8];
    if (sr_take(r, t, 8) != 0)
        return -1;
    *out = rtc_rd64(t);
    return 0;
}

int mk_coord_snapshot(const mk_coord_t* c, uint8_t** out, size_t* out_n)
{
    snap_buf_t b;
    size_t dlen, i;
    uint32_t log_cnt, j;
    uint8_t tag[COORD_SNAP_TAG];
    if (!c || !out || !out_n)
        return MK_E_FORMAT;
    *out = NULL;
    *out_n = 0;
    memset(&b, 0, sizeof b);
    sb_bytes(&b, k_coord_snap_magic, 4);
    sb_u32(&b, COORD_SNAP_VER);
    dlen = strlen(c->domain);
    sb_u8(&b, (uint8_t)dlen);
    sb_bytes(&b, c->domain, dlen);
    sb_u32(&b, c->max_nodes);
    sb_u64(&b, c->eph_ms);
    sb_u64(&b, c->ttl_ms);
    sb_u64(&b, c->seed);
    sb_u64(&b, c->ver);
    sb_u64(&b, c->pol_ver);
    sb_u64(&b, c->births);
    sb_u32(&b, c->nslots);
    sb_u32(&b, c->live);
    sb_u32(&b, c->free_head);
    sb_u32(&b, c->nstrs);
    sb_u32(&b, (uint32_t)c->nkeys);
    log_cnt = c->log_n > MK_LOG_CAP ? MK_LOG_CAP : (uint32_t)c->log_n;
    sb_u64(&b, c->log_n);
    sb_u32(&b, log_cnt);
    for (i = 0; i < c->nstrs && !b.err; i++) {
        size_t slen = strlen(c->strs[i]);
        sb_u8(&b, (uint8_t)slen);
        sb_bytes(&b, c->strs[i], slen);
    }
    for (i = 0; i < c->nslots && !b.err; i++) {
        const cnode_t* n = &c->n[i];
        sb_u8(&b, c->gen[i]);
        sb_u8(&b, n->alive);
        if (!n->alive) {
            sb_u32(&b, n->next_free);
            continue;
        }
        sb_bytes(&b, n->pub, 32);
        sb_bytes(&b, n->fp, 32);
        {
            size_t nlen = strlen(n->name);
            sb_u8(&b, (uint8_t)nlen);
            sb_bytes(&b, n->name, nlen);
        }
        sb_u64(&b, n->mver);
        sb_u64(&b, n->expiry);
        sb_u64(&b, n->offline_ms);
        sb_u64(&b, n->born);
        sb_u16(&b, n->user);
        sb_u8(&b, n->ntags);
        for (j = 0; j < n->ntags; j++)
            sb_u16(&b, n->tag[j]);
        sb_u8(&b, n->online);
        sb_u8(&b, n->expired);
        sb_u8(&b, n->eph);
        sb_u8(&b, n->nep);
        for (j = 0; j < n->nep; j++) {
            const rtc_addr* a = &n->ep[j];
            sb_u8(&b, a->fam);
            sb_u16(&b, a->port);
            sb_bytes(&b, a->ip, a->fam == 6 ? 16 : 4);
        }
    }
    for (i = 0; i < c->nkeys && !b.err; i++) {
        const akey_t* k = &c->keys[i];
        sb_bytes(&b, k->hash, 32);
        sb_u16(&b, k->user);
        sb_u8(&b, k->ntags);
        for (j = 0; j < k->ntags; j++)
            sb_u16(&b, k->tag[j]);
        sb_u8(&b, k->reusable);
        sb_u8(&b, k->ephemeral);
        sb_u8(&b, k->used);
        sb_u8(&b, k->revoked);
        sb_u64(&b, k->expires);
    }
    for (j = 0; j < log_cnt && !b.err; j++) {
        const chg_t* e = &c->log[(c->log_n - log_cnt + j) % MK_LOG_CAP];
        sb_u32(&b, e->id);
        sb_u8(&b, e->kind);
        sb_u64(&b, e->ver);
    }
    if (!b.err) {
        wg_blake2s(tag, sizeof tag, k_coord_snap_lbl, sizeof k_coord_snap_lbl - 1, b.p, b.n);
        sb_bytes(&b, tag, sizeof tag);
    }
    if (b.err) {
        free(b.p);
        return MK_E_NOMEM;
    }
    *out = b.p;
    *out_n = b.n;
    return MK_E_OK;
}

int mk_coord_restore(const uint8_t* blob, size_t n, const mk_coord_cfg_t* cfg, mk_coord_t** out)
{
    snap_rd_t r;
    uint8_t magic[4], dlen, tag[COORD_SNAP_TAG];
    uint32_t ver, max_nodes, nslots, live, free_head, nstrs, nkeys, log_cnt, i, alive_seen = 0;
    uint64_t eph_ms, ttl_ms, seed, cver, pol_ver, births, log_n;
    char dom[MK_NAME_MAX + 1];
    mk_coord_cfg_t ccfg;
    mk_coord_t* c = NULL;
    int err = 0;
    if (!blob || !out || n < 8 + COORD_SNAP_TAG)
        return MK_E_FORMAT;
    *out = NULL;
    wg_blake2s(tag, sizeof tag, k_coord_snap_lbl, sizeof k_coord_snap_lbl - 1, blob, n - COORD_SNAP_TAG);
    if (!mk_ct_eq(tag, blob + n - COORD_SNAP_TAG, COORD_SNAP_TAG))
        return MK_E_FORMAT;
    r.p = blob;
    r.pos = 0;
    r.end = n - COORD_SNAP_TAG;
    if (sr_take(&r, magic, 4) != 0 || memcmp(magic, k_coord_snap_magic, 4) != 0)
        return MK_E_FORMAT;
    if (sr_u32(&r, &ver) != 0 || ver != COORD_SNAP_VER)
        return MK_E_FORMAT;
    if (sr_u8(&r, &dlen) != 0 || dlen == 0 || dlen > MK_NAME_MAX)
        return MK_E_FORMAT;
    if (sr_take(&r, dom, dlen) != 0)
        return MK_E_FORMAT;
    dom[dlen] = 0;
    if (memchr(dom, 0, dlen) != NULL || !mk_domain_ok(dom))
        return MK_E_FORMAT;
    if (sr_u32(&r, &max_nodes) != 0 || sr_u64(&r, &eph_ms) != 0 || sr_u64(&r, &ttl_ms) != 0
        || sr_u64(&r, &seed) != 0 || sr_u64(&r, &cver) != 0 || sr_u64(&r, &pol_ver) != 0
        || sr_u64(&r, &births) != 0 || sr_u32(&r, &nslots) != 0 || sr_u32(&r, &live) != 0
        || sr_u32(&r, &free_head) != 0 || sr_u32(&r, &nstrs) != 0 || sr_u32(&r, &nkeys) != 0
        || sr_u64(&r, &log_n) != 0 || sr_u32(&r, &log_cnt) != 0)
        return MK_E_FORMAT;
    if (cfg && cfg->max_nodes && cfg->max_nodes < max_nodes)
        max_nodes = cfg->max_nodes;
    if (!max_nodes || max_nodes > MK_COORD_MAX_NODES || nslots > max_nodes || live > nslots)
        return MK_E_FORMAT;
    if (free_head != 0xFFFFFFFFu && free_head >= nslots)
        return MK_E_FORMAT;
    if (nstrs > 0xFFFFu || log_cnt > MK_LOG_CAP || log_cnt > log_n)
        return MK_E_FORMAT;
    memset(&ccfg, 0, sizeof ccfg);
    ccfg.domain = (cfg && cfg->domain) ? cfg->domain : dom;
    if (!mk_domain_ok(ccfg.domain))
        return MK_E_FORMAT;
    ccfg.max_nodes = max_nodes;
    ccfg.ephemeral_ms = (cfg && cfg->ephemeral_ms) ? cfg->ephemeral_ms : eph_ms;
    ccfg.key_ttl_ms = (cfg && cfg->key_ttl_ms) ? cfg->key_ttl_ms : ttl_ms;
    ccfg.seed = seed ? seed : 1;
    c = mk_coord_new(&ccfg);
    if (!c)
        return MK_E_NOMEM;
    c->ver = cver;
    c->pol_ver = pol_ver;
    c->births = births;
    c->free_head = free_head;
    c->log_n = log_n;
    for (i = 0; i < nstrs; i++) {
        uint8_t slen;
        char sbuf[STR_MAX];
        uint16_t idx;
        if (sr_u8(&r, &slen) != 0 || slen >= STR_MAX || sr_take(&r, sbuf, slen) != 0) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        sbuf[slen] = 0;
        if (memchr(sbuf, 0, slen) != NULL || !mk_printable(sbuf, slen)) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        idx = intern(c, sbuf, slen, &err);
        if (err || idx != i) {
            mk_coord_free(c);
            return err ? MK_E_NOMEM : MK_E_FORMAT;
        }
    }
    if (nslots > 0) {
        c->n = (cnode_t*)mk_calloc_arr(nslots, sizeof(cnode_t));
        c->gen = (uint8_t*)mk_calloc_arr(nslots, sizeof(uint8_t));
        if (!c->n || !c->gen) {
            mk_coord_free(c);
            return MK_E_NOMEM;
        }
        c->nslots = nslots;
        c->cap = nslots;
    }
    while (c->pcap < (size_t)live * 2 + 1) {
        if (pidx_grow(c) != 0) {
            mk_coord_free(c);
            return MK_E_NOMEM;
        }
    }
    for (i = 0; i < nslots; i++) {
        cnode_t* cn = &c->n[i];
        uint8_t nlen, j;
        uint8_t ip4[4], ip6[16];
        if (sr_u8(&r, &c->gen[i]) != 0 || sr_u8(&r, &cn->alive) != 0) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        if (!cn->alive) {
            if (sr_u32(&r, &cn->next_free) != 0 || (cn->next_free != 0xFFFFFFFFu && cn->next_free >= nslots)) {
                mk_coord_free(c);
                return MK_E_FORMAT;
            }
            continue;
        }
        if (++alive_seen > live) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        if (sr_take(&r, cn->pub, 32) != 0 || sr_take(&r, cn->fp, 32) != 0 || sr_u8(&r, &nlen) != 0
            || nlen == 0 || nlen > MK_NAME_MAX || sr_take(&r, cn->name, nlen) != 0) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        cn->name[nlen] = 0;
        if (memchr(cn->name, 0, nlen) != NULL || !mk_printable(cn->name, nlen)
            || mk_key_zero(cn->pub) || mk_key_zero(cn->fp) || pfind(c, cn->pub) != 0xFFFFFFFFu) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        if (sr_u64(&r, &cn->mver) != 0 || sr_u64(&r, &cn->expiry) != 0
            || sr_u64(&r, &cn->offline_ms) != 0 || sr_u64(&r, &cn->born) != 0
            || sr_u16(&r, &cn->user) != 0 || sr_u8(&r, &cn->ntags) != 0
            || cn->user >= c->nstrs || cn->ntags > MK_NODE_TAGS) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        for (j = 0; j < cn->ntags; j++) {
            if (sr_u16(&r, &cn->tag[j]) != 0 || cn->tag[j] >= c->nstrs) {
                mk_coord_free(c);
                return MK_E_FORMAT;
            }
        }
        if (sr_u8(&r, &cn->online) != 0 || sr_u8(&r, &cn->expired) != 0
            || sr_u8(&r, &cn->eph) != 0 || sr_u8(&r, &cn->nep) != 0 || cn->nep > MK_MAX_EPS) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        if (cn->nep > 0) {
            cn->ep = (rtc_addr*)mk_calloc_arr(cn->nep, sizeof(rtc_addr));
            if (!cn->ep) {
                mk_coord_free(c);
                return MK_E_NOMEM;
            }
            for (j = 0; j < cn->nep; j++) {
                uint8_t fam;
                uint16_t port;
                if (sr_u8(&r, &fam) != 0 || sr_u16(&r, &port) != 0
                    || (fam != 4 && fam != 6) || port == 0
                    || sr_take(&r, cn->ep[j].ip, fam == 6 ? 16 : 4) != 0) {
                    mk_coord_free(c);
                    return MK_E_FORMAT;
                }
                cn->ep[j].fam = fam;
                cn->ep[j].port = port;
            }
        }
        pinsert(c, i);
        mk_ip_of(i, ip4, ip6);
        if (mk_names_set(c->names, id_of(c, i), cn->name, ip4, ip6) != 0) {
            mk_coord_free(c);
            return MK_E_NOMEM;
        }
    }
    if (alive_seen != live) {
        mk_coord_free(c);
        return MK_E_FORMAT;
    }
    {
        uint32_t cur = c->free_head;
        uint32_t dead_walk = 0;
        while (cur != 0xFFFFFFFFu) {
            if (cur >= c->nslots || c->n[cur].alive || ++dead_walk > c->nslots) {
                mk_coord_free(c);
                return MK_E_FORMAT;
            }
            cur = c->n[cur].next_free;
        }
        if (dead_walk != c->nslots - live) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
    }
    c->live = live;
    if (nkeys > 0) {
        size_t kc = 32;
        if ((size_t)nkeys > (r.end - r.pos) / 47) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
        while (kc < (size_t)nkeys * 2 + 1) {
            if (kc > SIZE_MAX / 2) {
                mk_coord_free(c);
                return MK_E_NOMEM;
            }
            kc *= 2;
        }
        c->keys = (akey_t*)mk_calloc_arr(nkeys, sizeof(akey_t));
        c->kidx = (uint32_t*)mk_calloc_arr(kc, sizeof(uint32_t));
        if (!c->keys || !c->kidx) {
            mk_coord_free(c);
            return MK_E_NOMEM;
        }
        c->capkeys = nkeys;
        c->kcap = kc;
        for (i = 0; i < nkeys; i++) {
            akey_t k;
            uint8_t j;
            size_t hh;
            memset(&k, 0, sizeof k);
            if (sr_take(&r, k.hash, 32) != 0 || sr_u16(&r, &k.user) != 0 || sr_u8(&r, &k.ntags) != 0
                || k.user >= c->nstrs || k.ntags > MK_NODE_TAGS) {
                mk_coord_free(c);
                return MK_E_FORMAT;
            }
            for (j = 0; j < k.ntags; j++) {
                if (sr_u16(&r, &k.tag[j]) != 0 || k.tag[j] >= c->nstrs) {
                    mk_coord_free(c);
                    return MK_E_FORMAT;
                }
            }
            if (sr_u8(&r, &k.reusable) != 0 || sr_u8(&r, &k.ephemeral) != 0
                || sr_u8(&r, &k.used) != 0 || sr_u8(&r, &k.revoked) != 0
                || sr_u64(&r, &k.expires) != 0 || key_find(c, k.hash) != NULL) {
                mk_coord_free(c);
                return MK_E_FORMAT;
            }
            c->keys[c->nkeys++] = k;
            hh = (rtc_rd64(k.hash) ^ c->seed) & (c->kcap - 1);
            while (c->kidx[hh])
                hh = (hh + 1) & (c->kcap - 1);
            c->kidx[hh] = i + 1;
        }
    }
    for (i = 0; i < log_cnt; i++) {
        chg_t* e = &c->log[(log_n - log_cnt + i) % MK_LOG_CAP];
        if (sr_u32(&r, &e->id) != 0 || sr_u8(&r, &e->kind) != 0 || sr_u64(&r, &e->ver) != 0
            || (e->kind != K_UPSERT && e->kind != K_REMOVE)) {
            mk_coord_free(c);
            return MK_E_FORMAT;
        }
    }
    if (r.pos != r.end) {
        mk_coord_free(c);
        return MK_E_FORMAT;
    }
    *out = c;
    return MK_E_OK;
}
