#include "ds-internal.h"
#include "ds-bloom-filter.h"

static inline void ds_bloom_probe_init(uint32_t m, uint64_t h1, uint64_t h2,
    uint32_t* bit, uint32_t* step,
    uint32_t* wmod)
{
    uint64_t w;
    *bit = (uint32_t)(h1 % m);
    *step = (uint32_t)(h2 % m);
    if (!*step)
        *step = 1;
    w = (UINT64_MAX % m) + 1;
    *wmod = (uint32_t)(w == m ? 0 : w);
}

static inline uint32_t ds_bloom_probe_next(uint32_t m, uint64_t* acc,
    uint64_t h2, uint32_t bit,
    uint32_t step, uint32_t wmod)
{
    uint64_t next = *acc + h2;
    uint64_t r = (uint64_t)bit + step;
    if (r >= m)
        r -= m;
    if (next < *acc) {
        r = r + m - wmod;
        if (r >= m)
            r -= m;
    }
    *acc = next;
    return (uint32_t)r;
}

static void ds_bloom_hashes(const dyn_bloom_t* b, const uint8_t* s, size_t n, uint64_t* h1, uint64_t* h2)
{
    uint64_t a, c;
    size_t i;
    if (b->hash == DYN_BLOOM_HASH_XXH) {
        *h1 = dyn_ds_xxh64(s, n, b->seed);
        *h2 = ds_mix64(*h1 ^ 0xC2B2AE3D27D4EB4FULL) | 1;
        return;
    }
    a = 14695981039346656037ULL ^ 0x9E3779B97F4A7C15ULL;
    c = ~a;
    for (i = 0; i < n; i++) {
        a ^= (uint64_t)s[i];
        a *= 1099511628211ULL;
        c = (c ^ (uint64_t)s[i]) * 1099511628211ULL + 0x9E3779B9ULL;
    }
    *h1 = a;
    *h2 = c | 1;
}

int dyn_bloom_init(dyn_bloom_t* b, uint32_t nbits, uint32_t k, uint32_t hash, uint64_t seed)
{
    memset(b, 0, sizeof(*b));
    if (nbits == 0 || nbits > DYN_BLOOM_MAX_BITS || k == 0 || k > DYN_BLOOM_MAX_HASHES || hash > DYN_BLOOM_HASH_XXH)
        return -1;
    b->nbits = nbits;
    b->k = k;
    b->hash = hash;
    b->seed = seed;
    b->nwords = (nbits + 63) >> 6;
    b->words = (uint64_t*)DYN_DS_CALLOC(b->nwords, sizeof(uint64_t));
    return b->words ? 0 : -1;
}

void dyn_bloom_free(dyn_bloom_t* b)
{
    DYN_DS_FREE(b->words);
    b->words = NULL;
}

static void ds_bloom_set(dyn_bloom_t* b, uint64_t h1, uint64_t h2)
{
    uint32_t i;
    if (b->k <= 4) {
        for (i = 0; i < b->k; i++) {
            uint32_t bit = (uint32_t)((h1 + (uint64_t)i * h2) % b->nbits);
            b->words[bit >> 6] |= (uint64_t)1 << (bit & 63);
        }
    } else {
        uint32_t bit, step, wmod;
        uint64_t acc = h1;
        ds_bloom_probe_init(b->nbits, h1, h2, &bit, &step, &wmod);
        for (i = 0; i < b->k; i++) {
            b->words[bit >> 6] |= (uint64_t)1 << (bit & 63);
            bit = ds_bloom_probe_next(b->nbits, &acc, h2, bit, step, wmod);
        }
    }
}

static int ds_bloom_test(const dyn_bloom_t* b, uint64_t h1, uint64_t h2)
{
    uint32_t i;
    if (b->k <= 4) {
        for (i = 0; i < b->k; i++) {
            uint32_t bit = (uint32_t)((h1 + (uint64_t)i * h2) % b->nbits);
            if ((b->words[bit >> 6] & ((uint64_t)1 << (bit & 63))) == 0)
                return 0;
        }
    } else {
        uint32_t bit, step, wmod;
        uint64_t acc = h1;
        ds_bloom_probe_init(b->nbits, h1, h2, &bit, &step, &wmod);
        for (i = 0; i < b->k; i++) {
            if ((b->words[bit >> 6] & ((uint64_t)1 << (bit & 63))) == 0)
                return 0;
            bit = ds_bloom_probe_next(b->nbits, &acc, h2, bit, step, wmod);
        }
    }
    return 1;
}

void dyn_bloom_add(dyn_bloom_t* b, const void* key, size_t n)
{
    uint64_t h1, h2;
    ds_bloom_hashes(b, (const uint8_t*)key, n, &h1, &h2);
    ds_bloom_set(b, h1, h2);
}

int dyn_bloom_may_contain(const dyn_bloom_t* b, const void* key, size_t n)
{
    uint64_t h1, h2;
    ds_bloom_hashes(b, (const uint8_t*)key, n, &h1, &h2);
    return ds_bloom_test(b, h1, h2);
}

void dyn_bloom_hashes(const dyn_bloom_t* b, const void* key, size_t n, uint64_t* h1, uint64_t* h2)
{
    ds_bloom_hashes(b, (const uint8_t*)key, n, h1, h2);
}

int dyn_bloom_test_hashes(const dyn_bloom_t* b, uint64_t h1, uint64_t h2)
{
    return ds_bloom_test(b, h1, h2);
}

void dyn_bloom_add_many(dyn_bloom_t* b, const uint8_t* buf, const uint32_t* off, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dyn_bloom_add(b, buf + off[i], off[i + 1] - off[i]);
}

void dyn_bloom_has_many(const dyn_bloom_t* b, const uint8_t* buf, const uint32_t* off, uint32_t n, uint8_t* out)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        out[i] = (uint8_t)dyn_bloom_may_contain(b, buf + off[i], off[i + 1] - off[i]);
}

int dyn_bloom_merge(dyn_bloom_t* dst, const dyn_bloom_t* src)
{
    uint32_t i;
    if (dst->nbits != src->nbits || dst->k != src->k)
        return -1;
    if (dst->hash != src->hash || (dst->hash == DYN_BLOOM_HASH_XXH && dst->seed != src->seed))
        return -2;
    for (i = 0; i < dst->nwords; i++)
        dst->words[i] |= src->words[i];
    return 0;
}

int dyn_bloom_equals(const dyn_bloom_t* a, const dyn_bloom_t* b)
{
    return a->nbits == b->nbits && a->k == b->k && a->hash == b->hash && a->seed == b->seed
        && memcmp(a->words, b->words, (size_t)a->nwords * 8) == 0;
}

void dyn_bloom_clear(dyn_bloom_t* b)
{
    memset(b->words, 0, (size_t)b->nwords * 8);
}

int dyn_bloom_clone(dyn_bloom_t* dst, const dyn_bloom_t* src)
{
    dyn_bloom_t t;
    if (dyn_bloom_init(&t, src->nbits, src->k, src->hash, src->seed) < 0)
        return -1;
    memcpy(t.words, src->words, (size_t)src->nwords * 8);
    *dst = t;
    return 0;
}

uint64_t dyn_bloom_bytes(const dyn_bloom_t* b)
{
    return (uint64_t)sizeof(*b) + (uint64_t)b->nwords * 8u;
}

uint64_t dyn_bloom_popcount(const dyn_bloom_t* b)
{
    uint64_t c = 0;
    uint32_t i;
    for (i = 0; i < b->nwords; i++)
        c += (uint64_t)__builtin_popcountll(b->words[i]);
    return c;
}

uint32_t dyn_bloom_copy_into(const dyn_bloom_t* b, uint64_t start, const dyn_tview_t* t)
{
    uint64_t seen = 0;
    uint32_t i, k = 0;
    for (i = 0; i < b->nwords && k < t->n; i++) {
        uint64_t w = b->words[i];
        uint64_t pc = (uint64_t)__builtin_popcountll(w);
        if (seen + pc <= start) {
            seen += pc;
            continue;
        }
        while (w && k < t->n) {
            uint32_t bit = (uint32_t)__builtin_ctzll(w);
            w &= w - 1;
            if (seen++ >= start)
                dyn_tview_put(t, k++, (double)(i * 64u + bit));
        }
    }
    return k;
}

int dyn_bloom_encode(const dyn_bloom_t* b, const dyn_ds_sink* s)
{
    dyn_ds_wbuf w;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, DYN_DS_SKETCH_SEEDED, 4);
    dyn_ds_wbuf_put(&w, b->nbits, 4);
    dyn_ds_wbuf_put(&w, b->k, 4);
    dyn_ds_wbuf_put(&w, b->hash, 1);
    dyn_ds_wbuf_put(&w, b->seed, 8);
    dyn_ds_put_u64s(&w, b->words, b->nwords);
    return dyn_ds_wbuf_end(&w);
}

int dyn_bloom_decode(dyn_bloom_t* b, const dyn_ds_source* s)
{
    uint64_t first, nbits, k, hash = DYN_BLOOM_HASH_LEGACY, seed = 0, nwords;
    uint8_t kind = DYN_DS_SKETCH_RAW;
    int tagged;
    memset(b, 0, sizeof(*b));
    if (dyn_ds_src_le(s, 4, &first) < 0)
        return -1;
    tagged = first == DYN_DS_SKETCH_SEEDED || first == DYN_DS_SKETCH_EXT;
    if (tagged) {
        if (dyn_ds_src_le(s, 4, &nbits) < 0)
            return -1;
    } else {
        nbits = first;
    }
    if (dyn_ds_src_le(s, 4, &k) < 0)
        return -1;
    if (first == DYN_DS_SKETCH_SEEDED && (dyn_ds_src_le(s, 1, &hash) < 0 || dyn_ds_src_le(s, 8, &seed) < 0))
        return -1;
    if (nbits == 0 || nbits > DYN_BLOOM_MAX_BITS || k == 0 || k > DYN_BLOOM_MAX_HASHES || hash > DYN_BLOOM_HASH_XXH)
        return -1;
    if (hash == DYN_BLOOM_HASH_LEGACY && seed)
        return -1;
    nwords = (nbits + 63) >> 6;
    if (tagged) {
        if (dyn_ds_cells_head(s, (size_t)nwords, 8, &kind) < 0)
            return -1;
    } else if (nwords * 8 > s->left(s->ud)) {
        return -1;
    }
    if (s->charge(s->ud, nwords * 8) < 0)
        return -1;
    if (dyn_bloom_init(b, (uint32_t)nbits, (uint32_t)k, (uint32_t)hash, seed) < 0)
        return -2;
    if (dyn_ds_get_u64s(s, kind, b->words, (size_t)nwords) < 0) {
        dyn_bloom_free(b);
        return -1;
    }
    if (nbits & 63)
        b->words[nwords - 1] &= ((uint64_t)1 << (nbits & 63)) - 1;
    return 0;
}
