#include "mds-sketch.h"

#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define MDS_SK_NEON 1
#elif defined(__SSE2__)
#include <emmintrin.h>
#define MDS_SK_SSE2 1
#endif

static inline uint64_t mds_sk_fastdiv_inv(uint32_t d)
{
    return (UINT64_MAX / (uint64_t)d) + 1ull;
}

static inline uint32_t mds_sk_div_u32(uint32_t x, uint32_t d, uint64_t inv, uint32_t* out_rem)
{
    uint32_t q = (uint32_t)(((__uint128_t)x * (__uint128_t)inv) >> 64);
    *out_rem = x - q * d;
    return q;
}

static inline uint32_t mds_sk_div_u64(uint64_t x, uint32_t d, uint64_t inv, uint32_t* out_rem)
{
    uint32_t q = (uint32_t)(((__uint128_t)x * (__uint128_t)inv) >> 64);
    *out_rem = (uint32_t)(x - (uint64_t)q * (uint64_t)d);
    return q;
}

static inline int mds_sk_dpart_valid(const sk_store_t* st, uint32_t pid, sk_kind_t kind, const void* pbase)
{
    const sk_dpart_hdr_t* dh = (const sk_dpart_hdr_t*)pbase;
    uint32_t psize = sk_store_part_size(st);
    return dh->magic == SK_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)kind
        && dh->used_bytes >= MDS_SK_DPART_HDR_OFF && dh->used_bytes <= psize;
}

static inline uint64_t mds_sk_hash(uint64_t seed, const uint8_t* data, size_t len)
{
    uint64_t h = seed ^ ((uint64_t)len * 0x9E3779B97F4A7C15ull);
    size_t i = 0u;
    while (i + 8u <= len) {
        uint64_t w;
        memcpy(&w, data + i, 8u);
        h = sk_mix64(h ^ w);
        i += 8u;
    }
    if (i < len) {
        const uint8_t* t = data + i;
        size_t rem = len - i;
        uint64_t tail = 0u;
        if (rem >= 4u) {
            uint32_t lo;
            memcpy(&lo, t, 4u);
            tail = (uint64_t)lo;
            if (rem >= 6u) {
                uint16_t hi;
                memcpy(&hi, t + 4u, 2u);
                tail |= (uint64_t)hi << 32;
                if (rem == 7u)
                    tail |= (uint64_t)t[6] << 48;
            } else if (rem == 5u) {
                tail |= (uint64_t)t[4] << 32;
            }
        } else if (rem >= 2u) {
            uint16_t lo;
            memcpy(&lo, t, 2u);
            tail = (uint64_t)lo;
            if (rem == 3u)
                tail |= (uint64_t)t[2] << 16;
        } else {
            tail = (uint64_t)t[0];
        }
        h = sk_mix64(h ^ tail ^ ((uint64_t)rem << 56));
    }
    return sk_mix64(h);
}

static inline uint64_t mds_fastrange64(uint64_t h, uint64_t n)
{
    return (uint64_t)(((__uint128_t)h * (__uint128_t)n) >> 64);
}

uint64_t mds_sketch_random_seed(void)
{
    uint64_t s = 0u;
#if defined(__APPLE__)
    arc4random_buf(&s, sizeof(s));
#else
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, &s, sizeof(s));
        close(fd);
        if (n == (ssize_t)sizeof(s))
            return s;
    }
    s = sk_mix64((uint64_t)(uintptr_t)&s ^ 0x9E3779B97F4A7C15ull);
#endif
    return s;
}

static int mds_sk_alloc_parts(sk_store_t* st, uint32_t num_parts, sk_kind_t kind, size_t pid_off_u32)
{
    size_t total_u32 = pid_off_u32 + (size_t)num_parts;
    int rc = sk_store_routing_resize(st, total_u32 * sizeof(uint32_t));
    if (rc != SK_OK)
        return rc;
    uint32_t* rt = (uint32_t*)sk_store_routing_ptr(st, NULL);
    memset(rt, 0, total_u32 * sizeof(uint32_t));
    for (uint32_t i = 0u; i < num_parts; i++)
        rt[pid_off_u32 + i] = SK_INVALID_ID;
    for (uint32_t i = 0u; i < num_parts; i++) {
        uint32_t pid = SK_INVALID_ID;
        rc = sk_part_alloc(st, SK_PART_ACTIVE, &pid);
        if (rc != SK_OK)
            return rc;
        void* pbase = NULL;
        rc = sk_part_acquire_rw(st, pid, &pbase);
        if (rc != SK_OK)
            return rc;
        sk_dpart_hdr_init((sk_dpart_hdr_t*)pbase, pid, kind, MDS_SK_DPART_HDR_OFF);
        sk_part_set_used(st, pid, MDS_SK_DPART_HDR_OFF);
        sk_part_release_rw(st, pid, 1);
        rt = (uint32_t*)sk_store_routing_ptr(st, NULL);
        rt[pid_off_u32 + i] = pid;
    }
    sk_store_mark_routing_dirty(st, 0u, total_u32 * sizeof(uint32_t));
    return SK_OK;
}

static int mds_sk_validate_part_list(sk_store_t* st, const uint32_t* pids, uint32_t nparts, sk_kind_t kind)
{
    uint32_t pcnt = sk_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return SK_ERR_OOM;
    for (uint32_t p = 0u; p < nparts; p++) {
        uint32_t pid = pids[p];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return SK_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const sk_part_entry_t* pe = sk_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & SK_PART_FREE) != 0u) {
            free(seen);
            return SK_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = sk_part_acquire_ro(st, pid, &pbase);
        if (rc != SK_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_sk_dpart_valid(st, pid, kind, pbase);
        sk_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return SK_ERR_CORRUPT;
        }
    }
    free(seen);
    return SK_OK;
}

// =========================================================================
// BloomFilter (64-byte cache-line Split-Block Bloom + 64B dpart_hdr)
// =========================================================================

int mds_bloom_init(sk_store_t* st, uint64_t bits, uint32_t hashes, uint64_t seed)
{
    if (!st || bits == 0u || bits > (1ull << 30) || hashes == 0u || hashes > 32u)
        return SK_ERR_INVALID;
    mds_bloom_smeta_t* sm = (mds_bloom_smeta_t*)sk_store_smeta(st);
    if (sm->magic == MDS_BLOOM_MAGIC)
        return SK_OK;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;

    uint32_t psize = sk_store_part_size(st);
    if (psize <= MDS_SK_DPART_HDR_OFF + 128u)
        return SK_ERR_INVALID;
    uint64_t num_blocks = (bits + 511ull) / 512ull;
    if (num_blocks == 0u)
        num_blocks = 1u;
    uint32_t bpp = (psize - MDS_SK_DPART_HDR_OFF) >> 6;
    uint32_t nparts = (uint32_t)((num_blocks + bpp - 1u) / bpp);

    int rc = mds_sk_alloc_parts(st, nparts, SK_KIND_BLOOM, 0u);
    if (rc != SK_OK)
        return rc;

    sm = (mds_bloom_smeta_t*)sk_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_BLOOM_MAGIC;
    sm->hashes = hashes;
    sm->bits = num_blocks * 512ull;
    sm->num_blocks = num_blocks;
    sm->seed = seed;
    sm->set_bits = 0u;
    sm->blocks_per_part = bpp;
    sm->num_parts = nparts;
    sm->bpp_inv = mds_sk_fastdiv_inv(bpp);
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}

int mds_bloom_validate_open(sk_store_t* st)
{
    if (!st)
        return SK_ERR_CORRUPT;
    const mds_bloom_smeta_t* sm = (const mds_bloom_smeta_t*)sk_store_smeta_const(st);
    uint32_t psize = sk_store_part_size(st);
    uint32_t exp_bpp = (psize > MDS_SK_DPART_HDR_OFF) ? ((psize - MDS_SK_DPART_HDR_OFF) >> 6) : 0u;
    if (sm->magic != MDS_BLOOM_MAGIC || sm->bits == 0u || sm->bits > (1ull << 30) || (sm->bits & 511ull) != 0u
        || sm->hashes == 0u || sm->hashes > 32u || exp_bpp < 2u || sm->blocks_per_part != exp_bpp
        || sm->bpp_inv != mds_sk_fastdiv_inv(exp_bpp))
        return SK_ERR_CORRUPT;
    uint64_t exp_nb = sm->bits >> 9;
    uint32_t exp_np = (uint32_t)((exp_nb + exp_bpp - 1u) / exp_bpp);
    if (sm->num_blocks != exp_nb || sm->num_parts != exp_np || sm->set_bits > sm->bits)
        return SK_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)sk_store_routing_ptr_const(st, &rb);
    if (!pids || rb < (size_t)exp_np * sizeof(uint32_t))
        return SK_ERR_CORRUPT;
    return mds_sk_validate_part_list(st, pids, exp_np, SK_KIND_BLOOM);
}

static inline void mds_bloom_block_masks(uint64_t h2, uint32_t hashes, uint64_t masks[8])
{
    memset(masks, 0, 8u * sizeof(uint64_t));
    uint64_t x = h2;
    for (uint32_t i = 0u; i < hashes; i++) {
        x = sk_mix64(x + 0x9E3779B97F4A7C15ull);
        uint32_t bit = (uint32_t)(x & 511u);
        masks[bit >> 6] |= (1ull << (bit & 63u));
    }
}

int mds_bloom_add(sk_store_t* st, const uint8_t* key, size_t len)
{
    if (!st || (len > 0u && !key))
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    mds_bloom_smeta_t* sm = (mds_bloom_smeta_t*)sk_store_smeta(st);
    uint64_t h1 = mds_sk_hash(sm->seed, key, len);
    uint64_t h2 = sk_mix64(h1 ^ 0xA0761D6478BD642Full);
    uint64_t blk = mds_fastrange64(h1, sm->num_blocks);
    uint32_t boff = 0u;
    uint32_t pi = mds_sk_div_u64(blk, sm->blocks_per_part, sm->bpp_inv, &boff);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return SK_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)sk_store_routing_ptr_const(st, NULL))[pi];

    uint64_t masks[8];
    mds_bloom_block_masks(h2, sm->hashes, masks);

    void* pbase = NULL;
    int rc = sk_part_acquire_rw(st, pid, &pbase);
    if (rc != SK_OK)
        return rc;
    sk_dpart_hdr_t* dh = (sk_dpart_hdr_t*)pbase;
    uint64_t* w = (uint64_t*)(void*)((uint8_t*)pbase + MDS_SK_DPART_HDR_OFF + (size_t)boff * 64u);
    uint64_t added = 0u;
    for (int i = 0; i < 8; i++) {
        uint64_t m = masks[i];
        if (m == 0u)
            continue;
        uint64_t diff = m & ~w[i];
        if (diff != 0u) {
            w[i] |= diff;
            added += (uint64_t)__builtin_popcountll(diff);
        }
    }
    if (added > 0u) {
        uint32_t need = MDS_SK_DPART_HDR_OFF + (boff + 1u) * 64u;
        if (need > dh->used_bytes) {
            dh->used_bytes = need;
            sk_part_set_used(st, pid, need);
        }
        sm->set_bits += added;
        sk_store_mark_meta_dirty(st);
    }
    sk_part_release_rw(st, pid, added > 0u ? 1 : 0);
    return SK_OK;
}

int mds_bloom_may_contain(sk_store_t* st, const uint8_t* key, size_t len, int* out)
{
    if (!st || !out || (len > 0u && !key))
        return SK_ERR_INVALID;
    const mds_bloom_smeta_t* sm = (const mds_bloom_smeta_t*)sk_store_smeta_const(st);
    if (sm->set_bits == 0u) {
        *out = 0;
        return SK_OK;
    }
    uint64_t h1 = mds_sk_hash(sm->seed, key, len);
    uint64_t h2 = sk_mix64(h1 ^ 0xA0761D6478BD642Full);
    uint64_t blk = mds_fastrange64(h1, sm->num_blocks);
    uint32_t boff = 0u;
    uint32_t pi = mds_sk_div_u64(blk, sm->blocks_per_part, sm->bpp_inv, &boff);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return SK_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)sk_store_routing_ptr_const(st, NULL))[pi];

    uint64_t masks[8];
    mds_bloom_block_masks(h2, sm->hashes, masks);

    const void* pbase = NULL;
    int rc = sk_part_acquire_ro(st, pid, &pbase);
    if (rc != SK_OK)
        return rc;
    const sk_dpart_hdr_t* dh = (const sk_dpart_hdr_t*)pbase;
    uint32_t need = MDS_SK_DPART_HDR_OFF + (boff + 1u) * 64u;
    if (need > dh->used_bytes) {
        sk_part_release_ro(st, pid);
        *out = 0;
        return SK_OK;
    }
    const uint64_t* w = (const uint64_t*)(const void*)((const uint8_t*)pbase + MDS_SK_DPART_HDR_OFF
        + (size_t)boff * 64u);
    uint64_t miss = 0u;
    for (int i = 0; i < 8; i++)
        miss |= (masks[i] & ~w[i]);
    sk_part_release_ro(st, pid);
    *out = (miss == 0u) ? 1 : 0;
    return SK_OK;
}

int mds_bloom_merge(sk_store_t* dst, sk_store_t* src)
{
    if (!dst || !src)
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(dst))
        return SK_ERR_RDONLY;
    mds_bloom_smeta_t* dm = (mds_bloom_smeta_t*)sk_store_smeta(dst);
    const mds_bloom_smeta_t* sm = (const mds_bloom_smeta_t*)sk_store_smeta_const(src);
    if (dm->bits != sm->bits || dm->hashes != sm->hashes || dm->seed != sm->seed)
        return SK_ERR_TYPE;
    if (dst == src)
        return SK_OK;

    const uint32_t* dpids = (const uint32_t*)sk_store_routing_ptr_const(dst, NULL);
    const uint32_t* spids = (const uint32_t*)sk_store_routing_ptr_const(src, NULL);
    uint64_t total_blocks = dm->num_blocks;
    uint64_t new_pop = 0u;

    if (dm->blocks_per_part == sm->blocks_per_part && dm->num_parts == sm->num_parts) {
        uint32_t bpp = dm->blocks_per_part;
        for (uint32_t p = 0u; p < dm->num_parts; p++) {
            void* dp = NULL;
            const void* sp = NULL;
            int rc = sk_part_acquire_rw(dst, dpids[p], &dp);
            if (rc != SK_OK)
                return rc;
            rc = sk_part_acquire_ro(src, spids[p], &sp);
            if (rc != SK_OK) {
                sk_part_release_rw(dst, dpids[p], 0);
                return rc;
            }
            sk_dpart_hdr_t* ddh = (sk_dpart_hdr_t*)dp;
            const sk_dpart_hdr_t* sdh = (const sk_dpart_hdr_t*)sp;
            uint32_t d_w = (ddh->used_bytes > MDS_SK_DPART_HDR_OFF) ? ((ddh->used_bytes - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
            uint32_t s_w = (sdh->used_bytes > MDS_SK_DPART_HDR_OFF) ? ((sdh->used_bytes - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
            uint64_t max_w = (uint64_t)bpp * 8ull;
            if ((uint64_t)p * bpp + bpp > total_blocks)
                max_w = (total_blocks - (uint64_t)p * bpp) * 8ull;
            uint32_t lim = d_w > s_w ? d_w : s_w;
            if ((uint64_t)lim > max_w)
                lim = (uint32_t)max_w;

            uint64_t* restrict dw = (uint64_t*)(void*)((uint8_t*)dp + MDS_SK_DPART_HDR_OFF);
            const uint64_t* restrict sw = (const uint64_t*)(const void*)((const uint8_t*)sp + MDS_SK_DPART_HDR_OFF);
            uint64_t diff = 0u;
            for (uint32_t i = 0u; i < lim; i++) {
                uint64_t oldv = (i < d_w) ? dw[i] : 0u;
                uint64_t sv = (i < s_w) ? sw[i] : 0u;
                uint64_t merged = oldv | sv;
                diff |= (merged ^ oldv);
                if (merged != oldv)
                    dw[i] = merged;
                new_pop += (uint64_t)__builtin_popcountll(merged);
            }
            if (s_w > d_w && diff != 0u) {
                uint32_t need = MDS_SK_DPART_HDR_OFF + ((lim + 7u) & ~7u) * 8u;
                uint32_t psize = sk_store_part_size(dst);
                if (need > psize)
                    need = psize;
                if (need > ddh->used_bytes) {
                    ddh->used_bytes = need;
                    sk_part_set_used(dst, dpids[p], need);
                }
            }
            sk_part_release_ro(src, spids[p]);
            sk_part_release_rw(dst, dpids[p], diff != 0u);
        }
    } else {
        // Cross-partitionSize merge by linear block index [0..total_blocks)
        uint32_t dbpp = dm->blocks_per_part;
        uint32_t sbpp = sm->blocks_per_part;
        uint64_t db_inv = dm->bpp_inv;
        uint64_t sb_inv = sm->bpp_inv;
        uint64_t bi = 0u;
        while (bi < total_blocks) {
            uint32_t doff = 0u, soff = 0u;
            uint32_t dpi = mds_sk_div_u64(bi, dbpp, db_inv, &doff);
            uint32_t spi = mds_sk_div_u64(bi, sbpp, sb_inv, &soff);
            uint64_t chunk = total_blocks - bi;
            if ((uint64_t)(dbpp - doff) < chunk)
                chunk = dbpp - doff;
            if ((uint64_t)(sbpp - soff) < chunk)
                chunk = sbpp - soff;

            void* dp = NULL;
            const void* sp = NULL;
            int rc = sk_part_acquire_rw(dst, dpids[dpi], &dp);
            if (rc != SK_OK)
                return rc;
            rc = sk_part_acquire_ro(src, spids[spi], &sp);
            if (rc != SK_OK) {
                sk_part_release_rw(dst, dpids[dpi], 0);
                return rc;
            }
            sk_dpart_hdr_t* ddh = (sk_dpart_hdr_t*)dp;
            const sk_dpart_hdr_t* sdh = (const sk_dpart_hdr_t*)sp;
            uint32_t d_w = (ddh->used_bytes > MDS_SK_DPART_HDR_OFF) ? ((ddh->used_bytes - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
            uint32_t s_w = (sdh->used_bytes > MDS_SK_DPART_HDR_OFF) ? ((sdh->used_bytes - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
            uint64_t* dw_all = (uint64_t*)(void*)((uint8_t*)dp + MDS_SK_DPART_HDR_OFF);
            const uint64_t* sw_all = (const uint64_t*)(const void*)((const uint8_t*)sp + MDS_SK_DPART_HDR_OFF);
            uint32_t dw_start = doff * 8u;
            uint32_t sw_start = soff * 8u;
            uint32_t nwords = (uint32_t)(chunk * 8u);
            uint64_t diff = 0u;
            uint32_t high_dw = 0u;
            for (uint32_t i = 0u; i < nwords; i++) {
                uint32_t di = dw_start + i;
                uint32_t si = sw_start + i;
                uint64_t oldv = (di < d_w) ? dw_all[di] : 0u;
                uint64_t sv = (si < s_w) ? sw_all[si] : 0u;
                uint64_t merged = oldv | sv;
                if (merged != oldv) {
                    dw_all[di] = merged;
                    diff |= (merged ^ oldv);
                    if (di + 1u > high_dw)
                        high_dw = di + 1u;
                }
                if (merged != 0u)
                    new_pop += (uint64_t)__builtin_popcountll(merged);
            }
            if (high_dw > 0u) {
                uint32_t need = MDS_SK_DPART_HDR_OFF + ((high_dw + 7u) & ~7u) * 8u;
                uint32_t psize = sk_store_part_size(dst);
                if (need > psize)
                    need = psize;
                if (need > ddh->used_bytes) {
                    ddh->used_bytes = need;
                    sk_part_set_used(dst, dpids[dpi], need);
                }
            }
            sk_part_release_ro(src, spids[spi]);
            sk_part_release_rw(dst, dpids[dpi], diff != 0u);
            bi += chunk;
        }
    }
    dm->set_bits = new_pop;
    sk_store_mark_meta_dirty(dst);
    return SK_OK;
}

int mds_bloom_clear(sk_store_t* st)
{
    if (!st)
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    mds_bloom_smeta_t* sm = (mds_bloom_smeta_t*)sk_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)sk_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0u; p < sm->num_parts; p++) {
        void* dp = NULL;
        int rc = sk_part_acquire_rw(st, pids[p], &dp);
        if (rc != SK_OK)
            return rc;
        sk_dpart_hdr_t* dh = (sk_dpart_hdr_t*)dp;
        if (dh->used_bytes > MDS_SK_DPART_HDR_OFF) {
            memset((uint8_t*)dp + MDS_SK_DPART_HDR_OFF, 0, dh->used_bytes - MDS_SK_DPART_HDR_OFF);
            dh->used_bytes = MDS_SK_DPART_HDR_OFF;
            sk_part_release_rw(st, pids[p], 1);
        } else {
            sk_part_release_rw(st, pids[p], 0);
        }
    }
    sm->set_bits = 0u;
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}

// =========================================================================
// CountMinSketch (partitionSize-independent block-striped tiles: 1 pin/op!)
// =========================================================================

static inline uint32_t mds_cms_tile_shift_for(uint32_t depth)
{
    if (depth <= 16u)
        return 6u;
    if (depth <= 32u)
        return 5u;
    return 4u;
}

int mds_cms_init(sk_store_t* st, uint32_t width, uint32_t depth, uint64_t seed)
{
    if (!st || width == 0u || depth == 0u || depth > 64u || (uint64_t)width * depth > (1ull << 24))
        return SK_ERR_INVALID;
    mds_cms_smeta_t* sm = (mds_cms_smeta_t*)sk_store_smeta(st);
    if (sm->magic == MDS_CMS_MAGIC)
        return SK_OK;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;

    uint32_t psize = sk_store_part_size(st);
    uint32_t tsh = mds_cms_tile_shift_for(depth);
    uint32_t tw = 1u << tsh;
    uint32_t ntiles = (width + tw - 1u) >> tsh;
    uint32_t tcnt = tw * depth;
    uint32_t cpp = (psize > MDS_SK_DPART_HDR_OFF) ? ((psize - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
    uint32_t tpp = cpp / tcnt;
    if (tpp < 2u)
        return SK_ERR_INVALID;
    uint32_t nparts = (ntiles + tpp - 1u) / tpp;
    if (nparts == 0u)
        nparts = 1u;

    int rc = mds_sk_alloc_parts(st, nparts, SK_KIND_CMS, 0u);
    if (rc != SK_OK)
        return rc;

    sm = (mds_cms_smeta_t*)sk_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_CMS_MAGIC;
    sm->width = width;
    sm->depth = depth;
    sm->tile_shift = tsh;
    sm->num_tiles = ntiles;
    sm->tile_cnt = tcnt;
    sm->tiles_per_part = tpp;
    sm->num_parts = nparts;
    sm->seed = seed;
    sm->total_count = 0u;
    sm->tpp_inv = mds_sk_fastdiv_inv(tpp);
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}

int mds_cms_validate_open(sk_store_t* st)
{
    if (!st)
        return SK_ERR_CORRUPT;
    const mds_cms_smeta_t* sm = (const mds_cms_smeta_t*)sk_store_smeta_const(st);
    if (sm->magic != MDS_CMS_MAGIC || sm->width == 0u || sm->depth == 0u || sm->depth > 64u
        || (uint64_t)sm->width * sm->depth > (1ull << 24))
        return SK_ERR_CORRUPT;
    uint32_t tsh = mds_cms_tile_shift_for(sm->depth);
    uint32_t tw = 1u << tsh;
    uint32_t ntiles = (sm->width + tw - 1u) >> tsh;
    uint32_t tcnt = tw * sm->depth;
    uint32_t psize = sk_store_part_size(st);
    uint32_t cpp = (psize > MDS_SK_DPART_HDR_OFF) ? ((psize - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
    uint32_t tpp = cpp / tcnt;
    if (tpp < 2u || sm->tile_shift != tsh || sm->num_tiles != ntiles || sm->tile_cnt != tcnt
        || sm->tiles_per_part != tpp || sm->tpp_inv != mds_sk_fastdiv_inv(tpp))
        return SK_ERR_CORRUPT;
    uint32_t exp_np = (ntiles + tpp - 1u) / tpp;
    if (exp_np == 0u)
        exp_np = 1u;
    if (sm->num_parts != exp_np)
        return SK_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)sk_store_routing_ptr_const(st, &rb);
    if (!pids || rb < (size_t)exp_np * sizeof(uint32_t))
        return SK_ERR_CORRUPT;
    return mds_sk_validate_part_list(st, pids, exp_np, SK_KIND_CMS);
}

int mds_cms_add(sk_store_t* st, const uint8_t* key, size_t len, uint64_t delta)
{
    if (!st || (len > 0u && !key))
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    if (delta == 0u)
        return SK_OK;

    mds_cms_smeta_t* sm = (mds_cms_smeta_t*)sk_store_smeta(st);
    uint32_t width = sm->width;
    uint32_t depth = sm->depth;
    uint32_t tsh = sm->tile_shift;
    uint32_t tw_full = 1u << tsh;
    uint64_t h1 = mds_sk_hash(sm->seed, key, len);
    uint64_t h2 = sk_mix64(h1 ^ 0xD6E8FEB86659FD93ull) | 1ull;

    uint32_t col0 = (uint32_t)mds_fastrange64(h1, width);
    uint32_t t = col0 >> tsh;
    uint32_t tw = (t + 1u < sm->num_tiles) ? tw_full : (width - (t << tsh));
    uint32_t loc_t = 0u;
    uint32_t pi = mds_sk_div_u32(t, sm->tiles_per_part, sm->tpp_inv, &loc_t);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return SK_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)sk_store_routing_ptr_const(st, NULL))[pi];

    // ALL depth rows live inside ONE SINGLE tile in ONE SINGLE partition!
    void* pbase = NULL;
    int rc = sk_part_acquire_rw(st, pid, &pbase);
    if (rc != SK_OK)
        return rc;
    sk_dpart_hdr_t* dh = (sk_dpart_hdr_t*)pbase;
    uint64_t* tile = (uint64_t*)(void*)((uint8_t*)pbase + MDS_SK_DPART_HDR_OFF) + (size_t)loc_t * sm->tile_cnt;

    int ch = 0;
    uint32_t c0 = col0 & (tw_full - 1u);
    uint64_t cur0 = tile[c0];
    uint64_t nv0 = (cur0 > UINT64_MAX - delta) ? UINT64_MAX : (cur0 + delta);
    if (nv0 != cur0) {
        tile[c0] = nv0;
        ch = 1;
    }
    for (uint32_t r = 1u; r < depth; r++) {
        uint32_t col = (uint32_t)mds_fastrange64(sk_mix64(h1 + (uint64_t)r * h2), tw);
        uint64_t* cell = &tile[(size_t)r * tw_full + col];
        uint64_t cur = *cell;
        uint64_t nv = (cur > UINT64_MAX - delta) ? UINT64_MAX : (cur + delta);
        if (nv != cur) {
            *cell = nv;
            ch = 1;
        }
    }
    if (ch) {
        uint32_t need = MDS_SK_DPART_HDR_OFF + (loc_t + 1u) * sm->tile_cnt * 8u;
        if (need > dh->used_bytes) {
            dh->used_bytes = need;
            sk_part_set_used(st, pid, need);
        }
    }
    sk_part_release_rw(st, pid, ch);
    sm->total_count = (sm->total_count > UINT64_MAX - delta) ? UINT64_MAX : (sm->total_count + delta);
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}

int mds_cms_count(sk_store_t* st, const uint8_t* key, size_t len, uint64_t* out)
{
    if (!st || !out || (len > 0u && !key))
        return SK_ERR_INVALID;
    const mds_cms_smeta_t* sm = (const mds_cms_smeta_t*)sk_store_smeta_const(st);
    if (sm->total_count == 0u) {
        *out = 0u;
        return SK_OK;
    }
    uint32_t width = sm->width;
    uint32_t depth = sm->depth;
    uint32_t tsh = sm->tile_shift;
    uint32_t tw_full = 1u << tsh;
    uint64_t h1 = mds_sk_hash(sm->seed, key, len);
    uint64_t h2 = sk_mix64(h1 ^ 0xD6E8FEB86659FD93ull) | 1ull;

    uint32_t col0 = (uint32_t)mds_fastrange64(h1, width);
    uint32_t t = col0 >> tsh;
    uint32_t tw = (t + 1u < sm->num_tiles) ? tw_full : (width - (t << tsh));
    uint32_t loc_t = 0u;
    uint32_t pi = mds_sk_div_u32(t, sm->tiles_per_part, sm->tpp_inv, &loc_t);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return SK_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)sk_store_routing_ptr_const(st, NULL))[pi];

    const void* pbase = NULL;
    int rc = sk_part_acquire_ro(st, pid, &pbase);
    if (rc != SK_OK)
        return rc;
    const sk_dpart_hdr_t* dh = (const sk_dpart_hdr_t*)pbase;
    uint32_t need = MDS_SK_DPART_HDR_OFF + (loc_t + 1u) * sm->tile_cnt * 8u;
    if (need > dh->used_bytes) {
        sk_part_release_ro(st, pid);
        *out = 0u;
        return SK_OK;
    }
    const uint64_t* tile = (const uint64_t*)(const void*)((const uint8_t*)pbase + MDS_SK_DPART_HDR_OFF)
        + (size_t)loc_t * sm->tile_cnt;
    uint64_t mn = tile[col0 & (tw_full - 1u)];
    for (uint32_t r = 1u; r < depth; r++) {
        uint32_t col = (uint32_t)mds_fastrange64(sk_mix64(h1 + (uint64_t)r * h2), tw);
        uint64_t v = tile[(size_t)r * tw_full + col];
        if (v < mn)
            mn = v;
    }
    sk_part_release_ro(st, pid);
    *out = mn;
    return SK_OK;
}

int mds_cms_merge(sk_store_t* dst, sk_store_t* src)
{
    if (!dst || !src)
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(dst))
        return SK_ERR_RDONLY;
    mds_cms_smeta_t* dm = (mds_cms_smeta_t*)sk_store_smeta(dst);
    const mds_cms_smeta_t* sm = (const mds_cms_smeta_t*)sk_store_smeta_const(src);
    if (dm->width != sm->width || dm->depth != sm->depth || dm->seed != sm->seed)
        return SK_ERR_TYPE;

    const uint32_t* dpids = (const uint32_t*)sk_store_routing_ptr_const(dst, NULL);
    if (dst == src) {
        for (uint32_t p = 0u; p < dm->num_parts; p++) {
            void* dp = NULL;
            int rc = sk_part_acquire_rw(dst, dpids[p], &dp);
            if (rc != SK_OK)
                return rc;
            const sk_dpart_hdr_t* dh = (const sk_dpart_hdr_t*)dp;
            uint32_t used_c = (dh->used_bytes > MDS_SK_DPART_HDR_OFF)
                ? ((dh->used_bytes - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
            uint64_t* dc = (uint64_t*)(void*)((uint8_t*)dp + MDS_SK_DPART_HDR_OFF);
            int ch = 0;
            for (uint32_t i = 0u; i < used_c; i++) {
                if (dc[i] == 0u)
                    continue;
                uint64_t nv = (dc[i] > UINT64_MAX - dc[i]) ? UINT64_MAX : (dc[i] + dc[i]);
                if (nv != dc[i]) {
                    dc[i] = nv;
                    ch = 1;
                }
            }
            sk_part_release_rw(dst, dpids[p], ch);
        }
        dm->total_count = (dm->total_count > UINT64_MAX - dm->total_count)
            ? UINT64_MAX : (dm->total_count + dm->total_count);
        sk_store_mark_meta_dirty(dst);
        return SK_OK;
    }

    const uint32_t* spids = (const uint32_t*)sk_store_routing_ptr_const(src, NULL);
    uint32_t tcnt = dm->tile_cnt;

    if (dm->tiles_per_part == sm->tiles_per_part && dm->num_parts == sm->num_parts) {
        for (uint32_t p = 0u; p < dm->num_parts; p++) {
            void* dp = NULL;
            const void* sp = NULL;
            int rc = sk_part_acquire_rw(dst, dpids[p], &dp);
            if (rc != SK_OK)
                return rc;
            rc = sk_part_acquire_ro(src, spids[p], &sp);
            if (rc != SK_OK) {
                sk_part_release_rw(dst, dpids[p], 0);
                return rc;
            }
            sk_dpart_hdr_t* ddh = (sk_dpart_hdr_t*)dp;
            const sk_dpart_hdr_t* sdh = (const sk_dpart_hdr_t*)sp;
            uint32_t s_c = (sdh->used_bytes > MDS_SK_DPART_HDR_OFF)
                ? ((sdh->used_bytes - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
            uint64_t* dc = (uint64_t*)(void*)((uint8_t*)dp + MDS_SK_DPART_HDR_OFF);
            const uint64_t* sc = (const uint64_t*)(const void*)((const uint8_t*)sp + MDS_SK_DPART_HDR_OFF);
            int ch = 0;
            uint32_t high_c = 0u;
            for (uint32_t i = 0u; i < s_c; i++) {
                if (sc[i] == 0u)
                    continue;
                uint64_t nv = (dc[i] > UINT64_MAX - sc[i]) ? UINT64_MAX : (dc[i] + sc[i]);
                if (nv != dc[i]) {
                    dc[i] = nv;
                    ch = 1;
                    high_c = i + 1u;
                }
            }
            if (high_c > 0u) {
                uint32_t need = MDS_SK_DPART_HDR_OFF + ((high_c + tcnt - 1u) / tcnt) * tcnt * 8u;
                uint32_t psize = sk_store_part_size(dst);
                if (need > psize)
                    need = psize;
                if (need > ddh->used_bytes) {
                    ddh->used_bytes = need;
                    sk_part_set_used(dst, dpids[p], need);
                }
            }
            sk_part_release_ro(src, spids[p]);
            sk_part_release_rw(dst, dpids[p], ch);
        }
    } else {
        // Cross-partitionSize tile-by-tile merge (tile layout depends only on width & depth!)
        uint32_t dtpp = dm->tiles_per_part;
        uint32_t stpp = sm->tiles_per_part;
        uint64_t d_inv = dm->tpp_inv;
        uint64_t s_inv = sm->tpp_inv;
        uint32_t ntiles = dm->num_tiles;
        uint32_t cur_dpid = SK_INVALID_ID;
        void* cur_dp = NULL;
        int cur_dch = 0;
        sk_part_rc_t src_rc;
        sk_part_rc_init(&src_rc, src);

        int rc = SK_OK;
        for (uint32_t t = 0u; t < ntiles; t++) {
            uint32_t dloc = 0u, sloc = 0u;
            uint32_t dpi = mds_sk_div_u32(t, dtpp, d_inv, &dloc);
            uint32_t spi = mds_sk_div_u32(t, stpp, s_inv, &sloc);
            rc = sk_part_rc_pin(&src_rc, spids[spi]);
            if (rc != SK_OK)
                break;
            const sk_dpart_hdr_t* sdh = (const sk_dpart_hdr_t*)src_rc.base;
            uint32_t s_need = MDS_SK_DPART_HDR_OFF + (sloc + 1u) * tcnt * 8u;
            if (s_need > sdh->used_bytes)
                continue;
            uint32_t dpid = dpids[dpi];
            if (dpid != cur_dpid || !cur_dp) {
                if (cur_dpid != SK_INVALID_ID)
                    sk_part_release_rw(dst, cur_dpid, cur_dch);
                rc = sk_part_acquire_rw(dst, dpid, &cur_dp);
                if (rc != SK_OK) {
                    cur_dpid = SK_INVALID_ID;
                    cur_dp = NULL;
                    break;
                }
                cur_dpid = dpid;
                cur_dch = 0;
            }
            sk_dpart_hdr_t* ddh = (sk_dpart_hdr_t*)cur_dp;
            uint64_t* dc = (uint64_t*)(void*)((uint8_t*)cur_dp + MDS_SK_DPART_HDR_OFF) + (size_t)dloc * tcnt;
            const uint64_t* sc = (const uint64_t*)(const void*)((const uint8_t*)src_rc.base + MDS_SK_DPART_HDR_OFF)
                + (size_t)sloc * tcnt;
            int tch = 0;
            for (uint32_t i = 0u; i < tcnt; i++) {
                if (sc[i] == 0u)
                    continue;
                uint64_t nv = (dc[i] > UINT64_MAX - sc[i]) ? UINT64_MAX : (dc[i] + sc[i]);
                if (nv != dc[i]) {
                    dc[i] = nv;
                    tch = 1;
                }
            }
            if (tch) {
                cur_dch = 1;
                uint32_t d_need = MDS_SK_DPART_HDR_OFF + (dloc + 1u) * tcnt * 8u;
                if (d_need > ddh->used_bytes) {
                    ddh->used_bytes = d_need;
                    sk_part_set_used(dst, dpid, d_need);
                }
            }
        }
        if (cur_dpid != SK_INVALID_ID)
            sk_part_release_rw(dst, cur_dpid, cur_dch);
        sk_part_rc_done(&src_rc);
        if (rc != SK_OK)
            return rc;
    }
    dm->total_count = (dm->total_count > UINT64_MAX - sm->total_count)
        ? UINT64_MAX : (dm->total_count + sm->total_count);
    sk_store_mark_meta_dirty(dst);
    return SK_OK;
}

int mds_cms_clear(sk_store_t* st)
{
    if (!st)
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    mds_cms_smeta_t* sm = (mds_cms_smeta_t*)sk_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)sk_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0u; p < sm->num_parts; p++) {
        void* dp = NULL;
        int rc = sk_part_acquire_rw(st, pids[p], &dp);
        if (rc != SK_OK)
            return rc;
        sk_dpart_hdr_t* dh = (sk_dpart_hdr_t*)dp;
        if (dh->used_bytes > MDS_SK_DPART_HDR_OFF) {
            memset((uint8_t*)dp + MDS_SK_DPART_HDR_OFF, 0, dh->used_bytes - MDS_SK_DPART_HDR_OFF);
            dh->used_bytes = MDS_SK_DPART_HDR_OFF;
            sk_part_release_rw(st, pids[p], 1);
        } else {
            sk_part_release_rw(st, pids[p], 0);
        }
    }
    sm->total_count = 0u;
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}

// =========================================================================
// HyperLogLog (Ertl histogram in idx.mds + 64B-hdr demand-paged regs)
// =========================================================================

static double mds_hll_sigma(double x)
{
    if (!(x >= 0.0 && x < 1.0))
        return (double)INFINITY;
    double y = 1.0, z = x, z_prev;
    do {
        x *= x;
        z_prev = z;
        z += x * y;
        y += y;
    } while (z != z_prev);
    return z;
}

static double mds_hll_tau(double x)
{
    if (!(x > 0.0 && x < 1.0))
        return 0.0;
    double y = 1.0, z = 1.0 - x, z_prev;
    do {
        x = sqrt(x);
        z_prev = z;
        y *= 0.5;
        z -= (1.0 - x) * (1.0 - x) * y;
    } while (z != z_prev);
    return z / 3.0;
}

static uint32_t* mds_hll_hist(sk_store_t* st)
{
    return (uint32_t*)sk_store_routing_ptr(st, NULL);
}

static const uint32_t* mds_hll_hist_const(const sk_store_t* st)
{
    return (const uint32_t*)sk_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_hll_pids_const(const sk_store_t* st)
{
    return ((const uint32_t*)sk_store_routing_ptr_const(st, NULL)) + 64u;
}

static double mds_hll_compute_ertl(uint32_t precision, const uint32_t hist[64])
{
    double m = (double)(1u << precision);
    uint32_t q = 64u - precision;
    double z = m * mds_hll_tau(1.0 - (double)hist[q + 1u] / m);
    for (uint32_t k = q; k >= 1u; k--)
        z = (z + (double)hist[k]) * 0.5;
    z += m * mds_hll_sigma((double)hist[0] / m);
    const double alpha_inf = 0.721347520444481703680;
    return alpha_inf * m * m / z;
}

int mds_hll_init(sk_store_t* st, uint32_t precision, uint64_t seed)
{
    if (!st || precision < 4u || precision > 18u)
        return SK_ERR_INVALID;
    mds_hll_smeta_t* sm = (mds_hll_smeta_t*)sk_store_smeta(st);
    if (sm->magic == MDS_HLL_MAGIC)
        return SK_OK;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;

    uint32_t psize = sk_store_part_size(st);
    if (psize <= MDS_SK_DPART_HDR_OFF + 16u)
        return SK_ERR_INVALID;
    uint32_t rpp = psize - MDS_SK_DPART_HDR_OFF;
    uint32_t m = 1u << precision;
    uint32_t nparts = (m + rpp - 1u) / rpp;
    if (nparts == 0u)
        nparts = 1u;

    int rc = mds_sk_alloc_parts(st, nparts, SK_KIND_HLL, 64u);
    if (rc != SK_OK)
        return rc;
    uint32_t* hist = mds_hll_hist(st);
    hist[0] = m;
    sk_store_mark_routing_dirty(st, 0u, 64u * sizeof(uint32_t));

    sm = (mds_hll_smeta_t*)sk_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_HLL_MAGIC;
    sm->precision = precision;
    sm->num_regs = m;
    sm->zero_regs = m;
    sm->seed = seed;
    sm->cached_card = 0.0;
    sm->card_valid = 1u;
    sm->num_parts = nparts;
    sm->regs_per_part = rpp;
    sm->rpp_inv = mds_sk_fastdiv_inv(rpp);
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}

int mds_hll_validate_open(sk_store_t* st)
{
    if (!st)
        return SK_ERR_CORRUPT;
    const mds_hll_smeta_t* sm = (const mds_hll_smeta_t*)sk_store_smeta_const(st);
    uint32_t psize = sk_store_part_size(st);
    uint32_t exp_rpp = (psize > MDS_SK_DPART_HDR_OFF) ? (psize - MDS_SK_DPART_HDR_OFF) : 0u;
    if (sm->magic != MDS_HLL_MAGIC || sm->precision < 4u || sm->precision > 18u
        || exp_rpp < 16u || sm->regs_per_part != exp_rpp || sm->rpp_inv != mds_sk_fastdiv_inv(exp_rpp))
        return SK_ERR_CORRUPT;
    uint32_t exp_m = 1u << sm->precision;
    uint32_t exp_np = (exp_m + exp_rpp - 1u) / exp_rpp;
    if (sm->num_regs != exp_m || sm->num_parts != exp_np || sm->zero_regs > exp_m)
        return SK_ERR_CORRUPT;
    if (sm->card_valid > 1u || (sm->card_valid && (!isfinite(sm->cached_card) || sm->cached_card < 0.0)))
        return SK_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* rt = (const uint32_t*)sk_store_routing_ptr_const(st, &rb);
    if (!rt || rb < (64u + (size_t)exp_np) * sizeof(uint32_t))
        return SK_ERR_CORRUPT;
    uint32_t max_rho = (64u - sm->precision) + 1u;
    uint64_t hsum = 0u;
    for (uint32_t i = 0u; i < 64u; i++) {
        if (i > max_rho && rt[i] != 0u)
            return SK_ERR_CORRUPT;
        hsum += rt[i];
    }
    if (hsum != (uint64_t)exp_m || rt[0] != sm->zero_regs)
        return SK_ERR_CORRUPT;
    return mds_sk_validate_part_list(st, rt + 64u, exp_np, SK_KIND_HLL);
}

int mds_hll_add(sk_store_t* st, const uint8_t* key, size_t len)
{
    if (!st || (len > 0u && !key))
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    mds_hll_smeta_t* sm = (mds_hll_smeta_t*)sk_store_smeta(st);
    uint32_t p = sm->precision;
    if (__builtin_expect(p < 4u || p > 18u, 0))
        return SK_ERR_CORRUPT;
    uint64_t h = mds_sk_hash(sm->seed, key, len);
    uint32_t idx = (uint32_t)(h >> (64u - p));
    uint64_t rem = h << p;
    uint8_t rho = (rem == 0u) ? (uint8_t)(64u - p + 1u) : (uint8_t)(__builtin_clzll(rem) + 1);

    uint32_t loc = 0u;
    uint32_t pi = mds_sk_div_u32(idx, sm->regs_per_part, sm->rpp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return SK_ERR_CORRUPT;
    uint32_t pid = mds_hll_pids_const(st)[pi];
    void* pbase = NULL;
    int rc = sk_part_acquire_rw(st, pid, &pbase);
    if (rc != SK_OK)
        return rc;
    sk_dpart_hdr_t* dh = (sk_dpart_hdr_t*)pbase;
    uint32_t need = MDS_SK_DPART_HDR_OFF + loc + 1u;
    uint8_t* reg = (uint8_t*)pbase + MDS_SK_DPART_HDR_OFF + loc;
    uint8_t prev = (need <= dh->used_bytes) ? *reg : 0u;
    if (rho > prev) {
        *reg = rho;
        if (need > dh->used_bytes) {
            dh->used_bytes = need;
            sk_part_set_used(st, pid, need);
        }
        uint32_t* hist = mds_hll_hist(st);
        if (prev < 64u && hist[prev] > 0u)
            hist[prev]--;
        if (rho < 64u)
            hist[rho]++;
        sk_store_mark_routing_dirty(st, 0u, 64u * sizeof(uint32_t));
        if (prev == 0u && sm->zero_regs > 0u)
            sm->zero_regs--;
        sm->card_valid = 0u;
        sk_store_mark_meta_dirty(st);
        sk_part_release_rw(st, pid, 1);
    } else {
        sk_part_release_rw(st, pid, 0);
    }
    return SK_OK;
}

double mds_hll_count(sk_store_t* st)
{
    if (!st)
        return 0.0;
    const mds_hll_smeta_t* smc = (const mds_hll_smeta_t*)sk_store_smeta_const(st);
    if (smc->card_valid)
        return smc->cached_card;
    return mds_hll_compute_ertl(smc->precision, mds_hll_hist_const(st));
}

int mds_hll_merge(sk_store_t* dst, sk_store_t* src)
{
    if (!dst || !src)
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(dst))
        return SK_ERR_RDONLY;
    mds_hll_smeta_t* dm = (mds_hll_smeta_t*)sk_store_smeta(dst);
    const mds_hll_smeta_t* sm = (const mds_hll_smeta_t*)sk_store_smeta_const(src);
    if (dm->precision != sm->precision || dm->seed != sm->seed)
        return SK_ERR_TYPE;
    if (dst == src)
        return SK_OK;

    const uint32_t* dpids = mds_hll_pids_const(dst);
    const uint32_t* spids = mds_hll_pids_const(src);
    uint32_t drpp = dm->regs_per_part;
    uint32_t srpp = sm->regs_per_part;
    uint32_t tmp_hist[64];
    memset(tmp_hist, 0, sizeof(tmp_hist));
    uint32_t m = dm->num_regs;

    if (drpp == srpp && dm->num_parts == sm->num_parts) {
        for (uint32_t p = 0u; p < dm->num_parts; p++) {
            void* dp = NULL;
            const void* sp = NULL;
            int rc = sk_part_acquire_rw(dst, dpids[p], &dp);
            if (rc != SK_OK)
                return rc;
            rc = sk_part_acquire_ro(src, spids[p], &sp);
            if (rc != SK_OK) {
                sk_part_release_rw(dst, dpids[p], 0);
                return rc;
            }
            sk_dpart_hdr_t* ddh = (sk_dpart_hdr_t*)dp;
            const sk_dpart_hdr_t* sdh = (const sk_dpart_hdr_t*)sp;
            uint32_t n = drpp;
            if ((uint64_t)p * drpp + n > m)
                n = m - p * drpp;
            uint32_t d_u = (ddh->used_bytes > MDS_SK_DPART_HDR_OFF) ? (ddh->used_bytes - MDS_SK_DPART_HDR_OFF) : 0u;
            uint32_t s_u = (sdh->used_bytes > MDS_SK_DPART_HDR_OFF) ? (sdh->used_bytes - MDS_SK_DPART_HDR_OFF) : 0u;
            if (d_u > n)
                d_u = n;
            if (s_u > n)
                s_u = n;
            uint32_t lim = d_u > s_u ? d_u : s_u;
            uint8_t* dr = (uint8_t*)dp + MDS_SK_DPART_HDR_OFF;
            const uint8_t* sr = (const uint8_t*)sp + MDS_SK_DPART_HDR_OFF;

            uint32_t i = 0u;
            uint32_t simd_lim = s_u < d_u ? s_u : d_u;
#if defined(MDS_SK_NEON)
            for (; i + 16u <= simd_lim; i += 16u) {
                uint8x16_t a = vld1q_u8(dr + i);
                uint8x16_t b = vld1q_u8(sr + i);
                vst1q_u8(dr + i, vmaxq_u8(a, b));
            }
#elif defined(MDS_SK_SSE2)
            for (; i + 16u <= simd_lim; i += 16u) {
                __m128i a = _mm_loadu_si128((const __m128i*)(dr + i));
                __m128i b = _mm_loadu_si128((const __m128i*)(sr + i));
                _mm_storeu_si128((__m128i*)(dr + i), _mm_max_epu8(a, b));
            }
#endif
            for (; i < simd_lim; i++) {
                if (sr[i] > dr[i])
                    dr[i] = sr[i];
            }
            if (s_u > d_u)
                memcpy(dr + d_u, sr + d_u, (size_t)(s_u - d_u));
            for (uint32_t j = 0u; j < lim; j++) {
                uint8_t rv = dr[j];
                if (rv < 64u)
                    tmp_hist[rv]++;
            }
            tmp_hist[0] += (n - lim);
            if (lim > d_u) {
                uint32_t need = MDS_SK_DPART_HDR_OFF + lim;
                if (need > ddh->used_bytes) {
                    ddh->used_bytes = need;
                    sk_part_set_used(dst, dpids[p], need);
                }
            }
            sk_part_release_ro(src, spids[p]);
            sk_part_release_rw(dst, dpids[p], s_u > 0u);
        }
    } else {
        uint64_t d_inv = dm->rpp_inv;
        uint64_t s_inv = sm->rpp_inv;
        uint32_t idx = 0u;
        while (idx < m) {
            uint32_t doff = 0u, soff = 0u;
            uint32_t dpi = mds_sk_div_u32(idx, drpp, d_inv, &doff);
            uint32_t spi = mds_sk_div_u32(idx, srpp, s_inv, &soff);
            uint32_t chunk = m - idx;
            if (drpp - doff < chunk)
                chunk = drpp - doff;
            if (srpp - soff < chunk)
                chunk = srpp - soff;
            void* dp = NULL;
            const void* sp = NULL;
            int rc = sk_part_acquire_rw(dst, dpids[dpi], &dp);
            if (rc != SK_OK)
                return rc;
            rc = sk_part_acquire_ro(src, spids[spi], &sp);
            if (rc != SK_OK) {
                sk_part_release_rw(dst, dpids[dpi], 0);
                return rc;
            }
            sk_dpart_hdr_t* ddh = (sk_dpart_hdr_t*)dp;
            const sk_dpart_hdr_t* sdh = (const sk_dpart_hdr_t*)sp;
            uint32_t d_u = (ddh->used_bytes > MDS_SK_DPART_HDR_OFF) ? (ddh->used_bytes - MDS_SK_DPART_HDR_OFF) : 0u;
            uint32_t s_u = (sdh->used_bytes > MDS_SK_DPART_HDR_OFF) ? (sdh->used_bytes - MDS_SK_DPART_HDR_OFF) : 0u;
            uint8_t* dr_all = (uint8_t*)dp + MDS_SK_DPART_HDR_OFF;
            const uint8_t* sr_all = (const uint8_t*)sp + MDS_SK_DPART_HDR_OFF;
            int ch = 0;
            uint32_t high_d = 0u;
            for (uint32_t j = 0u; j < chunk; j++) {
                uint32_t di = doff + j;
                uint32_t si = soff + j;
                uint8_t dv = (di < d_u) ? dr_all[di] : 0u;
                uint8_t sv = (si < s_u) ? sr_all[si] : 0u;
                if (sv > dv) {
                    dr_all[di] = sv;
                    dv = sv;
                    ch = 1;
                    high_d = di + 1u;
                }
                if (dv < 64u)
                    tmp_hist[dv]++;
            }
            if (high_d > 0u) {
                uint32_t need = MDS_SK_DPART_HDR_OFF + high_d;
                if (need > ddh->used_bytes) {
                    ddh->used_bytes = need;
                    sk_part_set_used(dst, dpids[dpi], need);
                }
            }
            sk_part_release_ro(src, spids[spi]);
            sk_part_release_rw(dst, dpids[dpi], ch);
            idx += chunk;
        }
    }
    uint32_t* hist = mds_hll_hist(dst);
    memcpy(hist, tmp_hist, sizeof(tmp_hist));
    sk_store_mark_routing_dirty(dst, 0u, 64u * sizeof(uint32_t));
    dm->zero_regs = tmp_hist[0];
    dm->cached_card = mds_hll_compute_ertl(dm->precision, tmp_hist);
    dm->card_valid = 1u;
    sk_store_mark_meta_dirty(dst);
    return SK_OK;
}

int mds_hll_clear(sk_store_t* st)
{
    if (!st)
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    mds_hll_smeta_t* sm = (mds_hll_smeta_t*)sk_store_smeta(st);
    const uint32_t* pids = mds_hll_pids_const(st);
    for (uint32_t p = 0u; p < sm->num_parts; p++) {
        void* dp = NULL;
        int rc = sk_part_acquire_rw(st, pids[p], &dp);
        if (rc != SK_OK)
            return rc;
        sk_dpart_hdr_t* dh = (sk_dpart_hdr_t*)dp;
        if (dh->used_bytes > MDS_SK_DPART_HDR_OFF) {
            memset((uint8_t*)dp + MDS_SK_DPART_HDR_OFF, 0, dh->used_bytes - MDS_SK_DPART_HDR_OFF);
            dh->used_bytes = MDS_SK_DPART_HDR_OFF;
            sk_part_release_rw(st, pids[p], 1);
        } else {
            sk_part_release_rw(st, pids[p], 0);
        }
    }
    uint32_t* hist = mds_hll_hist(st);
    memset(hist, 0, 64u * sizeof(uint32_t));
    hist[0] = sm->num_regs;
    sk_store_mark_routing_dirty(st, 0u, 64u * sizeof(uint32_t));
    sm->zero_regs = sm->num_regs;
    sm->cached_card = 0.0;
    sm->card_valid = 1u;
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}

// =========================================================================
// CuckooFilter (packed u64 buckets + intra-partition slab XOR: 1 pin/op!)
// =========================================================================

static inline int mds_ck_swar_has(uint64_t b, uint16_t fp)
{
    uint64_t rep = (uint64_t)fp * 0x0001000100010001ull;
    uint64_t x = b ^ rep;
    uint64_t m = (x - 0x0001000100010001ull) & ~x & 0x8000800080008000ull;
    return m != 0u;
}

static inline int mds_ck_insert_slot(uint64_t* b, uint16_t fp)
{
    uint64_t v = *b;
    for (int s = 0; s < 4; s++) {
        uint32_t sh = (uint32_t)s * 16u;
        if (((v >> sh) & 0xFFFFu) == 0u) {
            *b = v | ((uint64_t)fp << sh);
            return 1;
        }
    }
    return 0;
}

static inline int mds_ck_delete_slot(uint64_t* b, uint16_t fp)
{
    uint64_t v = *b;
    for (int s = 0; s < 4; s++) {
        uint32_t sh = (uint32_t)s * 16u;
        if (((v >> sh) & 0xFFFFu) == (uint64_t)fp) {
            *b = v & ~(0xFFFFull << sh);
            return 1;
        }
    }
    return 0;
}

// Intra-slab XOR involution: i1, i2, and all 500 kicks ALWAYS stay inside 1 SINGLE partition!
static inline uint32_t mds_ck_alt_idx(uint32_t idx, uint16_t fp, uint32_t slab_mask, uint64_t seed)
{
    uint32_t step = (uint32_t)sk_mix64((uint64_t)fp ^ seed) & slab_mask;
    if (step == 0u && slab_mask != 0u)
        step = 1u;
    return idx ^ step;
}

int mds_cuckoo_init(sk_store_t* st, uint64_t capacity, uint64_t seed)
{
    if (!st || capacity == 0u || capacity > (1ull << 26))
        return SK_ERR_INVALID;
    mds_cuckoo_smeta_t* sm = (mds_cuckoo_smeta_t*)sk_store_smeta(st);
    if (sm->magic == MDS_CUCKOO_MAGIC)
        return SK_OK;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;

    uint64_t need_buckets = (capacity * 100ull + 379ull) / 380ull;
    uint32_t nb = 1u;
    while ((uint64_t)nb < need_buckets && nb < (1u << 25))
        nb <<= 1;
    uint32_t slab_b = (nb < 2048u) ? nb : 2048u;
    uint32_t slab_mask = slab_b - 1u;
    uint32_t psize = sk_store_part_size(st);
    uint32_t raw_bpp = (psize > MDS_SK_DPART_HDR_OFF) ? ((psize - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
    uint32_t bpp = raw_bpp & ~slab_mask;
    if (bpp < 2u)
        bpp = raw_bpp;
    if (bpp < 2u)
        return SK_ERR_INVALID;
    uint32_t nparts = (nb + bpp - 1u) / bpp;
    if (nparts == 0u)
        nparts = 1u;

    int rc = mds_sk_alloc_parts(st, nparts, SK_KIND_CUCKOO, 0u);
    if (rc != SK_OK)
        return rc;

    sm = (mds_cuckoo_smeta_t*)sk_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_CUCKOO_MAGIC;
    sm->num_buckets = nb;
    sm->capacity = (uint64_t)nb * 4ull;
    sm->size = 0u;
    sm->seed = seed;
    sm->rng_state = sk_mix64(seed ^ 0x517CC1B727220A95ull);
    sm->buckets_per_part = bpp;
    sm->num_parts = nparts;
    sm->slab_mask = slab_mask;
    sm->bpp_inv = mds_sk_fastdiv_inv(bpp);
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}

int mds_cuckoo_validate_open(sk_store_t* st)
{
    if (!st)
        return SK_ERR_CORRUPT;
    const mds_cuckoo_smeta_t* sm = (const mds_cuckoo_smeta_t*)sk_store_smeta_const(st);
    if (sm->magic != MDS_CUCKOO_MAGIC || sm->num_buckets == 0u || !sk_is_pow2_u32(sm->num_buckets)
        || sm->num_buckets > (1u << 25) || sm->capacity != (uint64_t)sm->num_buckets * 4ull
        || sm->size > sm->capacity)
        return SK_ERR_CORRUPT;
    uint32_t slab_b = (sm->num_buckets < 2048u) ? sm->num_buckets : 2048u;
    uint32_t slab_mask = slab_b - 1u;
    uint32_t psize = sk_store_part_size(st);
    if (psize <= MDS_SK_DPART_HDR_OFF + 16u)
        return SK_ERR_CORRUPT;
    uint32_t raw_bpp = (psize - MDS_SK_DPART_HDR_OFF) >> 3;
    uint32_t exp_bpp = raw_bpp & ~slab_mask;
    if (exp_bpp < 2u)
        exp_bpp = raw_bpp;
    if (exp_bpp < 2u)
        return SK_ERR_CORRUPT;
    uint32_t exp_np = (sm->num_buckets + exp_bpp - 1u) / exp_bpp;
    if (exp_np == 0u)
        exp_np = 1u;
    if (sm->slab_mask != slab_mask || sm->buckets_per_part != exp_bpp || sm->num_parts != exp_np
        || sm->bpp_inv != mds_sk_fastdiv_inv(exp_bpp))
        return SK_ERR_CORRUPT;
    if (sm->has_stash && (sm->stash_idx >= sm->num_buckets || sm->stash_fp == 0u))
        return SK_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)sk_store_routing_ptr_const(st, &rb);
    if (!pids || rb < (size_t)exp_np * sizeof(uint32_t))
        return SK_ERR_CORRUPT;
    return mds_sk_validate_part_list(st, pids, exp_np, SK_KIND_CUCKOO);
}

int mds_cuckoo_add(sk_store_t* st, const uint8_t* key, size_t len, int* out_added)
{
    if (!st || !out_added || (len > 0u && !key))
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    *out_added = 0;

    mds_cuckoo_smeta_t* sm = (mds_cuckoo_smeta_t*)sk_store_smeta(st);
    if (sm->has_stash || sm->size >= sm->capacity)
        return SK_OK;

    uint32_t mask = sm->num_buckets - 1u;
    uint32_t slab_mask = sm->slab_mask;
    uint64_t h = mds_sk_hash(sm->seed, key, len);
    uint16_t fp = (uint16_t)(h & 0xFFFFu);
    if (fp == 0u)
        fp = 1u;
    uint32_t i1 = (uint32_t)((h >> 16) & mask);
    uint32_t i2 = mds_ck_alt_idx(i1, fp, slab_mask, sm->seed);

    uint32_t loc1 = 0u;
    uint32_t pi = mds_sk_div_u32(i1, sm->buckets_per_part, sm->bpp_inv, &loc1);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return SK_ERR_CORRUPT;
    uint32_t part_base = pi * sm->buckets_per_part;
    uint32_t loc2 = i2 - part_base;
    uint32_t pid = ((const uint32_t*)sk_store_routing_ptr_const(st, NULL))[pi];

    // Intra-slab XOR guarantees i1, i2, and EVERY kick stay inside ONE SINGLE RW pin!
    void* pbase = NULL;
    int rc = sk_part_acquire_rw(st, pid, &pbase);
    if (rc != SK_OK)
        return rc;
    sk_dpart_hdr_t* dh = (sk_dpart_hdr_t*)pbase;
    uint64_t* bkts = (uint64_t*)(void*)((uint8_t*)pbase + MDS_SK_DPART_HDR_OFF);

    if (mds_ck_insert_slot(&bkts[loc1], fp)) {
        uint32_t need = MDS_SK_DPART_HDR_OFF + (loc1 + 1u) * 8u;
        if (need > dh->used_bytes) {
            dh->used_bytes = need;
            sk_part_set_used(st, pid, need);
        }
        sk_part_release_rw(st, pid, 1);
        sm->size++;
        sk_store_mark_meta_dirty(st);
        *out_added = 1;
        return SK_OK;
    }
    if (mds_ck_insert_slot(&bkts[loc2], fp)) {
        uint32_t need = MDS_SK_DPART_HDR_OFF + (loc2 + 1u) * 8u;
        if (need > dh->used_bytes) {
            dh->used_bytes = need;
            sk_part_set_used(st, pid, need);
        }
        sk_part_release_rw(st, pid, 1);
        sm->size++;
        sk_store_mark_meta_dirty(st);
        *out_added = 1;
        return SK_OK;
    }

    uint32_t cur_i = (sm->rng_state & 1u) ? i1 : i2;
    uint16_t cur_fp = fp;
    uint32_t max_loc = (loc1 > loc2) ? loc1 : loc2;
    for (int kick = 0; kick < 500; kick++) {
        sm->rng_state = sk_mix64(sm->rng_state + 0x9E3779B97F4A7C15ull);
        uint32_t sh = (uint32_t)(sm->rng_state & 3u) * 16u;
        uint32_t cloc = cur_i - part_base;
        if (cloc > max_loc)
            max_loc = cloc;
        uint16_t evicted = (uint16_t)((bkts[cloc] >> sh) & 0xFFFFu);
        bkts[cloc] = (bkts[cloc] & ~(0xFFFFull << sh)) | ((uint64_t)cur_fp << sh);
        cur_fp = evicted;
        cur_i = mds_ck_alt_idx(cur_i, cur_fp, slab_mask, sm->seed);
        uint32_t nloc = cur_i - part_base;
        if (mds_ck_insert_slot(&bkts[nloc], cur_fp)) {
            if (nloc > max_loc)
                max_loc = nloc;
            uint32_t need = MDS_SK_DPART_HDR_OFF + (max_loc + 1u) * 8u;
            if (need > dh->used_bytes) {
                dh->used_bytes = need;
                sk_part_set_used(st, pid, need);
            }
            sk_part_release_rw(st, pid, 1);
            sm->size++;
            sk_store_mark_meta_dirty(st);
            *out_added = 1;
            return SK_OK;
        }
    }
    uint32_t need = MDS_SK_DPART_HDR_OFF + (max_loc + 1u) * 8u;
    if (need > dh->used_bytes) {
        dh->used_bytes = need;
        sk_part_set_used(st, pid, need);
    }
    sk_part_release_rw(st, pid, 1);
    sm->stash_idx = cur_i;
    sm->stash_fp = cur_fp;
    sm->has_stash = 1u;
    sm->size++;
    sk_store_mark_meta_dirty(st);
    *out_added = 1;
    return SK_OK;
}

int mds_cuckoo_may_contain(sk_store_t* st, const uint8_t* key, size_t len, int* out)
{
    if (!st || !out || (len > 0u && !key))
        return SK_ERR_INVALID;
    const mds_cuckoo_smeta_t* sm = (const mds_cuckoo_smeta_t*)sk_store_smeta_const(st);
    if (sm->size == 0u) {
        *out = 0;
        return SK_OK;
    }
    uint32_t mask = sm->num_buckets - 1u;
    uint32_t slab_mask = sm->slab_mask;
    uint64_t h = mds_sk_hash(sm->seed, key, len);
    uint16_t fp = (uint16_t)(h & 0xFFFFu);
    if (fp == 0u)
        fp = 1u;
    uint32_t i1 = (uint32_t)((h >> 16) & mask);
    uint32_t i2 = mds_ck_alt_idx(i1, fp, slab_mask, sm->seed);

    if (sm->has_stash && sm->stash_fp == fp && (sm->stash_idx == i1 || sm->stash_idx == i2)) {
        *out = 1;
        return SK_OK;
    }

    uint32_t loc1 = 0u;
    uint32_t pi = mds_sk_div_u32(i1, sm->buckets_per_part, sm->bpp_inv, &loc1);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return SK_ERR_CORRUPT;
    uint32_t loc2 = i2 - pi * sm->buckets_per_part;
    uint32_t pid = ((const uint32_t*)sk_store_routing_ptr_const(st, NULL))[pi];

    const void* pbase = NULL;
    int rc = sk_part_acquire_ro(st, pid, &pbase);
    if (rc != SK_OK)
        return rc;
    const sk_dpart_hdr_t* dh = (const sk_dpart_hdr_t*)pbase;
    uint32_t used_b = (dh->used_bytes > MDS_SK_DPART_HDR_OFF) ? ((dh->used_bytes - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
    const uint64_t* bkts = (const uint64_t*)(const void*)((const uint8_t*)pbase + MDS_SK_DPART_HDR_OFF);
    int hit = 0;
    if (loc1 < used_b && mds_ck_swar_has(bkts[loc1], fp))
        hit = 1;
    else if (loc2 < used_b && mds_ck_swar_has(bkts[loc2], fp))
        hit = 1;
    sk_part_release_ro(st, pid);
    *out = hit;
    return SK_OK;
}

int mds_cuckoo_delete(sk_store_t* st, const uint8_t* key, size_t len, int* out_deleted)
{
    if (!st || !out_deleted || (len > 0u && !key))
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    *out_deleted = 0;
    mds_cuckoo_smeta_t* sm = (mds_cuckoo_smeta_t*)sk_store_smeta(st);
    if (sm->size == 0u)
        return SK_OK;

    uint32_t mask = sm->num_buckets - 1u;
    uint32_t slab_mask = sm->slab_mask;
    uint64_t h = mds_sk_hash(sm->seed, key, len);
    uint16_t fp = (uint16_t)(h & 0xFFFFu);
    if (fp == 0u)
        fp = 1u;
    uint32_t i1 = (uint32_t)((h >> 16) & mask);
    uint32_t i2 = mds_ck_alt_idx(i1, fp, slab_mask, sm->seed);

    uint32_t loc1 = 0u;
    uint32_t pi = mds_sk_div_u32(i1, sm->buckets_per_part, sm->bpp_inv, &loc1);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return SK_ERR_CORRUPT;
    uint32_t loc2 = i2 - pi * sm->buckets_per_part;
    const uint32_t* pids = (const uint32_t*)sk_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];

    void* pbase = NULL;
    int rc = sk_part_acquire_rw(st, pid, &pbase);
    if (rc != SK_OK)
        return rc;
    const sk_dpart_hdr_t* dh = (const sk_dpart_hdr_t*)pbase;
    uint32_t used_b = (dh->used_bytes > MDS_SK_DPART_HDR_OFF) ? ((dh->used_bytes - MDS_SK_DPART_HDR_OFF) >> 3) : 0u;
    uint64_t* bkts = (uint64_t*)(void*)((uint8_t*)pbase + MDS_SK_DPART_HDR_OFF);
    int del = 0;
    if (loc1 < used_b && mds_ck_delete_slot(&bkts[loc1], fp))
        del = 1;
    else if (loc2 < used_b && mds_ck_delete_slot(&bkts[loc2], fp))
        del = 1;
    sk_part_release_rw(st, pid, del);

    if (del) {
        sm->size--;
        if (sm->has_stash) {
            uint32_t si1 = sm->stash_idx;
            uint32_t si2 = mds_ck_alt_idx(si1, sm->stash_fp, slab_mask, sm->seed);
            uint32_t sloc1 = 0u;
            uint32_t spi = mds_sk_div_u32(si1, sm->buckets_per_part, sm->bpp_inv, &sloc1);
            if (spi < sm->num_parts) {
                uint32_t sloc2 = si2 - spi * sm->buckets_per_part;
                void* spb = NULL;
                if (sk_part_acquire_rw(st, pids[spi], &spb) == SK_OK) {
                    sk_dpart_hdr_t* sdh = (sk_dpart_hdr_t*)spb;
                    uint64_t* sb = (uint64_t*)(void*)((uint8_t*)spb + MDS_SK_DPART_HDR_OFF);
                    int re = 0;
                    uint32_t wloc = 0u;
                    if (mds_ck_insert_slot(&sb[sloc1], sm->stash_fp)) {
                        re = 1;
                        wloc = sloc1;
                    } else if (mds_ck_insert_slot(&sb[sloc2], sm->stash_fp)) {
                        re = 1;
                        wloc = sloc2;
                    }
                    if (re) {
                        uint32_t need = MDS_SK_DPART_HDR_OFF + (wloc + 1u) * 8u;
                        if (need > sdh->used_bytes) {
                            sdh->used_bytes = need;
                            sk_part_set_used(st, pids[spi], need);
                        }
                        sm->has_stash = 0u;
                    }
                    sk_part_release_rw(st, pids[spi], re);
                }
            }
        }
        sk_store_mark_meta_dirty(st);
        *out_deleted = 1;
        return SK_OK;
    }

    if (sm->has_stash && sm->stash_fp == fp && (sm->stash_idx == i1 || sm->stash_idx == i2)) {
        sm->has_stash = 0u;
        sm->size--;
        sk_store_mark_meta_dirty(st);
        *out_deleted = 1;
    }
    return SK_OK;
}

int mds_cuckoo_clear(sk_store_t* st)
{
    if (!st)
        return SK_ERR_INVALID;
    if (sk_store_is_readonly(st))
        return SK_ERR_RDONLY;
    mds_cuckoo_smeta_t* sm = (mds_cuckoo_smeta_t*)sk_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)sk_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0u; p < sm->num_parts; p++) {
        void* dp = NULL;
        int rc = sk_part_acquire_rw(st, pids[p], &dp);
        if (rc != SK_OK)
            return rc;
        sk_dpart_hdr_t* dh = (sk_dpart_hdr_t*)dp;
        if (dh->used_bytes > MDS_SK_DPART_HDR_OFF) {
            memset((uint8_t*)dp + MDS_SK_DPART_HDR_OFF, 0, dh->used_bytes - MDS_SK_DPART_HDR_OFF);
            dh->used_bytes = MDS_SK_DPART_HDR_OFF;
            sk_part_release_rw(st, pids[p], 1);
        } else {
            sk_part_release_rw(st, pids[p], 0);
        }
    }
    sm->size = 0u;
    sm->has_stash = 0u;
    sk_store_mark_meta_dirty(st);
    return SK_OK;
}
