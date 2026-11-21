#include "ds-flat.h"
#include "ds-alloc.h"
#include "../dyn-hash.h"

#include <string.h>

#define DS_FLAT_FORCE static inline __attribute__((always_inline))
#define DS_FLAT_NO_ENTRY UINT32_MAX
#define DS_FLAT_MIN_CAP 8u
#define DS_FLAT_WINDOW 16u
#define DS_FLAT_PREFETCH_GROUPS 2048u
#define DS_FLAT_NAN 0x7FF8000000000000ULL
#define DS_FLAT_NEG_ZERO 0x8000000000000000ULL
#define DS_FLAT_CHUNK 64u
#define DS_FLAT_CUR_FREE 0x80000000u
#define DS_FLAT_REC_VERSION 1u

#define DS_FLAT_SHAPED(m, OP)                                                  \
    switch (((uint32_t)(m)->ksz >> 3) * 3u + ((uint32_t)(m)->vsz >> 2)) { \
    case 0:                                                              \
        OP(4u, 0u);                                                      \
    case 1:                                                              \
        OP(4u, 4u);                                                      \
    case 2:                                                              \
        OP(4u, 8u);                                                      \
    case 3:                                                              \
        OP(8u, 0u);                                                      \
    case 4:                                                              \
        OP(8u, 4u);                                                      \
    default:                                                             \
        OP(8u, 8u);                                                      \
    }

typedef struct {
    uint32_t e;
    uint32_t g;
    uint32_t s;
} ds_flat_at;

static void* ds_flat_default_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    (void)ud;
    (void)old_n;
    if (!new_n) {
        dyn_ds_free(p);
        return NULL;
    }
    return dyn_ds_realloc(p, new_n);
}

static void* ds_flat_alloc(const dyn_flat_t* m, size_t n)
{
    return m->mem.realloc(m->mem.ud, NULL, 0, n);
}

static void ds_flat_release(const dyn_flat_t* m, void* p, size_t n)
{
    if (p)
        (void)m->mem.realloc(m->mem.ud, p, n, 0);
}

DS_FLAT_FORCE uint32_t ds_flat_width(uint8_t kind)
{
    return kind == DYN_FLAT_NONE ? 0u : kind <= DYN_FLAT_I32 ? 4u
                                                             : 8u;
}

DS_FLAT_FORCE uint64_t ds_flat_load(const void* p, uint32_t sz)
{
    if (sz == 4) {
        uint32_t v;
        memcpy(&v, p, 4);
        return v;
    } else {
        uint64_t v;
        memcpy(&v, p, 8);
        return v;
    }
}

DS_FLAT_FORCE void ds_flat_store(void* p, uint64_t v, uint32_t sz)
{
    if (sz == 4) {
        uint32_t w = (uint32_t)v;
        memcpy(p, &w, 4);
    } else if (sz == 8) {
        memcpy(p, &v, 8);
    }
}

DS_FLAT_FORCE uint64_t ds_flat_canon(uint8_t kind, uint64_t k)
{
    if (kind != DYN_FLAT_F64)
        return k;
    if (!(k << 1))
        return 0;
    if ((k << 1) > (0x7FF0000000000000ULL << 1))
        return DS_FLAT_NAN;
    return k;
}

DS_FLAT_FORCE uint64_t ds_flat_key_n(const dyn_flat_t* m, const void* keys, size_t i, uint32_t ksz)
{
    return ds_flat_canon(m->kkind, ds_flat_load((const uint8_t*)keys + i * ksz, ksz));
}

DS_FLAT_FORCE uint64_t ds_flat_key(const dyn_flat_t* m, const void* keys, size_t i)
{
    return ds_flat_key_n(m, keys, i, m->ksz);
}

DS_FLAT_FORCE uint64_t ds_flat_mix_n(uint64_t seed, uint64_t k, uint32_t ksz)
{
    if (ksz == 4) {
        uint32_t w = (uint32_t)k;
        uint8_t b[4];
        memcpy(b, &w, 4);
        return dyn_hash_key64(seed, b, 4);
    } else {
        uint8_t b[8];
        memcpy(b, &k, 8);
        return dyn_hash_key64(seed, b, 8);
    }
}

DS_FLAT_FORCE uint64_t ds_flat_mix(const dyn_flat_t* m, uint64_t k)
{
    return ds_flat_mix_n(m->seed, k, m->ksz);
}

DS_FLAT_FORCE uint32_t ds_flat_esz(const dyn_flat_t* m)
{
    return (uint32_t)m->ksz + m->vsz;
}

DS_FLAT_FORCE uint8_t* ds_flat_entry(const dyn_flat_t* m, uint32_t e)
{
    return m->ent + (size_t)e * ds_flat_esz(m);
}

DS_FLAT_FORCE int ds_flat_is_dead(const dyn_flat_t* m, uint32_t e)
{
    return (int)((m->dead[e >> 6] >> (e & 63u)) & 1u);
}

static size_t ds_flat_dead_off(uint32_t cap, uint32_t esz)
{
    return ((size_t)cap * esz + 7u) & ~(size_t)7u;
}

static size_t ds_flat_block_bytes(uint32_t cap, uint32_t esz)
{
    return cap ? ds_flat_dead_off(cap, esz) + (((size_t)cap + 63u) / 64u) * 8u : 0;
}

DS_FLAT_FORCE uint32_t ds_flat_limit(const dyn_flat_t* m)
{
    return m->limit < DYN_FLAT_MAX ? m->limit : DYN_FLAT_MAX;
}

static uint32_t ds_flat_cap_max(const dyn_flat_t* m, uint32_t esz)
{
    uint64_t want = (uint64_t)ds_flat_limit(m) + ds_flat_limit(m) / 4u + DS_FLAT_MIN_CAP;
    size_t fits = (SIZE_MAX / 2u) / esz;
    return want > fits ? (uint32_t)fits : (uint32_t)want;
}

static uint32_t ds_flat_ix_room(const dyn_flat_t* m)
{
    return m->ix.g ? dyn_fx_room(m->ix.gmask + 1u) : 0;
}

DS_FLAT_FORCE int ds_flat_fits(const dyn_flat_t* m, size_t extra)
{
    return extra <= (size_t)(m->cap - m->used) && (size_t)m->ix.used + extra <= ds_flat_ix_room(m)
        && (size_t)m->ix.used + extra <= ds_flat_limit(m);
}

static size_t ds_flat_ix_bytes(const dyn_flat_t* m)
{
    return m->ix.g ? dyn_fx_raw_bytes(m->ix.gmask + 1u) : 0;
}

DS_FLAT_FORCE ds_flat_at ds_flat_probe(const dyn_flat_t* m, uint64_t k, uint64_t h, uint32_t ksz, uint32_t esz)
{
    ds_flat_at at = { DS_FLAT_NO_ENTRY, 0, 0 };
    uint8_t fp = dyn_fx_fp(h);
    dyn_fx_probe p;
    if (!m->ix.used)
        return at;
    p = dyn_fx_start(&m->ix, h);
    do {
        const dyn_fx_group* g = &m->ix.g[p.g];
        uint64_t hit = dyn_fx_match(g, fp);
        while (hit) {
            uint32_t s = dyn_fx_slot(hit), e = g->idx[s];
            if (__builtin_expect(ds_flat_load(m->ent + (size_t)e * esz, ksz) == k, 1)) {
                at.e = e;
                at.g = p.g;
                at.s = s;
                return at;
            }
            hit &= hit - 1;
        }
    } while (dyn_fx_next(&m->ix, &p, h));
    return at;
}

DS_FLAT_FORCE ds_flat_at ds_flat_find(const dyn_flat_t* m, uint64_t k, uint64_t h)
{
    return ds_flat_probe(m, k, h, m->ksz, ds_flat_esz(m));
}

static void ds_flat_reindex(dyn_flat_t* m)
{
    uint32_t e;
    if (!m->ix.g)
        return;
    dyn_fx_reset(&m->ix);
    for (e = 0; e < m->used; e++)
        if (!ds_flat_is_dead(m, e))
            dyn_fx_insert(&m->ix, ds_flat_mix(m, ds_flat_load(ds_flat_entry(m, e), m->ksz)), e);
}

static uint32_t ds_flat_live_below(const dyn_flat_t* m, uint32_t pos)
{
    uint32_t w, n = pos;
    for (w = 0; w < pos / 64u; w++)
        n -= (uint32_t)__builtin_popcountll(m->dead[w]);
    if (pos & 63u)
        n -= (uint32_t)__builtin_popcountll(m->dead[pos / 64u] & ((1ULL << (pos & 63u)) - 1u));
    return n;
}

static void ds_flat_remap_iters(dyn_flat_t* m)
{
    uint32_t s, n = m->ncur;
    for (s = 0; s < n; s++)
        if (!(m->cur[s] & DS_FLAT_CUR_FREE))
            m->cur[s] = ds_flat_live_below(m, m->cur[s]);
}

static uint32_t ds_flat_pack(const dyn_flat_t* m, uint8_t* to)
{
    uint32_t e, w = 0, esz = ds_flat_esz(m), used = m->used;
    for (e = 0; e < used; e++)
        if (!ds_flat_is_dead(m, e))
            memcpy(to + (size_t)w++ * esz, ds_flat_entry(m, e), esz);
    return w;
}

static void ds_flat_squeeze(dyn_flat_t* m)
{
    uint32_t e, w = 0, esz = ds_flat_esz(m), used = m->used;
    ds_flat_remap_iters(m);
    for (e = 0; e < used; e++) {
        if (ds_flat_is_dead(m, e))
            continue;
        if (w != e)
            memcpy(ds_flat_entry(m, w), ds_flat_entry(m, e), esz);
        w++;
    }
    if (used)
        memset(m->dead, 0, (((size_t)used + 63u) / 64u) * 8u);
    m->used = w;
}

static void ds_flat_move(dyn_flat_t* m, uint8_t* ent, uint32_t cap, int squeeze)
{
    uint32_t esz = ds_flat_esz(m), old = m->cap;
    uint64_t* dead = (uint64_t*)(void*)(ent + ds_flat_dead_off(cap, esz));
    memset(dead, 0, (((size_t)cap + 63u) / 64u) * 8u);
    if (squeeze) {
        ds_flat_remap_iters(m);
        m->used = ds_flat_pack(m, ent);
    } else if (m->used) {
        memcpy(ent, m->ent, (size_t)m->used * esz);
        memcpy(dead, m->dead, (((size_t)m->used + 63u) / 64u) * 8u);
    }
    ds_flat_release(m, m->ent, ds_flat_block_bytes(old, esz));
    m->ent = ent;
    m->dead = dead;
    m->cap = cap;
}

static int ds_flat_room_slow(dyn_flat_t* m, uint32_t extra)
{
    uint32_t live = m->ix.used, dead = m->used - live, esz = ds_flat_esz(m);
    uint32_t cap = m->cap, cap_max = ds_flat_cap_max(m, esz), groups = 0, base;
    int need_ix, squeeze;
    void* raw = NULL;
    uint8_t* ent;
    if ((uint64_t)live + extra > ds_flat_limit(m))
        return -2;
    need_ix = live + extra > ds_flat_ix_room(m);
    squeeze = dead && (need_ix || (extra > cap - m->used && dead >= cap / 8u) || (uint64_t)m->used + extra > cap_max);
    base = squeeze ? live : m->used;
    if (extra > cap - base) {
        uint32_t need = base + extra, grown = cap < DS_FLAT_MIN_CAP ? DS_FLAT_MIN_CAP : cap + cap / 2u;
        cap = grown > need ? grown : need;
        if (cap > cap_max)
            cap = cap_max;
        if (cap < need)
            return -2;
    }
    if (need_ix) {
        groups = dyn_fx_groups_for(live + extra);
        raw = ds_flat_alloc(m, dyn_fx_raw_bytes(groups));
        if (!raw)
            return -1;
    }
    if (cap != m->cap) {
        ent = (uint8_t*)ds_flat_alloc(m, ds_flat_block_bytes(cap, esz));
        if (!ent) {
            if (raw)
                ds_flat_release(m, raw, dyn_fx_raw_bytes(groups));
            return -1;
        }
        ds_flat_move(m, ent, cap, squeeze);
    } else if (squeeze) {
        ds_flat_squeeze(m);
    }
    if (need_ix) {
        ds_flat_release(m, m->ix.raw, ds_flat_ix_bytes(m));
        dyn_fx_attach(&m->ix, raw, groups);
    }
    if (need_ix || squeeze)
        ds_flat_reindex(m);
    return 0;
}

DS_FLAT_FORCE int ds_flat_room(dyn_flat_t* m, size_t extra)
{
    if (ds_flat_fits(m, extra))
        return 0;
    if (extra > ds_flat_limit(m))
        return -2;
    return ds_flat_room_slow(m, (uint32_t)extra);
}

DS_FLAT_FORCE void ds_flat_append_n(dyn_flat_t* m, uint64_t k, uint64_t h, uint64_t v, uint32_t ksz, uint32_t vsz)
{
    uint32_t e = m->used++;
    uint8_t* p = m->ent + (size_t)e * (ksz + vsz);
    ds_flat_store(p, k, ksz);
    ds_flat_store(p + ksz, v, vsz);
    dyn_fx_insert(&m->ix, h, e);
}

static void ds_flat_append(dyn_flat_t* m, uint64_t k, uint64_t h, uint64_t v)
{
    ds_flat_append_n(m, k, h, v, m->ksz, m->vsz);
}

int dyn_flat_init(dyn_flat_t* m, dyn_flat_kind key, dyn_flat_kind val, uint64_t seed, const dyn_ds_mem* mem)
{
    memset(m, 0, sizeof *m);
    if (mem)
        m->mem = *mem;
    else
        m->mem.realloc = ds_flat_default_realloc;
    if (key <= DYN_FLAT_NONE || key > DYN_FLAT_F64 || (unsigned)val > DYN_FLAT_F64)
        return -2;
    m->kkind = (uint8_t)key;
    m->vkind = (uint8_t)val;
    m->ksz = (uint8_t)ds_flat_width((uint8_t)key);
    m->vsz = (uint8_t)ds_flat_width((uint8_t)val);
    m->seed = seed;
    m->limit = DYN_FLAT_MAX;
    return 0;
}

int dyn_flat_iter_open(dyn_flat_t* m, dyn_flat_iter_t* it)
{
    uint32_t slot;
    it->slot = 0;
    it->epoch = m->epoch;
    if (m->curfree) {
        slot = m->curfree - 1u;
        m->curfree = m->cur[slot] & ~DS_FLAT_CUR_FREE;
    } else {
        if (m->ncur == m->curcap) {
            uint32_t cap = m->curcap ? m->curcap * 2u : 4u;
            uint32_t* cur;
            if (m->curcap >= DYN_FLAT_MAX)
                return -2;
            cur = (uint32_t*)ds_flat_alloc(m, (size_t)cap * sizeof *cur);
            if (!cur)
                return -1;
            if (m->ncur)
                memcpy(cur, m->cur, (size_t)m->ncur * sizeof *cur);
            ds_flat_release(m, m->cur, (size_t)m->curcap * sizeof *cur);
            m->cur = cur;
            m->curcap = cap;
        }
        slot = m->ncur++;
    }
    m->cur[slot] = 0;
    it->slot = slot + 1u;
    return 0;
}

static int ds_flat_iter_live(const dyn_flat_t* m, const dyn_flat_iter_t* it)
{
    return it->slot && it->epoch == m->epoch && it->slot <= m->ncur && !(m->cur[it->slot - 1u] & DS_FLAT_CUR_FREE);
}

void dyn_flat_iter_close(dyn_flat_t* m, dyn_flat_iter_t* it)
{
    if (ds_flat_iter_live(m, it)) {
        m->cur[it->slot - 1u] = DS_FLAT_CUR_FREE | m->curfree;
        m->curfree = it->slot;
    }
    it->slot = 0;
}

void dyn_flat_clear(dyn_flat_t* m)
{
    ds_flat_release(m, m->cur, (size_t)m->curcap * sizeof *m->cur);
    m->cur = NULL;
    m->ncur = 0;
    m->curcap = 0;
    m->curfree = 0;
    m->epoch++;
    ds_flat_release(m, m->ent, ds_flat_block_bytes(m->cap, ds_flat_esz(m)));
    ds_flat_release(m, m->ix.raw, ds_flat_ix_bytes(m));
    m->ent = NULL;
    m->dead = NULL;
    memset(&m->ix, 0, sizeof m->ix);
    m->used = 0;
    m->cap = 0;
}

void dyn_flat_free(dyn_flat_t* m)
{
    dyn_flat_clear(m);
}

int dyn_flat_reserve(dyn_flat_t* m, size_t n)
{
    if (n > ds_flat_limit(m))
        return -2;
    return n > m->ix.used ? ds_flat_room(m, n - m->ix.used) : 0;
}

uint64_t dyn_flat_hash(const dyn_flat_t* m, const void* key)
{
    return ds_flat_mix(m, ds_flat_key(m, key, 0));
}

DS_FLAT_FORCE int ds_flat_put_n(dyn_flat_t* m, const void* key, const void* val, uint32_t ksz, uint32_t vsz)
{
    uint64_t k = ds_flat_key_n(m, key, 0, ksz), h = ds_flat_mix_n(m->seed, k, ksz);
    uint64_t v = val && vsz ? ds_flat_load(val, vsz) : 0;
    ds_flat_at at = ds_flat_probe(m, k, h, ksz, ksz + vsz);
    int r;
    if (at.e != DS_FLAT_NO_ENTRY) {
        ds_flat_store(m->ent + (size_t)at.e * (ksz + vsz) + ksz, v, vsz);
        return 0;
    }
    r = ds_flat_room(m, 1);
    if (r < 0)
        return r;
    ds_flat_append_n(m, k, h, v, ksz, vsz);
    return 1;
}

int dyn_flat_put(dyn_flat_t* m, const void* key, const void* val)
{
#define DS_FLAT_PUT(K, V) return ds_flat_put_n(m, key, val, K, V)
    DS_FLAT_SHAPED(m, DS_FLAT_PUT)
#undef DS_FLAT_PUT
}

DS_FLAT_FORCE int ds_flat_get_n(const dyn_flat_t* m, const void* key, void* val, uint32_t ksz, uint32_t vsz)
{
    uint64_t k = ds_flat_key_n(m, key, 0, ksz);
    ds_flat_at at = ds_flat_probe(m, k, ds_flat_mix_n(m->seed, k, ksz), ksz, ksz + vsz);
    if (at.e == DS_FLAT_NO_ENTRY)
        return 0;
    if (val && vsz)
        memcpy(val, m->ent + (size_t)at.e * (ksz + vsz) + ksz, vsz);
    return 1;
}

int dyn_flat_get(const dyn_flat_t* m, const void* key, void* val)
{
#define DS_FLAT_GET(K, V) return ds_flat_get_n(m, key, val, K, V)
    DS_FLAT_SHAPED(m, DS_FLAT_GET)
#undef DS_FLAT_GET
}

int dyn_flat_has(const dyn_flat_t* m, const void* key)
{
    return dyn_flat_get(m, key, NULL);
}

static void ds_flat_kill(dyn_flat_t* m, ds_flat_at at)
{
    dyn_fx_erase(&m->ix, at.g, at.s);
    m->dead[at.e >> 6] |= 1ULL << (at.e & 63u);
}

static void ds_flat_maybe_compact(dyn_flat_t* m)
{
    uint32_t dead = m->used - m->ix.used;
    if (m->used >= 16u && (uint64_t)dead * 4u > m->used && dead >= m->cap / 8u) {
        ds_flat_squeeze(m);
        ds_flat_reindex(m);
    }
}

DS_FLAT_FORCE int ds_flat_remove_n(dyn_flat_t* m, const void* keys, size_t i, uint32_t ksz, uint32_t vsz)
{
    uint64_t k = ds_flat_key_n(m, keys, i, ksz);
    ds_flat_at at = ds_flat_probe(m, k, ds_flat_mix_n(m->seed, k, ksz), ksz, ksz + vsz);
    if (at.e == DS_FLAT_NO_ENTRY)
        return 0;
    ds_flat_kill(m, at);
    return 1;
}

static int ds_flat_remove(dyn_flat_t* m, const void* keys, size_t i)
{
#define DS_FLAT_REMOVE(K, V) return ds_flat_remove_n(m, keys, i, K, V)
    DS_FLAT_SHAPED(m, DS_FLAT_REMOVE)
#undef DS_FLAT_REMOVE
}

int dyn_flat_del(dyn_flat_t* m, const void* key)
{
    if (!ds_flat_remove(m, key, 0))
        return 0;
    ds_flat_maybe_compact(m);
    return 1;
}

size_t dyn_flat_del_many(dyn_flat_t* m, const void* keys, size_t n)
{
    size_t i, gone = 0;
    for (i = 0; i < n; i++)
        gone += (size_t)ds_flat_remove(m, keys, i);
    if (gone)
        ds_flat_maybe_compact(m);
    return gone;
}

static int ds_flat_add(uint8_t kind, uint64_t a, uint64_t d, uint64_t* out)
{
    switch (kind) {
    case DYN_FLAT_U32: {
        uint32_t r;
        if (__builtin_add_overflow((uint32_t)a, (uint32_t)d, &r))
            return -2;
        *out = r;
        return 0;
    }
    case DYN_FLAT_I32: {
        int32_t r;
        if (__builtin_add_overflow((int32_t)(uint32_t)a, (int32_t)(uint32_t)d, &r))
            return -2;
        *out = (uint32_t)r;
        return 0;
    }
    case DYN_FLAT_U64: {
        uint64_t r;
        if (__builtin_add_overflow(a, d, &r))
            return -2;
        *out = r;
        return 0;
    }
    case DYN_FLAT_I64: {
        int64_t r;
        if (__builtin_add_overflow((int64_t)a, (int64_t)d, &r))
            return -2;
        *out = (uint64_t)r;
        return 0;
    }
    default: {
        double x, y;
        memcpy(&x, &a, 8);
        memcpy(&y, &d, 8);
        x += y;
        memcpy(out, &x, 8);
        return 0;
    }
    }
}

DS_FLAT_FORCE uint64_t ds_flat_quiet(uint8_t kind, uint64_t v)
{
    return kind == DYN_FLAT_F64 && (v << 1) > (0x7FF0000000000000ULL << 1) ? DS_FLAT_NAN : v;
}

static uint64_t ds_flat_one(uint8_t kind)
{
    uint64_t v = 1;
    if (kind == DYN_FLAT_F64) {
        double d = 1.0;
        memcpy(&v, &d, 8);
    }
    return v;
}

DS_FLAT_FORCE int ds_flat_bump_n(dyn_flat_t* m, uint64_t k, uint64_t h, uint64_t d, uint64_t* out, uint32_t ksz,
    uint32_t vsz)
{
    ds_flat_at at = ds_flat_probe(m, k, h, ksz, ksz + vsz);
    uint64_t v = d;
    int r;
    if (at.e != DS_FLAT_NO_ENTRY) {
        uint8_t* p = m->ent + (size_t)at.e * (ksz + vsz) + ksz;
        r = ds_flat_add(m->vkind, ds_flat_load(p, vsz), d, &v);
        if (r < 0)
            return r;
        v = ds_flat_quiet(m->vkind, v);
        ds_flat_store(p, v, vsz);
        *out = v;
        return 0;
    }
    r = ds_flat_room(m, 1);
    if (r < 0)
        return r;
    v = ds_flat_quiet(m->vkind, v);
    ds_flat_append_n(m, k, h, v, ksz, vsz);
    *out = v;
    return 1;
}

DS_FLAT_FORCE int ds_flat_incr_n(dyn_flat_t* m, const void* key, const void* delta, void* out, uint32_t ksz, uint32_t vsz)
{
    uint64_t k = ds_flat_key_n(m, key, 0, ksz);
    uint64_t d = delta ? ds_flat_load(delta, vsz) : ds_flat_one(m->vkind), v = 0;
    int r = ds_flat_bump_n(m, k, ds_flat_mix_n(m->seed, k, ksz), d, &v, ksz, vsz);
    if (r >= 0 && out)
        ds_flat_store(out, v, vsz);
    return r;
}

int dyn_flat_incr(dyn_flat_t* m, const void* key, const void* delta, void* out)
{
    if (!m->vsz)
        return -4;
#define DS_FLAT_INCR(K, V) return ds_flat_incr_n(m, key, delta, out, K, V)
    DS_FLAT_SHAPED(m, DS_FLAT_INCR)
#undef DS_FLAT_INCR
}

static void ds_flat_truncate(dyn_flat_t* m, size_t count)
{
    if (!count)
        return;
    m->used -= (uint32_t)count;
    ds_flat_reindex(m);
}

DS_FLAT_FORCE uint32_t ds_flat_stage(const dyn_flat_t* m, const void* keys, size_t base, size_t n,
    uint64_t* k, uint64_t* h, uint32_t ksz, uint32_t esz)
{
    uint32_t j, c = n - base < DS_FLAT_WINDOW ? (uint32_t)(n - base) : DS_FLAT_WINDOW;
    int far = m->ix.g && m->ix.gmask >= DS_FLAT_PREFETCH_GROUPS;
    for (j = 0; j < c; j++) {
        k[j] = ds_flat_key_n(m, keys, base + j, ksz);
        h[j] = ds_flat_mix_n(m->seed, k[j], ksz);
        if (far)
            __builtin_prefetch(&m->ix.g[(uint32_t)(h[j] >> 32) & m->ix.gmask]);
    }
    if (far)
        for (j = 0; j < c; j++) {
            const dyn_fx_group* g = &m->ix.g[(uint32_t)(h[j] >> 32) & m->ix.gmask];
            uint64_t hit = dyn_fx_match(g, dyn_fx_fp(h[j]));
            if (hit)
                __builtin_prefetch(m->ent + (size_t)g->idx[dyn_fx_slot(hit)] * esz);
        }
    return c;
}

static int ds_flat_ensure(dyn_flat_t* m, const void* keys, const void* vals, size_t n, uint64_t blank,
    size_t* fresh)
{
    size_t base;
    *fresh = 0;
    if (ds_flat_fits(m, n))
        return 0;
    for (base = 0; base < n; base += DS_FLAT_WINDOW) {
        uint64_t k[DS_FLAT_WINDOW], h[DS_FLAT_WINDOW];
        uint32_t j, c = ds_flat_stage(m, keys, base, n, k, h, m->ksz, ds_flat_esz(m));
        for (j = 0; j < c; j++) {
            int r;
            if (ds_flat_find(m, k[j], h[j]).e != DS_FLAT_NO_ENTRY)
                continue;
            r = ds_flat_room(m, 1);
            if (r < 0) {
                ds_flat_truncate(m, *fresh);
                return r;
            }
            ds_flat_append(m, k[j], h[j],
                vals ? ds_flat_load((const uint8_t*)vals + (base + j) * m->vsz, m->vsz) : blank);
            ++*fresh;
        }
    }
    return 0;
}

DS_FLAT_FORCE size_t ds_flat_apply_put(dyn_flat_t* m, const void* keys, const void* vals, size_t n, uint32_t ksz,
    uint32_t vsz)
{
    size_t base, fresh = 0;
    for (base = 0; base < n; base += DS_FLAT_WINDOW) {
        uint64_t k[DS_FLAT_WINDOW], h[DS_FLAT_WINDOW];
        uint32_t j, c = ds_flat_stage(m, keys, base, n, k, h, ksz, ksz + vsz);
        for (j = 0; j < c; j++) {
            uint64_t v = vals && vsz ? ds_flat_load((const uint8_t*)vals + (base + j) * vsz, vsz) : 0;
            ds_flat_at at = ds_flat_probe(m, k[j], h[j], ksz, ksz + vsz);
            if (at.e != DS_FLAT_NO_ENTRY) {
                ds_flat_store(m->ent + (size_t)at.e * (ksz + vsz) + ksz, v, vsz);
            } else {
                ds_flat_append_n(m, k[j], h[j], v, ksz, vsz);
                fresh++;
            }
        }
    }
    return fresh;
}

static size_t ds_flat_apply_put_any(dyn_flat_t* m, const void* keys, const void* vals, size_t n)
{
#define DS_FLAT_APPLY(K, V) return ds_flat_apply_put(m, keys, vals, n, K, V)
    DS_FLAT_SHAPED(m, DS_FLAT_APPLY)
#undef DS_FLAT_APPLY
}

int dyn_flat_put_many(dyn_flat_t* m, const void* keys, const void* vals, size_t n, size_t* added)
{
    size_t fresh;
    int r;
    if (added)
        *added = 0;
    r = ds_flat_ensure(m, keys, m->vsz ? vals : NULL, n, 0, &fresh);
    if (r < 0)
        return r;
    if (fresh != n)
        fresh += ds_flat_apply_put_any(m, keys, vals, n);
    if (added)
        *added = fresh;
    return 0;
}

static void ds_flat_unbump(dyn_flat_t* m, const void* keys, const void* deltas, size_t done, uint32_t used0)
{
    size_t i = done;
    while (i--) {
        uint64_t k = ds_flat_key(m, keys, i);
        uint64_t d = deltas ? ds_flat_load((const uint8_t*)deltas + i * m->vsz, m->vsz) : ds_flat_one(m->vkind);
        ds_flat_at at = ds_flat_find(m, k, ds_flat_mix(m, k));
        if (at.e < used0) {
            uint8_t* p = ds_flat_entry(m, at.e) + m->ksz;
            ds_flat_store(p, ds_flat_load(p, m->vsz) - d, m->vsz);
        }
    }
    ds_flat_truncate(m, m->used - used0);
}

DS_FLAT_FORCE int ds_flat_apply_incr(dyn_flat_t* m, const void* keys, const void* deltas, size_t n, size_t* fresh,
    uint32_t ksz, uint32_t vsz)
{
    size_t base;
    for (base = 0; base < n; base += DS_FLAT_WINDOW) {
        uint64_t k[DS_FLAT_WINDOW], h[DS_FLAT_WINDOW];
        uint32_t j, c = ds_flat_stage(m, keys, base, n, k, h, ksz, ksz + vsz);
        for (j = 0; j < c; j++) {
            uint64_t d = deltas ? ds_flat_load((const uint8_t*)deltas + (base + j) * vsz, vsz) : ds_flat_one(m->vkind);
            uint64_t v;
            int r = ds_flat_bump_n(m, k[j], h[j], d, &v, ksz, vsz);
            if (r < 0) {
                ds_flat_unbump(m, keys, deltas, base + j, m->used - (uint32_t)*fresh);
                return r;
            }
            *fresh += (size_t)r;
        }
    }
    return 0;
}

static int ds_flat_apply_incr_any(dyn_flat_t* m, const void* keys, const void* deltas, size_t n, size_t* fresh)
{
#define DS_FLAT_APPLY(K, V) return ds_flat_apply_incr(m, keys, deltas, n, fresh, K, V)
    DS_FLAT_SHAPED(m, DS_FLAT_APPLY)
#undef DS_FLAT_APPLY
}

int dyn_flat_incr_many(dyn_flat_t* m, const void* keys, const void* deltas, size_t n, size_t* added)
{
    size_t fresh = 0;
    int r;
    if (added)
        *added = 0;
    if (!m->vsz)
        return -4;
    if (m->vkind == DYN_FLAT_F64) {
        r = ds_flat_ensure(m, keys, NULL, n, DS_FLAT_NEG_ZERO, &fresh);
        if (r < 0)
            return r;
    }
    r = ds_flat_apply_incr_any(m, keys, deltas, n, &fresh);
    if (r < 0)
        return r;
    if (added)
        *added = fresh;
    return 0;
}

DS_FLAT_FORCE size_t ds_flat_get_many_n(const dyn_flat_t* m, const void* keys, size_t n, void* vals, uint8_t* found,
    uint32_t ksz, uint32_t vsz)
{
    size_t base, hits = 0;
    for (base = 0; base < n; base += DS_FLAT_WINDOW) {
        uint64_t k[DS_FLAT_WINDOW], h[DS_FLAT_WINDOW];
        uint32_t j, c = ds_flat_stage(m, keys, base, n, k, h, ksz, ksz + vsz);
        for (j = 0; j < c; j++) {
            ds_flat_at at = ds_flat_probe(m, k[j], h[j], ksz, ksz + vsz);
            int got = at.e != DS_FLAT_NO_ENTRY;
            if (vals && vsz) {
                uint64_t v = got ? ds_flat_load(m->ent + (size_t)at.e * (ksz + vsz) + ksz, vsz) : 0;
                ds_flat_store((uint8_t*)vals + (base + j) * vsz, v, vsz);
            }
            if (found)
                found[base + j] = (uint8_t)got;
            hits += (size_t)got;
        }
    }
    return hits;
}

size_t dyn_flat_get_many(const dyn_flat_t* m, const void* keys, size_t n, void* vals, uint8_t* found)
{
#define DS_FLAT_GETM(K, V) return ds_flat_get_many_n(m, keys, n, vals, found, K, V)
    DS_FLAT_SHAPED(m, DS_FLAT_GETM)
#undef DS_FLAT_GETM
}

size_t dyn_flat_has_many(const dyn_flat_t* m, const void* keys, size_t n, uint8_t* found)
{
    return dyn_flat_get_many(m, keys, n, NULL, found);
}

int dyn_flat_next(const dyn_flat_t* m, uint32_t* pos, void* key, void* val)
{
    while (*pos < m->used) {
        uint32_t e = (*pos)++;
        if (ds_flat_is_dead(m, e))
            continue;
        if (key)
            memcpy(key, ds_flat_entry(m, e), m->ksz);
        if (val && m->vsz)
            memcpy(val, ds_flat_entry(m, e) + m->ksz, m->vsz);
        return 1;
    }
    return 0;
}

int dyn_flat_iter_next(dyn_flat_t* m, dyn_flat_iter_t* it, void* key, void* val)
{
    if (ds_flat_iter_live(m, it) && dyn_flat_next(m, &m->cur[it->slot - 1u], key, val))
        return 1;
    dyn_flat_iter_close(m, it);
    return 0;
}

size_t dyn_flat_copy(const dyn_flat_t* m, void* keys, void* vals, size_t max)
{
    uint32_t pos = 0;
    size_t n = 0;
    while (n < max
        && dyn_flat_next(m, &pos, keys ? (uint8_t*)keys + n * m->ksz : NULL,
            vals && m->vsz ? (uint8_t*)vals + n * m->vsz : NULL))
        n++;
    return n;
}

static int ds_flat_packed(const dyn_flat_t* m, uint8_t** ent, void** raw, uint32_t* cap, uint32_t* groups)
{
    uint32_t live = m->ix.used, esz = ds_flat_esz(m);
    uint32_t c = live < DS_FLAT_MIN_CAP ? DS_FLAT_MIN_CAP : live, g = dyn_fx_groups_for(live);
    uint8_t* e = (uint8_t*)ds_flat_alloc(m, ds_flat_block_bytes(c, esz));
    void* r;
    if (!e)
        return -1;
    r = ds_flat_alloc(m, dyn_fx_raw_bytes(g));
    if (!r) {
        ds_flat_release(m, e, ds_flat_block_bytes(c, esz));
        return -1;
    }
    (void)ds_flat_pack(m, e);
    memset(e + ds_flat_dead_off(c, esz), 0, (((size_t)c + 63u) / 64u) * 8u);
    *ent = e;
    *raw = r;
    *cap = c;
    *groups = g;
    return 0;
}

static void ds_flat_adopt(dyn_flat_t* m, uint8_t* ent, void* raw, uint32_t cap, uint32_t groups, uint32_t live)
{
    m->ent = ent;
    m->cap = cap;
    m->dead = (uint64_t*)(void*)(ent + ds_flat_dead_off(cap, ds_flat_esz(m)));
    m->used = live;
    dyn_fx_attach(&m->ix, raw, groups);
    ds_flat_reindex(m);
}

int dyn_flat_clone(dyn_flat_t* dst, const dyn_flat_t* src)
{
    uint8_t* ent;
    void* raw;
    uint32_t cap, groups;
    *dst = *src;
    dst->cur = NULL;
    dst->ncur = 0;
    dst->curcap = 0;
    dst->curfree = 0;
    dst->ent = NULL;
    dst->dead = NULL;
    dst->used = 0;
    dst->cap = 0;
    memset(&dst->ix, 0, sizeof dst->ix);
    if (!src->ix.used)
        return 0;
    if (ds_flat_packed(src, &ent, &raw, &cap, &groups) < 0)
        return -1;
    ds_flat_adopt(dst, ent, raw, cap, groups, src->ix.used);
    return 0;
}

int dyn_flat_shrink(dyn_flat_t* m)
{
    uint8_t* ent;
    void* raw;
    uint32_t cap, groups, live = m->ix.used;
    if (!m->ent)
        return 0;
    if (!live) {
        ds_flat_remap_iters(m);
        ds_flat_release(m, m->ent, ds_flat_block_bytes(m->cap, ds_flat_esz(m)));
        ds_flat_release(m, m->ix.raw, ds_flat_ix_bytes(m));
        m->ent = NULL;
        m->dead = NULL;
        memset(&m->ix, 0, sizeof m->ix);
        m->used = 0;
        m->cap = 0;
        return 0;
    }
    if (ds_flat_packed(m, &ent, &raw, &cap, &groups) < 0)
        return -1;
    ds_flat_remap_iters(m);
    ds_flat_release(m, m->ent, ds_flat_block_bytes(m->cap, ds_flat_esz(m)));
    ds_flat_release(m, m->ix.raw, ds_flat_ix_bytes(m));
    ds_flat_adopt(m, ent, raw, cap, groups, live);
    return 0;
}

size_t dyn_flat_bytes(const dyn_flat_t* m)
{
    return ds_flat_block_bytes(m->cap, ds_flat_esz(m)) + ds_flat_ix_bytes(m) + (size_t)m->curcap * sizeof *m->cur;
}

static int ds_flat_same_value(uint8_t kind, uint64_t a, uint64_t b)
{
    double x, y;
    if (kind != DYN_FLAT_F64)
        return a == b;
    memcpy(&x, &a, 8);
    memcpy(&y, &b, 8);
    return x == y || (x != x && y != y);
}

int dyn_flat_equal(const dyn_flat_t* a, const dyn_flat_t* b)
{
    uint32_t e, used = a->used;
    if (a->kkind != b->kkind || a->vkind != b->vkind || a->ix.used != b->ix.used)
        return 0;
    for (e = 0; e < used; e++) {
        const uint8_t* p;
        uint64_t k;
        ds_flat_at at;
        if (ds_flat_is_dead(a, e))
            continue;
        p = ds_flat_entry(a, e);
        k = ds_flat_load(p, a->ksz);
        at = ds_flat_find(b, k, ds_flat_mix(b, k));
        if (at.e == DS_FLAT_NO_ENTRY)
            return 0;
        if (a->vsz
            && !ds_flat_same_value(a->vkind, ds_flat_load(p + a->ksz, a->vsz),
                ds_flat_load(ds_flat_entry(b, at.e) + b->ksz, b->vsz)))
            return 0;
    }
    return 1;
}

DS_FLAT_FORCE void ds_flat_put_le(dyn_ds_wbuf* w, const dyn_flat_t* m, const uint8_t* p)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    dyn_ds_wbuf_put(w, ds_flat_load(p, m->ksz), m->ksz);
    if (m->vsz)
        dyn_ds_wbuf_put(w, ds_flat_load(p + m->ksz, m->vsz), m->vsz);
#else
    uint32_t esz = ds_flat_esz(m);
    if (__builtin_expect(w->n + esz <= sizeof w->b, 1)) {
        memcpy(w->b + w->n, p, esz);
        w->n += esz;
    } else {
        dyn_ds_wbuf_bytes(w, p, esz);
    }
#endif
}

int dyn_flat_encode(const dyn_flat_t* m, const dyn_ds_sink* s)
{
    dyn_ds_wbuf w;
    uint32_t e, used = m->used;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, DS_FLAT_REC_VERSION, 1);
    dyn_ds_wbuf_put(&w, m->kkind, 1);
    dyn_ds_wbuf_put(&w, m->vkind, 1);
    dyn_ds_wbuf_put(&w, 0, 1);
    dyn_ds_wbuf_put(&w, m->ix.used, 4);
    for (e = 0; e < used; e++) {
        if (!ds_flat_is_dead(m, e))
            ds_flat_put_le(&w, m, ds_flat_entry(m, e));
    }
    return dyn_ds_wbuf_end(&w);
}

static uint64_t ds_flat_le(const uint8_t* p, uint32_t sz)
{
    uint64_t v = 0;
    uint32_t i;
    for (i = 0; i < sz; i++)
        v |= (uint64_t)p[i] << (8u * i);
    return v;
}

static int ds_flat_read_body(dyn_flat_t* m, const dyn_ds_source* s, uint32_t count)
{
    uint8_t buf[DS_FLAT_CHUNK * 16u];
    uint32_t esz = ds_flat_esz(m), done = 0;
    while (done < count) {
        uint32_t i, c = count - done < DS_FLAT_CHUNK ? count - done : DS_FLAT_CHUNK;
        if (s->get(s->ud, buf, (size_t)c * esz) < 0)
            return -3;
        for (i = 0; i < c; i++) {
            const uint8_t* p = buf + (size_t)i * esz;
            uint64_t k = ds_flat_le(p, m->ksz), h;
            if (ds_flat_canon(m->kkind, k) != k)
                return -3;
            h = ds_flat_mix(m, k);
            if (ds_flat_find(m, k, h).e != DS_FLAT_NO_ENTRY)
                return -3;
            ds_flat_append(m, k, h, ds_flat_le(p + m->ksz, m->vsz));
        }
        done += c;
    }
    return 0;
}

int dyn_flat_decode(dyn_flat_t* m, const dyn_ds_source* s, uint64_t seed, const dyn_ds_mem* mem)
{
    uint64_t ver, kk, vk, rsv, count, need;
    uint32_t esz;
    int r;
    (void)dyn_flat_init(m, DYN_FLAT_U32, DYN_FLAT_NONE, seed, mem);
    if (dyn_ds_src_le(s, 1, &ver) < 0 || dyn_ds_src_le(s, 1, &kk) < 0 || dyn_ds_src_le(s, 1, &vk) < 0
        || dyn_ds_src_le(s, 1, &rsv) < 0 || dyn_ds_src_le(s, 4, &count) < 0)
        return -3;
    if (ver != DS_FLAT_REC_VERSION || rsv || kk < DYN_FLAT_U32 || kk > DYN_FLAT_F64 || vk > DYN_FLAT_F64)
        return -3;
    (void)dyn_flat_init(m, (dyn_flat_kind)kk, (dyn_flat_kind)vk, seed, mem);
    esz = ds_flat_esz(m);
    if (count > DYN_FLAT_MAX)
        return -2;
    if (count > s->left(s->ud) / esz)
        return -3;
    if (!count)
        return 0;
    need = ds_flat_block_bytes(count < DS_FLAT_MIN_CAP ? DS_FLAT_MIN_CAP : (uint32_t)count, esz)
        + dyn_fx_raw_bytes(dyn_fx_groups_for((uint32_t)count));
    if (s->charge(s->ud, need) < 0)
        return -2;
    r = dyn_flat_reserve(m, (size_t)count);
    if (!r)
        r = ds_flat_read_body(m, s, (uint32_t)count);
    if (r < 0)
        dyn_flat_clear(m);
    return r;
}

static int ds_flat_check_index(const dyn_flat_t* m)
{
    uint32_t g, s, seen = 0;
    if (!m->ix.g)
        return m->ix.used || m->used ? -3 : 0;
    if (((m->ix.gmask + 1u) & m->ix.gmask) || ((uintptr_t)m->ix.g & (DYN_FX_ALIGN - 1u))
        || m->ix.used > dyn_fx_room(m->ix.gmask + 1u))
        return -3;
    for (g = 0; g <= m->ix.gmask; g++) {
        const dyn_fx_group* gr = &m->ix.g[g];
        if (gr->ctrl[12] || gr->ctrl[13] || gr->ctrl[14])
            return -3;
        for (s = 0; s < DYN_FX_SLOTS; s++) {
            uint32_t e = gr->idx[s];
            if (!gr->ctrl[s])
                continue;
            if (e >= m->used || ds_flat_is_dead(m, e))
                return -3;
            if (gr->ctrl[s] != dyn_fx_fp(ds_flat_mix(m, ds_flat_load(ds_flat_entry(m, e), m->ksz))))
                return -3;
            seen++;
        }
    }
    return seen == m->ix.used ? 0 : -3;
}

int dyn_flat_check(const dyn_flat_t* m)
{
    uint32_t e, dead = 0, cap = m->cap, s, open_free = 0, chain = 0;
    if (m->used > m->cap || m->ix.used > m->used || (!m->ent) != (!m->cap) || m->cap > DYN_FLAT_MAX + DYN_FLAT_MAX / 4u + DS_FLAT_MIN_CAP)
        return -3;
    if (ds_flat_check_index(m) < 0)
        return -3;
    for (e = 0; e < cap; e++) {
        if (!ds_flat_is_dead(m, e)) {
            if (e < m->used) {
                uint64_t k = ds_flat_load(ds_flat_entry(m, e), m->ksz);
                if (ds_flat_canon(m->kkind, k) != k || ds_flat_find(m, k, ds_flat_mix(m, k)).e != e)
                    return -3;
            }
            continue;
        }
        if (e >= m->used)
            return -3;
        dead++;
    }
    if (dead != m->used - m->ix.used)
        return -3;
    if (m->ncur > m->curcap || (!m->cur) != (!m->curcap))
        return -3;
    for (s = 0; s < m->ncur; s++) {
        if (m->cur[s] & DS_FLAT_CUR_FREE)
            open_free++;
        else if (m->cur[s] > m->used)
            return -3;
    }
    for (s = m->curfree; s && chain <= m->ncur; s = m->cur[s - 1u] & ~DS_FLAT_CUR_FREE, chain++)
        if (s > m->ncur || !(m->cur[s - 1u] & DS_FLAT_CUR_FREE))
            return -3;
    return chain == open_free ? 0 : -3;
}
