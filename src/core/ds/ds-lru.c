#include "ds-internal.h"
#include "ds-heap.h"
#include "ds-lru.h"

static uint64_t ds_lru_hash(const char* s, size_t n)
{
    uint64_t h = 14695981039346656037ULL ^ ds_str_seed();
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

int dyn_lru_init(dyn_lru_t* L, uint32_t cap, dyn_cell_free_fn release, void* ud)
{
    memset(L, 0, sizeof(*L));
    L->n_buckets = 16;
    L->cap = cap;
    L->release = release;
    L->ud = ud;
    L->buckets = (dyn_lru_node_t**)DYN_DS_CALLOC(L->n_buckets, sizeof(*L->buckets));
    return L->buckets ? 0 : -1;
}

void dyn_lru_node_free(dyn_lru_t* L, dyn_lru_node_t* n)
{
    if (L->release)
        L->release(L->ud, &n->value);
    DYN_DS_FREE(n);
}

dyn_cell_t dyn_lru_node_take(dyn_lru_node_t* n)
{
    dyn_cell_t v = n->value;
    DYN_DS_FREE(n);
    return v;
}

void dyn_lru_free(dyn_lru_t* L)
{
    dyn_lru_node_t *n = L->head, *next;
    if (L->buckets)
        memset(L->buckets, 0, sizeof(*L->buckets) * L->n_buckets);
    L->head = L->tail = NULL;
    L->count = 0;
    L->total = 0;
    L->node_bytes = 0;
    for (; n; n = next) {
        next = n->next;
        dyn_lru_node_free(L, n);
    }
    DYN_DS_FREE(L->buckets);
    L->buckets = NULL;
}

uint64_t dyn_lru_expiry_at(uint64_t ttl, uint64_t now)
{
    if (!ttl)
        return 0;
    if (now > (uint64_t)INT64_MAX || ttl > (uint64_t)INT64_MAX - now)
        return (uint64_t)INT64_MAX;
    return now + ttl;
}

int dyn_lru_expired(const dyn_lru_node_t* n, uint64_t now)
{
    return n->expires != 0 && now >= n->expires;
}

static void ds_lru_rehash(dyn_lru_t* L, uint32_t nb)
{
    dyn_lru_node_t** nbk = (dyn_lru_node_t**)DYN_DS_CALLOC(nb, sizeof(*nbk));
    dyn_lru_node_t* n;
    if (!nbk)
        return;
    for (n = L->head; n; n = n->next) {
        uint32_t b = (uint32_t)(n->hash & (nb - 1));
        n->hnext = nbk[b];
        nbk[b] = n;
    }
    DYN_DS_FREE(L->buckets);
    L->buckets = nbk;
    L->n_buckets = nb;
}

static uint64_t ds_lru_hash_k(unsigned kind, const char* key, size_t klen)
{
    return ds_lru_hash(key, klen) ^ ((uint64_t)kind * 0x9E3779B97F4A7C15ULL);
}

static dyn_lru_node_t* ds_lru_find_h(const dyn_lru_t* L, unsigned kind, const char* key, size_t klen, uint64_t h)
{
    dyn_lru_node_t* n;
    for (n = L->buckets[h & (L->n_buckets - 1)]; n; n = n->hnext)
        if (n->hash == h && n->kind == kind && n->klen == klen && !memcmp(n->key, key, klen))
            return n;
    return NULL;
}

dyn_lru_node_t* dyn_lru_find_k(const dyn_lru_t* L, unsigned kind, const char* key, size_t klen)
{
    return ds_lru_find_h(L, kind, key, klen, ds_lru_hash_k(kind, key, klen));
}

dyn_lru_node_t* dyn_lru_find(const dyn_lru_t* L, const char* key, size_t klen)
{
    return dyn_lru_find_k(L, DYN_LRU_KSTR, key, klen);
}

static void ds_lru_unlink(dyn_lru_t* L, dyn_lru_node_t* n)
{
    if (n->prev)
        n->prev->next = n->next;
    else
        L->head = n->next;
    if (n->next)
        n->next->prev = n->prev;
    else
        L->tail = n->prev;
}

static void ds_lru_push_head(dyn_lru_t* L, dyn_lru_node_t* n)
{
    n->prev = NULL;
    n->next = L->head;
    if (L->head)
        L->head->prev = n;
    else
        L->tail = n;
    L->head = n;
}

void dyn_lru_touch(dyn_lru_t* L, dyn_lru_node_t* n)
{
    if (L->head != n) {
        ds_lru_unlink(L, n);
        ds_lru_push_head(L, n);
    }
}

void dyn_lru_detach(dyn_lru_t* L, dyn_lru_node_t* n)
{
    dyn_lru_node_t** pp = &L->buckets[n->hash & (L->n_buckets - 1)];
    ds_lru_unlink(L, n);
    while (*pp && *pp != n)
        pp = &(*pp)->hnext;
    if (*pp)
        *pp = n->hnext;
    L->count--;
    L->total -= n->size;
    L->node_bytes -= sizeof(*n) + n->klen + 1;
    n->prev = n->next = NULL;
}

int dyn_lru_set_k(dyn_lru_t* L, unsigned kind, const char* key, size_t klen, const dyn_cell_t* v, uint64_t ttl, uint64_t size, uint64_t now, dyn_lru_node_t** evicted)
{
    uint64_t h = ds_lru_hash_k(kind, key, klen);
    dyn_lru_node_t* n = ds_lru_find_h(L, kind, key, klen, h);
    dyn_lru_node_t* chain = NULL;
    uint32_t b;
    *evicted = NULL;
    if (n) {
        if (L->release)
            L->release(L->ud, &n->value);
        n->value = *v;
        n->ttl = ttl;
        n->expires = dyn_lru_expiry_at(ttl, now);
        L->total = L->total - n->size + size;
        n->size = size;
        dyn_lru_touch(L, n);
    } else {
        if (klen > SIZE_MAX - sizeof(*n) - 1)
            return -1;
        n = (dyn_lru_node_t*)DYN_DS_MALLOC(sizeof(*n) + klen + 1);
        if (!n)
            return -1;
        if (klen)
            memcpy(n->key, key, klen);
        n->key[klen] = 0;
        n->klen = klen;
        n->kind = (uint8_t)kind;
        n->hash = h;
        n->ttl = ttl;
        n->size = size;
        n->expires = dyn_lru_expiry_at(ttl, now);
        n->value = *v;
        if (L->count + 1 > L->n_buckets && L->n_buckets < DYN_LRU_MAX_BUCKETS)
            ds_lru_rehash(L, L->n_buckets * 2);
        b = (uint32_t)(h & (L->n_buckets - 1));
        n->hnext = L->buckets[b];
        L->buckets[b] = n;
        ds_lru_push_head(L, n);
        L->count++;
        L->total += size;
        L->node_bytes += sizeof(*n) + klen + 1;
    }
    while (L->tail && L->tail != n && (L->count > L->cap || (L->max_size && L->total > L->max_size))) {
        dyn_lru_node_t* victim = L->tail;
        dyn_lru_detach(L, victim);
        L->evictions++;
        victim->next = chain;
        chain = victim;
    }
    if (chain) {
        dyn_lru_node_t *r = NULL, *nx;
        while (chain) {
            nx = chain->next;
            chain->next = r;
            r = chain;
            chain = nx;
        }
        *evicted = r;
    }
    return 0;
}

void dyn_lru_shrink(dyn_lru_t* L)
{
    uint32_t nb = 16;
    while (nb < L->count && nb < DYN_LRU_MAX_BUCKETS)
        nb *= 2;
    if (nb < L->n_buckets)
        ds_lru_rehash(L, nb);
}

size_t dyn_lru_bytes(const dyn_lru_t* L)
{
    return L->node_bytes + (size_t)L->n_buckets * sizeof(*L->buckets);
}

static uint64_t ds_lru_now(dyn_lru_clock_fn clock, void* cud)
{
    return clock ? clock(cud) : 0;
}

static dyn_lru_node_t* ds_lru_findk(const dyn_lru_t* L, const dyn_lru_key* k)
{
    return dyn_lru_find_k(L, k->kind, k->p, k->n);
}

static void ds_lru_chain_add(dyn_lru_node_t** head, dyn_lru_node_t** tail, dyn_lru_node_t* chain)
{
    while (chain) {
        dyn_lru_node_t* nx = chain->next;
        chain->next = NULL;
        if (*tail)
            (*tail)->next = chain;
        else
            *head = chain;
        *tail = chain;
        chain = nx;
    }
}

dyn_lru_node_t* dyn_lru_chain_pop(dyn_lru_node_t** chain)
{
    dyn_lru_node_t* n = *chain;
    if (n) {
        *chain = n->next;
        n->next = NULL;
    }
    return n;
}

int dyn_lru_lookup(dyn_lru_t* L, const dyn_lru_key* k, int mode, dyn_lru_clock_fn clock, void* cud,
    const dyn_cell_t** val, dyn_lru_node_t** dropped)
{
    dyn_lru_node_t* n = ds_lru_findk(L, k);
    uint64_t now = 0;
    *val = NULL;
    *dropped = NULL;
    if (n && n->expires) {
        now = ds_lru_now(clock, cud);
        if (dyn_lru_expired(n, now)) {
            if (mode == DYN_LRU_PEEK) {
                if (!L->allow_stale)
                    return 0;
                *val = &n->value;
                return 1;
            }
            if (mode == DYN_LRU_HAS)
                return 0;
            dyn_lru_detach(L, n);
            L->expired++;
            *dropped = n;
            if (L->allow_stale) {
                L->hits++;
                *val = &n->value;
                return 1;
            }
            L->misses++;
            return 0;
        }
    }
    if (!n) {
        if (mode == DYN_LRU_GET)
            L->misses++;
        return 0;
    }
    if (mode == DYN_LRU_GET) {
        L->hits++;
        dyn_lru_touch(L, n);
        if (L->update_age && n->ttl)
            n->expires = dyn_lru_expiry_at(n->ttl, now ? now : ds_lru_now(clock, cud));
    }
    *val = &n->value;
    return 1;
}

uint32_t dyn_lru_get_many(dyn_lru_t* L, const dyn_lru_key* keys, uint32_t n, dyn_lru_clock_fn clock, void* cud,
    const dyn_cell_t** vals, dyn_lru_node_t** dropped)
{
    dyn_lru_node_t *head = NULL, *tail = NULL, *d;
    uint32_t i, found = 0;
    for (i = 0; i < n; i++) {
        found += (uint32_t)dyn_lru_lookup(L, &keys[i], DYN_LRU_GET, clock, cud, &vals[i], &d);
        ds_lru_chain_add(&head, &tail, d);
    }
    *dropped = head;
    return found;
}

void dyn_lru_has_many(dyn_lru_t* L, const dyn_lru_key* keys, uint32_t n, dyn_lru_clock_fn clock, void* cud, uint8_t* out)
{
    uint32_t i;
    const dyn_cell_t* v;
    dyn_lru_node_t* d;
    for (i = 0; i < n; i++)
        out[i] = (uint8_t)dyn_lru_lookup(L, &keys[i], DYN_LRU_HAS, clock, cud, &v, &d);
}

int dyn_lru_remove(dyn_lru_t* L, const dyn_lru_key* k)
{
    dyn_lru_node_t* n = ds_lru_findk(L, k);
    if (!n)
        return 0;
    dyn_lru_detach(L, n);
    dyn_lru_node_free(L, n);
    return 1;
}

void dyn_lru_flight_cancel(dyn_lru_t* F, const dyn_lru_key* k)
{
    if (F && F->count)
        dyn_lru_remove(F, k);
}

uint32_t dyn_lru_delete_many(dyn_lru_t* L, dyn_lru_t* F, const dyn_lru_key* keys, uint32_t n)
{
    uint32_t i, c = 0;
    for (i = 0; i < n; i++) {
        dyn_lru_flight_cancel(F, &keys[i]);
        c += (uint32_t)dyn_lru_remove(L, &keys[i]);
    }
    return c;
}

int dyn_lru_put(dyn_lru_t* L, dyn_lru_t* F, const dyn_lru_key* k, const dyn_cell_t* v, int64_t ttl, uint64_t size,
    dyn_lru_clock_fn clock, void* cud, dyn_lru_node_t** evicted)
{
    uint64_t t;
    *evicted = NULL;
    dyn_lru_flight_cancel(F, k);
    if (L->max_size && size > L->max_size) {
        dyn_lru_remove(L, k);
        return DYN_LRU_REJECTED;
    }
    t = ttl >= 0 ? (uint64_t)ttl : L->default_ttl;
    return dyn_lru_set_k(L, k->kind, k->p, k->n, v, t, size, t ? ds_lru_now(clock, cud) : 0, evicted);
}

int dyn_lru_put_many(dyn_lru_t* L, dyn_lru_t* F, const dyn_lru_key* keys, const dyn_cell_t* vals, const uint64_t* sizes,
    uint32_t n, dyn_lru_clock_fn clock, void* cud, dyn_lru_node_t** evicted)
{
    dyn_lru_node_t *head = NULL, *tail = NULL, *ev;
    uint32_t i;
    int rc = 0;
    for (i = 0; i < n; i++) {
        int r = dyn_lru_put(L, F, &keys[i], &vals[i], -1, sizes ? sizes[i] : 0, clock, cud, &ev);
        ds_lru_chain_add(&head, &tail, ev);
        if (r == DYN_LRU_REJECTED && L->release)
            L->release(L->ud, &vals[i]);
        if (r < 0) {
            rc = -1;
            for (; i < n; i++)
                if (L->release)
                    L->release(L->ud, &vals[i]);
            break;
        }
    }
    *evicted = head;
    return rc;
}

int dyn_lru_remaining(const dyn_lru_t* L, const dyn_lru_key* k, dyn_lru_clock_fn clock, void* cud, uint64_t* ms)
{
    dyn_lru_node_t* n = ds_lru_findk(L, k);
    uint64_t now;
    if (!n)
        return 0;
    if (!n->expires)
        return 1;
    now = ds_lru_now(clock, cud);
    *ms = n->expires > now ? n->expires - now : 0;
    return 2;
}

uint32_t dyn_lru_purge(dyn_lru_t* L, uint64_t now, dyn_lru_node_t** chain)
{
    dyn_lru_node_t *n, *prev, *dead = NULL;
    uint32_t removed = 0;
    for (n = L->tail; n; n = prev) {
        prev = n->prev;
        if (!dyn_lru_expired(n, now))
            continue;
        dyn_lru_detach(L, n);
        n->next = dead;
        dead = n;
        removed++;
    }
    L->expired += removed;
    *chain = dead;
    return removed;
}

int dyn_lru_reset(dyn_lru_t* L)
{
    dyn_lru_t keep = *L;
    dyn_lru_node_t** b = (dyn_lru_node_t**)DYN_DS_CALLOC(16, sizeof(*b));
    if (!b)
        return -1;
    dyn_lru_free(L);
    *L = keep;
    L->buckets = b;
    L->n_buckets = 16;
    L->head = L->tail = NULL;
    L->count = 0;
    L->total = 0;
    L->node_bytes = 0;
    return 0;
}

void dyn_lru_flight_clear(dyn_lru_t* F)
{
    while (F->head) {
        dyn_lru_node_t* f = F->head;
        dyn_lru_detach(F, f);
        dyn_lru_node_free(F, f);
    }
}

uint32_t dyn_lru_collect(const dyn_lru_t* L, uint64_t now, int reverse, const dyn_lru_node_t** out)
{
    const dyn_lru_node_t* n;
    uint32_t k = 0;
    for (n = reverse ? L->tail : L->head; n; n = reverse ? n->prev : n->next)
        if (!dyn_lru_expired(n, now))
            out[k++] = n;
    return k;
}

void dyn_lru_each(const dyn_lru_t* L, dyn_cell_visit_fn fn, void* ud)
{
    const dyn_lru_node_t* n;
    for (n = L->head; n; n = n->next)
        fn(ud, &n->value);
}

unsigned dyn_lru_key_kinds(const dyn_lru_t* L)
{
    const dyn_lru_node_t* n;
    unsigned m = 0;
    for (n = L->head; n; n = n->next)
        m |= 1u << n->kind;
    return m;
}

int dyn_lru_clone(dyn_lru_t* dst, const dyn_lru_t* src, dyn_cell_dup_fn dup, void* ud)
{
    const dyn_lru_node_t* n;
    if (dst->count)
        return -1;
    dst->cap = src->cap;
    dst->default_ttl = src->default_ttl;
    dst->max_size = src->max_size;
    dst->allow_stale = src->allow_stale;
    dst->update_age = src->update_age;
    for (n = src->tail; n; n = n->prev) {
        dyn_lru_node_t* v;
        dyn_cell_t c;
        if (dup)
            dup(ud, &n->value, &c);
        else
            c = n->value;
        if (dyn_lru_set_k(dst, n->kind, n->key, n->klen, &c, 0, n->size, 0, &v) < 0) {
            if (dst->release)
                dst->release(dst->ud, &c);
            return -1;
        }
        dst->head->ttl = n->ttl;
        dst->head->expires = n->expires;
    }
    return 0;
}

int dyn_lru_equal(const dyn_lru_t* a, const dyn_lru_t* b, dyn_cell_eq_fn eq, void* ud)
{
    const dyn_lru_node_t *x, *y;
    int r;
    if (a->count != b->count)
        return 0;
    for (x = a->head, y = b->head; x && y; x = x->next, y = y->next) {
        if (x->kind != y->kind || x->klen != y->klen || memcmp(x->key, y->key, x->klen))
            return 0;
        if ((r = eq(ud, &x->value, &y->value)) != 1)
            return r;
    }
    return 1;
}

const dyn_cell_t* dyn_lru_flight_find(const dyn_lru_t* F, const dyn_lru_key* k)
{
    dyn_lru_node_t* f = ds_lru_findk(F, k);
    return f ? &f->value : NULL;
}

int dyn_lru_flight_begin(dyn_lru_t* F, const dyn_lru_key* k, const dyn_cell_t* token)
{
    dyn_lru_node_t* ev;
    if (dyn_lru_set_k(F, k->kind, k->p, k->n, token, 0, 0, 0, &ev) < 0)
        return -1;
    while (ev) {
        dyn_lru_node_t* nx = ev->next;
        dyn_lru_node_free(F, ev);
        ev = nx;
    }
    return 0;
}

int dyn_lru_flight_end(dyn_lru_t* F, const dyn_lru_key* k, const dyn_cell_t* token)
{
    dyn_lru_node_t* f = ds_lru_findk(F, k);
    if (!f || memcmp(&f->value, token, sizeof(*token)))
        return 0;
    dyn_lru_detach(F, f);
    dyn_lru_node_free(F, f);
    return 1;
}

void dyn_lru_chain_drain(dyn_lru_node_t* chain, dyn_lru_node_fn fn, void* ud)
{
    dyn_lru_node_t* n;
    while ((n = dyn_lru_chain_pop(&chain)))
        fn(ud, n);
}
