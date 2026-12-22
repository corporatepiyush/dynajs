#include "mds-ehash.h"
#include "hd-alloc.h"

#include <stdlib.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define MDS_SIMD_NEON 1
#elif defined(__SSE2__)
#include <emmintrin.h>
#define MDS_SIMD_SSE2 1
#endif

#define MDS_EH_RT_MAGIC 0x4D444552u
#define MDS_EH_CTRL_EMPTY 0x80u
#define MDS_EH_CTRL_DEL 0xFEu
#define MDS_EH_GROUP_SZ 16u
#define MDS_EH_LOCAL_FLAG (1u << 6)
#define MDS_EH_BLOOM_BLOCKS 8u
#define MDS_EH_BLOOM_BYTES (MDS_EH_BLOOM_BLOCKS * 64u)
#define MDS_EH_HDR_BYTES 128u

// 40-byte packed bucket slot: hash + key + val co-located in 1 cache line
typedef struct {
    uint64_t hash;
    hd_dval_t key;
    hd_dval_t val;
} mds_eh_slot_t;

_Static_assert(sizeof(mds_eh_slot_t) == 40, "mds_eh_slot_t must be 40 bytes");

// Per-bucket header at offset 64 (right after 64B hd_dpart_hdr_t)
typedef struct {
    uint32_t magic;
    uint32_t local_depth;
    uint32_t count;
    uint32_t tombstones;
    uint32_t num_groups;
    uint32_t part_end;
    uint32_t arena_off;
    uint32_t arena_dead;
    uint64_t hash_prefix;
    uint32_t bloom_slot;
    uint32_t flags;
    uint64_t reserved[2];
} mds_eh_part_hdr_t;

_Static_assert(sizeof(mds_eh_part_hdr_t) == 64, "mds_eh_part_hdr_t must be 64 bytes");

// Meta-resident idx.mds routing header
typedef struct {
    uint32_t magic;
    uint32_t global_depth;
    uint32_t bloom_count;
    uint32_t bloom_cap;
    uint32_t dir_cap;
    uint32_t flags;
    uint64_t reserved;
} mds_eh_rt_hdr_t;

_Static_assert(sizeof(mds_eh_rt_hdr_t) == 32, "mds_eh_rt_hdr_t must be 32 bytes");

typedef struct {
    mds_eh_rt_hdr_t* hdr;
    uint32_t* dir_pids;
    uint32_t* dir_bslots;
    uint8_t* blooms;
    size_t off_pids;
    size_t off_bslots;
    size_t off_blooms;
    size_t total_bytes;
} mds_eh_rt_t;

// Staging record for rehash / grow / split / merge
typedef struct {
    uint64_t hash;
    hd_dval_t key;
    hd_dval_t val;
    uint32_t klen;
    uint32_t vlen;
    uint8_t klocal;
    uint8_t vlocal;
    uint8_t ktag;
    uint8_t vtag;
    uint32_t pad0;
    size_t koff;
    size_t voff;
} mds_eh_saved_t;

_Static_assert(sizeof(mds_eh_saved_t) == 72, "mds_eh_saved_t must be 72 bytes");

typedef struct {
    uint32_t pid;
    uint32_t slot_idx;
    uint32_t is_key;
    uint32_t pad0;
    hd_dval_t old_dv;
    hd_dval_t fresh_dv;
} mds_eh_swap_t;

_Static_assert(sizeof(mds_eh_swap_t) == 48, "mds_eh_swap_t must be 48 bytes");

static inline int mds_eh_is_local(hd_dval_t v)
{
    return (hd_dval_meta(v) & MDS_EH_LOCAL_FLAG) != 0u;
}

static inline int mds_eh_is_ext_ref(hd_dval_t v)
{
    return hd_dval_is_ref(v) && !mds_eh_is_local(v);
}

static inline hd_dval_t mds_eh_make_local(uint8_t tag, uint32_t pid, uint32_t off, uint32_t len)
{
    hd_dval_t v;
    v.lo = (uint64_t)tag | ((uint64_t)MDS_EH_LOCAL_FLAG << 8) | ((uint64_t)pid << 32);
    v.hi = (uint64_t)off | ((uint64_t)len << 32);
    return v;
}

static inline uint8_t mds_eh_h2(uint64_t h)
{
    return (uint8_t)((h >> 57) & 0x7Fu);
}

static inline uint32_t mds_eh_dir_idx(uint64_t h, uint32_t depth)
{
    if (depth == 0u)
        return 0u;
    return (uint32_t)(h >> (64u - depth));
}

// 4-bit-per-lane NEON vshrn_n_u16 movemask (3 insns, 0 table load); 1-bit-per-lane on SSE2/scalar
#if defined(MDS_SIMD_NEON)
typedef uint64_t mds_eh_mask_t;
static inline uint32_t mds_eh_mask_first(mds_eh_mask_t m) { return (uint32_t)__builtin_ctzll(m) >> 2; }
#else
typedef uint32_t mds_eh_mask_t;
static inline uint32_t mds_eh_mask_first(mds_eh_mask_t m) { return (uint32_t)__builtin_ctz(m); }
#endif

static inline mds_eh_mask_t mds_eh_match_byte(const uint8_t* ctrl, uint8_t target)
{
#if defined(MDS_SIMD_NEON)
    uint8x16_t v = vld1q_u8(ctrl);
    uint8x16_t m = vceqq_u8(v, vdupq_n_u8(target));
    uint8x8_t n = vshrn_n_u16(vreinterpretq_u16_u8(m), 4);
    return vget_lane_u64(vreinterpret_u64_u8(n), 0) & 0x8888888888888888ull;
#elif defined(MDS_SIMD_SSE2)
    __m128i v = _mm_loadu_si128((const __m128i*)ctrl);
    __m128i m = _mm_cmpeq_epi8(v, _mm_set1_epi8((char)target));
    return (uint32_t)_mm_movemask_epi8(m);
#else
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < 16u; i++) {
        if (ctrl[i] == target)
            mask |= (1u << i);
    }
    return mask;
#endif
}

// 1-cache-line Split-Block Bloom (512 B = 8 x 64B blocks = 4096 bits, 4 probes in 1 cache line)
static inline size_t mds_eh_bloom_add(uint8_t* bloom, uint64_t h, int* out_changed)
{
    uint32_t blk = (uint32_t)(h & (MDS_EH_BLOOM_BLOCKS - 1u));
    size_t off = (size_t)blk * 64u;
    uint8_t* b = bloom + off;
    uint32_t x = (uint32_t)(h >> 32);
    uint32_t delta = (uint32_t)((h * 0x9e3779b97f4a7c15ull) >> 32) | 1u;
    uint8_t diff = 0u;
    for (int i = 0; i < 4; i++) {
        uint32_t bi = (x >> 3) & 63u;
        uint8_t bit = (uint8_t)(1u << (x & 7u));
        uint8_t oldv = b[bi];
        uint8_t newv = (uint8_t)(oldv | bit);
        b[bi] = newv;
        diff |= (uint8_t)(oldv ^ newv);
        x += delta;
    }
    if (out_changed)
        *out_changed = (diff != 0u);
    return off;
}

static inline int mds_eh_bloom_may(const uint8_t* bloom, uint64_t h)
{
    uint32_t blk = (uint32_t)(h & (MDS_EH_BLOOM_BLOCKS - 1u));
    const uint8_t* b = bloom + (size_t)blk * 64u;
    uint32_t x = (uint32_t)(h >> 32);
    uint32_t delta = (uint32_t)((h * 0x9e3779b97f4a7c15ull) >> 32) | 1u;
    for (int i = 0; i < 4; i++) {
        if ((b[(x >> 3) & 63u] & (uint8_t)(1u << (x & 7u))) == 0u)
            return 0;
        x += delta;
    }
    return 1;
}

static inline mds_ehash_smeta_t* mds_eh_smeta(hd_store_t* st)
{
    return (mds_ehash_smeta_t*)hd_store_smeta(st);
}

static inline const mds_ehash_smeta_t* mds_eh_smeta_const(const hd_store_t* st)
{
    return (const mds_ehash_smeta_t*)hd_store_smeta_const(st);
}

static inline hd_dpart_hdr_t* mds_eh_dhdr(void* pbase)
{
    return (hd_dpart_hdr_t*)pbase;
}

static inline const hd_dpart_hdr_t* mds_eh_dhdr_const(const void* pbase)
{
    return (const hd_dpart_hdr_t*)pbase;
}

static inline mds_eh_part_hdr_t* mds_eh_phdr(void* pbase)
{
    return (mds_eh_part_hdr_t*)(void*)((uint8_t*)pbase + sizeof(hd_dpart_hdr_t));
}

static inline const mds_eh_part_hdr_t* mds_eh_phdr_const(const void* pbase)
{
    return (const mds_eh_part_hdr_t*)(const void*)((const uint8_t*)pbase + sizeof(hd_dpart_hdr_t));
}

// Deterministic 64B-aligned layout for any power-of-2 part_end in [64 KiB, 64 MiB]
// 48% ctrl+slots / 52% downward inline arena: 48 groups (768 slots, 624 cap, 33920B arena) at 64 KiB
static inline uint32_t mds_eh_ng_for_end(uint32_t part_end)
{
    return (part_end >> 12) * 3u;
}

static inline uint32_t mds_eh_group_start(uint64_t h, uint32_t ng)
{
    return (uint32_t)(((uint64_t)(uint32_t)h * (uint64_t)ng) >> 32);
}

static inline uint32_t mds_eh_slots_end(uint32_t ng)
{
    uint32_t nslots = ng << 4;
    return MDS_EH_HDR_BYTES + nslots * (1u + (uint32_t)sizeof(mds_eh_slot_t));
}

static inline uint32_t mds_eh_part_cap(uint32_t ng)
{
    uint32_t nslots = ng << 4;
    return (nslots * 13u) >> 4;
}

static inline uint8_t* mds_eh_ctrl(void* pbase)
{
    return (uint8_t*)pbase + MDS_EH_HDR_BYTES;
}

static inline const uint8_t* mds_eh_ctrl_const(const void* pbase)
{
    return (const uint8_t*)pbase + MDS_EH_HDR_BYTES;
}

static inline mds_eh_slot_t* mds_eh_slots(void* pbase, uint32_t nslots)
{
    return (mds_eh_slot_t*)(void*)((uint8_t*)pbase + MDS_EH_HDR_BYTES + nslots);
}

static inline const mds_eh_slot_t* mds_eh_slots_const(const void* pbase, uint32_t nslots)
{
    return (const mds_eh_slot_t*)(const void*)((const uint8_t*)pbase + MDS_EH_HDR_BYTES + nslots);
}

static inline void mds_eh_release_ext(hd_store_t* st, hd_dval_t v)
{
    if (!mds_eh_is_ext_ref(v))
        return;
    uint32_t bpid = hd_dval_ref_part(v);
    hd_dval_release(st, v);
    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    if (sm->active_blob_part == bpid) {
        const hd_part_entry_t* pe = hd_store_part_entry_const(st, bpid);
        if (!pe || (pe->flags & HD_PART_FREE) != 0u)
            sm->active_blob_part = HD_INVALID_ID;
    }
}

void mds_ehash_release_ext_val(hd_store_t* st, hd_dval_t v)
{
    if (st)
        mds_eh_release_ext(st, v);
}

static inline int mds_eh_local_valid(const mds_eh_part_hdr_t* ph, uint32_t pid, hd_dval_t dv)
{
    uint8_t tag = hd_dval_tag(dv);
    if ((tag != (uint8_t)HD_VAL_STR_REF && tag != (uint8_t)HD_VAL_BYTES_REF)
        || hd_dval_meta(dv) != MDS_EH_LOCAL_FLAG)
        return 0;
    if (hd_dval_ref_part(dv) != pid)
        return 0;
    uint32_t off = hd_dval_ref_off(dv);
    uint32_t len = hd_dval_ref_len(dv);
    return len <= MDS_EH_LOCAL_MAX && off >= ph->arena_off && off <= ph->part_end && len <= ph->part_end - off;
}

static inline int mds_eh_part_valid(const hd_store_t* st, uint32_t pid, const void* pbase)
{
    uint32_t psize = hd_store_part_size(st);
    uint32_t kind = hd_store_hdr_const(st)->ds_kind;
    const hd_dpart_hdr_t* dh = mds_eh_dhdr_const(pbase);
    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
    if (__builtin_expect(dh->magic != HD_DPART_MAGIC || dh->part_id != pid || dh->ds_kind != kind, 0))
        return 0;
    if (__builtin_expect(ph->magic != MDS_EH_MAGIC || ph->flags != 0u
            || ph->reserved[0] != 0u || ph->reserved[1] != 0u, 0))
        return 0;
    if (__builtin_expect(ph->local_depth > 24u
            || ph->hash_prefix >= (1ull << ph->local_depth)
            || ph->part_end < HD_MIN_PART_SIZE || ph->part_end > psize
            || !hd_is_pow2_u32(ph->part_end), 0))
        return 0;
    uint32_t ng = mds_eh_ng_for_end(ph->part_end);
    uint32_t send = mds_eh_slots_end(ng);
    if (__builtin_expect(ph->num_groups != ng || ph->arena_off < send || ph->arena_off > ph->part_end
            || ph->arena_dead > ph->part_end - ph->arena_off
            || (uint64_t)ph->count + (uint64_t)ph->tombstones > (uint64_t)(ng << 4), 0))
        return 0;
    return 1;
}

static inline int mds_eh_part_fast_ok(const hd_store_t* st, uint32_t pid, const void* pbase)
{
    const hd_dpart_hdr_t* dh = mds_eh_dhdr_const(pbase);
    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
    return __builtin_expect(dh->magic == HD_DPART_MAGIC && dh->part_id == pid
            && ph->magic == MDS_EH_MAGIC && ph->num_groups != 0u
            && ph->part_end <= hd_store_part_size(st) && ph->arena_off <= ph->part_end,
        1);
}

// Routing layout in idx.mds: [hdr | dir_pids[dir_cap] | dir_bslots[dir_cap] | pad64 | blooms[bloom_cap * 512]]
static inline int mds_eh_rt_layout(uint32_t dir_cap, uint32_t bloom_cap, mds_eh_rt_t* out)
{
    if (dir_cap == 0u || dir_cap > (1u << 24) || !hd_is_pow2_u32(dir_cap)
        || bloom_cap == 0u || bloom_cap > (1u << 20))
        return HD_ERR_CORRUPT;
    size_t off = sizeof(mds_eh_rt_hdr_t);
    out->off_pids = off;
    off += (size_t)dir_cap * sizeof(uint32_t);
    out->off_bslots = off;
    off += (size_t)dir_cap * sizeof(uint32_t);
    off = (off + 63u) & ~(size_t)63u;
    out->off_blooms = off;
    if ((size_t)bloom_cap > (SIZE_MAX - off) / MDS_EH_BLOOM_BYTES)
        return HD_ERR_FULL;
    off += (size_t)bloom_cap * MDS_EH_BLOOM_BYTES;
    out->total_bytes = off;
    return HD_OK;
}

static inline int mds_eh_rt_bind(void* base, size_t rbytes, mds_eh_rt_t* out)
{
    if (__builtin_expect(!base || rbytes < sizeof(mds_eh_rt_hdr_t), 0))
        return HD_ERR_CORRUPT;
    mds_eh_rt_hdr_t* h = (mds_eh_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_EH_RT_MAGIC || h->flags != 0u || h->reserved != 0u
            || h->global_depth > 24u || h->dir_cap < (1u << h->global_depth)
            || h->bloom_count == 0u || h->bloom_count > h->bloom_cap, 0))
        return HD_ERR_CORRUPT;
    if (__builtin_expect(mds_eh_rt_layout(h->dir_cap, h->bloom_cap, out) != HD_OK
            || out->total_bytes > rbytes, 0))
        return HD_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    out->hdr = h;
    out->dir_pids = (uint32_t*)(void*)(p + out->off_pids);
    out->dir_bslots = (uint32_t*)(void*)(p + out->off_bslots);
    out->blooms = p + out->off_blooms;
    return HD_OK;
}

static inline int mds_eh_rt_get(hd_store_t* st, mds_eh_rt_t* out)
{
    size_t rb = 0u;
    void* base = hd_store_routing_ptr(st, &rb);
    return mds_eh_rt_bind(base, rb, out);
}

static inline int mds_eh_rt_get_const(const hd_store_t* st, mds_eh_rt_t* out)
{
    size_t rb = 0u;
    const void* base = hd_store_routing_ptr_const(st, &rb);
    return mds_eh_rt_bind((void*)(uintptr_t)base, rb, out);
}

static int mds_eh_rt_ensure(hd_store_t* st, uint32_t min_dir, uint32_t min_blooms)
{
    mds_eh_rt_t old_rt;
    int rc = mds_eh_rt_get(st, &old_rt);
    if (rc != HD_OK)
        return rc;
    uint32_t gd = old_rt.hdr->global_depth;
    uint32_t dir_len = 1u << gd;
    uint32_t bc = old_rt.hdr->bloom_count;
    uint32_t ndc = old_rt.hdr->dir_cap;
    uint32_t nbc = old_rt.hdr->bloom_cap;
    if (ndc >= min_dir && nbc >= min_blooms)
        return HD_OK;
    while (ndc < min_dir) {
        if (ndc >= (1u << 24))
            return HD_ERR_FULL;
        ndc <<= 1;
    }
    while (nbc < min_blooms) {
        if (nbc >= (1u << 20))
            return HD_ERR_FULL;
        nbc <<= 1;
    }
    mds_eh_rt_t nlay;
    rc = mds_eh_rt_layout(ndc, nbc, &nlay);
    if (rc != HD_OK)
        return rc;
    uint8_t* snap = (uint8_t*)malloc(old_rt.total_bytes);
    if (!snap)
        return HD_ERR_OOM;
    memcpy(snap, old_rt.hdr, old_rt.total_bytes);
    rc = hd_store_routing_resize(st, nlay.total_bytes);
    if (rc != HD_OK) {
        free(snap);
        return rc;
    }
    mds_eh_rt_t src;
    rc = mds_eh_rt_bind(snap, old_rt.total_bytes, &src);
    if (rc != HD_OK) {
        free(snap);
        return rc;
    }
    void* nbase = hd_store_routing_ptr(st, NULL);
    memset(nbase, 0, nlay.total_bytes);
    mds_eh_rt_hdr_t* nh = (mds_eh_rt_hdr_t*)nbase;
    nh->magic = MDS_EH_RT_MAGIC;
    nh->global_depth = gd;
    nh->bloom_count = bc;
    nh->bloom_cap = nbc;
    nh->dir_cap = ndc;
    mds_eh_rt_t dst;
    rc = mds_eh_rt_bind(nbase, nlay.total_bytes, &dst);
    if (rc != HD_OK) {
        free(snap);
        return rc;
    }
    memcpy(dst.dir_pids, src.dir_pids, (size_t)dir_len * sizeof(uint32_t));
    memcpy(dst.dir_bslots, src.dir_bslots, (size_t)dir_len * sizeof(uint32_t));
    memcpy(dst.blooms, src.blooms, (size_t)bc * MDS_EH_BLOOM_BYTES);
    free(snap);
    hd_store_mark_routing_dirty(st, 0u, dst.total_bytes);
    return HD_OK;
}

static void mds_eh_init_part_buf(hd_store_t* st, uint32_t pid, void* pbase, uint32_t part_end,
    uint32_t local_depth, uint64_t prefix, uint32_t bloom_slot)
{
    uint32_t ng = mds_eh_ng_for_end(part_end);
    uint32_t nslots = ng << 4;
    hd_dpart_hdr_init(mds_eh_dhdr(pbase), pid, (hd_kind_t)hd_store_hdr_const(st)->ds_kind, part_end);
    mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
    memset(ph, 0, sizeof(*ph));
    ph->magic = MDS_EH_MAGIC;
    ph->local_depth = local_depth;
    ph->count = 0u;
    ph->tombstones = 0u;
    ph->num_groups = ng;
    ph->part_end = part_end;
    ph->arena_off = part_end;
    ph->arena_dead = 0u;
    ph->hash_prefix = prefix;
    ph->bloom_slot = bloom_slot;
    memset(mds_eh_ctrl(pbase), MDS_EH_CTRL_EMPTY, nslots);
    hd_part_set_used(st, pid, part_end);
}

static inline int mds_eh_arena_alloc(void* pbase, const uint8_t* data, size_t len, uint32_t* out_off)
{
    mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
    uint32_t send = mds_eh_slots_end(ph->num_groups);
    if (len > MDS_EH_LOCAL_MAX || ph->arena_off < send || (size_t)(ph->arena_off - send) < len)
        return 0;
    uint32_t off = ph->arena_off - (uint32_t)len;
    if (len > 0u)
        memcpy((uint8_t*)pbase + off, data, len);
    ph->arena_off = off;
    *out_off = off;
    return 1;
}

static inline uint64_t mds_eh_raw_hash(uint8_t key_kind, const uint8_t* data, size_t len)
{
    uint64_t salt = (key_kind == (uint8_t)HD_VAL_STR_REF) ? 0x5000000000000005ull : 0x6000000000000006ull;
    return hd_hash_bytes(data, len) ^ salt;
}

static int mds_eh_dval_eq_raw(hd_store_t* st, const void* pbase, uint32_t pid, hd_dval_t dv,
    uint8_t key_kind, const uint8_t* data, size_t len)
{
    uint8_t t = hd_dval_tag(dv);
    if (mds_eh_is_local(dv)) {
        if (t != key_kind)
            return 0;
        const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
        if (!mds_eh_local_valid(ph, pid, dv))
            return 0;
        uint32_t llen = hd_dval_ref_len(dv);
        if (llen != len)
            return 0;
        return len == 0u || memcmp((const uint8_t*)pbase + hd_dval_ref_off(dv), data, len) == 0;
    }
    if (key_kind == (uint8_t)HD_VAL_STR_REF) {
        if (t == (uint8_t)HD_VAL_STR_INLINE) {
            char tmp[15];
            size_t ilen = hd_dval_inline_str_bytes(dv, tmp);
            return ilen == len && (len == 0u || memcmp(tmp, data, len) == 0);
        }
        if (t != (uint8_t)HD_VAL_STR_REF)
            return 0;
    } else {
        if (t != (uint8_t)HD_VAL_BYTES_REF)
            return 0;
    }
    if (hd_dval_ref_len(dv) != len)
        return 0;
    if (len == 0u)
        return 1;
    // Fast zero-alloc single-chunk compare when possible
    if ((hd_dval_meta(dv) & HD_VAL_META_CHUNKED) == 0u) {
        uint32_t bpid = hd_dval_ref_part(dv);
        const void* bbase = NULL;
        if (hd_part_acquire_ro(st, bpid, &bbase) != HD_OK)
            return 0;
        const hd_palloc_hdr_t* ph = (const hd_palloc_hdr_t*)bbase;
        uint32_t ulen = 0u;
        const void* ptr = (ph->magic == HD_ALLOC_MAGIC && ph->part_size == hd_store_part_size(st))
            ? hd_palloc_ptr_const(bbase, hd_dval_ref_off(dv), &ulen)
            : NULL;
        int eq = (ptr && ulen == len && memcmp(ptr, data, len) == 0);
        hd_part_release_ro(st, bpid);
        return eq;
    }
    uint8_t* buf = NULL;
    size_t blen = 0u;
    if (hd_dval_read_payload(st, dv, &buf, &blen) != HD_OK)
        return 0;
    int eq = (blen == len && memcmp(buf, data, len) == 0);
    free(buf);
    return eq;
}

static int mds_eh_dval_eq_any(hd_store_t* st, const void* pbase, uint32_t pid, hd_dval_t stored, hd_dval_t query)
{
    if (!mds_eh_is_local(stored))
        return hd_dval_eq(st, stored, query);
    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
    if (!mds_eh_local_valid(ph, pid, stored))
        return 0;
    const uint8_t* sdata = (const uint8_t*)pbase + hd_dval_ref_off(stored);
    uint32_t slen = hd_dval_ref_len(stored);
    return mds_eh_dval_eq_raw(st, pbase, pid, query, hd_dval_tag(stored), sdata, slen);
}

static int mds_eh_part_find_slot(hd_store_t* st, const void* pbase, uint32_t pid,
    uint64_t h, hd_dval_t key, uint32_t* out_idx, uint32_t* out_ins)
{
    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
    uint32_t ng = ph->num_groups;
    uint32_t nslots = ng << 4;
    const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
    const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);
    uint8_t h2 = mds_eh_h2(h);
    uint32_t gi = mds_eh_group_start(h, ng);
    uint32_t first_del = HD_INVALID_ID;
    for (uint32_t step = 0u; step < ng; step++) {
        const uint8_t* gc = ctrl + (gi << 4);
        mds_eh_mask_t mm = mds_eh_match_byte(gc, h2);
        while (mm != 0u) {
            uint32_t bit = mds_eh_mask_first(mm);
            mm &= mm - 1u;
            uint32_t idx = (gi << 4) + bit;
            if (slots[idx].hash == h && mds_eh_dval_eq_any(st, pbase, pid, slots[idx].key, key)) {
                *out_idx = idx;
                return 1;
            }
        }
        if (out_ins && first_del == HD_INVALID_ID) {
            mds_eh_mask_t dm = mds_eh_match_byte(gc, MDS_EH_CTRL_DEL);
            if (dm != 0u)
                first_del = (gi << 4) + mds_eh_mask_first(dm);
        }
        mds_eh_mask_t em = mds_eh_match_byte(gc, MDS_EH_CTRL_EMPTY);
        if (em != 0u) {
            if (out_ins)
                *out_ins = (first_del != HD_INVALID_ID) ? first_del : ((gi << 4) + mds_eh_mask_first(em));
            return 0;
        }
        if (++gi == ng)
            gi = 0u;
    }
    if (out_ins)
        *out_ins = first_del;
    return 0;
}

static int mds_eh_part_find_raw(hd_store_t* st, const void* pbase, uint32_t pid,
    uint64_t h, uint8_t key_kind, const uint8_t* data, size_t len, uint32_t* out_idx, uint32_t* out_ins)
{
    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
    uint32_t ng = ph->num_groups;
    uint32_t nslots = ng << 4;
    const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
    const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);
    uint8_t h2 = mds_eh_h2(h);
    uint32_t gi = mds_eh_group_start(h, ng);
    uint32_t first_del = HD_INVALID_ID;
    for (uint32_t step = 0u; step < ng; step++) {
        const uint8_t* gc = ctrl + (gi << 4);
        mds_eh_mask_t mm = mds_eh_match_byte(gc, h2);
        while (mm != 0u) {
            uint32_t bit = mds_eh_mask_first(mm);
            mm &= mm - 1u;
            uint32_t idx = (gi << 4) + bit;
            if (slots[idx].hash == h) {
                hd_dval_t kd = slots[idx].key;
                if (__builtin_expect(hd_dval_meta(kd) == MDS_EH_LOCAL_FLAG && hd_dval_tag(kd) == key_kind, 1)) {
                    uint32_t kl = hd_dval_ref_len(kd);
                    uint32_t ko = hd_dval_ref_off(kd);
                    if (kl == len && ko >= ph->arena_off && ko <= ph->part_end && kl <= ph->part_end - ko
                        && (len == 0u || memcmp((const uint8_t*)pbase + ko, data, len) == 0)) {
                        *out_idx = idx;
                        return 1;
                    }
                } else if (mds_eh_dval_eq_raw(st, pbase, pid, kd, key_kind, data, len)) {
                    *out_idx = idx;
                    return 1;
                }
            }
        }
        if (out_ins && first_del == HD_INVALID_ID) {
            mds_eh_mask_t dm = mds_eh_match_byte(gc, MDS_EH_CTRL_DEL);
            if (dm != 0u)
                first_del = (gi << 4) + mds_eh_mask_first(dm);
        }
        mds_eh_mask_t em = mds_eh_match_byte(gc, MDS_EH_CTRL_EMPTY);
        if (em != 0u) {
            if (out_ins)
                *out_ins = (first_del != HD_INVALID_ID) ? first_del : ((gi << 4) + mds_eh_mask_first(em));
            return 0;
        }
        if (++gi == ng)
            gi = 0u;
    }
    if (out_ins)
        *out_ins = first_del;
    return 0;
}

static inline void mds_eh_part_write_slot(void* pbase, uint32_t idx, uint64_t h, hd_dval_t key, hd_dval_t val)
{
    mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
    uint32_t nslots = ph->num_groups << 4;
    uint8_t* ctrl = mds_eh_ctrl(pbase);
    mds_eh_slot_t* slots = mds_eh_slots(pbase, nslots);
    if (ctrl[idx] == MDS_EH_CTRL_DEL && ph->tombstones > 0u)
        ph->tombstones--;
    ctrl[idx] = mds_eh_h2(h);
    slots[idx].hash = h;
    slots[idx].key = key;
    slots[idx].val = val;
    ph->count++;
}

static int mds_eh_part_insert_slot(void* pbase, uint64_t h, hd_dval_t key, hd_dval_t val)
{
    mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
    uint32_t ng = ph->num_groups;
    uint32_t nslots = ng << 4;
    uint8_t* ctrl = mds_eh_ctrl(pbase);
    mds_eh_slot_t* slots = mds_eh_slots(pbase, nslots);
    uint8_t h2 = mds_eh_h2(h);
    uint32_t gi = mds_eh_group_start(h, ng);
    uint32_t first_del = HD_INVALID_ID;
    for (uint32_t step = 0u; step < ng; step++) {
        uint8_t* gc = ctrl + (gi << 4);
        if (first_del == HD_INVALID_ID) {
            mds_eh_mask_t dm = mds_eh_match_byte(gc, MDS_EH_CTRL_DEL);
            if (dm != 0u)
                first_del = (gi << 4) + mds_eh_mask_first(dm);
        }
        mds_eh_mask_t em = mds_eh_match_byte(gc, MDS_EH_CTRL_EMPTY);
        if (em != 0u) {
            uint32_t idx = (first_del != HD_INVALID_ID)
                ? first_del
                : ((gi << 4) + mds_eh_mask_first(em));
            if (first_del != HD_INVALID_ID && ph->tombstones > 0u)
                ph->tombstones--;
            ctrl[idx] = h2;
            slots[idx].hash = h;
            slots[idx].key = key;
            slots[idx].val = val;
            ph->count++;
            return HD_OK;
        }
        if (++gi == ng)
            gi = 0u;
    }
    if (first_del != HD_INVALID_ID) {
        if (ph->tombstones > 0u)
            ph->tombstones--;
        ctrl[first_del] = h2;
        slots[first_del].hash = h;
        slots[first_del].key = key;
        slots[first_del].val = val;
        ph->count++;
        return HD_OK;
    }
    return HD_ERR_FULL;
}

// Extract all live entries & local inline bytes from a bucket for rehash, grow, split, or merge
static int mds_eh_extract_bucket(const void* pbase, uint32_t pid, mds_eh_saved_t** out_items,
    uint32_t* out_n, uint8_t** out_abuf, size_t* out_alen)
{
    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
    uint32_t cnt = ph->count;
    *out_items = NULL;
    *out_n = 0u;
    *out_abuf = NULL;
    *out_alen = 0u;
    if (cnt == 0u)
        return HD_OK;
    uint32_t nslots = ph->num_groups << 4;
    const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
    const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);

    mds_eh_saved_t* items = (mds_eh_saved_t*)calloc((size_t)cnt, sizeof(mds_eh_saved_t));
    if (!items)
        return HD_ERR_OOM;
    size_t max_ab = (size_t)(ph->part_end - ph->arena_off);
    uint8_t* abuf = max_ab ? (uint8_t*)malloc(max_ab) : NULL;
    if (max_ab && !abuf) {
        free(items);
        return HD_ERR_OOM;
    }
    uint32_t n = 0u;
    size_t ap = 0u;
    for (uint32_t i = 0u; i < nslots; i++) {
        if ((ctrl[i] & 0x80u) != 0u)
            continue;
        if (n >= cnt) {
            free(items);
            free(abuf);
            return HD_ERR_CORRUPT;
        }
        mds_eh_saved_t* s = &items[n];
        s->hash = slots[i].hash;
        s->key = slots[i].key;
        s->val = slots[i].val;
        if (mds_eh_is_local(s->key)) {
            if (!mds_eh_local_valid(ph, pid, s->key)) {
                free(items);
                free(abuf);
                return HD_ERR_CORRUPT;
            }
            uint32_t kl = hd_dval_ref_len(s->key);
            if (ap + kl > max_ab) {
                free(items);
                free(abuf);
                return HD_ERR_CORRUPT;
            }
            if (kl > 0u)
                memcpy(abuf + ap, (const uint8_t*)pbase + hd_dval_ref_off(s->key), kl);
            s->klocal = 1u;
            s->ktag = hd_dval_tag(s->key);
            s->klen = kl;
            s->koff = ap;
            ap += kl;
        }
        if (mds_eh_is_local(s->val)) {
            if (!mds_eh_local_valid(ph, pid, s->val)) {
                free(items);
                free(abuf);
                return HD_ERR_CORRUPT;
            }
            uint32_t vl = hd_dval_ref_len(s->val);
            if (ap + vl > max_ab) {
                free(items);
                free(abuf);
                return HD_ERR_CORRUPT;
            }
            if (vl > 0u)
                memcpy(abuf + ap, (const uint8_t*)pbase + hd_dval_ref_off(s->val), vl);
            s->vlocal = 1u;
            s->vtag = hd_dval_tag(s->val);
            s->vlen = vl;
            s->voff = ap;
            ap += vl;
        }
        n++;
    }
    if (n != cnt) {
        free(items);
        free(abuf);
        return HD_ERR_CORRUPT;
    }
    *out_items = items;
    *out_n = n;
    *out_abuf = abuf;
    *out_alen = ap;
    return HD_OK;
}

static int mds_eh_insert_saved(hd_store_t* st, uint32_t pid, void* pbase,
    const mds_eh_saved_t* s, const uint8_t* abuf)
{
    hd_dval_t k = s->key;
    hd_dval_t v = s->val;
    int k_ext_new = 0;
    if (s->klocal) {
        uint32_t off = 0u;
        if (mds_eh_arena_alloc(pbase, abuf + s->koff, s->klen, &off)) {
            k = mds_eh_make_local(s->ktag, pid, off, s->klen);
        } else {
            int rc = (s->ktag == (uint8_t)HD_VAL_STR_REF)
                ? hd_dval_make_str(st, &mds_eh_smeta(st)->active_blob_part, (const char*)(abuf + s->koff), s->klen, &k)
                : hd_dval_make_bytes(st, &mds_eh_smeta(st)->active_blob_part, abuf + s->koff, s->klen, &k);
            if (rc != HD_OK)
                return rc;
            k_ext_new = 1;
        }
    }
    int v_ext_new = 0;
    if (s->vlocal) {
        uint32_t off = 0u;
        if (mds_eh_arena_alloc(pbase, abuf + s->voff, s->vlen, &off)) {
            v = mds_eh_make_local(s->vtag, pid, off, s->vlen);
        } else {
            int rc = (s->vtag == (uint8_t)HD_VAL_STR_REF)
                ? hd_dval_make_str(st, &mds_eh_smeta(st)->active_blob_part, (const char*)(abuf + s->voff), s->vlen, &v)
                : hd_dval_make_bytes(st, &mds_eh_smeta(st)->active_blob_part, abuf + s->voff, s->vlen, &v);
            if (rc != HD_OK) {
                if (k_ext_new)
                    mds_eh_release_ext(st, k);
                return rc;
            }
            v_ext_new = 1;
        }
    }
    int rc = mds_eh_part_insert_slot(pbase, s->hash, k, v);
    if (rc != HD_OK) {
        if (k_ext_new)
            mds_eh_release_ext(st, k);
        if (v_ext_new)
            mds_eh_release_ext(st, v);
    }
    return rc;
}

static int mds_eh_rehash_part_resize(hd_store_t* st, uint32_t pid, void* pbase, uint32_t new_end)
{
    mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
    uint32_t ld = ph->local_depth;
    uint64_t pfx = ph->hash_prefix;
    uint32_t bslot = ph->bloom_slot;
    if (ph->count == 0u) {
        mds_eh_init_part_buf(st, pid, pbase, new_end, ld, pfx, bslot);
        hd_part_set_used(st, pid, new_end);
        return HD_OK;
    }
    mds_eh_saved_t* items = NULL;
    uint32_t n = 0u;
    uint8_t* abuf = NULL;
    size_t alen = 0u;
    int rc = mds_eh_extract_bucket(pbase, pid, &items, &n, &abuf, &alen);
    if (rc != HD_OK)
        return rc;
    // Stage into temporary buffer before overwriting pbase so failures never lose items
    uint8_t* stage = (uint8_t*)malloc(new_end);
    if (!stage) {
        free(items);
        free(abuf);
        return HD_ERR_OOM;
    }
    mds_eh_init_part_buf(st, pid, stage, new_end, ld, pfx, bslot);
    uint64_t b64 = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        rc = mds_eh_insert_saved(st, pid, stage, &items[i], abuf);
        if (rc != HD_OK)
            break;
        b64 |= hd_bloom64_mask(items[i].hash);
    }
    if (rc == HD_OK) {
        mds_eh_dhdr(stage)->bloom64 = b64;
        memcpy(pbase, stage, new_end);
        hd_part_set_used(st, pid, new_end);
    }
    free(stage);
    free(items);
    free(abuf);
    return rc;
}

static void mds_eh_rebuild_part_bloom(const void* pbase, uint8_t* bloom, uint64_t* out_b64)
{
    memset(bloom, 0, MDS_EH_BLOOM_BYTES);
    uint64_t b64 = 0u;
    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
    uint32_t nslots = ph->num_groups << 4;
    const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
    const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);
    for (uint32_t i = 0u; i < nslots; i++) {
        if ((ctrl[i] & 0x80u) == 0u) {
            uint64_t h = slots[i].hash;
            (void)mds_eh_bloom_add(bloom, h, NULL);
            b64 |= hd_bloom64_mask(h);
        }
    }
    *out_b64 = b64;
}

static void mds_eh_sync_part_meta(hd_store_t* st, uint32_t pid, void* pbase, uint64_t b64, int set_b64)
{
    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
    hd_dpart_hdr_t* dh = mds_eh_dhdr(pbase);
    dh->item_count = ph->count;
    dh->used_bytes = ph->part_end;
    dh->key_lo = ph->hash_prefix;
    dh->key_hi = ph->local_depth;
    if (set_b64)
        dh->bloom64 = b64;
    hd_part_entry_t* pe = hd_store_part_entry(st, pid);
    // Avoid cache_mu mutex lock on steady-state writes when pe->used_bytes already covers part_end
    if (__builtin_expect(!pe || ph->part_end > pe->used_bytes, 0))
        hd_part_set_used(st, pid, ph->part_end);
    if (pe) {
        pe->item_count = ph->count;
        pe->key_lo = ph->hash_prefix;
        pe->key_hi = ph->local_depth;
        if (set_b64)
            pe->bloom64 = b64;
        pe->flags |= HD_PART_HAS_BLOOM;
        hd_store_mark_part_meta_dirty(st, pid);
    }
}

// Single-partition extendible hash split: splits ONLY pid into pid + sibling pid1
static int mds_eh_split_part(hd_store_t* st, uint32_t pid)
{
    uint32_t psize = hd_store_part_size(st);
    void* p0 = NULL;
    int rc = hd_part_acquire_rw(st, pid, &p0);
    if (rc != HD_OK)
        return rc;
    if (!mds_eh_part_valid(st, pid, p0)) {
        hd_part_release_rw(st, pid, 0);
        return HD_ERR_CORRUPT;
    }

    mds_eh_part_hdr_t* ph0 = mds_eh_phdr(p0);
    uint32_t old_ld = ph0->local_depth;
    if (old_ld >= 24u) {
        hd_part_release_rw(st, pid, 0);
        return HD_ERR_FULL;
    }
    uint32_t new_ld = old_ld + 1u;
    uint32_t cur_end = ph0->part_end;
    uint32_t bslot0 = ph0->bloom_slot;
    uint64_t old_pfx = ph0->hash_prefix;

    mds_eh_rt_t rt;
    rc = mds_eh_rt_get(st, &rt);
    if (rc != HD_OK) {
        hd_part_release_rw(st, pid, 0);
        return rc;
    }
    uint32_t old_gd = rt.hdr->global_depth;
    if (old_ld > old_gd) {
        hd_part_release_rw(st, pid, 0);
        return HD_ERR_CORRUPT;
    }
    uint32_t need_gd = (new_ld > old_gd) ? new_ld : old_gd;
    uint32_t need_dir = 1u << need_gd;
    uint64_t pfx0 = old_pfx << 1;
    uint64_t pfx1 = pfx0 | 1ull;
    uint32_t span = 1u << (need_gd - new_ld);
    uint64_t start1_64 = pfx1 << (need_gd - new_ld);
    if (start1_64 >= need_dir || span > need_dir - (uint32_t)start1_64) {
        hd_part_release_rw(st, pid, 0);
        return HD_ERR_CORRUPT;
    }

    mds_eh_saved_t* saved = NULL;
    uint32_t n = 0u;
    uint8_t* abuf = NULL;
    size_t alen = 0u;
    rc = mds_eh_extract_bucket(p0, pid, &saved, &n, &abuf, &alen);
    if (rc != HD_OK) {
        hd_part_release_rw(st, pid, 0);
        return rc;
    }

    uint32_t split_end = cur_end;
    if (split_end > psize)
        split_end = psize;
    uint8_t* stg0 = (uint8_t*)malloc(split_end);
    if (!stg0) {
        free(saved);
        free(abuf);
        hd_part_release_rw(st, pid, 0);
        return HD_ERR_OOM;
    }

    uint32_t new_bslot = rt.hdr->bloom_count;
    rc = mds_eh_rt_ensure(st, need_dir, new_bslot + 1u);
    if (rc != HD_OK) {
        free(stg0);
        free(saved);
        free(abuf);
        hd_part_release_rw(st, pid, 0);
        return rc;
    }
    rc = mds_eh_rt_get(st, &rt);
    if (rc != HD_OK) {
        free(stg0);
        free(saved);
        free(abuf);
        hd_part_release_rw(st, pid, 0);
        return rc;
    }

    uint32_t pid1 = HD_INVALID_ID;
    rc = hd_part_alloc(st, HD_PART_ACTIVE | HD_PART_HAS_BLOOM, &pid1);
    if (rc != HD_OK) {
        free(stg0);
        free(saved);
        free(abuf);
        hd_part_release_rw(st, pid, 0);
        return rc;
    }
    void* p1 = NULL;
    rc = hd_part_acquire_rw(st, pid1, &p1);
    if (rc != HD_OK) {
        free(stg0);
        free(saved);
        free(abuf);
        (void)hd_part_free(st, pid1);
        hd_part_release_rw(st, pid, 0);
        return rc;
    }

    mds_eh_init_part_buf(st, pid, stg0, split_end, new_ld, pfx0, bslot0);
    mds_eh_init_part_buf(st, pid1, p1, split_end, new_ld, pfx1, new_bslot);

    uint64_t bit_mask = 1ull << (64u - new_ld);
    for (uint32_t i = 0u; i < n && rc == HD_OK; i++) {
        if ((saved[i].hash & bit_mask) == 0u)
            rc = mds_eh_insert_saved(st, pid, stg0, &saved[i], abuf);
        else
            rc = mds_eh_insert_saved(st, pid1, p1, &saved[i], abuf);
    }
    free(saved);
    free(abuf);
    if (rc != HD_OK) {
        free(stg0);
        hd_part_release_rw(st, pid1, 0);
        (void)hd_part_free(st, pid1);
        hd_part_release_rw(st, pid, 0);
        return rc;
    }

    memcpy(p0, stg0, split_end);
    free(stg0);

    if (new_ld > old_gd) {
        uint32_t old_n = 1u << old_gd;
        for (uint32_t i = old_n; i > 0u; i--) {
            uint32_t vp = rt.dir_pids[i - 1u];
            uint32_t vb = rt.dir_bslots[i - 1u];
            rt.dir_pids[(i - 1u) * 2u] = vp;
            rt.dir_pids[(i - 1u) * 2u + 1u] = vp;
            rt.dir_bslots[(i - 1u) * 2u] = vb;
            rt.dir_bslots[(i - 1u) * 2u + 1u] = vb;
        }
        rt.hdr->global_depth = new_ld;
        mds_eh_smeta(st)->global_depth = new_ld;
    }
    rt.hdr->bloom_count = new_bslot + 1u;

    uint32_t start1 = (uint32_t)start1_64;
    for (uint32_t i = 0u; i < span; i++) {
        rt.dir_pids[start1 + i] = pid1;
        rt.dir_bslots[start1 + i] = new_bslot;
    }

    uint64_t b0 = 0u, b1 = 0u;
    mds_eh_rebuild_part_bloom(p0, rt.blooms + (size_t)bslot0 * MDS_EH_BLOOM_BYTES, &b0);
    mds_eh_rebuild_part_bloom(p1, rt.blooms + (size_t)new_bslot * MDS_EH_BLOOM_BYTES, &b1);
    mds_eh_sync_part_meta(st, pid, p0, b0, 1);
    mds_eh_sync_part_meta(st, pid1, p1, b1, 1);

    hd_store_mark_routing_dirty(st, 0u, rt.off_blooms);
    hd_store_mark_routing_dirty(st, rt.off_blooms + (size_t)bslot0 * MDS_EH_BLOOM_BYTES, MDS_EH_BLOOM_BYTES);
    hd_store_mark_routing_dirty(st, rt.off_blooms + (size_t)new_bslot * MDS_EH_BLOOM_BYTES, MDS_EH_BLOOM_BYTES);
    hd_store_mark_meta_dirty(st);
    hd_part_release_rw(st, pid1, 1);
    hd_part_release_rw(st, pid, 1);
    return HD_OK;
}

int mds_ehash_init(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    if (sm->magic == MDS_EH_MAGIC)
        return HD_OK;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;

    uint32_t pid = HD_INVALID_ID;
    int rc = hd_part_alloc(st, HD_PART_ACTIVE | HD_PART_HAS_BLOOM, &pid);
    if (rc != HD_OK)
        return rc;
    void* p0 = NULL;
    rc = hd_part_acquire_rw(st, pid, &p0);
    if (rc != HD_OK) {
        (void)hd_part_free(st, pid);
        return rc;
    }
    mds_eh_init_part_buf(st, pid, p0, HD_MIN_PART_SIZE, 0u, 0u, 0u);
    mds_eh_sync_part_meta(st, pid, p0, 0u, 1);
    hd_part_release_rw(st, pid, 1);

    mds_eh_rt_t lay;
    rc = mds_eh_rt_layout(4u, 4u, &lay);
    if (rc != HD_OK) {
        (void)hd_part_free(st, pid);
        return rc;
    }
    rc = hd_store_routing_resize(st, lay.total_bytes);
    if (rc != HD_OK) {
        (void)hd_part_free(st, pid);
        return rc;
    }
    void* rbase = hd_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_eh_rt_hdr_t* rh = (mds_eh_rt_hdr_t*)rbase;
    rh->magic = MDS_EH_RT_MAGIC;
    rh->global_depth = 0u;
    rh->bloom_count = 1u;
    rh->bloom_cap = 4u;
    rh->dir_cap = 4u;
    mds_eh_rt_t rt;
    rc = mds_eh_rt_bind(rbase, lay.total_bytes, &rt);
    if (rc != HD_OK) {
        (void)hd_part_free(st, pid);
        return rc;
    }
    rt.dir_pids[0] = pid;
    rt.dir_bslots[0] = 0u;
    hd_store_mark_routing_dirty(st, 0u, lay.total_bytes);

    sm = mds_eh_smeta(st);
    sm->magic = MDS_EH_MAGIC;
    sm->global_depth = 0u;
    sm->size = 0u;
    sm->active_blob_part = HD_INVALID_ID;
    sm->flags = 0u;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_ehash_validate_open(const hd_store_t* st)
{
    if (!st)
        return HD_ERR_CORRUPT;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->magic != MDS_EH_MAGIC || sm->global_depth > 24u || sm->flags != 0u)
        return HD_ERR_CORRUPT;
    mds_eh_rt_t rt;
    if (mds_eh_rt_get_const(st, &rt) != HD_OK || rt.hdr->global_depth != sm->global_depth)
        return HD_ERR_CORRUPT;
    uint32_t dir_len = 1u << sm->global_depth;
    uint32_t pcnt = hd_store_part_count(st);
    if (sm->active_blob_part != HD_INVALID_ID && sm->active_blob_part >= pcnt)
        return HD_ERR_CORRUPT;
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return HD_ERR_OOM;
    uint64_t total_items = 0u;
    for (uint32_t i = 0u; i < dir_len; i++) {
        uint32_t pid = rt.dir_pids[i];
        uint32_t bs = rt.dir_bslots[i];
        if (pid >= pcnt || pid == sm->active_blob_part || bs >= rt.hdr->bloom_count) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
        const hd_part_entry_t* pe = hd_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & HD_PART_FREE) != 0u) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
        if (i > 0u && pid == rt.dir_pids[i - 1u]) {
            if (bs != rt.dir_bslots[i - 1u]) {
                free(seen);
                return HD_ERR_CORRUPT;
            }
            continue;
        }
        if (seen[pid]) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        total_items += pe->item_count;
    }
    free(seen);
    return (total_items == sm->size) ? HD_OK : HD_ERR_CORRUPT;
}

uint64_t mds_ehash_size(const hd_store_t* st)
{
    return st ? mds_eh_smeta_const(st)->size : 0u;
}

uint32_t* mds_ehash_blob_part_ptr(hd_store_t* st)
{
    return &mds_eh_smeta(st)->active_blob_part;
}

int mds_ehash_get(hd_store_t* st, hd_dval_t key, hd_dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return HD_ERR_INVALID;
    *out_found = 0;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->size == 0u)
        return HD_OK;

    uint64_t h = hd_dval_hash(st, key);
    mds_eh_rt_t rt;
    int rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;
    uint32_t di = mds_eh_dir_idx(h, rt.hdr->global_depth);
    uint32_t pid = rt.dir_pids[di];
    uint32_t bs = rt.dir_bslots[di];
    if (!mds_eh_bloom_may(rt.blooms + (size_t)bs * MDS_EH_BLOOM_BYTES, h))
        return HD_OK;

    const void* pbase = NULL;
    rc = hd_part_acquire_ro(st, pid, &pbase);
    if (rc != HD_OK)
        return rc;
    if (!mds_eh_part_fast_ok(st, pid, pbase)) {
        hd_part_release_ro(st, pid);
        return HD_ERR_CORRUPT;
    }
    uint32_t idx = 0u;
    if (mds_eh_part_find_slot(st, pbase, pid, h, key, &idx, NULL)) {
        const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
        hd_dval_t v = mds_eh_slots_const(pbase, ph->num_groups << 4)[idx].val;
        if (out_val && mds_eh_is_local(v)) {
            hd_part_release_ro(st, pid);
            return HD_ERR_INVALID;
        }
        if (out_val)
            *out_val = v;
        *out_found = 1;
    }
    hd_part_release_ro(st, pid);
    return HD_OK;
}

int mds_ehash_set(hd_store_t* st, hd_dval_t key, hd_dval_t val, int* out_replaced)
{
    if (!st)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    if (out_replaced)
        *out_replaced = 0;

    uint32_t psize = hd_store_part_size(st);
    uint64_t h = hd_dval_hash(st, key);
    for (int attempt = 0; attempt < 32; attempt++) {
        mds_eh_rt_t rt;
        int rc = mds_eh_rt_get(st, &rt);
        if (rc != HD_OK)
            return rc;
        uint32_t di = mds_eh_dir_idx(h, rt.hdr->global_depth);
        uint32_t pid = rt.dir_pids[di];
        uint32_t bs = rt.dir_bslots[di];

        void* pbase = NULL;
        rc = hd_part_acquire_rw(st, pid, &pbase);
        if (rc != HD_OK)
            return rc;
        if (!mds_eh_part_fast_ok(st, pid, pbase)) {
            hd_part_release_rw(st, pid, 0);
            return HD_ERR_CORRUPT;
        }

        mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
        uint32_t nslots = ph->num_groups << 4;
        uint32_t idx = 0u;
        uint32_t ins_idx = HD_INVALID_ID;
        if (mds_eh_part_find_slot(st, pbase, pid, h, key, &idx, &ins_idx)) {
            mds_eh_slot_t* slots = mds_eh_slots(pbase, nslots);
            if (out_replaced)
                *out_replaced = 1;
            int same_val = (!hd_dval_is_ref(slots[idx].val) && !hd_dval_is_ref(val))
                ? (slots[idx].val.lo == val.lo && slots[idx].val.hi == val.hi)
                : (!mds_eh_is_local(slots[idx].val) && hd_dval_eq(st, slots[idx].val, val));
            if (same_val) {
                int rel_v = (mds_eh_is_ext_ref(val) && (val.lo != slots[idx].val.lo || val.hi != slots[idx].val.hi));
                int rel_k = (mds_eh_is_ext_ref(key) && (key.lo != slots[idx].key.lo || key.hi != slots[idx].key.hi));
                hd_part_release_rw(st, pid, 0);
                if (rel_v)
                    mds_eh_release_ext(st, val);
                if (rel_k)
                    mds_eh_release_ext(st, key);
                return HD_OK;
            }
            hd_dval_t old_val = slots[idx].val;
            hd_dval_t old_key = slots[idx].key;
            if (mds_eh_is_local(old_val))
                ph->arena_dead += hd_dval_ref_len(old_val);
            slots[idx].val = val;
            hd_part_release_rw(st, pid, 1);
            if (mds_eh_is_ext_ref(old_val))
                mds_eh_release_ext(st, old_val);
            if (mds_eh_is_ext_ref(key) && (key.lo != old_key.lo || key.hi != old_key.hi))
                mds_eh_release_ext(st, key);
            return HD_OK;
        }

        uint32_t cap = mds_eh_part_cap(ph->num_groups);
        int rehashed = 0;
        if (ph->count + ph->tombstones >= cap) {
            if (ph->tombstones > ph->count / 4u && ph->count < cap) {
                rc = mds_eh_rehash_part_resize(st, pid, pbase, ph->part_end);
                if (rc != HD_OK) {
                    hd_part_release_rw(st, pid, 0);
                    return rc;
                }
                rehashed = 1;
                ins_idx = HD_INVALID_ID;
            } else if (ph->part_end < psize) {
                uint32_t ne = ph->part_end << 1;
                if (ne > psize)
                    ne = psize;
                rc = mds_eh_rehash_part_resize(st, pid, pbase, ne);
                if (rc != HD_OK) {
                    hd_part_release_rw(st, pid, 0);
                    return rc;
                }
                rehashed = 1;
                ins_idx = HD_INVALID_ID;
            } else {
                hd_part_release_rw(st, pid, 0);
                rc = mds_eh_split_part(st, pid);
                if (rc != HD_OK)
                    return rc;
                continue;
            }
        }

        if (ins_idx != HD_INVALID_ID) {
            mds_eh_part_write_slot(pbase, ins_idx, h, key, val);
        } else {
            rc = mds_eh_part_insert_slot(pbase, h, key, val);
            if (rc != HD_OK) {
                hd_part_release_rw(st, pid, rehashed);
                rc = mds_eh_split_part(st, pid);
                if (rc != HD_OK)
                    return rc;
                continue;
            }
        }
        uint64_t b64 = mds_eh_dhdr(pbase)->bloom64 | hd_bloom64_mask(h);
        mds_eh_sync_part_meta(st, pid, pbase, b64, 1);
        hd_part_release_rw(st, pid, 1);

        int bchg = 0;
        size_t boff = mds_eh_bloom_add(rt.blooms + (size_t)bs * MDS_EH_BLOOM_BYTES, h, &bchg);
        if (bchg)
            hd_store_mark_routing_dirty(st, rt.off_blooms + (size_t)bs * MDS_EH_BLOOM_BYTES + boff, 64u);
        mds_eh_smeta(st)->size++;
        return HD_OK;
    }
    return HD_ERR_FULL;
}

int mds_ehash_del(hd_store_t* st, hd_dval_t key, int* out_existed)
{
    if (!st)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    if (out_existed)
        *out_existed = 0;

    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    if (sm->size == 0u)
        return HD_OK;

    uint64_t h = hd_dval_hash(st, key);
    mds_eh_rt_t rt;
    int rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;
    uint32_t di = mds_eh_dir_idx(h, rt.hdr->global_depth);
    uint32_t pid = rt.dir_pids[di];
    uint32_t bs = rt.dir_bslots[di];
    if (!mds_eh_bloom_may(rt.blooms + (size_t)bs * MDS_EH_BLOOM_BYTES, h))
        return HD_OK;

    void* pbase = NULL;
    rc = hd_part_acquire_rw(st, pid, &pbase);
    if (rc != HD_OK)
        return rc;
    if (!mds_eh_part_fast_ok(st, pid, pbase)) {
        hd_part_release_rw(st, pid, 0);
        return HD_ERR_CORRUPT;
    }

    uint32_t idx = 0u;
    if (!mds_eh_part_find_slot(st, pbase, pid, h, key, &idx, NULL)) {
        hd_part_release_rw(st, pid, 0);
        return HD_OK;
    }

    mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
    uint32_t nslots = ph->num_groups << 4;
    uint8_t* ctrl = mds_eh_ctrl(pbase);
    mds_eh_slot_t* slots = mds_eh_slots(pbase, nslots);
    hd_dval_t old_k = slots[idx].key;
    hd_dval_t old_v = slots[idx].val;
    if (mds_eh_is_local(old_k))
        ph->arena_dead += hd_dval_ref_len(old_k);
    if (mds_eh_is_local(old_v))
        ph->arena_dead += hd_dval_ref_len(old_v);
    ctrl[idx] = MDS_EH_CTRL_DEL;
    slots[idx].key = hd_dval_undef();
    slots[idx].val = hd_dval_undef();
    ph->count--;
    ph->tombstones++;
    mds_eh_sync_part_meta(st, pid, pbase, 0u, ph->count == 0u);
    hd_part_release_rw(st, pid, 1);

    if (sm->size > 0u)
        sm->size--;
    mds_eh_release_ext(st, old_k);
    mds_eh_release_ext(st, old_v);
    if (out_existed)
        *out_existed = 1;
    return HD_OK;
}

// Pin-safe clear: O(U) dedup & fixed-stack-batch external ref release (0 OOM leaks!)
int mds_ehash_clear(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;

    mds_eh_rt_t rt;
    uint32_t* upids = NULL;
    uint32_t un = 0u;
    if (mds_eh_rt_get_const(st, &rt) == HD_OK) {
        uint32_t dir_len = 1u << rt.hdr->global_depth;
        uint32_t pcnt = hd_store_part_count(st);
        uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
        upids = (uint32_t*)malloc((size_t)dir_len * sizeof(uint32_t));
        if ((pcnt && !seen) || !upids) {
            free(seen);
            free(upids);
            return HD_ERR_OOM;
        }
        for (uint32_t i = 0u; i < dir_len; i++) {
            uint32_t pid = rt.dir_pids[i];
            if (pid < pcnt && !seen[pid]) {
                seen[pid] = 1u;
                upids[un++] = pid;
            }
        }
        free(seen);
    }

    if (mds_eh_smeta_const(st)->size > 0u && upids) {
        hd_dval_t batch[256];
        for (uint32_t u = 0u; u < un; u++) {
            uint32_t pos = 0u;
            for (;;) {
                size_t nb = 0u;
                int more = 0;
                const void* pbase = NULL;
                if (hd_part_acquire_ro(st, upids[u], &pbase) != HD_OK)
                    break;
                if (mds_eh_part_valid(st, upids[u], pbase)) {
                    const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
                    uint32_t nslots = ph->num_groups << 4;
                    const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
                    const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);
                    for (; pos < nslots; pos++) {
                        if ((ctrl[pos] & 0x80u) != 0u)
                            continue;
                        if (mds_eh_is_ext_ref(slots[pos].key)) {
                            if (nb >= 254u) {
                                more = 1;
                                break;
                            }
                            batch[nb++] = slots[pos].key;
                        }
                        if (mds_eh_is_ext_ref(slots[pos].val))
                            batch[nb++] = slots[pos].val;
                    }
                }
                hd_part_release_ro(st, upids[u]);
                for (size_t r = 0u; r < nb; r++)
                    mds_eh_release_ext(st, batch[r]);
                if (!more)
                    break;
            }
        }
    }

    for (uint32_t u = 0u; u < un; u++)
        (void)hd_part_free(st, upids[u]);
    free(upids);
    hd_store_val_sweep(st, 0);

    size_t rb = 0u;
    void* rbase = hd_store_routing_ptr(st, &rb);
    if (rbase && rb >= sizeof(mds_eh_rt_hdr_t)) {
        memset(rbase, 0, sizeof(mds_eh_rt_hdr_t));
        hd_store_mark_routing_dirty(st, 0u, sizeof(mds_eh_rt_hdr_t));
    }
    memset(mds_eh_smeta(st), 0, sizeof(mds_ehash_smeta_t));
    return mds_ehash_init(st);
}

int mds_ehash_get_many(hd_store_t* st, const hd_dval_t* keys, size_t n, hd_dval_t* out_vals, uint8_t* out_found)
{
    if (!st || (!keys && n > 0u) || (!out_found && n > 0u))
        return HD_ERR_INVALID;
    if (n == 0u)
        return HD_OK;
    if (mds_eh_smeta_const(st)->size == 0u) {
        memset(out_found, 0, n);
        return HD_OK;
    }
    mds_eh_rt_t rt;
    int rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;

    uint32_t pf_ids[64];
    size_t pos = 0u;
    while (pos < n) {
        size_t chunk = n - pos;
        if (chunk > 64u)
            chunk = 64u;
        size_t pfn = 0u;
        for (size_t i = 0u; i < chunk; i++) {
            uint64_t h = hd_dval_hash(st, keys[pos + i]);
            uint32_t di = mds_eh_dir_idx(h, rt.hdr->global_depth);
            uint32_t bs = rt.dir_bslots[di];
            if (mds_eh_bloom_may(rt.blooms + (size_t)bs * MDS_EH_BLOOM_BYTES, h))
                pf_ids[pfn++] = rt.dir_pids[di];
        }
        if (pfn > 0u)
            hd_part_prefetch(st, pf_ids, pfn, 0);
        for (size_t i = 0u; i < chunk; i++) {
            int found = 0;
            hd_dval_t val = hd_dval_undef();
            rc = mds_ehash_get(st, keys[pos + i], &val, &found);
            if (rc != HD_OK)
                return rc;
            out_found[pos + i] = (uint8_t)found;
            if (out_vals)
                out_vals[pos + i] = val;
        }
        pos += chunk;
    }
    return HD_OK;
}

int mds_ehash_get_raw_val(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len,
    hd_dval_t* out_val, uint8_t* local_buf, size_t local_cap, size_t* out_local_len, uint8_t* out_local_tag, int* out_found)
{
    if (!st || !out_found || (!data && len > 0u))
        return HD_ERR_INVALID;
    *out_found = 0;
    if (out_local_len)
        *out_local_len = 0u;
    if (out_local_tag)
        *out_local_tag = 0u;
    if (out_val)
        *out_val = hd_dval_undef();
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->size == 0u)
        return HD_OK;

    uint64_t h = mds_eh_raw_hash(key_kind, data, len);
    mds_eh_rt_t rt;
    int rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;
    uint32_t di = mds_eh_dir_idx(h, rt.hdr->global_depth);
    uint32_t pid = rt.dir_pids[di];
    uint32_t bs = rt.dir_bslots[di];
    if (!mds_eh_bloom_may(rt.blooms + (size_t)bs * MDS_EH_BLOOM_BYTES, h))
        return HD_OK;

    const void* pbase = NULL;
    rc = hd_part_acquire_ro(st, pid, &pbase);
    if (rc != HD_OK)
        return rc;
    if (!mds_eh_part_fast_ok(st, pid, pbase)) {
        hd_part_release_ro(st, pid);
        return HD_ERR_CORRUPT;
    }
    uint32_t idx = 0u;
    if (mds_eh_part_find_raw(st, pbase, pid, h, key_kind, data, len, &idx, NULL)) {
        const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
        hd_dval_t v = mds_eh_slots_const(pbase, ph->num_groups << 4)[idx].val;
        if (mds_eh_is_local(v)) {
            if (!mds_eh_local_valid(ph, pid, v)) {
                hd_part_release_ro(st, pid);
                return HD_ERR_CORRUPT;
            }
            uint32_t vl = hd_dval_ref_len(v);
            if (local_buf && vl <= local_cap) {
                if (vl > 0u)
                    memcpy(local_buf, (const uint8_t*)pbase + hd_dval_ref_off(v), vl);
                if (out_local_len)
                    *out_local_len = vl;
                if (out_local_tag)
                    *out_local_tag = hd_dval_tag(v);
            } else if (out_val) {
                hd_part_release_ro(st, pid);
                return HD_ERR_INVALID;
            }
        } else if (out_val) {
            *out_val = v;
        }
        *out_found = 1;
    }
    hd_part_release_ro(st, pid);
    return HD_OK;
}

int mds_ehash_get_raw(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, hd_dval_t* out_val, int* out_found)
{
    return mds_ehash_get_raw_val(st, key_kind, data, len, out_val, NULL, 0u, NULL, NULL, out_found);
}

static int mds_eh_set_raw_impl(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len,
    int val_is_raw_str, const char* vstr, size_t vlen, hd_dval_t ext_val, int* out_replaced)
{
    if (!st || (!data && len > 0u) || (val_is_raw_str && !vstr && vlen > 0u))
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    if (out_replaced)
        *out_replaced = 0;

    uint32_t psize = hd_store_part_size(st);
    uint64_t h = mds_eh_raw_hash(key_kind, data, len);
    int k_inline_dval = (key_kind == (uint8_t)HD_VAL_STR_REF && len <= HD_VAL_INLINE_MAX);
    int k_local_ok = (!k_inline_dval && len <= MDS_EH_LOCAL_MAX);
    int v_inline_dval = (val_is_raw_str && vlen <= HD_VAL_INLINE_MAX);
    int v_local_ok = (val_is_raw_str && !v_inline_dval && vlen <= MDS_EH_LOCAL_MAX);
    int own_ext_val = 0;

    for (int attempt = 0; attempt < 32; attempt++) {
        mds_eh_rt_t rt;
        int rc = mds_eh_rt_get(st, &rt);
        if (rc != HD_OK) {
            if (own_ext_val)
                mds_eh_release_ext(st, ext_val);
            return rc;
        }
        uint32_t di = mds_eh_dir_idx(h, rt.hdr->global_depth);
        uint32_t pid = rt.dir_pids[di];
        uint32_t bs = rt.dir_bslots[di];

        void* pbase = NULL;
        rc = hd_part_acquire_rw(st, pid, &pbase);
        if (rc != HD_OK) {
            if (own_ext_val)
                mds_eh_release_ext(st, ext_val);
            return rc;
        }
        if (!mds_eh_part_fast_ok(st, pid, pbase)) {
            hd_part_release_rw(st, pid, 0);
            if (own_ext_val)
                mds_eh_release_ext(st, ext_val);
            return HD_ERR_CORRUPT;
        }

        mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
        uint32_t nslots = ph->num_groups << 4;
        uint32_t idx = 0u;
        uint32_t ins_idx = HD_INVALID_ID;
        if (mds_eh_part_find_raw(st, pbase, pid, h, key_kind, data, len, &idx, &ins_idx)) {
            mds_eh_slot_t* slots = mds_eh_slots(pbase, nslots);
            if (out_replaced)
                *out_replaced = 1;
            if (val_is_raw_str) {
                if (mds_eh_dval_eq_raw(st, pbase, pid, slots[idx].val, (uint8_t)HD_VAL_STR_REF,
                        (const uint8_t*)vstr, vlen)) {
                    hd_part_release_rw(st, pid, 0);
                    return HD_OK;
                }
                hd_dval_t new_v;
                if (v_inline_dval) {
                    new_v = hd_dval_make_inline_str(vstr, vlen);
                } else if (v_local_ok) {
                    uint32_t voff = 0u;
                    if (!mds_eh_arena_alloc(pbase, (const uint8_t*)vstr, vlen, &voff)) {
                        uint32_t send_u = mds_eh_slots_end(ph->num_groups);
                        uint32_t free_u = (ph->arena_off >= send_u) ? (ph->arena_off - send_u) : 0u;
                        if ((size_t)free_u + (size_t)ph->arena_dead >= vlen) {
                            rc = mds_eh_rehash_part_resize(st, pid, pbase, ph->part_end);
                            hd_part_release_rw(st, pid, rc == HD_OK);
                            if (rc != HD_OK)
                                return rc;
                            continue;
                        }
                        if (ph->part_end < psize) {
                            uint32_t ne = ph->part_end << 1;
                            if (ne > psize)
                                ne = psize;
                            rc = mds_eh_rehash_part_resize(st, pid, pbase, ne);
                            hd_part_release_rw(st, pid, rc == HD_OK);
                            if (rc != HD_OK)
                                return rc;
                            continue;
                        }
                        hd_part_release_rw(st, pid, 0);
                        rc = mds_eh_split_part(st, pid);
                        if (rc != HD_OK)
                            return rc;
                        continue;
                    }
                    new_v = mds_eh_make_local((uint8_t)HD_VAL_STR_REF, pid, voff, (uint32_t)vlen);
                } else {
                    hd_part_release_rw(st, pid, 0);
                    rc = hd_dval_make_str(st, &mds_eh_smeta(st)->active_blob_part, vstr, vlen, &ext_val);
                    if (rc != HD_OK)
                        return rc;
                    own_ext_val = 1;
                    val_is_raw_str = 0;
                    v_inline_dval = 0;
                    v_local_ok = 0;
                    continue;
                }
                hd_dval_t old_v = slots[idx].val;
                if (mds_eh_is_local(old_v))
                    ph->arena_dead += hd_dval_ref_len(old_v);
                slots[idx].val = new_v;
                hd_part_release_rw(st, pid, 1);
                mds_eh_release_ext(st, old_v);
                return HD_OK;
            }
            int same_val = (!hd_dval_is_ref(slots[idx].val) && !hd_dval_is_ref(ext_val))
                ? (slots[idx].val.lo == ext_val.lo && slots[idx].val.hi == ext_val.hi)
                : (!mds_eh_is_local(slots[idx].val) && hd_dval_eq(st, slots[idx].val, ext_val));
            if (same_val) {
                int rel_new = (mds_eh_is_ext_ref(ext_val)
                    && (ext_val.lo != slots[idx].val.lo || ext_val.hi != slots[idx].val.hi));
                hd_part_release_rw(st, pid, 0);
                if (rel_new)
                    mds_eh_release_ext(st, ext_val);
                return HD_OK;
            }
            hd_dval_t old_val = slots[idx].val;
            if (mds_eh_is_local(old_val))
                ph->arena_dead += hd_dval_ref_len(old_val);
            slots[idx].val = ext_val;
            hd_part_release_rw(st, pid, 1);
            mds_eh_release_ext(st, old_val);
            return HD_OK;
        }

        // Check slot load AND inline arena headroom before allocating
        size_t need_arena = (k_local_ok ? len : 0u) + (v_local_ok ? vlen : 0u);
        uint32_t send = mds_eh_slots_end(ph->num_groups);
        uint32_t free_arena = (ph->arena_off >= send) ? (ph->arena_off - send) : 0u;
        uint32_t cap = mds_eh_part_cap(ph->num_groups);
        int need_slots = (ph->count + ph->tombstones >= cap);
        int need_bytes = (need_arena > free_arena);
        int rehashed = 0;

        if (need_slots || need_bytes) {
            int can_rehash_slots = !need_slots || (ph->tombstones > ph->count / 4u && ph->count < cap);
            int can_rehash_bytes = !need_bytes || ((size_t)free_arena + (size_t)ph->arena_dead >= need_arena + 256u);
            if (can_rehash_slots && can_rehash_bytes) {
                rc = mds_eh_rehash_part_resize(st, pid, pbase, ph->part_end);
                if (rc != HD_OK) {
                    hd_part_release_rw(st, pid, 0);
                    if (own_ext_val)
                        mds_eh_release_ext(st, ext_val);
                    return rc;
                }
                rehashed = 1;
                ins_idx = HD_INVALID_ID;
            } else if (ph->part_end < psize) {
                uint32_t ne = ph->part_end << 1;
                if (ne > psize)
                    ne = psize;
                rc = mds_eh_rehash_part_resize(st, pid, pbase, ne);
                if (rc != HD_OK) {
                    hd_part_release_rw(st, pid, 0);
                    if (own_ext_val)
                        mds_eh_release_ext(st, ext_val);
                    return rc;
                }
                rehashed = 1;
                ins_idx = HD_INVALID_ID;
            } else {
                hd_part_release_rw(st, pid, 0);
                rc = mds_eh_split_part(st, pid);
                if (rc != HD_OK) {
                    if (own_ext_val)
                        mds_eh_release_ext(st, ext_val);
                    return rc;
                }
                continue;
            }
        }

        // Fast 1-partition-touch path when key & val are both inline/local/pre-built!
        if ((k_inline_dval || k_local_ok) && (!val_is_raw_str || v_inline_dval || v_local_ok)) {
            hd_dval_t key_dv;
            if (k_inline_dval) {
                key_dv = hd_dval_make_inline_str((const char*)data, len);
            } else {
                uint32_t koff = 0u;
                if (!mds_eh_arena_alloc(pbase, data, len, &koff)) {
                    hd_part_release_rw(st, pid, rehashed);
                    rc = mds_eh_split_part(st, pid);
                    if (rc != HD_OK) {
                        if (own_ext_val)
                            mds_eh_release_ext(st, ext_val);
                        return rc;
                    }
                    continue;
                }
                key_dv = mds_eh_make_local(key_kind, pid, koff, (uint32_t)len);
            }
            hd_dval_t val_dv = ext_val;
            if (val_is_raw_str) {
                if (v_inline_dval) {
                    val_dv = hd_dval_make_inline_str(vstr, vlen);
                } else {
                    uint32_t voff = 0u;
                    if (!mds_eh_arena_alloc(pbase, (const uint8_t*)vstr, vlen, &voff)) {
                        if (k_local_ok)
                            ph->arena_dead += (uint32_t)len;
                        hd_part_release_rw(st, pid, 1);
                        rc = mds_eh_split_part(st, pid);
                        if (rc != HD_OK) {
                            if (own_ext_val)
                                mds_eh_release_ext(st, ext_val);
                            return rc;
                        }
                        continue;
                    }
                    val_dv = mds_eh_make_local((uint8_t)HD_VAL_STR_REF, pid, voff, (uint32_t)vlen);
                }
            }
            if (ins_idx != HD_INVALID_ID) {
                mds_eh_part_write_slot(pbase, ins_idx, h, key_dv, val_dv);
            } else {
                rc = mds_eh_part_insert_slot(pbase, h, key_dv, val_dv);
                if (rc != HD_OK) {
                    if (k_local_ok)
                        ph->arena_dead += (uint32_t)len;
                    if (v_local_ok)
                        ph->arena_dead += (uint32_t)vlen;
                    hd_part_release_rw(st, pid, 1);
                    rc = mds_eh_split_part(st, pid);
                    if (rc != HD_OK) {
                        if (own_ext_val)
                            mds_eh_release_ext(st, ext_val);
                        return rc;
                    }
                    continue;
                }
            }
            uint64_t b64 = mds_eh_dhdr(pbase)->bloom64 | hd_bloom64_mask(h);
            mds_eh_sync_part_meta(st, pid, pbase, b64, 1);
            hd_part_release_rw(st, pid, 1);

            int bchg = 0;
            size_t boff = mds_eh_bloom_add(rt.blooms + (size_t)bs * MDS_EH_BLOOM_BYTES, h, &bchg);
            if (bchg)
                hd_store_mark_routing_dirty(st, rt.off_blooms + (size_t)bs * MDS_EH_BLOOM_BYTES + boff, 64u);
            mds_eh_smeta(st)->size++;
            return HD_OK;
        }

        // Fallback path for >128B key or >128B raw string value: release bucket lock before allocating global blob
        hd_part_release_rw(st, pid, rehashed);
        hd_dval_t key_dv = hd_dval_undef();
        int k_is_ext = 0;
        if (k_inline_dval) {
            key_dv = hd_dval_make_inline_str((const char*)data, len);
        } else if (!k_local_ok) {
            rc = (key_kind == (uint8_t)HD_VAL_STR_REF)
                ? hd_dval_make_str(st, &mds_eh_smeta(st)->active_blob_part, (const char*)data, len, &key_dv)
                : hd_dval_make_bytes(st, &mds_eh_smeta(st)->active_blob_part, data, len, &key_dv);
            if (rc != HD_OK) {
                if (own_ext_val)
                    mds_eh_release_ext(st, ext_val);
                return rc;
            }
            k_is_ext = 1;
        }
        hd_dval_t val_dv = ext_val;
        int v_is_ext_new = 0;
        if (val_is_raw_str && !v_inline_dval && !v_local_ok) {
            rc = hd_dval_make_str(st, &mds_eh_smeta(st)->active_blob_part, vstr, vlen, &val_dv);
            if (rc != HD_OK) {
                if (k_is_ext)
                    mds_eh_release_ext(st, key_dv);
                if (own_ext_val)
                    mds_eh_release_ext(st, ext_val);
                return rc;
            }
            v_is_ext_new = 1;
        }
        rc = hd_part_acquire_rw(st, pid, &pbase);
        if (rc != HD_OK) {
            if (k_is_ext)
                mds_eh_release_ext(st, key_dv);
            if (v_is_ext_new)
                mds_eh_release_ext(st, val_dv);
            if (own_ext_val)
                mds_eh_release_ext(st, ext_val);
            return rc;
        }
        ph = mds_eh_phdr(pbase);
        if (k_local_ok) {
            uint32_t koff = 0u;
            if (!mds_eh_arena_alloc(pbase, data, len, &koff)) {
                hd_part_release_rw(st, pid, 0);
                if (v_is_ext_new)
                    mds_eh_release_ext(st, val_dv);
                rc = mds_eh_split_part(st, pid);
                if (rc != HD_OK) {
                    if (own_ext_val)
                        mds_eh_release_ext(st, ext_val);
                    return rc;
                }
                continue;
            }
            key_dv = mds_eh_make_local(key_kind, pid, koff, (uint32_t)len);
        }
        if (val_is_raw_str && v_inline_dval) {
            val_dv = hd_dval_make_inline_str(vstr, vlen);
        } else if (val_is_raw_str && v_local_ok) {
            uint32_t voff = 0u;
            if (!mds_eh_arena_alloc(pbase, (const uint8_t*)vstr, vlen, &voff)) {
                if (k_local_ok)
                    ph->arena_dead += (uint32_t)len;
                hd_part_release_rw(st, pid, k_local_ok);
                if (k_is_ext)
                    mds_eh_release_ext(st, key_dv);
                rc = mds_eh_split_part(st, pid);
                if (rc != HD_OK) {
                    if (own_ext_val)
                        mds_eh_release_ext(st, ext_val);
                    return rc;
                }
                continue;
            }
            val_dv = mds_eh_make_local((uint8_t)HD_VAL_STR_REF, pid, voff, (uint32_t)vlen);
        }
        rc = mds_eh_part_insert_slot(pbase, h, key_dv, val_dv);
        if (rc != HD_OK) {
            if (k_local_ok)
                ph->arena_dead += (uint32_t)len;
            if (val_is_raw_str && v_local_ok)
                ph->arena_dead += (uint32_t)vlen;
            hd_part_release_rw(st, pid, k_local_ok || (val_is_raw_str && v_local_ok));
            if (k_is_ext)
                mds_eh_release_ext(st, key_dv);
            if (v_is_ext_new)
                mds_eh_release_ext(st, val_dv);
            rc = mds_eh_split_part(st, pid);
            if (rc != HD_OK) {
                if (own_ext_val)
                    mds_eh_release_ext(st, ext_val);
                return rc;
            }
            continue;
        }
        uint64_t b64 = mds_eh_dhdr(pbase)->bloom64 | hd_bloom64_mask(h);
        mds_eh_sync_part_meta(st, pid, pbase, b64, 1);
        hd_part_release_rw(st, pid, 1);

        int bchg = 0;
        size_t boff = mds_eh_bloom_add(rt.blooms + (size_t)bs * MDS_EH_BLOOM_BYTES, h, &bchg);
        if (bchg)
            hd_store_mark_routing_dirty(st, rt.off_blooms + (size_t)bs * MDS_EH_BLOOM_BYTES + boff, 64u);
        mds_eh_smeta(st)->size++;
        return HD_OK;
    }
    if (own_ext_val)
        mds_eh_release_ext(st, ext_val);
    return HD_ERR_FULL;
}

int mds_ehash_set_raw(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, hd_dval_t val, int* out_replaced)
{
    return mds_eh_set_raw_impl(st, key_kind, data, len, 0, NULL, 0u, val, out_replaced);
}

int mds_ehash_set_raw_strval(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len,
    const char* vstr, size_t vlen, int* out_replaced)
{
    return mds_eh_set_raw_impl(st, key_kind, data, len, 1, vstr, vlen, hd_dval_undef(), out_replaced);
}

int mds_ehash_del_raw(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, int* out_existed)
{
    if (!st || (!data && len > 0u))
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    if (out_existed)
        *out_existed = 0;

    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    if (sm->size == 0u)
        return HD_OK;
    uint64_t h = mds_eh_raw_hash(key_kind, data, len);
    mds_eh_rt_t rt;
    int rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;
    uint32_t di = mds_eh_dir_idx(h, rt.hdr->global_depth);
    uint32_t pid = rt.dir_pids[di];
    uint32_t bs = rt.dir_bslots[di];
    if (!mds_eh_bloom_may(rt.blooms + (size_t)bs * MDS_EH_BLOOM_BYTES, h))
        return HD_OK;

    void* pbase = NULL;
    rc = hd_part_acquire_rw(st, pid, &pbase);
    if (rc != HD_OK)
        return rc;
    if (!mds_eh_part_fast_ok(st, pid, pbase)) {
        hd_part_release_rw(st, pid, 0);
        return HD_ERR_CORRUPT;
    }
    uint32_t idx = 0u;
    if (!mds_eh_part_find_raw(st, pbase, pid, h, key_kind, data, len, &idx, NULL)) {
        hd_part_release_rw(st, pid, 0);
        return HD_OK;
    }
    mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
    uint32_t nslots = ph->num_groups << 4;
    uint8_t* ctrl = mds_eh_ctrl(pbase);
    mds_eh_slot_t* slots = mds_eh_slots(pbase, nslots);
    hd_dval_t old_k = slots[idx].key;
    hd_dval_t old_v = slots[idx].val;
    if (mds_eh_is_local(old_k))
        ph->arena_dead += hd_dval_ref_len(old_k);
    if (mds_eh_is_local(old_v))
        ph->arena_dead += hd_dval_ref_len(old_v);
    ctrl[idx] = MDS_EH_CTRL_DEL;
    slots[idx].key = hd_dval_undef();
    slots[idx].val = hd_dval_undef();
    ph->count--;
    ph->tombstones++;
    mds_eh_sync_part_meta(st, pid, pbase, 0u, ph->count == 0u);
    hd_part_release_rw(st, pid, 1);

    if (sm->size > 0u)
        sm->size--;
    mds_eh_release_ext(st, old_k);
    mds_eh_release_ext(st, old_v);
    if (out_existed)
        *out_existed = 1;
    return HD_OK;
}

int mds_ehash_foreach_raw(hd_store_t* st, mds_ehash_visit_raw_fn cb, void* udata)
{
    if (!st || !cb)
        return HD_ERR_INVALID;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->size == 0u)
        return HD_OK;
    mds_eh_rt_t rt;
    int rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;
    uint32_t dir_len = 1u << rt.hdr->global_depth;
    for (uint32_t i = 0u; i < dir_len; i++) {
        uint32_t pid = rt.dir_pids[i];
        if (i > 0u && pid == rt.dir_pids[i - 1u])
            continue;
        const hd_part_entry_t* pe = hd_store_part_entry_const(st, pid);
        if (!pe || pe->item_count == 0u)
            continue;
        const void* pbase = NULL;
        rc = hd_part_acquire_ro(st, pid, &pbase);
        if (rc != HD_OK)
            return rc;
        if (!mds_eh_part_valid(st, pid, pbase)) {
            hd_part_release_ro(st, pid);
            return HD_ERR_CORRUPT;
        }
        const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
        uint32_t nslots = ph->num_groups << 4;
        const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
        const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);
        int stop = 0;
        for (uint32_t s = 0u; s < nslots; s++) {
            if ((ctrl[s] & 0x80u) != 0u)
                continue;
            hd_dval_t kv = slots[s].key;
            hd_dval_t vv = slots[s].val;
            uint8_t ktag = hd_dval_tag(kv);
            uint8_t kstack[MDS_EH_LOCAL_MAX + 1u];
            uint8_t* kheap = NULL;
            const uint8_t* kptr = NULL;
            size_t klen = 0u;
            if (mds_eh_is_local(kv)) {
                if (!mds_eh_local_valid(ph, pid, kv)) {
                    stop = HD_ERR_CORRUPT;
                    break;
                }
                kptr = (const uint8_t*)pbase + hd_dval_ref_off(kv);
                klen = hd_dval_ref_len(kv);
            } else if (ktag == (uint8_t)HD_VAL_STR_INLINE) {
                klen = hd_dval_inline_str_bytes(kv, (char*)kstack);
                kptr = kstack;
                ktag = (uint8_t)HD_VAL_STR_REF;
            } else if (hd_dval_is_ref(kv)) {
                rc = hd_dval_read_payload(st, kv, &kheap, &klen);
                if (rc != HD_OK) {
                    stop = rc;
                    break;
                }
                kptr = kheap;
            }
            const uint8_t* vloc = NULL;
            size_t vlen = 0u;
            uint8_t vtag = hd_dval_tag(vv);
            if (mds_eh_is_local(vv)) {
                if (!mds_eh_local_valid(ph, pid, vv)) {
                    free(kheap);
                    stop = HD_ERR_CORRUPT;
                    break;
                }
                vloc = (const uint8_t*)pbase + hd_dval_ref_off(vv);
                vlen = hd_dval_ref_len(vv);
            }
            stop = cb(st, ktag, kptr, klen, vv, vloc, vlen, vtag, udata);
            free(kheap);
            if (stop != 0)
                break;
        }
        hd_part_release_ro(st, pid);
        if (stop < 0)
            return stop;
        if (stop > 0)
            return HD_OK;
    }
    return HD_OK;
}

int mds_ehash_foreach(hd_store_t* st, mds_ehash_visit_fn cb, void* udata)
{
    if (!st || !cb)
        return HD_ERR_INVALID;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->size == 0u)
        return HD_OK;
    mds_eh_rt_t rt;
    int rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;
    uint32_t dir_len = 1u << rt.hdr->global_depth;
    for (uint32_t i = 0u; i < dir_len; i++) {
        uint32_t pid = rt.dir_pids[i];
        if (i > 0u && pid == rt.dir_pids[i - 1u])
            continue;
        const hd_part_entry_t* pe = hd_store_part_entry_const(st, pid);
        if (!pe || pe->item_count == 0u)
            continue;
        const void* pbase = NULL;
        rc = hd_part_acquire_ro(st, pid, &pbase);
        if (rc != HD_OK)
            return rc;
        if (!mds_eh_part_valid(st, pid, pbase)) {
            hd_part_release_ro(st, pid);
            return HD_ERR_CORRUPT;
        }
        const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
        uint32_t nslots = ph->num_groups << 4;
        const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
        const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);
        int stop = 0;
        for (uint32_t s = 0u; s < nslots; s++) {
            if ((ctrl[s] & 0x80u) == 0u) {
                stop = cb(st, slots[s].key, slots[s].val, udata);
                if (stop != 0)
                    break;
            }
        }
        hd_part_release_ro(st, pid);
        if (stop < 0)
            return stop;
        if (stop > 0)
            return HD_OK;
    }
    return HD_OK;
}

// =========================================================================
// Structural compaction: purge tombstones & arena_dead, merge buddy buckets,
// shrink global_depth, defrag external blobs, rebuild clean idx.mds + Blooms
// =========================================================================

static uint32_t mds_eh_min_end_for(uint32_t cnt, size_t live_arena, uint32_t psize)
{
    uint32_t end = HD_MIN_PART_SIZE;
    while (end < psize) {
        uint32_t ng = mds_eh_ng_for_end(end);
        uint32_t cap = mds_eh_part_cap(ng);
        uint32_t send = mds_eh_slots_end(ng);
        if (cnt <= cap && live_arena <= (size_t)(end - send))
            break;
        end <<= 1;
    }
    return end > psize ? psize : end;
}

static int mds_eh_rebuild_routing(hd_store_t* st, uint32_t gd, const uint32_t* dir_pids)
{
    uint32_t dir_len = 1u << gd;
    uint32_t dir_cap = dir_len < 4u ? 4u : dir_len;
    uint32_t pcnt = hd_store_part_count(st);

    uint32_t* pid_to_bs = pcnt ? (uint32_t*)malloc((size_t)pcnt * sizeof(uint32_t)) : NULL;
    uint32_t* upids = (uint32_t*)malloc((size_t)dir_len * sizeof(uint32_t));
    if ((pcnt && !pid_to_bs) || !upids) {
        free(pid_to_bs);
        free(upids);
        return HD_ERR_OOM;
    }
    for (uint32_t p = 0u; p < pcnt; p++)
        pid_to_bs[p] = HD_INVALID_ID;
    uint32_t un = 0u;
    for (uint32_t i = 0u; i < dir_len; i++) {
        uint32_t pid = dir_pids[i];
        if (pid >= pcnt) {
            free(pid_to_bs);
            free(upids);
            return HD_ERR_CORRUPT;
        }
        if (pid_to_bs[pid] == HD_INVALID_ID) {
            pid_to_bs[pid] = un;
            upids[un++] = pid;
        }
    }
    uint32_t bcap = 4u;
    while (bcap < un)
        bcap <<= 1;

    mds_eh_rt_t lay;
    int rc = mds_eh_rt_layout(dir_cap, bcap, &lay);
    if (rc != HD_OK) {
        free(pid_to_bs);
        free(upids);
        return rc;
    }
    uint8_t* stage = (uint8_t*)calloc(1u, lay.total_bytes);
    uint64_t* b64s = (uint64_t*)calloc((size_t)un, sizeof(uint64_t));
    if (!stage || !b64s) {
        free(stage);
        free(b64s);
        free(pid_to_bs);
        free(upids);
        return HD_ERR_OOM;
    }
    mds_eh_rt_hdr_t* srh = (mds_eh_rt_hdr_t*)(void*)stage;
    srh->magic = MDS_EH_RT_MAGIC;
    srh->global_depth = gd;
    srh->bloom_count = un;
    srh->bloom_cap = bcap;
    srh->dir_cap = dir_cap;
    mds_eh_rt_t srt;
    rc = mds_eh_rt_bind(stage, lay.total_bytes, &srt);
    if (rc != HD_OK) {
        free(stage);
        free(b64s);
        free(pid_to_bs);
        free(upids);
        return rc;
    }

    uint64_t total_sz = 0u;
    for (uint32_t u = 0u; u < un; u++) {
        uint32_t pid = upids[u];
        const void* pbase = NULL;
        rc = hd_part_acquire_ro(st, pid, &pbase);
        if (rc != HD_OK) {
            free(stage);
            free(b64s);
            free(pid_to_bs);
            free(upids);
            return rc;
        }
        if (!mds_eh_part_valid(st, pid, pbase)) {
            hd_part_release_ro(st, pid);
            free(stage);
            free(b64s);
            free(pid_to_bs);
            free(upids);
            return HD_ERR_CORRUPT;
        }
        total_sz += mds_eh_phdr_const(pbase)->count;
        mds_eh_rebuild_part_bloom(pbase, srt.blooms + (size_t)u * MDS_EH_BLOOM_BYTES, &b64s[u]);
        hd_part_release_ro(st, pid);
    }
    for (uint32_t i = 0u; i < dir_len; i++) {
        srt.dir_pids[i] = dir_pids[i];
        srt.dir_bslots[i] = pid_to_bs[dir_pids[i]];
    }
    free(pid_to_bs);

    rc = hd_store_routing_resize(st, lay.total_bytes);
    if (rc != HD_OK) {
        free(stage);
        free(b64s);
        free(upids);
        return rc;
    }
    memcpy(hd_store_routing_ptr(st, NULL), stage, lay.total_bytes);
    free(stage);

    for (uint32_t u = 0u; u < un; u++) {
        void* pbase = NULL;
        if (hd_part_acquire_rw(st, upids[u], &pbase) == HD_OK) {
            mds_eh_phdr(pbase)->bloom_slot = u;
            mds_eh_sync_part_meta(st, upids[u], pbase, b64s[u], 1);
            hd_part_release_rw(st, upids[u], 1);
        }
    }
    free(b64s);
    free(upids);

    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    sm->global_depth = gd;
    sm->size = total_sz;
    hd_store_mark_routing_dirty(st, 0u, lay.total_bytes);
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_ehash_compact(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;

    mds_eh_rt_t rt;
    int rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;
    uint32_t gd = rt.hdr->global_depth;
    uint32_t dir_len = 1u << gd;
    uint32_t psize = hd_store_part_size(st);
    uint32_t max_ng = mds_eh_ng_for_end(psize);
    uint32_t max_cap = mds_eh_part_cap(max_ng);
    uint32_t merge_cap = (max_cap * 75u) / 100u;
    size_t max_arena = (size_t)(psize - mds_eh_slots_end(max_ng));

    uint32_t* dir_pids = (uint32_t*)malloc((size_t)dir_len * sizeof(uint32_t));
    uint32_t* free_pids = (uint32_t*)malloc((size_t)dir_len * sizeof(uint32_t));
    uint32_t n_free_pids = 0u;
    if (!dir_pids || !free_pids) {
        free(dir_pids);
        free(free_pids);
        return HD_ERR_OOM;
    }
    memcpy(dir_pids, rt.dir_pids, (size_t)dir_len * sizeof(uint32_t));
    int mutated = 0;

    // Pass 1: Purge tombstones & arena_dead, shrink over-allocated part_end
    for (uint32_t i = 0u; i < dir_len; i++) {
        uint32_t pid = dir_pids[i];
        if (i > 0u && pid == dir_pids[i - 1u])
            continue;
        void* pbase = NULL;
        rc = hd_part_acquire_rw(st, pid, &pbase);
        if (rc != HD_OK)
            goto rebuild_rt;
        if (!mds_eh_part_valid(st, pid, pbase)) {
            hd_part_release_rw(st, pid, 0);
            rc = HD_ERR_CORRUPT;
            goto rebuild_rt;
        }
        mds_eh_part_hdr_t* ph = mds_eh_phdr(pbase);
        size_t live_ar = (size_t)(ph->part_end - ph->arena_off) - (size_t)ph->arena_dead;
        uint32_t want_end = mds_eh_min_end_for(ph->count, live_ar, psize);
        if (ph->tombstones > 0u || ph->arena_dead > 0u || want_end < ph->part_end) {
            rc = mds_eh_rehash_part_resize(st, pid, pbase, want_end);
            hd_part_release_rw(st, pid, rc == HD_OK);
            if (rc != HD_OK)
                goto rebuild_rt;
            mutated = 1;
        } else {
            hd_part_release_rw(st, pid, 0);
        }
    }

    // Pass 2: Iterative buddy sibling bucket merge + global_depth shrink (deferred part_free!)
    for (;;) {
        int merged_any = 0;
        for (uint32_t i = 0u; i < dir_len;) {
            uint32_t pid0 = dir_pids[i];
            const void* ro0 = NULL;
            rc = hd_part_acquire_ro(st, pid0, &ro0);
            if (rc != HD_OK)
                goto rebuild_rt;
            if (!mds_eh_part_valid(st, pid0, ro0)) {
                hd_part_release_ro(st, pid0);
                rc = HD_ERR_CORRUPT;
                goto rebuild_rt;
            }
            uint32_t ld0 = mds_eh_phdr_const(ro0)->local_depth;
            uint32_t c0 = mds_eh_phdr_const(ro0)->count;
            size_t a0 = (size_t)(mds_eh_phdr_const(ro0)->part_end - mds_eh_phdr_const(ro0)->arena_off)
                - (size_t)mds_eh_phdr_const(ro0)->arena_dead;
            uint64_t pfx0 = mds_eh_phdr_const(ro0)->hash_prefix;
            hd_part_release_ro(st, pid0);

            if (ld0 > gd) {
                rc = HD_ERR_CORRUPT;
                goto rebuild_rt;
            }
            uint32_t span = 1u << (gd - ld0);
            // Strictly bounds-check full right-buddy span [i + span, i + 2*span)
            if (ld0 == 0u || (pfx0 & 1ull) != 0u || (i & (span - 1u)) != 0u
                || span > dir_len - i || span > dir_len - (i + span)) {
                i += span;
                continue;
            }
            uint32_t pid1 = dir_pids[i + span];
            if (pid1 == pid0) {
                i += span;
                continue;
            }
            void* p0 = NULL;
            void* p1 = NULL;
            rc = hd_part_acquire_rw(st, pid0, &p0);
            if (rc != HD_OK)
                goto rebuild_rt;
            rc = hd_part_acquire_rw(st, pid1, &p1);
            if (rc != HD_OK) {
                hd_part_release_rw(st, pid0, 0);
                goto rebuild_rt;
            }
            if (!mds_eh_part_valid(st, pid0, p0) || !mds_eh_part_valid(st, pid1, p1)) {
                hd_part_release_rw(st, pid1, 0);
                hd_part_release_rw(st, pid0, 0);
                rc = HD_ERR_CORRUPT;
                goto rebuild_rt;
            }
            const mds_eh_part_hdr_t* h1 = mds_eh_phdr_const(p1);
            uint32_t ld1 = h1->local_depth;
            uint32_t c1 = h1->count;
            size_t a1 = (size_t)(h1->part_end - h1->arena_off) - (size_t)h1->arena_dead;
            if (ld1 == ld0 && h1->hash_prefix == (pfx0 | 1ull)
                && c0 + c1 <= merge_cap && a0 + a1 <= max_arena) {
                mds_eh_saved_t* s0 = NULL;
                mds_eh_saved_t* s1 = NULL;
                uint32_t n0 = 0u, n1 = 0u;
                uint8_t* ab0 = NULL;
                uint8_t* ab1 = NULL;
                size_t al0 = 0u, al1 = 0u;
                rc = mds_eh_extract_bucket(p0, pid0, &s0, &n0, &ab0, &al0);
                if (rc == HD_OK)
                    rc = mds_eh_extract_bucket(p1, pid1, &s1, &n1, &ab1, &al1);
                if (rc == HD_OK) {
                    uint32_t comb_end = mds_eh_min_end_for(n0 + n1, al0 + al1, psize);
                    uint8_t* stage = (uint8_t*)malloc(comb_end);
                    if (!stage) {
                        rc = HD_ERR_OOM;
                    } else {
                        uint32_t bs0 = mds_eh_phdr_const(p0)->bloom_slot;
                        mds_eh_init_part_buf(st, pid0, stage, comb_end, ld0 - 1u, pfx0 >> 1, bs0);
                        uint64_t b64 = 0u;
                        for (uint32_t k = 0u; k < n0 && rc == HD_OK; k++) {
                            rc = mds_eh_insert_saved(st, pid0, stage, &s0[k], ab0);
                            b64 |= hd_bloom64_mask(s0[k].hash);
                        }
                        for (uint32_t k = 0u; k < n1 && rc == HD_OK; k++) {
                            rc = mds_eh_insert_saved(st, pid0, stage, &s1[k], ab1);
                            b64 |= hd_bloom64_mask(s1[k].hash);
                        }
                        if (rc == HD_OK) {
                            mds_eh_dhdr(stage)->bloom64 = b64;
                            memcpy(p0, stage, comb_end);
                            hd_part_set_used(st, pid0, comb_end);
                        }
                        free(stage);
                    }
                }
                free(s0);
                free(s1);
                free(ab0);
                free(ab1);
                hd_part_release_rw(st, pid1, 0);
                hd_part_release_rw(st, pid0, rc == HD_OK);
                if (rc != HD_OK)
                    goto rebuild_rt;
                for (uint32_t k = 0u; k < span; k++)
                    dir_pids[i + span + k] = pid0;
                free_pids[n_free_pids++] = pid1;
                mutated = 1;
                merged_any = 1;
                i += span * 2u;
                continue;
            }
            hd_part_release_rw(st, pid1, 0);
            hd_part_release_rw(st, pid0, 0);
            i += span;
        }
        // Shrink global_depth whenever every pair of adjacent dir slots points to the same bucket
        while (gd > 0u) {
            int can_halve = 1;
            for (uint32_t i = 0u; i < dir_len; i += 2u) {
                if (dir_pids[i] != dir_pids[i + 1u]) {
                    can_halve = 0;
                    break;
                }
            }
            if (!can_halve)
                break;
            dir_len >>= 1;
            for (uint32_t i = 0u; i < dir_len; i++)
                dir_pids[i] = dir_pids[i * 2u];
            gd--;
            mutated = 1;
        }
        if (!merged_any)
            break;
    }

    // Pass 3: Defragment external hd_dval_t blobs (> 128B) when fragmented (> 1 wasted blob partition)
    {
        uint32_t pcnt = hd_store_part_count(st);
        uint8_t* bseen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
        uint64_t live_blob_bytes = 0u;
        uint64_t n_blob_parts = 0u;
        if (bseen) {
            for (uint32_t i = 0u; i < dir_len && rc == HD_OK; i++) {
                uint32_t pid = dir_pids[i];
                if (i > 0u && pid == dir_pids[i - 1u])
                    continue;
                const void* pbase = NULL;
                rc = hd_part_acquire_ro(st, pid, &pbase);
                if (rc != HD_OK)
                    break;
                if (!mds_eh_part_valid(st, pid, pbase)) {
                    hd_part_release_ro(st, pid);
                    rc = HD_ERR_CORRUPT;
                    break;
                }
                const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
                uint32_t nslots = ph->num_groups << 4;
                const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
                const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);
                for (uint32_t s = 0u; s < nslots; s++) {
                    if ((ctrl[s] & 0x80u) != 0u)
                        continue;
                    hd_dval_t pair[2] = { slots[s].key, slots[s].val };
                    for (int k = 0; k < 2; k++) {
                        if (mds_eh_is_ext_ref(pair[k])) {
                            uint32_t bpid = hd_dval_ref_part(pair[k]);
                            uint32_t blen = hd_dval_ref_len(pair[k]);
                            live_blob_bytes += (uint64_t)blen + 16u;
                            if (bpid < pcnt && !bseen[bpid]) {
                                bseen[bpid] = 1u;
                                n_blob_parts++;
                            }
                            if ((hd_dval_meta(pair[k]) & HD_VAL_META_CHUNKED) != 0u && blen > psize)
                                n_blob_parts += (uint64_t)(blen / psize);
                        }
                    }
                }
                hd_part_release_ro(st, pid);
            }
            free(bseen);
        }
        if (rc == HD_OK && n_blob_parts > 0u && n_blob_parts * (uint64_t)psize > live_blob_bytes + (uint64_t)psize) {
            uint32_t new_active = HD_INVALID_ID;
            mds_eh_swap_t* swaps = NULL;
            size_t n_swaps = 0u, cap_swaps = 0u;
            for (uint32_t i = 0u; i < dir_len && rc == HD_OK; i++) {
                uint32_t pid = dir_pids[i];
                if (i > 0u && pid == dir_pids[i - 1u])
                    continue;
                void* pbase = NULL;
                rc = hd_part_acquire_rw(st, pid, &pbase);
                if (rc != HD_OK)
                    break;
                if (!mds_eh_part_valid(st, pid, pbase)) {
                    hd_part_release_rw(st, pid, 0);
                    rc = HD_ERR_CORRUPT;
                    break;
                }
                const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
                uint32_t nslots = ph->num_groups << 4;
                const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
                mds_eh_slot_t* slots = mds_eh_slots(pbase, nslots);
                int dirty = 0;
                for (uint32_t s = 0u; s < nslots && rc == HD_OK; s++) {
                    if ((ctrl[s] & 0x80u) != 0u)
                        continue;
                    hd_dval_t* targets[2] = { &slots[s].key, &slots[s].val };
                    for (uint32_t k = 0u; k < 2u; k++) {
                        hd_dval_t cur = *targets[k];
                        if (mds_eh_is_ext_ref(cur)) {
                            if (n_swaps == cap_swaps) {
                                size_t nc = cap_swaps ? (cap_swaps << 1) : 64u;
                                if (nc > SIZE_MAX / sizeof(mds_eh_swap_t)) {
                                    rc = HD_ERR_OOM;
                                    break;
                                }
                                mds_eh_swap_t* nr = swaps ? (mds_eh_swap_t*)realloc(swaps, nc * sizeof(mds_eh_swap_t))
                                                          : (mds_eh_swap_t*)malloc(nc * sizeof(mds_eh_swap_t));
                                if (!nr) {
                                    rc = HD_ERR_OOM;
                                    break;
                                }
                                swaps = nr;
                                cap_swaps = nc;
                            }
                            hd_dval_t fresh = hd_dval_undef();
                            rc = hd_dval_clone(st, &new_active, cur, &fresh);
                            if (rc != HD_OK)
                                break;
                            swaps[n_swaps].pid = pid;
                            swaps[n_swaps].slot_idx = s;
                            swaps[n_swaps].is_key = (k == 0u) ? 1u : 0u;
                            swaps[n_swaps].pad0 = 0u;
                            swaps[n_swaps].old_dv = cur;
                            swaps[n_swaps].fresh_dv = fresh;
                            n_swaps++;
                            *targets[k] = fresh;
                            dirty = 1;
                        }
                    }
                }
                hd_part_release_rw(st, pid, dirty);
            }
            if (rc == HD_OK) {
                for (size_t s = 0u; s < n_swaps; s++)
                    mds_eh_release_ext(st, swaps[s].old_dv);
                if (new_active != HD_INVALID_ID)
                    mds_eh_smeta(st)->active_blob_part = new_active;
                mutated = 1;
            } else {
                for (size_t s = 0u; s < n_swaps; s++) {
                    void* pbase = NULL;
                    if (hd_part_acquire_rw(st, swaps[s].pid, &pbase) == HD_OK) {
                        uint32_t nslots = mds_eh_phdr_const(pbase)->num_groups << 4;
                        mds_eh_slot_t* slots = mds_eh_slots(pbase, nslots);
                        if (swaps[s].is_key)
                            slots[swaps[s].slot_idx].key = swaps[s].old_dv;
                        else
                            slots[swaps[s].slot_idx].val = swaps[s].old_dv;
                        hd_part_release_rw(st, swaps[s].pid, 1);
                    }
                    mds_eh_release_ext(st, swaps[s].fresh_dv);
                }
            }
            free(swaps);
        }
    }

rebuild_rt:
    {
        int rrc = HD_OK;
        if (mutated) {
            rrc = mds_eh_rebuild_routing(st, gd, dir_pids);
            if (rrc == HD_OK) {
                for (uint32_t k = 0u; k < n_free_pids; k++)
                    (void)hd_part_free(st, free_pids[k]);
            }
        }
        free(free_pids);
        free(dir_pids);
        return (rc != HD_OK) ? rc : rrc;
    }
}

int mds_ehash_verify(hd_store_t* st)
{
    int rc = mds_ehash_validate_open(st);
    if (rc != HD_OK)
        return rc;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    mds_eh_rt_t rt;
    rc = mds_eh_rt_get_const(st, &rt);
    if (rc != HD_OK)
        return rc;
    uint32_t gd = sm->global_depth;
    uint32_t dir_len = 1u << gd;
    uint32_t bcnt = rt.hdr->bloom_count;
    uint8_t* bseen = bcnt ? (uint8_t*)calloc(bcnt, 1u) : NULL;
    if (bcnt && !bseen)
        return HD_ERR_OOM;
    uint64_t total_items = 0u;
    for (uint32_t i = 0u; i < dir_len;) {
        uint32_t pid = rt.dir_pids[i];
        uint32_t bs = rt.dir_bslots[i];
        const hd_part_entry_t* pe = hd_store_part_entry_const(st, pid);
        if (!pe || bs >= bcnt || bseen[bs]) {
            free(bseen);
            return HD_ERR_CORRUPT;
        }
        bseen[bs] = 1u;
        const void* pbase = NULL;
        rc = hd_part_acquire_ro(st, pid, &pbase);
        if (rc != HD_OK) {
            free(bseen);
            return rc;
        }
        int ok = mds_eh_part_valid(st, pid, pbase);
        uint32_t span = 1u;
        if (ok) {
            const mds_eh_part_hdr_t* ph = mds_eh_phdr_const(pbase);
            if (ph->local_depth > gd || ph->bloom_slot != bs || ph->count != pe->item_count) {
                ok = 0;
            } else {
                span = 1u << (gd - ph->local_depth);
                if ((i & (span - 1u)) != 0u || span > dir_len - i
                    || (uint64_t)(i >> (gd - ph->local_depth)) != ph->hash_prefix) {
                    ok = 0;
                } else {
                    for (uint32_t k = 1u; k < span; k++) {
                        if (rt.dir_pids[i + k] != pid || rt.dir_bslots[i + k] != bs) {
                            ok = 0;
                            break;
                        }
                    }
                }
            }
            uint32_t nslots = ph->num_groups << 4;
            const uint8_t* ctrl = mds_eh_ctrl_const(pbase);
            const mds_eh_slot_t* slots = mds_eh_slots_const(pbase, nslots);
            uint32_t live = 0u;
            uint32_t tombs = 0u;
            for (uint32_t s = 0u; s < nslots && ok; s++) {
                uint8_t c = ctrl[s];
                if (c == MDS_EH_CTRL_EMPTY)
                    continue;
                if (c == MDS_EH_CTRL_DEL) {
                    tombs++;
                    continue;
                }
                if ((c & 0x80u) != 0u) {
                    ok = 0;
                    break;
                }
                live++;
                uint64_t h = slots[s].hash;
                if (c != mds_eh_h2(h) || (uint64_t)mds_eh_dir_idx(h, ph->local_depth) != ph->hash_prefix)
                    ok = 0;
                if (mds_eh_is_local(slots[s].key) && !mds_eh_local_valid(ph, pid, slots[s].key))
                    ok = 0;
                if (mds_eh_is_local(slots[s].val) && !mds_eh_local_valid(ph, pid, slots[s].val))
                    ok = 0;
            }
            if (live != ph->count || tombs != ph->tombstones)
                ok = 0;
            total_items += ph->count;
        }
        hd_part_release_ro(st, pid);
        if (!ok) {
            free(bseen);
            return HD_ERR_CORRUPT;
        }
        i += span;
    }
    free(bseen);
    return (total_items == sm->size) ? HD_OK : HD_ERR_CORRUPT;
}
