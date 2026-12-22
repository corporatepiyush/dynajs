#include "mds-ehash.h"

#include <stdlib.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define MDS_SIMD_NEON 1
#elif defined(__SSE2__)
#include <emmintrin.h>
#define MDS_SIMD_SSE2 1
#endif

#define MDS_EH_CTRL_EMPTY 0x80u
#define MDS_EH_CTRL_DEL 0xFEu
#define MDS_EH_GROUP_SZ 16u

typedef struct {
    uint32_t magic;
    uint32_t local_depth;
    uint32_t count;
    uint32_t tombstones;
    uint32_t num_groups;
    uint32_t slots_off;
    uint64_t hash_prefix;
    uint64_t reserved[4];
} mds_eh_part_hdr_t;

_Static_assert(sizeof(mds_eh_part_hdr_t) == 64, "mds_eh_part_hdr_t must be 64 bytes");

typedef struct {
    uint64_t hash;
    dval_t key;
    dval_t val;
} mds_eh_slot_t;

_Static_assert(sizeof(mds_eh_slot_t) == 40, "mds_eh_slot_t must be 40 bytes");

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

static inline uint16_t mds_eh_match_byte(const uint8_t* ctrl, uint8_t target)
{
#if defined(MDS_SIMD_NEON)
    uint8x16_t v = vld1q_u8(ctrl);
    uint8x16_t m = vceqq_u8(v, vdupq_n_u8(target));
    const uint8_t weights[16] = { 1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128 };
    uint8x16_t w = vld1q_u8(weights);
    uint8x16_t b = vandq_u8(m, w);
    uint8x8_t lo = vget_low_u8(b);
    uint8x8_t hi = vget_high_u8(b);
    uint16_t mask = (uint16_t)((uint16_t)vaddv_u8(lo) | ((uint16_t)vaddv_u8(hi) << 8));
    return mask;
#elif defined(MDS_SIMD_SSE2)
    __m128i v = _mm_loadu_si128((const __m128i*)ctrl);
    __m128i m = _mm_cmpeq_epi8(v, _mm_set1_epi8((char)target));
    return (uint16_t)_mm_movemask_epi8(m);
#else
    uint16_t mask = 0u;
    for (uint32_t i = 0; i < 16u; i++) {
        if (ctrl[i] == target)
            mask |= (uint16_t)(1u << i);
    }
    return mask;
#endif
}

static mds_ehash_smeta_t* mds_eh_smeta(mds_store_t* st)
{
    return (mds_ehash_smeta_t*)mds_store_smeta(st);
}

static const mds_ehash_smeta_t* mds_eh_smeta_const(const mds_store_t* st)
{
    return (const mds_ehash_smeta_t*)mds_store_smeta_const(st);
}

static void mds_eh_init_part_buf(void* pbase, uint32_t psize, uint32_t local_depth, uint64_t prefix)
{
    mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
    memset(ph, 0, sizeof(*ph));
    uint32_t avail = psize - (uint32_t)sizeof(mds_eh_part_hdr_t);
    uint32_t ng = avail / (MDS_EH_GROUP_SZ * (1u + (uint32_t)sizeof(mds_eh_slot_t)));
    if (ng == 0u)
        ng = 1u;
    uint32_t ctrl_bytes = ng * MDS_EH_GROUP_SZ;
    uint32_t slots_off = ((uint32_t)sizeof(mds_eh_part_hdr_t) + ctrl_bytes + 7u) & ~7u;
    while (ng > 1u && slots_off + ng * MDS_EH_GROUP_SZ * (uint32_t)sizeof(mds_eh_slot_t) > psize) {
        ng--;
        ctrl_bytes = ng * MDS_EH_GROUP_SZ;
        slots_off = ((uint32_t)sizeof(mds_eh_part_hdr_t) + ctrl_bytes + 7u) & ~7u;
    }
    ph->magic = MDS_EH_MAGIC;
    ph->local_depth = local_depth;
    ph->count = 0u;
    ph->tombstones = 0u;
    ph->num_groups = ng;
    ph->slots_off = slots_off;
    ph->hash_prefix = prefix;
    memset((uint8_t*)pbase + sizeof(mds_eh_part_hdr_t), MDS_EH_CTRL_EMPTY, ctrl_bytes);
}

static uint32_t mds_eh_part_cap(const mds_eh_part_hdr_t* ph)
{
    return (ph->num_groups * MDS_EH_GROUP_SZ * 4u) / 5u;
}

static int mds_eh_part_find_slot(mds_store_t* st, const void* pbase, uint64_t h, dval_t key, uint32_t* out_idx)
{
    const mds_eh_part_hdr_t* ph = (const mds_eh_part_hdr_t*)pbase;
    uint32_t ng = ph->num_groups;
    if (ng == 0u)
        return 0;
    const uint8_t* ctrl = (const uint8_t*)pbase + sizeof(mds_eh_part_hdr_t);
    const mds_eh_slot_t* slots = (const mds_eh_slot_t*)(const void*)((const uint8_t*)pbase + ph->slots_off);
    uint8_t h2 = mds_eh_h2(h);
    uint32_t g = (uint32_t)(h % ng);
    for (uint32_t step = 0; step < ng; step++) {
        uint32_t gi = (g + step);
        if (gi >= ng)
            gi -= ng;
        const uint8_t* gc = ctrl + gi * MDS_EH_GROUP_SZ;
        uint16_t mm = mds_eh_match_byte(gc, h2);
        while (mm != 0u) {
            uint32_t bit = (uint32_t)__builtin_ctz(mm);
            mm &= (uint16_t)(mm - 1u);
            uint32_t idx = gi * MDS_EH_GROUP_SZ + bit;
            if (slots[idx].hash == h && dval_eq(st, slots[idx].key, key)) {
                *out_idx = idx;
                return 1;
            }
        }
        if (mds_eh_match_byte(gc, MDS_EH_CTRL_EMPTY) != 0u)
            return 0;
    }
    return 0;
}

// Insert raw pre-hashed slot into a partition known to have capacity
static int mds_eh_part_insert_raw(void* pbase, uint64_t h, dval_t key, dval_t val)
{
    mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
    uint32_t ng = ph->num_groups;
    if (ng == 0u)
        return MDS_ERR_CORRUPT;
    uint8_t* ctrl = (uint8_t*)pbase + sizeof(mds_eh_part_hdr_t);
    mds_eh_slot_t* slots = (mds_eh_slot_t*)(void*)((uint8_t*)pbase + ph->slots_off);
    uint8_t h2 = mds_eh_h2(h);
    uint32_t g = (uint32_t)(h % ng);
    uint32_t first_del = MDS_INVALID_ID;
    for (uint32_t step = 0; step < ng; step++) {
        uint32_t gi = g + step;
        if (gi >= ng)
            gi -= ng;
        uint8_t* gc = ctrl + gi * MDS_EH_GROUP_SZ;
        if (first_del == MDS_INVALID_ID) {
            uint16_t dm = mds_eh_match_byte(gc, MDS_EH_CTRL_DEL);
            if (dm != 0u)
                first_del = gi * MDS_EH_GROUP_SZ + (uint32_t)__builtin_ctz(dm);
        }
        uint16_t em = mds_eh_match_byte(gc, MDS_EH_CTRL_EMPTY);
        if (em != 0u) {
            uint32_t idx = (first_del != MDS_INVALID_ID)
                ? first_del
                : (gi * MDS_EH_GROUP_SZ + (uint32_t)__builtin_ctz(em));
            if (first_del != MDS_INVALID_ID && ph->tombstones > 0u)
                ph->tombstones--;
            ctrl[idx] = h2;
            slots[idx].hash = h;
            slots[idx].key = key;
            slots[idx].val = val;
            ph->count++;
            return MDS_OK;
        }
    }
    if (first_del != MDS_INVALID_ID) {
        if (ph->tombstones > 0u)
            ph->tombstones--;
        ctrl[first_del] = h2;
        slots[first_del].hash = h;
        slots[first_del].key = key;
        slots[first_del].val = val;
        ph->count++;
        return MDS_OK;
    }
    return MDS_ERR_FULL;
}

static int mds_eh_rehash_part_inplace(void* pbase, uint32_t psize)
{
    mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
    uint32_t ld = ph->local_depth;
    uint64_t pfx = ph->hash_prefix;
    if (ph->count == 0u) {
        mds_eh_init_part_buf(pbase, psize, ld, pfx);
        return MDS_OK;
    }
    uint32_t total = ph->num_groups * MDS_EH_GROUP_SZ;
    mds_eh_slot_t* tmp = (mds_eh_slot_t*)malloc((size_t)ph->count * sizeof(mds_eh_slot_t));
    if (!tmp)
        return MDS_ERR_OOM;
    const uint8_t* ctrl = (const uint8_t*)pbase + sizeof(mds_eh_part_hdr_t);
    const mds_eh_slot_t* slots = (const mds_eh_slot_t*)(const void*)((const uint8_t*)pbase + ph->slots_off);
    uint32_t n = 0u;
    for (uint32_t i = 0; i < total && n < ph->count; i++) {
        if ((ctrl[i] & 0x80u) == 0u)
            tmp[n++] = slots[i];
    }
    mds_eh_init_part_buf(pbase, psize, ld, pfx);
    for (uint32_t i = 0; i < n; i++)
        (void)mds_eh_part_insert_raw(pbase, tmp[i].hash, tmp[i].key, tmp[i].val);
    free(tmp);
    return MDS_OK;
}

// Single-partition split: splits ONLY pid into pid + sibling_pid, zero global rehash
static int mds_eh_split_part(mds_store_t* st, uint32_t pid)
{
    uint32_t psize = mds_store_part_size(st);
    void* p0 = NULL;
    int rc = mds_part_acquire_rw(st, pid, &p0);
    if (rc != MDS_OK)
        return rc;

    mds_eh_part_hdr_t* ph0 = (mds_eh_part_hdr_t*)p0;
    uint32_t old_ld = ph0->local_depth;
    if (old_ld >= 24u) {
        mds_part_release_rw(st, pid, 0);
        return MDS_ERR_FULL;
    }
    uint32_t new_ld = old_ld + 1u;
    uint32_t total = ph0->num_groups * MDS_EH_GROUP_SZ;
    mds_eh_slot_t* saved = (mds_eh_slot_t*)malloc((size_t)(ph0->count ? ph0->count : 1u) * sizeof(mds_eh_slot_t));
    if (!saved) {
        mds_part_release_rw(st, pid, 0);
        return MDS_ERR_OOM;
    }
    const uint8_t* ctrl = (const uint8_t*)p0 + sizeof(mds_eh_part_hdr_t);
    const mds_eh_slot_t* slots = (const mds_eh_slot_t*)(const void*)((const uint8_t*)p0 + ph0->slots_off);
    uint32_t n = 0u;
    for (uint32_t i = 0; i < total && n < ph0->count; i++) {
        if ((ctrl[i] & 0x80u) == 0u)
            saved[n++] = slots[i];
    }

    uint32_t pid1 = MDS_INVALID_ID;
    rc = mds_part_alloc(st, MDS_PART_ACTIVE | MDS_PART_HAS_BLOOM, &pid1);
    if (rc != MDS_OK) {
        free(saved);
        mds_part_release_rw(st, pid, 0);
        return rc;
    }
    void* p1 = NULL;
    rc = mds_part_acquire_rw(st, pid1, &p1);
    if (rc != MDS_OK) {
        free(saved);
        (void)mds_part_free(st, pid1);
        mds_part_release_rw(st, pid, 0);
        return rc;
    }

    // Grow directory BEFORE mutating p0 so resize failure leaves p0 intact
    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    int grew_dir = 0;
    uint32_t old_n = 0u;
    if (new_ld > sm->global_depth) {
        old_n = 1u << sm->global_depth;
        uint32_t new_n = old_n << 1;
        rc = mds_store_routing_resize(st, (size_t)new_n * sizeof(uint32_t));
        if (rc != MDS_OK) {
            free(saved);
            mds_part_release_rw(st, pid1, 0);
            (void)mds_part_free(st, pid1);
            mds_part_release_rw(st, pid, 0);
            return rc;
        }
        grew_dir = 1;
    }

    uint64_t pfx0 = ph0->hash_prefix << 1;
    uint64_t pfx1 = pfx0 | 1ull;
    mds_eh_init_part_buf(p0, psize, new_ld, pfx0);
    mds_eh_init_part_buf(p1, psize, new_ld, pfx1);

    uint64_t b0 = 0u, b1 = 0u;
    uint64_t bit_mask = 1ull << (64u - new_ld);
    for (uint32_t i = 0; i < n; i++) {
        if ((saved[i].hash & bit_mask) == 0u) {
            (void)mds_eh_part_insert_raw(p0, saved[i].hash, saved[i].key, saved[i].val);
            (void)mds_bloom64_add(&b0, saved[i].hash);
        } else {
            (void)mds_eh_part_insert_raw(p1, saved[i].hash, saved[i].key, saved[i].val);
            (void)mds_bloom64_add(&b1, saved[i].hash);
        }
    }
    free(saved);

    if (grew_dir) {
        uint32_t* dir = (uint32_t*)mds_store_routing_ptr(st, NULL);
        for (uint32_t i = old_n; i > 0u; i--) {
            uint32_t v = dir[i - 1u];
            dir[(i - 1u) * 2u] = v;
            dir[(i - 1u) * 2u + 1u] = v;
        }
        sm = mds_eh_smeta(st);
        sm->global_depth = new_ld;
    }

    uint32_t* dir = (uint32_t*)mds_store_routing_ptr(st, NULL);
    uint32_t span = 1u << (sm->global_depth - new_ld);
    uint32_t start1 = (uint32_t)(pfx1 << (sm->global_depth - new_ld));
    for (uint32_t i = 0; i < span; i++)
        dir[start1 + i] = pid1;

    mds_part_entry_t* pe0 = mds_store_part_entry(st, pid);
    mds_part_entry_t* pe1 = mds_store_part_entry(st, pid1);
    pe0->item_count = ((const mds_eh_part_hdr_t*)p0)->count;
    pe0->bloom64 = b0;
    pe0->key_lo = pfx0;
    pe0->key_hi = new_ld;
    pe1->item_count = ((const mds_eh_part_hdr_t*)p1)->count;
    pe1->bloom64 = b1;
    pe1->key_lo = pfx1;
    pe1->key_hi = new_ld;
    mds_store_mark_meta_dirty(st);

    mds_part_release_rw(st, pid1, 1);
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

int mds_ehash_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    if (sm->magic == MDS_EH_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pid = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE | MDS_PART_HAS_BLOOM, &pid);
    if (rc != MDS_OK)
        return rc;
    void* p0 = NULL;
    rc = mds_part_acquire_rw(st, pid, &p0);
    if (rc != MDS_OK)
        return rc;
    mds_eh_init_part_buf(p0, mds_store_part_size(st), 0u, 0u);
    mds_part_release_rw(st, pid, 1);

    rc = mds_store_routing_resize(st, sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    uint32_t* dir = (uint32_t*)mds_store_routing_ptr(st, NULL);
    dir[0] = pid;

    sm = mds_eh_smeta(st);
    sm->magic = MDS_EH_MAGIC;
    sm->global_depth = 0u;
    sm->size = 0u;
    sm->active_blob_part = MDS_INVALID_ID;
    sm->flags = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint64_t mds_ehash_size(const mds_store_t* st)
{
    return st ? mds_eh_smeta_const(st)->size : 0u;
}

uint32_t* mds_ehash_blob_part_ptr(mds_store_t* st)
{
    return &mds_eh_smeta(st)->active_blob_part;
}

int mds_ehash_get(mds_store_t* st, dval_t key, dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->size == 0u)
        return MDS_OK;

    uint64_t h = dval_hash(st, key);
    const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = dir[mds_eh_dir_idx(h, sm->global_depth)];
    const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
    if (!pe || pe->item_count == 0u || !mds_bloom64_may_contain(pe->bloom64, h))
        return MDS_OK;

    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint32_t idx = 0u;
    if (mds_eh_part_find_slot(st, pbase, h, key, &idx)) {
        const mds_eh_part_hdr_t* ph = (const mds_eh_part_hdr_t*)pbase;
        const mds_eh_slot_t* slots = (const mds_eh_slot_t*)(const void*)((const uint8_t*)pbase + ph->slots_off);
        if (out_val)
            *out_val = slots[idx].val;
        *out_found = 1;
    }
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

int mds_ehash_set(mds_store_t* st, dval_t key, dval_t val, int* out_replaced)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_replaced)
        *out_replaced = 0;

    uint64_t h = dval_hash(st, key);
    for (int attempt = 0; attempt < 32; attempt++) {
        mds_ehash_smeta_t* sm = mds_eh_smeta(st);
        const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
        uint32_t pid = dir[mds_eh_dir_idx(h, sm->global_depth)];

        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;

        uint32_t idx = 0u;
        if (mds_eh_part_find_slot(st, pbase, h, key, &idx)) {
            mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
            mds_eh_slot_t* slots = (mds_eh_slot_t*)(void*)((uint8_t*)pbase + ph->slots_off);
            if (out_replaced)
                *out_replaced = 1;
            // Store-elision: require bitwise equality for inline values (preserves packed metadata in lo)
            int same_val = (!dval_is_ref(slots[idx].val) && !dval_is_ref(val))
                ? (slots[idx].val.lo == val.lo && slots[idx].val.hi == val.hi)
                : dval_eq(st, slots[idx].val, val);
            if (same_val) {
                if (dval_is_ref(val) && (val.lo != slots[idx].val.lo || val.hi != slots[idx].val.hi))
                    dval_release(st, val);
                if (dval_is_ref(key) && (key.lo != slots[idx].key.lo || key.hi != slots[idx].key.hi))
                    dval_release(st, key);
                mds_part_release_rw(st, pid, 0);
                return MDS_OK;
            }
            dval_t old_val = slots[idx].val;
            dval_t old_key = slots[idx].key;
            slots[idx].val = val;
            mds_part_release_rw(st, pid, 1);
            if (dval_is_ref(old_val))
                dval_release(st, old_val);
            if (dval_is_ref(key) && (key.lo != old_key.lo || key.hi != old_key.hi))
                dval_release(st, key);
            return MDS_OK;
        }

        mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
        uint32_t cap = mds_eh_part_cap(ph);
        int rehashed = 0;
        if (ph->count + ph->tombstones >= cap) {
            if (ph->tombstones > ph->count / 2u && ph->count < cap) {
                rc = mds_eh_rehash_part_inplace(pbase, mds_store_part_size(st));
                if (rc != MDS_OK) {
                    mds_part_release_rw(st, pid, 0);
                    return rc;
                }
                rehashed = 1;
            } else {
                mds_part_release_rw(st, pid, 0);
                rc = mds_eh_split_part(st, pid);
                if (rc != MDS_OK)
                    return rc;
                continue;
            }
        }

        rc = mds_eh_part_insert_raw(pbase, h, key, val);
        if (rc != MDS_OK) {
            mds_part_release_rw(st, pid, rehashed);
            rc = mds_eh_split_part(st, pid);
            if (rc != MDS_OK)
                return rc;
            continue;
        }
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        pe->item_count = ph->count;
        (void)mds_bloom64_add(&pe->bloom64, h);
        mds_eh_smeta(st)->size++;
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, pid, 1);
        return MDS_OK;
    }
    return MDS_ERR_FULL;
}

int mds_ehash_del(mds_store_t* st, dval_t key, int* out_existed)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_existed)
        *out_existed = 0;

    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    if (sm->size == 0u)
        return MDS_OK;

    uint64_t h = dval_hash(st, key);
    const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = dir[mds_eh_dir_idx(h, sm->global_depth)];
    mds_part_entry_t* pe = mds_store_part_entry(st, pid);
    if (!pe || pe->item_count == 0u || !mds_bloom64_may_contain(pe->bloom64, h))
        return MDS_OK;

    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;

    uint32_t idx = 0u;
    if (!mds_eh_part_find_slot(st, pbase, h, key, &idx)) {
        mds_part_release_rw(st, pid, 0);
        return MDS_OK;
    }

    mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
    uint8_t* ctrl = (uint8_t*)pbase + sizeof(mds_eh_part_hdr_t);
    mds_eh_slot_t* slots = (mds_eh_slot_t*)(void*)((uint8_t*)pbase + ph->slots_off);
    dval_t old_k = slots[idx].key;
    dval_t old_v = slots[idx].val;
    ctrl[idx] = MDS_EH_CTRL_DEL;
    ph->count--;
    ph->tombstones++;
    pe->item_count = ph->count;
    if (sm->size > 0u)
        sm->size--;
    mds_store_mark_meta_dirty(st);
    mds_part_release_rw(st, pid, 1);

    if (dval_is_ref(old_k))
        dval_release(st, old_k);
    if (dval_is_ref(old_v))
        dval_release(st, old_v);
    if (out_existed)
        *out_existed = 1;
    return MDS_OK;
}

int mds_ehash_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);

    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    memset(sm, 0, sizeof(*sm));
    return mds_ehash_init(st);
}

int mds_ehash_get_many(mds_store_t* st, const dval_t* keys, size_t n, dval_t* out_vals, uint8_t* out_found)
{
    if (!st || (!keys && n > 0) || (!out_found && n > 0))
        return MDS_ERR_INVALID;
    if (n == 0)
        return MDS_OK;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);

    // Scatter-gather prefetch across touched partitions first
    uint32_t pf_ids[64];
    size_t pos = 0;
    while (pos < n) {
        size_t chunk = n - pos;
        if (chunk > 64u)
            chunk = 64u;
        size_t pfn = 0;
        for (size_t i = 0; i < chunk; i++) {
            uint64_t h = dval_hash(st, keys[pos + i]);
            uint32_t pid = dir[mds_eh_dir_idx(h, sm->global_depth)];
            const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
            if (pe && pe->item_count > 0u && mds_bloom64_may_contain(pe->bloom64, h))
                pf_ids[pfn++] = pid;
        }
        if (pfn > 0)
            mds_part_prefetch(st, pf_ids, pfn, 0);
        for (size_t i = 0; i < chunk; i++) {
            int found = 0;
            dval_t val = dval_undef();
            int rc = mds_ehash_get(st, keys[pos + i], &val, &found);
            if (rc != MDS_OK)
                return rc;
            out_found[pos + i] = (uint8_t)found;
            if (out_vals)
                out_vals[pos + i] = val;
        }
        pos += chunk;
    }
    return MDS_OK;
}

static uint64_t mds_eh_raw_hash(uint8_t key_kind, const uint8_t* data, size_t len)
{
    uint64_t salt = (key_kind == (uint8_t)MDS_VAL_STR_REF) ? 0x5000000000000005ull : 0x6000000000000006ull;
    return mds_hash_bytes(data, len) ^ salt;
}

static int mds_eh_dval_eq_raw(mds_store_t* st, dval_t dv, uint8_t key_kind, const uint8_t* data, size_t len)
{
    uint8_t t = dval_tag(dv);
    if (key_kind == (uint8_t)MDS_VAL_STR_REF) {
        if (t == (uint8_t)MDS_VAL_STR_INLINE) {
            char tmp[15];
            size_t ilen = dval_inline_str_bytes(dv, tmp);
            return ilen == len && (len == 0u || memcmp(tmp, data, len) == 0);
        }
        if (t != (uint8_t)MDS_VAL_STR_REF)
            return 0;
    } else {
        if (t != (uint8_t)MDS_VAL_BYTES_REF)
            return 0;
    }
    if (dval_ref_len(dv) != len)
        return 0;
    uint8_t* buf = NULL;
    size_t blen = 0u;
    if (dval_read_payload(st, dv, &buf, &blen) != MDS_OK)
        return 0;
    int eq = (blen == len && (len == 0u || memcmp(buf, data, len) == 0));
    free(buf);
    return eq;
}

static int mds_eh_part_find_raw(mds_store_t* st, const void* pbase, uint64_t h, uint8_t key_kind,
    const uint8_t* data, size_t len, uint32_t* out_idx)
{
    const mds_eh_part_hdr_t* ph = (const mds_eh_part_hdr_t*)pbase;
    uint32_t ng = ph->num_groups;
    if (ng == 0u)
        return 0;
    const uint8_t* ctrl = (const uint8_t*)pbase + sizeof(mds_eh_part_hdr_t);
    const mds_eh_slot_t* slots = (const mds_eh_slot_t*)(const void*)((const uint8_t*)pbase + ph->slots_off);
    uint8_t h2 = mds_eh_h2(h);
    uint32_t g = (uint32_t)(h % ng);
    for (uint32_t step = 0; step < ng; step++) {
        uint32_t gi = g + step;
        if (gi >= ng)
            gi -= ng;
        const uint8_t* gc = ctrl + gi * MDS_EH_GROUP_SZ;
        uint16_t mm = mds_eh_match_byte(gc, h2);
        while (mm != 0u) {
            uint32_t bit = (uint32_t)__builtin_ctz(mm);
            mm &= (uint16_t)(mm - 1u);
            uint32_t idx = gi * MDS_EH_GROUP_SZ + bit;
            if (slots[idx].hash == h && mds_eh_dval_eq_raw(st, slots[idx].key, key_kind, data, len)) {
                *out_idx = idx;
                return 1;
            }
        }
        if (mds_eh_match_byte(gc, MDS_EH_CTRL_EMPTY) != 0u)
            return 0;
    }
    return 0;
}

int mds_ehash_get_raw(mds_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, dval_t* out_val, int* out_found)
{
    if (!st || !out_found || (!data && len > 0u))
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    uint64_t h = mds_eh_raw_hash(key_kind, data, len);
    const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = dir[mds_eh_dir_idx(h, sm->global_depth)];
    const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
    if (!pe || pe->item_count == 0u || !mds_bloom64_may_contain(pe->bloom64, h))
        return MDS_OK;
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint32_t idx = 0u;
    if (mds_eh_part_find_raw(st, pbase, h, key_kind, data, len, &idx)) {
        const mds_eh_part_hdr_t* ph = (const mds_eh_part_hdr_t*)pbase;
        const mds_eh_slot_t* slots = (const mds_eh_slot_t*)(const void*)((const uint8_t*)pbase + ph->slots_off);
        if (out_val)
            *out_val = slots[idx].val;
        *out_found = 1;
    }
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

int mds_ehash_set_raw(mds_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, dval_t val, int* out_replaced)
{
    if (!st || (!data && len > 0u))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_replaced)
        *out_replaced = 0;

    uint64_t h = mds_eh_raw_hash(key_kind, data, len);
    for (int attempt = 0; attempt < 32; attempt++) {
        mds_ehash_smeta_t* sm = mds_eh_smeta(st);
        const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
        uint32_t pid = dir[mds_eh_dir_idx(h, sm->global_depth)];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        uint32_t idx = 0u;
        if (mds_eh_part_find_raw(st, pbase, h, key_kind, data, len, &idx)) {
            mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
            mds_eh_slot_t* slots = (mds_eh_slot_t*)(void*)((uint8_t*)pbase + ph->slots_off);
            if (out_replaced)
                *out_replaced = 1;
            int same_val = (!dval_is_ref(slots[idx].val) && !dval_is_ref(val))
                ? (slots[idx].val.lo == val.lo && slots[idx].val.hi == val.hi)
                : dval_eq(st, slots[idx].val, val);
            if (same_val) {
                if (dval_is_ref(val) && (val.lo != slots[idx].val.lo || val.hi != slots[idx].val.hi))
                    dval_release(st, val);
                mds_part_release_rw(st, pid, 0);
                return MDS_OK;
            }
            dval_t old_val = slots[idx].val;
            slots[idx].val = val;
            mds_part_release_rw(st, pid, 1);
            if (dval_is_ref(old_val))
                dval_release(st, old_val);
            return MDS_OK;
        }
        mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
        uint32_t cap = mds_eh_part_cap(ph);
        int rehashed = 0;
        if (ph->count + ph->tombstones >= cap) {
            if (ph->tombstones > ph->count / 2u && ph->count < cap) {
                rc = mds_eh_rehash_part_inplace(pbase, mds_store_part_size(st));
                if (rc != MDS_OK) {
                    mds_part_release_rw(st, pid, 0);
                    return rc;
                }
                rehashed = 1;
            } else {
                mds_part_release_rw(st, pid, 0);
                rc = mds_eh_split_part(st, pid);
                if (rc != MDS_OK)
                    return rc;
                continue;
            }
        }
        mds_part_release_rw(st, pid, rehashed);
        dval_t key = dval_undef();
        if (key_kind == (uint8_t)MDS_VAL_STR_REF)
            rc = dval_make_str(st, &mds_eh_smeta(st)->active_blob_part, (const char*)data, len, &key);
        else
            rc = dval_make_bytes(st, &mds_eh_smeta(st)->active_blob_part, data, len, &key);
        if (rc != MDS_OK)
            return rc;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            dval_release(st, key);
            return rc;
        }
        ph = (mds_eh_part_hdr_t*)pbase;
        rc = mds_eh_part_insert_raw(pbase, h, key, val);
        if (rc != MDS_OK) {
            mds_part_release_rw(st, pid, 0);
            dval_release(st, key);
            rc = mds_eh_split_part(st, pid);
            if (rc != MDS_OK)
                return rc;
            continue;
        }
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        pe->item_count = ph->count;
        (void)mds_bloom64_add(&pe->bloom64, h);
        mds_eh_smeta(st)->size++;
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, pid, 1);
        return MDS_OK;
    }
    return MDS_ERR_FULL;
}

int mds_ehash_del_raw(mds_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, int* out_existed)
{
    if (!st || (!data && len > 0u))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_existed)
        *out_existed = 0;

    mds_ehash_smeta_t* sm = mds_eh_smeta(st);
    if (sm->size == 0u)
        return MDS_OK;
    uint64_t h = mds_eh_raw_hash(key_kind, data, len);
    const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = dir[mds_eh_dir_idx(h, sm->global_depth)];
    mds_part_entry_t* pe = mds_store_part_entry(st, pid);
    if (!pe || pe->item_count == 0u || !mds_bloom64_may_contain(pe->bloom64, h))
        return MDS_OK;
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint32_t idx = 0u;
    if (!mds_eh_part_find_raw(st, pbase, h, key_kind, data, len, &idx)) {
        mds_part_release_rw(st, pid, 0);
        return MDS_OK;
    }
    mds_eh_part_hdr_t* ph = (mds_eh_part_hdr_t*)pbase;
    uint8_t* ctrl = (uint8_t*)pbase + sizeof(mds_eh_part_hdr_t);
    mds_eh_slot_t* slots = (mds_eh_slot_t*)(void*)((uint8_t*)pbase + ph->slots_off);
    dval_t old_k = slots[idx].key;
    dval_t old_v = slots[idx].val;
    ctrl[idx] = MDS_EH_CTRL_DEL;
    memset(&slots[idx], 0, sizeof(mds_eh_slot_t));
    ph->count--;
    ph->tombstones++;
    pe->item_count = ph->count;
    if (sm->size > 0u)
        sm->size--;
    mds_store_mark_meta_dirty(st);
    mds_part_release_rw(st, pid, 1);
    if (dval_is_ref(old_k))
        dval_release(st, old_k);
    if (dval_is_ref(old_v))
        dval_release(st, old_v);
    if (out_existed)
        *out_existed = 1;
    return MDS_OK;
}

int mds_ehash_foreach(mds_store_t* st, mds_ehash_visit_fn cb, void* udata)
{
    if (!st || !cb)
        return MDS_ERR_INVALID;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    if (sm->global_depth > 24u)
        return MDS_ERR_CORRUPT;
    uint32_t dir_len = 1u << sm->global_depth;
    size_t rbytes = 0u;
    const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, &rbytes);
    if (!dir || rbytes < (size_t)dir_len * sizeof(uint32_t))
        return MDS_ERR_CORRUPT;
    for (uint32_t i = 0; i < dir_len; i++) {
        uint32_t pid = dir[i];
        if (i > 0u && pid == dir[i - 1u])
            continue;
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
        if (!pe || pe->item_count == 0u)
            continue;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        const mds_eh_part_hdr_t* ph = (const mds_eh_part_hdr_t*)pbase;
        const uint8_t* ctrl = (const uint8_t*)pbase + sizeof(mds_eh_part_hdr_t);
        const mds_eh_slot_t* slots = (const mds_eh_slot_t*)(const void*)((const uint8_t*)pbase + ph->slots_off);
        uint32_t nslots = ph->num_groups * MDS_EH_GROUP_SZ;
        int stop = 0;
        for (uint32_t s = 0; s < nslots; s++) {
            if ((ctrl[s] & 0x80u) == 0u) {
                stop = cb(st, slots[s].key, slots[s].val, udata);
                if (stop != 0)
                    break;
            }
        }
        mds_part_release_ro(st, pid);
        if (stop < 0)
            return stop;
        if (stop > 0)
            return MDS_OK;
    }
    return MDS_OK;
}

int mds_ehash_verify(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    const mds_ehash_smeta_t* sm = mds_eh_smeta_const(st);
    if (sm->magic != MDS_EH_MAGIC || sm->global_depth > 24u)
        return MDS_ERR_CORRUPT;
    uint32_t dir_len = 1u << sm->global_depth;
    size_t rbytes = 0u;
    const uint32_t* dir = (const uint32_t*)mds_store_routing_ptr_const(st, &rbytes);
    if (!dir || rbytes < (size_t)dir_len * sizeof(uint32_t))
        return MDS_ERR_CORRUPT;
    uint32_t psize = mds_store_part_size(st);
    uint64_t total_items = 0u;
    for (uint32_t i = 0u; i < dir_len; i++) {
        uint32_t pid = dir[i];
        if (i > 0u && pid == dir[i - 1u])
            continue;
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
        if (!pe)
            return MDS_ERR_CORRUPT;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        const mds_eh_part_hdr_t* ph = (const mds_eh_part_hdr_t*)pbase;
        int ok = (ph->magic == MDS_EH_MAGIC && ph->local_depth <= sm->global_depth && ph->num_groups > 0u
            && ph->slots_off >= sizeof(mds_eh_part_hdr_t) + (size_t)ph->num_groups * MDS_EH_GROUP_SZ
            && ph->slots_off <= psize
            && (size_t)ph->num_groups * MDS_EH_GROUP_SZ <= (psize - ph->slots_off) / sizeof(mds_eh_slot_t)
            && ph->count <= ph->num_groups * MDS_EH_GROUP_SZ);
        if (ok)
            total_items += ph->count;
        mds_part_release_ro(st, pid);
        if (!ok)
            return MDS_ERR_CORRUPT;
    }
    if (total_items != sm->size)
        return MDS_ERR_CORRUPT;
    return MDS_OK;
}
