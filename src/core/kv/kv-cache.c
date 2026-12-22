#include "kv-int.h"
#include "kv-cache.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

#define KV_CACHE_MIN 64u
#define KV_CACHE_MAX (1u << 24)
#define KV_SPARE_MAX 65536u
#define KV_CACHE_SHARDS_MAX 16u

/* Entries are numbered from 1; chain, newer and older are entry numbers, 0 for none. */
typedef struct {
    uint64_t id;
    uint32_t idx, chain, newer, older;
    kv_blk_t* blk;
} kv_slot_t;

typedef struct {
    _Alignas(64) pthread_mutex_t mu;
    /* ent[n - 1] is entry n; the first top were used, those given back are linked through chain from vacant. */
    kv_slot_t* ent;
    uint32_t* tab;
    /* One block nobody refers to, kept so that a full cache allocates nothing per miss. */
    kv_blk_t* spare;
    uint32_t nent, ntab, top, vacant, newest, oldest;
    size_t cap, used, count;
    uint64_t hits, misses, evictions;
} kv_cache_shard_t;

struct kv_cache {
    _Atomic uint64_t next_id;
    _Atomic uint32_t spare_rr;
    uint32_t nshards;
    uint32_t mask;
    kv_cache_shard_t* shards;
};

static inline uint32_t kv_shard_idx(const kv_cache_t* c, uint64_t id, uint32_t idx)
{
    if (c->mask == 0u)
        return 0u;
    uint64_t h = id * 0x9e3779b97f4a7c15ULL ^ (uint64_t)idx * 0xc2b2ae3d27d4eb4fULL;
    return (uint32_t)(h >> 56) & c->mask;
}

static uint32_t kv_bucket(uint32_t ntab, uint64_t id, uint32_t idx)
{
    uint64_t h = id * 0x9e3779b97f4a7c15ULL ^ (uint64_t)idx * 0xc2b2ae3d27d4eb4fULL;
    return (uint32_t)(h >> 32) & (ntab - 1u);
}

/* The link that holds the entry, or the empty link at the end of its chain. */
static uint32_t* kv_link(const kv_cache_shard_t* s, uint64_t id, uint32_t idx)
{
    uint32_t* p = &s->tab[kv_bucket(s->ntab, id, idx)];
    while (*p && (s->ent[*p - 1u].id != id || s->ent[*p - 1u].idx != idx))
        p = &s->ent[*p - 1u].chain;
    return p;
}

static void kv_lru_out(kv_cache_shard_t* s, uint32_t n)
{
    const kv_slot_t* e = &s->ent[n - 1u];
    if (e->newer)
        s->ent[e->newer - 1u].older = e->older;
    else
        s->newest = e->older;
    if (e->older)
        s->ent[e->older - 1u].newer = e->newer;
    else
        s->oldest = e->newer;
}

static void kv_lru_front(kv_cache_shard_t* s, uint32_t n)
{
    kv_slot_t* e = &s->ent[n - 1u];
    e->newer = 0;
    e->older = s->newest;
    if (s->newest)
        s->ent[s->newest - 1u].newer = n;
    else
        s->oldest = n;
    s->newest = n;
}

static void kv_unref(kv_cache_shard_t* s, kv_blk_t* b)
{
    if (atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel) > 1)
        return;
    if (!s->spare && b->cap <= KV_SPARE_MAX)
        s->spare = b;
    else
        free(b);
}

static void kv_evict(kv_cache_shard_t* s, uint32_t n)
{
    kv_slot_t* e = &s->ent[n - 1u];
    kv_blk_t* b = e->blk;
    *kv_link(s, e->id, e->idx) = e->chain;
    kv_lru_out(s, n);
    s->used -= sizeof *b + b->cap;
    s->count--;
    kv_unref(s, b);
    e->chain = s->vacant;
    s->vacant = n;
}

/* Without memory the chains just grow. */
static void kv_rehash(kv_cache_shard_t* s)
{
    uint32_t* tab;
    uint32_t n, i;
    if (s->ntab >= KV_CACHE_MAX)
        return;
    n = s->ntab * 2u;
    tab = (uint32_t*)calloc(n, sizeof *tab);
    if (!tab)
        return;
    for (i = s->newest; i; i = s->ent[i - 1u].older) {
        kv_slot_t* e = &s->ent[i - 1u];
        uint32_t b = kv_bucket(n, e->id, e->idx);
        e->chain = tab[b];
        tab[b] = i;
    }
    free(s->tab);
    s->tab = tab;
    s->ntab = n;
}

/* A vacant entry, or 0 without memory or at the limit. */
static uint32_t kv_vacant(kv_cache_shard_t* s)
{
    uint32_t n = s->vacant;
    if (n) {
        s->vacant = s->ent[n - 1u].chain;
        return n;
    }
    if (s->top == s->nent) {
        kv_slot_t* p;
        if (s->nent >= KV_CACHE_MAX)
            return 0;
        p = (kv_slot_t*)realloc(s->ent, (size_t)s->nent * 2u * sizeof *p);
        if (!p)
            return 0;
        s->ent = p;
        s->nent *= 2u;
    }
    return ++s->top;
}

static void kv_shard_free(kv_cache_shard_t* s)
{
    while (s->oldest)
        kv_evict(s, s->oldest);
    pthread_mutex_destroy(&s->mu);
    free(s->spare);
    free(s->ent);
    free(s->tab);
}

kv_cache_t* kv_cache_new(size_t capacity)
{
    kv_cache_t* c = (kv_cache_t*)calloc(1, sizeof *c);
    uint32_t nshards, i;
    size_t per;
    if (!c)
        return NULL;
    nshards = capacity >= (1u << 20) ? KV_CACHE_SHARDS_MAX : capacity >= (256u << 10) ? 4u : 1u;
    c->shards = (kv_cache_shard_t*)calloc(nshards, sizeof *c->shards);
    if (!c->shards) {
        free(c);
        return NULL;
    }
    atomic_init(&c->next_id, 0u);
    atomic_init(&c->spare_rr, 0u);
    c->nshards = nshards;
    c->mask = nshards - 1u;
    per = capacity / nshards;
    for (i = 0; i < nshards; i++) {
        kv_cache_shard_t* s = &c->shards[i];
        s->cap = per + (i == 0u ? capacity % nshards : 0u);
        s->ntab = s->nent = KV_CACHE_MIN;
        s->tab = (uint32_t*)calloc(KV_CACHE_MIN, sizeof *s->tab);
        s->ent = (kv_slot_t*)calloc(KV_CACHE_MIN, sizeof *s->ent);
        if (!s->tab || !s->ent || pthread_mutex_init(&s->mu, NULL) != 0) {
            free(s->tab);
            free(s->ent);
            while (i > 0u)
                kv_shard_free(&c->shards[--i]);
            free(c->shards);
            free(c);
            return NULL;
        }
    }
    return c;
}

void kv_cache_free(kv_cache_t* c)
{
    uint32_t i;
    if (!c)
        return;
    for (i = 0; i < c->nshards; i++)
        kv_shard_free(&c->shards[i]);
    free(c->shards);
    free(c);
}

void kv_cache_stats(kv_cache_t* c, kv_cache_stats_t* out)
{
    uint32_t i;
    memset(out, 0, sizeof *out);
    for (i = 0; i < c->nshards; i++) {
        kv_cache_shard_t* s = &c->shards[i];
        pthread_mutex_lock(&s->mu);
        out->hits += s->hits;
        out->misses += s->misses;
        out->evictions += s->evictions;
        out->bytes += s->used;
        out->blocks += s->count;
        pthread_mutex_unlock(&s->mu);
    }
}

uint64_t kv_cache_id(kv_cache_t* c)
{
    return atomic_fetch_add_explicit(&c->next_id, 1u, memory_order_relaxed) + 1u;
}

kv_blk_t* kv_cache_get(kv_cache_t* c, uint64_t id, uint32_t idx)
{
    kv_cache_shard_t* s = &c->shards[kv_shard_idx(c, id, idx)];
    kv_blk_t* b = NULL;
    uint32_t n;
    pthread_mutex_lock(&s->mu);
    n = *kv_link(s, id, idx);
    if (n) {
        b = s->ent[n - 1u].blk;
        atomic_fetch_add_explicit(&b->refs, 1, memory_order_relaxed);
        s->hits++;
        if (n != s->newest) {
            kv_lru_out(s, n);
            kv_lru_front(s, n);
        }
    } else {
        s->misses++;
    }
    pthread_mutex_unlock(&s->mu);
    return b;
}

kv_blk_t* kv_cache_blk(kv_cache_t* c, size_t n)
{
    size_t cap = (n + 63u) & ~(size_t)63u;
    kv_cache_shard_t* s;
    kv_blk_t* b;
    if (cap > UINT32_MAX)
        return NULL;
    s = &c->shards[c->mask ? (atomic_fetch_add_explicit(&c->spare_rr, 1u, memory_order_relaxed) & c->mask) : 0u];
    pthread_mutex_lock(&s->mu);
    b = s->spare;
    if (b && b->cap >= cap && b->cap - cap <= cap / 8u)
        s->spare = NULL;
    else
        b = NULL;
    pthread_mutex_unlock(&s->mu);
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
    kv_cache_shard_t* s = &c->shards[kv_shard_idx(c, id, idx)];
    size_t charge = sizeof *b + b->cap;
    uint32_t n = 0;
    pthread_mutex_lock(&s->mu);
    if (charge <= s->cap && !*kv_link(s, id, idx))
        n = kv_vacant(s);
    if (n) {
        kv_slot_t* e = &s->ent[n - 1u];
        atomic_fetch_add_explicit(&b->refs, 1, memory_order_relaxed);
        e->id = id;
        e->idx = idx;
        e->blk = b;
        e->chain = 0;
        /* Looked up again: kv_vacant may have moved the entries the link pointed into. */
        *kv_link(s, id, idx) = n;
        kv_lru_front(s, n);
        s->used += charge;
        s->count++;
        while (s->used > s->cap) {
            kv_evict(s, s->oldest);
            s->evictions++;
        }
        if (s->count > s->ntab)
            kv_rehash(s);
    }
    pthread_mutex_unlock(&s->mu);
}

void kv_cache_release(kv_cache_t* c, kv_blk_t* b)
{
    kv_cache_shard_t* s;
    if (atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel) > 1)
        return;
    s = &c->shards[c->mask ? ((uint32_t)((uintptr_t)b >> 6) & c->mask) : 0u];
    pthread_mutex_lock(&s->mu);
    if (!s->spare && b->cap <= KV_SPARE_MAX)
        s->spare = b;
    else
        free(b);
    pthread_mutex_unlock(&s->mu);
}

void kv_cache_purge(kv_cache_t* c, uint64_t id)
{
    uint32_t i;
    for (i = 0; i < c->nshards; i++) {
        kv_cache_shard_t* s = &c->shards[i];
        uint32_t n;
        pthread_mutex_lock(&s->mu);
        for (n = s->newest; n;) {
            uint32_t older = s->ent[n - 1u].older;
            if (s->ent[n - 1u].id == id)
                kv_evict(s, n);
            n = older;
        }
        pthread_mutex_unlock(&s->mu);
    }
}
