#include "mds-roaring.h"

#include <stdlib.h>

// Routing header inside idx.mds followed by sorted mds_roar_dir_t[dir_cap]
typedef struct {
    uint32_t magic;
    uint32_t num_containers;
    uint32_t dir_cap;
    uint32_t flags;
} mds_roar_rt_hdr_t;

_Static_assert(sizeof(mds_roar_rt_hdr_t) == 16u, "mds_roar_rt_hdr_t must be 16 bytes");

typedef struct {
    uint16_t start;
    uint16_t len_m1;
} mds_roar_run_t;

_Static_assert(sizeof(mds_roar_run_t) == 4u, "mds_roar_run_t must be 4 bytes");

static inline uint32_t mds_popcnt64(uint64_t x)
{
    return (uint32_t)__builtin_popcountll(x);
}

static inline uint32_t mds_ctz64(uint64_t x)
{
    return (uint32_t)__builtin_ctzll(x);
}

static inline uint32_t mds_clz64(uint64_t x)
{
    return (uint32_t)__builtin_clzll(x);
}

static inline uint32_t mds_roar_cls_bytes(uint8_t cls)
{
    return 64u << (uint32_t)cls;
}

static inline uint8_t mds_roar_bytes_cls(uint32_t need)
{
    uint8_t c = 0u;
    while (c + 1u < MDS_ROAR_NUM_CLASSES && (64u << c) < need)
        c++;
    return c;
}

static inline int mds_roar_is_ext(uint8_t kind)
{
    return kind >= MDS_ROAR_KIND_EXT_ARR;
}

static inline mds_roar_smeta_t* mds_roar_sm(roar_store_t* st)
{
    return (mds_roar_smeta_t*)roar_store_smeta(st);
}

static inline const mds_roar_smeta_t* mds_roar_sm_const(const roar_store_t* st)
{
    return (const mds_roar_smeta_t*)roar_store_smeta_const(st);
}

static inline mds_roar_rt_hdr_t* mds_roar_rth(roar_store_t* st)
{
    return (mds_roar_rt_hdr_t*)roar_store_routing_ptr(st, NULL);
}

static inline mds_roar_dir_t* mds_roar_dir(roar_store_t* st)
{
    return (mds_roar_dir_t*)(void*)((uint8_t*)roar_store_routing_ptr(st, NULL) + sizeof(mds_roar_rt_hdr_t));
}

static inline const mds_roar_dir_t* mds_roar_dir_const(const roar_store_t* st)
{
    return (const mds_roar_dir_t*)(const void*)((const uint8_t*)roar_store_routing_ptr_const(st, NULL)
        + sizeof(mds_roar_rt_hdr_t));
}

static inline int mds_roar_dpart_valid(const roar_store_t* st, uint32_t pid, const void* pbase)
{
    const roar_dpart_hdr_t* dh = (const roar_dpart_hdr_t*)pbase;
    uint32_t psize = roar_store_part_size(st);
    return dh->magic == ROAR_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)ROAR_KIND_ROARING
        && dh->used_bytes >= MDS_ROAR_DPART_HDR_OFF && dh->used_bytes <= psize;
}

static inline int mds_roar_dir_valid(const roar_store_t* st, const mds_roar_dir_t* d)
{
    if (d->card == 0u || d->card > 65536u)
        return 0;
    uint32_t psize = roar_store_part_size(st);
    switch (d->kind) {
    case MDS_ROAR_KIND_INLINE_ARR:
        return d->card <= MDS_ROAR_INLINE_ARR_MAX;
    case MDS_ROAR_KIND_INLINE_RUN:
        return d->cls >= 1u && d->cls <= MDS_ROAR_INLINE_RUN_MAX;
    case MDS_ROAR_KIND_EXT_ARR: {
        if (d->cls >= MDS_ROAR_NUM_CLASSES || d->card > MDS_ROAR_ARRAY_MAX)
            return 0;
        uint32_t sb = mds_roar_cls_bytes(d->cls);
        return d->card * 2u <= sb && d->u.ext.byte_off >= MDS_ROAR_DPART_HDR_OFF
            && (d->u.ext.byte_off & 15u) == 0u && d->u.ext.byte_off + sb <= psize;
    }
    case MDS_ROAR_KIND_EXT_RUN: {
        if (d->cls >= MDS_ROAR_NUM_CLASSES || d->u.ext.nruns == 0u || d->u.ext.nruns > MDS_ROAR_RUN_MAX)
            return 0;
        uint32_t sb = mds_roar_cls_bytes(d->cls);
        return d->u.ext.nruns * 4u <= sb && d->u.ext.byte_off >= MDS_ROAR_DPART_HDR_OFF
            && (d->u.ext.byte_off & 15u) == 0u && d->u.ext.byte_off + sb <= psize;
    }
    case MDS_ROAR_KIND_EXT_BITMAP:
        return d->cls == (MDS_ROAR_NUM_CLASSES - 1u) && d->u.ext.byte_off >= MDS_ROAR_DPART_HDR_OFF
            && (d->u.ext.byte_off & 15u) == 0u && d->u.ext.byte_off + MDS_ROAR_BITMAP_BYTES <= psize;
    default:
        return 0;
    }
}

static int mds_roar_find_hi(const mds_roar_dir_t* dir, uint32_t n, uint16_t hi, uint32_t* out_idx)
{
    uint32_t lo = 0u, up = n;
    while (lo < up) {
        uint32_t mid = lo + ((up - lo) >> 1);
        if (dir[mid].hi < hi)
            lo = mid + 1u;
        else
            up = mid;
    }
    *out_idx = lo;
    return (lo < n && dir[lo].hi == hi) ? 1 : 0;
}

static uint32_t mds_roar_arr_lb(const uint16_t* arr, uint32_t n, uint16_t v)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (arr[mid] < v)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static void mds_roar_free_slot(roar_store_t* st, uint32_t pid, uint32_t off, uint8_t cls)
{
    if (pid == ROAR_INVALID_ID || cls >= MDS_ROAR_NUM_CLASSES)
        return;
    uint32_t sb = mds_roar_cls_bytes(cls);
    uint32_t psize = roar_store_part_size(st);
    if (off < MDS_ROAR_DPART_HDR_OFF || (off & 15u) != 0u || off + sb > psize)
        return;
    void* pbase = NULL;
    if (roar_part_acquire_rw(st, pid, &pbase) != ROAR_OK)
        return;
    mds_roar_smeta_t* sm = mds_roar_sm(st);
    uint32_t* link = (uint32_t*)(void*)((uint8_t*)pbase + off);
    link[0] = sm->free_pid[cls];
    link[1] = sm->free_off[cls];
    roar_part_release_rw(st, pid, 1);
    sm = mds_roar_sm(st);
    sm->free_pid[cls] = pid;
    sm->free_off[cls] = off;
    if (sm->live_ext_bytes >= sb)
        sm->live_ext_bytes -= sb;
    sm->dead_ext_bytes += sb;
    roar_store_mark_meta_dirty(st);
}

static int mds_roar_alloc_slot(roar_store_t* st, uint8_t cls, uint32_t* out_pid, uint32_t* out_off)
{
    if (cls >= MDS_ROAR_NUM_CLASSES)
        return ROAR_ERR_INVALID;
    uint32_t sb = mds_roar_cls_bytes(cls);
    uint32_t psize = roar_store_part_size(st);
    if (MDS_ROAR_DPART_HDR_OFF + sb > psize)
        return ROAR_ERR_INVALID;

    mds_roar_smeta_t* sm = mds_roar_sm(st);
    if (sm->free_pid[cls] != ROAR_INVALID_ID) {
        uint32_t pid = sm->free_pid[cls];
        uint32_t off = sm->free_off[cls];
        if (off >= MDS_ROAR_DPART_HDR_OFF && (off & 15u) == 0u && off + sb <= psize) {
            const void* pbase = NULL;
            if (roar_part_acquire_ro(st, pid, &pbase) == ROAR_OK) {
                const uint32_t* link = (const uint32_t*)(const void*)((const uint8_t*)pbase + off);
                uint32_t npid = link[0];
                uint32_t noff = link[1];
                roar_part_release_ro(st, pid);
                sm = mds_roar_sm(st);
                sm->free_pid[cls] = npid;
                sm->free_off[cls] = noff;
                sm->live_ext_bytes += sb;
                if (sm->dead_ext_bytes >= sb)
                    sm->dead_ext_bytes -= sb;
                roar_store_mark_meta_dirty(st);
                *out_pid = pid;
                *out_off = off;
                return ROAR_OK;
            }
        }
        sm->free_pid[cls] = ROAR_INVALID_ID;
        sm->free_off[cls] = 0u;
    }

    if (sm->bump_pid != ROAR_INVALID_ID && sm->bump_off >= MDS_ROAR_DPART_HDR_OFF && sm->bump_off + sb <= psize) {
        uint32_t pid = sm->bump_pid;
        uint32_t off = sm->bump_off;
        uint32_t end_off = off + sb;
        void* pbase = NULL;
        int rc = roar_part_acquire_rw(st, pid, &pbase);
        if (rc != ROAR_OK)
            return rc;
        roar_dpart_hdr_t* dh = (roar_dpart_hdr_t*)pbase;
        if (end_off > dh->used_bytes) {
            dh->used_bytes = end_off;
            roar_part_set_used(st, pid, end_off);
        }
        roar_part_release_rw(st, pid, 1);
        sm = mds_roar_sm(st);
        sm->bump_off = end_off;
        sm->live_ext_bytes += sb;
        roar_store_mark_meta_dirty(st);
        *out_pid = pid;
        *out_off = off;
        return ROAR_OK;
    }

    uint32_t pid = ROAR_INVALID_ID;
    int rc = roar_part_alloc(st, ROAR_PART_ACTIVE, &pid);
    if (rc != ROAR_OK)
        return rc;
    uint32_t end_off = MDS_ROAR_DPART_HDR_OFF + sb;
    void* pbase = NULL;
    rc = roar_part_acquire_rw(st, pid, &pbase);
    if (rc != ROAR_OK) {
        (void)roar_part_free(st, pid);
        return rc;
    }
    roar_dpart_hdr_init((roar_dpart_hdr_t*)pbase, pid, ROAR_KIND_ROARING, end_off);
    roar_part_set_used(st, pid, end_off);
    roar_part_release_rw(st, pid, 1);
    sm = mds_roar_sm(st);
    sm->alloc_parts++;
    sm->bump_pid = pid;
    sm->bump_off = end_off;
    sm->live_ext_bytes += sb;
    roar_store_mark_meta_dirty(st);
    *out_pid = pid;
    *out_off = MDS_ROAR_DPART_HDR_OFF;
    return ROAR_OK;
}

static int mds_roar_rt_ensure(roar_store_t* st, uint32_t need)
{
    size_t rb = 0u;
    const mds_roar_rt_hdr_t* rh = (const mds_roar_rt_hdr_t*)roar_store_routing_ptr_const(st, &rb);
    if (rh && rb >= sizeof(mds_roar_rt_hdr_t) && rh->magic == MDS_ROAR_RT_MAGIC && rh->dir_cap >= need)
        return ROAR_OK;
    uint32_t cur_cap = (rh && rb >= sizeof(mds_roar_rt_hdr_t) && rh->magic == MDS_ROAR_RT_MAGIC) ? rh->dir_cap : 0u;
    uint32_t ncap = cur_cap ? cur_cap : 32u;
    while (ncap < need) {
        if (ncap > 65536u)
            return ROAR_ERR_FULL;
        ncap <<= 1;
    }
    if (ncap > 65536u)
        ncap = 65536u;
    size_t total = sizeof(mds_roar_rt_hdr_t) + (size_t)ncap * sizeof(mds_roar_dir_t);
    int rc = roar_store_routing_resize(st, total);
    if (rc != ROAR_OK)
        return rc;
    mds_roar_rt_hdr_t* nw = mds_roar_rth(st);
    nw->magic = MDS_ROAR_RT_MAGIC;
    nw->num_containers = mds_roar_sm_const(st)->num_containers;
    nw->dir_cap = ncap;
    nw->flags = 0u;
    roar_store_mark_routing_dirty(st, 0u, sizeof(mds_roar_rt_hdr_t));
    return ROAR_OK;
}

static int mds_roar_insert_dir(roar_store_t* st, uint32_t pos, const mds_roar_dir_t* entry)
{
    mds_roar_smeta_t* sm = mds_roar_sm(st);
    uint32_t nc = sm->num_containers;
    int rc = mds_roar_rt_ensure(st, nc + 1u);
    if (rc != ROAR_OK)
        return rc;
    mds_roar_dir_t* dir = mds_roar_dir(st);
    if (pos < nc)
        memmove(&dir[pos + 1u], &dir[pos], (size_t)(nc - pos) * sizeof(mds_roar_dir_t));
    dir[pos] = *entry;
    mds_roar_rth(st)->num_containers = nc + 1u;
    roar_store_mark_routing_dirty(st, 0u, sizeof(mds_roar_rt_hdr_t) + (size_t)(nc + 1u) * sizeof(mds_roar_dir_t));
    sm = mds_roar_sm(st);
    sm->num_containers = nc + 1u;
    roar_store_mark_meta_dirty(st);
    return ROAR_OK;
}

static void mds_roar_erase_dir(roar_store_t* st, uint32_t pos)
{
    mds_roar_smeta_t* sm = mds_roar_sm(st);
    mds_roar_dir_t* dir = mds_roar_dir(st);
    mds_roar_dir_t dead = dir[pos];
    if (pos + 1u < sm->num_containers)
        memmove(&dir[pos], &dir[pos + 1u], (size_t)(sm->num_containers - pos - 1u) * sizeof(mds_roar_dir_t));
    sm->num_containers--;
    mds_roar_rth(st)->num_containers = sm->num_containers;
    roar_store_mark_routing_dirty(st, 0u, sizeof(mds_roar_rt_hdr_t) + (size_t)(sm->num_containers + 1u) * sizeof(mds_roar_dir_t));
    roar_store_mark_meta_dirty(st);
    if (mds_roar_is_ext(dead.kind))
        mds_roar_free_slot(st, dead.u.ext.part_id, dead.u.ext.byte_off, dead.cls);
}

static inline void mds_roar_mark_dir_entry(roar_store_t* st, uint32_t pos)
{
    roar_store_mark_routing_dirty(st, sizeof(mds_roar_rt_hdr_t) + (size_t)pos * sizeof(mds_roar_dir_t),
        sizeof(mds_roar_dir_t));
}

static void mds_roar_bm_set_range(uint64_t bm[MDS_ROAR_BITMAP_WORDS], uint32_t lo, uint32_t hi_incl, int set)
{
    uint32_t w0 = lo >> 6;
    uint32_t w1 = hi_incl >> 6;
    uint64_t m0 = (~0ull) << (lo & 63u);
    uint64_t m1 = (~0ull) >> (63u - (hi_incl & 63u));
    if (w0 == w1) {
        uint64_t m = m0 & m1;
        if (set)
            bm[w0] |= m;
        else
            bm[w0] &= ~m;
    } else {
        if (set) {
            bm[w0] |= m0;
            for (uint32_t w = w0 + 1u; w < w1; w++)
                bm[w] = ~0ull;
            bm[w1] |= m1;
        } else {
            bm[w0] &= ~m0;
            for (uint32_t w = w0 + 1u; w < w1; w++)
                bm[w] = 0ull;
            bm[w1] &= ~m1;
        }
    }
}

static uint32_t mds_roar_bm_card(const uint64_t bm[MDS_ROAR_BITMAP_WORDS])
{
    uint32_t c = 0u;
    for (uint32_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
        c += mds_popcnt64(bm[w]);
    return c;
}

static uint32_t mds_roar_bm_count_runs(const uint64_t bm[MDS_ROAR_BITMAP_WORDS])
{
    uint32_t nruns = 0u;
    uint64_t prev_msb = 0u;
    for (uint32_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++) {
        uint64_t x = bm[w];
        uint64_t starts = x & ~((x << 1) | prev_msb);
        nruns += mds_popcnt64(starts);
        prev_msb = x >> 63;
    }
    return nruns;
}

static uint32_t mds_roar_bm_extract_runs(const uint64_t bm[MDS_ROAR_BITMAP_WORDS], mds_roar_run_t* out, uint32_t max_runs)
{
    uint32_t nr = 0u;
    int in_run = 0;
    uint32_t rstart = 0u;
    for (uint32_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++) {
        uint64_t x = bm[w];
        if (!in_run && x == 0ull)
            continue;
        if (in_run && x == ~0ull)
            continue;
        uint32_t base = w << 6;
        uint32_t bit = 0u;
        while (bit < 64u) {
            if (!in_run) {
                uint64_t rem = x >> bit;
                if (rem == 0ull)
                    break;
                uint32_t tz = mds_ctz64(rem);
                bit += tz;
                rstart = base + bit;
                in_run = 1;
            } else {
                uint64_t inv = (~x) >> bit;
                if (inv == 0ull)
                    break;
                uint32_t tz = mds_ctz64(inv);
                bit += tz;
                uint32_t rend = base + bit - 1u;
                if (nr < max_runs) {
                    out[nr].start = (uint16_t)rstart;
                    out[nr].len_m1 = (uint16_t)(rend - rstart);
                }
                nr++;
                in_run = 0;
            }
        }
    }
    if (in_run) {
        if (nr < max_runs) {
            out[nr].start = (uint16_t)rstart;
            out[nr].len_m1 = (uint16_t)(65535u - rstart);
        }
        nr++;
    }
    return nr;
}

static void mds_roar_array_to_bitmap_buf(const uint16_t* arr, uint32_t card, uint64_t* bm)
{
    memset(bm, 0, MDS_ROAR_BITMAP_BYTES);
    uint32_t lim = card <= MDS_ROAR_ARRAY_MAX ? card : MDS_ROAR_ARRAY_MAX;
    for (uint32_t i = 0u; i < lim; i++)
        bm[arr[i] >> 6] |= 1ull << (arr[i] & 63u);
}

static uint32_t mds_roar_bitmap_to_array_buf(const uint64_t* bm, uint16_t* arr, uint32_t cap)
{
    uint32_t pos = 0u;
    for (uint32_t w = 0u; w < MDS_ROAR_BITMAP_WORDS && pos < cap; w++) {
        uint64_t x = bm[w];
        while (x && pos < cap) {
            arr[pos++] = (uint16_t)((w << 6) | mds_ctz64(x));
            x &= x - 1ull;
        }
    }
    return pos;
}

static int mds_roar_read_container_as_bm(roar_store_t* st, const mds_roar_dir_t* d, uint64_t bm[MDS_ROAR_BITMAP_WORDS])
{
    if (!mds_roar_dir_valid(st, d))
        return ROAR_ERR_CORRUPT;
    if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
        mds_roar_array_to_bitmap_buf(d->u.inl, d->card, bm);
        return ROAR_OK;
    }
    if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
        memset(bm, 0, MDS_ROAR_BITMAP_BYTES);
        for (uint32_t r = 0u; r < d->cls; r++) {
            uint32_t s = d->u.inl[r * 2u];
            uint32_t e = s + d->u.inl[r * 2u + 1u];
            if (e > 65535u)
                return ROAR_ERR_CORRUPT;
            mds_roar_bm_set_range(bm, s, e, 1);
        }
        return ROAR_OK;
    }
    const void* pbase = NULL;
    int rc = roar_part_acquire_ro(st, d->u.ext.part_id, &pbase);
    if (rc != ROAR_OK)
        return rc;
    const void* slot = (const uint8_t*)pbase + d->u.ext.byte_off;
    if (d->kind == MDS_ROAR_KIND_EXT_BITMAP) {
        memcpy(bm, slot, MDS_ROAR_BITMAP_BYTES);
    } else if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
        mds_roar_array_to_bitmap_buf((const uint16_t*)slot, d->card, bm);
    } else {
        memset(bm, 0, MDS_ROAR_BITMAP_BYTES);
        const mds_roar_run_t* runs = (const mds_roar_run_t*)slot;
        for (uint32_t r = 0u; r < d->u.ext.nruns; r++) {
            uint32_t s = runs[r].start;
            uint32_t e = s + runs[r].len_m1;
            if (e > 65535u) {
                roar_part_release_ro(st, d->u.ext.part_id);
                return ROAR_ERR_CORRUPT;
            }
            mds_roar_bm_set_range(bm, s, e, 1);
        }
    }
    roar_part_release_ro(st, d->u.ext.part_id);
    return ROAR_OK;
}

// Write bitmap into the smallest valid container tier (INLINE_ARR, INLINE_RUN, EXT_RUN, EXT_ARR, or EXT_BITMAP)
static int mds_roar_write_bm_optimal(roar_store_t* st, mds_roar_dir_t* d, const uint64_t bm[MDS_ROAR_BITMAP_WORDS],
    uint32_t card, int has_old_ext)
{
    uint32_t old_pid = has_old_ext ? d->u.ext.part_id : ROAR_INVALID_ID;
    uint32_t old_off = has_old_ext ? d->u.ext.byte_off : 0u;
    uint8_t old_cls = has_old_ext ? d->cls : 0u;

    if (card <= MDS_ROAR_INLINE_ARR_MAX) {
        memset(d->u.inl, 0, sizeof(d->u.inl));
        mds_roar_bitmap_to_array_buf(bm, d->u.inl, card);
        d->kind = MDS_ROAR_KIND_INLINE_ARR;
        d->cls = 0u;
        d->card = card;
        if (has_old_ext)
            mds_roar_free_slot(st, old_pid, old_off, old_cls);
        return ROAR_OK;
    }

    uint32_t nruns = mds_roar_bm_count_runs(bm);
    if (nruns >= 1u && nruns <= MDS_ROAR_INLINE_RUN_MAX) {
        mds_roar_run_t runs[MDS_ROAR_INLINE_RUN_MAX];
        (void)mds_roar_bm_extract_runs(bm, runs, MDS_ROAR_INLINE_RUN_MAX);
        memset(d->u.inl, 0, sizeof(d->u.inl));
        for (uint32_t r = 0u; r < nruns; r++) {
            d->u.inl[r * 2u] = runs[r].start;
            d->u.inl[r * 2u + 1u] = runs[r].len_m1;
        }
        d->kind = MDS_ROAR_KIND_INLINE_RUN;
        d->cls = (uint8_t)nruns;
        d->card = card;
        if (has_old_ext)
            mds_roar_free_slot(st, old_pid, old_off, old_cls);
        return ROAR_OK;
    }

    uint8_t want_kind = MDS_ROAR_KIND_EXT_BITMAP;
    uint32_t want_bytes = MDS_ROAR_BITMAP_BYTES;
    if (card <= MDS_ROAR_ARRAY_MAX && card * 2u < want_bytes) {
        want_kind = MDS_ROAR_KIND_EXT_ARR;
        want_bytes = card * 2u;
    }
    if (nruns >= 1u && nruns <= MDS_ROAR_RUN_MAX && nruns * 4u < want_bytes) {
        want_kind = MDS_ROAR_KIND_EXT_RUN;
        want_bytes = nruns * 4u;
    }
    uint8_t want_cls = mds_roar_bytes_cls(want_bytes);

    uint32_t pid = ROAR_INVALID_ID, off = 0u;
    int reuse_old = has_old_ext && (old_cls == want_cls);
    if (reuse_old) {
        pid = old_pid;
        off = old_off;
    } else {
        int rc = mds_roar_alloc_slot(st, want_cls, &pid, &off);
        if (rc != ROAR_OK)
            return rc;
    }

    void* pbase = NULL;
    int rc = roar_part_acquire_rw(st, pid, &pbase);
    if (rc != ROAR_OK) {
        if (!reuse_old)
            mds_roar_free_slot(st, pid, off, want_cls);
        return rc;
    }
    void* slot = (uint8_t*)pbase + off;
    if (want_kind == MDS_ROAR_KIND_EXT_BITMAP) {
        memcpy(slot, bm, MDS_ROAR_BITMAP_BYTES);
    } else if (want_kind == MDS_ROAR_KIND_EXT_ARR) {
        mds_roar_bitmap_to_array_buf(bm, (uint16_t*)slot, card);
    } else {
        (void)mds_roar_bm_extract_runs(bm, (mds_roar_run_t*)slot, nruns);
    }
    roar_part_release_rw(st, pid, 1);

    d->kind = want_kind;
    d->cls = want_cls;
    d->card = card;
    d->u.ext.part_id = pid;
    d->u.ext.byte_off = off;
    d->u.ext.nruns = (want_kind == MDS_ROAR_KIND_EXT_RUN) ? nruns : 0u;
    d->u.ext.pad0 = 0u;
    if (has_old_ext && !reuse_old)
        mds_roar_free_slot(st, old_pid, old_off, old_cls);
    return ROAR_OK;
}

// Run array helpers (shared by INLINE_RUN and EXT_RUN)
static int mds_roar_runs_has(const mds_roar_run_t* runs, uint32_t nr, uint16_t lo)
{
    uint32_t a = 0u, b = nr;
    while (a < b) {
        uint32_t m = a + ((b - a) >> 1);
        uint32_t end = (uint32_t)runs[m].start + (uint32_t)runs[m].len_m1;
        if (end < lo)
            a = m + 1u;
        else
            b = m;
    }
    return (a < nr && runs[a].start <= lo) ? 1 : 0;
}

static uint32_t mds_roar_runs_rank(const mds_roar_run_t* runs, uint32_t nr, uint16_t lo)
{
    uint32_t r = 0u;
    for (uint32_t i = 0u; i < nr; i++) {
        uint32_t s = runs[i].start;
        if (s > lo)
            break;
        uint32_t e = s + runs[i].len_m1;
        if (e <= lo) {
            r += runs[i].len_m1 + 1u;
        } else {
            r += (lo - s) + 1u;
            break;
        }
    }
    return r;
}

static uint16_t mds_roar_runs_select(const mds_roar_run_t* runs, uint32_t nr, uint32_t rem)
{
    for (uint32_t i = 0u; i < nr; i++) {
        uint32_t len = (uint32_t)runs[i].len_m1 + 1u;
        if (rem < len)
            return (uint16_t)(runs[i].start + rem);
        rem -= len;
    }
    return 0u;
}

// Returns 1 if added (updating *nr), 0 if already present, -1 if would exceed max_runs
static int mds_roar_runs_add(mds_roar_run_t* runs, uint32_t* nr_io, uint32_t max_runs, uint16_t lo)
{
    uint32_t nr = *nr_io;
    uint32_t a = 0u, b = nr;
    while (a < b) {
        uint32_t m = a + ((b - a) >> 1);
        uint32_t end = (uint32_t)runs[m].start + (uint32_t)runs[m].len_m1;
        if (end < lo)
            a = m + 1u;
        else
            b = m;
    }
    if (a < nr && runs[a].start <= lo)
        return 0;
    int merge_left = (a > 0u && (uint32_t)runs[a - 1u].start + (uint32_t)runs[a - 1u].len_m1 + 1u == (uint32_t)lo);
    int merge_right = (a < nr && (uint32_t)lo + 1u == (uint32_t)runs[a].start);
    if (merge_left && merge_right) {
        uint32_t new_len = (uint32_t)runs[a - 1u].len_m1 + 2u + (uint32_t)runs[a].len_m1;
        runs[a - 1u].len_m1 = (uint16_t)new_len;
        if (a + 1u < nr)
            memmove(&runs[a], &runs[a + 1u], (size_t)(nr - a - 1u) * sizeof(mds_roar_run_t));
        *nr_io = nr - 1u;
        return 1;
    }
    if (merge_left) {
        runs[a - 1u].len_m1++;
        return 1;
    }
    if (merge_right) {
        runs[a].start--;
        runs[a].len_m1++;
        return 1;
    }
    if (nr >= max_runs)
        return -1;
    if (a < nr)
        memmove(&runs[a + 1u], &runs[a], (size_t)(nr - a) * sizeof(mds_roar_run_t));
    runs[a].start = lo;
    runs[a].len_m1 = 0u;
    *nr_io = nr + 1u;
    return 1;
}

// Returns 1 if removed (updating *nr), 0 if absent, -1 if split would exceed max_runs
static int mds_roar_runs_remove(mds_roar_run_t* runs, uint32_t* nr_io, uint32_t max_runs, uint16_t lo)
{
    uint32_t nr = *nr_io;
    uint32_t a = 0u, b = nr;
    while (a < b) {
        uint32_t m = a + ((b - a) >> 1);
        uint32_t end = (uint32_t)runs[m].start + (uint32_t)runs[m].len_m1;
        if (end < lo)
            a = m + 1u;
        else
            b = m;
    }
    if (a >= nr || runs[a].start > lo)
        return 0;
    uint32_t s = runs[a].start;
    uint32_t e = s + runs[a].len_m1;
    if (s == e) {
        if (a + 1u < nr)
            memmove(&runs[a], &runs[a + 1u], (size_t)(nr - a - 1u) * sizeof(mds_roar_run_t));
        *nr_io = nr - 1u;
        return 1;
    }
    if (lo == s) {
        runs[a].start++;
        runs[a].len_m1--;
        return 1;
    }
    if (lo == e) {
        runs[a].len_m1--;
        return 1;
    }
    if (nr >= max_runs)
        return -1;
    if (a + 1u < nr)
        memmove(&runs[a + 2u], &runs[a + 1u], (size_t)(nr - a - 1u) * sizeof(mds_roar_run_t));
    runs[a].len_m1 = (uint16_t)(lo - 1u - s);
    runs[a + 1u].start = (uint16_t)(lo + 1u);
    runs[a + 1u].len_m1 = (uint16_t)(e - (lo + 1u));
    *nr_io = nr + 1u;
    return 1;
}

static __attribute__((noinline, cold)) void mds_roar_promote_arr_to_bm(void* slot, uint32_t card, uint16_t lo)
{
    uint64_t tmp[MDS_ROAR_BITMAP_WORDS];
    mds_roar_array_to_bitmap_buf((const uint16_t*)slot, card, tmp);
    tmp[lo >> 6] |= 1ull << (lo & 63u);
    memcpy(slot, tmp, MDS_ROAR_BITMAP_BYTES);
}

static __attribute__((noinline, cold)) uint32_t mds_roar_demote_bm_to_arr(void* slot, uint32_t card)
{
    uint16_t tmp[MDS_ROAR_ARRAY_MAX];
    uint32_t lim = card <= MDS_ROAR_ARRAY_MAX ? card : MDS_ROAR_ARRAY_MAX;
    uint32_t got = mds_roar_bitmap_to_array_buf((const uint64_t*)slot, tmp, lim);
    if (got > 0u)
        memcpy(slot, tmp, (size_t)got * sizeof(uint16_t));
    return got;
}

int mds_roar_init(roar_store_t* st)
{
    if (!st)
        return ROAR_ERR_INVALID;
    mds_roar_smeta_t* sm = mds_roar_sm(st);
    if (sm->magic == MDS_ROAR_MAGIC)
        return ROAR_OK;
    if (roar_store_is_readonly(st))
        return ROAR_ERR_RDONLY;
    if (roar_store_part_size(st) < MDS_ROAR_DPART_HDR_OFF + MDS_ROAR_BITMAP_BYTES)
        return ROAR_ERR_INVALID;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_ROAR_MAGIC;
    sm->bump_pid = ROAR_INVALID_ID;
    for (uint32_t c = 0u; c < MDS_ROAR_NUM_CLASSES; c++)
        sm->free_pid[c] = ROAR_INVALID_ID;
    int rc = mds_roar_rt_ensure(st, 32u);
    if (rc != ROAR_OK)
        return rc;
    roar_store_mark_meta_dirty(st);
    return ROAR_OK;
}

typedef struct {
    uint32_t pid;
    uint32_t start;
    uint32_t end;
} mds_roar_span_t;

_Static_assert(sizeof(mds_roar_span_t) == 12u, "mds_roar_span_t 12B");

static int mds_roar_span_cmp(const void* a, const void* b)
{
    const mds_roar_span_t* x = (const mds_roar_span_t*)a;
    const mds_roar_span_t* y = (const mds_roar_span_t*)b;
    if (x->pid != y->pid)
        return (x->pid > y->pid) - (x->pid < y->pid);
    if (x->start != y->start)
        return (x->start > y->start) - (x->start < y->start);
    return (x->end > y->end) - (x->end < y->end);
}

static int mds_roar_push_span(mds_roar_span_t** arr, size_t* cnt, size_t* cap,
    uint32_t pid, uint32_t start, uint32_t end)
{
    if (*cnt == *cap) {
        size_t ncap = *cap ? (*cap << 1) : 64u;
        if (ncap < *cap || ncap > SIZE_MAX / sizeof(mds_roar_span_t))
            return ROAR_ERR_OOM;
        mds_roar_span_t* np = (mds_roar_span_t*)realloc(*arr, ncap * sizeof(mds_roar_span_t));
        if (!np)
            return ROAR_ERR_OOM;
        *arr = np;
        *cap = ncap;
    }
    (*arr)[*cnt].pid = pid;
    (*arr)[*cnt].start = start;
    (*arr)[*cnt].end = end;
    (*cnt)++;
    return ROAR_OK;
}

static int mds_roar_check_part_used(roar_store_t* st, uint32_t pid, uint32_t pcnt, uint32_t* used_by_pid)
{
    if (pid >= pcnt)
        return ROAR_ERR_CORRUPT;
    const roar_part_entry_t* pe = roar_store_part_entry_const(st, pid);
    if (!pe || (pe->flags & ROAR_PART_FREE) != 0u)
        return ROAR_ERR_CORRUPT;
    if (used_by_pid[pid] != 0u)
        return ROAR_OK;
    const void* pbase = NULL;
    int rc = roar_part_acquire_ro(st, pid, &pbase);
    if (rc != ROAR_OK)
        return rc;
    int ok = mds_roar_dpart_valid(st, pid, pbase);
    uint32_t ub = ok ? ((const roar_dpart_hdr_t*)pbase)->used_bytes : 0u;
    roar_part_release_ro(st, pid);
    if (!ok)
        return ROAR_ERR_CORRUPT;
    used_by_pid[pid] = ub;
    return ROAR_OK;
}

int mds_roar_validate_open(roar_store_t* st)
{
    if (!st)
        return ROAR_ERR_CORRUPT;
    const mds_roar_smeta_t* sm = mds_roar_sm_const(st);
    if (sm->magic != MDS_ROAR_MAGIC || sm->num_containers > 65536u)
        return ROAR_ERR_CORRUPT;
    size_t rb = 0u;
    const mds_roar_rt_hdr_t* rh = (const mds_roar_rt_hdr_t*)roar_store_routing_ptr_const(st, &rb);
    if (!rh || rb < sizeof(mds_roar_rt_hdr_t) || rh->magic != MDS_ROAR_RT_MAGIC)
        return ROAR_ERR_CORRUPT;
    if (rh->num_containers != sm->num_containers || rh->dir_cap < sm->num_containers || rh->dir_cap > 65536u)
        return ROAR_ERR_CORRUPT;
    if (rb < sizeof(mds_roar_rt_hdr_t) + (size_t)rh->dir_cap * sizeof(mds_roar_dir_t))
        return ROAR_ERR_CORRUPT;

    uint32_t pcnt = roar_store_part_count(st);
    uint32_t psize = roar_store_part_size(st);
    uint32_t* used_by_pid = pcnt ? (uint32_t*)calloc(pcnt, sizeof(uint32_t)) : NULL;
    if (pcnt && !used_by_pid)
        return ROAR_ERR_OOM;

    mds_roar_span_t* spans = NULL;
    size_t span_cnt = 0u, span_cap = 0u;
    int rc = ROAR_OK;

    if (sm->bump_pid != ROAR_INVALID_ID) {
        if ((sm->bump_off & 15u) != 0u || sm->bump_off < MDS_ROAR_DPART_HDR_OFF || sm->bump_off > psize)
            rc = ROAR_ERR_CORRUPT;
        if (rc == ROAR_OK)
            rc = mds_roar_check_part_used(st, sm->bump_pid, pcnt, used_by_pid);
        if (rc == ROAR_OK && sm->bump_off > used_by_pid[sm->bump_pid])
            rc = ROAR_ERR_CORRUPT;
    }

    // Walk freelist chains with a strict upper bound to catch cycles, OOB, alignment, and overlaps
    uint64_t max_slots_total = (uint64_t)pcnt * (uint64_t)((psize - MDS_ROAR_DPART_HDR_OFF) >> 6);
    if (max_slots_total > 4194304ull)
        max_slots_total = 4194304ull;
    uint64_t free_steps = 0u;
    for (uint32_t c = 0u; c < MDS_ROAR_NUM_CLASSES && rc == ROAR_OK; c++) {
        uint32_t sb = mds_roar_cls_bytes((uint8_t)c);
        uint32_t fpid = sm->free_pid[c];
        uint32_t foff = sm->free_off[c];
        while (fpid != ROAR_INVALID_ID) {
            if (++free_steps > max_slots_total) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            if ((foff & 15u) != 0u || foff < MDS_ROAR_DPART_HDR_OFF || foff > psize || sb > psize - foff) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            rc = mds_roar_check_part_used(st, fpid, pcnt, used_by_pid);
            if (rc != ROAR_OK)
                break;
            if (foff + sb > used_by_pid[fpid]) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            rc = mds_roar_push_span(&spans, &span_cnt, &span_cap, fpid, foff, foff + sb);
            if (rc != ROAR_OK)
                break;
            const void* pbase = NULL;
            rc = roar_part_acquire_ro(st, fpid, &pbase);
            if (rc != ROAR_OK)
                break;
            const uint32_t* link = (const uint32_t*)(const void*)((const uint8_t*)pbase + foff);
            uint32_t npid = link[0];
            uint32_t noff = link[1];
            roar_part_release_ro(st, fpid);
            fpid = npid;
            foff = noff;
        }
    }

    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    uint64_t sum_card = 0u;
    for (uint32_t i = 0u; i < sm->num_containers && rc == ROAR_OK; i++) {
        const mds_roar_dir_t* d = &dir[i];
        if ((i > 0u && d->hi <= dir[i - 1u].hi) || !mds_roar_dir_valid(st, d)) {
            rc = ROAR_ERR_CORRUPT;
            break;
        }
        if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
            for (uint32_t k = 1u; k < d->card; k++) {
                if (d->u.inl[k] <= d->u.inl[k - 1u]) {
                    rc = ROAR_ERR_CORRUPT;
                    break;
                }
            }
        } else if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
            uint32_t rc_sum = 0u;
            uint32_t prev_end = 0u;
            for (uint32_t r = 0u; r < d->cls; r++) {
                uint32_t s = d->u.inl[r * 2u];
                uint32_t lm = d->u.inl[r * 2u + 1u];
                if (s + lm > 65535u || (r > 0u && s <= prev_end + 1u)) {
                    rc = ROAR_ERR_CORRUPT;
                    break;
                }
                prev_end = s + lm;
                rc_sum += lm + 1u;
            }
            if (rc == ROAR_OK && rc_sum != d->card)
                rc = ROAR_ERR_CORRUPT;
        } else {
            uint32_t pid = d->u.ext.part_id;
            uint32_t off = d->u.ext.byte_off;
            uint32_t sb = mds_roar_cls_bytes(d->cls);
            rc = mds_roar_check_part_used(st, pid, pcnt, used_by_pid);
            if (rc != ROAR_OK)
                break;
            if (off + sb > used_by_pid[pid]) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            rc = mds_roar_push_span(&spans, &span_cnt, &span_cap, pid, off, off + sb);
            if (rc != ROAR_OK)
                break;

            const void* pbase = NULL;
            rc = roar_part_acquire_ro(st, pid, &pbase);
            if (rc != ROAR_OK)
                break;
            const void* slot = (const uint8_t*)pbase + off;
            if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
                const uint16_t* a = (const uint16_t*)slot;
                for (uint32_t k = 1u; k < d->card; k++) {
                    if (a[k] <= a[k - 1u]) {
                        rc = ROAR_ERR_CORRUPT;
                        break;
                    }
                }
            } else if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
                const mds_roar_run_t* runs = (const mds_roar_run_t*)slot;
                uint32_t rc_sum = 0u;
                uint32_t prev_end = 0u;
                for (uint32_t r = 0u; r < d->u.ext.nruns; r++) {
                    uint32_t s = runs[r].start;
                    uint32_t lm = runs[r].len_m1;
                    if (s + lm > 65535u || (r > 0u && s <= prev_end + 1u)) {
                        rc = ROAR_ERR_CORRUPT;
                        break;
                    }
                    prev_end = s + lm;
                    rc_sum += lm + 1u;
                }
                if (rc == ROAR_OK && rc_sum != d->card)
                    rc = ROAR_ERR_CORRUPT;
            } else {
                const uint64_t* bm = (const uint64_t*)slot;
                uint32_t pop = 0u;
                for (uint32_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                    pop += (uint32_t)__builtin_popcountll(bm[w]);
                if (pop != d->card)
                    rc = ROAR_ERR_CORRUPT;
            }
            roar_part_release_ro(st, pid);
        }
        sum_card += d->card;
    }

    if (rc == ROAR_OK && span_cnt > 0u) {
        qsort(spans, span_cnt, sizeof(mds_roar_span_t), mds_roar_span_cmp);
        for (size_t i = 0u; i < span_cnt; i++) {
            if (i > 0u && spans[i].pid == spans[i - 1u].pid && spans[i].start < spans[i - 1u].end) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            if (sm->bump_pid != ROAR_INVALID_ID && spans[i].pid == sm->bump_pid && spans[i].end > sm->bump_off) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
        }
    }

    free(spans);
    free(used_by_pid);
    if (rc != ROAR_OK)
        return rc;
    return (sum_card == sm->total_card) ? ROAR_OK : ROAR_ERR_CORRUPT;
}

int mds_roar_add(roar_store_t* st, uint32_t x, int* out_added)
{
    if (!st)
        return ROAR_ERR_INVALID;
    if (roar_store_is_readonly(st))
        return ROAR_ERR_RDONLY;
    if (out_added)
        *out_added = 0;

    uint16_t hi = (uint16_t)(x >> 16);
    uint16_t lo = (uint16_t)(x & 0xFFFFu);
    mds_roar_smeta_t* sm = mds_roar_sm(st);
    uint32_t pos = 0u;
    int found = mds_roar_find_hi(mds_roar_dir_const(st), sm->num_containers, hi, &pos);

    // Brand-new container: 0 data partitions via KIND_INLINE_ARR in idx.mds!
    if (!found) {
        mds_roar_dir_t ent;
        memset(&ent, 0, sizeof(ent));
        ent.hi = hi;
        ent.kind = MDS_ROAR_KIND_INLINE_ARR;
        ent.cls = 0u;
        ent.card = 1u;
        ent.u.inl[0] = lo;
        int rc = mds_roar_insert_dir(st, pos, &ent);
        if (rc != ROAR_OK)
            return rc;
        mds_roar_sm(st)->total_card++;
        roar_store_mark_meta_dirty(st);
        if (out_added)
            *out_added = 1;
        return ROAR_OK;
    }

    mds_roar_dir_t* d = &mds_roar_dir(st)[pos];
    if (!mds_roar_dir_valid(st, d))
        return ROAR_ERR_CORRUPT;

    if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
        uint32_t idx = mds_roar_arr_lb(d->u.inl, d->card, lo);
        if (idx < d->card && d->u.inl[idx] == lo)
            return ROAR_OK;
        if (d->card < MDS_ROAR_INLINE_ARR_MAX) {
            if (idx < d->card)
                memmove(&d->u.inl[idx + 1u], &d->u.inl[idx], (size_t)(d->card - idx) * sizeof(uint16_t));
            d->u.inl[idx] = lo;
            d->card++;
            mds_roar_mark_dir_entry(st, pos);
            mds_roar_sm(st)->total_card++;
            roar_store_mark_meta_dirty(st);
            if (out_added)
                *out_added = 1;
            return ROAR_OK;
        }
        // Build 9-element sorted array; collapse to INLINE_RUN if <= 4 runs (0 data parts!)
        uint16_t tmp[MDS_ROAR_INLINE_ARR_MAX + 1u];
        if (idx > 0u)
            memcpy(tmp, d->u.inl, idx * sizeof(uint16_t));
        tmp[idx] = lo;
        if (idx < MDS_ROAR_INLINE_ARR_MAX)
            memcpy(tmp + idx + 1u, d->u.inl + idx, (MDS_ROAR_INLINE_ARR_MAX - idx) * sizeof(uint16_t));
        mds_roar_run_t runs[MDS_ROAR_INLINE_RUN_MAX + 1u];
        uint32_t nr = 0u;
        uint32_t i = 0u;
        while (i < 9u && nr <= MDS_ROAR_INLINE_RUN_MAX) {
            uint32_t j = i;
            while (j + 1u < 9u && (uint32_t)tmp[j + 1u] == (uint32_t)tmp[j] + 1u)
                j++;
            runs[nr].start = tmp[i];
            runs[nr].len_m1 = (uint16_t)(tmp[j] - tmp[i]);
            nr++;
            i = j + 1u;
        }
        if (nr <= MDS_ROAR_INLINE_RUN_MAX) {
            memset(d->u.inl, 0, sizeof(d->u.inl));
            for (uint32_t r = 0u; r < nr; r++) {
                d->u.inl[r * 2u] = runs[r].start;
                d->u.inl[r * 2u + 1u] = runs[r].len_m1;
            }
            d->kind = MDS_ROAR_KIND_INLINE_RUN;
            d->cls = (uint8_t)nr;
            d->card = 9u;
            mds_roar_mark_dir_entry(st, pos);
            mds_roar_sm(st)->total_card++;
            roar_store_mark_meta_dirty(st);
            if (out_added)
                *out_added = 1;
            return ROAR_OK;
        }
        uint32_t pid = ROAR_INVALID_ID, off = 0u;
        int rc = mds_roar_alloc_slot(st, 0u, &pid, &off);
        if (rc != ROAR_OK)
            return rc;
        void* pbase = NULL;
        rc = roar_part_acquire_rw(st, pid, &pbase);
        if (rc != ROAR_OK) {
            mds_roar_free_slot(st, pid, off, 0u);
            return rc;
        }
        memcpy((uint8_t*)pbase + off, tmp, sizeof(tmp));
        roar_part_release_rw(st, pid, 1);
        d = &mds_roar_dir(st)[pos];
        d->kind = MDS_ROAR_KIND_EXT_ARR;
        d->cls = 0u;
        d->card = 9u;
        d->u.ext.part_id = pid;
        d->u.ext.byte_off = off;
        d->u.ext.nruns = 0u;
        d->u.ext.pad0 = 0u;
        mds_roar_mark_dir_entry(st, pos);
        mds_roar_sm(st)->total_card++;
        roar_store_mark_meta_dirty(st);
        if (out_added)
            *out_added = 1;
        return ROAR_OK;
    }

    if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
        mds_roar_run_t runs[MDS_ROAR_INLINE_RUN_MAX + 1u];
        uint32_t nr = d->cls;
        for (uint32_t r = 0u; r < nr; r++) {
            runs[r].start = d->u.inl[r * 2u];
            runs[r].len_m1 = d->u.inl[r * 2u + 1u];
        }
        int res = mds_roar_runs_add(runs, &nr, MDS_ROAR_INLINE_RUN_MAX + 1u, lo);
        if (res == 0)
            return ROAR_OK;
        if (nr <= MDS_ROAR_INLINE_RUN_MAX) {
            memset(d->u.inl, 0, sizeof(d->u.inl));
            for (uint32_t r = 0u; r < nr; r++) {
                d->u.inl[r * 2u] = runs[r].start;
                d->u.inl[r * 2u + 1u] = runs[r].len_m1;
            }
            d->cls = (uint8_t)nr;
            d->card++;
            mds_roar_mark_dir_entry(st, pos);
            mds_roar_sm(st)->total_card++;
            roar_store_mark_meta_dirty(st);
            if (out_added)
                *out_added = 1;
            return ROAR_OK;
        }
        // Promote 5-run container to EXT_RUN (cls 0 = 64B, holds up to 16 runs)
        uint32_t pid = ROAR_INVALID_ID, off = 0u;
        int rc = mds_roar_alloc_slot(st, 0u, &pid, &off);
        if (rc != ROAR_OK)
            return rc;
        void* pbase = NULL;
        rc = roar_part_acquire_rw(st, pid, &pbase);
        if (rc != ROAR_OK) {
            mds_roar_free_slot(st, pid, off, 0u);
            return rc;
        }
        memcpy((uint8_t*)pbase + off, runs, (size_t)nr * sizeof(mds_roar_run_t));
        roar_part_release_rw(st, pid, 1);
        d = &mds_roar_dir(st)[pos];
        d->kind = MDS_ROAR_KIND_EXT_RUN;
        d->cls = 0u;
        d->card++;
        d->u.ext.part_id = pid;
        d->u.ext.byte_off = off;
        d->u.ext.nruns = nr;
        d->u.ext.pad0 = 0u;
        mds_roar_mark_dir_entry(st, pos);
        mds_roar_sm(st)->total_card++;
        roar_store_mark_meta_dirty(st);
        if (out_added)
            *out_added = 1;
        return ROAR_OK;
    }

    if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
        uint32_t pid = d->u.ext.part_id;
        uint32_t off = d->u.ext.byte_off;
        uint8_t cls = d->cls;
        uint32_t max_items = mds_roar_cls_bytes(cls) >> 1;
        void* pbase = NULL;
        int rc = roar_part_acquire_rw(st, pid, &pbase);
        if (rc != ROAR_OK)
            return rc;
        uint16_t* arr = (uint16_t*)(void*)((uint8_t*)pbase + off);
        uint32_t idx = mds_roar_arr_lb(arr, d->card, lo);
        if (idx < d->card && arr[idx] == lo) {
            roar_part_release_rw(st, pid, 0);
            return ROAR_OK;
        }
        if (d->card < max_items) {
            if (idx < d->card)
                memmove(&arr[idx + 1u], &arr[idx], (size_t)(d->card - idx) * sizeof(uint16_t));
            arr[idx] = lo;
            d->card++;
            roar_part_release_rw(st, pid, 1);
            mds_roar_mark_dir_entry(st, pos);
            mds_roar_sm(st)->total_card++;
            roar_store_mark_meta_dirty(st);
            if (out_added)
                *out_added = 1;
            return ROAR_OK;
        }
        if (d->card == MDS_ROAR_ARRAY_MAX) {
            // cls == 7 (8192B): promote in-place to EXT_BITMAP with zero allocation!
            mds_roar_promote_arr_to_bm((void*)arr, d->card, lo);
            d->kind = MDS_ROAR_KIND_EXT_BITMAP;
            d->card++;
            roar_part_release_rw(st, pid, 1);
            mds_roar_mark_dir_entry(st, pos);
            mds_roar_sm(st)->total_card++;
            roar_store_mark_meta_dirty(st);
            if (out_added)
                *out_added = 1;
            return ROAR_OK;
        }
        // Grow size class cls -> cls + 1
        uint32_t old_card = d->card;
        uint16_t copy_buf[MDS_ROAR_ARRAY_MAX];
        memcpy(copy_buf, arr, (size_t)old_card * sizeof(uint16_t));
        roar_part_release_rw(st, pid, 0);

        uint8_t ncls = (uint8_t)(cls + 1u);
        uint32_t npid = ROAR_INVALID_ID, noff = 0u;
        rc = mds_roar_alloc_slot(st, ncls, &npid, &noff);
        if (rc != ROAR_OK)
            return rc;
        void* nbase = NULL;
        rc = roar_part_acquire_rw(st, npid, &nbase);
        if (rc != ROAR_OK) {
            mds_roar_free_slot(st, npid, noff, ncls);
            return rc;
        }
        uint16_t* dst_a = (uint16_t*)(void*)((uint8_t*)nbase + noff);
        if (idx > 0u)
            memcpy(dst_a, copy_buf, (size_t)idx * sizeof(uint16_t));
        dst_a[idx] = lo;
        if (idx < old_card)
            memcpy(dst_a + idx + 1u, copy_buf + idx, (size_t)(old_card - idx) * sizeof(uint16_t));
        roar_part_release_rw(st, npid, 1);

        d = &mds_roar_dir(st)[pos];
        d->cls = ncls;
        d->card = old_card + 1u;
        d->u.ext.part_id = npid;
        d->u.ext.byte_off = noff;
        mds_roar_mark_dir_entry(st, pos);
        mds_roar_free_slot(st, pid, off, cls);
        mds_roar_sm(st)->total_card++;
        roar_store_mark_meta_dirty(st);
        if (out_added)
            *out_added = 1;
        return ROAR_OK;
    }

    if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
        uint32_t pid = d->u.ext.part_id;
        uint32_t off = d->u.ext.byte_off;
        uint8_t cls = d->cls;
        uint32_t nr = d->u.ext.nruns;
        uint32_t max_runs = mds_roar_cls_bytes(cls) >> 2;
        void* pbase = NULL;
        int rc = roar_part_acquire_rw(st, pid, &pbase);
        if (rc != ROAR_OK)
            return rc;
        mds_roar_run_t* runs = (mds_roar_run_t*)(void*)((uint8_t*)pbase + off);
        int res = mds_roar_runs_add(runs, &nr, max_runs, lo);
        if (res == 0) {
            roar_part_release_rw(st, pid, 0);
            return ROAR_OK;
        }
        if (res == 1) {
            if (nr <= MDS_ROAR_INLINE_RUN_MAX) {
                mds_roar_run_t inl_r[MDS_ROAR_INLINE_RUN_MAX];
                memcpy(inl_r, runs, (size_t)nr * sizeof(mds_roar_run_t));
                roar_part_release_rw(st, pid, 1);
                d = &mds_roar_dir(st)[pos];
                memset(d->u.inl, 0, sizeof(d->u.inl));
                for (uint32_t r = 0u; r < nr; r++) {
                    d->u.inl[r * 2u] = inl_r[r].start;
                    d->u.inl[r * 2u + 1u] = inl_r[r].len_m1;
                }
                d->kind = MDS_ROAR_KIND_INLINE_RUN;
                d->cls = (uint8_t)nr;
                d->card++;
                mds_roar_mark_dir_entry(st, pos);
                mds_roar_free_slot(st, pid, off, cls);
            } else {
                roar_part_release_rw(st, pid, 1);
                d = &mds_roar_dir(st)[pos];
                d->u.ext.nruns = nr;
                d->card++;
                mds_roar_mark_dir_entry(st, pos);
            }
            mds_roar_sm(st)->total_card++;
            roar_store_mark_meta_dirty(st);
            if (out_added)
                *out_added = 1;
            return ROAR_OK;
        }
        // Need bigger run slot or bitmap conversion
        mds_roar_run_t rbuf[MDS_ROAR_RUN_MAX + 1u];
        memcpy(rbuf, runs, (size_t)nr * sizeof(mds_roar_run_t));
        roar_part_release_rw(st, pid, 0);
        if (nr < MDS_ROAR_RUN_MAX) {
            (void)mds_roar_runs_add(rbuf, &nr, MDS_ROAR_RUN_MAX + 1u, lo);
            uint8_t ncls = (uint8_t)(cls + 1u);
            uint32_t npid = ROAR_INVALID_ID, noff = 0u;
            rc = mds_roar_alloc_slot(st, ncls, &npid, &noff);
            if (rc != ROAR_OK)
                return rc;
            void* nbase = NULL;
            rc = roar_part_acquire_rw(st, npid, &nbase);
            if (rc != ROAR_OK) {
                mds_roar_free_slot(st, npid, noff, ncls);
                return rc;
            }
            memcpy((uint8_t*)nbase + noff, rbuf, (size_t)nr * sizeof(mds_roar_run_t));
            roar_part_release_rw(st, npid, 1);
            d = &mds_roar_dir(st)[pos];
            d->cls = ncls;
            d->card++;
            d->u.ext.part_id = npid;
            d->u.ext.byte_off = noff;
            d->u.ext.nruns = nr;
            mds_roar_mark_dir_entry(st, pos);
            mds_roar_free_slot(st, pid, off, cls);
        } else {
            uint64_t bm[MDS_ROAR_BITMAP_WORDS];
            rc = mds_roar_read_container_as_bm(st, d, bm);
            if (rc != ROAR_OK)
                return rc;
            bm[lo >> 6] |= 1ull << (lo & 63u);
            rc = mds_roar_write_bm_optimal(st, &mds_roar_dir(st)[pos], bm, d->card + 1u, 1);
            if (rc != ROAR_OK)
                return rc;
            mds_roar_mark_dir_entry(st, pos);
        }
        mds_roar_sm(st)->total_card++;
        roar_store_mark_meta_dirty(st);
        if (out_added)
            *out_added = 1;
        return ROAR_OK;
    }

    // MDS_ROAR_KIND_EXT_BITMAP
    void* pbase = NULL;
    int rc = roar_part_acquire_rw(st, d->u.ext.part_id, &pbase);
    if (rc != ROAR_OK)
        return rc;
    uint64_t* bm = (uint64_t*)(void*)((uint8_t*)pbase + d->u.ext.byte_off);
    uint64_t bit = 1ull << (lo & 63u);
    int added = 0;
    if ((bm[lo >> 6] & bit) == 0u) {
        bm[lo >> 6] |= bit;
        d->card++;
        added = 1;
    }
    roar_part_release_rw(st, d->u.ext.part_id, added);
    if (added) {
        mds_roar_mark_dir_entry(st, pos);
        mds_roar_sm(st)->total_card++;
        roar_store_mark_meta_dirty(st);
        if (out_added)
            *out_added = 1;
    }
    return ROAR_OK;
}

int mds_roar_remove(roar_store_t* st, uint32_t x, int* out_removed)
{
    if (!st)
        return ROAR_ERR_INVALID;
    if (roar_store_is_readonly(st))
        return ROAR_ERR_RDONLY;
    if (out_removed)
        *out_removed = 0;

    uint16_t hi = (uint16_t)(x >> 16);
    uint16_t lo = (uint16_t)(x & 0xFFFFu);
    mds_roar_smeta_t* sm = mds_roar_sm(st);
    uint32_t pos = 0u;
    if (!mds_roar_find_hi(mds_roar_dir_const(st), sm->num_containers, hi, &pos))
        return ROAR_OK;

    mds_roar_dir_t* d = &mds_roar_dir(st)[pos];
    if (!mds_roar_dir_valid(st, d))
        return ROAR_ERR_CORRUPT;

    if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
        uint32_t idx = mds_roar_arr_lb(d->u.inl, d->card, lo);
        if (idx >= d->card || d->u.inl[idx] != lo)
            return ROAR_OK;
        if (d->card == 1u) {
            mds_roar_erase_dir(st, pos);
        } else {
            if (idx + 1u < d->card)
                memmove(&d->u.inl[idx], &d->u.inl[idx + 1u], (size_t)(d->card - idx - 1u) * sizeof(uint16_t));
            d->card--;
            mds_roar_mark_dir_entry(st, pos);
        }
        mds_roar_smeta_t* sw = mds_roar_sm(st);
        if (sw->total_card > 0u)
            sw->total_card--;
        roar_store_mark_meta_dirty(st);
        if (out_removed)
            *out_removed = 1;
        return ROAR_OK;
    }

    if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
        mds_roar_run_t runs[MDS_ROAR_INLINE_RUN_MAX + 1u];
        uint32_t nr = d->cls;
        for (uint32_t r = 0u; r < nr; r++) {
            runs[r].start = d->u.inl[r * 2u];
            runs[r].len_m1 = d->u.inl[r * 2u + 1u];
        }
        int res = mds_roar_runs_remove(runs, &nr, MDS_ROAR_INLINE_RUN_MAX + 1u, lo);
        if (res == 0)
            return ROAR_OK;
        if (nr == 0u) {
            mds_roar_erase_dir(st, pos);
        } else if (nr <= MDS_ROAR_INLINE_RUN_MAX) {
            memset(d->u.inl, 0, sizeof(d->u.inl));
            for (uint32_t r = 0u; r < nr; r++) {
                d->u.inl[r * 2u] = runs[r].start;
                d->u.inl[r * 2u + 1u] = runs[r].len_m1;
            }
            d->cls = (uint8_t)nr;
            d->card--;
            mds_roar_mark_dir_entry(st, pos);
        } else {
            uint32_t pid = ROAR_INVALID_ID, off = 0u;
            int rc = mds_roar_alloc_slot(st, 0u, &pid, &off);
            if (rc != ROAR_OK)
                return rc;
            void* pbase = NULL;
            rc = roar_part_acquire_rw(st, pid, &pbase);
            if (rc != ROAR_OK) {
                mds_roar_free_slot(st, pid, off, 0u);
                return rc;
            }
            memcpy((uint8_t*)pbase + off, runs, (size_t)nr * sizeof(mds_roar_run_t));
            roar_part_release_rw(st, pid, 1);
            d = &mds_roar_dir(st)[pos];
            d->kind = MDS_ROAR_KIND_EXT_RUN;
            d->cls = 0u;
            d->card--;
            d->u.ext.part_id = pid;
            d->u.ext.byte_off = off;
            d->u.ext.nruns = nr;
            d->u.ext.pad0 = 0u;
            mds_roar_mark_dir_entry(st, pos);
        }
        mds_roar_smeta_t* sw = mds_roar_sm(st);
        if (sw->total_card > 0u)
            sw->total_card--;
        roar_store_mark_meta_dirty(st);
        if (out_removed)
            *out_removed = 1;
        return ROAR_OK;
    }

    if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
        uint32_t pid = d->u.ext.part_id;
        uint32_t off = d->u.ext.byte_off;
        uint8_t cls = d->cls;
        void* pbase = NULL;
        int rc = roar_part_acquire_rw(st, pid, &pbase);
        if (rc != ROAR_OK)
            return rc;
        uint16_t* arr = (uint16_t*)(void*)((uint8_t*)pbase + off);
        uint32_t idx = mds_roar_arr_lb(arr, d->card, lo);
        if (idx >= d->card || arr[idx] != lo) {
            roar_part_release_rw(st, pid, 0);
            return ROAR_OK;
        }
        if (idx + 1u < d->card)
            memmove(&arr[idx], &arr[idx + 1u], (size_t)(d->card - idx - 1u) * sizeof(uint16_t));
        uint32_t nc = d->card - 1u;
        uint16_t inl_copy[MDS_ROAR_INLINE_ARR_MAX];
        if (nc > 0u && nc <= MDS_ROAR_INLINE_ARR_MAX)
            memcpy(inl_copy, arr, (size_t)nc * sizeof(uint16_t));
        roar_part_release_rw(st, pid, 1);

        if (nc == 0u) {
            mds_roar_erase_dir(st, pos);
        } else if (nc <= MDS_ROAR_INLINE_ARR_MAX) {
            d = &mds_roar_dir(st)[pos];
            memset(d->u.inl, 0, sizeof(d->u.inl));
            memcpy(d->u.inl, inl_copy, (size_t)nc * sizeof(uint16_t));
            d->kind = MDS_ROAR_KIND_INLINE_ARR;
            d->cls = 0u;
            d->card = nc;
            mds_roar_mark_dir_entry(st, pos);
            mds_roar_free_slot(st, pid, off, cls);
        } else {
            d = &mds_roar_dir(st)[pos];
            d->card = nc;
            mds_roar_mark_dir_entry(st, pos);
        }
        mds_roar_smeta_t* sw = mds_roar_sm(st);
        if (sw->total_card > 0u)
            sw->total_card--;
        roar_store_mark_meta_dirty(st);
        if (out_removed)
            *out_removed = 1;
        return ROAR_OK;
    }

    if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
        uint32_t pid = d->u.ext.part_id;
        uint32_t off = d->u.ext.byte_off;
        uint8_t cls = d->cls;
        uint32_t nr = d->u.ext.nruns;
        uint32_t max_runs = mds_roar_cls_bytes(cls) >> 2;
        void* pbase = NULL;
        int rc = roar_part_acquire_rw(st, pid, &pbase);
        if (rc != ROAR_OK)
            return rc;
        mds_roar_run_t* runs = (mds_roar_run_t*)(void*)((uint8_t*)pbase + off);
        int res = mds_roar_runs_remove(runs, &nr, max_runs, lo);
        if (res == 0) {
            roar_part_release_rw(st, pid, 0);
            return ROAR_OK;
        }
        if (res == 1) {
            if (nr == 0u) {
                roar_part_release_rw(st, pid, 1);
                mds_roar_erase_dir(st, pos);
            } else if (nr <= MDS_ROAR_INLINE_RUN_MAX) {
                mds_roar_run_t inl_r[MDS_ROAR_INLINE_RUN_MAX];
                memcpy(inl_r, runs, (size_t)nr * sizeof(mds_roar_run_t));
                roar_part_release_rw(st, pid, 1);
                d = &mds_roar_dir(st)[pos];
                memset(d->u.inl, 0, sizeof(d->u.inl));
                for (uint32_t r = 0u; r < nr; r++) {
                    d->u.inl[r * 2u] = inl_r[r].start;
                    d->u.inl[r * 2u + 1u] = inl_r[r].len_m1;
                }
                d->kind = MDS_ROAR_KIND_INLINE_RUN;
                d->cls = (uint8_t)nr;
                d->card--;
                mds_roar_mark_dir_entry(st, pos);
                mds_roar_free_slot(st, pid, off, cls);
            } else {
                roar_part_release_rw(st, pid, 1);
                d = &mds_roar_dir(st)[pos];
                d->u.ext.nruns = nr;
                d->card--;
                mds_roar_mark_dir_entry(st, pos);
            }
        } else {
            mds_roar_run_t rbuf[MDS_ROAR_RUN_MAX + 1u];
            memcpy(rbuf, runs, (size_t)nr * sizeof(mds_roar_run_t));
            roar_part_release_rw(st, pid, 0);
            if (nr < MDS_ROAR_RUN_MAX) {
                (void)mds_roar_runs_remove(rbuf, &nr, MDS_ROAR_RUN_MAX + 1u, lo);
                uint8_t ncls = (uint8_t)(cls + 1u);
                uint32_t npid = ROAR_INVALID_ID, noff = 0u;
                rc = mds_roar_alloc_slot(st, ncls, &npid, &noff);
                if (rc != ROAR_OK)
                    return rc;
                void* nbase = NULL;
                rc = roar_part_acquire_rw(st, npid, &nbase);
                if (rc != ROAR_OK) {
                    mds_roar_free_slot(st, npid, noff, ncls);
                    return rc;
                }
                memcpy((uint8_t*)nbase + noff, rbuf, (size_t)nr * sizeof(mds_roar_run_t));
                roar_part_release_rw(st, npid, 1);
                d = &mds_roar_dir(st)[pos];
                d->cls = ncls;
                d->card--;
                d->u.ext.part_id = npid;
                d->u.ext.byte_off = noff;
                d->u.ext.nruns = nr;
                mds_roar_mark_dir_entry(st, pos);
                mds_roar_free_slot(st, pid, off, cls);
            } else {
                uint64_t bm[MDS_ROAR_BITMAP_WORDS];
                rc = mds_roar_read_container_as_bm(st, d, bm);
                if (rc != ROAR_OK)
                    return rc;
                bm[lo >> 6] &= ~(1ull << (lo & 63u));
                rc = mds_roar_write_bm_optimal(st, &mds_roar_dir(st)[pos], bm, d->card - 1u, 1);
                if (rc != ROAR_OK)
                    return rc;
                mds_roar_mark_dir_entry(st, pos);
            }
        }
        mds_roar_smeta_t* sw = mds_roar_sm(st);
        if (sw->total_card > 0u)
            sw->total_card--;
        roar_store_mark_meta_dirty(st);
        if (out_removed)
            *out_removed = 1;
        return ROAR_OK;
    }

    // MDS_ROAR_KIND_EXT_BITMAP
    void* pbase = NULL;
    int rc = roar_part_acquire_rw(st, d->u.ext.part_id, &pbase);
    if (rc != ROAR_OK)
        return rc;
    uint64_t* bm = (uint64_t*)(void*)((uint8_t*)pbase + d->u.ext.byte_off);
    uint64_t bit = 1ull << (lo & 63u);
    int removed = 0;
    if ((bm[lo >> 6] & bit) != 0u) {
        bm[lo >> 6] &= ~bit;
        if (d->card > 0u)
            d->card--;
        removed = 1;
        if (d->card <= MDS_ROAR_ARRAY_MAX) {
            uint32_t got = mds_roar_demote_bm_to_arr((void*)bm, d->card);
            if (got != d->card) {
                roar_part_release_rw(st, d->u.ext.part_id, 1);
                return ROAR_ERR_CORRUPT;
            }
            d->kind = MDS_ROAR_KIND_EXT_ARR;
            d->u.ext.nruns = 0u;
        }
    }
    uint32_t nc = d->card;
    roar_part_release_rw(st, d->u.ext.part_id, removed);
    if (removed) {
        if (nc == 0u)
            mds_roar_erase_dir(st, pos);
        else
            mds_roar_mark_dir_entry(st, pos);
        mds_roar_smeta_t* sw = mds_roar_sm(st);
        if (sw->total_card > 0u)
            sw->total_card--;
        roar_store_mark_meta_dirty(st);
        if (out_removed)
            *out_removed = 1;
    }
    return ROAR_OK;
}

int mds_roar_has(roar_store_t* st, uint32_t x, int* out_has)
{
    if (!st || !out_has)
        return ROAR_ERR_INVALID;
    *out_has = 0;
    const mds_roar_smeta_t* sm = mds_roar_sm_const(st);
    uint16_t hi = (uint16_t)(x >> 16);
    uint16_t lo = (uint16_t)(x & 0xFFFFu);
    uint32_t pos = 0u;
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    if (!mds_roar_find_hi(dir, sm->num_containers, hi, &pos))
        return ROAR_OK;

    const mds_roar_dir_t* d = &dir[pos];
    if (!mds_roar_dir_valid(st, d))
        return ROAR_ERR_CORRUPT;
    if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
        uint32_t idx = mds_roar_arr_lb(d->u.inl, d->card, lo);
        *out_has = (idx < d->card && d->u.inl[idx] == lo) ? 1 : 0;
        return ROAR_OK;
    }
    if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
        for (uint32_t r = 0u; r < d->cls; r++) {
            uint32_t s = d->u.inl[r * 2u];
            if (lo < s)
                break;
            if (lo <= s + d->u.inl[r * 2u + 1u]) {
                *out_has = 1;
                break;
            }
        }
        return ROAR_OK;
    }
    const void* pbase = NULL;
    int rc = roar_part_acquire_ro(st, d->u.ext.part_id, &pbase);
    if (rc != ROAR_OK)
        return rc;
    const void* slot = (const uint8_t*)pbase + d->u.ext.byte_off;
    if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
        const uint16_t* arr = (const uint16_t*)slot;
        uint32_t idx = mds_roar_arr_lb(arr, d->card, lo);
        *out_has = (idx < d->card && arr[idx] == lo) ? 1 : 0;
    } else if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
        *out_has = mds_roar_runs_has((const mds_roar_run_t*)slot, d->u.ext.nruns, lo);
    } else {
        const uint64_t* bm = (const uint64_t*)slot;
        *out_has = ((bm[lo >> 6] >> (lo & 63u)) & 1ull) ? 1 : 0;
    }
    roar_part_release_ro(st, d->u.ext.part_id);
    return ROAR_OK;
}

int mds_roar_add_range(roar_store_t* st, uint64_t lo, uint64_t hi)
{
    if (!st || hi > 0x100000000ull || lo > 0x100000000ull)
        return ROAR_ERR_INVALID;
    if (roar_store_is_readonly(st))
        return ROAR_ERR_RDONLY;
    if (lo >= hi)
        return ROAR_OK;

    uint32_t h0 = (uint32_t)(lo >> 16);
    uint32_t h1 = (uint32_t)((hi - 1ull) >> 16);
    uint64_t bm[MDS_ROAR_BITMAP_WORDS];
    for (uint32_t h = h0; h <= h1; h++) {
        uint32_t l0 = (h == h0) ? (uint32_t)(lo & 0xFFFFu) : 0u;
        uint32_t l1 = (h == h1) ? (uint32_t)((hi - 1ull) & 0xFFFFu) : 0xFFFFu;
        mds_roar_smeta_t* sm = mds_roar_sm(st);
        uint32_t pos = 0u;
        int found = mds_roar_find_hi(mds_roar_dir_const(st), sm->num_containers, (uint16_t)h, &pos);
        if (!found) {
            // Single contiguous range fits directly in KIND_INLINE_RUN (0 data partitions!)
            mds_roar_dir_t ent;
            memset(&ent, 0, sizeof(ent));
            ent.hi = (uint16_t)h;
            uint32_t card = (l1 - l0) + 1u;
            if (card <= MDS_ROAR_INLINE_ARR_MAX) {
                ent.kind = MDS_ROAR_KIND_INLINE_ARR;
                ent.cls = 0u;
                ent.card = card;
                for (uint32_t k = 0u; k < card; k++)
                    ent.u.inl[k] = (uint16_t)(l0 + k);
            } else {
                ent.kind = MDS_ROAR_KIND_INLINE_RUN;
                ent.cls = 1u;
                ent.card = card;
                ent.u.inl[0] = (uint16_t)l0;
                ent.u.inl[1] = (uint16_t)(l1 - l0);
            }
            int rc = mds_roar_insert_dir(st, pos, &ent);
            if (rc != ROAR_OK)
                return rc;
            mds_roar_sm(st)->total_card += card;
        } else {
            mds_roar_dir_t* d = &mds_roar_dir(st)[pos];
            uint32_t old_card = d->card;
            if (l0 == 0u && l1 == 0xFFFFu) {
                int had_ext = mds_roar_is_ext(d->kind);
                uint32_t opid = had_ext ? d->u.ext.part_id : ROAR_INVALID_ID;
                uint32_t ooff = had_ext ? d->u.ext.byte_off : 0u;
                uint8_t ocls = had_ext ? d->cls : 0u;
                memset(d->u.inl, 0, sizeof(d->u.inl));
                d->kind = MDS_ROAR_KIND_INLINE_RUN;
                d->cls = 1u;
                d->card = 65536u;
                d->u.inl[0] = 0u;
                d->u.inl[1] = 65535u;
                mds_roar_mark_dir_entry(st, pos);
                if (had_ext)
                    mds_roar_free_slot(st, opid, ooff, ocls);
                mds_roar_sm(st)->total_card += (uint64_t)(65536u - old_card);
                continue;
            }
            int rc = mds_roar_read_container_as_bm(st, d, bm);
            if (rc != ROAR_OK)
                return rc;
            mds_roar_bm_set_range(bm, l0, l1, 1);
            uint32_t new_card = mds_roar_bm_card(bm);
            int had_ext = mds_roar_is_ext(d->kind);
            rc = mds_roar_write_bm_optimal(st, d, bm, new_card, had_ext);
            if (rc != ROAR_OK)
                return rc;
            mds_roar_mark_dir_entry(st, pos);
            mds_roar_smeta_t* sw = mds_roar_sm(st);
            if (new_card >= old_card)
                sw->total_card += (uint64_t)(new_card - old_card);
            else {
                uint64_t diff = (uint64_t)(old_card - new_card);
                sw->total_card = (sw->total_card >= diff) ? (sw->total_card - diff) : 0u;
            }
        }
    }
    roar_store_mark_meta_dirty(st);
    return ROAR_OK;
}

int mds_roar_remove_range(roar_store_t* st, uint64_t lo, uint64_t hi)
{
    if (!st || hi > 0x100000000ull || lo > 0x100000000ull)
        return ROAR_ERR_INVALID;
    if (roar_store_is_readonly(st))
        return ROAR_ERR_RDONLY;
    if (lo >= hi)
        return ROAR_OK;

    uint32_t h0 = (uint32_t)(lo >> 16);
    uint32_t h1 = (uint32_t)((hi - 1ull) >> 16);
    uint64_t bm[MDS_ROAR_BITMAP_WORDS];
    for (uint32_t h = h0; h <= h1; h++) {
        uint32_t l0 = (h == h0) ? (uint32_t)(lo & 0xFFFFu) : 0u;
        uint32_t l1 = (h == h1) ? (uint32_t)((hi - 1ull) & 0xFFFFu) : 0xFFFFu;
        mds_roar_smeta_t* sm = mds_roar_sm(st);
        uint32_t pos = 0u;
        if (!mds_roar_find_hi(mds_roar_dir_const(st), sm->num_containers, (uint16_t)h, &pos))
            continue;
        mds_roar_dir_t* d = &mds_roar_dir(st)[pos];
        uint32_t old_card = d->card;
        if (l0 == 0u && l1 == 0xFFFFu) {
            mds_roar_erase_dir(st, pos);
            mds_roar_smeta_t* sw = mds_roar_sm(st);
            sw->total_card = (sw->total_card >= old_card) ? (sw->total_card - old_card) : 0u;
            continue;
        }
        int rc = mds_roar_read_container_as_bm(st, d, bm);
        if (rc != ROAR_OK)
            return rc;
        mds_roar_bm_set_range(bm, l0, l1, 0);
        uint32_t new_card = mds_roar_bm_card(bm);
        if (new_card == 0u) {
            mds_roar_erase_dir(st, pos);
        } else {
            int had_ext = mds_roar_is_ext(d->kind);
            rc = mds_roar_write_bm_optimal(st, d, bm, new_card, had_ext);
            if (rc != ROAR_OK)
                return rc;
            mds_roar_mark_dir_entry(st, pos);
        }
        mds_roar_smeta_t* sw = mds_roar_sm(st);
        if (old_card >= new_card) {
            uint64_t diff = (uint64_t)(old_card - new_card);
            sw->total_card = (sw->total_card >= diff) ? (sw->total_card - diff) : 0u;
        } else {
            sw->total_card += (uint64_t)(new_card - old_card);
        }
    }
    roar_store_mark_meta_dirty(st);
    return ROAR_OK;
}

int mds_roar_rank(roar_store_t* st, uint32_t x, uint64_t* out_rank)
{
    if (!st || !out_rank)
        return ROAR_ERR_INVALID;
    const mds_roar_smeta_t* sm = mds_roar_sm_const(st);
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    uint16_t hi = (uint16_t)(x >> 16);
    uint16_t lo = (uint16_t)(x & 0xFFFFu);
    uint64_t r = 0u;
    for (uint32_t i = 0u; i < sm->num_containers; i++) {
        if (dir[i].hi < hi) {
            r += dir[i].card;
            continue;
        }
        if (dir[i].hi > hi)
            break;
        const mds_roar_dir_t* d = &dir[i];
        if (!mds_roar_dir_valid(st, d))
            return ROAR_ERR_CORRUPT;
        if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
            uint32_t idx = mds_roar_arr_lb(d->u.inl, d->card, lo);
            if (idx < d->card && d->u.inl[idx] == lo)
                idx++;
            r += idx;
            break;
        }
        if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
            for (uint32_t k = 0u; k < d->cls; k++) {
                uint32_t s = d->u.inl[k * 2u];
                if (s > lo)
                    break;
                uint32_t e = s + d->u.inl[k * 2u + 1u];
                if (e <= lo) {
                    r += (uint64_t)d->u.inl[k * 2u + 1u] + 1u;
                } else {
                    r += (uint64_t)(lo - s) + 1u;
                    break;
                }
            }
            break;
        }
        const void* pbase = NULL;
        int rc = roar_part_acquire_ro(st, d->u.ext.part_id, &pbase);
        if (rc != ROAR_OK)
            return rc;
        const void* slot = (const uint8_t*)pbase + d->u.ext.byte_off;
        if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
            const uint16_t* arr = (const uint16_t*)slot;
            uint32_t idx = mds_roar_arr_lb(arr, d->card, lo);
            if (idx < d->card && arr[idx] == lo)
                idx++;
            r += idx;
        } else if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
            r += mds_roar_runs_rank((const mds_roar_run_t*)slot, d->u.ext.nruns, lo);
        } else {
            const uint64_t* bm = (const uint64_t*)slot;
            uint32_t w = lo >> 6;
            for (uint32_t j = 0u; j < w; j++)
                r += mds_popcnt64(bm[j]);
            uint64_t mask = (~0ull) >> (63u - (lo & 63u));
            r += mds_popcnt64(bm[w] & mask);
        }
        roar_part_release_ro(st, d->u.ext.part_id);
        break;
    }
    *out_rank = r;
    return ROAR_OK;
}

int mds_roar_select(roar_store_t* st, uint64_t idx, uint32_t* out_val, int* out_found)
{
    if (!st || !out_val || !out_found)
        return ROAR_ERR_INVALID;
    *out_found = 0;
    const mds_roar_smeta_t* sm = mds_roar_sm_const(st);
    if (idx >= sm->total_card)
        return ROAR_OK;
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    uint64_t rem = idx;
    for (uint32_t i = 0u; i < sm->num_containers; i++) {
        const mds_roar_dir_t* d = &dir[i];
        if (rem >= d->card) {
            rem -= d->card;
            continue;
        }
        if (!mds_roar_dir_valid(st, d))
            return ROAR_ERR_CORRUPT;
        uint32_t base = (uint32_t)d->hi << 16;
        if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
            *out_val = base | d->u.inl[rem];
            *out_found = 1;
            return ROAR_OK;
        }
        if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
            for (uint32_t r = 0u; r < d->cls; r++) {
                uint32_t len = (uint32_t)d->u.inl[r * 2u + 1u] + 1u;
                if (rem < len) {
                    *out_val = base | (uint32_t)(d->u.inl[r * 2u] + rem);
                    *out_found = 1;
                    return ROAR_OK;
                }
                rem -= len;
            }
            return ROAR_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = roar_part_acquire_ro(st, d->u.ext.part_id, &pbase);
        if (rc != ROAR_OK)
            return rc;
        const void* slot = (const uint8_t*)pbase + d->u.ext.byte_off;
        if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
            *out_val = base | ((const uint16_t*)slot)[rem];
            *out_found = 1;
        } else if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
            *out_val = base | mds_roar_runs_select((const mds_roar_run_t*)slot, d->u.ext.nruns, (uint32_t)rem);
            *out_found = 1;
        } else {
            const uint64_t* bm = (const uint64_t*)slot;
            for (uint32_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++) {
                uint32_t pc = mds_popcnt64(bm[w]);
                if (rem >= pc) {
                    rem -= pc;
                    continue;
                }
                uint64_t x = bm[w];
                while (rem > 0u) {
                    x &= x - 1ull;
                    rem--;
                }
                *out_val = base | (w << 6) | mds_ctz64(x);
                *out_found = 1;
                break;
            }
        }
        roar_part_release_ro(st, d->u.ext.part_id);
        return ROAR_OK;
    }
    return ROAR_OK;
}

int mds_roar_range_card(roar_store_t* st, uint64_t lo, uint64_t hi, uint64_t* out_card)
{
    if (!st || !out_card || lo > 0x100000000ull || hi > 0x100000000ull)
        return ROAR_ERR_INVALID;
    if (lo >= hi) {
        *out_card = 0u;
        return ROAR_OK;
    }
    uint64_t rhi = 0u, rlo = 0u;
    int rc = mds_roar_rank(st, (uint32_t)(hi - 1ull), &rhi);
    if (rc != ROAR_OK)
        return rc;
    if (lo > 0u) {
        rc = mds_roar_rank(st, (uint32_t)(lo - 1ull), &rlo);
        if (rc != ROAR_OK)
            return rc;
    }
    *out_card = rhi - rlo;
    return ROAR_OK;
}

int mds_roar_min(roar_store_t* st, uint32_t* out_val, int* out_found)
{
    return mds_roar_select(st, 0u, out_val, out_found);
}

int mds_roar_max(roar_store_t* st, uint32_t* out_val, int* out_found)
{
    if (!st || !out_val || !out_found)
        return ROAR_ERR_INVALID;
    *out_found = 0;
    const mds_roar_smeta_t* sm = mds_roar_sm_const(st);
    if (sm->total_card == 0u || sm->num_containers == 0u)
        return ROAR_OK;
    const mds_roar_dir_t* d = &mds_roar_dir_const(st)[sm->num_containers - 1u];
    if (!mds_roar_dir_valid(st, d))
        return ROAR_ERR_CORRUPT;
    uint32_t base = (uint32_t)d->hi << 16;
    if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
        *out_val = base | d->u.inl[d->card - 1u];
        *out_found = 1;
        return ROAR_OK;
    }
    if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
        uint32_t lr = (uint32_t)(d->cls - 1u);
        *out_val = base | (uint32_t)(d->u.inl[lr * 2u] + d->u.inl[lr * 2u + 1u]);
        *out_found = 1;
        return ROAR_OK;
    }
    const void* pbase = NULL;
    int rc = roar_part_acquire_ro(st, d->u.ext.part_id, &pbase);
    if (rc != ROAR_OK)
        return rc;
    const void* slot = (const uint8_t*)pbase + d->u.ext.byte_off;
    if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
        *out_val = base | ((const uint16_t*)slot)[d->card - 1u];
        *out_found = 1;
    } else if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
        const mds_roar_run_t* last = &((const mds_roar_run_t*)slot)[d->u.ext.nruns - 1u];
        uint32_t end_v = (uint32_t)last->start + (uint32_t)last->len_m1;
        if (end_v > 65535u) {
            roar_part_release_ro(st, d->u.ext.part_id);
            return ROAR_ERR_CORRUPT;
        }
        *out_val = base | end_v;
        *out_found = 1;
    } else {
        const uint64_t* bm = (const uint64_t*)slot;
        for (uint32_t w = MDS_ROAR_BITMAP_WORDS; w-- > 0u;) {
            if (bm[w] != 0ull) {
                *out_val = base | (w << 6) | (63u - mds_clz64(bm[w]));
                *out_found = 1;
                break;
            }
        }
    }
    roar_part_release_ro(st, d->u.ext.part_id);
    return ROAR_OK;
}

int mds_roar_clear(roar_store_t* st)
{
    if (!st)
        return ROAR_ERR_INVALID;
    if (roar_store_is_readonly(st))
        return ROAR_ERR_RDONLY;
    uint32_t pc = roar_store_part_count(st);
    for (uint32_t p = 0u; p < pc; p++)
        (void)roar_part_free(st, p);
    mds_roar_smeta_t* sm = mds_roar_sm(st);
    sm->num_containers = 0u;
    sm->alloc_parts = 0u;
    sm->bump_pid = ROAR_INVALID_ID;
    sm->bump_off = 0u;
    sm->total_card = 0u;
    sm->live_ext_bytes = 0u;
    sm->dead_ext_bytes = 0u;
    for (uint32_t c = 0u; c < MDS_ROAR_NUM_CLASSES; c++) {
        sm->free_pid[c] = ROAR_INVALID_ID;
        sm->free_off[c] = 0u;
    }
    int rc = roar_store_routing_resize(st, sizeof(mds_roar_rt_hdr_t) + 32u * sizeof(mds_roar_dir_t));
    if (rc != ROAR_OK)
        return rc;
    mds_roar_rt_hdr_t* rh = mds_roar_rth(st);
    rh->magic = MDS_ROAR_RT_MAGIC;
    rh->num_containers = 0u;
    rh->dir_cap = 32u;
    rh->flags = 0u;
    roar_store_mark_routing_dirty(st, 0u, sizeof(mds_roar_rt_hdr_t));
    roar_store_mark_meta_dirty(st);
    return ROAR_OK;
}

static int mds_roar_push_pid(uint32_t** arr, uint32_t* cnt, uint32_t* cap, uint32_t pid)
{
    if (*cnt == *cap) {
        uint32_t ncap = *cap ? (*cap << 1) : 16u;
        if (ncap < *cap || ncap > 0x3FFFFFFFu)
            return ROAR_ERR_OOM;
        uint32_t* np = (uint32_t*)realloc(*arr, (size_t)ncap * sizeof(uint32_t));
        if (!np)
            return ROAR_ERR_OOM;
        *arr = np;
        *cap = ncap;
    }
    (*arr)[(*cnt)++] = pid;
    return ROAR_OK;
}

int mds_roar_compact(roar_store_t* st)
{
    if (!st)
        return ROAR_ERR_INVALID;
    if (roar_store_is_readonly(st))
        return ROAR_ERR_RDONLY;

    const mds_roar_smeta_t* smc = mds_roar_sm_const(st);
    uint32_t nc = smc->num_containers;
    if (nc == 0u)
        return mds_roar_clear(st);

    uint32_t old_pc = roar_store_part_count(st);
    uint8_t* old_live = old_pc ? (uint8_t*)calloc(old_pc, 1u) : NULL;
    if (old_pc && !old_live)
        return ROAR_ERR_OOM;
    for (uint32_t p = 0u; p < old_pc; p++) {
        const roar_part_entry_t* pe = roar_store_part_entry_const(st, p);
        if (pe && (pe->flags & ROAR_PART_FREE) == 0u)
            old_live[p] = 1u;
    }

    size_t dir_bytes = (size_t)nc * sizeof(mds_roar_dir_t);
    mds_roar_dir_t* old_dir = (mds_roar_dir_t*)malloc(dir_bytes);
    mds_roar_dir_t* new_dir = (mds_roar_dir_t*)malloc(dir_bytes);
    if (!old_dir || !new_dir) {
        free(old_live);
        free(old_dir);
        free(new_dir);
        return ROAR_ERR_OOM;
    }
    memcpy(old_dir, mds_roar_dir_const(st), dir_bytes);

    uint32_t psize = roar_store_part_size(st);
    uint32_t new_bump_pid = ROAR_INVALID_ID;
    uint32_t new_bump_off = 0u;
    uint32_t new_alloc_parts = 0u;
    uint64_t new_live_bytes = 0u;
    uint32_t* new_pids = NULL;
    uint32_t new_pids_cnt = 0u;
    uint32_t new_pids_cap = 0u;

    uint64_t bm[MDS_ROAR_BITMAP_WORDS];
    int rc = ROAR_OK;

    for (uint32_t i = 0u; i < nc && rc == ROAR_OK; i++) {
        const mds_roar_dir_t* od = &old_dir[i];
        if (!mds_roar_is_ext(od->kind)) {
            new_dir[i] = *od;
            continue;
        }
        rc = mds_roar_read_container_as_bm(st, od, bm);
        if (rc != ROAR_OK)
            break;
        uint32_t card = od->card;
        mds_roar_dir_t nd;
        memset(&nd, 0, sizeof(nd));
        nd.hi = od->hi;
        nd.card = card;

        if (card <= MDS_ROAR_INLINE_ARR_MAX) {
            mds_roar_bitmap_to_array_buf(bm, nd.u.inl, card);
            nd.kind = MDS_ROAR_KIND_INLINE_ARR;
            new_dir[i] = nd;
            continue;
        }
        uint32_t nruns = mds_roar_bm_count_runs(bm);
        if (nruns >= 1u && nruns <= MDS_ROAR_INLINE_RUN_MAX) {
            mds_roar_run_t runs[MDS_ROAR_INLINE_RUN_MAX];
            (void)mds_roar_bm_extract_runs(bm, runs, MDS_ROAR_INLINE_RUN_MAX);
            for (uint32_t r = 0u; r < nruns; r++) {
                nd.u.inl[r * 2u] = runs[r].start;
                nd.u.inl[r * 2u + 1u] = runs[r].len_m1;
            }
            nd.kind = MDS_ROAR_KIND_INLINE_RUN;
            nd.cls = (uint8_t)nruns;
            new_dir[i] = nd;
            continue;
        }

        uint8_t wkind = MDS_ROAR_KIND_EXT_BITMAP;
        uint32_t wbytes = MDS_ROAR_BITMAP_BYTES;
        if (card <= MDS_ROAR_ARRAY_MAX && card * 2u < wbytes) {
            wkind = MDS_ROAR_KIND_EXT_ARR;
            wbytes = card * 2u;
        }
        if (nruns >= 1u && nruns <= MDS_ROAR_RUN_MAX && nruns * 4u < wbytes) {
            wkind = MDS_ROAR_KIND_EXT_RUN;
            wbytes = nruns * 4u;
        }
        uint8_t wcls = mds_roar_bytes_cls(wbytes);
        uint32_t sb = mds_roar_cls_bytes(wcls);

        if (new_bump_pid == ROAR_INVALID_ID || new_bump_off + sb > psize) {
            uint32_t pid = ROAR_INVALID_ID;
            rc = roar_part_alloc(st, ROAR_PART_ACTIVE, &pid);
            if (rc != ROAR_OK)
                break;
            if (mds_roar_push_pid(&new_pids, &new_pids_cnt, &new_pids_cap, pid) != ROAR_OK) {
                (void)roar_part_free(st, pid);
                rc = ROAR_ERR_OOM;
                break;
            }
            void* pbase = NULL;
            rc = roar_part_acquire_rw(st, pid, &pbase);
            if (rc != ROAR_OK)
                break;
            roar_dpart_hdr_init((roar_dpart_hdr_t*)pbase, pid, ROAR_KIND_ROARING, MDS_ROAR_DPART_HDR_OFF);
            roar_part_set_used(st, pid, MDS_ROAR_DPART_HDR_OFF);
            roar_part_release_rw(st, pid, 1);
            new_bump_pid = pid;
            new_bump_off = MDS_ROAR_DPART_HDR_OFF;
            new_alloc_parts++;
        }

        uint32_t off = new_bump_off;
        uint32_t end_off = off + sb;
        void* pbase = NULL;
        rc = roar_part_acquire_rw(st, new_bump_pid, &pbase);
        if (rc != ROAR_OK)
            break;
        roar_dpart_hdr_t* dh = (roar_dpart_hdr_t*)pbase;
        void* slot = (uint8_t*)pbase + off;
        if (wkind == MDS_ROAR_KIND_EXT_BITMAP)
            memcpy(slot, bm, MDS_ROAR_BITMAP_BYTES);
        else if (wkind == MDS_ROAR_KIND_EXT_ARR)
            mds_roar_bitmap_to_array_buf(bm, (uint16_t*)slot, card);
        else
            (void)mds_roar_bm_extract_runs(bm, (mds_roar_run_t*)slot, nruns);
        if (end_off > dh->used_bytes) {
            dh->used_bytes = end_off;
            roar_part_set_used(st, new_bump_pid, end_off);
        }
        roar_part_release_rw(st, new_bump_pid, 1);

        new_bump_off = end_off;
        new_live_bytes += sb;
        nd.kind = wkind;
        nd.cls = wcls;
        nd.u.ext.part_id = new_bump_pid;
        nd.u.ext.byte_off = off;
        nd.u.ext.nruns = (wkind == MDS_ROAR_KIND_EXT_RUN) ? nruns : 0u;
        new_dir[i] = nd;
    }

    if (rc == ROAR_OK) {
        uint32_t dcap = nc < 32u ? 32u : nc;
        rc = roar_store_routing_resize(st, sizeof(mds_roar_rt_hdr_t) + (size_t)dcap * sizeof(mds_roar_dir_t));
        if (rc == ROAR_OK) {
            mds_roar_rt_hdr_t* rh = mds_roar_rth(st);
            rh->magic = MDS_ROAR_RT_MAGIC;
            rh->num_containers = nc;
            rh->dir_cap = dcap;
            rh->flags = 0u;
            memcpy(mds_roar_dir(st), new_dir, dir_bytes);
            roar_store_mark_routing_dirty(st, 0u, sizeof(mds_roar_rt_hdr_t) + dir_bytes);

            mds_roar_smeta_t* sm = mds_roar_sm(st);
            sm->alloc_parts = new_alloc_parts;
            sm->bump_pid = new_bump_pid;
            sm->bump_off = new_bump_off;
            sm->live_ext_bytes = new_live_bytes;
            sm->dead_ext_bytes = 0u;
            for (uint32_t c = 0u; c < MDS_ROAR_NUM_CLASSES; c++) {
                sm->free_pid[c] = ROAR_INVALID_ID;
                sm->free_off[c] = 0u;
            }
            roar_store_mark_meta_dirty(st);
            for (uint32_t p = 0u; p < old_pc; p++) {
                if (old_live[p])
                    (void)roar_part_free(st, p);
            }
        }
    }
    if (rc != ROAR_OK) {
        for (uint32_t i = 0u; i < new_pids_cnt; i++)
            (void)roar_part_free(st, new_pids[i]);
    }
    free(new_pids);
    free(old_live);
    free(old_dir);
    free(new_dir);
    return rc;
}

int mds_roar_to_array(roar_store_t* st, uint32_t** out_arr, size_t* out_n)
{
    if (!st || !out_arr || !out_n)
        return ROAR_ERR_INVALID;
    *out_arr = NULL;
    *out_n = 0u;
    const mds_roar_smeta_t* sm = mds_roar_sm_const(st);
    if (sm->total_card == 0u)
        return ROAR_OK;
    if (sm->total_card > (1ull << 28))
        return ROAR_ERR_FULL;
    size_t cap = (size_t)sm->total_card;
    if (cap > SIZE_MAX / sizeof(uint32_t))
        return ROAR_ERR_OOM;
    uint32_t* arr = (uint32_t*)malloc(cap * sizeof(uint32_t));
    if (!arr)
        return ROAR_ERR_OOM;

    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    size_t pos = 0u;
    for (uint32_t i = 0u; i < sm->num_containers; i++) {
        const mds_roar_dir_t* d = &dir[i];
        if (!mds_roar_dir_valid(st, d)) {
            free(arr);
            return ROAR_ERR_CORRUPT;
        }
        uint32_t base = (uint32_t)d->hi << 16;
        if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
            for (uint32_t k = 0u; k < d->card; k++) {
                if (pos >= cap) {
                    free(arr);
                    return ROAR_ERR_CORRUPT;
                }
                arr[pos++] = base | d->u.inl[k];
            }
            continue;
        }
        if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
            for (uint32_t r = 0u; r < d->cls; r++) {
                uint32_t s = d->u.inl[r * 2u];
                uint32_t e = s + d->u.inl[r * 2u + 1u];
                for (uint32_t v = s; v <= e; v++) {
                    if (pos >= cap) {
                        free(arr);
                        return ROAR_ERR_CORRUPT;
                    }
                    arr[pos++] = base | v;
                }
            }
            continue;
        }
        const void* pbase = NULL;
        int rc = roar_part_acquire_ro(st, d->u.ext.part_id, &pbase);
        if (rc != ROAR_OK) {
            free(arr);
            return rc;
        }
        const void* slot = (const uint8_t*)pbase + d->u.ext.byte_off;
        if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
            const uint16_t* a = (const uint16_t*)slot;
            for (uint32_t k = 0u; k < d->card; k++) {
                if (pos >= cap) {
                    roar_part_release_ro(st, d->u.ext.part_id);
                    free(arr);
                    return ROAR_ERR_CORRUPT;
                }
                arr[pos++] = base | a[k];
            }
        } else if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
            const mds_roar_run_t* runs = (const mds_roar_run_t*)slot;
            for (uint32_t r = 0u; r < d->u.ext.nruns; r++) {
                uint32_t s = runs[r].start;
                uint32_t e = s + runs[r].len_m1;
                if (e > 65535u) {
                    roar_part_release_ro(st, d->u.ext.part_id);
                    free(arr);
                    return ROAR_ERR_CORRUPT;
                }
                for (uint32_t v = s; v <= e; v++) {
                    if (pos >= cap) {
                        roar_part_release_ro(st, d->u.ext.part_id);
                        free(arr);
                        return ROAR_ERR_CORRUPT;
                    }
                    arr[pos++] = base | v;
                }
            }
        } else {
            const uint64_t* bm = (const uint64_t*)slot;
            for (uint32_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++) {
                uint64_t x = bm[w];
                while (x) {
                    if (pos >= cap) {
                        roar_part_release_ro(st, d->u.ext.part_id);
                        free(arr);
                        return ROAR_ERR_CORRUPT;
                    }
                    arr[pos++] = base | (w << 6) | mds_ctz64(x);
                    x &= x - 1ull;
                }
            }
        }
        roar_part_release_ro(st, d->u.ext.part_id);
    }
    *out_arr = arr;
    *out_n = pos;
    return ROAR_OK;
}

int mds_roar_scan(roar_store_t* st, uint32_t lo, uint32_t hi, int has_after, uint32_t after, size_t limit,
    uint32_t* out_vals, size_t* out_n, int* out_has_more, uint32_t* out_next)
{
    if (!st || !out_n || !out_has_more)
        return ROAR_ERR_INVALID;
    *out_n = 0u;
    *out_has_more = 0;
    if (out_next)
        *out_next = 0u;
    if (limit == 0u || lo > hi)
        return ROAR_OK;
    if (has_after) {
        if (after >= hi || after == UINT32_MAX)
            return ROAR_OK;
        if (after + 1u > lo)
            lo = after + 1u;
    }

    const mds_roar_smeta_t* sm = mds_roar_sm_const(st);
    const mds_roar_dir_t* dir = mds_roar_dir_const(st);
    uint16_t hi_lo = (uint16_t)(lo >> 16);
    uint16_t hi_hi = (uint16_t)(hi >> 16);
    uint32_t pos = 0u;
    (void)mds_roar_find_hi(dir, sm->num_containers, hi_lo, &pos);

    size_t cnt = 0u;
    for (uint32_t i = pos; i < sm->num_containers; i++) {
        const mds_roar_dir_t* d = &dir[i];
        if (d->hi > hi_hi)
            break;
        if (!mds_roar_dir_valid(st, d))
            return ROAR_ERR_CORRUPT;
        uint32_t base = (uint32_t)d->hi << 16;
        uint16_t min_l = (d->hi == hi_lo) ? (uint16_t)(lo & 0xFFFFu) : 0u;
        uint16_t max_l = (d->hi == hi_hi) ? (uint16_t)(hi & 0xFFFFu) : 0xFFFFu;

        if (d->kind == MDS_ROAR_KIND_INLINE_ARR) {
            uint32_t idx = mds_roar_arr_lb(d->u.inl, d->card, min_l);
            for (; idx < d->card; idx++) {
                if (d->u.inl[idx] > max_l)
                    break;
                if (cnt >= limit) {
                    *out_has_more = 1;
                    *out_n = cnt;
                    return ROAR_OK;
                }
                uint32_t v = base | d->u.inl[idx];
                out_vals[cnt++] = v;
                if (out_next)
                    *out_next = v;
            }
            continue;
        }
        if (d->kind == MDS_ROAR_KIND_INLINE_RUN) {
            for (uint32_t r = 0u; r < d->cls; r++) {
                uint32_t s = d->u.inl[r * 2u];
                uint32_t e = s + d->u.inl[r * 2u + 1u];
                if (e < min_l)
                    continue;
                if (s > max_l)
                    break;
                uint32_t a = s > min_l ? s : min_l;
                uint32_t b = e < max_l ? e : max_l;
                for (uint32_t v0 = a; v0 <= b; v0++) {
                    if (cnt >= limit) {
                        *out_has_more = 1;
                        *out_n = cnt;
                        return ROAR_OK;
                    }
                    uint32_t v = base | v0;
                    out_vals[cnt++] = v;
                    if (out_next)
                        *out_next = v;
                }
            }
            continue;
        }

        const void* pbase = NULL;
        int rc = roar_part_acquire_ro(st, d->u.ext.part_id, &pbase);
        if (rc != ROAR_OK)
            return rc;
        const void* slot = (const uint8_t*)pbase + d->u.ext.byte_off;

        if (d->kind == MDS_ROAR_KIND_EXT_ARR) {
            const uint16_t* a = (const uint16_t*)slot;
            uint32_t idx = mds_roar_arr_lb(a, d->card, min_l);
            for (; idx < d->card; idx++) {
                if (a[idx] > max_l)
                    break;
                if (cnt >= limit) {
                    *out_has_more = 1;
                    roar_part_release_ro(st, d->u.ext.part_id);
                    *out_n = cnt;
                    return ROAR_OK;
                }
                uint32_t v = base | a[idx];
                out_vals[cnt++] = v;
                if (out_next)
                    *out_next = v;
            }
        } else if (d->kind == MDS_ROAR_KIND_EXT_RUN) {
            const mds_roar_run_t* runs = (const mds_roar_run_t*)slot;
            for (uint32_t r = 0u; r < d->u.ext.nruns; r++) {
                uint32_t s = runs[r].start;
                uint32_t e = s + runs[r].len_m1;
                if (e > 65535u) {
                    roar_part_release_ro(st, d->u.ext.part_id);
                    return ROAR_ERR_CORRUPT;
                }
                if (e < min_l)
                    continue;
                if (s > max_l)
                    break;
                uint32_t a = s > min_l ? s : min_l;
                uint32_t b = e < max_l ? e : max_l;
                for (uint32_t v0 = a; v0 <= b; v0++) {
                    if (cnt >= limit) {
                        *out_has_more = 1;
                        roar_part_release_ro(st, d->u.ext.part_id);
                        *out_n = cnt;
                        return ROAR_OK;
                    }
                    uint32_t v = base | v0;
                    out_vals[cnt++] = v;
                    if (out_next)
                        *out_next = v;
                }
            }
        } else {
            const uint64_t* bm = (const uint64_t*)slot;
            uint32_t w0 = min_l >> 6;
            uint32_t w1 = max_l >> 6;
            for (uint32_t w = w0; w <= w1; w++) {
                uint64_t x = bm[w];
                if (w == w0)
                    x &= (~0ull) << (min_l & 63u);
                if (w == w1)
                    x &= (~0ull) >> (63u - (max_l & 63u));
                while (x) {
                    if (cnt >= limit) {
                        *out_has_more = 1;
                        roar_part_release_ro(st, d->u.ext.part_id);
                        *out_n = cnt;
                        return ROAR_OK;
                    }
                    uint32_t v = base | (w << 6) | mds_ctz64(x);
                    out_vals[cnt++] = v;
                    if (out_next)
                        *out_next = v;
                    x &= x - 1ull;
                }
            }
        }
        roar_part_release_ro(st, d->u.ext.part_id);
    }
    *out_n = cnt;
    return ROAR_OK;
}

int mds_roar_binop(roar_store_t* dst, roar_store_t* other, mds_roar_op_t op)
{
    if (!dst || !other)
        return ROAR_ERR_INVALID;
    if (roar_store_is_readonly(dst))
        return ROAR_ERR_RDONLY;
    if (dst == other) {
        if (op == MDS_ROAR_OP_XOR || op == MDS_ROAR_OP_ANDNOT)
            return mds_roar_clear(dst);
        return ROAR_OK;
    }

    const mds_roar_smeta_t* sb = mds_roar_sm_const(other);
    uint32_t nb = sb->num_containers;
    mds_roar_dir_t* db = NULL;
    if (nb > 0u) {
        db = (mds_roar_dir_t*)malloc((size_t)nb * sizeof(mds_roar_dir_t));
        if (!db)
            return ROAR_ERR_OOM;
        memcpy(db, mds_roar_dir_const(other), (size_t)nb * sizeof(mds_roar_dir_t));
    }

    uint64_t ba[MDS_ROAR_BITMAP_WORDS], bb[MDS_ROAR_BITMAP_WORDS];
    int rc = ROAR_OK;

    if (op == MDS_ROAR_OP_AND) {
        mds_roar_smeta_t* sa = mds_roar_sm(dst);
        uint32_t i = 0u;
        while (i < sa->num_containers) {
            mds_roar_dir_t* d = &mds_roar_dir(dst)[i];
            uint32_t j = 0u;
            if (nb == 0u || !db || !mds_roar_find_hi(db, nb, d->hi, &j)) {
                sa->total_card -= d->card;
                mds_roar_erase_dir(dst, i);
                continue;
            }
            rc = mds_roar_read_container_as_bm(dst, d, ba);
            if (rc == ROAR_OK)
                rc = mds_roar_read_container_as_bm(other, &db[j], bb);
            if (rc != ROAR_OK)
                break;
            uint32_t card = 0u;
            for (uint32_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++) {
                ba[w] &= bb[w];
                card += mds_popcnt64(ba[w]);
            }
            uint32_t oldc = d->card;
            if (card == 0u) {
                mds_roar_erase_dir(dst, i);
            } else {
                int had_ext = mds_roar_is_ext(d->kind);
                rc = mds_roar_write_bm_optimal(dst, d, ba, card, had_ext);
                if (rc != ROAR_OK)
                    break;
                mds_roar_mark_dir_entry(dst, i);
                i++;
            }
            sa = mds_roar_sm(dst);
            sa->total_card = sa->total_card - oldc + card;
        }
    } else {
        for (uint32_t j = 0u; j < nb && rc == ROAR_OK; j++) {
            mds_roar_smeta_t* sa = mds_roar_sm(dst);
            uint32_t pos = 0u;
            int found = mds_roar_find_hi(mds_roar_dir_const(dst), sa->num_containers, db[j].hi, &pos);
            if (!found) {
                if (op == MDS_ROAR_OP_ANDNOT)
                    continue;
                if (!mds_roar_is_ext(db[j].kind)) {
                    rc = mds_roar_insert_dir(dst, pos, &db[j]);
                    if (rc != ROAR_OK)
                        break;
                    mds_roar_sm(dst)->total_card += db[j].card;
                    continue;
                }
                rc = mds_roar_read_container_as_bm(other, &db[j], bb);
                if (rc != ROAR_OK)
                    break;
                mds_roar_dir_t ent;
                memset(&ent, 0, sizeof(ent));
                ent.hi = db[j].hi;
                rc = mds_roar_write_bm_optimal(dst, &ent, bb, db[j].card, 0);
                if (rc != ROAR_OK)
                    break;
                rc = mds_roar_insert_dir(dst, pos, &ent);
                if (rc != ROAR_OK) {
                    if (mds_roar_is_ext(ent.kind))
                        mds_roar_free_slot(dst, ent.u.ext.part_id, ent.u.ext.byte_off, ent.cls);
                    break;
                }
                mds_roar_sm(dst)->total_card += db[j].card;
            } else {
                rc = mds_roar_read_container_as_bm(other, &db[j], bb);
                if (rc != ROAR_OK)
                    break;
                mds_roar_dir_t* d = &mds_roar_dir(dst)[pos];
                uint32_t oldc = d->card;
                rc = mds_roar_read_container_as_bm(dst, d, ba);
                if (rc != ROAR_OK)
                    break;
                if (op == MDS_ROAR_OP_OR) {
                    for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                        ba[w] |= bb[w];
                } else if (op == MDS_ROAR_OP_XOR) {
                    for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                        ba[w] ^= bb[w];
                } else {
                    for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                        ba[w] &= ~bb[w];
                }
                uint32_t card = 0u;
                for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                    card += mds_popcnt64(ba[w]);
                if (card == 0u) {
                    mds_roar_erase_dir(dst, pos);
                } else {
                    int had_ext = mds_roar_is_ext(d->kind);
                    rc = mds_roar_write_bm_optimal(dst, d, ba, card, had_ext);
                    if (rc != ROAR_OK)
                        break;
                    mds_roar_mark_dir_entry(dst, pos);
                }
                mds_roar_smeta_t* sw = mds_roar_sm(dst);
                sw->total_card = sw->total_card - oldc + card;
            }
        }
    }

    free(db);
    roar_store_mark_meta_dirty(dst);
    return rc;
}

int mds_roar_binop_card(roar_store_t* a, roar_store_t* b, mds_roar_op_t op, uint64_t* out_card)
{
    if (!a || !b || !out_card)
        return ROAR_ERR_INVALID;
    const mds_roar_smeta_t* sa = mds_roar_sm_const(a);
    const mds_roar_smeta_t* sb = mds_roar_sm_const(b);
    const mds_roar_dir_t* da = mds_roar_dir_const(a);
    const mds_roar_dir_t* db = mds_roar_dir_const(b);

    uint64_t ba[MDS_ROAR_BITMAP_WORDS], bb[MDS_ROAR_BITMAP_WORDS];
    uint32_t ia = 0u, ib = 0u;
    uint64_t total = 0u;
    while (ia < sa->num_containers && ib < sb->num_containers) {
        if (da[ia].hi < db[ib].hi) {
            if (op == MDS_ROAR_OP_OR || op == MDS_ROAR_OP_XOR || op == MDS_ROAR_OP_ANDNOT)
                total += da[ia].card;
            ia++;
        } else if (da[ia].hi > db[ib].hi) {
            if (op == MDS_ROAR_OP_OR || op == MDS_ROAR_OP_XOR)
                total += db[ib].card;
            ib++;
        } else {
            int rc = mds_roar_read_container_as_bm(a, &da[ia], ba);
            if (rc == ROAR_OK)
                rc = mds_roar_read_container_as_bm(b, &db[ib], bb);
            if (rc != ROAR_OK)
                return rc;
            uint32_t c = 0u;
            if (op == MDS_ROAR_OP_AND) {
                for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                    c += mds_popcnt64(ba[w] & bb[w]);
            } else if (op == MDS_ROAR_OP_OR) {
                for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                    c += mds_popcnt64(ba[w] | bb[w]);
            } else if (op == MDS_ROAR_OP_XOR) {
                for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                    c += mds_popcnt64(ba[w] ^ bb[w]);
            } else {
                for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++)
                    c += mds_popcnt64(ba[w] & ~bb[w]);
            }
            total += c;
            ia++;
            ib++;
        }
    }
    if (op != MDS_ROAR_OP_AND) {
        for (; ia < sa->num_containers; ia++)
            total += da[ia].card;
    }
    if (op == MDS_ROAR_OP_OR || op == MDS_ROAR_OP_XOR) {
        for (; ib < sb->num_containers; ib++)
            total += db[ib].card;
    }
    *out_card = total;
    return ROAR_OK;
}

int mds_roar_intersects(roar_store_t* a, roar_store_t* b, int* out_yes)
{
    if (!a || !b || !out_yes)
        return ROAR_ERR_INVALID;
    *out_yes = 0;
    const mds_roar_smeta_t* sa = mds_roar_sm_const(a);
    const mds_roar_smeta_t* sb = mds_roar_sm_const(b);
    if (sa->num_containers == 0u || sb->num_containers == 0u)
        return ROAR_OK;
    const mds_roar_dir_t* da = mds_roar_dir_const(a);
    const mds_roar_dir_t* db = mds_roar_dir_const(b);
    uint64_t ba[MDS_ROAR_BITMAP_WORDS], bb[MDS_ROAR_BITMAP_WORDS];
    uint32_t ia = 0u, ib = 0u;
    while (ia < sa->num_containers && ib < sb->num_containers) {
        if (da[ia].hi < db[ib].hi) {
            ia++;
        } else if (da[ia].hi > db[ib].hi) {
            ib++;
        } else {
            int rc = mds_roar_read_container_as_bm(a, &da[ia], ba);
            if (rc == ROAR_OK)
                rc = mds_roar_read_container_as_bm(b, &db[ib], bb);
            if (rc != ROAR_OK)
                return rc;
            for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++) {
                if ((ba[w] & bb[w]) != 0ull) {
                    *out_yes = 1;
                    return ROAR_OK;
                }
            }
            ia++;
            ib++;
        }
    }
    return ROAR_OK;
}

int mds_roar_is_subset(roar_store_t* a, roar_store_t* b, int* out_yes)
{
    if (!a || !b || !out_yes)
        return ROAR_ERR_INVALID;
    *out_yes = 0;
    const mds_roar_smeta_t* sa = mds_roar_sm_const(a);
    const mds_roar_smeta_t* sb = mds_roar_sm_const(b);
    if (sa->total_card > sb->total_card || sa->num_containers > sb->num_containers)
        return ROAR_OK;
    const mds_roar_dir_t* da = mds_roar_dir_const(a);
    const mds_roar_dir_t* db = mds_roar_dir_const(b);
    uint64_t ba[MDS_ROAR_BITMAP_WORDS], bb[MDS_ROAR_BITMAP_WORDS];
    uint32_t ia = 0u, ib = 0u;
    while (ia < sa->num_containers && ib < sb->num_containers) {
        if (da[ia].hi < db[ib].hi)
            return ROAR_OK;
        if (da[ia].hi > db[ib].hi) {
            ib++;
            continue;
        }
        if (da[ia].card > db[ib].card)
            return ROAR_OK;
        int rc = mds_roar_read_container_as_bm(a, &da[ia], ba);
        if (rc == ROAR_OK)
            rc = mds_roar_read_container_as_bm(b, &db[ib], bb);
        if (rc != ROAR_OK)
            return rc;
        for (size_t w = 0u; w < MDS_ROAR_BITMAP_WORDS; w++) {
            if ((ba[w] & ~bb[w]) != 0ull)
                return ROAR_OK;
        }
        ia++;
        ib++;
    }
    if (ia == sa->num_containers)
        *out_yes = 1;
    return ROAR_OK;
}
