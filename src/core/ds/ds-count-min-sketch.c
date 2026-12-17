#include "ds-internal.h"
#include "ds-count-min-sketch.h"

struct dyn_cms {
    uint64_t* c;
    uint32_t width, depth;
    uint64_t total;
    uint64_t seed;
};

dyn_cms_t* dyn_cms_new_seeded(uint32_t width, uint32_t depth, uint64_t seed)
{
    dyn_cms_t* s;
    if (width == 0 || depth == 0 || depth > DYN_CMS_MAX_DEPTH)
        return NULL;
    if ((uint64_t)width * depth > DYN_CMS_MAX_COUNTERS)
        return NULL;
    s = (dyn_cms_t*)ds_calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->c = (uint64_t*)ds_calloc((size_t)width * depth, sizeof(uint64_t));
    if (!s->c) {
        DYN_DS_FREE(s);
        return NULL;
    }
    s->width = width;
    s->depth = depth;
    s->seed = seed;
    return s;
}

dyn_cms_t* dyn_cms_new(uint32_t width, uint32_t depth)
{
    return dyn_cms_new_seeded(width, depth, 0);
}

void dyn_cms_free(dyn_cms_t* s)
{
    if (!s)
        return;
    DYN_DS_FREE(s->c);
    DYN_DS_FREE(s);
}

static void ds_cms_probe(const dyn_cms_t* s, const uint8_t* k, size_t n, uint64_t* h1, uint64_t* h2)
{
    *h1 = dyn_ds_xxh64(k, n, s->seed);
    *h2 = ds_mix64(*h1 ^ 0x9E3779B97F4A7C15ULL) | 1;
}

static void ds_cms_add_h(dyn_cms_t* s, uint64_t h1, uint64_t h2, uint64_t count)
{
    uint32_t i;
    for (i = 0; i < s->depth; i++) {
        size_t at = (size_t)i * s->width + (size_t)((h1 + (uint64_t)i * h2) % s->width);
        s->c[at] = ds_u64_sat_add(s->c[at], count);
    }
    s->total = ds_u64_sat_add(s->total, count);
}

static uint64_t ds_cms_count_h(const dyn_cms_t* s, uint64_t h1, uint64_t h2)
{
    uint64_t best = UINT64_MAX;
    uint32_t i;
    for (i = 0; i < s->depth; i++) {
        uint64_t v = s->c[(size_t)i * s->width + (size_t)((h1 + (uint64_t)i * h2) % s->width)];
        if (v < best)
            best = v;
    }
    return best;
}

void dyn_cms_add(dyn_cms_t* s, const char* k, size_t n, uint64_t count)
{
    uint64_t h1, h2;
    ds_cms_probe(s, (const uint8_t*)k, n, &h1, &h2);
    ds_cms_add_h(s, h1, h2, count);
}

uint64_t dyn_cms_count(const dyn_cms_t* s, const char* k, size_t n)
{
    uint64_t h1, h2;
    ds_cms_probe(s, (const uint8_t*)k, n, &h1, &h2);
    return ds_cms_count_h(s, h1, h2);
}

void dyn_cms_add_many(dyn_cms_t* s, const uint8_t* buf, const uint32_t* off, const uint64_t* counts, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        uint64_t h1, h2;
        ds_cms_probe(s, buf + off[i], off[i + 1] - off[i], &h1, &h2);
        ds_cms_add_h(s, h1, h2, counts ? counts[i] : 1);
    }
}

void dyn_cms_count_many(const dyn_cms_t* s, const uint8_t* buf, const uint32_t* off, uint32_t n, uint64_t* out)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        uint64_t h1, h2;
        ds_cms_probe(s, buf + off[i], off[i + 1] - off[i], &h1, &h2);
        out[i] = ds_cms_count_h(s, h1, h2);
    }
}

uint64_t dyn_cms_total(const dyn_cms_t* s) { return s->total; }

uint32_t dyn_cms_width(const dyn_cms_t* s) { return s->width; }

uint32_t dyn_cms_depth(const dyn_cms_t* s) { return s->depth; }

uint64_t dyn_cms_seed(const dyn_cms_t* s) { return s->seed; }

int dyn_cms_merge(dyn_cms_t* a, const dyn_cms_t* b)
{
    size_t i, n;
    if (a->width != b->width || a->depth != b->depth)
        return -1;
    if (a->seed != b->seed)
        return -2;
    n = (size_t)a->width * a->depth;
    for (i = 0; i < n; i++)
        a->c[i] = ds_u64_sat_add(a->c[i], b->c[i]);
    a->total = ds_u64_sat_add(a->total, b->total);
    return 0;
}

int dyn_cms_equals(const dyn_cms_t* a, const dyn_cms_t* b)
{
    return a->width == b->width && a->depth == b->depth && a->seed == b->seed && a->total == b->total
        && memcmp(a->c, b->c, (size_t)a->width * a->depth * sizeof(uint64_t)) == 0;
}

void dyn_cms_clear(dyn_cms_t* s)
{
    memset(s->c, 0, (size_t)s->width * s->depth * sizeof(uint64_t));
    s->total = 0;
}

dyn_cms_t* dyn_cms_clone(const dyn_cms_t* s)
{
    dyn_cms_t* c = dyn_cms_new_seeded(s->width, s->depth, s->seed);
    if (!c)
        return NULL;
    memcpy(c->c, s->c, (size_t)s->width * s->depth * sizeof(uint64_t));
    c->total = s->total;
    return c;
}

uint64_t dyn_cms_bytes(const dyn_cms_t* s)
{
    return (uint64_t)sizeof(*s) + (uint64_t)s->width * s->depth * 8u;
}

uint32_t dyn_cms_copy_into(const dyn_cms_t* s, uint64_t start, const dyn_tview_t* t)
{
    uint64_t i, n = (uint64_t)s->width * s->depth;
    uint32_t k = 0;
    for (i = start; i < n && k < t->n; i++)
        dyn_tview_put(t, k++, (double)s->c[i]);
    return k;
}

int dyn_cms_encode(const dyn_cms_t* s, const dyn_ds_sink* sink)
{
    dyn_ds_wbuf w;
    dyn_ds_wbuf_init(&w, sink);
    dyn_ds_wbuf_put(&w, DYN_DS_SKETCH_SEEDED, 4);
    dyn_ds_wbuf_put(&w, s->width, 4);
    dyn_ds_wbuf_put(&w, s->depth, 4);
    dyn_ds_wbuf_put(&w, s->total, 8);
    dyn_ds_wbuf_put(&w, s->seed, 8);
    dyn_ds_put_u64s(&w, s->c, (size_t)s->width * s->depth);
    return dyn_ds_wbuf_end(&w);
}

int dyn_cms_decode(dyn_cms_t** out, const dyn_ds_source* src)
{
    uint64_t first, width, depth, total, seed = 0;
    uint8_t kind = DYN_DS_SKETCH_RAW;
    int tagged;
    size_t n;
    dyn_cms_t* s;
    *out = NULL;
    if (dyn_ds_src_le(src, 4, &first) < 0)
        return -1;
    tagged = first == DYN_DS_SKETCH_SEEDED || first == DYN_DS_SKETCH_EXT;
    if (tagged) {
        if (dyn_ds_src_le(src, 4, &width) < 0)
            return -1;
    } else {
        width = first;
    }
    if (dyn_ds_src_le(src, 4, &depth) < 0 || dyn_ds_src_le(src, 8, &total) < 0)
        return -1;
    if (first == DYN_DS_SKETCH_SEEDED && dyn_ds_src_le(src, 8, &seed) < 0)
        return -1;
    if (width == 0 || depth == 0 || depth > DYN_CMS_MAX_DEPTH || width * depth > DYN_CMS_MAX_COUNTERS)
        return -1;
    n = (size_t)(width * depth);
    if (tagged) {
        if (dyn_ds_cells_head(src, n, 8, &kind) < 0)
            return -1;
    } else if ((uint64_t)n * 8 > src->left(src->ud)) {
        return -1;
    }
    if (src->charge(src->ud, (uint64_t)n * 8) < 0)
        return -1;
    s = dyn_cms_new_seeded((uint32_t)width, (uint32_t)depth, seed);
    if (!s)
        return -2;
    if (dyn_ds_get_u64s(src, kind, s->c, n) < 0) {
        dyn_cms_free(s);
        return -1;
    }
    s->total = total;
    *out = s;
    return 0;
}

const uint64_t* dyn_cms_counters(const dyn_cms_t* s) { return s->c; }

uint64_t* dyn_cms_counters_mut(dyn_cms_t* s) { return s->c; }

void dyn_cms_set_total(dyn_cms_t* s, uint64_t total) { s->total = total; }

uint64_t* dyn_cms_swap_counters(dyn_cms_t* s, uint64_t* c)
{
    uint64_t* old = s->c;
    s->c = c;
    return old;
}
