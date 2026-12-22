#include "mds-bitset.h"

#include <stdlib.h>

static mds_bitset_smeta_t* mds_bs_smeta(mds_store_t* st)
{
    return (mds_bitset_smeta_t*)mds_store_smeta(st);
}

static const mds_bitset_smeta_t* mds_bs_smeta_const(const mds_store_t* st)
{
    return (const mds_bitset_smeta_t*)mds_store_smeta_const(st);
}

static int mds_bs_ensure_blocks(mds_store_t* st, uint32_t need_blocks)
{
    mds_bitset_smeta_t* sm = mds_bs_smeta(st);
    if (need_blocks <= sm->num_blocks)
        return MDS_OK;
    uint32_t old_n = sm->num_blocks;
    int rc = mds_store_routing_resize(st, (size_t)need_blocks * sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    uint32_t* map = (uint32_t*)mds_store_routing_ptr(st, NULL);
    for (uint32_t i = old_n; i < need_blocks; i++)
        map[i] = MDS_INVALID_ID;
    mds_bs_smeta(st)->num_blocks = need_blocks;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_bitset_init(mds_store_t* st, uint64_t hint_bits)
{
    if (!st || hint_bits > MDS_BITSET_MAX_BITS)
        return MDS_ERR_INVALID;
    mds_bitset_smeta_t* sm = mds_bs_smeta(st);
    if (sm->magic == MDS_BITSET_MAGIC)
        return MDS_OK;
    uint64_t bpp = (uint64_t)mds_store_part_size(st) * 8ull;
    sm->magic = MDS_BITSET_MAGIC;
    sm->num_blocks = 0u;
    sm->total_pop = 0u;
    sm->bits_per_part = bpp;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint64_t mds_bitset_count(const mds_store_t* st)
{
    return st ? mds_bs_smeta_const(st)->total_pop : 0u;
}

static inline uint32_t mds_bs_shift(const mds_store_t* st)
{
    return mds_store_part_shift(st) + 3u;
}

int mds_bitset_set(mds_store_t* st, uint64_t bit)
{
    if (!st || bit >= MDS_BITSET_MAX_BITS)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t bsh = mds_bs_shift(st);
    uint64_t bpp = 1ull << bsh;
    uint32_t bi = (uint32_t)(bit >> bsh);
    uint64_t local = bit & (bpp - 1ull);

    int rc = mds_bs_ensure_blocks(st, bi + 1u);
    if (rc != MDS_OK)
        return rc;
    uint32_t* map = (uint32_t*)mds_store_routing_ptr(st, NULL);
    uint32_t pid = map[bi];
    if (pid == MDS_INVALID_ID) {
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        map = (uint32_t*)mds_store_routing_ptr(st, NULL);
        map[bi] = pid;
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        if (!pe)
            return MDS_ERR_CORRUPT;
        pe->key_lo = (uint64_t)bi << bsh;
        pe->key_hi = pe->key_lo + bpp - 1u;
        pe->aux = 0u;
    }

    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint64_t* w = &((uint64_t*)pbase)[local >> 6];
    uint64_t m = 1ull << (local & 63u);
    // Store-elision: skip writing if bit is already set
    if ((*w & m) == 0u) {
        *w |= m;
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        if (pe)
            pe->aux++;
        mds_bs_smeta(st)->total_pop++;
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, pid, 1);
    } else {
        mds_part_release_rw(st, pid, 0);
    }
    return MDS_OK;
}

int mds_bitset_clear_bit(mds_store_t* st, uint64_t bit)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_bitset_smeta_t* sm = mds_bs_smeta(st);
    uint32_t bsh = mds_bs_shift(st);
    uint64_t bi64 = bit >> bsh;
    if (bi64 >= sm->num_blocks)
        return MDS_OK;
    uint32_t bi = (uint32_t)bi64;
    uint32_t* map = (uint32_t*)mds_store_routing_ptr(st, NULL);
    uint32_t pid = map[bi];
    if (pid == MDS_INVALID_ID)
        return MDS_OK;

    uint64_t local = bit & ((1ull << bsh) - 1ull);
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint64_t* w = &((uint64_t*)pbase)[local >> 6];
    uint64_t m = 1ull << (local & 63u);
    int freed = 0;
    if ((*w & m) != 0u) {
        *w &= ~m;
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        if (pe && pe->aux > 0u)
            pe->aux--;
        if (sm->total_pop > 0u)
            sm->total_pop--;
        freed = (pe && pe->aux == 0u);
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, pid, 1);
    } else {
        mds_part_release_rw(st, pid, 0);
    }
    if (freed) {
        map = (uint32_t*)mds_store_routing_ptr(st, NULL);
        map[bi] = MDS_INVALID_ID;
        (void)mds_part_free(st, pid);
    }
    return MDS_OK;
}

int mds_bitset_flip(mds_store_t* st, uint64_t bit)
{
    int cur = 0;
    int rc = mds_bitset_get(st, bit, &cur);
    if (rc != MDS_OK)
        return rc;
    return cur ? mds_bitset_clear_bit(st, bit) : mds_bitset_set(st, bit);
}

int mds_bitset_get(mds_store_t* st, uint64_t bit, int* out)
{
    if (!st || !out)
        return MDS_ERR_INVALID;
    *out = 0;
    const mds_bitset_smeta_t* sm = mds_bs_smeta_const(st);
    uint32_t bsh = mds_bs_shift(st);
    uint64_t bi64 = bit >> bsh;
    if (bi64 >= sm->num_blocks)
        return MDS_OK;
    uint32_t bi = (uint32_t)bi64;
    const uint32_t* map = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = map[bi];
    if (pid == MDS_INVALID_ID)
        return MDS_OK;
    const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
    if (!pe || pe->aux == 0u)
        return MDS_OK;

    uint64_t local = bit & ((1ull << bsh) - 1ull);
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint64_t w = ((const uint64_t*)pbase)[local >> 6];
    mds_part_release_ro(st, pid);
    *out = ((w >> (local & 63u)) & 1ull) != 0u ? 1 : 0;
    return MDS_OK;
}

int mds_bitset_next_set(mds_store_t* st, uint64_t from, int64_t* out)
{
    if (!st || !out)
        return MDS_ERR_INVALID;
    *out = -1;
    const mds_bitset_smeta_t* sm = mds_bs_smeta_const(st);
    if (sm->total_pop == 0u || sm->num_blocks == 0u)
        return MDS_OK;

    uint32_t bsh = mds_bs_shift(st);
    uint64_t bmask = (1ull << bsh) - 1ull;
    uint32_t wpp = 1u << (bsh - 6u);
    uint64_t start_bi64 = from >> bsh;
    if (start_bi64 >= sm->num_blocks)
        return MDS_OK;
    uint32_t start_bi = (uint32_t)start_bi64;
    const uint32_t* map = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);

    for (uint32_t bi = start_bi; bi < sm->num_blocks; bi++) {
        uint32_t pid = map[bi];
        if (pid == MDS_INVALID_ID)
            continue;
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
        if (!pe || pe->aux == 0u)
            continue;

        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        const uint64_t* words = (const uint64_t*)pbase;
        uint64_t flocal = from & bmask;
        uint32_t wi = (bi == start_bi) ? (uint32_t)(flocal >> 6) : 0u;
        uint32_t bshift = (bi == start_bi) ? (uint32_t)(flocal & 63u) : 0u;
        if (bshift > 0u) {
            uint64_t w = words[wi] & (~0ull << bshift);
            if (w != 0u) {
                *out = (int64_t)(((uint64_t)bi << bsh) + ((uint64_t)wi << 6) + (uint64_t)__builtin_ctzll(w));
                mds_part_release_ro(st, pid);
                return MDS_OK;
            }
            wi++;
        }
        for (; wi < wpp; wi++) {
            uint64_t w = words[wi];
            if (w != 0u) {
                *out = (int64_t)(((uint64_t)bi << bsh) + ((uint64_t)wi << 6) + (uint64_t)__builtin_ctzll(w));
                mds_part_release_ro(st, pid);
                return MDS_OK;
            }
        }
        mds_part_release_ro(st, pid);
    }
    return MDS_OK;
}

int mds_bitset_clear_all(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_bitset_smeta_t* sm = mds_bs_smeta(st);
    uint32_t nb = sm->num_blocks;
    uint32_t* map = (uint32_t*)mds_store_routing_ptr(st, NULL);
    for (uint32_t i = 0; i < nb; i++) {
        uint32_t pid = map[i];
        if (pid != MDS_INVALID_ID) {
            map[i] = MDS_INVALID_ID;
            (void)mds_part_free(st, pid);
        }
    }
    sm->total_pop = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_bitset_bitop(mds_store_t* dst, mds_store_t* src, int op)
{
    if (!dst || !src || op < 0 || op > 2)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(dst))
        return MDS_ERR_RDONLY;
    if (dst == src) {
        if (op == 2)
            return mds_bitset_clear_all(dst);
        return MDS_OK;
    }
    mds_bitset_smeta_t* dm = mds_bs_smeta(dst);
    const mds_bitset_smeta_t* sm = mds_bs_smeta_const(src);

    // Fast word-aligned block path when both bitsets share partitionSize
    if (dm->bits_per_part == sm->bits_per_part) {
        uint32_t max_b = dm->num_blocks > sm->num_blocks ? dm->num_blocks : sm->num_blocks;
        if (op != 0 && max_b > dm->num_blocks) {
            int rc = mds_bs_ensure_blocks(dst, max_b);
            if (rc != MDS_OK)
                return rc;
            dm = mds_bs_smeta(dst);
        }
        uint32_t wpp = (uint32_t)(dm->bits_per_part >> 6);
        uint32_t dnb = dm->num_blocks;
        uint32_t snb = sm->num_blocks;
        uint64_t total_pop = 0u;

        for (uint32_t bi = 0; bi < dnb; bi++) {
            uint32_t* dmap = (uint32_t*)mds_store_routing_ptr(dst, NULL);
            const uint32_t* smap = (const uint32_t*)mds_store_routing_ptr_const(src, NULL);
            uint32_t dpid = dmap[bi];
            uint32_t spid = (bi < snb) ? smap[bi] : MDS_INVALID_ID;

            if (op == 0) {
                if (dpid == MDS_INVALID_ID)
                    continue;
                if (spid == MDS_INVALID_ID) {
                    dmap[bi] = MDS_INVALID_ID;
                    (void)mds_part_free(dst, dpid);
                    continue;
                }
            } else if (spid == MDS_INVALID_ID) {
                if (dpid != MDS_INVALID_ID) {
                    const mds_part_entry_t* dpe = mds_store_part_entry_const(dst, dpid);
                    if (dpe)
                        total_pop += dpe->aux;
                }
                continue;
            } else if (dpid == MDS_INVALID_ID) {
                int rc = mds_part_alloc(dst, MDS_PART_ACTIVE, &dpid);
                if (rc != MDS_OK)
                    return rc;
                dmap = (uint32_t*)mds_store_routing_ptr(dst, NULL);
                dmap[bi] = dpid;
            }

            void* dp = NULL;
            const void* sp = NULL;
            int rc = mds_part_acquire_rw(dst, dpid, &dp);
            if (rc != MDS_OK)
                return rc;
            rc = mds_part_acquire_ro(src, spid, &sp);
            if (rc != MDS_OK) {
                mds_part_release_rw(dst, dpid, 0);
                return rc;
            }
            uint64_t* restrict dw = (uint64_t*)dp;
            const uint64_t* restrict sw = (const uint64_t*)sp;
            uint64_t diff = 0u;
            uint64_t ppop = 0u;
            if (op == 0) {
                for (size_t i = 0; i < (size_t)wpp; i++) {
                    uint64_t oldv = dw[i];
                    uint64_t nv = oldv & sw[i];
                    diff |= (nv ^ oldv);
                    dw[i] = nv;
                    ppop += (uint64_t)__builtin_popcountll(nv);
                }
            } else if (op == 1) {
                for (size_t i = 0; i < (size_t)wpp; i++) {
                    uint64_t oldv = dw[i];
                    uint64_t nv = oldv | sw[i];
                    diff |= (nv ^ oldv);
                    dw[i] = nv;
                    ppop += (uint64_t)__builtin_popcountll(nv);
                }
            } else {
                for (size_t i = 0; i < (size_t)wpp; i++) {
                    uint64_t oldv = dw[i];
                    uint64_t nv = oldv ^ sw[i];
                    diff |= (nv ^ oldv);
                    dw[i] = nv;
                    ppop += (uint64_t)__builtin_popcountll(nv);
                }
            }
            int ch = diff != 0u;
            mds_part_release_ro(src, spid);
            mds_part_entry_t* dpe = mds_store_part_entry(dst, dpid);
            if (dpe)
                dpe->aux = ppop;
            mds_part_release_rw(dst, dpid, ch);
            if (ppop == 0u) {
                dmap = (uint32_t*)mds_store_routing_ptr(dst, NULL);
                dmap[bi] = MDS_INVALID_ID;
                (void)mds_part_free(dst, dpid);
            } else {
                total_pop += ppop;
            }
        }
        dm = mds_bs_smeta(dst);
        dm->total_pop = total_pop;
        mds_store_mark_meta_dirty(dst);
        return MDS_OK;
    }

    // Cross-partitionSize fallback via sparse nextSet
    if (op == 0) {
        int64_t cur = 0;
        while (mds_bitset_next_set(dst, (uint64_t)cur, &cur) == MDS_OK && cur >= 0) {
            int in_src = 0;
            int rc = mds_bitset_get(src, (uint64_t)cur, &in_src);
            if (rc != MDS_OK)
                return rc;
            if (!in_src) {
                rc = mds_bitset_clear_bit(dst, (uint64_t)cur);
                if (rc != MDS_OK)
                    return rc;
            }
            cur++;
        }
    } else if (op == 1) {
        int64_t cur = 0;
        while (mds_bitset_next_set(src, (uint64_t)cur, &cur) == MDS_OK && cur >= 0) {
            int rc = mds_bitset_set(dst, (uint64_t)cur);
            if (rc != MDS_OK)
                return rc;
            cur++;
        }
    } else {
        int64_t cur = 0;
        while (mds_bitset_next_set(src, (uint64_t)cur, &cur) == MDS_OK && cur >= 0) {
            int rc = mds_bitset_flip(dst, (uint64_t)cur);
            if (rc != MDS_OK)
                return rc;
            cur++;
        }
    }
    return MDS_OK;
}

int mds_bitset_scan(mds_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_bit,
    size_t limit, uint64_t* out_bits, size_t* out_n, int* out_has_more, uint64_t* out_next)
{
    if (!st || !out_n || !out_has_more)
        return MDS_ERR_INVALID;
    *out_n = 0;
    *out_has_more = 0;
    if (out_next)
        *out_next = 0u;
    if (limit == 0u || lo > hi)
        return MDS_OK;
    if (has_after) {
        if (after_bit >= hi || after_bit == UINT64_MAX)
            return MDS_OK;
        if (after_bit + 1u > lo)
            lo = after_bit + 1u;
    }

    size_t cnt = 0;
    uint64_t pos = lo;
    while (pos <= hi) {
        int64_t nxt = -1;
        int rc = mds_bitset_next_set(st, pos, &nxt);
        if (rc != MDS_OK)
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
    return MDS_OK;
}
