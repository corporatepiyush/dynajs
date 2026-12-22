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

static inline uint64_t mds_sk_hash(uint64_t seed, const uint8_t* data, size_t len)
{
    uint64_t h = seed ^ ((uint64_t)len * 0x9E3779B97F4A7C15ull);
    size_t i = 0;
    while (i + 8 <= len) {
        uint64_t w;
        memcpy(&w, data + i, 8);
        h = mds_mix64(h ^ w);
        i += 8;
    }
    if (i < len) {
        const uint8_t* t = data + i;
        size_t rem = len - i;
        uint64_t tail = 0;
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
        h = mds_mix64(h ^ tail ^ ((uint64_t)rem << 56));
    }
    return mds_mix64(h);
}

static inline uint64_t mds_fastrange64(uint64_t h, uint64_t n)
{
    return (uint64_t)(((__uint128_t)h * (__uint128_t)n) >> 64);
}

uint64_t mds_sketch_random_seed(void)
{
    uint64_t s = 0;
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
    s = mds_mix64((uint64_t)(uintptr_t)&s ^ 0x9E3779B97F4A7C15ull);
#endif
    return s;
}

static int mds_alloc_part_array(mds_store_t* st, uint32_t num_parts)
{
    int rc = mds_store_routing_resize(st, (size_t)num_parts * sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    uint32_t* pids = (uint32_t*)mds_store_routing_ptr(st, NULL);
    for (uint32_t i = 0; i < num_parts; i++)
        pids[i] = MDS_INVALID_ID;
    for (uint32_t i = 0; i < num_parts; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        pids = (uint32_t*)mds_store_routing_ptr(st, NULL);
        pids[i] = pid;
    }
    return MDS_OK;
}

// --- BloomFilter (64-byte cache-line Split-Block Bloom) ---

int mds_bloom_init(mds_store_t* st, uint64_t bits, uint32_t hashes, uint64_t seed)
{
    if (!st || bits == 0 || bits > (1ull << 30) || hashes == 0 || hashes > 32u)
        return MDS_ERR_INVALID;
    mds_bloom_smeta_t* sm = (mds_bloom_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_BLOOM_MAGIC)
        return MDS_OK;

    uint64_t num_blocks = (bits + 511ull) / 512ull;
    if (num_blocks == 0u)
        num_blocks = 1u;
    uint32_t psize = mds_store_part_size(st);
    uint32_t bpp = psize / 64u;
    uint32_t nparts = (uint32_t)((num_blocks + bpp - 1u) / bpp);

    int rc = mds_alloc_part_array(st, nparts);
    if (rc != MDS_OK)
        return rc;

    sm = (mds_bloom_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_BLOOM_MAGIC;
    sm->hashes = hashes;
    sm->bits = bits;
    sm->num_blocks = num_blocks;
    sm->seed = seed;
    sm->set_bits = 0u;
    sm->blocks_per_part = bpp;
    sm->num_parts = nparts;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static inline void mds_bloom_block_masks(uint64_t h2, uint32_t hashes, uint64_t masks[8])
{
    memset(masks, 0, 8u * sizeof(uint64_t));
    uint64_t x = h2;
    for (uint32_t i = 0; i < hashes; i++) {
        x = mds_mix64(x + 0x9E3779B97F4A7C15ull);
        uint32_t bit = (uint32_t)(x & 511u);
        masks[bit >> 6] |= (1ull << (bit & 63u));
    }
}

int mds_bloom_add(mds_store_t* st, const uint8_t* key, size_t len)
{
    if (!st || (len > 0 && !key))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_bloom_smeta_t* sm = (mds_bloom_smeta_t*)mds_store_smeta(st);
    uint32_t bsh = mds_store_part_shift(st) - 6u;
    uint64_t h1 = mds_sk_hash(sm->seed, key, len);
    uint64_t h2 = mds_mix64(h1 ^ 0xA0761D6478BD642Full);
    uint64_t blk = mds_fastrange64(h1, sm->num_blocks);
    uint32_t pi = (uint32_t)(blk >> bsh);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t boff = (uint32_t)(blk & ((1ull << bsh) - 1ull));
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];

    uint64_t masks[8];
    mds_bloom_block_masks(h2, sm->hashes, masks);

    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint64_t* w = (uint64_t*)(void*)((uint8_t*)pbase + (size_t)boff * 64u);
    uint64_t added = 0;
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
        sm->set_bits += added;
        mds_store_mark_meta_dirty(st);
    }
    mds_part_release_rw(st, pid, added > 0u ? 1 : 0);
    return MDS_OK;
}

int mds_bloom_may_contain(mds_store_t* st, const uint8_t* key, size_t len, int* out)
{
    if (!st || !out || (len > 0 && !key))
        return MDS_ERR_INVALID;
    const mds_bloom_smeta_t* sm = (const mds_bloom_smeta_t*)mds_store_smeta_const(st);
    if (sm->set_bits == 0u) {
        *out = 0;
        return MDS_OK;
    }
    uint32_t bsh = mds_store_part_shift(st) - 6u;
    uint64_t h1 = mds_sk_hash(sm->seed, key, len);
    uint64_t h2 = mds_mix64(h1 ^ 0xA0761D6478BD642Full);
    uint64_t blk = mds_fastrange64(h1, sm->num_blocks);
    uint32_t pi = (uint32_t)(blk >> bsh);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t boff = (uint32_t)(blk & ((1ull << bsh) - 1ull));
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];

    uint64_t masks[8];
    mds_bloom_block_masks(h2, sm->hashes, masks);

    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    const uint64_t* w = (const uint64_t*)(const void*)((const uint8_t*)pbase + (size_t)boff * 64u);
    uint64_t miss = 0;
    for (int i = 0; i < 8; i++)
        miss |= (masks[i] & ~w[i]);
    mds_part_release_ro(st, pid);
    *out = (miss == 0u) ? 1 : 0;
    return MDS_OK;
}

int mds_bloom_merge(mds_store_t* dst, mds_store_t* src)
{
    if (!dst || !src)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(dst))
        return MDS_ERR_RDONLY;
    mds_bloom_smeta_t* dm = (mds_bloom_smeta_t*)mds_store_smeta(dst);
    const mds_bloom_smeta_t* sm = (const mds_bloom_smeta_t*)mds_store_smeta_const(src);
    if (dm->bits != sm->bits || dm->hashes != sm->hashes || dm->seed != sm->seed)
        return MDS_ERR_TYPE;
    if (dst == src)
        return MDS_OK;

    const uint32_t* dpids = (const uint32_t*)mds_store_routing_ptr_const(dst, NULL);
    const uint32_t* spids = (const uint32_t*)mds_store_routing_ptr_const(src, NULL);
    uint32_t dpsize = mds_store_part_size(dst);
    uint32_t spsize = mds_store_part_size(src);
    uint64_t total_words = dm->num_blocks * 8ull;
    uint64_t new_pop = 0;

    if (dpsize == spsize && dm->num_parts == sm->num_parts) {
        size_t wpp = dpsize / 8u;
        for (uint32_t p = 0; p < dm->num_parts; p++) {
            void* dp = NULL;
            const void* sp = NULL;
            int rc = mds_part_acquire_rw(dst, dpids[p], &dp);
            if (rc != MDS_OK)
                return rc;
            rc = mds_part_acquire_ro(src, spids[p], &sp);
            if (rc != MDS_OK) {
                mds_part_release_rw(dst, dpids[p], 0);
                return rc;
            }
            uint64_t* restrict dw = (uint64_t*)dp;
            const uint64_t* restrict sw = (const uint64_t*)sp;
            size_t n = wpp;
            if ((uint64_t)p * wpp + n > total_words)
                n = (size_t)(total_words - (uint64_t)p * wpp);
            uint64_t diff = 0u;
            for (size_t i = 0; i < n; i++) {
                uint64_t oldv = dw[i];
                uint64_t merged = oldv | sw[i];
                diff |= (merged ^ oldv);
                dw[i] = merged;
                new_pop += (uint64_t)__builtin_popcountll(merged);
            }
            int changed = diff != 0u;
            mds_part_release_ro(src, spids[p]);
            mds_part_release_rw(dst, dpids[p], changed);
        }
    } else {
        uint32_t dsh = mds_store_part_shift(dst) - 3u;
        uint32_t ssh = mds_store_part_shift(src) - 3u;
        uint64_t dwpp = 1ull << dsh;
        uint64_t swpp = 1ull << ssh;
        uint64_t wi = 0u;
        while (wi < total_words) {
            uint32_t dpi = (uint32_t)(wi >> dsh);
            uint32_t spi = (uint32_t)(wi >> ssh);
            uint64_t doff = wi & (dwpp - 1ull);
            uint64_t soff = wi & (swpp - 1ull);
            uint64_t chunk = total_words - wi;
            if (dwpp - doff < chunk)
                chunk = dwpp - doff;
            if (swpp - soff < chunk)
                chunk = swpp - soff;
            void* dp = NULL;
            const void* sp = NULL;
            int rc = mds_part_acquire_rw(dst, dpids[dpi], &dp);
            if (rc != MDS_OK)
                return rc;
            rc = mds_part_acquire_ro(src, spids[spi], &sp);
            if (rc != MDS_OK) {
                mds_part_release_rw(dst, dpids[dpi], 0);
                return rc;
            }
            uint64_t* restrict dw = ((uint64_t*)dp) + doff;
            const uint64_t* restrict sw = ((const uint64_t*)sp) + soff;
            uint64_t diff = 0u;
            for (size_t i = 0; i < (size_t)chunk; i++) {
                uint64_t oldv = dw[i];
                uint64_t merged = oldv | sw[i];
                diff |= (merged ^ oldv);
                dw[i] = merged;
                new_pop += (uint64_t)__builtin_popcountll(merged);
            }
            mds_part_release_ro(src, spids[spi]);
            mds_part_release_rw(dst, dpids[dpi], diff != 0u);
            wi += chunk;
        }
    }
    dm->set_bits = new_pop;
    mds_store_mark_meta_dirty(dst);
    return MDS_OK;
}

int mds_bloom_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_bloom_smeta_t* sm = (mds_bloom_smeta_t*)mds_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        void* dp = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &dp);
        if (rc != MDS_OK)
            return rc;
        memset(dp, 0, psize);
        mds_part_release_rw(st, pids[p], 1);
    }
    sm->set_bits = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

// --- CountMinSketch ---

int mds_cms_init(mds_store_t* st, uint32_t width, uint32_t depth, uint64_t seed)
{
    if (!st || width == 0 || depth == 0 || depth > 64u || (uint64_t)width * depth > (1ull << 24))
        return MDS_ERR_INVALID;
    mds_cms_smeta_t* sm = (mds_cms_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_CMS_MAGIC)
        return MDS_OK;

    uint32_t stride = (width + 7u) & ~7u;
    uint64_t total_c = (uint64_t)stride * depth;
    uint32_t psize = mds_store_part_size(st);
    uint32_t cpp = psize / 8u;
    uint32_t nparts = (uint32_t)((total_c + cpp - 1u) / cpp);
    if (nparts == 0u)
        nparts = 1u;

    int rc = mds_alloc_part_array(st, nparts);
    if (rc != MDS_OK)
        return rc;

    sm = (mds_cms_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_CMS_MAGIC;
    sm->width = width;
    sm->row_stride = stride;
    sm->depth = depth;
    sm->seed = seed;
    sm->total_count = 0u;
    sm->counters_per_part = cpp;
    sm->num_parts = nparts;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_cms_add(mds_store_t* st, const uint8_t* key, size_t len, uint64_t delta)
{
    if (!st || (len > 0 && !key))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (delta == 0u)
        return MDS_OK;
    mds_cms_smeta_t* sm = (mds_cms_smeta_t*)mds_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint64_t h1 = mds_sk_hash(sm->seed, key, len);
    uint64_t h2 = mds_mix64(h1 ^ 0xD6E8FEB86659FD93ull) | 1ull;
    uint32_t depth = sm->depth;
    uint32_t width = sm->width;
    uint32_t stride = sm->row_stride;

    if (__builtin_expect(sm->num_parts == 1u, 1)) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        uint64_t* arr = (uint64_t*)pbase;
        int ch = 0;
        for (uint32_t r = 0; r < depth; r++) {
            uint64_t col = mds_fastrange64(mds_mix64(h1 + (uint64_t)r * h2), width);
            uint64_t idx = (uint64_t)r * stride + col;
            uint64_t cur = arr[idx];
            uint64_t nv = (cur > UINT64_MAX - delta) ? UINT64_MAX : (cur + delta);
            if (nv != cur) {
                arr[idx] = nv;
                ch = 1;
            }
        }
        mds_part_release_rw(st, pid0, ch);
        sm->total_count = (sm->total_count > UINT64_MAX - delta) ? UINT64_MAX : (sm->total_count + delta);
        mds_store_mark_meta_dirty(st);
        return MDS_OK;
    }

    uint32_t csh = mds_store_part_shift(st) - 3u;
    uint64_t cmask = (1ull << csh) - 1ull;
    uint32_t cur_pid = MDS_INVALID_ID;
    uint64_t* cur_base = NULL;
    int cur_ch = 0;
    for (uint32_t r = 0; r < depth; r++) {
        uint64_t col = mds_fastrange64(mds_mix64(h1 + (uint64_t)r * h2), width);
        uint64_t idx = (uint64_t)r * stride + col;
        uint32_t pi = (uint32_t)(idx >> csh);
        if (__builtin_expect(pi >= sm->num_parts, 0)) {
            if (cur_pid != MDS_INVALID_ID)
                mds_part_release_rw(st, cur_pid, cur_ch);
            return MDS_ERR_CORRUPT;
        }
        uint32_t pid = pids[pi];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != MDS_INVALID_ID)
                mds_part_release_rw(st, cur_pid, cur_ch);
            void* pbase = NULL;
            int rc = mds_part_acquire_rw(st, pid, &pbase);
            if (rc != MDS_OK)
                return rc;
            cur_pid = pid;
            cur_base = (uint64_t*)pbase;
            cur_ch = 0;
        }
        uint64_t* c = &cur_base[idx & cmask];
        uint64_t nv = (*c > UINT64_MAX - delta) ? UINT64_MAX : (*c + delta);
        if (nv != *c) {
            *c = nv;
            cur_ch = 1;
        }
    }
    if (cur_pid != MDS_INVALID_ID)
        mds_part_release_rw(st, cur_pid, cur_ch);
    sm->total_count = (sm->total_count > UINT64_MAX - delta) ? UINT64_MAX : (sm->total_count + delta);
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_cms_count(mds_store_t* st, const uint8_t* key, size_t len, uint64_t* out)
{
    if (!st || !out || (len > 0 && !key))
        return MDS_ERR_INVALID;
    const mds_cms_smeta_t* sm = (const mds_cms_smeta_t*)mds_store_smeta_const(st);
    if (sm->total_count == 0u) {
        *out = 0u;
        return MDS_OK;
    }
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint64_t h1 = mds_sk_hash(sm->seed, key, len);
    uint64_t h2 = mds_mix64(h1 ^ 0xD6E8FEB86659FD93ull) | 1ull;
    uint32_t depth = sm->depth;
    uint32_t width = sm->width;
    uint32_t stride = sm->row_stride;
    uint64_t mn = UINT64_MAX;

    if (__builtin_expect(sm->num_parts == 1u, 1)) {
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pids[0], &pbase);
        if (rc != MDS_OK)
            return rc;
        const uint64_t* arr = (const uint64_t*)pbase;
        for (uint32_t r = 0; r < depth; r++) {
            uint64_t col = mds_fastrange64(mds_mix64(h1 + (uint64_t)r * h2), width);
            uint64_t v = arr[(uint64_t)r * stride + col];
            if (v < mn)
                mn = v;
        }
        mds_part_release_ro(st, pids[0]);
        *out = mn;
        return MDS_OK;
    }

    uint32_t csh = mds_store_part_shift(st) - 3u;
    uint64_t cmask = (1ull << csh) - 1ull;
    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);
    for (uint32_t r = 0; r < depth; r++) {
        uint64_t col = mds_fastrange64(mds_mix64(h1 + (uint64_t)r * h2), width);
        uint64_t idx = (uint64_t)r * stride + col;
        uint32_t pi = (uint32_t)(idx >> csh);
        if (__builtin_expect(pi >= sm->num_parts, 0)) {
            mds_part_rc_done(&prc);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&prc, pids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&prc);
            return rc;
        }
        uint64_t v = ((const uint64_t*)prc.base)[idx & cmask];
        if (v < mn)
            mn = v;
    }
    mds_part_rc_done(&prc);
    *out = mn;
    return MDS_OK;
}

int mds_cms_merge(mds_store_t* dst, mds_store_t* src)
{
    if (!dst || !src)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(dst))
        return MDS_ERR_RDONLY;
    mds_cms_smeta_t* dm = (mds_cms_smeta_t*)mds_store_smeta(dst);
    const mds_cms_smeta_t* sm = (const mds_cms_smeta_t*)mds_store_smeta_const(src);
    if (dm->width != sm->width || dm->depth != sm->depth || dm->seed != sm->seed)
        return MDS_ERR_TYPE;

    const uint32_t* dpids = (const uint32_t*)mds_store_routing_ptr_const(dst, NULL);
    uint64_t total_c = (uint64_t)dm->row_stride * dm->depth;
    if (dst == src) {
        uint32_t cpp = dm->counters_per_part;
        for (uint32_t p = 0; p < dm->num_parts; p++) {
            void* dp = NULL;
            int rc = mds_part_acquire_rw(dst, dpids[p], &dp);
            if (rc != MDS_OK)
                return rc;
            uint64_t* dc = (uint64_t*)dp;
            size_t n = cpp;
            if ((uint64_t)p * cpp + n > total_c)
                n = (size_t)(total_c - (uint64_t)p * cpp);
            int ch = 0;
            for (size_t i = 0; i < n; i++) {
                if (dc[i] == 0u)
                    continue;
                uint64_t nv = (dc[i] > UINT64_MAX - dc[i]) ? UINT64_MAX : (dc[i] + dc[i]);
                if (nv != dc[i]) {
                    dc[i] = nv;
                    ch = 1;
                }
            }
            mds_part_release_rw(dst, dpids[p], ch);
        }
        dm->total_count = (dm->total_count > UINT64_MAX - dm->total_count)
            ? UINT64_MAX : (dm->total_count + dm->total_count);
        mds_store_mark_meta_dirty(dst);
        return MDS_OK;
    }

    const uint32_t* spids = (const uint32_t*)mds_store_routing_ptr_const(src, NULL);
    if (dm->counters_per_part == sm->counters_per_part && dm->num_parts == sm->num_parts) {
        uint32_t cpp = dm->counters_per_part;
        for (uint32_t p = 0; p < dm->num_parts; p++) {
            void* dp = NULL;
            const void* sp = NULL;
            int rc = mds_part_acquire_rw(dst, dpids[p], &dp);
            if (rc != MDS_OK)
                return rc;
            rc = mds_part_acquire_ro(src, spids[p], &sp);
            if (rc != MDS_OK) {
                mds_part_release_rw(dst, dpids[p], 0);
                return rc;
            }
            uint64_t* dc = (uint64_t*)dp;
            const uint64_t* sc = (const uint64_t*)sp;
            size_t n = cpp;
            if ((uint64_t)p * cpp + n > total_c)
                n = (size_t)(total_c - (uint64_t)p * cpp);
            int ch = 0;
            for (size_t i = 0; i < n; i++) {
                if (sc[i] == 0u)
                    continue;
                uint64_t nv = (dc[i] > UINT64_MAX - sc[i]) ? UINT64_MAX : (dc[i] + sc[i]);
                if (nv != dc[i]) {
                    dc[i] = nv;
                    ch = 1;
                }
            }
            mds_part_release_ro(src, spids[p]);
            mds_part_release_rw(dst, dpids[p], ch);
        }
    } else {
        uint32_t dsh = mds_store_part_shift(dst) - 3u;
        uint32_t ssh = mds_store_part_shift(src) - 3u;
        uint64_t dcpp = 1ull << dsh;
        uint64_t scpp = 1ull << ssh;
        uint64_t idx = 0u;
        while (idx < total_c) {
            uint32_t dpi = (uint32_t)(idx >> dsh);
            uint32_t spi = (uint32_t)(idx >> ssh);
            uint64_t doff = idx & (dcpp - 1ull);
            uint64_t soff = idx & (scpp - 1ull);
            uint64_t chunk = total_c - idx;
            if (dcpp - doff < chunk)
                chunk = dcpp - doff;
            if (scpp - soff < chunk)
                chunk = scpp - soff;
            void* dp = NULL;
            const void* sp = NULL;
            int rc = mds_part_acquire_rw(dst, dpids[dpi], &dp);
            if (rc != MDS_OK)
                return rc;
            rc = mds_part_acquire_ro(src, spids[spi], &sp);
            if (rc != MDS_OK) {
                mds_part_release_rw(dst, dpids[dpi], 0);
                return rc;
            }
            uint64_t* dc = ((uint64_t*)dp) + doff;
            const uint64_t* sc = ((const uint64_t*)sp) + soff;
            int ch = 0;
            for (size_t i = 0; i < (size_t)chunk; i++) {
                if (sc[i] == 0u)
                    continue;
                uint64_t nv = (dc[i] > UINT64_MAX - sc[i]) ? UINT64_MAX : (dc[i] + sc[i]);
                if (nv != dc[i]) {
                    dc[i] = nv;
                    ch = 1;
                }
            }
            mds_part_release_ro(src, spids[spi]);
            mds_part_release_rw(dst, dpids[dpi], ch);
            idx += chunk;
        }
    }
    dm->total_count = (dm->total_count > UINT64_MAX - sm->total_count)
        ? UINT64_MAX
        : (dm->total_count + sm->total_count);
    mds_store_mark_meta_dirty(dst);
    return MDS_OK;
}

int mds_cms_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_cms_smeta_t* sm = (mds_cms_smeta_t*)mds_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        void* dp = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &dp);
        if (rc != MDS_OK)
            return rc;
        memset(dp, 0, psize);
        mds_part_release_rw(st, pids[p], 1);
    }
    sm->total_count = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

// --- HyperLogLog (Ertl improved estimator with persisted histogram in meta.mds routing) ---

static double mds_hll_sigma(double x)
{
    if (!(x >= 0.0 && x < 1.0))
        return (double)INFINITY;
    double y = 1.0;
    double z = x;
    double z_prev;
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
    double y = 1.0;
    double z = 1.0 - x;
    double z_prev;
    do {
        x = sqrt(x);
        z_prev = z;
        y *= 0.5;
        z -= (1.0 - x) * (1.0 - x) * y;
    } while (z != z_prev);
    return z / 3.0;
}

// Routing layout for HLL: uint32_t hist[64] (256B) followed by uint32_t pids[num_parts]
static uint32_t* mds_hll_hist(mds_store_t* st)
{
    return (uint32_t*)mds_store_routing_ptr(st, NULL);
}

static const uint32_t* mds_hll_hist_const(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static uint32_t* mds_hll_pids(mds_store_t* st)
{
    return ((uint32_t*)mds_store_routing_ptr(st, NULL)) + 64u;
}

static const uint32_t* mds_hll_pids_const(const mds_store_t* st)
{
    return ((const uint32_t*)mds_store_routing_ptr_const(st, NULL)) + 64u;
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

int mds_hll_init(mds_store_t* st, uint32_t precision, uint64_t seed)
{
    if (!st || precision < 4u || precision > 18u)
        return MDS_ERR_INVALID;
    mds_hll_smeta_t* sm = (mds_hll_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_HLL_MAGIC)
        return MDS_OK;

    uint32_t m = 1u << precision;
    uint32_t psize = mds_store_part_size(st);
    uint32_t nparts = (m + psize - 1u) / psize;
    if (nparts == 0u)
        nparts = 1u;

    int rc = mds_store_routing_resize(st, (64u + nparts) * sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    uint32_t* hist = mds_hll_hist(st);
    memset(hist, 0, (64u + nparts) * sizeof(uint32_t));
    hist[0] = m;

    for (uint32_t i = 0; i < nparts; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        mds_hll_pids(st)[i] = pid;
    }

    sm = (mds_hll_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_HLL_MAGIC;
    sm->precision = precision;
    sm->num_regs = m;
    sm->zero_regs = m;
    sm->seed = seed;
    sm->cached_card = 0.0;
    sm->card_valid = 1u;
    sm->num_parts = nparts;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_hll_add(mds_store_t* st, const uint8_t* key, size_t len)
{
    if (!st || (len > 0 && !key))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_hll_smeta_t* sm = (mds_hll_smeta_t*)mds_store_smeta(st);
    uint32_t p = sm->precision;
    if (__builtin_expect(p < 4u || p > 18u, 0))
        return MDS_ERR_CORRUPT;
    uint64_t h = mds_sk_hash(sm->seed, key, len);
    uint32_t idx = (uint32_t)(h >> (64u - p));
    uint64_t rem = h << p;
    uint8_t rho = (rem == 0u) ? (uint8_t)(64u - p + 1u) : (uint8_t)(__builtin_clzll(rem) + 1);

    uint32_t psh = mds_store_part_shift(st);
    uint32_t pi = idx >> psh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_hll_pids_const(st)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint8_t* reg = &((uint8_t*)pbase)[idx & ((1u << psh) - 1u)];
    uint8_t prev = *reg;
    // Store-elision: skip writing and dirtying disk page on 99%+ of non-improving updates
    if (rho > prev) {
        *reg = rho;
        uint32_t* hist = mds_hll_hist(st);
        if (prev < 64u && hist[prev] > 0u)
            hist[prev]--;
        if (rho < 64u)
            hist[rho]++;
        if (prev == 0u && sm->zero_regs > 0u)
            sm->zero_regs--;
        sm->card_valid = 0u;
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, pid, 1);
    } else {
        mds_part_release_rw(st, pid, 0);
    }
    return MDS_OK;
}

double mds_hll_count(mds_store_t* st)
{
    if (!st)
        return 0.0;
    const mds_hll_smeta_t* smc = (const mds_hll_smeta_t*)mds_store_smeta_const(st);
    if (smc->card_valid)
        return smc->cached_card;
    return mds_hll_compute_ertl(smc->precision, mds_hll_hist_const(st));
}

int mds_hll_merge(mds_store_t* dst, mds_store_t* src)
{
    if (!dst || !src)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(dst))
        return MDS_ERR_RDONLY;
    mds_hll_smeta_t* dm = (mds_hll_smeta_t*)mds_store_smeta(dst);
    const mds_hll_smeta_t* sm = (const mds_hll_smeta_t*)mds_store_smeta_const(src);
    if (dm->precision != sm->precision || dm->seed != sm->seed)
        return MDS_ERR_TYPE;
    if (dst == src)
        return MDS_OK;

    const uint32_t* dpids = mds_hll_pids_const(dst);
    const uint32_t* spids = mds_hll_pids_const(src);
    uint32_t dpsize = mds_store_part_size(dst);
    uint32_t spsize = mds_store_part_size(src);
    uint32_t* hist = mds_hll_hist(dst);
    memset(hist, 0, 64u * sizeof(uint32_t));
    uint32_t m = dm->num_regs;

    if (dpsize == spsize && dm->num_parts == sm->num_parts) {
        for (uint32_t p = 0; p < dm->num_parts; p++) {
            void* dp = NULL;
            const void* sp = NULL;
            int rc = mds_part_acquire_rw(dst, dpids[p], &dp);
            if (rc != MDS_OK)
                return rc;
            rc = mds_part_acquire_ro(src, spids[p], &sp);
            if (rc != MDS_OK) {
                mds_part_release_rw(dst, dpids[p], 0);
                return rc;
            }
            uint8_t* dr = (uint8_t*)dp;
            const uint8_t* sr = (const uint8_t*)sp;
            uint32_t n = dpsize;
            if ((uint64_t)p * dpsize + n > m)
                n = m - p * dpsize;
            uint32_t i = 0;
#if defined(MDS_SK_NEON)
            for (; i + 16u <= n; i += 16u) {
                uint8x16_t a = vld1q_u8(dr + i);
                uint8x16_t b = vld1q_u8(sr + i);
                vst1q_u8(dr + i, vmaxq_u8(a, b));
            }
#elif defined(MDS_SK_SSE2)
            for (; i + 16u <= n; i += 16u) {
                __m128i a = _mm_loadu_si128((const __m128i*)(dr + i));
                __m128i b = _mm_loadu_si128((const __m128i*)(sr + i));
                _mm_storeu_si128((__m128i*)(dr + i), _mm_max_epu8(a, b));
            }
#endif
            for (; i < n; i++) {
                if (sr[i] > dr[i])
                    dr[i] = sr[i];
            }
            for (uint32_t j = 0; j < n; j++) {
                uint8_t rv = dr[j];
                if (rv < 64u)
                    hist[rv]++;
            }
            mds_part_release_ro(src, spids[p]);
            mds_part_release_rw(dst, dpids[p], 1);
        }
    } else {
        uint32_t dsh = mds_store_part_shift(dst);
        uint32_t ssh = mds_store_part_shift(src);
        uint32_t idx = 0u;
        while (idx < m) {
            uint32_t dpi = idx >> dsh;
            uint32_t spi = idx >> ssh;
            uint32_t doff = idx & (dpsize - 1u);
            uint32_t soff = idx & (spsize - 1u);
            uint32_t chunk = m - idx;
            if (dpsize - doff < chunk)
                chunk = dpsize - doff;
            if (spsize - soff < chunk)
                chunk = spsize - soff;
            void* dp = NULL;
            const void* sp = NULL;
            int rc = mds_part_acquire_rw(dst, dpids[dpi], &dp);
            if (rc != MDS_OK)
                return rc;
            rc = mds_part_acquire_ro(src, spids[spi], &sp);
            if (rc != MDS_OK) {
                mds_part_release_rw(dst, dpids[dpi], 0);
                return rc;
            }
            uint8_t* dr = ((uint8_t*)dp) + doff;
            const uint8_t* sr = ((const uint8_t*)sp) + soff;
            int ch = 0;
            for (uint32_t j = 0; j < chunk; j++) {
                if (sr[j] > dr[j]) {
                    dr[j] = sr[j];
                    ch = 1;
                }
                if (dr[j] < 64u)
                    hist[dr[j]]++;
            }
            mds_part_release_ro(src, spids[spi]);
            mds_part_release_rw(dst, dpids[dpi], ch);
            idx += chunk;
        }
    }
    dm->zero_regs = hist[0];
    dm->cached_card = mds_hll_compute_ertl(dm->precision, hist);
    dm->card_valid = 1u;
    mds_store_mark_meta_dirty(dst);
    return MDS_OK;
}

int mds_hll_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_hll_smeta_t* sm = (mds_hll_smeta_t*)mds_store_smeta(st);
    const uint32_t* pids = mds_hll_pids_const(st);
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        void* dp = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &dp);
        if (rc != MDS_OK)
            return rc;
        memset(dp, 0, psize);
        mds_part_release_rw(st, pids[p], 1);
    }
    uint32_t* hist = mds_hll_hist(st);
    memset(hist, 0, 64u * sizeof(uint32_t));
    hist[0] = sm->num_regs;
    sm->zero_regs = sm->num_regs;
    sm->cached_card = 0.0;
    sm->card_valid = 1u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

// --- CuckooFilter (packed u64 buckets = 4 x u16 + branchless SWAR 4-slot match) ---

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

static inline uint32_t mds_ck_alt_idx(uint32_t idx, uint16_t fp, uint32_t mask, uint64_t seed)
{
    uint64_t fh = mds_mix64((uint64_t)fp ^ seed);
    return (idx ^ (uint32_t)fh) & mask;
}

static int mds_ck_read_bucket(mds_store_t* st, uint32_t bidx, uint64_t* out)
{
    const mds_cuckoo_smeta_t* sm = (const mds_cuckoo_smeta_t*)mds_store_smeta_const(st);
    uint32_t bsh = mds_store_part_shift(st) - 3u;
    uint32_t pi = bidx >> bsh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const uint64_t*)pbase)[bidx & ((1u << bsh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_ck_try_insert_bucket(mds_store_t* st, uint32_t bidx, uint16_t fp, int* inserted)
{
    const mds_cuckoo_smeta_t* sm = (const mds_cuckoo_smeta_t*)mds_store_smeta_const(st);
    uint32_t bsh = mds_store_part_shift(st) - 3u;
    uint32_t pi = bidx >> bsh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint64_t* b = &((uint64_t*)pbase)[bidx & ((1u << bsh) - 1u)];
    *inserted = mds_ck_insert_slot(b, fp);
    mds_part_release_rw(st, pid, *inserted);
    return MDS_OK;
}

int mds_cuckoo_init(mds_store_t* st, uint64_t capacity, uint64_t seed)
{
    if (!st || capacity == 0 || capacity > (1ull << 26))
        return MDS_ERR_INVALID;
    mds_cuckoo_smeta_t* sm = (mds_cuckoo_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_CUCKOO_MAGIC)
        return MDS_OK;

    uint64_t need_buckets = (capacity * 100ull + 379ull) / 380ull;
    uint32_t nb = 1u;
    while ((uint64_t)nb < need_buckets && nb < (1u << 25))
        nb <<= 1;
    uint32_t psize = mds_store_part_size(st);
    uint32_t bpp = psize / 8u;
    uint32_t nparts = (nb + bpp - 1u) / bpp;
    if (nparts == 0u)
        nparts = 1u;

    int rc = mds_alloc_part_array(st, nparts);
    if (rc != MDS_OK)
        return rc;

    sm = (mds_cuckoo_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_CUCKOO_MAGIC;
    sm->num_buckets = nb;
    sm->capacity = (uint64_t)nb * 4ull;
    sm->size = 0u;
    sm->seed = seed;
    sm->rng_state = mds_mix64(seed ^ 0x517CC1B727220A95ull);
    sm->buckets_per_part = bpp;
    sm->num_parts = nparts;
    sm->stash_idx = 0u;
    sm->stash_fp = 0u;
    sm->has_stash = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_cuckoo_add(mds_store_t* st, const uint8_t* key, size_t len, int* out_added)
{
    if (!st || !out_added || (len > 0 && !key))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_added = 0;

    mds_cuckoo_smeta_t* sm = (mds_cuckoo_smeta_t*)mds_store_smeta(st);
    if (sm->has_stash || sm->size >= sm->capacity)
        return MDS_OK;
    uint32_t mask = sm->num_buckets - 1u;
    uint64_t h = mds_sk_hash(sm->seed, key, len);
    uint16_t fp = (uint16_t)(h & 0xFFFFu);
    if (fp == 0u)
        fp = 1u;
    uint32_t i1 = (uint32_t)((h >> 16) & mask);
    uint32_t i2 = mds_ck_alt_idx(i1, fp, mask, sm->seed);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);

    // Single-partition fast path: check both buckets and run bounded kick walk under 1 RW pin
    if (__builtin_expect(sm->num_parts == 1u, 1)) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        uint64_t* bkts = (uint64_t*)pbase;
        if (mds_ck_insert_slot(&bkts[i1], fp) || mds_ck_insert_slot(&bkts[i2], fp)) {
            mds_part_release_rw(st, pid0, 1);
            sm->size++;
            mds_store_mark_meta_dirty(st);
            *out_added = 1;
            return MDS_OK;
        }
        uint32_t cur_i = (sm->rng_state & 1u) ? i1 : i2;
        uint16_t cur_fp = fp;
        for (int kick = 0; kick < 500; kick++) {
            sm->rng_state = mds_mix64(sm->rng_state + 0x9E3779B97F4A7C15ull);
            uint32_t sh = (uint32_t)(sm->rng_state & 3u) * 16u;
            uint16_t evicted = (uint16_t)((bkts[cur_i] >> sh) & 0xFFFFu);
            bkts[cur_i] = (bkts[cur_i] & ~(0xFFFFull << sh)) | ((uint64_t)cur_fp << sh);
            cur_fp = evicted;
            cur_i = mds_ck_alt_idx(cur_i, cur_fp, mask, sm->seed);
            if (mds_ck_insert_slot(&bkts[cur_i], cur_fp)) {
                mds_part_release_rw(st, pid0, 1);
                sm->size++;
                mds_store_mark_meta_dirty(st);
                *out_added = 1;
                return MDS_OK;
            }
        }
        mds_part_release_rw(st, pid0, 1);
        sm->stash_idx = cur_i;
        sm->stash_fp = cur_fp;
        sm->has_stash = 1u;
        sm->size++;
        mds_store_mark_meta_dirty(st);
        *out_added = 1;
        return MDS_OK;
    }

    int ok = 0;
    int rc = mds_ck_try_insert_bucket(st, i1, fp, &ok);
    if (rc != MDS_OK)
        return rc;
    if (!ok) {
        rc = mds_ck_try_insert_bucket(st, i2, fp, &ok);
        if (rc != MDS_OK)
            return rc;
    }
    if (ok) {
        sm->size++;
        mds_store_mark_meta_dirty(st);
        *out_added = 1;
        return MDS_OK;
    }

    // Bounded cuckoo eviction walk (500 kicks max) with 1-slot victim stash
    uint32_t bsh = mds_store_part_shift(st) - 3u;
    uint32_t bmask = (1u << bsh) - 1u;
    uint32_t cur_i = (sm->rng_state & 1u) ? i1 : i2;
    uint16_t cur_fp = fp;
    for (int kick = 0; kick < 500; kick++) {
        sm->rng_state = mds_mix64(sm->rng_state + 0x9E3779B97F4A7C15ull);
        uint32_t slot = (uint32_t)(sm->rng_state & 3u);
        uint32_t pid = pids[cur_i >> bsh];
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        uint64_t* b = &((uint64_t*)pbase)[cur_i & bmask];
        uint32_t sh = slot * 16u;
        uint16_t evicted = (uint16_t)((*b >> sh) & 0xFFFFu);
        *b = (*b & ~(0xFFFFull << sh)) | ((uint64_t)cur_fp << sh);
        mds_part_release_rw(st, pid, 1);

        cur_fp = evicted;
        cur_i = mds_ck_alt_idx(cur_i, cur_fp, mask, sm->seed);
        rc = mds_ck_try_insert_bucket(st, cur_i, cur_fp, &ok);
        if (rc != MDS_OK)
            return rc;
        if (ok) {
            sm->size++;
            mds_store_mark_meta_dirty(st);
            *out_added = 1;
            return MDS_OK;
        }
    }
    sm->stash_idx = cur_i;
    sm->stash_fp = cur_fp;
    sm->has_stash = 1u;
    sm->size++;
    mds_store_mark_meta_dirty(st);
    *out_added = 1;
    return MDS_OK;
}

int mds_cuckoo_may_contain(mds_store_t* st, const uint8_t* key, size_t len, int* out)
{
    if (!st || !out || (len > 0 && !key))
        return MDS_ERR_INVALID;
    const mds_cuckoo_smeta_t* sm = (const mds_cuckoo_smeta_t*)mds_store_smeta_const(st);
    if (sm->size == 0u) {
        *out = 0;
        return MDS_OK;
    }
    uint32_t mask = sm->num_buckets - 1u;
    uint64_t h = mds_sk_hash(sm->seed, key, len);
    uint16_t fp = (uint16_t)(h & 0xFFFFu);
    if (fp == 0u)
        fp = 1u;
    uint32_t i1 = (uint32_t)((h >> 16) & mask);
    uint32_t i2 = mds_ck_alt_idx(i1, fp, mask, sm->seed);

    if (sm->has_stash && sm->stash_fp == fp && (sm->stash_idx == i1 || sm->stash_idx == i2)) {
        *out = 1;
        return MDS_OK;
    }
    if (__builtin_expect(sm->num_parts == 1u, 1)) {
        const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pids[0], &pbase);
        if (rc != MDS_OK)
            return rc;
        const uint64_t* bkts = (const uint64_t*)pbase;
        *out = (mds_ck_swar_has(bkts[i1], fp) || mds_ck_swar_has(bkts[i2], fp)) ? 1 : 0;
        mds_part_release_ro(st, pids[0]);
        return MDS_OK;
    }
    uint64_t b1 = 0, b2 = 0;
    int rc = mds_ck_read_bucket(st, i1, &b1);
    if (rc != MDS_OK)
        return rc;
    if (mds_ck_swar_has(b1, fp)) {
        *out = 1;
        return MDS_OK;
    }
    rc = mds_ck_read_bucket(st, i2, &b2);
    if (rc != MDS_OK)
        return rc;
    *out = mds_ck_swar_has(b2, fp) ? 1 : 0;
    return MDS_OK;
}

int mds_cuckoo_delete(mds_store_t* st, const uint8_t* key, size_t len, int* out_deleted)
{
    if (!st || !out_deleted || (len > 0 && !key))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_deleted = 0;
    mds_cuckoo_smeta_t* sm = (mds_cuckoo_smeta_t*)mds_store_smeta(st);
    if (sm->size == 0u)
        return MDS_OK;

    uint32_t mask = sm->num_buckets - 1u;
    uint64_t h = mds_sk_hash(sm->seed, key, len);
    uint16_t fp = (uint16_t)(h & 0xFFFFu);
    if (fp == 0u)
        fp = 1u;
    uint32_t i1 = (uint32_t)((h >> 16) & mask);
    uint32_t i2 = mds_ck_alt_idx(i1, fp, mask, sm->seed);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t bsh = mds_store_part_shift(st) - 3u;
    uint32_t bmask = (1u << bsh) - 1u;

    uint32_t targets[2] = { i1, i2 };
    for (int t = 0; t < 2; t++) {
        uint32_t pi = targets[t] >> bsh;
        if (__builtin_expect(pi >= sm->num_parts, 0))
            return MDS_ERR_CORRUPT;
        uint32_t pid = pids[pi];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        uint64_t* b = &((uint64_t*)pbase)[targets[t] & bmask];
        int del = mds_ck_delete_slot(b, fp);
        mds_part_release_rw(st, pid, del);
        if (del) {
            sm->size--;
            if (sm->has_stash) {
                int re = 0;
                uint32_t si1 = sm->stash_idx;
                uint32_t si2 = mds_ck_alt_idx(si1, sm->stash_fp, mask, sm->seed);
                if (mds_ck_try_insert_bucket(st, si1, sm->stash_fp, &re) == MDS_OK && re)
                    sm->has_stash = 0u;
                else if (mds_ck_try_insert_bucket(st, si2, sm->stash_fp, &re) == MDS_OK && re)
                    sm->has_stash = 0u;
            }
            mds_store_mark_meta_dirty(st);
            *out_deleted = 1;
            return MDS_OK;
        }
    }
    if (sm->has_stash && sm->stash_fp == fp && (sm->stash_idx == i1 || sm->stash_idx == i2)) {
        sm->has_stash = 0u;
        sm->size--;
        mds_store_mark_meta_dirty(st);
        *out_deleted = 1;
    }
    return MDS_OK;
}

int mds_cuckoo_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_cuckoo_smeta_t* sm = (mds_cuckoo_smeta_t*)mds_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        void* dp = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &dp);
        if (rc != MDS_OK)
            return rc;
        memset(dp, 0, psize);
        mds_part_release_rw(st, pids[p], 1);
    }
    sm->size = 0u;
    sm->has_stash = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}
