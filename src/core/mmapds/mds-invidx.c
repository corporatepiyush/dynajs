#include "mds-invidx.h"

#include <math.h>
#include <stdlib.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define MDS_INV_SIMD_NEON 1
#elif defined(__SSE2__)
#include <emmintrin.h>
#define MDS_INV_SIMD_SSE2 1
#endif

#define MDS_INV_RT_MAGIC 0x4D444953u
#define MDS_INV_HDR_OFF 64u
#define MDS_INV_CTRL_EMPTY 0x80u
#define MDS_INV_CTRL_TOMB 0xFEu
#define MDS_INV_INIT_HCAP 64u
#define MDS_INV_MAX_PARTS (1u << 24)
#define MDS_INV_TSUM_TAIL_SMALL 128u
#define MDS_INV_TSUM_TAIL_MAX 512u

// 80-byte 16-way SwissTable group block: 16B ctrl + 64B dense ids
typedef struct {
    uint8_t ctrl[16];
    uint32_t ids[16];
} mds_inv_hblk_t;

// 16-byte meta-resident term prefix summary for O(log T) prefix & suggest queries
typedef struct {
    uint64_t pfx8_be;
    uint32_t tid;
    uint32_t str_len;
} mds_inv_tsum_t;

// 72-byte idx.mds routing header
typedef struct {
    uint32_t magic;
    uint32_t flags;
    uint32_t doc_hp;
    uint32_t doc_hcap;
    uint32_t doc_rp;
    uint32_t doc_rcap;
    uint32_t term_hp;
    uint32_t term_hcap;
    uint32_t term_rp;
    uint32_t term_rcap;
    uint32_t pblk_p;
    uint32_t pblk_cap;
    uint32_t dtblk_p;
    uint32_t dtblk_cap;
    uint32_t str_p;
    uint32_t str_cap;
    uint32_t tsum_len;
    uint32_t tsum_cap;
    uint32_t tsum_sorted_len;
    uint32_t pad0;
} mds_inv_rt_hdr_t;

_Static_assert(sizeof(mds_inv_hblk_t) == 80, "mds_inv_hblk_t must be 80 bytes");
_Static_assert(sizeof(mds_inv_tsum_t) == 16, "mds_inv_tsum_t must be 16 bytes");
_Static_assert(sizeof(mds_inv_rt_hdr_t) == 80, "mds_inv_rt_hdr_t must be 80 bytes");

typedef struct {
    mds_inv_rt_hdr_t* hdr;
    uint32_t* doc_hpids;
    uint32_t* doc_rpids;
    uint32_t* term_hpids;
    uint32_t* term_rpids;
    uint32_t* pblk_pids;
    uint32_t* dtblk_pids;
    uint32_t* str_pids;
    mds_inv_tsum_t* tsum;
    size_t off_dh;
    size_t off_dr;
    size_t off_th;
    size_t off_tr;
    size_t off_pb;
    size_t off_dt;
    size_t off_st;
    size_t off_tsum;
    size_t total_bytes;
} mds_inv_rt_t;

static inline int mds_inv_is_tok_byte(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80u;
}

static inline char mds_inv_lower(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32u) : (char)c;
}

static inline uint64_t mds_inv_pack_pfx8(const char* s, size_t len)
{
    uint64_t v = 0u;
    size_t n = len < 8u ? len : 8u;
    for (size_t i = 0u; i < n; i++)
        v |= (uint64_t)(uint8_t)s[i] << (56u - (i << 3));
    return v;
}

static inline uint64_t mds_inv_pfx_hi_mask(size_t len)
{
    if (len == 0u)
        return UINT64_MAX;
    if (len >= 8u)
        return 0u;
    return (1ull << (64u - (len << 3))) - 1ull;
}

static inline mds_inv_smeta_t* mds_inv_sm(inv_store_t* st)
{
    return (mds_inv_smeta_t*)inv_store_smeta(st);
}

static inline const mds_inv_smeta_t* mds_inv_sm_const(const inv_store_t* st)
{
    return (const mds_inv_smeta_t*)inv_store_smeta_const(st);
}

static inline uint32_t mds_inv_hbshift(const inv_store_t* st)
{
    return inv_store_part_shift(st) - 7u;
}

static inline uint32_t mds_inv_hash_epp(const inv_store_t* st)
{
    return 1u << (mds_inv_hbshift(st) + 4u);
}

static inline uint32_t mds_inv_expected_drepp(const inv_store_t* st)
{
    uint32_t psize = inv_store_part_size(st);
    return (psize > MDS_INV_HDR_OFF) ? ((psize - MDS_INV_HDR_OFF) >> 4) : 0u;
}

static inline uint32_t mds_inv_expected_trepp(const inv_store_t* st)
{
    uint32_t psize = inv_store_part_size(st);
    return (psize > MDS_INV_HDR_OFF) ? ((psize - MDS_INV_HDR_OFF) >> 5) : 0u;
}

static inline uint32_t mds_inv_expected_pepp(const inv_store_t* st)
{
    uint32_t psize = inv_store_part_size(st);
    return (psize > MDS_INV_HDR_OFF) ? ((psize - MDS_INV_HDR_OFF) >> 8) : 0u;
}

static inline uint32_t mds_inv_expected_dtepp(const inv_store_t* st)
{
    uint32_t psize = inv_store_part_size(st);
    return (psize > MDS_INV_HDR_OFF) ? ((psize - MDS_INV_HDR_OFF) >> 7) : 0u;
}

static inline uint8_t mds_inv_h2(uint64_t h)
{
    return (uint8_t)((h >> 57) & 0x7Fu);
}

static inline inv_dpart_hdr_t* mds_inv_dhdr(void* pbase)
{
    return (inv_dpart_hdr_t*)pbase;
}

static inline const inv_dpart_hdr_t* mds_inv_dhdr_const(const void* pbase)
{
    return (const inv_dpart_hdr_t*)pbase;
}

static inline mds_inv_hblk_t* mds_inv_hblks_ptr(void* pbase)
{
    return (mds_inv_hblk_t*)(void*)((uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline const mds_inv_hblk_t* mds_inv_hblks_const(const void* pbase)
{
    return (const mds_inv_hblk_t*)(const void*)((const uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline mds_inv_doc_t* mds_inv_docs_ptr(void* pbase)
{
    return (mds_inv_doc_t*)(void*)((uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline const mds_inv_doc_t* mds_inv_docs_const(const void* pbase)
{
    return (const mds_inv_doc_t*)(const void*)((const uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline mds_inv_term_t* mds_inv_terms_ptr(void* pbase)
{
    return (mds_inv_term_t*)(void*)((uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline const mds_inv_term_t* mds_inv_terms_const(const void* pbase)
{
    return (const mds_inv_term_t*)(const void*)((const uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline mds_inv_pblk_t* mds_inv_pblks_ptr(void* pbase)
{
    return (mds_inv_pblk_t*)(void*)((uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline const mds_inv_pblk_t* mds_inv_pblks_const(const void* pbase)
{
    return (const mds_inv_pblk_t*)(const void*)((const uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline mds_inv_dtblk_t* mds_inv_dtblks_ptr(void* pbase)
{
    return (mds_inv_dtblk_t*)(void*)((uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline const mds_inv_dtblk_t* mds_inv_dtblks_const(const void* pbase)
{
    return (const mds_inv_dtblk_t*)(const void*)((const uint8_t*)pbase + MDS_INV_HDR_OFF);
}

static inline void mds_inv_init_dpart(inv_store_t* st, uint32_t pid, void* pbase, uint32_t used_bytes)
{
    inv_dpart_hdr_t* dh = mds_inv_dhdr(pbase);
    memset(dh, 0, sizeof(*dh));
    dh->magic = INV_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)INV_KIND_INVERTEDINDEX;
    dh->used_bytes = used_bytes;
    inv_part_set_used(st, pid, used_bytes);
}

static inline void mds_inv_grow_used(inv_store_t* st, uint32_t pid, void* pbase, uint32_t end_bytes)
{
    inv_dpart_hdr_t* dh = mds_inv_dhdr(pbase);
    if (__builtin_expect(end_bytes > dh->used_bytes, 0)) {
        dh->used_bytes = end_bytes;
        inv_part_set_used(st, pid, end_bytes);
    }
}

static int mds_inv_dpart_valid(const inv_store_t* st, uint32_t pid, const void* pbase)
{
    const inv_dpart_hdr_t* dh = mds_inv_dhdr_const(pbase);
    uint32_t psize = inv_store_part_size(st);
    return dh->magic == INV_DPART_MAGIC && dh->part_id == pid
        && dh->ds_kind == (uint32_t)INV_KIND_INVERTEDINDEX
        && dh->used_bytes >= MDS_INV_HDR_OFF && dh->used_bytes <= psize;
}

// ============================================================================
// SIMD 16-way SwissTable Ctrl Matching
// ============================================================================

#if defined(MDS_INV_SIMD_NEON)
static inline uint32_t mds_inv_neon_mask(uint8x16_t cmp)
{
    static const uint8_t bits[16] = { 1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128 };
    uint8x16_t masked = vandq_u8(cmp, vld1q_u8(bits));
    uint8x8_t lo = vget_low_u8(masked);
    uint8x8_t hi = vget_high_u8(masked);
    return (uint32_t)vaddv_u8(lo) | ((uint32_t)vaddv_u8(hi) << 8);
}
#endif

static inline uint32_t mds_inv_match_byte(const uint8_t ctrl[16], uint8_t tag)
{
#if defined(MDS_INV_SIMD_NEON)
    return mds_inv_neon_mask(vceqq_u8(vld1q_u8(ctrl), vdupq_n_u8(tag)));
#elif defined(MDS_INV_SIMD_SSE2)
    return (uint32_t)_mm_movemask_epi8(
        _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i*)ctrl), _mm_set1_epi8((char)tag)));
#else
    uint32_t m = 0u;
    for (uint32_t i = 0u; i < 16u; i++) {
        if (ctrl[i] == tag)
            m |= (1u << i);
    }
    return m;
#endif
}

static inline uint32_t mds_inv_match_empty_or_tomb(const uint8_t ctrl[16])
{
#if defined(MDS_INV_SIMD_NEON)
    return mds_inv_neon_mask(vcltq_s8(vld1q_s8((const int8_t*)ctrl), vdupq_n_s8(0)));
#elif defined(MDS_INV_SIMD_SSE2)
    return (uint32_t)_mm_movemask_epi8(_mm_loadu_si128((const __m128i*)ctrl));
#else
    uint32_t m = 0u;
    for (uint32_t i = 0u; i < 16u; i++) {
        if ((ctrl[i] & 0x80u) != 0u)
            m |= (1u << i);
    }
    return m;
#endif
}

// ============================================================================
// Routing Table (idx.mds) Layout & Growth
// ============================================================================

static int mds_inv_rt_layout(uint32_t dhc, uint32_t drc, uint32_t thc, uint32_t trc,
    uint32_t pbc, uint32_t dtc, uint32_t stc, uint32_t tsc, mds_inv_rt_t* out)
{
    if (dhc > MDS_INV_MAX_PARTS || drc > MDS_INV_MAX_PARTS || thc > MDS_INV_MAX_PARTS
        || trc > MDS_INV_MAX_PARTS || pbc > MDS_INV_MAX_PARTS || dtc > MDS_INV_MAX_PARTS
        || stc > MDS_INV_MAX_PARTS || tsc > (1u << 26))
        return INV_ERR_FULL;
    size_t off = sizeof(mds_inv_rt_hdr_t);
    size_t off_dh = off;
    off += (size_t)dhc * sizeof(uint32_t);
    size_t off_dr = off;
    off += (size_t)drc * sizeof(uint32_t);
    size_t off_th = off;
    off += (size_t)thc * sizeof(uint32_t);
    size_t off_tr = off;
    off += (size_t)trc * sizeof(uint32_t);
    size_t off_pb = off;
    off += (size_t)pbc * sizeof(uint32_t);
    size_t off_dt = off;
    off += (size_t)dtc * sizeof(uint32_t);
    size_t off_st = off;
    off += (size_t)stc * sizeof(uint32_t);
    size_t off_tsum = (off + 7u) & ~(size_t)7u;
    size_t tot = off_tsum + (size_t)tsc * sizeof(mds_inv_tsum_t);
    memset(out, 0, sizeof(*out));
    out->off_dh = off_dh;
    out->off_dr = off_dr;
    out->off_th = off_th;
    out->off_tr = off_tr;
    out->off_pb = off_pb;
    out->off_dt = off_dt;
    out->off_st = off_st;
    out->off_tsum = off_tsum;
    out->total_bytes = tot;
    return INV_OK;
}

static inline int mds_inv_rt_bind(void* base, size_t rlen, mds_inv_rt_t* out)
{
    if (__builtin_expect(!base || rlen < sizeof(mds_inv_rt_hdr_t), 0))
        return INV_ERR_CORRUPT;
    mds_inv_rt_hdr_t* h = (mds_inv_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_INV_RT_MAGIC || h->flags != 0u || h->pad0 != 0u
            || h->doc_hp > h->doc_hcap || h->doc_rp > h->doc_rcap
            || h->term_hp > h->term_hcap || h->term_rp > h->term_rcap
            || h->pblk_p > h->pblk_cap || h->dtblk_p > h->dtblk_cap
            || h->str_p > h->str_cap || h->tsum_len > h->tsum_cap
            || h->tsum_sorted_len > h->tsum_len, 0))
        return INV_ERR_CORRUPT;
    if (mds_inv_rt_layout(h->doc_hcap, h->doc_rcap, h->term_hcap, h->term_rcap,
            h->pblk_cap, h->dtblk_cap, h->str_cap, h->tsum_cap, out) != INV_OK
        || out->total_bytes > rlen)
        return INV_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    out->hdr = h;
    out->doc_hpids = (uint32_t*)(void*)(p + out->off_dh);
    out->doc_rpids = (uint32_t*)(void*)(p + out->off_dr);
    out->term_hpids = (uint32_t*)(void*)(p + out->off_th);
    out->term_rpids = (uint32_t*)(void*)(p + out->off_tr);
    out->pblk_pids = (uint32_t*)(void*)(p + out->off_pb);
    out->dtblk_pids = (uint32_t*)(void*)(p + out->off_dt);
    out->str_pids = (uint32_t*)(void*)(p + out->off_st);
    out->tsum = (mds_inv_tsum_t*)(void*)(p + out->off_tsum);
    return INV_OK;
}

static inline int mds_inv_rt_get(inv_store_t* st, mds_inv_rt_t* out)
{
    size_t rlen = 0u;
    void* base = inv_store_routing_ptr(st, &rlen);
    return mds_inv_rt_bind(base, rlen, out);
}

static inline int mds_inv_rt_get_const(const inv_store_t* st, mds_inv_rt_t* out)
{
    size_t rlen = 0u;
    const void* base = inv_store_routing_ptr_const(st, &rlen);
    return mds_inv_rt_bind((void*)(uintptr_t)base, rlen, out);
}

static inline uint32_t mds_inv_grow_cap(uint32_t cur, uint32_t need, uint32_t init_cap, uint32_t max_cap)
{
    if (need <= cur)
        return cur;
    uint32_t nc = cur ? cur : init_cap;
    while (nc < need) {
        if (nc >= max_cap)
            return max_cap;
        nc = (nc <= max_cap / 2u) ? (nc << 1) : max_cap;
    }
    return nc;
}

static int mds_inv_rt_ensure(inv_store_t* st, uint32_t min_dh, uint32_t min_dr, uint32_t min_th,
    uint32_t min_tr, uint32_t min_pb, uint32_t min_dt, uint32_t min_st, uint32_t min_ts)
{
    mds_inv_rt_t cur;
    int rc = mds_inv_rt_get(st, &cur);
    if (rc != INV_OK)
        return rc;
    mds_inv_rt_hdr_t h = *cur.hdr;
    if (min_dh <= h.doc_hcap && min_dr <= h.doc_rcap && min_th <= h.term_hcap && min_tr <= h.term_rcap
        && min_pb <= h.pblk_cap && min_dt <= h.dtblk_cap && min_st <= h.str_cap && min_ts <= h.tsum_cap)
        return INV_OK;

    uint32_t ndh = mds_inv_grow_cap(h.doc_hcap, min_dh, 4u, MDS_INV_MAX_PARTS);
    uint32_t ndr = mds_inv_grow_cap(h.doc_rcap, min_dr, 4u, MDS_INV_MAX_PARTS);
    uint32_t nth = mds_inv_grow_cap(h.term_hcap, min_th, 4u, MDS_INV_MAX_PARTS);
    uint32_t ntr = mds_inv_grow_cap(h.term_rcap, min_tr, 4u, MDS_INV_MAX_PARTS);
    uint32_t npb = mds_inv_grow_cap(h.pblk_cap, min_pb, 4u, MDS_INV_MAX_PARTS);
    uint32_t ndt = mds_inv_grow_cap(h.dtblk_cap, min_dt, 4u, MDS_INV_MAX_PARTS);
    uint32_t nst = mds_inv_grow_cap(h.str_cap, min_st, 4u, MDS_INV_MAX_PARTS);
    uint32_t nts = mds_inv_grow_cap(h.tsum_cap, min_ts, 64u, 1u << 26);
    if (min_dh > ndh || min_dr > ndr || min_th > nth || min_tr > ntr
        || min_pb > npb || min_dt > ndt || min_st > nst || min_ts > nts)
        return INV_ERR_FULL;

    mds_inv_rt_t nl;
    rc = mds_inv_rt_layout(ndh, ndr, nth, ntr, npb, ndt, nst, nts, &nl);
    if (rc != INV_OK)
        return rc;

    uint8_t* snap = (uint8_t*)malloc(cur.total_bytes);
    if (!snap)
        return INV_ERR_OOM;
    memcpy(snap, cur.hdr, cur.total_bytes);

    rc = inv_store_routing_resize(st, nl.total_bytes);
    if (rc != INV_OK) {
        free(snap);
        return rc;
    }

    uint8_t* dst = (uint8_t*)inv_store_routing_ptr(st, NULL);
    memset(dst, 0, nl.total_bytes);
    h.doc_hcap = ndh;
    h.doc_rcap = ndr;
    h.term_hcap = nth;
    h.term_rcap = ntr;
    h.pblk_cap = npb;
    h.dtblk_cap = ndt;
    h.str_cap = nst;
    h.tsum_cap = nts;
    memcpy(dst, &h, sizeof(h));
    if (h.doc_hp)
        memcpy(dst + nl.off_dh, snap + cur.off_dh, (size_t)h.doc_hp * sizeof(uint32_t));
    if (h.doc_rp)
        memcpy(dst + nl.off_dr, snap + cur.off_dr, (size_t)h.doc_rp * sizeof(uint32_t));
    if (h.term_hp)
        memcpy(dst + nl.off_th, snap + cur.off_th, (size_t)h.term_hp * sizeof(uint32_t));
    if (h.term_rp)
        memcpy(dst + nl.off_tr, snap + cur.off_tr, (size_t)h.term_rp * sizeof(uint32_t));
    if (h.pblk_p)
        memcpy(dst + nl.off_pb, snap + cur.off_pb, (size_t)h.pblk_p * sizeof(uint32_t));
    if (h.dtblk_p)
        memcpy(dst + nl.off_dt, snap + cur.off_dt, (size_t)h.dtblk_p * sizeof(uint32_t));
    if (h.str_p)
        memcpy(dst + nl.off_st, snap + cur.off_st, (size_t)h.str_p * sizeof(uint32_t));
    if (h.tsum_len)
        memcpy(dst + nl.off_tsum, snap + cur.off_tsum, (size_t)h.tsum_len * sizeof(mds_inv_tsum_t));
    free(snap);
    inv_store_mark_routing_dirty(st, 0u, nl.total_bytes);
    return INV_OK;
}

// ============================================================================
// Demand-Paged Data Partition Allocation Helpers
// ============================================================================

static int mds_inv_alloc_hash_parts(inv_store_t* st, uint32_t hcap, uint32_t* out_np, uint32_t** out_pids)
{
    uint32_t hepp = mds_inv_hash_epp(st);
    uint32_t np = (hcap + hepp - 1u) / hepp;
    if (np == 0u)
        np = 1u;
    uint32_t* pids = (uint32_t*)malloc((size_t)np * sizeof(uint32_t));
    if (!pids)
        return INV_ERR_OOM;
    uint32_t rem_slots = hcap;
    for (uint32_t i = 0u; i < np; i++) {
        int rc = inv_part_alloc(st, INV_PART_ACTIVE, &pids[i]);
        if (rc != INV_OK) {
            for (uint32_t k = 0u; k < i; k++)
                (void)inv_part_free(st, pids[k]);
            free(pids);
            return rc;
        }
        uint32_t slots = rem_slots < hepp ? rem_slots : hepp;
        rem_slots -= slots;
        uint32_t nblks = (slots + 15u) >> 4;
        uint32_t used = MDS_INV_HDR_OFF + nblks * (uint32_t)sizeof(mds_inv_hblk_t);
        void* pbase = NULL;
        rc = inv_part_acquire_rw(st, pids[i], &pbase);
        if (rc != INV_OK) {
            for (uint32_t k = 0u; k <= i; k++)
                (void)inv_part_free(st, pids[k]);
            free(pids);
            return rc;
        }
        mds_inv_init_dpart(st, pids[i], pbase, used);
        mds_inv_hblk_t* blks = mds_inv_hblks_ptr(pbase);
        for (uint32_t b = 0u; b < nblks; b++)
            memset(blks[b].ctrl, MDS_INV_CTRL_EMPTY, 16u);
        inv_part_release_rw(st, pids[i], 1);
    }
    *out_np = np;
    *out_pids = pids;
    return INV_OK;
}

static int mds_inv_alloc_slab_part(inv_store_t* st, uint32_t* out_pid)
{
    uint32_t pid = INV_INVALID_ID;
    int rc = inv_part_alloc(st, INV_PART_ACTIVE, &pid);
    if (rc != INV_OK)
        return rc;
    void* pbase = NULL;
    rc = inv_part_acquire_rw(st, pid, &pbase);
    if (rc != INV_OK) {
        (void)inv_part_free(st, pid);
        return rc;
    }
    mds_inv_init_dpart(st, pid, pbase, MDS_INV_HDR_OFF);
    inv_part_release_rw(st, pid, 1);
    *out_pid = pid;
    return INV_OK;
}

// ============================================================================
// Stateless Public Tokenizer + Zero-Malloc Internal Scratch Tokenizer
// ============================================================================

int mds_inv_tokenize(const char* text, size_t len, char*** out_toks, uint32_t** out_lens, size_t* out_n)
{
    *out_toks = NULL;
    *out_lens = NULL;
    *out_n = 0u;
    if (!text || len == 0u)
        return INV_OK;

    char** toks = NULL;
    uint32_t* lens = NULL;
    size_t n = 0u, cap = 0u;
    size_t i = 0u;
    while (i < len) {
        while (i < len && !mds_inv_is_tok_byte((uint8_t)text[i]))
            i++;
        if (i >= len)
            break;
        size_t start = i;
        while (i < len && mds_inv_is_tok_byte((uint8_t)text[i]))
            i++;
        size_t tlen = i - start;
        if (tlen > MDS_INV_MAX_TOK)
            tlen = MDS_INV_MAX_TOK;
        if (n == cap) {
            size_t nc = cap ? (cap << 1) : 32u;
            char** nt = toks ? (char**)realloc(toks, nc * sizeof(char*)) : (char**)malloc(nc * sizeof(char*));
            if (!nt) {
                mds_inv_tokens_free(toks, lens, n);
                return INV_ERR_OOM;
            }
            toks = nt;
            uint32_t* nl = lens ? (uint32_t*)realloc(lens, nc * sizeof(uint32_t))
                                : (uint32_t*)malloc(nc * sizeof(uint32_t));
            if (!nl) {
                mds_inv_tokens_free(toks, lens, n);
                return INV_ERR_OOM;
            }
            lens = nl;
            cap = nc;
        }
        char* s = (char*)malloc(tlen + 1u);
        if (!s) {
            mds_inv_tokens_free(toks, lens, n);
            return INV_ERR_OOM;
        }
        for (size_t k = 0u; k < tlen; k++)
            s[k] = mds_inv_lower((uint8_t)text[start + k]);
        s[tlen] = '\0';
        toks[n] = s;
        lens[n] = (uint32_t)tlen;
        n++;
    }
    *out_toks = toks;
    *out_lens = lens;
    *out_n = n;
    return INV_OK;
}

void mds_inv_tokens_free(char** toks, uint32_t* lens, size_t n)
{
    if (toks) {
        for (size_t i = 0u; i < n; i++)
            free(toks[i]);
        free(toks);
    }
    free(lens);
}

typedef struct {
    uint32_t off;
    uint32_t len;
} mds_inv_span_t;

typedef struct {
    char* buf;
    mds_inv_span_t* spans;
    size_t buf_len;
    size_t buf_cap;
    size_t n;
    size_t cap;
    int buf_heap;
    int spans_heap;
    char stack_buf[4096];
    mds_inv_span_t stack_spans[256];
} mds_inv_tokbuf_t;

static void mds_inv_tokbuf_init(mds_inv_tokbuf_t* tb)
{
    tb->buf = tb->stack_buf;
    tb->spans = tb->stack_spans;
    tb->buf_len = 0u;
    tb->buf_cap = sizeof(tb->stack_buf);
    tb->n = 0u;
    tb->cap = sizeof(tb->stack_spans) / sizeof(tb->stack_spans[0]);
    tb->buf_heap = 0;
    tb->spans_heap = 0;
}

static void mds_inv_tokbuf_free(mds_inv_tokbuf_t* tb)
{
    if (tb->buf_heap)
        free(tb->buf);
    if (tb->spans_heap)
        free(tb->spans);
}

static int mds_inv_tokbuf_run(mds_inv_tokbuf_t* tb, const char* text, size_t len)
{
    if (!text || len == 0u)
        return INV_OK;
    size_t i = 0u;
    while (i < len) {
        while (i < len && !mds_inv_is_tok_byte((uint8_t)text[i]))
            i++;
        if (i >= len)
            break;
        size_t start = i;
        while (i < len && mds_inv_is_tok_byte((uint8_t)text[i]))
            i++;
        size_t tlen = i - start;
        if (tlen > MDS_INV_MAX_TOK)
            tlen = MDS_INV_MAX_TOK;
        if (__builtin_expect(tb->n == tb->cap, 0)) {
            if (tb->cap > SIZE_MAX / (2u * sizeof(mds_inv_span_t)))
                return INV_ERR_OOM;
            size_t nc = tb->cap << 1;
            mds_inv_span_t* ns = tb->spans_heap
                ? (mds_inv_span_t*)realloc(tb->spans, nc * sizeof(mds_inv_span_t))
                : (mds_inv_span_t*)malloc(nc * sizeof(mds_inv_span_t));
            if (!ns)
                return INV_ERR_OOM;
            if (!tb->spans_heap)
                memcpy(ns, tb->spans, tb->n * sizeof(mds_inv_span_t));
            tb->spans = ns;
            tb->cap = nc;
            tb->spans_heap = 1;
        }
        if (__builtin_expect(tb->buf_len + tlen > tb->buf_cap, 0)) {
            size_t nc = tb->buf_cap;
            while (nc < tb->buf_len + tlen) {
                if (nc > (SIZE_MAX >> 1))
                    return INV_ERR_OOM;
                nc <<= 1;
            }
            char* nb = tb->buf_heap ? (char*)realloc(tb->buf, nc) : (char*)malloc(nc);
            if (!nb)
                return INV_ERR_OOM;
            if (!tb->buf_heap && tb->buf_len > 0u)
                memcpy(nb, tb->buf, tb->buf_len);
            tb->buf = nb;
            tb->buf_cap = nc;
            tb->buf_heap = 1;
        }
        uint32_t off = (uint32_t)tb->buf_len;
        char* dst = tb->buf + off;
        for (size_t k = 0u; k < tlen; k++)
            dst[k] = mds_inv_lower((uint8_t)text[start + k]);
        tb->buf_len += tlen;
        tb->spans[tb->n].off = off;
        tb->spans[tb->n].len = (uint32_t)tlen;
        tb->n++;
    }
    return INV_OK;
}

static int mds_inv_is_stop_pinned(const uint8_t* sbase, uint32_t stop_bytes, const char* s, uint32_t len)
{
    if (!sbase || stop_bytes == 0u)
        return 0;
    const uint8_t* p = sbase + MDS_INV_HDR_OFF;
    uint32_t off = 0u;
    while (off + 4u <= stop_bytes) {
        uint32_t sl = 0u;
        memcpy(&sl, p + off, 4u);
        off += 4u;
        if (off + sl > stop_bytes)
            break;
        if (sl == len && memcmp(p + off, s, len) == 0)
            return 1;
        off += sl;
    }
    return 0;
}

// ============================================================================
// Dense Record Accessors (Zero udiv via inv_fastdiv32_q)
// ============================================================================

static inline int mds_inv_loc(uint32_t id, uint32_t epp, uint64_t inv, uint32_t np,
    uint32_t* out_pi, uint32_t* out_off)
{
    if (__builtin_expect(epp == 0u, 0))
        return INV_ERR_CORRUPT;
    uint32_t pi = inv_fastdiv32_q(id, epp, inv);
    if (__builtin_expect(pi >= np, 0))
        return INV_ERR_CORRUPT;
    *out_pi = pi;
    *out_off = id - pi * epp;
    return INV_OK;
}

static int mds_inv_read_doc_rec(inv_store_t* st, const mds_inv_rt_t* rt, uint32_t did,
    uint32_t drepp, uint64_t dinv, mds_inv_doc_t* out)
{
    uint32_t pi = 0u, off = 0u;
    int rc = mds_inv_loc(did, drepp, dinv, rt->hdr->doc_rp, &pi, &off);
    if (rc != INV_OK)
        return rc;
    uint32_t pid = rt->doc_rpids[pi];
    const void* pbase = NULL;
    rc = inv_part_acquire_ro(st, pid, &pbase);
    if (rc != INV_OK)
        return rc;
    *out = mds_inv_docs_const(pbase)[off];
    inv_part_release_ro(st, pid);
    return INV_OK;
}

static int mds_inv_write_doc_rec(inv_store_t* st, const mds_inv_rt_t* rt, uint32_t did,
    uint32_t drepp, uint64_t dinv, const mds_inv_doc_t* in)
{
    uint32_t pi = 0u, off = 0u;
    int rc = mds_inv_loc(did, drepp, dinv, rt->hdr->doc_rp, &pi, &off);
    if (rc != INV_OK)
        return rc;
    uint32_t pid = rt->doc_rpids[pi];
    void* pbase = NULL;
    rc = inv_part_acquire_rw(st, pid, &pbase);
    if (rc != INV_OK)
        return rc;
    mds_inv_docs_ptr(pbase)[off] = *in;
    mds_inv_grow_used(st, pid, pbase, MDS_INV_HDR_OFF + (off + 1u) * (uint32_t)sizeof(mds_inv_doc_t));
    inv_part_release_rw(st, pid, 1);
    return INV_OK;
}

static int mds_inv_read_term_rec(inv_store_t* st, const mds_inv_rt_t* rt, uint32_t tid,
    uint32_t trepp, uint64_t tinv, mds_inv_term_t* out)
{
    uint32_t pi = 0u, off = 0u;
    int rc = mds_inv_loc(tid, trepp, tinv, rt->hdr->term_rp, &pi, &off);
    if (rc != INV_OK)
        return rc;
    uint32_t pid = rt->term_rpids[pi];
    const void* pbase = NULL;
    rc = inv_part_acquire_ro(st, pid, &pbase);
    if (rc != INV_OK)
        return rc;
    *out = mds_inv_terms_const(pbase)[off];
    inv_part_release_ro(st, pid);
    return INV_OK;
}

static int mds_inv_write_term_rec(inv_store_t* st, const mds_inv_rt_t* rt, uint32_t tid,
    uint32_t trepp, uint64_t tinv, const mds_inv_term_t* in)
{
    uint32_t pi = 0u, off = 0u;
    int rc = mds_inv_loc(tid, trepp, tinv, rt->hdr->term_rp, &pi, &off);
    if (rc != INV_OK)
        return rc;
    uint32_t pid = rt->term_rpids[pi];
    void* pbase = NULL;
    rc = inv_part_acquire_rw(st, pid, &pbase);
    if (rc != INV_OK)
        return rc;
    mds_inv_terms_ptr(pbase)[off] = *in;
    mds_inv_grow_used(st, pid, pbase, MDS_INV_HDR_OFF + (off + 1u) * (uint32_t)sizeof(mds_inv_term_t));
    inv_part_release_rw(st, pid, 1);
    return INV_OK;
}

static int mds_inv_term_str_eq(inv_store_t* st, const mds_inv_term_t* t, const char* s, uint32_t len, int* out_eq)
{
    if (t->str_len != len) {
        *out_eq = 0;
        return INV_OK;
    }
    uint32_t psize = inv_store_part_size(st);
    if (t->str_off < MDS_INV_HDR_OFF || (uint64_t)t->str_off + (uint64_t)t->str_len > psize)
        return INV_ERR_CORRUPT;
    const void* pbase = NULL;
    int rc = inv_part_acquire_ro(st, t->str_pid, &pbase);
    if (rc != INV_OK)
        return rc;
    *out_eq = (memcmp(((const uint8_t*)pbase) + t->str_off, s, len) == 0) ? 1 : 0;
    inv_part_release_ro(st, t->str_pid);
    return INV_OK;
}

// ============================================================================
// 80B 16-Way SIMD SwissTable Lookup & Insert (Docs & Terms)
// ============================================================================

static int mds_inv_doc_hash_find(inv_store_t* st, const mds_inv_rt_t* rt, uint32_t doc_id,
    uint32_t* out_did, uint32_t* out_hslot, int* out_found)
{
    *out_found = 0;
    if (out_did)
        *out_did = INV_INVALID_ID;
    const mds_inv_smeta_t* sm = mds_inv_sm_const(st);
    uint32_t hcap = sm->doc_hcap;
    if (__builtin_expect(hcap < 16u || !inv_is_pow2_u32(hcap), 0))
        return INV_ERR_CORRUPT;
    uint32_t ngroups = hcap >> 4;
    uint32_t gmask = ngroups - 1u;
    uint32_t hbsh = mds_inv_hbshift(st);
    uint32_t hbmask = (1u << hbsh) - 1u;
    uint32_t drepp = sm->doc_rec_epp;
    uint64_t dinv = inv_fastdiv32_inv(drepp);
    uint64_t h = inv_mix64(doc_id);
    uint8_t h2 = mds_inv_h2(h);
    uint32_t g = (uint32_t)h & gmask;
    uint32_t first_tomb = INV_INVALID_ID;

    inv_part_rc_t hrc, drc;
    inv_part_rc_init(&hrc, st);
    inv_part_rc_init(&drc, st);

    for (uint32_t step = 0u; step < ngroups; step++) {
        uint32_t hpi = g >> hbsh;
        if (__builtin_expect(hpi >= rt->hdr->doc_hp, 0)) {
            inv_part_rc_done(&drc);
            inv_part_rc_done(&hrc);
            return INV_ERR_CORRUPT;
        }
        int rc = inv_part_rc_pin(&hrc, rt->doc_hpids[hpi]);
        if (rc != INV_OK) {
            inv_part_rc_done(&drc);
            inv_part_rc_done(&hrc);
            return rc;
        }
        const mds_inv_hblk_t* blk = &mds_inv_hblks_const(hrc.base)[g & hbmask];
        uint32_t m = mds_inv_match_byte(blk->ctrl, h2);
        while (m != 0u) {
            uint32_t lane = (uint32_t)__builtin_ctz(m);
            m &= m - 1u;
            uint32_t did = blk->ids[lane];
            if (did >= sm->doc_rec_count) {
                inv_part_rc_done(&drc);
                inv_part_rc_done(&hrc);
                return INV_ERR_CORRUPT;
            }
            uint32_t dpi = 0u, doff = 0u;
            rc = mds_inv_loc(did, drepp, dinv, rt->hdr->doc_rp, &dpi, &doff);
            if (rc == INV_OK)
                rc = inv_part_rc_pin(&drc, rt->doc_rpids[dpi]);
            if (rc != INV_OK) {
                inv_part_rc_done(&drc);
                inv_part_rc_done(&hrc);
                return rc;
            }
            const mds_inv_doc_t* d = &mds_inv_docs_const(drc.base)[doff];
            if (d->state == 1u && d->doc_id == doc_id) {
                inv_part_rc_done(&drc);
                inv_part_rc_done(&hrc);
                if (out_did)
                    *out_did = did;
                if (out_hslot)
                    *out_hslot = (g << 4) | lane;
                *out_found = 1;
                return INV_OK;
            }
        }
        uint32_t em = mds_inv_match_byte(blk->ctrl, MDS_INV_CTRL_EMPTY);
        if (em != 0u) {
            uint32_t slot = (first_tomb != INV_INVALID_ID)
                ? first_tomb : ((g << 4) | (uint32_t)__builtin_ctz(em));
            inv_part_rc_done(&drc);
            inv_part_rc_done(&hrc);
            if (out_hslot)
                *out_hslot = slot;
            return INV_OK;
        }
        if (first_tomb == INV_INVALID_ID) {
            uint32_t tm = mds_inv_match_byte(blk->ctrl, MDS_INV_CTRL_TOMB);
            if (tm != 0u)
                first_tomb = (g << 4) | (uint32_t)__builtin_ctz(tm);
        }
        g = (g + step + 1u) & gmask;
    }
    inv_part_rc_done(&drc);
    inv_part_rc_done(&hrc);
    if (out_hslot)
        *out_hslot = first_tomb;
    return INV_OK;
}

static int mds_inv_doc_hash_write_slot(inv_store_t* st, const mds_inv_rt_t* rt, uint32_t hslot,
    uint8_t ctrl_byte, uint32_t did, uint8_t* out_prev_ctrl)
{
    uint32_t g = hslot >> 4;
    uint32_t lane = hslot & 15u;
    uint32_t hbsh = mds_inv_hbshift(st);
    uint32_t hpi = g >> hbsh;
    if (__builtin_expect(hpi >= rt->hdr->doc_hp, 0))
        return INV_ERR_CORRUPT;
    uint32_t pid = rt->doc_hpids[hpi];
    void* pbase = NULL;
    int rc = inv_part_acquire_rw(st, pid, &pbase);
    if (rc != INV_OK)
        return rc;
    mds_inv_hblk_t* blk = &mds_inv_hblks_ptr(pbase)[g & ((1u << hbsh) - 1u)];
    if (out_prev_ctrl)
        *out_prev_ctrl = blk->ctrl[lane];
    blk->ctrl[lane] = ctrl_byte;
    blk->ids[lane] = did;
    inv_part_release_rw(st, pid, 1);
    return INV_OK;
}

static int mds_inv_doc_hash_insert_fresh(inv_store_t* st, const uint32_t* hpids, uint32_t nhp,
    uint32_t hcap, uint32_t doc_id, uint32_t did)
{
    uint32_t ngroups = hcap >> 4;
    uint32_t gmask = ngroups - 1u;
    uint32_t hbsh = mds_inv_hbshift(st);
    uint32_t hbmask = (1u << hbsh) - 1u;
    uint64_t h = inv_mix64(doc_id);
    uint8_t h2 = mds_inv_h2(h);
    uint32_t g = (uint32_t)h & gmask;
    for (uint32_t step = 0u; step < ngroups; step++) {
        uint32_t hpi = g >> hbsh;
        if (hpi >= nhp)
            return INV_ERR_CORRUPT;
        void* pbase = NULL;
        int rc = inv_part_acquire_rw(st, hpids[hpi], &pbase);
        if (rc != INV_OK)
            return rc;
        mds_inv_hblk_t* blk = &mds_inv_hblks_ptr(pbase)[g & hbmask];
        uint32_t em = mds_inv_match_empty_or_tomb(blk->ctrl);
        if (em != 0u) {
            uint32_t lane = (uint32_t)__builtin_ctz(em);
            blk->ctrl[lane] = h2;
            blk->ids[lane] = did;
            inv_part_release_rw(st, hpids[hpi], 1);
            return INV_OK;
        }
        inv_part_release_rw(st, hpids[hpi], 0);
        g = (g + step + 1u) & gmask;
    }
    return INV_ERR_FULL;
}

static int mds_inv_rehash_docs(inv_store_t* st, uint32_t new_cap)
{
    if (new_cap < MDS_INV_INIT_HCAP || !inv_is_pow2_u32(new_cap) || new_cap > (1u << 28))
        return INV_ERR_FULL;
    uint32_t new_hp = 0u;
    uint32_t* new_hpids = NULL;
    int rc = mds_inv_alloc_hash_parts(st, new_cap, &new_hp, &new_hpids);
    if (rc != INV_OK)
        return rc;

    mds_inv_rt_t rt;
    rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)inv_part_free(st, new_hpids[i]);
        free(new_hpids);
        return rc;
    }
    const mds_inv_smeta_t* smc = mds_inv_sm_const(st);
    uint32_t drepp = smc->doc_rec_epp;
    uint32_t rcnt = smc->doc_rec_count;
    uint32_t drp = rt.hdr->doc_rp;

    // Sequential scan over dense doc_rec slabs (zero hash-table probing!)
    uint32_t did = 0u;
    for (uint32_t pi = 0u; pi < drp && did < rcnt && rc == INV_OK; pi++) {
        const void* dbase = NULL;
        rc = inv_part_acquire_ro(st, rt.doc_rpids[pi], &dbase);
        if (rc != INV_OK)
            break;
        const mds_inv_doc_t* recs = mds_inv_docs_const(dbase);
        uint32_t take = rcnt - did;
        if (take > drepp)
            take = drepp;
        for (uint32_t j = 0u; j < take; j++) {
            if (recs[j].state == 1u) {
                rc = mds_inv_doc_hash_insert_fresh(st, new_hpids, new_hp, new_cap, recs[j].doc_id, did + j);
                if (rc != INV_OK)
                    break;
            }
        }
        inv_part_release_ro(st, rt.doc_rpids[pi]);
        did += take;
    }

    if (rc == INV_OK)
        rc = mds_inv_rt_ensure(st, new_hp, 0u, 0u, 0u, 0u, 0u, 0u, 0u);
    if (rc != INV_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)inv_part_free(st, new_hpids[i]);
        free(new_hpids);
        return rc;
    }
    rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)inv_part_free(st, new_hpids[i]);
        free(new_hpids);
        return rc;
    }

    uint32_t old_hp = rt.hdr->doc_hp;
    uint32_t* old_hpids = NULL;
    if (old_hp > 0u) {
        old_hpids = (uint32_t*)malloc((size_t)old_hp * sizeof(uint32_t));
        if (!old_hpids) {
            for (uint32_t i = 0u; i < new_hp; i++)
                (void)inv_part_free(st, new_hpids[i]);
            free(new_hpids);
            return INV_ERR_OOM;
        }
        memcpy(old_hpids, rt.doc_hpids, (size_t)old_hp * sizeof(uint32_t));
    }
    memcpy(rt.doc_hpids, new_hpids, (size_t)new_hp * sizeof(uint32_t));
    rt.hdr->doc_hp = new_hp;
    inv_store_mark_routing_dirty(st, 0u, rt.off_dh + (size_t)new_hp * sizeof(uint32_t));
    free(new_hpids);

    mds_inv_smeta_t* sm = mds_inv_sm(st);
    sm->doc_hcap = new_cap;
    sm->doc_htombs = 0u;
    inv_store_mark_meta_dirty(st);

    if (old_hpids) {
        for (uint32_t i = 0u; i < old_hp; i++)
            (void)inv_part_free(st, old_hpids[i]);
        free(old_hpids);
    }
    return INV_OK;
}

static int mds_inv_term_hash_find(inv_store_t* st, const mds_inv_rt_t* rt, const char* s, uint32_t len,
    uint64_t h, uint32_t* out_tid, uint32_t* out_hslot, int* out_found)
{
    *out_found = 0;
    if (out_tid)
        *out_tid = INV_INVALID_ID;
    const mds_inv_smeta_t* sm = mds_inv_sm_const(st);
    uint32_t hcap = sm->term_hcap;
    if (__builtin_expect(hcap < 16u || !inv_is_pow2_u32(hcap), 0))
        return INV_ERR_CORRUPT;
    uint32_t ngroups = hcap >> 4;
    uint32_t gmask = ngroups - 1u;
    uint32_t hbsh = mds_inv_hbshift(st);
    uint32_t hbmask = (1u << hbsh) - 1u;
    uint32_t trepp = sm->term_rec_epp;
    uint64_t tinv = inv_fastdiv32_inv(trepp);
    uint8_t h2 = mds_inv_h2(h);
    uint32_t g = (uint32_t)h & gmask;

    inv_part_rc_t hrc, trc;
    inv_part_rc_init(&hrc, st);
    inv_part_rc_init(&trc, st);

    for (uint32_t step = 0u; step < ngroups; step++) {
        uint32_t hpi = g >> hbsh;
        if (__builtin_expect(hpi >= rt->hdr->term_hp, 0)) {
            inv_part_rc_done(&trc);
            inv_part_rc_done(&hrc);
            return INV_ERR_CORRUPT;
        }
        int rc = inv_part_rc_pin(&hrc, rt->term_hpids[hpi]);
        if (rc != INV_OK) {
            inv_part_rc_done(&trc);
            inv_part_rc_done(&hrc);
            return rc;
        }
        const mds_inv_hblk_t* blk = &mds_inv_hblks_const(hrc.base)[g & hbmask];
        uint32_t m = mds_inv_match_byte(blk->ctrl, h2);
        while (m != 0u) {
            uint32_t lane = (uint32_t)__builtin_ctz(m);
            m &= m - 1u;
            uint32_t tid = blk->ids[lane];
            if (tid >= sm->term_rec_count) {
                inv_part_rc_done(&trc);
                inv_part_rc_done(&hrc);
                return INV_ERR_CORRUPT;
            }
            uint32_t tpi = 0u, toff = 0u;
            rc = mds_inv_loc(tid, trepp, tinv, rt->hdr->term_rp, &tpi, &toff);
            if (rc == INV_OK)
                rc = inv_part_rc_pin(&trc, rt->term_rpids[tpi]);
            if (rc != INV_OK) {
                inv_part_rc_done(&trc);
                inv_part_rc_done(&hrc);
                return rc;
            }
            mds_inv_term_t tm = mds_inv_terms_const(trc.base)[toff];
            if (tm.state == 1u && tm.hash == h && tm.str_len == len) {
                int eq = 0;
                rc = mds_inv_term_str_eq(st, &tm, s, len, &eq);
                if (rc != INV_OK) {
                    inv_part_rc_done(&trc);
                    inv_part_rc_done(&hrc);
                    return rc;
                }
                if (eq) {
                    inv_part_rc_done(&trc);
                    inv_part_rc_done(&hrc);
                    if (out_tid)
                        *out_tid = tid;
                    if (out_hslot)
                        *out_hslot = (g << 4) | lane;
                    *out_found = 1;
                    return INV_OK;
                }
            }
        }
        uint32_t em = mds_inv_match_byte(blk->ctrl, MDS_INV_CTRL_EMPTY);
        if (em != 0u) {
            uint32_t slot = (g << 4) | (uint32_t)__builtin_ctz(em);
            inv_part_rc_done(&trc);
            inv_part_rc_done(&hrc);
            if (out_hslot)
                *out_hslot = slot;
            return INV_OK;
        }
        g = (g + step + 1u) & gmask;
    }
    inv_part_rc_done(&trc);
    inv_part_rc_done(&hrc);
    return INV_ERR_FULL;
}

static int mds_inv_term_hash_write_slot(inv_store_t* st, const mds_inv_rt_t* rt, uint32_t hslot,
    uint8_t ctrl_byte, uint32_t tid)
{
    uint32_t g = hslot >> 4;
    uint32_t lane = hslot & 15u;
    uint32_t hbsh = mds_inv_hbshift(st);
    uint32_t hpi = g >> hbsh;
    if (__builtin_expect(hpi >= rt->hdr->term_hp, 0))
        return INV_ERR_CORRUPT;
    uint32_t pid = rt->term_hpids[hpi];
    void* pbase = NULL;
    int rc = inv_part_acquire_rw(st, pid, &pbase);
    if (rc != INV_OK)
        return rc;
    mds_inv_hblk_t* blk = &mds_inv_hblks_ptr(pbase)[g & ((1u << hbsh) - 1u)];
    blk->ctrl[lane] = ctrl_byte;
    blk->ids[lane] = tid;
    inv_part_release_rw(st, pid, 1);
    return INV_OK;
}

static int mds_inv_term_hash_insert_fresh(inv_store_t* st, const uint32_t* hpids, uint32_t nhp,
    uint32_t hcap, uint64_t h, uint32_t tid)
{
    uint32_t ngroups = hcap >> 4;
    uint32_t gmask = ngroups - 1u;
    uint32_t hbsh = mds_inv_hbshift(st);
    uint32_t hbmask = (1u << hbsh) - 1u;
    uint8_t h2 = mds_inv_h2(h);
    uint32_t g = (uint32_t)h & gmask;
    for (uint32_t step = 0u; step < ngroups; step++) {
        uint32_t hpi = g >> hbsh;
        if (hpi >= nhp)
            return INV_ERR_CORRUPT;
        void* pbase = NULL;
        int rc = inv_part_acquire_rw(st, hpids[hpi], &pbase);
        if (rc != INV_OK)
            return rc;
        mds_inv_hblk_t* blk = &mds_inv_hblks_ptr(pbase)[g & hbmask];
        uint32_t em = mds_inv_match_byte(blk->ctrl, MDS_INV_CTRL_EMPTY);
        if (em != 0u) {
            uint32_t lane = (uint32_t)__builtin_ctz(em);
            blk->ctrl[lane] = h2;
            blk->ids[lane] = tid;
            inv_part_release_rw(st, hpids[hpi], 1);
            return INV_OK;
        }
        inv_part_release_rw(st, hpids[hpi], 0);
        g = (g + step + 1u) & gmask;
    }
    return INV_ERR_FULL;
}

static int mds_inv_rehash_terms(inv_store_t* st, uint32_t new_cap)
{
    if (new_cap < MDS_INV_INIT_HCAP || !inv_is_pow2_u32(new_cap) || new_cap > (1u << 28))
        return INV_ERR_FULL;
    uint32_t new_hp = 0u;
    uint32_t* new_hpids = NULL;
    int rc = mds_inv_alloc_hash_parts(st, new_cap, &new_hp, &new_hpids);
    if (rc != INV_OK)
        return rc;

    mds_inv_rt_t rt;
    rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)inv_part_free(st, new_hpids[i]);
        free(new_hpids);
        return rc;
    }
    const mds_inv_smeta_t* smc = mds_inv_sm_const(st);
    uint32_t trepp = smc->term_rec_epp;
    uint32_t rcnt = smc->term_rec_count;
    uint32_t trp = rt.hdr->term_rp;

    // Sequential scan over dense term_rec slabs (ZERO posting rewrites!)
    uint32_t tid = 0u;
    for (uint32_t pi = 0u; pi < trp && tid < rcnt && rc == INV_OK; pi++) {
        const void* tbase = NULL;
        rc = inv_part_acquire_ro(st, rt.term_rpids[pi], &tbase);
        if (rc != INV_OK)
            break;
        const mds_inv_term_t* recs = mds_inv_terms_const(tbase);
        uint32_t take = rcnt - tid;
        if (take > trepp)
            take = trepp;
        for (uint32_t j = 0u; j < take; j++) {
            if (recs[j].state == 1u) {
                rc = mds_inv_term_hash_insert_fresh(st, new_hpids, new_hp, new_cap, recs[j].hash, tid + j);
                if (rc != INV_OK)
                    break;
            }
        }
        inv_part_release_ro(st, rt.term_rpids[pi]);
        tid += take;
    }

    if (rc == INV_OK)
        rc = mds_inv_rt_ensure(st, 0u, 0u, new_hp, 0u, 0u, 0u, 0u, 0u);
    if (rc != INV_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)inv_part_free(st, new_hpids[i]);
        free(new_hpids);
        return rc;
    }
    rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK) {
        for (uint32_t i = 0u; i < new_hp; i++)
            (void)inv_part_free(st, new_hpids[i]);
        free(new_hpids);
        return rc;
    }

    uint32_t old_hp = rt.hdr->term_hp;
    uint32_t* old_hpids = NULL;
    if (old_hp > 0u) {
        old_hpids = (uint32_t*)malloc((size_t)old_hp * sizeof(uint32_t));
        if (!old_hpids) {
            for (uint32_t i = 0u; i < new_hp; i++)
                (void)inv_part_free(st, new_hpids[i]);
            free(new_hpids);
            return INV_ERR_OOM;
        }
        memcpy(old_hpids, rt.term_hpids, (size_t)old_hp * sizeof(uint32_t));
    }
    memcpy(rt.term_hpids, new_hpids, (size_t)new_hp * sizeof(uint32_t));
    rt.hdr->term_hp = new_hp;
    inv_store_mark_routing_dirty(st, 0u, rt.off_th + (size_t)new_hp * sizeof(uint32_t));
    free(new_hpids);

    mds_inv_smeta_t* sm = mds_inv_sm(st);
    sm->term_hcap = new_cap;
    inv_store_mark_meta_dirty(st);

    if (old_hpids) {
        for (uint32_t i = 0u; i < old_hp; i++)
            (void)inv_part_free(st, old_hpids[i]);
        free(old_hpids);
    }
    return INV_OK;
}

// ============================================================================
// Meta-Resident tsum[] LSM-Style Sorted Prefix Maintenance
// ============================================================================

static int mds_inv_tsum_cmp(const void* a, const void* b)
{
    const mds_inv_tsum_t* x = (const mds_inv_tsum_t*)a;
    const mds_inv_tsum_t* y = (const mds_inv_tsum_t*)b;
    if (x->pfx8_be != y->pfx8_be)
        return x->pfx8_be < y->pfx8_be ? -1 : 1;
    return (x->tid > y->tid) - (x->tid < y->tid);
}

static int mds_inv_tsum_append(inv_store_t* st, uint64_t pfx8_be, uint32_t tid, uint32_t str_len)
{
    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;
    uint32_t need = rt.hdr->tsum_len + 1u;
    if (need > rt.hdr->tsum_cap) {
        rc = mds_inv_rt_ensure(st, 0u, 0u, 0u, 0u, 0u, 0u, 0u, need);
        if (rc != INV_OK)
            return rc;
        rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK)
            return rc;
    }
    uint32_t idx = rt.hdr->tsum_len++;
    rt.tsum[idx].pfx8_be = pfx8_be;
    rt.tsum[idx].tid = tid;
    rt.tsum[idx].str_len = str_len;

    uint32_t slen = rt.hdr->tsum_sorted_len;
    if (slen == idx && (idx == 0u || rt.tsum[idx - 1u].pfx8_be <= pfx8_be)) {
        rt.hdr->tsum_sorted_len = idx + 1u;
        inv_store_mark_routing_dirty(st, 0u, sizeof(mds_inv_rt_hdr_t));
        inv_store_mark_routing_dirty(st, rt.off_tsum + (size_t)idx * sizeof(mds_inv_tsum_t),
            sizeof(mds_inv_tsum_t));
        return INV_OK;
    }

    uint32_t tail = rt.hdr->tsum_len - slen;
    uint32_t thresh = slen < 1024u ? MDS_INV_TSUM_TAIL_SMALL : MDS_INV_TSUM_TAIL_MAX;
    if (tail >= thresh) {
        qsort(rt.tsum + slen, tail, sizeof(mds_inv_tsum_t), mds_inv_tsum_cmp);
        if (slen == 0u) {
            rt.hdr->tsum_sorted_len = rt.hdr->tsum_len;
        } else {
            mds_inv_tsum_t* tmp = (mds_inv_tsum_t*)malloc((size_t)rt.hdr->tsum_len * sizeof(mds_inv_tsum_t));
            if (tmp) {
                uint32_t a = 0u, b = slen, out = 0u;
                uint32_t tot = rt.hdr->tsum_len;
                while (a < slen && b < tot) {
                    if (rt.tsum[a].pfx8_be < rt.tsum[b].pfx8_be
                        || (rt.tsum[a].pfx8_be == rt.tsum[b].pfx8_be && rt.tsum[a].tid < rt.tsum[b].tid))
                        tmp[out++] = rt.tsum[a++];
                    else
                        tmp[out++] = rt.tsum[b++];
                }
                while (a < slen)
                    tmp[out++] = rt.tsum[a++];
                while (b < tot)
                    tmp[out++] = rt.tsum[b++];
                memcpy(rt.tsum, tmp, (size_t)tot * sizeof(mds_inv_tsum_t));
                free(tmp);
            } else {
                qsort(rt.tsum, rt.hdr->tsum_len, sizeof(mds_inv_tsum_t), mds_inv_tsum_cmp);
            }
            rt.hdr->tsum_sorted_len = rt.hdr->tsum_len;
        }
        inv_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    } else {
        inv_store_mark_routing_dirty(st, 0u, sizeof(mds_inv_rt_hdr_t));
        inv_store_mark_routing_dirty(st, rt.off_tsum + (size_t)idx * sizeof(mds_inv_tsum_t),
            sizeof(mds_inv_tsum_t));
    }
    return INV_OK;
}

// ============================================================================
// Block / Slab Allocators (doc_rec, term_rec, pblk, dtblk, str)
// ============================================================================

static int mds_inv_alloc_doc_rec(inv_store_t* st, uint32_t* out_did)
{
    mds_inv_smeta_t* sm = mds_inv_sm(st);
    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;
    if (sm->doc_free != INV_INVALID_ID) {
        uint32_t did = sm->doc_free;
        if (did >= sm->doc_rec_count)
            return INV_ERR_CORRUPT;
        mds_inv_doc_t rec;
        rc = mds_inv_read_doc_rec(st, &rt, did, sm->doc_rec_epp, inv_fastdiv32_inv(sm->doc_rec_epp), &rec);
        if (rc != INV_OK)
            return rc;
        if (rec.state != 0u || rec.first_dtblk == did
            || (rec.first_dtblk != INV_INVALID_ID && rec.first_dtblk >= sm->doc_rec_count))
            return INV_ERR_CORRUPT;
        sm->doc_free = rec.first_dtblk;
        *out_did = did;
        return INV_OK;
    }
    uint32_t did = sm->doc_rec_count;
    uint32_t need_p = did / sm->doc_rec_epp + 1u;
    if (need_p > rt.hdr->doc_rp) {
        rc = mds_inv_rt_ensure(st, 0u, need_p, 0u, 0u, 0u, 0u, 0u, 0u);
        if (rc != INV_OK)
            return rc;
        uint32_t npid = INV_INVALID_ID;
        rc = mds_inv_alloc_slab_part(st, &npid);
        if (rc != INV_OK)
            return rc;
        rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK) {
            (void)inv_part_free(st, npid);
            return rc;
        }
        rt.doc_rpids[rt.hdr->doc_rp++] = npid;
        inv_store_mark_routing_dirty(st, 0u, rt.off_dr + (size_t)rt.hdr->doc_rp * sizeof(uint32_t));
    }
    sm = mds_inv_sm(st);
    sm->doc_rec_count = did + 1u;
    *out_did = did;
    return INV_OK;
}

static int mds_inv_alloc_term_rec(inv_store_t* st, uint32_t* out_tid)
{
    mds_inv_smeta_t* sm = mds_inv_sm(st);
    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;
    uint32_t tid = sm->term_rec_count;
    uint32_t need_p = tid / sm->term_rec_epp + 1u;
    if (need_p > rt.hdr->term_rp) {
        rc = mds_inv_rt_ensure(st, 0u, 0u, 0u, need_p, 0u, 0u, 0u, 0u);
        if (rc != INV_OK)
            return rc;
        uint32_t npid = INV_INVALID_ID;
        rc = mds_inv_alloc_slab_part(st, &npid);
        if (rc != INV_OK)
            return rc;
        rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK) {
            (void)inv_part_free(st, npid);
            return rc;
        }
        rt.term_rpids[rt.hdr->term_rp++] = npid;
        inv_store_mark_routing_dirty(st, 0u, rt.off_tr + (size_t)rt.hdr->term_rp * sizeof(uint32_t));
    }
    sm = mds_inv_sm(st);
    sm->term_rec_count = tid + 1u;
    *out_tid = tid;
    return INV_OK;
}

static int mds_inv_alloc_pblk(inv_store_t* st, uint32_t* out_id)
{
    mds_inv_smeta_t* sm = mds_inv_sm(st);
    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;
    if (sm->pblk_free != INV_INVALID_ID) {
        uint32_t id = sm->pblk_free;
        if (id >= sm->pblk_count)
            return INV_ERR_CORRUPT;
        uint32_t pi = 0u, off = 0u;
        rc = mds_inv_loc(id, sm->pblk_epp, inv_fastdiv32_inv(sm->pblk_epp), rt.hdr->pblk_p, &pi, &off);
        if (rc != INV_OK)
            return rc;
        const void* pbase = NULL;
        rc = inv_part_acquire_ro(st, rt.pblk_pids[pi], &pbase);
        if (rc != INV_OK)
            return rc;
        const mds_inv_pblk_t* pb = &mds_inv_pblks_const(pbase)[off];
        uint32_t nxt = pb->next_blk;
        int ok = (pb->count == 0u && pb->term_id == INV_INVALID_ID && nxt != id
            && (nxt == INV_INVALID_ID || nxt < sm->pblk_count));
        inv_part_release_ro(st, rt.pblk_pids[pi]);
        if (!ok)
            return INV_ERR_CORRUPT;
        sm->pblk_free = nxt;
        *out_id = id;
        return INV_OK;
    }
    uint32_t id = sm->pblk_count;
    uint32_t need_p = id / sm->pblk_epp + 1u;
    if (need_p > rt.hdr->pblk_p) {
        rc = mds_inv_rt_ensure(st, 0u, 0u, 0u, 0u, need_p, 0u, 0u, 0u);
        if (rc != INV_OK)
            return rc;
        uint32_t npid = INV_INVALID_ID;
        rc = mds_inv_alloc_slab_part(st, &npid);
        if (rc != INV_OK)
            return rc;
        rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK) {
            (void)inv_part_free(st, npid);
            return rc;
        }
        rt.pblk_pids[rt.hdr->pblk_p++] = npid;
        inv_store_mark_routing_dirty(st, 0u, rt.off_pb + (size_t)rt.hdr->pblk_p * sizeof(uint32_t));
    }
    sm = mds_inv_sm(st);
    sm->pblk_count = id + 1u;
    *out_id = id;
    return INV_OK;
}

static int mds_inv_alloc_dtblk(inv_store_t* st, uint32_t* out_id)
{
    mds_inv_smeta_t* sm = mds_inv_sm(st);
    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;
    if (sm->dtblk_free != INV_INVALID_ID) {
        uint32_t id = sm->dtblk_free;
        if (id >= sm->dtblk_count)
            return INV_ERR_CORRUPT;
        uint32_t pi = 0u, off = 0u;
        rc = mds_inv_loc(id, sm->dtblk_epp, inv_fastdiv32_inv(sm->dtblk_epp), rt.hdr->dtblk_p, &pi, &off);
        if (rc != INV_OK)
            return rc;
        const void* pbase = NULL;
        rc = inv_part_acquire_ro(st, rt.dtblk_pids[pi], &pbase);
        if (rc != INV_OK)
            return rc;
        const mds_inv_dtblk_t* db = &mds_inv_dtblks_const(pbase)[off];
        uint32_t nxt = db->next_blk;
        int ok = (db->count == 0u && nxt != id && (nxt == INV_INVALID_ID || nxt < sm->dtblk_count));
        inv_part_release_ro(st, rt.dtblk_pids[pi]);
        if (!ok)
            return INV_ERR_CORRUPT;
        sm->dtblk_free = nxt;
        *out_id = id;
        return INV_OK;
    }
    uint32_t id = sm->dtblk_count;
    uint32_t need_p = id / sm->dtblk_epp + 1u;
    if (need_p > rt.hdr->dtblk_p) {
        rc = mds_inv_rt_ensure(st, 0u, 0u, 0u, 0u, 0u, need_p, 0u, 0u);
        if (rc != INV_OK)
            return rc;
        uint32_t npid = INV_INVALID_ID;
        rc = mds_inv_alloc_slab_part(st, &npid);
        if (rc != INV_OK)
            return rc;
        rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK) {
            (void)inv_part_free(st, npid);
            return rc;
        }
        rt.dtblk_pids[rt.hdr->dtblk_p++] = npid;
        inv_store_mark_routing_dirty(st, 0u, rt.off_dt + (size_t)rt.hdr->dtblk_p * sizeof(uint32_t));
    }
    sm = mds_inv_sm(st);
    sm->dtblk_count = id + 1u;
    *out_id = id;
    return INV_OK;
}

static int mds_inv_append_str(inv_store_t* st, const char* s, uint32_t len, uint32_t* out_pid, uint32_t* out_off)
{
    uint32_t psize = inv_store_part_size(st);
    if (len > psize - MDS_INV_HDR_OFF)
        return INV_ERR_FULL;
    mds_inv_smeta_t* sm = mds_inv_sm(st);
    uint32_t spid = sm->str_pid;
    uint32_t soff = sm->str_off;
    if (spid == INV_INVALID_ID || soff < MDS_INV_HDR_OFF || (uint64_t)soff + (uint64_t)len > psize) {
        mds_inv_rt_t rt;
        int rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK)
            return rc;
        rc = mds_inv_rt_ensure(st, 0u, 0u, 0u, 0u, 0u, 0u, rt.hdr->str_p + 1u, 0u);
        if (rc != INV_OK)
            return rc;
        rc = mds_inv_alloc_slab_part(st, &spid);
        if (rc != INV_OK)
            return rc;
        rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK) {
            (void)inv_part_free(st, spid);
            return rc;
        }
        rt.str_pids[rt.hdr->str_p++] = spid;
        inv_store_mark_routing_dirty(st, 0u, rt.off_st + (size_t)rt.hdr->str_p * sizeof(uint32_t));
        soff = MDS_INV_HDR_OFF;
        sm = mds_inv_sm(st);
        sm->str_pid = spid;
        sm->str_off = soff;
    }
    void* sbase = NULL;
    int rc = inv_part_acquire_rw(st, spid, &sbase);
    if (rc != INV_OK)
        return rc;
    if (len > 0u)
        memcpy(((uint8_t*)sbase) + soff, s, len);
    mds_inv_grow_used(st, spid, sbase, soff + len);
    inv_part_release_rw(st, spid, 1);
    sm = mds_inv_sm(st);
    sm->str_off = soff + len;
    *out_pid = spid;
    *out_off = soff;
    return INV_OK;
}

// ============================================================================
// Init & Strict Open Validation
// ============================================================================

int mds_inv_init(inv_store_t* st, double k1, double b, const char* const* stops, const uint32_t* stop_lens, size_t nstops)
{
    if (!st || !isfinite(k1) || !(k1 >= 0.0) || !isfinite(b) || !(b >= 0.0 && b <= 1.0))
        return INV_ERR_INVALID;
    mds_inv_smeta_t* sm = mds_inv_sm(st);
    if (sm->magic == MDS_INV_MAGIC)
        return INV_OK;

    uint32_t psize = inv_store_part_size(st);
    uint32_t drepp = mds_inv_expected_drepp(st);
    uint32_t trepp = mds_inv_expected_trepp(st);
    uint32_t pepp = mds_inv_expected_pepp(st);
    uint32_t dtepp = mds_inv_expected_dtepp(st);
    if (drepp == 0u || trepp == 0u || pepp == 0u || dtepp == 0u)
        return INV_ERR_INVALID;

    uint32_t dhp = 0u, thp = 0u;
    uint32_t* dhpids = NULL;
    uint32_t* thpids = NULL;
    uint32_t stop_pid = INV_INVALID_ID;
    uint32_t stop_bytes = 0u;
    uint32_t stop_cnt = 0u;

    int rc = mds_inv_alloc_hash_parts(st, MDS_INV_INIT_HCAP, &dhp, &dhpids);
    if (rc == INV_OK)
        rc = mds_inv_alloc_hash_parts(st, MDS_INV_INIT_HCAP, &thp, &thpids);

    if (rc == INV_OK && nstops > 0u) {
        rc = mds_inv_alloc_slab_part(st, &stop_pid);
        if (rc == INV_OK) {
            void* sbase = NULL;
            rc = inv_part_acquire_rw(st, stop_pid, &sbase);
            if (rc == INV_OK) {
                uint8_t* dst = (uint8_t*)sbase + MDS_INV_HDR_OFF;
                uint32_t max_sb = psize - MDS_INV_HDR_OFF;
                for (size_t i = 0u; i < nstops && rc == INV_OK; i++) {
                    mds_inv_tokbuf_t tb;
                    mds_inv_tokbuf_init(&tb);
                    rc = mds_inv_tokbuf_run(&tb, stops[i], stop_lens[i]);
                    if (rc == INV_OK) {
                        for (size_t j = 0u; j < tb.n; j++) {
                            const char* ts = tb.buf + tb.spans[j].off;
                            uint32_t tl = tb.spans[j].len;
                            if (mds_inv_is_stop_pinned((const uint8_t*)sbase, stop_bytes, ts, tl))
                                continue;
                            if ((uint64_t)stop_bytes + 4u + (uint64_t)tl > max_sb) {
                                rc = INV_ERR_FULL;
                                break;
                            }
                            memcpy(dst + stop_bytes, &tl, 4u);
                            memcpy(dst + stop_bytes + 4u, ts, tl);
                            stop_bytes += 4u + tl;
                            stop_cnt++;
                        }
                    }
                    mds_inv_tokbuf_free(&tb);
                }
                mds_inv_grow_used(st, stop_pid, sbase, MDS_INV_HDR_OFF + stop_bytes);
                inv_part_release_rw(st, stop_pid, 1);
            }
        }
    }

    mds_inv_rt_t nl;
    if (rc == INV_OK)
        rc = mds_inv_rt_layout(4u, 4u, 4u, 4u, 4u, 4u, 4u, 64u, &nl);
    if (rc == INV_OK)
        rc = inv_store_routing_resize(st, nl.total_bytes);
    if (rc != INV_OK) {
        for (uint32_t i = 0u; i < dhp; i++)
            (void)inv_part_free(st, dhpids[i]);
        for (uint32_t i = 0u; i < thp; i++)
            (void)inv_part_free(st, thpids[i]);
        if (stop_pid != INV_INVALID_ID)
            (void)inv_part_free(st, stop_pid);
        free(dhpids);
        free(thpids);
        return rc;
    }

    uint8_t* rbase = (uint8_t*)inv_store_routing_ptr(st, NULL);
    memset(rbase, 0, nl.total_bytes);
    mds_inv_rt_hdr_t h;
    memset(&h, 0, sizeof(h));
    h.magic = MDS_INV_RT_MAGIC;
    h.doc_hp = dhp;
    h.doc_hcap = 4u;
    h.doc_rcap = 4u;
    h.term_hp = thp;
    h.term_hcap = 4u;
    h.term_rcap = 4u;
    h.pblk_cap = 4u;
    h.dtblk_cap = 4u;
    h.str_cap = 4u;
    h.tsum_cap = 64u;
    memcpy(rbase, &h, sizeof(h));
    memcpy(rbase + nl.off_dh, dhpids, (size_t)dhp * sizeof(uint32_t));
    memcpy(rbase + nl.off_th, thpids, (size_t)thp * sizeof(uint32_t));
    free(dhpids);
    free(thpids);
    inv_store_mark_routing_dirty(st, 0u, nl.total_bytes);

    sm = mds_inv_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_INV_MAGIC;
    sm->k1 = k1;
    sm->b = b;
    sm->doc_hcap = MDS_INV_INIT_HCAP;
    sm->doc_free = INV_INVALID_ID;
    sm->doc_rec_epp = drepp;
    sm->term_hcap = MDS_INV_INIT_HCAP;
    sm->term_rec_epp = trepp;
    sm->pblk_free = INV_INVALID_ID;
    sm->pblk_epp = pepp;
    sm->dtblk_free = INV_INVALID_ID;
    sm->dtblk_epp = dtepp;
    sm->str_pid = INV_INVALID_ID;
    sm->stop_count = stop_cnt;
    sm->stop_pid = stop_pid;
    sm->stop_bytes = stop_bytes;
    inv_store_mark_meta_dirty(st);
    return INV_OK;
}

static int mds_inv_check_pids(inv_store_t* st, const uint32_t* pids, uint32_t n, uint32_t pcnt, uint8_t* seen)
{
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t pid = pids[i];
        if (pid >= pcnt || (seen[pid >> 3] & (1u << (pid & 7u))))
            return INV_ERR_CORRUPT;
        seen[pid >> 3] |= (uint8_t)(1u << (pid & 7u));
        const void* pbase = NULL;
        int rc = inv_part_acquire_ro(st, pid, &pbase);
        if (rc != INV_OK)
            return rc;
        int ok = mds_inv_dpart_valid(st, pid, pbase);
        inv_part_release_ro(st, pid);
        if (!ok)
            return INV_ERR_CORRUPT;
    }
    return INV_OK;
}

int mds_inv_validate_open(inv_store_t* st)
{
    if (!st)
        return INV_ERR_INVALID;
    const mds_inv_smeta_t* sm = mds_inv_sm_const(st);
    if (sm->magic != MDS_INV_MAGIC || !isfinite(sm->k1) || !(sm->k1 >= 0.0)
        || !isfinite(sm->b) || !(sm->b >= 0.0 && sm->b <= 1.0) || sm->flags != 0u)
        return INV_ERR_CORRUPT;
    uint32_t psize = inv_store_part_size(st);
    uint32_t hepp = mds_inv_hash_epp(st);
    if (sm->doc_hcap < MDS_INV_INIT_HCAP || !inv_is_pow2_u32(sm->doc_hcap)
        || sm->term_hcap < MDS_INV_INIT_HCAP || !inv_is_pow2_u32(sm->term_hcap))
        return INV_ERR_CORRUPT;
    if (sm->doc_rec_epp != mds_inv_expected_drepp(st) || sm->term_rec_epp != mds_inv_expected_trepp(st)
        || sm->pblk_epp != mds_inv_expected_pepp(st) || sm->dtblk_epp != mds_inv_expected_dtepp(st))
        return INV_ERR_CORRUPT;
    if (sm->doc_count > sm->doc_rec_count || sm->term_count != sm->term_rec_count
        || sm->live_terms > sm->term_count)
        return INV_ERR_CORRUPT;
    if ((sm->doc_free != INV_INVALID_ID && sm->doc_free >= sm->doc_rec_count)
        || (sm->pblk_free != INV_INVALID_ID && sm->pblk_free >= sm->pblk_count)
        || (sm->dtblk_free != INV_INVALID_ID && sm->dtblk_free >= sm->dtblk_count))
        return INV_ERR_CORRUPT;
    if ((uint64_t)sm->doc_count + (uint64_t)sm->doc_htombs > sm->doc_hcap
        || sm->term_count > sm->term_hcap)
        return INV_ERR_CORRUPT;

    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get_const(st, &rt);
    if (rc != INV_OK)
        return rc;
    uint32_t exp_dhp = (sm->doc_hcap + hepp - 1u) / hepp;
    uint32_t exp_thp = (sm->term_hcap + hepp - 1u) / hepp;
    if (rt.hdr->doc_hp != exp_dhp || rt.hdr->term_hp != exp_thp)
        return INV_ERR_CORRUPT;
    if ((uint64_t)sm->doc_rec_count > (uint64_t)rt.hdr->doc_rp * sm->doc_rec_epp
        || (uint64_t)sm->term_rec_count > (uint64_t)rt.hdr->term_rp * sm->term_rec_epp
        || (uint64_t)sm->pblk_count > (uint64_t)rt.hdr->pblk_p * sm->pblk_epp
        || (uint64_t)sm->dtblk_count > (uint64_t)rt.hdr->dtblk_p * sm->dtblk_epp)
        return INV_ERR_CORRUPT;
    if (rt.hdr->tsum_len != sm->term_rec_count)
        return INV_ERR_CORRUPT;

    for (uint32_t i = 0u; i < rt.hdr->tsum_len; i++) {
        if (rt.tsum[i].tid >= sm->term_rec_count || rt.tsum[i].str_len > MDS_INV_MAX_TOK)
            return INV_ERR_CORRUPT;
        if (i > 0u && i < rt.hdr->tsum_sorted_len && rt.tsum[i - 1u].pfx8_be > rt.tsum[i].pfx8_be)
            return INV_ERR_CORRUPT;
    }

    uint32_t pcnt = inv_store_part_count(st);
    uint8_t* seen = (uint8_t*)calloc(((size_t)pcnt + 7u) >> 3 ? (((size_t)pcnt + 7u) >> 3) : 1u, 1u);
    if (!seen)
        return INV_ERR_OOM;

    rc = mds_inv_check_pids(st, rt.doc_hpids, rt.hdr->doc_hp, pcnt, seen);
    if (rc == INV_OK)
        rc = mds_inv_check_pids(st, rt.doc_rpids, rt.hdr->doc_rp, pcnt, seen);
    if (rc == INV_OK)
        rc = mds_inv_check_pids(st, rt.term_hpids, rt.hdr->term_hp, pcnt, seen);
    if (rc == INV_OK)
        rc = mds_inv_check_pids(st, rt.term_rpids, rt.hdr->term_rp, pcnt, seen);
    if (rc == INV_OK)
        rc = mds_inv_check_pids(st, rt.pblk_pids, rt.hdr->pblk_p, pcnt, seen);
    if (rc == INV_OK)
        rc = mds_inv_check_pids(st, rt.dtblk_pids, rt.hdr->dtblk_p, pcnt, seen);
    if (rc == INV_OK)
        rc = mds_inv_check_pids(st, rt.str_pids, rt.hdr->str_p, pcnt, seen);

    if (rc == INV_OK && sm->str_pid != INV_INVALID_ID) {
        if (sm->str_off < MDS_INV_HDR_OFF || sm->str_off > psize || rt.hdr->str_p == 0u
            || rt.str_pids[rt.hdr->str_p - 1u] != sm->str_pid)
            rc = INV_ERR_CORRUPT;
    }
    if (rc == INV_OK && sm->stop_pid != INV_INVALID_ID) {
        if ((uint64_t)MDS_INV_HDR_OFF + (uint64_t)sm->stop_bytes > psize) {
            rc = INV_ERR_CORRUPT;
        } else {
            uint32_t spid = sm->stop_pid;
            rc = mds_inv_check_pids(st, &spid, 1u, pcnt, seen);
        }
    }
    free(seen);
    return rc;
}

// ============================================================================
// Remove (O(1) Per Term via Direct pblk_id in dtblk!)
// ============================================================================

static int mds_inv_unlink_posting(inv_store_t* st, const mds_inv_rt_t* rt, uint32_t tid,
    uint32_t pblk_id, uint32_t did, uint32_t pepp, uint64_t pinv, uint32_t trepp, uint64_t tinv)
{
    const mds_inv_smeta_t* smc = mds_inv_sm_const(st);
    if (tid >= smc->term_rec_count || pblk_id >= smc->pblk_count)
        return INV_ERR_CORRUPT;
    uint32_t ppi = 0u, poff = 0u;
    int rc = mds_inv_loc(pblk_id, pepp, pinv, rt->hdr->pblk_p, &ppi, &poff);
    if (rc != INV_OK)
        return rc;
    uint32_t ppid = rt->pblk_pids[ppi];
    void* pbase = NULL;
    rc = inv_part_acquire_rw(st, ppid, &pbase);
    if (rc != INV_OK)
        return rc;
    mds_inv_pblk_t* blk = &mds_inv_pblks_ptr(pbase)[poff];
    if (blk->term_id != tid || blk->count == 0u || blk->count > MDS_INV_PBLK_CAP) {
        inv_part_release_rw(st, ppid, 0);
        return INV_ERR_CORRUPT;
    }
    uint32_t pos = blk->count;
    for (uint32_t i = 0u; i < blk->count; i++) {
        if (blk->dids[i] == did) {
            pos = i;
            break;
        }
    }
    if (pos == blk->count) {
        inv_part_release_rw(st, ppid, 0);
        return INV_ERR_CORRUPT;
    }
    uint32_t last = blk->count - 1u;
    if (pos != last) {
        blk->dids[pos] = blk->dids[last];
        blk->tfs[pos] = blk->tfs[last];
    }
    blk->count = (uint16_t)last;
    uint32_t prev_b = blk->prev_blk;
    uint32_t next_b = blk->next_blk;
    int emptied = (last == 0u);
    if (emptied) {
        mds_inv_smeta_t* sm = mds_inv_sm(st);
        blk->next_blk = sm->pblk_free;
        blk->prev_blk = INV_INVALID_ID;
        blk->term_id = INV_INVALID_ID;
        sm->pblk_free = pblk_id;
    }
    inv_part_release_rw(st, ppid, 1);

    mds_inv_term_t tm;
    rc = mds_inv_read_term_rec(st, rt, tid, trepp, tinv, &tm);
    if (rc != INV_OK)
        return rc;
    if (emptied) {
        if (prev_b == INV_INVALID_ID) {
            tm.head_pblk = next_b;
        } else {
            if (prev_b >= smc->pblk_count)
                return INV_ERR_CORRUPT;
            uint32_t bpi = 0u, boff = 0u;
            rc = mds_inv_loc(prev_b, pepp, pinv, rt->hdr->pblk_p, &bpi, &boff);
            if (rc != INV_OK)
                return rc;
            void* bbase = NULL;
            rc = inv_part_acquire_rw(st, rt->pblk_pids[bpi], &bbase);
            if (rc != INV_OK)
                return rc;
            mds_inv_pblks_ptr(bbase)[boff].next_blk = next_b;
            inv_part_release_rw(st, rt->pblk_pids[bpi], 1);
        }
        if (next_b == INV_INVALID_ID) {
            tm.tail_pblk = prev_b;
        } else {
            if (next_b >= smc->pblk_count)
                return INV_ERR_CORRUPT;
            uint32_t bpi = 0u, boff = 0u;
            rc = mds_inv_loc(next_b, pepp, pinv, rt->hdr->pblk_p, &bpi, &boff);
            if (rc != INV_OK)
                return rc;
            void* bbase = NULL;
            rc = inv_part_acquire_rw(st, rt->pblk_pids[bpi], &bbase);
            if (rc != INV_OK)
                return rc;
            mds_inv_pblks_ptr(bbase)[boff].prev_blk = prev_b;
            inv_part_release_rw(st, rt->pblk_pids[bpi], 1);
        }
    }
    if (tm.df > 0u) {
        tm.df--;
        if (tm.df == 0u) {
            mds_inv_smeta_t* sm = mds_inv_sm(st);
            if (sm->live_terms > 0u)
                sm->live_terms--;
        }
    }
    return mds_inv_write_term_rec(st, rt, tid, trepp, tinv, &tm);
}

static int mds_inv_unlink_dtblks(inv_store_t* st, uint32_t did, uint32_t head_dt)
{
    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;
    const mds_inv_smeta_t* smc = mds_inv_sm_const(st);
    uint32_t pepp = smc->pblk_epp;
    uint64_t pinv = inv_fastdiv32_inv(pepp);
    uint32_t dtepp = smc->dtblk_epp;
    uint64_t dtinv = inv_fastdiv32_inv(dtepp);
    uint32_t trepp = smc->term_rec_epp;
    uint64_t tinv = inv_fastdiv32_inv(trepp);
    uint32_t max_steps = smc->dtblk_count;
    uint32_t steps = 0u;

    uint32_t cur = head_dt;
    while (cur != INV_INVALID_ID) {
        if (++steps > max_steps)
            return INV_ERR_CORRUPT;
        uint32_t dpi = 0u, doff = 0u;
        rc = mds_inv_loc(cur, dtepp, dtinv, rt.hdr->dtblk_p, &dpi, &doff);
        if (rc != INV_OK)
            return rc;
        uint32_t dpid = rt.dtblk_pids[dpi];
        void* dbase = NULL;
        rc = inv_part_acquire_rw(st, dpid, &dbase);
        if (rc != INV_OK)
            return rc;
        mds_inv_dtblk_t copy = mds_inv_dtblks_ptr(dbase)[doff];
        if (copy.count > MDS_INV_DTBLK_CAP) {
            inv_part_release_rw(st, dpid, 0);
            return INV_ERR_CORRUPT;
        }
        mds_inv_smeta_t* sm = mds_inv_sm(st);
        mds_inv_dtblks_ptr(dbase)[doff].next_blk = sm->dtblk_free;
        mds_inv_dtblks_ptr(dbase)[doff].count = 0u;
        sm->dtblk_free = cur;
        inv_part_release_rw(st, dpid, 1);

        for (uint32_t i = 0u; i < copy.count; i++) {
            rc = mds_inv_unlink_posting(st, &rt, copy.tids[i], copy.pblks[i], did, pepp, pinv, trepp, tinv);
            if (rc != INV_OK)
                return rc;
        }
        cur = copy.next_blk;
    }
    return INV_OK;
}

int mds_inv_remove(inv_store_t* st, uint32_t doc_id, int* out_removed)
{
    if (!st || !out_removed)
        return INV_ERR_INVALID;
    if (inv_store_is_readonly(st))
        return INV_ERR_RDONLY;
    *out_removed = 0;

    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;
    uint32_t did = INV_INVALID_ID;
    uint32_t hslot = INV_INVALID_ID;
    int found = 0;
    rc = mds_inv_doc_hash_find(st, &rt, doc_id, &did, &hslot, &found);
    if (rc != INV_OK || !found)
        return rc;

    mds_inv_smeta_t* sm = mds_inv_sm(st);
    uint32_t drepp = sm->doc_rec_epp;
    uint64_t dinv = inv_fastdiv32_inv(drepp);
    mds_inv_doc_t doc;
    rc = mds_inv_read_doc_rec(st, &rt, did, drepp, dinv, &doc);
    if (rc != INV_OK)
        return rc;

    rc = mds_inv_unlink_dtblks(st, did, doc.first_dtblk);
    if (rc != INV_OK)
        return rc;

    rc = mds_inv_doc_hash_write_slot(st, &rt, hslot, MDS_INV_CTRL_TOMB, INV_INVALID_ID, NULL);
    if (rc != INV_OK)
        return rc;

    sm = mds_inv_sm(st);
    mds_inv_doc_t dead;
    dead.doc_id = 0u;
    dead.doc_len = 0u;
    dead.first_dtblk = sm->doc_free;
    dead.state = 0u;
    rc = mds_inv_write_doc_rec(st, &rt, did, drepp, dinv, &dead);
    if (rc != INV_OK)
        return rc;

    sm->doc_free = did;
    if (sm->doc_count > 0u)
        sm->doc_count--;
    sm->doc_htombs++;
    if (sm->total_tokens >= doc.doc_len)
        sm->total_tokens -= doc.doc_len;
    inv_store_mark_meta_dirty(st);
    *out_removed = 1;
    return INV_OK;
}

// ============================================================================
// Add (Pre-Tokenized, Batched dtblks, Append-at-Tail 256B Posting Chunks)
// ============================================================================

typedef struct {
    const char* ptr;
    uint32_t len;
    uint32_t pad0;
} mds_inv_kept_t;

static int mds_inv_kept_cmp(const void* a, const void* b)
{
    const mds_inv_kept_t* x = (const mds_inv_kept_t*)a;
    const mds_inv_kept_t* y = (const mds_inv_kept_t*)b;
    uint32_t m = x->len < y->len ? x->len : y->len;
    int c = m ? memcmp(x->ptr, y->ptr, m) : 0;
    if (c != 0)
        return c;
    return (x->len > y->len) - (x->len < y->len);
}

static int mds_inv_append_posting(inv_store_t* st, uint32_t tid, mds_inv_term_t* tm,
    uint32_t did, uint32_t tf, uint32_t* out_pblk_id)
{
    mds_inv_smeta_t* sm = mds_inv_sm(st);
    uint32_t pepp = sm->pblk_epp;
    uint64_t pinv = inv_fastdiv32_inv(pepp);
    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;

    if (tm->tail_pblk != INV_INVALID_ID) {
        uint32_t tpi = 0u, toff = 0u;
        rc = mds_inv_loc(tm->tail_pblk, pepp, pinv, rt.hdr->pblk_p, &tpi, &toff);
        if (rc != INV_OK)
            return rc;
        uint32_t tpid = rt.pblk_pids[tpi];
        void* pbase = NULL;
        rc = inv_part_acquire_rw(st, tpid, &pbase);
        if (rc != INV_OK)
            return rc;
        mds_inv_pblk_t* blk = &mds_inv_pblks_ptr(pbase)[toff];
        if (blk->count < MDS_INV_PBLK_CAP) {
            uint32_t idx = blk->count++;
            blk->dids[idx] = did;
            blk->tfs[idx] = tf;
            inv_part_release_rw(st, tpid, 1);
            *out_pblk_id = tm->tail_pblk;
            return INV_OK;
        }
        inv_part_release_rw(st, tpid, 0);
    }

    uint32_t nb = INV_INVALID_ID;
    rc = mds_inv_alloc_pblk(st, &nb);
    if (rc != INV_OK)
        return rc;
    rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        return rc;
    uint32_t npi = 0u, noff = 0u;
    rc = mds_inv_loc(nb, pepp, pinv, rt.hdr->pblk_p, &npi, &noff);
    if (rc != INV_OK)
        return rc;
    uint32_t npid = rt.pblk_pids[npi];
    void* nbase = NULL;
    rc = inv_part_acquire_rw(st, npid, &nbase);
    if (rc != INV_OK)
        return rc;
    mds_inv_pblk_t* nblk = &mds_inv_pblks_ptr(nbase)[noff];
    nblk->next_blk = INV_INVALID_ID;
    nblk->prev_blk = tm->tail_pblk;
    nblk->count = 1u;
    nblk->flags = 0u;
    nblk->term_id = tid;
    nblk->dids[0] = did;
    nblk->tfs[0] = tf;
    mds_inv_grow_used(st, npid, nbase, MDS_INV_HDR_OFF + (noff + 1u) * (uint32_t)sizeof(mds_inv_pblk_t));
    inv_part_release_rw(st, npid, 1);

    if (tm->tail_pblk != INV_INVALID_ID) {
        uint32_t opi = 0u, ooff = 0u;
        rc = mds_inv_loc(tm->tail_pblk, pepp, pinv, rt.hdr->pblk_p, &opi, &ooff);
        if (rc != INV_OK)
            return rc;
        void* obase = NULL;
        rc = inv_part_acquire_rw(st, rt.pblk_pids[opi], &obase);
        if (rc != INV_OK)
            return rc;
        mds_inv_pblks_ptr(obase)[ooff].next_blk = nb;
        inv_part_release_rw(st, rt.pblk_pids[opi], 1);
    } else {
        tm->head_pblk = nb;
    }
    tm->tail_pblk = nb;
    *out_pblk_id = nb;
    return INV_OK;
}

int mds_inv_add(inv_store_t* st, uint32_t doc_id, const char* text, size_t len)
{
    if (!st)
        return INV_ERR_INVALID;
    if (inv_store_is_readonly(st))
        return INV_ERR_RDONLY;

    // 1. Tokenize & filter stop words BEFORE mutating any state (OOM-safe!)
    mds_inv_tokbuf_t tb;
    mds_inv_tokbuf_init(&tb);
    int rc = mds_inv_tokbuf_run(&tb, text, len);
    if (rc != INV_OK) {
        mds_inv_tokbuf_free(&tb);
        return rc;
    }

    mds_inv_kept_t stack_kept[256];
    mds_inv_kept_t* kept = stack_kept;
    int kept_heap = 0;
    size_t kn = 0u;
    if (tb.n > 0u) {
        if (tb.n > 256u) {
            kept = (mds_inv_kept_t*)malloc(tb.n * sizeof(mds_inv_kept_t));
            if (!kept) {
                mds_inv_tokbuf_free(&tb);
                return INV_ERR_OOM;
            }
            kept_heap = 1;
        }
        const mds_inv_smeta_t* smc = mds_inv_sm_const(st);
        const void* sbase = NULL;
        uint32_t spid = smc->stop_pid;
        uint32_t sbytes = smc->stop_bytes;
        if (smc->stop_count > 0u && spid != INV_INVALID_ID) {
            rc = inv_part_acquire_ro(st, spid, &sbase);
            if (rc != INV_OK) {
                if (kept_heap)
                    free(kept);
                mds_inv_tokbuf_free(&tb);
                return rc;
            }
        }
        for (size_t i = 0u; i < tb.n; i++) {
            const char* p = tb.buf + tb.spans[i].off;
            uint32_t tl = tb.spans[i].len;
            if (sbase && mds_inv_is_stop_pinned((const uint8_t*)sbase, sbytes, p, tl))
                continue;
            kept[kn].ptr = p;
            kept[kn].len = tl;
            kept[kn].pad0 = 0u;
            kn++;
        }
        if (sbase)
            inv_part_release_ro(st, spid);
        if (kn > 1u)
            qsort(kept, kn, sizeof(mds_inv_kept_t), mds_inv_kept_cmp);
    }

    // 2. Remove existing doc_id if replacing
    int rem = 0;
    rc = mds_inv_remove(st, doc_id, &rem);
    if (rc != INV_OK)
        goto out_free;

    // 3. Ensure doc SwissTable capacity
    mds_inv_smeta_t* sm = mds_inv_sm(st);
    if ((uint64_t)(sm->doc_count + sm->doc_htombs + 1u) * 10u >= (uint64_t)sm->doc_hcap * 7u) {
        uint32_t ncap = (sm->doc_count * 2u >= sm->doc_hcap) ? (sm->doc_hcap << 1) : sm->doc_hcap;
        rc = mds_inv_rehash_docs(st, ncap);
        if (rc != INV_OK)
            goto out_free;
    }

    // 4. Allocate dense did
    uint32_t did = INV_INVALID_ID;
    rc = mds_inv_alloc_doc_rec(st, &did);
    if (rc != INV_OK)
        goto out_free;

    // 5. Group unique (term, tf), insert postings, and batch (tid, pblk_id) into 128B dtblks
    uint32_t dt_head = INV_INVALID_ID;
    uint32_t dt_tids[MDS_INV_DTBLK_CAP];
    uint32_t dt_pblks[MDS_INV_DTBLK_CAP];
    uint32_t dt_n = 0u;

    size_t i = 0u;
    while (i < kn) {
        const char* term = kept[i].ptr;
        uint32_t tlen = kept[i].len;
        uint32_t tf = 1u;
        while (i + tf < kn && kept[i + tf].len == tlen && memcmp(kept[i + tf].ptr, term, tlen) == 0)
            tf++;
        uint64_t h = inv_hash_bytes(term, tlen);

        sm = mds_inv_sm(st);
        if ((uint64_t)(sm->term_count + 1u) * 10u >= (uint64_t)sm->term_hcap * 7u) {
            rc = mds_inv_rehash_terms(st, sm->term_hcap << 1);
            if (rc != INV_OK)
                goto rollback;
        }

        mds_inv_rt_t rt;
        rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK)
            goto rollback;
        uint32_t tid = INV_INVALID_ID;
        uint32_t thslot = INV_INVALID_ID;
        int tfound = 0;
        rc = mds_inv_term_hash_find(st, &rt, term, tlen, h, &tid, &thslot, &tfound);
        if (rc != INV_OK)
            goto rollback;

        mds_inv_term_t tm;
        if (!tfound) {
            mds_inv_rt_t rt_chk;
            rc = mds_inv_rt_get(st, &rt_chk);
            if (rc == INV_OK)
                rc = mds_inv_rt_ensure(st, 0u, 0u, 0u, 0u, 0u, 0u, 0u, rt_chk.hdr->tsum_len + 1u);
            if (rc != INV_OK)
                goto rollback;
            uint32_t spid = INV_INVALID_ID, soff = 0u;
            rc = mds_inv_append_str(st, term, tlen, &spid, &soff);
            if (rc != INV_OK)
                goto rollback;
            rc = mds_inv_alloc_term_rec(st, &tid);
            if (rc != INV_OK)
                goto rollback;

            memset(&tm, 0, sizeof(tm));
            tm.hash = h;
            tm.str_pid = spid;
            tm.str_off = soff;
            tm.str_len = (uint16_t)tlen;
            tm.df = 0u;
            tm.head_pblk = INV_INVALID_ID;
            tm.tail_pblk = INV_INVALID_ID;
            tm.state = 1u;

            rc = mds_inv_rt_get(st, &rt);
            if (rc == INV_OK) {
                sm = mds_inv_sm(st);
                rc = mds_inv_write_term_rec(st, &rt, tid, sm->term_rec_epp,
                    inv_fastdiv32_inv(sm->term_rec_epp), &tm);
            }
            if (rc == INV_OK)
                rc = mds_inv_term_hash_write_slot(st, &rt, thslot, mds_inv_h2(h), tid);
            if (rc == INV_OK)
                rc = mds_inv_tsum_append(st, mds_inv_pack_pfx8(term, tlen), tid, tlen);
            if (rc != INV_OK) {
                mds_inv_sm(st)->term_rec_count = tid;
                goto rollback;
            }
            mds_inv_sm(st)->term_count++;
        } else {
            sm = mds_inv_sm(st);
            rc = mds_inv_read_term_rec(st, &rt, tid, sm->term_rec_epp,
                inv_fastdiv32_inv(sm->term_rec_epp), &tm);
            if (rc != INV_OK)
                goto rollback;
        }

        uint32_t pblk_id = INV_INVALID_ID;
        rc = mds_inv_append_posting(st, tid, &tm, did, tf, &pblk_id);
        if (rc != INV_OK)
            goto rollback;

        int was_zero_df = (tm.df == 0u);
        tm.df++;
        rc = mds_inv_rt_get(st, &rt);
        if (rc == INV_OK) {
            sm = mds_inv_sm(st);
            rc = mds_inv_write_term_rec(st, &rt, tid, sm->term_rec_epp,
                inv_fastdiv32_inv(sm->term_rec_epp), &tm);
        }
        if (rc != INV_OK) {
            if (mds_inv_rt_get(st, &rt) == INV_OK) {
                sm = mds_inv_sm(st);
                (void)mds_inv_unlink_posting(st, &rt, tid, pblk_id, did, sm->pblk_epp,
                    inv_fastdiv32_inv(sm->pblk_epp), sm->term_rec_epp, inv_fastdiv32_inv(sm->term_rec_epp));
            }
            goto rollback;
        }
        if (was_zero_df)
            mds_inv_sm(st)->live_terms++;

        dt_tids[dt_n] = tid;
        dt_pblks[dt_n] = pblk_id;
        dt_n++;
        if (dt_n == MDS_INV_DTBLK_CAP) {
            uint32_t dt_id = INV_INVALID_ID;
            rc = mds_inv_alloc_dtblk(st, &dt_id);
            if (rc != INV_OK)
                goto rollback;
            rc = mds_inv_rt_get(st, &rt);
            if (rc != INV_OK)
                goto rollback;
            sm = mds_inv_sm(st);
            uint32_t dpi = 0u, doff = 0u;
            rc = mds_inv_loc(dt_id, sm->dtblk_epp, inv_fastdiv32_inv(sm->dtblk_epp), rt.hdr->dtblk_p, &dpi, &doff);
            if (rc != INV_OK)
                goto rollback;
            uint32_t dpid = rt.dtblk_pids[dpi];
            void* dbase = NULL;
            rc = inv_part_acquire_rw(st, dpid, &dbase);
            if (rc != INV_OK)
                goto rollback;
            mds_inv_dtblk_t* dblk = &mds_inv_dtblks_ptr(dbase)[doff];
            dblk->next_blk = dt_head;
            dblk->count = dt_n;
            memcpy(dblk->tids, dt_tids, (size_t)dt_n * sizeof(uint32_t));
            memcpy(dblk->pblks, dt_pblks, (size_t)dt_n * sizeof(uint32_t));
            mds_inv_grow_used(st, dpid, dbase, MDS_INV_HDR_OFF + (doff + 1u) * (uint32_t)sizeof(mds_inv_dtblk_t));
            inv_part_release_rw(st, dpid, 1);
            dt_head = dt_id;
            dt_n = 0u;
        }
        i += tf;
    }

    if (dt_n > 0u) {
        uint32_t dt_id = INV_INVALID_ID;
        rc = mds_inv_alloc_dtblk(st, &dt_id);
        if (rc != INV_OK)
            goto rollback;
        mds_inv_rt_t rt;
        rc = mds_inv_rt_get(st, &rt);
        if (rc != INV_OK)
            goto rollback;
        sm = mds_inv_sm(st);
        uint32_t dpi = 0u, doff = 0u;
        rc = mds_inv_loc(dt_id, sm->dtblk_epp, inv_fastdiv32_inv(sm->dtblk_epp), rt.hdr->dtblk_p, &dpi, &doff);
        if (rc != INV_OK)
            goto rollback;
        uint32_t dpid = rt.dtblk_pids[dpi];
        void* dbase = NULL;
        rc = inv_part_acquire_rw(st, dpid, &dbase);
        if (rc != INV_OK)
            goto rollback;
        mds_inv_dtblk_t* dblk = &mds_inv_dtblks_ptr(dbase)[doff];
        dblk->next_blk = dt_head;
        dblk->count = dt_n;
        memcpy(dblk->tids, dt_tids, (size_t)dt_n * sizeof(uint32_t));
        memcpy(dblk->pblks, dt_pblks, (size_t)dt_n * sizeof(uint32_t));
        mds_inv_grow_used(st, dpid, dbase, MDS_INV_HDR_OFF + (doff + 1u) * (uint32_t)sizeof(mds_inv_dtblk_t));
        inv_part_release_rw(st, dpid, 1);
        dt_head = dt_id;
        dt_n = 0u;
    }

    // 6. Commit doc record & SwissTable slot
    mds_inv_rt_t rt;
    rc = mds_inv_rt_get(st, &rt);
    if (rc != INV_OK)
        goto rollback;
    uint32_t hslot = INV_INVALID_ID;
    int dfound = 0;
    rc = mds_inv_doc_hash_find(st, &rt, doc_id, NULL, &hslot, &dfound);
    if (rc != INV_OK || hslot == INV_INVALID_ID) {
        if (rc == INV_OK)
            rc = INV_ERR_FULL;
        goto rollback;
    }
    mds_inv_doc_t doc = { doc_id, (uint32_t)kn, dt_head, 1u };
    sm = mds_inv_sm(st);
    rc = mds_inv_write_doc_rec(st, &rt, did, sm->doc_rec_epp, inv_fastdiv32_inv(sm->doc_rec_epp), &doc);
    if (rc != INV_OK)
        goto rollback;
    uint8_t prev_ctrl = MDS_INV_CTRL_EMPTY;
    rc = mds_inv_doc_hash_write_slot(st, &rt, hslot, mds_inv_h2(inv_mix64(doc_id)), did, &prev_ctrl);
    if (rc != INV_OK)
        goto rollback;

    sm = mds_inv_sm(st);
    if (prev_ctrl == MDS_INV_CTRL_TOMB && sm->doc_htombs > 0u)
        sm->doc_htombs--;
    sm->doc_count++;
    sm->total_tokens += kn;
    inv_store_mark_meta_dirty(st);
    goto out_free;

rollback: {
    mds_inv_rt_t rrt;
    if (mds_inv_rt_get(st, &rrt) == INV_OK) {
        mds_inv_smeta_t* rsm = mds_inv_sm(st);
        uint32_t pepp = rsm->pblk_epp;
        uint64_t pinv = inv_fastdiv32_inv(pepp);
        uint32_t trepp = rsm->term_rec_epp;
        uint64_t tinv = inv_fastdiv32_inv(trepp);
        for (uint32_t k = 0u; k < dt_n; k++)
            (void)mds_inv_unlink_posting(st, &rrt, dt_tids[k], dt_pblks[k], did, pepp, pinv, trepp, tinv);
        if (dt_head != INV_INVALID_ID)
            (void)mds_inv_unlink_dtblks(st, did, dt_head);
        mds_inv_doc_t dead = { 0u, 0u, rsm->doc_free, 0u };
        if (mds_inv_write_doc_rec(st, &rrt, did, rsm->doc_rec_epp, inv_fastdiv32_inv(rsm->doc_rec_epp), &dead)
            == INV_OK)
            rsm->doc_free = did;
        inv_store_mark_meta_dirty(st);
    }
}

out_free:
    if (kept_heap)
        free(kept);
    mds_inv_tokbuf_free(&tb);
    return rc;
}

// ============================================================================
// Point Queries: has / docFreq
// ============================================================================

int mds_inv_has(inv_store_t* st, uint32_t doc_id, int* out_has, uint32_t* out_len)
{
    if (!st || !out_has)
        return INV_ERR_INVALID;
    *out_has = 0;
    if (out_len)
        *out_len = 0u;
    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get_const(st, &rt);
    if (rc != INV_OK)
        return rc;
    uint32_t did = INV_INVALID_ID;
    int found = 0;
    rc = mds_inv_doc_hash_find(st, &rt, doc_id, &did, NULL, &found);
    if (rc != INV_OK || !found)
        return rc;
    const mds_inv_smeta_t* sm = mds_inv_sm_const(st);
    mds_inv_doc_t doc;
    rc = mds_inv_read_doc_rec(st, &rt, did, sm->doc_rec_epp, inv_fastdiv32_inv(sm->doc_rec_epp), &doc);
    if (rc != INV_OK)
        return rc;
    *out_has = 1;
    if (out_len)
        *out_len = doc.doc_len;
    return INV_OK;
}

int mds_inv_doc_freq(inv_store_t* st, const char* term, size_t len, uint32_t* out_df)
{
    if (!st || !out_df)
        return INV_ERR_INVALID;
    *out_df = 0u;
    mds_inv_tokbuf_t tb;
    mds_inv_tokbuf_init(&tb);
    int rc = mds_inv_tokbuf_run(&tb, term, len);
    if (rc == INV_OK && tb.n == 1u) {
        mds_inv_rt_t rt;
        rc = mds_inv_rt_get_const(st, &rt);
        if (rc == INV_OK) {
            const char* ts = tb.buf + tb.spans[0].off;
            uint32_t tl = tb.spans[0].len;
            uint64_t h = inv_hash_bytes(ts, tl);
            uint32_t tid = INV_INVALID_ID;
            int found = 0;
            rc = mds_inv_term_hash_find(st, &rt, ts, tl, h, &tid, NULL, &found);
            if (rc == INV_OK && found) {
                const mds_inv_smeta_t* sm = mds_inv_sm_const(st);
                mds_inv_term_t tm;
                rc = mds_inv_read_term_rec(st, &rt, tid, sm->term_rec_epp, inv_fastdiv32_inv(sm->term_rec_epp), &tm);
                if (rc == INV_OK)
                    *out_df = tm.df;
            }
        }
    }
    mds_inv_tokbuf_free(&tb);
    return rc;
}

// ============================================================================
// BM25 Search (Chunked Postings, Direct O(1) doc_rec, Rarest-First AND)
// ============================================================================

typedef struct {
    double score;
    uint32_t did;
    uint32_t doc_id;
    uint32_t matched_cnt;
    uint32_t last_qidx;
} mds_inv_acc_t;

_Static_assert(sizeof(mds_inv_acc_t) == 24u, "mds_inv_acc_t must be 24 bytes");

static int mds_inv_hit_cmp(const void* a, const void* b)
{
    const mds_inv_hit_t* x = (const mds_inv_hit_t*)a;
    const mds_inv_hit_t* y = (const mds_inv_hit_t*)b;
    int xn = isnan(x->score);
    int yn = isnan(y->score);
    if (xn != yn)
        return xn ? 1 : -1;
    if (!xn && x->score != y->score)
        return x->score > y->score ? -1 : 1;
    return (x->doc_id > y->doc_id) - (x->doc_id < y->doc_id);
}

static inline int mds_inv_hit_better(const mds_inv_hit_t* a, const mds_inv_hit_t* b)
{
    int an = isnan(a->score);
    int bn = isnan(b->score);
    if (an != bn)
        return !an;
    if (!an && a->score != b->score)
        return a->score > b->score;
    return a->doc_id < b->doc_id;
}

static int mds_inv_acc_reserve(mds_inv_acc_t** tab, size_t* cap, uint32_t df)
{
    if (*cap > 0u || df == 0u)
        return INV_OK;
    size_t want = (size_t)df * 2u;
    size_t nc = 64u;
    while (nc < want && nc < (1u << 24))
        nc <<= 1;
    mds_inv_acc_t* nt = (mds_inv_acc_t*)calloc(nc, sizeof(mds_inv_acc_t));
    if (!nt)
        return INV_ERR_OOM;
    *tab = nt;
    *cap = nc;
    return INV_OK;
}

static int mds_inv_acc_add(mds_inv_acc_t** tab, size_t* cap, size_t* cnt,
    uint32_t did, uint32_t doc_id, double delta, uint32_t qidx)
{
    if (__builtin_expect(*cnt * 10u >= *cap * 7u, 0)) {
        if (*cap > SIZE_MAX / (2u * sizeof(mds_inv_acc_t)))
            return INV_ERR_OOM;
        size_t nc = *cap ? (*cap << 1) : 64u;
        mds_inv_acc_t* nt = (mds_inv_acc_t*)calloc(nc, sizeof(mds_inv_acc_t));
        if (!nt)
            return INV_ERR_OOM;
        size_t mask = nc - 1u;
        for (size_t i = 0u; i < *cap; i++) {
            if ((*tab)[i].matched_cnt == 0u)
                continue;
            size_t j = (size_t)((*tab)[i].did * 2654435761u) & mask;
            while (nt[j].matched_cnt != 0u)
                j = (j + 1u) & mask;
            nt[j] = (*tab)[i];
        }
        free(*tab);
        *tab = nt;
        *cap = nc;
    }
    size_t mask = *cap - 1u;
    size_t j = (size_t)(did * 2654435761u) & mask;
    mds_inv_acc_t* t = *tab;
    for (;;) {
        if (t[j].matched_cnt == 0u) {
            t[j].did = did;
            t[j].doc_id = doc_id;
            t[j].score = delta;
            t[j].matched_cnt = 1u;
            t[j].last_qidx = qidx;
            (*cnt)++;
            return INV_OK;
        }
        if (t[j].did == did) {
            t[j].score += delta;
            if (t[j].last_qidx != qidx) {
                t[j].matched_cnt++;
                t[j].last_qidx = qidx;
            }
            return INV_OK;
        }
        j = (j + 1u) & mask;
    }
}

static inline void mds_inv_acc_update_existing(mds_inv_acc_t* t, size_t mask,
    uint32_t did, double delta, uint32_t qidx, uint32_t req_prev)
{
    size_t j = (size_t)(did * 2654435761u) & mask;
    for (;;) {
        if (t[j].matched_cnt == 0u)
            return;
        if (t[j].did == did) {
            if (t[j].matched_cnt >= req_prev) {
                t[j].score += delta;
                if (t[j].last_qidx != qidx) {
                    t[j].matched_cnt++;
                    t[j].last_qidx = qidx;
                }
            }
            return;
        }
        j = (j + 1u) & mask;
    }
}

static inline int mds_inv_acc_contains_req(const mds_inv_acc_t* t, size_t mask, uint32_t did, uint32_t req_prev)
{
    size_t j = (size_t)(did * 2654435761u) & mask;
    for (;;) {
        if (t[j].matched_cnt == 0u)
            return 0;
        if (t[j].did == did)
            return t[j].matched_cnt >= req_prev;
        j = (j + 1u) & mask;
    }
}

static int mds_inv_score_term(inv_store_t* st, const mds_inv_rt_t* rt, const mds_inv_term_t* tm,
    double N, double avgdl, double k1, double b, uint32_t qidx, int update_only, uint32_t req_prev,
    inv_part_rc_t* prc, inv_part_rc_t* drc, const void* const* doc_bases, uint32_t pinned_dp,
    uint64_t pinv, uint64_t dinv, mds_inv_acc_t** tab, size_t* cap, size_t* cnt)
{
    if (tm->df == 0u)
        return INV_OK;
    if (update_only && (*cap == 0u || *cnt == 0u))
        return INV_OK;
    const mds_inv_smeta_t* sm = mds_inv_sm_const(st);
    uint32_t pepp = sm->pblk_epp;
    uint32_t drepp = sm->doc_rec_epp;
    uint32_t pcnt = sm->pblk_count;
    uint32_t rcnt = sm->doc_rec_count;

    if (!update_only) {
        int rrc = mds_inv_acc_reserve(tab, cap, tm->df);
        if (rrc != INV_OK)
            return rrc;
    }

    double idf_k1p1 = log(1.0 + (N - (double)tm->df + 0.5) / ((double)tm->df + 0.5)) * (k1 + 1.0);
    double k1_base = k1 * (1.0 - b);
    double k1_slope = (k1 * b) / avgdl;
    int single_dp = (rt->hdr->doc_rp == 1u && pinned_dp >= 1u);
    const mds_inv_doc_t* d0 = single_dp ? mds_inv_docs_const(doc_bases[0]) : NULL;
    size_t umask = *cap ? (*cap - 1u) : 0u;
    mds_inv_acc_t* utab = *tab;

    uint32_t bid = tm->head_pblk;
    uint32_t steps = 0u;
    while (bid != INV_INVALID_ID) {
        if (++steps > pcnt)
            return INV_ERR_CORRUPT;
        uint32_t ppi = 0u, poff = 0u;
        int rc = mds_inv_loc(bid, pepp, pinv, rt->hdr->pblk_p, &ppi, &poff);
        if (rc == INV_OK)
            rc = inv_part_rc_pin(prc, rt->pblk_pids[ppi]);
        if (rc != INV_OK)
            return rc;
        const mds_inv_pblk_t* blk = &mds_inv_pblks_const(prc->base)[poff];
        if (blk->count > MDS_INV_PBLK_CAP)
            return INV_ERR_CORRUPT;
        uint32_t bn = blk->count;
        const uint32_t* dids = blk->dids;
        const uint32_t* tfs = blk->tfs;
        uint32_t next_b = blk->next_blk;

        if (update_only) {
            for (uint32_t k = 0u; k < bn; k++) {
                uint32_t did = dids[k];
                if (!mds_inv_acc_contains_req(utab, umask, did, req_prev))
                    continue;
                if (__builtin_expect(did >= rcnt, 0))
                    return INV_ERR_CORRUPT;
                const mds_inv_doc_t* d;
                if (__builtin_expect(single_dp, 1)) {
                    d = &d0[did];
                } else {
                    uint32_t dpi = 0u, doff = 0u;
                    rc = mds_inv_loc(did, drepp, dinv, rt->hdr->doc_rp, &dpi, &doff);
                    if (rc != INV_OK)
                        return rc;
                    if (__builtin_expect(dpi < pinned_dp, 1)) {
                        d = &mds_inv_docs_const(doc_bases[dpi])[doff];
                    } else {
                        rc = inv_part_rc_pin(drc, rt->doc_rpids[dpi]);
                        if (rc != INV_OK)
                            return rc;
                        d = &mds_inv_docs_const(drc->base)[doff];
                    }
                }
                double tf = (double)tfs[k];
                double denom = tf + k1_base + k1_slope * (double)d->doc_len;
                double sc = (idf_k1p1 * tf) / (denom > 0.0 ? denom : 1.0);
                mds_inv_acc_update_existing(utab, umask, did, sc, qidx, req_prev);
            }
        } else {
            for (uint32_t k = 0u; k < bn; k++) {
                uint32_t did = dids[k];
                if (__builtin_expect(did >= rcnt, 0))
                    return INV_ERR_CORRUPT;
                const mds_inv_doc_t* d;
                if (__builtin_expect(single_dp, 1)) {
                    d = &d0[did];
                } else {
                    uint32_t dpi = 0u, doff = 0u;
                    rc = mds_inv_loc(did, drepp, dinv, rt->hdr->doc_rp, &dpi, &doff);
                    if (rc != INV_OK)
                        return rc;
                    if (__builtin_expect(dpi < pinned_dp, 1)) {
                        d = &mds_inv_docs_const(doc_bases[dpi])[doff];
                    } else {
                        rc = inv_part_rc_pin(drc, rt->doc_rpids[dpi]);
                        if (rc != INV_OK)
                            return rc;
                        d = &mds_inv_docs_const(drc->base)[doff];
                    }
                }
                double tf = (double)tfs[k];
                double denom = tf + k1_base + k1_slope * (double)d->doc_len;
                double sc = (idf_k1p1 * tf) / (denom > 0.0 ? denom : 1.0);
                rc = mds_inv_acc_add(tab, cap, cnt, did, d->doc_id, sc, qidx);
                if (rc != INV_OK)
                    return rc;
            }
        }
        bid = next_b;
    }
    return INV_OK;
}

typedef struct {
    mds_inv_term_t tm;
    uint32_t orig_qi;
    uint32_t pad0;
} mds_inv_qterm_t;

static int mds_inv_qterm_df_cmp(const void* a, const void* b)
{
    const mds_inv_qterm_t* x = (const mds_inv_qterm_t*)a;
    const mds_inv_qterm_t* y = (const mds_inv_qterm_t*)b;
    if (x->tm.df != y->tm.df)
        return x->tm.df < y->tm.df ? -1 : 1;
    return (x->orig_qi > y->orig_qi) - (x->orig_qi < y->orig_qi);
}

static size_t mds_inv_tsum_lower_bound(const mds_inv_tsum_t* arr, size_t n, uint64_t lo_key)
{
    size_t lo = 0u, hi = n;
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        if (arr[mid].pfx8_be < lo_key)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static int mds_inv_check_tsum_match(inv_store_t* st, const mds_inv_rt_t* rt, const mds_inv_tsum_t* ts,
    const char* lpfx, size_t ll, uint32_t trepp, uint64_t tinv, uint32_t psize,
    inv_part_rc_t* trc, inv_part_rc_t* src, mds_inv_term_t* out_tm, int* out_ok)
{
    (void)st;
    *out_ok = 0;
    if (ts->str_len < ll)
        return INV_OK;
    uint32_t tpi = 0u, toff = 0u;
    int rc = mds_inv_loc(ts->tid, trepp, tinv, rt->hdr->term_rp, &tpi, &toff);
    if (rc == INV_OK)
        rc = inv_part_rc_pin(trc, rt->term_rpids[tpi]);
    if (rc != INV_OK)
        return rc;
    mds_inv_term_t tm = mds_inv_terms_const(trc->base)[toff];
    if (tm.state != 1u || tm.df == 0u || tm.str_len < ll)
        return INV_OK;
    if (ll > 8u) {
        if (tm.str_off < MDS_INV_HDR_OFF || (uint64_t)tm.str_off + (uint64_t)tm.str_len > psize)
            return INV_ERR_CORRUPT;
        rc = inv_part_rc_pin(src, tm.str_pid);
        if (rc != INV_OK)
            return rc;
        if (memcmp(((const uint8_t*)src->base) + tm.str_off + 8u, lpfx + 8u, ll - 8u) != 0)
            return INV_OK;
    }
    *out_tm = tm;
    *out_ok = 1;
    return INV_OK;
}

int mds_inv_search(inv_store_t* st, const char* query, size_t qlen, int mode_and, int prefix, size_t limit,
    mds_inv_hit_t** out_hits, size_t* out_n)
{
    if (!st || !out_hits || !out_n)
        return INV_ERR_INVALID;
    *out_hits = NULL;
    *out_n = 0u;
    const mds_inv_smeta_t* sm = mds_inv_sm_const(st);
    if (sm->doc_count == 0u || limit == 0u)
        return INV_OK;

    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get_const(st, &rt);
    if (rc != INV_OK)
        return rc;

    mds_inv_tokbuf_t tb;
    mds_inv_tokbuf_init(&tb);
    rc = mds_inv_tokbuf_run(&tb, query, qlen);
    if (rc != INV_OK) {
        mds_inv_tokbuf_free(&tb);
        return rc;
    }

    // Split trailing prefix token BEFORE filtering/deduping exact tokens
    const void* stop_base = NULL;
    uint32_t spid = sm->stop_pid;
    uint32_t sbytes = sm->stop_bytes;
    if (sm->stop_count > 0u && spid != INV_INVALID_ID) {
        rc = inv_part_acquire_ro(st, spid, &stop_base);
        if (rc != INV_OK) {
            mds_inv_tokbuf_free(&tb);
            return rc;
        }
    }

    int has_prefix = 0;
    const char* pfx_ptr = NULL;
    uint32_t pfx_len = 0u;
    size_t exact_raw_end = tb.n;
    if (prefix && tb.n > 0u) {
        exact_raw_end = tb.n - 1u;
        const char* lp = tb.buf + tb.spans[tb.n - 1u].off;
        uint32_t ll = tb.spans[tb.n - 1u].len;
        if (!(stop_base && mds_inv_is_stop_pinned((const uint8_t*)stop_base, sbytes, lp, ll))) {
            has_prefix = 1;
            pfx_ptr = lp;
            pfx_len = ll;
        }
    }

    mds_inv_kept_t stack_q[64];
    mds_inv_kept_t* qtoks = stack_q;
    int q_heap = 0;
    size_t n_exact = 0u;
    if (exact_raw_end > 64u) {
        qtoks = (mds_inv_kept_t*)malloc(exact_raw_end * sizeof(mds_inv_kept_t));
        if (!qtoks) {
            if (stop_base)
                inv_part_release_ro(st, spid);
            mds_inv_tokbuf_free(&tb);
            return INV_ERR_OOM;
        }
        q_heap = 1;
    }
    for (size_t i = 0u; i < exact_raw_end; i++) {
        const char* p = tb.buf + tb.spans[i].off;
        uint32_t tl = tb.spans[i].len;
        if (stop_base && mds_inv_is_stop_pinned((const uint8_t*)stop_base, sbytes, p, tl))
            continue;
        int dup = 0;
        for (size_t j = 0u; j < n_exact; j++) {
            if (qtoks[j].len == tl && memcmp(qtoks[j].ptr, p, tl) == 0) {
                dup = 1;
                break;
            }
        }
        if (!dup) {
            qtoks[n_exact].ptr = p;
            qtoks[n_exact].len = tl;
            qtoks[n_exact].pad0 = 0u;
            n_exact++;
        }
    }
    if (stop_base)
        inv_part_release_ro(st, spid);
    size_t qn = n_exact + (has_prefix ? 1u : 0u);
    if (qn == 0u) {
        if (q_heap)
            free(qtoks);
        mds_inv_tokbuf_free(&tb);
        return INV_OK;
    }

    uint32_t trepp = sm->term_rec_epp;
    uint64_t tinv = inv_fastdiv32_inv(trepp);
    uint64_t pinv = inv_fastdiv32_inv(sm->pblk_epp);
    uint64_t dinv = inv_fastdiv32_inv(sm->doc_rec_epp);
    uint32_t psize = inv_store_part_size(st);

    // Resolve exact query terms first
    mds_inv_qterm_t stack_qt[64];
    mds_inv_qterm_t* qterms = stack_qt;
    int qt_heap = 0;
    if (n_exact > 64u) {
        qterms = (mds_inv_qterm_t*)malloc(n_exact * sizeof(mds_inv_qterm_t));
        if (!qterms) {
            if (q_heap)
                free(qtoks);
            mds_inv_tokbuf_free(&tb);
            return INV_ERR_OOM;
        }
        qt_heap = 1;
    }
    size_t found_exact = 0u;
    int and_impossible = 0;
    for (size_t qi = 0u; qi < n_exact && rc == INV_OK; qi++) {
        uint64_t h = inv_hash_bytes(qtoks[qi].ptr, qtoks[qi].len);
        uint32_t tid = INV_INVALID_ID;
        int found = 0;
        rc = mds_inv_term_hash_find(st, &rt, qtoks[qi].ptr, qtoks[qi].len, h, &tid, NULL, &found);
        if (rc != INV_OK)
            break;
        if (!found) {
            if (mode_and) {
                and_impossible = 1;
                break;
            }
            continue;
        }
        mds_inv_term_t tm;
        rc = mds_inv_read_term_rec(st, &rt, tid, trepp, tinv, &tm);
        if (rc != INV_OK)
            break;
        if (tm.df == 0u) {
            if (mode_and) {
                and_impossible = 1;
                break;
            }
            continue;
        }
        qterms[found_exact].tm = tm;
        qterms[found_exact].orig_qi = (uint32_t)qi;
        qterms[found_exact].pad0 = 0u;
        found_exact++;
    }
    if (rc != INV_OK || and_impossible || (!has_prefix && found_exact == 0u)) {
        if (qt_heap)
            free(qterms);
        if (q_heap)
            free(qtoks);
        mds_inv_tokbuf_free(&tb);
        return rc;
    }

    // In AND mode, sort exact terms by df ascending so we intersect rarest-first!
    if (mode_and && found_exact > 1u)
        qsort(qterms, found_exact, sizeof(mds_inv_qterm_t), mds_inv_qterm_df_cmp);

    double N = (double)sm->doc_count;
    double avgdl = sm->total_tokens > 0u ? ((double)sm->total_tokens / N) : 1.0;
    mds_inv_acc_t* tab = NULL;
    size_t tcap = 0u, tcnt = 0u;
    inv_part_rc_t prc, drc, trc, src;
    inv_part_rc_init(&prc, st);
    inv_part_rc_init(&drc, st);
    inv_part_rc_init(&trc, st);
    inv_part_rc_init(&src, st);

    // Pin up to 32 dense doc_rec partitions once (zero lock traffic during scoring!)
    const void* doc_bases[32];
    uint32_t pinned_dp = 0u;
    uint32_t want_dp = rt.hdr->doc_rp < 32u ? rt.hdr->doc_rp : 32u;
    for (uint32_t i = 0u; i < want_dp; i++) {
        rc = inv_part_acquire_ro(st, rt.doc_rpids[i], &doc_bases[i]);
        if (rc != INV_OK)
            break;
        pinned_dp++;
    }

    for (size_t i = 0u; i < found_exact && rc == INV_OK; i++) {
        int upd_only = (mode_and && i > 0u);
        rc = mds_inv_score_term(st, &rt, &qterms[i].tm, N, avgdl, sm->k1, sm->b, (uint32_t)i,
            upd_only, (uint32_t)i, &prc, &drc, doc_bases, pinned_dp, pinv, dinv, &tab, &tcap, &tcnt);
    }

    // Prefix disjunction on last query token using meta-resident idx.mds tsum[]
    if (rc == INV_OK && has_prefix) {
        const char* pfx = pfx_ptr;
        uint32_t plen = pfx_len;
        uint64_t lo_key = mds_inv_pack_pfx8(pfx, plen);
        uint64_t hi_key = lo_key | mds_inv_pfx_hi_mask(plen);
        int upd_only = (mode_and && found_exact > 0u);
        uint32_t pqidx = (uint32_t)found_exact;

        // 1. Binary search sorted tsum[0..tsum_sorted_len-1]
        size_t slen = rt.hdr->tsum_sorted_len;
        size_t idx = mds_inv_tsum_lower_bound(rt.tsum, slen, lo_key);
        while (idx < slen && rt.tsum[idx].pfx8_be <= hi_key && rc == INV_OK) {
            mds_inv_term_t tm;
            int ok = 0;
            rc = mds_inv_check_tsum_match(st, &rt, &rt.tsum[idx], pfx, plen, trepp, tinv, psize,
                &trc, &src, &tm, &ok);
            if (rc == INV_OK && ok) {
                rc = mds_inv_score_term(st, &rt, &tm, N, avgdl, sm->k1, sm->b, pqidx,
                    upd_only, pqidx, &prc, &drc, doc_bases, pinned_dp, pinv, dinv, &tab, &tcap, &tcnt);
            }
            idx++;
        }
        // 2. Scan tiny unsorted tail tsum[tsum_sorted_len..tsum_len-1]
        for (size_t j = slen; j < rt.hdr->tsum_len && rc == INV_OK; j++) {
            uint64_t k = rt.tsum[j].pfx8_be;
            if (k < lo_key || k > hi_key)
                continue;
            mds_inv_term_t tm;
            int ok = 0;
            rc = mds_inv_check_tsum_match(st, &rt, &rt.tsum[j], pfx, plen, trepp, tinv, psize,
                &trc, &src, &tm, &ok);
            if (rc == INV_OK && ok) {
                rc = mds_inv_score_term(st, &rt, &tm, N, avgdl, sm->k1, sm->b, pqidx,
                    upd_only, pqidx, &prc, &drc, doc_bases, pinned_dp, pinv, dinv, &tab, &tcap, &tcnt);
            }
        }
    }

    for (uint32_t i = 0u; i < pinned_dp; i++)
        inv_part_release_ro(st, rt.doc_rpids[i]);
    inv_part_rc_done(&src);
    inv_part_rc_done(&trc);
    inv_part_rc_done(&drc);
    inv_part_rc_done(&prc);
    if (qt_heap)
        free(qterms);
    if (q_heap)
        free(qtoks);
    mds_inv_tokbuf_free(&tb);

    if (rc != INV_OK) {
        free(tab);
        return rc;
    }

    size_t out_cap = (limit < tcnt) ? limit : (tcnt ? tcnt : 1u);
    mds_inv_hit_t* hits = (mds_inv_hit_t*)malloc(out_cap * sizeof(mds_inv_hit_t));
    if (!hits) {
        free(tab);
        return INV_ERR_OOM;
    }
    size_t hn = 0u;
    if (limit < tcnt) {
        for (size_t i = 0u; i < tcap; i++) {
            if (tab[i].matched_cnt == 0u)
                continue;
            if (mode_and && (size_t)tab[i].matched_cnt < qn)
                continue;
            mds_inv_hit_t x = { tab[i].score, tab[i].doc_id, 0u };
            if (hn < limit) {
                size_t pos = hn++;
                while (pos > 0u) {
                    size_t par = (pos - 1u) >> 1;
                    if (!mds_inv_hit_better(&hits[par], &x))
                        break;
                    hits[pos] = hits[par];
                    pos = par;
                }
                hits[pos] = x;
            } else if (mds_inv_hit_better(&x, &hits[0])) {
                size_t pos = 0u;
                for (;;) {
                    size_t l = (pos << 1) + 1u;
                    if (l >= hn)
                        break;
                    size_t r = l + 1u;
                    size_t worst = (r < hn && mds_inv_hit_better(&hits[l], &hits[r])) ? r : l;
                    if (!mds_inv_hit_better(&x, &hits[worst]))
                        break;
                    hits[pos] = hits[worst];
                    pos = worst;
                }
                hits[pos] = x;
            }
        }
    } else {
        for (size_t i = 0u; i < tcap; i++) {
            if (tab[i].matched_cnt == 0u)
                continue;
            if (mode_and && (size_t)tab[i].matched_cnt < qn)
                continue;
            hits[hn].score = tab[i].score;
            hits[hn].doc_id = tab[i].doc_id;
            hits[hn].pad0 = 0u;
            hn++;
        }
    }
    free(tab);
    if (hn > 1u)
        qsort(hits, hn, sizeof(mds_inv_hit_t), mds_inv_hit_cmp);
    *out_hits = hits;
    *out_n = hn;
    return INV_OK;
}

// ============================================================================
// Suggest (O(log T) Meta-Resident Prefix Search via idx.mds tsum[])
// ============================================================================

static int mds_inv_sug_cmp(const void* a, const void* b)
{
    const mds_inv_sug_t* x = (const mds_inv_sug_t*)a;
    const mds_inv_sug_t* y = (const mds_inv_sug_t*)b;
    if (x->df != y->df)
        return x->df > y->df ? -1 : 1;
    return strcmp(x->term, y->term);
}

static int mds_inv_sug_collect(inv_store_t* st, const mds_inv_rt_t* rt, const mds_inv_tsum_t* ts,
    const char* lpfx, size_t ll, uint32_t trepp, uint64_t tinv, uint32_t psize,
    inv_part_rc_t* trc, inv_part_rc_t* src, mds_inv_sug_t** sugs, size_t* n, size_t* cap)
{
    mds_inv_term_t tm;
    int ok = 0;
    int rc = mds_inv_check_tsum_match(st, rt, ts, lpfx, ll, trepp, tinv, psize, trc, src, &tm, &ok);
    if (rc != INV_OK || !ok)
        return rc;
    if (tm.str_off < MDS_INV_HDR_OFF || (uint64_t)tm.str_off + (uint64_t)tm.str_len > psize)
        return INV_ERR_CORRUPT;
    rc = inv_part_rc_pin(src, tm.str_pid);
    if (rc != INV_OK)
        return rc;
    char* copy = (char*)malloc((size_t)tm.str_len + 1u);
    if (!copy)
        return INV_ERR_OOM;
    if (tm.str_len > 0u)
        memcpy(copy, ((const uint8_t*)src->base) + tm.str_off, tm.str_len);
    copy[tm.str_len] = '\0';
    if (*n == *cap) {
        size_t nc = *cap ? (*cap << 1) : 32u;
        mds_inv_sug_t* ns = (mds_inv_sug_t*)realloc(*sugs, nc * sizeof(mds_inv_sug_t));
        if (!ns) {
            free(copy);
            return INV_ERR_OOM;
        }
        *sugs = ns;
        *cap = nc;
    }
    (*sugs)[*n].term = copy;
    (*sugs)[*n].len = tm.str_len;
    (*sugs)[*n].df = tm.df;
    (*n)++;
    return INV_OK;
}

int mds_inv_suggest(inv_store_t* st, const char* pfx, size_t plen, size_t limit,
    mds_inv_sug_t** out_sugs, size_t* out_n)
{
    if (!st || !out_sugs || !out_n || (!pfx && plen > 0u))
        return INV_ERR_INVALID;
    *out_sugs = NULL;
    *out_n = 0u;
    if (limit == 0u || plen > MDS_INV_MAX_TOK)
        return INV_OK;

    mds_inv_rt_t rt;
    int rc = mds_inv_rt_get_const(st, &rt);
    if (rc != INV_OK)
        return rc;
    if (rt.hdr->tsum_len == 0u)
        return INV_OK;

    char lpfx[MDS_INV_MAX_TOK + 1u];
    size_t ll = plen;
    for (size_t i = 0u; i < ll; i++)
        lpfx[i] = mds_inv_lower((uint8_t)pfx[i]);

    const mds_inv_smeta_t* sm = mds_inv_sm_const(st);
    uint32_t trepp = sm->term_rec_epp;
    uint64_t tinv = inv_fastdiv32_inv(trepp);
    uint32_t psize = inv_store_part_size(st);
    uint64_t lo_key = mds_inv_pack_pfx8(lpfx, ll);
    uint64_t hi_key = lo_key | mds_inv_pfx_hi_mask(ll);

    inv_part_rc_t trc, src;
    inv_part_rc_init(&trc, st);
    inv_part_rc_init(&src, st);
    mds_inv_sug_t* sugs = NULL;
    size_t n = 0u, cap = 0u;

    size_t slen = rt.hdr->tsum_sorted_len;
    size_t idx = mds_inv_tsum_lower_bound(rt.tsum, slen, lo_key);
    while (idx < slen && rt.tsum[idx].pfx8_be <= hi_key && rc == INV_OK) {
        rc = mds_inv_sug_collect(st, &rt, &rt.tsum[idx], lpfx, ll, trepp, tinv, psize,
            &trc, &src, &sugs, &n, &cap);
        idx++;
    }
    for (size_t j = slen; j < rt.hdr->tsum_len && rc == INV_OK; j++) {
        uint64_t k = rt.tsum[j].pfx8_be;
        if (k < lo_key || k > hi_key)
            continue;
        rc = mds_inv_sug_collect(st, &rt, &rt.tsum[j], lpfx, ll, trepp, tinv, psize,
            &trc, &src, &sugs, &n, &cap);
    }

    inv_part_rc_done(&src);
    inv_part_rc_done(&trc);
    if (rc != INV_OK) {
        mds_inv_sugs_free(sugs, n);
        return rc;
    }
    if (n > 1u)
        qsort(sugs, n, sizeof(mds_inv_sug_t), mds_inv_sug_cmp);
    if (n > limit) {
        for (size_t i = limit; i < n; i++)
            free(sugs[i].term);
        n = limit;
    }
    *out_sugs = sugs;
    *out_n = n;
    return INV_OK;
}

void mds_inv_sugs_free(mds_inv_sug_t* sugs, size_t n)
{
    if (!sugs)
        return;
    for (size_t i = 0u; i < n; i++)
        free(sugs[i].term);
    free(sugs);
}

// ============================================================================
// Compact: Reclaim Dead Docs/Terms/Strings & Pack 30/30 Sorted Posting Chunks
// ============================================================================

typedef struct {
    uint32_t new_did;
    uint32_t tf;
} mds_inv_cp_post_t;

static int mds_inv_cp_post_cmp(const void* a, const void* b)
{
    uint32_t x = ((const mds_inv_cp_post_t*)a)->new_did;
    uint32_t y = ((const mds_inv_cp_post_t*)b)->new_did;
    return (x > y) - (x < y);
}

typedef struct {
    uint32_t* pids;
    uint32_t n;
    uint32_t cap;
} mds_inv_pvec_t;

static int mds_inv_pvec_push(mds_inv_pvec_t* v, uint32_t pid)
{
    if (v->n == v->cap) {
        uint32_t nc = v->cap ? (v->cap << 1) : 4u;
        uint32_t* np = (uint32_t*)realloc(v->pids, (size_t)nc * sizeof(uint32_t));
        if (!np)
            return INV_ERR_OOM;
        v->pids = np;
        v->cap = nc;
    }
    v->pids[v->n++] = pid;
    return INV_OK;
}

static void mds_inv_pvec_free_parts(inv_store_t* st, mds_inv_pvec_t* v)
{
    for (uint32_t i = 0u; i < v->n; i++)
        (void)inv_part_free(st, v->pids[i]);
    free(v->pids);
    memset(v, 0, sizeof(*v));
}

typedef struct {
    uint32_t* tids;
    uint32_t* pblks;
    uint32_t n;
    uint32_t cap;
} mds_inv_doc_links_t;

static int mds_inv_doc_links_push(mds_inv_doc_links_t* dl, uint32_t tid, uint32_t pblk)
{
    if (dl->n == dl->cap) {
        uint32_t nc = dl->cap ? (dl->cap << 1) : 8u;
        uint32_t* nt = (uint32_t*)realloc(dl->tids, (size_t)nc * sizeof(uint32_t));
        if (!nt)
            return INV_ERR_OOM;
        dl->tids = nt;
        uint32_t* np = (uint32_t*)realloc(dl->pblks, (size_t)nc * sizeof(uint32_t));
        if (!np)
            return INV_ERR_OOM;
        dl->pblks = np;
        dl->cap = nc;
    }
    dl->tids[dl->n] = tid;
    dl->pblks[dl->n] = pblk;
    dl->n++;
    return INV_OK;
}

static uint32_t mds_inv_size_hcap(uint32_t live)
{
    uint32_t cap = MDS_INV_INIT_HCAP;
    while ((uint64_t)live * 10u >= (uint64_t)cap * 7u && cap < (1u << 28))
        cap <<= 1;
    return cap;
}

int mds_inv_compact(inv_store_t* st)
{
    if (!st)
        return INV_ERR_INVALID;
    if (inv_store_is_readonly(st))
        return INV_ERR_RDONLY;

    mds_inv_rt_t old_rt;
    int rc = mds_inv_rt_get(st, &old_rt);
    if (rc != INV_OK)
        return rc;
    const mds_inv_smeta_t* smc = mds_inv_sm_const(st);
    uint32_t psize = inv_store_part_size(st);
    uint32_t drepp = smc->doc_rec_epp;
    uint32_t trepp = smc->term_rec_epp;
    uint32_t pepp = smc->pblk_epp;
    uint32_t dtepp = smc->dtblk_epp;
    uint64_t pinv = inv_fastdiv32_inv(pepp);

    uint32_t old_rcnt = smc->doc_rec_count;
    uint32_t old_tcnt = smc->term_rec_count;

    // Snapshot all old partition IDs up front so inv_part_alloc() remapping idx.mds never invalidates pointers!
    uint32_t old_dhp = old_rt.hdr->doc_hp;
    uint32_t old_drp = old_rt.hdr->doc_rp;
    uint32_t old_thp = old_rt.hdr->term_hp;
    uint32_t old_trp = old_rt.hdr->term_rp;
    uint32_t old_pbp = old_rt.hdr->pblk_p;
    uint32_t old_dtp = old_rt.hdr->dtblk_p;
    uint32_t old_stp = old_rt.hdr->str_p;
    uint32_t old_all_n = old_dhp + old_drp + old_thp + old_trp + old_pbp + old_dtp + old_stp;
    uint32_t* old_all = (uint32_t*)malloc((size_t)(old_all_n ? old_all_n : 1u) * sizeof(uint32_t));
    if (!old_all)
        return INV_ERR_OOM;
    {
        uint32_t k = 0u;
        if (old_dhp)
            memcpy(old_all + k, old_rt.doc_hpids, (size_t)old_dhp * sizeof(uint32_t));
        k += old_dhp;
        if (old_drp)
            memcpy(old_all + k, old_rt.doc_rpids, (size_t)old_drp * sizeof(uint32_t));
        k += old_drp;
        if (old_thp)
            memcpy(old_all + k, old_rt.term_hpids, (size_t)old_thp * sizeof(uint32_t));
        k += old_thp;
        if (old_trp)
            memcpy(old_all + k, old_rt.term_rpids, (size_t)old_trp * sizeof(uint32_t));
        k += old_trp;
        if (old_pbp)
            memcpy(old_all + k, old_rt.pblk_pids, (size_t)old_pbp * sizeof(uint32_t));
        k += old_pbp;
        if (old_dtp)
            memcpy(old_all + k, old_rt.dtblk_pids, (size_t)old_dtp * sizeof(uint32_t));
        k += old_dtp;
        if (old_stp)
            memcpy(old_all + k, old_rt.str_pids, (size_t)old_stp * sizeof(uint32_t));
    }
    const uint32_t* old_doc_rpids = old_all + old_dhp;
    const uint32_t* old_term_rpids = old_all + old_dhp + old_drp + old_thp;
    const uint32_t* old_pblk_pids = old_all + old_dhp + old_drp + old_thp + old_trp;

    // 1. Collect live docs and build old_did -> new_did dense mapping
    uint32_t* did_map = (uint32_t*)malloc((size_t)(old_rcnt ? old_rcnt : 1u) * sizeof(uint32_t));
    mds_inv_doc_t* new_docs = (mds_inv_doc_t*)malloc(
        (size_t)(smc->doc_count ? smc->doc_count : 1u) * sizeof(mds_inv_doc_t));
    if (!did_map || !new_docs) {
        free(old_all);
        free(did_map);
        free(new_docs);
        return INV_ERR_OOM;
    }
    for (uint32_t i = 0u; i < old_rcnt; i++)
        did_map[i] = INV_INVALID_ID;

    uint32_t n_docs = 0u;
    uint64_t total_toks = 0u;
    {
        uint32_t did = 0u;
        for (uint32_t pi = 0u; pi < old_drp && did < old_rcnt; pi++) {
            const void* dbase = NULL;
            rc = inv_part_acquire_ro(st, old_doc_rpids[pi], &dbase);
            if (rc != INV_OK)
                break;
            const mds_inv_doc_t* recs = mds_inv_docs_const(dbase);
            uint32_t take = old_rcnt - did;
            if (take > drepp)
                take = drepp;
            for (uint32_t j = 0u; j < take; j++) {
                if (recs[j].state == 1u) {
                    if (n_docs >= smc->doc_count) {
                        rc = INV_ERR_CORRUPT;
                        break;
                    }
                    did_map[did + j] = n_docs;
                    new_docs[n_docs].doc_id = recs[j].doc_id;
                    new_docs[n_docs].doc_len = recs[j].doc_len;
                    new_docs[n_docs].first_dtblk = INV_INVALID_ID;
                    new_docs[n_docs].state = 1u;
                    total_toks += recs[j].doc_len;
                    n_docs++;
                }
            }
            inv_part_release_ro(st, old_doc_rpids[pi]);
            if (rc != INV_OK)
                break;
            did += take;
        }
    }
    if (rc != INV_OK) {
        free(old_all);
        free(did_map);
        free(new_docs);
        return rc;
    }

    // 2. Allocate fresh partitions for compacted state
    uint32_t new_dhcap = mds_inv_size_hcap(n_docs);
    uint32_t new_thcap = mds_inv_size_hcap(smc->live_terms);
    uint32_t new_dhp = 0u, new_thp = 0u;
    uint32_t* new_dhpids = NULL;
    uint32_t* new_thpids = NULL;
    mds_inv_pvec_t nv_dr = { 0 }, nv_tr = { 0 }, nv_pb = { 0 }, nv_dt = { 0 }, nv_st = { 0 };
    mds_inv_doc_links_t* dlinks = NULL;
    mds_inv_tsum_t* new_tsum = NULL;
    mds_inv_cp_post_t* ptmp = NULL;
    size_t ptmp_cap = 0u;
    uint32_t new_tcnt = 0u;
    uint32_t new_pblk_cnt = 0u;
    uint32_t new_dtblk_cnt = 0u;
    uint32_t cur_spid = INV_INVALID_ID;
    uint32_t cur_soff = MDS_INV_HDR_OFF;

    rc = mds_inv_alloc_hash_parts(st, new_dhcap, &new_dhp, &new_dhpids);
    if (rc == INV_OK)
        rc = mds_inv_alloc_hash_parts(st, new_thcap, &new_thp, &new_thpids);
    if (rc == INV_OK && n_docs > 0u) {
        dlinks = (mds_inv_doc_links_t*)calloc(n_docs, sizeof(mds_inv_doc_links_t));
        if (!dlinks)
            rc = INV_ERR_OOM;
    }
    if (rc == INV_OK && smc->live_terms > 0u) {
        new_tsum = (mds_inv_tsum_t*)malloc((size_t)smc->live_terms * sizeof(mds_inv_tsum_t));
        if (!new_tsum)
            rc = INV_ERR_OOM;
    }

    // 3. Rebuild live terms, fresh strings, and densely packed 30/30 sorted posting blocks
    if (rc == INV_OK && old_tcnt > 0u) {
        inv_part_rc_t prc, src;
        inv_part_rc_init(&prc, st);
        inv_part_rc_init(&src, st);
        uint32_t otid = 0u;
        for (uint32_t pi = 0u; pi < old_trp && otid < old_tcnt && rc == INV_OK; pi++) {
            const void* tbase = NULL;
            rc = inv_part_acquire_ro(st, old_term_rpids[pi], &tbase);
            if (rc != INV_OK)
                break;
            const mds_inv_term_t* orecs = mds_inv_terms_const(tbase);
            uint32_t take = old_tcnt - otid;
            if (take > trepp)
                take = trepp;
            for (uint32_t j = 0u; j < take && rc == INV_OK; j++) {
                mds_inv_term_t otm = orecs[j];
                if (otm.state != 1u || otm.df == 0u)
                    continue;
                if (new_tcnt >= smc->live_terms) {
                    rc = INV_ERR_CORRUPT;
                    break;
                }
                if (otm.str_off < MDS_INV_HDR_OFF || (uint64_t)otm.str_off + (uint64_t)otm.str_len > psize) {
                    rc = INV_ERR_CORRUPT;
                    break;
                }
                // Gather & sort live postings for this term
                size_t pn = 0u;
                uint32_t ob = otm.head_pblk;
                uint32_t steps = 0u;
                while (ob != INV_INVALID_ID) {
                    if (++steps > smc->pblk_count) {
                        rc = INV_ERR_CORRUPT;
                        break;
                    }
                    uint32_t opi = 0u, ooff = 0u;
                    rc = mds_inv_loc(ob, pepp, pinv, old_pbp, &opi, &ooff);
                    if (rc == INV_OK)
                        rc = inv_part_rc_pin(&prc, old_pblk_pids[opi]);
                    if (rc != INV_OK)
                        break;
                    const mds_inv_pblk_t* oblk = &mds_inv_pblks_const(prc.base)[ooff];
                    if (oblk->count > MDS_INV_PBLK_CAP) {
                        rc = INV_ERR_CORRUPT;
                        break;
                    }
                    if (pn + oblk->count > ptmp_cap) {
                        size_t nc = ptmp_cap ? ptmp_cap : 64u;
                        while (nc < pn + oblk->count)
                            nc <<= 1;
                        mds_inv_cp_post_t* np = (mds_inv_cp_post_t*)realloc(ptmp, nc * sizeof(mds_inv_cp_post_t));
                        if (!np) {
                            rc = INV_ERR_OOM;
                            break;
                        }
                        ptmp = np;
                        ptmp_cap = nc;
                    }
                    for (uint32_t k = 0u; k < oblk->count; k++) {
                        uint32_t od = oblk->dids[k];
                        if (od < old_rcnt && did_map[od] != INV_INVALID_ID) {
                            ptmp[pn].new_did = did_map[od];
                            ptmp[pn].tf = oblk->tfs[k];
                            pn++;
                        }
                    }
                    ob = oblk->next_blk;
                }
                if (rc != INV_OK || pn == 0u)
                    continue;
                if (pn > 1u)
                    qsort(ptmp, pn, sizeof(mds_inv_cp_post_t), mds_inv_cp_post_cmp);

                // Copy term string into fresh compacted string slab
                rc = inv_part_rc_pin(&src, otm.str_pid);
                if (rc != INV_OK)
                    break;
                char sbuf[MDS_INV_MAX_TOK];
                if (otm.str_len > MDS_INV_MAX_TOK) {
                    rc = INV_ERR_CORRUPT;
                    break;
                }
                memcpy(sbuf, ((const uint8_t*)src.base) + otm.str_off, otm.str_len);

                if (cur_spid == INV_INVALID_ID || (uint64_t)cur_soff + (uint64_t)otm.str_len > psize) {
                    uint32_t nspid = INV_INVALID_ID;
                    rc = mds_inv_alloc_slab_part(st, &nspid);
                    if (rc == INV_OK)
                        rc = mds_inv_pvec_push(&nv_st, nspid);
                    if (rc != INV_OK) {
                        if (nspid != INV_INVALID_ID && (nv_st.n == 0u || nv_st.pids[nv_st.n - 1u] != nspid))
                            (void)inv_part_free(st, nspid);
                        break;
                    }
                    cur_spid = nspid;
                    cur_soff = MDS_INV_HDR_OFF;
                }
                {
                    void* nsbase = NULL;
                    rc = inv_part_acquire_rw(st, cur_spid, &nsbase);
                    if (rc != INV_OK)
                        break;
                    memcpy(((uint8_t*)nsbase) + cur_soff, sbuf, otm.str_len);
                    mds_inv_grow_used(st, cur_spid, nsbase, cur_soff + otm.str_len);
                    inv_part_release_rw(st, cur_spid, 1);
                }
                uint32_t term_spid = cur_spid;
                uint32_t term_soff = cur_soff;
                cur_soff += otm.str_len;

                // Pack postings 30/30 into fresh pblks
                uint32_t ntid = new_tcnt;
                uint32_t head_pb = INV_INVALID_ID;
                uint32_t tail_pb = INV_INVALID_ID;
                for (size_t off_p = 0u; off_p < pn && rc == INV_OK; off_p += MDS_INV_PBLK_CAP) {
                    uint32_t chunk = (pn - off_p > MDS_INV_PBLK_CAP) ? MDS_INV_PBLK_CAP : (uint32_t)(pn - off_p);
                    uint32_t pb_id = new_pblk_cnt;
                    uint32_t pb_pi = pb_id / pepp;
                    uint32_t pb_off = pb_id - pb_pi * pepp;
                    if (pb_pi >= nv_pb.n) {
                        uint32_t npid = INV_INVALID_ID;
                        rc = mds_inv_alloc_slab_part(st, &npid);
                        if (rc == INV_OK)
                            rc = mds_inv_pvec_push(&nv_pb, npid);
                        if (rc != INV_OK) {
                            if (npid != INV_INVALID_ID && (nv_pb.n == 0u || nv_pb.pids[nv_pb.n - 1u] != npid))
                                (void)inv_part_free(st, npid);
                            break;
                        }
                    }
                    uint32_t pb_pid = nv_pb.pids[pb_pi];
                    void* pbase = NULL;
                    rc = inv_part_acquire_rw(st, pb_pid, &pbase);
                    if (rc != INV_OK)
                        break;
                    mds_inv_pblk_t* nb = &mds_inv_pblks_ptr(pbase)[pb_off];
                    nb->next_blk = INV_INVALID_ID;
                    nb->prev_blk = tail_pb;
                    nb->count = (uint16_t)chunk;
                    nb->flags = 0u;
                    nb->term_id = ntid;
                    for (uint32_t k = 0u; k < chunk; k++) {
                        nb->dids[k] = ptmp[off_p + k].new_did;
                        nb->tfs[k] = ptmp[off_p + k].tf;
                    }
                    mds_inv_grow_used(st, pb_pid, pbase,
                        MDS_INV_HDR_OFF + (pb_off + 1u) * (uint32_t)sizeof(mds_inv_pblk_t));
                    inv_part_release_rw(st, pb_pid, 1);

                    if (tail_pb != INV_INVALID_ID) {
                        uint32_t lpi = tail_pb / pepp;
                        uint32_t loff = tail_pb - lpi * pepp;
                        void* lbase = NULL;
                        rc = inv_part_acquire_rw(st, nv_pb.pids[lpi], &lbase);
                        if (rc != INV_OK)
                            break;
                        mds_inv_pblks_ptr(lbase)[loff].next_blk = pb_id;
                        inv_part_release_rw(st, nv_pb.pids[lpi], 1);
                    } else {
                        head_pb = pb_id;
                    }
                    tail_pb = pb_id;
                    new_pblk_cnt++;

                    for (uint32_t k = 0u; k < chunk && rc == INV_OK; k++)
                        rc = mds_inv_doc_links_push(&dlinks[ptmp[off_p + k].new_did], ntid, pb_id);
                }
                if (rc != INV_OK)
                    break;

                // Write new term record
                uint32_t t_pi = ntid / trepp;
                uint32_t t_off = ntid - t_pi * trepp;
                if (t_pi >= nv_tr.n) {
                    uint32_t npid = INV_INVALID_ID;
                    rc = mds_inv_alloc_slab_part(st, &npid);
                    if (rc == INV_OK)
                        rc = mds_inv_pvec_push(&nv_tr, npid);
                    if (rc != INV_OK) {
                        if (npid != INV_INVALID_ID && (nv_tr.n == 0u || nv_tr.pids[nv_tr.n - 1u] != npid))
                            (void)inv_part_free(st, npid);
                        break;
                    }
                }
                mds_inv_term_t ntm;
                ntm.hash = otm.hash;
                ntm.str_pid = term_spid;
                ntm.str_off = term_soff;
                ntm.df = (uint32_t)pn;
                ntm.head_pblk = head_pb;
                ntm.tail_pblk = tail_pb;
                ntm.str_len = otm.str_len;
                ntm.state = 1u;
                ntm.flags = 0u;
                {
                    void* ntbase = NULL;
                    rc = inv_part_acquire_rw(st, nv_tr.pids[t_pi], &ntbase);
                    if (rc != INV_OK)
                        break;
                    mds_inv_terms_ptr(ntbase)[t_off] = ntm;
                    mds_inv_grow_used(st, nv_tr.pids[t_pi], ntbase,
                        MDS_INV_HDR_OFF + (t_off + 1u) * (uint32_t)sizeof(mds_inv_term_t));
                    inv_part_release_rw(st, nv_tr.pids[t_pi], 1);
                }
                rc = mds_inv_term_hash_insert_fresh(st, new_thpids, new_thp, new_thcap, ntm.hash, ntid);
                if (rc != INV_OK)
                    break;
                new_tsum[ntid].pfx8_be = mds_inv_pack_pfx8(sbuf, otm.str_len);
                new_tsum[ntid].tid = ntid;
                new_tsum[ntid].str_len = otm.str_len;
                new_tcnt++;
            }
            inv_part_release_ro(st, old_term_rpids[pi]);
            otid += take;
        }
        inv_part_rc_done(&src);
        inv_part_rc_done(&prc);
    }

    // 4. Write fresh compacted dtblks, doc records, and doc SwissTable
    for (uint32_t nd = 0u; nd < n_docs && rc == INV_OK; nd++) {
        uint32_t dt_head = INV_INVALID_ID;
        mds_inv_doc_links_t* dl = &dlinks[nd];
        for (uint32_t off = 0u; off < dl->n && rc == INV_OK; off += MDS_INV_DTBLK_CAP) {
            uint32_t chunk = (dl->n - off > MDS_INV_DTBLK_CAP) ? MDS_INV_DTBLK_CAP : (dl->n - off);
            uint32_t dt_id = new_dtblk_cnt;
            uint32_t dt_pi = dt_id / dtepp;
            uint32_t dt_off = dt_id - dt_pi * dtepp;
            if (dt_pi >= nv_dt.n) {
                uint32_t npid = INV_INVALID_ID;
                rc = mds_inv_alloc_slab_part(st, &npid);
                if (rc == INV_OK)
                    rc = mds_inv_pvec_push(&nv_dt, npid);
                if (rc != INV_OK) {
                    if (npid != INV_INVALID_ID && (nv_dt.n == 0u || nv_dt.pids[nv_dt.n - 1u] != npid))
                        (void)inv_part_free(st, npid);
                    break;
                }
            }
            void* dbase = NULL;
            rc = inv_part_acquire_rw(st, nv_dt.pids[dt_pi], &dbase);
            if (rc != INV_OK)
                break;
            mds_inv_dtblk_t* dblk = &mds_inv_dtblks_ptr(dbase)[dt_off];
            dblk->next_blk = dt_head;
            dblk->count = chunk;
            memcpy(dblk->tids, dl->tids + off, (size_t)chunk * sizeof(uint32_t));
            memcpy(dblk->pblks, dl->pblks + off, (size_t)chunk * sizeof(uint32_t));
            mds_inv_grow_used(st, nv_dt.pids[dt_pi], dbase,
                MDS_INV_HDR_OFF + (dt_off + 1u) * (uint32_t)sizeof(mds_inv_dtblk_t));
            inv_part_release_rw(st, nv_dt.pids[dt_pi], 1);
            dt_head = dt_id;
            new_dtblk_cnt++;
        }
        if (rc != INV_OK)
            break;
        new_docs[nd].first_dtblk = dt_head;
        uint32_t d_pi = nd / drepp;
        uint32_t d_off = nd - d_pi * drepp;
        if (d_pi >= nv_dr.n) {
            uint32_t npid = INV_INVALID_ID;
            rc = mds_inv_alloc_slab_part(st, &npid);
            if (rc == INV_OK)
                rc = mds_inv_pvec_push(&nv_dr, npid);
            if (rc != INV_OK) {
                if (npid != INV_INVALID_ID && (nv_dr.n == 0u || nv_dr.pids[nv_dr.n - 1u] != npid))
                    (void)inv_part_free(st, npid);
                break;
            }
        }
        void* rbase = NULL;
        rc = inv_part_acquire_rw(st, nv_dr.pids[d_pi], &rbase);
        if (rc != INV_OK)
            break;
        mds_inv_docs_ptr(rbase)[d_off] = new_docs[nd];
        mds_inv_grow_used(st, nv_dr.pids[d_pi], rbase,
            MDS_INV_HDR_OFF + (d_off + 1u) * (uint32_t)sizeof(mds_inv_doc_t));
        inv_part_release_rw(st, nv_dr.pids[d_pi], 1);
        rc = mds_inv_doc_hash_insert_fresh(st, new_dhpids, new_dhp, new_dhcap, new_docs[nd].doc_id, nd);
    }

    if (dlinks) {
        for (uint32_t i = 0u; i < n_docs; i++) {
            free(dlinks[i].tids);
            free(dlinks[i].pblks);
        }
        free(dlinks);
    }
    free(ptmp);
    free(did_map);
    free(new_docs);

    if (rc == INV_OK && new_tcnt > 1u)
        qsort(new_tsum, new_tcnt, sizeof(mds_inv_tsum_t), mds_inv_tsum_cmp);

    // 5. Commit new idx.mds, then free snapshotted old partitions
    uint32_t dhc = mds_inv_grow_cap(0u, new_dhp, 4u, MDS_INV_MAX_PARTS);
    uint32_t drc = mds_inv_grow_cap(0u, nv_dr.n, 4u, MDS_INV_MAX_PARTS);
    uint32_t thc = mds_inv_grow_cap(0u, new_thp, 4u, MDS_INV_MAX_PARTS);
    uint32_t trc = mds_inv_grow_cap(0u, nv_tr.n, 4u, MDS_INV_MAX_PARTS);
    uint32_t pbc = mds_inv_grow_cap(0u, nv_pb.n, 4u, MDS_INV_MAX_PARTS);
    uint32_t dtc = mds_inv_grow_cap(0u, nv_dt.n, 4u, MDS_INV_MAX_PARTS);
    uint32_t stc = mds_inv_grow_cap(0u, nv_st.n, 4u, MDS_INV_MAX_PARTS);
    uint32_t tsc = mds_inv_grow_cap(0u, new_tcnt, 64u, 1u << 26);
    mds_inv_rt_t nl;
    if (rc == INV_OK)
        rc = mds_inv_rt_layout(dhc, drc, thc, trc, pbc, dtc, stc, tsc, &nl);
    if (rc == INV_OK)
        rc = inv_store_routing_resize(st, nl.total_bytes);

    if (rc != INV_OK) {
        for (uint32_t i = 0u; i < new_dhp; i++)
            (void)inv_part_free(st, new_dhpids[i]);
        for (uint32_t i = 0u; i < new_thp; i++)
            (void)inv_part_free(st, new_thpids[i]);
        free(new_dhpids);
        free(new_thpids);
        mds_inv_pvec_free_parts(st, &nv_dr);
        mds_inv_pvec_free_parts(st, &nv_tr);
        mds_inv_pvec_free_parts(st, &nv_pb);
        mds_inv_pvec_free_parts(st, &nv_dt);
        mds_inv_pvec_free_parts(st, &nv_st);
        free(new_tsum);
        free(old_all);
        return rc;
    }

    uint8_t* dst = (uint8_t*)inv_store_routing_ptr(st, NULL);
    memset(dst, 0, nl.total_bytes);
    mds_inv_rt_hdr_t h;
    memset(&h, 0, sizeof(h));
    h.magic = MDS_INV_RT_MAGIC;
    h.doc_hp = new_dhp;
    h.doc_hcap = dhc;
    h.doc_rp = nv_dr.n;
    h.doc_rcap = drc;
    h.term_hp = new_thp;
    h.term_hcap = thc;
    h.term_rp = nv_tr.n;
    h.term_rcap = trc;
    h.pblk_p = nv_pb.n;
    h.pblk_cap = pbc;
    h.dtblk_p = nv_dt.n;
    h.dtblk_cap = dtc;
    h.str_p = nv_st.n;
    h.str_cap = stc;
    h.tsum_len = new_tcnt;
    h.tsum_cap = tsc;
    h.tsum_sorted_len = new_tcnt;
    memcpy(dst, &h, sizeof(h));
    if (new_dhp)
        memcpy(dst + nl.off_dh, new_dhpids, (size_t)new_dhp * sizeof(uint32_t));
    if (nv_dr.n)
        memcpy(dst + nl.off_dr, nv_dr.pids, (size_t)nv_dr.n * sizeof(uint32_t));
    if (new_thp)
        memcpy(dst + nl.off_th, new_thpids, (size_t)new_thp * sizeof(uint32_t));
    if (nv_tr.n)
        memcpy(dst + nl.off_tr, nv_tr.pids, (size_t)nv_tr.n * sizeof(uint32_t));
    if (nv_pb.n)
        memcpy(dst + nl.off_pb, nv_pb.pids, (size_t)nv_pb.n * sizeof(uint32_t));
    if (nv_dt.n)
        memcpy(dst + nl.off_dt, nv_dt.pids, (size_t)nv_dt.n * sizeof(uint32_t));
    if (nv_st.n)
        memcpy(dst + nl.off_st, nv_st.pids, (size_t)nv_st.n * sizeof(uint32_t));
    if (new_tcnt)
        memcpy(dst + nl.off_tsum, new_tsum, (size_t)new_tcnt * sizeof(mds_inv_tsum_t));
    inv_store_mark_routing_dirty(st, 0u, nl.total_bytes);

    mds_inv_smeta_t* sm = mds_inv_sm(st);
    sm->doc_count = n_docs;
    sm->term_count = new_tcnt;
    sm->live_terms = new_tcnt;
    sm->total_tokens = total_toks;
    sm->doc_hcap = new_dhcap;
    sm->doc_htombs = 0u;
    sm->doc_rec_count = n_docs;
    sm->doc_free = INV_INVALID_ID;
    sm->term_hcap = new_thcap;
    sm->term_rec_count = new_tcnt;
    sm->pblk_count = new_pblk_cnt;
    sm->pblk_free = INV_INVALID_ID;
    sm->dtblk_count = new_dtblk_cnt;
    sm->dtblk_free = INV_INVALID_ID;
    sm->str_pid = cur_spid;
    sm->str_off = (cur_spid != INV_INVALID_ID) ? cur_soff : 0u;
    inv_store_mark_meta_dirty(st);

    for (uint32_t i = 0u; i < old_all_n; i++)
        (void)inv_part_free(st, old_all[i]);
    free(old_all);
    free(new_dhpids);
    free(new_thpids);
    free(nv_dr.pids);
    free(nv_tr.pids);
    free(nv_pb.pids);
    free(nv_dt.pids);
    free(nv_st.pids);
    free(new_tsum);
    return INV_OK;
}
