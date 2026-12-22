#include "mds-sbpt.h"
#include "sbpt-alloc.h"

#include <math.h>
#include <stdlib.h>

// =========================================================================
// Shared UTF-8 string prefix, comparison, and Split-Block Bloom helpers
// =========================================================================

static inline uint64_t mds_str_pfx8_be(const char* s, size_t len)
{
    if (__builtin_expect(len >= 8u, 1)) {
        uint64_t v = 0u;
        memcpy(&v, s, 8u);
        return __builtin_bswap64(v);
    }
    uint8_t b[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    if (len > 0u)
        memcpy(b, s, len);
    uint64_t v = 0u;
    memcpy(&v, b, 8u);
    return __builtin_bswap64(v);
}

static inline int mds_bytes_cmp(const void* a, size_t alen, const void* b, size_t blen)
{
    size_t mn = alen < blen ? alen : blen;
    int c = mn ? memcmp(a, b, mn) : 0;
    if (c != 0)
        return c < 0 ? -1 : 1;
    return (alen > blen) - (alen < blen);
}

static int mds_dval_cmp_raw_str(sbpt_store_t* st, sbpt_dval_t dv, const char* s, size_t len)
{
    uint8_t t = sbpt_dval_tag(dv);
    if (t == (uint8_t)SBPT_VAL_STR_INLINE) {
        char tmp[15];
        size_t dl = sbpt_dval_inline_str_bytes(dv, tmp);
        return mds_bytes_cmp(tmp, dl, s, len);
    }
    if (st && (sbpt_dval_meta(dv) & SBPT_VAL_META_CHUNKED) == 0u) {
        const uint8_t* ptr = NULL;
        size_t dl = 0u;
        uint32_t pid = SBPT_INVALID_ID;
        if (sbpt_dval_pin_ro(st, dv, &ptr, &dl, &pid) != SBPT_OK)
            return -1;
        int res = mds_bytes_cmp(ptr, dl, s, len);
        sbpt_dval_unpin_ro(st, pid);
        return res;
    }
    uint8_t* buf = NULL;
    size_t bl = 0u;
    if (sbpt_dval_read_payload(st, dv, &buf, &bl) != SBPT_OK)
        return -1;
    int res = mds_bytes_cmp(buf, bl, s, len);
    free(buf);
    return res;
}

static int mds_dval_starts_with(sbpt_store_t* st, sbpt_dval_t dv, const char* pfx, size_t plen)
{
    if (plen == 0u)
        return 1;
    if (sbpt_dval_tag(dv) == (uint8_t)SBPT_VAL_STR_INLINE) {
        char tmp[15];
        size_t dl = sbpt_dval_inline_str_bytes(dv, tmp);
        return dl >= plen && memcmp(tmp, pfx, plen) == 0;
    }
    uint32_t rlen = sbpt_dval_ref_len(dv);
    if (rlen < plen)
        return 0;
    if (st && (sbpt_dval_meta(dv) & SBPT_VAL_META_CHUNKED) == 0u) {
        const uint8_t* ptr = NULL;
        size_t dl = 0u;
        uint32_t pid = SBPT_INVALID_ID;
        if (sbpt_dval_pin_ro(st, dv, &ptr, &dl, &pid) != SBPT_OK)
            return 0;
        int ok = (dl >= plen && memcmp(ptr, pfx, plen) == 0);
        sbpt_dval_unpin_ro(st, pid);
        return ok;
    }
    uint8_t* buf = NULL;
    size_t bl = 0u;
    if (sbpt_dval_read_payload(st, dv, &buf, &bl) != SBPT_OK)
        return 0;
    int ok = (bl >= plen && memcmp(buf, pfx, plen) == 0);
    free(buf);
    return ok;
}

// =========================================================================
// Partitioned String-Key B+Tree (mds_sbpt)
// - 64B sbpt_dpart_hdr_t + 32B mds_sbpt_phdr_t + sorted kvs[] + downward inline key arena (15..64B)
// - Meta-resident idx.mds fence index (max_pfx8[], cum_count[], separator arena, 1 KiB Split-Block Bloom/part)
// =========================================================================

#define MDS_SBPT_RT_MAGIC 0x53425254u
#define MDS_SBPT_DATA_OFF 96u
#define MDS_SBPT_INLINE_KEY_MAX 64u
#define MDS_SBPT_FENCE_MAX 256u
#define MDS_SBPT_BLOOM_BLOCKS 16u
#define MDS_SBPT_BLOOM_BYTES (MDS_SBPT_BLOOM_BLOCKS * 64u)
#define MDS_SBPT_FENCE_VALID 2u
#define MDS_SBPT_FENCE_TRUNC 1u
// Private leaf-local arena key flag inside mds-sbpt.c only (never exposed to generic mds-val)
#define MDS_SB_KEY_LOCAL (1u << 1)

static inline int mds_sb_key_is_local(sbpt_dval_t v)
{
    return sbpt_dval_tag(v) == (uint8_t)SBPT_VAL_STR_REF && (sbpt_dval_meta(v) & MDS_SB_KEY_LOCAL) != 0u;
}

static inline sbpt_dval_t mds_sb_key_make_local(uint32_t pid, uint32_t off, uint32_t len)
{
    sbpt_dval_t v;
    v.lo = (uint64_t)SBPT_VAL_STR_REF | ((uint64_t)MDS_SB_KEY_LOCAL << 8) | ((uint64_t)pid << 32);
    v.hi = (uint64_t)off | ((uint64_t)len << 32);
    return v;
}

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t arena_end;
    uint32_t arena_top;
    uint32_t arena_dead;
    uint32_t flags;
    uint64_t reserved;
} mds_sbpt_phdr_t;

_Static_assert(sizeof(mds_sbpt_phdr_t) == 32, "mds_sbpt_phdr_t must be 32 bytes");
_Static_assert(sizeof(sbpt_dpart_hdr_t) + sizeof(mds_sbpt_phdr_t) == MDS_SBPT_DATA_OFF, "sbpt data offset mismatch");

typedef struct {
    uint32_t magic;
    uint32_t num_parts;
    uint32_t cap_parts;
    uint32_t arena_used;
    uint32_t arena_cap;
    uint32_t arena_dead;
    uint64_t reserved;
} mds_sbpt_rt_hdr_t;

_Static_assert(sizeof(mds_sbpt_rt_hdr_t) == 32, "mds_sbpt_rt_hdr_t must be 32 bytes");

typedef struct {
    mds_sbpt_rt_hdr_t* hdr;
    uint64_t* max_pfx8;
    uint64_t* cum_count;
    uint32_t* part_ids;
    uint32_t* fence_off;
    uint16_t* fence_len;
    uint8_t* fence_flags;
    uint8_t* blooms;
    uint8_t* arena;
    size_t off_pfx8;
    size_t off_cum;
    size_t off_pids;
    size_t off_foff;
    size_t off_flen;
    size_t off_fflg;
    size_t off_blooms;
    size_t off_arena;
    size_t total_bytes;
} mds_sb_rt_t;

static mds_sbpt_smeta_t* mds_sb_sm(sbpt_store_t* st)
{
    return (mds_sbpt_smeta_t*)sbpt_store_smeta(st);
}

static const mds_sbpt_smeta_t* mds_sb_sm_const(const sbpt_store_t* st)
{
    return (const mds_sbpt_smeta_t*)sbpt_store_smeta_const(st);
}

static inline sbpt_dpart_hdr_t* mds_sb_dhdr(void* pbase)
{
    return (sbpt_dpart_hdr_t*)pbase;
}

static inline const sbpt_dpart_hdr_t* mds_sb_dhdr_const(const void* pbase)
{
    return (const sbpt_dpart_hdr_t*)pbase;
}

static inline mds_sbpt_phdr_t* mds_sb_phdr(void* pbase)
{
    return (mds_sbpt_phdr_t*)(void*)((uint8_t*)pbase + sizeof(sbpt_dpart_hdr_t));
}

static inline const mds_sbpt_phdr_t* mds_sb_phdr_const(const void* pbase)
{
    return (const mds_sbpt_phdr_t*)(const void*)((const uint8_t*)pbase + sizeof(sbpt_dpart_hdr_t));
}

static inline mds_sbpt_kv_t* mds_sb_kvs(void* pbase)
{
    return (mds_sbpt_kv_t*)(void*)((uint8_t*)pbase + MDS_SBPT_DATA_OFF);
}

static inline const mds_sbpt_kv_t* mds_sb_kvs_const(const void* pbase)
{
    return (const mds_sbpt_kv_t*)(const void*)((const uint8_t*)pbase + MDS_SBPT_DATA_OFF);
}

static inline size_t mds_sb_bloom_add(uint8_t* bloom, uint64_t h)
{
    uint32_t blk = (uint32_t)(h & (MDS_SBPT_BLOOM_BLOCKS - 1u));
    size_t off = (size_t)blk * 64u;
    uint8_t* b = bloom + off;
    uint32_t x = (uint32_t)(h >> 32);
    uint32_t delta = (uint32_t)((h * 0x9e3779b97f4a7c15ull) >> 32) | 1u;
    for (int i = 0; i < 5; i++) {
        b[(x >> 3) & 63u] |= (uint8_t)(1u << (x & 7u));
        x += delta;
    }
    return off;
}

static inline int mds_sb_bloom_may(const uint8_t* bloom, uint64_t h)
{
    uint32_t blk = (uint32_t)(h & (MDS_SBPT_BLOOM_BLOCKS - 1u));
    const uint8_t* b = bloom + (size_t)blk * 64u;
    uint32_t x = (uint32_t)(h >> 32);
    uint32_t delta = (uint32_t)((h * 0x9e3779b97f4a7c15ull) >> 32) | 1u;
    for (int i = 0; i < 5; i++) {
        if ((b[(x >> 3) & 63u] & (uint8_t)(1u << (x & 7u))) == 0u)
            return 0;
        x += delta;
    }
    return 1;
}

static inline int mds_sb_rt_layout(uint32_t cap_parts, uint32_t arena_cap, mds_sb_rt_t* out)
{
    if (cap_parts == 0u || cap_parts > (1u << 22) || arena_cap > (1u << 29))
        return SBPT_ERR_CORRUPT;
    size_t cap = (size_t)cap_parts;
    size_t off = sizeof(mds_sbpt_rt_hdr_t);
    out->off_pfx8 = off;
    off += cap * sizeof(uint64_t);
    out->off_cum = off;
    off += cap * sizeof(uint64_t);
    out->off_pids = off;
    off += cap * sizeof(uint32_t);
    out->off_foff = off;
    off += cap * sizeof(uint32_t);
    out->off_flen = off;
    off += cap * sizeof(uint16_t);
    out->off_fflg = off;
    off += cap * sizeof(uint8_t);
    off = (off + 63u) & ~(size_t)63u;
    out->off_blooms = off;
    off += cap * MDS_SBPT_BLOOM_BYTES;
    out->off_arena = off;
    off += (size_t)arena_cap;
    out->total_bytes = off;
    return SBPT_OK;
}

static inline int mds_sb_rt_bind(void* base, size_t rbytes, mds_sb_rt_t* out)
{
    if (__builtin_expect(!base || rbytes < sizeof(mds_sbpt_rt_hdr_t), 0))
        return SBPT_ERR_CORRUPT;
    mds_sbpt_rt_hdr_t* h = (mds_sbpt_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_SBPT_RT_MAGIC || h->reserved != 0u || h->num_parts > h->cap_parts
            || h->arena_used > h->arena_cap || h->arena_dead > h->arena_used, 0))
        return SBPT_ERR_CORRUPT;
    if (__builtin_expect(mds_sb_rt_layout(h->cap_parts, h->arena_cap, out) != SBPT_OK || out->total_bytes > rbytes, 0))
        return SBPT_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    out->hdr = h;
    out->max_pfx8 = (uint64_t*)(void*)(p + out->off_pfx8);
    out->cum_count = (uint64_t*)(void*)(p + out->off_cum);
    out->part_ids = (uint32_t*)(void*)(p + out->off_pids);
    out->fence_off = (uint32_t*)(void*)(p + out->off_foff);
    out->fence_len = (uint16_t*)(void*)(p + out->off_flen);
    out->fence_flags = p + out->off_fflg;
    out->blooms = p + out->off_blooms;
    out->arena = p + out->off_arena;
    return SBPT_OK;
}

static inline int mds_sb_rt_get(sbpt_store_t* st, mds_sb_rt_t* out)
{
    size_t rb = 0u;
    void* base = sbpt_store_routing_ptr(st, &rb);
    return mds_sb_rt_bind(base, rb, out);
}

static inline int mds_sb_rt_get_const(const sbpt_store_t* st, mds_sb_rt_t* out)
{
    size_t rb = 0u;
    const void* base = sbpt_store_routing_ptr_const(st, &rb);
    return mds_sb_rt_bind((void*)(uintptr_t)base, rb, out);
}

static int mds_sb_rt_repack_arena(sbpt_store_t* st, mds_sb_rt_t* rt)
{
    uint32_t np = rt->hdr->num_parts;
    const uint8_t* fflg = rt->fence_flags;
    const uint16_t* flen = rt->fence_len;
    uint32_t* foff = rt->fence_off;
    size_t live = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        if (fflg[i] & MDS_SBPT_FENCE_VALID)
            live += flen[i];
    }
    if (live > rt->hdr->arena_cap)
        return SBPT_ERR_CORRUPT;
    uint8_t* tmp = live ? (uint8_t*)malloc(live) : NULL;
    if (live && !tmp)
        return SBPT_ERR_OOM;
    uint32_t pos = 0u;
    uint32_t aused = rt->hdr->arena_used;
    for (uint32_t i = 0u; i < np; i++) {
        if ((fflg[i] & MDS_SBPT_FENCE_VALID) == 0u) {
            foff[i] = 0u;
            rt->fence_len[i] = 0u;
            continue;
        }
        uint32_t fl = flen[i];
        uint32_t fo = foff[i];
        if ((uint64_t)fo + (uint64_t)fl > (uint64_t)aused || (uint64_t)pos + (uint64_t)fl > (uint64_t)live) {
            free(tmp);
            return SBPT_ERR_CORRUPT;
        }
        if (fl > 0u) {
            if (!tmp) {
                return SBPT_ERR_CORRUPT;
            }
            memcpy(tmp + pos, rt->arena + fo, fl);
        }
        foff[i] = pos;
        pos += fl;
    }
    if (pos > 0u && tmp)
        memcpy(rt->arena, tmp, pos);
    free(tmp);
    rt->hdr->arena_used = pos;
    rt->hdr->arena_dead = 0u;
    sbpt_store_mark_routing_dirty(st, 0u, rt->total_bytes);
    return SBPT_OK;
}

static int mds_sb_rt_ensure(sbpt_store_t* st, uint32_t min_parts, uint32_t add_arena)
{
    mds_sb_rt_t old_rt;
    int rc = mds_sb_rt_get(st, &old_rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t np = old_rt.hdr->num_parts;
    int need_parts = (min_parts > old_rt.hdr->cap_parts);
    int need_arena = (add_arena > old_rt.hdr->arena_cap - old_rt.hdr->arena_used);
    if (!need_parts && !need_arena)
        return SBPT_OK;
    if (!need_parts && need_arena && old_rt.hdr->arena_dead > 0u) {
        rc = mds_sb_rt_repack_arena(st, &old_rt);
        if (rc != SBPT_OK)
            return rc;
        // Re-check against actual compacted arena_used (guards over-counted arena_dead in hostile idx.mds)
        if (add_arena <= old_rt.hdr->arena_cap - old_rt.hdr->arena_used)
            return SBPT_OK;
    }

    uint32_t new_cap = old_rt.hdr->cap_parts;
    while (new_cap < min_parts) {
        if (new_cap > (1u << 21))
            return SBPT_ERR_FULL;
        new_cap <<= 1;
    }
    // Sum actual live fence bytes instead of trusting arena_dead
    uint64_t live_sum = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        if (old_rt.fence_flags[i] & MDS_SBPT_FENCE_VALID)
            live_sum += old_rt.fence_len[i];
    }
    uint64_t need_a64 = live_sum + (uint64_t)add_arena;
    if (need_a64 > (1ull << 29))
        return SBPT_ERR_FULL;
    uint32_t need_a = (uint32_t)need_a64;
    uint32_t new_acap = old_rt.hdr->arena_cap ? old_rt.hdr->arena_cap : 1024u;
    while (new_acap < need_a) {
        if (new_acap > (1u << 28))
            return SBPT_ERR_FULL;
        new_acap <<= 1;
    }

    mds_sb_rt_t nlay;
    rc = mds_sb_rt_layout(new_cap, new_acap, &nlay);
    if (rc != SBPT_OK)
        return rc;

    // Copy old routing into temp buffer before resizing idx.mds (may remap)
    uint8_t* snap = (uint8_t*)malloc(old_rt.total_bytes);
    if (!snap)
        return SBPT_ERR_OOM;
    memcpy(snap, old_rt.hdr, old_rt.total_bytes);

    mds_sb_rt_t src_rt;
    rc = mds_sb_rt_bind(snap, old_rt.total_bytes, &src_rt);
    if (rc != SBPT_OK) {
        free(snap);
        return rc;
    }
    // Pre-validate every valid fence offset BEFORE resizing/wiping idx.mds
    uint64_t check_pos = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        if ((src_rt.fence_flags[i] & MDS_SBPT_FENCE_VALID) == 0u)
            continue;
        uint32_t fl = src_rt.fence_len[i];
        uint32_t fo = src_rt.fence_off[i];
        if ((uint64_t)fo + (uint64_t)fl > (uint64_t)src_rt.hdr->arena_used || check_pos + fl > (uint64_t)new_acap) {
            free(snap);
            return SBPT_ERR_CORRUPT;
        }
        check_pos += fl;
    }

    rc = sbpt_store_routing_resize(st, nlay.total_bytes);
    if (rc != SBPT_OK) {
        free(snap);
        return rc;
    }

    void* nbase = sbpt_store_routing_ptr(st, NULL);
    memset(nbase, 0, nlay.total_bytes);
    mds_sbpt_rt_hdr_t* nh = (mds_sbpt_rt_hdr_t*)nbase;
    nh->magic = MDS_SBPT_RT_MAGIC;
    nh->num_parts = np;
    nh->cap_parts = new_cap;
    nh->arena_cap = new_acap;
    nh->arena_used = 0u;
    nh->arena_dead = 0u;

    mds_sb_rt_t dst_rt;
    rc = mds_sb_rt_bind(nbase, nlay.total_bytes, &dst_rt);
    if (rc != SBPT_OK) {
        free(snap);
        return rc;
    }
    if (np > 0u) {
        memcpy(dst_rt.max_pfx8, src_rt.max_pfx8, (size_t)np * sizeof(uint64_t));
        memcpy(dst_rt.cum_count, src_rt.cum_count, (size_t)np * sizeof(uint64_t));
        memcpy(dst_rt.part_ids, src_rt.part_ids, (size_t)np * sizeof(uint32_t));
        memcpy(dst_rt.fence_len, src_rt.fence_len, (size_t)np * sizeof(uint16_t));
        memcpy(dst_rt.fence_flags, src_rt.fence_flags, (size_t)np * sizeof(uint8_t));
        memcpy(dst_rt.blooms, src_rt.blooms, (size_t)np * MDS_SBPT_BLOOM_BYTES);
        uint32_t pos = 0u;
        for (uint32_t i = 0u; i < np; i++) {
            if ((src_rt.fence_flags[i] & MDS_SBPT_FENCE_VALID) == 0u)
                continue;
            uint32_t fl = src_rt.fence_len[i];
            uint32_t fo = src_rt.fence_off[i];
            if (fl > 0u)
                memcpy(dst_rt.arena + pos, src_rt.arena + fo, fl);
            dst_rt.fence_off[i] = pos;
            pos += fl;
        }
        dst_rt.hdr->arena_used = pos;
    }
    free(snap);
    sbpt_store_mark_routing_dirty(st, 0u, dst_rt.total_bytes);
    return SBPT_OK;
}

static int mds_sb_rt_set_fence_raw(sbpt_store_t* st, uint32_t pslot, const char* key, size_t klen)
{
    uint32_t store_len = klen > MDS_SBPT_FENCE_MAX ? MDS_SBPT_FENCE_MAX : (uint32_t)klen;
    // Pass 0 for min_parts so rebuild_routing during compact() never re-expands cap_parts to stale sm->num_parts
    int rc = mds_sb_rt_ensure(st, 0u, store_len);
    if (rc != SBPT_OK)
        return rc;
    mds_sb_rt_t rt;
    rc = mds_sb_rt_get(st, &rt);
    if (rc != SBPT_OK || pslot >= rt.hdr->num_parts)
        return SBPT_ERR_CORRUPT;
    uint32_t off = rt.hdr->arena_used;
    if ((uint64_t)off + (uint64_t)store_len > (uint64_t)rt.hdr->arena_cap)
        return SBPT_ERR_CORRUPT;
    if (rt.fence_flags[pslot] & MDS_SBPT_FENCE_VALID)
        rt.hdr->arena_dead += rt.fence_len[pslot];
    if (store_len > 0u)
        memcpy(rt.arena + off, key, store_len);
    rt.hdr->arena_used = off + store_len;
    rt.max_pfx8[pslot] = mds_str_pfx8_be(key, klen);
    rt.fence_off[pslot] = off;
    rt.fence_len[pslot] = (uint16_t)store_len;
    rt.fence_flags[pslot] = (uint8_t)(MDS_SBPT_FENCE_VALID | (klen > MDS_SBPT_FENCE_MAX ? MDS_SBPT_FENCE_TRUNC : 0u));
    sbpt_store_mark_routing_dirty(st, 0u, sizeof(mds_sbpt_rt_hdr_t));
    sbpt_store_mark_routing_dirty(st, rt.off_pfx8 + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
    sbpt_store_mark_routing_dirty(st, rt.off_foff + (size_t)pslot * sizeof(uint32_t), sizeof(uint32_t));
    sbpt_store_mark_routing_dirty(st, rt.off_flen + (size_t)pslot * sizeof(uint16_t), sizeof(uint16_t));
    sbpt_store_mark_routing_dirty(st, rt.off_fflg + (size_t)pslot, 1u);
    if (store_len > 0u)
        sbpt_store_mark_routing_dirty(st, rt.off_arena + off, store_len);
    return SBPT_OK;
}

typedef struct {
    char bytes[MDS_SBPT_FENCE_MAX];
    size_t full_len;
    uint32_t store_len;
    uint32_t pad;
} mds_sb_fence_tmp_t;

static int mds_sb_extract_fence(sbpt_store_t* st, const void* pbase, uint32_t pid, sbpt_dval_t kdv, mds_sb_fence_tmp_t* out)
{
    if (sbpt_dval_tag(kdv) == (uint8_t)SBPT_VAL_STR_INLINE) {
        char tmp[15];
        size_t kl = sbpt_dval_inline_str_bytes(kdv, tmp);
        if (kl > 0u)
            memcpy(out->bytes, tmp, kl);
        out->full_len = kl;
        out->store_len = (uint32_t)kl;
        return SBPT_OK;
    }
    if (mds_sb_key_is_local(kdv) && sbpt_dval_ref_part(kdv) == pid) {
        const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
        uint32_t off = sbpt_dval_ref_off(kdv);
        uint32_t kl = sbpt_dval_ref_len(kdv);
        if (off < ph->arena_top || (uint64_t)off + (uint64_t)kl > (uint64_t)ph->arena_end)
            return SBPT_ERR_CORRUPT;
        uint32_t sl = kl > MDS_SBPT_FENCE_MAX ? MDS_SBPT_FENCE_MAX : kl;
        if (sl > 0u)
            memcpy(out->bytes, (const uint8_t*)pbase + off, sl);
        out->full_len = kl;
        out->store_len = sl;
        return SBPT_OK;
    }
    if ((sbpt_dval_meta(kdv) & SBPT_VAL_META_CHUNKED) == 0u) {
        const uint8_t* ptr = NULL;
        size_t kl = 0u;
        uint32_t rpid = SBPT_INVALID_ID;
        int rc = sbpt_dval_pin_ro(st, kdv, &ptr, &kl, &rpid);
        if (rc != SBPT_OK)
            return rc;
        uint32_t sl = kl > MDS_SBPT_FENCE_MAX ? MDS_SBPT_FENCE_MAX : (uint32_t)kl;
        if (sl > 0u)
            memcpy(out->bytes, ptr, sl);
        sbpt_dval_unpin_ro(st, rpid);
        out->full_len = kl;
        out->store_len = sl;
        return SBPT_OK;
    }
    uint8_t* buf = NULL;
    size_t kl = 0u;
    int rc = sbpt_dval_read_payload(st, kdv, &buf, &kl);
    if (rc != SBPT_OK)
        return rc;
    uint32_t sl = kl > MDS_SBPT_FENCE_MAX ? MDS_SBPT_FENCE_MAX : (uint32_t)kl;
    if (sl > 0u)
        memcpy(out->bytes, buf, sl);
    free(buf);
    out->full_len = kl;
    out->store_len = sl;
    return SBPT_OK;
}

static int mds_sb_rt_set_fence_tmp(sbpt_store_t* st, uint32_t pslot, const mds_sb_fence_tmp_t* ft)
{
    int rc = mds_sb_rt_ensure(st, 0u, ft->store_len);
    if (rc != SBPT_OK)
        return rc;
    mds_sb_rt_t rt;
    rc = mds_sb_rt_get(st, &rt);
    if (rc != SBPT_OK || pslot >= rt.hdr->num_parts)
        return SBPT_ERR_CORRUPT;
    uint32_t off = rt.hdr->arena_used;
    if ((uint64_t)off + (uint64_t)ft->store_len > (uint64_t)rt.hdr->arena_cap)
        return SBPT_ERR_CORRUPT;
    if (rt.fence_flags[pslot] & MDS_SBPT_FENCE_VALID)
        rt.hdr->arena_dead += rt.fence_len[pslot];
    if (ft->store_len > 0u)
        memcpy(rt.arena + off, ft->bytes, ft->store_len);
    rt.hdr->arena_used = off + ft->store_len;
    rt.max_pfx8[pslot] = mds_str_pfx8_be(ft->bytes, ft->store_len);
    rt.fence_off[pslot] = off;
    rt.fence_len[pslot] = (uint16_t)ft->store_len;
    rt.fence_flags[pslot] = (uint8_t)(MDS_SBPT_FENCE_VALID
        | (ft->full_len > MDS_SBPT_FENCE_MAX ? MDS_SBPT_FENCE_TRUNC : 0u));
    sbpt_store_mark_routing_dirty(st, 0u, sizeof(mds_sbpt_rt_hdr_t));
    sbpt_store_mark_routing_dirty(st, rt.off_pfx8 + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
    sbpt_store_mark_routing_dirty(st, rt.off_foff + (size_t)pslot * sizeof(uint32_t), sizeof(uint32_t));
    sbpt_store_mark_routing_dirty(st, rt.off_flen + (size_t)pslot * sizeof(uint16_t), sizeof(uint16_t));
    sbpt_store_mark_routing_dirty(st, rt.off_fflg + (size_t)pslot, 1u);
    if (ft->store_len > 0u)
        sbpt_store_mark_routing_dirty(st, rt.off_arena + off, ft->store_len);
    return SBPT_OK;
}

static int mds_sb_rt_set_fence_dval(sbpt_store_t* st, const void* pbase, uint32_t pid, uint32_t pslot, sbpt_dval_t kdv)
{
    mds_sb_fence_tmp_t ft;
    int rc = mds_sb_extract_fence(st, pbase, pid, kdv, &ft);
    if (rc != SBPT_OK)
        return rc;
    return mds_sb_rt_set_fence_tmp(st, pslot, &ft);
}

static void mds_sb_init_part(sbpt_store_t* st, void* pbase, uint32_t pid, uint32_t init_arena_end)
{
    uint32_t psize = sbpt_store_part_size(st);
    if (init_arena_end < SBPT_MIN_PART_SIZE)
        init_arena_end = SBPT_MIN_PART_SIZE;
    if (init_arena_end > psize)
        init_arena_end = psize;
    sbpt_dpart_hdr_init(mds_sb_dhdr(pbase), pid, (sbpt_kind_t)sbpt_store_hdr_const(st)->ds_kind, init_arena_end);
    mds_sbpt_phdr_t* ph = mds_sb_phdr(pbase);
    memset(ph, 0, sizeof(*ph));
    ph->magic = MDS_SBPT_MAGIC;
    ph->count = 0u;
    ph->arena_end = init_arena_end;
    ph->arena_top = init_arena_end;
    ph->arena_dead = 0u;
    sbpt_part_set_used(st, pid, init_arena_end);
}

static inline int mds_sb_part_valid(const sbpt_store_t* st, uint32_t pid, const void* pbase)
{
    uint32_t psize = sbpt_store_part_size(st);
    const sbpt_dpart_hdr_t* dh = mds_sb_dhdr_const(pbase);
    const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
    if (__builtin_expect(dh->magic != SBPT_DPART_MAGIC || dh->part_id != pid, 0))
        return 0;
    if (__builtin_expect(ph->magic != MDS_SBPT_MAGIC || ph->flags != 0u || ph->reserved != 0u, 0))
        return 0;
    if (__builtin_expect(ph->arena_end < SBPT_MIN_PART_SIZE || ph->arena_end > psize || !sbpt_is_pow2_u32(ph->arena_end), 0))
        return 0;
    uint64_t kvs_end = (uint64_t)MDS_SBPT_DATA_OFF + (uint64_t)ph->count * sizeof(mds_sbpt_kv_t);
    if (__builtin_expect(kvs_end > (uint64_t)ph->arena_top || ph->arena_top > ph->arena_end, 0))
        return 0;
    if (__builtin_expect(ph->arena_dead > ph->arena_end - ph->arena_top, 0))
        return 0;
    return 1;
}

int mds_sbpt_key_pin_ro(sbpt_store_t* st, sbpt_dval_t key, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid)
{
    if (!st || !out_ptr || !out_len || !out_pid)
        return SBPT_ERR_INVALID;
    if (mds_sb_key_is_local(key)) {
        uint32_t pid = sbpt_dval_ref_part(key);
        uint32_t off = sbpt_dval_ref_off(key);
        uint32_t len = sbpt_dval_ref_len(key);
        const void* pbase = NULL;
        int rc = sbpt_part_acquire_ro(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_ro(st, pid);
            return SBPT_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
        if (off < ph->arena_top || (uint64_t)off + (uint64_t)len > (uint64_t)ph->arena_end) {
            sbpt_part_release_ro(st, pid);
            return SBPT_ERR_CORRUPT;
        }
        *out_ptr = (const uint8_t*)pbase + off;
        *out_len = (size_t)len;
        *out_pid = pid;
        return SBPT_OK;
    }
    return sbpt_dval_pin_ro(st, key, out_ptr, out_len, out_pid);
}

int mds_sbpt_key_read(sbpt_store_t* st, sbpt_dval_t key, uint8_t** out_buf, size_t* out_len)
{
    if (!st || !out_buf || !out_len)
        return SBPT_ERR_INVALID;
    if (mds_sb_key_is_local(key)) {
        const uint8_t* ptr = NULL;
        size_t len = 0u;
        uint32_t pid = SBPT_INVALID_ID;
        int rc = mds_sbpt_key_pin_ro(st, key, &ptr, &len, &pid);
        if (rc != SBPT_OK)
            return rc;
        uint8_t* buf = (uint8_t*)malloc(len + 1u);
        if (!buf) {
            sbpt_part_release_ro(st, pid);
            return SBPT_ERR_OOM;
        }
        if (len > 0u)
            memcpy(buf, ptr, len);
        buf[len] = 0u;
        sbpt_part_release_ro(st, pid);
        *out_buf = buf;
        *out_len = len;
        return SBPT_OK;
    }
    return sbpt_dval_read_payload(st, key, out_buf, out_len);
}

// Compare inline/local/external dval key directly in place without stack tmp[15] copy or stack canary
static inline int mds_sb_cmp_kv_key(sbpt_store_t* st, const void* pbase, uint32_t pid,
    const mds_sbpt_phdr_t* ph, sbpt_dval_t dv, const char* key, size_t klen)
{
    uint8_t t = sbpt_dval_tag(dv);
    if (__builtin_expect(t == (uint8_t)SBPT_VAL_STR_INLINE, 1)) {
        const uint8_t* raw = (const uint8_t*)(const void*)&dv;
        size_t dl = raw[1];
        if (dl > SBPT_VAL_INLINE_MAX)
            dl = SBPT_VAL_INLINE_MAX;
        return mds_bytes_cmp(raw + 2, dl, key, klen);
    }
    if (mds_sb_key_is_local(dv) && sbpt_dval_ref_part(dv) == pid) {
        uint32_t off = sbpt_dval_ref_off(dv);
        uint32_t dl = sbpt_dval_ref_len(dv);
        if (__builtin_expect(off >= ph->arena_top && (uint64_t)off + (uint64_t)dl <= (uint64_t)ph->arena_end, 1))
            return mds_bytes_cmp((const uint8_t*)pbase + off, dl, key, klen);
        return -1;
    }
    return mds_dval_cmp_raw_str(st, dv, key, klen);
}

static inline int mds_sb_kv_starts_with(sbpt_store_t* st, const void* pbase, uint32_t pid,
    const mds_sbpt_phdr_t* ph, sbpt_dval_t dv, const char* pfx, size_t plen)
{
    if (plen == 0u)
        return 1;
    if (__builtin_expect(sbpt_dval_tag(dv) == (uint8_t)SBPT_VAL_STR_INLINE, 1)) {
        const uint8_t* raw = (const uint8_t*)(const void*)&dv;
        size_t dl = raw[1];
        if (dl > SBPT_VAL_INLINE_MAX)
            dl = SBPT_VAL_INLINE_MAX;
        return dl >= plen && memcmp(raw + 2, pfx, plen) == 0;
    }
    if (mds_sb_key_is_local(dv) && sbpt_dval_ref_part(dv) == pid) {
        uint32_t off = sbpt_dval_ref_off(dv);
        uint32_t dl = sbpt_dval_ref_len(dv);
        if (dl < plen || off < ph->arena_top || (uint64_t)off + (uint64_t)dl > (uint64_t)ph->arena_end)
            return 0;
        return memcmp((const uint8_t*)pbase + off, pfx, plen) == 0;
    }
    return mds_dval_starts_with(st, dv, pfx, plen);
}

static int mds_sb_kv_key_hash(sbpt_store_t* st, const void* pbase, uint32_t pid,
    const mds_sbpt_phdr_t* ph, sbpt_dval_t dv, uint64_t* out_h)
{
    if (__builtin_expect(sbpt_dval_tag(dv) == (uint8_t)SBPT_VAL_STR_INLINE, 1)) {
        const uint8_t* raw = (const uint8_t*)(const void*)&dv;
        size_t dl = raw[1];
        if (dl > SBPT_VAL_INLINE_MAX)
            dl = SBPT_VAL_INLINE_MAX;
        *out_h = sbpt_hash_bytes(raw + 2, dl);
        return SBPT_OK;
    }
    if (mds_sb_key_is_local(dv) && sbpt_dval_ref_part(dv) == pid) {
        uint32_t off = sbpt_dval_ref_off(dv);
        uint32_t dl = sbpt_dval_ref_len(dv);
        if (off < ph->arena_top || (uint64_t)off + (uint64_t)dl > (uint64_t)ph->arena_end)
            return SBPT_ERR_CORRUPT;
        *out_h = sbpt_hash_bytes((const uint8_t*)pbase + off, dl);
        return SBPT_OK;
    }
    if ((sbpt_dval_meta(dv) & SBPT_VAL_META_CHUNKED) == 0u) {
        const uint8_t* ptr = NULL;
        size_t dl = 0u;
        uint32_t rpid = SBPT_INVALID_ID;
        int rc = sbpt_dval_pin_ro(st, dv, &ptr, &dl, &rpid);
        if (rc != SBPT_OK)
            return rc;
        *out_h = sbpt_hash_bytes(ptr, dl);
        sbpt_dval_unpin_ro(st, rpid);
        return SBPT_OK;
    }
    uint8_t* buf = NULL;
    size_t dl = 0u;
    int rc = sbpt_dval_read_payload(st, dv, &buf, &dl);
    if (rc != SBPT_OK)
        return rc;
    *out_h = sbpt_hash_bytes(buf, dl);
    free(buf);
    return SBPT_OK;
}

static inline uint32_t mds_sb_lower_bound(sbpt_store_t* st, const void* pbase, uint32_t pid,
    const mds_sbpt_phdr_t* ph, const mds_sbpt_kv_t* kvs, uint32_t n, const char* key, size_t klen)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[mid].key, key, klen) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

// Meta-resident fence routing: 0 data-partition touches on route (prefix8 fast compare + arena separator tie-break)
static inline int mds_sb_find_part_rt(
    sbpt_store_t* st, const mds_sb_rt_t* rt, const char* key, size_t klen, uint32_t* out_slot)
{
    uint32_t np = rt->hdr->num_parts;
    if (__builtin_expect(np == 0u, 0))
        return SBPT_ERR_CORRUPT;
    if (np == 1u) {
        *out_slot = 0u;
        return SBPT_OK;
    }
    uint64_t kpfx = mds_str_pfx8_be(key, klen);
    const uint64_t* max_pfx8 = rt->max_pfx8;
    const uint8_t* fflg = rt->fence_flags;
    const uint32_t* foff = rt->fence_off;
    const uint16_t* flen = rt->fence_len;
    const uint8_t* arena = rt->arena;
    uint32_t aused = rt->hdr->arena_used;
    uint32_t lo = 0u, hi = np - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint64_t mpfx = max_pfx8[mid];
        int cmp;
        if (mpfx != kpfx) {
            cmp = (mpfx < kpfx) ? -1 : 1;
        } else if ((fflg[mid] & MDS_SBPT_FENCE_VALID) != 0u) {
            uint32_t fo = foff[mid];
            uint32_t fl = flen[mid];
            if ((uint64_t)fo + (uint64_t)fl > (uint64_t)aused)
                return SBPT_ERR_CORRUPT;
            if ((fflg[mid] & MDS_SBPT_FENCE_TRUNC) == 0u) {
                cmp = mds_bytes_cmp(arena + fo, fl, key, klen);
            } else {
                // Fence > 256B: compare 256B prefix first; only fault leaf if full 256B prefix ties
                size_t mn = fl < klen ? fl : klen;
                int pc = mn ? memcmp(arena + fo, key, mn) : 0;
                if (pc != 0) {
                    cmp = pc < 0 ? -1 : 1;
                } else if (klen <= fl) {
                    cmp = 1;
                } else {
                    const void* pbase = NULL;
                    uint32_t pid = rt->part_ids[mid];
                    int rc = sbpt_part_acquire_ro(st, pid, &pbase);
                    if (rc != SBPT_OK)
                        return rc;
                    if (!mds_sb_part_valid(st, pid, pbase)) {
                        sbpt_part_release_ro(st, pid);
                        return SBPT_ERR_CORRUPT;
                    }
                    const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
                    cmp = (ph->count > 0u)
                        ? mds_sb_cmp_kv_key(st, pbase, pid, ph,
                            mds_sb_kvs_const(pbase)[ph->count - 1u].key, key, klen)
                        : -1;
                    sbpt_part_release_ro(st, pid);
                }
            }
        } else {
            cmp = -1;
        }
        if (cmp < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    *out_slot = lo;
    return SBPT_OK;
}

// Compact dead inline key bytes inside a single leaf partition in place (zero split, zero new partition)
static int mds_sb_leaf_repack_arena(sbpt_store_t* st, void* pbase, uint32_t pid, uint32_t target_end)
{
    uint32_t psize = sbpt_store_part_size(st);
    mds_sbpt_phdr_t* ph = mds_sb_phdr(pbase);
    mds_sbpt_kv_t* kvs = mds_sb_kvs(pbase);
    uint32_t cnt = ph->count;
    uint32_t atop = ph->arena_top;
    uint32_t aend = ph->arena_end;
    uint64_t live64 = 0u;
    for (uint32_t i = 0u; i < cnt; i++) {
        sbpt_dval_t kd = kvs[i].key;
        if (mds_sb_key_is_local(kd) && sbpt_dval_ref_part(kd) == pid) {
            uint32_t off = sbpt_dval_ref_off(kd);
            uint32_t kl = sbpt_dval_ref_len(kd);
            if (off < atop || (uint64_t)off + (uint64_t)kl > (uint64_t)aend)
                return SBPT_ERR_CORRUPT;
            live64 += kl;
        }
    }
    if (live64 > (uint64_t)(aend - atop))
        return SBPT_ERR_CORRUPT;
    uint32_t live = (uint32_t)live64;
    uint64_t kvs_end = (uint64_t)MDS_SBPT_DATA_OFF + (uint64_t)cnt * sizeof(mds_sbpt_kv_t);
    if (target_end < SBPT_MIN_PART_SIZE)
        target_end = SBPT_MIN_PART_SIZE;
    if (target_end > psize)
        target_end = psize;
    if (kvs_end + live64 > (uint64_t)target_end)
        return SBPT_ERR_FULL;
    uint8_t* tmp = live ? (uint8_t*)malloc(live) : NULL;
    if (live && !tmp)
        return SBPT_ERR_OOM;
    uint32_t pos = 0u;
    uint32_t dst_top = target_end - live;
    for (uint32_t i = 0u; i < cnt; i++) {
        sbpt_dval_t kd = kvs[i].key;
        if (mds_sb_key_is_local(kd) && sbpt_dval_ref_part(kd) == pid) {
            uint32_t off = sbpt_dval_ref_off(kd);
            uint32_t kl = sbpt_dval_ref_len(kd);
            if ((uint64_t)pos + (uint64_t)kl > (uint64_t)live) {
                free(tmp);
                return SBPT_ERR_CORRUPT;
            }
            if (kl > 0u && tmp)
                memcpy(tmp + pos, (const uint8_t*)pbase + off, kl);
            kvs[i].key = mds_sb_key_make_local(pid, dst_top + pos, kl);
            pos += kl;
        }
    }
    if (live > 0u && tmp)
        memcpy((uint8_t*)pbase + dst_top, tmp, live);
    free(tmp);
    ph->arena_end = target_end;
    ph->arena_top = dst_top;
    ph->arena_dead = 0u;
    mds_sb_dhdr(pbase)->used_bytes = target_end;
    sbpt_part_set_used(st, pid, target_end);
    return SBPT_OK;
}

static uint32_t mds_sb_pow2_fit(uint64_t need, uint32_t max_ps)
{
    uint32_t sz = SBPT_MIN_PART_SIZE;
    while (sz < max_ps && (uint64_t)sz < need)
        sz <<= 1;
    return sz;
}

static int mds_sb_rebuild_leaf_bloom(sbpt_store_t* st, const void* pbase, uint32_t pid,
    uint8_t* bloom_out, uint64_t* bloom64_out)
{
    const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
    const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
    uint32_t cnt = ph->count;
    memset(bloom_out, 0, MDS_SBPT_BLOOM_BYTES);
    uint64_t b64 = 0u;
    for (uint32_t i = 0u; i < cnt; i++) {
        uint64_t h = 0u;
        int rc = mds_sb_kv_key_hash(st, pbase, pid, ph, kvs[i].key, &h);
        if (rc != SBPT_OK)
            return rc;
        (void)mds_sb_bloom_add(bloom_out, h);
        b64 |= sbpt_bloom64_mask(h);
    }
    if (bloom64_out)
        *bloom64_out = b64;
    return SBPT_OK;
}

static int mds_sb_split_part(sbpt_store_t* st, uint32_t pslot)
{
    uint32_t np = mds_sb_sm_const(st)->num_parts;
    uint32_t psize = sbpt_store_part_size(st);
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK || pslot >= np)
        return SBPT_ERR_CORRUPT;
    uint32_t pid0 = rt.part_ids[pslot];

    // Reserve routing capacity (new slot + 2 fence keys) BEFORE allocating or mutating p0
    rc = mds_sb_rt_ensure(st, np + 1u, MDS_SBPT_FENCE_MAX * 2u);
    if (rc != SBPT_OK)
        return rc;

    uint32_t pid1 = SBPT_INVALID_ID;
    rc = sbpt_part_alloc(st, SBPT_PART_ACTIVE, &pid1);
    if (rc != SBPT_OK)
        return rc;

    void* p0 = NULL;
    void* p1 = NULL;
    rc = sbpt_part_acquire_rw(st, pid0, &p0);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, pid1);
        return rc;
    }
    if (!mds_sb_part_valid(st, pid0, p0) || !sbpt_store_part_entry(st, pid0) || !sbpt_store_part_entry(st, pid1)) {
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return SBPT_ERR_CORRUPT;
    }

    mds_sbpt_phdr_t* h0 = mds_sb_phdr(p0);
    mds_sbpt_kv_t* kvs0 = mds_sb_kvs(p0);
    uint32_t cnt0 = h0->count;
    uint32_t left = cnt0 / 2u;
    uint32_t right = cnt0 - left;
    if (left == 0u || right == 0u) {
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return SBPT_ERR_CORRUPT;
    }

    // Pre-validate all local refs and extract both fence prefixes BEFORE mutating p0 or idx.mds
    uint64_t inl_l = 0u, inl_r = 0u;
    uint32_t atop0 = h0->arena_top;
    uint32_t aend0 = h0->arena_end;
    for (uint32_t i = 0u; i < cnt0; i++) {
        sbpt_dval_t kd = kvs0[i].key;
        if (mds_sb_key_is_local(kd) && sbpt_dval_ref_part(kd) == pid0) {
            uint32_t off = sbpt_dval_ref_off(kd);
            uint32_t kl = sbpt_dval_ref_len(kd);
            if (off < atop0 || (uint64_t)off + (uint64_t)kl > (uint64_t)aend0) {
                sbpt_part_release_rw(st, pid0, 0);
                (void)sbpt_part_free(st, pid1);
                return SBPT_ERR_CORRUPT;
            }
            if (i < left)
                inl_l += kl;
            else
                inl_r += kl;
        }
    }
    if (inl_l + inl_r > (uint64_t)(aend0 - atop0)) {
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return SBPT_ERR_CORRUPT;
    }
    uint64_t need_l = (uint64_t)MDS_SBPT_DATA_OFF + (uint64_t)left * sizeof(mds_sbpt_kv_t) + inl_l;
    uint64_t need_r = (uint64_t)MDS_SBPT_DATA_OFF + (uint64_t)right * sizeof(mds_sbpt_kv_t) + inl_r;
    if (need_l > (uint64_t)psize || need_r > (uint64_t)psize) {
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return SBPT_ERR_CORRUPT;
    }
    mds_sb_fence_tmp_t f0, f1;
    rc = mds_sb_extract_fence(st, p0, pid0, kvs0[left - 1u].key, &f0);
    if (rc == SBPT_OK)
        rc = mds_sb_extract_fence(st, p0, pid0, kvs0[cnt0 - 1u].key, &f1);
    if (rc != SBPT_OK) {
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return rc;
    }
    // Pre-build both leaf blooms into stack buffers BEFORE mutating p0/idx.mds
    uint8_t bloom0[MDS_SBPT_BLOOM_BYTES];
    uint8_t bloom1[MDS_SBPT_BLOOM_BYTES];
    memset(bloom0, 0, sizeof(bloom0));
    memset(bloom1, 0, sizeof(bloom1));
    uint64_t b64_0 = 0u, b64_1 = 0u;
    for (uint32_t i = 0u; i < cnt0; i++) {
        uint64_t kh = 0u;
        rc = mds_sb_kv_key_hash(st, p0, pid0, h0, kvs0[i].key, &kh);
        if (rc != SBPT_OK) {
            sbpt_part_release_rw(st, pid0, 0);
            (void)sbpt_part_free(st, pid1);
            return rc;
        }
        if (i < left) {
            (void)mds_sb_bloom_add(bloom0, kh);
            b64_0 |= sbpt_bloom64_mask(kh);
        } else {
            (void)mds_sb_bloom_add(bloom1, kh);
            b64_1 |= sbpt_bloom64_mask(kh);
        }
    }

    rc = sbpt_part_acquire_rw(st, pid1, &p1);
    if (rc != SBPT_OK) {
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return rc;
    }

    uint32_t end_l = mds_sb_pow2_fit(need_l, psize);
    uint32_t end_r = mds_sb_pow2_fit(need_r, psize);

    // Populate p1 from right half BEFORE repacking p0
    mds_sb_init_part(st, p1, pid1, end_r);
    mds_sbpt_phdr_t* h1 = mds_sb_phdr(p1);
    mds_sbpt_kv_t* kvs1 = mds_sb_kvs(p1);
    uint32_t top1 = h1->arena_end;
    uint32_t kvs1_end = (uint32_t)((uint64_t)MDS_SBPT_DATA_OFF + (uint64_t)right * sizeof(mds_sbpt_kv_t));
    for (uint32_t i = 0u; i < right; i++) {
        mds_sbpt_kv_t kv = kvs0[left + i];
        if (mds_sb_key_is_local(kv.key) && sbpt_dval_ref_part(kv.key) == pid0) {
            uint32_t off = sbpt_dval_ref_off(kv.key);
            uint32_t kl = sbpt_dval_ref_len(kv.key);
            if (top1 < kvs1_end + kl) {
                sbpt_part_release_rw(st, pid1, 0);
                sbpt_part_release_rw(st, pid0, 0);
                (void)sbpt_part_free(st, pid1);
                return SBPT_ERR_CORRUPT;
            }
            top1 -= kl;
            if (kl > 0u)
                memcpy((uint8_t*)p1 + top1, (const uint8_t*)p0 + off, kl);
            kv.key = mds_sb_key_make_local(pid1, top1, kl);
        }
        kvs1[i] = kv;
    }
    h1->count = right;
    h1->arena_top = top1;
    h1->arena_dead = 0u;

    // Truncate p0 to left half and repack its inline arena tightly
    h0->count = left;
    rc = mds_sb_leaf_repack_arena(st, p0, pid0, end_l);
    if (rc != SBPT_OK) {
        h0->count = cnt0;
        sbpt_part_release_rw(st, pid1, 0);
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return rc;
    }

    // Insert slot pslot + 1 in idx.mds routing (capacity already reserved above)
    rc = mds_sb_rt_get(st, &rt);
    if (rc != SBPT_OK) {
        sbpt_part_release_rw(st, pid1, 1);
        sbpt_part_release_rw(st, pid0, 1);
        return rc;
    }
    if (pslot + 1u < np) {
        size_t mv = (size_t)(np - pslot - 1u);
        memmove(&rt.max_pfx8[pslot + 2u], &rt.max_pfx8[pslot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.cum_count[pslot + 2u], &rt.cum_count[pslot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.part_ids[pslot + 2u], &rt.part_ids[pslot + 1u], mv * sizeof(uint32_t));
        memmove(&rt.fence_off[pslot + 2u], &rt.fence_off[pslot + 1u], mv * sizeof(uint32_t));
        memmove(&rt.fence_len[pslot + 2u], &rt.fence_len[pslot + 1u], mv * sizeof(uint16_t));
        memmove(&rt.fence_flags[pslot + 2u], &rt.fence_flags[pslot + 1u], mv * sizeof(uint8_t));
        memmove(rt.blooms + (size_t)(pslot + 2u) * MDS_SBPT_BLOOM_BYTES,
            rt.blooms + (size_t)(pslot + 1u) * MDS_SBPT_BLOOM_BYTES, mv * MDS_SBPT_BLOOM_BYTES);
    }
    rt.max_pfx8[pslot + 1u] = 0u;
    rt.part_ids[pslot + 1u] = pid1;
    rt.fence_off[pslot + 1u] = 0u;
    rt.fence_len[pslot + 1u] = 0u;
    rt.fence_flags[pslot + 1u] = 0u;
    rt.hdr->num_parts = np + 1u;
    mds_sb_sm(st)->num_parts = np + 1u;

    memcpy(rt.blooms + (size_t)pslot * MDS_SBPT_BLOOM_BYTES, bloom0, MDS_SBPT_BLOOM_BYTES);
    memcpy(rt.blooms + (size_t)(pslot + 1u) * MDS_SBPT_BLOOM_BYTES, bloom1, MDS_SBPT_BLOOM_BYTES);

    uint64_t prev_cum = (pslot > 0u) ? rt.cum_count[pslot - 1u] : 0u;
    rt.cum_count[pslot] = prev_cum + left;
    rt.cum_count[pslot + 1u] = prev_cum + left + right;

    mds_sb_dhdr(p0)->item_count = left;
    mds_sb_dhdr(p0)->bloom64 = b64_0;
    mds_sb_dhdr(p1)->item_count = right;
    mds_sb_dhdr(p1)->bloom64 = b64_1;

    sbpt_part_entry_t* pe0 = sbpt_store_part_entry(st, pid0);
    sbpt_part_entry_t* pe1 = sbpt_store_part_entry(st, pid1);
    if (pe0) {
        pe0->item_count = left;
        pe0->bloom64 = b64_0;
        pe0->flags |= SBPT_PART_HAS_BLOOM;
        sbpt_store_mark_part_meta_dirty(st, pid0);
    }
    if (pe1) {
        pe1->item_count = right;
        pe1->bloom64 = b64_1;
        pe1->flags |= SBPT_PART_HAS_BLOOM;
        sbpt_store_mark_part_meta_dirty(st, pid1);
    }

    rc = mds_sb_rt_set_fence_tmp(st, pslot, &f0);
    if (rc == SBPT_OK)
        rc = mds_sb_rt_set_fence_tmp(st, pslot + 1u, &f1);

    sbpt_part_release_rw(st, pid1, 1);
    sbpt_part_release_rw(st, pid0, 1);
    if (mds_sb_rt_get(st, &rt) == SBPT_OK)
        sbpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    return rc;
}

int mds_sbpt_init(sbpt_store_t* st)
{
    if (!st)
        return SBPT_ERR_INVALID;
    mds_sbpt_smeta_t* sm = mds_sb_sm(st);
    if (sm->magic == MDS_SBPT_MAGIC)
        return SBPT_OK;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;

    uint32_t pid = SBPT_INVALID_ID;
    int rc = sbpt_part_alloc(st, SBPT_PART_ACTIVE | SBPT_PART_HAS_BLOOM, &pid);
    if (rc != SBPT_OK)
        return rc;
    void* pbase = NULL;
    rc = sbpt_part_acquire_rw(st, pid, &pbase);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, pid);
        return rc;
    }
    mds_sb_init_part(st, pbase, pid, SBPT_MIN_PART_SIZE);
    sbpt_part_release_rw(st, pid, 1);

    mds_sb_rt_t lay;
    rc = mds_sb_rt_layout(4u, 1024u, &lay);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, pid);
        return rc;
    }
    rc = sbpt_store_routing_resize(st, lay.total_bytes);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, pid);
        return rc;
    }
    void* rbase = sbpt_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_sbpt_rt_hdr_t* rh = (mds_sbpt_rt_hdr_t*)rbase;
    rh->magic = MDS_SBPT_RT_MAGIC;
    rh->num_parts = 1u;
    rh->cap_parts = 4u;
    rh->arena_cap = 1024u;

    mds_sb_rt_t rt;
    rc = mds_sb_rt_bind(rbase, lay.total_bytes, &rt);
    if (rc != SBPT_OK)
        return rc;
    rt.part_ids[0] = pid;
    rt.cum_count[0] = 0u;

    sm = mds_sb_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_SBPT_MAGIC;
    sm->num_parts = 1u;
    sm->active_blob_part = SBPT_INVALID_ID;
    sbpt_store_mark_meta_dirty(st);
    return SBPT_OK;
}

int mds_sbpt_validate_open(const sbpt_store_t* st)
{
    if (!st)
        return SBPT_ERR_CORRUPT;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (sm->magic != MDS_SBPT_MAGIC || sm->num_parts == 0u || sm->flags != 0u)
        return SBPT_ERR_CORRUPT;
    mds_sb_rt_t rt;
    if (mds_sb_rt_get_const(st, &rt) != SBPT_OK)
        return SBPT_ERR_CORRUPT;
    if (rt.hdr->num_parts != sm->num_parts)
        return SBPT_ERR_CORRUPT;
    uint32_t pcnt = sbpt_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return SBPT_ERR_OOM;
    uint64_t prev_cum = 0u;
    uint64_t live_fence = 0u;
    uint64_t prev_pfx8 = 0u;
    int prev_valid = 0;
    for (uint32_t i = 0u; i < sm->num_parts; i++) {
        uint32_t pid = rt.part_ids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const sbpt_part_entry_t* pe = sbpt_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & SBPT_PART_FREE) != 0u) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        if (sm->num_parts > 1u && pe->item_count == 0u) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        if (rt.cum_count[i] < prev_cum || rt.cum_count[i] - prev_cum != (uint64_t)pe->item_count) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        prev_cum = rt.cum_count[i];
        uint8_t ff = rt.fence_flags[i];
        if ((ff & ~(uint8_t)(MDS_SBPT_FENCE_VALID | MDS_SBPT_FENCE_TRUNC)) != 0u) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        int has_items = (pe->item_count > 0u);
        int has_fence = ((ff & MDS_SBPT_FENCE_VALID) != 0u);
        if (has_items != has_fence) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        if (has_fence) {
            uint32_t fl = rt.fence_len[i];
            if (fl > MDS_SBPT_FENCE_MAX
                || ((ff & MDS_SBPT_FENCE_TRUNC) != 0u && fl != MDS_SBPT_FENCE_MAX)
                || (uint64_t)rt.fence_off[i] + (uint64_t)fl > (uint64_t)rt.hdr->arena_used) {
                free(seen);
                return SBPT_ERR_CORRUPT;
            }
            if (prev_valid && rt.max_pfx8[i] < prev_pfx8) {
                free(seen);
                return SBPT_ERR_CORRUPT;
            }
            prev_pfx8 = rt.max_pfx8[i];
            prev_valid = 1;
            live_fence += fl;
        }
    }
    free(seen);
    if (live_fence > (uint64_t)(rt.hdr->arena_used - rt.hdr->arena_dead))
        return SBPT_ERR_CORRUPT;
    if (prev_cum != sm->size)
        return SBPT_ERR_CORRUPT;
    return SBPT_OK;
}

uint64_t mds_sbpt_size(const sbpt_store_t* st)
{
    return st ? mds_sb_sm_const(st)->size : 0u;
}

uint32_t* mds_sbpt_blob_part_ptr(sbpt_store_t* st)
{
    return &mds_sb_sm(st)->active_blob_part;
}

int mds_sbpt_set(sbpt_store_t* st, const char* key, size_t klen, sbpt_dval_t val, int* out_replaced)
{
    if (!st || (!key && klen > 0u))
        return SBPT_ERR_INVALID;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    if (out_replaced)
        *out_replaced = 0;

    uint32_t psize = sbpt_store_part_size(st);
    uint32_t inl_need = (klen > SBPT_VAL_INLINE_MAX && klen <= MDS_SBPT_INLINE_KEY_MAX) ? (uint32_t)klen : 0u;

    for (int attempt = 0; attempt < 8; attempt++) {
        mds_sb_rt_t rt;
        int rc = mds_sb_rt_get(st, &rt);
        if (rc != SBPT_OK)
            return rc;
        uint32_t pslot = 0u;
        rc = mds_sb_find_part_rt(st, &rt, key, klen, &pslot);
        if (rc != SBPT_OK)
            return rc;
        if (pslot >= rt.hdr->num_parts)
            return SBPT_ERR_CORRUPT;
        uint32_t pid = rt.part_ids[pslot];
        void* pbase = NULL;
        rc = sbpt_part_acquire_rw(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_rw(st, pid, 0);
            return SBPT_ERR_CORRUPT;
        }
        mds_sbpt_phdr_t* ph = mds_sb_phdr(pbase);
        mds_sbpt_kv_t* kvs = mds_sb_kvs(pbase);
        uint32_t cnt = ph->count;
        uint32_t idx = mds_sb_lower_bound(st, pbase, pid, ph, kvs, cnt, key, klen);
        if (idx < cnt && mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[idx].key, key, klen) == 0) {
            if (out_replaced)
                *out_replaced = 1;
            sbpt_dval_t old_v = kvs[idx].val;
            kvs[idx].val = val;
            sbpt_part_release_rw(st, pid, 1);
            if (sbpt_dval_is_ref(old_v) && (old_v.lo != val.lo || old_v.hi != val.hi))
                sbpt_dval_release(st, old_v);
            return SBPT_OK;
        }

        // Ensure leaf has room for new entry + inline key: repack dead arena -> grow arena_end -> split
        int leaf_dirty = 0;
        uint64_t need_end = (uint64_t)MDS_SBPT_DATA_OFF + (uint64_t)(cnt + 1u) * sizeof(mds_sbpt_kv_t) + inl_need;
        if (need_end > (uint64_t)ph->arena_top) {
            if (ph->arena_dead > 0u) {
                rc = mds_sb_leaf_repack_arena(st, pbase, pid, ph->arena_end);
                if (rc == SBPT_OK) {
                    leaf_dirty = 1;
                } else if (rc != SBPT_ERR_FULL) {
                    sbpt_part_release_rw(st, pid, leaf_dirty);
                    return rc;
                }
            }
            if (need_end > (uint64_t)ph->arena_top && ph->arena_end < psize) {
                uint32_t new_end = ph->arena_end << 1;
                if (new_end > psize)
                    new_end = psize;
                uint32_t delta = new_end - ph->arena_end;
                uint32_t tail_bytes = ph->arena_end - ph->arena_top;
                if (tail_bytes > 0u)
                    memmove((uint8_t*)pbase + ph->arena_top + delta, (uint8_t*)pbase + ph->arena_top, tail_bytes);
                for (uint32_t i = 0u; i < cnt; i++) {
                    if (mds_sb_key_is_local(kvs[i].key) && sbpt_dval_ref_part(kvs[i].key) == pid) {
                        kvs[i].key = mds_sb_key_make_local(pid,
                            sbpt_dval_ref_off(kvs[i].key) + delta, sbpt_dval_ref_len(kvs[i].key));
                    }
                }
                ph->arena_end = new_end;
                ph->arena_top += delta;
                mds_sb_dhdr(pbase)->used_bytes = new_end;
                sbpt_part_set_used(st, pid, new_end);
                leaf_dirty = 1;
            }
            if (need_end > (uint64_t)ph->arena_top) {
                sbpt_part_release_rw(st, pid, leaf_dirty);
                rc = mds_sb_split_part(st, pslot);
                if (rc != SBPT_OK)
                    return rc;
                continue;
            }
        }

        // Pre-reserve fence arena space BEFORE mutating leaf when inserting a new max key
        int is_new_max = (idx == cnt);
        if (is_new_max) {
            uint32_t fneed = klen > MDS_SBPT_FENCE_MAX ? MDS_SBPT_FENCE_MAX : (uint32_t)klen;
            rc = mds_sb_rt_ensure(st, mds_sb_sm_const(st)->num_parts, fneed);
            if (rc != SBPT_OK) {
                sbpt_part_release_rw(st, pid, leaf_dirty);
                return rc;
            }
        }

        sbpt_dval_t kd = sbpt_dval_undef();
        if (klen <= SBPT_VAL_INLINE_MAX) {
            kd = sbpt_dval_make_inline_str(key, klen);
        } else if (inl_need > 0u) {
            ph->arena_top -= inl_need;
            memcpy((uint8_t*)pbase + ph->arena_top, key, inl_need);
            kd = mds_sb_key_make_local(pid, ph->arena_top, inl_need);
        } else {
            sbpt_part_release_rw(st, pid, leaf_dirty);
            rc = sbpt_dval_make_str(st, &mds_sb_sm(st)->active_blob_part, key, klen, &kd);
            if (rc != SBPT_OK)
                return rc;
            rc = sbpt_part_acquire_rw(st, pid, &pbase);
            if (rc != SBPT_OK) {
                sbpt_dval_release(st, kd);
                return rc;
            }
            if (!mds_sb_part_valid(st, pid, pbase)) {
                sbpt_part_release_rw(st, pid, 0);
                sbpt_dval_release(st, kd);
                return SBPT_ERR_CORRUPT;
            }
            ph = mds_sb_phdr(pbase);
            kvs = mds_sb_kvs(pbase);
            cnt = ph->count;
        }

        if (idx < cnt)
            memmove(&kvs[idx + 1u], &kvs[idx], (size_t)(cnt - idx) * sizeof(mds_sbpt_kv_t));
        kvs[idx].key = kd;
        kvs[idx].val = val;
        uint32_t new_cnt = cnt + 1u;
        ph->count = new_cnt;

        uint64_t kh = sbpt_hash_bytes(key, klen);
        sbpt_dpart_hdr_t* dh = mds_sb_dhdr(pbase);
        dh->item_count = new_cnt;
        dh->bloom64 |= sbpt_bloom64_mask(kh);
        uint64_t b64 = dh->bloom64;
        sbpt_part_release_rw(st, pid, 1);

        int is_disk = sbpt_store_is_disk(st);
        sbpt_part_entry_t* pe = sbpt_store_part_entry(st, pid);
        if (pe) {
            pe->item_count = new_cnt;
            pe->bloom64 = b64;
            pe->flags |= SBPT_PART_HAS_BLOOM;
            if (is_disk)
                sbpt_store_mark_part_meta_dirty(st, pid);
        }

        if (mds_sb_rt_get(st, &rt) == SBPT_OK) {
            uint32_t np = rt.hdr->num_parts;
            size_t boff = mds_sb_bloom_add(rt.blooms + (size_t)pslot * MDS_SBPT_BLOOM_BYTES, kh);
            for (uint32_t i = pslot; i < np; i++)
                rt.cum_count[i]++;
            if (is_disk) {
                sbpt_store_mark_routing_dirty(st, rt.off_blooms + (size_t)pslot * MDS_SBPT_BLOOM_BYTES + boff, 64u);
                sbpt_store_mark_routing_dirty(st, rt.off_cum + (size_t)pslot * sizeof(uint64_t),
                    (size_t)(np - pslot) * sizeof(uint64_t));
            }
        }
        mds_sb_sm(st)->size++;
        if (is_new_max) {
            rc = mds_sb_rt_set_fence_raw(st, pslot, key, klen);
            if (rc != SBPT_OK)
                return rc;
        }
        return SBPT_OK;
    }
    return SBPT_ERR_FULL;
}

int mds_sbpt_get(sbpt_store_t* st, const char* key, size_t klen, sbpt_dval_t* out_val, int* out_found)
{
    if (!st || (!key && klen > 0u) || !out_found)
        return SBPT_ERR_INVALID;
    *out_found = 0;
    if (mds_sb_sm_const(st)->size == 0u)
        return SBPT_OK;

    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t pslot = 0u;
    rc = mds_sb_find_part_rt(st, &rt, key, klen, &pslot);
    if (rc != SBPT_OK)
        return rc;
    if (pslot >= rt.hdr->num_parts)
        return SBPT_ERR_CORRUPT;

    // 1-cache-line Split-Block Bloom skip in idx.mds -> 0 data-partition touches on ~98% of absent keys!
    uint64_t kh = sbpt_hash_bytes(key, klen);
    if (!mds_sb_bloom_may(rt.blooms + (size_t)pslot * MDS_SBPT_BLOOM_BYTES, kh))
        return SBPT_OK;

    uint32_t pid = rt.part_ids[pslot];
    const void* pbase = NULL;
    rc = sbpt_part_acquire_ro(st, pid, &pbase);
    if (rc != SBPT_OK)
        return rc;
    if (!mds_sb_part_valid(st, pid, pbase)) {
        sbpt_part_release_ro(st, pid);
        return SBPT_ERR_CORRUPT;
    }
    const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
    const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
    uint32_t cnt = ph->count;
    uint32_t idx = mds_sb_lower_bound(st, pbase, pid, ph, kvs, cnt, key, klen);
    if (idx < cnt && mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[idx].key, key, klen) == 0) {
        if (out_val)
            *out_val = kvs[idx].val;
        *out_found = 1;
    }
    sbpt_part_release_ro(st, pid);
    return SBPT_OK;
}

int mds_sbpt_del(sbpt_store_t* st, const char* key, size_t klen, int* out_existed)
{
    if (!st || (!key && klen > 0u) || !out_existed)
        return SBPT_ERR_INVALID;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    *out_existed = 0;
    if (mds_sb_sm_const(st)->size == 0u)
        return SBPT_OK;

    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t pslot = 0u;
    rc = mds_sb_find_part_rt(st, &rt, key, klen, &pslot);
    if (rc != SBPT_OK)
        return rc;
    if (pslot >= rt.hdr->num_parts)
        return SBPT_ERR_CORRUPT;

    uint64_t kh = sbpt_hash_bytes(key, klen);
    if (!mds_sb_bloom_may(rt.blooms + (size_t)pslot * MDS_SBPT_BLOOM_BYTES, kh))
        return SBPT_OK;

    uint32_t pid = rt.part_ids[pslot];
    void* pbase = NULL;
    rc = sbpt_part_acquire_rw(st, pid, &pbase);
    if (rc != SBPT_OK)
        return rc;
    if (!mds_sb_part_valid(st, pid, pbase)) {
        sbpt_part_release_rw(st, pid, 0);
        return SBPT_ERR_CORRUPT;
    }
    mds_sbpt_phdr_t* ph = mds_sb_phdr(pbase);
    mds_sbpt_kv_t* kvs = mds_sb_kvs(pbase);
    uint32_t cnt = ph->count;
    uint32_t idx = mds_sb_lower_bound(st, pbase, pid, ph, kvs, cnt, key, klen);
    if (idx >= cnt || mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[idx].key, key, klen) != 0) {
        sbpt_part_release_rw(st, pid, 0);
        return SBPT_OK;
    }

    int deleted_max = (idx + 1u == cnt);
    mds_sb_fence_tmp_t repl_fence;
    if (deleted_max && cnt > 1u) {
        rc = mds_sb_extract_fence(st, pbase, pid, kvs[cnt - 2u].key, &repl_fence);
        if (rc != SBPT_OK) {
            sbpt_part_release_rw(st, pid, 0);
            return rc;
        }
        rc = mds_sb_rt_ensure(st, mds_sb_sm_const(st)->num_parts, repl_fence.store_len);
        if (rc != SBPT_OK) {
            sbpt_part_release_rw(st, pid, 0);
            return rc;
        }
    }
    sbpt_dval_t old_k = kvs[idx].key;
    sbpt_dval_t old_v = kvs[idx].val;
    int old_k_local = (mds_sb_key_is_local(old_k) && sbpt_dval_ref_part(old_k) == pid);
    if (old_k_local)
        ph->arena_dead += sbpt_dval_ref_len(old_k);
    if (idx + 1u < cnt)
        memmove(&kvs[idx], &kvs[idx + 1u], (size_t)(cnt - idx - 1u) * sizeof(mds_sbpt_kv_t));
    uint32_t rem_cnt = cnt - 1u;
    ph->count = rem_cnt;
    mds_sb_dhdr(pbase)->item_count = rem_cnt;
    if (rem_cnt == 0u) {
        ph->arena_top = ph->arena_end;
        ph->arena_dead = 0u;
        mds_sb_dhdr(pbase)->bloom64 = 0u;
    }

    sbpt_part_release_rw(st, pid, 1);

    sbpt_part_entry_t* pe = sbpt_store_part_entry(st, pid);
    if (pe) {
        pe->item_count = rem_cnt;
        if (rem_cnt == 0u)
            pe->bloom64 = 0u;
        sbpt_store_mark_part_meta_dirty(st, pid);
    }

    mds_sbpt_smeta_t* sm = mds_sb_sm(st);
    if (sm->size > 0u)
        sm->size--;

    int fence_rc = SBPT_OK;
    if (deleted_max && rem_cnt > 0u)
        fence_rc = mds_sb_rt_set_fence_tmp(st, pslot, &repl_fence);

    if (mds_sb_rt_get(st, &rt) == SBPT_OK) {
        uint32_t np = rt.hdr->num_parts;
        if (rem_cnt == 0u && np > 1u) {
            if (rt.fence_flags[pslot] & MDS_SBPT_FENCE_VALID)
                rt.hdr->arena_dead += rt.fence_len[pslot];
            if (pslot + 1u < np) {
                size_t mv = (size_t)(np - pslot - 1u);
                memmove(&rt.max_pfx8[pslot], &rt.max_pfx8[pslot + 1u], mv * sizeof(uint64_t));
                memmove(&rt.cum_count[pslot], &rt.cum_count[pslot + 1u], mv * sizeof(uint64_t));
                memmove(&rt.part_ids[pslot], &rt.part_ids[pslot + 1u], mv * sizeof(uint32_t));
                memmove(&rt.fence_off[pslot], &rt.fence_off[pslot + 1u], mv * sizeof(uint32_t));
                memmove(&rt.fence_len[pslot], &rt.fence_len[pslot + 1u], mv * sizeof(uint16_t));
                memmove(&rt.fence_flags[pslot], &rt.fence_flags[pslot + 1u], mv * sizeof(uint8_t));
                memmove(rt.blooms + (size_t)pslot * MDS_SBPT_BLOOM_BYTES,
                    rt.blooms + (size_t)(pslot + 1u) * MDS_SBPT_BLOOM_BYTES, mv * MDS_SBPT_BLOOM_BYTES);
            }
            np--;
            rt.hdr->num_parts = np;
            sm->num_parts = np;
            for (uint32_t i = pslot; i < np; i++)
                rt.cum_count[i]--;
            (void)sbpt_part_free(st, pid);
            sbpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
        } else {
            if (rem_cnt == 0u) {
                if (rt.fence_flags[pslot] & MDS_SBPT_FENCE_VALID)
                    rt.hdr->arena_dead += rt.fence_len[pslot];
                rt.max_pfx8[pslot] = 0u;
                rt.fence_off[pslot] = 0u;
                rt.fence_len[pslot] = 0u;
                rt.fence_flags[pslot] = 0u;
                memset(rt.blooms + (size_t)pslot * MDS_SBPT_BLOOM_BYTES, 0, MDS_SBPT_BLOOM_BYTES);
                for (uint32_t i = pslot; i < np; i++)
                    rt.cum_count[i]--;
                sbpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
            } else {
                for (uint32_t i = pslot; i < np; i++)
                    rt.cum_count[i]--;
                sbpt_store_mark_routing_dirty(st, rt.off_cum + (size_t)pslot * sizeof(uint64_t),
                    (size_t)(np - pslot) * sizeof(uint64_t));
            }
        }
    }

    if (sbpt_dval_is_ref(old_k) && !mds_sb_key_is_local(old_k))
        sbpt_dval_release(st, old_k);
    if (sbpt_dval_is_ref(old_v))
        sbpt_dval_release(st, old_v);
    *out_existed = 1;
    return fence_rc;
}

int mds_sbpt_clear(sbpt_store_t* st)
{
    if (!st)
        return SBPT_ERR_INVALID;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    uint32_t pc = sbpt_store_part_count(st);
    for (uint32_t p = 0u; p < pc; p++)
        (void)sbpt_part_free(st, p);
    sbpt_store_val_discard_retired(st);
    memset(mds_sb_sm(st), 0, sizeof(mds_sbpt_smeta_t));
    return mds_sbpt_init(st);
}

int mds_sbpt_first(sbpt_store_t* st, sbpt_dval_t* out_key, sbpt_dval_t* out_val, int* out_found)
{
    *out_found = 0;
    if (mds_sb_sm_const(st)->size == 0u)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    for (uint32_t p = 0u; p < rt.hdr->num_parts; p++) {
        uint64_t prev = p ? rt.cum_count[p - 1u] : 0u;
        if (rt.cum_count[p] == prev)
            continue;
        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = sbpt_part_acquire_ro(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_ro(st, pid);
            return SBPT_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        if (ph->count > 0u) {
            if (out_key)
                *out_key = kvs[0].key;
            if (out_val)
                *out_val = kvs[0].val;
            *out_found = 1;
        }
        sbpt_part_release_ro(st, pid);
        if (*out_found)
            return SBPT_OK;
    }
    return SBPT_OK;
}

int mds_sbpt_last(sbpt_store_t* st, sbpt_dval_t* out_key, sbpt_dval_t* out_val, int* out_found)
{
    *out_found = 0;
    if (mds_sb_sm_const(st)->size == 0u)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    for (uint32_t p = rt.hdr->num_parts; p-- > 0u;) {
        uint64_t prev = p ? rt.cum_count[p - 1u] : 0u;
        if (rt.cum_count[p] == prev)
            continue;
        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = sbpt_part_acquire_ro(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_ro(st, pid);
            return SBPT_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        if (ph->count > 0u) {
            if (out_key)
                *out_key = kvs[ph->count - 1u].key;
            if (out_val)
                *out_val = kvs[ph->count - 1u].val;
            *out_found = 1;
        }
        sbpt_part_release_ro(st, pid);
        if (*out_found)
            return SBPT_OK;
    }
    return SBPT_OK;
}

int mds_sbpt_floor(sbpt_store_t* st, const char* key, size_t klen, int strict, sbpt_dval_t* out_key, int* out_found)
{
    *out_found = 0;
    if (mds_sb_sm_const(st)->size == 0u)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t pslot = 0u;
    rc = mds_sb_find_part_rt(st, &rt, key, klen, &pslot);
    if (rc != SBPT_OK)
        return rc;
    for (uint32_t p = pslot + 1u; p-- > 0u;) {
        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = sbpt_part_acquire_ro(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_ro(st, pid);
            return SBPT_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        uint32_t cnt = ph->count;
        if (cnt > 0u) {
            uint32_t idx = (p == pslot) ? mds_sb_lower_bound(st, pbase, pid, ph, kvs, cnt, key, klen) : cnt;
            if (!strict && idx < cnt && mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[idx].key, key, klen) == 0) {
                *out_key = kvs[idx].key;
                *out_found = 1;
                sbpt_part_release_ro(st, pid);
                return SBPT_OK;
            }
            if (idx > 0u) {
                *out_key = kvs[idx - 1u].key;
                *out_found = 1;
                sbpt_part_release_ro(st, pid);
                return SBPT_OK;
            }
        }
        sbpt_part_release_ro(st, pid);
    }
    return SBPT_OK;
}

int mds_sbpt_ceil(sbpt_store_t* st, const char* key, size_t klen, int strict, sbpt_dval_t* out_key, int* out_found)
{
    *out_found = 0;
    if (mds_sb_sm_const(st)->size == 0u)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t pslot = 0u;
    rc = mds_sb_find_part_rt(st, &rt, key, klen, &pslot);
    if (rc != SBPT_OK)
        return rc;
    for (uint32_t p = pslot; p < rt.hdr->num_parts; p++) {
        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = sbpt_part_acquire_ro(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_ro(st, pid);
            return SBPT_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        uint32_t cnt = ph->count;
        if (cnt > 0u) {
            uint32_t idx = (p == pslot) ? mds_sb_lower_bound(st, pbase, pid, ph, kvs, cnt, key, klen) : 0u;
            if (strict && idx < cnt && mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[idx].key, key, klen) == 0)
                idx++;
            if (idx < cnt) {
                *out_key = kvs[idx].key;
                *out_found = 1;
                sbpt_part_release_ro(st, pid);
                return SBPT_OK;
            }
        }
        sbpt_part_release_ro(st, pid);
    }
    return SBPT_OK;
}

int mds_sbpt_rank(sbpt_store_t* st, const char* key, size_t klen, uint64_t* out_rank)
{
    *out_rank = 0u;
    if (mds_sb_sm_const(st)->size == 0u)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t pslot = 0u;
    rc = mds_sb_find_part_rt(st, &rt, key, klen, &pslot);
    if (rc != SBPT_OK)
        return rc;
    if (pslot >= rt.hdr->num_parts)
        return SBPT_ERR_CORRUPT;
    uint64_t rank = pslot ? rt.cum_count[pslot - 1u] : 0u;
    uint32_t pid = rt.part_ids[pslot];
    const void* pbase = NULL;
    rc = sbpt_part_acquire_ro(st, pid, &pbase);
    if (rc != SBPT_OK)
        return rc;
    if (!mds_sb_part_valid(st, pid, pbase)) {
        sbpt_part_release_ro(st, pid);
        return SBPT_ERR_CORRUPT;
    }
    const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
    rank += mds_sb_lower_bound(st, pbase, pid, ph, mds_sb_kvs_const(pbase), ph->count, key, klen);
    sbpt_part_release_ro(st, pid);
    *out_rank = rank;
    return SBPT_OK;
}

int mds_sbpt_at(sbpt_store_t* st, uint64_t idx, sbpt_dval_t* out_key, sbpt_dval_t* out_val, int* out_found)
{
    *out_found = 0;
    if (idx >= mds_sb_sm_const(st)->size)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->num_parts == 0u)
        return SBPT_ERR_CORRUPT;
    // O(log P) binary search over cum_count[] in idx.mds (0 part_entry scans!)
    uint32_t lo = 0u, hi = rt.hdr->num_parts - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (rt.cum_count[mid] <= idx)
            lo = mid + 1u;
        else
            hi = mid;
    }
    uint64_t prev = lo ? rt.cum_count[lo - 1u] : 0u;
    uint64_t rem = idx - prev;
    uint32_t pid = rt.part_ids[lo];
    const void* pbase = NULL;
    rc = sbpt_part_acquire_ro(st, pid, &pbase);
    if (rc != SBPT_OK)
        return rc;
    const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
    if (!mds_sb_part_valid(st, pid, pbase) || rem >= ph->count) {
        sbpt_part_release_ro(st, pid);
        return SBPT_ERR_CORRUPT;
    }
    const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
    if (out_key)
        *out_key = kvs[rem].key;
    if (out_val)
        *out_val = kvs[rem].val;
    sbpt_part_release_ro(st, pid);
    *out_found = 1;
    return SBPT_OK;
}

static int mds_sb_push_item(mds_sbpt_kv_t** arr, size_t* n, size_t* cap, const mds_sbpt_kv_t* item)
{
    if (*n == *cap) {
        size_t nc = *cap ? (*cap << 1) : 32u;
        if (nc > SIZE_MAX / sizeof(mds_sbpt_kv_t))
            return SBPT_ERR_OOM;
        mds_sbpt_kv_t* na = *arr ? (mds_sbpt_kv_t*)realloc(*arr, nc * sizeof(mds_sbpt_kv_t))
                                 : (mds_sbpt_kv_t*)malloc(nc * sizeof(mds_sbpt_kv_t));
        if (!na)
            return SBPT_ERR_OOM;
        *arr = na;
        *cap = nc;
    }
    (*arr)[(*n)++] = *item;
    return SBPT_OK;
}

int mds_sbpt_range(sbpt_store_t* st, int has_lo, const char* lo, size_t lo_len,
    int has_hi, const char* hi, size_t hi_len, int reverse, size_t limit,
    mds_sbpt_kv_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    if (mds_sb_sm_const(st)->size == 0u || limit == 0u)
        return SBPT_OK;
    if (has_lo && has_hi && mds_bytes_cmp(lo, lo_len, hi, hi_len) > 0)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t np = rt.hdr->num_parts;
    mds_sbpt_kv_t* arr = NULL;
    size_t n = 0u, cap = 0u;

    if (!reverse) {
        uint32_t start_p = 0u;
        if (has_lo) {
            rc = mds_sb_find_part_rt(st, &rt, lo, lo_len, &start_p);
            if (rc != SBPT_OK)
                return rc;
        }
        for (uint32_t p = start_p; p < np && n < limit; p++) {
            uint32_t pid = rt.part_ids[p];
            const void* pbase = NULL;
            rc = sbpt_part_acquire_ro(st, pid, &pbase);
            if (rc != SBPT_OK) {
                free(arr);
                return rc;
            }
            if (!mds_sb_part_valid(st, pid, pbase)) {
                sbpt_part_release_ro(st, pid);
                free(arr);
                return SBPT_ERR_CORRUPT;
            }
            const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
            const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
            uint32_t cnt = ph->count;
            uint32_t i = (has_lo && p == start_p) ? mds_sb_lower_bound(st, pbase, pid, ph, kvs, cnt, lo, lo_len) : 0u;
            int stop = 0;
            for (; i < cnt && n < limit; i++) {
                if (has_hi && mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[i].key, hi, hi_len) > 0) {
                    stop = 1;
                    break;
                }
                if (mds_sb_push_item(&arr, &n, &cap, &kvs[i]) != SBPT_OK) {
                    sbpt_part_release_ro(st, pid);
                    free(arr);
                    return SBPT_ERR_OOM;
                }
            }
            sbpt_part_release_ro(st, pid);
            if (stop)
                break;
        }
    } else {
        uint32_t end_p = np - 1u;
        if (has_hi) {
            rc = mds_sb_find_part_rt(st, &rt, hi, hi_len, &end_p);
            if (rc != SBPT_OK)
                return rc;
        }
        for (uint32_t p = end_p + 1u; p-- > 0u && n < limit;) {
            uint32_t pid = rt.part_ids[p];
            const void* pbase = NULL;
            rc = sbpt_part_acquire_ro(st, pid, &pbase);
            if (rc != SBPT_OK) {
                free(arr);
                return rc;
            }
            if (!mds_sb_part_valid(st, pid, pbase)) {
                sbpt_part_release_ro(st, pid);
                free(arr);
                return SBPT_ERR_CORRUPT;
            }
            const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
            const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
            uint32_t cnt = ph->count;
            int stop = 0;
            for (uint32_t i = cnt; i-- > 0u && n < limit;) {
                if (has_hi && mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[i].key, hi, hi_len) > 0)
                    continue;
                if (has_lo && mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[i].key, lo, lo_len) < 0) {
                    stop = 1;
                    break;
                }
                if (mds_sb_push_item(&arr, &n, &cap, &kvs[i]) != SBPT_OK) {
                    sbpt_part_release_ro(st, pid);
                    free(arr);
                    return SBPT_ERR_OOM;
                }
            }
            sbpt_part_release_ro(st, pid);
            if (stop)
                break;
        }
    }
    *out_items = arr;
    *out_n = n;
    return SBPT_OK;
}

int mds_sbpt_prefix(sbpt_store_t* st, const char* pfx, size_t pfx_len, size_t limit,
    mds_sbpt_kv_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    if (mds_sb_sm_const(st)->size == 0u || limit == 0u)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t start_p = 0u;
    rc = mds_sb_find_part_rt(st, &rt, pfx, pfx_len, &start_p);
    if (rc != SBPT_OK)
        return rc;
    uint32_t np = rt.hdr->num_parts;
    mds_sbpt_kv_t* arr = NULL;
    size_t n = 0u, cap = 0u;
    for (uint32_t p = start_p; p < np && n < limit; p++) {
        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = sbpt_part_acquire_ro(st, pid, &pbase);
        if (rc != SBPT_OK) {
            free(arr);
            return rc;
        }
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_ro(st, pid);
            free(arr);
            return SBPT_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        uint32_t cnt = ph->count;
        uint32_t i = (p == start_p) ? mds_sb_lower_bound(st, pbase, pid, ph, kvs, cnt, pfx, pfx_len) : 0u;
        int stop = 0;
        for (; i < cnt && n < limit; i++) {
            if (!mds_sb_kv_starts_with(st, pbase, pid, ph, kvs[i].key, pfx, pfx_len)) {
                stop = 1;
                break;
            }
            if (mds_sb_push_item(&arr, &n, &cap, &kvs[i]) != SBPT_OK) {
                sbpt_part_release_ro(st, pid);
                free(arr);
                return SBPT_ERR_OOM;
            }
        }
        sbpt_part_release_ro(st, pid);
        if (stop)
            break;
    }
    *out_items = arr;
    *out_n = n;
    return SBPT_OK;
}

static int mds_sb_rebuild_routing(sbpt_store_t* st, const uint32_t* pids, uint32_t np)
{
    if (np == 0u)
        return SBPT_ERR_CORRUPT;
    uint32_t new_cap = 4u;
    while (new_cap < np) {
        if (new_cap > (1u << 21))
            return SBPT_ERR_FULL;
        new_cap <<= 1;
    }
    uint32_t arena_cap = 1024u;
    uint64_t est = (uint64_t)np * 64u;
    while ((uint64_t)arena_cap < est && arena_cap < (1u << 28))
        arena_cap <<= 1;

    mds_sb_rt_t lay;
    int rc = mds_sb_rt_layout(new_cap, arena_cap, &lay);
    if (rc != SBPT_OK)
        return rc;
    rc = sbpt_store_routing_resize(st, lay.total_bytes);
    if (rc != SBPT_OK)
        return rc;
    void* rbase = sbpt_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_sbpt_rt_hdr_t* rh = (mds_sbpt_rt_hdr_t*)rbase;
    rh->magic = MDS_SBPT_RT_MAGIC;
    rh->num_parts = np;
    rh->cap_parts = new_cap;
    rh->arena_cap = arena_cap;

    mds_sb_rt_t rt;
    rc = mds_sb_rt_bind(rbase, lay.total_bytes, &rt);
    if (rc != SBPT_OK)
        return rc;

    uint64_t total_sz = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = pids[i];
        void* pbase = NULL;
        rc = sbpt_part_acquire_rw(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_rw(st, pid, 0);
            return SBPT_ERR_CORRUPT;
        }
        mds_sbpt_phdr_t* ph = mds_sb_phdr(pbase);
        uint32_t cnt = ph->count;
        total_sz += cnt;

        // Re-bind rt in case a previous iteration's set_fence_dval grew idx.mds
        rc = mds_sb_rt_get(st, &rt);
        if (rc != SBPT_OK) {
            sbpt_part_release_rw(st, pid, 0);
            return rc;
        }
        rt.part_ids[i] = pid;
        rt.cum_count[i] = total_sz;

        uint64_t b64 = 0u;
        rc = mds_sb_rebuild_leaf_bloom(st, pbase, pid, rt.blooms + (size_t)i * MDS_SBPT_BLOOM_BYTES, &b64);
        if (rc != SBPT_OK) {
            sbpt_part_release_rw(st, pid, 0);
            return rc;
        }
        mds_sb_dhdr(pbase)->item_count = cnt;
        mds_sb_dhdr(pbase)->bloom64 = b64;
        mds_sb_dhdr(pbase)->used_bytes = ph->arena_end;
        sbpt_part_entry_t* pe = sbpt_store_part_entry(st, pid);
        if (pe) {
            pe->item_count = cnt;
            pe->bloom64 = b64;
            pe->used_bytes = ph->arena_end;
            pe->flags |= SBPT_PART_HAS_BLOOM;
            sbpt_store_mark_part_meta_dirty(st, pid);
        }
        if (cnt > 0u) {
            sbpt_dval_t kmax = mds_sb_kvs_const(pbase)[cnt - 1u].key;
            rc = mds_sb_rt_set_fence_dval(st, pbase, pid, i, kmax);
        }
        sbpt_part_release_rw(st, pid, 1);
        if (rc != SBPT_OK)
            return rc;
    }
    mds_sb_sm(st)->num_parts = np;
    mds_sb_sm(st)->size = total_sz;
    if (mds_sb_rt_get(st, &rt) == SBPT_OK)
        sbpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    sbpt_store_mark_meta_dirty(st);
    return SBPT_OK;
}

int mds_sbpt_delete_range(sbpt_store_t* st, const char* lo, size_t lo_len,
    const char* hi, size_t hi_len, uint64_t* out_removed)
{
    if (!st || !out_removed)
        return SBPT_ERR_INVALID;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    *out_removed = 0u;
    if (mds_sb_sm_const(st)->size == 0u || mds_bytes_cmp(lo, lo_len, hi, hi_len) > 0)
        return SBPT_OK;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t start_p = 0u;
    rc = mds_sb_find_part_rt(st, &rt, lo, lo_len, &start_p);
    if (rc != SBPT_OK)
        return rc;
    uint32_t np = rt.hdr->num_parts;
    uint32_t* pids = (uint32_t*)calloc((size_t)np, sizeof(uint32_t));
    if (!pids)
        return SBPT_ERR_OOM;
    memcpy(pids, rt.part_ids, (size_t)np * sizeof(uint32_t));

    uint64_t removed = 0u;
    int loop_rc = SBPT_OK;
    for (uint32_t p = start_p; p < np; p++) {
        uint32_t pid = pids[p];
        void* pbase = NULL;
        loop_rc = sbpt_part_acquire_rw(st, pid, &pbase);
        if (loop_rc != SBPT_OK)
            break;
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_rw(st, pid, 0);
            loop_rc = SBPT_ERR_CORRUPT;
            break;
        }
        mds_sbpt_phdr_t* ph = mds_sb_phdr(pbase);
        mds_sbpt_kv_t* kvs = mds_sb_kvs(pbase);
        uint32_t cnt = ph->count;
        uint32_t w = 0u;
        int stop = 0;
        sbpt_dval_t* to_free = NULL;
        size_t fn = 0u, fcap = 0u;
        uint32_t i = 0u;
        for (; i < cnt; i++) {
            int clo = mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[i].key, lo, lo_len);
            int chi = mds_sb_cmp_kv_key(st, pbase, pid, ph, kvs[i].key, hi, hi_len);
            if (clo >= 0 && chi <= 0) {
                int fk = sbpt_dval_is_ref(kvs[i].key) && !mds_sb_key_is_local(kvs[i].key);
                int fv = sbpt_dval_is_ref(kvs[i].val);
                if (fk || fv) {
                    if (fn + 2u > fcap) {
                        size_t nc = fcap ? (fcap << 1) : 32u;
                        if (nc < fn + 2u || nc > SIZE_MAX / sizeof(sbpt_dval_t)) {
                            loop_rc = SBPT_ERR_OOM;
                            break;
                        }
                        sbpt_dval_t* nf = to_free ? (sbpt_dval_t*)realloc(to_free, nc * sizeof(sbpt_dval_t))
                                             : (sbpt_dval_t*)malloc(nc * sizeof(sbpt_dval_t));
                        if (!nf) {
                            loop_rc = SBPT_ERR_OOM;
                            break;
                        }
                        to_free = nf;
                        fcap = nc;
                    }
                    if (fk)
                        to_free[fn++] = kvs[i].key;
                    if (fv)
                        to_free[fn++] = kvs[i].val;
                }
                if (mds_sb_key_is_local(kvs[i].key) && sbpt_dval_ref_part(kvs[i].key) == pid)
                    ph->arena_dead += sbpt_dval_ref_len(kvs[i].key);
                removed++;
            } else {
                if (w != i)
                    kvs[w] = kvs[i];
                w++;
                if (chi > 0) {
                    stop = 1;
                    i++;
                    break;
                }
            }
        }
        if (i < cnt) {
            if (w != i)
                memmove(&kvs[w], &kvs[i], (size_t)(cnt - i) * sizeof(mds_sbpt_kv_t));
            w += (cnt - i);
        }
        int dirty = (w != cnt);
        ph->count = w;
        if (w == 0u) {
            ph->arena_top = ph->arena_end;
            ph->arena_dead = 0u;
        }
        mds_sb_dhdr(pbase)->item_count = w;
        if (dirty) {
            sbpt_part_entry_t* pe = sbpt_store_part_entry(st, pid);
            if (pe) {
                pe->item_count = w;
                sbpt_store_mark_part_meta_dirty(st, pid);
            }
        }
        sbpt_part_release_rw(st, pid, dirty);
        for (size_t k = 0u; k < fn; k++)
            sbpt_dval_release(st, to_free[k]);
        free(to_free);
        if (loop_rc != SBPT_OK || stop)
            break;
    }

    int rrc = SBPT_OK;
    if (removed > 0u) {
        uint32_t keep = 0u;
        for (uint32_t i = 0u; i < np; i++) {
            uint32_t pid = pids[i];
            const sbpt_part_entry_t* pe = sbpt_store_part_entry_const(st, pid);
            if (pe && pe->item_count == 0u && (keep > 0u || i + 1u < np))
                (void)sbpt_part_free(st, pid);
            else
                pids[keep++] = pid;
        }
        rrc = mds_sb_rebuild_routing(st, pids, keep);
    }
    free(pids);
    *out_removed = removed;
    return (loop_rc != SBPT_OK) ? loop_rc : rrc;
}

// Structural compaction: repack leaf arenas, merge sparse adjacent leaves, defragment external dval blobs, rebuild idx
int mds_sbpt_compact(sbpt_store_t* st)
{
    if (!st)
        return SBPT_ERR_INVALID;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    mds_sb_rt_t rt;
    int rc = mds_sb_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->num_parts == 0u)
        return rc;

    uint32_t psize = sbpt_store_part_size(st);
    uint32_t np = rt.hdr->num_parts;
    uint32_t* pids = (uint32_t*)calloc((size_t)np, sizeof(uint32_t));
    if (!pids)
        return SBPT_ERR_OOM;
    memcpy(pids, rt.part_ids, (size_t)np * sizeof(uint32_t));

    int mutated_parts = 0;

    // Pass 1: Repack each leaf's inline arena (shrink arena_end to minimum pow2) & drop empty leaves
    uint32_t keep = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = pids[i];
        void* pbase = NULL;
        rc = sbpt_part_acquire_rw(st, pid, &pbase);
        if (rc != SBPT_OK) {
            for (uint32_t j = i; j < np; j++)
                pids[keep++] = pids[j];
            np = keep;
            goto rebuild_rt;
        }
        if (!mds_sb_part_valid(st, pid, pbase)) {
            sbpt_part_release_rw(st, pid, 0);
            for (uint32_t j = i; j < np; j++)
                pids[keep++] = pids[j];
            np = keep;
            rc = SBPT_ERR_CORRUPT;
            goto rebuild_rt;
        }
        mds_sbpt_phdr_t* ph = mds_sb_phdr(pbase);
        if (ph->count == 0u && (keep > 0u || i + 1u < np)) {
            sbpt_part_release_rw(st, pid, 0);
            (void)sbpt_part_free(st, pid);
            mutated_parts = 1;
            continue;
        }
        uint64_t live_inl = (uint64_t)(ph->arena_end - ph->arena_top) - (uint64_t)ph->arena_dead;
        uint32_t want_end = mds_sb_pow2_fit(
            (uint64_t)MDS_SBPT_DATA_OFF + (uint64_t)ph->count * sizeof(mds_sbpt_kv_t) + live_inl, psize);
        if (ph->arena_dead > 0u || want_end != ph->arena_end) {
            rc = mds_sb_leaf_repack_arena(st, pbase, pid, want_end);
            sbpt_part_release_rw(st, pid, rc == SBPT_OK);
            if (rc != SBPT_OK) {
                for (uint32_t j = i; j < np; j++)
                    pids[keep++] = pids[j];
                np = keep;
                goto rebuild_rt;
            }
            mutated_parts = 1;
        } else {
            sbpt_part_release_rw(st, pid, 0);
        }
        pids[keep++] = pid;
    }
    np = keep;

    // Pass 2: Merge adjacent sparse leaves whenever combined kvs + inline keys fit within 85% of part_size
    uint64_t merge_budget = ((uint64_t)psize * 85u) / 100u;
    uint32_t out_n = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        if (out_n == 0u) {
            pids[out_n++] = pids[i];
            continue;
        }
        uint32_t pid0 = pids[out_n - 1u];
        uint32_t pid1 = pids[i];
        void* p0 = NULL;
        void* p1 = NULL;
        rc = sbpt_part_acquire_rw(st, pid0, &p0);
        if (rc != SBPT_OK) {
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            goto rebuild_rt;
        }
        rc = sbpt_part_acquire_rw(st, pid1, &p1);
        if (rc != SBPT_OK) {
            sbpt_part_release_rw(st, pid0, 0);
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            goto rebuild_rt;
        }
        if (!mds_sb_part_valid(st, pid0, p0) || !mds_sb_part_valid(st, pid1, p1)) {
            sbpt_part_release_rw(st, pid1, 0);
            sbpt_part_release_rw(st, pid0, 0);
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            rc = SBPT_ERR_CORRUPT;
            goto rebuild_rt;
        }
        mds_sbpt_phdr_t* h0 = mds_sb_phdr(p0);
        mds_sbpt_phdr_t* h1 = mds_sb_phdr(p1);
        uint32_t cnt0 = h0->count;
        uint32_t cnt1 = h1->count;
        uint64_t live0 = (uint64_t)(h0->arena_end - h0->arena_top) - (uint64_t)h0->arena_dead;
        const mds_sbpt_kv_t* kvs1 = mds_sb_kvs_const(p1);
        uint64_t live1_actual = 0u;
        int p1_ok = 1;
        for (uint32_t k = 0u; k < cnt1; k++) {
            sbpt_dval_t kd = kvs1[k].key;
            if (mds_sb_key_is_local(kd) && sbpt_dval_ref_part(kd) == pid1) {
                uint32_t off = sbpt_dval_ref_off(kd);
                uint32_t kl = sbpt_dval_ref_len(kd);
                if (off < h1->arena_top || (uint64_t)off + (uint64_t)kl > (uint64_t)h1->arena_end) {
                    p1_ok = 0;
                    break;
                }
                live1_actual += kl;
            }
        }
        if (!p1_ok || live1_actual > (uint64_t)(h1->arena_end - h1->arena_top)) {
            sbpt_part_release_rw(st, pid1, 0);
            sbpt_part_release_rw(st, pid0, 0);
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            rc = SBPT_ERR_CORRUPT;
            goto rebuild_rt;
        }
        uint64_t comb = (uint64_t)MDS_SBPT_DATA_OFF
            + ((uint64_t)cnt0 + (uint64_t)cnt1) * sizeof(mds_sbpt_kv_t) + live0 + live1_actual;
        if (comb <= merge_budget) {
            int p0_dirty = 0;
            uint32_t want_end = mds_sb_pow2_fit(comb, psize);
            if (h0->arena_end < want_end || h0->arena_dead > 0u) {
                rc = mds_sb_leaf_repack_arena(st, p0, pid0, want_end);
                if (rc != SBPT_OK) {
                    sbpt_part_release_rw(st, pid1, 0);
                    sbpt_part_release_rw(st, pid0, 0);
                    for (uint32_t j = i; j < np; j++)
                        pids[out_n++] = pids[j];
                    np = out_n;
                    goto rebuild_rt;
                }
                p0_dirty = 1;
            }
            uint64_t new_kvs_end = (uint64_t)MDS_SBPT_DATA_OFF
                + ((uint64_t)cnt0 + (uint64_t)cnt1) * sizeof(mds_sbpt_kv_t);
            if ((uint64_t)h0->arena_top < new_kvs_end + live1_actual) {
                sbpt_part_release_rw(st, pid1, 0);
                sbpt_part_release_rw(st, pid0, p0_dirty);
                pids[out_n++] = pid1;
                continue;
            }
            mds_sbpt_kv_t* kvs0 = mds_sb_kvs(p0);
            uint32_t top0 = h0->arena_top;
            for (uint32_t k = 0u; k < cnt1; k++) {
                const mds_sbpt_kv_t* src = &kvs1[k];
                sbpt_dval_t kd = src->key;
                if (mds_sb_key_is_local(kd) && sbpt_dval_ref_part(kd) == pid1) {
                    uint32_t off = sbpt_dval_ref_off(kd);
                    uint32_t kl = sbpt_dval_ref_len(kd);
                    top0 -= kl;
                    if (kl > 0u)
                        memcpy((uint8_t*)p0 + top0, (const uint8_t*)p1 + off, kl);
                    kd = mds_sb_key_make_local(pid0, top0, kl);
                }
                kvs0[cnt0 + k].key = kd;
                kvs0[cnt0 + k].val = src->val;
            }
            h0->count = cnt0 + cnt1;
            h0->arena_top = top0;
            mds_sb_dhdr(p0)->item_count = h0->count;
            sbpt_part_release_rw(st, pid1, 0);
            sbpt_part_release_rw(st, pid0, 1);
            (void)sbpt_part_free(st, pid1);
            mutated_parts = 1;
        } else {
            sbpt_part_release_rw(st, pid1, 0);
            sbpt_part_release_rw(st, pid0, 0);
            pids[out_n++] = pid1;
        }
    }
    np = out_n;

    // Pass 3: Defragment external dval blob partitions when dead blob space exceeds > 1 wasted partition
    uint32_t pcnt = sbpt_store_part_count(st);
    uint8_t* bseen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    uint64_t live_blob_bytes = 0u;
    uint64_t n_blob_parts = 0u;
    if (bseen) {
        for (uint32_t i = 0u; i < np; i++) {
            const void* pbase = NULL;
            if (sbpt_part_acquire_ro(st, pids[i], &pbase) != SBPT_OK)
                continue;
            const mds_sbpt_phdr_t* ph = mds_sb_phdr_const(pbase);
            const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
            uint32_t cnt = ph->count;
            for (uint32_t k = 0u; k < cnt; k++) {
                sbpt_dval_t refs[2] = { kvs[k].key, kvs[k].val };
                for (int r = 0; r < 2; r++) {
                    if (sbpt_dval_is_ref(refs[r]) && (r != 0 || !mds_sb_key_is_local(refs[r]))) {
                        uint32_t bpid = sbpt_dval_ref_part(refs[r]);
                        uint32_t blen = sbpt_dval_ref_len(refs[r]);
                        live_blob_bytes += (uint64_t)blen + 16u;
                        if (bpid < pcnt && !bseen[bpid]) {
                            bseen[bpid] = 1u;
                            n_blob_parts++;
                        }
                        if ((sbpt_dval_meta(refs[r]) & SBPT_VAL_META_CHUNKED) != 0u && blen > psize)
                            n_blob_parts += (uint64_t)(blen / psize);
                    }
                }
            }
            sbpt_part_release_ro(st, pids[i]);
        }
        free(bseen);
    }
    if (n_blob_parts > 0u && n_blob_parts * (uint64_t)psize > live_blob_bytes + (uint64_t)psize) {
        uint32_t new_active = SBPT_INVALID_ID;
        sbpt_dval_t* old_refs = NULL;
        size_t n_old = 0u, cap_old = 0u;
        for (uint32_t i = 0u; i < np && rc == SBPT_OK; i++) {
            uint32_t pid = pids[i];
            void* pbase = NULL;
            rc = sbpt_part_acquire_rw(st, pid, &pbase);
            if (rc != SBPT_OK)
                break;
            mds_sbpt_phdr_t* ph = mds_sb_phdr(pbase);
            mds_sbpt_kv_t* kvs = mds_sb_kvs(pbase);
            uint32_t cnt = ph->count;
            int dirty = 0;
            for (uint32_t k = 0u; k < cnt; k++) {
                sbpt_dval_t* ptrs[2] = { &kvs[k].key, &kvs[k].val };
                for (int r = 0; r < 2; r++) {
                    sbpt_dval_t cur = *ptrs[r];
                    if (sbpt_dval_is_ref(cur) && (r != 0 || !mds_sb_key_is_local(cur))) {
                        if (n_old == cap_old) {
                            size_t nc = cap_old ? (cap_old << 1) : 64u;
                            if (nc > SIZE_MAX / sizeof(sbpt_dval_t)) {
                                rc = SBPT_ERR_OOM;
                                break;
                            }
                            sbpt_dval_t* nr = old_refs ? (sbpt_dval_t*)realloc(old_refs, nc * sizeof(sbpt_dval_t))
                                                  : (sbpt_dval_t*)malloc(nc * sizeof(sbpt_dval_t));
                            if (!nr) {
                                rc = SBPT_ERR_OOM;
                                break;
                            }
                            old_refs = nr;
                            cap_old = nc;
                        }
                        sbpt_dval_t fresh = sbpt_dval_undef();
                        rc = sbpt_dval_clone(st, &new_active, cur, &fresh);
                        if (rc != SBPT_OK)
                            break;
                        old_refs[n_old++] = cur;
                        *ptrs[r] = fresh;
                        dirty = 1;
                    }
                }
                if (rc != SBPT_OK)
                    break;
            }
            sbpt_part_release_rw(st, pid, dirty);
        }
        // Release old blobs after all switched leaf references point to fresh blobs
        for (size_t i = 0u; i < n_old; i++)
            sbpt_dval_release(st, old_refs[i]);
        free(old_refs);
        if (new_active != SBPT_INVALID_ID)
            mds_sb_sm(st)->active_blob_part = new_active;
    }

rebuild_rt:
    // Pass 4: Rebuild clean meta routing (exact fences, cum_count, fresh Split-Block Blooms)
    {
        int rrc = (rc == SBPT_OK || mutated_parts) ? mds_sb_rebuild_routing(st, pids, np) : SBPT_OK;
        free(pids);
        return (rc != SBPT_OK) ? rc : rrc;
    }
}

// =========================================================================
// Partitioned ZSet (sorted (score, member) partitions + hash member -> score)
// - 64B sbpt_dpart_hdr_t + 32B mds_zs_phdr_t on every seq partition
// - Meta-resident idx.mds routing: min_score_ord[], max_score_ord[], max_pfx8[], cum_count[], seq_pids[], hash_pids[]
// =========================================================================

#define MDS_ZSET_RT_MAGIC 0x5A535254u
#define MDS_ZS_DATA_OFF 96u

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t cap;
    uint32_t flags;
    uint64_t reserved[2];
} mds_zs_phdr_t;

_Static_assert(sizeof(mds_zs_phdr_t) == 32, "mds_zs_phdr_t must be 32 bytes");
_Static_assert(sizeof(sbpt_dpart_hdr_t) + sizeof(mds_zs_phdr_t) == MDS_ZS_DATA_OFF, "zs data offset mismatch");

typedef struct {
    uint32_t magic;
    uint32_t seq_parts;
    uint32_t seq_cap;
    uint32_t hash_parts;
    uint64_t reserved;
} mds_zs_rt_hdr_t;

_Static_assert(sizeof(mds_zs_rt_hdr_t) == 24, "mds_zs_rt_hdr_t must be 24 bytes");

typedef struct {
    mds_zs_rt_hdr_t* hdr;
    uint64_t* min_score;
    uint64_t* max_score;
    uint64_t* max_pfx8;
    uint64_t* cum_count;
    uint32_t* seq_pids;
    uint32_t* hash_pids;
    size_t off_min;
    size_t off_max;
    size_t off_pfx8;
    size_t off_cum;
    size_t off_spids;
    size_t off_hpids;
    size_t total_bytes;
} mds_zs_rt_t;

static mds_zset_smeta_t* mds_zs_sm(sbpt_store_t* st)
{
    return (mds_zset_smeta_t*)sbpt_store_smeta(st);
}

static const mds_zset_smeta_t* mds_zs_sm_const(const sbpt_store_t* st)
{
    return (const mds_zset_smeta_t*)sbpt_store_smeta_const(st);
}

static inline sbpt_dpart_hdr_t* mds_zs_dhdr(void* pbase)
{
    return (sbpt_dpart_hdr_t*)pbase;
}

static inline const sbpt_dpart_hdr_t* mds_zs_dhdr_const(const void* pbase)
{
    return (const sbpt_dpart_hdr_t*)pbase;
}

static inline mds_zs_phdr_t* mds_zs_phdr(void* pbase)
{
    return (mds_zs_phdr_t*)(void*)((uint8_t*)pbase + sizeof(sbpt_dpart_hdr_t));
}

static inline const mds_zs_phdr_t* mds_zs_phdr_const(const void* pbase)
{
    return (const mds_zs_phdr_t*)(const void*)((const uint8_t*)pbase + sizeof(sbpt_dpart_hdr_t));
}

static inline mds_zset_entry_t* mds_zs_ents(void* pbase)
{
    return (mds_zset_entry_t*)(void*)((uint8_t*)pbase + MDS_ZS_DATA_OFF);
}

static inline const mds_zset_entry_t* mds_zs_ents_const(const void* pbase)
{
    return (const mds_zset_entry_t*)(const void*)((const uint8_t*)pbase + MDS_ZS_DATA_OFF);
}

static int mds_zs_rt_layout(uint32_t seq_cap, uint32_t hash_parts, mds_zs_rt_t* out)
{
    if (seq_cap == 0u || seq_cap > (1u << 22) || hash_parts > (1u << 22))
        return SBPT_ERR_CORRUPT;
    size_t sc = (size_t)seq_cap;
    size_t off = sizeof(mds_zs_rt_hdr_t);
    out->off_min = off;
    off += sc * sizeof(uint64_t);
    out->off_max = off;
    off += sc * sizeof(uint64_t);
    out->off_pfx8 = off;
    off += sc * sizeof(uint64_t);
    out->off_cum = off;
    off += sc * sizeof(uint64_t);
    out->off_spids = off;
    off += sc * sizeof(uint32_t);
    out->off_hpids = off;
    off += (size_t)hash_parts * sizeof(uint32_t);
    out->total_bytes = off;
    return SBPT_OK;
}

static int mds_zs_rt_bind(void* base, size_t rbytes, mds_zs_rt_t* out)
{
    if (!base || rbytes < sizeof(mds_zs_rt_hdr_t))
        return SBPT_ERR_CORRUPT;
    mds_zs_rt_hdr_t* h = (mds_zs_rt_hdr_t*)base;
    if (h->magic != MDS_ZSET_RT_MAGIC || h->reserved != 0u || h->seq_parts > h->seq_cap)
        return SBPT_ERR_CORRUPT;
    if (mds_zs_rt_layout(h->seq_cap, h->hash_parts, out) != SBPT_OK || out->total_bytes > rbytes)
        return SBPT_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    out->hdr = h;
    out->min_score = (uint64_t*)(void*)(p + out->off_min);
    out->max_score = (uint64_t*)(void*)(p + out->off_max);
    out->max_pfx8 = (uint64_t*)(void*)(p + out->off_pfx8);
    out->cum_count = (uint64_t*)(void*)(p + out->off_cum);
    out->seq_pids = (uint32_t*)(void*)(p + out->off_spids);
    out->hash_pids = (uint32_t*)(void*)(p + out->off_hpids);
    return SBPT_OK;
}

static int mds_zs_rt_get(sbpt_store_t* st, mds_zs_rt_t* out)
{
    size_t rb = 0u;
    void* base = sbpt_store_routing_ptr(st, &rb);
    return mds_zs_rt_bind(base, rb, out);
}

static int mds_zs_rt_get_const(const sbpt_store_t* st, mds_zs_rt_t* out)
{
    size_t rb = 0u;
    const void* base = sbpt_store_routing_ptr_const(st, &rb);
    return mds_zs_rt_bind((void*)(uintptr_t)base, rb, out);
}

static int mds_zs_rt_resize_arrays(sbpt_store_t* st, uint32_t min_seq_cap, uint32_t new_hash_parts,
    const uint32_t* new_hpids)
{
    mds_zs_rt_t old_rt;
    int rc = mds_zs_rt_get(st, &old_rt);
    if (rc != SBPT_OK)
        return rc;
    uint32_t sp = old_rt.hdr->seq_parts;
    uint32_t sc = old_rt.hdr->seq_cap;
    while (sc < min_seq_cap) {
        if (sc > (1u << 21))
            return SBPT_ERR_FULL;
        sc <<= 1;
    }
    if (sc == old_rt.hdr->seq_cap && new_hash_parts == old_rt.hdr->hash_parts && !new_hpids)
        return SBPT_OK;

    mds_zs_rt_t nlay;
    rc = mds_zs_rt_layout(sc, new_hash_parts, &nlay);
    if (rc != SBPT_OK)
        return rc;

    uint8_t* snap = (uint8_t*)malloc(old_rt.total_bytes);
    if (!snap)
        return SBPT_ERR_OOM;
    memcpy(snap, old_rt.hdr, old_rt.total_bytes);

    rc = sbpt_store_routing_resize(st, nlay.total_bytes);
    if (rc != SBPT_OK) {
        free(snap);
        return rc;
    }

    mds_zs_rt_t src;
    rc = mds_zs_rt_bind(snap, old_rt.total_bytes, &src);
    if (rc != SBPT_OK) {
        free(snap);
        return rc;
    }

    void* nbase = sbpt_store_routing_ptr(st, NULL);
    memset(nbase, 0, nlay.total_bytes);
    mds_zs_rt_hdr_t* nh = (mds_zs_rt_hdr_t*)nbase;
    nh->magic = MDS_ZSET_RT_MAGIC;
    nh->seq_parts = sp;
    nh->seq_cap = sc;
    nh->hash_parts = new_hash_parts;

    mds_zs_rt_t dst;
    rc = mds_zs_rt_bind(nbase, nlay.total_bytes, &dst);
    if (rc != SBPT_OK) {
        free(snap);
        return rc;
    }
    if (sp > 0u) {
        memcpy(dst.min_score, src.min_score, (size_t)sp * sizeof(uint64_t));
        memcpy(dst.max_score, src.max_score, (size_t)sp * sizeof(uint64_t));
        memcpy(dst.max_pfx8, src.max_pfx8, (size_t)sp * sizeof(uint64_t));
        memcpy(dst.cum_count, src.cum_count, (size_t)sp * sizeof(uint64_t));
        memcpy(dst.seq_pids, src.seq_pids, (size_t)sp * sizeof(uint32_t));
    }
    if (new_hash_parts > 0u) {
        if (new_hpids)
            memcpy(dst.hash_pids, new_hpids, (size_t)new_hash_parts * sizeof(uint32_t));
        else if (src.hdr->hash_parts == new_hash_parts)
            memcpy(dst.hash_pids, src.hash_pids, (size_t)new_hash_parts * sizeof(uint32_t));
    }
    free(snap);
    sbpt_store_mark_routing_dirty(st, 0u, dst.total_bytes);
    return SBPT_OK;
}

static uint64_t mds_dval_pfx8(sbpt_store_t* st, sbpt_dval_t dv)
{
    if (sbpt_dval_tag(dv) == (uint8_t)SBPT_VAL_STR_INLINE) {
        char tmp[15];
        size_t dl = sbpt_dval_inline_str_bytes(dv, tmp);
        return mds_str_pfx8_be(tmp, dl);
    }
    if ((sbpt_dval_meta(dv) & SBPT_VAL_META_CHUNKED) == 0u) {
        const uint8_t* ptr = NULL;
        size_t dl = 0u;
        uint32_t pid = SBPT_INVALID_ID;
        if (sbpt_dval_pin_ro(st, dv, &ptr, &dl, &pid) != SBPT_OK)
            return 0u;
        uint64_t pfx = mds_str_pfx8_be((const char*)ptr, dl);
        sbpt_dval_unpin_ro(st, pid);
        return pfx;
    }
    uint8_t* buf = NULL;
    size_t dl = 0u;
    if (sbpt_dval_read_payload(st, dv, &buf, &dl) != SBPT_OK)
        return 0u;
    uint64_t pfx = mds_str_pfx8_be((const char*)buf, dl);
    free(buf);
    return pfx;
}

static void mds_zs_init_seq_part(sbpt_store_t* st, void* pbase, uint32_t pid)
{
    uint32_t psize = sbpt_store_part_size(st);
    sbpt_dpart_hdr_init(mds_zs_dhdr(pbase), pid, SBPT_KIND_ZSET, MDS_ZS_DATA_OFF);
    mds_zs_phdr_t* ph = mds_zs_phdr(pbase);
    memset(ph, 0, sizeof(*ph));
    ph->magic = MDS_ZSET_MAGIC;
    ph->count = 0u;
    ph->cap = (psize - MDS_ZS_DATA_OFF) / (uint32_t)sizeof(mds_zset_entry_t);
    sbpt_part_set_used(st, pid, MDS_ZS_DATA_OFF);
}

static int mds_zs_part_valid(const sbpt_store_t* st, uint32_t pid, const void* pbase)
{
    const sbpt_dpart_hdr_t* dh = mds_zs_dhdr_const(pbase);
    const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
    uint32_t ps = sbpt_store_part_size(st);
    uint32_t mc = (ps > MDS_ZS_DATA_OFF) ? ((ps - MDS_ZS_DATA_OFF) / (uint32_t)sizeof(mds_zset_entry_t)) : 0u;
    return dh->magic == SBPT_DPART_MAGIC && dh->part_id == pid
        && ph->magic == MDS_ZSET_MAGIC && ph->flags == 0u && ph->cap <= mc && ph->count <= ph->cap;
}

static void mds_zs_sync_seq_meta(sbpt_store_t* st, uint32_t pslot, uint32_t pid, void* pbase)
{
    mds_zs_phdr_t* ph = mds_zs_phdr(pbase);
    const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
    uint32_t cnt = ph->count;
    uint32_t used = MDS_ZS_DATA_OFF + cnt * (uint32_t)sizeof(mds_zset_entry_t);
    uint64_t mn = cnt ? sbpt_f64_to_ord(ents[0].score) : 0u;
    uint64_t mx = cnt ? sbpt_f64_to_ord(ents[cnt - 1u].score) : 0u;
    uint64_t mpfx = cnt ? mds_dval_pfx8(st, ents[cnt - 1u].member) : 0u;
    sbpt_dpart_hdr_t* dh = mds_zs_dhdr(pbase);
    dh->item_count = cnt;
    dh->used_bytes = used;
    dh->key_lo = mn;
    dh->key_hi = mx;
    sbpt_part_entry_t* pe = sbpt_store_part_entry(st, pid);
    if (pe) {
        pe->item_count = cnt;
        pe->used_bytes = used;
        pe->key_lo = mn;
        pe->key_hi = mx;
        sbpt_store_mark_part_meta_dirty(st, pid);
    }
    mds_zs_rt_t rt;
    if (mds_zs_rt_get(st, &rt) == SBPT_OK && pslot < rt.hdr->seq_parts) {
        rt.min_score[pslot] = mn;
        rt.max_score[pslot] = mx;
        rt.max_pfx8[pslot] = mpfx;
        sbpt_store_mark_routing_dirty(st, rt.off_min + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
        sbpt_store_mark_routing_dirty(st, rt.off_max + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
        sbpt_store_mark_routing_dirty(st, rt.off_pfx8 + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
    }
}

static int mds_zs_cmp_entry_raw(sbpt_store_t* st, const mds_zset_entry_t* e, double score, const char* mem, size_t mlen)
{
    if (e->score != score)
        return e->score < score ? -1 : 1;
    return mds_dval_cmp_raw_str(st, e->member, mem, mlen);
}

static uint32_t mds_zs_lower_bound(sbpt_store_t* st, const mds_zset_entry_t* ents, uint32_t n,
    double score, const char* mem, size_t mlen)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (mds_zs_cmp_entry_raw(st, &ents[mid], score, mem, mlen) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static uint32_t mds_zs_lower_bound_score(const mds_zset_entry_t* ents, uint32_t n, double score)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (ents[mid].score < score)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static uint32_t mds_zs_upper_bound_score(const mds_zset_entry_t* ents, uint32_t n, double score)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (ents[mid].score <= score)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static int mds_zs_hash_find(sbpt_store_t* st, uint64_t h, const char* mem, size_t mlen,
    uint32_t* out_slot, double* out_score, sbpt_dval_t* out_mem, int* out_found)
{
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u || sm->hash_epp == 0u)
        return SBPT_ERR_CORRUPT;
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->hash_parts != sm->hash_parts)
        return SBPT_ERR_CORRUPT;
    const uint32_t* hpids = rt.hash_pids;
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hepp = sm->hash_epp;
    uint64_t hinv = sbpt_fastdiv32_inv(hepp);
    uint32_t idx = (uint32_t)h & mask;
    uint32_t tomb = SBPT_INVALID_ID;
    sbpt_part_rc_t hrc;
    sbpt_part_rc_init(&hrc, st);
    for (uint32_t step = 0u; step < sm->hash_cap; step++) {
        uint32_t pi = sbpt_fastdiv32_q(idx, hepp, hinv);
        if (__builtin_expect(pi >= sm->hash_parts, 0)) {
            rc = SBPT_ERR_CORRUPT;
            break;
        }
        rc = sbpt_part_rc_pin(&hrc, hpids[pi]);
        if (rc != SBPT_OK)
            break;
        mds_zset_hslot_t sl = ((const mds_zset_hslot_t*)hrc.base)[idx - pi * hepp];
        if (sl.state == 0u) {
            if (out_slot)
                *out_slot = (tomb != SBPT_INVALID_ID) ? tomb : idx;
            goto done;
        }
        if (sl.state == 2u) {
            if (tomb == SBPT_INVALID_ID)
                tomb = idx;
        } else if (sl.hash == h && mds_dval_cmp_raw_str(st, sl.member, mem, mlen) == 0) {
            if (out_slot)
                *out_slot = idx;
            if (out_score)
                *out_score = sl.score;
            if (out_mem)
                *out_mem = sl.member;
            *out_found = 1;
            goto done;
        }
        idx = (idx + 1u) & mask;
    }
    if (rc == SBPT_OK && out_slot)
        *out_slot = tomb;
done:
    sbpt_part_rc_done(&hrc);
    return rc;
}

static int mds_zs_rehash(sbpt_store_t* st, uint32_t new_cap)
{
    mds_zset_smeta_t* sm = mds_zs_sm(st);
    uint32_t old_hp = sm->hash_parts;
    uint32_t old_hc = sm->hash_cap;
    uint32_t hepp = sm->hash_epp;
    if (hepp == 0u || new_cap == 0u)
        return SBPT_ERR_CORRUPT;
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK)
        return rc;
    uint64_t hinv = sbpt_fastdiv32_inv(hepp);
    uint32_t new_hp = (new_cap + hepp - 1u) / hepp;

    uint32_t* old_hpids = (uint32_t*)calloc((size_t)(old_hp ? old_hp : 1u), sizeof(uint32_t));
    uint32_t* new_hpids = (uint32_t*)calloc((size_t)(new_hp ? new_hp : 1u), sizeof(uint32_t));
    if (!old_hpids || !new_hpids) {
        free(old_hpids);
        free(new_hpids);
        return SBPT_ERR_OOM;
    }
    if (old_hp > 0u)
        memcpy(old_hpids, rt.hash_pids, (size_t)old_hp * sizeof(uint32_t));

    uint32_t alloc_hp = 0u;
    uint32_t psize = sbpt_store_part_size(st);
    for (uint32_t i = 0u; i < new_hp; i++) {
        uint32_t pid = SBPT_INVALID_ID;
        rc = sbpt_part_alloc(st, SBPT_PART_ACTIVE, &pid);
        if (rc != SBPT_OK)
            break;
        new_hpids[alloc_hp++] = pid;
        void* pbase = NULL;
        rc = sbpt_part_acquire_rw(st, pid, &pbase);
        if (rc != SBPT_OK)
            break;
        uint32_t cap_in_part = (i + 1u == new_hp) ? (new_cap - i * hepp) : hepp;
        uint32_t used = cap_in_part * (uint32_t)sizeof(mds_zset_hslot_t);
        if (used > psize)
            used = psize;
        memset(pbase, 0, used);
        sbpt_part_set_used(st, pid, used);
        sbpt_part_release_rw(st, pid, 1);
    }

    uint32_t live = 0u;
    if (rc == SBPT_OK && old_hp > 0u) {
        uint32_t mask = new_cap - 1u;
        sbpt_part_rc_t orc;
        sbpt_part_rc_init(&orc, st);
        if (new_hp == 1u) {
            void* nbase = NULL;
            rc = sbpt_part_acquire_rw(st, new_hpids[0], &nbase);
            if (rc == SBPT_OK) {
                mds_zset_hslot_t* nslots = (mds_zset_hslot_t*)nbase;
                for (uint32_t i = 0u; i < old_hc && rc == SBPT_OK; i++) {
                    uint32_t pi = sbpt_fastdiv32_q(i, hepp, hinv);
                    if (pi >= old_hp)
                        break;
                    rc = sbpt_part_rc_pin(&orc, old_hpids[pi]);
                    if (rc != SBPT_OK)
                        break;
                    mds_zset_hslot_t sl = ((const mds_zset_hslot_t*)orc.base)[i - pi * hepp];
                    if (sl.state != 1u)
                        continue;
                    uint32_t idx = (uint32_t)sl.hash & mask;
                    uint32_t step = 0u;
                    for (; step < new_cap; step++) {
                        if (nslots[idx].state == 0u) {
                            nslots[idx] = sl;
                            live++;
                            break;
                        }
                        idx = (idx + 1u) & mask;
                    }
                    if (step >= new_cap)
                        rc = SBPT_ERR_CORRUPT;
                }
                sbpt_part_release_rw(st, new_hpids[0], 1);
            }
        } else {
            for (uint32_t i = 0u; i < old_hc && rc == SBPT_OK; i++) {
                uint32_t pi = sbpt_fastdiv32_q(i, hepp, hinv);
                if (pi >= old_hp)
                    break;
                rc = sbpt_part_rc_pin(&orc, old_hpids[pi]);
                if (rc != SBPT_OK)
                    break;
                mds_zset_hslot_t sl = ((const mds_zset_hslot_t*)orc.base)[i - pi * hepp];
                if (sl.state != 1u)
                    continue;
                uint32_t idx = (uint32_t)sl.hash & mask;
                uint32_t step = 0u;
                for (; step < new_cap; step++) {
                    uint32_t npi = sbpt_fastdiv32_q(idx, hepp, hinv);
                    if (npi >= new_hp) {
                        rc = SBPT_ERR_CORRUPT;
                        break;
                    }
                    void* nbase = NULL;
                    rc = sbpt_part_acquire_rw(st, new_hpids[npi], &nbase);
                    if (rc != SBPT_OK)
                        break;
                    mds_zset_hslot_t* dst = &((mds_zset_hslot_t*)nbase)[idx - npi * hepp];
                    if (dst->state == 0u) {
                        *dst = sl;
                        sbpt_part_release_rw(st, new_hpids[npi], 1);
                        live++;
                        break;
                    }
                    sbpt_part_release_rw(st, new_hpids[npi], 0);
                    idx = (idx + 1u) & mask;
                }
                if (rc == SBPT_OK && step >= new_cap)
                    rc = SBPT_ERR_CORRUPT;
            }
        }
        sbpt_part_rc_done(&orc);
    }

    if (rc == SBPT_OK) {
        rc = mds_zs_rt_resize_arrays(st, rt.hdr->seq_cap, new_hp, new_hpids);
        if (rc == SBPT_OK) {
            sm = mds_zs_sm(st);
            sm->hash_cap = new_cap;
            sm->hash_parts = new_hp;
            sm->hash_used = live;
            sm->hash_tombs = 0u;
            sbpt_store_mark_meta_dirty(st);
            for (uint32_t i = 0u; i < old_hp; i++)
                (void)sbpt_part_free(st, old_hpids[i]);
        }
    }
    if (rc != SBPT_OK) {
        for (uint32_t i = 0u; i < alloc_hp; i++)
            (void)sbpt_part_free(st, new_hpids[i]);
    }
    free(old_hpids);
    free(new_hpids);
    return rc;
}

// Meta-resident ZSet partition routing: 0 data touches on route except on rare exact (score, pfx8) tie
static int mds_zs_find_seq_part(sbpt_store_t* st, double score, const char* mem, size_t mlen, uint32_t* out_pslot)
{
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->seq_parts == 0u)
        return SBPT_ERR_CORRUPT;
    uint32_t sp = rt.hdr->seq_parts;
    if (sp == 1u) {
        *out_pslot = 0u;
        return SBPT_OK;
    }
    uint64_t sord = sbpt_f64_to_ord(score);
    uint64_t mpfx = mds_str_pfx8_be(mem, mlen);
    uint32_t lo = 0u, hi = sp - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint64_t prev_c = mid ? rt.cum_count[mid - 1u] : 0u;
        int cmp;
        if (rt.cum_count[mid] == prev_c) {
            cmp = -1;
        } else if (rt.max_score[mid] != sord) {
            cmp = (rt.max_score[mid] < sord) ? -1 : 1;
        } else if (rt.max_pfx8[mid] != mpfx) {
            cmp = (rt.max_pfx8[mid] < mpfx) ? -1 : 1;
        } else {
            uint32_t pid = rt.seq_pids[mid];
            const void* pbase = NULL;
            rc = sbpt_part_acquire_ro(st, pid, &pbase);
            if (rc != SBPT_OK)
                return rc;
            if (!mds_zs_part_valid(st, pid, pbase)) {
                sbpt_part_release_ro(st, pid);
                return SBPT_ERR_CORRUPT;
            }
            const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
            cmp = (ph->count > 0u)
                ? mds_zs_cmp_entry_raw(st, &mds_zs_ents_const(pbase)[ph->count - 1u], score, mem, mlen)
                : -1;
            sbpt_part_release_ro(st, pid);
        }
        if (cmp < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    *out_pslot = lo;
    return SBPT_OK;
}

static int mds_zs_split_seq_part(sbpt_store_t* st, uint32_t pslot)
{
    mds_zset_smeta_t* sm = mds_zs_sm(st);
    uint32_t sp = sm->seq_parts;
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || pslot >= sp)
        return SBPT_ERR_CORRUPT;
    uint32_t pid0 = rt.seq_pids[pslot];

    // Reserve routing capacity BEFORE allocating or mutating p0
    rc = mds_zs_rt_resize_arrays(st, sp + 1u, rt.hdr->hash_parts, NULL);
    if (rc != SBPT_OK)
        return rc;

    uint32_t pid1 = SBPT_INVALID_ID;
    rc = sbpt_part_alloc(st, SBPT_PART_ACTIVE, &pid1);
    if (rc != SBPT_OK)
        return rc;

    void* p0 = NULL;
    void* p1 = NULL;
    rc = sbpt_part_acquire_rw(st, pid0, &p0);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, pid1);
        return rc;
    }
    if (!mds_zs_part_valid(st, pid0, p0) || !sbpt_store_part_entry(st, pid0) || !sbpt_store_part_entry(st, pid1)) {
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return SBPT_ERR_CORRUPT;
    }
    rc = sbpt_part_acquire_rw(st, pid1, &p1);
    if (rc != SBPT_OK) {
        sbpt_part_release_rw(st, pid0, 0);
        (void)sbpt_part_free(st, pid1);
        return rc;
    }

    mds_zs_init_seq_part(st, p1, pid1);
    mds_zs_phdr_t* h0 = mds_zs_phdr(p0);
    mds_zs_phdr_t* h1 = mds_zs_phdr(p1);
    uint32_t left = h0->count / 2u;
    uint32_t right = h0->count - left;
    memcpy(mds_zs_ents(p1), mds_zs_ents(p0) + left, (size_t)right * sizeof(mds_zset_entry_t));
    h0->count = left;
    h1->count = right;

    rc = mds_zs_rt_get(st, &rt);
    if (rc == SBPT_OK) {
        if (pslot + 1u < sp) {
            size_t mv = (size_t)(sp - pslot - 1u);
            memmove(&rt.min_score[pslot + 2u], &rt.min_score[pslot + 1u], mv * sizeof(uint64_t));
            memmove(&rt.max_score[pslot + 2u], &rt.max_score[pslot + 1u], mv * sizeof(uint64_t));
            memmove(&rt.max_pfx8[pslot + 2u], &rt.max_pfx8[pslot + 1u], mv * sizeof(uint64_t));
            memmove(&rt.cum_count[pslot + 2u], &rt.cum_count[pslot + 1u], mv * sizeof(uint64_t));
            memmove(&rt.seq_pids[pslot + 2u], &rt.seq_pids[pslot + 1u], mv * sizeof(uint32_t));
        }
        rt.seq_pids[pslot + 1u] = pid1;
        rt.hdr->seq_parts = sp + 1u;
        uint64_t prev_c = pslot ? rt.cum_count[pslot - 1u] : 0u;
        rt.cum_count[pslot] = prev_c + left;
        rt.cum_count[pslot + 1u] = prev_c + left + right;
        mds_zs_sm(st)->seq_parts = sp + 1u;
        mds_zs_sync_seq_meta(st, pslot, pid0, p0);
        mds_zs_sync_seq_meta(st, pslot + 1u, pid1, p1);
        sbpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    }

    sbpt_part_release_rw(st, pid1, 1);
    sbpt_part_release_rw(st, pid0, 1);
    sbpt_store_mark_meta_dirty(st);
    return rc;
}

static int mds_zs_seq_insert(sbpt_store_t* st, double score, sbpt_dval_t mem_dv, const char* mem, size_t mlen)
{
    for (int attempt = 0; attempt < 8; attempt++) {
        uint32_t pslot = 0u;
        int rc = mds_zs_find_seq_part(st, score, mem, mlen, &pslot);
        if (rc != SBPT_OK)
            return rc;
        mds_zs_rt_t rt;
        rc = mds_zs_rt_get(st, &rt);
        if (rc != SBPT_OK || pslot >= rt.hdr->seq_parts)
            return SBPT_ERR_CORRUPT;
        uint32_t pid = rt.seq_pids[pslot];
        void* pbase = NULL;
        rc = sbpt_part_acquire_rw(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_zs_part_valid(st, pid, pbase)) {
            sbpt_part_release_rw(st, pid, 0);
            return SBPT_ERR_CORRUPT;
        }
        mds_zs_phdr_t* ph = mds_zs_phdr(pbase);
        if (ph->count >= ph->cap) {
            sbpt_part_release_rw(st, pid, 0);
            rc = mds_zs_split_seq_part(st, pslot);
            if (rc != SBPT_OK)
                return rc;
            continue;
        }
        mds_zset_entry_t* ents = mds_zs_ents(pbase);
        uint32_t idx = mds_zs_lower_bound(st, ents, ph->count, score, mem, mlen);
        if (idx < ph->count)
            memmove(&ents[idx + 1u], &ents[idx], (size_t)(ph->count - idx) * sizeof(mds_zset_entry_t));
        ents[idx].score = score;
        ents[idx].pad = 0u;
        ents[idx].member = mem_dv;
        ph->count++;
        uint32_t np = rt.hdr->seq_parts;
        for (uint32_t i = pslot; i < np; i++)
            rt.cum_count[i]++;
        sbpt_store_mark_routing_dirty(st, rt.off_cum + (size_t)pslot * sizeof(uint64_t),
            (size_t)(np - pslot) * sizeof(uint64_t));
        if (idx == 0u || idx + 1u == ph->count) {
            mds_zs_sync_seq_meta(st, pslot, pid, pbase);
        } else {
            uint32_t used = MDS_ZS_DATA_OFF + ph->count * (uint32_t)sizeof(mds_zset_entry_t);
            mds_zs_dhdr(pbase)->item_count = ph->count;
            mds_zs_dhdr(pbase)->used_bytes = used;
            sbpt_part_entry_t* pe = sbpt_store_part_entry(st, pid);
            if (pe) {
                pe->item_count = ph->count;
                pe->used_bytes = used;
                sbpt_store_mark_part_meta_dirty(st, pid);
            }
        }
        sbpt_part_release_rw(st, pid, 1);
        return SBPT_OK;
    }
    return SBPT_ERR_FULL;
}

static int mds_zs_seq_remove(sbpt_store_t* st, double score, const char* mem, size_t mlen)
{
    uint32_t pslot = 0u;
    int rc = mds_zs_find_seq_part(st, score, mem, mlen, &pslot);
    if (rc != SBPT_OK)
        return rc;
    mds_zs_rt_t rt;
    rc = mds_zs_rt_get(st, &rt);
    if (rc != SBPT_OK || pslot >= rt.hdr->seq_parts)
        return SBPT_ERR_CORRUPT;
    uint32_t pid = rt.seq_pids[pslot];
    void* pbase = NULL;
    rc = sbpt_part_acquire_rw(st, pid, &pbase);
    if (rc != SBPT_OK)
        return rc;
    if (!mds_zs_part_valid(st, pid, pbase)) {
        sbpt_part_release_rw(st, pid, 0);
        return SBPT_ERR_CORRUPT;
    }
    mds_zs_phdr_t* ph = mds_zs_phdr(pbase);
    mds_zset_entry_t* ents = mds_zs_ents(pbase);
    uint32_t idx = mds_zs_lower_bound(st, ents, ph->count, score, mem, mlen);
    if (idx < ph->count && mds_zs_cmp_entry_raw(st, &ents[idx], score, mem, mlen) == 0) {
        int edge = (idx == 0u || idx + 1u == ph->count);
        if (idx + 1u < ph->count)
            memmove(&ents[idx], &ents[idx + 1u], (size_t)(ph->count - idx - 1u) * sizeof(mds_zset_entry_t));
        ph->count--;
        uint32_t rem_cnt = ph->count;
        if (edge || rem_cnt == 0u) {
            mds_zs_sync_seq_meta(st, pslot, pid, pbase);
        } else {
            uint32_t used = MDS_ZS_DATA_OFF + rem_cnt * (uint32_t)sizeof(mds_zset_entry_t);
            mds_zs_dhdr(pbase)->item_count = rem_cnt;
            mds_zs_dhdr(pbase)->used_bytes = used;
            sbpt_part_entry_t* pe = sbpt_store_part_entry(st, pid);
            if (pe) {
                pe->item_count = rem_cnt;
                pe->used_bytes = used;
                sbpt_store_mark_part_meta_dirty(st, pid);
            }
        }
        sbpt_part_release_rw(st, pid, 1);

        mds_zset_smeta_t* sm = mds_zs_sm(st);
        uint32_t sp = rt.hdr->seq_parts;
        if (rem_cnt == 0u && sp > 1u) {
            if (pslot + 1u < sp) {
                size_t mv = (size_t)(sp - pslot - 1u);
                memmove(&rt.min_score[pslot], &rt.min_score[pslot + 1u], mv * sizeof(uint64_t));
                memmove(&rt.max_score[pslot], &rt.max_score[pslot + 1u], mv * sizeof(uint64_t));
                memmove(&rt.max_pfx8[pslot], &rt.max_pfx8[pslot + 1u], mv * sizeof(uint64_t));
                memmove(&rt.cum_count[pslot], &rt.cum_count[pslot + 1u], mv * sizeof(uint64_t));
                memmove(&rt.seq_pids[pslot], &rt.seq_pids[pslot + 1u], mv * sizeof(uint32_t));
            }
            sp--;
            rt.hdr->seq_parts = sp;
            sm->seq_parts = sp;
            for (uint32_t i = pslot; i < sp; i++)
                rt.cum_count[i]--;
            (void)sbpt_part_free(st, pid);
            sbpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
            sbpt_store_mark_meta_dirty(st);
        } else {
            for (uint32_t i = pslot; i < sp; i++)
                rt.cum_count[i]--;
            sbpt_store_mark_routing_dirty(st, rt.off_cum + (size_t)pslot * sizeof(uint64_t),
                (size_t)(sp - pslot) * sizeof(uint64_t));
        }
        return SBPT_OK;
    }
    sbpt_part_release_rw(st, pid, 0);
    return SBPT_ERR_CORRUPT;
}

int mds_zset_init(sbpt_store_t* st)
{
    if (!st)
        return SBPT_ERR_INVALID;
    mds_zset_smeta_t* sm = mds_zs_sm(st);
    if (sm->magic == MDS_ZSET_MAGIC)
        return SBPT_OK;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;

    uint32_t spid = SBPT_INVALID_ID;
    int rc = sbpt_part_alloc(st, SBPT_PART_ACTIVE, &spid);
    if (rc != SBPT_OK)
        return rc;
    void* pbase = NULL;
    rc = sbpt_part_acquire_rw(st, spid, &pbase);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, spid);
        return rc;
    }
    mds_zs_init_seq_part(st, pbase, spid);
    sbpt_part_release_rw(st, spid, 1);

    mds_zs_rt_t lay;
    rc = mds_zs_rt_layout(4u, 0u, &lay);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, spid);
        return rc;
    }
    rc = sbpt_store_routing_resize(st, lay.total_bytes);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, spid);
        return rc;
    }
    void* rbase = sbpt_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_zs_rt_hdr_t* rh = (mds_zs_rt_hdr_t*)rbase;
    rh->magic = MDS_ZSET_RT_MAGIC;
    rh->seq_parts = 1u;
    rh->seq_cap = 4u;
    rh->hash_parts = 0u;

    mds_zs_rt_t rt;
    rc = mds_zs_rt_bind(rbase, lay.total_bytes, &rt);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, spid);
        return rc;
    }
    rt.seq_pids[0] = spid;

    sm = mds_zs_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->seq_parts = 1u;
    sm->hash_epp = sbpt_store_part_size(st) / (uint32_t)sizeof(mds_zset_hslot_t);
    sm->active_blob_part = SBPT_INVALID_ID;
    rc = mds_zs_rehash(st, 32u);
    if (rc != SBPT_OK) {
        (void)sbpt_part_free(st, spid);
        memset(mds_zs_sm(st), 0, sizeof(*sm));
        return rc;
    }
    mds_zs_sm(st)->magic = MDS_ZSET_MAGIC;
    sbpt_store_mark_meta_dirty(st);
    return SBPT_OK;
}

int mds_zset_validate_open(const sbpt_store_t* st)
{
    if (!st)
        return SBPT_ERR_CORRUPT;
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    uint32_t psize = sbpt_store_part_size(st);
    uint32_t max_epp = psize / (uint32_t)sizeof(mds_zset_hslot_t);
    if (sm->magic != MDS_ZSET_MAGIC || sm->seq_parts == 0u
        || sm->hash_cap == 0u || sm->hash_cap > (1u << 30) || !sbpt_is_pow2_u32(sm->hash_cap)
        || sm->hash_epp == 0u || sm->hash_epp > max_epp || sm->hash_parts == 0u)
        return SBPT_ERR_CORRUPT;
    uint32_t expect_hp = (sm->hash_cap + sm->hash_epp - 1u) / sm->hash_epp;
    if (sm->hash_parts != expect_hp || sm->hash_used != sm->size
        || (uint64_t)sm->hash_used + (uint64_t)sm->hash_tombs >= (uint64_t)sm->hash_cap)
        return SBPT_ERR_CORRUPT;
    mds_zs_rt_t rt;
    if (mds_zs_rt_get_const(st, &rt) != SBPT_OK)
        return SBPT_ERR_CORRUPT;
    if (rt.hdr->seq_parts != sm->seq_parts || rt.hdr->hash_parts != sm->hash_parts)
        return SBPT_ERR_CORRUPT;
    uint32_t pcnt = sbpt_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return SBPT_ERR_OOM;
    uint64_t prev_c = 0u;
    uint64_t prev_max = 0u;
    int prev_nonempty = 0;
    for (uint32_t i = 0u; i < sm->seq_parts; i++) {
        uint32_t pid = rt.seq_pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const sbpt_part_entry_t* pe = sbpt_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & SBPT_PART_FREE) != 0u) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        if (sm->seq_parts > 1u && pe->item_count == 0u) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        if (rt.cum_count[i] < prev_c || rt.cum_count[i] - prev_c != (uint64_t)pe->item_count) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        prev_c = rt.cum_count[i];
        if (pe->item_count > 0u) {
            if (rt.min_score[i] > rt.max_score[i]) {
                free(seen);
                return SBPT_ERR_CORRUPT;
            }
            if (prev_nonempty && prev_max > rt.min_score[i]) {
                free(seen);
                return SBPT_ERR_CORRUPT;
            }
            prev_max = rt.max_score[i];
            prev_nonempty = 1;
        }
    }
    if (prev_c != sm->size) {
        free(seen);
        return SBPT_ERR_CORRUPT;
    }
    for (uint32_t i = 0u; i < sm->hash_parts; i++) {
        uint32_t pid = rt.hash_pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const sbpt_part_entry_t* pe = sbpt_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & SBPT_PART_FREE) != 0u) {
            free(seen);
            return SBPT_ERR_CORRUPT;
        }
    }
    free(seen);
    return SBPT_OK;
}

uint64_t mds_zset_size(const sbpt_store_t* st)
{
    return st ? mds_zs_sm_const(st)->size : 0u;
}

int mds_zset_add(sbpt_store_t* st, const char* mem, size_t mlen, double score, int* out_is_new)
{
    if (!st || (!mem && mlen > 0u) || isnan(score))
        return SBPT_ERR_TYPE;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    if (score == 0.0)
        score = 0.0;
    if (out_is_new)
        *out_is_new = 0;

    uint64_t h = sbpt_hash_bytes(mem, mlen) ^ 0x5A5E700000000001ull;
    uint32_t hslot = SBPT_INVALID_ID;
    double old_score = 0.0;
    sbpt_dval_t mem_dv = sbpt_dval_undef();
    int found = 0;
    int rc = mds_zs_hash_find(st, h, mem, mlen, &hslot, &old_score, &mem_dv, &found);
    if (rc != SBPT_OK)
        return rc;

    if (found) {
        if (old_score == score)
            return SBPT_OK;
        rc = mds_zs_seq_remove(st, old_score, mem, mlen);
        if (rc != SBPT_OK)
            return rc;
        rc = mds_zs_seq_insert(st, score, mem_dv, mem, mlen);
        if (rc != SBPT_OK) {
            (void)mds_zs_seq_insert(st, old_score, mem_dv, mem, mlen);
            return rc;
        }
        const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
        mds_zs_rt_t rt;
        rc = mds_zs_rt_get_const(st, &rt);
        if (rc != SBPT_OK || sm->hash_epp == 0u) {
            (void)mds_zs_seq_remove(st, score, mem, mlen);
            (void)mds_zs_seq_insert(st, old_score, mem_dv, mem, mlen);
            return SBPT_ERR_CORRUPT;
        }
        uint32_t hpi = hslot / sm->hash_epp;
        if (hpi >= sm->hash_parts) {
            (void)mds_zs_seq_remove(st, score, mem, mlen);
            (void)mds_zs_seq_insert(st, old_score, mem_dv, mem, mlen);
            return SBPT_ERR_CORRUPT;
        }
        uint32_t hpid = rt.hash_pids[hpi];
        void* hbase = NULL;
        rc = sbpt_part_acquire_rw(st, hpid, &hbase);
        if (rc != SBPT_OK) {
            (void)mds_zs_seq_remove(st, score, mem, mlen);
            (void)mds_zs_seq_insert(st, old_score, mem_dv, mem, mlen);
            return rc;
        }
        ((mds_zset_hslot_t*)hbase)[hslot - hpi * sm->hash_epp].score = score;
        sbpt_part_release_rw(st, hpid, 1);
        return SBPT_OK;
    }

    mds_zset_smeta_t* sm = mds_zs_sm(st);
    if (((uint64_t)sm->hash_used + (uint64_t)sm->hash_tombs + 1ull) * 10ull >= (uint64_t)sm->hash_cap * 7ull) {
        uint32_t nc = sm->hash_cap;
        if ((uint64_t)sm->hash_used * 2u >= (uint64_t)sm->hash_cap) {
            if (sm->hash_cap >= (1u << 30))
                return SBPT_ERR_FULL;
            nc = sm->hash_cap << 1;
        }
        rc = mds_zs_rehash(st, nc);
        if (rc != SBPT_OK)
            return rc;
        rc = mds_zs_hash_find(st, h, mem, mlen, &hslot, NULL, NULL, &found);
        if (rc != SBPT_OK)
            return rc;
    }
    if (hslot == SBPT_INVALID_ID)
        return SBPT_ERR_CORRUPT;

    rc = sbpt_dval_make_str(st, &mds_zs_sm(st)->active_blob_part, mem, mlen, &mem_dv);
    if (rc != SBPT_OK)
        return rc;
    rc = mds_zs_seq_insert(st, score, mem_dv, mem, mlen);
    if (rc != SBPT_OK) {
        sbpt_dval_release(st, mem_dv);
        return rc;
    }

    sm = mds_zs_sm(st);
    mds_zs_rt_t rt;
    rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || sm->hash_epp == 0u) {
        (void)mds_zs_seq_remove(st, score, mem, mlen);
        sbpt_dval_release(st, mem_dv);
        return SBPT_ERR_CORRUPT;
    }
    uint32_t hpi = hslot / sm->hash_epp;
    if (hpi >= sm->hash_parts) {
        (void)mds_zs_seq_remove(st, score, mem, mlen);
        sbpt_dval_release(st, mem_dv);
        return SBPT_ERR_CORRUPT;
    }
    uint32_t hpid = rt.hash_pids[hpi];
    void* hbase = NULL;
    rc = sbpt_part_acquire_rw(st, hpid, &hbase);
    if (rc != SBPT_OK) {
        (void)mds_zs_seq_remove(st, score, mem, mlen);
        sbpt_dval_release(st, mem_dv);
        return rc;
    }
    mds_zset_hslot_t* dst = &((mds_zset_hslot_t*)hbase)[hslot - hpi * sm->hash_epp];
    if (dst->state == 2u && sm->hash_tombs > 0u)
        sm->hash_tombs--;
    dst->hash = h;
    dst->score = score;
    dst->member = mem_dv;
    dst->state = 1u;
    sbpt_part_release_rw(st, hpid, 1);
    sm->hash_used++;
    sm->size++;
    if (out_is_new)
        *out_is_new = 1;
    return SBPT_OK;
}

int mds_zset_incr_by(sbpt_store_t* st, const char* mem, size_t mlen, double delta, double* out_score)
{
    if (!st || (!mem && mlen > 0u) || isnan(delta) || !out_score)
        return SBPT_ERR_INVALID;
    double cur = 0.0;
    int found = 0;
    int rc = mds_zset_score(st, mem, mlen, &cur, &found);
    if (rc != SBPT_OK)
        return rc;
    double ns = cur + delta;
    if (isnan(ns))
        return SBPT_ERR_INVALID;
    int is_new = 0;
    rc = mds_zset_add(st, mem, mlen, ns, &is_new);
    if (rc != SBPT_OK)
        return rc;
    *out_score = (ns == 0.0) ? 0.0 : ns;
    return SBPT_OK;
}

int mds_zset_score(sbpt_store_t* st, const char* mem, size_t mlen, double* out_score, int* out_found)
{
    if (!st || (!mem && mlen > 0u) || !out_found)
        return SBPT_ERR_INVALID;
    uint64_t h = sbpt_hash_bytes(mem, mlen) ^ 0x5A5E700000000001ull;
    return mds_zs_hash_find(st, h, mem, mlen, NULL, out_score, NULL, out_found);
}

int mds_zset_del(sbpt_store_t* st, const char* mem, size_t mlen, int* out_existed)
{
    if (!st || (!mem && mlen > 0u) || !out_existed)
        return SBPT_ERR_INVALID;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    *out_existed = 0;
    uint64_t h = sbpt_hash_bytes(mem, mlen) ^ 0x5A5E700000000001ull;
    uint32_t hslot = SBPT_INVALID_ID;
    double old_score = 0.0;
    sbpt_dval_t mem_dv = sbpt_dval_undef();
    int found = 0;
    int rc = mds_zs_hash_find(st, h, mem, mlen, &hslot, &old_score, &mem_dv, &found);
    if (rc != SBPT_OK || !found)
        return rc;

    rc = mds_zs_seq_remove(st, old_score, mem, mlen);
    if (rc != SBPT_OK)
        return rc;

    mds_zset_smeta_t* sm = mds_zs_sm(st);
    mds_zs_rt_t rt;
    rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || sm->hash_epp == 0u) {
        (void)mds_zs_seq_insert(st, old_score, mem_dv, mem, mlen);
        return SBPT_ERR_CORRUPT;
    }
    uint32_t hpi = hslot / sm->hash_epp;
    if (hpi >= sm->hash_parts) {
        (void)mds_zs_seq_insert(st, old_score, mem_dv, mem, mlen);
        return SBPT_ERR_CORRUPT;
    }
    uint32_t hpid = rt.hash_pids[hpi];
    void* hbase = NULL;
    rc = sbpt_part_acquire_rw(st, hpid, &hbase);
    if (rc != SBPT_OK) {
        (void)mds_zs_seq_insert(st, old_score, mem_dv, mem, mlen);
        return rc;
    }
    mds_zset_hslot_t* dst = &((mds_zset_hslot_t*)hbase)[hslot - hpi * sm->hash_epp];
    dst->state = 2u;
    dst->member = sbpt_dval_undef();
    sbpt_part_release_rw(st, hpid, 1);

    if (sm->hash_used > 0u)
        sm->hash_used--;
    sm->hash_tombs++;
    if (sm->size > 0u)
        sm->size--;
    if (sbpt_dval_is_ref(mem_dv))
        sbpt_dval_release(st, mem_dv);
    *out_existed = 1;
    return SBPT_OK;
}

int mds_zset_rank(sbpt_store_t* st, const char* mem, size_t mlen, int rev, uint64_t* out_rank, int* out_found)
{
    *out_found = 0;
    double sc = 0.0;
    int found = 0;
    int rc = mds_zset_score(st, mem, mlen, &sc, &found);
    if (rc != SBPT_OK || !found)
        return rc;
    uint32_t pslot = 0u;
    rc = mds_zs_find_seq_part(st, sc, mem, mlen, &pslot);
    if (rc != SBPT_OK)
        return rc;
    mds_zs_rt_t rt;
    rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || pslot >= rt.hdr->seq_parts)
        return SBPT_ERR_CORRUPT;
    uint64_t rank = pslot ? rt.cum_count[pslot - 1u] : 0u;
    uint32_t pid = rt.seq_pids[pslot];
    const void* pbase = NULL;
    rc = sbpt_part_acquire_ro(st, pid, &pbase);
    if (rc != SBPT_OK)
        return rc;
    if (!mds_zs_part_valid(st, pid, pbase)) {
        sbpt_part_release_ro(st, pid);
        return SBPT_ERR_CORRUPT;
    }
    const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
    rank += mds_zs_lower_bound(st, mds_zs_ents_const(pbase), ph->count, sc, mem, mlen);
    sbpt_part_release_ro(st, pid);
    uint64_t total = mds_zs_sm_const(st)->size;
    if (total == 0u || rank >= total)
        return SBPT_ERR_CORRUPT;
    *out_rank = rev ? (total - 1u - rank) : rank;
    *out_found = 1;
    return SBPT_OK;
}

int mds_zset_at(sbpt_store_t* st, uint64_t idx, sbpt_dval_t* out_mem, double* out_score, int* out_found)
{
    *out_found = 0;
    if (idx >= mds_zs_sm_const(st)->size)
        return SBPT_OK;
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->seq_parts == 0u)
        return SBPT_ERR_CORRUPT;
    uint32_t lo = 0u, hi = rt.hdr->seq_parts - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (rt.cum_count[mid] <= idx)
            lo = mid + 1u;
        else
            hi = mid;
    }
    uint64_t prev = lo ? rt.cum_count[lo - 1u] : 0u;
    uint64_t rem = idx - prev;
    uint32_t pid = rt.seq_pids[lo];
    const void* pbase = NULL;
    rc = sbpt_part_acquire_ro(st, pid, &pbase);
    if (rc != SBPT_OK)
        return rc;
    const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
    if (!mds_zs_part_valid(st, pid, pbase) || rem >= ph->count) {
        sbpt_part_release_ro(st, pid);
        return SBPT_ERR_CORRUPT;
    }
    const mds_zset_entry_t* e = &mds_zs_ents_const(pbase)[rem];
    if (out_mem)
        *out_mem = e->member;
    if (out_score)
        *out_score = e->score;
    sbpt_part_release_ro(st, pid);
    *out_found = 1;
    return SBPT_OK;
}

int mds_zset_range_rank(sbpt_store_t* st, uint64_t start, uint64_t stop, int reverse,
    mds_zset_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    if (sm->size == 0u || start > stop || start >= sm->size)
        return SBPT_OK;
    if (stop >= sm->size)
        stop = sm->size - 1u;
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->seq_parts == 0u)
        return SBPT_ERR_CORRUPT;

    uint64_t want64 = stop - start + 1u;
    if (want64 > SIZE_MAX / sizeof(mds_zset_entry_t))
        return SBPT_ERR_OOM;
    size_t want = (size_t)want64;
    mds_zset_entry_t* arr = (mds_zset_entry_t*)malloc(want * sizeof(mds_zset_entry_t));
    if (!arr)
        return SBPT_ERR_OOM;

    uint64_t lo = reverse ? (sm->size - 1u - stop) : start;
    uint64_t hi = reverse ? (sm->size - 1u - start) : stop;

    uint32_t plo = 0u, phi = rt.hdr->seq_parts - 1u;
    while (plo < phi) {
        uint32_t mid = plo + ((phi - plo) >> 1);
        if (rt.cum_count[mid] <= lo)
            plo = mid + 1u;
        else
            phi = mid;
    }

    size_t got = 0u;
    for (uint32_t p = plo; p < rt.hdr->seq_parts && got < want; p++) {
        uint64_t base = p ? rt.cum_count[p - 1u] : 0u;
        uint32_t cnt = (uint32_t)(rt.cum_count[p] - base);
        if (base > hi)
            break;
        if (cnt == 0u)
            continue;
        uint32_t pid = rt.seq_pids[p];
        const void* pbase = NULL;
        rc = sbpt_part_acquire_ro(st, pid, &pbase);
        if (rc != SBPT_OK) {
            free(arr);
            return rc;
        }
        const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
        if (!mds_zs_part_valid(st, pid, pbase)) {
            sbpt_part_release_ro(st, pid);
            free(arr);
            return SBPT_ERR_CORRUPT;
        }
        const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
        uint32_t s = (lo > base) ? (uint32_t)(lo - base) : 0u;
        uint32_t e = (hi + 1u < base + cnt) ? (uint32_t)(hi + 1u - base) : cnt;
        if (e > ph->count)
            e = ph->count;
        if (e > s && got < want) {
            size_t take = (size_t)(e - s);
            if (take > want - got)
                take = want - got;
            memcpy(arr + got, ents + s, take * sizeof(mds_zset_entry_t));
            got += take;
        }
        sbpt_part_release_ro(st, pid);
    }
    if (reverse && got > 1u) {
        for (size_t i = 0u, j = got - 1u; i < j; i++, j--) {
            mds_zset_entry_t tmp = arr[i];
            arr[i] = arr[j];
            arr[j] = tmp;
        }
    }
    *out_items = arr;
    *out_n = got;
    return SBPT_OK;
}

int mds_zset_range_score(sbpt_store_t* st, double lo, double hi, size_t offset, size_t limit, int reverse,
    mds_zset_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    if (isnan(lo) || isnan(hi) || lo > hi || limit == 0u || mds_zs_sm_const(st)->size == 0u)
        return SBPT_OK;
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->seq_parts == 0u)
        return SBPT_ERR_CORRUPT;

    uint32_t sp = rt.hdr->seq_parts;
    uint64_t lo_ord = sbpt_f64_to_ord(lo);
    uint64_t hi_ord = sbpt_f64_to_ord(hi);
    mds_zset_entry_t* arr = NULL;
    size_t n = 0u, cap = 0u, skipped = 0u;

    if (!reverse) {
        // Binary search first partition with max_score >= lo_ord (0 touches on skipped prefix partitions!)
        uint32_t p0 = 0u, p1 = sp;
        while (p0 < p1) {
            uint32_t mid = p0 + ((p1 - p0) >> 1);
            if (rt.max_score[mid] < lo_ord)
                p0 = mid + 1u;
            else
                p1 = mid;
        }
        for (uint32_t p = p0; p < sp && n < limit; p++) {
            uint64_t base = p ? rt.cum_count[p - 1u] : 0u;
            uint32_t cnt = (uint32_t)(rt.cum_count[p] - base);
            if (cnt == 0u)
                continue;
            if (rt.min_score[p] > hi_ord)
                break;
            // Fast skip completely-contained partitions when offset still exceeds cnt (0 data touches!)
            if (rt.min_score[p] >= lo_ord && rt.max_score[p] <= hi_ord
                && skipped <= offset && (size_t)cnt <= offset - skipped) {
                skipped += cnt;
                continue;
            }
            uint32_t pid = rt.seq_pids[p];
            const void* pbase = NULL;
            rc = sbpt_part_acquire_ro(st, pid, &pbase);
            if (rc != SBPT_OK) {
                free(arr);
                return rc;
            }
            const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
            if (!mds_zs_part_valid(st, pid, pbase)) {
                sbpt_part_release_ro(st, pid);
                free(arr);
                return SBPT_ERR_CORRUPT;
            }
            const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
            uint32_t ecnt = ph->count;
            uint32_t i = (rt.min_score[p] < lo_ord) ? mds_zs_lower_bound_score(ents, ecnt, lo) : 0u;
            int stop = 0;
            for (; i < ecnt && n < limit; i++) {
                if (ents[i].score > hi) {
                    stop = 1;
                    break;
                }
                if (skipped < offset) {
                    skipped++;
                    continue;
                }
                if (n == cap) {
                    size_t nc = cap ? (cap << 1) : 32u;
                    if (nc > SIZE_MAX / sizeof(mds_zset_entry_t)) {
                        sbpt_part_release_ro(st, pid);
                        free(arr);
                        return SBPT_ERR_OOM;
                    }
                    mds_zset_entry_t* na = arr ? (mds_zset_entry_t*)realloc(arr, nc * sizeof(mds_zset_entry_t))
                                               : (mds_zset_entry_t*)malloc(nc * sizeof(mds_zset_entry_t));
                    if (!na) {
                        sbpt_part_release_ro(st, pid);
                        free(arr);
                        return SBPT_ERR_OOM;
                    }
                    arr = na;
                    cap = nc;
                }
                arr[n++] = ents[i];
            }
            sbpt_part_release_ro(st, pid);
            if (stop)
                break;
        }
    } else {
        // Binary search last partition with min_score <= hi_ord
        uint32_t p0 = 0u, p1 = sp;
        while (p0 < p1) {
            uint32_t mid = p0 + ((p1 - p0) >> 1);
            if (rt.min_score[mid] <= hi_ord)
                p0 = mid + 1u;
            else
                p1 = mid;
        }
        for (uint32_t p = p0; p-- > 0u && n < limit;) {
            uint64_t base = p ? rt.cum_count[p - 1u] : 0u;
            uint32_t cnt = (uint32_t)(rt.cum_count[p] - base);
            if (cnt == 0u)
                continue;
            if (rt.max_score[p] < lo_ord)
                break;
            if (rt.min_score[p] >= lo_ord && rt.max_score[p] <= hi_ord
                && skipped <= offset && (size_t)cnt <= offset - skipped) {
                skipped += cnt;
                continue;
            }
            uint32_t pid = rt.seq_pids[p];
            const void* pbase = NULL;
            rc = sbpt_part_acquire_ro(st, pid, &pbase);
            if (rc != SBPT_OK) {
                free(arr);
                return rc;
            }
            const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
            if (!mds_zs_part_valid(st, pid, pbase)) {
                sbpt_part_release_ro(st, pid);
                free(arr);
                return SBPT_ERR_CORRUPT;
            }
            const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
            uint32_t ecnt = ph->count;
            uint32_t end_i = (rt.max_score[p] > hi_ord) ? mds_zs_upper_bound_score(ents, ecnt, hi) : ecnt;
            int stop = 0;
            for (uint32_t i = end_i; i-- > 0u && n < limit;) {
                if (ents[i].score < lo) {
                    stop = 1;
                    break;
                }
                if (skipped < offset) {
                    skipped++;
                    continue;
                }
                if (n == cap) {
                    size_t nc = cap ? (cap << 1) : 32u;
                    if (nc > SIZE_MAX / sizeof(mds_zset_entry_t)) {
                        sbpt_part_release_ro(st, pid);
                        free(arr);
                        return SBPT_ERR_OOM;
                    }
                    mds_zset_entry_t* na = arr ? (mds_zset_entry_t*)realloc(arr, nc * sizeof(mds_zset_entry_t))
                                               : (mds_zset_entry_t*)malloc(nc * sizeof(mds_zset_entry_t));
                    if (!na) {
                        sbpt_part_release_ro(st, pid);
                        free(arr);
                        return SBPT_ERR_OOM;
                    }
                    arr = na;
                    cap = nc;
                }
                arr[n++] = ents[i];
            }
            sbpt_part_release_ro(st, pid);
            if (stop)
                break;
        }
    }
    *out_items = arr;
    *out_n = n;
    return SBPT_OK;
}

// O(log P) meta-resident score count: interior partitions summed from cum_count[] with 0 data touches!
int mds_zset_count_score(sbpt_store_t* st, double lo, double hi, uint64_t* out_cnt)
{
    *out_cnt = 0u;
    if (isnan(lo) || isnan(hi) || lo > hi || mds_zs_sm_const(st)->size == 0u)
        return SBPT_OK;
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->seq_parts == 0u)
        return SBPT_ERR_CORRUPT;

    uint32_t sp = rt.hdr->seq_parts;
    uint64_t lo_ord = sbpt_f64_to_ord(lo);
    uint64_t hi_ord = sbpt_f64_to_ord(hi);

    // First partition with max_score >= lo_ord
    uint32_t p0 = 0u, p1 = sp;
    while (p0 < p1) {
        uint32_t mid = p0 + ((p1 - p0) >> 1);
        if (rt.max_score[mid] < lo_ord)
            p0 = mid + 1u;
        else
            p1 = mid;
    }

    uint64_t cnt = 0u;
    for (uint32_t p = p0; p < sp; p++) {
        uint64_t base = p ? rt.cum_count[p - 1u] : 0u;
        uint32_t pcnt = (uint32_t)(rt.cum_count[p] - base);
        if (pcnt == 0u)
            continue;
        if (rt.min_score[p] > hi_ord)
            break;
        if (rt.min_score[p] >= lo_ord && rt.max_score[p] <= hi_ord) {
            // Completely inside [lo, hi]: 0 data-partition touches!
            cnt += pcnt;
            continue;
        }
        uint32_t pid = rt.seq_pids[p];
        const void* pbase = NULL;
        rc = sbpt_part_acquire_ro(st, pid, &pbase);
        if (rc != SBPT_OK)
            return rc;
        if (!mds_zs_part_valid(st, pid, pbase)) {
            sbpt_part_release_ro(st, pid);
            return SBPT_ERR_CORRUPT;
        }
        const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
        const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
        uint32_t s = (rt.min_score[p] < lo_ord) ? mds_zs_lower_bound_score(ents, ph->count, lo) : 0u;
        uint32_t e = (rt.max_score[p] > hi_ord) ? mds_zs_upper_bound_score(ents, ph->count, hi) : ph->count;
        if (e > s)
            cnt += (uint64_t)(e - s);
        sbpt_part_release_ro(st, pid);
    }
    *out_cnt = cnt;
    return SBPT_OK;
}

static int mds_zs_del_dval(sbpt_store_t* st, sbpt_dval_t dv, int* out_ex)
{
    if (sbpt_dval_tag(dv) == (uint8_t)SBPT_VAL_STR_INLINE) {
        char tmp[15];
        size_t len = sbpt_dval_inline_str_bytes(dv, tmp);
        return mds_zset_del(st, tmp, len, out_ex);
    }
    uint8_t* buf = NULL;
    size_t len = 0u;
    int rc = sbpt_dval_read_payload(st, dv, &buf, &len);
    if (rc != SBPT_OK)
        return rc;
    rc = mds_zset_del(st, (const char*)buf, len, out_ex);
    free(buf);
    return rc;
}

int mds_zset_rem_score(sbpt_store_t* st, double lo, double hi, uint64_t* out_removed)
{
    *out_removed = 0u;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    mds_zset_entry_t* items = NULL;
    size_t n = 0u;
    int rc = mds_zset_range_score(st, lo, hi, 0u, SIZE_MAX, 0, &items, &n);
    if (rc != SBPT_OK || n == 0u) {
        free(items);
        return rc;
    }
    uint64_t rem = 0u;
    for (size_t i = 0u; i < n; i++) {
        int ex = 0;
        rc = mds_zs_del_dval(st, items[i].member, &ex);
        if (rc != SBPT_OK) {
            free(items);
            return rc;
        }
        if (ex)
            rem++;
    }
    free(items);
    *out_removed = rem;
    return SBPT_OK;
}

int mds_zset_rem_rank(sbpt_store_t* st, uint64_t start, uint64_t stop, uint64_t* out_removed)
{
    *out_removed = 0u;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    mds_zset_entry_t* items = NULL;
    size_t n = 0u;
    int rc = mds_zset_range_rank(st, start, stop, 0, &items, &n);
    if (rc != SBPT_OK || n == 0u) {
        free(items);
        return rc;
    }
    uint64_t rem = 0u;
    for (size_t i = 0u; i < n; i++) {
        int ex = 0;
        rc = mds_zs_del_dval(st, items[i].member, &ex);
        if (rc != SBPT_OK) {
            free(items);
            return rc;
        }
        if (ex)
            rem++;
    }
    free(items);
    *out_removed = rem;
    return SBPT_OK;
}

int mds_zset_pop(sbpt_store_t* st, int is_max, sbpt_dval_t* out_mem, double* out_score, int* out_ok)
{
    *out_ok = 0;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    uint64_t sz = mds_zs_sm_const(st)->size;
    if (sz == 0u)
        return SBPT_OK;
    sbpt_dval_t mem = sbpt_dval_undef();
    double sc = 0.0;
    int found = 0;
    int rc = mds_zset_at(st, is_max ? (sz - 1u) : 0u, &mem, &sc, &found);
    if (rc != SBPT_OK || !found)
        return rc;
    sbpt_dval_t cloned = sbpt_dval_undef();
    rc = sbpt_dval_clone(st, &mds_zs_sm(st)->active_blob_part, mem, &cloned);
    if (rc != SBPT_OK)
        return rc;
    int ex = 0;
    rc = mds_zs_del_dval(st, mem, &ex);
    if (rc != SBPT_OK || !ex) {
        if (sbpt_dval_is_ref(cloned))
            sbpt_dval_release(st, cloned);
        return (rc != SBPT_OK) ? rc : SBPT_ERR_CORRUPT;
    }
    *out_mem = cloned;
    *out_score = sc;
    *out_ok = 1;
    return SBPT_OK;
}

int mds_zset_clear(sbpt_store_t* st)
{
    if (!st)
        return SBPT_ERR_INVALID;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    uint32_t pc = sbpt_store_part_count(st);
    for (uint32_t p = 0u; p < pc; p++)
        (void)sbpt_part_free(st, p);
    sbpt_store_val_discard_retired(st);
    memset(mds_zs_sm(st), 0, sizeof(mds_zset_smeta_t));
    return mds_zset_init(st);
}

typedef struct {
    uint32_t part_idx;
    uint32_t entry_idx;
    sbpt_dval_t old_dv;
    sbpt_dval_t fresh_dv;
} mds_zs_swap_t;

// Structural ZSet compaction: merge sparse seq partitions, shrink/clean hash table, defragment member blobs
int mds_zset_compact(sbpt_store_t* st)
{
    if (!st)
        return SBPT_ERR_INVALID;
    if (sbpt_store_is_readonly(st))
        return SBPT_ERR_RDONLY;
    mds_zs_rt_t rt;
    int rc = mds_zs_rt_get_const(st, &rt);
    if (rc != SBPT_OK || rt.hdr->seq_parts == 0u)
        return rc;

    // Pass 1: Merge sparse adjacent seq partitions (<= 85% fill)
    uint32_t sp = rt.hdr->seq_parts;
    uint32_t* spids = (uint32_t*)calloc((size_t)sp, sizeof(uint32_t));
    if (!spids)
        return SBPT_ERR_OOM;
    memcpy(spids, rt.seq_pids, (size_t)sp * sizeof(uint32_t));

    int mutated_seq = 0;
    uint32_t out_n = 0u;
    for (uint32_t i = 0u; i < sp; i++) {
        uint32_t pid1 = spids[i];
        void* p1 = NULL;
        rc = sbpt_part_acquire_rw(st, pid1, &p1);
        if (rc != SBPT_OK) {
            for (uint32_t j = i; j < sp; j++)
                spids[out_n++] = spids[j];
            sp = out_n;
            goto rebuild_seq_rt;
        }
        if (!mds_zs_part_valid(st, pid1, p1)) {
            sbpt_part_release_rw(st, pid1, 0);
            for (uint32_t j = i; j < sp; j++)
                spids[out_n++] = spids[j];
            sp = out_n;
            rc = SBPT_ERR_CORRUPT;
            goto rebuild_seq_rt;
        }
        mds_zs_phdr_t* h1 = mds_zs_phdr(p1);
        if (h1->count == 0u && (out_n > 0u || i + 1u < sp)) {
            sbpt_part_release_rw(st, pid1, 0);
            (void)sbpt_part_free(st, pid1);
            mutated_seq = 1;
            continue;
        }
        if (out_n == 0u) {
            sbpt_part_release_rw(st, pid1, 0);
            spids[out_n++] = pid1;
            continue;
        }
        uint32_t pid0 = spids[out_n - 1u];
        void* p0 = NULL;
        rc = sbpt_part_acquire_rw(st, pid0, &p0);
        if (rc != SBPT_OK) {
            sbpt_part_release_rw(st, pid1, 0);
            for (uint32_t j = i; j < sp; j++)
                spids[out_n++] = spids[j];
            sp = out_n;
            goto rebuild_seq_rt;
        }
        if (!mds_zs_part_valid(st, pid0, p0)) {
            sbpt_part_release_rw(st, pid0, 0);
            sbpt_part_release_rw(st, pid1, 0);
            for (uint32_t j = i; j < sp; j++)
                spids[out_n++] = spids[j];
            sp = out_n;
            rc = SBPT_ERR_CORRUPT;
            goto rebuild_seq_rt;
        }
        mds_zs_phdr_t* h0 = mds_zs_phdr(p0);
        uint32_t merge_cap = (h0->cap * 85u) / 100u;
        if ((uint64_t)h0->count + (uint64_t)h1->count <= (uint64_t)merge_cap) {
            memcpy(mds_zs_ents(p0) + h0->count, mds_zs_ents_const(p1), (size_t)h1->count * sizeof(mds_zset_entry_t));
            h0->count += h1->count;
            sbpt_part_release_rw(st, pid0, 1);
            sbpt_part_release_rw(st, pid1, 0);
            (void)sbpt_part_free(st, pid1);
            mutated_seq = 1;
        } else {
            sbpt_part_release_rw(st, pid0, 0);
            sbpt_part_release_rw(st, pid1, 0);
            spids[out_n++] = pid1;
        }
    }
    sp = out_n;

    // Pass 2: Defragment member dval blobs when fragmented (atomic rollback if hash rebuild fails)
    uint32_t psize = sbpt_store_part_size(st);
    uint32_t pcnt = sbpt_store_part_count(st);
    uint8_t* bseen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    uint64_t live_blob_bytes = 0u;
    uint64_t n_blob_parts = 0u;
    if (bseen) {
        for (uint32_t i = 0u; i < sp; i++) {
            const void* pbase = NULL;
            if (sbpt_part_acquire_ro(st, spids[i], &pbase) != SBPT_OK)
                continue;
            const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
            const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
            uint32_t cnt = ph->count;
            for (uint32_t k = 0u; k < cnt; k++) {
                sbpt_dval_t m = ents[k].member;
                if (sbpt_dval_is_ref(m)) {
                    uint32_t bpid = sbpt_dval_ref_part(m);
                    uint32_t blen = sbpt_dval_ref_len(m);
                    live_blob_bytes += (uint64_t)blen + 16u;
                    if (bpid < pcnt && !bseen[bpid]) {
                        bseen[bpid] = 1u;
                        n_blob_parts++;
                    }
                    if ((sbpt_dval_meta(m) & SBPT_VAL_META_CHUNKED) != 0u && blen > psize)
                        n_blob_parts += (uint64_t)(blen / psize);
                }
            }
            sbpt_part_release_ro(st, spids[i]);
        }
        free(bseen);
    }

    int defragged_blobs = 0;
    if (n_blob_parts > 0u && n_blob_parts * (uint64_t)psize > live_blob_bytes + (uint64_t)psize) {
        uint32_t new_active = SBPT_INVALID_ID;
        mds_zs_swap_t* swaps = NULL;
        size_t n_swaps = 0u, cap_swaps = 0u;
        for (uint32_t i = 0u; i < sp && rc == SBPT_OK; i++) {
            void* pbase = NULL;
            rc = sbpt_part_acquire_rw(st, spids[i], &pbase);
            if (rc != SBPT_OK)
                break;
            mds_zs_phdr_t* ph = mds_zs_phdr(pbase);
            mds_zset_entry_t* ents = mds_zs_ents(pbase);
            uint32_t cnt = ph->count;
            int dirty = 0;
            for (uint32_t k = 0u; k < cnt; k++) {
                sbpt_dval_t cur = ents[k].member;
                if (sbpt_dval_is_ref(cur)) {
                    if (n_swaps == cap_swaps) {
                        size_t nc = cap_swaps ? (cap_swaps << 1) : 64u;
                        if (nc > SIZE_MAX / sizeof(mds_zs_swap_t)) {
                            rc = SBPT_ERR_OOM;
                            break;
                        }
                        mds_zs_swap_t* nr = swaps ? (mds_zs_swap_t*)realloc(swaps, nc * sizeof(mds_zs_swap_t))
                                                  : (mds_zs_swap_t*)malloc(nc * sizeof(mds_zs_swap_t));
                        if (!nr) {
                            rc = SBPT_ERR_OOM;
                            break;
                        }
                        swaps = nr;
                        cap_swaps = nc;
                    }
                    sbpt_dval_t fresh = sbpt_dval_undef();
                    rc = sbpt_dval_clone(st, &new_active, cur, &fresh);
                    if (rc != SBPT_OK)
                        break;
                    swaps[n_swaps].part_idx = i;
                    swaps[n_swaps].entry_idx = k;
                    swaps[n_swaps].old_dv = cur;
                    swaps[n_swaps].fresh_dv = fresh;
                    n_swaps++;
                    ents[k].member = fresh;
                    dirty = 1;
                }
            }
            sbpt_part_release_rw(st, spids[i], dirty);
        }
        if (rc == SBPT_OK) {
            // Rebuild hash table fresh directly from seq entries so hash slots point to fresh member dvals!
            mds_zset_smeta_t* sm = mds_zs_sm(st);
            uint32_t target_cap = 32u;
            while (target_cap < (1u << 30) && (uint64_t)sm->size * 10u >= (uint64_t)target_cap * 6u)
                target_cap <<= 1;
            uint32_t hepp = sm->hash_epp;
            uint32_t old_hp = sm->hash_parts;
            uint32_t new_hp = (target_cap + hepp - 1u) / hepp;
            uint64_t hinv = sbpt_fastdiv32_inv(hepp);
            uint32_t* old_hpids = (uint32_t*)calloc((size_t)(old_hp ? old_hp : 1u), sizeof(uint32_t));
            uint32_t* new_hpids = (uint32_t*)calloc((size_t)(new_hp ? new_hp : 1u), sizeof(uint32_t));
            if (!old_hpids || !new_hpids) {
                rc = SBPT_ERR_OOM;
            } else {
                if (mds_zs_rt_get_const(st, &rt) == SBPT_OK && old_hp > 0u)
                    memcpy(old_hpids, rt.hash_pids, (size_t)old_hp * sizeof(uint32_t));
                uint32_t alloc_hp = 0u;
                for (uint32_t i = 0u; i < new_hp && rc == SBPT_OK; i++) {
                    uint32_t pid = SBPT_INVALID_ID;
                    rc = sbpt_part_alloc(st, SBPT_PART_ACTIVE, &pid);
                    if (rc != SBPT_OK)
                        break;
                    new_hpids[alloc_hp++] = pid;
                    void* hb = NULL;
                    rc = sbpt_part_acquire_rw(st, pid, &hb);
                    if (rc != SBPT_OK)
                        break;
                    uint32_t cip = (i + 1u == new_hp) ? (target_cap - i * hepp) : hepp;
                    uint32_t used = cip * (uint32_t)sizeof(mds_zset_hslot_t);
                    if (used > psize)
                        used = psize;
                    memset(hb, 0, used);
                    sbpt_part_set_used(st, pid, used);
                    sbpt_part_release_rw(st, pid, 1);
                }
                uint32_t live = 0u;
                uint32_t mask = target_cap - 1u;
                for (uint32_t i = 0u; i < sp && rc == SBPT_OK; i++) {
                    const void* pbase = NULL;
                    rc = sbpt_part_acquire_ro(st, spids[i], &pbase);
                    if (rc != SBPT_OK)
                        break;
                    const mds_zs_phdr_t* ph = mds_zs_phdr_const(pbase);
                    const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
                    uint32_t cnt = ph->count;
                    for (uint32_t k = 0u; k < cnt && rc == SBPT_OK; k++) {
                        uint64_t mh = 0u;
                        if (sbpt_dval_tag(ents[k].member) == (uint8_t)SBPT_VAL_STR_INLINE) {
                            char tmp[15];
                            size_t ml = sbpt_dval_inline_str_bytes(ents[k].member, tmp);
                            mh = sbpt_hash_bytes(tmp, ml) ^ 0x5A5E700000000001ull;
                        } else if ((sbpt_dval_meta(ents[k].member) & SBPT_VAL_META_CHUNKED) == 0u) {
                            const uint8_t* ptr = NULL;
                            size_t ml = 0u;
                            uint32_t rpid = SBPT_INVALID_ID;
                            rc = sbpt_dval_pin_ro(st, ents[k].member, &ptr, &ml, &rpid);
                            if (rc != SBPT_OK)
                                break;
                            mh = sbpt_hash_bytes(ptr, ml) ^ 0x5A5E700000000001ull;
                            sbpt_dval_unpin_ro(st, rpid);
                        } else {
                            uint8_t* mb = NULL;
                            size_t ml = 0u;
                            rc = sbpt_dval_read_payload(st, ents[k].member, &mb, &ml);
                            if (rc != SBPT_OK)
                                break;
                            mh = sbpt_hash_bytes(mb, ml) ^ 0x5A5E700000000001ull;
                            free(mb);
                        }
                        uint32_t slot = (uint32_t)mh & mask;
                        uint32_t step = 0u;
                        for (; step < target_cap; step++) {
                            uint32_t npi = sbpt_fastdiv32_q(slot, hepp, hinv);
                            if (npi >= new_hp) {
                                rc = SBPT_ERR_CORRUPT;
                                break;
                            }
                            void* nb = NULL;
                            rc = sbpt_part_acquire_rw(st, new_hpids[npi], &nb);
                            if (rc != SBPT_OK)
                                break;
                            mds_zset_hslot_t* dst = &((mds_zset_hslot_t*)nb)[slot - npi * hepp];
                            if (dst->state == 0u) {
                                dst->hash = mh;
                                dst->score = ents[k].score;
                                dst->member = ents[k].member;
                                dst->state = 1u;
                                sbpt_part_release_rw(st, new_hpids[npi], 1);
                                live++;
                                break;
                            }
                            sbpt_part_release_rw(st, new_hpids[npi], 0);
                            slot = (slot + 1u) & mask;
                        }
                        if (rc == SBPT_OK && step >= target_cap)
                            rc = SBPT_ERR_CORRUPT;
                    }
                    sbpt_part_release_ro(st, spids[i]);
                }
                if (rc == SBPT_OK) {
                    rc = mds_zs_rt_resize_arrays(st, sp, new_hp, new_hpids);
                    if (rc == SBPT_OK) {
                        sm = mds_zs_sm(st);
                        sm->hash_cap = target_cap;
                        sm->hash_parts = new_hp;
                        sm->hash_used = live;
                        sm->hash_tombs = 0u;
                        if (new_active != SBPT_INVALID_ID)
                            sm->active_blob_part = new_active;
                        defragged_blobs = 1;
                        for (uint32_t i = 0u; i < old_hp; i++)
                            (void)sbpt_part_free(st, old_hpids[i]);
                    }
                }
                if (rc != SBPT_OK) {
                    for (uint32_t i = 0u; i < alloc_hp; i++)
                        (void)sbpt_part_free(st, new_hpids[i]);
                }
            }
            free(old_hpids);
            free(new_hpids);
        }
        if (rc == SBPT_OK) {
            // Release old member blobs ONLY AFTER both seq & hash tables switched to fresh blobs!
            for (size_t i = 0u; i < n_swaps; i++)
                sbpt_dval_release(st, swaps[i].old_dv);
        } else {
            // Roll back seq member pointers back to old_dv and release fresh_dv clones
            for (size_t i = 0u; i < n_swaps; i++) {
                void* pbase = NULL;
                if (sbpt_part_acquire_rw(st, spids[swaps[i].part_idx], &pbase) == SBPT_OK) {
                    mds_zs_ents(pbase)[swaps[i].entry_idx].member = swaps[i].old_dv;
                    sbpt_part_release_rw(st, spids[swaps[i].part_idx], 1);
                }
                sbpt_dval_release(st, swaps[i].fresh_dv);
            }
        }
        free(swaps);
    }

    // Pass 3: If blobs were not rebuilt above, still clean tombstones / shrink oversized hash table
    if (rc == SBPT_OK && !defragged_blobs) {
        mds_zset_smeta_t* sm = mds_zs_sm(st);
        uint32_t target_cap = 32u;
        while (target_cap < (1u << 30) && (uint64_t)sm->hash_used * 10u >= (uint64_t)target_cap * 6u)
            target_cap <<= 1;
        if (sm->hash_tombs > 0u || target_cap < sm->hash_cap)
            rc = mds_zs_rehash(st, target_cap);
    }

rebuild_seq_rt:
    // Pass 4: Rebuild clean seq routing arrays (min_score, max_score, max_pfx8, cum_count, seq_pids)
    if (rc == SBPT_OK || mutated_seq) {
        int rrc = SBPT_OK;
        uint32_t sc = 4u;
        while (sc < sp)
            sc <<= 1;
        mds_zs_rt_t cur_rt;
        rrc = mds_zs_rt_get_const(st, &cur_rt);
        if (rrc == SBPT_OK) {
            uint32_t hp = cur_rt.hdr->hash_parts;
            uint32_t* hpids = (uint32_t*)calloc((size_t)(hp ? hp : 1u), sizeof(uint32_t));
            if (!hpids) {
                rrc = SBPT_ERR_OOM;
            } else {
                if (hp > 0u)
                    memcpy(hpids, cur_rt.hash_pids, (size_t)hp * sizeof(uint32_t));
                mds_zs_rt_t lay;
                rrc = mds_zs_rt_layout(sc, hp, &lay);
                if (rrc == SBPT_OK)
                    rrc = sbpt_store_routing_resize(st, lay.total_bytes);
                if (rrc == SBPT_OK) {
                    void* nbase = sbpt_store_routing_ptr(st, NULL);
                    memset(nbase, 0, lay.total_bytes);
                    mds_zs_rt_hdr_t* nh = (mds_zs_rt_hdr_t*)nbase;
                    nh->magic = MDS_ZSET_RT_MAGIC;
                    nh->seq_parts = sp;
                    nh->seq_cap = sc;
                    nh->hash_parts = hp;
                    mds_zs_rt_t nrt;
                    rrc = mds_zs_rt_bind(nbase, lay.total_bytes, &nrt);
                    if (rrc == SBPT_OK) {
                        if (hp > 0u)
                            memcpy(nrt.hash_pids, hpids, (size_t)hp * sizeof(uint32_t));
                        uint64_t total_sz = 0u;
                        for (uint32_t i = 0u; i < sp && rrc == SBPT_OK; i++) {
                            void* pbase = NULL;
                            rrc = sbpt_part_acquire_rw(st, spids[i], &pbase);
                            if (rrc != SBPT_OK)
                                break;
                            mds_zs_phdr_t* ph = mds_zs_phdr(pbase);
                            nrt.seq_pids[i] = spids[i];
                            total_sz += ph->count;
                            nrt.cum_count[i] = total_sz;
                            mds_zs_sync_seq_meta(st, i, spids[i], pbase);
                            sbpt_part_release_rw(st, spids[i], 1);
                        }
                        if (rrc == SBPT_OK) {
                            mds_zs_sm(st)->seq_parts = sp;
                            mds_zs_sm(st)->size = total_sz;
                            sbpt_store_mark_routing_dirty(st, 0u, nrt.total_bytes);
                            sbpt_store_mark_meta_dirty(st);
                        }
                    }
                }
                free(hpids);
            }
        }
        if (rc == SBPT_OK)
            rc = rrc;
    }

    free(spids);
    return rc;
}
