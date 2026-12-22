#include "mds-sbpt.h"
#include "mds-alloc.h"

#include <math.h>
#include <stdlib.h>

// =========================================================================
// Shared UTF-8 dval string comparison helpers (zero-alloc for inline & single-chunk refs)
// =========================================================================

static int mds_dval_cmp_raw_str(mds_store_t* st, dval_t dv, const char* s, size_t len)
{
    uint8_t t = dval_tag(dv);
    if (t == (uint8_t)MDS_VAL_STR_INLINE) {
        char tmp[15];
        size_t dl = dval_inline_str_bytes(dv, tmp);
        size_t mn = dl < len ? dl : len;
        int c = mn ? memcmp(tmp, s, mn) : 0;
        if (c != 0)
            return c < 0 ? -1 : 1;
        return (dl > len) - (dl < len);
    }
    if (st && (dval_meta(dv) & MDS_VAL_META_CHUNKED) == 0u) {
        uint32_t pid = dval_ref_part(dv);
        uint32_t dl = dval_ref_len(dv);
        const void* pbase = NULL;
        if (mds_part_acquire_ro(st, pid, &pbase) != MDS_OK)
            return 0;
        const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
        uint32_t ulen = 0u;
        const void* ptr = (ph->part_size == mds_store_part_size(st))
            ? mds_palloc_ptr_const(pbase, dval_ref_off(dv), &ulen)
            : NULL;
        int res = 0;
        if (ptr && ulen == dl) {
            size_t mn = dl < len ? dl : len;
            int c = mn ? memcmp(ptr, s, mn) : 0;
            res = (c != 0) ? (c < 0 ? -1 : 1) : ((dl > len) - (dl < len));
        }
        mds_part_release_ro(st, pid);
        return res;
    }
    uint8_t* buf = NULL;
    size_t bl = 0u;
    if (dval_read_payload(st, dv, &buf, &bl) != MDS_OK)
        return 0;
    size_t mn = bl < len ? bl : len;
    int c = mn ? memcmp(buf, s, mn) : 0;
    free(buf);
    if (c != 0)
        return c < 0 ? -1 : 1;
    return (bl > len) - (bl < len);
}

static int mds_dval_starts_with(mds_store_t* st, dval_t dv, const char* pfx, size_t plen)
{
    if (plen == 0u)
        return 1;
    if (dval_tag(dv) == (uint8_t)MDS_VAL_STR_INLINE) {
        char tmp[15];
        size_t dl = dval_inline_str_bytes(dv, tmp);
        return dl >= plen && memcmp(tmp, pfx, plen) == 0;
    }
    uint32_t rlen = dval_ref_len(dv);
    if (rlen < plen)
        return 0;
    if (st && (dval_meta(dv) & MDS_VAL_META_CHUNKED) == 0u) {
        uint32_t pid = dval_ref_part(dv);
        const void* pbase = NULL;
        if (mds_part_acquire_ro(st, pid, &pbase) != MDS_OK)
            return 0;
        const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
        uint32_t ulen = 0u;
        const void* ptr = (ph->part_size == mds_store_part_size(st))
            ? mds_palloc_ptr_const(pbase, dval_ref_off(dv), &ulen)
            : NULL;
        int ok = (ptr && ulen == rlen && memcmp(ptr, pfx, plen) == 0);
        mds_part_release_ro(st, pid);
        return ok;
    }
    uint8_t* buf = NULL;
    size_t bl = 0u;
    if (dval_read_payload(st, dv, &buf, &bl) != MDS_OK)
        return 0;
    int ok = (bl >= plen && memcmp(buf, pfx, plen) == 0);
    free(buf);
    return ok;
}

// =========================================================================
// Partitioned String-Key B+Tree (mds_sbpt)
// =========================================================================

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t cap;
    uint32_t reserved;
} mds_sbpt_phdr_t;

_Static_assert(sizeof(mds_sbpt_phdr_t) == 16, "mds_sbpt_phdr_t must be 16 bytes");

static mds_sbpt_smeta_t* mds_sb_sm(mds_store_t* st)
{
    return (mds_sbpt_smeta_t*)mds_store_smeta(st);
}

static const mds_sbpt_smeta_t* mds_sb_sm_const(const mds_store_t* st)
{
    return (const mds_sbpt_smeta_t*)mds_store_smeta_const(st);
}

static mds_sbpt_kv_t* mds_sb_kvs(void* pbase)
{
    return (mds_sbpt_kv_t*)(void*)((uint8_t*)pbase + sizeof(mds_sbpt_phdr_t));
}

static const mds_sbpt_kv_t* mds_sb_kvs_const(const void* pbase)
{
    return (const mds_sbpt_kv_t*)(const void*)((const uint8_t*)pbase + sizeof(mds_sbpt_phdr_t));
}

static uint32_t mds_sb_max_cap(const mds_store_t* st)
{
    uint32_t ps = mds_store_part_size(st);
    return (ps > sizeof(mds_sbpt_phdr_t))
        ? ((ps - (uint32_t)sizeof(mds_sbpt_phdr_t)) / (uint32_t)sizeof(mds_sbpt_kv_t)) : 0u;
}

static int mds_sb_part_valid(const mds_store_t* st, const void* pbase)
{
    const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
    uint32_t mc = mds_sb_max_cap(st);
    return ph->magic == MDS_SBPT_MAGIC && ph->cap <= mc && ph->count <= ph->cap;
}

static void mds_sb_init_part(void* pbase, uint32_t psize)
{
    mds_sbpt_phdr_t* ph = (mds_sbpt_phdr_t*)pbase;
    memset(ph, 0, sizeof(*ph));
    ph->magic = MDS_SBPT_MAGIC;
    ph->count = 0u;
    ph->cap = (psize - (uint32_t)sizeof(mds_sbpt_phdr_t)) / (uint32_t)sizeof(mds_sbpt_kv_t);
}

static uint32_t mds_sb_lower_bound(mds_store_t* st, const mds_sbpt_kv_t* kvs, uint32_t n,
    const char* key, size_t klen)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (mds_dval_cmp_raw_str(st, kvs[mid].key, key, klen) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

// Find the partition slot whose last key >= key (or last partition)
static int mds_sb_find_part(mds_store_t* st, const char* key, size_t klen, uint32_t* out_slot)
{
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (sm->num_parts == 0u)
        return MDS_ERR_CORRUPT;
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t lo = 0u, hi = sm->num_parts - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t probe = mid;
        int found_nonempty = 0;
        int cmp = -1;
        while (probe >= lo) {
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, order[probe], &pbase);
            if (rc != MDS_OK)
                return rc;
            if (!mds_sb_part_valid(st, pbase)) {
                mds_part_release_ro(st, order[probe]);
                return MDS_ERR_CORRUPT;
            }
            const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
            if (ph->count > 0u) {
                const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
                cmp = mds_dval_cmp_raw_str(st, kvs[ph->count - 1u].key, key, klen);
                found_nonempty = 1;
            }
            mds_part_release_ro(st, order[probe]);
            if (found_nonempty || probe == lo)
                break;
            probe--;
        }
        if (!found_nonempty) {
            lo = mid + 1u;
        } else if (cmp < 0) {
            lo = mid + 1u;
        } else {
            hi = probe;
        }
    }
    *out_slot = lo;
    return MDS_OK;
}

static int mds_sb_split_part(mds_store_t* st, uint32_t pslot)
{
    uint32_t np = mds_sb_sm_const(st)->num_parts;
    uint32_t pid0 = ((const uint32_t*)mds_store_routing_ptr_const(st, NULL))[pslot];
    uint32_t pid1 = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid1);
    if (rc != MDS_OK)
        return rc;

    void* p0 = NULL;
    void* p1 = NULL;
    rc = mds_part_acquire_rw(st, pid0, &p0);
    if (rc != MDS_OK) {
        (void)mds_part_free(st, pid1);
        return rc;
    }
    if (!mds_sb_part_valid(st, p0) || !mds_store_part_entry(st, pid0) || !mds_store_part_entry(st, pid1)) {
        mds_part_release_rw(st, pid0, 0);
        (void)mds_part_free(st, pid1);
        return MDS_ERR_CORRUPT;
    }
    rc = mds_part_acquire_rw(st, pid1, &p1);
    if (rc != MDS_OK) {
        mds_part_release_rw(st, pid0, 0);
        (void)mds_part_free(st, pid1);
        return rc;
    }
    // Reserve routing slot BEFORE mutating p0 so resize failure leaves p0 intact
    rc = mds_store_routing_resize(st, (size_t)(np + 1u) * sizeof(uint32_t));
    if (rc != MDS_OK) {
        mds_part_release_rw(st, pid1, 0);
        (void)mds_part_free(st, pid1);
        mds_part_release_rw(st, pid0, 0);
        return rc;
    }
    mds_sb_init_part(p1, mds_store_part_size(st));
    mds_sbpt_phdr_t* h0 = (mds_sbpt_phdr_t*)p0;
    mds_sbpt_phdr_t* h1 = (mds_sbpt_phdr_t*)p1;
    uint32_t left = h0->count / 2u;
    uint32_t right = h0->count - left;
    memcpy(mds_sb_kvs(p1), mds_sb_kvs(p0) + left, (size_t)right * sizeof(mds_sbpt_kv_t));
    h0->count = left;
    h1->count = right;

    mds_part_entry_t* pe0 = mds_store_part_entry(st, pid0);
    mds_part_entry_t* pe1 = mds_store_part_entry(st, pid1);
    if (pe0)
        pe0->item_count = left;
    if (pe1)
        pe1->item_count = right;
    mds_part_release_rw(st, pid1, 1);
    mds_part_release_rw(st, pid0, 1);

    uint32_t* order = (uint32_t*)mds_store_routing_ptr(st, NULL);
    if (pslot + 1u < np)
        memmove(&order[pslot + 2u], &order[pslot + 1u], (size_t)(np - pslot - 1u) * sizeof(uint32_t));
    order[pslot + 1u] = pid1;
    mds_sb_sm(st)->num_parts = np + 1u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_sbpt_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_sbpt_smeta_t* sm = mds_sb_sm(st);
    if (sm->magic == MDS_SBPT_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pid = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
    if (rc != MDS_OK)
        return rc;
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    mds_sb_init_part(pbase, mds_store_part_size(st));
    mds_part_release_rw(st, pid, 1);

    rc = mds_store_routing_resize(st, sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    ((uint32_t*)mds_store_routing_ptr(st, NULL))[0] = pid;
    sm = mds_sb_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_SBPT_MAGIC;
    sm->num_parts = 1u;
    sm->active_blob_part = MDS_INVALID_ID;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint64_t mds_sbpt_size(const mds_store_t* st)
{
    return st ? mds_sb_sm_const(st)->size : 0u;
}

uint32_t* mds_sbpt_blob_part_ptr(mds_store_t* st)
{
    return &mds_sb_sm(st)->active_blob_part;
}

int mds_sbpt_set(mds_store_t* st, const char* key, size_t klen, dval_t val, int* out_replaced)
{
    if (!st || (!key && klen > 0u))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_replaced)
        *out_replaced = 0;

    for (int attempt = 0; attempt < 8; attempt++) {
        uint32_t pslot = 0u;
        int rc = mds_sb_find_part(st, key, klen, &pslot);
        if (rc != MDS_OK)
            return rc;
        uint32_t pid = ((const uint32_t*)mds_store_routing_ptr_const(st, NULL))[pslot];
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_sbpt_phdr_t* ph = (mds_sbpt_phdr_t*)pbase;
        if (!mds_sb_part_valid(st, pbase)) {
            mds_part_release_rw(st, pid, 0);
            return MDS_ERR_CORRUPT;
        }
        mds_sbpt_kv_t* kvs = mds_sb_kvs(pbase);
        uint32_t idx = mds_sb_lower_bound(st, kvs, ph->count, key, klen);
        if (idx < ph->count && mds_dval_cmp_raw_str(st, kvs[idx].key, key, klen) == 0) {
            if (out_replaced)
                *out_replaced = 1;
            dval_t old_v = kvs[idx].val;
            kvs[idx].val = val;
            mds_part_release_rw(st, pid, 1);
            if (dval_is_ref(old_v) && (old_v.lo != val.lo || old_v.hi != val.hi))
                dval_release(st, old_v);
            return MDS_OK;
        }
        if (ph->count >= ph->cap) {
            mds_part_release_rw(st, pid, 0);
            rc = mds_sb_split_part(st, pslot);
            if (rc != MDS_OK)
                return rc;
            continue;
        }
        mds_part_release_rw(st, pid, 0);
        dval_t kd = dval_undef();
        rc = dval_make_str(st, &mds_sb_sm(st)->active_blob_part, key, klen, &kd);
        if (rc != MDS_OK)
            return rc;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            dval_release(st, kd);
            return rc;
        }
        ph = (mds_sbpt_phdr_t*)pbase;
        kvs = mds_sb_kvs(pbase);
        if (idx < ph->count)
            memmove(&kvs[idx + 1u], &kvs[idx], (size_t)(ph->count - idx) * sizeof(mds_sbpt_kv_t));
        kvs[idx].key = kd;
        kvs[idx].val = val;
        ph->count++;
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        if (pe)
            pe->item_count = ph->count;
        mds_sb_sm(st)->size++;
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, pid, 1);
        return MDS_OK;
    }
    return MDS_ERR_FULL;
}

int mds_sbpt_get(mds_store_t* st, const char* key, size_t klen, dval_t* out_val, int* out_found)
{
    if (!st || (!key && klen > 0u) || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    if (mds_sb_sm_const(st)->size == 0u)
        return MDS_OK;
    uint32_t pslot = 0u;
    int rc = mds_sb_find_part(st, key, klen, &pslot);
    if (rc != MDS_OK)
        return rc;
    uint32_t pid = ((const uint32_t*)mds_store_routing_ptr_const(st, NULL))[pslot];
    const void* pbase = NULL;
    rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
    if (!mds_sb_part_valid(st, pbase)) {
        mds_part_release_ro(st, pid);
        return MDS_ERR_CORRUPT;
    }
    const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
    uint32_t idx = mds_sb_lower_bound(st, kvs, ph->count, key, klen);
    if (idx < ph->count && mds_dval_cmp_raw_str(st, kvs[idx].key, key, klen) == 0) {
        if (out_val)
            *out_val = kvs[idx].val;
        *out_found = 1;
    }
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

int mds_sbpt_del(mds_store_t* st, const char* key, size_t klen, int* out_existed)
{
    if (!st || (!key && klen > 0u) || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_existed = 0;
    if (mds_sb_sm_const(st)->size == 0u)
        return MDS_OK;
    uint32_t pslot = 0u;
    int rc = mds_sb_find_part(st, key, klen, &pslot);
    if (rc != MDS_OK)
        return rc;
    uint32_t pid = ((const uint32_t*)mds_store_routing_ptr_const(st, NULL))[pslot];
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    mds_sbpt_phdr_t* ph = (mds_sbpt_phdr_t*)pbase;
    if (!mds_sb_part_valid(st, pbase)) {
        mds_part_release_rw(st, pid, 0);
        return MDS_ERR_CORRUPT;
    }
    mds_sbpt_kv_t* kvs = mds_sb_kvs(pbase);
    uint32_t idx = mds_sb_lower_bound(st, kvs, ph->count, key, klen);
    if (idx >= ph->count || mds_dval_cmp_raw_str(st, kvs[idx].key, key, klen) != 0) {
        mds_part_release_rw(st, pid, 0);
        return MDS_OK;
    }
    dval_t old_k = kvs[idx].key;
    dval_t old_v = kvs[idx].val;
    if (idx + 1u < ph->count)
        memmove(&kvs[idx], &kvs[idx + 1u], (size_t)(ph->count - idx - 1u) * sizeof(mds_sbpt_kv_t));
    ph->count--;
    uint32_t rem_cnt = ph->count;
    mds_part_entry_t* pe = mds_store_part_entry(st, pid);
    if (pe)
        pe->item_count = rem_cnt;
    mds_sbpt_smeta_t* sm = mds_sb_sm(st);
    sm->size--;
    mds_store_mark_meta_dirty(st);
    mds_part_release_rw(st, pid, 1);
    if (rem_cnt == 0u && sm->num_parts > 1u) {
        uint32_t* order = (uint32_t*)mds_store_routing_ptr(st, NULL);
        if (pslot + 1u < sm->num_parts)
            memmove(&order[pslot], &order[pslot + 1u], (size_t)(sm->num_parts - pslot - 1u) * sizeof(uint32_t));
        sm->num_parts--;
        (void)mds_part_free(st, pid);
        mds_store_mark_meta_dirty(st);
    }
    if (dval_is_ref(old_k))
        dval_release(st, old_k);
    if (dval_is_ref(old_v))
        dval_release(st, old_v);
    *out_existed = 1;
    return MDS_OK;
}

int mds_sbpt_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_sb_sm(st), 0, sizeof(mds_sbpt_smeta_t));
    return mds_sbpt_init(st);
}

int mds_sbpt_first(mds_store_t* st, dval_t* out_key, dval_t* out_val, int* out_found)
{
    *out_found = 0;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, order[p]);
        if (!pe)
            return MDS_ERR_CORRUPT;
        if (pe->item_count == 0u)
            continue;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, order[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        if (!mds_sb_part_valid(st, pbase)) {
            mds_part_release_ro(st, order[p]);
            return MDS_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        if (ph->count > 0u) {
            if (out_key)
                *out_key = kvs[0].key;
            if (out_val)
                *out_val = kvs[0].val;
            *out_found = 1;
        }
        mds_part_release_ro(st, order[p]);
        if (*out_found)
            return MDS_OK;
    }
    return MDS_OK;
}

int mds_sbpt_last(mds_store_t* st, dval_t* out_key, dval_t* out_val, int* out_found)
{
    *out_found = 0;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    for (uint32_t p = sm->num_parts; p-- > 0u;) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, order[p]);
        if (!pe)
            return MDS_ERR_CORRUPT;
        if (pe->item_count == 0u)
            continue;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, order[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        if (!mds_sb_part_valid(st, pbase)) {
            mds_part_release_ro(st, order[p]);
            return MDS_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        if (ph->count > 0u) {
            if (out_key)
                *out_key = kvs[ph->count - 1u].key;
            if (out_val)
                *out_val = kvs[ph->count - 1u].val;
            *out_found = 1;
        }
        mds_part_release_ro(st, order[p]);
        if (*out_found)
            return MDS_OK;
    }
    return MDS_OK;
}

int mds_sbpt_floor(mds_store_t* st, const char* key, size_t klen, int strict, dval_t* out_key, int* out_found)
{
    *out_found = 0;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    uint32_t pslot = 0u;
    int rc = mds_sb_find_part(st, key, klen, &pslot);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    for (uint32_t p = pslot + 1u; p-- > 0u;) {
        const void* pbase = NULL;
        rc = mds_part_acquire_ro(st, order[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        if (!mds_sb_part_valid(st, pbase)) {
            mds_part_release_ro(st, order[p]);
            return MDS_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        if (ph->count > 0u) {
            uint32_t idx = mds_sb_lower_bound(st, kvs, ph->count, key, klen);
            if (!strict && idx < ph->count && mds_dval_cmp_raw_str(st, kvs[idx].key, key, klen) == 0) {
                *out_key = kvs[idx].key;
                *out_found = 1;
                mds_part_release_ro(st, order[p]);
                return MDS_OK;
            }
            if (idx > 0u) {
                *out_key = kvs[idx - 1u].key;
                *out_found = 1;
                mds_part_release_ro(st, order[p]);
                return MDS_OK;
            }
        }
        mds_part_release_ro(st, order[p]);
    }
    return MDS_OK;
}

int mds_sbpt_ceil(mds_store_t* st, const char* key, size_t klen, int strict, dval_t* out_key, int* out_found)
{
    *out_found = 0;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    uint32_t pslot = 0u;
    int rc = mds_sb_find_part(st, key, klen, &pslot);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    for (uint32_t p = pslot; p < sm->num_parts; p++) {
        const void* pbase = NULL;
        rc = mds_part_acquire_ro(st, order[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        if (!mds_sb_part_valid(st, pbase)) {
            mds_part_release_ro(st, order[p]);
            return MDS_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        if (ph->count > 0u) {
            uint32_t idx = mds_sb_lower_bound(st, kvs, ph->count, key, klen);
            if (strict && idx < ph->count && mds_dval_cmp_raw_str(st, kvs[idx].key, key, klen) == 0)
                idx++;
            if (idx < ph->count) {
                *out_key = kvs[idx].key;
                *out_found = 1;
                mds_part_release_ro(st, order[p]);
                return MDS_OK;
            }
        }
        mds_part_release_ro(st, order[p]);
    }
    return MDS_OK;
}

int mds_sbpt_rank(mds_store_t* st, const char* key, size_t klen, uint64_t* out_rank)
{
    *out_rank = 0u;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    uint32_t pslot = 0u;
    int rc = mds_sb_find_part(st, key, klen, &pslot);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint64_t rank = 0u;
    for (uint32_t p = 0; p < pslot; p++) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, order[p]);
        if (!pe)
            return MDS_ERR_CORRUPT;
        rank += pe->item_count;
    }
    const void* pbase = NULL;
    rc = mds_part_acquire_ro(st, order[pslot], &pbase);
    if (rc != MDS_OK)
        return rc;
    if (!mds_sb_part_valid(st, pbase)) {
        mds_part_release_ro(st, order[pslot]);
        return MDS_ERR_CORRUPT;
    }
    const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
    rank += mds_sb_lower_bound(st, mds_sb_kvs_const(pbase), ph->count, key, klen);
    mds_part_release_ro(st, order[pslot]);
    *out_rank = rank;
    return MDS_OK;
}

int mds_sbpt_at(mds_store_t* st, uint64_t idx, dval_t* out_key, dval_t* out_val, int* out_found)
{
    *out_found = 0;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (idx >= sm->size)
        return MDS_OK;
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint64_t rem = idx;
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, order[p]);
        if (!pe)
            return MDS_ERR_CORRUPT;
        uint32_t cnt = pe->item_count;
        if (rem < cnt) {
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, order[p], &pbase);
            if (rc != MDS_OK)
                return rc;
            const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
            if (!mds_sb_part_valid(st, pbase) || rem >= ph->count) {
                mds_part_release_ro(st, order[p]);
                return MDS_ERR_CORRUPT;
            }
            const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
            if (out_key)
                *out_key = kvs[rem].key;
            if (out_val)
                *out_val = kvs[rem].val;
            mds_part_release_ro(st, order[p]);
            *out_found = 1;
            return MDS_OK;
        }
        rem -= cnt;
    }
    return MDS_OK;
}

static int mds_sb_push_item(mds_sbpt_kv_t** arr, size_t* n, size_t* cap, const mds_sbpt_kv_t* item)
{
    if (*n == *cap) {
        size_t nc = *cap ? (*cap << 1) : 32u;
        if (nc > SIZE_MAX / sizeof(mds_sbpt_kv_t))
            return MDS_ERR_OOM;
        mds_sbpt_kv_t* na = *arr ? (mds_sbpt_kv_t*)realloc(*arr, nc * sizeof(mds_sbpt_kv_t))
                                 : (mds_sbpt_kv_t*)malloc(nc * sizeof(mds_sbpt_kv_t));
        if (!na)
            return MDS_ERR_OOM;
        *arr = na;
        *cap = nc;
    }
    (*arr)[(*n)++] = *item;
    return MDS_OK;
}

int mds_sbpt_range(mds_store_t* st, int has_lo, const char* lo, size_t lo_len,
    int has_hi, const char* hi, size_t hi_len, int reverse, size_t limit,
    mds_sbpt_kv_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (sm->size == 0u || limit == 0u)
        return MDS_OK;
    if (has_lo && has_hi) {
        size_t mn = lo_len < hi_len ? lo_len : hi_len;
        int c = mn ? memcmp(lo, hi, mn) : 0;
        if (c > 0 || (c == 0 && lo_len > hi_len))
            return MDS_OK;
    }
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    mds_sbpt_kv_t* arr = NULL;
    size_t n = 0u, cap = 0u;

    if (!reverse) {
        uint32_t start_p = 0u;
        if (has_lo) {
            int rc = mds_sb_find_part(st, lo, lo_len, &start_p);
            if (rc != MDS_OK)
                return rc;
        }
        for (uint32_t p = start_p; p < sm->num_parts && n < limit; p++) {
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, order[p], &pbase);
            if (rc != MDS_OK) {
                free(arr);
                return rc;
            }
            if (!mds_sb_part_valid(st, pbase)) {
                mds_part_release_ro(st, order[p]);
                free(arr);
                return MDS_ERR_CORRUPT;
            }
            const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
            const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
            uint32_t i = (has_lo && p == start_p) ? mds_sb_lower_bound(st, kvs, ph->count, lo, lo_len) : 0u;
            int stop = 0;
            for (; i < ph->count && n < limit; i++) {
                if (has_hi && mds_dval_cmp_raw_str(st, kvs[i].key, hi, hi_len) > 0) {
                    stop = 1;
                    break;
                }
                if (mds_sb_push_item(&arr, &n, &cap, &kvs[i]) != MDS_OK) {
                    mds_part_release_ro(st, order[p]);
                    free(arr);
                    return MDS_ERR_OOM;
                }
            }
            mds_part_release_ro(st, order[p]);
            if (stop)
                break;
        }
    } else {
        uint32_t end_p = sm->num_parts - 1u;
        if (has_hi) {
            int rc = mds_sb_find_part(st, hi, hi_len, &end_p);
            if (rc != MDS_OK)
                return rc;
        }
        for (uint32_t p = end_p + 1u; p-- > 0u && n < limit;) {
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, order[p], &pbase);
            if (rc != MDS_OK) {
                free(arr);
                return rc;
            }
            if (!mds_sb_part_valid(st, pbase)) {
                mds_part_release_ro(st, order[p]);
                free(arr);
                return MDS_ERR_CORRUPT;
            }
            const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
            const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
            int stop = 0;
            for (uint32_t i = ph->count; i-- > 0u && n < limit;) {
                if (has_hi && mds_dval_cmp_raw_str(st, kvs[i].key, hi, hi_len) > 0)
                    continue;
                if (has_lo && mds_dval_cmp_raw_str(st, kvs[i].key, lo, lo_len) < 0) {
                    stop = 1;
                    break;
                }
                if (mds_sb_push_item(&arr, &n, &cap, &kvs[i]) != MDS_OK) {
                    mds_part_release_ro(st, order[p]);
                    free(arr);
                    return MDS_ERR_OOM;
                }
            }
            mds_part_release_ro(st, order[p]);
            if (stop)
                break;
        }
    }
    *out_items = arr;
    *out_n = n;
    return MDS_OK;
}

int mds_sbpt_prefix(mds_store_t* st, const char* pfx, size_t pfx_len, size_t limit,
    mds_sbpt_kv_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (sm->size == 0u || limit == 0u)
        return MDS_OK;
    uint32_t start_p = 0u;
    int rc = mds_sb_find_part(st, pfx, pfx_len, &start_p);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    mds_sbpt_kv_t* arr = NULL;
    size_t n = 0u, cap = 0u;
    for (uint32_t p = start_p; p < sm->num_parts && n < limit; p++) {
        const void* pbase = NULL;
        rc = mds_part_acquire_ro(st, order[p], &pbase);
        if (rc != MDS_OK) {
            free(arr);
            return rc;
        }
        if (!mds_sb_part_valid(st, pbase)) {
            mds_part_release_ro(st, order[p]);
            free(arr);
            return MDS_ERR_CORRUPT;
        }
        const mds_sbpt_phdr_t* ph = (const mds_sbpt_phdr_t*)pbase;
        const mds_sbpt_kv_t* kvs = mds_sb_kvs_const(pbase);
        uint32_t i = (p == start_p) ? mds_sb_lower_bound(st, kvs, ph->count, pfx, pfx_len) : 0u;
        int stop = 0;
        for (; i < ph->count && n < limit; i++) {
            if (!mds_dval_starts_with(st, kvs[i].key, pfx, pfx_len)) {
                stop = 1;
                break;
            }
            if (mds_sb_push_item(&arr, &n, &cap, &kvs[i]) != MDS_OK) {
                mds_part_release_ro(st, order[p]);
                free(arr);
                return MDS_ERR_OOM;
            }
        }
        mds_part_release_ro(st, order[p]);
        if (stop)
            break;
    }
    *out_items = arr;
    *out_n = n;
    return MDS_OK;
}

int mds_sbpt_delete_range(mds_store_t* st, const char* lo, size_t lo_len,
    const char* hi, size_t hi_len, uint64_t* out_removed)
{
    if (!st || !out_removed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_removed = 0u;
    const mds_sbpt_smeta_t* sm = mds_sb_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    uint32_t start_p = 0u;
    int rc = mds_sb_find_part(st, lo, lo_len, &start_p);
    if (rc != MDS_OK)
        return rc;
    uint64_t removed = 0u;
    for (uint32_t p = start_p; p < mds_sb_sm_const(st)->num_parts; p++) {
        uint32_t pid = ((const uint32_t*)mds_store_routing_ptr_const(st, NULL))[p];
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_sbpt_phdr_t* ph = (mds_sbpt_phdr_t*)pbase;
        if (!mds_sb_part_valid(st, pbase)) {
            mds_part_release_rw(st, pid, 0);
            return MDS_ERR_CORRUPT;
        }
        mds_sbpt_kv_t* kvs = mds_sb_kvs(pbase);
        uint32_t w = 0u;
        int stop = 0;
        dval_t* to_free = NULL;
        size_t fn = 0u, fcap = 0u;
        for (uint32_t i = 0; i < ph->count; i++) {
            int clo = mds_dval_cmp_raw_str(st, kvs[i].key, lo, lo_len);
            int chi = mds_dval_cmp_raw_str(st, kvs[i].key, hi, hi_len);
            if (clo >= 0 && chi <= 0) {
                if (dval_is_ref(kvs[i].key) || dval_is_ref(kvs[i].val)) {
                    if (fn + 2u > fcap) {
                        size_t nc = fcap ? (fcap << 1) : 32u;
                        dval_t* nf = to_free ? (dval_t*)realloc(to_free, nc * sizeof(dval_t))
                                             : (dval_t*)malloc(nc * sizeof(dval_t));
                        if (nf) {
                            to_free = nf;
                            fcap = nc;
                        }
                    }
                    if (to_free && fn + 2u <= fcap) {
                        if (dval_is_ref(kvs[i].key))
                            to_free[fn++] = kvs[i].key;
                        if (dval_is_ref(kvs[i].val))
                            to_free[fn++] = kvs[i].val;
                    }
                }
                removed++;
            } else {
                if (w != i)
                    kvs[w] = kvs[i];
                w++;
                if (chi > 0)
                    stop = 1;
            }
        }
        int dirty = (w != ph->count);
        ph->count = w;
        if (dirty) {
            mds_part_entry_t* pe = mds_store_part_entry(st, pid);
            if (pe)
                pe->item_count = w;
            mds_store_mark_meta_dirty(st);
        }
        mds_part_release_rw(st, pid, dirty);
        for (size_t i = 0; i < fn; i++)
            dval_release(st, to_free[i]);
        free(to_free);
        if (stop)
            break;
    }
    mds_sbpt_smeta_t* sm_end = mds_sb_sm(st);
    sm_end->size = (sm_end->size >= removed) ? (sm_end->size - removed) : 0u;
    if (removed > 0u && sm_end->num_parts > 1u) {
        uint32_t* order_w = (uint32_t*)mds_store_routing_ptr(st, NULL);
        uint32_t keep = 0u;
        for (uint32_t i = 0u; i < sm_end->num_parts; i++) {
            uint32_t pid = order_w[i];
            const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
            if (pe && pe->item_count == 0u
                && (keep > 0u || i + 1u < sm_end->num_parts)) {
                (void)mds_part_free(st, pid);
            } else {
                order_w[keep++] = pid;
            }
        }
        sm_end->num_parts = keep;
        mds_store_mark_meta_dirty(st);
    }
    *out_removed = removed;
    return MDS_OK;
}

// =========================================================================
// Partitioned ZSet (sorted (score, member) partitions + hash member -> score)
// =========================================================================

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t cap;
    uint32_t reserved;
} mds_zs_phdr_t;

static mds_zset_smeta_t* mds_zs_sm(mds_store_t* st)
{
    return (mds_zset_smeta_t*)mds_store_smeta(st);
}

static const mds_zset_smeta_t* mds_zs_sm_const(const mds_store_t* st)
{
    return (const mds_zset_smeta_t*)mds_store_smeta_const(st);
}

// Routing layout: [seq_pids[seq_parts], hash_pids[hash_parts]]
static const uint32_t* mds_zs_seq_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_zs_hash_pids(const mds_store_t* st, const mds_zset_smeta_t* sm)
{
    return mds_zs_seq_pids(st) + sm->seq_parts;
}

static mds_zset_entry_t* mds_zs_ents(void* pbase)
{
    return (mds_zset_entry_t*)(void*)((uint8_t*)pbase + sizeof(mds_zs_phdr_t));
}

static const mds_zset_entry_t* mds_zs_ents_const(const void* pbase)
{
    return (const mds_zset_entry_t*)(const void*)((const uint8_t*)pbase + sizeof(mds_zs_phdr_t));
}

static void mds_zs_init_seq_part(void* pbase, uint32_t psize)
{
    mds_zs_phdr_t* ph = (mds_zs_phdr_t*)pbase;
    memset(ph, 0, sizeof(*ph));
    ph->magic = MDS_ZSET_MAGIC;
    ph->count = 0u;
    ph->cap = (psize - (uint32_t)sizeof(mds_zs_phdr_t)) / (uint32_t)sizeof(mds_zset_entry_t);
}

static int mds_zs_part_valid(const mds_store_t* st, const void* pbase)
{
    const mds_zs_phdr_t* ph = (const mds_zs_phdr_t*)pbase;
    uint32_t ps = mds_store_part_size(st);
    uint32_t mc = (ps > sizeof(mds_zs_phdr_t))
        ? ((ps - (uint32_t)sizeof(mds_zs_phdr_t)) / (uint32_t)sizeof(mds_zset_entry_t))
        : 0u;
    return ph->magic == MDS_ZSET_MAGIC && ph->cap <= mc && ph->count <= ph->cap;
}

static int mds_zs_cmp_entry_raw(mds_store_t* st, const mds_zset_entry_t* e, double score, const char* mem, size_t mlen)
{
    if (e->score != score)
        return e->score < score ? -1 : 1;
    return mds_dval_cmp_raw_str(st, e->member, mem, mlen);
}

static uint32_t mds_zs_lower_bound(mds_store_t* st, const mds_zset_entry_t* ents, uint32_t n,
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

static int mds_zs_hash_find(mds_store_t* st, uint64_t h, const char* mem, size_t mlen,
    uint32_t* out_slot, double* out_score, dval_t* out_mem, int* out_found)
{
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u || sm->hash_epp == 0u)
        return MDS_ERR_CORRUPT;
    const uint32_t* hpids = mds_zs_hash_pids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hepp = sm->hash_epp;
    uint64_t hinv = mds_fastdiv32_inv(hepp);
    uint32_t idx = (uint32_t)h & mask;
    uint32_t tomb = MDS_INVALID_ID;
    mds_part_rc_t hrc;
    mds_part_rc_init(&hrc, st);
    int rc = MDS_OK;
    for (uint32_t step = 0; step < sm->hash_cap; step++) {
        uint32_t pi = mds_fastdiv32_q(idx, hepp, hinv);
        if (__builtin_expect(pi >= sm->hash_parts, 0)) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        rc = mds_part_rc_pin(&hrc, hpids[pi]);
        if (rc != MDS_OK)
            break;
        mds_zset_hslot_t sl = ((const mds_zset_hslot_t*)hrc.base)[idx - pi * hepp];
        if (sl.state == 0u) {
            if (out_slot)
                *out_slot = (tomb != MDS_INVALID_ID) ? tomb : idx;
            goto done;
        }
        if (sl.state == 2u) {
            if (tomb == MDS_INVALID_ID)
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
    if (rc == MDS_OK && out_slot)
        *out_slot = tomb;
done:
    mds_part_rc_done(&hrc);
    return rc;
}

static int mds_zs_rehash(mds_store_t* st, uint32_t new_cap)
{
    mds_zset_smeta_t* sm = mds_zs_sm(st);
    uint32_t sp = sm->seq_parts;
    uint32_t old_hp = sm->hash_parts;
    uint32_t old_hc = sm->hash_cap;
    uint32_t hepp = sm->hash_epp;
    if (hepp == 0u || new_cap == 0u)
        return MDS_ERR_CORRUPT;
    uint64_t hinv = mds_fastdiv32_inv(hepp);
    uint32_t new_hp = (new_cap + hepp - 1u) / hepp;

    uint32_t* spids = (uint32_t*)calloc((size_t)(sp ? sp : 1u), sizeof(uint32_t));
    uint32_t* old_hpids = (uint32_t*)calloc((size_t)(old_hp ? old_hp : 1u), sizeof(uint32_t));
    uint32_t* new_hpids = (uint32_t*)calloc((size_t)(new_hp ? new_hp : 1u), sizeof(uint32_t));
    if (!spids || !old_hpids || !new_hpids) {
        free(spids);
        free(old_hpids);
        free(new_hpids);
        return MDS_ERR_OOM;
    }
    if (sp > 0u)
        memcpy(spids, mds_zs_seq_pids(st), (size_t)sp * sizeof(uint32_t));
    if (old_hp > 0u)
        memcpy(old_hpids, mds_zs_hash_pids(st, sm), (size_t)old_hp * sizeof(uint32_t));

    int rc = MDS_OK;
    uint32_t alloc_hp = 0u;
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t i = 0; i < new_hp; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            break;
        new_hpids[alloc_hp++] = pid;
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            break;
        memset(pbase, 0, psize);
        mds_part_release_rw(st, pid, 1);
    }

    uint32_t live = 0u;
    if (rc == MDS_OK && old_hp > 0u) {
        uint32_t mask = new_cap - 1u;
        mds_part_rc_t orc;
        mds_part_rc_init(&orc, st);
        if (new_hp == 1u) {
            void* nbase = NULL;
            rc = mds_part_acquire_rw(st, new_hpids[0], &nbase);
            if (rc == MDS_OK) {
                mds_zset_hslot_t* nslots = (mds_zset_hslot_t*)nbase;
                for (uint32_t i = 0; i < old_hc && rc == MDS_OK; i++) {
                    uint32_t pi = mds_fastdiv32_q(i, hepp, hinv);
                    if (pi >= old_hp)
                        break;
                    rc = mds_part_rc_pin(&orc, old_hpids[pi]);
                    if (rc != MDS_OK)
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
                        rc = MDS_ERR_CORRUPT;
                }
                mds_part_release_rw(st, new_hpids[0], 1);
            }
        } else {
            for (uint32_t i = 0; i < old_hc && rc == MDS_OK; i++) {
                uint32_t pi = mds_fastdiv32_q(i, hepp, hinv);
                if (pi >= old_hp)
                    break;
                rc = mds_part_rc_pin(&orc, old_hpids[pi]);
                if (rc != MDS_OK)
                    break;
                mds_zset_hslot_t sl = ((const mds_zset_hslot_t*)orc.base)[i - pi * hepp];
                if (sl.state != 1u)
                    continue;
                uint32_t idx = (uint32_t)sl.hash & mask;
                uint32_t step = 0u;
                for (; step < new_cap; step++) {
                    uint32_t npi = mds_fastdiv32_q(idx, hepp, hinv);
                    if (npi >= new_hp) {
                        rc = MDS_ERR_CORRUPT;
                        break;
                    }
                    void* nbase = NULL;
                    rc = mds_part_acquire_rw(st, new_hpids[npi], &nbase);
                    if (rc != MDS_OK)
                        break;
                    mds_zset_hslot_t* dst = &((mds_zset_hslot_t*)nbase)[idx - npi * hepp];
                    if (dst->state == 0u) {
                        *dst = sl;
                        mds_part_release_rw(st, new_hpids[npi], 1);
                        live++;
                        break;
                    }
                    mds_part_release_rw(st, new_hpids[npi], 0);
                    idx = (idx + 1u) & mask;
                }
                if (rc == MDS_OK && step >= new_cap)
                    rc = MDS_ERR_CORRUPT;
            }
        }
        mds_part_rc_done(&orc);
    }

    if (rc == MDS_OK) {
        rc = mds_store_routing_resize(st, (size_t)(sp + new_hp) * sizeof(uint32_t));
        if (rc == MDS_OK) {
            uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
            if (sp > 0u)
                memcpy(rt, spids, (size_t)sp * sizeof(uint32_t));
            memcpy(rt + sp, new_hpids, (size_t)new_hp * sizeof(uint32_t));
            sm = mds_zs_sm(st);
            sm->hash_cap = new_cap;
            sm->hash_parts = new_hp;
            sm->hash_used = live;
            sm->hash_tombs = 0u;
            mds_store_mark_meta_dirty(st);
            for (uint32_t i = 0; i < old_hp; i++)
                (void)mds_part_free(st, old_hpids[i]);
        }
    }
    if (rc != MDS_OK) {
        for (uint32_t i = 0; i < alloc_hp; i++)
            (void)mds_part_free(st, new_hpids[i]);
    }
    free(spids);
    free(old_hpids);
    free(new_hpids);
    return rc;
}

static int mds_zs_find_seq_part(mds_store_t* st, double score, const char* mem, size_t mlen, uint32_t* out_pslot)
{
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    if (sm->seq_parts == 0u)
        return MDS_ERR_CORRUPT;
    const uint32_t* spids = mds_zs_seq_pids(st);
    uint32_t lo = 0u, hi = sm->seq_parts - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t probe = mid;
        int found_nonempty = 0;
        int cmp = -1;
        while (probe >= lo) {
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, spids[probe], &pbase);
            if (rc != MDS_OK)
                return rc;
    const mds_zs_phdr_t* ph = (const mds_zs_phdr_t*)pbase;
    uint32_t zmc = (mds_store_part_size(st) - (uint32_t)sizeof(mds_zs_phdr_t)) / (uint32_t)sizeof(mds_zset_entry_t);
    if (ph->magic != MDS_ZSET_MAGIC || ph->cap > zmc || ph->count > ph->cap) {
        mds_part_release_ro(st, spids[probe]);
        return MDS_ERR_CORRUPT;
    }
    if (ph->count > 0u) {
                const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
                cmp = mds_zs_cmp_entry_raw(st, &ents[ph->count - 1u], score, mem, mlen);
                found_nonempty = 1;
            }
            mds_part_release_ro(st, spids[probe]);
            if (found_nonempty || probe == lo)
                break;
            probe--;
        }
        if (!found_nonempty || cmp < 0)
            lo = mid + 1u;
        else
            hi = probe;
    }
    *out_pslot = lo;
    return MDS_OK;
}

static int mds_zs_split_seq_part(mds_store_t* st, uint32_t pslot)
{
    mds_zset_smeta_t* sm = mds_zs_sm(st);
    uint32_t sp = sm->seq_parts;
    uint32_t hp = sm->hash_parts;
    uint32_t pid0 = mds_zs_seq_pids(st)[pslot];
    uint32_t pid1 = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid1);
    if (rc != MDS_OK)
        return rc;

    uint32_t* hpids = (uint32_t*)calloc((size_t)(hp ? hp : 1u), sizeof(uint32_t));
    if (!hpids) {
        (void)mds_part_free(st, pid1);
        return MDS_ERR_OOM;
    }
    if (hp > 0u)
        memcpy(hpids, mds_zs_hash_pids(st, sm), (size_t)hp * sizeof(uint32_t));

    void* p0 = NULL;
    void* p1 = NULL;
    rc = mds_part_acquire_rw(st, pid0, &p0);
    if (rc != MDS_OK) {
        free(hpids);
        (void)mds_part_free(st, pid1);
        return rc;
    }
    if (!mds_zs_part_valid(st, p0) || !mds_store_part_entry(st, pid0) || !mds_store_part_entry(st, pid1)) {
        free(hpids);
        mds_part_release_rw(st, pid0, 0);
        (void)mds_part_free(st, pid1);
        return MDS_ERR_CORRUPT;
    }
    rc = mds_part_acquire_rw(st, pid1, &p1);
    if (rc != MDS_OK) {
        free(hpids);
        mds_part_release_rw(st, pid0, 0);
        (void)mds_part_free(st, pid1);
        return rc;
    }
    // Resize routing table BEFORE mutating p0 so failure leaves p0 intact
    rc = mds_store_routing_resize(st, (size_t)(sp + 1u + hp) * sizeof(uint32_t));
    if (rc != MDS_OK) {
        free(hpids);
        mds_part_release_rw(st, pid1, 0);
        (void)mds_part_free(st, pid1);
        mds_part_release_rw(st, pid0, 0);
        return rc;
    }
    mds_zs_init_seq_part(p1, mds_store_part_size(st));
    mds_zs_phdr_t* h0 = (mds_zs_phdr_t*)p0;
    mds_zs_phdr_t* h1 = (mds_zs_phdr_t*)p1;
    uint32_t left = h0->count / 2u;
    uint32_t right = h0->count - left;
    memcpy(mds_zs_ents(p1), mds_zs_ents(p0) + left, (size_t)right * sizeof(mds_zset_entry_t));
    h0->count = left;
    h1->count = right;
    mds_part_entry_t* pe0 = mds_store_part_entry(st, pid0);
    mds_part_entry_t* pe1 = mds_store_part_entry(st, pid1);
    if (pe0)
        pe0->item_count = left;
    if (pe1)
        pe1->item_count = right;
    mds_part_release_rw(st, pid1, 1);
    mds_part_release_rw(st, pid0, 1);

    uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
    if (pslot + 1u < sp)
        memmove(&rt[pslot + 2u], &rt[pslot + 1u], (size_t)(sp - pslot - 1u) * sizeof(uint32_t));
    rt[pslot + 1u] = pid1;
    if (hp > 0u)
        memcpy(rt + sp + 1u, hpids, (size_t)hp * sizeof(uint32_t));
    free(hpids);
    mds_zs_sm(st)->seq_parts = sp + 1u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_zs_seq_insert(mds_store_t* st, double score, dval_t mem_dv, const char* mem, size_t mlen)
{
    for (int attempt = 0; attempt < 8; attempt++) {
        uint32_t pslot = 0u;
        int rc = mds_zs_find_seq_part(st, score, mem, mlen, &pslot);
        if (rc != MDS_OK)
            return rc;
        uint32_t pid = mds_zs_seq_pids(st)[pslot];
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_zs_phdr_t* ph = (mds_zs_phdr_t*)pbase;
        if (!mds_zs_part_valid(st, pbase)) {
            mds_part_release_rw(st, pid, 0);
            return MDS_ERR_CORRUPT;
        }
        if (ph->count >= ph->cap) {
            mds_part_release_rw(st, pid, 0);
            rc = mds_zs_split_seq_part(st, pslot);
            if (rc != MDS_OK)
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
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        if (pe)
            pe->item_count = ph->count;
        mds_part_release_rw(st, pid, 1);
        return MDS_OK;
    }
    return MDS_ERR_FULL;
}

static int mds_zs_seq_remove(mds_store_t* st, double score, const char* mem, size_t mlen)
{
    uint32_t pslot = 0u;
    int rc = mds_zs_find_seq_part(st, score, mem, mlen, &pslot);
    if (rc != MDS_OK)
        return rc;
    uint32_t pid = mds_zs_seq_pids(st)[pslot];
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    mds_zs_phdr_t* ph = (mds_zs_phdr_t*)pbase;
    if (!mds_zs_part_valid(st, pbase)) {
        mds_part_release_rw(st, pid, 0);
        return MDS_ERR_CORRUPT;
    }
    mds_zset_entry_t* ents = mds_zs_ents(pbase);
    uint32_t idx = mds_zs_lower_bound(st, ents, ph->count, score, mem, mlen);
    if (idx < ph->count && mds_zs_cmp_entry_raw(st, &ents[idx], score, mem, mlen) == 0) {
        if (idx + 1u < ph->count)
            memmove(&ents[idx], &ents[idx + 1u], (size_t)(ph->count - idx - 1u) * sizeof(mds_zset_entry_t));
        ph->count--;
        uint32_t rem_cnt = ph->count;
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        if (pe)
            pe->item_count = rem_cnt;
        mds_part_release_rw(st, pid, 1);
        mds_zset_smeta_t* sm = mds_zs_sm(st);
        if (rem_cnt == 0u && sm->seq_parts > 1u) {
            uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
            uint32_t tot = sm->seq_parts + sm->hash_parts;
            memmove(&rt[pslot], &rt[pslot + 1u], (size_t)(tot - pslot - 1u) * sizeof(uint32_t));
            sm->seq_parts--;
            (void)mds_part_free(st, pid);
            mds_store_mark_meta_dirty(st);
        }
        return MDS_OK;
    }
    mds_part_release_rw(st, pid, 0);
    return MDS_OK;
}

int mds_zset_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_zset_smeta_t* sm = mds_zs_sm(st);
    if (sm->magic == MDS_ZSET_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t spid = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &spid);
    if (rc != MDS_OK)
        return rc;
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, spid, &pbase);
    if (rc != MDS_OK)
        return rc;
    mds_zs_init_seq_part(pbase, mds_store_part_size(st));
    mds_part_release_rw(st, spid, 1);

    rc = mds_store_routing_resize(st, sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    ((uint32_t*)mds_store_routing_ptr(st, NULL))[0] = spid;

    sm = mds_zs_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_ZSET_MAGIC;
    sm->seq_parts = 1u;
    sm->hash_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_zset_hslot_t);
    sm->active_blob_part = MDS_INVALID_ID;
    rc = mds_zs_rehash(st, 32u);
    if (rc != MDS_OK)
        return rc;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint64_t mds_zset_size(const mds_store_t* st)
{
    return st ? mds_zs_sm_const(st)->size : 0u;
}

int mds_zset_add(mds_store_t* st, const char* mem, size_t mlen, double score, int* out_is_new)
{
    if (!st || (!mem && mlen > 0u) || isnan(score))
        return MDS_ERR_TYPE;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (score == 0.0)
        score = 0.0;
    if (out_is_new)
        *out_is_new = 0;

    uint64_t h = mds_hash_bytes(mem, mlen) ^ 0x5A5E700000000001ull;
    uint32_t hslot = MDS_INVALID_ID;
    double old_score = 0.0;
    dval_t mem_dv = dval_undef();
    int found = 0;
    int rc = mds_zs_hash_find(st, h, mem, mlen, &hslot, &old_score, &mem_dv, &found);
    if (rc != MDS_OK)
        return rc;

    if (found) {
        if (old_score == score)
            return MDS_OK;
        rc = mds_zs_seq_remove(st, old_score, mem, mlen);
        if (rc != MDS_OK)
            return rc;
        rc = mds_zs_seq_insert(st, score, mem_dv, mem, mlen);
        if (rc != MDS_OK)
            return rc;
        const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
        uint32_t hepp = sm->hash_epp;
        if (hepp == 0u)
            return MDS_ERR_CORRUPT;
        uint32_t hpi = hslot / hepp;
        if (hpi >= sm->hash_parts)
            return MDS_ERR_CORRUPT;
        uint32_t hpid = mds_zs_hash_pids(st, sm)[hpi];
        void* hbase = NULL;
        rc = mds_part_acquire_rw(st, hpid, &hbase);
        if (rc != MDS_OK)
            return rc;
        ((mds_zset_hslot_t*)hbase)[hslot - hpi * hepp].score = score;
        mds_part_release_rw(st, hpid, 1);
        mds_store_mark_meta_dirty(st);
        return MDS_OK;
    }

    mds_zset_smeta_t* sm = mds_zs_sm(st);
    if ((uint64_t)(sm->hash_used + sm->hash_tombs + 1u) * 10u >= (uint64_t)sm->hash_cap * 7u) {
        uint32_t nc = sm->hash_cap;
        if ((uint64_t)sm->hash_used * 2u >= (uint64_t)sm->hash_cap) {
            if (sm->hash_cap >= (1u << 30))
                return MDS_ERR_FULL;
            nc = sm->hash_cap << 1;
        }
        rc = mds_zs_rehash(st, nc);
        if (rc != MDS_OK)
            return rc;
        rc = mds_zs_hash_find(st, h, mem, mlen, &hslot, NULL, NULL, &found);
        if (rc != MDS_OK)
            return rc;
    }
    if (hslot == MDS_INVALID_ID)
        return MDS_ERR_CORRUPT;

    rc = dval_make_str(st, &mds_zs_sm(st)->active_blob_part, mem, mlen, &mem_dv);
    if (rc != MDS_OK)
        return rc;
    rc = mds_zs_seq_insert(st, score, mem_dv, mem, mlen);
    if (rc != MDS_OK) {
        dval_release(st, mem_dv);
        return rc;
    }

    sm = mds_zs_sm(st);
    uint32_t hepp = sm->hash_epp;
    if (hepp == 0u)
        return MDS_ERR_CORRUPT;
    uint32_t hpi = hslot / hepp;
    if (hpi >= sm->hash_parts)
        return MDS_ERR_CORRUPT;
    uint32_t hpid = mds_zs_hash_pids(st, sm)[hpi];
    void* hbase = NULL;
    rc = mds_part_acquire_rw(st, hpid, &hbase);
    if (rc != MDS_OK)
        return rc;
    mds_zset_hslot_t* dst = &((mds_zset_hslot_t*)hbase)[hslot - hpi * hepp];
    if (dst->state == 2u && sm->hash_tombs > 0u)
        sm->hash_tombs--;
    dst->hash = h;
    dst->score = score;
    dst->member = mem_dv;
    dst->state = 1u;
    mds_part_release_rw(st, hpid, 1);
    sm->hash_used++;
    sm->size++;
    mds_store_mark_meta_dirty(st);
    if (out_is_new)
        *out_is_new = 1;
    return MDS_OK;
}

int mds_zset_incr_by(mds_store_t* st, const char* mem, size_t mlen, double delta, double* out_score)
{
    if (!st || (!mem && mlen > 0u) || isnan(delta) || !out_score)
        return MDS_ERR_INVALID;
    double cur = 0.0;
    int found = 0;
    int rc = mds_zset_score(st, mem, mlen, &cur, &found);
    if (rc != MDS_OK)
        return rc;
    double ns = cur + delta;
    if (isnan(ns))
        return MDS_ERR_INVALID;
    int is_new = 0;
    rc = mds_zset_add(st, mem, mlen, ns, &is_new);
    if (rc != MDS_OK)
        return rc;
    *out_score = (ns == 0.0) ? 0.0 : ns;
    return MDS_OK;
}

int mds_zset_score(mds_store_t* st, const char* mem, size_t mlen, double* out_score, int* out_found)
{
    if (!st || (!mem && mlen > 0u) || !out_found)
        return MDS_ERR_INVALID;
    uint64_t h = mds_hash_bytes(mem, mlen) ^ 0x5A5E700000000001ull;
    return mds_zs_hash_find(st, h, mem, mlen, NULL, out_score, NULL, out_found);
}

int mds_zset_del(mds_store_t* st, const char* mem, size_t mlen, int* out_existed)
{
    if (!st || (!mem && mlen > 0u) || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_existed = 0;
    uint64_t h = mds_hash_bytes(mem, mlen) ^ 0x5A5E700000000001ull;
    uint32_t hslot = MDS_INVALID_ID;
    double old_score = 0.0;
    dval_t mem_dv = dval_undef();
    int found = 0;
    int rc = mds_zs_hash_find(st, h, mem, mlen, &hslot, &old_score, &mem_dv, &found);
    if (rc != MDS_OK || !found)
        return rc;

    rc = mds_zs_seq_remove(st, old_score, mem, mlen);
    if (rc != MDS_OK)
        return rc;

    mds_zset_smeta_t* sm = mds_zs_sm(st);
    uint32_t hepp = sm->hash_epp;
    if (hepp == 0u)
        return MDS_ERR_CORRUPT;
    uint32_t hpi = hslot / hepp;
    if (hpi >= sm->hash_parts)
        return MDS_ERR_CORRUPT;
    uint32_t hpid = mds_zs_hash_pids(st, sm)[hpi];
    void* hbase = NULL;
    rc = mds_part_acquire_rw(st, hpid, &hbase);
    if (rc != MDS_OK)
        return rc;
    mds_zset_hslot_t* dst = &((mds_zset_hslot_t*)hbase)[hslot - hpi * hepp];
    dst->state = 2u;
    dst->member = dval_undef();
    mds_part_release_rw(st, hpid, 1);

    if (sm->hash_used > 0u)
        sm->hash_used--;
    sm->hash_tombs++;
    if (sm->size > 0u)
        sm->size--;
    mds_store_mark_meta_dirty(st);
    if (dval_is_ref(mem_dv))
        dval_release(st, mem_dv);
    *out_existed = 1;
    return MDS_OK;
}

int mds_zset_rank(mds_store_t* st, const char* mem, size_t mlen, int rev, uint64_t* out_rank, int* out_found)
{
    *out_found = 0;
    double sc = 0.0;
    int found = 0;
    int rc = mds_zset_score(st, mem, mlen, &sc, &found);
    if (rc != MDS_OK || !found)
        return rc;
    uint32_t pslot = 0u;
    rc = mds_zs_find_seq_part(st, sc, mem, mlen, &pslot);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* spids = mds_zs_seq_pids(st);
    uint64_t rank = 0u;
    for (uint32_t p = 0; p < pslot; p++) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, spids[p]);
        if (!pe)
            return MDS_ERR_CORRUPT;
        rank += pe->item_count;
    }
    const void* pbase = NULL;
    rc = mds_part_acquire_ro(st, spids[pslot], &pbase);
    if (rc != MDS_OK)
        return rc;
    if (!mds_zs_part_valid(st, pbase)) {
        mds_part_release_ro(st, spids[pslot]);
        return MDS_ERR_CORRUPT;
    }
    const mds_zs_phdr_t* ph = (const mds_zs_phdr_t*)pbase;
    rank += mds_zs_lower_bound(st, mds_zs_ents_const(pbase), ph->count, sc, mem, mlen);
    mds_part_release_ro(st, spids[pslot]);
    uint64_t total = mds_zs_sm_const(st)->size;
    if (total == 0u || rank >= total)
        return MDS_ERR_CORRUPT;
    *out_rank = rev ? (total - 1u - rank) : rank;
    *out_found = 1;
    return MDS_OK;
}

int mds_zset_at(mds_store_t* st, uint64_t idx, dval_t* out_mem, double* out_score, int* out_found)
{
    *out_found = 0;
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    if (idx >= sm->size)
        return MDS_OK;
    const uint32_t* spids = mds_zs_seq_pids(st);
    uint64_t rem = idx;
    for (uint32_t p = 0; p < sm->seq_parts; p++) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, spids[p]);
        if (!pe)
            return MDS_ERR_CORRUPT;
        uint32_t cnt = pe->item_count;
        if (rem < cnt) {
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, spids[p], &pbase);
            if (rc != MDS_OK)
                return rc;
            const mds_zs_phdr_t* ph = (const mds_zs_phdr_t*)pbase;
            if (!mds_zs_part_valid(st, pbase) || rem >= ph->count) {
                mds_part_release_ro(st, spids[p]);
                return MDS_ERR_CORRUPT;
            }
            const mds_zset_entry_t* e = &mds_zs_ents_const(pbase)[rem];
            if (out_mem)
                *out_mem = e->member;
            if (out_score)
                *out_score = e->score;
            mds_part_release_ro(st, spids[p]);
            *out_found = 1;
            return MDS_OK;
        }
        rem -= cnt;
    }
    return MDS_OK;
}

int mds_zset_range_rank(mds_store_t* st, uint64_t start, uint64_t stop, int reverse,
    mds_zset_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    if (sm->size == 0u || start > stop || start >= sm->size)
        return MDS_OK;
    if (stop >= sm->size)
        stop = sm->size - 1u;
    size_t want = (size_t)(stop - start + 1u);
    mds_zset_entry_t* arr = (mds_zset_entry_t*)malloc(want * sizeof(mds_zset_entry_t));
    if (!arr)
        return MDS_ERR_OOM;

    uint64_t lo = reverse ? (sm->size - 1u - stop) : start;
    uint64_t hi = reverse ? (sm->size - 1u - start) : stop;
    const uint32_t* spids = mds_zs_seq_pids(st);
    uint64_t base = 0u;
    size_t got = 0u;
    for (uint32_t p = 0; p < sm->seq_parts && got < want; p++) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, spids[p]);
        uint32_t cnt = pe ? pe->item_count : 0u;
        if (base + cnt <= lo) {
            base += cnt;
            continue;
        }
        if (base > hi)
            break;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, spids[p], &pbase);
        if (rc != MDS_OK) {
            free(arr);
            return rc;
        }
        const mds_zs_phdr_t* ph = (const mds_zs_phdr_t*)pbase;
        if (!mds_zs_part_valid(st, pbase)) {
            mds_part_release_ro(st, spids[p]);
            free(arr);
            return MDS_ERR_CORRUPT;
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
        mds_part_release_ro(st, spids[p]);
        base += cnt;
    }
    if (reverse && got > 1u) {
        for (size_t i = 0, j = got - 1u; i < j; i++, j--) {
            mds_zset_entry_t tmp = arr[i];
            arr[i] = arr[j];
            arr[j] = tmp;
        }
    }
    *out_items = arr;
    *out_n = got;
    return MDS_OK;
}

int mds_zset_range_score(mds_store_t* st, double lo, double hi, size_t offset, size_t limit, int reverse,
    mds_zset_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    if (isnan(lo) || isnan(hi) || lo > hi || limit == 0u)
        return MDS_OK;
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;

    const uint32_t* spids = mds_zs_seq_pids(st);
    mds_zset_entry_t* arr = NULL;
    size_t n = 0u, cap = 0u;
    size_t skipped = 0u;

    if (!reverse) {
        for (uint32_t p = 0; p < sm->seq_parts && n < limit; p++) {
            const mds_part_entry_t* pe = mds_store_part_entry_const(st, spids[p]);
            if (!pe || pe->item_count == 0u)
                continue;
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, spids[p], &pbase);
            if (rc != MDS_OK) {
                free(arr);
                return rc;
            }
            const mds_zs_phdr_t* ph = (const mds_zs_phdr_t*)pbase;
            if (!mds_zs_part_valid(st, pbase)) {
                mds_part_release_ro(st, spids[p]);
                free(arr);
                return MDS_ERR_CORRUPT;
            }
            const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
            int stop = 0;
            if (ph->count > 0u && ents[ph->count - 1u].score >= lo) {
                for (uint32_t i = 0; i < ph->count && n < limit; i++) {
                    if (ents[i].score < lo)
                        continue;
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
                        mds_zset_entry_t* na = arr ? (mds_zset_entry_t*)realloc(arr, nc * sizeof(mds_zset_entry_t))
                                                   : (mds_zset_entry_t*)malloc(nc * sizeof(mds_zset_entry_t));
                        if (!na) {
                            mds_part_release_ro(st, spids[p]);
                            free(arr);
                            return MDS_ERR_OOM;
                        }
                        arr = na;
                        cap = nc;
                    }
                    arr[n++] = ents[i];
                }
            }
            mds_part_release_ro(st, spids[p]);
            if (stop)
                break;
        }
    } else {
        for (uint32_t p = sm->seq_parts; p-- > 0u && n < limit;) {
            const mds_part_entry_t* pe = mds_store_part_entry_const(st, spids[p]);
            if (!pe || pe->item_count == 0u)
                continue;
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, spids[p], &pbase);
            if (rc != MDS_OK) {
                free(arr);
                return rc;
            }
            const mds_zs_phdr_t* ph = (const mds_zs_phdr_t*)pbase;
            if (!mds_zs_part_valid(st, pbase)) {
                mds_part_release_ro(st, spids[p]);
                free(arr);
                return MDS_ERR_CORRUPT;
            }
            const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
            int stop = 0;
            if (ph->count > 0u && ents[0].score <= hi) {
                for (uint32_t i = ph->count; i-- > 0u && n < limit;) {
                    if (ents[i].score > hi)
                        continue;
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
                        mds_zset_entry_t* na = arr ? (mds_zset_entry_t*)realloc(arr, nc * sizeof(mds_zset_entry_t))
                                                   : (mds_zset_entry_t*)malloc(nc * sizeof(mds_zset_entry_t));
                        if (!na) {
                            mds_part_release_ro(st, spids[p]);
                            free(arr);
                            return MDS_ERR_OOM;
                        }
                        arr = na;
                        cap = nc;
                    }
                    arr[n++] = ents[i];
                }
            }
            mds_part_release_ro(st, spids[p]);
            if (stop)
                break;
        }
    }
    *out_items = arr;
    *out_n = n;
    return MDS_OK;
}

int mds_zset_count_score(mds_store_t* st, double lo, double hi, uint64_t* out_cnt)
{
    *out_cnt = 0u;
    if (isnan(lo) || isnan(hi) || lo > hi)
        return MDS_OK;
    const mds_zset_smeta_t* sm = mds_zs_sm_const(st);
    const uint32_t* spids = mds_zs_seq_pids(st);
    uint64_t cnt = 0u;
    for (uint32_t p = 0; p < sm->seq_parts; p++) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, spids[p]);
        if (!pe)
            return MDS_ERR_CORRUPT;
        if (pe->item_count == 0u)
            continue;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, spids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        if (!mds_zs_part_valid(st, pbase)) {
            mds_part_release_ro(st, spids[p]);
            return MDS_ERR_CORRUPT;
        }
        const mds_zs_phdr_t* ph = (const mds_zs_phdr_t*)pbase;
        const mds_zset_entry_t* ents = mds_zs_ents_const(pbase);
        int stop = 0;
        if (ph->count > 0u) {
            if (ents[0].score >= lo && ents[ph->count - 1u].score <= hi) {
                cnt += ph->count;
            } else if (ents[ph->count - 1u].score >= lo) {
                for (uint32_t i = 0; i < ph->count; i++) {
                    if (ents[i].score > hi) {
                        stop = 1;
                        break;
                    }
                    if (ents[i].score >= lo)
                        cnt++;
                }
            }
        }
        mds_part_release_ro(st, spids[p]);
        if (stop)
            break;
    }
    *out_cnt = cnt;
    return MDS_OK;
}

static int mds_zs_del_dval(mds_store_t* st, dval_t dv, int* out_ex)
{
    if (dval_tag(dv) == (uint8_t)MDS_VAL_STR_INLINE) {
        char tmp[15];
        size_t len = dval_inline_str_bytes(dv, tmp);
        return mds_zset_del(st, tmp, len, out_ex);
    }
    uint8_t* buf = NULL;
    size_t len = 0u;
    int rc = dval_read_payload(st, dv, &buf, &len);
    if (rc != MDS_OK)
        return rc;
    rc = mds_zset_del(st, (const char*)buf, len, out_ex);
    free(buf);
    return rc;
}

int mds_zset_rem_score(mds_store_t* st, double lo, double hi, uint64_t* out_removed)
{
    *out_removed = 0u;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_zset_entry_t* items = NULL;
    size_t n = 0u;
    int rc = mds_zset_range_score(st, lo, hi, 0u, SIZE_MAX, 0, &items, &n);
    if (rc != MDS_OK || n == 0u) {
        free(items);
        return rc;
    }
    uint64_t rem = 0u;
    for (size_t i = 0; i < n; i++) {
        int ex = 0;
        rc = mds_zs_del_dval(st, items[i].member, &ex);
        if (rc != MDS_OK) {
            free(items);
            return rc;
        }
        if (ex)
            rem++;
    }
    free(items);
    *out_removed = rem;
    return MDS_OK;
}

int mds_zset_rem_rank(mds_store_t* st, uint64_t start, uint64_t stop, uint64_t* out_removed)
{
    *out_removed = 0u;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_zset_entry_t* items = NULL;
    size_t n = 0u;
    int rc = mds_zset_range_rank(st, start, stop, 0, &items, &n);
    if (rc != MDS_OK || n == 0u) {
        free(items);
        return rc;
    }
    uint64_t rem = 0u;
    for (size_t i = 0; i < n; i++) {
        int ex = 0;
        rc = mds_zs_del_dval(st, items[i].member, &ex);
        if (rc != MDS_OK) {
            free(items);
            return rc;
        }
        if (ex)
            rem++;
    }
    free(items);
    *out_removed = rem;
    return MDS_OK;
}

int mds_zset_pop(mds_store_t* st, int is_max, dval_t* out_mem, double* out_score, int* out_ok)
{
    *out_ok = 0;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint64_t sz = mds_zs_sm_const(st)->size;
    if (sz == 0u)
        return MDS_OK;
    dval_t mem = dval_undef();
    double sc = 0.0;
    int found = 0;
    int rc = mds_zset_at(st, is_max ? (sz - 1u) : 0u, &mem, &sc, &found);
    if (rc != MDS_OK || !found)
        return rc;
    // Clone member before deletion releases original blob
    dval_t cloned = dval_undef();
    rc = dval_clone(st, &mds_zs_sm(st)->active_blob_part, mem, &cloned);
    if (rc != MDS_OK)
        return rc;
    int ex = 0;
    rc = mds_zs_del_dval(st, mem, &ex);
    if (rc != MDS_OK) {
        if (dval_is_ref(cloned))
            dval_release(st, cloned);
        return rc;
    }
    *out_mem = cloned;
    *out_score = sc;
    *out_ok = 1;
    return MDS_OK;
}

int mds_zset_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_zs_sm(st), 0, sizeof(mds_zset_smeta_t));
    return mds_zset_init(st);
}
