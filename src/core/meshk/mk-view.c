#include "mk-view.h"

#include <stdlib.h>

#define NONE 0xFFFFFFFFu

enum { C_ID, C_IP4, C_IP6, C_PUB, C_N };

typedef struct {
    mk_peer_t p;
    uint32_t nx[C_N];
    uint8_t used;
} vent_t;

typedef struct {
    vent_t* e;
    size_t n, cap, live, nb;
    uint32_t free_head;
    uint32_t* b[C_N];
} store_t;

struct mk_view {
    store_t cur, pend;
    int pending;
    uint64_t version;
    mk_view_fn fn;
    void* ud;
};

static uint32_t fnv(const uint8_t* p, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static uint32_t hent(const mk_peer_t* p, int c)
{
    switch (c) {
    case C_ID:
        return p->id * 2654435761u;
    case C_IP4:
        return fnv(p->ip4, 4);
    case C_IP6:
        return fnv(p->ip6, 16);
    default:
        return fnv(p->pub, 8);
    }
}

int mk_peer_eq(const mk_peer_t* a, const mk_peer_t* b)
{
    unsigned i;
    if (a->id != b->id || a->flags != b->flags || memcmp(a->pub, b->pub, 32) || memcmp(a->fp, b->fp, 32) || memcmp(a->ip4, b->ip4, 4) || memcmp(a->ip6, b->ip6, 16)
        || a->name_n != b->name_n || a->user_n != b->user_n || a->ntags != b->ntags || a->nep != b->nep || strcmp(a->name, b->name)
        || strcmp(a->user, b->user))
        return 0;
    for (i = 0; i < a->ntags; i++)
        if (strcmp(a->tag[i], b->tag[i]))
            return 0;
    for (i = 0; i < a->nep; i++)
        if (!rtc_addr_eq(&a->ep[i], &b->ep[i]))
            return 0;
    return 1;
}

static void st_free(store_t* s)
{
    int c;
    for (c = 0; c < C_N; c++)
        free(s->b[c]);
    free(s->e);
    memset(s, 0, sizeof *s);
}

static void st_attach(store_t* s, uint32_t idx)
{
    int c;
    for (c = 0; c < C_N; c++) {
        uint32_t h = hent(&s->e[idx].p, c) & (uint32_t)(s->nb - 1);
        s->e[idx].nx[c] = s->b[c][h];
        s->b[c][h] = idx;
    }
}

static void st_detach(store_t* s, uint32_t idx)
{
    int c;
    for (c = 0; c < C_N; c++) {
        uint32_t* pp = &s->b[c][hent(&s->e[idx].p, c) & (uint32_t)(s->nb - 1)];
        while (*pp != NONE && *pp != idx)
            pp = &s->e[*pp].nx[c];
        if (*pp == idx)
            *pp = s->e[idx].nx[c];
    }
}

static int st_rebuild(store_t* s, size_t nb)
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
        free(s->b[c]);
        s->b[c] = nbk[c];
    }
    s->nb = nb;
    for (i = 0; i < s->n; i++)
        if (s->e[i].used)
            st_attach(s, (uint32_t)i);
    return 0;
}

static uint32_t st_find(const store_t* s, int c, const mk_peer_t* key)
{
    uint32_t i;
    if (!s->nb)
        return NONE;
    for (i = s->b[c][hent(key, c) & (uint32_t)(s->nb - 1)]; i != NONE; i = s->e[i].nx[c]) {
        const mk_peer_t* p = &s->e[i].p;
        if (c == C_ID ? p->id == key->id : c == C_IP4 ? memcmp(p->ip4, key->ip4, 4) == 0 : c == C_IP6 ? memcmp(p->ip6, key->ip6, 16) == 0 : memcmp(p->pub, key->pub, 32) == 0)
            return i;
    }
    return NONE;
}

static int st_put(store_t* s, const mk_peer_t* p, uint32_t* where)
{
    uint32_t idx = st_find(s, C_ID, p);
    if (idx != NONE)
        st_detach(s, idx);
    else {
        if (s->live >= MK_VIEW_MAX_PEERS)
            return -1;
        if (!s->nb || (s->live + 1) * 2 > s->nb)
            if (st_rebuild(s, s->nb ? s->nb * 2 : 64))
                return -1;
        if (s->free_head) {
            idx = s->free_head - 1;
            s->free_head = s->e[idx].nx[0];
        } else {
            if (s->n == s->cap) {
                size_t nc = s->cap ? s->cap * 2 : 16;
                vent_t* ne = (vent_t*)realloc(s->e, nc * sizeof *ne);
                if (!ne)
                    return -1;
                s->e = ne;
                s->cap = nc;
            }
            idx = (uint32_t)s->n++;
        }
        s->live++;
    }
    s->e[idx].p = *p;
    s->e[idx].used = 1;
    st_attach(s, idx);
    *where = idx;
    return 0;
}

static void st_del(store_t* s, uint32_t idx)
{
    st_detach(s, idx);
    s->e[idx].used = 0;
    s->e[idx].nx[0] = s->free_head;
    s->free_head = idx + 1;
    s->live--;
}

mk_view_t* mk_view_new(mk_view_fn fn, void* ud)
{
    mk_view_t* v = (mk_view_t*)calloc(1, sizeof *v);
    if (v) {
        v->fn = fn;
        v->ud = ud;
    }
    return v;
}

void mk_view_free(mk_view_t* v)
{
    if (!v)
        return;
    st_free(&v->cur);
    st_free(&v->pend);
    free(v);
}

static void emit(mk_view_t* v, int ev, const mk_peer_t* o, const mk_peer_t* n)
{
    if (v->fn)
        v->fn(v->ud, ev, o, n);
}

static int upsert(mk_view_t* v, const mk_peer_t* p)
{
    uint32_t idx = st_find(&v->cur, C_ID, p);
    mk_peer_t old;
    int had = idx != NONE, same;
    uint32_t w;
    if (had) {
        old = v->cur.e[idx].p;
        same = mk_peer_eq(&old, p);
    } else
        same = 0;
    if (st_put(&v->cur, p, &w))
        return -1;
    if (!had)
        emit(v, MK_V_ADD, NULL, p);
    else if (!same)
        emit(v, MK_V_CHANGE, &old, p);
    return 0;
}

int mk_view_apply(mk_view_t* v, const uint8_t* msg, size_t n)
{
    mk_netmap_t m;
    mk_peer_t p;
    uint32_t id, w;
    size_t i;
    int rc = mk_dec_netmap(msg, n, &m);
    if (rc)
        return rc;
    if (m.flags & MK_NM_RESET) {
        st_free(&v->pend);
        v->pending = 1;
    }
    while (!mk_netmap_done(&m) && m.nup) {
        if (mk_netmap_next_peer(&m, &p))
            return MK_E_FORMAT;
        if (v->pending) {
            if (st_put(&v->pend, &p, &w))
                return MK_E_NOMEM;
        } else if (upsert(v, &p))
            return MK_E_NOMEM;
    }
    while (m.nrm) {
        uint32_t idx;
        mk_peer_t key;
        if (mk_netmap_next_removed(&m, &id))
            return MK_E_FORMAT;
        key.id = id;
        if (v->pending) {
            idx = st_find(&v->pend, C_ID, &key);
            if (idx != NONE)
                st_del(&v->pend, idx);
        } else if ((idx = st_find(&v->cur, C_ID, &key)) != NONE) {
            mk_peer_t old = v->cur.e[idx].p;
            st_del(&v->cur, idx);
            emit(v, MK_V_REMOVE, &old, NULL);
        }
    }
    if (m.flags & MK_NM_LAST) {
        if (v->pending) {
            store_t old = v->cur;
            for (i = 0; i < old.n; i++)
                if (old.e[i].used && st_find(&v->pend, C_ID, &old.e[i].p) == NONE)
                    emit(v, MK_V_REMOVE, &old.e[i].p, NULL);
            v->cur = v->pend;
            memset(&v->pend, 0, sizeof v->pend);
            v->pending = 0;
            for (i = 0; i < v->cur.n; i++) {
                uint32_t o;
                if (!v->cur.e[i].used)
                    continue;
                o = st_find(&old, C_ID, &v->cur.e[i].p);
                if (o == NONE)
                    emit(v, MK_V_ADD, NULL, &v->cur.e[i].p);
                else if (!mk_peer_eq(&old.e[o].p, &v->cur.e[i].p))
                    emit(v, MK_V_CHANGE, &old.e[o].p, &v->cur.e[i].p);
            }
            st_free(&old);
        }
        v->version = m.version;
    }
    return 0;
}

size_t mk_view_count(const mk_view_t* v)
{
    return v->cur.live;
}

uint64_t mk_view_version(const mk_view_t* v)
{
    return v->version;
}

static const mk_peer_t* look(const mk_view_t* v, int c, const mk_peer_t* key)
{
    uint32_t i = st_find(&v->cur, c, key);
    return i == NONE ? NULL : &v->cur.e[i].p;
}

const mk_peer_t* mk_view_by_id(const mk_view_t* v, uint32_t id)
{
    mk_peer_t k;
    k.id = id;
    return look(v, C_ID, &k);
}

const mk_peer_t* mk_view_by_ip4(const mk_view_t* v, const uint8_t ip[4])
{
    mk_peer_t k;
    memcpy(k.ip4, ip, 4);
    return look(v, C_IP4, &k);
}

const mk_peer_t* mk_view_by_ip6(const mk_view_t* v, const uint8_t ip[16])
{
    mk_peer_t k;
    memcpy(k.ip6, ip, 16);
    return look(v, C_IP6, &k);
}

const mk_peer_t* mk_view_by_pub(const mk_view_t* v, const uint8_t pub[32])
{
    mk_peer_t k;
    memcpy(k.pub, pub, 32);
    return look(v, C_PUB, &k);
}

const mk_peer_t* mk_view_next(const mk_view_t* v, size_t* it)
{
    while (*it < v->cur.n) {
        const vent_t* e = &v->cur.e[(*it)++];
        if (e->used)
            return &e->p;
    }
    return NULL;
}

int mk_peer_keys(const mk_peer_t* p, const uint8_t kem_pub[DYN_KEM_PUB], const uint8_t dsa_pub[DYN_DSA_PUB], mk_keys_t* out)
{
    uint8_t fp[32];
    memcpy(out->x_pub, p->pub, 32);
    memcpy(out->kem_pub, kem_pub, DYN_KEM_PUB);
    memcpy(out->dsa_pub, dsa_pub, DYN_DSA_PUB);
    mk_keys_fp(out, fp);
    if (mk_ct_eq(fp, p->fp, 32))
        return 0;
    memset(out, 0, sizeof *out);
    return -1;
}
