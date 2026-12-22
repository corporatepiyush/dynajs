#include "mds-lru.h"
#include "lru-alloc.h"

#include <stdlib.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define MDS_LRU_SIMD_NEON 1
#elif defined(__SSE2__)
#include <emmintrin.h>
#define MDS_LRU_SIMD_SSE2 1
#endif

#define MDS_LRU_RT_MAGIC 0x4D444C49u
#define MDS_LRU_HDR_OFF 64u
#define MDS_LRU_CTRL_EMPTY 0x80u
#define MDS_LRU_CTRL_DEL 0xFEu

// 16-way SwissTable group block: 16B ctrl + 64B node_ids = 80B exact (single cache line!)
typedef struct {
    uint8_t ctrl[16];
    uint32_t nids[16];
} mds_lru_hblk_t;

_Static_assert(sizeof(mds_lru_hblk_t) == 80, "mds_lru_hblk_t must be 80 bytes");

// Meta-resident 8-byte MRU/LRU + freelist link inside idx.mds (1-touch get!)
typedef struct {
    uint32_t prev;
    uint32_t next;
} mds_lru_link_t;

_Static_assert(sizeof(mds_lru_link_t) == 8, "mds_lru_link_t must be 8 bytes");

// Meta-resident idx.mds header: [hdr | node_pids | hash_pids | links]
typedef struct {
    uint32_t magic;
    uint32_t node_parts;
    uint32_t node_part_cap;
    uint32_t hash_parts;
    uint32_t hash_part_cap;
    uint32_t link_cap;
    uint64_t reserved;
} mds_lru_rt_hdr_t;

_Static_assert(sizeof(mds_lru_rt_hdr_t) == 32, "mds_lru_rt_hdr_t must be 32 bytes");

typedef struct {
    mds_lru_rt_hdr_t* hdr;
    uint32_t* node_pids;
    uint32_t* hash_pids;
    mds_lru_link_t* links;
    size_t off_npids;
    size_t off_hpids;
    size_t off_links;
    size_t total_bytes;
} mds_lru_rt_t;

static inline uint32_t mds_lru_nshift(const lru_store_t* st)
{
    return lru_store_part_shift(st) - 6u;
}

static inline uint32_t mds_lru_expected_nepp(const lru_store_t* st)
{
    uint32_t psize = lru_store_part_size(st);
    return (psize > MDS_LRU_HDR_OFF) ? ((psize - MDS_LRU_HDR_OFF) >> 6) : 0u;
}

// Branchless division by nepp = (2^nsh - 1) for nsh >= 10 (eliminates 14-cycle hardware udiv!)
static inline void mds_lru_nid_loc(uint32_t nid, uint32_t nsh, uint32_t nepp, uint32_t* out_pi, uint32_t* out_loc)
{
    if (__builtin_expect(nid < nepp, 0)) {
        *out_pi = 0u;
        *out_loc = nid;
        return;
    }
    uint64_t t = (uint64_t)nid + 1u;
    t += t >> nsh;
    t += t >> (nsh << 1);
    uint32_t pi = (uint32_t)(t >> nsh);
    uint32_t loc = nid - pi * nepp;
    if (__builtin_expect(loc >= nepp, 0)) {
        pi++;
        loc -= nepp;
    }
    *out_pi = pi;
    *out_loc = loc;
}

// 512 blocks/64KiB (41024B <= 65536B), 524288 blocks/64MiB -> exact power of 2 = 1 << (pshift - 7)
static inline uint32_t mds_lru_hbshift(const lru_store_t* st)
{
    return lru_store_part_shift(st) - 7u;
}

static inline uint32_t mds_lru_expected_hepp(const lru_store_t* st)
{
    return 1u << (mds_lru_hbshift(st) + 4u);
}

static inline uint8_t mds_lru_h2(uint64_t h)
{
    return (uint8_t)((h >> 57) & 0x7Fu);
}

static inline mds_lru_smeta_t* mds_lru_sm(lru_store_t* st)
{
    return (mds_lru_smeta_t*)lru_store_smeta(st);
}

static inline const mds_lru_smeta_t* mds_lru_sm_const(const lru_store_t* st)
{
    return (const mds_lru_smeta_t*)lru_store_smeta_const(st);
}

static inline lru_dpart_hdr_t* mds_lru_dhdr(void* pbase)
{
    return (lru_dpart_hdr_t*)pbase;
}

static inline const lru_dpart_hdr_t* mds_lru_dhdr_const(const void* pbase)
{
    return (const lru_dpart_hdr_t*)pbase;
}

static inline mds_lru_node_t* mds_lru_nodes_ptr(void* pbase)
{
    return (mds_lru_node_t*)(void*)((uint8_t*)pbase + MDS_LRU_HDR_OFF);
}

static inline const mds_lru_node_t* mds_lru_nodes_const(const void* pbase)
{
    return (const mds_lru_node_t*)(const void*)((const uint8_t*)pbase + MDS_LRU_HDR_OFF);
}

static inline mds_lru_hblk_t* mds_lru_hblks_ptr(void* pbase)
{
    return (mds_lru_hblk_t*)(void*)((uint8_t*)pbase + MDS_LRU_HDR_OFF);
}

static inline const mds_lru_hblk_t* mds_lru_hblks_const(const void* pbase)
{
    return (const mds_lru_hblk_t*)(const void*)((const uint8_t*)pbase + MDS_LRU_HDR_OFF);
}

static void mds_lru_init_dpart_hdr(lru_store_t* st, uint32_t pid, void* pbase, uint32_t used_bytes)
{
    lru_dpart_hdr_t* dh = mds_lru_dhdr(pbase);
    memset(dh, 0, sizeof(*dh));
    dh->magic = LRU_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)LRU_KIND_LRU;
    dh->used_bytes = used_bytes;
    lru_part_set_used(st, pid, used_bytes);
}

static int mds_lru_dpart_valid(const lru_store_t* st, uint32_t pid, const void* pbase)
{
    const lru_dpart_hdr_t* dh = mds_lru_dhdr_const(pbase);
    uint32_t psize = lru_store_part_size(st);
    return dh->magic == LRU_DPART_MAGIC && dh->ds_kind == (uint32_t)LRU_KIND_LRU
        && dh->part_id == pid && dh->used_bytes >= MDS_LRU_HDR_OFF && dh->used_bytes <= psize;
}

static inline size_t mds_lru_align8(size_t n)
{
    return (n + 7u) & ~(size_t)7u;
}

static int mds_lru_rt_layout(uint32_t np_cap, uint32_t hp_cap, uint32_t link_cap, mds_lru_rt_t* out)
{
    if (np_cap > (1u << 24) || hp_cap > (1u << 24) || link_cap > (1u << 28))
        return LRU_ERR_FULL;
    size_t np_bytes = (size_t)np_cap * sizeof(uint32_t);
    size_t hp_bytes = (size_t)hp_cap * sizeof(uint32_t);
    size_t lk_bytes = (size_t)link_cap * sizeof(mds_lru_link_t);
    size_t off_np = sizeof(mds_lru_rt_hdr_t);
    size_t off_hp = mds_lru_align8(off_np + np_bytes);
    size_t off_lk = mds_lru_align8(off_hp + hp_bytes);
    memset(out, 0, sizeof(*out));
    out->off_npids = off_np;
    out->off_hpids = off_hp;
    out->off_links = off_lk;
    out->total_bytes = off_lk + lk_bytes;
    return LRU_OK;
}

void mds_lru_release_val(lru_store_t* st, lru_dval_t v)
{
    if (!st || !lru_dval_is_ref(v))
        return;
    uint32_t bpid = lru_dval_ref_part(v);
    lru_dval_release(st, v);
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->active_blob_part == bpid) {
        const lru_part_entry_t* pe = lru_store_part_entry_const(st, bpid);
        if (!pe || (pe->flags & LRU_PART_FREE) != 0u)
            sm->active_blob_part = LRU_INVALID_ID;
    }
}

static int mds_lru_rt_bind(void* base, size_t rlen, mds_lru_rt_t* out)
{
    if (!base || rlen < sizeof(mds_lru_rt_hdr_t))
        return LRU_ERR_CORRUPT;
    mds_lru_rt_hdr_t* h = (mds_lru_rt_hdr_t*)base;
    if (h->magic != MDS_LRU_RT_MAGIC || h->node_parts > h->node_part_cap || h->hash_parts > h->hash_part_cap)
        return LRU_ERR_CORRUPT;
    mds_lru_rt_t lay;
    if (mds_lru_rt_layout(h->node_part_cap, h->hash_part_cap, h->link_cap, &lay) != LRU_OK)
        return LRU_ERR_CORRUPT;
    if (lay.total_bytes > rlen)
        return LRU_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    lay.hdr = h;
    lay.node_pids = (uint32_t*)(void*)(p + lay.off_npids);
    lay.hash_pids = (uint32_t*)(void*)(p + lay.off_hpids);
    lay.links = (mds_lru_link_t*)(void*)(p + lay.off_links);
    *out = lay;
    return LRU_OK;
}

static int mds_lru_rt_get(lru_store_t* st, mds_lru_rt_t* out)
{
    size_t rlen = 0u;
    void* base = lru_store_routing_ptr(st, &rlen);
    return mds_lru_rt_bind(base, rlen, out);
}

static int mds_lru_rt_get_const(const lru_store_t* st, mds_lru_rt_t* out)
{
    size_t rlen = 0u;
    const void* base = lru_store_routing_ptr_const(st, &rlen);
    return mds_lru_rt_bind((void*)(uintptr_t)base, rlen, out);
}

static int mds_lru_rt_ensure(lru_store_t* st, uint32_t min_np, uint32_t min_hp, uint32_t min_links)
{
    mds_lru_rt_t cur;
    int rc = mds_lru_rt_get(st, &cur);
    if (rc != LRU_OK)
        return rc;
    uint32_t n_np = cur.hdr->node_part_cap;
    uint32_t n_hp = cur.hdr->hash_part_cap;
    uint32_t n_lk = cur.hdr->link_cap;
    if (min_np <= n_np && min_hp <= n_hp && min_links <= n_lk)
        return LRU_OK;
    if (n_np == 0u)
        n_np = 4u;
    while (n_np < min_np) {
        if (n_np > (UINT32_MAX >> 1))
            return LRU_ERR_FULL;
        n_np <<= 1;
    }
    if (n_hp == 0u)
        n_hp = 4u;
    while (n_hp < min_hp) {
        if (n_hp > (UINT32_MAX >> 1))
            return LRU_ERR_FULL;
        n_hp <<= 1;
    }
    if (n_lk == 0u)
        n_lk = 64u;
    while (n_lk < min_links) {
        if (n_lk > (UINT32_MAX >> 1))
            return LRU_ERR_FULL;
        n_lk <<= 1;
    }

    mds_lru_rt_t nlay;
    rc = mds_lru_rt_layout(n_np, n_hp, n_lk, &nlay);
    if (rc != LRU_OK)
        return rc;

    uint32_t old_np = cur.hdr->node_parts;
    uint32_t old_hp = cur.hdr->hash_parts;
    uint32_t old_lk_used = mds_lru_sm_const(st)->node_used;
    if (old_lk_used > cur.hdr->link_cap)
        old_lk_used = cur.hdr->link_cap;

    uint8_t* tmp = (uint8_t*)calloc(1u, nlay.total_bytes);
    if (!tmp)
        return LRU_ERR_OOM;
    mds_lru_rt_hdr_t* nh = (mds_lru_rt_hdr_t*)(void*)tmp;
    nh->magic = MDS_LRU_RT_MAGIC;
    nh->node_parts = old_np;
    nh->node_part_cap = n_np;
    nh->hash_parts = old_hp;
    nh->hash_part_cap = n_hp;
    nh->link_cap = n_lk;
    if (old_np > 0u)
        memcpy(tmp + nlay.off_npids, cur.node_pids, (size_t)old_np * sizeof(uint32_t));
    if (old_hp > 0u)
        memcpy(tmp + nlay.off_hpids, cur.hash_pids, (size_t)old_hp * sizeof(uint32_t));
    if (old_lk_used > 0u)
        memcpy(tmp + nlay.off_links, cur.links, (size_t)old_lk_used * sizeof(mds_lru_link_t));

    rc = lru_store_routing_resize(st, nlay.total_bytes);
    if (rc != LRU_OK) {
        free(tmp);
        return rc;
    }
    void* dst = lru_store_routing_ptr(st, NULL);
    memcpy(dst, tmp, nlay.total_bytes);
    free(tmp);
    lru_store_mark_routing_dirty(st, 0u, nlay.total_bytes);
    return LRU_OK;
}

// 4-bit-per-lane NEON vshrn_n_u16 movemask (3 insns, 0 table load); 1-bit-per-lane on SSE2/scalar
#if defined(MDS_LRU_SIMD_NEON)
typedef uint64_t mds_lru_mask_t;
static inline uint32_t mds_lru_mask_first(mds_lru_mask_t m) { return (uint32_t)__builtin_ctzll(m) >> 2; }
#else
typedef uint32_t mds_lru_mask_t;
static inline uint32_t mds_lru_mask_first(mds_lru_mask_t m) { return (uint32_t)__builtin_ctz(m); }
#endif

static inline mds_lru_mask_t mds_lru_match_byte(const uint8_t ctrl[16], uint8_t target)
{
#if defined(MDS_LRU_SIMD_NEON)
    uint8x16_t v = vld1q_u8(ctrl);
    uint8x16_t cmp = vceqq_u8(v, vdupq_n_u8(target));
    uint8x8_t n = vshrn_n_u16(vreinterpretq_u16_u8(cmp), 4);
    return vget_lane_u64(vreinterpret_u64_u8(n), 0) & 0x8888888888888888ull;
#elif defined(MDS_LRU_SIMD_SSE2)
    __m128i v = _mm_loadu_si128((const __m128i*)(const void*)ctrl);
    __m128i t = _mm_set1_epi8((char)target);
    return (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, t));
#else
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < 16u; i++) {
        if (ctrl[i] == target)
            mask |= (1u << i);
    }
    return mask;
#endif
}

static inline mds_lru_mask_t mds_lru_match_empty_or_del(const uint8_t ctrl[16])
{
#if defined(MDS_LRU_SIMD_NEON)
    uint8x16_t v = vld1q_u8(ctrl);
    uint8x16_t cmp = vcgeq_u8(v, vdupq_n_u8(0x80u));
    uint8x8_t n = vshrn_n_u16(vreinterpretq_u16_u8(cmp), 4);
    return vget_lane_u64(vreinterpret_u64_u8(n), 0) & 0x8888888888888888ull;
#elif defined(MDS_LRU_SIMD_SSE2)
    __m128i v = _mm_loadu_si128((const __m128i*)(const void*)ctrl);
    return (uint32_t)_mm_movemask_epi8(v);
#else
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < 16u; i++) {
        if ((ctrl[i] & 0x80u) != 0u)
            mask |= (1u << i);
    }
    return mask;
#endif
}

static int mds_lru_read_node(lru_store_t* st, uint32_t id, mds_lru_node_t* out)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    uint32_t epp = sm->node_epp;
    if (epp == 0u || id >= sm->node_used)
        return LRU_ERR_CORRUPT;
    uint32_t pi = 0u, local = 0u;
    mds_lru_nid_loc(id, mds_lru_nshift(st), epp, &pi, &local);
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get_const(st, &rt);
    if (rc != LRU_OK || pi >= rt.hdr->node_parts)
        return LRU_ERR_CORRUPT;
    uint32_t pid = rt.node_pids[pi];
    const void* pbase = NULL;
    rc = lru_part_acquire_ro(st, pid, &pbase);
    if (rc != LRU_OK)
        return rc;
    if (!mds_lru_dpart_valid(st, pid, pbase)) {
        lru_part_release_ro(st, pid);
        return LRU_ERR_CORRUPT;
    }
    *out = mds_lru_nodes_const(pbase)[local];
    lru_part_release_ro(st, pid);
    return LRU_OK;
}

static int mds_lru_write_node(lru_store_t* st, uint32_t id, const mds_lru_node_t* in)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    uint32_t epp = sm->node_epp;
    if (epp == 0u || id >= sm->node_used)
        return LRU_ERR_CORRUPT;
    uint32_t pi = 0u, local = 0u;
    mds_lru_nid_loc(id, mds_lru_nshift(st), epp, &pi, &local);
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get_const(st, &rt);
    if (rc != LRU_OK || pi >= rt.hdr->node_parts)
        return LRU_ERR_CORRUPT;
    uint32_t pid = rt.node_pids[pi];
    void* pbase = NULL;
    rc = lru_part_acquire_rw(st, pid, &pbase);
    if (rc != LRU_OK)
        return rc;
    if (!mds_lru_dpart_valid(st, pid, pbase)) {
        lru_part_release_rw(st, pid, 0);
        return LRU_ERR_CORRUPT;
    }
    mds_lru_nodes_ptr(pbase)[local] = *in;
    uint32_t end_b = MDS_LRU_HDR_OFF + (local + 1u) * (uint32_t)sizeof(mds_lru_node_t);
    lru_dpart_hdr_t* dh = mds_lru_dhdr(pbase);
    if (end_b > dh->used_bytes) {
        dh->used_bytes = end_b;
        lru_part_set_used(st, pid, end_b);
    }
    lru_part_release_rw(st, pid, 1);
    return LRU_OK;
}

// Allocate demand-paged SwissTable hash partitions (only initializes blocks actually in cap!)
static int mds_lru_alloc_htable(lru_store_t* st, uint32_t cap, uint32_t* out_hp, uint32_t** out_pids)
{
    uint32_t total_g = cap >> 4;
    uint32_t bsh = mds_lru_hbshift(st);
    uint32_t bpp = 1u << bsh;
    uint32_t hp = (total_g + bpp - 1u) >> bsh;
    uint32_t* pids = (uint32_t*)calloc((size_t)(hp ? hp : 1u), sizeof(uint32_t));
    if (!pids)
        return LRU_ERR_OOM;
    for (uint32_t i = 0u; i < hp; i++) {
        uint32_t pid = LRU_INVALID_ID;
        int rc = lru_part_alloc(st, LRU_PART_ACTIVE, &pid);
        if (rc != LRU_OK) {
            for (uint32_t j = 0u; j < i; j++)
                (void)lru_part_free(st, pids[j]);
            free(pids);
            return rc;
        }
        void* pbase = NULL;
        rc = lru_part_acquire_rw(st, pid, &pbase);
        if (rc != LRU_OK) {
            (void)lru_part_free(st, pid);
            for (uint32_t j = 0u; j < i; j++)
                (void)lru_part_free(st, pids[j]);
            free(pids);
            return rc;
        }
        uint32_t rem = total_g - (i << bsh);
        uint32_t take = rem < bpp ? rem : bpp;
        uint32_t used_b = MDS_LRU_HDR_OFF + take * (uint32_t)sizeof(mds_lru_hblk_t);
        mds_lru_init_dpart_hdr(st, pid, pbase, used_b);
        mds_lru_hblk_t* blks = mds_lru_hblks_ptr(pbase);
        for (uint32_t g = 0u; g < take; g++)
            memset(blks[g].ctrl, MDS_LRU_CTRL_EMPTY, 16u);
        lru_part_release_rw(st, pid, 1);
        pids[i] = pid;
    }
    *out_hp = hp;
    *out_pids = pids;
    return LRU_OK;
}

static int mds_lru_htable_insert_fresh(lru_store_t* st, const uint32_t* hpids, uint32_t hp, uint32_t cap,
    uint64_t h, uint32_t nid)
{
    uint32_t ng = cap >> 4;
    uint32_t gmask = ng - 1u;
    uint32_t bsh = mds_lru_hbshift(st);
    uint32_t bmask = (1u << bsh) - 1u;
    uint8_t h2 = mds_lru_h2(h);
    uint32_t g = (uint32_t)h & gmask;
    if (hp == 1u) {
        void* base = NULL;
        int rc = lru_part_acquire_rw(st, hpids[0], &base);
        if (rc != LRU_OK)
            return rc;
        mds_lru_hblk_t* blks = mds_lru_hblks_ptr(base);
        for (uint32_t step = 0u; step < ng; step++) {
            mds_lru_mask_t em = mds_lru_match_empty_or_del(blks[g].ctrl);
            if (em != 0u) {
                uint32_t s = mds_lru_mask_first(em);
                blks[g].ctrl[s] = h2;
                blks[g].nids[s] = nid;
                lru_part_release_rw(st, hpids[0], 1);
                return LRU_OK;
            }
            g = (g + 1u) & gmask;
        }
        lru_part_release_rw(st, hpids[0], 0);
        return LRU_ERR_FULL;
    }
    for (uint32_t step = 0u; step < ng; step++) {
        uint32_t hpi = g >> bsh;
        if (hpi >= hp)
            return LRU_ERR_CORRUPT;
        void* base = NULL;
        int rc = lru_part_acquire_rw(st, hpids[hpi], &base);
        if (rc != LRU_OK)
            return rc;
        mds_lru_hblk_t* blk = &mds_lru_hblks_ptr(base)[g & bmask];
        mds_lru_mask_t em = mds_lru_match_empty_or_del(blk->ctrl);
        if (em != 0u) {
            uint32_t s = mds_lru_mask_first(em);
            blk->ctrl[s] = h2;
            blk->nids[s] = nid;
            lru_part_release_rw(st, hpids[hpi], 1);
            return LRU_OK;
        }
        lru_part_release_rw(st, hpids[hpi], 0);
        g = (g + 1u) & gmask;
    }
    return LRU_ERR_FULL;
}

static int mds_lru_rehash(lru_store_t* st, uint32_t new_cap)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    uint32_t old_hp = sm->hash_parts;
    uint32_t np = sm->node_parts;
    uint32_t nepp = sm->node_epp;
    uint32_t nused = sm->node_used;

    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get(st, &rt);
    if (rc != LRU_OK)
        return rc;

    uint32_t* old_hpids = (uint32_t*)calloc((size_t)(old_hp ? old_hp : 1u), sizeof(uint32_t));
    if (!old_hpids)
        return LRU_ERR_OOM;
    if (old_hp > 0u)
        memcpy(old_hpids, rt.hash_pids, (size_t)old_hp * sizeof(uint32_t));

    uint32_t new_hp = 0u;
    uint32_t* new_hpids = NULL;
    rc = mds_lru_alloc_htable(st, new_cap, &new_hp, &new_hpids);
    if (rc != LRU_OK) {
        free(old_hpids);
        return rc;
    }

    // Rehash by sequentially scanning live nodes directly (0 old-hash reads, 100% sequential!)
    uint32_t new_ng = new_cap >> 4;
    uint32_t new_gmask = new_ng - 1u;
    uint32_t live = 0u;
    if (sm->size > 0u && np > 0u) {
        void* single_h = NULL;
        if (new_hp == 1u) {
            rc = lru_part_acquire_rw(st, new_hpids[0], &single_h);
            if (rc == LRU_OK && !single_h)
                rc = LRU_ERR_CORRUPT;
        }
        mds_lru_hblk_t* nblks = single_h ? mds_lru_hblks_ptr(single_h) : NULL;
        for (uint32_t pi = 0u; pi < np && rc == LRU_OK; pi++) {
            uint32_t base_id = pi * nepp;
            if (base_id >= nused)
                break;
            uint32_t take = nused - base_id;
            if (take > nepp)
                take = nepp;
            const void* npb = NULL;
            rc = lru_part_acquire_ro(st, rt.node_pids[pi], &npb);
            if (rc != LRU_OK)
                break;
            const mds_lru_node_t* nodes = mds_lru_nodes_const(npb);
            for (uint32_t loc = 0u; loc < take && rc == LRU_OK; loc++) {
                if (nodes[loc].state != 1u)
                    continue;
                uint64_t h = nodes[loc].hash;
                uint32_t nid = base_id + loc;
                if (nblks) {
                    uint8_t h2 = mds_lru_h2(h);
                    uint32_t dg = (uint32_t)h & new_gmask;
                    uint32_t step = 0u;
                    for (; step < new_ng; step++) {
                        mds_lru_mask_t em = mds_lru_match_empty_or_del(nblks[dg].ctrl);
                        if (em != 0u) {
                            uint32_t ds = mds_lru_mask_first(em);
                            nblks[dg].ctrl[ds] = h2;
                            nblks[dg].nids[ds] = nid;
                            live++;
                            break;
                        }
                        dg = (dg + 1u) & new_gmask;
                    }
                    if (step >= new_ng)
                        rc = LRU_ERR_CORRUPT;
                } else {
                    rc = mds_lru_htable_insert_fresh(st, new_hpids, new_hp, new_cap, h, nid);
                    if (rc == LRU_OK)
                        live++;
                }
            }
            lru_part_release_ro(st, rt.node_pids[pi]);
        }
        if (single_h)
            lru_part_release_rw(st, new_hpids[0], rc == LRU_OK);
    }

    if (rc == LRU_OK)
        rc = mds_lru_rt_ensure(st, mds_lru_sm_const(st)->node_parts, new_hp, mds_lru_sm_const(st)->node_used);
    if (rc != LRU_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)lru_part_free(st, new_hpids[i]);
        free(new_hpids);
        free(old_hpids);
        return rc;
    }

    rc = mds_lru_rt_get(st, &rt);
    if (rc != LRU_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)lru_part_free(st, new_hpids[i]);
        free(new_hpids);
        free(old_hpids);
        return rc;
    }
    memcpy(rt.hash_pids, new_hpids, (size_t)new_hp * sizeof(uint32_t));
    rt.hdr->hash_parts = new_hp;
    lru_store_mark_routing_dirty(st, 0u, rt.off_hpids + (size_t)new_hp * sizeof(uint32_t));

    sm = mds_lru_sm(st);
    sm->hash_cap = new_cap;
    sm->hash_parts = new_hp;
    sm->hash_used = live;
    lru_store_mark_meta_dirty(st);

    for (uint32_t i = 0u; i < old_hp; i++)
        (void)lru_part_free(st, old_hpids[i]);
    free(new_hpids);
    free(old_hpids);
    return LRU_OK;
}

static inline uint64_t mds_lru_lkey_hash(const mds_lru_key_t* k)
{
    if (k->kind == (uint8_t)LRU_VAL_F64)
        return lru_mix64(lru_f64_to_ord(lru_dval_as_f64(k->num_dv)) ^ 0x4000000000000004ull);
    uint64_t salt = (k->kind == (uint8_t)LRU_VAL_STR_REF) ? 0x5000000000000005ull : 0x6000000000000006ull;
    return lru_hash_bytes(k->raw, k->len) ^ salt;
}

static int mds_lru_lkey_eq(lru_store_t* st, lru_dval_t dv, const mds_lru_key_t* k)
{
    uint8_t t = lru_dval_tag(dv);
    if (k->kind == (uint8_t)LRU_VAL_F64)
        return t == (uint8_t)LRU_VAL_F64
            && lru_f64_to_ord(lru_dval_as_f64(dv)) == lru_f64_to_ord(lru_dval_as_f64(k->num_dv));
    if (k->kind == (uint8_t)LRU_VAL_STR_REF) {
        if (t == (uint8_t)LRU_VAL_STR_INLINE) {
            char tmp[15];
            size_t ilen = lru_dval_inline_str_bytes(dv, tmp);
            return ilen == k->len && (k->len == 0u || memcmp(tmp, k->raw, k->len) == 0);
        }
        if (t != (uint8_t)LRU_VAL_STR_REF)
            return 0;
    } else {
        if (t != (uint8_t)LRU_VAL_BYTES_REF)
            return 0;
    }
    if (lru_dval_ref_len(dv) != k->len)
        return 0;
    if (k->len == 0u)
        return 1;
    if ((lru_dval_meta(dv) & LRU_VAL_META_CHUNKED) == 0u) {
        if (lru_dval_meta(dv) != 0u)
            return 0;
        uint32_t pid = lru_dval_ref_part(dv);
        const void* pbase = NULL;
        if (lru_part_acquire_ro(st, pid, &pbase) != LRU_OK)
            return 0;
        const lru_palloc_hdr_t* ph = (const lru_palloc_hdr_t*)pbase;
        uint32_t ulen = 0u;
        const void* ptr = (ph->magic == LRU_ALLOC_MAGIC && ph->part_size == lru_store_part_size(st))
            ? lru_palloc_ptr_const(pbase, lru_dval_ref_off(dv), &ulen)
            : NULL;
        int eq = (ptr && ulen == k->len && memcmp(ptr, k->raw, k->len) == 0);
        lru_part_release_ro(st, pid);
        return eq;
    }
    uint8_t* buf = NULL;
    size_t blen = 0u;
    if (lru_dval_read_payload(st, dv, &buf, &blen) != LRU_OK)
        return 0;
    int eq = (blen == k->len && memcmp(buf, k->raw, k->len) == 0);
    free(buf);
    return eq;
}

// 16-way SIMD SwissTable lookup (80B blocks, zero udiv, pre-bound idx.mds routing)
static int mds_lru_hash_find_lkey_rt(lru_store_t* st, const mds_lru_rt_t* rt, uint64_t h, const mds_lru_key_t* k,
    uint32_t* out_nid, mds_lru_node_t* out_nd, int* out_found)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    *out_found = 0;
    if (sm->size == 0u || sm->hash_cap == 0u || sm->hash_parts == 0u)
        return LRU_OK;
    uint32_t ng = sm->hash_cap >> 4;
    uint32_t gmask = ng - 1u;
    uint32_t bsh = mds_lru_hbshift(st);
    uint32_t bmask = (1u << bsh) - 1u;
    uint32_t nepp = sm->node_epp;
    uint32_t nsh = mds_lru_nshift(st);
    if (nepp == 0u)
        return LRU_ERR_CORRUPT;
    uint8_t h2 = mds_lru_h2(h);
    uint32_t g = (uint32_t)h & gmask;

    lru_part_rc_t hrc;
    lru_part_rc_t nrc;
    lru_part_rc_init(&hrc, st);
    lru_part_rc_init(&nrc, st);
    int rc = LRU_OK;
    for (uint32_t step = 0u; step < ng; step++) {
        uint32_t hpi = g >> bsh;
        if (__builtin_expect(hpi >= rt->hdr->hash_parts, 0)) {
            rc = LRU_ERR_CORRUPT;
            break;
        }
        rc = lru_part_rc_pin(&hrc, rt->hash_pids[hpi]);
        if (rc != LRU_OK)
            break;
        const mds_lru_hblk_t* blk = &mds_lru_hblks_const(hrc.base)[g & bmask];
        mds_lru_mask_t mm = mds_lru_match_byte(blk->ctrl, h2);
        while (mm != 0u) {
            uint32_t s = mds_lru_mask_first(mm);
            mm &= mm - 1u;
            uint32_t nid = blk->nids[s];
            uint32_t npi = 0u, nloc = 0u;
            mds_lru_nid_loc(nid, nsh, nepp, &npi, &nloc);
            if (__builtin_expect(nid >= sm->node_used || npi >= rt->hdr->node_parts, 0)) {
                rc = LRU_ERR_CORRUPT;
                goto done;
            }
            rc = lru_part_rc_pin(&nrc, rt->node_pids[npi]);
            if (rc != LRU_OK)
                goto done;
            mds_lru_node_t nd = mds_lru_nodes_const(nrc.base)[nloc];
            if (nd.hash == h && mds_lru_lkey_eq(st, nd.key, k)) {
                if (out_nid)
                    *out_nid = nid;
                if (out_nd)
                    *out_nd = nd;
                *out_found = 1;
                goto done;
            }
        }
        if (mds_lru_match_byte(blk->ctrl, MDS_LRU_CTRL_EMPTY) != 0u)
            break;
        g = (g + 1u) & gmask;
    }
done:
    lru_part_rc_done(&nrc);
    lru_part_rc_done(&hrc);
    return rc;
}

static int mds_lru_hash_find_lkey(lru_store_t* st, uint64_t h, const mds_lru_key_t* k,
    uint32_t* out_nid, mds_lru_node_t* out_nd, int* out_found)
{
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get_const(st, &rt);
    if (rc != LRU_OK) {
        *out_found = 0;
        return rc;
    }
    return mds_lru_hash_find_lkey_rt(st, &rt, h, k, out_nid, out_nd, out_found);
}

static int mds_lru_hash_find(lru_store_t* st, uint64_t h, lru_dval_t key, uint32_t* out_slot, uint32_t* out_nid, int* out_found)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return LRU_OK;
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get_const(st, &rt);
    if (rc != LRU_OK)
        return rc;
    uint32_t ng = sm->hash_cap >> 4;
    uint32_t gmask = ng - 1u;
    uint32_t bsh = mds_lru_hbshift(st);
    uint32_t bmask = (1u << bsh) - 1u;
    uint32_t nepp = sm->node_epp;
    uint32_t nsh = mds_lru_nshift(st);
    if (nepp == 0u)
        return LRU_ERR_CORRUPT;
    uint8_t h2 = mds_lru_h2(h);
    uint32_t g = (uint32_t)h & gmask;
    uint32_t first_tomb = LRU_INVALID_ID;

    lru_part_rc_t hrc;
    lru_part_rc_t nrc;
    lru_part_rc_init(&hrc, st);
    lru_part_rc_init(&nrc, st);
    for (uint32_t step = 0u; step < ng; step++) {
        uint32_t hpi = g >> bsh;
        if (__builtin_expect(hpi >= rt.hdr->hash_parts, 0)) {
            rc = LRU_ERR_CORRUPT;
            break;
        }
        rc = lru_part_rc_pin(&hrc, rt.hash_pids[hpi]);
        if (rc != LRU_OK)
            break;
        const mds_lru_hblk_t* blk = &mds_lru_hblks_const(hrc.base)[g & bmask];
        mds_lru_mask_t mm = mds_lru_match_byte(blk->ctrl, h2);
        while (mm != 0u) {
            uint32_t s = mds_lru_mask_first(mm);
            mm &= mm - 1u;
            uint32_t nid = blk->nids[s];
            uint32_t npi = 0u, nloc = 0u;
            mds_lru_nid_loc(nid, nsh, nepp, &npi, &nloc);
            if (__builtin_expect(nid >= sm->node_used || npi >= rt.hdr->node_parts, 0)) {
                rc = LRU_ERR_CORRUPT;
                goto done;
            }
            rc = lru_part_rc_pin(&nrc, rt.node_pids[npi]);
            if (rc != LRU_OK)
                goto done;
            mds_lru_node_t nd = mds_lru_nodes_const(nrc.base)[nloc];
            if (nd.hash == h && lru_dval_eq(st, nd.key, key)) {
                if (out_slot)
                    *out_slot = (g << 4) | s;
                if (out_nid)
                    *out_nid = nid;
                *out_found = 1;
                goto done;
            }
        }
        if (first_tomb == LRU_INVALID_ID) {
            mds_lru_mask_t dm = mds_lru_match_byte(blk->ctrl, MDS_LRU_CTRL_DEL);
            if (dm != 0u)
                first_tomb = (g << 4) | mds_lru_mask_first(dm);
        }
        mds_lru_mask_t em = mds_lru_match_byte(blk->ctrl, MDS_LRU_CTRL_EMPTY);
        if (em != 0u) {
            if (out_slot)
                *out_slot = (first_tomb != LRU_INVALID_ID) ? first_tomb : ((g << 4) | mds_lru_mask_first(em));
            goto done;
        }
        g = (g + 1u) & gmask;
    }
    if (rc == LRU_OK && out_slot)
        *out_slot = first_tomb;
done:
    lru_part_rc_done(&nrc);
    lru_part_rc_done(&hrc);
    return rc;
}

static int mds_lru_hash_del_nid(lru_store_t* st, uint64_t h, uint32_t nid)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return LRU_OK;
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get_const(st, &rt);
    if (rc != LRU_OK)
        return rc;
    uint32_t ng = sm->hash_cap >> 4;
    uint32_t gmask = ng - 1u;
    uint32_t bsh = mds_lru_hbshift(st);
    uint32_t bmask = (1u << bsh) - 1u;
    uint8_t h2 = mds_lru_h2(h);
    uint32_t g = (uint32_t)h & gmask;

    if (rt.hdr->hash_parts == 1u) {
        void* base = NULL;
        rc = lru_part_acquire_rw(st, rt.hash_pids[0], &base);
        if (rc != LRU_OK)
            return rc;
        mds_lru_hblk_t* blks = mds_lru_hblks_ptr(base);
        int dirty = 0;
        for (uint32_t step = 0u; step < ng; step++) {
            mds_lru_mask_t mm = mds_lru_match_byte(blks[g].ctrl, h2);
            while (mm != 0u) {
                uint32_t s = mds_lru_mask_first(mm);
                mm &= mm - 1u;
                if (blks[g].nids[s] == nid) {
                    blks[g].ctrl[s] = MDS_LRU_CTRL_DEL;
                    blks[g].nids[s] = LRU_INVALID_ID;
                    dirty = 1;
                    goto single_done;
                }
            }
            if (mds_lru_match_byte(blks[g].ctrl, MDS_LRU_CTRL_EMPTY) != 0u)
                break;
            g = (g + 1u) & gmask;
        }
    single_done:
        lru_part_release_rw(st, rt.hash_pids[0], dirty);
        return LRU_OK;
    }

    for (uint32_t step = 0u; step < ng; step++) {
        uint32_t hpi = g >> bsh;
        if (hpi >= rt.hdr->hash_parts)
            return LRU_ERR_CORRUPT;
        uint32_t pid = rt.hash_pids[hpi];
        void* base = NULL;
        rc = lru_part_acquire_rw(st, pid, &base);
        if (rc != LRU_OK)
            return rc;
        mds_lru_hblk_t* blk = &mds_lru_hblks_ptr(base)[g & bmask];
        mds_lru_mask_t mm = mds_lru_match_byte(blk->ctrl, h2);
        while (mm != 0u) {
            uint32_t s = mds_lru_mask_first(mm);
            mm &= mm - 1u;
            if (blk->nids[s] == nid) {
                blk->ctrl[s] = MDS_LRU_CTRL_DEL;
                blk->nids[s] = LRU_INVALID_ID;
                lru_part_release_rw(st, pid, 1);
                return LRU_OK;
            }
        }
        int has_empty = (mds_lru_match_byte(blk->ctrl, MDS_LRU_CTRL_EMPTY) != 0u);
        lru_part_release_rw(st, pid, 0);
        if (has_empty)
            return LRU_OK;
        g = (g + 1u) & gmask;
    }
    return LRU_OK;
}

// Deduplicated idx.mds dirty mark for up to 4 link updates
static inline void mds_lru_mark_links_dirty(lru_store_t* st, size_t off_links,
    uint32_t id0, uint32_t id1, uint32_t id2, uint32_t id3)
{
    uint32_t mps_mask = ~(lru_store_meta_part_size(st) - 1u);
    size_t blks[4];
    uint32_t n = 0u;
    uint32_t ids[4] = { id0, id1, id2, id3 };
    for (uint32_t i = 0u; i < 4u; i++) {
        if (ids[i] == LRU_INVALID_ID)
            continue;
        size_t o = off_links + (size_t)ids[i] * sizeof(mds_lru_link_t);
        size_t b = o & (size_t)mps_mask;
        int dup = 0;
        for (uint32_t j = 0u; j < n; j++) {
            if (blks[j] == b) {
                dup = 1;
                break;
            }
        }
        if (!dup) {
            blks[n++] = b;
            lru_store_mark_routing_dirty(st, o, sizeof(mds_lru_link_t));
        }
    }
}

// O(1) MRU/LRU unlink & push-front directly in idx.mds links[] (ZERO data partition writes!)
static int mds_lru_meta_move_front_rt(lru_store_t* st, const mds_lru_rt_t* rt, uint32_t nid)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->head == nid)
        return LRU_OK;
    if (nid >= rt->hdr->link_cap)
        return LRU_ERR_CORRUPT;
    uint32_t p = rt->links[nid].prev;
    uint32_t nx = rt->links[nid].next;
    if (p == nid || nx == nid || (p != LRU_INVALID_ID && p >= sm->node_used)
        || (nx != LRU_INVALID_ID && nx >= sm->node_used)
        || (sm->head != LRU_INVALID_ID && sm->head >= sm->node_used))
        return LRU_ERR_CORRUPT;

    if (p != LRU_INVALID_ID)
        rt->links[p].next = nx;
    else
        sm->head = nx;
    if (nx != LRU_INVALID_ID)
        rt->links[nx].prev = p;
    else
        sm->tail = p;
    uint32_t old_h = sm->head;
    rt->links[nid].prev = LRU_INVALID_ID;
    rt->links[nid].next = old_h;
    if (old_h != LRU_INVALID_ID)
        rt->links[old_h].prev = nid;
    else
        sm->tail = nid;
    sm->head = nid;
    mds_lru_mark_links_dirty(st, rt->off_links, p, nx, nid, old_h);
    return LRU_OK;
}

static int mds_lru_meta_move_front(lru_store_t* st, uint32_t nid)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->head == nid)
        return LRU_OK;
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get(st, &rt);
    if (rc != LRU_OK)
        return rc;
    return mds_lru_meta_move_front_rt(st, &rt, nid);
}

static int mds_lru_meta_push_front(lru_store_t* st, uint32_t nid)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get(st, &rt);
    if (rc != LRU_OK || nid >= rt.hdr->link_cap)
        return LRU_ERR_CORRUPT;
    uint32_t old_h = sm->head;
    if (old_h != LRU_INVALID_ID && old_h >= rt.hdr->link_cap)
        return LRU_ERR_CORRUPT;
    rt.links[nid].prev = LRU_INVALID_ID;
    rt.links[nid].next = old_h;
    lru_store_mark_routing_dirty(st, rt.off_links + (size_t)nid * sizeof(mds_lru_link_t), sizeof(mds_lru_link_t));
    if (old_h != LRU_INVALID_ID) {
        rt.links[old_h].prev = nid;
        lru_store_mark_routing_dirty(st, rt.off_links + (size_t)old_h * sizeof(mds_lru_link_t), sizeof(mds_lru_link_t));
    } else {
        sm->tail = nid;
    }
    sm->head = nid;
    return LRU_OK;
}

static int mds_lru_meta_unlink(lru_store_t* st, uint32_t nid)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get(st, &rt);
    if (rc != LRU_OK || nid >= rt.hdr->link_cap)
        return LRU_ERR_CORRUPT;
    uint32_t p = rt.links[nid].prev;
    uint32_t nx = rt.links[nid].next;
    if (p == nid || nx == nid || (p != LRU_INVALID_ID && p >= rt.hdr->link_cap)
        || (nx != LRU_INVALID_ID && nx >= rt.hdr->link_cap))
        return LRU_ERR_CORRUPT;
    if (p != LRU_INVALID_ID) {
        rt.links[p].next = nx;
        lru_store_mark_routing_dirty(st, rt.off_links + (size_t)p * sizeof(mds_lru_link_t), sizeof(mds_lru_link_t));
    } else {
        sm->head = nx;
    }
    if (nx != LRU_INVALID_ID) {
        rt.links[nx].prev = p;
        lru_store_mark_routing_dirty(st, rt.off_links + (size_t)nx * sizeof(mds_lru_link_t), sizeof(mds_lru_link_t));
    } else {
        sm->tail = p;
    }
    return LRU_OK;
}

static int mds_lru_alloc_node(lru_store_t* st, uint32_t* out_nid)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->free_head != LRU_INVALID_ID) {
        mds_lru_rt_t rt;
        int rc = mds_lru_rt_get(st, &rt);
        if (rc != LRU_OK)
            return rc;
        uint32_t nid = sm->free_head;
        if (nid >= sm->node_used || nid >= rt.hdr->link_cap)
            return LRU_ERR_CORRUPT;
        sm->free_head = rt.links[nid].next;
        rt.links[nid].prev = LRU_INVALID_ID;
        rt.links[nid].next = LRU_INVALID_ID;
        *out_nid = nid;
        return LRU_OK;
    }
    uint32_t nid = sm->node_used;
    if (nid == UINT32_MAX || sm->node_epp == 0u)
        return LRU_ERR_FULL;
    uint32_t pi = nid / sm->node_epp;
    int need_part = (pi >= sm->node_parts);
    int rc = mds_lru_rt_ensure(st, need_part ? (sm->node_parts + 1u) : sm->node_parts, sm->hash_parts, nid + 1u);
    if (rc != LRU_OK)
        return rc;
    if (need_part) {
        uint32_t new_pid = LRU_INVALID_ID;
        rc = lru_part_alloc(st, LRU_PART_ACTIVE, &new_pid);
        if (rc != LRU_OK)
            return rc;
        void* pbase = NULL;
        rc = lru_part_acquire_rw(st, new_pid, &pbase);
        if (rc != LRU_OK) {
            (void)lru_part_free(st, new_pid);
            return rc;
        }
        // Only write 64B header; never memset(psize) so 64 MiB partitions stay demand-paged
        mds_lru_init_dpart_hdr(st, new_pid, pbase, MDS_LRU_HDR_OFF);
        lru_part_release_rw(st, new_pid, 1);

        mds_lru_rt_t rt;
        rc = mds_lru_rt_get(st, &rt);
        if (rc != LRU_OK) {
            (void)lru_part_free(st, new_pid);
            return rc;
        }
        sm = mds_lru_sm(st);
        rt.node_pids[sm->node_parts] = new_pid;
        rt.hdr->node_parts = sm->node_parts + 1u;
        lru_store_mark_routing_dirty(st, 0u, rt.off_npids + (size_t)rt.hdr->node_parts * sizeof(uint32_t));
        sm->node_parts++;
    }
    mds_lru_rt_t rt;
    rc = mds_lru_rt_get(st, &rt);
    if (rc != LRU_OK)
        return rc;
    rt.links[nid].prev = LRU_INVALID_ID;
    rt.links[nid].next = LRU_INVALID_ID;
    sm = mds_lru_sm(st);
    sm->node_used++;
    *out_nid = nid;
    return LRU_OK;
}

static int mds_lru_drop_node(lru_store_t* st, uint32_t nid, int release_vals, lru_dval_t* out_k, lru_dval_t* out_v)
{
    mds_lru_node_t nd;
    int rc = mds_lru_read_node(st, nid, &nd);
    if (rc != LRU_OK)
        return rc;
    rc = mds_lru_meta_unlink(st, nid);
    if (rc != LRU_OK)
        return rc;
    rc = mds_lru_hash_del_nid(st, nd.hash, nid);
    if (rc != LRU_OK)
        return rc;

    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->size > 0u)
        sm->size--;
    if (sm->calc_size >= (uint64_t)nd.entry_size)
        sm->calc_size -= (uint64_t)nd.entry_size;
    else
        sm->calc_size = 0u;

    lru_dval_t k = nd.key;
    lru_dval_t v = nd.val;
    mds_lru_rt_t rt;
    rc = mds_lru_rt_get(st, &rt);
    if (rc != LRU_OK)
        return rc;
    rt.links[nid].prev = LRU_INVALID_ID;
    rt.links[nid].next = sm->free_head;
    lru_store_mark_routing_dirty(st, rt.off_links + (size_t)nid * sizeof(mds_lru_link_t), sizeof(mds_lru_link_t));
    sm->free_head = nid;

    memset(&nd, 0, sizeof(nd));
    rc = mds_lru_write_node(st, nid, &nd);
    if (rc != LRU_OK)
        return rc;
    lru_store_mark_meta_dirty(st);

    if (out_k)
        *out_k = k;
    if (out_v)
        *out_v = v;
    if (release_vals) {
        mds_lru_release_val(st, k);
        mds_lru_release_val(st, v);
    }
    return LRU_OK;
}

int mds_lru_init(lru_store_t* st, uint32_t capacity, uint64_t default_ttl_ms, uint64_t max_size, uint32_t flags)
{
    if (!st || capacity == 0u)
        return LRU_ERR_INVALID;
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->magic == MDS_LRU_MAGIC)
        return LRU_OK;
    if (lru_store_is_readonly(st))
        return LRU_ERR_RDONLY;

    uint32_t hcap = 16u;
    while (hcap < capacity * 2u && hcap < 64u)
        hcap <<= 1;

    mds_lru_rt_t lay;
    int rc = mds_lru_rt_layout(4u, 4u, 64u, &lay);
    if (rc != LRU_OK)
        return rc;
    rc = lru_store_routing_resize(st, lay.total_bytes);
    if (rc != LRU_OK)
        return rc;
    void* rbase = lru_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_lru_rt_hdr_t* rh = (mds_lru_rt_hdr_t*)rbase;
    rh->magic = MDS_LRU_RT_MAGIC;
    rh->node_parts = 0u;
    rh->node_part_cap = 4u;
    rh->hash_parts = 0u;
    rh->hash_part_cap = 4u;
    rh->link_cap = 64u;
    lru_store_mark_routing_dirty(st, 0u, lay.total_bytes);

    sm = mds_lru_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_LRU_MAGIC;
    sm->flags = flags;
    sm->capacity = capacity;
    sm->head = LRU_INVALID_ID;
    sm->tail = LRU_INVALID_ID;
    sm->free_head = LRU_INVALID_ID;
    sm->node_epp = mds_lru_expected_nepp(st);
    sm->hash_epp = mds_lru_expected_hepp(st);
    sm->active_blob_part = LRU_INVALID_ID;
    sm->default_ttl_ms = default_ttl_ms;
    sm->max_size = max_size;

    rc = mds_lru_rehash(st, hcap);
    if (rc != LRU_OK)
        return rc;
    lru_store_mark_meta_dirty(st);
    return LRU_OK;
}

int mds_lru_validate_open(lru_store_t* st)
{
    if (!st)
        return LRU_ERR_CORRUPT;
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    uint32_t exp_nepp = mds_lru_expected_nepp(st);
    uint32_t exp_hepp = mds_lru_expected_hepp(st);
    if (sm->magic != MDS_LRU_MAGIC || sm->capacity == 0u || exp_nepp == 0u
        || sm->node_epp != exp_nepp || sm->hash_epp != exp_hepp
        || sm->hash_cap < 16u || !lru_is_pow2_u32(sm->hash_cap))
        return LRU_ERR_CORRUPT;
    if ((uint64_t)sm->node_used > (uint64_t)sm->node_parts * (uint64_t)sm->node_epp)
        return LRU_ERR_CORRUPT;
    if (sm->size > sm->node_used)
        return LRU_ERR_CORRUPT;

    mds_lru_rt_t rt;
    if (mds_lru_rt_get_const(st, &rt) != LRU_OK)
        return LRU_ERR_CORRUPT;
    if (rt.hdr->node_parts != sm->node_parts || rt.hdr->hash_parts != sm->hash_parts
        || sm->node_used > rt.hdr->link_cap)
        return LRU_ERR_CORRUPT;
    uint32_t bsh = mds_lru_hbshift(st);
    uint32_t bpp = 1u << bsh;
    uint32_t exp_hp = ((sm->hash_cap >> 4) + bpp - 1u) >> bsh;
    if (sm->hash_parts != exp_hp)
        return LRU_ERR_CORRUPT;

    uint32_t pcnt = lru_store_part_count(st);
    if (sm->active_blob_part != LRU_INVALID_ID && sm->active_blob_part >= pcnt)
        return LRU_ERR_CORRUPT;
    uint8_t* seen_p = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen_p)
        return LRU_ERR_OOM;
    if (sm->active_blob_part != LRU_INVALID_ID)
        seen_p[sm->active_blob_part] = 1u;

    for (uint32_t i = 0u; i < sm->node_parts; i++) {
        uint32_t pid = rt.node_pids[i];
        if (pid >= pcnt || seen_p[pid]) {
            free(seen_p);
            return LRU_ERR_CORRUPT;
        }
        seen_p[pid] = 1u;
        const lru_part_entry_t* pe = lru_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & LRU_PART_FREE) != 0u) {
            free(seen_p);
            return LRU_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = lru_part_acquire_ro(st, pid, &pbase);
        if (rc != LRU_OK) {
            free(seen_p);
            return rc;
        }
        int ok = mds_lru_dpart_valid(st, pid, pbase);
        lru_part_release_ro(st, pid);
        if (!ok) {
            free(seen_p);
            return LRU_ERR_CORRUPT;
        }
    }
    for (uint32_t i = 0u; i < sm->hash_parts; i++) {
        uint32_t pid = rt.hash_pids[i];
        if (pid >= pcnt || seen_p[pid]) {
            free(seen_p);
            return LRU_ERR_CORRUPT;
        }
        seen_p[pid] = 1u;
        const lru_part_entry_t* pe = lru_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & LRU_PART_FREE) != 0u) {
            free(seen_p);
            return LRU_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = lru_part_acquire_ro(st, pid, &pbase);
        if (rc != LRU_OK) {
            free(seen_p);
            return rc;
        }
        int ok = mds_lru_dpart_valid(st, pid, pbase);
        lru_part_release_ro(st, pid);
        if (!ok) {
            free(seen_p);
            return LRU_ERR_CORRUPT;
        }
    }
    free(seen_p);

    // Verify doubly-linked MRU/LRU list + freelist disjointness and acyclicity in idx.mds
    uint8_t* seen_n = sm->node_used ? (uint8_t*)calloc((size_t)sm->node_used, 1u) : NULL;
    if (sm->node_used && !seen_n)
        return LRU_ERR_OOM;
    if (sm->size == 0u) {
        if (sm->head != LRU_INVALID_ID || sm->tail != LRU_INVALID_ID) {
            free(seen_n);
            return LRU_ERR_CORRUPT;
        }
    } else {
        uint32_t cur = sm->head;
        uint32_t prev = LRU_INVALID_ID;
        uint32_t steps = 0u;
        while (cur != LRU_INVALID_ID && steps < sm->size) {
            if (cur >= sm->node_used || seen_n[cur] || rt.links[cur].prev != prev) {
                free(seen_n);
                return LRU_ERR_CORRUPT;
            }
            seen_n[cur] = 1u;
            prev = cur;
            cur = rt.links[cur].next;
            steps++;
        }
        if (steps != sm->size || cur != LRU_INVALID_ID || prev != sm->tail) {
            free(seen_n);
            return LRU_ERR_CORRUPT;
        }
    }
    if (sm->free_head != LRU_INVALID_ID) {
        uint32_t cur = sm->free_head;
        uint32_t steps = 0u;
        while (cur != LRU_INVALID_ID) {
            if (cur >= sm->node_used || seen_n[cur] || steps >= sm->node_used) {
                free(seen_n);
                return LRU_ERR_CORRUPT;
            }
            seen_n[cur] = 1u;
            cur = rt.links[cur].next;
            steps++;
        }
    }
    free(seen_n);
    return LRU_OK;
}

uint32_t* mds_lru_blob_part_ptr(lru_store_t* st)
{
    return &mds_lru_sm(st)->active_blob_part;
}

static uint64_t mds_lru_sat_add(uint64_t a, uint64_t b)
{
    return (a > UINT64_MAX - b) ? UINT64_MAX : (a + b);
}

int mds_lru_get(lru_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int touch, lru_dval_t* out_val,
    int* out_found, int* out_release_val)
{
    if (!st || !key || !out_found)
        return LRU_ERR_INVALID;
    *out_found = 0;
    if (out_release_val)
        *out_release_val = 0;
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get(st, &rt);
    if (rc != LRU_OK)
        return rc;
    uint64_t h = mds_lru_lkey_hash(key);
    uint32_t nid = LRU_INVALID_ID;
    mds_lru_node_t nd;
    int found = 0;
    rc = mds_lru_hash_find_lkey_rt(st, &rt, h, key, &nid, &nd, &found);
    if (rc != LRU_OK)
        return rc;
    if (!found) {
        if (touch && !lru_store_is_readonly(st)) {
            sm->misses++;
            lru_store_mark_meta_dirty(st);
        }
        return LRU_OK;
    }

    int is_expired = (nd.expire_ms != 0u && now_ms >= nd.expire_ms);
    if (is_expired) {
        if ((sm->flags & MDS_LRU_FLAG_ALLOW_STALE) != 0u) {
            if (out_val)
                *out_val = nd.val;
            *out_found = 1;
            if (touch && !lru_store_is_readonly(st)) {
                sm->expired++;
                lru_dval_t drop_k = lru_dval_undef();
                lru_dval_t drop_v = lru_dval_undef();
                rc = mds_lru_drop_node(st, nid, 0, &drop_k, &drop_v);
                if (rc != LRU_OK)
                    return rc;
                if (lru_dval_is_ref(drop_k))
                    mds_lru_release_val(st, drop_k);
                if (out_release_val) {
                    *out_release_val = lru_dval_is_ref(drop_v) ? 1 : 0;
                } else if (lru_dval_is_ref(drop_v)) {
                    mds_lru_release_val(st, drop_v);
                }
            }
            return LRU_OK;
        }
        if (touch && !lru_store_is_readonly(st)) {
            sm->expired++;
            sm->misses++;
            rc = mds_lru_drop_node(st, nid, 1, NULL, NULL);
            if (rc != LRU_OK)
                return rc;
        }
        return LRU_OK;
    }

    if (out_val)
        *out_val = nd.val;
    *out_found = 1;
    if (touch && !lru_store_is_readonly(st)) {
        sm->hits++;
        // 1-touch MRU promotion directly inside idx.mds links[] (0 data partition writes!)
        if (sm->head != nid) {
            rc = mds_lru_meta_move_front_rt(st, &rt, nid);
            if (rc != LRU_OK)
                return rc;
        } else {
            lru_store_mark_meta_dirty(st);
        }
        if ((sm->flags & MDS_LRU_FLAG_UPDATE_AGE) != 0u && sm->default_ttl_ms > 0u) {
            nd.expire_ms = mds_lru_sat_add(now_ms, sm->default_ttl_ms);
            rc = mds_lru_write_node(st, nid, &nd);
            if (rc != LRU_OK)
                return rc;
        }
    }
    return LRU_OK;
}

// Takes ownership of key & val on ALL return paths (never leaks or double-frees on mid-op error!)
int mds_lru_put(lru_store_t* st, lru_dval_t key, lru_dval_t val, uint64_t now_ms, int has_ttl, uint64_t ttl_ms,
    uint32_t entry_size, mds_lru_kv_t** out_evicted, size_t* out_evicted_n)
{
    if (!st)
        return LRU_ERR_INVALID;
    if (lru_store_is_readonly(st)) {
        mds_lru_release_val(st, key);
        mds_lru_release_val(st, val);
        return LRU_ERR_RDONLY;
    }
    if (out_evicted)
        *out_evicted = NULL;
    if (out_evicted_n)
        *out_evicted_n = 0u;

    mds_lru_smeta_t* sm = mds_lru_sm(st);
    uint64_t use_ttl = has_ttl ? ttl_ms : sm->default_ttl_ms;
    uint64_t exp_ms = use_ttl > 0u ? mds_lru_sat_add(now_ms, use_ttl) : 0u;

    uint64_t h = lru_dval_hash(st, key);
    uint32_t slot = LRU_INVALID_ID;
    uint32_t nid = LRU_INVALID_ID;
    int found = 0;
    int rc = mds_lru_hash_find(st, h, key, &slot, &nid, &found);
    if (rc != LRU_OK) {
        mds_lru_release_val(st, key);
        mds_lru_release_val(st, val);
        return rc;
    }

    if (sm->max_size > 0u && (uint64_t)entry_size > sm->max_size) {
        if (found)
            (void)mds_lru_drop_node(st, nid, 1, NULL, NULL);
        mds_lru_release_val(st, key);
        mds_lru_release_val(st, val);
        return LRU_OK;
    }

    if (found) {
        mds_lru_node_t nd;
        rc = mds_lru_read_node(st, nid, &nd);
        if (rc != LRU_OK) {
            mds_lru_release_val(st, key);
            mds_lru_release_val(st, val);
            return rc;
        }
        lru_dval_t old_v = nd.val;
        uint32_t old_sz = nd.entry_size;
        lru_dval_t saved_key = nd.key;
        nd.val = val;
        nd.entry_size = entry_size;
        nd.expire_ms = exp_ms;
        rc = mds_lru_write_node(st, nid, &nd);
        if (rc != LRU_OK) {
            mds_lru_release_val(st, key);
            mds_lru_release_val(st, val);
            return rc;
        }
        if (sm->calc_size >= (uint64_t)old_sz)
            sm->calc_size -= (uint64_t)old_sz;
        else
            sm->calc_size = 0u;
        sm->calc_size += (uint64_t)entry_size;
        // Release redundant input key & replaced old_v ONLY after node commit succeeds
        if (lru_dval_is_ref(key) && (key.lo != saved_key.lo || key.hi != saved_key.hi))
            mds_lru_release_val(st, key);
        if (lru_dval_is_ref(old_v) && (old_v.lo != val.lo || old_v.hi != val.hi))
            mds_lru_release_val(st, old_v);
        rc = mds_lru_meta_move_front(st, nid);
        if (rc != LRU_OK)
            return rc;
    } else {
        // 16-way SwissTable rehashes cleanly at 75% (counts live + tombstones)
        if ((uint64_t)(sm->hash_used + 1u) * 4u >= (uint64_t)sm->hash_cap * 3u) {
            uint32_t new_cap = sm->hash_cap;
            if ((uint64_t)(sm->size + 1u) * 2u >= (uint64_t)sm->hash_cap) {
                if (sm->hash_cap >= (1u << 30)) {
                    mds_lru_release_val(st, key);
                    mds_lru_release_val(st, val);
                    return LRU_ERR_FULL;
                }
                new_cap = sm->hash_cap << 1;
            }
            rc = mds_lru_rehash(st, new_cap);
            if (rc == LRU_OK)
                rc = mds_lru_hash_find(st, h, key, &slot, &nid, &found);
            if (rc != LRU_OK) {
                mds_lru_release_val(st, key);
                mds_lru_release_val(st, val);
                return rc;
            }
        }
        if (slot == LRU_INVALID_ID) {
            mds_lru_release_val(st, key);
            mds_lru_release_val(st, val);
            return LRU_ERR_CORRUPT;
        }
        rc = mds_lru_alloc_node(st, &nid);
        if (rc != LRU_OK) {
            mds_lru_release_val(st, key);
            mds_lru_release_val(st, val);
            return rc;
        }
        sm = mds_lru_sm(st);
        mds_lru_node_t nd;
        memset(&nd, 0, sizeof(nd));
        nd.key = key;
        nd.val = val;
        nd.entry_size = entry_size;
        nd.state = 1u;
        nd.expire_ms = exp_ms;
        nd.hash = h;

        mds_lru_rt_t rt;
        rc = mds_lru_rt_get_const(st, &rt);
        uint32_t g = slot >> 4;
        uint32_t s = slot & 15u;
        uint32_t bsh = mds_lru_hbshift(st);
        uint32_t hpi = g >> bsh;
        if (rc == LRU_OK && hpi >= rt.hdr->hash_parts)
            rc = LRU_ERR_CORRUPT;
        if (rc == LRU_OK)
            rc = mds_lru_write_node(st, nid, &nd);
        if (rc == LRU_OK) {
            uint32_t hpid = rt.hash_pids[hpi];
            void* hbase = NULL;
            rc = lru_part_acquire_rw(st, hpid, &hbase);
            if (rc == LRU_OK) {
                mds_lru_hblk_t* blk = &mds_lru_hblks_ptr(hbase)[g & ((1u << bsh) - 1u)];
                if (blk->ctrl[s] == MDS_LRU_CTRL_EMPTY)
                    sm->hash_used++;
                blk->ctrl[s] = mds_lru_h2(h);
                blk->nids[s] = nid;
                lru_part_release_rw(st, hpid, 1);
            }
        }
        if (rc != LRU_OK) {
            // Roll back node slot onto freelist & release owned key/val
            memset(&nd, 0, sizeof(nd));
            (void)mds_lru_write_node(st, nid, &nd);
            mds_lru_rt_t rrt;
            if (mds_lru_rt_get(st, &rrt) == LRU_OK && nid < rrt.hdr->link_cap) {
                rrt.links[nid].prev = LRU_INVALID_ID;
                rrt.links[nid].next = sm->free_head;
                sm->free_head = nid;
            }
            mds_lru_release_val(st, key);
            mds_lru_release_val(st, val);
            return rc;
        }
        rc = mds_lru_meta_push_front(st, nid);
        if (rc != LRU_OK) {
            (void)mds_lru_hash_del_nid(st, h, nid);
            memset(&nd, 0, sizeof(nd));
            (void)mds_lru_write_node(st, nid, &nd);
            mds_lru_rt_t rrt;
            if (mds_lru_rt_get(st, &rrt) == LRU_OK && nid < rrt.hdr->link_cap) {
                rrt.links[nid].prev = LRU_INVALID_ID;
                rrt.links[nid].next = sm->free_head;
                sm->free_head = nid;
            }
            mds_lru_release_val(st, key);
            mds_lru_release_val(st, val);
            return rc;
        }
        sm->size++;
        sm->calc_size += (uint64_t)entry_size;
    }

    // Evict from LRU tail while over capacity or maxSize (never evict entry just inserted at head)
    mds_lru_kv_t* ev = NULL;
    size_t ev_n = 0u, ev_cap = 0u;
    sm = mds_lru_sm(st);
    while (sm->tail != LRU_INVALID_ID && sm->tail != nid
        && (sm->size > sm->capacity || (sm->max_size > 0u && sm->calc_size > sm->max_size))) {
        uint32_t victim = sm->tail;
        lru_dval_t vk = lru_dval_undef(), vv = lru_dval_undef();
        int keep_ev = (out_evicted != NULL);
        rc = mds_lru_drop_node(st, victim, keep_ev ? 0 : 1, &vk, &vv);
        if (rc != LRU_OK)
            break;
        sm = mds_lru_sm(st);
        sm->evictions++;
        if (keep_ev) {
            if (ev_n == ev_cap) {
                size_t nc = ev_cap ? (ev_cap << 1) : 8u;
                mds_lru_kv_t* ne = ev ? (mds_lru_kv_t*)realloc(ev, nc * sizeof(mds_lru_kv_t))
                                      : (mds_lru_kv_t*)malloc(nc * sizeof(mds_lru_kv_t));
                if (!ne) {
                    mds_lru_release_val(st, vk);
                    mds_lru_release_val(st, vv);
                    continue;
                }
                ev = ne;
                ev_cap = nc;
            }
            ev[ev_n].key = vk;
            ev[ev_n].val = vv;
            ev_n++;
        }
    }
    lru_store_mark_meta_dirty(st);
    if (out_evicted)
        *out_evicted = ev;
    if (out_evicted_n)
        *out_evicted_n = ev_n;
    return rc;
}

int mds_lru_has(lru_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int* out_has)
{
    if (!st || !key || !out_has)
        return LRU_ERR_INVALID;
    *out_has = 0;
    uint64_t h = mds_lru_lkey_hash(key);
    uint32_t nid = LRU_INVALID_ID;
    mds_lru_node_t nd;
    int found = 0;
    int rc = mds_lru_hash_find_lkey(st, h, key, &nid, &nd, &found);
    if (rc != LRU_OK || !found)
        return rc;
    if (nd.expire_ms != 0u && now_ms >= nd.expire_ms)
        return LRU_OK;
    *out_has = 1;
    return LRU_OK;
}

int mds_lru_del(lru_store_t* st, const mds_lru_key_t* key, int* out_existed)
{
    if (!st || !key || !out_existed)
        return LRU_ERR_INVALID;
    if (lru_store_is_readonly(st))
        return LRU_ERR_RDONLY;
    *out_existed = 0;
    uint64_t h = mds_lru_lkey_hash(key);
    uint32_t nid = LRU_INVALID_ID;
    int found = 0;
    int rc = mds_lru_hash_find_lkey(st, h, key, &nid, NULL, &found);
    if (rc != LRU_OK || !found)
        return rc;
    rc = mds_lru_drop_node(st, nid, 1, NULL, NULL);
    if (rc != LRU_OK)
        return rc;
    *out_existed = 1;
    return LRU_OK;
}

int mds_lru_rem_ttl(lru_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int* out_found, int* out_infinite, uint64_t* out_ms)
{
    if (!st || !key || !out_found || !out_infinite || !out_ms)
        return LRU_ERR_INVALID;
    *out_found = 0;
    *out_infinite = 0;
    *out_ms = 0u;
    uint64_t h = mds_lru_lkey_hash(key);
    uint32_t nid = LRU_INVALID_ID;
    mds_lru_node_t nd;
    int found = 0;
    int rc = mds_lru_hash_find_lkey(st, h, key, &nid, &nd, &found);
    if (rc != LRU_OK || !found)
        return rc;
    if (nd.expire_ms == 0u) {
        *out_found = 1;
        *out_infinite = 1;
        return LRU_OK;
    }
    if (now_ms >= nd.expire_ms)
        return LRU_OK;
    *out_found = 1;
    *out_ms = nd.expire_ms - now_ms;
    return LRU_OK;
}

int mds_lru_purge_expired(lru_store_t* st, uint64_t now_ms, uint32_t* out_removed)
{
    if (!st || !out_removed)
        return LRU_ERR_INVALID;
    if (lru_store_is_readonly(st))
        return LRU_ERR_RDONLY;
    *out_removed = 0u;
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    uint32_t max_steps = sm->size;
    uint32_t cur = sm->head;
    uint32_t rem = 0u;
    for (uint32_t steps = 0u; cur != LRU_INVALID_ID; steps++) {
        if (steps >= max_steps)
            return LRU_ERR_CORRUPT;
        mds_lru_rt_t rt;
        int rc = mds_lru_rt_get_const(st, &rt);
        if (rc != LRU_OK || cur >= rt.hdr->link_cap)
            return LRU_ERR_CORRUPT;
        uint32_t next = rt.links[cur].next;
        mds_lru_node_t nd;
        rc = mds_lru_read_node(st, cur, &nd);
        if (rc != LRU_OK)
            return rc;
        if (nd.expire_ms != 0u && now_ms >= nd.expire_ms) {
            rc = mds_lru_drop_node(st, cur, 1, NULL, NULL);
            if (rc != LRU_OK)
                return rc;
            sm = mds_lru_sm(st);
            sm->expired++;
            rem++;
        }
        cur = next;
    }
    *out_removed = rem;
    return LRU_OK;
}

// Pin-safe clear: releases external refs via lru_dval_release, frees ONLY own node/hash partitions
int mds_lru_clear(lru_store_t* st)
{
    if (!st)
        return LRU_ERR_INVALID;
    if (lru_store_is_readonly(st))
        return LRU_ERR_RDONLY;

    mds_lru_smeta_t saved = *mds_lru_sm(st);
    mds_lru_rt_t rt;
    uint32_t* npids = NULL;
    uint32_t* hpids = NULL;
    uint32_t np = 0u, hp = 0u;
    if (mds_lru_rt_get_const(st, &rt) == LRU_OK) {
        np = rt.hdr->node_parts;
        hp = rt.hdr->hash_parts;
        if (np > 0u) {
            npids = (uint32_t*)malloc((size_t)np * sizeof(uint32_t));
            if (!npids)
                return LRU_ERR_OOM;
            memcpy(npids, rt.node_pids, (size_t)np * sizeof(uint32_t));
        }
        if (hp > 0u) {
            hpids = (uint32_t*)malloc((size_t)hp * sizeof(uint32_t));
            if (!hpids) {
                free(npids);
                return LRU_ERR_OOM;
            }
            memcpy(hpids, rt.hash_pids, (size_t)hp * sizeof(uint32_t));
        }

        // Release external blobs of live nodes via fixed stack batch (pin-safe, 0 OOM leaks)
        if (saved.size > 0u) {
            lru_dval_t batch[256];
            size_t nb = 0u;
            uint32_t cur = saved.head;
            for (uint32_t steps = 0u; cur != LRU_INVALID_ID && steps < saved.size; steps++) {
                if (cur >= rt.hdr->link_cap)
                    break;
                uint32_t next = rt.links[cur].next;
                mds_lru_node_t nd;
                if (mds_lru_read_node(st, cur, &nd) == LRU_OK) {
                    if (lru_dval_is_ref(nd.key)) {
                        batch[nb++] = nd.key;
                        if (nb == 256u) {
                            for (size_t r = 0u; r < nb; r++)
                                mds_lru_release_val(st, batch[r]);
                            nb = 0u;
                        }
                    }
                    if (lru_dval_is_ref(nd.val)) {
                        batch[nb++] = nd.val;
                        if (nb == 256u) {
                            for (size_t r = 0u; r < nb; r++)
                                mds_lru_release_val(st, batch[r]);
                            nb = 0u;
                        }
                    }
                }
                cur = next;
            }
            for (size_t r = 0u; r < nb; r++)
                mds_lru_release_val(st, batch[r]);
        }
    }

    for (uint32_t i = 0u; i < np; i++)
        (void)lru_part_free(st, npids[i]);
    for (uint32_t i = 0u; i < hp; i++)
        (void)lru_part_free(st, hpids[i]);
    free(npids);
    free(hpids);
    lru_store_val_sweep(st, 0);

    size_t rb = 0u;
    void* rbase = lru_store_routing_ptr(st, &rb);
    if (rbase && rb >= sizeof(mds_lru_rt_hdr_t)) {
        memset(rbase, 0, sizeof(mds_lru_rt_hdr_t));
        lru_store_mark_routing_dirty(st, 0u, sizeof(mds_lru_rt_hdr_t));
    }
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    memset(sm, 0, sizeof(*sm));
    int rc = mds_lru_init(st, saved.capacity, saved.default_ttl_ms, saved.max_size, saved.flags);
    if (rc != LRU_OK)
        return rc;
    sm = mds_lru_sm(st);
    sm->hits = saved.hits;
    sm->misses = saved.misses;
    sm->evictions = saved.evictions;
    sm->expired = saved.expired;
    lru_store_mark_meta_dirty(st);
    return LRU_OK;
}

// Compact live LRU entries densely in MRU->LRU order, defrag external blobs, shrink hash & idx.mds
int mds_lru_compact(lru_store_t* st)
{
    if (!st)
        return LRU_ERR_INVALID;
    if (lru_store_is_readonly(st))
        return LRU_ERR_RDONLY;

    mds_lru_smeta_t* sm = mds_lru_sm(st);
    uint32_t nepp = sm->node_epp;
    if (nepp == 0u)
        return LRU_ERR_CORRUPT;
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get_const(st, &rt);
    if (rc != LRU_OK)
        return rc;

    uint32_t old_np = rt.hdr->node_parts;
    uint32_t old_hp = rt.hdr->hash_parts;
    uint32_t* old_npids = old_np ? (uint32_t*)malloc((size_t)old_np * sizeof(uint32_t)) : NULL;
    uint32_t* old_hpids = old_hp ? (uint32_t*)malloc((size_t)old_hp * sizeof(uint32_t)) : NULL;
    if ((old_np && !old_npids) || (old_hp && !old_hpids)) {
        free(old_npids);
        free(old_hpids);
        return LRU_ERR_OOM;
    }
    if (old_np > 0u)
        memcpy(old_npids, rt.node_pids, (size_t)old_np * sizeof(uint32_t));
    if (old_hp > 0u)
        memcpy(old_hpids, rt.hash_pids, (size_t)old_hp * sizeof(uint32_t));

    // Walk MRU->LRU chain and snapshot all live nodes
    uint32_t live = sm->size;
    mds_lru_node_t* nodes = live ? (mds_lru_node_t*)malloc((size_t)live * sizeof(mds_lru_node_t)) : NULL;
    mds_lru_node_t* fresh = live ? (mds_lru_node_t*)malloc((size_t)live * sizeof(mds_lru_node_t)) : NULL;
    if (live && (!nodes || !fresh)) {
        free(nodes);
        free(fresh);
        free(old_npids);
        free(old_hpids);
        return LRU_ERR_OOM;
    }
    uint32_t cur = sm->head;
    uint32_t n = 0u;
    lru_part_rc_t nrc;
    lru_part_rc_init(&nrc, st);
    while (cur != LRU_INVALID_ID && n < live) {
        if (cur >= sm->node_used || cur >= rt.hdr->link_cap) {
            rc = LRU_ERR_CORRUPT;
            break;
        }
        uint32_t npi = cur / nepp;
        if (npi >= old_np) {
            rc = LRU_ERR_CORRUPT;
            break;
        }
        rc = lru_part_rc_pin(&nrc, old_npids[npi]);
        if (rc != LRU_OK)
            break;
        nodes[n++] = mds_lru_nodes_const(nrc.base)[cur % nepp];
        cur = rt.links[cur].next;
    }
    lru_part_rc_done(&nrc);
    if (rc == LRU_OK && (n != live || cur != LRU_INVALID_ID))
        rc = LRU_ERR_CORRUPT;

    // Atomically clone external key/value blobs into fresh blob partitions
    uint32_t new_blob_part = LRU_INVALID_ID;
    uint32_t cloned = 0u;
    if (rc == LRU_OK) {
        for (uint32_t i = 0u; i < live; i++) {
            fresh[i] = nodes[i];
            if (lru_dval_is_ref(nodes[i].key)) {
                rc = lru_dval_clone(st, &new_blob_part, nodes[i].key, &fresh[i].key);
                if (rc != LRU_OK)
                    break;
            }
            if (lru_dval_is_ref(nodes[i].val)) {
                rc = lru_dval_clone(st, &new_blob_part, nodes[i].val, &fresh[i].val);
                if (rc != LRU_OK) {
                    if (lru_dval_is_ref(nodes[i].key) && lru_dval_is_ref(fresh[i].key))
                        lru_dval_release(st, fresh[i].key);
                    break;
                }
            }
            cloned++;
        }
    }

    // Allocate minimal fresh node partitions packed sequentially [0..live-1]
    uint32_t new_np = live ? ((live + nepp - 1u) / nepp) : 0u;
    uint32_t* new_npids = (rc == LRU_OK && new_np) ? (uint32_t*)malloc((size_t)new_np * sizeof(uint32_t)) : NULL;
    if (rc == LRU_OK && new_np && !new_npids)
        rc = LRU_ERR_OOM;
    uint32_t alloc_np = 0u;
    if (rc == LRU_OK) {
        for (uint32_t pi = 0u; pi < new_np; pi++) {
            uint32_t pid = LRU_INVALID_ID;
            rc = lru_part_alloc(st, LRU_PART_ACTIVE, &pid);
            if (rc != LRU_OK)
                break;
            new_npids[alloc_np++] = pid;
            void* pbase = NULL;
            rc = lru_part_acquire_rw(st, pid, &pbase);
            if (rc != LRU_OK)
                break;
            uint32_t base_id = pi * nepp;
            uint32_t take = live - base_id;
            if (take > nepp)
                take = nepp;
            mds_lru_init_dpart_hdr(st, pid, pbase, MDS_LRU_HDR_OFF + take * (uint32_t)sizeof(mds_lru_node_t));
            memcpy(mds_lru_nodes_ptr(pbase), fresh + base_id, (size_t)take * sizeof(mds_lru_node_t));
            lru_part_release_rw(st, pid, 1);
        }
    }

    // Allocate minimal fresh SwissTable hash table (0 tombstones!)
    uint32_t new_hcap = 16u;
    while ((uint64_t)new_hcap < (uint64_t)live * 2u && new_hcap < (1u << 30))
        new_hcap <<= 1;
    uint32_t new_hp = 0u;
    uint32_t* new_hpids = NULL;
    if (rc == LRU_OK) {
        rc = mds_lru_alloc_htable(st, new_hcap, &new_hp, &new_hpids);
        for (uint32_t i = 0u; rc == LRU_OK && i < live; i++)
            rc = mds_lru_htable_insert_fresh(st, new_hpids, new_hp, new_hcap, fresh[i].hash, i);
    }

    // Build compact idx.mds staging buffer
    uint32_t np_cap = new_np < 4u ? 4u : new_np;
    uint32_t hp_cap = new_hp < 4u ? 4u : new_hp;
    uint32_t lk_cap = live < 64u ? 64u : live;
    mds_lru_rt_t nlay;
    uint8_t* rtmp = NULL;
    if (rc == LRU_OK)
        rc = mds_lru_rt_layout(np_cap, hp_cap, lk_cap, &nlay);
    if (rc == LRU_OK) {
        rtmp = (uint8_t*)calloc(1u, nlay.total_bytes);
        if (!rtmp)
            rc = LRU_ERR_OOM;
    }
    if (rc == LRU_OK) {
        mds_lru_rt_hdr_t* nh = (mds_lru_rt_hdr_t*)(void*)rtmp;
        nh->magic = MDS_LRU_RT_MAGIC;
        nh->node_parts = new_np;
        nh->node_part_cap = np_cap;
        nh->hash_parts = new_hp;
        nh->hash_part_cap = hp_cap;
        nh->link_cap = lk_cap;
        if (new_np > 0u)
            memcpy(rtmp + nlay.off_npids, new_npids, (size_t)new_np * sizeof(uint32_t));
        if (new_hp > 0u)
            memcpy(rtmp + nlay.off_hpids, new_hpids, (size_t)new_hp * sizeof(uint32_t));
        mds_lru_link_t* nl = (mds_lru_link_t*)(void*)(rtmp + nlay.off_links);
        for (uint32_t i = 0u; i < live; i++) {
            nl[i].prev = (i == 0u) ? LRU_INVALID_ID : (i - 1u);
            nl[i].next = (i + 1u < live) ? (i + 1u) : LRU_INVALID_ID;
        }
        rc = lru_store_routing_resize(st, nlay.total_bytes);
        if (rc == LRU_OK) {
            void* rdst = lru_store_routing_ptr(st, NULL);
            memcpy(rdst, rtmp, nlay.total_bytes);
            lru_store_mark_routing_dirty(st, 0u, nlay.total_bytes);
        }
    }
    free(rtmp);

    if (rc != LRU_OK) {
        for (uint32_t i = 0u; i < cloned; i++) {
            if (lru_dval_is_ref(nodes[i].key) && lru_dval_is_ref(fresh[i].key))
                lru_dval_release(st, fresh[i].key);
            if (lru_dval_is_ref(nodes[i].val) && lru_dval_is_ref(fresh[i].val))
                lru_dval_release(st, fresh[i].val);
        }
        for (uint32_t i = 0u; i < alloc_np; i++)
            (void)lru_part_free(st, new_npids[i]);
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)lru_part_free(st, new_hpids[i]);
        lru_store_val_sweep(st, 0);
        free(new_npids);
        free(new_hpids);
        free(nodes);
        free(fresh);
        free(old_npids);
        free(old_hpids);
        return rc;
    }

    // Commit smeta, release old external blobs & old partitions
    sm = mds_lru_sm(st);
    sm->head = live ? 0u : LRU_INVALID_ID;
    sm->tail = live ? (live - 1u) : LRU_INVALID_ID;
    sm->free_head = LRU_INVALID_ID;
    sm->node_used = live;
    sm->node_parts = new_np;
    sm->hash_cap = new_hcap;
    sm->hash_parts = new_hp;
    sm->hash_used = live;
    for (uint32_t i = 0u; i < live; i++) {
        mds_lru_release_val(st, nodes[i].key);
        mds_lru_release_val(st, nodes[i].val);
    }
    sm = mds_lru_sm(st);
    if (new_blob_part != LRU_INVALID_ID) {
        sm->active_blob_part = new_blob_part;
    } else if (sm->active_blob_part != LRU_INVALID_ID) {
        const lru_part_entry_t* bpe = lru_store_part_entry_const(st, sm->active_blob_part);
        if (!bpe || (bpe->flags & LRU_PART_FREE) != 0u)
            sm->active_blob_part = LRU_INVALID_ID;
    }
    lru_store_mark_meta_dirty(st);
    for (uint32_t i = 0u; i < old_np; i++)
        (void)lru_part_free(st, old_npids[i]);
    for (uint32_t i = 0u; i < old_hp; i++)
        (void)lru_part_free(st, old_hpids[i]);
    lru_store_val_sweep(st, 0);

    free(new_npids);
    free(new_hpids);
    free(nodes);
    free(fresh);
    free(old_npids);
    free(old_hpids);
    return LRU_OK;
}

int mds_lru_entries(lru_store_t* st, uint64_t now_ms, int reverse, mds_lru_kv_t** out_items, size_t* out_n)
{
    if (!st || !out_items || !out_n)
        return LRU_ERR_INVALID;
    *out_items = NULL;
    *out_n = 0u;
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    if (sm->size == 0u)
        return LRU_OK;
    mds_lru_rt_t rt;
    int rc = mds_lru_rt_get_const(st, &rt);
    if (rc != LRU_OK)
        return rc;
    uint32_t nepp = sm->node_epp;
    if (nepp == 0u)
        return LRU_ERR_CORRUPT;
    mds_lru_kv_t* arr = (mds_lru_kv_t*)malloc((size_t)sm->size * sizeof(mds_lru_kv_t));
    if (!arr)
        return LRU_ERR_OOM;

    lru_part_rc_t nrc;
    lru_part_rc_init(&nrc, st);
    uint32_t cur = reverse ? sm->tail : sm->head;
    size_t n = 0u;
    for (uint32_t steps = 0u; cur != LRU_INVALID_ID && steps < sm->size; steps++) {
        uint32_t pi = cur / nepp;
        if (cur >= sm->node_used || cur >= rt.hdr->link_cap || pi >= rt.hdr->node_parts) {
            rc = LRU_ERR_CORRUPT;
            break;
        }
        rc = lru_part_rc_pin(&nrc, rt.node_pids[pi]);
        if (rc != LRU_OK)
            break;
        mds_lru_node_t nd = mds_lru_nodes_const(nrc.base)[cur % nepp];
        if (nd.expire_ms == 0u || now_ms < nd.expire_ms) {
            arr[n].key = nd.key;
            arr[n].val = nd.val;
            n++;
        }
        cur = reverse ? rt.links[cur].prev : rt.links[cur].next;
    }
    lru_part_rc_done(&nrc);
    if (rc != LRU_OK) {
        free(arr);
        return rc;
    }
    *out_items = arr;
    *out_n = n;
    return LRU_OK;
}
