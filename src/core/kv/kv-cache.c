#include "kv-int.h"
#include "kv-cache.h"

#include <pthread.h>
#include <stdlib.h>

#define KV_CACHE_MIN 64u
#define KV_CACHE_MAX (1u << 24)
#define KV_SPARE_MAX 65536u

/* Entries are numbered from 1; chain, newer and older are entry numbers, 0 for none. */
typedef struct {
    uint64_t id;
    uint32_t idx, chain, newer, older;
    kv_blk_t* blk;
} kv_slot_t;

struct kv_cache {
    pthread_mutex_t mu;
    /* ent[n - 1] is entry n; the first top were used, those given back are linked through chain from vacant. */
    kv_slot_t* ent;
    uint32_t* tab;
    /* One block nobody refers to, kept so that a full cache allocates nothing per miss. */
    kv_blk_t* spare;
    uint32_t nent, ntab, top, vacant, newest, oldest;
    size_t cap, used, count;
    uint64_t next_id, hits, misses, evictions;
};

static uint32_t kv_bucket(uint32_t ntab, uint64_t id, uint32_t idx)
{
    uint64_t h = id * 0x9e3779b97f4a7c15ULL ^ (uint64_t)idx * 0xc2b2ae3d27d4eb4fULL;
    return (uint32_t)(h >> 32) & (ntab - 1u);
}

/* The link that holds the entry, or the empty link at the end of its chain. */
static uint32_t* kv_link(const kv_cache_t* c, uint64_t id, uint32_t idx)
{
    uint32_t* p = &c->tab[kv_bucket(c->ntab, id, idx)];
    while (*p && (c->ent[*p - 1u].id != id || c->ent[*p - 1u].idx != idx))
        p = &c->ent[*p - 1u].chain;
    return p;
}

static void kv_lru_out(kv_cache_t* c, uint32_t n)
{
    const kv_slot_t* e = &c->ent[n - 1u];
    if (e->newer)
        c->ent[e->newer - 1u].older = e->older;
    else
        c->newest = e->older;
    if (e->older)
        c->ent[e->older - 1u].newer = e->newer;
    else
        c->oldest = e->newer;
}

static void kv_lru_front(kv_cache_t* c, uint32_t n)
{
    kv_slot_t* e = &c->ent[n - 1u];
    e->newer = 0;
    e->older = c->newest;
    if (c->newest)
        c->ent[c->newest - 1u].newer = n;
    else
        c->oldest = n;
    c->newest = n;
}

static void kv_unref(kv_cache_t* c, kv_blk_t* b)
{
    if (atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel) > 1)
        return;
    if (!c->spare && b->cap <= KV_SPARE_MAX)
        c->spare = b;
    else
        free(b);
}

static void kv_evict(kv_cache_t* c, uint32_t n)
{
    kv_slot_t* e = &c->ent[n - 1u];
    kv_blk_t* b = e->blk;
    *kv_link(c, e->id, e->idx) = e->chain;
    kv_lru_out(c, n);
    c->used -= sizeof *b + b->cap;
    c->count--;
    kv_unref(c, b);
    e->chain = c->vacant;
    c->vacant = n;
}

/* Without memory the chains just grow. */
static void kv_rehash(kv_cache_t* c)
{
    uint32_t* tab;
    uint32_t n, i;
    if (c->ntab >= KV_CACHE_MAX)
        return;
    n = c->ntab * 2u;
    tab = (uint32_t*)calloc(n, sizeof *tab);
    if (!tab)
        return;
    for (i = c->newest; i; i = c->ent[i - 1u].older) {
        kv_slot_t* e = &c->ent[i - 1u];
        uint32_t s = kv_bucket(n, e->id, e->idx);
        e->chain = tab[s];
        tab[s] = i;
    }
    free(c->tab);
    c->tab = tab;
    c->ntab = n;
}

/* A vacant entry, or 0 without memory or at the limit. */
static uint32_t kv_vacant(kv_cache_t* c)
{
    uint32_t n = c->vacant;
    if (n) {
        c->vacant = c->ent[n - 1u].chain;
        return n;
    }
    if (c->top == c->nent) {
        kv_slot_t* p;
        if (c->nent >= KV_CACHE_MAX)
            return 0;
        p = (kv_slot_t*)realloc(c->ent, (size_t)c->nent * 2u * sizeof *p);
        if (!p)
            return 0;
        c->ent = p;
        c->nent *= 2u;
    }
    return ++c->top;
}

kv_cache_t* kv_cache_new(size_t capacity)
{
    kv_cache_t* c = (kv_cache_t*)calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->cap = capacity;
    c->ntab = c->nent = KV_CACHE_MIN;
    c->tab = (uint32_t*)calloc(KV_CACHE_MIN, sizeof *c->tab);
    c->ent = (kv_slot_t*)calloc(KV_CACHE_MIN, sizeof *c->ent);
    if (!c->tab || !c->ent || pthread_mutex_init(&c->mu, NULL) != 0) {
        free(c->tab);
        free(c->ent);
        free(c);
        return NULL;
    }
    return c;
}

void kv_cache_free(kv_cache_t* c)
{
    if (!c)
        return;
    while (c->oldest)
        kv_evict(c, c->oldest);
    pthread_mutex_destroy(&c->mu);
    free(c->spare);
    free(c->ent);
    free(c->tab);
    free(c);
}

void kv_cache_stats(kv_cache_t* c, kv_cache_stats_t* out)
{
    pthread_mutex_lock(&c->mu);
    out->hits = c->hits;
    out->misses = c->misses;
    out->evictions = c->evictions;
    out->bytes = c->used;
    out->blocks = c->count;
    pthread_mutex_unlock(&c->mu);
}

uint64_t kv_cache_id(kv_cache_t* c)
{
    uint64_t id;
    pthread_mutex_lock(&c->mu);
    id = ++c->next_id;
    pthread_mutex_unlock(&c->mu);
    return id;
}

kv_blk_t* kv_cache_get(kv_cache_t* c, uint64_t id, uint32_t idx)
{
    kv_blk_t* b = NULL;
    uint32_t n;
    pthread_mutex_lock(&c->mu);
    n = *kv_link(c, id, idx);
    if (n) {
        b = c->ent[n - 1u].blk;
        atomic_fetch_add_explicit(&b->refs, 1, memory_order_relaxed);
        c->hits++;
        if (n != c->newest) {
            kv_lru_out(c, n);
            kv_lru_front(c, n);
        }
    } else {
        c->misses++;
    }
    pthread_mutex_unlock(&c->mu);
    return b;
}

kv_blk_t* kv_cache_blk(kv_cache_t* c, size_t n)
{
    size_t cap = (n + 63u) & ~(size_t)63u;
    kv_blk_t* b;
    if (cap > UINT32_MAX)
        return NULL;
    pthread_mutex_lock(&c->mu);
    b = c->spare;
    if (b && b->cap >= cap && b->cap - cap <= cap / 8u)
        c->spare = NULL;
    else
        b = NULL;
    pthread_mutex_unlock(&c->mu);
    if (!b) {
        b = (kv_blk_t*)malloc(sizeof *b + cap);
        if (!b)
            return NULL;
        b->cap = (uint32_t)cap;
    }
    atomic_init(&b->refs, 1);
    b->end = b->nrestart = 0;
    return b;
}

void kv_cache_add(kv_cache_t* c, kv_blk_t* b, uint64_t id, uint32_t idx)
{
    size_t charge = sizeof *b + b->cap;
    uint32_t n = 0;
    pthread_mutex_lock(&c->mu);
    if (charge <= c->cap && !*kv_link(c, id, idx))
        n = kv_vacant(c);
    if (n) {
        kv_slot_t* e = &c->ent[n - 1u];
        atomic_fetch_add_explicit(&b->refs, 1, memory_order_relaxed);
        e->id = id;
        e->idx = idx;
        e->blk = b;
        e->chain = 0;
        /* Looked up again: kv_vacant may have moved the entries the link pointed into. */
        *kv_link(c, id, idx) = n;
        kv_lru_front(c, n);
        c->used += charge;
        c->count++;
        while (c->used > c->cap) {
            kv_evict(c, c->oldest);
            c->evictions++;
        }
        if (c->count > c->ntab)
            kv_rehash(c);
    }
    pthread_mutex_unlock(&c->mu);
}

void kv_cache_release(kv_cache_t* c, kv_blk_t* b)
{
    if (atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel) > 1)
        return;
    pthread_mutex_lock(&c->mu);
    if (!c->spare && b->cap <= KV_SPARE_MAX)
        c->spare = b;
    else
        free(b);
    pthread_mutex_unlock(&c->mu);
}

void kv_cache_purge(kv_cache_t* c, uint64_t id)
{
    uint32_t n;
    pthread_mutex_lock(&c->mu);
    for (n = c->newest; n;) {
        uint32_t older = c->ent[n - 1u].older;
        if (c->ent[n - 1u].id == id)
            kv_evict(c, n);
        n = older;
    }
    pthread_mutex_unlock(&c->mu);
}
