#include "sketchk-lsh.h"
#include "../dyn-hash.h"

#include <stdlib.h>
#include <string.h>

#if defined(__clang__)
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define LSH_POINTS 64
#define LSH_POLL 256u
#define LSH_DEAD_MIN 64u
#define LSH_BATCH 16u
#define LSH_AHEAD 16u
#define LSH_BUCKETS_MIN 8u
#define LSH_RADIX_MIN 64u
#define LSH_GONE UINT32_MAX

static void* lsh_std_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    (void)ud;
    (void)old_n;
    if (!new_n) {
        free(p);
        return NULL;
    }
    return realloc(p, new_n);
}

static void* lsh_resize(dyn_lsh_t* L, void* p, size_t old_n, size_t new_n)
{
    return L->mem.realloc(L->mem.ud, p, old_n, new_n);
}

static void lsh_release(dyn_lsh_t* L, void* p, size_t n)
{
    if (p)
        (void)L->mem.realloc(L->mem.ud, p, n, 0);
}

int dyn_lsh_params(unsigned k, double threshold, unsigned* bands, unsigned* rows)
{
    double s[2 * LSH_POINTS], pw[2 * LSH_POINTS], q[2 * LSH_POINTS];
    double best = 4.0, err, left, right;
    unsigned r, b, j, best_b = 1, best_r = 1;
    if (!k || k > DYN_SK_MAX_HASHES || !(threshold > 0 && threshold < 1) || !bands || !rows)
        return DYN_SK_E_ARG;
    for (j = 0; j < LSH_POINTS; j++) {
        double u = ((double)j + 0.5) / LSH_POINTS;
        s[j] = threshold * u;
        s[LSH_POINTS + j] = threshold + (1.0 - threshold) * u;
    }
    for (j = 0; j < 2 * LSH_POINTS; j++)
        pw[j] = 1.0;
    for (r = 1; r <= k; r++) {
        for (j = 0; j < 2 * LSH_POINTS; j++) {
            pw[j] *= s[j];
            q[j] = 1.0;
        }
        for (b = 1; b <= k / r; b++) {
            left = 0;
            right = 0;
            for (j = 0; j < LSH_POINTS; j++) {
                q[j] *= 1.0 - pw[j];
                q[LSH_POINTS + j] *= 1.0 - pw[LSH_POINTS + j];
                left += 1.0 - q[j];
                right += q[LSH_POINTS + j];
            }
            err = threshold * (left / LSH_POINTS) + (1.0 - threshold) * (right / LSH_POINTS);
            if (err < best || (err == best && b * r < best_b * best_r)) {
                best = err;
                best_b = b;
                best_r = r;
            }
        }
    }
    *bands = best_b;
    *rows = best_r;
    return DYN_SK_OK;
}

static uint64_t lsh_key_of(const dyn_lsh_bucket_t* e)
{
    return (uint64_t)e->key[0] | (uint64_t)e->key[1] << 32;
}

static uint32_t lsh_home(const dyn_lsh_band_t* t, uint64_t key)
{
    return (uint32_t)(((key ^ t->salt) * 0x9E3779B97F4A7C15ull >> 32) * t->cap >> 32);
}

static uint32_t lsh_find(const dyn_lsh_band_t* t, uint64_t key)
{
    uint32_t i = lsh_home(t, key);
    while (t->e[i].head != DYN_LSH_NIL && lsh_key_of(&t->e[i]) != key)
        i = i + 1 == t->cap ? 0 : i + 1;
    return i;
}

static void lsh_set(dyn_lsh_band_t* t, uint32_t i, uint64_t key, uint32_t head)
{
    t->used += t->e[i].head == DYN_LSH_NIL;
    t->e[i].key[0] = (uint32_t)key;
    t->e[i].key[1] = (uint32_t)(key >> 32);
    t->e[i].head = head;
}

static void lsh_unset_newest(dyn_lsh_band_t* t, uint32_t i)
{
    t->e[i].head = DYN_LSH_NIL;
    t->used--;
}

static int lsh_band_reserve(dyn_lsh_t* L, dyn_lsh_band_t* t, size_t keys)
{
    dyn_lsh_band_t old = *t;
    size_t cap = old.cap + old.cap / 2, need = keys + keys / 3 + 1;
    uint32_t i;
    if (need <= old.cap)
        return 0;
    if (cap < need)
        cap = need;
    if (cap < LSH_BUCKETS_MIN)
        cap = LSH_BUCKETS_MIN;
    if (cap > UINT32_MAX || cap > SIZE_MAX / sizeof *t->e)
        return -1;
    t->e = (dyn_lsh_bucket_t*)lsh_resize(L, NULL, 0, cap * sizeof *t->e);
    if (!t->e) {
        *t = old;
        return -1;
    }
    memset(t->e, 0xff, cap * sizeof *t->e);
    t->salt = (uint64_t)(uintptr_t)L * 0xD6E8FEB86659FD93ull;
    t->cap = (uint32_t)cap;
    t->used = old.used;
    for (i = 0; i < old.cap; i++)
        if (old.e[i].head != DYN_LSH_NIL) {
            uint32_t at = lsh_home(t, lsh_key_of(&old.e[i]));
            while (t->e[at].head != DYN_LSH_NIL)
                at = at + 1 == t->cap ? 0 : at + 1;
            t->e[at] = old.e[i];
        }
    lsh_release(L, old.e, (size_t)old.cap * sizeof *old.e);
    return 0;
}

static void lsh_bands_free(dyn_lsh_t* L, dyn_lsh_band_t* band)
{
    unsigned b;
    if (!band)
        return;
    for (b = 0; b < L->bands; b++)
        lsh_release(L, band[b].e, (size_t)band[b].cap * sizeof *band[b].e);
    lsh_release(L, band, (size_t)L->bands * sizeof *band);
}

static dyn_lsh_band_t* lsh_bands_new(dyn_lsh_t* L)
{
    dyn_lsh_band_t* band = (dyn_lsh_band_t*)lsh_resize(L, NULL, 0, (size_t)L->bands * sizeof *band);
    unsigned b;
    if (!band)
        return NULL;
    memset(band, 0, (size_t)L->bands * sizeof *band);
    for (b = 0; b < L->bands; b++)
        if (lsh_band_reserve(L, &band[b], 1)) {
            lsh_bands_free(L, band);
            return NULL;
        }
    return band;
}

static unsigned lsh_keys(const dyn_lsh_t* L, const dyn_lsh_band_t* band, const uint32_t* sig, unsigned b, uint64_t* key)
{
    unsigned i, n = L->bands - b < LSH_BATCH ? L->bands - b : LSH_BATCH;
    for (i = 0; i < n; i++) {
        key[i] = dyn_lsh_band_key(L, sig, b + i);
        __builtin_prefetch(&band[b + i].e[lsh_home(&band[b + i], key[i])]);
    }
    return n;
}

int dyn_lsh_init(dyn_lsh_t* L, unsigned k, unsigned bands, unsigned rows, uint64_t seed, const dyn_ds_mem* mem)
{
    memset(L, 0, sizeof *L);
    if (!k || k > DYN_SK_MAX_HASHES || !bands || !rows || bands > k || rows > k / bands)
        return DYN_SK_E_ARG;
    L->k = k;
    L->bands = bands;
    L->rows = rows;
    L->seed = seed;
    if (mem)
        L->mem = *mem;
    else
        L->mem.realloc = lsh_std_realloc;
    if (dyn_flat_init(&L->ids, DYN_FLAT_U64, DYN_FLAT_U32, seed, &L->mem))
        return DYN_SK_E_ARG;
    L->band = lsh_bands_new(L);
    if (!L->band)
        return DYN_SK_E_NOMEM;
    return DYN_SK_OK;
}

static void lsh_arrays_free(dyn_lsh_t* L, uint64_t* id, uint32_t* next, uint32_t* mark, uint32_t cap)
{
    lsh_release(L, id, (size_t)cap * sizeof *id);
    lsh_release(L, next, (size_t)cap * L->bands * sizeof *next);
    lsh_release(L, mark, (size_t)cap * sizeof *mark);
}

void dyn_lsh_free(dyn_lsh_t* L)
{
    if (!L->mem.realloc)
        return;
    lsh_bands_free(L, L->band);
    dyn_flat_free(&L->ids);
    lsh_arrays_free(L, L->id, L->next, L->mark, L->cap);
    memset(L, 0, sizeof *L);
}

static int lsh_grow(dyn_lsh_t* L, uint32_t need)
{
    uint32_t cap = L->cap + L->cap / 2;
    uint64_t* id;
    uint32_t *next, *mark;
    if (need <= L->cap)
        return 0;
    if (cap < need)
        cap = need;
    if (cap < 16)
        cap = 16;
    if ((size_t)cap > SIZE_MAX / sizeof *next / L->bands)
        return -1;
    id = (uint64_t*)lsh_resize(L, NULL, 0, (size_t)cap * sizeof *id);
    next = (uint32_t*)lsh_resize(L, NULL, 0, (size_t)cap * L->bands * sizeof *next);
    mark = (uint32_t*)lsh_resize(L, NULL, 0, (size_t)cap * sizeof *mark);
    if (!id || !next || !mark) {
        lsh_arrays_free(L, id, next, mark, cap);
        return -1;
    }
    if (L->used) {
        memcpy(id, L->id, (size_t)L->used * sizeof *id);
        memcpy(next, L->next, (size_t)L->used * L->bands * sizeof *next);
        memcpy(mark, L->mark, (size_t)L->used * sizeof *mark);
    }
    lsh_arrays_free(L, L->id, L->next, L->mark, L->cap);
    L->id = id;
    L->next = next;
    L->mark = mark;
    L->cap = cap;
    return 0;
}

uint64_t dyn_lsh_band_key(const dyn_lsh_t* L, const uint32_t* sig, unsigned b)
{
    return dyn_hash_key64(L->seed, (const uint8_t*)(sig + (size_t)b * L->rows), (size_t)L->rows * sizeof *sig);
}

static int lsh_sig_empty(const dyn_lsh_t* L, const uint32_t* sig)
{
    unsigned i;
    for (i = 0; i < L->k; i++)
        if (sig[i] != DYN_SK_EMPTY)
            return 0;
    return 1;
}

static int lsh_room(dyn_lsh_t* L, size_t n)
{
    unsigned b;
    if (lsh_grow(L, L->used + (uint32_t)n))
        return -1;
    if (dyn_flat_reserve(&L->ids, (size_t)dyn_flat_size(&L->ids) + n))
        return -1;
    for (b = 0; b < L->bands; b++)
        if (lsh_band_reserve(L, &L->band[b], (size_t)L->band[b].used + n))
            return -1;
    return 0;
}

static void lsh_unlink_head(dyn_lsh_t* L, const uint32_t* sig, uint32_t slot, unsigned b)
{
    while (b--) {
        uint32_t i = lsh_find(&L->band[b], dyn_lsh_band_key(L, sig, b));
        uint32_t under = L->next[(size_t)slot * L->bands + b];
        if (under == DYN_LSH_NIL)
            lsh_unset_newest(&L->band[b], i);
        else
            L->band[b].e[i].head = under;
    }
}

static void lsh_link_batch(dyn_lsh_t* L, const uint64_t* key, unsigned b, unsigned n, uint32_t slot)
{
    unsigned i;
    for (i = 0; i < n; i++) {
        dyn_lsh_band_t* t = &L->band[b + i];
        uint32_t at = lsh_find(t, key[i]);
        L->next[(size_t)slot * L->bands + b + i] = t->e[at].head;
        lsh_set(t, at, key[i], slot);
    }
}

static void lsh_link_head(dyn_lsh_t* L, const uint32_t* sig, uint32_t slot)
{
    uint64_t key[LSH_BATCH];
    unsigned b, n;
    for (b = 0; b < L->bands; b += n) {
        n = lsh_keys(L, L->band, sig, b, key);
        lsh_link_batch(L, key, b, n, slot);
    }
}

static void lsh_forget_ids(dyn_lsh_t* L, const uint64_t* id, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        (void)dyn_flat_del(&L->ids, &id[i]);
}

static void lsh_undo(dyn_lsh_t* L, const uint64_t* id, const uint32_t* sig, size_t n, size_t linked)
{
    while (linked--)
        lsh_unlink_head(L, sig + linked * L->k, L->used + (uint32_t)linked, L->bands);
    lsh_forget_ids(L, id, n);
}

static void lsh_rebuild(dyn_lsh_t* L);

int dyn_lsh_add(dyn_lsh_t* L, const uint64_t* id, const uint32_t* sig, size_t n, dyn_lsh_poll_fn poll, void* ctx)
{
    size_t i;
    if (!n)
        return DYN_SK_OK;
    if (n > DYN_LSH_MAX_ITEMS || L->live > DYN_LSH_MAX_ITEMS - n)
        return DYN_LSH_E_FULL;
    if (L->used > DYN_LSH_MAX_ITEMS - n) {
        lsh_rebuild(L);
        if (L->used > DYN_LSH_MAX_ITEMS - n)
            return DYN_SK_E_NOMEM;
    }
    for (i = 0; i < n; i++)
        if (lsh_sig_empty(L, sig + i * L->k))
            return DYN_LSH_E_EMPTY;
    if (lsh_room(L, n))
        return DYN_SK_E_NOMEM;
    for (i = 0; i < n; i++) {
        uint32_t slot = L->used + (uint32_t)i;
        if (dyn_flat_has(&L->ids, &id[i])) {
            lsh_forget_ids(L, id, i);
            return DYN_LSH_E_EXISTS;
        }
        if (dyn_flat_put(&L->ids, &id[i], &slot) < 0) {
            lsh_forget_ids(L, id, i);
            return DYN_SK_E_NOMEM;
        }
    }
    for (i = 0; i < n; i++) {
        uint32_t slot = L->used + (uint32_t)i;
        L->id[slot] = id[i];
        L->mark[slot] = 0;
        lsh_link_head(L, sig + i * L->k, slot);
        if (poll && i % LSH_POLL == LSH_POLL - 1 && poll(ctx)) {
            lsh_undo(L, id, sig, n, i + 1);
            return DYN_SK_STOP;
        }
    }
    L->used += (uint32_t)n;
    L->live += (uint32_t)n;
    return DYN_SK_OK;
}

int dyn_lsh_has(const dyn_lsh_t* L, uint64_t id)
{
    return dyn_flat_has(&L->ids, &id);
}

static uint32_t lsh_remap_chain(const dyn_lsh_t* L, const uint32_t* to, uint32_t* next, uint32_t s, unsigned b)
{
    uint32_t first = DYN_LSH_NIL, prev = DYN_LSH_NIL;
    for (; s != DYN_LSH_NIL; s = L->next[(size_t)s * L->bands + b]) {
        uint32_t d = to[s];
        if (d == DYN_LSH_NIL)
            continue;
        if (prev == DYN_LSH_NIL)
            first = d;
        else
            next[(size_t)prev * L->bands + b] = d;
        prev = d;
    }
    if (prev != DYN_LSH_NIL)
        next[(size_t)prev * L->bands + b] = DYN_LSH_NIL;
    return first;
}

static void lsh_rebuild(dyn_lsh_t* L)
{
    uint32_t cap = L->live < 16 ? 16 : L->live, s, d = 0;
    uint32_t* to = (uint32_t*)lsh_resize(L, NULL, 0, (size_t)L->used * sizeof *to);
    uint64_t* id = (uint64_t*)lsh_resize(L, NULL, 0, (size_t)cap * sizeof *id);
    uint32_t* next = (uint32_t*)lsh_resize(L, NULL, 0, (size_t)cap * L->bands * sizeof *next);
    uint32_t* mark = (uint32_t*)lsh_resize(L, NULL, 0, (size_t)cap * sizeof *mark);
    dyn_lsh_band_t* band = lsh_bands_new(L);
    dyn_flat_t ids;
    unsigned b;
    int ok = to && id && next && mark && band;
    ok = !dyn_flat_init(&ids, DYN_FLAT_U64, DYN_FLAT_U32, L->seed, &L->mem) && ok;
    ok = ok && !dyn_flat_reserve(&ids, L->live);
    for (s = 0; ok && s < L->used; s++) {
        to[s] = DYN_LSH_NIL;
        if (L->mark[s] == LSH_GONE)
            continue;
        to[s] = d;
        id[d] = L->id[s];
        mark[d] = 0;
        ok = dyn_flat_put(&ids, &id[d], &d) >= 0;
        d++;
    }
    for (b = 0; ok && b < L->bands; b++) {
        const dyn_lsh_band_t* from = &L->band[b];
        uint32_t i;
        ok = !lsh_band_reserve(L, &band[b], from->used < L->live ? from->used : L->live);
        for (i = 0; ok && i < from->cap; i++) {
            uint32_t first = from->e[i].head == DYN_LSH_NIL ? DYN_LSH_NIL : lsh_remap_chain(L, to, next, from->e[i].head, b);
            if (first != DYN_LSH_NIL)
                lsh_set(&band[b], lsh_find(&band[b], lsh_key_of(&from->e[i])), lsh_key_of(&from->e[i]), first);
        }
    }
    lsh_release(L, to, (size_t)L->used * sizeof *to);
    if (!ok) {
        dyn_flat_free(&ids);
        lsh_bands_free(L, band);
        lsh_arrays_free(L, id, next, mark, cap);
        return;
    }
    lsh_bands_free(L, L->band);
    dyn_flat_free(&L->ids);
    lsh_arrays_free(L, L->id, L->next, L->mark, L->cap);
    L->ids = ids;
    L->band = band;
    L->id = id;
    L->next = next;
    L->mark = mark;
    L->cap = cap;
    L->used = d;
    L->epoch = 0;
}

int dyn_lsh_remove(dyn_lsh_t* L, uint64_t id)
{
    uint32_t slot;
    if (!dyn_flat_get(&L->ids, &id, &slot))
        return 0;
    (void)dyn_flat_del(&L->ids, &id);
    L->mark[slot] = LSH_GONE;
    L->live--;
    if (L->used - L->live > L->live && L->used - L->live > LSH_DEAD_MIN)
        lsh_rebuild(L);
    return 1;
}

static int lsh_by_id(const void* a, const void* b)
{
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return (x > y) - (x < y);
}

static void lsh_sort(uint64_t* v, size_t n, const dyn_ds_mem* mem)
{
    uint64_t *from = v, *to, *tmp, diff = 0;
    size_t count[256], i, at, c;
    unsigned shift;
    tmp = n < LSH_RADIX_MIN ? NULL : (uint64_t*)mem->realloc(mem->ud, NULL, 0, n * sizeof *tmp);
    if (!tmp) {
        qsort(v, n, sizeof *v, lsh_by_id);
        return;
    }
    for (i = 1; i < n; i++)
        diff |= v[i] ^ v[0];
    to = tmp;
    for (shift = 0; shift < 64; shift += 8) {
        uint64_t* swap = from;
        if (!(diff >> shift & 255u))
            continue;
        memset(count, 0, sizeof count);
        for (i = 0; i < n; i++)
            count[from[i] >> shift & 255u]++;
        for (at = 0, i = 0; i < 256; i++) {
            c = count[i];
            count[i] = at;
            at += c;
        }
        for (i = 0; i < n; i++)
            to[count[from[i] >> shift & 255u]++] = from[i];
        from = to;
        to = swap;
    }
    if (from != v)
        memcpy(v, from, n * sizeof *v);
    (void)mem->realloc(mem->ud, tmp, n * sizeof *tmp, 0);
}

int dyn_lsh_query(dyn_lsh_t* L, const uint32_t* sig, dyn_lsh_ids_t* out, const dyn_ds_mem* out_mem)
{
    size_t start = out->n;
    uint64_t key[LSH_BATCH];
    unsigned b, i, n;
    if (lsh_sig_empty(L, sig) || !L->live)
        return DYN_SK_OK;
    if (++L->epoch == LSH_GONE) {
        for (b = 0; b < L->used; b++)
            if (L->mark[b] != LSH_GONE)
                L->mark[b] = 0;
        L->epoch = 1;
    }
    for (b = 0; b < L->bands; b += n) {
        n = lsh_keys(L, L->band, sig, b, key);
        for (i = 0; i < n; i++) {
            const dyn_lsh_band_t* t = &L->band[b + i];
            uint32_t s = t->e[lsh_find(t, key[i])].head;
            for (; s != DYN_LSH_NIL; s = L->next[(size_t)s * L->bands + b + i]) {
                if (L->mark[s] >= L->epoch)
                    continue;
                L->mark[s] = L->epoch;
                if (out->n == out->cap) {
                    size_t cap = out->cap ? out->cap * 2 : 16;
                    uint64_t* v = (uint64_t*)out_mem->realloc(out_mem->ud, out->v, out->cap * sizeof *v, cap * sizeof *v);
                    if (!v) {
                        out->n = start;
                        return DYN_SK_E_NOMEM;
                    }
                    out->v = v;
                    out->cap = cap;
                }
                out->v[out->n++] = L->id[s];
            }
        }
    }
    if (out->n - start > 1)
        lsh_sort(out->v + start, out->n - start, out_mem);
    return DYN_SK_OK;
}

size_t dyn_lsh_bytes(const dyn_lsh_t* L)
{
    size_t n = (size_t)L->cap * (sizeof *L->id + (size_t)L->bands * sizeof *L->next + sizeof *L->mark);
    unsigned b;
    n += dyn_flat_bytes(&L->ids) + (size_t)L->bands * sizeof *L->band;
    for (b = 0; b < L->bands; b++)
        n += (size_t)L->band[b].cap * sizeof *L->band[b].e;
    return n;
}

int dyn_lsh_export(dyn_lsh_t* L, uint64_t* id, uint64_t* key)
{
    uint32_t *to, s, i, d = 0;
    unsigned b;
    if (!L->live)
        return DYN_SK_OK;
    to = (uint32_t*)lsh_resize(L, NULL, 0, (size_t)L->used * sizeof *to);
    if (!to)
        return DYN_SK_E_NOMEM;
    for (s = 0; s < L->used; s++) {
        to[s] = DYN_LSH_NIL;
        if (L->mark[s] == LSH_GONE)
            continue;
        id[d] = L->id[s];
        to[s] = d++;
    }
    for (b = 0; b < L->bands; b++) {
        const dyn_lsh_band_t* t = &L->band[b];
        for (i = 0; i < t->cap; i++) {
            s = i + LSH_AHEAD < t->cap ? t->e[i + LSH_AHEAD].head : DYN_LSH_NIL;
            if (s != DYN_LSH_NIL) {
                __builtin_prefetch(&L->next[(size_t)s * L->bands + b]);
                __builtin_prefetch(&key[(size_t)s * L->bands + b], 1);
            }
            for (s = t->e[i].head; s != DYN_LSH_NIL; s = L->next[(size_t)s * L->bands + b])
                if (to[s] != DYN_LSH_NIL)
                    key[(size_t)to[s] * L->bands + b] = lsh_key_of(&t->e[i]);
        }
    }
    lsh_release(L, to, (size_t)L->used * sizeof *to);
    return DYN_SK_OK;
}

int dyn_lsh_import(dyn_lsh_t* L, const uint8_t* id, const uint8_t* key, size_t n, dyn_lsh_poll_fn poll, void* ctx)
{
    uint64_t k[LSH_BATCH], v;
    size_t i;
    unsigned b, j, m;
    if (L->used)
        return DYN_SK_E_ARG;
    if (n > DYN_LSH_MAX_ITEMS)
        return DYN_LSH_E_FULL;
    if (!n)
        return DYN_SK_OK;
    if (lsh_room(L, n))
        return DYN_SK_E_NOMEM;
    for (i = 0; i < n; i++) {
        uint32_t slot = (uint32_t)i;
        memcpy(&v, id + i * sizeof v, sizeof v);
        if (v == UINT64_MAX)
            return DYN_SK_E_ARG;
        if (dyn_flat_has(&L->ids, &v))
            return DYN_LSH_E_EXISTS;
        if (dyn_flat_put(&L->ids, &v, &slot) < 0)
            return DYN_SK_E_NOMEM;
        L->id[slot] = v;
        L->mark[slot] = 0;
        for (b = 0; b < L->bands; b += m) {
            m = L->bands - b < LSH_BATCH ? L->bands - b : LSH_BATCH;
            memcpy(k, key + (i * L->bands + b) * sizeof *k, m * sizeof *k);
            for (j = 0; j < m; j++)
                __builtin_prefetch(&L->band[b + j].e[lsh_home(&L->band[b + j], k[j])]);
            lsh_link_batch(L, k, b, m, slot);
        }
        L->used++;
        L->live++;
        if (poll && i % LSH_POLL == LSH_POLL - 1 && poll(ctx))
            return DYN_SK_STOP;
    }
    return DYN_SK_OK;
}
