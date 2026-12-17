#include "ds-internal.h"
#include "ds-heap.h"
#include "ds-interner.h"

void dyn_arena_init(dyn_arena_t* a)
{
    a->chunks = NULL;
    a->bytes = 0;
}

void dyn_arena_free(dyn_arena_t* a)
{
    dyn_interner_chunk* c = a->chunks;
    while (c) {
        dyn_interner_chunk* nx = c->next;
        DYN_DS_FREE(c);
        c = nx;
    }
    a->chunks = NULL;
    a->bytes = 0;
}

const char* dyn_arena_put(dyn_arena_t* a, const char* p, size_t n)
{
    dyn_interner_chunk* c = a->chunks;
    char* d;
    if (n > SIZE_MAX - sizeof(dyn_interner_chunk) - 1)
        return NULL;
    if (!c || c->cap - c->used < n + 1) {
        size_t cap = c ? (c->cap < DYN_INTERNER_CHUNK / 2 ? c->cap * 2 : DYN_INTERNER_CHUNK) : 256;
        dyn_interner_chunk* nc;
        if (cap < n + 1)
            cap = n + 1;
        nc = (dyn_interner_chunk*)DYN_DS_MALLOC(sizeof(dyn_interner_chunk) + cap);
        if (!nc)
            return NULL;
        nc->used = 0;
        nc->cap = cap;
        if (c && n + 1 > DYN_INTERNER_CHUNK) {
            nc->next = c->next;
            c->next = nc;
        } else {
            nc->next = c;
            a->chunks = nc;
        }
        c = nc;
    }
    d = c->data + c->used;
    if (n)
        memcpy(d, p, n);
    d[n] = 0;
    c->used += n + 1;
    a->bytes += n + 1;
    return d;
}

dyn_arena_mark dyn_arena_mark_at(const dyn_arena_t* a)
{
    dyn_arena_mark m;
    m.head = a->chunks;
    m.next = a->chunks ? a->chunks->next : NULL;
    m.used = a->chunks ? a->chunks->used : 0;
    m.bytes = a->bytes;
    return m;
}

void dyn_arena_rollback(dyn_arena_t* a, dyn_arena_mark m)
{
    while (a->chunks && a->chunks != m.head) {
        dyn_interner_chunk* nx = a->chunks->next;
        DYN_DS_FREE(a->chunks);
        a->chunks = nx;
    }
    if (a->chunks) {
        while (a->chunks->next != m.next) {
            dyn_interner_chunk* big = a->chunks->next;
            a->chunks->next = big->next;
            DYN_DS_FREE(big);
        }
        a->chunks->used = m.used;
    }
    a->bytes = m.bytes;
}

uint64_t dyn_arena_mem(const dyn_arena_t* a)
{
    const dyn_interner_chunk* c;
    uint64_t b = 0;
    for (c = a->chunks; c; c = c->next)
        b += sizeof(*c) + c->cap;
    return b;
}

int64_t dyn_interner_intern(dyn_interner_t* t, const char* p, size_t n, int create)
{
    uint64_t h = dyn_ds_strhash(p, n);
    dyn_ds_sent* e = dyn_ds_smap_find(&t->idx, p, n, h);
    dyn_arena_mark m;
    const char* d;
    if (e)
        return (int64_t)e->v;
    if (!create)
        return DYN_INTERNER_NONE;
    if (n > UINT32_MAX - 1 || t->n >= DYN_INTERNER_MAX_IDS)
        return DYN_INTERNER_LIMIT;
    if (t->n == t->cap) {
        uint32_t nc = t->cap ? (t->cap > DYN_INTERNER_MAX_IDS / 2 ? DYN_INTERNER_MAX_IDS : t->cap * 2) : 64;
        dyn_interner_str* ns = (dyn_interner_str*)DYN_DS_REALLOC(t->s, sizeof(dyn_interner_str) * nc);
        if (!ns)
            return DYN_INTERNER_NOMEM;
        t->s = ns;
        t->cap = nc;
    }
    m = dyn_arena_mark_at(&t->a);
    d = dyn_arena_put(&t->a, p, n);
    if (!d)
        return DYN_INTERNER_NOMEM;
    if (!dyn_ds_smap_insert(&t->idx, d, n, h, t->n)) {
        dyn_arena_rollback(&t->a, m);
        return DYN_INTERNER_NOMEM;
    }
    t->s[t->n].p = d;
    t->s[t->n].len = (uint32_t)n;
    return (int64_t)t->n++;
}

const char* dyn_interner_get(const dyn_interner_t* t, uint32_t id, uint32_t* len)
{
    if (id >= t->n)
        return NULL;
    *len = t->s[id].len;
    return t->s[id].p;
}

void dyn_interner_lookup_many(const dyn_interner_t* t, const uint8_t* buf, const uint32_t* off, size_t n, int32_t* out)
{
    size_t i;
    for (i = 0; i < n; i++) {
        const char* k = (const char*)buf + off[i];
        size_t kn = off[i + 1] - off[i];
        dyn_ds_sent* e = dyn_ds_smap_find(&t->idx, k, kn, dyn_ds_strhash(k, kn));
        out[i] = e ? (int32_t)e->v : -1;
    }
}

void dyn_interner_clear(dyn_interner_t* t)
{
    uint32_t gen = t->gen + 1;
    dyn_interner_free(t);
    t->gen = gen;
}

void dyn_interner_shrink(dyn_interner_t* t)
{
    dyn_interner_str* ns;
    if (t->cap == t->n)
        return;
    if (!t->n) {
        DYN_DS_FREE(t->s);
        t->s = NULL;
        t->cap = 0;
        return;
    }
    ns = (dyn_interner_str*)DYN_DS_REALLOC(t->s, sizeof(dyn_interner_str) * t->n);
    if (ns) {
        t->s = ns;
        t->cap = t->n;
    }
}

int dyn_interner_clone(dyn_interner_t* dst, const dyn_interner_t* src)
{
    uint32_t i;
    for (i = 0; i < src->n; i++)
        if (dyn_interner_intern(dst, src->s[i].p, src->s[i].len, 1) < 0) {
            dyn_interner_free(dst);
            return DYN_INTERNER_NOMEM;
        }
    return 0;
}

int dyn_interner_equal(const dyn_interner_t* a, const dyn_interner_t* b)
{
    uint32_t i, n = a->n;
    if (n != b->n)
        return 0;
    for (i = 0; i < n; i++)
        if (a->s[i].len != b->s[i].len || (a->s[i].len && memcmp(a->s[i].p, b->s[i].p, a->s[i].len)))
            return 0;
    return 1;
}

uint64_t dyn_interner_mem(const dyn_interner_t* t)
{
    return dyn_arena_mem(&t->a) + (uint64_t)t->cap * sizeof(dyn_interner_str) + (uint64_t)t->idx.cap * sizeof(dyn_ds_sent);
}

int dyn_interner_encode(const dyn_interner_t* t, const dyn_ds_sink* s)
{
    dyn_ds_wbuf w;
    uint32_t i, n = t->n;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, n, 4);
    for (i = 0; i < n; i++) {
        dyn_ds_wbuf_put(&w, t->s[i].len, 4);
        dyn_ds_wbuf_bytes(&w, (const uint8_t*)t->s[i].p, t->s[i].len);
    }
    return dyn_ds_wbuf_end(&w);
}

int dyn_interner_decode(dyn_interner_t* t, const dyn_ds_source* s)
{
    uint64_t n, len;
    uint32_t i;
    char* buf = NULL;
    size_t bcap = 0;
    int rc = -3;
    if (dyn_ds_src_le(s, 4, &n) < 0 || n > s->left(s->ud) / 4 || s->charge(s->ud, n * 48) < 0)
        return -3;
    for (i = 0; i < n; i++) {
        int64_t id;
        if (dyn_ds_src_le(s, 4, &len) < 0 || len > s->left(s->ud) || s->charge(s->ud, len) < 0)
            goto fail;
        if (len + 1 > bcap) {
            size_t nc = bcap ? bcap : 64;
            char* nb;
            while (nc < len + 1)
                nc *= 2;
            nb = (char*)DYN_DS_REALLOC(buf, nc);
            if (!nb) {
                rc = -1;
                goto fail;
            }
            buf = nb;
            bcap = nc;
        }
        if (len && s->get(s->ud, (uint8_t*)buf, (size_t)len) < 0)
            goto fail;
        if (dyn_interner_intern(t, buf, (size_t)len, 0) >= 0)
            goto fail;
        id = dyn_interner_intern(t, buf, (size_t)len, 1);
        if (id < 0) {
            rc = id == DYN_INTERNER_NOMEM ? -1 : -3;
            goto fail;
        }
    }
    DYN_DS_FREE(buf);
    return 0;
fail:
    DYN_DS_FREE(buf);
    dyn_interner_free(t);
    return rc;
}

void dyn_interner_free(dyn_interner_t* t)
{
    dyn_arena_free(&t->a);
    DYN_DS_FREE(t->s);
    dyn_ds_smap_free(&t->idx);
    memset(t, 0, sizeof(*t));
}
