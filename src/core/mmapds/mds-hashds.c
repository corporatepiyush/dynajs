#include "mds-hashds.h"

#include <stdlib.h>

static mds_mset_extra_t* mds_mset_ex(mds_store_t* st)
{
    return (mds_mset_extra_t*)(void*)((uint8_t*)mds_store_smeta(st) + MDS_EH_EXTRA_OFF);
}

static const mds_mset_extra_t* mds_mset_ex_const(const mds_store_t* st)
{
    return (const mds_mset_extra_t*)(const void*)((const uint8_t*)mds_store_smeta_const(st) + MDS_EH_EXTRA_OFF);
}

static mds_mmap_extra_t* mds_mmap_ex(mds_store_t* st)
{
    return (mds_mmap_extra_t*)(void*)((uint8_t*)mds_store_smeta(st) + MDS_EH_EXTRA_OFF);
}

static const mds_mmap_extra_t* mds_mmap_ex_const(const mds_store_t* st)
{
    return (const mds_mmap_extra_t*)(const void*)((const uint8_t*)mds_store_smeta_const(st) + MDS_EH_EXTRA_OFF);
}

static mds_bmap_extra_t* mds_bmap_ex(mds_store_t* st)
{
    return (mds_bmap_extra_t*)(void*)((uint8_t*)mds_store_smeta(st) + MDS_EH_EXTRA_OFF);
}

static const mds_bmap_extra_t* mds_bmap_ex_const(const mds_store_t* st)
{
    return (const mds_bmap_extra_t*)(const void*)((const uint8_t*)mds_store_smeta_const(st) + MDS_EH_EXTRA_OFF);
}

static mds_tbl_extra_t* mds_tbl_ex(mds_store_t* st)
{
    return (mds_tbl_extra_t*)(void*)((uint8_t*)mds_store_smeta(st) + MDS_EH_EXTRA_OFF);
}

// =========================================================================
// Multiset
// =========================================================================

int mds_mset_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    int rc = mds_ehash_init(st);
    if (rc != MDS_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    if (ex->sub_magic != MDS_MSET_MAGIC) {
        if (mds_store_is_readonly(st))
            return MDS_ERR_CORRUPT;
        memset(ex, 0, sizeof(*ex));
        ex->sub_magic = MDS_MSET_MAGIC;
        mds_store_mark_meta_dirty(st);
    }
    return MDS_OK;
}

uint64_t mds_mset_size(const mds_store_t* st)
{
    return mds_ehash_size(st);
}

uint64_t mds_mset_total(const mds_store_t* st)
{
    return st ? mds_mset_ex_const(st)->total_size : 0u;
}

int mds_mset_add(mds_store_t* st, const char* key, size_t klen, uint64_t n, uint64_t* out_count)
{
    if (!st || (!key && klen > 0u) || !out_count)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    dval_t cur_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != MDS_OK)
        return rc;
    uint64_t cur = found ? cur_v.hi : 0u;
    if (n == 0u) {
        *out_count = cur;
        return MDS_OK;
    }
    uint64_t nv = (UINT64_MAX - cur < n) ? UINT64_MAX : (cur + n);
    uint64_t delta = nv - cur;
    dval_t dv = { (uint64_t)MDS_VAL_I64, nv };
    int rep = 0;
    rc = mds_ehash_set_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, dv, &rep);
    if (rc != MDS_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    ex->total_size = (UINT64_MAX - ex->total_size < delta) ? UINT64_MAX : (ex->total_size + delta);
    mds_store_mark_meta_dirty(st);
    *out_count = nv;
    return MDS_OK;
}

int mds_mset_remove(mds_store_t* st, const char* key, size_t klen, uint64_t n, uint64_t* out_count)
{
    if (!st || (!key && klen > 0u) || !out_count)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    dval_t cur_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != MDS_OK)
        return rc;
    if (!found) {
        *out_count = 0u;
        return MDS_OK;
    }
    uint64_t cur = cur_v.hi;
    if (n == 0u) {
        *out_count = cur;
        return MDS_OK;
    }
    uint64_t drop = n >= cur ? cur : n;
    uint64_t nv = cur - drop;
    if (nv == 0u) {
        int ex_flag = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &ex_flag);
    } else {
        dval_t dv = { (uint64_t)MDS_VAL_I64, nv };
        int rep = 0;
        rc = mds_ehash_set_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, dv, &rep);
    }
    if (rc != MDS_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    ex->total_size = (ex->total_size >= drop) ? (ex->total_size - drop) : 0u;
    mds_store_mark_meta_dirty(st);
    *out_count = nv;
    return MDS_OK;
}

int mds_mset_count(mds_store_t* st, const char* key, size_t klen, uint64_t* out_count)
{
    if (!st || (!key && klen > 0u) || !out_count)
        return MDS_ERR_INVALID;
    dval_t cur_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != MDS_OK)
        return rc;
    *out_count = found ? cur_v.hi : 0u;
    return MDS_OK;
}

int mds_mset_set_count(mds_store_t* st, const char* key, size_t klen, uint64_t count)
{
    if (!st || (!key && klen > 0u))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    dval_t cur_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != MDS_OK)
        return rc;
    uint64_t cur = found ? cur_v.hi : 0u;
    if (count == 0u) {
        if (!found)
            return MDS_OK;
        int existed = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &existed);
        if (rc != MDS_OK)
            return rc;
        mds_mset_extra_t* ex = mds_mset_ex(st);
        ex->total_size = (ex->total_size >= cur) ? (ex->total_size - cur) : 0u;
        mds_store_mark_meta_dirty(st);
        return MDS_OK;
    }
    dval_t dv = { (uint64_t)MDS_VAL_I64, count };
    int rep = 0;
    rc = mds_ehash_set_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, dv, &rep);
    if (rc != MDS_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    if (count >= cur) {
        uint64_t d = count - cur;
        ex->total_size = (UINT64_MAX - ex->total_size < d) ? UINT64_MAX : (ex->total_size + d);
    } else {
        uint64_t d = cur - count;
        ex->total_size = (ex->total_size >= d) ? (ex->total_size - d) : 0u;
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_mset_del(mds_store_t* st, const char* key, size_t klen, int* out_existed)
{
    if (!st || (!key && klen > 0u) || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_existed = 0;
    dval_t cur_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != MDS_OK || !found)
        return rc;
    rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, out_existed);
    if (rc != MDS_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    ex->total_size = (ex->total_size >= cur_v.hi) ? (ex->total_size - cur_v.hi) : 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_mset_clear(mds_store_t* st)
{
    int rc = mds_ehash_clear(st);
    if (rc != MDS_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    memset(ex, 0, sizeof(*ex));
    ex->sub_magic = MDS_MSET_MAGIC;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

// =========================================================================
// Multimap (ehash key -> packed (count, head, tail) over partitioned node slab)
// =========================================================================

static dval_t mds_mm_pack_hdr(uint32_t count, uint32_t head, uint32_t tail)
{
    dval_t v;
    v.lo = (uint64_t)MDS_VAL_I64 | ((uint64_t)count << 32);
    v.hi = (uint64_t)head | ((uint64_t)tail << 32);
    return v;
}

static void mds_mm_unpack_hdr(dval_t v, uint32_t* count, uint32_t* head, uint32_t* tail)
{
    *count = (uint32_t)(v.lo >> 32);
    *head = (uint32_t)(v.hi & 0xFFFFFFFFu);
    *tail = (uint32_t)(v.hi >> 32);
}

static int mds_mm_get_part_pid(mds_store_t* st, const mds_mmap_extra_t* ex, uint32_t pi, uint32_t* out_pid)
{
    if (pi >= ex->list_parts)
        return MDS_ERR_CORRUPT;
    if (pi < 32u) {
        *out_pid = ex->list_pids[pi];
        return MDS_OK;
    }
    uint32_t dir_pid = ex->list_dir_pid;
    if (dir_pid == 0u || dir_pid == MDS_INVALID_ID)
        return MDS_ERR_CORRUPT;
    uint32_t ext_idx = pi - 32u;
    uint32_t max_ext = mds_store_part_size(st) >> 2;
    if (ext_idx >= max_ext)
        return MDS_ERR_CORRUPT;
    const void* dbase = NULL;
    int rc = mds_part_acquire_ro(st, dir_pid, &dbase);
    if (rc != MDS_OK)
        return rc;
    *out_pid = ((const uint32_t*)dbase)[ext_idx];
    mds_part_release_ro(st, dir_pid);
    return MDS_OK;
}

static int mds_mm_read_node(mds_store_t* st, uint32_t nid, mds_mm_node_t* out)
{
    const mds_mmap_extra_t* ex = mds_mmap_ex_const(st);
    uint32_t epp = ex->node_epp;
    if (epp == 0u || !mds_is_pow2_u32(epp))
        return MDS_ERR_CORRUPT;
    uint32_t sh = (uint32_t)__builtin_ctz(epp);
    uint32_t pi = nid >> sh;
    uint32_t pid = MDS_INVALID_ID;
    int rc = mds_mm_get_part_pid(st, ex, pi, &pid);
    if (rc != MDS_OK)
        return rc;
    const void* pbase = NULL;
    rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_mm_node_t*)pbase)[nid & (epp - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_mm_write_node(mds_store_t* st, uint32_t nid, const mds_mm_node_t* in)
{
    const mds_mmap_extra_t* ex = mds_mmap_ex_const(st);
    uint32_t epp = ex->node_epp;
    if (epp == 0u || !mds_is_pow2_u32(epp))
        return MDS_ERR_CORRUPT;
    uint32_t sh = (uint32_t)__builtin_ctz(epp);
    uint32_t pi = nid >> sh;
    uint32_t pid = MDS_INVALID_ID;
    int rc = mds_mm_get_part_pid(st, ex, pi, &pid);
    if (rc != MDS_OK)
        return rc;
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_mm_node_t*)pbase)[nid & (epp - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_mm_alloc_node(mds_store_t* st, uint32_t* out_nid)
{
    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    if (ex->free_head != MDS_INVALID_ID) {
        uint32_t nid = ex->free_head;
        mds_mm_node_t nd;
        int rc = mds_mm_read_node(st, nid, &nd);
        if (rc != MDS_OK)
            return rc;
        ex->free_head = nd.next;
        *out_nid = nid;
        return MDS_OK;
    }
    uint32_t epp = ex->node_epp;
    if (epp == 0u || !mds_is_pow2_u32(epp))
        return MDS_ERR_CORRUPT;
    uint32_t nid = ex->node_used;
    uint32_t pi = nid >> (uint32_t)__builtin_ctz(epp);
    if (pi >= ex->list_parts) {
        uint32_t psize = mds_store_part_size(st);
        uint32_t max_ext = psize >> 2;
        if (pi >= 32u + max_ext)
            return MDS_ERR_FULL;
        // Allocate indirect directory partition on transition past 32 direct list_pids
        if (pi >= 32u && (ex->list_dir_pid == 0u || ex->list_dir_pid == MDS_INVALID_ID)) {
            uint32_t dpid = MDS_INVALID_ID;
            int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &dpid);
            if (rc != MDS_OK)
                return rc;
            void* dbase = NULL;
            rc = mds_part_acquire_rw(st, dpid, &dbase);
            if (rc != MDS_OK) {
                (void)mds_part_free(st, dpid);
                return rc;
            }
            memset(dbase, 0xFF, psize);
            mds_part_release_rw(st, dpid, 1);
            ex = mds_mmap_ex(st);
            ex->list_dir_pid = dpid;
        }
        uint32_t pid = MDS_INVALID_ID;
        int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            (void)mds_part_free(st, pid);
            return rc;
        }
        memset(pbase, 0, psize);
        mds_part_release_rw(st, pid, 1);
        ex = mds_mmap_ex(st);
        if (ex->list_parts < 32u) {
            ex->list_pids[ex->list_parts++] = pid;
        } else {
            uint32_t ext_idx = ex->list_parts - 32u;
            void* dbase = NULL;
            rc = mds_part_acquire_rw(st, ex->list_dir_pid, &dbase);
            if (rc != MDS_OK) {
                (void)mds_part_free(st, pid);
                return rc;
            }
            ((uint32_t*)dbase)[ext_idx] = pid;
            mds_part_release_rw(st, ex->list_dir_pid, 1);
            ex = mds_mmap_ex(st);
            ex->list_parts++;
        }
    }
    ex->node_used++;
    *out_nid = nid;
    return MDS_OK;
}

int mds_mmap_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    int rc = mds_ehash_init(st);
    if (rc != MDS_OK)
        return rc;
    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    if (ex->sub_magic != MDS_MMAP_MAGIC) {
        if (mds_store_is_readonly(st))
            return MDS_ERR_CORRUPT;
        memset(ex, 0, sizeof(*ex));
        ex->sub_magic = MDS_MMAP_MAGIC;
        ex->node_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_mm_node_t);
        ex->free_head = MDS_INVALID_ID;
        ex->list_dir_pid = MDS_INVALID_ID;
        mds_store_mark_meta_dirty(st);
    }
    return MDS_OK;
}

uint64_t mds_mmap_size(const mds_store_t* st)
{
    return st ? mds_mmap_ex_const(st)->total_vals : 0u;
}

uint64_t mds_mmap_key_count(const mds_store_t* st)
{
    return mds_ehash_size(st);
}

int mds_mmap_put(mds_store_t* st, const char* key, size_t klen, dval_t val)
{
    if (!st || (!key && klen > 0u))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t nid = MDS_INVALID_ID;
    int rc = mds_mm_alloc_node(st, &nid);
    if (rc != MDS_OK)
        return rc;
    mds_mm_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.val = val;
    nd.next = MDS_INVALID_ID;
    nd.state = 1u;
    rc = mds_mm_write_node(st, nid, &nd);
    if (rc != MDS_OK)
        return rc;

    dval_t hdr_v = dval_undef();
    int found = 0;
    rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != MDS_OK)
        return rc;

    uint32_t cnt = 0u, head = nid, tail = nid;
    if (found) {
        mds_mm_unpack_hdr(hdr_v, &cnt, &head, &tail);
        mds_mm_node_t tnd;
        rc = mds_mm_read_node(st, tail, &tnd);
        if (rc != MDS_OK)
            return rc;
        tnd.next = nid;
        rc = mds_mm_write_node(st, tail, &tnd);
        if (rc != MDS_OK)
            return rc;
        tail = nid;
    }
    cnt++;
    int rep = 0;
    rc = mds_ehash_set_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen,
        mds_mm_pack_hdr(cnt, head, tail), &rep);
    if (rc != MDS_OK)
        return rc;
    mds_mmap_ex(st)->total_vals++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_mmap_read_chain(mds_store_t* st, dval_t packed_hdr, dval_t** out_vals, size_t* out_n)
{
    uint32_t cnt = 0u, head = MDS_INVALID_ID, tail = MDS_INVALID_ID;
    mds_mm_unpack_hdr(packed_hdr, &cnt, &head, &tail);
    (void)tail;
    if (cnt == 0u) {
        *out_vals = NULL;
        *out_n = 0u;
        return MDS_OK;
    }
    dval_t* arr = (dval_t*)malloc((size_t)cnt * sizeof(dval_t));
    if (!arr)
        return MDS_ERR_OOM;
    uint32_t cur = head;
    size_t n = 0u;
    while (cur != MDS_INVALID_ID && n < cnt) {
        mds_mm_node_t nd;
        int rc = mds_mm_read_node(st, cur, &nd);
        if (rc != MDS_OK) {
            free(arr);
            return rc;
        }
        arr[n++] = nd.val;
        cur = nd.next;
    }
    *out_vals = arr;
    *out_n = n;
    return MDS_OK;
}

int mds_mmap_get(mds_store_t* st, const char* key, size_t klen, dval_t** out_vals, size_t* out_n)
{
    if (!st || (!key && klen > 0u) || !out_vals || !out_n)
        return MDS_ERR_INVALID;
    *out_vals = NULL;
    *out_n = 0u;
    dval_t hdr_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != MDS_OK || !found)
        return rc;
    return mds_mmap_read_chain(st, hdr_v, out_vals, out_n);
}

int mds_mmap_count(mds_store_t* st, const char* key, size_t klen, uint32_t* out_count)
{
    if (!st || (!key && klen > 0u) || !out_count)
        return MDS_ERR_INVALID;
    *out_count = 0u;
    dval_t hdr_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != MDS_OK || !found)
        return rc;
    uint32_t cnt = 0u, h = 0u, t = 0u;
    mds_mm_unpack_hdr(hdr_v, &cnt, &h, &t);
    *out_count = cnt;
    return MDS_OK;
}

int mds_mmap_del(mds_store_t* st, const char* key, size_t klen, uint32_t* out_removed)
{
    if (!st || (!key && klen > 0u) || !out_removed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_removed = 0u;
    dval_t hdr_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != MDS_OK || !found)
        return rc;
    int existed = 0;
    rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &existed);
    if (rc != MDS_OK)
        return rc;

    uint32_t cnt = 0u, cur = MDS_INVALID_ID, tail = MDS_INVALID_ID;
    mds_mm_unpack_hdr(hdr_v, &cnt, &cur, &tail);
    uint32_t rem = 0u;
    while (cur != MDS_INVALID_ID && rem < cnt) {
        mds_mm_node_t nd;
        rc = mds_mm_read_node(st, cur, &nd);
        if (rc != MDS_OK)
            return rc;
        uint32_t next = nd.next;
        dval_t v = nd.val;
        mds_mmap_extra_t* ex = mds_mmap_ex(st);
        memset(&nd, 0, sizeof(nd));
        nd.next = ex->free_head;
        ex->free_head = cur;
        rc = mds_mm_write_node(st, cur, &nd);
        if (rc != MDS_OK)
            return rc;
        if (dval_is_ref(v))
            dval_release(st, v);
        rem++;
        cur = next;
    }
    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    ex->total_vals = (ex->total_vals >= rem) ? (ex->total_vals - rem) : 0u;
    mds_store_mark_meta_dirty(st);
    *out_removed = rem;
    return MDS_OK;
}

int mds_mmap_remove_at(mds_store_t* st, const char* key, size_t klen, uint32_t idx, dval_t* out_val, int* out_found)
{
    if (!st || (!key && klen > 0u) || !out_val || !out_found)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_found = 0;
    *out_val = dval_undef();
    dval_t hdr_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != MDS_OK || !found)
        return rc;
    uint32_t cnt = 0u, head = MDS_INVALID_ID, tail = MDS_INVALID_ID;
    mds_mm_unpack_hdr(hdr_v, &cnt, &head, &tail);
    if (idx >= cnt)
        return MDS_OK;

    uint32_t prev = MDS_INVALID_ID;
    uint32_t cur = head;
    mds_mm_node_t nd;
    memset(&nd, 0, sizeof(nd));
    for (uint32_t i = 0; i <= idx; i++) {
        rc = mds_mm_read_node(st, cur, &nd);
        if (rc != MDS_OK)
            return rc;
        if (i < idx) {
            prev = cur;
            cur = nd.next;
        }
    }
    uint32_t next = nd.next;
    *out_val = nd.val;
    *out_found = 1;

    if (prev == MDS_INVALID_ID)
        head = next;
    else {
        mds_mm_node_t pnd;
        rc = mds_mm_read_node(st, prev, &pnd);
        if (rc != MDS_OK)
            return rc;
        pnd.next = next;
        rc = mds_mm_write_node(st, prev, &pnd);
        if (rc != MDS_OK)
            return rc;
    }
    if (cur == tail)
        tail = prev;

    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    memset(&nd, 0, sizeof(nd));
    nd.next = ex->free_head;
    ex->free_head = cur;
    rc = mds_mm_write_node(st, cur, &nd);
    if (rc != MDS_OK)
        return rc;

    cnt--;
    if (cnt == 0u) {
        int existed = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &existed);
    } else {
        int rep = 0;
        rc = mds_ehash_set_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen,
            mds_mm_pack_hdr(cnt, head, tail), &rep);
    }
    if (rc != MDS_OK)
        return rc;
    ex = mds_mmap_ex(st);
    if (ex->total_vals > 0u)
        ex->total_vals--;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

// =========================================================================
// BiMap (forward keys stored as STR_REF, inverse keys as BYTES_REF in 1 ehash)
// =========================================================================

int mds_bmap_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    int rc = mds_ehash_init(st);
    if (rc != MDS_OK)
        return rc;
    mds_bmap_extra_t* ex = mds_bmap_ex(st);
    if (ex->sub_magic != MDS_BMAP_MAGIC) {
        if (mds_store_is_readonly(st))
            return MDS_ERR_CORRUPT;
        memset(ex, 0, sizeof(*ex));
        ex->sub_magic = MDS_BMAP_MAGIC;
        mds_store_mark_meta_dirty(st);
    }
    return MDS_OK;
}

uint64_t mds_bmap_size(const mds_store_t* st)
{
    return st ? mds_bmap_ex_const(st)->pair_count : 0u;
}

static int mds_dval_to_str_buf(mds_store_t* st, dval_t dv, char** out_s, size_t* out_len)
{
    if (dval_tag(dv) == (uint8_t)MDS_VAL_STR_INLINE) {
        char tmp[15];
        size_t len = dval_inline_str_bytes(dv, tmp);
        char* s = (char*)malloc(len + 1u);
        if (!s)
            return MDS_ERR_OOM;
        if (len > 0u)
            mds_copy_small_le16(s, tmp, len);
        s[len] = '\0';
        *out_s = s;
        *out_len = len;
        return MDS_OK;
    }
    uint8_t* buf = NULL;
    size_t len = 0u;
    int rc = dval_read_payload(st, dv, &buf, &len);
    if (rc != MDS_OK)
        return rc;
    *out_s = (char*)buf;
    *out_len = len;
    return MDS_OK;
}

int mds_bmap_set(mds_store_t* st, const char* key, size_t klen, const char* val, size_t vlen, int force)
{
    if (!st || (!key && klen > 0u) || (!val && vlen > 0u))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    // Check if value is already bound to a different key
    dval_t owner_v = dval_undef();
    int val_bound = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_BYTES_REF, (const uint8_t*)val, vlen, &owner_v, &val_bound);
    if (rc != MDS_OK)
        return rc;
    if (val_bound) {
        char* os = NULL;
        size_t olen = 0u;
        rc = mds_dval_to_str_buf(st, owner_v, &os, &olen);
        if (rc != MDS_OK)
            return rc;
        int same = (olen == klen && (klen == 0u || memcmp(os, key, klen) == 0));
        if (same) {
            free(os);
            return MDS_OK;
        }
        if (!force) {
            free(os);
            return MDS_ERR_TYPE;
        }
        int ex_flag = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)os, olen, &ex_flag);
        free(os);
        if (rc != MDS_OK)
            return rc;
        if (ex_flag && mds_bmap_ex(st)->pair_count > 0u)
            mds_bmap_ex(st)->pair_count--;
    }

    // If key already had an old value, remove its inverse entry
    dval_t old_v = dval_undef();
    int key_bound = 0;
    rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &old_v, &key_bound);
    if (rc != MDS_OK)
        return rc;
    if (key_bound) {
        char* ovs = NULL;
        size_t ovlen = 0u;
        rc = mds_dval_to_str_buf(st, old_v, &ovs, &ovlen);
        if (rc != MDS_OK)
            return rc;
        int ex_flag = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_BYTES_REF, (const uint8_t*)ovs, ovlen, &ex_flag);
        free(ovs);
        if (rc != MDS_OK)
            return rc;
        if (mds_bmap_ex(st)->pair_count > 0u)
            mds_bmap_ex(st)->pair_count--;
    }

    dval_t val_dv = dval_undef(), key_dv = dval_undef();
    rc = dval_make_str(st, mds_ehash_blob_part_ptr(st), val, vlen, &val_dv);
    if (rc != MDS_OK)
        return rc;
    rc = dval_make_str(st, mds_ehash_blob_part_ptr(st), key, klen, &key_dv);
    if (rc != MDS_OK) {
        dval_release(st, val_dv);
        return rc;
    }
    int rep = 0;
    rc = mds_ehash_set_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, val_dv, &rep);
    if (rc != MDS_OK) {
        dval_release(st, val_dv);
        dval_release(st, key_dv);
        return rc;
    }
    rc = mds_ehash_set_raw(st, (uint8_t)MDS_VAL_BYTES_REF, (const uint8_t*)val, vlen, key_dv, &rep);
    if (rc != MDS_OK) {
        dval_release(st, key_dv);
        return rc;
    }
    mds_bmap_ex(st)->pair_count++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_bmap_get(mds_store_t* st, const char* key, size_t klen, dval_t* out_val, int* out_found)
{
    return mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, out_val, out_found);
}

int mds_bmap_key_of(mds_store_t* st, const char* val, size_t vlen, dval_t* out_key, int* out_found)
{
    return mds_ehash_get_raw(st, (uint8_t)MDS_VAL_BYTES_REF, (const uint8_t*)val, vlen, out_key, out_found);
}

int mds_bmap_del(mds_store_t* st, const char* key, size_t klen, int* out_existed)
{
    if (!st || (!key && klen > 0u) || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_existed = 0;
    dval_t old_v = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &old_v, &found);
    if (rc != MDS_OK || !found)
        return rc;
    char* ovs = NULL;
    size_t ovlen = 0u;
    rc = mds_dval_to_str_buf(st, old_v, &ovs, &ovlen);
    if (rc != MDS_OK)
        return rc;
    int ex1 = 0, ex2 = 0;
    rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)key, klen, &ex1);
    if (rc == MDS_OK)
        rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_BYTES_REF, (const uint8_t*)ovs, ovlen, &ex2);
    free(ovs);
    if (rc != MDS_OK)
        return rc;
    if (ex1) {
        if (mds_bmap_ex(st)->pair_count > 0u)
            mds_bmap_ex(st)->pair_count--;
        mds_store_mark_meta_dirty(st);
        *out_existed = 1;
    }
    return MDS_OK;
}

int mds_bmap_del_val(mds_store_t* st, const char* val, size_t vlen, int* out_existed)
{
    if (!st || (!val && vlen > 0u) || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_existed = 0;
    dval_t old_k = dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_BYTES_REF, (const uint8_t*)val, vlen, &old_k, &found);
    if (rc != MDS_OK || !found)
        return rc;
    char* oks = NULL;
    size_t oklen = 0u;
    rc = mds_dval_to_str_buf(st, old_k, &oks, &oklen);
    if (rc != MDS_OK)
        return rc;
    int ex1 = 0, ex2 = 0;
    rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_BYTES_REF, (const uint8_t*)val, vlen, &ex1);
    if (rc == MDS_OK)
        rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_STR_REF, (const uint8_t*)oks, oklen, &ex2);
    free(oks);
    if (rc != MDS_OK)
        return rc;
    if (ex1) {
        if (mds_bmap_ex(st)->pair_count > 0u)
            mds_bmap_ex(st)->pair_count--;
        mds_store_mark_meta_dirty(st);
        *out_existed = 1;
    }
    return MDS_OK;
}

int mds_bmap_clear(mds_store_t* st)
{
    int rc = mds_ehash_clear(st);
    if (rc != MDS_OK)
        return rc;
    mds_bmap_extra_t* ex = mds_bmap_ex(st);
    memset(ex, 0, sizeof(*ex));
    ex->sub_magic = MDS_BMAP_MAGIC;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

// =========================================================================
// Table (2D sparse row, col -> dval_t; key packed as [u32 rlen][row][col])
// =========================================================================

static uint8_t* mds_tbl_encode_key(const char* row, size_t rlen, const char* col, size_t clen,
    uint8_t stack_buf[256], size_t* out_len)
{
    if (rlen > UINT32_MAX || clen > SIZE_MAX - 4u - rlen)
        return NULL;
    size_t tot = 4u + rlen + clen;
    *out_len = tot;
    uint8_t* buf = (tot <= 256u) ? stack_buf : (uint8_t*)malloc(tot);
    if (!buf)
        return NULL;
    uint32_t rl32 = (uint32_t)rlen;
    memcpy(buf, &rl32, 4u);
    if (rlen > 0u)
        memcpy(buf + 4u, row, rlen);
    if (clen > 0u)
        memcpy(buf + 4u + rlen, col, clen);
    return buf;
}

int mds_tbl_decode_key(const uint8_t* raw, size_t raw_len, const char** out_row, size_t* out_rlen,
    const char** out_col, size_t* out_clen)
{
    if (!raw || raw_len < 4u)
        return MDS_ERR_CORRUPT;
    uint32_t rl32 = 0u;
    memcpy(&rl32, raw, 4u);
    if (4u + (size_t)rl32 > raw_len)
        return MDS_ERR_CORRUPT;
    *out_row = (const char*)(raw + 4u);
    *out_rlen = (size_t)rl32;
    *out_col = (const char*)(raw + 4u + rl32);
    *out_clen = raw_len - 4u - (size_t)rl32;
    return MDS_OK;
}

int mds_tbl_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    int rc = mds_ehash_init(st);
    if (rc != MDS_OK)
        return rc;
    mds_tbl_extra_t* ex = mds_tbl_ex(st);
    if (ex->sub_magic != MDS_TBL_MAGIC) {
        if (mds_store_is_readonly(st))
            return MDS_ERR_CORRUPT;
        memset(ex, 0, sizeof(*ex));
        ex->sub_magic = MDS_TBL_MAGIC;
        mds_store_mark_meta_dirty(st);
    }
    return MDS_OK;
}

uint64_t mds_tbl_size(const mds_store_t* st)
{
    return mds_ehash_size(st);
}

int mds_tbl_put(mds_store_t* st, const char* row, size_t rlen, const char* col, size_t clen, dval_t val)
{
    if (!st || (!row && rlen > 0u) || (!col && clen > 0u))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint8_t sbuf[256];
    size_t klen = 0u;
    uint8_t* kb = mds_tbl_encode_key(row, rlen, col, clen, sbuf, &klen);
    if (!kb)
        return MDS_ERR_OOM;
    int rep = 0;
    int rc = mds_ehash_set_raw(st, (uint8_t)MDS_VAL_BYTES_REF, kb, klen, val, &rep);
    if (kb != sbuf)
        free(kb);
    if (rc == MDS_OK) {
        mds_tbl_ex(st)->cell_count = mds_ehash_size(st);
        mds_store_mark_meta_dirty(st);
    }
    return rc;
}

int mds_tbl_get(mds_store_t* st, const char* row, size_t rlen, const char* col, size_t clen,
    dval_t* out_val, int* out_found)
{
    if (!st || (!row && rlen > 0u) || (!col && clen > 0u) || !out_found)
        return MDS_ERR_INVALID;
    uint8_t sbuf[256];
    size_t klen = 0u;
    uint8_t* kb = mds_tbl_encode_key(row, rlen, col, clen, sbuf, &klen);
    if (!kb)
        return MDS_ERR_OOM;
    int rc = mds_ehash_get_raw(st, (uint8_t)MDS_VAL_BYTES_REF, kb, klen, out_val, out_found);
    if (kb != sbuf)
        free(kb);
    return rc;
}

int mds_tbl_del(mds_store_t* st, const char* row, size_t rlen, const char* col, size_t clen, int* out_existed)
{
    if (!st || (!row && rlen > 0u) || (!col && clen > 0u) || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint8_t sbuf[256];
    size_t klen = 0u;
    uint8_t* kb = mds_tbl_encode_key(row, rlen, col, clen, sbuf, &klen);
    if (!kb)
        return MDS_ERR_OOM;
    int rc = mds_ehash_del_raw(st, (uint8_t)MDS_VAL_BYTES_REF, kb, klen, out_existed);
    if (kb != sbuf)
        free(kb);
    if (rc == MDS_OK) {
        mds_tbl_ex(st)->cell_count = mds_ehash_size(st);
        mds_store_mark_meta_dirty(st);
    }
    return rc;
}

int mds_tbl_clear(mds_store_t* st)
{
    int rc = mds_ehash_clear(st);
    if (rc != MDS_OK)
        return rc;
    mds_tbl_extra_t* ex = mds_tbl_ex(st);
    memset(ex, 0, sizeof(*ex));
    ex->sub_magic = MDS_TBL_MAGIC;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}
