#include "mds-rstar.h"

#include <math.h>
#include <stdlib.h>

static int mds_rs_meta_ok(const mds_store_t* st, const mds_rstar_smeta_t* sm)
{
    if (sm->magic != MDS_RSTAR_MAGIC || sm->dims < 1u || sm->dims > MDS_RSTAR_MAX_DIMS
        || sm->nodes_per_part == 0u)
        return 0;
    size_t rlen = 0u;
    (void)mds_store_routing_ptr_const(st, &rlen);
    return (uint64_t)sm->num_parts * 4ull <= rlen;
}

static inline int mds_rs_locate(const mds_rstar_smeta_t* sm, uint32_t nid, uint32_t* out_pslot, uint32_t* out_off)
{
    if (__builtin_expect(nid >= sm->node_count || sm->nodes_per_part == 0u, 0))
        return MDS_ERR_CORRUPT;
    uint32_t npp = sm->nodes_per_part;
    uint32_t pslot = mds_fastdiv32_q(nid, npp, mds_fastdiv32_inv(npp));
    if (__builtin_expect(pslot >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    *out_pslot = pslot;
    *out_off = nid - pslot * npp;
    return MDS_OK;
}

static int mds_rs_read_node(mds_store_t* st, uint32_t nid, mds_rs_node_t* out)
{
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)mds_store_smeta_const(st);
    uint32_t pslot = 0u, off = 0u;
    int rc = mds_rs_locate(sm, nid, &pslot, &off);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pslot];
    const void* pbase = NULL;
    rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_rs_node_t*)pbase)[off];
    mds_part_release_ro(st, pid);
    if (out->count > MDS_RSTAR_M + 1u)
        return MDS_ERR_CORRUPT;
    return MDS_OK;
}

static int mds_rs_write_node(mds_store_t* st, uint32_t nid, const mds_rs_node_t* in)
{
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)mds_store_smeta_const(st);
    uint32_t pslot = 0u, off = 0u;
    int rc = mds_rs_locate(sm, nid, &pslot, &off);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pslot];
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_rs_node_t*)pbase)[off] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_rs_alloc_node(mds_store_t* st, uint32_t* out_nid)
{
    mds_rstar_smeta_t* sm = (mds_rstar_smeta_t*)mds_store_smeta(st);
    if (sm->free_head != MDS_INVALID_ID) {
        uint32_t nid = sm->free_head;
        mds_rs_node_t nd;
        int rc = mds_rs_read_node(st, nid, &nd);
        if (rc != MDS_OK)
            return rc;
        sm->free_head = nd.next_free;
        memset(&nd, 0, sizeof(nd));
        nd.next_free = MDS_INVALID_ID;
        rc = mds_rs_write_node(st, nid, &nd);
        if (rc != MDS_OK)
            return rc;
        mds_store_mark_meta_dirty(st);
        *out_nid = nid;
        return MDS_OK;
    }

    uint32_t nid = sm->node_count;
    uint32_t pslot = nid / sm->nodes_per_part;
    if (pslot >= sm->num_parts) {
        uint32_t new_np = sm->num_parts + 1u;
        int rc = mds_store_routing_resize(st, (size_t)new_np * sizeof(uint32_t));
        if (rc != MDS_OK)
            return rc;
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[pslot] = pid;
        sm = (mds_rstar_smeta_t*)mds_store_smeta(st);
        sm->num_parts = new_np;
    }
    sm->node_count = nid + 1u;
    mds_rs_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.next_free = MDS_INVALID_ID;
    int rc = mds_rs_write_node(st, nid, &nd);
    if (rc != MDS_OK)
        return rc;
    mds_store_mark_meta_dirty(st);
    *out_nid = nid;
    return MDS_OK;
}

static void mds_rs_free_node(mds_store_t* st, uint32_t nid)
{
    mds_rstar_smeta_t* sm = (mds_rstar_smeta_t*)mds_store_smeta(st);
    mds_rs_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.next_free = sm->free_head;
    if (mds_rs_write_node(st, nid, &nd) == MDS_OK) {
        sm->free_head = nid;
        mds_store_mark_meta_dirty(st);
    }
}

static void mds_rs_box_of(uint32_t dims, const mds_rs_node_t* n, double* b)
{
    for (uint32_t d = 0; d < dims; d++) {
        b[d] = (double)INFINITY;
        b[dims + d] = -(double)INFINITY;
    }
    for (uint32_t i = 0; i < n->count; i++) {
        for (uint32_t d = 0; d < dims; d++) {
            if (n->e[i].b[d] < b[d])
                b[d] = n->e[i].b[d];
            if (n->e[i].b[dims + d] > b[dims + d])
                b[dims + d] = n->e[i].b[dims + d];
        }
    }
}

static double mds_rs_area(uint32_t dims, const double* b)
{
    double a = 1.0;
    for (uint32_t d = 0; d < dims; d++)
        a *= b[dims + d] - b[d];
    return a;
}

static double mds_rs_margin(uint32_t dims, const double* b)
{
    double m = 0.0;
    for (uint32_t d = 0; d < dims; d++)
        m += b[dims + d] - b[d];
    return m;
}

static double mds_rs_overlap(uint32_t dims, const double* a, const double* b)
{
    double o = 1.0;
    for (uint32_t d = 0; d < dims; d++) {
        double lo = a[d] > b[d] ? a[d] : b[d];
        double hi = a[dims + d] < b[dims + d] ? a[dims + d] : b[dims + d];
        if (hi <= lo)
            return 0.0;
        o *= hi - lo;
    }
    return o;
}

static void mds_rs_union(uint32_t dims, double* dst, const double* a, const double* b)
{
    for (uint32_t d = 0; d < dims; d++) {
        dst[d] = a[d] < b[d] ? a[d] : b[d];
        dst[dims + d] = a[dims + d] > b[dims + d] ? a[dims + d] : b[dims + d];
    }
}

static int mds_rs_intersects(uint32_t dims, const double* a, const double* b)
{
    for (uint32_t d = 0; d < dims; d++) {
        if (a[dims + d] < b[d] || b[dims + d] < a[d])
            return 0;
    }
    return 1;
}

static int mds_rs_contains(uint32_t dims, const double* outer, const double* inner)
{
    for (uint32_t d = 0; d < dims; d++) {
        if (inner[d] < outer[d] || inner[dims + d] > outer[dims + d])
            return 0;
    }
    return 1;
}

static inline double mds_rs_sub_safe(double a, double b)
{
    double d = a - b;
    return isnan(d) ? 0.0 : d;
}

static uint32_t mds_rs_choose(uint32_t dims, const mds_rs_node_t* n, const double* b)
{
    uint32_t best = 0u;
    double bu[2u * MDS_RSTAR_MAX_DIMS];
    if (n->level == 1u) {
        double best_ov = (double)INFINITY;
        double best_ae = (double)INFINITY;
        double best_a = (double)INFINITY;
        for (uint32_t i = 0; i < n->count; i++) {
            double ov = 0.0;
            double a = mds_rs_area(dims, n->e[i].b);
            mds_rs_union(dims, bu, n->e[i].b, b);
            double ae = mds_rs_contains(dims, n->e[i].b, b) ? 0.0 : mds_rs_sub_safe(mds_rs_area(dims, bu), a);
            if (!mds_rs_contains(dims, n->e[i].b, b)) {
                for (uint32_t j = 0; j < n->count && ov <= best_ov; j++) {
                    if (j == i)
                        continue;
                    double grown = mds_rs_overlap(dims, bu, n->e[j].b);
                    if (grown != 0.0)
                        ov += mds_rs_sub_safe(grown, mds_rs_overlap(dims, n->e[i].b, n->e[j].b));
                }
            }
            if (i == 0u || ov < best_ov || (ov == best_ov && (ae < best_ae || (ae == best_ae && a < best_a)))) {
                best_ov = ov;
                best_ae = ae;
                best_a = a;
                best = i;
            }
        }
    } else {
        double best_ae = (double)INFINITY;
        double best_a = (double)INFINITY;
        for (uint32_t i = 0; i < n->count; i++) {
            double a = mds_rs_area(dims, n->e[i].b);
            mds_rs_union(dims, bu, n->e[i].b, b);
            double ae = mds_rs_contains(dims, n->e[i].b, b) ? 0.0 : mds_rs_sub_safe(mds_rs_area(dims, bu), a);
            if (i == 0u || ae < best_ae || (ae == best_ae && a < best_a)) {
                best_ae = ae;
                best_a = a;
                best = i;
            }
        }
    }
    return best;
}

static void mds_rs_sort(uint32_t dims, mds_rs_entry_t* e, uint32_t n, uint32_t axis, int by_hi)
{
    uint32_t col = by_hi ? (dims + axis) : axis;
    for (uint32_t i = 1u; i < n; i++) {
        mds_rs_entry_t x = e[i];
        double k = x.b[col];
        uint32_t j = i;
        while (j > 0u && e[j - 1u].b[col] > k) {
            e[j] = e[j - 1u];
            j--;
        }
        e[j] = x;
    }
}

static void mds_rs_group_box(uint32_t dims, const mds_rs_entry_t* e, uint32_t from, uint32_t to, double* b)
{
    for (uint32_t d = 0; d < dims; d++) {
        b[d] = (double)INFINITY;
        b[dims + d] = -(double)INFINITY;
    }
    for (uint32_t i = from; i < to; i++) {
        for (uint32_t d = 0; d < dims; d++) {
            if (e[i].b[d] < b[d])
                b[d] = e[i].b[d];
            if (e[i].b[dims + d] > b[dims + d])
                b[dims + d] = e[i].b[dims + d];
        }
    }
}

static int mds_rs_split(mds_store_t* st, uint32_t dims, mds_rs_node_t* n, uint32_t* out_nid, mds_rs_node_t* out_nn)
{
    uint32_t total = n->count;
    uint32_t best_axis = 0u;
    uint32_t best_k = MDS_RSTAR_MIN;
    int best_hi = 0;
    double best_margin = (double)INFINITY;
    double best_ov = (double)INFINITY;
    double best_area = (double)INFINITY;
    double b1[2u * MDS_RSTAR_MAX_DIMS];
    double b2[2u * MDS_RSTAR_MAX_DIMS];

    for (uint32_t axis = 0; axis < dims; axis++) {
        double margin = 0.0;
        for (int hi = 0; hi < 2; hi++) {
            mds_rs_sort(dims, n->e, total, axis, hi);
            for (uint32_t k = MDS_RSTAR_MIN; k <= total - MDS_RSTAR_MIN; k++) {
                mds_rs_group_box(dims, n->e, 0u, k, b1);
                mds_rs_group_box(dims, n->e, k, total, b2);
                margin += mds_rs_margin(dims, b1) + mds_rs_margin(dims, b2);
            }
        }
        if (axis == 0u || margin < best_margin) {
            best_margin = margin;
            best_axis = axis;
        }
    }
    int has_best = 0;
    for (int hi = 0; hi < 2; hi++) {
        mds_rs_sort(dims, n->e, total, best_axis, hi);
        for (uint32_t k = MDS_RSTAR_MIN; k <= total - MDS_RSTAR_MIN; k++) {
            mds_rs_group_box(dims, n->e, 0u, k, b1);
            mds_rs_group_box(dims, n->e, k, total, b2);
            double ov = mds_rs_overlap(dims, b1, b2);
            double area = mds_rs_area(dims, b1) + mds_rs_area(dims, b2);
            if (!has_best || ov < best_ov || (ov == best_ov && area < best_area)) {
                has_best = 1;
                best_ov = ov;
                best_area = area;
                best_k = k;
                best_hi = hi;
            }
        }
    }
    mds_rs_sort(dims, n->e, total, best_axis, best_hi);
    int rc = mds_rs_alloc_node(st, out_nid);
    if (rc != MDS_OK)
        return rc;
    memset(out_nn, 0, sizeof(*out_nn));
    out_nn->level = n->level;
    out_nn->count = total - best_k;
    out_nn->next_free = MDS_INVALID_ID;
    memcpy(out_nn->e, n->e + best_k, (size_t)out_nn->count * sizeof(mds_rs_entry_t));
    n->count = best_k;
    return MDS_OK;
}

static int mds_rs_update_ancestors(mds_store_t* st, uint32_t dims, const uint32_t* path_ids,
    const uint32_t* idx, uint32_t depth, const mds_rs_node_t* child)
{
    mds_rs_node_t cur = *child;
    for (uint32_t i = depth; i-- > 0u;) {
        mds_rs_node_t p;
        int rc = mds_rs_read_node(st, path_ids[i], &p);
        if (rc != MDS_OK)
            return rc;
        mds_rs_box_of(dims, &cur, p.e[idx[i]].b);
        rc = mds_rs_write_node(st, path_ids[i], &p);
        if (rc != MDS_OK)
            return rc;
        cur = p;
    }
    return MDS_OK;
}

static int mds_rs_insert_at(mds_store_t* st, const mds_rs_entry_t* in, uint32_t level, uint8_t* reinserted);

static int mds_rs_overflow(mds_store_t* st, uint32_t dims, uint32_t* path_ids, uint32_t* idx,
    uint32_t depth, uint8_t* reinserted)
{
    for (;;) {
        mds_rs_node_t n;
        int rc = mds_rs_read_node(st, path_ids[depth], &n);
        if (rc != MDS_OK)
            return rc;
        if (n.count <= MDS_RSTAR_M)
            break;
        if (depth > 0u && !reinserted[n.level]) {
            double center[MDS_RSTAR_MAX_DIMS];
            double nb[2u * MDS_RSTAR_MAX_DIMS];
            double dist[MDS_RSTAR_M + 1u];
            mds_rs_entry_t out[MDS_RSTAR_REINSERT];
            uint32_t lv = n.level;
            reinserted[lv] = 1u;
            mds_rs_box_of(dims, &n, nb);
            for (uint32_t d = 0; d < dims; d++)
                center[d] = nb[d] + (nb[dims + d] - nb[d]) * 0.5;
            for (uint32_t i = 0; i < n.count; i++) {
                double s = 0.0;
                double mx = 0.0;
                double diffs[MDS_RSTAR_MAX_DIMS];
                for (uint32_t d = 0; d < dims; d++) {
                    double ec = n.e[i].b[d] + (n.e[i].b[dims + d] - n.e[i].b[d]) * 0.5;
                    double c = fabs(ec - center[d]);
                    diffs[d] = c;
                    if (c > mx)
                        mx = c;
                    s += c * c;
                }
                if (__builtin_expect(mx > 1e150 || (mx > 0.0 && mx < 1e-150), 0)) {
                    if (!isfinite(mx)) {
                        dist[i] = mx;
                    } else {
                        double inv = 1.0 / mx;
                        double sc = 0.0;
                        for (uint32_t d = 0; d < dims; d++) {
                            double t = diffs[d] * inv;
                            sc += t * t;
                        }
                        dist[i] = mx * sqrt(sc);
                    }
                } else {
                    dist[i] = sqrt(s);
                }
            }
            for (uint32_t j = 0; j < MDS_RSTAR_REINSERT; j++) {
                uint32_t far = 0u;
                for (uint32_t i = 1u; i < n.count; i++) {
                    if (dist[i] > dist[far])
                        far = i;
                }
                out[j] = n.e[far];
                n.e[far] = n.e[n.count - 1u];
                dist[far] = dist[n.count - 1u];
                n.count--;
            }
            rc = mds_rs_write_node(st, path_ids[depth], &n);
            if (rc != MDS_OK)
                return rc;
            rc = mds_rs_update_ancestors(st, dims, path_ids, idx, depth, &n);
            if (rc != MDS_OK)
                return rc;
            for (uint32_t j = MDS_RSTAR_REINSERT; j-- > 0u;) {
                rc = mds_rs_insert_at(st, &out[j], lv, reinserted);
                if (rc != MDS_OK)
                    return rc;
            }
            return MDS_OK;
        }
        uint32_t nn_id = MDS_INVALID_ID;
        mds_rs_node_t nn;
        rc = mds_rs_split(st, dims, &n, &nn_id, &nn);
        if (rc != MDS_OK)
            return rc;
        rc = mds_rs_write_node(st, path_ids[depth], &n);
        if (rc != MDS_OK)
            return rc;
        rc = mds_rs_write_node(st, nn_id, &nn);
        if (rc != MDS_OK)
            return rc;

        if (depth == 0u) {
            uint32_t rid = MDS_INVALID_ID;
            rc = mds_rs_alloc_node(st, &rid);
            if (rc != MDS_OK)
                return rc;
            mds_rs_node_t r;
            memset(&r, 0, sizeof(r));
            r.level = n.level + 1u;
            r.count = 2u;
            r.next_free = MDS_INVALID_ID;
            r.e[0].val = path_ids[0];
            mds_rs_box_of(dims, &n, r.e[0].b);
            r.e[1].val = nn_id;
            mds_rs_box_of(dims, &nn, r.e[1].b);
            rc = mds_rs_write_node(st, rid, &r);
            if (rc != MDS_OK)
                return rc;
            mds_rstar_smeta_t* sm = (mds_rstar_smeta_t*)mds_store_smeta(st);
            sm->root_id = rid;
            sm->height = r.level + 1u;
            mds_store_mark_meta_dirty(st);
            return MDS_OK;
        }
        mds_rs_node_t p;
        rc = mds_rs_read_node(st, path_ids[depth - 1u], &p);
        if (rc != MDS_OK)
            return rc;
        mds_rs_box_of(dims, &n, p.e[idx[depth - 1u]].b);
        p.e[p.count].val = nn_id;
        mds_rs_box_of(dims, &nn, p.e[p.count].b);
        p.count++;
        rc = mds_rs_write_node(st, path_ids[depth - 1u], &p);
        if (rc != MDS_OK)
            return rc;
        depth--;
        rc = mds_rs_update_ancestors(st, dims, path_ids, idx, depth, &p);
        if (rc != MDS_OK)
            return rc;
    }
    return MDS_OK;
}

static int mds_rs_insert_at(mds_store_t* st, const mds_rs_entry_t* in, uint32_t level, uint8_t* reinserted)
{
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)mds_store_smeta_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    uint32_t dims = sm->dims;
    uint32_t npp = sm->nodes_per_part;
    uint64_t npp_inv = mds_fastdiv32_inv(npp);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t path_ids[64];
    uint32_t idx[64];
    uint32_t depth = 0u;
    uint32_t nid = sm->root_id;
    path_ids[0] = nid;

    uint32_t leaf_cnt = 0u;
    for (;;) {
        if (nid >= sm->node_count)
            return MDS_ERR_CORRUPT;
        uint32_t pslot = mds_fastdiv32_q(nid, npp, npp_inv);
        if (pslot >= sm->num_parts)
            return MDS_ERR_CORRUPT;
        uint32_t pid = pids[pslot];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_rs_node_t* n = &((mds_rs_node_t*)pbase)[nid - pslot * npp];
        if (n->level >= 64u) {
            mds_part_release_rw(st, pid, 0);
            return MDS_ERR_CORRUPT;
        }
        if (n->level > level) {
            if (depth >= 63u || n->count == 0u || n->count > MDS_RSTAR_M) {
                mds_part_release_rw(st, pid, 0);
                return MDS_ERR_CORRUPT;
            }
            uint32_t c = mds_rs_choose(dims, n, in->b);
            idx[depth] = c;
            int grew = !mds_rs_contains(dims, n->e[c].b, in->b);
            if (grew)
                mds_rs_union(dims, n->e[c].b, n->e[c].b, in->b);
            uint32_t next_nid = (uint32_t)n->e[c].val;
            mds_part_release_rw(st, pid, grew);
            nid = next_nid;
            path_ids[++depth] = nid;
            continue;
        }
        if (n->count > MDS_RSTAR_M) {
            mds_part_release_rw(st, pid, 0);
            return MDS_ERR_CORRUPT;
        }
        n->e[n->count++] = *in;
        leaf_cnt = n->count;
        mds_part_release_rw(st, pid, 1);
        break;
    }
    if (leaf_cnt <= MDS_RSTAR_M)
        return MDS_OK;
    return mds_rs_overflow(st, dims, path_ids, idx, depth, reinserted);
}

int mds_rstar_init(mds_store_t* st, uint32_t dims)
{
    if (!st || dims < 1u || dims > MDS_RSTAR_MAX_DIMS)
        return MDS_ERR_INVALID;
    mds_rstar_smeta_t* sm = (mds_rstar_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_RSTAR_MAGIC)
        return MDS_OK;

    uint32_t npp = mds_store_part_size(st) / (uint32_t)sizeof(mds_rs_node_t);
    if (npp == 0u)
        return MDS_ERR_INVALID;
    sm->magic = MDS_RSTAR_MAGIC;
    sm->dims = dims;
    sm->root_id = MDS_INVALID_ID;
    sm->height = 1u;
    sm->node_count = 0u;
    sm->free_head = MDS_INVALID_ID;
    sm->nodes_per_part = npp;
    sm->num_parts = 0u;
    sm->size = 0u;

    uint32_t rid = MDS_INVALID_ID;
    int rc = mds_rs_alloc_node(st, &rid);
    if (rc != MDS_OK)
        return rc;
    sm = (mds_rstar_smeta_t*)mds_store_smeta(st);
    sm->root_id = rid;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_rstar_insert(mds_store_t* st, const double* lo, const double* hi, uint64_t id)
{
    if (!st || !lo || !hi)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)mds_store_smeta_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    uint32_t dims = sm->dims;
    mds_rs_entry_t e;
    memset(&e, 0, sizeof(e));
    for (uint32_t d = 0; d < dims; d++) {
        if (!isfinite(lo[d]) || !isfinite(hi[d]) || !(lo[d] <= hi[d]))
            return MDS_ERR_INVALID;
        e.b[d] = lo[d];
        e.b[dims + d] = hi[d];
    }
    e.val = id;
    uint8_t reinserted[64];
    memset(reinserted, 0, sizeof(reinserted));
    int rc = mds_rs_insert_at(st, &e, 0u, reinserted);
    if (rc != MDS_OK)
        return rc;
    mds_rstar_smeta_t* smw = (mds_rstar_smeta_t*)mds_store_smeta(st);
    smw->size++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_rs_find_leaf(mds_store_t* st, uint32_t dims, uint32_t root_nid, const double* b, uint64_t id,
    uint32_t* path_ids, uint32_t* idx, uint32_t start_depth, uint32_t* out_depth, uint32_t* out_i, int* out_found)
{
    uint32_t stack_nid[64];
    uint32_t stack_pos[64];
    mds_rs_node_t* stack_nodes = (mds_rs_node_t*)malloc(64u * sizeof(mds_rs_node_t));
    if (!stack_nodes)
        return MDS_ERR_OOM;
    uint32_t sp = 0u;
    stack_nid[0] = root_nid;
    stack_pos[0] = UINT32_MAX;
    int rc = MDS_OK;
    while (rc == MDS_OK) {
        uint32_t depth = start_depth + sp;
        if (depth >= 64u) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        if (stack_pos[sp] == UINT32_MAX) {
            rc = mds_rs_read_node(st, stack_nid[sp], &stack_nodes[sp]);
            if (rc != MDS_OK)
                break;
            path_ids[depth] = stack_nid[sp];
            if (stack_nodes[sp].level == 0u) {
                const mds_rs_node_t* n = &stack_nodes[sp];
                for (uint32_t i = 0; i < n->count; i++) {
                    if (n->e[i].val != id)
                        continue;
                    int same = 1;
                    for (uint32_t d = 0; d < 2u * dims; d++) {
                        if (n->e[i].b[d] != b[d]) {
                            same = 0;
                            break;
                        }
                    }
                    if (same) {
                        *out_depth = depth;
                        *out_i = i;
                        *out_found = 1;
                        free(stack_nodes);
                        return MDS_OK;
                    }
                }
                if (sp == 0u)
                    break;
                sp--;
                continue;
            }
            stack_pos[sp] = 0u;
        }
        const mds_rs_node_t* cur = &stack_nodes[sp];
        uint32_t ci = stack_pos[sp];
        int pushed = 0;
        while (ci < cur->count) {
            uint32_t i = ci++;
            if (!mds_rs_contains(dims, cur->e[i].b, b))
                continue;
            stack_pos[sp] = ci;
            idx[depth] = i;
            if (sp + 1u >= 64u) {
                rc = MDS_ERR_CORRUPT;
                break;
            }
            sp++;
            stack_nid[sp] = (uint32_t)cur->e[i].val;
            stack_pos[sp] = UINT32_MAX;
            pushed = 1;
            break;
        }
        if (rc != MDS_OK)
            break;
        if (!pushed) {
            if (sp == 0u)
                break;
            sp--;
        }
    }
    free(stack_nodes);
    return rc;
}

static int mds_rs_collect_orphans(const mds_rs_node_t* n, mds_rs_entry_t** buf, uint32_t** levels,
    size_t* cnt, size_t* cap)
{
    for (uint32_t i = 0; i < n->count; i++) {
        if (*cnt == *cap) {
            size_t nc = *cap ? (*cap << 1) : 32u;
            mds_rs_entry_t* nb = (mds_rs_entry_t*)realloc(*buf, nc * sizeof(mds_rs_entry_t));
            if (!nb)
                return MDS_ERR_OOM;
            *buf = nb;
            uint32_t* nl = (uint32_t*)realloc(*levels, nc * sizeof(uint32_t));
            if (!nl)
                return MDS_ERR_OOM;
            *levels = nl;
            *cap = nc;
        }
        (*buf)[*cnt] = n->e[i];
        (*levels)[*cnt] = n->level;
        (*cnt)++;
    }
    return MDS_OK;
}

int mds_rstar_remove(mds_store_t* st, const double* lo, const double* hi, uint64_t id, int* out_removed)
{
    if (!st || !lo || !hi || !out_removed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_removed = 0;
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)mds_store_smeta_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    uint32_t dims = sm->dims;
    double b[2u * MDS_RSTAR_MAX_DIMS];
    for (uint32_t d = 0; d < dims; d++) {
        if (!isfinite(lo[d]) || !isfinite(hi[d]) || !(lo[d] <= hi[d]))
            return MDS_ERR_INVALID;
        b[d] = lo[d];
        b[dims + d] = hi[d];
    }

    uint32_t path_ids[64];
    uint32_t idx[64];
    uint32_t depth = 0u, pos = 0u;
    int found = 0;
    int rc = mds_rs_find_leaf(st, dims, sm->root_id, b, id, path_ids, idx, 0u, &depth, &pos, &found);
    if (rc != MDS_OK || !found)
        return rc;

    mds_rs_node_t leaf;
    rc = mds_rs_read_node(st, path_ids[depth], &leaf);
    if (rc != MDS_OK)
        return rc;
    leaf.e[pos] = leaf.e[leaf.count - 1u];
    leaf.count--;
    rc = mds_rs_write_node(st, path_ids[depth], &leaf);
    if (rc != MDS_OK)
        return rc;

    mds_rs_entry_t* orphans = NULL;
    uint32_t* levels = NULL;
    size_t norph = 0u, cap = 0u;

    while (depth > 0u) {
        mds_rs_node_t n, p;
        rc = mds_rs_read_node(st, path_ids[depth], &n);
        if (rc != MDS_OK)
            break;
        rc = mds_rs_read_node(st, path_ids[depth - 1u], &p);
        if (rc != MDS_OK)
            break;
        if (n.count < MDS_RSTAR_MIN) {
            rc = mds_rs_collect_orphans(&n, &orphans, &levels, &norph, &cap);
            if (rc != MDS_OK)
                break;
            p.e[idx[depth - 1u]] = p.e[p.count - 1u];
            p.count--;
            rc = mds_rs_write_node(st, path_ids[depth - 1u], &p);
            if (rc != MDS_OK)
                break;
            mds_rs_free_node(st, path_ids[depth]);
        } else {
            mds_rs_box_of(dims, &n, p.e[idx[depth - 1u]].b);
            rc = mds_rs_write_node(st, path_ids[depth - 1u], &p);
            if (rc != MDS_OK)
                break;
        }
        depth--;
    }

    if (rc == MDS_OK) {
        mds_rstar_smeta_t* smw = (mds_rstar_smeta_t*)mds_store_smeta(st);
        if (smw->size > 0u)
            smw->size--;
        for (;;) {
            mds_rs_node_t rt;
            rc = mds_rs_read_node(st, smw->root_id, &rt);
            if (rc != MDS_OK)
                break;
            if (rt.level > 0u && rt.count == 1u) {
                uint32_t old_root = smw->root_id;
                smw->root_id = (uint32_t)rt.e[0].val;
                smw->height = rt.level;
                mds_rs_free_node(st, old_root);
            } else {
                if (rt.level > 0u && rt.count == 0u) {
                    rt.level = 0u;
                    rc = mds_rs_write_node(st, smw->root_id, &rt);
                    smw->height = 1u;
                }
                break;
            }
        }
        mds_store_mark_meta_dirty(st);
    }

    for (size_t k = 0; k < norph && rc == MDS_OK; k++) {
        mds_rstar_smeta_t* smw = (mds_rstar_smeta_t*)mds_store_smeta(st);
        mds_rs_node_t rt;
        rc = mds_rs_read_node(st, smw->root_id, &rt);
        if (rc != MDS_OK)
            break;
        uint8_t reinserted[64];
        memset(reinserted, 1, sizeof(reinserted));
        if (levels[k] == 0u || levels[k] <= rt.level) {
            rc = mds_rs_insert_at(st, &orphans[k], levels[k], reinserted);
        } else {
            mds_rs_node_t sub;
            rc = mds_rs_read_node(st, (uint32_t)orphans[k].val, &sub);
            if (rc == MDS_OK) {
                rc = mds_rs_collect_orphans(&sub, &orphans, &levels, &norph, &cap);
                mds_rs_free_node(st, (uint32_t)orphans[k].val);
            }
        }
    }

    free(orphans);
    free(levels);
    if (rc == MDS_OK)
        *out_removed = 1;
    return rc;
}

typedef struct {
    mds_store_t* st;
    const double* box;
    uint64_t* ids;
    size_t n;
    size_t cap;
    uint32_t dims;
    int err;
} mds_rs_sctx_t;

static void mds_rs_search_rec(mds_rs_sctx_t* c, uint32_t root_nid)
{
    if (c->err != MDS_OK)
        return;
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)mds_store_smeta_const(c->st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(c->st, NULL);
    uint32_t npp = sm->nodes_per_part;
    uint64_t npp_inv = mds_fastdiv32_inv(npp);
    uint32_t dims = c->dims;
    const double* box = c->box;
    size_t scap = 64u;
    uint32_t* stack = (uint32_t*)malloc(scap * sizeof(uint32_t));
    if (!stack) {
        c->err = MDS_ERR_OOM;
        return;
    }
    mds_part_rc_t prc;
    mds_part_rc_init(&prc, c->st);
    size_t sp = 0u;
    stack[sp++] = root_nid;
    size_t out_n = c->n;
    size_t out_cap = c->cap;
    uint64_t* out_ids = c->ids;
    uint32_t visited = 0u;

    while (sp > 0u && c->err == MDS_OK) {
        if (++visited > sm->node_count) {
            c->err = MDS_ERR_CORRUPT;
            break;
        }
        uint32_t nid = stack[--sp];
        if (nid >= sm->node_count) {
            c->err = MDS_ERR_CORRUPT;
            break;
        }
        uint32_t pslot = mds_fastdiv32_q(nid, npp, npp_inv);
        if (pslot >= sm->num_parts) {
            c->err = MDS_ERR_CORRUPT;
            break;
        }
        c->err = mds_part_rc_pin(&prc, pids[pslot]);
        if (c->err != MDS_OK)
            break;
        const mds_rs_node_t* n = &((const mds_rs_node_t*)prc.base)[nid - pslot * npp];
        uint32_t cnt = n->count;
        if (cnt > MDS_RSTAR_M) {
            c->err = MDS_ERR_CORRUPT;
            break;
        }
        if (n->level == 0u) {
            for (uint32_t i = 0; i < cnt; i++) {
                if (!mds_rs_intersects(dims, n->e[i].b, box))
                    continue;
                if (out_n == out_cap) {
                    size_t new_cap = out_cap ? (out_cap << 1) : 32u;
                    if (new_cap > SIZE_MAX / sizeof(uint64_t)) {
                        c->err = MDS_ERR_OOM;
                        break;
                    }
                    uint64_t* ni = out_ids ? (uint64_t*)realloc(out_ids, new_cap * sizeof(uint64_t))
                                           : (uint64_t*)malloc(new_cap * sizeof(uint64_t));
                    if (!ni) {
                        c->err = MDS_ERR_OOM;
                        break;
                    }
                    out_ids = ni;
                    out_cap = new_cap;
                }
                out_ids[out_n++] = n->e[i].val;
            }
        } else {
            for (uint32_t i = cnt; i > 0u; i--) {
                const mds_rs_entry_t* e = &n->e[i - 1u];
                if (!mds_rs_intersects(dims, e->b, box))
                    continue;
                if (sp == scap) {
                    size_t ncap = scap << 1;
                    if (ncap > SIZE_MAX / sizeof(uint32_t)) {
                        c->err = MDS_ERR_OOM;
                        break;
                    }
                    uint32_t* ns = (uint32_t*)realloc(stack, ncap * sizeof(uint32_t));
                    if (!ns) {
                        c->err = MDS_ERR_OOM;
                        break;
                    }
                    stack = ns;
                    scap = ncap;
                }
                stack[sp++] = (uint32_t)e->val;
            }
        }
    }
    mds_part_rc_done(&prc);
    c->ids = out_ids;
    c->n = out_n;
    c->cap = out_cap;
    free(stack);
}

int mds_rstar_search(mds_store_t* st, const double* lo, const double* hi, uint64_t** out_ids, size_t* out_n)
{
    if (!st || !lo || !hi || !out_ids || !out_n)
        return MDS_ERR_INVALID;
    *out_ids = NULL;
    *out_n = 0u;
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)mds_store_smeta_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    double box[2u * MDS_RSTAR_MAX_DIMS];
    for (uint32_t d = 0; d < sm->dims; d++) {
        if (!isfinite(lo[d]) || !isfinite(hi[d]) || !(lo[d] <= hi[d]))
            return MDS_ERR_INVALID;
        box[d] = lo[d];
        box[sm->dims + d] = hi[d];
    }
    if (sm->size == 0u)
        return MDS_OK;

    mds_rs_sctx_t ctx = { .st = st, .box = box, .ids = NULL, .n = 0u, .cap = 0u, .dims = sm->dims, .err = MDS_OK };
    mds_rs_search_rec(&ctx, sm->root_id);
    if (ctx.err != MDS_OK) {
        free(ctx.ids);
        return ctx.err;
    }
    *out_ids = ctx.ids;
    *out_n = ctx.n;
    return MDS_OK;
}

static inline double mds_rs_mindist(uint32_t dims, const double* b, const double* p)
{
    double s = 0.0;
    double mx = 0.0;
    double cs[MDS_RSTAR_MAX_DIMS];
    for (uint32_t d = 0; d < dims; d++) {
        double c = 0.0;
        if (p[d] < b[d])
            c = b[d] - p[d];
        else if (p[d] > b[dims + d])
            c = p[d] - b[dims + d];
        cs[d] = c;
        if (c > mx)
            mx = c;
        s += c * c;
    }
    if (__builtin_expect(mx > 1e150 || (mx > 0.0 && mx < 1e-150), 0)) {
        if (!isfinite(mx))
            return mx;
        double inv = 1.0 / mx;
        double sc = 0.0;
        for (uint32_t d = 0; d < dims; d++) {
            double t = cs[d] * inv;
            sc += t * t;
        }
        return mx * sqrt(sc);
    }
    return sqrt(s);
}

typedef struct {
    double dist;
    uint64_t val;
    uint8_t is_node;
} mds_rs_qitem_t;

int mds_rstar_nearest(mds_store_t* st, const double* point, size_t k, uint64_t* out_ids, double* out_dists, size_t* out_n)
{
    if (!st || !point || !out_ids || !out_dists || !out_n)
        return MDS_ERR_INVALID;
    *out_n = 0u;
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)mds_store_smeta_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    for (uint32_t d = 0; d < sm->dims; d++) {
        if (!isfinite(point[d]))
            return MDS_ERR_INVALID;
    }
    if (k == 0u || sm->size == 0u)
        return MDS_OK;

    uint32_t npp = sm->nodes_per_part;
    uint64_t npp_inv = mds_fastdiv32_inv(npp);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);

    size_t qcap = 64u, qn = 0u, found = 0u;
    mds_rs_qitem_t* q = (mds_rs_qitem_t*)malloc(qcap * sizeof(mds_rs_qitem_t));
    if (!q)
        return MDS_ERR_OOM;
    q[qn++] = (mds_rs_qitem_t) { 0.0, sm->root_id, 1u };

    int rc = MDS_OK;
    uint32_t visited = 0u;
    while (qn > 0u && found < k) {
        mds_rs_qitem_t top = q[0];
        mds_rs_qitem_t last = q[--qn];
        size_t i = 0u;
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= qn)
                break;
            if (c + 1u < qn && q[c + 1u].dist < q[c].dist)
                c++;
            if (last.dist <= q[c].dist)
                break;
            q[i] = q[c];
            i = c;
        }
        if (qn > 0u)
            q[i] = last;

        if (!top.is_node) {
            out_ids[found] = top.val;
            out_dists[found] = top.dist;
            found++;
            continue;
        }
        if (++visited > sm->node_count) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        uint32_t cid = (uint32_t)top.val;
        if (cid >= sm->node_count) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        uint32_t pslot = mds_fastdiv32_q(cid, npp, npp_inv);
        if (pslot >= sm->num_parts) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        rc = mds_part_rc_pin(&prc, pids[pslot]);
        if (rc != MDS_OK)
            break;
        const mds_rs_node_t* nd = &((const mds_rs_node_t*)prc.base)[cid - pslot * npp];
        if (nd->count > MDS_RSTAR_M) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        for (uint32_t e = 0; e < nd->count; e++) {
            mds_rs_qitem_t it;
            it.dist = mds_rs_mindist(sm->dims, nd->e[e].b, point);
            it.val = nd->e[e].val;
            it.is_node = nd->level ? 1u : 0u;
            if (qn == qcap) {
                size_t nc = qcap << 1;
                mds_rs_qitem_t* nq = (mds_rs_qitem_t*)realloc(q, nc * sizeof(mds_rs_qitem_t));
                if (!nq) {
                    rc = MDS_ERR_OOM;
                    break;
                }
                q = nq;
                qcap = nc;
            }
            size_t j = qn++;
            while (j > 0u) {
                size_t p = (j - 1u) >> 1;
                if (q[p].dist <= it.dist)
                    break;
                q[j] = q[p];
                j = p;
            }
            q[j] = it;
        }
        if (rc != MDS_OK)
            break;
    }
    mds_part_rc_done(&prc);
    free(q);
    if (rc == MDS_OK)
        *out_n = found;
    return rc;
}
