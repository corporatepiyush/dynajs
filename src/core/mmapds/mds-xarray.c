#include "mds-xarray.h"

#include <stdlib.h>

int mds_xa_init(mds_store_t* st)
{
    return mds_bpt_init(st, MDS_BPT_KV);
}

uint64_t mds_xa_size(const mds_store_t* st)
{
    return mds_bpt_size(st);
}

uint32_t* mds_xa_blob_part_ptr(mds_store_t* st)
{
    return mds_bpt_blob_part_ptr(st);
}

int mds_xa_set(mds_store_t* st, uint64_t idx, dval_t val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    // Preserve existing 3-bit marks when overwriting an occupied slot
    uint64_t marks = 0u;
    int found = 0;
    int rc = mds_bpt_get(st, idx, NULL, &marks, &found);
    if (rc != MDS_OK)
        return rc;
    int rep = 0;
    return mds_bpt_set(st, idx, val, found ? marks : 0u, &rep);
}

int mds_xa_get(mds_store_t* st, uint64_t idx, dval_t* out_val, int* out_found)
{
    return mds_bpt_get(st, idx, out_val, NULL, out_found);
}

int mds_xa_delete(mds_store_t* st, uint64_t idx, int* out_existed)
{
    return mds_bpt_del(st, idx, out_existed);
}

int mds_xa_mark(mds_store_t* st, uint64_t idx, uint32_t mark, int on, int* out_ok)
{
    if (!st || mark > 2u || !out_ok)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ok = 0;
    uint64_t marks = 0u;
    int found = 0;
    int rc = mds_bpt_get(st, idx, NULL, &marks, &found);
    if (rc != MDS_OK || !found)
        return rc;
    uint64_t bit = 1ull << mark;
    uint64_t nmarks = on ? (marks | bit) : (marks & ~bit);
    if (nmarks != marks) {
        int upd = 0;
        rc = mds_bpt_set_aux(st, idx, nmarks, &upd);
        if (rc != MDS_OK)
            return rc;
        *out_ok = upd;
        return MDS_OK;
    }
    *out_ok = 1;
    return MDS_OK;
}

int mds_xa_is_marked(mds_store_t* st, uint64_t idx, uint32_t mark, int* out_marked)
{
    if (!st || mark > 2u || !out_marked)
        return MDS_ERR_INVALID;
    *out_marked = 0;
    uint64_t marks = 0u;
    int found = 0;
    int rc = mds_bpt_get(st, idx, NULL, &marks, &found);
    if (rc != MDS_OK || !found)
        return rc;
    *out_marked = ((marks & (1ull << mark)) != 0u) ? 1 : 0;
    return MDS_OK;
}

int mds_xa_erase_range(mds_store_t* st, uint64_t from, uint64_t max, uint64_t* out_removed)
{
    if (!st || !out_removed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_removed = 0u;
    if (from > max)
        return MDS_OK;

    uint64_t keys[256];
    uint64_t total = 0u;
    for (;;) {
        size_t n = 0u;
        int more = 0;
        uint64_t next = 0u;
        int rc = mds_bpt_scan(st, from, max, 0, 0u, 256u, keys, NULL, &n, &more, &next);
        if (rc != MDS_OK)
            return rc;
        if (n == 0u)
            break;
        for (size_t i = 0; i < n; i++) {
            int ex = 0;
            rc = mds_bpt_del(st, keys[i], &ex);
            if (rc != MDS_OK)
                return rc;
            if (ex)
                total++;
        }
        if (!more)
            break;
    }
    *out_removed = total;
    return MDS_OK;
}

int mds_xa_next(mds_store_t* st, uint64_t from, uint64_t max, uint64_t* out_idx, dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    if (from > max)
        return MDS_OK;
    uint64_t k = 0u;
    dval_t v = dval_undef();
    size_t n = 0u;
    int more = 0;
    int rc = mds_bpt_scan(st, from, max, 0, 0u, 1u, &k, &v, &n, &more, NULL);
    if (rc != MDS_OK || n == 0u)
        return rc;
    if (out_idx)
        *out_idx = k;
    if (out_val)
        *out_val = v;
    *out_found = 1;
    return MDS_OK;
}

int mds_xa_next_marked(mds_store_t* st, uint32_t mark, uint64_t from, uint64_t max,
    uint64_t* out_idx, dval_t* out_val, int* out_found)
{
    if (!st || mark > 2u || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    if (from > max)
        return MDS_OK;

    uint64_t keys[128];
    dval_t vals[128];
    int has_after = 0;
    uint64_t after = 0u;
    for (;;) {
        size_t n = 0u;
        int more = 0;
        uint64_t next = 0u;
        int rc = mds_bpt_scan(st, from, max, has_after, after, 128u, keys, vals, &n, &more, &next);
        if (rc != MDS_OK)
            return rc;
        for (size_t i = 0; i < n; i++) {
            int mk = 0;
            rc = mds_xa_is_marked(st, keys[i], mark, &mk);
            if (rc != MDS_OK)
                return rc;
            if (mk) {
                if (out_idx)
                    *out_idx = keys[i];
                if (out_val)
                    *out_val = vals[i];
                *out_found = 1;
                return MDS_OK;
            }
        }
        if (!more || n == 0u)
            break;
        has_after = 1;
        after = next;
    }
    return MDS_OK;
}

int mds_xa_find_marked(mds_store_t* st, uint32_t mark, uint64_t from, uint64_t max, size_t limit,
    uint64_t** out_idx, size_t* out_n)
{
    if (!st || mark > 2u || !out_idx || !out_n)
        return MDS_ERR_INVALID;
    *out_idx = NULL;
    *out_n = 0u;
    if (from > max || limit == 0u)
        return MDS_OK;

    uint64_t* res = NULL;
    size_t cnt = 0u, cap = 0u;
    uint64_t keys[256];
    int has_after = 0;
    uint64_t after = 0u;

    for (;;) {
        size_t n = 0u;
        int more = 0;
        uint64_t next = 0u;
        int rc = mds_bpt_scan(st, from, max, has_after, after, 256u, keys, NULL, &n, &more, &next);
        if (rc != MDS_OK) {
            free(res);
            return rc;
        }
        for (size_t i = 0; i < n; i++) {
            int mk = 0;
            rc = mds_xa_is_marked(st, keys[i], mark, &mk);
            if (rc != MDS_OK) {
                free(res);
                return rc;
            }
            if (mk) {
                if (cnt == cap) {
                    size_t nc = cap ? (cap << 1) : 32u;
                    if (nc > limit)
                        nc = limit;
                    uint64_t* nr = (uint64_t*)realloc(res, nc * sizeof(uint64_t));
                    if (!nr) {
                        free(res);
                        return MDS_ERR_OOM;
                    }
                    res = nr;
                    cap = nc;
                }
                res[cnt++] = keys[i];
                if (cnt >= limit) {
                    *out_idx = res;
                    *out_n = cnt;
                    return MDS_OK;
                }
            }
        }
        if (!more || n == 0u)
            break;
        has_after = 1;
        after = next;
    }
    *out_idx = res;
    *out_n = cnt;
    return MDS_OK;
}

int mds_xa_clear(mds_store_t* st)
{
    return mds_bpt_clear(st);
}
