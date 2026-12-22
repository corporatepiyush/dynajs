#include "mds-graph.h"

#include <math.h>
#include <stdlib.h>

static const uint32_t* mds_g_node_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_g_arc_pids(const mds_store_t* st, const mds_graph_smeta_t* sm)
{
    return mds_g_node_pids(st) + sm->node_parts;
}

static inline int mds_g_arc_loc(const mds_graph_smeta_t* sm, uint32_t aid, uint64_t arc_inv,
    uint32_t* out_pi, uint32_t* out_off)
{
    uint32_t aepp = sm->arc_epp;
    if (__builtin_expect(aepp == 0u, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pi = mds_fastdiv32_q(aid, aepp, arc_inv);
    if (__builtin_expect(pi >= sm->arc_parts, 0))
        return MDS_ERR_CORRUPT;
    *out_pi = pi;
    *out_off = aid - pi * aepp;
    return MDS_OK;
}

static int mds_g_read_node(mds_store_t* st, uint32_t u, mds_gnode_t* out)
{
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 4u;
    uint32_t pi = u >> sh;
    if (__builtin_expect(pi >= sm->node_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_g_node_pids(st)[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_gnode_t*)pbase)[u & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_g_write_node(mds_store_t* st, uint32_t u, const mds_gnode_t* in)
{
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 4u;
    uint32_t pi = u >> sh;
    if (__builtin_expect(pi >= sm->node_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_g_node_pids(st)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_gnode_t*)pbase)[u & ((1u << sh) - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_g_read_arc(mds_store_t* st, uint32_t aid, mds_garc_t* out)
{
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)mds_store_smeta_const(st);
    uint32_t pi = 0u, off = 0u;
    int rc = mds_g_arc_loc(sm, aid, mds_fastdiv32_inv(sm->arc_epp), &pi, &off);
    if (rc != MDS_OK)
        return rc;
    uint32_t pid = mds_g_arc_pids(st, sm)[pi];
    const void* pbase = NULL;
    rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_garc_t*)pbase)[off];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_g_write_arc(mds_store_t* st, uint32_t aid, const mds_garc_t* in)
{
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)mds_store_smeta_const(st);
    uint32_t pi = 0u, off = 0u;
    int rc = mds_g_arc_loc(sm, aid, mds_fastdiv32_inv(sm->arc_epp), &pi, &off);
    if (rc != MDS_OK)
        return rc;
    uint32_t pid = mds_g_arc_pids(st, sm)[pi];
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_garc_t*)pbase)[off] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

int mds_graph_init(mds_store_t* st, int directed, int weighted)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_graph_smeta_t* sm = (mds_graph_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_GRAPH_MAGIC)
        return MDS_OK;
    uint32_t psize = mds_store_part_size(st);
    sm->magic = MDS_GRAPH_MAGIC;
    sm->directed = directed ? 1u : 0u;
    sm->weighted = weighted ? 1u : 0u;
    sm->node_count = 0u;
    sm->edge_count = 0u;
    sm->arc_count = 0u;
    sm->typed_count = 0u;
    sm->node_parts = 0u;
    sm->node_epp = psize / (uint32_t)sizeof(mds_gnode_t);
    sm->arc_parts = 0u;
    sm->arc_epp = psize / (uint32_t)sizeof(mds_garc_t);
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_g_ensure_nodes(mds_store_t* st, uint32_t target_count)
{
    mds_graph_smeta_t* sm = (mds_graph_smeta_t*)mds_store_smeta(st);
    if (target_count > DYN_GRAPH_MAX_NODES)
        return MDS_ERR_FULL;
    if (target_count <= sm->node_count)
        return MDS_OK;

    uint32_t nepp = sm->node_epp;
    uint32_t need_np = (target_count + nepp - 1u) / nepp;
    if (need_np > sm->node_parts) {
        uint32_t old_np = sm->node_parts;
        uint32_t ap = sm->arc_parts;
        uint32_t add_np = need_np - old_np;
        uint32_t* new_pids = (uint32_t*)calloc((size_t)add_np, sizeof(uint32_t));
        if (!new_pids)
            return MDS_ERR_OOM;
        uint32_t alloc_n = 0u;
        int rc = MDS_OK;
        for (uint32_t k = 0u; k < add_np; k++) {
            uint32_t pid = MDS_INVALID_ID;
            rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
            if (rc != MDS_OK)
                break;
            void* pbase = NULL;
            rc = mds_part_acquire_rw(st, pid, &pbase);
            if (rc != MDS_OK) {
                (void)mds_part_free(st, pid);
                break;
            }
            mds_gnode_t* arr = (mds_gnode_t*)pbase;
            for (uint32_t i = 0; i < nepp; i++) {
                arr[i].head = MDS_INVALID_ID;
                arr[i].tail = MDS_INVALID_ID;
                arr[i].deg = 0u;
                arr[i].pad0 = 0u;
            }
            mds_part_release_rw(st, pid, 1);
            new_pids[alloc_n++] = pid;
        }
        if (rc == MDS_OK)
            rc = mds_store_routing_resize(st, (size_t)(need_np + ap) * sizeof(uint32_t));
        if (rc != MDS_OK) {
            for (uint32_t k = 0u; k < alloc_n; k++)
                (void)mds_part_free(st, new_pids[k]);
            free(new_pids);
            return rc;
        }
        uint32_t* rout = (uint32_t*)mds_store_routing_ptr(st, NULL);
        if (ap > 0u)
            memmove(rout + need_np, rout + old_np, (size_t)ap * sizeof(uint32_t));
        memcpy(rout + old_np, new_pids, (size_t)add_np * sizeof(uint32_t));
        free(new_pids);
        sm = (mds_graph_smeta_t*)mds_store_smeta(st);
        sm->node_parts = need_np;
    }
    sm->node_count = target_count;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_g_append_arc(mds_store_t* st, uint32_t u, uint32_t v, double w, uint8_t type)
{
    mds_graph_smeta_t* sm = (mds_graph_smeta_t*)mds_store_smeta(st);
    if (sm->arc_count >= UINT32_MAX)
        return MDS_ERR_FULL;
    uint32_t aid = (uint32_t)sm->arc_count;
    if (aid / sm->arc_epp >= sm->arc_parts) {
        uint32_t np = sm->node_parts;
        uint32_t ap = sm->arc_parts;
        int rc = mds_store_routing_resize(st, (size_t)(np + ap + 1u) * sizeof(uint32_t));
        if (rc != MDS_OK)
            return rc;
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[np + ap] = pid;
        sm = (mds_graph_smeta_t*)mds_store_smeta(st);
        sm->arc_parts = ap + 1u;
    }

    mds_garc_t arc;
    memset(&arc, 0, sizeof(arc));
    arc.to = v;
    arc.next = MDS_INVALID_ID;
    arc.weight = w;
    arc.type = type;
    int rc = mds_g_write_arc(st, aid, &arc);
    if (rc != MDS_OK)
        return rc;

    mds_gnode_t gn;
    rc = mds_g_read_node(st, u, &gn);
    if (rc != MDS_OK)
        return rc;
    if (gn.tail == MDS_INVALID_ID) {
        gn.head = aid;
        gn.tail = aid;
    } else {
        mds_garc_t tail_arc;
        rc = mds_g_read_arc(st, gn.tail, &tail_arc);
        if (rc != MDS_OK)
            return rc;
        tail_arc.next = aid;
        rc = mds_g_write_arc(st, gn.tail, &tail_arc);
        if (rc != MDS_OK)
            return rc;
        gn.tail = aid;
    }
    gn.deg++;
    rc = mds_g_write_node(st, u, &gn);
    if (rc != MDS_OK)
        return rc;

    sm = (mds_graph_smeta_t*)mds_store_smeta(st);
    sm->arc_count++;
    if (type != 0u)
        sm->typed_count++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_graph_add_node(mds_store_t* st, uint32_t* out_id)
{
    if (!st || !out_id)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t id = ((const mds_graph_smeta_t*)mds_store_smeta_const(st))->node_count;
    int rc = mds_g_ensure_nodes(st, id + 1u);
    if (rc == MDS_OK)
        *out_id = id;
    return rc;
}

int mds_graph_add_edge(mds_store_t* st, uint32_t u, uint32_t v, double w, uint8_t type)
{
    if (!st || u >= DYN_GRAPH_MAX_NODES || v >= DYN_GRAPH_MAX_NODES || !isfinite(w) || type >= DYN_GRAPH_MAX_TYPES)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t need = (u > v ? u : v) + 1u;
    int rc = mds_g_ensure_nodes(st, need);
    if (rc != MDS_OK)
        return rc;
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)mds_store_smeta_const(st);
    double eff_w = sm->weighted ? w : 1.0;
    rc = mds_g_append_arc(st, u, v, eff_w, type);
    if (rc != MDS_OK)
        return rc;
    if (!sm->directed && u != v) {
        rc = mds_g_append_arc(st, v, u, eff_w, type);
        if (rc != MDS_OK)
            return rc;
    }
    ((mds_graph_smeta_t*)mds_store_smeta(st))->edge_count++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_graph_has_edge(mds_store_t* st, uint32_t u, uint32_t v, int* out_has)
{
    if (!st || !out_has)
        return MDS_ERR_INVALID;
    *out_has = 0;
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)mds_store_smeta_const(st);
    if (u >= sm->node_count || v >= sm->node_count)
        return MDS_OK;
    mds_gnode_t gn;
    int rc = mds_g_read_node(st, u, &gn);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* apids = mds_g_arc_pids(st, sm);
    uint64_t ainv = mds_fastdiv32_inv(sm->arc_epp);
    mds_part_rc_t arc;
    mds_part_rc_init(&arc, st);
    uint32_t cur = gn.head;
    uint64_t steps = 0u;
    while (cur != MDS_INVALID_ID) {
        if (++steps > sm->arc_count) {
            mds_part_rc_done(&arc);
            return MDS_ERR_CORRUPT;
        }
        uint32_t pi = 0u, off = 0u;
        rc = mds_g_arc_loc(sm, cur, ainv, &pi, &off);
        if (rc == MDS_OK)
            rc = mds_part_rc_pin(&arc, apids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&arc);
            return rc;
        }
        const mds_garc_t* a = &((const mds_garc_t*)arc.base)[off];
        if (a->to == v) {
            mds_part_rc_done(&arc);
            *out_has = 1;
            return MDS_OK;
        }
        cur = a->next;
    }
    mds_part_rc_done(&arc);
    return MDS_OK;
}

int mds_graph_neighbors(mds_store_t* st, uint32_t u, uint32_t** out_nbrs, uint32_t* out_n)
{
    if (!st || !out_nbrs || !out_n)
        return MDS_ERR_INVALID;
    *out_nbrs = NULL;
    *out_n = 0u;
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)mds_store_smeta_const(st);
    if (u >= sm->node_count)
        return MDS_ERR_INVALID;
    mds_gnode_t gn;
    int rc = mds_g_read_node(st, u, &gn);
    if (rc != MDS_OK || gn.deg == 0u)
        return rc;
    if (gn.deg > sm->arc_count)
        return MDS_ERR_CORRUPT;
    uint32_t* arr = (uint32_t*)malloc((size_t)gn.deg * sizeof(uint32_t));
    if (!arr)
        return MDS_ERR_OOM;
    const uint32_t* apids = mds_g_arc_pids(st, sm);
    uint64_t ainv = mds_fastdiv32_inv(sm->arc_epp);
    mds_part_rc_t arc;
    mds_part_rc_init(&arc, st);
    uint32_t cur = gn.head;
    uint32_t k = 0u;
    while (cur != MDS_INVALID_ID && k < gn.deg) {
        uint32_t pi = 0u, off = 0u;
        rc = mds_g_arc_loc(sm, cur, ainv, &pi, &off);
        if (rc == MDS_OK)
            rc = mds_part_rc_pin(&arc, apids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&arc);
            free(arr);
            return rc;
        }
        const mds_garc_t* a = &((const mds_garc_t*)arc.base)[off];
        arr[k++] = a->to;
        cur = a->next;
    }
    mds_part_rc_done(&arc);
    *out_nbrs = arr;
    *out_n = k;
    return MDS_OK;
}

int mds_graph_to_csr(mds_store_t* st, uint32_t type_mask, int with_weights,
    dyn_gk_csr_t* out_csr, uint8_t** out_types)
{
    if (!st || !out_csr)
        return MDS_ERR_INVALID;
    memset(out_csr, 0, sizeof(*out_csr));
    if (out_types)
        *out_types = NULL;

    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)mds_store_smeta_const(st);
    uint32_t n = sm->node_count;
    uint64_t m = 0u;
    uint32_t* degs = (uint32_t*)calloc((size_t)(n ? n : 1u), sizeof(uint32_t));
    if (!degs)
        return MDS_ERR_OOM;

    const uint32_t* npids = mds_g_node_pids(st);
    const uint32_t* apids = mds_g_arc_pids(st, sm);
    uint32_t nsh = mds_store_part_shift(st) - 4u;
    uint32_t nmask = (1u << nsh) - 1u;
    uint64_t ainv = mds_fastdiv32_inv(sm->arc_epp);
    mds_part_rc_t nrc, arc;
    mds_part_rc_init(&nrc, st);
    mds_part_rc_init(&arc, st);

    for (uint32_t u = 0; u < n; u++) {
        uint32_t npi = u >> nsh;
        if (npi >= sm->node_parts) {
            mds_part_rc_done(&arc);
            mds_part_rc_done(&nrc);
            free(degs);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&nrc, npids[npi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&arc);
            mds_part_rc_done(&nrc);
            free(degs);
            return rc;
        }
        mds_gnode_t gn = ((const mds_gnode_t*)nrc.base)[u & nmask];
        if (type_mask == DYN_GRAPH_ALL_TYPES) {
            degs[u] = gn.deg;
            m += gn.deg;
        } else {
            uint32_t cur = gn.head;
            uint64_t steps = 0u;
            while (cur != MDS_INVALID_ID) {
                if (++steps > sm->arc_count) {
                    mds_part_rc_done(&arc);
                    mds_part_rc_done(&nrc);
                    free(degs);
                    return MDS_ERR_CORRUPT;
                }
                uint32_t api = 0u, aoff = 0u;
                rc = mds_g_arc_loc(sm, cur, ainv, &api, &aoff);
                if (rc == MDS_OK)
                    rc = mds_part_rc_pin(&arc, apids[api]);
                if (rc != MDS_OK) {
                    mds_part_rc_done(&arc);
                    mds_part_rc_done(&nrc);
                    free(degs);
                    return rc;
                }
                const mds_garc_t* a = &((const mds_garc_t*)arc.base)[aoff];
                if (a->type < DYN_GRAPH_MAX_TYPES && (type_mask & (1u << a->type)) != 0u)
                    degs[u]++;
                cur = a->next;
            }
            m += degs[u];
        }
    }

    if (m > (uint64_t)INT32_MAX || n > (uint32_t)INT32_MAX) {
        mds_part_rc_done(&arc);
        mds_part_rc_done(&nrc);
        free(degs);
        return MDS_ERR_FULL;
    }
    if (dyn_gk_csr_alloc(out_csr, n, m, with_weights) < 0) {
        mds_part_rc_done(&arc);
        mds_part_rc_done(&nrc);
        free(degs);
        return MDS_ERR_OOM;
    }
    uint8_t* types = NULL;
    if (out_types && sm->typed_count > 0u) {
        types = (uint8_t*)malloc((m ? (size_t)m : 1u));
        if (!types) {
            mds_part_rc_done(&arc);
            mds_part_rc_done(&nrc);
            dyn_gk_csr_free(out_csr);
            free(degs);
            return MDS_ERR_OOM;
        }
    }

    out_csr->off[0] = 0u;
    for (uint32_t u = 0; u < n; u++)
        out_csr->off[u + 1u] = out_csr->off[u] + degs[u];
    free(degs);

    for (uint32_t u = 0; u < n; u++) {
        int rc = mds_part_rc_pin(&nrc, npids[u >> nsh]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&arc);
            mds_part_rc_done(&nrc);
            free(types);
            dyn_gk_csr_free(out_csr);
            return rc;
        }
        mds_gnode_t gn = ((const mds_gnode_t*)nrc.base)[u & nmask];
        uint32_t pos = out_csr->off[u];
        uint32_t lim = out_csr->off[u + 1u];
        uint32_t cur = gn.head;
        uint64_t steps = 0u;
        while (cur != MDS_INVALID_ID) {
            if (++steps > sm->arc_count) {
                mds_part_rc_done(&arc);
                mds_part_rc_done(&nrc);
                free(types);
                dyn_gk_csr_free(out_csr);
                return MDS_ERR_CORRUPT;
            }
            uint32_t api = 0u, aoff = 0u;
            rc = mds_g_arc_loc(sm, cur, ainv, &api, &aoff);
            if (rc == MDS_OK)
                rc = mds_part_rc_pin(&arc, apids[api]);
            if (rc != MDS_OK) {
                mds_part_rc_done(&arc);
                mds_part_rc_done(&nrc);
                free(types);
                dyn_gk_csr_free(out_csr);
                return rc;
            }
            const mds_garc_t* a = &((const mds_garc_t*)arc.base)[aoff];
            if (type_mask == DYN_GRAPH_ALL_TYPES
                || (a->type < DYN_GRAPH_MAX_TYPES && (type_mask & (1u << a->type)) != 0u)) {
                if (pos >= lim || a->to >= n) {
                    mds_part_rc_done(&arc);
                    mds_part_rc_done(&nrc);
                    free(types);
                    dyn_gk_csr_free(out_csr);
                    return MDS_ERR_CORRUPT;
                }
                out_csr->tgt[pos] = a->to;
                if (with_weights && out_csr->w)
                    out_csr->w[pos] = a->weight;
                if (types)
                    types[pos] = a->type;
                pos++;
            }
            cur = a->next;
        }
    }

    mds_part_rc_done(&arc);
    mds_part_rc_done(&nrc);
    if (out_types)
        *out_types = types;
    return MDS_OK;
}
