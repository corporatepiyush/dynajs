#include "ds-internal.h"
#include "ds-hyperloglog.h"

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

struct dyn_hll {
    uint8_t* reg;
    uint32_t p, m;
    uint64_t seed;
    double cached;
    int dirty;
    int stale;
    uint32_t hist[64];
};

static void ds_hll_rebuild(dyn_hll_t* h)
{
    uint32_t i, m = h->m, *hist = h->hist;
    const uint8_t* reg = h->reg;
    memset(hist, 0, sizeof(h->hist));
    for (i = 0; i < m; i++)
        hist[reg[i] & 63]++;
    h->stale = 0;
}

dyn_hll_t* dyn_hll_new_seeded(uint32_t precision, uint64_t seed)
{
    dyn_hll_t* h;
    if (precision < DYN_HLL_MIN_PRECISION || precision > DYN_HLL_MAX_PRECISION)
        return NULL;
    h = (dyn_hll_t*)ds_calloc(1, sizeof(*h));
    if (!h)
        return NULL;
    h->p = precision;
    h->m = 1u << precision;
    h->seed = seed;
    h->reg = (uint8_t*)ds_calloc(h->m, 1);
    if (!h->reg) {
        DYN_DS_FREE(h);
        return NULL;
    }
    h->hist[0] = h->m;
    return h;
}

dyn_hll_t* dyn_hll_new(uint32_t precision)
{
    return dyn_hll_new_seeded(precision, 0);
}

void dyn_hll_free(dyn_hll_t* h)
{
    if (!h)
        return;
    DYN_DS_FREE(h->reg);
    DYN_DS_FREE(h);
}

void dyn_hll_add_hash(dyn_hll_t* h, uint64_t hash)
{
    uint32_t idx = (uint32_t)(hash >> (64 - h->p));
    uint64_t w = (hash << h->p) | ((uint64_t)1 << (h->p - 1));
    uint8_t rank = (uint8_t)(__builtin_clzll(w) + 1);
    uint8_t old = h->reg[idx];
    if (rank > old) {
        h->reg[idx] = rank;
        h->hist[old & 63]--;
        h->hist[rank]++;
        h->dirty = 1;
    }
}

void dyn_hll_add(dyn_hll_t* h, const char* k, size_t n)
{
    dyn_hll_add_hash(h, dyn_ds_xxh64((const uint8_t*)k, n, h->seed));
}

void dyn_hll_add_many(dyn_hll_t* h, const uint8_t* buf, const uint32_t* off, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dyn_hll_add_hash(h, dyn_ds_xxh64(buf + off[i], off[i + 1] - off[i], h->seed));
}

static double ds_hll_sigma(double x)
{
    double y = 1.0, z = x, zp;
    if (x == 1.0)
        return HUGE_VAL;
    do {
        x *= x;
        zp = z;
        z += x * y;
        y += y;
    } while (zp != z);
    return z;
}

static double ds_hll_tau(double x)
{
    double y = 1.0, z, zp;
    if (x == 0.0 || x == 1.0)
        return 0.0;
    z = 1.0 - x;
    do {
        x = sqrt(x);
        zp = z;
        y *= 0.5;
        z -= (1.0 - x) * (1.0 - x) * y;
    } while (zp != z);
    return z / 3.0;
}

double dyn_hll_count(dyn_hll_t* h)
{
    uint32_t j, q = 64 - h->p;
    const uint32_t* tot;
    double m = (double)h->m, z;
    if (!h->dirty)
        return h->cached;
    if (h->stale)
        ds_hll_rebuild(h);
    tot = h->hist;
    z = m * ds_hll_tau((m - (double)tot[q + 1]) / m);
    for (j = q; j >= 1; j--) {
        z += (double)tot[j];
        z *= 0.5;
    }
    z += m * ds_hll_sigma((double)tot[0] / m);
    h->cached = (0.5 / log(2.0)) * m * m / z;
    h->dirty = 0;
    return h->cached;
}

uint32_t dyn_hll_precision(const dyn_hll_t* h) { return h->p; }

uint32_t dyn_hll_registers(const dyn_hll_t* h) { return h->m; }

uint64_t dyn_hll_seed(const dyn_hll_t* h) { return h->seed; }

int dyn_hll_merge(dyn_hll_t* a, const dyn_hll_t* b)
{
    uint32_t i;
    if (a->p != b->p)
        return -1;
    if (a->seed != b->seed)
        return -2;
    {
        uint8_t* ar = a->reg;
        const uint8_t* br = b->reg;
        uint32_t* hist = a->hist;
        uint32_t m = a->m;
        for (i = 0; i < m; i++)
            if (br[i] > ar[i]) {
                hist[ar[i] & 63]--;
                hist[br[i] & 63]++;
                ar[i] = br[i];
            }
    }
    a->dirty = 1;
    return 0;
}

int dyn_hll_equals(const dyn_hll_t* a, const dyn_hll_t* b)
{
    return a->p == b->p && a->seed == b->seed && memcmp(a->reg, b->reg, a->m) == 0;
}

void dyn_hll_clear(dyn_hll_t* h)
{
    memset(h->reg, 0, h->m);
    memset(h->hist, 0, sizeof(h->hist));
    h->hist[0] = h->m;
    h->stale = 0;
    h->dirty = 1;
}

dyn_hll_t* dyn_hll_clone(const dyn_hll_t* h)
{
    dyn_hll_t* c = dyn_hll_new_seeded(h->p, h->seed);
    if (!c)
        return NULL;
    memcpy(c->reg, h->reg, h->m);
    memcpy(c->hist, h->hist, sizeof(c->hist));
    c->stale = h->stale;
    c->dirty = 1;
    return c;
}

uint64_t dyn_hll_bytes(const dyn_hll_t* h)
{
    return (uint64_t)sizeof(*h) + h->m;
}

uint32_t dyn_hll_copy_into(const dyn_hll_t* h, uint64_t start, const dyn_tview_t* t)
{
    uint32_t k = 0;
    uint64_t i;
    for (i = start; i < h->m && k < t->n; i++)
        dyn_tview_put(t, k++, (double)h->reg[i]);
    return k;
}

int dyn_hll_encode(const dyn_hll_t* h, const dyn_ds_sink* s)
{
    dyn_ds_wbuf w;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, DYN_DS_SKETCH_SEEDED, 4);
    dyn_ds_wbuf_put(&w, h->p, 4);
    dyn_ds_wbuf_put(&w, h->seed, 8);
    dyn_ds_put_u8s(&w, h->reg, h->m);
    return dyn_ds_wbuf_end(&w);
}

int dyn_hll_decode(dyn_hll_t** out, const dyn_ds_source* s)
{
    uint64_t first, p, seed = 0, len;
    uint8_t kind = DYN_DS_SKETCH_RAW;
    dyn_hll_t* h;
    *out = NULL;
    if (dyn_ds_src_le(s, 4, &first) < 0)
        return -1;
    if (first == DYN_DS_SKETCH_SEEDED || first == DYN_DS_SKETCH_EXT) {
        if (dyn_ds_src_le(s, 4, &p) < 0)
            return -1;
        if (first == DYN_DS_SKETCH_SEEDED && dyn_ds_src_le(s, 8, &seed) < 0)
            return -1;
    } else {
        p = first;
    }
    if (p < DYN_HLL_MIN_PRECISION || p > DYN_HLL_MAX_PRECISION)
        return -1;
    if (first == DYN_DS_SKETCH_SEEDED || first == DYN_DS_SKETCH_EXT) {
        if (dyn_ds_cells_head(s, (size_t)1 << p, 1, &kind) < 0)
            return -1;
    } else if (dyn_ds_src_le(s, 4, &len) < 0 || len != ((uint64_t)1 << p) || len > s->left(s->ud)) {
        return -1;
    }
    if (s->charge(s->ud, (uint64_t)1 << p) < 0)
        return -1;
    h = dyn_hll_new_seeded((uint32_t)p, seed);
    if (!h)
        return -2;
    if (dyn_ds_get_u8s(s, kind, h->reg, h->m) < 0 || dyn_hll_regs_valid(h) < 0) {
        dyn_hll_free(h);
        return -1;
    }
    ds_hll_rebuild(h);
    h->dirty = 1;
    *out = h;
    return 0;
}

const uint8_t* dyn_hll_data(const dyn_hll_t* h) { return h->reg; }

uint8_t* dyn_hll_data_mut(dyn_hll_t* h)
{
    h->stale = 1;
    h->dirty = 1;
    return h->reg;
}

int dyn_hll_regs_valid(const dyn_hll_t* h)
{
    uint32_t i, max = 64 - h->p + 1;
    for (i = 0; i < h->m; i++)
        if (h->reg[i] > max)
            return -1;
    return 0;
}

uint8_t* dyn_hll_swap_regs(dyn_hll_t* h, uint8_t* reg)
{
    uint8_t* old = h->reg;
    h->reg = reg;
    h->stale = 1;
    h->dirty = 1;
    return old;
}
