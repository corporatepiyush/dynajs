#include "mds-csr.h"

#include <math.h>
#include <stdlib.h>

#define MDS_CSR_RT_MAGIC 0x4D435352u
#define MDS_CSR_HDR_OFF 64u

// Meta-resident idx.mds layout: [hdr(16B) | row_pids | col_pids | w_pids]
typedef struct {
    uint32_t magic;
    uint32_t row_parts;
    uint32_t col_parts;
    uint32_t w_parts;
} mds_csr_rt_hdr_t;

_Static_assert(sizeof(mds_csr_rt_hdr_t) == 16, "mds_csr_rt_hdr_t must be 16 bytes");

typedef struct {
    const mds_csr_rt_hdr_t* hdr;
    const uint32_t* row_pids;
    const uint32_t* col_pids;
    const uint32_t* w_pids;
} mds_csr_rt_t;

typedef struct {
    csr_part_rc_t rc;
    const uint32_t* pids;
    uint64_t inv;
    uint32_t max_parts;
    uint32_t epp;
} mds_csr_rcache_t;

static inline void mds_csr_rc_init(mds_csr_rcache_t* rc, csr_store_t* st, const uint32_t* pids,
    uint32_t max_parts, uint32_t epp, uint64_t inv)
{
    csr_part_rc_init(&rc->rc, st);
    rc->pids = pids;
    rc->inv = inv;
    rc->max_parts = max_parts;
    rc->epp = epp;
}

static inline int mds_csr_rcache_pin(mds_csr_rcache_t* rc, uint32_t idx, uint32_t* out_off)
{
    if (__builtin_expect(rc->epp == 0u, 0))
        return CSR_ERR_CORRUPT;
    uint32_t pi = csr_fastdiv32_q(idx, rc->epp, rc->inv);
    if (__builtin_expect(pi >= rc->max_parts, 0))
        return CSR_ERR_CORRUPT;
    int err = csr_part_rc_pin(&rc->rc, rc->pids[pi]);
    if (__builtin_expect(err != CSR_OK, 0))
        return err;
    *out_off = idx - pi * rc->epp;
    return CSR_OK;
}

static inline void mds_csr_rcache_done(mds_csr_rcache_t* rc)
{
    csr_part_rc_done(&rc->rc);
}

static inline const uint32_t* mds_csr_u32_ptr(const void* pbase)
{
    return (const uint32_t*)(const void*)((const uint8_t*)pbase + MDS_CSR_HDR_OFF);
}

static inline const double* mds_csr_f64_ptr(const void* pbase)
{
    return (const double*)(const void*)((const uint8_t*)pbase + MDS_CSR_HDR_OFF);
}

static inline int mds_csr_read_row_pair(mds_csr_rcache_t* rrc, uint32_t v, uint64_t max_edges,
    uint32_t* out_a, uint32_t* out_b)
{
    uint32_t off = 0u;
    int err = mds_csr_rcache_pin(rrc, v, &off);
    if (__builtin_expect(err != CSR_OK, 0))
        return err;
    const uint32_t* rp = mds_csr_u32_ptr(rrc->rc.base);
    uint32_t a = rp[off];
    uint32_t b;
    if (__builtin_expect(off + 1u < rrc->epp, 1)) {
        b = rp[off + 1u];
    } else {
        uint32_t off2 = 0u;
        err = mds_csr_rcache_pin(rrc, v + 1u, &off2);
        if (__builtin_expect(err != CSR_OK, 0))
            return err;
        b = mds_csr_u32_ptr(rrc->rc.base)[off2];
    }
    if (__builtin_expect(b < a || b > max_edges, 0))
        return CSR_ERR_CORRUPT;
    *out_a = a;
    *out_b = b;
    return CSR_OK;
}

typedef struct {
    csr_store_t* st;
    const uint32_t* pids;
    const void* ptrs[32];
    uint32_t slot_pids[32];
    uint64_t inv;
    uint32_t max_parts;
    uint32_t epp;
    uint32_t mask;
    uint32_t pad0;
} mds_csr_pcache_t;

static inline void mds_csr_pc_init(mds_csr_pcache_t* pc, csr_store_t* st, const uint32_t* pids,
    uint32_t max_parts, uint32_t epp, uint64_t inv)
{
    uint32_t psize = csr_store_part_size(st);
    pc->st = st;
    pc->pids = pids;
    pc->inv = inv;
    pc->max_parts = max_parts;
    pc->epp = epp;
    pc->mask = (psize <= 262144u) ? 31u : (psize <= 1048576u) ? 7u : 1u;
    pc->pad0 = 0u;
    for (uint32_t i = 0u; i <= pc->mask; i++) {
        pc->slot_pids[i] = CSR_INVALID_ID;
        pc->ptrs[i] = NULL;
    }
}

static inline int mds_csr_pc_pin(mds_csr_pcache_t* pc, uint32_t idx, const void** out_base, uint32_t* out_off)
{
    if (__builtin_expect(pc->epp == 0u, 0))
        return CSR_ERR_CORRUPT;
    uint32_t pi = csr_fastdiv32_q(idx, pc->epp, pc->inv);
    if (__builtin_expect(pi >= pc->max_parts, 0))
        return CSR_ERR_CORRUPT;
    uint32_t pid = pc->pids[pi];
    if (__builtin_expect(pid == CSR_INVALID_ID, 0))
        return CSR_ERR_CORRUPT;
    uint32_t s = pi & pc->mask;
    if (__builtin_expect(pc->slot_pids[s] == pid && pc->ptrs[s] != NULL, 1)) {
        *out_base = pc->ptrs[s];
        *out_off = idx - pi * pc->epp;
        return CSR_OK;
    }
    if (pc->slot_pids[s] != CSR_INVALID_ID) {
        csr_part_release_ro(pc->st, pc->slot_pids[s]);
        pc->slot_pids[s] = CSR_INVALID_ID;
        pc->ptrs[s] = NULL;
    }
    const void* base = NULL;
    int err = csr_part_acquire_ro(pc->st, pid, &base);
    if (__builtin_expect(err != CSR_OK, 0))
        return err;
    pc->slot_pids[s] = pid;
    pc->ptrs[s] = base;
    *out_base = base;
    *out_off = idx - pi * pc->epp;
    return CSR_OK;
}

static inline void mds_csr_pc_done(mds_csr_pcache_t* pc)
{
    for (uint32_t i = 0u; i <= pc->mask; i++) {
        if (pc->slot_pids[i] != CSR_INVALID_ID) {
            csr_part_release_ro(pc->st, pc->slot_pids[i]);
            pc->slot_pids[i] = CSR_INVALID_ID;
            pc->ptrs[i] = NULL;
        }
    }
}

static inline int mds_csr_pc_row_pair(mds_csr_pcache_t* rpc, uint32_t v, uint64_t max_edges,
    uint32_t* out_a, uint32_t* out_b)
{
    const void* base = NULL;
    uint32_t off = 0u;
    int err = mds_csr_pc_pin(rpc, v, &base, &off);
    if (__builtin_expect(err != CSR_OK, 0))
        return err;
    const uint32_t* rp = mds_csr_u32_ptr(base);
    uint32_t a = rp[off];
    uint32_t b;
    if (__builtin_expect(off + 1u < rpc->epp, 1)) {
        b = rp[off + 1u];
    } else {
        const void* base2 = NULL;
        uint32_t off2 = 0u;
        err = mds_csr_pc_pin(rpc, v + 1u, &base2, &off2);
        if (__builtin_expect(err != CSR_OK, 0))
            return err;
        b = mds_csr_u32_ptr(base2)[off2];
    }
    if (__builtin_expect(b < a || b > max_edges, 0))
        return CSR_ERR_CORRUPT;
    *out_a = a;
    *out_b = b;
    return CSR_OK;
}

static void mds_csr_init_dpart(csr_store_t* st, uint32_t pid, void* pbase, uint32_t items, uint32_t used)
{
    csr_dpart_hdr_t* dh = (csr_dpart_hdr_t*)pbase;
    memset(dh, 0, sizeof(*dh));
    dh->magic = CSR_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)CSR_KIND_CSRGRAPH;
    dh->item_count = items;
    dh->used_bytes = used;
    csr_part_set_used(st, pid, used);
}

static int mds_csr_dpart_valid(const csr_store_t* st, uint32_t pid, const void* pbase)
{
    const csr_dpart_hdr_t* dh = (const csr_dpart_hdr_t*)pbase;
    uint32_t psize = csr_store_part_size(st);
    return dh->magic == CSR_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)CSR_KIND_CSRGRAPH
        && dh->used_bytes >= MDS_CSR_HDR_OFF && dh->used_bytes <= psize;
}

static inline int mds_csr_rt_get(const csr_store_t* st, const mds_csr_smeta_t* sm, mds_csr_rt_t* out)
{
    size_t rlen = 0u;
    const uint8_t* rbase = (const uint8_t*)csr_store_routing_ptr_const(st, &rlen);
    if (__builtin_expect(!rbase || rlen < sizeof(mds_csr_rt_hdr_t), 0))
        return CSR_ERR_CORRUPT;
    const mds_csr_rt_hdr_t* h = (const mds_csr_rt_hdr_t*)(const void*)rbase;
    if (__builtin_expect(h->magic != MDS_CSR_RT_MAGIC || h->row_parts != sm->row_parts
            || h->col_parts != sm->col_parts || h->w_parts != sm->w_parts, 0))
        return CSR_ERR_CORRUPT;
    uint64_t tot = (uint64_t)h->row_parts + h->col_parts + h->w_parts;
    if (__builtin_expect(sizeof(mds_csr_rt_hdr_t) + tot * sizeof(uint32_t) > rlen, 0))
        return CSR_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)(const void*)(rbase + sizeof(mds_csr_rt_hdr_t));
    out->hdr = h;
    out->row_pids = pids;
    out->col_pids = pids + sm->row_parts;
    out->w_pids = pids + sm->row_parts + sm->col_parts;
    return CSR_OK;
}

int mds_csr_init(csr_store_t* st, uint32_t nodes, const mds_csr_edge_t* edges, size_t nedges, int directed)
{
    if (!st || nodes > (1u << 26) || (nedges > 0u && !edges))
        return CSR_ERR_INVALID;
    if (!directed && nedges > (size_t)(UINT32_MAX / 2u))
        return CSR_ERR_INVALID;
    mds_csr_smeta_t* sm = (mds_csr_smeta_t*)csr_store_smeta(st);
    if (sm->magic == MDS_CSR_MAGIC)
        return CSR_OK;
    if (csr_store_is_readonly(st))
        return CSR_ERR_RDONLY;

    uint32_t flags = MDS_CSR_FLAG_UNIT_W;
    for (size_t i = 0u; i < nedges; i++) {
        if (edges[i].src >= nodes || edges[i].dst >= nodes || isnan(edges[i].w)
            || (isinf(edges[i].w) && edges[i].w < 0.0))
            return CSR_ERR_INVALID;
        if (edges[i].w != 1.0)
            flags &= ~MDS_CSR_FLAG_UNIT_W;
        if (edges[i].w < 0.0)
            flags |= MDS_CSR_FLAG_NEG_W;
    }
    uint64_t m = directed ? (uint64_t)nedges : (uint64_t)nedges * 2u;
    if (m > UINT32_MAX)
        return CSR_ERR_INVALID;

    uint32_t psize = csr_store_part_size(st);
    if (psize <= MDS_CSR_HDR_OFF + 8u)
        return CSR_ERR_INVALID;
    uint32_t row_epp = (psize - MDS_CSR_HDR_OFF) >> 2;
    uint32_t col_epp = row_epp;
    uint32_t w_epp = (psize - MDS_CSR_HDR_OFF) >> 3;
    if (row_epp == 0u || w_epp == 0u)
        return CSR_ERR_INVALID;

    uint32_t* row = (uint32_t*)calloc((size_t)nodes + 1u, sizeof(uint32_t));
    uint32_t* cur = (uint32_t*)malloc(((size_t)nodes + 1u) * sizeof(uint32_t));
    uint32_t* col = (uint32_t*)malloc((m ? (size_t)m : 1u) * sizeof(uint32_t));
    double* w = ((flags & MDS_CSR_FLAG_UNIT_W) == 0u && m > 0u) ? (double*)malloc((size_t)m * sizeof(double)) : NULL;
    if (!row || !cur || !col || ((flags & MDS_CSR_FLAG_UNIT_W) == 0u && m > 0u && !w)) {
        free(row);
        free(cur);
        free(col);
        free(w);
        return CSR_ERR_OOM;
    }

    for (size_t i = 0u; i < nedges; i++) {
        row[edges[i].src + 1u]++;
        if (!directed)
            row[edges[i].dst + 1u]++;
    }
    for (uint32_t i = 0u; i < nodes; i++)
        row[i + 1u] += row[i];
    memcpy(cur, row, ((size_t)nodes + 1u) * sizeof(uint32_t));
    for (size_t i = 0u; i < nedges; i++) {
        uint32_t p = cur[edges[i].src]++;
        col[p] = edges[i].dst;
        if (w)
            w[p] = edges[i].w;
        if (!directed) {
            p = cur[edges[i].dst]++;
            col[p] = edges[i].src;
            if (w)
                w[p] = edges[i].w;
        }
    }
    free(cur);

    uint64_t row_len = (uint64_t)nodes + 1u;
    uint64_t rp64 = (row_len + row_epp - 1u) / row_epp;
    uint64_t cp64 = m ? ((m + col_epp - 1u) / col_epp) : 0u;
    uint64_t wp64 = (w && m) ? ((m + w_epp - 1u) / w_epp) : 0u;
    uint64_t tot64 = rp64 + cp64 + wp64;
    if (tot64 > (1u << 24)) {
        free(row);
        free(col);
        free(w);
        return CSR_ERR_FULL;
    }
    uint32_t row_parts = (uint32_t)rp64;
    uint32_t col_parts = (uint32_t)cp64;
    uint32_t w_parts = (uint32_t)wp64;
    uint32_t total_parts = (uint32_t)tot64;

    uint32_t* alloc_pids = total_parts ? (uint32_t*)calloc((size_t)total_parts, sizeof(uint32_t)) : NULL;
    if (total_parts && !alloc_pids) {
        free(row);
        free(col);
        free(w);
        return CSR_ERR_OOM;
    }
    uint32_t alloc_cnt = 0u;
    int rc = CSR_OK;
    for (uint32_t i = 0u; i < total_parts; i++) {
        uint32_t pid = CSR_INVALID_ID;
        rc = csr_part_alloc(st, CSR_PART_ACTIVE, &pid);
        if (rc != CSR_OK)
            goto fail_parts;
        alloc_pids[alloc_cnt++] = pid;
    }

    size_t rbytes = sizeof(mds_csr_rt_hdr_t) + (size_t)total_parts * sizeof(uint32_t);
    rc = csr_store_routing_resize(st, rbytes);
    if (rc != CSR_OK)
        goto fail_parts;

    uint8_t* rbase = (uint8_t*)csr_store_routing_ptr(st, NULL);
    memset(rbase, 0, rbytes);
    mds_csr_rt_hdr_t* rh = (mds_csr_rt_hdr_t*)(void*)rbase;
    rh->magic = MDS_CSR_RT_MAGIC;
    rh->row_parts = row_parts;
    rh->col_parts = col_parts;
    rh->w_parts = w_parts;
    if (total_parts > 0u)
        memcpy(rbase + sizeof(mds_csr_rt_hdr_t), alloc_pids, (size_t)total_parts * sizeof(uint32_t));
    csr_store_mark_routing_dirty(st, 0u, rbytes);

    for (uint32_t p = 0u; alloc_pids && p < row_parts; p++) {
        uint32_t pid = alloc_pids[p];
        uint64_t off = (uint64_t)p * row_epp;
        uint32_t cnt = (off + row_epp <= row_len) ? row_epp : (uint32_t)(row_len - off);
        uint32_t bytes = cnt * (uint32_t)sizeof(uint32_t);
        void* pbase = NULL;
        rc = csr_part_acquire_rw(st, pid, &pbase);
        if (rc != CSR_OK)
            goto fail_parts;
        mds_csr_init_dpart(st, pid, pbase, cnt, MDS_CSR_HDR_OFF + bytes);
        memcpy((uint8_t*)pbase + MDS_CSR_HDR_OFF, row + off, bytes);
        csr_part_release_rw(st, pid, 1);
        rc = csr_part_seal(st, pid);
        if (rc != CSR_OK)
            goto fail_parts;
    }
    for (uint32_t p = 0u; alloc_pids && p < col_parts; p++) {
        uint32_t pid = alloc_pids[row_parts + p];
        uint64_t off = (uint64_t)p * col_epp;
        uint32_t cnt = (off + col_epp <= m) ? col_epp : (uint32_t)(m - off);
        uint32_t bytes = cnt * (uint32_t)sizeof(uint32_t);
        void* pbase = NULL;
        rc = csr_part_acquire_rw(st, pid, &pbase);
        if (rc != CSR_OK)
            goto fail_parts;
        mds_csr_init_dpart(st, pid, pbase, cnt, MDS_CSR_HDR_OFF + bytes);
        memcpy((uint8_t*)pbase + MDS_CSR_HDR_OFF, col + off, bytes);
        csr_part_release_rw(st, pid, 1);
        rc = csr_part_seal(st, pid);
        if (rc != CSR_OK)
            goto fail_parts;
    }
    for (uint32_t p = 0u; alloc_pids && p < w_parts; p++) {
        uint32_t pid = alloc_pids[row_parts + col_parts + p];
        uint64_t off = (uint64_t)p * w_epp;
        uint32_t cnt = (off + w_epp <= m) ? w_epp : (uint32_t)(m - off);
        uint32_t bytes = cnt * (uint32_t)sizeof(double);
        void* pbase = NULL;
        rc = csr_part_acquire_rw(st, pid, &pbase);
        if (rc != CSR_OK)
            goto fail_parts;
        mds_csr_init_dpart(st, pid, pbase, cnt, MDS_CSR_HDR_OFF + bytes);
        memcpy((uint8_t*)pbase + MDS_CSR_HDR_OFF, w + off, bytes);
        csr_part_release_rw(st, pid, 1);
        rc = csr_part_seal(st, pid);
        if (rc != CSR_OK)
            goto fail_parts;
    }

    free(alloc_pids);
    free(row);
    free(col);
    free(w);

    sm = (mds_csr_smeta_t*)csr_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_CSR_MAGIC;
    sm->nodes = nodes;
    sm->directed = directed ? 1u : 0u;
    sm->flags = flags;
    sm->row_parts = row_parts;
    sm->col_parts = col_parts;
    sm->w_parts = w_parts;
    sm->row_epp = row_epp;
    sm->col_epp = col_epp;
    sm->w_epp = w_epp;
    sm->edges = m;
    sm->row_inv = csr_fastdiv32_inv(row_epp);
    sm->col_inv = csr_fastdiv32_inv(col_epp);
    sm->w_inv = csr_fastdiv32_inv(w_epp);
    csr_store_mark_meta_dirty(st);
    return CSR_OK;

fail_parts:
    for (uint32_t k = 0u; k < alloc_cnt; k++)
        (void)csr_part_free(st, alloc_pids[k]);
    free(alloc_pids);
    free(row);
    free(col);
    free(w);
    return rc;
}

int mds_csr_validate_open(csr_store_t* st)
{
    if (!st)
        return CSR_ERR_CORRUPT;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(st);
    if (sm->magic != MDS_CSR_MAGIC || sm->nodes > (1u << 26) || sm->directed > 1u
        || (sm->flags & ~(MDS_CSR_FLAG_UNIT_W | MDS_CSR_FLAG_NEG_W)) != 0u
        || ((sm->flags & MDS_CSR_FLAG_UNIT_W) != 0u && (sm->flags & MDS_CSR_FLAG_NEG_W) != 0u)
        || (sm->edges == 0u && (sm->flags & MDS_CSR_FLAG_NEG_W) != 0u)
        || sm->edges > UINT32_MAX)
        return CSR_ERR_CORRUPT;
    uint32_t psize = csr_store_part_size(st);
    if (psize <= MDS_CSR_HDR_OFF + 8u)
        return CSR_ERR_CORRUPT;
    uint32_t exp_re = (psize - MDS_CSR_HDR_OFF) >> 2;
    uint32_t exp_we = (psize - MDS_CSR_HDR_OFF) >> 3;
    if (exp_re == 0u || exp_we == 0u || sm->row_epp != exp_re || sm->col_epp != exp_re || sm->w_epp != exp_we
        || sm->row_inv != csr_fastdiv32_inv(exp_re) || sm->col_inv != csr_fastdiv32_inv(exp_re)
        || sm->w_inv != csr_fastdiv32_inv(exp_we))
        return CSR_ERR_CORRUPT;
    uint64_t row_len = (uint64_t)sm->nodes + 1u;
    uint64_t exp_rp = (row_len + exp_re - 1u) / exp_re;
    uint64_t exp_cp = sm->edges ? ((sm->edges + exp_re - 1u) / exp_re) : 0u;
    uint64_t exp_wp = ((sm->flags & MDS_CSR_FLAG_UNIT_W) == 0u && sm->edges)
        ? ((sm->edges + exp_we - 1u) / exp_we) : 0u;
    if (sm->row_parts != exp_rp || sm->col_parts != exp_cp || sm->w_parts != exp_wp)
        return CSR_ERR_CORRUPT;

    mds_csr_rt_t rt;
    if (mds_csr_rt_get(st, sm, &rt) != CSR_OK)
        return CSR_ERR_CORRUPT;

    uint64_t tot = exp_rp + exp_cp + exp_wp;
    uint32_t pcnt = csr_store_part_count(st);
    if (tot > pcnt)
        return CSR_ERR_CORRUPT;
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return CSR_ERR_OOM;
    for (uint64_t i = 0u; i < tot; i++) {
        uint32_t pid = rt.row_pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return CSR_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const csr_part_entry_t* pe = csr_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & CSR_PART_FREE) != 0u) {
            free(seen);
            return CSR_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = csr_part_acquire_ro(st, pid, &pbase);
        if (rc != CSR_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_csr_dpart_valid(st, pid, pbase);
        csr_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return CSR_ERR_CORRUPT;
        }
    }
    free(seen);
    return CSR_OK;
}

int mds_csr_degree(csr_store_t* st, uint32_t v, uint32_t* out_deg)
{
    if (!st || !out_deg)
        return CSR_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(st);
    if (v >= sm->nodes) {
        *out_deg = 0u;
        return CSR_OK;
    }
    mds_csr_rt_t rt;
    int err = mds_csr_rt_get(st, sm, &rt);
    if (err != CSR_OK)
        return err;
    mds_csr_rcache_t rrc;
    mds_csr_rc_init(&rrc, st, rt.row_pids, sm->row_parts, sm->row_epp, sm->row_inv);
    uint32_t a = 0u, b = 0u;
    err = mds_csr_read_row_pair(&rrc, v, sm->edges, &a, &b);
    mds_csr_rcache_done(&rrc);
    if (err != CSR_OK)
        return err;
    *out_deg = b - a;
    return CSR_OK;
}

int mds_csr_neighbors(csr_store_t* st, uint32_t v, uint32_t** out_col, double** out_w, uint32_t* out_cnt)
{
    if (!st || !out_cnt)
        return CSR_ERR_INVALID;
    if (out_col)
        *out_col = NULL;
    if (out_w)
        *out_w = NULL;
    *out_cnt = 0u;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(st);
    if (v >= sm->nodes)
        return CSR_OK;
    mds_csr_rt_t rt;
    int err = mds_csr_rt_get(st, sm, &rt);
    if (err != CSR_OK)
        return err;

    mds_csr_rcache_t rrc;
    mds_csr_rc_init(&rrc, st, rt.row_pids, sm->row_parts, sm->row_epp, sm->row_inv);
    uint32_t a = 0u, b = 0u;
    err = mds_csr_read_row_pair(&rrc, v, sm->edges, &a, &b);
    mds_csr_rcache_done(&rrc);
    if (err != CSR_OK)
        return err;

    uint32_t cnt = b - a;
    *out_cnt = cnt;
    if (cnt == 0u)
        return CSR_OK;

    uint32_t* cb = NULL;
    if (out_col) {
        cb = (uint32_t*)malloc((size_t)cnt * sizeof(uint32_t));
        if (!cb)
            return CSR_ERR_OOM;
        mds_csr_rcache_t crc;
        mds_csr_rc_init(&crc, st, rt.col_pids, sm->col_parts, sm->col_epp, sm->col_inv);
        uint32_t done = 0u;
        while (done < cnt) {
            uint32_t coff = 0u;
            err = mds_csr_rcache_pin(&crc, a + done, &coff);
            if (err != CSR_OK) {
                mds_csr_rcache_done(&crc);
                free(cb);
                return err;
            }
            uint32_t chunk = crc.epp - coff;
            if (chunk > cnt - done)
                chunk = cnt - done;
            memcpy(cb + done, mds_csr_u32_ptr(crc.rc.base) + coff, (size_t)chunk * sizeof(uint32_t));
            done += chunk;
        }
        mds_csr_rcache_done(&crc);
    }
    if (out_w) {
        double* wb = (double*)malloc((size_t)cnt * sizeof(double));
        if (!wb) {
            free(cb);
            return CSR_ERR_OOM;
        }
        if ((sm->flags & MDS_CSR_FLAG_UNIT_W) != 0u) {
            for (uint32_t i = 0u; i < cnt; i++)
                wb[i] = 1.0;
        } else {
            mds_csr_rcache_t wrc;
            mds_csr_rc_init(&wrc, st, rt.w_pids, sm->w_parts, sm->w_epp, sm->w_inv);
            uint32_t done = 0u;
            while (done < cnt) {
                uint32_t woff = 0u;
                err = mds_csr_rcache_pin(&wrc, a + done, &woff);
                if (err != CSR_OK) {
                    mds_csr_rcache_done(&wrc);
                    free(wb);
                    free(cb);
                    return err;
                }
                uint32_t chunk = wrc.epp - woff;
                if (chunk > cnt - done)
                    chunk = cnt - done;
                memcpy(wb + done, mds_csr_f64_ptr(wrc.rc.base) + woff, (size_t)chunk * sizeof(double));
                done += chunk;
            }
            mds_csr_rcache_done(&wrc);
        }
        *out_w = wb;
    }
    if (out_col)
        *out_col = cb;
    return CSR_OK;
}

int mds_csr_bfs(csr_store_t* st, uint32_t src, int32_t* out_dist)
{
    if (!st || !out_dist)
        return CSR_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(st);
    if (src >= sm->nodes)
        return CSR_ERR_INVALID;
    mds_csr_rt_t rt;
    int err = mds_csr_rt_get(st, sm, &rt);
    if (err != CSR_OK)
        return err;

    uint32_t n = sm->nodes;
    uint32_t* q = (uint32_t*)malloc((n ? (size_t)n : 1u) * sizeof(uint32_t));
    if (!q)
        return CSR_ERR_OOM;
    for (uint32_t i = 0u; i < n; i++)
        out_dist[i] = -1;

    mds_csr_pcache_t rrc, crc;
    mds_csr_pc_init(&rrc, st, rt.row_pids, sm->row_parts, sm->row_epp, sm->row_inv);
    mds_csr_pc_init(&crc, st, rt.col_pids, sm->col_parts, sm->col_epp, sm->col_inv);
    uint32_t head = 0u, tail = 0u;
    out_dist[src] = 0;
    q[tail++] = src;

    while (head < tail && err == CSR_OK) {
        uint32_t u = q[head++];
        int32_t ndist = out_dist[u] + 1;
        uint32_t a = 0u, b = 0u;
        err = mds_csr_pc_row_pair(&rrc, u, sm->edges, &a, &b);
        if (err != CSR_OK)
            break;
        uint32_t cur = a;
        while (cur < b) {
            const void* cbase = NULL;
            uint32_t coff = 0u;
            err = mds_csr_pc_pin(&crc, cur, &cbase, &coff);
            if (err != CSR_OK)
                break;
            uint32_t chunk = crc.epp - coff;
            if (chunk > b - cur)
                chunk = b - cur;
            const uint32_t* col_p = mds_csr_u32_ptr(cbase) + coff;
            for (uint32_t j = 0u; j < chunk; j++) {
                uint32_t v = col_p[j];
                if (__builtin_expect(v >= n, 0)) {
                    err = CSR_ERR_CORRUPT;
                    break;
                }
                if (out_dist[v] < 0) {
                    out_dist[v] = ndist;
                    q[tail++] = v;
                }
            }
            if (err != CSR_OK)
                break;
            cur += chunk;
        }
    }

    mds_csr_pc_done(&crc);
    mds_csr_pc_done(&rrc);
    free(q);
    return err;
}

typedef struct {
    double d;
    uint32_t v;
    uint32_t pad0;
} mds_dij_item_t;

static inline void mds_dij_push(mds_dij_item_t* h, size_t* hn, mds_dij_item_t it)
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

static inline mds_dij_item_t mds_dij_pop(mds_dij_item_t* h, size_t* hn)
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

int mds_csr_dijkstra(csr_store_t* st, uint32_t src, double* out_dist, int32_t* out_prev)
{
    if (!st || !out_dist)
        return CSR_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(st);
    if (src >= sm->nodes)
        return CSR_ERR_INVALID;
    if ((sm->flags & MDS_CSR_FLAG_NEG_W) != 0u)
        return CSR_ERR_INVALID;
    mds_csr_rt_t rt;
    int err = mds_csr_rt_get(st, sm, &rt);
    if (err != CSR_OK)
        return err;

    size_t hcap = (size_t)sm->edges + 1u;
    mds_dij_item_t* h = (mds_dij_item_t*)malloc(hcap * sizeof(mds_dij_item_t));
    if (!h)
        return CSR_ERR_OOM;

    uint32_t n = sm->nodes;
    for (uint32_t i = 0u; i < n; i++)
        out_dist[i] = (double)INFINITY;
    if (out_prev) {
        for (uint32_t i = 0u; i < n; i++)
            out_prev[i] = -1;
    }

    int unit_w = (sm->flags & MDS_CSR_FLAG_UNIT_W) != 0u;
    mds_csr_pcache_t rrc, crc, wrc;
    mds_csr_pc_init(&rrc, st, rt.row_pids, sm->row_parts, sm->row_epp, sm->row_inv);
    mds_csr_pc_init(&crc, st, rt.col_pids, sm->col_parts, sm->col_epp, sm->col_inv);
    mds_csr_pc_init(&wrc, st, rt.w_pids, sm->w_parts, sm->w_epp, sm->w_inv);
    size_t hn = 0u;
    out_dist[src] = 0.0;
    mds_dij_push(h, &hn, (mds_dij_item_t) { 0.0, src, 0u });

    while (hn > 0u && err == CSR_OK) {
        mds_dij_item_t it = mds_dij_pop(h, &hn);
        if (it.d > out_dist[it.v])
            continue;
        uint32_t a = 0u, b = 0u;
        err = mds_csr_pc_row_pair(&rrc, it.v, sm->edges, &a, &b);
        if (err != CSR_OK)
            break;
        uint32_t cur = a;
        while (cur < b) {
            const void* cbase = NULL;
            uint32_t coff = 0u;
            err = mds_csr_pc_pin(&crc, cur, &cbase, &coff);
            if (err != CSR_OK)
                break;
            uint32_t chunk = crc.epp - coff;
            if (chunk > b - cur)
                chunk = b - cur;
            const uint32_t* col_p = mds_csr_u32_ptr(cbase) + coff;
            if (unit_w) {
                double nd = it.d + 1.0;
                for (uint32_t j = 0u; j < chunk; j++) {
                    uint32_t v = col_p[j];
                    if (__builtin_expect(v >= n, 0)) {
                        err = CSR_ERR_CORRUPT;
                        break;
                    }
                    if (nd < out_dist[v]) {
                        out_dist[v] = nd;
                        if (out_prev)
                            out_prev[v] = (int32_t)it.v;
                        if (__builtin_expect(hn >= hcap, 0)) {
                            err = CSR_ERR_CORRUPT;
                            break;
                        }
                        mds_dij_push(h, &hn, (mds_dij_item_t) { nd, v, 0u });
                    }
                }
            } else {
                const void* wbase = NULL;
                uint32_t woff = 0u;
                err = mds_csr_pc_pin(&wrc, cur, &wbase, &woff);
                if (err != CSR_OK)
                    break;
                uint32_t wchunk = wrc.epp - woff;
                if (wchunk < chunk)
                    chunk = wchunk;
                const double* w_p = mds_csr_f64_ptr(wbase) + woff;
                for (uint32_t j = 0u; j < chunk; j++) {
                    uint32_t v = col_p[j];
                    double wv = w_p[j];
                    if (__builtin_expect(v >= n, 0)) {
                        err = CSR_ERR_CORRUPT;
                        break;
                    }
                    if (__builtin_expect(isnan(wv) || wv < 0.0, 0)) {
                        err = CSR_ERR_INVALID;
                        break;
                    }
                    double nd = it.d + wv;
                    if (nd < out_dist[v]) {
                        out_dist[v] = nd;
                        if (out_prev)
                            out_prev[v] = (int32_t)it.v;
                        if (__builtin_expect(hn >= hcap, 0)) {
                            err = CSR_ERR_CORRUPT;
                            break;
                        }
                        mds_dij_push(h, &hn, (mds_dij_item_t) { nd, v, 0u });
                    }
                }
            }
            if (err != CSR_OK)
                break;
            cur += chunk;
        }
    }

    mds_csr_pc_done(&crc);
    mds_csr_pc_done(&rrc);
    mds_csr_pc_done(&wrc);
    free(h);
    return err;
}

int mds_csr_pagerank(csr_store_t* st, double damping, uint32_t iters, double tol, double* out_rank)
{
    if (!st || !out_rank)
        return CSR_ERR_INVALID;
    if (!(damping >= 0.0 && damping <= 1.0) || !(tol >= 0.0))
        return CSR_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(st);
    uint32_t n = sm->nodes;
    if (n == 0u)
        return CSR_OK;
    mds_csr_rt_t rt;
    int err = mds_csr_rt_get(st, sm, &rt);
    if (err != CSR_OK)
        return err;

    double* next = (double*)malloc((size_t)n * sizeof(double));
    if (!next)
        return CSR_ERR_OOM;

    double inv = 1.0 / (double)n;
    for (uint32_t i = 0u; i < n; i++)
        out_rank[i] = inv;

    mds_csr_pcache_t rrc, crc;
    mds_csr_pc_init(&rrc, st, rt.row_pids, sm->row_parts, sm->row_epp, sm->row_inv);
    mds_csr_pc_init(&crc, st, rt.col_pids, sm->col_parts, sm->col_epp, sm->col_inv);

    for (uint32_t it = 0u; it < iters && err == CSR_OK; it++) {
        double dangling = 0.0;
        double diff = 0.0;
        memset(next, 0, (size_t)n * sizeof(double));
        uint32_t u = 0u;
        while (u < n && err == CSR_OK) {
            const void* rbase = NULL;
            uint32_t roff = 0u;
            err = mds_csr_pc_pin(&rrc, u, &rbase, &roff);
            if (err != CSR_OK)
                break;
            uint32_t rchunk = rrc.epp - roff;
            if (rchunk > n - u)
                rchunk = n - u;
            const uint32_t* rp = mds_csr_u32_ptr(rbase) + roff;
            uint32_t lim_fast = (roff + rchunk < rrc.epp) ? rchunk : (rchunk - 1u);
            for (uint32_t j = 0u; j < rchunk && err == CSR_OK; j++) {
                uint32_t row_a = rp[j];
                uint32_t row_b = 0u;
                if (j < lim_fast) {
                    row_b = rp[j + 1u];
                } else {
                    const void* bbase = NULL;
                    uint32_t boff = 0u;
                    err = mds_csr_pc_pin(&rrc, u + j + 1u, &bbase, &boff);
                    if (err != CSR_OK)
                        break;
                    row_b = mds_csr_u32_ptr(bbase)[boff];
                }
                if (__builtin_expect(row_b < row_a || row_b > sm->edges, 0)) {
                    err = CSR_ERR_CORRUPT;
                    break;
                }
                uint32_t deg = row_b - row_a;
                if (deg == 0u) {
                    dangling += out_rank[u + j];
                } else {
                    double share = out_rank[u + j] / (double)deg;
                    uint32_t cur = row_a;
                    while (cur < row_b) {
                        const void* cbase = NULL;
                        uint32_t coff = 0u;
                        err = mds_csr_pc_pin(&crc, cur, &cbase, &coff);
                        if (err != CSR_OK)
                            break;
                        uint32_t cchunk = crc.epp - coff;
                        if (cchunk > row_b - cur)
                            cchunk = row_b - cur;
                        const uint32_t* cp = mds_csr_u32_ptr(cbase) + coff;
                        for (uint32_t e = 0u; e < cchunk; e++) {
                            uint32_t v = cp[e];
                            if (__builtin_expect(v >= n, 0)) {
                                err = CSR_ERR_CORRUPT;
                                break;
                            }
                            next[v] += share;
                        }
                        if (err != CSR_OK)
                            break;
                        cur += cchunk;
                    }
                }
            }
            u += rchunk;
        }
        if (err != CSR_OK)
            break;
        double base_r = (1.0 - damping) * inv + damping * dangling * inv;
        for (uint32_t i = 0u; i < n; i++) {
            double r = base_r + damping * next[i];
            diff += fabs(r - out_rank[i]);
            out_rank[i] = r;
        }
        if (diff < tol)
            break;
    }

    mds_csr_pc_done(&crc);
    mds_csr_pc_done(&rrc);
    free(next);
    return err;
}

static inline uint32_t mds_csr_uf_find(uint32_t* p, uint32_t x)
{
    while (p[x] != x) {
        p[x] = p[p[x]];
        x = p[x];
    }
    return x;
}

int mds_csr_components(csr_store_t* st, uint32_t* out_labels, uint32_t* out_count)
{
    if (!st || !out_labels || !out_count)
        return CSR_ERR_INVALID;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(st);
    uint32_t n = sm->nodes;
    if (n == 0u) {
        *out_count = 0u;
        return CSR_OK;
    }
    mds_csr_rt_t rt;
    int err = mds_csr_rt_get(st, sm, &rt);
    if (err != CSR_OK)
        return err;

    uint32_t* p = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    if (!p)
        return CSR_ERR_OOM;
    for (uint32_t i = 0u; i < n; i++)
        p[i] = i;

    mds_csr_rcache_t rrc, crc;
    mds_csr_rc_init(&rrc, st, rt.row_pids, sm->row_parts, sm->row_epp, sm->row_inv);
    mds_csr_rc_init(&crc, st, rt.col_pids, sm->col_parts, sm->col_epp, sm->col_inv);

    uint32_t u = 0u;
    while (u < n && err == CSR_OK) {
        uint32_t roff = 0u;
        err = mds_csr_rcache_pin(&rrc, u, &roff);
        if (err != CSR_OK)
            break;
        uint32_t rchunk = rrc.epp - roff;
        if (rchunk > n - u)
            rchunk = n - u;
        const uint32_t* rp = mds_csr_u32_ptr(rrc.rc.base) + roff;
        uint32_t lim_fast = (roff + rchunk < rrc.epp) ? rchunk : (rchunk - 1u);
        for (uint32_t j = 0u; j < rchunk && err == CSR_OK; j++) {
            uint32_t row_a = rp[j];
            uint32_t row_b = 0u;
            if (j < lim_fast) {
                row_b = rp[j + 1u];
            } else {
                uint32_t boff = 0u;
                err = mds_csr_rcache_pin(&rrc, u + j + 1u, &boff);
                if (err != CSR_OK)
                    break;
                row_b = mds_csr_u32_ptr(rrc.rc.base)[boff];
            }
            if (__builtin_expect(row_b < row_a || row_b > sm->edges, 0)) {
                err = CSR_ERR_CORRUPT;
                break;
            }
            uint32_t cur = row_a;
            while (cur < row_b) {
                uint32_t coff = 0u;
                err = mds_csr_rcache_pin(&crc, cur, &coff);
                if (err != CSR_OK)
                    break;
                uint32_t cchunk = crc.epp - coff;
                if (cchunk > row_b - cur)
                    cchunk = row_b - cur;
                const uint32_t* cp = mds_csr_u32_ptr(crc.rc.base) + coff;
                for (uint32_t e = 0u; e < cchunk; e++) {
                    uint32_t v = cp[e];
                    if (__builtin_expect(v >= n, 0)) {
                        err = CSR_ERR_CORRUPT;
                        break;
                    }
                    uint32_t a = mds_csr_uf_find(p, u + j);
                    uint32_t b = mds_csr_uf_find(p, v);
                    if (a != b)
                        p[a < b ? b : a] = a < b ? a : b;
                }
                if (err != CSR_OK)
                    break;
                cur += cchunk;
            }
        }
        u += rchunk;
    }

    mds_csr_rcache_done(&crc);
    mds_csr_rcache_done(&rrc);
    if (err != CSR_OK) {
        free(p);
        return err;
    }

    for (uint32_t i = 0u; i < n; i++)
        out_labels[i] = UINT32_MAX;
    uint32_t k = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t r = mds_csr_uf_find(p, i);
        if (out_labels[r] == UINT32_MAX)
            out_labels[r] = k++;
        out_labels[i] = out_labels[r];
    }
    free(p);
    *out_count = k;
    return CSR_OK;
}
