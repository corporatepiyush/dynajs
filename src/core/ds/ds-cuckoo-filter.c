#include "ds-internal.h"
#include "ds-cuckoo-filter.h"

static uint32_t dyn_cuckoo_alt(const dyn_cuckoo_t* c, uint32_t i, uint16_t fp)
{
    return (i ^ (uint32_t)((uint64_t)fp * 0x5bd1e995u)) & c->mask;
}

void dyn_cuckoo_hash(const dyn_cuckoo_t* c, const char* k, size_t n, uint32_t* i, uint16_t* fp)
{
    uint64_t h = dyn_ds_xxh64((const uint8_t*)k, n, c->seed);
    uint16_t f = (uint16_t)(h >> 48);
    if (!f)
        f = 1;
    *fp = f;
    *i = (uint32_t)h & c->mask;
}

static int dyn_cuckoo_put(dyn_cuckoo_t* c, uint32_t i, uint16_t fp)
{
    uint32_t s;
    for (s = 0; s < DYN_CUCKOO_SLOTS; s++)
        if (!c->t[i * DYN_CUCKOO_SLOTS + s]) {
            c->t[i * DYN_CUCKOO_SLOTS + s] = fp;
            return 1;
        }
    return 0;
}

static int dyn_cuckoo_has_in(const dyn_cuckoo_t* c, uint32_t i, uint16_t fp)
{
    uint32_t s;
    for (s = 0; s < DYN_CUCKOO_SLOTS; s++)
        if (c->t[i * DYN_CUCKOO_SLOTS + s] == fp)
            return 1;
    return 0;
}

static int dyn_cuckoo_del_in(dyn_cuckoo_t* c, uint32_t i, uint16_t fp)
{
    uint32_t s;
    for (s = 0; s < DYN_CUCKOO_SLOTS; s++)
        if (c->t[i * DYN_CUCKOO_SLOTS + s] == fp) {
            c->t[i * DYN_CUCKOO_SLOTS + s] = 0;
            return 1;
        }
    return 0;
}

int dyn_cuckoo_insert(dyn_cuckoo_t* c, uint32_t i, uint16_t fp)
{
    uint32_t i2 = dyn_cuckoo_alt(c, i, fp), k;
    if (c->has_victim)
        return 0;
    if (dyn_cuckoo_put(c, i, fp) || dyn_cuckoo_put(c, i2, fp)) {
        c->count++;
        return 1;
    }
    i = (ds_splitmix64(&c->rng) & 1) ? i : i2;
    for (k = 0; k < DYN_CUCKOO_MAX_KICKS; k++) {
        uint32_t s = (uint32_t)(ds_splitmix64(&c->rng) % DYN_CUCKOO_SLOTS);
        uint16_t old = c->t[i * DYN_CUCKOO_SLOTS + s];
        c->t[i * DYN_CUCKOO_SLOTS + s] = fp;
        fp = old;
        i = dyn_cuckoo_alt(c, i, fp);
        if (dyn_cuckoo_put(c, i, fp)) {
            c->count++;
            return 1;
        }
    }
    c->victim_fp = fp;
    c->victim_i = i;
    c->has_victim = 1;
    c->count++;
    return 1;
}

int dyn_cuckoo_contains(const dyn_cuckoo_t* c, uint32_t i, uint16_t fp)
{
    uint32_t i2 = dyn_cuckoo_alt(c, i, fp);
    if (dyn_cuckoo_has_in(c, i, fp) || dyn_cuckoo_has_in(c, i2, fp))
        return 1;
    return c->has_victim && c->victim_fp == fp && (c->victim_i == i || c->victim_i == i2);
}

int dyn_cuckoo_delete(dyn_cuckoo_t* c, uint32_t i, uint16_t fp)
{
    uint32_t i2 = dyn_cuckoo_alt(c, i, fp);
    if (dyn_cuckoo_del_in(c, i, fp) || dyn_cuckoo_del_in(c, i2, fp)) {
        c->count--;
        if (c->has_victim) {
            uint16_t vf = c->victim_fp;
            uint32_t vi = c->victim_i;
            c->has_victim = 0;
            c->count--;
            dyn_cuckoo_insert(c, vi, vf);
        }
        return 1;
    }
    if (c->has_victim && c->victim_fp == fp && (c->victim_i == i || c->victim_i == i2)) {
        c->has_victim = 0;
        c->count--;
        return 1;
    }
    return 0;
}

uint32_t dyn_cuckoo_buckets_for(uint32_t cap)
{
    uint32_t nb = 1;
    while ((uint64_t)nb * DYN_CUCKOO_SLOTS * 95 < (uint64_t)cap * 100)
        nb <<= 1;
    return nb;
}

int dyn_cuckoo_init_seeded(dyn_cuckoo_t* c, uint32_t nb, uint64_t seed)
{
    memset(c, 0, sizeof(*c));
    if (!nb || (nb & (nb - 1)) || (uint64_t)nb * DYN_CUCKOO_SLOTS > 2ull * DYN_CUCKOO_MAX_CAPACITY)
        return -1;
    c->nb = nb;
    c->mask = nb - 1;
    c->seed = seed;
    c->rng = seed ^ 0xCFu;
    c->t = (uint16_t*)DYN_DS_CALLOC((size_t)nb * DYN_CUCKOO_SLOTS, sizeof(uint16_t));
    return c->t ? 0 : -1;
}

int dyn_cuckoo_init(dyn_cuckoo_t* c, uint32_t nb)
{
    return dyn_cuckoo_init_seeded(c, nb, DYN_CUCKOO_LEGACY_SEED);
}

void dyn_cuckoo_free(dyn_cuckoo_t* c)
{
    DYN_DS_FREE(c->t);
    c->t = NULL;
}

uint32_t dyn_cuckoo_add_many(dyn_cuckoo_t* c, const uint8_t* buf, const uint32_t* off, uint32_t n)
{
    uint32_t k, i;
    uint16_t fp;
    for (k = 0; k < n; k++) {
        dyn_cuckoo_hash(c, (const char*)buf + off[k], off[k + 1] - off[k], &i, &fp);
        if (!dyn_cuckoo_insert(c, i, fp))
            break;
    }
    return k;
}

void dyn_cuckoo_has_many(const dyn_cuckoo_t* c, const uint8_t* buf, const uint32_t* off, uint32_t n, uint8_t* out)
{
    uint32_t k, i;
    uint16_t fp;
    for (k = 0; k < n; k++) {
        dyn_cuckoo_hash(c, (const char*)buf + off[k], off[k + 1] - off[k], &i, &fp);
        out[k] = (uint8_t)dyn_cuckoo_contains(c, i, fp);
    }
}

uint32_t dyn_cuckoo_delete_many(dyn_cuckoo_t* c, const uint8_t* buf, const uint32_t* off, uint32_t n)
{
    uint32_t k, i, d = 0;
    uint16_t fp;
    for (k = 0; k < n; k++) {
        dyn_cuckoo_hash(c, (const char*)buf + off[k], off[k + 1] - off[k], &i, &fp);
        d += (uint32_t)dyn_cuckoo_delete(c, i, fp);
    }
    return d;
}

int dyn_cuckoo_equals(const dyn_cuckoo_t* a, const dyn_cuckoo_t* b)
{
    if (a->nb != b->nb || a->seed != b->seed || a->count != b->count || a->has_victim != b->has_victim)
        return 0;
    if (a->has_victim && (a->victim_fp != b->victim_fp || a->victim_i != b->victim_i))
        return 0;
    return memcmp(a->t, b->t, (size_t)a->nb * DYN_CUCKOO_SLOTS * 2) == 0;
}

void dyn_cuckoo_clear(dyn_cuckoo_t* c)
{
    memset(c->t, 0, (size_t)c->nb * DYN_CUCKOO_SLOTS * 2);
    c->count = 0;
    c->has_victim = 0;
    c->victim_fp = 0;
    c->victim_i = 0;
}

int dyn_cuckoo_clone(dyn_cuckoo_t* dst, const dyn_cuckoo_t* src)
{
    dyn_cuckoo_t t;
    if (dyn_cuckoo_init_seeded(&t, src->nb, src->seed) < 0)
        return -1;
    memcpy(t.t, src->t, (size_t)src->nb * DYN_CUCKOO_SLOTS * 2);
    t.count = src->count;
    t.victim_fp = src->victim_fp;
    t.victim_i = src->victim_i;
    t.has_victim = src->has_victim;
    t.rng = src->rng;
    *dst = t;
    return 0;
}

uint64_t dyn_cuckoo_bytes(const dyn_cuckoo_t* c)
{
    return (uint64_t)sizeof(*c) + (uint64_t)c->nb * DYN_CUCKOO_SLOTS * 2u;
}

uint32_t dyn_cuckoo_copy_into(const dyn_cuckoo_t* c, uint64_t start, const dyn_tview_t* t)
{
    uint64_t i, n = (uint64_t)c->nb * DYN_CUCKOO_SLOTS;
    uint32_t k = 0;
    for (i = start; i < n && k < t->n; i++)
        dyn_tview_put(t, k++, (double)c->t[i]);
    return k;
}

int dyn_cuckoo_encode(const dyn_cuckoo_t* c, const dyn_ds_sink* s)
{
    dyn_ds_wbuf w;
    uint64_t i, n = (uint64_t)c->nb * DYN_CUCKOO_SLOTS;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, DYN_DS_SKETCH_SEEDED, 4);
    dyn_ds_wbuf_put(&w, c->nb, 4);
    dyn_ds_wbuf_put(&w, c->count, 4);
    dyn_ds_wbuf_put(&w, (uint64_t)(c->has_victim ? 1 : 0), 1);
    dyn_ds_wbuf_put(&w, c->victim_fp, 2);
    dyn_ds_wbuf_put(&w, c->victim_i, 4);
    dyn_ds_wbuf_put(&w, c->seed, 8);
    for (i = 0; i < n; i++)
        dyn_ds_wbuf_put(&w, c->t[i], 2);
    return dyn_ds_wbuf_end(&w);
}

int dyn_cuckoo_decode(dyn_cuckoo_t* c, const dyn_ds_source* s)
{
    uint64_t first, nb, count, hv, vf, vi, seed = DYN_CUCKOO_LEGACY_SEED, total, i, used = 0;
    uint8_t* raw;
    memset(c, 0, sizeof(*c));
    if (dyn_ds_src_le(s, 4, &first) < 0)
        return -1;
    if (first == DYN_DS_SKETCH_SEEDED) {
        if (dyn_ds_src_le(s, 4, &nb) < 0)
            return -1;
    } else {
        nb = first;
    }
    if (dyn_ds_src_le(s, 4, &count) < 0 || dyn_ds_src_le(s, 1, &hv) < 0 || dyn_ds_src_le(s, 2, &vf) < 0
        || dyn_ds_src_le(s, 4, &vi) < 0)
        return -1;
    if (first == DYN_DS_SKETCH_SEEDED && dyn_ds_src_le(s, 8, &seed) < 0)
        return -1;
    if (nb == 0 || (nb & (nb - 1)) || nb * DYN_CUCKOO_SLOTS > 2ull * DYN_CUCKOO_MAX_CAPACITY || hv > 1
        || (hv && (!vf || vi >= nb)))
        return -1;
    total = nb * DYN_CUCKOO_SLOTS;
    if (total * 2 > s->left(s->ud) || s->charge(s->ud, total * 2) < 0)
        return -1;
    if (dyn_cuckoo_init_seeded(c, (uint32_t)nb, seed) < 0)
        return -2;
    raw = (uint8_t*)c->t;
    if (s->get(s->ud, raw, (size_t)total * 2) < 0) {
        dyn_cuckoo_free(c);
        return -1;
    }
    for (i = 0; i < total; i++) {
        c->t[i] = (uint16_t)(raw[i * 2] | raw[i * 2 + 1] << 8);
        used += c->t[i] != 0;
    }
    if (used + hv != count) {
        dyn_cuckoo_free(c);
        return -1;
    }
    c->count = (uint32_t)count;
    c->has_victim = (int)hv;
    c->victim_fp = (uint16_t)vf;
    c->victim_i = (uint32_t)vi;
    return 0;
}
