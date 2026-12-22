#include "mds-csr.h"

#include <math.h>
#include <stdlib.h>

typedef struct {
    mds_part_rc_t rc;
    const uint32_t* pids;
    uint32_t max_parts;
    uint32_t sh;
} mds_csr_rcache_t;

static inline void mds_csr_rc_init(mds_csr_rcache_t* rc, mds_store_t* st, const uint32_t* pids,
    uint32_t max_parts, uint32_t elem_shift)
{
    mds_part_rc_init(&rc->rc, st);
    rc->pids = pids;
    rc->max_parts = max_parts;
    rc->sh = mds_store_part_shift(st) - elem_shift;
}

static inline int mds_csr_rcache_pin(mds_csr_rcache_t* rc, uint64_t idx, uint32_t* out_off)
{
    uint64_t pi = idx >> rc->sh;
    if (__builtin_expect(pi >= rc->max_parts, 0))
        return MDS_ERR_CORRUPT;
    int err = mds_part_rc_pin(&rc->rc, rc->pids[pi]);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    *out_off = (uint32_t)(idx & ((1ull << rc->sh) - 1ull));
    return MDS_OK;
}

static inline void mds_csr_rcache_done(mds_csr_rcache_t* rc)
{
    mds_part_rc_done(&rc->rc);
}

static inline int mds_csr_read_u32(mds_csr_rcache_t* rc, uint64_t idx, uint32_t* out)
{
    uint32_t off = 0;
    int err = mds_csr_rcache_pin(rc, idx, &off);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    *out = ((const uint32_t*)rc->rc.base)[off];
    return MDS_OK;
}

static inline int mds_csr_read_f64(mds_csr_rcache_t* rc, uint64_t idx, double* out)
{
    uint32_t off = 0;
    int err = mds_csr_rcache_pin(rc, idx, &off);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    *out = ((const double*)rc->rc.base)[off];
    return MDS_OK;
}

static const uint32_t* mds_csr_row_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_csr_col_pids(const mds_store_t* st, const mds_csr_smeta_t* sm)
{
    return mds_csr_row_pids(st) + sm->row_parts;
}

static const uint32_t* mds_csr_w_pids(const mds_store_t* st, const mds_csr_smeta_t* sm)
{
    return mds_csr_row_pids(st) + sm->row_parts + sm->col_parts;
}

int mds_csr_init(mds_store_t* st, uint32_t nodes, const mds_csr_edge_t* edges, size_t nedges, int directed)
{
    if (!st || nodes > (1u << 26))
        return MDS_ERR_INVALID;
    mds_csr_smeta_t* sm = (mds_csr_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_CSR_MAGIC)
        return MDS_OK;

    for (size_t i = 0; i < nedges; i++) {
        if (edges[i].src >= nodes || edges[i].dst >= nodes || isnan(edges[i].w))
            return MDS_ERR_INVALID;
    }
    uint64_t m = directed ? (uint64_t)nedges : (uint64_t)nedges * 2u;
    if (m > UINT32_MAX)
        return MDS_ERR_INVALID;

    uint32_t* row = (uint32_t*)calloc((size_t)nodes + 1u, sizeof(uint32_t));
    uint32_t* cur = (uint32_t*)malloc(((size_t)nodes + 1u) * sizeof(uint32_t));
    uint32_t* col = (uint32_t*)malloc((m ? (size_t)m : 1u) * sizeof(uint32_t));
    double* w = (double*)malloc((m ? (size_t)m : 1u) * sizeof(double));
    if (!row || !cur || !col || !w) {
        free(row);
        free(cur);
        free(col);
        free(w);
        return MDS_ERR_OOM;
    }

    for (size_t i = 0; i < nedges; i++) {
        row[edges[i].src + 1u]++;
        if (!directed)
            row[edges[i].dst + 1u]++;
    }
    for (uint32_t i = 0; i < nodes; i++)
        row[i + 1u] += row[i];
    memcpy(cur, row, ((size_t)nodes + 1u) * sizeof(uint32_t));
    for (size_t i = 0; i < nedges; i++) {
        uint32_t p = cur[edges[i].src]++;
        col[p] = edges[i].dst;
        w[p] = edges[i].w;
        if (!directed) {
            p = cur[edges[i].dst]++;
            col[p] = edges[i].src;
            w[p] = edges[i].w;
        }
    }
    free(cur);

    uint32_t psize = mds_store_part_size(st);
    uint32_t row_epp = psize / 4u;
    uint32_t col_epp = psize / 4u;
    uint32_t w_epp = psize / 8u;
    uint64_t row_len = (uint64_t)nodes + 1u;
    uint32_t row_parts = (uint32_t)((row_len + row_epp - 1u) / row_epp);
    uint32_t col_parts = m ? (uint32_t)((m + col_epp - 1u) / col_epp) : 0u;
    uint32_t w_parts = m ? (uint32_t)((m + w_epp - 1u) / w_epp) : 0u;
    uint32_t total_parts = row_parts + col_parts + w_parts;

    int rc = mds_store_routing_resize(st, (size_t)total_parts * sizeof(uint32_t));
    if (rc != MDS_OK) {
        free(row);
        free(col);
        free(w);
        return rc;
    }

    for (uint32_t i = 0; i < total_parts; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK) {
            free(row);
            free(col);
            free(w);
            return rc;
        }
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[i] = pid;
    }

    const uint32_t* all_pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0; p < row_parts; p++) {
        uint32_t pid = all_pids[p];
        uint64_t off = (uint64_t)p * row_epp;
        uint32_t cnt = (off + row_epp <= row_len) ? row_epp : (uint32_t)(row_len - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            free(row);
            free(col);
            free(w);
            return rc;
        }
        memcpy(pbase, row + off, (size_t)cnt * sizeof(uint32_t));
        mds_part_release_rw(st, pid, 1);
    }
    for (uint32_t p = 0; p < col_parts; p++) {
        uint32_t pid = all_pids[row_parts + p];
        uint64_t off = (uint64_t)p * col_epp;
        uint32_t cnt = (off + col_epp <= m) ? col_epp : (uint32_t)(m - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            free(row);
            free(col);
            free(w);
            return rc;
        }
        memcpy(pbase, col + off, (size_t)cnt * sizeof(uint32_t));
        mds_part_release_rw(st, pid, 1);
    }
    for (uint32_t p = 0; p < w_parts; p++) {
        uint32_t pid = all_pids[row_parts + col_parts + p];
        uint64_t off = (uint64_t)p * w_epp;
        uint32_t cnt = (off + w_epp <= m) ? w_epp : (uint32_t)(m - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            free(row);
            free(col);
            free(w);
            return rc;
        }
        memcpy(pbase, w + off, (size_t)cnt * sizeof(double));
        mds_part_release_rw(st, pid, 1);
    }

    free(row);
    free(col);
    free(w);

    sm = (mds_csr_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_CSR_MAGIC;
    sm->nodes = nodes;
    sm->edges = m;
    sm->directed = directed ? 1u : 0u;
    sm->row_parts = row_parts;
    sm->col_parts = col_parts;
    sm->w_parts = w_parts;
    sm->row_epp = row_epp;
    sm->col_epp = col_epp;
    sm->w_epp = w_epp;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_csr_degree(mds_store_t* st, uint32_t v, uint32_t* out_deg)
{
    if (!st || !out_deg)
        return MDS_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)mds_store_smeta_const(st);
    if (v >= sm->nodes) {
        *out_deg = 0u;
        return MDS_OK;
    }
    mds_csr_rcache_t rc;
    mds_csr_rc_init(&rc, st, mds_csr_row_pids(st), sm->row_parts, 2u);
    uint32_t a = 0, b = 0;
    int err = mds_csr_read_u32(&rc, v, &a);
    if (err == MDS_OK)
        err = mds_csr_read_u32(&rc, (uint64_t)v + 1u, &b);
    mds_csr_rcache_done(&rc);
    if (err != MDS_OK)
        return err;
    if (b < a || b > sm->edges)
        return MDS_ERR_CORRUPT;
    *out_deg = b - a;
    return MDS_OK;
}

int mds_csr_neighbors(mds_store_t* st, uint32_t v, uint32_t** out_col, double** out_w, uint32_t* out_cnt)
{
    if (!st || !out_cnt)
        return MDS_ERR_INVALID;
    if (out_col)
        *out_col = NULL;
    if (out_w)
        *out_w = NULL;
    *out_cnt = 0u;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)mds_store_smeta_const(st);
    if (v >= sm->nodes)
        return MDS_OK;

    mds_csr_rcache_t rrc;
    mds_csr_rc_init(&rrc, st, mds_csr_row_pids(st), sm->row_parts, 2u);
    uint32_t a = 0, b = 0;
    int err = mds_csr_read_u32(&rrc, v, &a);
    if (err == MDS_OK)
        err = mds_csr_read_u32(&rrc, (uint64_t)v + 1u, &b);
    mds_csr_rcache_done(&rrc);
    if (err != MDS_OK)
        return err;
    if (b < a || b > sm->edges)
        return MDS_ERR_CORRUPT;

    uint32_t cnt = b - a;
    *out_cnt = cnt;
    if (cnt == 0u)
        return MDS_OK;

    uint32_t* cb = NULL;
    if (out_col) {
        cb = (uint32_t*)malloc((size_t)cnt * sizeof(uint32_t));
        if (!cb)
            return MDS_ERR_OOM;
        mds_csr_rcache_t crc;
        mds_csr_rc_init(&crc, st, mds_csr_col_pids(st, sm), sm->col_parts, 2u);
        for (uint32_t i = 0; i < cnt; i++) {
            err = mds_csr_read_u32(&crc, (uint64_t)a + i, &cb[i]);
            if (err != MDS_OK) {
                mds_csr_rcache_done(&crc);
                free(cb);
                return err;
            }
        }
        mds_csr_rcache_done(&crc);
    }
    if (out_w) {
        double* wb = (double*)malloc((size_t)cnt * sizeof(double));
        if (!wb) {
            free(cb);
            return MDS_ERR_OOM;
        }
        mds_csr_rcache_t wrc;
        mds_csr_rc_init(&wrc, st, mds_csr_w_pids(st, sm), sm->w_parts, 3u);
        for (uint32_t i = 0; i < cnt; i++) {
            err = mds_csr_read_f64(&wrc, (uint64_t)a + i, &wb[i]);
            if (err != MDS_OK) {
                mds_csr_rcache_done(&wrc);
                free(wb);
                free(cb);
                return err;
            }
        }
        mds_csr_rcache_done(&wrc);
        *out_w = wb;
    }
    if (out_col)
        *out_col = cb;
    return MDS_OK;
}

int mds_csr_bfs(mds_store_t* st, uint32_t src, int32_t* out_dist)
{
    if (!st || !out_dist)
        return MDS_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)mds_store_smeta_const(st);
    if (src >= sm->nodes)
        return MDS_ERR_INVALID;

    uint32_t n = sm->nodes;
    uint32_t* q = (uint32_t*)malloc((n ? (size_t)n : 1u) * sizeof(uint32_t));
    if (!q)
        return MDS_ERR_OOM;
    for (uint32_t i = 0; i < n; i++)
        out_dist[i] = -1;

    mds_csr_rcache_t rrc, crc;
    mds_csr_rc_init(&rrc, st, mds_csr_row_pids(st), sm->row_parts, 2u);
    mds_csr_rc_init(&crc, st, mds_csr_col_pids(st, sm), sm->col_parts, 2u);
    uint32_t head = 0, tail = 0;
    out_dist[src] = 0;
    q[tail++] = src;

    int err = MDS_OK;
    while (head < tail && err == MDS_OK) {
        uint32_t u = q[head++];
        uint32_t a = 0, b = 0;
        err = mds_csr_read_u32(&rrc, u, &a);
        if (err == MDS_OK)
            err = mds_csr_read_u32(&rrc, (uint64_t)u + 1u, &b);
        if (err == MDS_OK && (b < a || b > sm->edges)) {
            err = MDS_ERR_CORRUPT;
            break;
        }
        for (uint32_t e = a; e < b && err == MDS_OK; e++) {
            uint32_t v = 0;
            err = mds_csr_read_u32(&crc, e, &v);
            if (err != MDS_OK)
                break;
            if (v >= n) {
                err = MDS_ERR_CORRUPT;
                break;
            }
            if (out_dist[v] < 0) {
                out_dist[v] = out_dist[u] + 1;
                q[tail++] = v;
            }
        }
    }

    mds_csr_rcache_done(&crc);
    mds_csr_rcache_done(&rrc);
    free(q);
    return err;
}

typedef struct {
    double d;
    uint32_t v;
} mds_dij_item_t;

static void mds_dij_push(mds_dij_item_t* h, size_t* hn, mds_dij_item_t it)
{
    size_t i = (*hn)++;
    while (i > 0u) {
        size_t p = (i - 1u) >> 1;
        if (h[p].d <= it.d)
            break;
        h[i] = h[p];
        i = p;
    }
    h[i] = it;
}

static mds_dij_item_t mds_dij_pop(mds_dij_item_t* h, size_t* hn)
{
    mds_dij_item_t top = h[0];
    mds_dij_item_t last = h[--(*hn)];
    size_t i = 0u;
    size_t n = *hn;
    for (;;) {
        size_t c = (i << 1) + 1u;
        if (c >= n)
            break;
        if (c + 1u < n && h[c + 1u].d < h[c].d)
            c++;
        if (last.d <= h[c].d)
            break;
        h[i] = h[c];
        i = c;
    }
    if (n > 0u)
        h[i] = last;
    return top;
}

int mds_csr_dijkstra(mds_store_t* st, uint32_t src, double* out_dist, int32_t* out_prev)
{
    if (!st || !out_dist)
        return MDS_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)mds_store_smeta_const(st);
    if (src >= sm->nodes)
        return MDS_ERR_INVALID;

    mds_csr_rcache_t wrc;
    mds_csr_rc_init(&wrc, st, mds_csr_w_pids(st, sm), sm->w_parts, 3u);
    for (uint64_t i = 0; i < sm->edges; i++) {
        double wv = 0.0;
        int err = mds_csr_read_f64(&wrc, i, &wv);
        if (err != MDS_OK) {
            mds_csr_rcache_done(&wrc);
            return err;
        }
        if (isnan(wv) || wv < 0.0) {
            mds_csr_rcache_done(&wrc);
            return MDS_ERR_INVALID;
        }
    }

    size_t hcap = (size_t)sm->edges + 1u;
    mds_dij_item_t* h = (mds_dij_item_t*)malloc(hcap * sizeof(mds_dij_item_t));
    if (!h) {
        mds_csr_rcache_done(&wrc);
        return MDS_ERR_OOM;
    }

    uint32_t n = sm->nodes;
    for (uint32_t i = 0; i < n; i++)
        out_dist[i] = (double)INFINITY;
    if (out_prev) {
        for (uint32_t i = 0; i < n; i++)
            out_prev[i] = -1;
    }

    mds_csr_rcache_t rrc, crc;
    mds_csr_rc_init(&rrc, st, mds_csr_row_pids(st), sm->row_parts, 2u);
    mds_csr_rc_init(&crc, st, mds_csr_col_pids(st, sm), sm->col_parts, 2u);
    size_t hn = 0u;
    out_dist[src] = 0.0;
    mds_dij_push(h, &hn, (mds_dij_item_t) { 0.0, src });

    int err = MDS_OK;
    while (hn > 0u && err == MDS_OK) {
        mds_dij_item_t it = mds_dij_pop(h, &hn);
        if (it.d > out_dist[it.v])
            continue;
        uint32_t a = 0, b = 0;
        err = mds_csr_read_u32(&rrc, it.v, &a);
        if (err == MDS_OK)
            err = mds_csr_read_u32(&rrc, (uint64_t)it.v + 1u, &b);
        if (err == MDS_OK && (b < a || b > sm->edges)) {
            err = MDS_ERR_CORRUPT;
            break;
        }
        for (uint32_t e = a; e < b && err == MDS_OK; e++) {
            uint32_t v = 0;
            double wv = 0.0;
            err = mds_csr_read_u32(&crc, e, &v);
            if (err == MDS_OK)
                err = mds_csr_read_f64(&wrc, e, &wv);
            if (err != MDS_OK)
                break;
            if (v >= n) {
                err = MDS_ERR_CORRUPT;
                break;
            }
            double nd = it.d + wv;
            if (nd < out_dist[v]) {
                out_dist[v] = nd;
                if (out_prev)
                    out_prev[v] = (int32_t)it.v;
                if (hn >= hcap) {
                    err = MDS_ERR_CORRUPT;
                    break;
                }
                mds_dij_push(h, &hn, (mds_dij_item_t) { nd, v });
            }
        }
    }

    mds_csr_rcache_done(&crc);
    mds_csr_rcache_done(&rrc);
    mds_csr_rcache_done(&wrc);
    free(h);
    return err;
}

int mds_csr_pagerank(mds_store_t* st, double damping, uint32_t iters, double tol, double* out_rank)
{
    if (!st || !out_rank)
        return MDS_ERR_INVALID;
    if (!(damping >= 0.0 && damping <= 1.0) || !(tol >= 0.0))
        return MDS_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)mds_store_smeta_const(st);
    uint32_t n = sm->nodes;
    if (n == 0u)
        return MDS_OK;

    double* next = (double*)malloc((size_t)n * sizeof(double));
    if (!next)
        return MDS_ERR_OOM;

    double inv = 1.0 / (double)n;
    for (uint32_t i = 0; i < n; i++)
        out_rank[i] = inv;

    mds_csr_rcache_t rrc, crc;
    mds_csr_rc_init(&rrc, st, mds_csr_row_pids(st), sm->row_parts, 2u);
    mds_csr_rc_init(&crc, st, mds_csr_col_pids(st, sm), sm->col_parts, 2u);

    int err = MDS_OK;
    for (uint32_t it = 0; it < iters && err == MDS_OK; it++) {
        double dangling = 0.0;
        double diff = 0.0;
        memset(next, 0, (size_t)n * sizeof(double));
        uint32_t row_a = 0;
        err = mds_csr_read_u32(&rrc, 0u, &row_a);
        for (uint32_t i = 0; i < n && err == MDS_OK; i++) {
            uint32_t row_b = 0;
            err = mds_csr_read_u32(&rrc, (uint64_t)i + 1u, &row_b);
            if (err != MDS_OK)
                break;
            if (row_b < row_a || row_b > sm->edges) {
                err = MDS_ERR_CORRUPT;
                break;
            }
            uint32_t deg = row_b - row_a;
            if (deg == 0u) {
                dangling += out_rank[i];
            } else {
                double share = out_rank[i] / (double)deg;
                for (uint32_t e = row_a; e < row_b; e++) {
                    uint32_t v = 0;
                    err = mds_csr_read_u32(&crc, e, &v);
                    if (err != MDS_OK)
                        break;
                    if (v >= n) {
                        err = MDS_ERR_CORRUPT;
                        break;
                    }
                    next[v] += share;
                }
            }
            row_a = row_b;
        }
        if (err != MDS_OK)
            break;
        for (uint32_t i = 0; i < n; i++) {
            double r = (1.0 - damping) * inv + damping * (next[i] + dangling * inv);
            diff += fabs(r - out_rank[i]);
            out_rank[i] = r;
        }
        if (diff < tol)
            break;
    }

    mds_csr_rcache_done(&crc);
    mds_csr_rcache_done(&rrc);
    free(next);
    return err;
}

static uint32_t mds_csr_uf_find(uint32_t* p, uint32_t x)
{
    while (p[x] != x) {
        p[x] = p[p[x]];
        x = p[x];
    }
    return x;
}

int mds_csr_components(mds_store_t* st, uint32_t* out_labels, uint32_t* out_count)
{
    if (!st || !out_labels || !out_count)
        return MDS_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)mds_store_smeta_const(st);
    uint32_t n = sm->nodes;
    if (n == 0u) {
        *out_count = 0u;
        return MDS_OK;
    }

    uint32_t* p = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    if (!p)
        return MDS_ERR_OOM;
    for (uint32_t i = 0; i < n; i++)
        p[i] = i;

    mds_csr_rcache_t rrc, crc;
    mds_csr_rc_init(&rrc, st, mds_csr_row_pids(st), sm->row_parts, 2u);
    mds_csr_rc_init(&crc, st, mds_csr_col_pids(st, sm), sm->col_parts, 2u);
    uint32_t row_a = 0;
    int err = mds_csr_read_u32(&rrc, 0u, &row_a);
    for (uint32_t i = 0; i < n && err == MDS_OK; i++) {
        uint32_t row_b = 0;
        err = mds_csr_read_u32(&rrc, (uint64_t)i + 1u, &row_b);
        if (err == MDS_OK && (row_b < row_a || row_b > sm->edges)) {
            err = MDS_ERR_CORRUPT;
            break;
        }
        for (uint32_t e = row_a; e < row_b && err == MDS_OK; e++) {
            uint32_t v = 0;
            err = mds_csr_read_u32(&crc, e, &v);
            if (err != MDS_OK)
                break;
            if (v >= n) {
                err = MDS_ERR_CORRUPT;
                break;
            }
            uint32_t a = mds_csr_uf_find(p, i);
            uint32_t b = mds_csr_uf_find(p, v);
            if (a != b)
                p[a < b ? b : a] = a < b ? a : b;
        }
        row_a = row_b;
    }
    mds_csr_rcache_done(&crc);
    mds_csr_rcache_done(&rrc);
    if (err != MDS_OK) {
        free(p);
        return err;
    }

    for (uint32_t i = 0; i < n; i++)
        out_labels[i] = UINT32_MAX;
    uint32_t k = 0u;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t r = mds_csr_uf_find(p, i);
        if (out_labels[r] == UINT32_MAX)
            out_labels[r] = k++;
        out_labels[i] = out_labels[r];
    }
    free(p);
    *out_count = k;
    return MDS_OK;
}
