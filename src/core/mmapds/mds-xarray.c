#include "mds-xarray.h"

#include <stdlib.h>

int mds_xa_init(bpt_store_t* st)
{
    return mds_bpt_init(st, MDS_BPT_XARRAY);
}

uint64_t mds_xa_size(const bpt_store_t* st)
{
    return mds_bpt_size(st);
}

uint32_t* mds_xa_blob_part_ptr(bpt_store_t* st)
{
    return mds_bpt_blob_part_ptr(st);
}

int mds_xa_set(bpt_store_t* st, uint64_t idx, bpt_dval_t val)
{
    if (!st)
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    // Preserve existing 3-bit marks on overwrite in a single lookup via MDS_BPT_KEEP_MARKS
    int rep = 0;
    return mds_bpt_set(st, idx, val, MDS_BPT_KEEP_MARKS, &rep);
}

int mds_xa_get(bpt_store_t* st, uint64_t idx, bpt_dval_t* out_val, int* out_found)
{
    return mds_bpt_get(st, idx, out_val, NULL, out_found);
}

int mds_xa_delete(bpt_store_t* st, uint64_t idx, int* out_existed)
{
    return mds_bpt_del(st, idx, out_existed);
}

int mds_xa_mark(bpt_store_t* st, uint64_t idx, uint32_t mark, int on, int* out_ok)
{
    return mds_bpt_xarray_set_mark(st, idx, mark, on, out_ok);
}

int mds_xa_is_marked(bpt_store_t* st, uint64_t idx, uint32_t mark, int* out_marked)
{
    return mds_bpt_xarray_is_marked(st, idx, mark, out_marked);
}

int mds_xa_erase_range(bpt_store_t* st, uint64_t from, uint64_t max, uint64_t* out_removed)
{
    if (!st || !out_removed)
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    *out_removed = 0u;
    if (from > max)
        return BPT_OK;

    uint64_t keys[256];
    uint64_t total = 0u;
    for (;;) {
        size_t n = 0u;
        int more = 0;
        uint64_t next = 0u;
        int rc = mds_bpt_scan(st, from, max, 0, 0u, 256u, keys, NULL, &n, &more, &next);
        if (rc != BPT_OK)
            return rc;
        if (n == 0u)
            break;
        for (size_t i = 0u; i < n; i++) {
            int ex = 0;
            rc = mds_bpt_del(st, keys[i], &ex);
            if (rc != BPT_OK)
                return rc;
            if (!ex)
                return BPT_ERR_CORRUPT;
            total++;
        }
        if (!more)
            break;
    }
    *out_removed = total;
    return BPT_OK;
}

int mds_xa_next(bpt_store_t* st, uint64_t from, uint64_t max, uint64_t* out_idx, bpt_dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return BPT_ERR_INVALID;
    *out_found = 0;
    if (from > max)
        return BPT_OK;
    uint64_t k = 0u;
    bpt_dval_t v = bpt_dval_undef();
    size_t n = 0u;
    int more = 0;
    int rc = mds_bpt_scan(st, from, max, 0, 0u, 1u, &k, &v, &n, &more, NULL);
    if (rc != BPT_OK || n == 0u)
        return rc;
    if (out_idx)
        *out_idx = k;
    if (out_val)
        *out_val = v;
    *out_found = 1;
    return BPT_OK;
}

int mds_xa_next_marked(bpt_store_t* st, uint32_t mark, uint64_t from, uint64_t max,
    uint64_t* out_idx, bpt_dval_t* out_val, int* out_found)
{
    return mds_bpt_xarray_next_marked(st, mark, from, max, out_idx, out_val, out_found);
}

int mds_xa_find_marked(bpt_store_t* st, uint32_t mark, uint64_t from, uint64_t max, size_t limit,
    uint64_t** out_idx, size_t* out_n)
{
    return mds_bpt_xarray_find_marked(st, mark, from, max, limit, out_idx, out_n);
}

int mds_xa_clear(bpt_store_t* st)
{
    return mds_bpt_clear(st);
}
