#include "mds-hashds.h"

#include <stdlib.h>

#define MDS_MM_HDR_OFF 64u

static mds_mset_extra_t* mds_mset_ex(hd_store_t* st)
{
    return (mds_mset_extra_t*)(void*)((uint8_t*)hd_store_smeta(st) + MDS_EH_EXTRA_OFF);
}

static const mds_mset_extra_t* mds_mset_ex_const(const hd_store_t* st)
{
    return (const mds_mset_extra_t*)(const void*)((const uint8_t*)hd_store_smeta_const(st) + MDS_EH_EXTRA_OFF);
}

static mds_mmap_extra_t* mds_mmap_ex(hd_store_t* st)
{
    return (mds_mmap_extra_t*)(void*)((uint8_t*)hd_store_smeta(st) + MDS_EH_EXTRA_OFF);
}

static const mds_mmap_extra_t* mds_mmap_ex_const(const hd_store_t* st)
{
    return (const mds_mmap_extra_t*)(const void*)((const uint8_t*)hd_store_smeta_const(st) + MDS_EH_EXTRA_OFF);
}

static mds_bmap_extra_t* mds_bmap_ex(hd_store_t* st)
{
    return (mds_bmap_extra_t*)(void*)((uint8_t*)hd_store_smeta(st) + MDS_EH_EXTRA_OFF);
}

static const mds_bmap_extra_t* mds_bmap_ex_const(const hd_store_t* st)
{
    return (const mds_bmap_extra_t*)(const void*)((const uint8_t*)hd_store_smeta_const(st) + MDS_EH_EXTRA_OFF);
}

static mds_tbl_extra_t* mds_tbl_ex(hd_store_t* st)
{
    return (mds_tbl_extra_t*)(void*)((uint8_t*)hd_store_smeta(st) + MDS_EH_EXTRA_OFF);
}

static const mds_tbl_extra_t* mds_tbl_ex_const(const hd_store_t* st)
{
    return (const mds_tbl_extra_t*)(const void*)((const uint8_t*)hd_store_smeta_const(st) + MDS_EH_EXTRA_OFF);
}

static inline uint32_t mds_mm_expected_epp(const hd_store_t* st)
{
    uint32_t psize = hd_store_part_size(st);
    return (psize > MDS_MM_HDR_OFF) ? ((psize - MDS_MM_HDR_OFF) / (uint32_t)sizeof(mds_mm_node_t)) : 0u;
}

static inline uint32_t mds_mm_max_ext(const hd_store_t* st)
{
    uint32_t psize = hd_store_part_size(st);
    return (psize > MDS_MM_HDR_OFF) ? ((psize - MDS_MM_HDR_OFF) >> 2) : 0u;
}

static inline hd_dpart_hdr_t* mds_mm_dhdr(void* pbase)
{
    return (hd_dpart_hdr_t*)pbase;
}

static inline const hd_dpart_hdr_t* mds_mm_dhdr_const(const void* pbase)
{
    return (const hd_dpart_hdr_t*)pbase;
}

static inline mds_mm_node_t* mds_mm_nodes_ptr(void* pbase)
{
    return (mds_mm_node_t*)(void*)((uint8_t*)pbase + MDS_MM_HDR_OFF);
}

static inline const mds_mm_node_t* mds_mm_nodes_const(const void* pbase)
{
    return (const mds_mm_node_t*)(const void*)((const uint8_t*)pbase + MDS_MM_HDR_OFF);
}

static inline uint32_t* mds_mm_dir_ptr(void* dbase)
{
    return (uint32_t*)(void*)((uint8_t*)dbase + MDS_MM_HDR_OFF);
}

static inline const uint32_t* mds_mm_dir_const(const void* dbase)
{
    return (const uint32_t*)(const void*)((const uint8_t*)dbase + MDS_MM_HDR_OFF);
}

static void mds_mm_init_dpart_hdr(hd_store_t* st, uint32_t pid, void* pbase, uint32_t used_bytes)
{
    hd_dpart_hdr_t* dh = mds_mm_dhdr(pbase);
    memset(dh, 0, sizeof(*dh));
    dh->magic = HD_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)HD_KIND_MULTIMAP;
    dh->used_bytes = used_bytes;
    hd_part_set_used(st, pid, used_bytes);
}

static int mds_mm_dpart_valid(const hd_store_t* st, uint32_t pid, const void* pbase)
{
    const hd_dpart_hdr_t* dh = mds_mm_dhdr_const(pbase);
    uint32_t psize = hd_store_part_size(st);
    return dh->magic == HD_DPART_MAGIC && dh->ds_kind == (uint32_t)HD_KIND_MULTIMAP
        && dh->part_id == pid && dh->used_bytes >= MDS_MM_HDR_OFF && dh->used_bytes <= psize;
}

static int mds_hashds_read_raw_str(hd_store_t* st, uint8_t key_kind, const uint8_t* kdata, size_t klen,
    char stack_buf[MDS_EH_LOCAL_MAX], const char** out_ptr, size_t* out_len, char** out_owned, int* out_found)
{
    *out_ptr = NULL;
    *out_len = 0u;
    *out_owned = NULL;
    *out_found = 0;
    hd_dval_t dv = hd_dval_undef();
    size_t llen = 0u;
    uint8_t ltag = 0u;
    int found = 0;
    int rc = mds_ehash_get_raw_val(st, key_kind, kdata, klen, &dv,
        (uint8_t*)stack_buf, MDS_EH_LOCAL_MAX, &llen, &ltag, &found);
    if (rc != HD_OK || !found)
        return rc;
    if (ltag != 0u) {
        *out_ptr = stack_buf;
        *out_len = llen;
        *out_found = 1;
        return HD_OK;
    }
    uint8_t tag = hd_dval_tag(dv);
    if (tag == (uint8_t)HD_VAL_STR_INLINE) {
        size_t ilen = hd_dval_inline_str_bytes(dv, stack_buf);
        *out_ptr = stack_buf;
        *out_len = ilen;
        *out_found = 1;
        return HD_OK;
    }
    if (tag != (uint8_t)HD_VAL_STR_REF)
        return HD_ERR_CORRUPT;
    uint8_t* buf = NULL;
    size_t len = 0u;
    rc = hd_dval_read_payload(st, dv, &buf, &len);
    if (rc != HD_OK)
        return rc;
    *out_ptr = (const char*)buf;
    *out_len = len;
    *out_owned = (char*)buf;
    *out_found = 1;
    return HD_OK;
}

// =========================================================================
// Multiset
// =========================================================================

int mds_mset_init(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    int rc = mds_ehash_init(st);
    if (rc != HD_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    if (ex->sub_magic != MDS_MSET_MAGIC) {
        if (hd_store_is_readonly(st))
            return HD_ERR_CORRUPT;
        memset(ex, 0, sizeof(*ex));
        ex->sub_magic = MDS_MSET_MAGIC;
        hd_store_mark_meta_dirty(st);
    }
    return HD_OK;
}

int mds_mset_validate_open(hd_store_t* st)
{
    if (!st)
        return HD_ERR_CORRUPT;
    int rc = mds_ehash_verify(st);
    if (rc != HD_OK)
        return rc;
    const mds_mset_extra_t* ex = mds_mset_ex_const(st);
    if (ex->sub_magic != MDS_MSET_MAGIC)
        return HD_ERR_CORRUPT;
    uint64_t sz = mds_ehash_size(st);
    if (sz == 0u ? (ex->total_size != 0u) : (ex->total_size < sz))
        return HD_ERR_CORRUPT;
    return HD_OK;
}

uint64_t mds_mset_size(const hd_store_t* st)
{
    return mds_ehash_size(st);
}

uint64_t mds_mset_total(const hd_store_t* st)
{
    return st ? mds_mset_ex_const(st)->total_size : 0u;
}

int mds_mset_add(hd_store_t* st, const char* key, size_t klen, uint64_t n, uint64_t* out_count)
{
    if (!st || (!key && klen > 0u) || !out_count)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    hd_dval_t cur_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != HD_OK)
        return rc;
    uint64_t cur = found ? cur_v.hi : 0u;
    if (n == 0u) {
        *out_count = cur;
        return HD_OK;
    }
    mds_mset_extra_t* ex = mds_mset_ex(st);
    // Reject overflow before mutating so total_size never saturates/drifts and bricks open()
    if (n > UINT64_MAX - cur || n > UINT64_MAX - ex->total_size)
        return HD_ERR_FULL;
    uint64_t nv = cur + n;
    hd_dval_t dv = { (uint64_t)HD_VAL_I64, nv };
    int rep = 0;
    rc = mds_ehash_set_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, dv, &rep);
    if (rc != HD_OK)
        return rc;
    ex = mds_mset_ex(st);
    ex->total_size += n;
    hd_store_mark_meta_dirty(st);
    *out_count = nv;
    return HD_OK;
}

int mds_mset_remove(hd_store_t* st, const char* key, size_t klen, uint64_t n, uint64_t* out_count)
{
    if (!st || (!key && klen > 0u) || !out_count)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    hd_dval_t cur_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != HD_OK)
        return rc;
    if (!found) {
        *out_count = 0u;
        return HD_OK;
    }
    uint64_t cur = cur_v.hi;
    if (n == 0u) {
        *out_count = cur;
        return HD_OK;
    }
    uint64_t drop = n >= cur ? cur : n;
    uint64_t nv = cur - drop;
    if (nv == 0u) {
        int ex_flag = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &ex_flag);
    } else {
        hd_dval_t dv = { (uint64_t)HD_VAL_I64, nv };
        int rep = 0;
        rc = mds_ehash_set_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, dv, &rep);
    }
    if (rc != HD_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    ex->total_size = (ex->total_size >= drop) ? (ex->total_size - drop) : 0u;
    hd_store_mark_meta_dirty(st);
    *out_count = nv;
    return HD_OK;
}

int mds_mset_count(hd_store_t* st, const char* key, size_t klen, uint64_t* out_count)
{
    if (!st || (!key && klen > 0u) || !out_count)
        return HD_ERR_INVALID;
    hd_dval_t cur_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != HD_OK)
        return rc;
    *out_count = found ? cur_v.hi : 0u;
    return HD_OK;
}

int mds_mset_set_count(hd_store_t* st, const char* key, size_t klen, uint64_t count)
{
    if (!st || (!key && klen > 0u))
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    hd_dval_t cur_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != HD_OK)
        return rc;
    uint64_t cur = found ? cur_v.hi : 0u;
    if (count == 0u) {
        if (!found)
            return HD_OK;
        int existed = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &existed);
        if (rc != HD_OK)
            return rc;
        mds_mset_extra_t* ex = mds_mset_ex(st);
        ex->total_size = (ex->total_size >= cur) ? (ex->total_size - cur) : 0u;
        hd_store_mark_meta_dirty(st);
        return HD_OK;
    }
    mds_mset_extra_t* ex = mds_mset_ex(st);
    if (count > cur && (count - cur) > UINT64_MAX - ex->total_size)
        return HD_ERR_FULL;
    hd_dval_t dv = { (uint64_t)HD_VAL_I64, count };
    int rep = 0;
    rc = mds_ehash_set_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, dv, &rep);
    if (rc != HD_OK)
        return rc;
    ex = mds_mset_ex(st);
    if (count >= cur)
        ex->total_size += (count - cur);
    else {
        uint64_t d = cur - count;
        ex->total_size = (ex->total_size >= d) ? (ex->total_size - d) : 0u;
    }
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_mset_del(hd_store_t* st, const char* key, size_t klen, int* out_existed)
{
    if (!st || (!key && klen > 0u) || !out_existed)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    *out_existed = 0;
    hd_dval_t cur_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &cur_v, &found);
    if (rc != HD_OK || !found)
        return rc;
    rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, out_existed);
    if (rc != HD_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    ex->total_size = (ex->total_size >= cur_v.hi) ? (ex->total_size - cur_v.hi) : 0u;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_mset_clear(hd_store_t* st)
{
    int rc = mds_ehash_clear(st);
    if (rc != HD_OK)
        return rc;
    mds_mset_extra_t* ex = mds_mset_ex(st);
    memset(ex, 0, sizeof(*ex));
    ex->sub_magic = MDS_MSET_MAGIC;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_mset_compact(hd_store_t* st)
{
    return mds_ehash_compact(st);
}

// =========================================================================
// Multimap (ehash key -> packed (count, head, tail) over 64B-hdr node slabs)
// =========================================================================

static hd_dval_t mds_mm_pack_hdr(uint32_t count, uint32_t head, uint32_t tail)
{
    hd_dval_t v;
    v.lo = (uint64_t)HD_VAL_I64 | ((uint64_t)count << 32);
    v.hi = (uint64_t)head | ((uint64_t)tail << 32);
    return v;
}

static void mds_mm_unpack_hdr(hd_dval_t v, uint32_t* count, uint32_t* head, uint32_t* tail)
{
    *count = (uint32_t)(v.lo >> 32);
    *head = (uint32_t)(v.hi & 0xFFFFFFFFu);
    *tail = (uint32_t)(v.hi >> 32);
}

static int mds_mm_get_part_pid(hd_store_t* st, const mds_mmap_extra_t* ex, uint32_t pi, uint32_t* out_pid)
{
    if (pi >= ex->list_parts)
        return HD_ERR_CORRUPT;
    if (pi < 32u) {
        *out_pid = ex->list_pids[pi];
        return HD_OK;
    }
    uint32_t dir_pid = ex->list_dir_pid;
    if (dir_pid == HD_INVALID_ID)
        return HD_ERR_CORRUPT;
    uint32_t ext_idx = pi - 32u;
    if (ext_idx >= mds_mm_max_ext(st))
        return HD_ERR_CORRUPT;
    const void* dbase = NULL;
    int rc = hd_part_acquire_ro(st, dir_pid, &dbase);
    if (rc != HD_OK)
        return rc;
    if (!mds_mm_dpart_valid(st, dir_pid, dbase)) {
        hd_part_release_ro(st, dir_pid);
        return HD_ERR_CORRUPT;
    }
    *out_pid = mds_mm_dir_const(dbase)[ext_idx];
    hd_part_release_ro(st, dir_pid);
    return HD_OK;
}

static int mds_mm_read_node(hd_store_t* st, uint32_t nid, mds_mm_node_t* out)
{
    const mds_mmap_extra_t* ex = mds_mmap_ex_const(st);
    uint32_t epp = ex->node_epp;
    if (epp == 0u || nid >= ex->node_used)
        return HD_ERR_CORRUPT;
    uint32_t pi = (__builtin_expect(nid < epp, 1)) ? 0u : (nid / epp);
    uint32_t local = (__builtin_expect(nid < epp, 1)) ? nid : (nid % epp);
    uint32_t pid = HD_INVALID_ID;
    int rc = mds_mm_get_part_pid(st, ex, pi, &pid);
    if (rc != HD_OK)
        return rc;
    const void* pbase = NULL;
    rc = hd_part_acquire_ro(st, pid, &pbase);
    if (rc != HD_OK)
        return rc;
    if (!mds_mm_dpart_valid(st, pid, pbase)) {
        hd_part_release_ro(st, pid);
        return HD_ERR_CORRUPT;
    }
    *out = mds_mm_nodes_const(pbase)[local];
    hd_part_release_ro(st, pid);
    return HD_OK;
}

static int mds_mm_write_node(hd_store_t* st, uint32_t nid, const mds_mm_node_t* in)
{
    const mds_mmap_extra_t* ex = mds_mmap_ex_const(st);
    uint32_t epp = ex->node_epp;
    if (epp == 0u || nid >= ex->node_used)
        return HD_ERR_CORRUPT;
    uint32_t pi = (__builtin_expect(nid < epp, 1)) ? 0u : (nid / epp);
    uint32_t local = (__builtin_expect(nid < epp, 1)) ? nid : (nid % epp);
    uint32_t pid = HD_INVALID_ID;
    int rc = mds_mm_get_part_pid(st, ex, pi, &pid);
    if (rc != HD_OK)
        return rc;
    void* pbase = NULL;
    rc = hd_part_acquire_rw(st, pid, &pbase);
    if (rc != HD_OK)
        return rc;
    if (!mds_mm_dpart_valid(st, pid, pbase)) {
        hd_part_release_rw(st, pid, 0);
        return HD_ERR_CORRUPT;
    }
    mds_mm_nodes_ptr(pbase)[local] = *in;
    uint32_t end_b = MDS_MM_HDR_OFF + (local + 1u) * (uint32_t)sizeof(mds_mm_node_t);
    hd_dpart_hdr_t* dh = mds_mm_dhdr(pbase);
    if (end_b > dh->used_bytes) {
        dh->used_bytes = end_b;
        hd_part_set_used(st, pid, end_b);
    }
    hd_part_release_rw(st, pid, 1);
    return HD_OK;
}

static int mds_mm_alloc_node(hd_store_t* st, uint32_t* out_nid)
{
    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    if (ex->free_head != HD_INVALID_ID) {
        uint32_t nid = ex->free_head;
        mds_mm_node_t nd;
        int rc = mds_mm_read_node(st, nid, &nd);
        if (rc != HD_OK)
            return rc;
        ex->free_head = nd.next;
        *out_nid = nid;
        return HD_OK;
    }
    uint32_t epp = ex->node_epp;
    if (epp == 0u)
        return HD_ERR_CORRUPT;
    uint32_t nid = ex->node_used;
    if (nid == UINT32_MAX)
        return HD_ERR_FULL;
    uint32_t pi = (__builtin_expect(nid < epp, 1)) ? 0u : (nid / epp);
    if (pi >= ex->list_parts) {
        uint32_t max_ext = mds_mm_max_ext(st);
        if (pi >= 32u + max_ext)
            return HD_ERR_FULL;
        // Allocate indirect directory partition on transition past 32 direct list_pids (demand-paged)
        int created_dir = 0;
        if (pi >= 32u && ex->list_dir_pid == HD_INVALID_ID) {
            uint32_t dpid = HD_INVALID_ID;
            int rc = hd_part_alloc(st, HD_PART_ACTIVE, &dpid);
            if (rc != HD_OK)
                return rc;
            void* dbase = NULL;
            rc = hd_part_acquire_rw(st, dpid, &dbase);
            if (rc != HD_OK) {
                (void)hd_part_free(st, dpid);
                return rc;
            }
            mds_mm_init_dpart_hdr(st, dpid, dbase, MDS_MM_HDR_OFF);
            hd_part_release_rw(st, dpid, 1);
            ex = mds_mmap_ex(st);
            ex->list_dir_pid = dpid;
            created_dir = 1;
        }
        uint32_t pid = HD_INVALID_ID;
        int rc = hd_part_alloc(st, HD_PART_ACTIVE, &pid);
        if (rc != HD_OK) {
            if (created_dir) {
                (void)hd_part_free(st, ex->list_dir_pid);
                ex->list_dir_pid = HD_INVALID_ID;
            }
            return rc;
        }
        void* pbase = NULL;
        rc = hd_part_acquire_rw(st, pid, &pbase);
        if (rc != HD_OK) {
            (void)hd_part_free(st, pid);
            if (created_dir) {
                (void)hd_part_free(st, ex->list_dir_pid);
                ex->list_dir_pid = HD_INVALID_ID;
            }
            return rc;
        }
        mds_mm_init_dpart_hdr(st, pid, pbase, MDS_MM_HDR_OFF);
        hd_part_release_rw(st, pid, 1);
        ex = mds_mmap_ex(st);
        if (ex->list_parts < 32u) {
            ex->list_pids[ex->list_parts++] = pid;
        } else {
            uint32_t ext_idx = ex->list_parts - 32u;
            void* dbase = NULL;
            rc = hd_part_acquire_rw(st, ex->list_dir_pid, &dbase);
            if (rc != HD_OK) {
                (void)hd_part_free(st, pid);
                if (created_dir) {
                    (void)hd_part_free(st, ex->list_dir_pid);
                    ex->list_dir_pid = HD_INVALID_ID;
                }
                return rc;
            }
            mds_mm_dir_ptr(dbase)[ext_idx] = pid;
            uint32_t end_b = MDS_MM_HDR_OFF + (ext_idx + 1u) * (uint32_t)sizeof(uint32_t);
            hd_dpart_hdr_t* dh = mds_mm_dhdr(dbase);
            if (end_b > dh->used_bytes) {
                dh->used_bytes = end_b;
                hd_part_set_used(st, ex->list_dir_pid, end_b);
            }
            hd_part_release_rw(st, ex->list_dir_pid, 1);
            ex = mds_mmap_ex(st);
            ex->list_parts++;
        }
    }
    ex->node_used++;
    *out_nid = nid;
    return HD_OK;
}

int mds_mmap_init(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    int rc = mds_ehash_init(st);
    if (rc != HD_OK)
        return rc;
    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    if (ex->sub_magic != MDS_MMAP_MAGIC) {
        if (hd_store_is_readonly(st))
            return HD_ERR_CORRUPT;
        memset(ex, 0, sizeof(*ex));
        ex->sub_magic = MDS_MMAP_MAGIC;
        ex->node_epp = mds_mm_expected_epp(st);
        ex->free_head = HD_INVALID_ID;
        ex->list_dir_pid = HD_INVALID_ID;
        hd_store_mark_meta_dirty(st);
    }
    return HD_OK;
}

int mds_mmap_validate_open(hd_store_t* st)
{
    if (!st)
        return HD_ERR_CORRUPT;
    int rc = mds_ehash_verify(st);
    if (rc != HD_OK)
        return rc;
    const mds_mmap_extra_t* ex = mds_mmap_ex_const(st);
    uint32_t expected_epp = mds_mm_expected_epp(st);
    if (ex->sub_magic != MDS_MMAP_MAGIC || ex->node_epp != expected_epp || expected_epp == 0u)
        return HD_ERR_CORRUPT;
    uint32_t max_parts = 32u + mds_mm_max_ext(st);
    if (ex->list_parts > max_parts)
        return HD_ERR_CORRUPT;
    if (ex->list_parts <= 32u && ex->list_dir_pid != HD_INVALID_ID)
        return HD_ERR_CORRUPT;
    if ((uint64_t)ex->node_used > (uint64_t)ex->list_parts * (uint64_t)ex->node_epp)
        return HD_ERR_CORRUPT;
    if (ex->total_vals > (uint64_t)ex->node_used)
        return HD_ERR_CORRUPT;
    if (ex->free_head != HD_INVALID_ID && ex->free_head >= ex->node_used)
        return HD_ERR_CORRUPT;

    // Partition disjointness bitmap: node_pids & list_dir_pid must not alias ehash buckets or each other
    uint32_t pcnt = hd_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return HD_ERR_OOM;
    const mds_ehash_smeta_t* esm = (const mds_ehash_smeta_t*)hd_store_smeta_const(st);
    if (esm->active_blob_part != HD_INVALID_ID && esm->active_blob_part < pcnt)
        seen[esm->active_blob_part] = 1u;
    size_t rlen = 0u;
    const uint8_t* rbase = (const uint8_t*)hd_store_routing_ptr_const(st, &rlen);
    if (rbase && rlen >= 32u) {
        uint32_t gd = esm->global_depth;
        uint32_t dlen = 1u << gd;
        if (32u + (size_t)dlen * sizeof(uint32_t) <= rlen) {
            const uint32_t* dpids = (const uint32_t*)(const void*)(rbase + 32u);
            for (uint32_t i = 0u; i < dlen; i++) {
                if (dpids[i] < pcnt)
                    seen[dpids[i]] = 1u;
            }
        }
    }

    if (ex->list_parts > 32u) {
        if (ex->list_dir_pid >= pcnt || seen[ex->list_dir_pid]) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
        seen[ex->list_dir_pid] = 1u;
        const hd_part_entry_t* dpe = hd_store_part_entry_const(st, ex->list_dir_pid);
        if (!dpe || (dpe->flags & HD_PART_FREE) != 0u) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
        const void* dbase = NULL;
        rc = hd_part_acquire_ro(st, ex->list_dir_pid, &dbase);
        if (rc != HD_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_mm_dpart_valid(st, ex->list_dir_pid, dbase);
        hd_part_release_ro(st, ex->list_dir_pid);
        if (!ok) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
    }
    for (uint32_t pi = 0u; pi < ex->list_parts; pi++) {
        uint32_t pid = HD_INVALID_ID;
        rc = mds_mm_get_part_pid(st, ex, pi, &pid);
        if (rc != HD_OK || pid >= pcnt || seen[pid]) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const hd_part_entry_t* pe = hd_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & HD_PART_FREE) != 0u) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        rc = hd_part_acquire_ro(st, pid, &pbase);
        if (rc != HD_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_mm_dpart_valid(st, pid, pbase);
        hd_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return HD_ERR_CORRUPT;
        }
    }
    free(seen);

    // Verify freelist acyclicity and bounds
    if (ex->free_head != HD_INVALID_ID) {
        uint8_t* fseen = (uint8_t*)calloc((size_t)ex->node_used, 1u);
        if (!fseen)
            return HD_ERR_OOM;
        uint32_t cur = ex->free_head;
        uint32_t steps = 0u;
        while (cur != HD_INVALID_ID) {
            if (cur >= ex->node_used || fseen[cur] || steps >= ex->node_used) {
                free(fseen);
                return HD_ERR_CORRUPT;
            }
            fseen[cur] = 1u;
            mds_mm_node_t nd;
            rc = mds_mm_read_node(st, cur, &nd);
            if (rc != HD_OK || nd.state != 0u) {
                free(fseen);
                return (rc != HD_OK) ? rc : HD_ERR_CORRUPT;
            }
            cur = nd.next;
            steps++;
        }
        free(fseen);
    }
    return HD_OK;
}

uint64_t mds_mmap_size(const hd_store_t* st)
{
    return st ? mds_mmap_ex_const(st)->total_vals : 0u;
}

uint64_t mds_mmap_key_count(const hd_store_t* st)
{
    return mds_ehash_size(st);
}

int mds_mmap_put(hd_store_t* st, const char* key, size_t klen, hd_dval_t val)
{
    if (!st || (!key && klen > 0u))
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;

    hd_dval_t hdr_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != HD_OK)
        return rc;

    uint32_t cnt = 0u, head = HD_INVALID_ID, old_tail = HD_INVALID_ID;
    if (found) {
        mds_mm_unpack_hdr(hdr_v, &cnt, &head, &old_tail);
        if (cnt == UINT32_MAX)
            return HD_ERR_FULL;
    }

    uint32_t nid = HD_INVALID_ID;
    rc = mds_mm_alloc_node(st, &nid);
    if (rc != HD_OK)
        return rc;
    mds_mm_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.val = val;
    nd.next = HD_INVALID_ID;
    nd.state = 1u;
    rc = mds_mm_write_node(st, nid, &nd);
    if (rc != HD_OK) {
        mds_mmap_extra_t* ex = mds_mmap_ex(st);
        memset(&nd, 0, sizeof(nd));
        nd.next = ex->free_head;
        ex->free_head = nid;
        (void)mds_mm_write_node(st, nid, &nd);
        return rc;
    }

    int linked_tail = 0;
    uint32_t new_head = found ? head : nid;
    if (found) {
        mds_mm_node_t tnd;
        rc = mds_mm_read_node(st, old_tail, &tnd);
        if (rc == HD_OK) {
            tnd.next = nid;
            rc = mds_mm_write_node(st, old_tail, &tnd);
            if (rc == HD_OK)
                linked_tail = 1;
        }
    }
    if (rc == HD_OK) {
        int rep = 0;
        rc = mds_ehash_set_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen,
            mds_mm_pack_hdr(cnt + 1u, new_head, nid), &rep);
    }
    if (rc != HD_OK) {
        if (linked_tail) {
            mds_mm_node_t tnd;
            if (mds_mm_read_node(st, old_tail, &tnd) == HD_OK) {
                tnd.next = HD_INVALID_ID;
                (void)mds_mm_write_node(st, old_tail, &tnd);
            }
        }
        mds_mmap_extra_t* ex = mds_mmap_ex(st);
        memset(&nd, 0, sizeof(nd));
        nd.next = ex->free_head;
        ex->free_head = nid;
        (void)mds_mm_write_node(st, nid, &nd);
        return rc;
    }
    mds_mmap_ex(st)->total_vals++;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_mmap_read_chain(hd_store_t* st, hd_dval_t packed_hdr, hd_dval_t** out_vals, size_t* out_n)
{
    uint32_t cnt = 0u, head = HD_INVALID_ID, tail = HD_INVALID_ID;
    mds_mm_unpack_hdr(packed_hdr, &cnt, &head, &tail);
    (void)tail;
    if (cnt == 0u) {
        *out_vals = NULL;
        *out_n = 0u;
        return HD_OK;
    }
    const mds_mmap_extra_t* ex = mds_mmap_ex_const(st);
    uint32_t epp = ex->node_epp;
    if (epp == 0u || cnt > ex->node_used)
        return HD_ERR_CORRUPT;
    hd_dval_t* arr = (hd_dval_t*)malloc((size_t)cnt * sizeof(hd_dval_t));
    if (!arr)
        return HD_ERR_OOM;

    // Pin-cached chain walk (1 acquire when chain is co-located in 1 partition)
    hd_part_rc_t prc;
    hd_part_rc_init(&prc, st);
    uint32_t cur = head;
    size_t n = 0u;
    int rc = HD_OK;
    while (cur != HD_INVALID_ID && n < cnt) {
        if (cur >= ex->node_used) {
            rc = HD_ERR_CORRUPT;
            break;
        }
        uint32_t pi = cur / epp;
        uint32_t local = cur % epp;
        uint32_t pid = HD_INVALID_ID;
        rc = mds_mm_get_part_pid(st, ex, pi, &pid);
        if (rc != HD_OK)
            break;
        rc = hd_part_rc_pin(&prc, pid);
        if (rc != HD_OK)
            break;
        if (!mds_mm_dpart_valid(st, pid, prc.base)) {
            rc = HD_ERR_CORRUPT;
            break;
        }
        mds_mm_node_t nd = mds_mm_nodes_const(prc.base)[local];
        arr[n++] = nd.val;
        cur = nd.next;
    }
    hd_part_rc_done(&prc);
    if (rc != HD_OK || n != cnt) {
        free(arr);
        return (rc != HD_OK) ? rc : HD_ERR_CORRUPT;
    }
    *out_vals = arr;
    *out_n = n;
    return HD_OK;
}

int mds_mmap_get(hd_store_t* st, const char* key, size_t klen, hd_dval_t** out_vals, size_t* out_n)
{
    if (!st || (!key && klen > 0u) || !out_vals || !out_n)
        return HD_ERR_INVALID;
    *out_vals = NULL;
    *out_n = 0u;
    hd_dval_t hdr_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != HD_OK || !found)
        return rc;
    return mds_mmap_read_chain(st, hdr_v, out_vals, out_n);
}

int mds_mmap_count(hd_store_t* st, const char* key, size_t klen, uint32_t* out_count)
{
    if (!st || (!key && klen > 0u) || !out_count)
        return HD_ERR_INVALID;
    *out_count = 0u;
    hd_dval_t hdr_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != HD_OK || !found)
        return rc;
    uint32_t cnt = 0u, h = 0u, t = 0u;
    mds_mm_unpack_hdr(hdr_v, &cnt, &h, &t);
    *out_count = cnt;
    return HD_OK;
}

int mds_mmap_del(hd_store_t* st, const char* key, size_t klen, uint32_t* out_removed)
{
    if (!st || (!key && klen > 0u) || !out_removed)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    *out_removed = 0u;
    hd_dval_t hdr_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != HD_OK || !found)
        return rc;
    int existed = 0;
    rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &existed);
    if (rc != HD_OK)
        return rc;

    uint32_t cnt = 0u, cur = HD_INVALID_ID, tail = HD_INVALID_ID;
    mds_mm_unpack_hdr(hdr_v, &cnt, &cur, &tail);
    uint32_t rem = 0u;
    while (cur != HD_INVALID_ID && rem < cnt) {
        mds_mm_node_t nd;
        rc = mds_mm_read_node(st, cur, &nd);
        if (rc != HD_OK)
            return rc;
        uint32_t next = nd.next;
        hd_dval_t v = nd.val;
        mds_mmap_extra_t* ex = mds_mmap_ex(st);
        memset(&nd, 0, sizeof(nd));
        nd.next = ex->free_head;
        ex->free_head = cur;
        rc = mds_mm_write_node(st, cur, &nd);
        if (rc != HD_OK)
            return rc;
        if (hd_dval_is_ref(v))
            mds_ehash_release_ext_val(st, v);
        rem++;
        cur = next;
    }
    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    ex->total_vals = (ex->total_vals >= rem) ? (ex->total_vals - rem) : 0u;
    hd_store_mark_meta_dirty(st);
    *out_removed = rem;
    return HD_OK;
}

int mds_mmap_remove_at(hd_store_t* st, const char* key, size_t klen, uint32_t idx, hd_dval_t* out_val, int* out_found)
{
    if (!st || (!key && klen > 0u) || !out_val || !out_found)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    *out_found = 0;
    *out_val = hd_dval_undef();
    hd_dval_t hdr_v = hd_dval_undef();
    int found = 0;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &hdr_v, &found);
    if (rc != HD_OK || !found)
        return rc;
    uint32_t cnt = 0u, head = HD_INVALID_ID, tail = HD_INVALID_ID;
    mds_mm_unpack_hdr(hdr_v, &cnt, &head, &tail);
    if (idx >= cnt)
        return HD_OK;

    uint32_t prev = HD_INVALID_ID;
    uint32_t cur = head;
    mds_mm_node_t nd;
    memset(&nd, 0, sizeof(nd));
    for (uint32_t i = 0; i <= idx; i++) {
        rc = mds_mm_read_node(st, cur, &nd);
        if (rc != HD_OK)
            return rc;
        if (i < idx) {
            prev = cur;
            cur = nd.next;
        }
    }
    uint32_t next = nd.next;
    *out_val = nd.val;
    *out_found = 1;

    if (prev == HD_INVALID_ID)
        head = next;
    else {
        mds_mm_node_t pnd;
        rc = mds_mm_read_node(st, prev, &pnd);
        if (rc != HD_OK)
            return rc;
        pnd.next = next;
        rc = mds_mm_write_node(st, prev, &pnd);
        if (rc != HD_OK)
            return rc;
    }
    if (cur == tail)
        tail = prev;

    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    memset(&nd, 0, sizeof(nd));
    nd.next = ex->free_head;
    ex->free_head = cur;
    rc = mds_mm_write_node(st, cur, &nd);
    if (rc != HD_OK)
        return rc;

    cnt--;
    if (cnt == 0u) {
        int existed = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &existed);
    } else {
        int rep = 0;
        rc = mds_ehash_set_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen,
            mds_mm_pack_hdr(cnt, head, tail), &rep);
    }
    if (rc != HD_OK)
        return rc;
    ex = mds_mmap_ex(st);
    if (ex->total_vals > 0u)
        ex->total_vals--;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_mmap_clear(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;

    const mds_mmap_extra_t* ex = mds_mmap_ex_const(st);
    uint32_t lparts = ex->list_parts;
    uint32_t dir_pid = ex->list_dir_pid;
    uint32_t epp = ex->node_epp;
    uint32_t nused = ex->node_used;

    uint32_t* lpids = lparts ? (uint32_t*)malloc((size_t)lparts * sizeof(uint32_t)) : NULL;
    if (lparts && !lpids)
        return HD_ERR_OOM;
    uint32_t valid_lp = 0u;
    for (uint32_t pi = 0u; pi < lparts; pi++) {
        uint32_t pid = HD_INVALID_ID;
        if (mds_mm_get_part_pid(st, ex, pi, &pid) == HD_OK)
            lpids[valid_lp++] = pid;
    }

    // Collect and release external value refs in fixed stack batch (pin-safe, 0 OOM leaks)
    if (epp > 0u && nused > 0u) {
        hd_dval_t batch[256];
        for (uint32_t pi = 0u; pi < valid_lp; pi++) {
            uint32_t base_id = pi * epp;
            if (base_id >= nused)
                break;
            uint32_t take = nused - base_id;
            if (take > epp)
                take = epp;
            uint32_t j = 0u;
            for (;;) {
                size_t nb = 0u;
                int more = 0;
                const void* pbase = NULL;
                if (hd_part_acquire_ro(st, lpids[pi], &pbase) != HD_OK)
                    break;
                if (mds_mm_dpart_valid(st, lpids[pi], pbase)) {
                    const mds_mm_node_t* nodes = mds_mm_nodes_const(pbase);
                    for (; j < take; j++) {
                        if (nodes[j].state == 1u && hd_dval_is_ref(nodes[j].val)) {
                            if (nb >= 256u) {
                                more = 1;
                                break;
                            }
                            batch[nb++] = nodes[j].val;
                        }
                    }
                }
                hd_part_release_ro(st, lpids[pi]);
                for (size_t r = 0u; r < nb; r++)
                    mds_ehash_release_ext_val(st, batch[r]);
                if (!more)
                    break;
            }
        }
    }

    for (uint32_t pi = 0u; pi < valid_lp; pi++)
        (void)hd_part_free(st, lpids[pi]);
    free(lpids);
    if (lparts > 32u && dir_pid != HD_INVALID_ID)
        (void)hd_part_free(st, dir_pid);

    int rc = mds_ehash_clear(st);
    if (rc != HD_OK)
        return rc;
    mds_mmap_extra_t* wex = mds_mmap_ex(st);
    memset(wex, 0, sizeof(*wex));
    wex->sub_magic = MDS_MMAP_MAGIC;
    wex->node_epp = mds_mm_expected_epp(st);
    wex->free_head = HD_INVALID_ID;
    wex->list_dir_pid = HD_INVALID_ID;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

typedef struct {
    size_t koff;
    uint32_t klen;
    uint32_t cnt;
    uint32_t new_head;
    uint32_t new_tail;
    hd_dval_t old_hdr;
} mds_mm_citem_t;

_Static_assert(sizeof(mds_mm_citem_t) == 40, "mds_mm_citem_t 40 bytes");

typedef struct {
    mds_mm_citem_t* items;
    size_t n;
    size_t cap;
    uint8_t* kbuf;
    size_t kused;
    size_t kcap;
} mds_mm_csnap_t;

static int mds_mm_compact_visit(hd_store_t* st, uint8_t ktag, const uint8_t* kdata, size_t klen,
    hd_dval_t val, const uint8_t* vlocal, size_t vlen, uint8_t vtag, void* udata)
{
    (void)st;
    (void)ktag;
    (void)vlocal;
    (void)vlen;
    (void)vtag;
    mds_mm_csnap_t* s = (mds_mm_csnap_t*)udata;
    if (klen > UINT32_MAX)
        return HD_ERR_CORRUPT;
    if (s->n == s->cap) {
        size_t nc = s->cap ? (s->cap << 1) : 64u;
        if (nc > SIZE_MAX / sizeof(mds_mm_citem_t))
            return HD_ERR_OOM;
        mds_mm_citem_t* ni = s->items ? (mds_mm_citem_t*)realloc(s->items, nc * sizeof(mds_mm_citem_t))
                                      : (mds_mm_citem_t*)malloc(nc * sizeof(mds_mm_citem_t));
        if (!ni)
            return HD_ERR_OOM;
        s->items = ni;
        s->cap = nc;
    }
    if (klen > 0u) {
        if (s->kused > SIZE_MAX - klen)
            return HD_ERR_OOM;
        if (s->kused + klen > s->kcap) {
            size_t nc = s->kcap ? s->kcap : 256u;
            while (nc < s->kused + klen) {
                if (nc > (SIZE_MAX >> 1))
                    return HD_ERR_OOM;
                nc <<= 1;
            }
            uint8_t* nb = s->kbuf ? (uint8_t*)realloc(s->kbuf, nc) : (uint8_t*)malloc(nc);
            if (!nb)
                return HD_ERR_OOM;
            s->kbuf = nb;
            s->kcap = nc;
        }
        memcpy(s->kbuf + s->kused, kdata, klen);
    }
    mds_mm_citem_t* it = &s->items[s->n++];
    it->koff = s->kused;
    it->klen = (uint32_t)klen;
    it->cnt = 0u;
    it->new_head = HD_INVALID_ID;
    it->new_tail = HD_INVALID_ID;
    it->old_hdr = val;
    s->kused += klen;
    return 0;
}

int mds_mmap_compact(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;

    mds_mmap_extra_t* ex = mds_mmap_ex(st);
    uint32_t epp = ex->node_epp;
    if (epp == 0u)
        return HD_ERR_CORRUPT;

    uint32_t old_lp = ex->list_parts;
    uint32_t old_dir_pid = ex->list_dir_pid;
    uint32_t* old_pids = old_lp ? (uint32_t*)malloc((size_t)old_lp * sizeof(uint32_t)) : NULL;
    if (old_lp && !old_pids)
        return HD_ERR_OOM;
    for (uint32_t pi = 0u; pi < old_lp; pi++) {
        int rc = mds_mm_get_part_pid(st, ex, pi, &old_pids[pi]);
        if (rc != HD_OK) {
            free(old_pids);
            return rc;
        }
    }

    // Snapshot all keys and packed headers from ehash
    mds_mm_csnap_t snap;
    memset(&snap, 0, sizeof(snap));
    int rc = mds_ehash_foreach_raw(st, mds_mm_compact_visit, &snap);
    if (rc != HD_OK) {
        free(snap.items);
        free(snap.kbuf);
        free(old_pids);
        return rc;
    }

    // Read every live chain contiguously into memory
    hd_dval_t* all_vals = NULL;
    size_t total_live = 0u, val_cap = 0u;
    for (size_t i = 0u; i < snap.n; i++) {
        hd_dval_t* chain = NULL;
        size_t cn = 0u;
        rc = mds_mmap_read_chain(st, snap.items[i].old_hdr, &chain, &cn);
        if (rc != HD_OK) {
            free(all_vals);
            free(snap.items);
            free(snap.kbuf);
            free(old_pids);
            return rc;
        }
        if (cn >= UINT32_MAX || total_live >= (size_t)UINT32_MAX - cn) {
            free(chain);
            free(all_vals);
            free(snap.items);
            free(snap.kbuf);
            free(old_pids);
            return HD_ERR_FULL;
        }
        if (total_live + cn > val_cap) {
            size_t nc = val_cap ? val_cap : 64u;
            while (nc < total_live + cn) {
                if (nc > (SIZE_MAX >> 1) / sizeof(hd_dval_t)) {
                    free(chain);
                    free(all_vals);
                    free(snap.items);
                    free(snap.kbuf);
                    free(old_pids);
                    return HD_ERR_OOM;
                }
                nc <<= 1;
            }
            hd_dval_t* nv = all_vals ? (hd_dval_t*)realloc(all_vals, nc * sizeof(hd_dval_t))
                                  : (hd_dval_t*)malloc(nc * sizeof(hd_dval_t));
            if (!nv) {
                free(chain);
                free(all_vals);
                free(snap.items);
                free(snap.kbuf);
                free(old_pids);
                return HD_ERR_OOM;
            }
            all_vals = nv;
            val_cap = nc;
        }
        if (cn > 0u) {
            snap.items[i].cnt = (uint32_t)cn;
            snap.items[i].new_head = (uint32_t)total_live;
            snap.items[i].new_tail = (uint32_t)(total_live + cn - 1u);
            memcpy(all_vals + total_live, chain, cn * sizeof(hd_dval_t));
            total_live += cn;
        }
        free(chain);
    }

    // Clone any external value refs atomically into a fresh blob partition before mutating
    hd_dval_t* fresh_vals = total_live ? (hd_dval_t*)malloc(total_live * sizeof(hd_dval_t)) : NULL;
    if (total_live && !fresh_vals) {
        free(all_vals);
        free(snap.items);
        free(snap.kbuf);
        free(old_pids);
        return HD_ERR_OOM;
    }
    uint32_t new_blob_part = HD_INVALID_ID;
    size_t cloned_n = 0u;
    for (size_t i = 0u; i < total_live; i++) {
        if (hd_dval_is_ref(all_vals[i])) {
            rc = hd_dval_clone(st, &new_blob_part, all_vals[i], &fresh_vals[i]);
            if (rc != HD_OK)
                break;
        } else {
            fresh_vals[i] = all_vals[i];
        }
        cloned_n++;
    }

    // Allocate minimal fresh node partitions + optional indirect directory partition
    uint32_t new_lp = total_live ? (uint32_t)((total_live + epp - 1u) / epp) : 0u;
    uint32_t* new_pids = (rc == HD_OK && new_lp) ? (uint32_t*)malloc((size_t)new_lp * sizeof(uint32_t)) : NULL;
    if (rc == HD_OK && new_lp && !new_pids)
        rc = HD_ERR_OOM;
    uint32_t alloc_lp = 0u;
    uint32_t new_dir_pid = HD_INVALID_ID;
    if (rc == HD_OK && new_lp > 32u) {
        if (new_lp > 32u + mds_mm_max_ext(st))
            rc = HD_ERR_FULL;
        else
            rc = hd_part_alloc(st, HD_PART_ACTIVE, &new_dir_pid);
    }
    if (rc == HD_OK) {
        for (uint32_t pi = 0u; pi < new_lp; pi++) {
            uint32_t pid = HD_INVALID_ID;
            rc = hd_part_alloc(st, HD_PART_ACTIVE, &pid);
            if (rc != HD_OK)
                break;
            new_pids[alloc_lp++] = pid;
            void* pbase = NULL;
            rc = hd_part_acquire_rw(st, pid, &pbase);
            if (rc != HD_OK)
                break;
            uint32_t base_id = pi * epp;
            uint32_t take = (uint32_t)total_live - base_id;
            if (take > epp)
                take = epp;
            uint32_t used_b = MDS_MM_HDR_OFF + take * (uint32_t)sizeof(mds_mm_node_t);
            mds_mm_init_dpart_hdr(st, pid, pbase, used_b);
            mds_mm_node_t* dst = mds_mm_nodes_ptr(pbase);
            for (uint32_t j = 0u; j < take; j++) {
                uint32_t nid = base_id + j;
                dst[j].val = fresh_vals[nid];
                dst[j].next = nid + 1u;
                dst[j].state = 1u;
                dst[j].pad = 0u;
            }
            hd_part_release_rw(st, pid, 1);
        }
    }

    // Terminate each chain's tail node cleanly in the fresh node partitions
    if (rc == HD_OK && new_pids) {
        uint32_t cur_pi = HD_INVALID_ID;
        void* cur_base = NULL;
        for (size_t i = 0u; i < snap.n; i++) {
            if (snap.items[i].cnt == 0u)
                continue;
            uint32_t tid = snap.items[i].new_tail;
            uint32_t pi = tid / epp;
            uint32_t local = tid % epp;
            if (pi != cur_pi) {
                if (cur_pi != HD_INVALID_ID)
                    hd_part_release_rw(st, new_pids[cur_pi], 1);
                rc = hd_part_acquire_rw(st, new_pids[pi], &cur_base);
                if (rc != HD_OK || !cur_base) {
                    cur_pi = HD_INVALID_ID;
                    if (rc == HD_OK)
                        rc = HD_ERR_CORRUPT;
                    break;
                }
                cur_pi = pi;
            }
            if (cur_base)
                mds_mm_nodes_ptr(cur_base)[local].next = HD_INVALID_ID;
        }
        if (cur_pi != HD_INVALID_ID)
            hd_part_release_rw(st, new_pids[cur_pi], 1);
    }

    if (rc == HD_OK && new_lp > 32u) {
        void* dbase = NULL;
        rc = hd_part_acquire_rw(st, new_dir_pid, &dbase);
        if (rc == HD_OK) {
            uint32_t ext_n = new_lp - 32u;
            mds_mm_init_dpart_hdr(st, new_dir_pid, dbase, MDS_MM_HDR_OFF + ext_n * (uint32_t)sizeof(uint32_t));
            memcpy(mds_mm_dir_ptr(dbase), new_pids + 32u, (size_t)ext_n * sizeof(uint32_t));
            hd_part_release_rw(st, new_dir_pid, 1);
        }
    }

    if (rc != HD_OK) {
        for (size_t i = 0u; i < cloned_n; i++) {
            if (hd_dval_is_ref(all_vals[i]) && hd_dval_is_ref(fresh_vals[i]))
                hd_dval_release(st, fresh_vals[i]);
        }
        for (uint32_t i = 0u; i < alloc_lp; i++)
            (void)hd_part_free(st, new_pids[i]);
        if (new_dir_pid != HD_INVALID_ID)
            (void)hd_part_free(st, new_dir_pid);
        hd_store_val_sweep(st, 0);
        free(new_pids);
        free(fresh_vals);
        free(all_vals);
        free(snap.items);
        free(snap.kbuf);
        free(old_pids);
        return rc;
    }

    // Update packed headers in ehash for all existing keys (in-place value update, never splits!)
    for (size_t i = 0u; i < snap.n; i++) {
        int rep = 0;
        rc = mds_ehash_set_raw(st, (uint8_t)HD_VAL_STR_REF,
            snap.kbuf + snap.items[i].koff, snap.items[i].klen,
            mds_mm_pack_hdr(snap.items[i].cnt, snap.items[i].new_head, snap.items[i].new_tail), &rep);
        if (rc != HD_OK)
            break;
    }
    if (rc != HD_OK) {
        // Restore old headers on failure so store stays consistent
        for (size_t i = 0u; i < snap.n; i++) {
            int rep = 0;
            (void)mds_ehash_set_raw(st, (uint8_t)HD_VAL_STR_REF,
                snap.kbuf + snap.items[i].koff, snap.items[i].klen, snap.items[i].old_hdr, &rep);
        }
        for (size_t i = 0u; i < cloned_n; i++) {
            if (hd_dval_is_ref(all_vals[i]) && hd_dval_is_ref(fresh_vals[i]))
                hd_dval_release(st, fresh_vals[i]);
        }
        for (uint32_t i = 0u; i < alloc_lp; i++)
            (void)hd_part_free(st, new_pids[i]);
        if (new_dir_pid != HD_INVALID_ID)
            (void)hd_part_free(st, new_dir_pid);
        hd_store_val_sweep(st, 0);
        free(new_pids);
        free(fresh_vals);
        free(all_vals);
        free(snap.items);
        free(snap.kbuf);
        free(old_pids);
        return rc;
    }

    // Commit new node slabs & release old external refs + old node slabs
    ex = mds_mmap_ex(st);
    ex->list_parts = new_lp;
    ex->list_dir_pid = new_dir_pid;
    ex->node_used = (uint32_t)total_live;
    ex->total_vals = (uint64_t)total_live;
    ex->free_head = HD_INVALID_ID;
    memset(ex->list_pids, 0, sizeof(ex->list_pids));
    uint32_t dir_copy = new_lp < 32u ? new_lp : 32u;
    if (dir_copy > 0u)
        memcpy(ex->list_pids, new_pids, (size_t)dir_copy * sizeof(uint32_t));
    for (size_t i = 0u; i < total_live; i++) {
        if (hd_dval_is_ref(all_vals[i]))
            mds_ehash_release_ext_val(st, all_vals[i]);
    }
    if (new_blob_part != HD_INVALID_ID) {
        *mds_ehash_blob_part_ptr(st) = new_blob_part;
    } else {
        uint32_t* abp = mds_ehash_blob_part_ptr(st);
        if (*abp != HD_INVALID_ID) {
            const hd_part_entry_t* bpe = hd_store_part_entry_const(st, *abp);
            if (!bpe || (bpe->flags & HD_PART_FREE) != 0u)
                *abp = HD_INVALID_ID;
        }
    }
    for (uint32_t i = 0u; i < old_lp; i++)
        (void)hd_part_free(st, old_pids[i]);
    if (old_lp > 32u && old_dir_pid != HD_INVALID_ID)
        (void)hd_part_free(st, old_dir_pid);
    hd_store_val_sweep(st, 0);

    free(new_pids);
    free(fresh_vals);
    free(all_vals);
    free(snap.items);
    free(snap.kbuf);
    free(old_pids);
    return mds_ehash_compact(st);
}

// =========================================================================
// BiMap (forward keys as STR_REF, inverse keys as BYTES_REF in 1 ehash)
// =========================================================================

int mds_bmap_init(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    int rc = mds_ehash_init(st);
    if (rc != HD_OK)
        return rc;
    mds_bmap_extra_t* ex = mds_bmap_ex(st);
    if (ex->sub_magic != MDS_BMAP_MAGIC) {
        if (hd_store_is_readonly(st))
            return HD_ERR_CORRUPT;
        memset(ex, 0, sizeof(*ex));
        ex->sub_magic = MDS_BMAP_MAGIC;
        hd_store_mark_meta_dirty(st);
    }
    return HD_OK;
}

int mds_bmap_validate_open(hd_store_t* st)
{
    if (!st)
        return HD_ERR_CORRUPT;
    int rc = mds_ehash_verify(st);
    if (rc != HD_OK)
        return rc;
    const mds_bmap_extra_t* ex = mds_bmap_ex_const(st);
    if (ex->sub_magic != MDS_BMAP_MAGIC)
        return HD_ERR_CORRUPT;
    if (ex->pair_count > (UINT64_MAX >> 1) || ex->pair_count * 2u != mds_ehash_size(st))
        return HD_ERR_CORRUPT;
    return HD_OK;
}

uint64_t mds_bmap_size(const hd_store_t* st)
{
    return st ? mds_bmap_ex_const(st)->pair_count : 0u;
}

int mds_bmap_set(hd_store_t* st, const char* key, size_t klen, const char* val, size_t vlen, int force)
{
    if (!st || (!key && klen > 0u) || (!val && vlen > 0u))
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;

    // Check if value is already bound to a different key (1-touch stack buffer for <=128B)
    char owner_stk[MDS_EH_LOCAL_MAX];
    const char* os = NULL;
    size_t olen = 0u;
    char* os_owned = NULL;
    int val_bound = 0;
    int rc = mds_hashds_read_raw_str(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)val, vlen,
        owner_stk, &os, &olen, &os_owned, &val_bound);
    if (rc != HD_OK)
        return rc;
    int deleted_owner = 0;
    if (val_bound) {
        int same = (olen == klen && (klen == 0u || memcmp(os, key, klen) == 0));
        if (same) {
            free(os_owned);
            return HD_OK;
        }
        if (!force) {
            free(os_owned);
            return HD_ERR_TYPE;
        }
        int ex_flag = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)os, olen, &ex_flag);
        if (rc != HD_OK) {
            free(os_owned);
            return rc;
        }
        if (ex_flag) {
            deleted_owner = 1;
            if (mds_bmap_ex(st)->pair_count > 0u)
                mds_bmap_ex(st)->pair_count--;
        }
    }

    // If key already had an old value, remove its inverse entry
    char oldv_stk[MDS_EH_LOCAL_MAX];
    const char* ovs = NULL;
    size_t ovlen = 0u;
    char* ovs_owned = NULL;
    int key_bound = 0;
    rc = mds_hashds_read_raw_str(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen,
        oldv_stk, &ovs, &ovlen, &ovs_owned, &key_bound);
    if (rc != HD_OK) {
        if (deleted_owner) {
            int rep0 = 0;
            if (mds_ehash_set_raw_strval(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)os, olen, val, vlen, &rep0) == HD_OK)
                mds_bmap_ex(st)->pair_count++;
        }
        free(os_owned);
        return rc;
    }
    int deleted_old_inv = 0;
    if (key_bound) {
        int ex_flag = 0;
        rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)ovs, ovlen, &ex_flag);
        if (rc != HD_OK) {
            if (deleted_owner) {
                int rep0 = 0;
                if (mds_ehash_set_raw_strval(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)os, olen, val, vlen, &rep0) == HD_OK)
                    mds_bmap_ex(st)->pair_count++;
            }
            free(os_owned);
            free(ovs_owned);
            return rc;
        }
        if (ex_flag) {
            deleted_old_inv = 1;
            if (mds_bmap_ex(st)->pair_count > 0u)
                mds_bmap_ex(st)->pair_count--;
        }
    }

    // Store both forward and inverse strings inline in bucket arena when <=128B (0 global blobs!)
    int rep = 0;
    rc = mds_ehash_set_raw_strval(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, val, vlen, &rep);
    if (rc == HD_OK)
        rc = mds_ehash_set_raw_strval(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)val, vlen, key, klen, &rep);
    if (rc != HD_OK) {
        int drop = 0;
        if (!key_bound)
            (void)mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &drop);
        else {
            (void)mds_ehash_set_raw_strval(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, ovs, ovlen, &drop);
            if (deleted_old_inv
                && mds_ehash_set_raw_strval(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)ovs, ovlen, key, klen, &drop) == HD_OK)
                mds_bmap_ex(st)->pair_count++;
        }
        if (deleted_owner
            && mds_ehash_set_raw_strval(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)os, olen, val, vlen, &drop) == HD_OK)
            mds_bmap_ex(st)->pair_count++;
        free(os_owned);
        free(ovs_owned);
        return rc;
    }
    free(os_owned);
    free(ovs_owned);
    mds_bmap_ex(st)->pair_count++;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_bmap_get(hd_store_t* st, const char* key, size_t klen, hd_dval_t* out_val, int* out_found)
{
    return mds_ehash_get_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, out_val, out_found);
}

int mds_bmap_get_str(hd_store_t* st, const char* key, size_t klen, char stack_buf[MDS_EH_LOCAL_MAX],
    const char** out_ptr, size_t* out_len, char** out_owned, int* out_found)
{
    if (!st || (!key && klen > 0u) || !out_ptr || !out_len || !out_owned || !out_found)
        return HD_ERR_INVALID;
    return mds_hashds_read_raw_str(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen,
        stack_buf, out_ptr, out_len, out_owned, out_found);
}

int mds_bmap_key_of(hd_store_t* st, const char* val, size_t vlen, hd_dval_t* out_key, int* out_found)
{
    return mds_ehash_get_raw(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)val, vlen, out_key, out_found);
}

int mds_bmap_key_of_str(hd_store_t* st, const char* val, size_t vlen, char stack_buf[MDS_EH_LOCAL_MAX],
    const char** out_ptr, size_t* out_len, char** out_owned, int* out_found)
{
    if (!st || (!val && vlen > 0u) || !out_ptr || !out_len || !out_owned || !out_found)
        return HD_ERR_INVALID;
    return mds_hashds_read_raw_str(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)val, vlen,
        stack_buf, out_ptr, out_len, out_owned, out_found);
}

int mds_bmap_del(hd_store_t* st, const char* key, size_t klen, int* out_existed)
{
    if (!st || (!key && klen > 0u) || !out_existed)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    *out_existed = 0;
    char ov_stk[MDS_EH_LOCAL_MAX];
    const char* ovs = NULL;
    size_t ovlen = 0u;
    char* ovs_owned = NULL;
    int found = 0;
    int rc = mds_hashds_read_raw_str(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen,
        ov_stk, &ovs, &ovlen, &ovs_owned, &found);
    if (rc != HD_OK || !found)
        return rc;
    int ex1 = 0, ex2 = 0;
    rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)key, klen, &ex1);
    if (rc == HD_OK)
        rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)ovs, ovlen, &ex2);
    free(ovs_owned);
    if (rc != HD_OK)
        return rc;
    if (ex1) {
        if (mds_bmap_ex(st)->pair_count > 0u)
            mds_bmap_ex(st)->pair_count--;
        hd_store_mark_meta_dirty(st);
        *out_existed = 1;
    }
    return HD_OK;
}

int mds_bmap_del_val(hd_store_t* st, const char* val, size_t vlen, int* out_existed)
{
    if (!st || (!val && vlen > 0u) || !out_existed)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    *out_existed = 0;
    char ok_stk[MDS_EH_LOCAL_MAX];
    const char* oks = NULL;
    size_t oklen = 0u;
    char* oks_owned = NULL;
    int found = 0;
    int rc = mds_hashds_read_raw_str(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)val, vlen,
        ok_stk, &oks, &oklen, &oks_owned, &found);
    if (rc != HD_OK || !found)
        return rc;
    int ex1 = 0, ex2 = 0;
    rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_BYTES_REF, (const uint8_t*)val, vlen, &ex1);
    if (rc == HD_OK)
        rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_STR_REF, (const uint8_t*)oks, oklen, &ex2);
    free(oks_owned);
    if (rc != HD_OK)
        return rc;
    if (ex1) {
        if (mds_bmap_ex(st)->pair_count > 0u)
            mds_bmap_ex(st)->pair_count--;
        hd_store_mark_meta_dirty(st);
        *out_existed = 1;
    }
    return HD_OK;
}

int mds_bmap_clear(hd_store_t* st)
{
    int rc = mds_ehash_clear(st);
    if (rc != HD_OK)
        return rc;
    mds_bmap_extra_t* ex = mds_bmap_ex(st);
    memset(ex, 0, sizeof(*ex));
    ex->sub_magic = MDS_BMAP_MAGIC;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_bmap_compact(hd_store_t* st)
{
    return mds_ehash_compact(st);
}

// =========================================================================
// Table (2D sparse row, col -> hd_dval_t; key packed as [u32 rlen][row][col])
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
        return HD_ERR_CORRUPT;
    uint32_t rl32 = 0u;
    memcpy(&rl32, raw, 4u);
    if (4u + (size_t)rl32 > raw_len)
        return HD_ERR_CORRUPT;
    *out_row = (const char*)(raw + 4u);
    *out_rlen = (size_t)rl32;
    *out_col = (const char*)(raw + 4u + rl32);
    *out_clen = raw_len - 4u - (size_t)rl32;
    return HD_OK;
}

int mds_tbl_init(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    int rc = mds_ehash_init(st);
    if (rc != HD_OK)
        return rc;
    mds_tbl_extra_t* ex = mds_tbl_ex(st);
    if (ex->sub_magic != MDS_TBL_MAGIC) {
        if (hd_store_is_readonly(st))
            return HD_ERR_CORRUPT;
        memset(ex, 0, sizeof(*ex));
        ex->sub_magic = MDS_TBL_MAGIC;
        hd_store_mark_meta_dirty(st);
    }
    return HD_OK;
}

int mds_tbl_validate_open(hd_store_t* st)
{
    if (!st)
        return HD_ERR_CORRUPT;
    int rc = mds_ehash_verify(st);
    if (rc != HD_OK)
        return rc;
    const mds_tbl_extra_t* ex = mds_tbl_ex_const(st);
    if (ex->sub_magic != MDS_TBL_MAGIC || ex->cell_count != mds_ehash_size(st))
        return HD_ERR_CORRUPT;
    return HD_OK;
}

uint64_t mds_tbl_size(const hd_store_t* st)
{
    return mds_ehash_size(st);
}

int mds_tbl_put(hd_store_t* st, const char* row, size_t rlen, const char* col, size_t clen, hd_dval_t val)
{
    if (!st || (!row && rlen > 0u) || (!col && clen > 0u))
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    uint8_t sbuf[256];
    size_t klen = 0u;
    uint8_t* kb = mds_tbl_encode_key(row, rlen, col, clen, sbuf, &klen);
    if (!kb)
        return HD_ERR_OOM;
    int rep = 0;
    int rc = mds_ehash_set_raw(st, (uint8_t)HD_VAL_BYTES_REF, kb, klen, val, &rep);
    if (kb != sbuf)
        free(kb);
    if (rc == HD_OK) {
        mds_tbl_ex(st)->cell_count = mds_ehash_size(st);
        hd_store_mark_meta_dirty(st);
    }
    return rc;
}

int mds_tbl_put_str(hd_store_t* st, const char* row, size_t rlen, const char* col, size_t clen,
    const char* vstr, size_t vlen)
{
    if (!st || (!row && rlen > 0u) || (!col && clen > 0u) || (!vstr && vlen > 0u))
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    uint8_t sbuf[256];
    size_t klen = 0u;
    uint8_t* kb = mds_tbl_encode_key(row, rlen, col, clen, sbuf, &klen);
    if (!kb)
        return HD_ERR_OOM;
    int rep = 0;
    int rc = mds_ehash_set_raw_strval(st, (uint8_t)HD_VAL_BYTES_REF, kb, klen, vstr, vlen, &rep);
    if (kb != sbuf)
        free(kb);
    if (rc == HD_OK) {
        mds_tbl_ex(st)->cell_count = mds_ehash_size(st);
        hd_store_mark_meta_dirty(st);
    }
    return rc;
}

int mds_tbl_get(hd_store_t* st, const char* row, size_t rlen, const char* col, size_t clen,
    hd_dval_t* out_val, int* out_found)
{
    if (!st || (!row && rlen > 0u) || (!col && clen > 0u) || !out_found)
        return HD_ERR_INVALID;
    uint8_t sbuf[256];
    size_t klen = 0u;
    uint8_t* kb = mds_tbl_encode_key(row, rlen, col, clen, sbuf, &klen);
    if (!kb)
        return HD_ERR_OOM;
    int rc = mds_ehash_get_raw(st, (uint8_t)HD_VAL_BYTES_REF, kb, klen, out_val, out_found);
    if (kb != sbuf)
        free(kb);
    return rc;
}

int mds_tbl_get_val(hd_store_t* st, const char* row, size_t rlen, const char* col, size_t clen,
    hd_dval_t* out_val, uint8_t* local_buf, size_t local_cap, size_t* out_local_len, uint8_t* out_local_tag, int* out_found)
{
    if (!st || (!row && rlen > 0u) || (!col && clen > 0u) || !out_found)
        return HD_ERR_INVALID;
    uint8_t sbuf[256];
    size_t klen = 0u;
    uint8_t* kb = mds_tbl_encode_key(row, rlen, col, clen, sbuf, &klen);
    if (!kb)
        return HD_ERR_OOM;
    int rc = mds_ehash_get_raw_val(st, (uint8_t)HD_VAL_BYTES_REF, kb, klen,
        out_val, local_buf, local_cap, out_local_len, out_local_tag, out_found);
    if (kb != sbuf)
        free(kb);
    return rc;
}

int mds_tbl_del(hd_store_t* st, const char* row, size_t rlen, const char* col, size_t clen, int* out_existed)
{
    if (!st || (!row && rlen > 0u) || (!col && clen > 0u) || !out_existed)
        return HD_ERR_INVALID;
    if (hd_store_is_readonly(st))
        return HD_ERR_RDONLY;
    uint8_t sbuf[256];
    size_t klen = 0u;
    uint8_t* kb = mds_tbl_encode_key(row, rlen, col, clen, sbuf, &klen);
    if (!kb)
        return HD_ERR_OOM;
    int rc = mds_ehash_del_raw(st, (uint8_t)HD_VAL_BYTES_REF, kb, klen, out_existed);
    if (kb != sbuf)
        free(kb);
    if (rc == HD_OK) {
        mds_tbl_ex(st)->cell_count = mds_ehash_size(st);
        hd_store_mark_meta_dirty(st);
    }
    return rc;
}

int mds_tbl_clear(hd_store_t* st)
{
    int rc = mds_ehash_clear(st);
    if (rc != HD_OK)
        return rc;
    mds_tbl_extra_t* ex = mds_tbl_ex(st);
    memset(ex, 0, sizeof(*ex));
    ex->sub_magic = MDS_TBL_MAGIC;
    hd_store_mark_meta_dirty(st);
    return HD_OK;
}

int mds_tbl_compact(hd_store_t* st)
{
    return mds_ehash_compact(st);
}
