#include "mds-bitset.h"

#include <stdlib.h>

typedef struct {
    uint32_t magic;
    uint32_t num_blocks;
    uint32_t block_cap;
    uint32_t flags;
} mds_bs_rt_hdr_t;

_Static_assert(sizeof(mds_bs_rt_hdr_t) == 16u, "mds_bs_rt_hdr_t must be 16 bytes");

typedef struct {
    mds_bs_rt_hdr_t* hdr;
    uint32_t* pids;
    uint32_t* popcnt;
    uint64_t* non_empty;
    size_t off_pids;
    size_t off_pop;
    size_t off_ne;
    size_t total_bytes;
} mds_bs_rt_t;

static inline mds_bitset_smeta_t* mds_bs_smeta(bs_store_t* st)
{
    return (mds_bitset_smeta_t*)bs_store_smeta(st);
}

static inline const mds_bitset_smeta_t* mds_bs_smeta_const(const bs_store_t* st)
{
    return (const mds_bitset_smeta_t*)bs_store_smeta_const(st);
}

static inline uint64_t mds_bs_fastdiv_inv(uint64_t d)
{
    return (UINT64_MAX / d) + 1ull;
}

// Exact for bit < 2^32 and bpp in [523776 .. 536870400]; compiles to 1 UMULH (0 hardware udiv)
static inline uint32_t mds_bs_div(uint64_t bit, uint64_t bpp, uint64_t inv, uint64_t* out_local)
{
    uint32_t q = (uint32_t)(((__uint128_t)bit * (__uint128_t)inv) >> 64);
    *out_local = bit - (uint64_t)q * bpp;
    return q;
}

static inline uint32_t mds_bs_expected_wpp(const bs_store_t* st)
{
    uint32_t psize = bs_store_part_size(st);
    return (psize > MDS_BITSET_DPART_HDR_OFF) ? ((psize - MDS_BITSET_DPART_HDR_OFF) >> 3) : 0u;
}

static inline int mds_bs_dpart_valid(const bs_store_t* st, uint32_t pid, const void* pbase)
{
    const bs_dpart_hdr_t* dh = (const bs_dpart_hdr_t*)pbase;
    uint32_t psize = bs_store_part_size(st);
    return dh->magic == BS_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)BS_KIND_BITSET
        && dh->used_bytes >= MDS_BITSET_DPART_HDR_OFF && dh->used_bytes <= psize;
}

static inline uint64_t* mds_bs_words_rw(void* pbase)
{
    return (uint64_t*)(void*)((uint8_t*)pbase + MDS_BITSET_DPART_HDR_OFF);
}

static inline const uint64_t* mds_bs_words_ro(const void* pbase)
{
    return (const uint64_t*)(const void*)((const uint8_t*)pbase + MDS_BITSET_DPART_HDR_OFF);
}

static int mds_bs_rt_layout(uint32_t block_cap, mds_bs_rt_t* out)
{
    if (block_cap == 0u || (block_cap & 63u) != 0u || block_cap > 4194304u)
        return BS_ERR_CORRUPT;
    memset(out, 0, sizeof(*out));
    out->off_pids = sizeof(mds_bs_rt_hdr_t);
    out->off_pop = out->off_pids + (size_t)block_cap * sizeof(uint32_t);
    out->off_ne = out->off_pop + (size_t)block_cap * sizeof(uint32_t);
    out->total_bytes = out->off_ne + (size_t)(block_cap >> 6) * sizeof(uint64_t);
    return BS_OK;
}

static int mds_bs_rt_get(bs_store_t* st, mds_bs_rt_t* out)
{
    size_t rb = 0u;
    uint8_t* base = (uint8_t*)bs_store_routing_ptr(st, &rb);
    if (!base || rb < sizeof(mds_bs_rt_hdr_t))
        return BS_ERR_CORRUPT;
    mds_bs_rt_hdr_t* h = (mds_bs_rt_hdr_t*)(void*)base;
    if (h->magic != MDS_BITSET_RT_MAGIC)
        return BS_ERR_CORRUPT;
    int rc = mds_bs_rt_layout(h->block_cap, out);
    if (rc != BS_OK || rb < out->total_bytes)
        return BS_ERR_CORRUPT;
    out->hdr = h;
    out->pids = (uint32_t*)(void*)(base + out->off_pids);
    out->popcnt = (uint32_t*)(void*)(base + out->off_pop);
    out->non_empty = (uint64_t*)(void*)(base + out->off_ne);
    return BS_OK;
}

static int mds_bs_rt_get_const(const bs_store_t* st, mds_bs_rt_t* out)
{
    size_t rb = 0u;
    const uint8_t* base = (const uint8_t*)bs_store_routing_ptr_const(st, &rb);
    if (!base || rb < sizeof(mds_bs_rt_hdr_t))
        return BS_ERR_CORRUPT;
    const mds_bs_rt_hdr_t* h = (const mds_bs_rt_hdr_t*)(const void*)base;
    if (h->magic != MDS_BITSET_RT_MAGIC)
        return BS_ERR_CORRUPT;
    int rc = mds_bs_rt_layout(h->block_cap, out);
    if (rc != BS_OK || rb < out->total_bytes)
        return BS_ERR_CORRUPT;
    out->hdr = (mds_bs_rt_hdr_t*)(void*)(uintptr_t)h;
    out->pids = (uint32_t*)(void*)(uintptr_t)(base + out->off_pids);
    out->popcnt = (uint32_t*)(void*)(uintptr_t)(base + out->off_pop);
    out->non_empty = (uint64_t*)(void*)(uintptr_t)(base + out->off_ne);
    return BS_OK;
}

static int mds_bs_rt_repack(bs_store_t* st, uint32_t new_cap, uint32_t keep_blocks)
{
    mds_bs_rt_t cur;
    int has_cur = (mds_bs_rt_get_const(st, &cur) == BS_OK);
    mds_bs_rt_t nlay;
    int rc = mds_bs_rt_layout(new_cap, &nlay);
    if (rc != BS_OK)
        return rc;
    uint8_t* tmp = (uint8_t*)calloc(nlay.total_bytes, 1u);
    if (!tmp)
        return BS_ERR_OOM;

    mds_bs_rt_hdr_t* nh = (mds_bs_rt_hdr_t*)(void*)tmp;
    nh->magic = MDS_BITSET_RT_MAGIC;
    nh->num_blocks = keep_blocks;
    nh->block_cap = new_cap;
    nh->flags = 0u;

    uint32_t* npids = (uint32_t*)(void*)(tmp + nlay.off_pids);
    uint32_t* npop = (uint32_t*)(void*)(tmp + nlay.off_pop);
    uint64_t* nne = (uint64_t*)(void*)(tmp + nlay.off_ne);
    for (uint32_t i = 0u; i < new_cap; i++)
        npids[i] = BS_INVALID_ID;
    if (has_cur) {
        uint32_t copy_n = cur.hdr->num_blocks < keep_blocks ? cur.hdr->num_blocks : keep_blocks;
        if (copy_n > new_cap)
            copy_n = new_cap;
        if (copy_n > 0u) {
            memcpy(npids, cur.pids, (size_t)copy_n * sizeof(uint32_t));
            memcpy(npop, cur.popcnt, (size_t)copy_n * sizeof(uint32_t));
            uint32_t words = (copy_n + 63u) >> 6;
            memcpy(nne, cur.non_empty, (size_t)words * sizeof(uint64_t));
            uint32_t rem = copy_n & 63u;
            if (rem != 0u)
                nne[words - 1u] &= (1ull << rem) - 1ull;
        }
    }

    rc = bs_store_routing_resize(st, nlay.total_bytes);
    if (rc == BS_OK) {
        memcpy(bs_store_routing_ptr(st, NULL), tmp, nlay.total_bytes);
        bs_store_mark_routing_dirty(st, 0u, nlay.total_bytes);
    }
    free(tmp);
    return rc;
}

static int mds_bs_ensure_blocks(bs_store_t* st, uint32_t need_blocks)
{
    mds_bitset_smeta_t* sm = mds_bs_smeta(st);
    if (need_blocks <= sm->num_blocks)
        return BS_OK;
    mds_bs_rt_t rt;
    int rc = mds_bs_rt_get(st, &rt);
    if (rc != BS_OK)
        return rc;
    if (need_blocks > rt.hdr->block_cap) {
        uint32_t ncap = rt.hdr->block_cap ? rt.hdr->block_cap : 64u;
        while (ncap < need_blocks) {
            if (ncap > 2097152u)
                return BS_ERR_FULL;
            ncap <<= 1;
        }
        rc = mds_bs_rt_repack(st, ncap, need_blocks);
        if (rc != BS_OK)
            return rc;
    } else {
        uint32_t old_n = sm->num_blocks;
        for (uint32_t i = old_n; i < need_blocks; i++) {
            rt.pids[i] = BS_INVALID_ID;
            rt.popcnt[i] = 0u;
            rt.non_empty[i >> 6] &= ~(1ull << (i & 63u));
        }
        rt.hdr->num_blocks = need_blocks;
        bs_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    }
    mds_bs_smeta(st)->num_blocks = need_blocks;
    bs_store_mark_meta_dirty(st);
    return BS_OK;
}

int mds_bitset_init(bs_store_t* st, uint64_t hint_bits)
{
    if (!st || hint_bits > MDS_BITSET_MAX_BITS)
        return BS_ERR_INVALID;
    mds_bitset_smeta_t* sm = mds_bs_smeta(st);
    if (sm->magic == MDS_BITSET_MAGIC)
        return BS_OK;
    if (bs_store_is_readonly(st))
        return BS_ERR_RDONLY;
    uint32_t wpp = mds_bs_expected_wpp(st);
    if (wpp == 0u)
        return BS_ERR_INVALID;
    uint64_t bpp = (uint64_t)wpp << 6;
    int rc = mds_bs_rt_repack(st, 64u, 0u);
    if (rc != BS_OK)
        return rc;
    sm = mds_bs_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_BITSET_MAGIC;
    sm->num_blocks = 0u;
    sm->words_per_part = wpp;
    sm->total_pop = 0u;
    sm->bits_per_part = bpp;
    sm->bpp_inv = mds_bs_fastdiv_inv(bpp);
    bs_store_mark_meta_dirty(st);
    return BS_OK;
}

int mds_bitset_validate_open(bs_store_t* st)
{
    if (!st)
        return BS_ERR_CORRUPT;
    const mds_bitset_smeta_t* sm = mds_bs_smeta_const(st);
    uint32_t exp_wpp = mds_bs_expected_wpp(st);
    uint64_t exp_bpp = (uint64_t)exp_wpp << 6;
    if (sm->magic != MDS_BITSET_MAGIC || exp_wpp == 0u || sm->words_per_part != exp_wpp
        || sm->bits_per_part != exp_bpp || sm->bpp_inv != mds_bs_fastdiv_inv(exp_bpp))
        return BS_ERR_CORRUPT;
    mds_bs_rt_t rt;
    if (mds_bs_rt_get_const(st, &rt) != BS_OK)
        return BS_ERR_CORRUPT;
    if (rt.hdr->num_blocks != sm->num_blocks || sm->num_blocks > rt.hdr->block_cap)
        return BS_ERR_CORRUPT;

    uint32_t pcnt = bs_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return BS_ERR_OOM;

    uint64_t pop_sum = 0u;
    for (uint32_t bi = 0u; bi < sm->num_blocks; bi++) {
        uint32_t pid = rt.pids[bi];
        uint32_t pop = rt.popcnt[bi];
        int ne_bit = ((rt.non_empty[bi >> 6] >> (bi & 63u)) & 1ull) != 0u;
        if (pid == BS_INVALID_ID) {
            if (pop != 0u || ne_bit) {
                free(seen);
                return BS_ERR_CORRUPT;
            }
            continue;
        }
        if (pid >= pcnt || seen[pid] || (uint64_t)pop > exp_bpp || ne_bit != (pop > 0u)) {
            free(seen);
            return BS_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const bs_part_entry_t* pe = bs_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & BS_PART_FREE) != 0u) {
            free(seen);
            return BS_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = bs_part_acquire_ro(st, pid, &pbase);
        if (rc != BS_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_bs_dpart_valid(st, pid, pbase);
        bs_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return BS_ERR_CORRUPT;
        }
        pop_sum += pop;
    }
    for (uint32_t bi = sm->num_blocks; bi < rt.hdr->block_cap; bi++) {
        if (((rt.non_empty[bi >> 6] >> (bi & 63u)) & 1ull) != 0u) {
            free(seen);
            return BS_ERR_CORRUPT;
        }
    }
    free(seen);
    return (pop_sum == sm->total_pop) ? BS_OK : BS_ERR_CORRUPT;
}

int mds_bitset_compact(bs_store_t* st)
{
    if (!st)
        return BS_ERR_INVALID;
    if (bs_store_is_readonly(st))
        return BS_ERR_RDONLY;
    mds_bs_rt_t rt;
    int rc = mds_bs_rt_get(st, &rt);
    if (rc != BS_OK)
        return rc;
    uint32_t nb = mds_bs_smeta_const(st)->num_blocks;
    uint32_t last_live = 0u;
    int any = 0;
    for (uint32_t i = 0u; i < nb; i++) {
        if (rt.pids[i] != BS_INVALID_ID && rt.popcnt[i] == 0u) {
            uint32_t pid = rt.pids[i];
            rt.pids[i] = BS_INVALID_ID;
            rt.non_empty[i >> 6] &= ~(1ull << (i & 63u));
            (void)bs_part_free(st, pid);
        }
        if (rt.pids[i] != BS_INVALID_ID) {
            last_live = i;
            any = 1;
        }
    }
    uint32_t new_nb = any ? (last_live + 1u) : 0u;
    uint32_t new_cap = (new_nb == 0u) ? 64u : ((new_nb + 63u) & ~63u);
    rc = mds_bs_rt_repack(st, new_cap, new_nb);
    if (rc != BS_OK)
        return rc;
    mds_bs_smeta(st)->num_blocks = new_nb;
    bs_store_mark_meta_dirty(st);
    return BS_OK;
}

uint64_t mds_bitset_count(const bs_store_t* st)
{
    return st ? mds_bs_smeta_const(st)->total_pop : 0u;
}

int mds_bitset_set(bs_store_t* st, uint64_t bit)
{
    if (!st || bit >= MDS_BITSET_MAX_BITS)
        return BS_ERR_INVALID;
    if (bs_store_is_readonly(st))
        return BS_ERR_RDONLY;

    const mds_bitset_smeta_t* smc = mds_bs_smeta_const(st);
    uint64_t local = 0u;
    uint32_t bi = mds_bs_div(bit, smc->bits_per_part, smc->bpp_inv, &local);

    int rc = mds_bs_ensure_blocks(st, bi + 1u);
    if (rc != BS_OK)
        return rc;
    mds_bs_rt_t rt;
    rc = mds_bs_rt_get(st, &rt);
    if (rc != BS_OK)
        return rc;

    uint32_t pid = rt.pids[bi];
    int fresh = 0;
    if (pid == BS_INVALID_ID) {
        rc = bs_part_alloc(st, BS_PART_ACTIVE, &pid);
        if (rc != BS_OK)
            return rc;
        fresh = 1;
    }

    uint32_t wi = (uint32_t)(local >> 6);
    uint32_t need_used = MDS_BITSET_DPART_HDR_OFF + (wi + 1u) * 8u;
    void* pbase = NULL;
    rc = bs_part_acquire_rw(st, pid, &pbase);
    if (rc != BS_OK) {
        if (fresh)
            (void)bs_part_free(st, pid);
        return rc;
    }
    bs_dpart_hdr_t* dh = (bs_dpart_hdr_t*)pbase;
    if (fresh) {
        bs_dpart_hdr_init(dh, pid, BS_KIND_BITSET, need_used);
        bs_part_set_used(st, pid, need_used);
        rc = mds_bs_rt_get(st, &rt);
        if (rc != BS_OK) {
            bs_part_release_rw(st, pid, 1);
            (void)bs_part_free(st, pid);
            return rc;
        }
        rt.pids[bi] = pid;
        rt.popcnt[bi] = 0u;
    }
    uint64_t* w = &mds_bs_words_rw(pbase)[wi];
    uint64_t m = 1ull << (local & 63u);
    if ((*w & m) == 0u) {
        *w |= m;
        if (need_used > dh->used_bytes) {
            dh->used_bytes = need_used;
            bs_part_set_used(st, pid, need_used);
        }
        bs_part_release_rw(st, pid, 1);
        rc = mds_bs_rt_get(st, &rt);
        if (rc != BS_OK)
            return rc;
        rt.popcnt[bi]++;
        rt.non_empty[bi >> 6] |= 1ull << (bi & 63u);
        bs_store_mark_routing_dirty(st, 0u, rt.total_bytes);
        mds_bs_smeta(st)->total_pop++;
        bs_store_mark_meta_dirty(st);
    } else {
        bs_part_release_rw(st, pid, fresh);
    }
    return BS_OK;
}

int mds_bitset_clear_bit(bs_store_t* st, uint64_t bit)
{
    if (!st)
        return BS_ERR_INVALID;
    if (bs_store_is_readonly(st))
        return BS_ERR_RDONLY;
    if (bit >= MDS_BITSET_MAX_BITS)
        return BS_OK;

    mds_bitset_smeta_t* sm = mds_bs_smeta(st);
    uint64_t local = 0u;
    uint32_t bi = mds_bs_div(bit, sm->bits_per_part, sm->bpp_inv, &local);
    if (bi >= sm->num_blocks)
        return BS_OK;

    mds_bs_rt_t rt;
    int rc = mds_bs_rt_get(st, &rt);
    if (rc != BS_OK)
        return rc;
    uint32_t pid = rt.pids[bi];
    if (pid == BS_INVALID_ID || rt.popcnt[bi] == 0u)
        return BS_OK;

    uint32_t wi = (uint32_t)(local >> 6);
    uint32_t need_used = MDS_BITSET_DPART_HDR_OFF + (wi + 1u) * 8u;
    void* pbase = NULL;
    rc = bs_part_acquire_rw(st, pid, &pbase);
    if (rc != BS_OK)
        return rc;
    const bs_dpart_hdr_t* dh = (const bs_dpart_hdr_t*)pbase;
    if (need_used > dh->used_bytes) {
        bs_part_release_rw(st, pid, 0);
        return BS_OK;
    }
    uint64_t* w = &mds_bs_words_rw(pbase)[wi];
    uint64_t m = 1ull << (local & 63u);
    int freed = 0;
    if ((*w & m) != 0u) {
        *w &= ~m;
        bs_part_release_rw(st, pid, 1);
        if (rt.popcnt[bi] > 0u)
            rt.popcnt[bi]--;
        if (sm->total_pop > 0u)
            sm->total_pop--;
        if (rt.popcnt[bi] == 0u) {
            rt.pids[bi] = BS_INVALID_ID;
            rt.non_empty[bi >> 6] &= ~(1ull << (bi & 63u));
            freed = 1;
        }
        bs_store_mark_routing_dirty(st, 0u, rt.total_bytes);
        bs_store_mark_meta_dirty(st);
    } else {
        bs_part_release_rw(st, pid, 0);
    }
    if (freed)
        (void)bs_part_free(st, pid);
    return BS_OK;
}

int mds_bitset_flip(bs_store_t* st, uint64_t bit)
{
    int cur = 0;
    int rc = mds_bitset_get(st, bit, &cur);
    if (rc != BS_OK)
        return rc;
    return cur ? mds_bitset_clear_bit(st, bit) : mds_bitset_set(st, bit);
}

int mds_bitset_get(bs_store_t* st, uint64_t bit, int* out)
{
    if (!st || !out)
        return BS_ERR_INVALID;
    *out = 0;
    if (bit >= MDS_BITSET_MAX_BITS)
        return BS_OK;
    const mds_bitset_smeta_t* sm = mds_bs_smeta_const(st);
    if (sm->total_pop == 0u || sm->num_blocks == 0u)
        return BS_OK;
    uint64_t local = 0u;
    uint32_t bi = mds_bs_div(bit, sm->bits_per_part, sm->bpp_inv, &local);
    if (bi >= sm->num_blocks)
        return BS_OK;
    mds_bs_rt_t rt;
    int rc = mds_bs_rt_get_const(st, &rt);
    if (rc != BS_OK)
        return rc;
    uint32_t pid = rt.pids[bi];
    if (pid == BS_INVALID_ID || rt.popcnt[bi] == 0u)
        return BS_OK;

    uint32_t wi = (uint32_t)(local >> 6);
    uint32_t need_used = MDS_BITSET_DPART_HDR_OFF + (wi + 1u) * 8u;
    const void* pbase = NULL;
    rc = bs_part_acquire_ro(st, pid, &pbase);
    if (rc != BS_OK)
        return rc;
    const bs_dpart_hdr_t* dh = (const bs_dpart_hdr_t*)pbase;
    if (need_used <= dh->used_bytes) {
        uint64_t w = mds_bs_words_ro(pbase)[wi];
        *out = ((w >> (local & 63u)) & 1ull) != 0u ? 1 : 0;
    }
    bs_part_release_ro(st, pid);
    return BS_OK;
}

int mds_bitset_next_set(bs_store_t* st, uint64_t from, int64_t* out)
{
    if (!st || !out)
        return BS_ERR_INVALID;
    *out = -1;
    if (from >= MDS_BITSET_MAX_BITS)
        return BS_OK;
    const mds_bitset_smeta_t* sm = mds_bs_smeta_const(st);
    if (sm->total_pop == 0u || sm->num_blocks == 0u)
        return BS_OK;

    uint64_t bpp = sm->bits_per_part;
    uint32_t wpp = sm->words_per_part;
    uint64_t flocal = 0u;
    uint32_t start_bi = mds_bs_div(from, bpp, sm->bpp_inv, &flocal);
    if (start_bi >= sm->num_blocks)
        return BS_OK;

    mds_bs_rt_t rt;
    int rc = mds_bs_rt_get_const(st, &rt);
    if (rc != BS_OK)
        return rc;

    uint32_t nb = sm->num_blocks;
    uint32_t ne_words = (nb + 63u) >> 6;
    uint32_t sw = start_bi >> 6;
    uint32_t sb = start_bi & 63u;

    for (uint32_t nw = sw; nw < ne_words; nw++) {
        uint64_t mask = rt.non_empty[nw];
        if (nw == sw)
            mask &= (~0ull) << sb;
        while (mask != 0ull) {
            uint32_t bi = (nw << 6) | (uint32_t)__builtin_ctzll(mask);
            mask &= mask - 1ull;
            if (bi >= nb)
                return BS_OK;
            uint32_t pid = rt.pids[bi];
            if (pid == BS_INVALID_ID || rt.popcnt[bi] == 0u)
                continue;
            const void* pbase = NULL;
            rc = bs_part_acquire_ro(st, pid, &pbase);
            if (rc != BS_OK)
                return rc;
            const bs_dpart_hdr_t* dh = (const bs_dpart_hdr_t*)pbase;
            uint32_t used_w = (dh->used_bytes > MDS_BITSET_DPART_HDR_OFF)
                ? ((dh->used_bytes - MDS_BITSET_DPART_HDR_OFF) >> 3) : 0u;
            if (used_w > wpp)
                used_w = wpp;
            const uint64_t* words = mds_bs_words_ro(pbase);
            uint32_t wi = (bi == start_bi) ? (uint32_t)(flocal >> 6) : 0u;
            uint32_t bshift = (bi == start_bi) ? (uint32_t)(flocal & 63u) : 0u;
            if (wi < used_w && bshift > 0u) {
                uint64_t w = words[wi] & (~0ull << bshift);
                if (w != 0u) {
                    *out = (int64_t)((uint64_t)bi * bpp + ((uint64_t)wi << 6) + (uint64_t)__builtin_ctzll(w));
                    bs_part_release_ro(st, pid);
                    return BS_OK;
                }
                wi++;
            }
            for (; wi < used_w; wi++) {
                uint64_t w = words[wi];
                if (w != 0u) {
                    *out = (int64_t)((uint64_t)bi * bpp + ((uint64_t)wi << 6) + (uint64_t)__builtin_ctzll(w));
                    bs_part_release_ro(st, pid);
                    return BS_OK;
                }
            }
            bs_part_release_ro(st, pid);
        }
    }
    return BS_OK;
}

int mds_bitset_clear_all(bs_store_t* st)
{
    if (!st)
        return BS_ERR_INVALID;
    if (bs_store_is_readonly(st))
        return BS_ERR_RDONLY;
    mds_bs_rt_t rt;
    int rc = mds_bs_rt_get(st, &rt);
    if (rc != BS_OK)
        return rc;
    mds_bitset_smeta_t* sm = mds_bs_smeta(st);
    uint32_t nb = sm->num_blocks;
    for (uint32_t i = 0u; i < nb; i++) {
        uint32_t pid = rt.pids[i];
        if (pid != BS_INVALID_ID) {
            rt.pids[i] = BS_INVALID_ID;
            rt.popcnt[i] = 0u;
            (void)bs_part_free(st, pid);
        }
    }
    if (rt.hdr->block_cap > 0u)
        memset(rt.non_empty, 0, (size_t)(rt.hdr->block_cap >> 6) * sizeof(uint64_t));
    rt.hdr->num_blocks = 0u;
    bs_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    sm->num_blocks = 0u;
    sm->total_pop = 0u;
    bs_store_mark_meta_dirty(st);
    return BS_OK;
}

int mds_bitset_bitop(bs_store_t* dst, bs_store_t* src, int op)
{
    if (!dst || !src || op < 0 || op > 2)
        return BS_ERR_INVALID;
    if (bs_store_is_readonly(dst))
        return BS_ERR_RDONLY;
    if (dst == src) {
        if (op == 2)
            return mds_bitset_clear_all(dst);
        return BS_OK;
    }
    mds_bitset_smeta_t* dm = mds_bs_smeta(dst);
    const mds_bitset_smeta_t* sm = mds_bs_smeta_const(src);

    // Fast word-aligned block path when both bitsets share partitionSize (demand-paged via used_bytes!)
    if (dm->bits_per_part == sm->bits_per_part) {
        uint32_t max_b = dm->num_blocks > sm->num_blocks ? dm->num_blocks : sm->num_blocks;
        if (op != 0 && max_b > dm->num_blocks) {
            int rc = mds_bs_ensure_blocks(dst, max_b);
            if (rc != BS_OK)
                return rc;
            dm = mds_bs_smeta(dst);
        }
        uint32_t wpp = dm->words_per_part;
        uint32_t dnb = dm->num_blocks;
        uint32_t snb = sm->num_blocks;
        uint64_t total_pop = 0u;

        mds_bs_rt_t drt, srt;
        int rc = mds_bs_rt_get(dst, &drt);
        if (rc != BS_OK)
            return rc;
        rc = mds_bs_rt_get_const(src, &srt);
        if (rc != BS_OK)
            return rc;

        for (uint32_t bi = 0u; bi < dnb; bi++) {
            uint32_t dpid = drt.pids[bi];
            uint32_t spid = (bi < snb) ? srt.pids[bi] : BS_INVALID_ID;
            uint32_t spop = (bi < snb) ? srt.popcnt[bi] : 0u;

            if (op == 0) {
                if (dpid == BS_INVALID_ID)
                    continue;
                if (spid == BS_INVALID_ID || spop == 0u) {
                    drt.pids[bi] = BS_INVALID_ID;
                    drt.popcnt[bi] = 0u;
                    drt.non_empty[bi >> 6] &= ~(1ull << (bi & 63u));
                    (void)bs_part_free(dst, dpid);
                    continue;
                }
            } else if (spid == BS_INVALID_ID || spop == 0u) {
                if (dpid != BS_INVALID_ID)
                    total_pop += drt.popcnt[bi];
                continue;
            }

            int fresh = 0;
            uint32_t old_ppop = drt.popcnt[bi];
            if (dpid == BS_INVALID_ID) {
                rc = bs_part_alloc(dst, BS_PART_ACTIVE, &dpid);
                if (rc != BS_OK) {
                    bs_store_mark_routing_dirty(dst, 0u, drt.total_bytes);
                    bs_store_mark_meta_dirty(dst);
                    return rc;
                }
                fresh = 1;
            }

            void* dp = NULL;
            const void* sp = NULL;
            rc = bs_part_acquire_rw(dst, dpid, &dp);
            if (rc != BS_OK) {
                if (fresh)
                    (void)bs_part_free(dst, dpid);
                bs_store_mark_routing_dirty(dst, 0u, drt.total_bytes);
                bs_store_mark_meta_dirty(dst);
                return rc;
            }
            rc = bs_part_acquire_ro(src, spid, &sp);
            if (rc != BS_OK) {
                bs_part_release_rw(dst, dpid, 0);
                if (fresh)
                    (void)bs_part_free(dst, dpid);
                bs_store_mark_routing_dirty(dst, 0u, drt.total_bytes);
                bs_store_mark_meta_dirty(dst);
                return rc;
            }
            bs_dpart_hdr_t* ddh = (bs_dpart_hdr_t*)dp;
            const bs_dpart_hdr_t* sdh = (const bs_dpart_hdr_t*)sp;
            if (fresh) {
                bs_dpart_hdr_init(ddh, dpid, BS_KIND_BITSET, MDS_BITSET_DPART_HDR_OFF);
                bs_part_set_used(dst, dpid, MDS_BITSET_DPART_HDR_OFF);
                rc = mds_bs_rt_get(dst, &drt);
                if (rc != BS_OK) {
                    bs_part_release_ro(src, spid);
                    bs_part_release_rw(dst, dpid, 1);
                    (void)bs_part_free(dst, dpid);
                    return rc;
                }
                drt.pids[bi] = dpid;
                drt.popcnt[bi] = 0u;
            }

            uint32_t dw_used = (ddh->used_bytes > MDS_BITSET_DPART_HDR_OFF)
                ? ((ddh->used_bytes - MDS_BITSET_DPART_HDR_OFF) >> 3) : 0u;
            uint32_t sw_used = (sdh->used_bytes > MDS_BITSET_DPART_HDR_OFF)
                ? ((sdh->used_bytes - MDS_BITSET_DPART_HDR_OFF) >> 3) : 0u;
            if (dw_used > wpp)
                dw_used = wpp;
            if (sw_used > wpp)
                sw_used = wpp;

            uint64_t* restrict dw = mds_bs_words_rw(dp);
            const uint64_t* restrict sw = mds_bs_words_ro(sp);
            uint64_t diff = 0u;
            uint64_t ppop = 0u;
            uint32_t high_w = 0u;

            if (op == 0) {
                uint32_t lim = dw_used < sw_used ? dw_used : sw_used;
                for (uint32_t i = 0u; i < lim; i++) {
                    uint64_t oldv = dw[i];
                    uint64_t nv = oldv & sw[i];
                    diff |= (nv ^ oldv);
                    dw[i] = nv;
                    if (nv != 0u)
                        ppop += (uint64_t)__builtin_popcountll(nv);
                }
                for (uint32_t i = lim; i < dw_used; i++) {
                    if (dw[i] != 0u) {
                        diff |= dw[i];
                        dw[i] = 0u;
                    }
                }
            } else {
                uint32_t lim = dw_used > sw_used ? dw_used : sw_used;
                for (uint32_t i = 0u; i < lim; i++) {
                    uint64_t oldv = (i < dw_used) ? dw[i] : 0u;
                    uint64_t sv = (i < sw_used) ? sw[i] : 0u;
                    uint64_t nv = (op == 1) ? (oldv | sv) : (oldv ^ sv);
                    diff |= (nv ^ oldv);
                    if (nv != oldv)
                        dw[i] = nv;
                    if (nv != 0u) {
                        ppop += (uint64_t)__builtin_popcountll(nv);
                        high_w = i + 1u;
                    }
                }
                uint32_t need_used = MDS_BITSET_DPART_HDR_OFF + high_w * 8u;
                if (need_used > ddh->used_bytes) {
                    ddh->used_bytes = need_used;
                    bs_part_set_used(dst, dpid, need_used);
                } else if (fresh) {
                    bs_part_set_used(dst, dpid, MDS_BITSET_DPART_HDR_OFF);
                }
            }
            int ch = (diff != 0u) || fresh;
            bs_part_release_ro(src, spid);
            bs_part_release_rw(dst, dpid, ch);

            if (ppop == 0u) {
                drt.pids[bi] = BS_INVALID_ID;
                drt.popcnt[bi] = 0u;
                drt.non_empty[bi >> 6] &= ~(1ull << (bi & 63u));
                (void)bs_part_free(dst, dpid);
            } else {
                drt.popcnt[bi] = (uint32_t)ppop;
                drt.non_empty[bi >> 6] |= 1ull << (bi & 63u);
                total_pop += ppop;
            }
            dm = mds_bs_smeta(dst);
            if (ppop >= old_ppop)
                dm->total_pop += (ppop - old_ppop);
            else if (dm->total_pop >= (old_ppop - ppop))
                dm->total_pop -= (old_ppop - ppop);
        }
        bs_store_mark_routing_dirty(dst, 0u, drt.total_bytes);
        dm = mds_bs_smeta(dst);
        dm->total_pop = total_pop;
        bs_store_mark_meta_dirty(dst);
        return BS_OK;
    }

    // Cross-partitionSize fallback via sparse nextSet
    if (op == 0) {
        int64_t cur = 0;
        for (;;) {
            int nrc = mds_bitset_next_set(dst, (uint64_t)cur, &cur);
            if (nrc != BS_OK)
                return nrc;
            if (cur < 0)
                break;
            int in_src = 0;
            int rc = mds_bitset_get(src, (uint64_t)cur, &in_src);
            if (rc != BS_OK)
                return rc;
            if (!in_src) {
                rc = mds_bitset_clear_bit(dst, (uint64_t)cur);
                if (rc != BS_OK)
                    return rc;
            }
            cur++;
        }
    } else if (op == 1) {
        int64_t cur = 0;
        for (;;) {
            int nrc = mds_bitset_next_set(src, (uint64_t)cur, &cur);
            if (nrc != BS_OK)
                return nrc;
            if (cur < 0)
                break;
            int rc = mds_bitset_set(dst, (uint64_t)cur);
            if (rc != BS_OK)
                return rc;
            cur++;
        }
    } else {
        int64_t cur = 0;
        for (;;) {
            int nrc = mds_bitset_next_set(src, (uint64_t)cur, &cur);
            if (nrc != BS_OK)
                return nrc;
            if (cur < 0)
                break;
            int rc = mds_bitset_flip(dst, (uint64_t)cur);
            if (rc != BS_OK)
                return rc;
            cur++;
        }
    }
    return BS_OK;
}

int mds_bitset_scan(bs_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_bit,
    size_t limit, uint64_t* out_bits, size_t* out_n, int* out_has_more, uint64_t* out_next)
{
    if (!st || !out_n || !out_has_more)
        return BS_ERR_INVALID;
    *out_n = 0u;
    *out_has_more = 0;
    if (out_next)
        *out_next = 0u;
    if (limit == 0u || lo > hi)
        return BS_OK;
    if (has_after) {
        if (after_bit >= hi || after_bit == UINT64_MAX)
            return BS_OK;
        if (after_bit + 1u > lo)
            lo = after_bit + 1u;
    }

    size_t cnt = 0u;
    uint64_t pos = lo;
    while (pos <= hi) {
        int64_t nxt = -1;
        int rc = mds_bitset_next_set(st, pos, &nxt);
        if (rc != BS_OK)
            return rc;
        if (nxt < 0 || (uint64_t)nxt > hi)
            break;
        if (cnt >= limit) {
            *out_has_more = 1;
            break;
        }
        if (out_bits)
            out_bits[cnt] = (uint64_t)nxt;
        if (out_next)
            *out_next = (uint64_t)nxt;
        cnt++;
        if ((uint64_t)nxt == UINT64_MAX)
            break;
        pos = (uint64_t)nxt + 1u;
    }
    *out_n = cnt;
    return BS_OK;
}
