#include "mds-graph.h"

#include <math.h>
#include <stdlib.h>

#define MDS_GR_RT_MAGIC 0x4D475252u
#define MDS_GR_HDR_OFF 64u

// Meta-resident idx.mds layout: [hdr(16B) | node_pids[node_parts] | chk_pids[chk_parts]]
typedef struct {
    uint32_t magic;
    uint32_t node_parts;
    uint32_t chk_parts;
    uint32_t pad0;
} mds_gr_rt_hdr_t;

_Static_assert(sizeof(mds_gr_rt_hdr_t) == 16, "mds_gr_rt_hdr_t must be 16 bytes");

typedef struct {
    const mds_gr_rt_hdr_t* hdr;
    const uint32_t* node_pids;
    const uint32_t* chk_pids;
} mds_gr_rt_t;

static inline mds_graph_smeta_t* mds_g_sm(gr_store_t* st)
{
    return (mds_graph_smeta_t*)gr_store_smeta(st);
}

static inline const mds_graph_smeta_t* mds_g_sm_const(const gr_store_t* st)
{
    return (const mds_graph_smeta_t*)gr_store_smeta_const(st);
}

static inline int mds_g_rt_get(const gr_store_t* st, const mds_graph_smeta_t* sm, mds_gr_rt_t* out)
{
    size_t rlen = 0u;
    const uint8_t* rbase = (const uint8_t*)gr_store_routing_ptr_const(st, &rlen);
    if (__builtin_expect(!rbase || rlen < sizeof(mds_gr_rt_hdr_t), 0))
        return GR_ERR_CORRUPT;
    const mds_gr_rt_hdr_t* h = (const mds_gr_rt_hdr_t*)(const void*)rbase;
    if (__builtin_expect(h->magic != MDS_GR_RT_MAGIC || h->node_parts != sm->node_parts
            || h->chk_parts != sm->chk_parts, 0))
        return GR_ERR_CORRUPT;
    size_t need = sizeof(mds_gr_rt_hdr_t) + ((size_t)h->node_parts + (size_t)h->chk_parts) * sizeof(uint32_t);
    if (__builtin_expect(need > rlen, 0))
        return GR_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)(const void*)(rbase + sizeof(mds_gr_rt_hdr_t));
    out->hdr = h;
    out->node_pids = pids;
    out->chk_pids = pids + sm->node_parts;
    return GR_OK;
}

static void mds_g_init_dpart(gr_store_t* st, uint32_t pid, void* pbase)
{
    gr_dpart_hdr_t* dh = (gr_dpart_hdr_t*)pbase;
    memset(dh, 0, sizeof(*dh));
    dh->magic = GR_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)GR_KIND_GRAPH;
    dh->used_bytes = MDS_GR_HDR_OFF;
    gr_part_set_used(st, pid, MDS_GR_HDR_OFF);
}

static int mds_g_dpart_valid(const gr_store_t* st, uint32_t pid, const void* pbase)
{
    const gr_dpart_hdr_t* dh = (const gr_dpart_hdr_t*)pbase;
    uint32_t psize = gr_store_part_size(st);
    return dh->magic == GR_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)GR_KIND_GRAPH
        && dh->used_bytes >= MDS_GR_HDR_OFF && dh->used_bytes <= psize;
}

static inline mds_gnode_t* mds_g_node_arr(void* pbase)
{
    return (mds_gnode_t*)(void*)((uint8_t*)pbase + MDS_GR_HDR_OFF);
}

static inline const mds_gnode_t* mds_g_node_arr_const(const void* pbase)
{
    return (const mds_gnode_t*)(const void*)((const uint8_t*)pbase + MDS_GR_HDR_OFF);
}

static inline mds_gchunk_t* mds_g_chk_arr(void* pbase)
{
    return (mds_gchunk_t*)(void*)((uint8_t*)pbase + MDS_GR_HDR_OFF);
}

static inline const mds_gchunk_t* mds_g_chk_arr_const(const void* pbase)
{
    return (const mds_gchunk_t*)(const void*)((const uint8_t*)pbase + MDS_GR_HDR_OFF);
}

static inline uint64_t mds_g_bloom_mask(uint32_t v)
{
    uint64_t h = ((uint64_t)v + 1ull) * 0x9e3779b97f4a7c15ull;
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ull;
    return (1ull << (h >> 58)) | (1ull << ((h >> 52) & 63u));
}

typedef struct {
    gr_store_t* st;
    const void* ptrs[32];
    uint32_t pids[32];
    uint32_t mask;
    uint32_t pad0;
} mds_g_pcache_t;

static inline void mds_g_pc_init(mds_g_pcache_t* pc, gr_store_t* st)
{
    uint32_t psize = gr_store_part_size(st);
    pc->st = st;
    pc->mask = (psize <= 262144u) ? 31u : (psize <= 1048576u) ? 7u : 1u;
    pc->pad0 = 0u;
    for (uint32_t i = 0u; i <= pc->mask; i++) {
        pc->pids[i] = GR_INVALID_ID;
        pc->ptrs[i] = NULL;
    }
}

static inline int mds_g_pc_pin(mds_g_pcache_t* pc, uint32_t pid, const void** out_base)
{
    if (__builtin_expect(pid == GR_INVALID_ID, 0))
        return GR_ERR_CORRUPT;
    uint32_t s = pid & pc->mask;
    if (__builtin_expect(pc->pids[s] == pid && pc->ptrs[s] != NULL, 1)) {
        *out_base = pc->ptrs[s];
        return GR_OK;
    }
    if (pc->pids[s] != GR_INVALID_ID) {
        gr_part_release_ro(pc->st, pc->pids[s]);
        pc->pids[s] = GR_INVALID_ID;
        pc->ptrs[s] = NULL;
    }
    const void* base = NULL;
    int rc = gr_part_acquire_ro(pc->st, pid, &base);
    if (__builtin_expect(rc != GR_OK, 0))
        return rc;
    pc->pids[s] = pid;
    pc->ptrs[s] = base;
    *out_base = base;
    return GR_OK;
}

static inline void mds_g_pc_done(mds_g_pcache_t* pc)
{
    for (uint32_t i = 0u; i <= pc->mask; i++) {
        if (pc->pids[i] != GR_INVALID_ID) {
            gr_part_release_ro(pc->st, pc->pids[i]);
            pc->pids[i] = GR_INVALID_ID;
            pc->ptrs[i] = NULL;
        }
    }
}

static inline int mds_g_node_loc(const mds_graph_smeta_t* sm, uint32_t u, uint32_t* out_pi, uint32_t* out_off)
{
    if (__builtin_expect(sm->node_epp == 0u, 0))
        return GR_ERR_CORRUPT;
    uint32_t pi = gr_fastdiv32_q(u, sm->node_epp, sm->node_inv);
    if (__builtin_expect(pi >= sm->node_parts, 0))
        return GR_ERR_CORRUPT;
    *out_pi = pi;
    *out_off = u - pi * sm->node_epp;
    return GR_OK;
}

static inline int mds_g_chk_loc(const mds_graph_smeta_t* sm, uint32_t cid, uint32_t* out_pi, uint32_t* out_off)
{
    if (__builtin_expect(sm->chk_epp == 0u || (uint64_t)cid >= sm->chk_count, 0))
        return GR_ERR_CORRUPT;
    uint32_t pi = gr_fastdiv32_q(cid, sm->chk_epp, sm->chk_inv);
    if (__builtin_expect(pi >= sm->chk_parts, 0))
        return GR_ERR_CORRUPT;
    *out_pi = pi;
    *out_off = cid - pi * sm->chk_epp;
    return GR_OK;
}

int mds_graph_init(gr_store_t* st, int directed, int weighted)
{
    if (!st)
        return GR_ERR_INVALID;
    mds_graph_smeta_t* sm = mds_g_sm(st);
    if (sm->magic == MDS_GRAPH_MAGIC)
        return GR_OK;
    if (gr_store_is_readonly(st))
        return GR_ERR_RDONLY;

    uint32_t psize = gr_store_part_size(st);
    if (psize <= MDS_GR_HDR_OFF + (uint32_t)sizeof(mds_gchunk_t))
        return GR_ERR_INVALID;
    uint32_t nepp = (psize - MDS_GR_HDR_OFF) / (uint32_t)sizeof(mds_gnode_t);
    uint32_t cepp = (psize - MDS_GR_HDR_OFF) / (uint32_t)sizeof(mds_gchunk_t);
    if (nepp == 0u || cepp == 0u)
        return GR_ERR_INVALID;

    int rc = gr_store_routing_resize(st, sizeof(mds_gr_rt_hdr_t));
    if (rc != GR_OK)
        return rc;
    mds_gr_rt_hdr_t* rh = (mds_gr_rt_hdr_t*)gr_store_routing_ptr(st, NULL);
    memset(rh, 0, sizeof(*rh));
    rh->magic = MDS_GR_RT_MAGIC;
    gr_store_mark_routing_dirty(st, 0u, sizeof(*rh));

    sm = mds_g_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_GRAPH_MAGIC;
    sm->directed = directed ? 1u : 0u;
    sm->weighted = weighted ? 1u : 0u;
    sm->node_epp = nepp;
    sm->chk_epp = cepp;
    sm->node_inv = gr_fastdiv32_inv(nepp);
    sm->chk_inv = gr_fastdiv32_inv(cepp);
    gr_store_mark_meta_dirty(st);
    return GR_OK;
}

int mds_graph_validate_open(gr_store_t* st)
{
    if (!st)
        return GR_ERR_CORRUPT;
    const mds_graph_smeta_t* sm = mds_g_sm_const(st);
    if (sm->magic != MDS_GRAPH_MAGIC || sm->directed > 1u || sm->weighted > 1u
        || sm->node_count > DYN_GRAPH_MAX_NODES)
        return GR_ERR_CORRUPT;
    uint32_t psize = gr_store_part_size(st);
    if (psize <= MDS_GR_HDR_OFF + (uint32_t)sizeof(mds_gchunk_t))
        return GR_ERR_CORRUPT;
    uint32_t exp_ne = (psize - MDS_GR_HDR_OFF) / (uint32_t)sizeof(mds_gnode_t);
    uint32_t exp_ce = (psize - MDS_GR_HDR_OFF) / (uint32_t)sizeof(mds_gchunk_t);
    if (exp_ne == 0u || exp_ce == 0u || sm->node_epp != exp_ne || sm->chk_epp != exp_ce
        || sm->node_inv != gr_fastdiv32_inv(exp_ne) || sm->chk_inv != gr_fastdiv32_inv(exp_ce))
        return GR_ERR_CORRUPT;
    uint64_t exp_np = sm->node_count ? (((uint64_t)sm->node_count + exp_ne - 1u) / exp_ne) : 0u;
    uint64_t exp_cp = sm->chk_count ? ((sm->chk_count + exp_ce - 1u) / exp_ce) : 0u;
    if (sm->node_parts < exp_np || sm->chk_parts < exp_cp || sm->chk_count > UINT32_MAX)
        return GR_ERR_CORRUPT;

    mds_gr_rt_t rt;
    if (mds_g_rt_get(st, sm, &rt) != GR_OK)
        return GR_ERR_CORRUPT;

    uint64_t tot64 = (uint64_t)sm->node_parts + sm->chk_parts;
    uint32_t pcnt = gr_store_part_count(st);
    if (tot64 > pcnt)
        return GR_ERR_CORRUPT;
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return GR_ERR_OOM;
    for (uint64_t i = 0u; i < tot64; i++) {
        uint32_t pid = rt.node_pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return GR_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const gr_part_entry_t* pe = gr_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & GR_PART_FREE) != 0u) {
            free(seen);
            return GR_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = gr_part_acquire_ro(st, pid, &pbase);
        if (rc != GR_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_g_dpart_valid(st, pid, pbase);
        gr_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return GR_ERR_CORRUPT;
        }
    }
    free(seen);
    return GR_OK;
}

static int mds_g_ensure_nodes(gr_store_t* st, uint32_t target_count)
{
    mds_graph_smeta_t* sm = mds_g_sm(st);
    if (target_count > DYN_GRAPH_MAX_NODES)
        return GR_ERR_FULL;
    if (target_count <= sm->node_count)
        return GR_OK;

    uint32_t old_cnt = sm->node_count;
    uint32_t nepp = sm->node_epp;
    uint32_t need_np = (target_count + nepp - 1u) / nepp;
    if (need_np > sm->node_parts) {
        uint32_t old_np = sm->node_parts;
        uint32_t cp = sm->chk_parts;
        uint32_t add_np = need_np - old_np;
        uint32_t* new_pids = (uint32_t*)calloc((size_t)add_np, sizeof(uint32_t));
        if (!new_pids)
            return GR_ERR_OOM;
        uint32_t alloc_n = 0u;
        int rc = GR_OK;
        for (uint32_t k = 0u; k < add_np; k++) {
            uint32_t pid = GR_INVALID_ID;
            rc = gr_part_alloc(st, GR_PART_ACTIVE, &pid);
            if (rc != GR_OK)
                break;
            void* pbase = NULL;
            rc = gr_part_acquire_rw(st, pid, &pbase);
            if (rc != GR_OK) {
                (void)gr_part_free(st, pid);
                break;
            }
            // Demand-paged: only touch 64B header (fresh mmap pages are already zero => deg == 0!)
            mds_g_init_dpart(st, pid, pbase);
            gr_part_release_rw(st, pid, 1);
            new_pids[alloc_n++] = pid;
        }
        size_t need_r = sizeof(mds_gr_rt_hdr_t) + ((size_t)need_np + (size_t)cp) * sizeof(uint32_t);
        if (rc == GR_OK)
            rc = gr_store_routing_resize(st, need_r);
        if (rc != GR_OK) {
            for (uint32_t k = 0u; k < alloc_n; k++)
                (void)gr_part_free(st, new_pids[k]);
            free(new_pids);
            return rc;
        }
        uint8_t* rbase = (uint8_t*)gr_store_routing_ptr(st, NULL);
        mds_gr_rt_hdr_t* rh = (mds_gr_rt_hdr_t*)(void*)rbase;
        uint32_t* rout = (uint32_t*)(void*)(rbase + sizeof(mds_gr_rt_hdr_t));
        if (cp > 0u)
            memmove(rout + need_np, rout + old_np, (size_t)cp * sizeof(uint32_t));
        memcpy(rout + old_np, new_pids, (size_t)add_np * sizeof(uint32_t));
        rh->node_parts = need_np;
        gr_store_mark_routing_dirty(st, 0u, need_r);
        free(new_pids);
        sm = mds_g_sm(st);
        sm->node_parts = need_np;
        gr_store_mark_meta_dirty(st);
    }

    // Advance used_bytes monotonically on covered node partitions without faulting untouched tail!
    mds_gr_rt_t rt;
    int rc = mds_g_rt_get(st, sm, &rt);
    if (rc != GR_OK)
        return rc;
    uint32_t first_pi = old_cnt ? (old_cnt / nepp) : 0u;
    uint32_t last_pi = (target_count - 1u) / nepp;
    for (uint32_t pi = first_pi; pi <= last_pi; pi++) {
        uint32_t part_end = (pi + 1u) * nepp;
        uint32_t used_nodes = (part_end <= target_count) ? nepp : (target_count - pi * nepp);
        uint32_t need_bytes = MDS_GR_HDR_OFF + used_nodes * (uint32_t)sizeof(mds_gnode_t);
        uint32_t pid = rt.node_pids[pi];
        void* pbase = NULL;
        rc = gr_part_acquire_rw(st, pid, &pbase);
        if (rc != GR_OK)
            return rc;
        gr_dpart_hdr_t* dh = (gr_dpart_hdr_t*)pbase;
        if (need_bytes > dh->used_bytes) {
            dh->used_bytes = need_bytes;
            gr_part_set_used(st, pid, need_bytes);
            gr_part_release_rw(st, pid, 1);
        } else {
            gr_part_release_rw(st, pid, 0);
        }
    }
    sm = mds_g_sm(st);
    sm->node_count = target_count;
    gr_store_mark_meta_dirty(st);
    return GR_OK;
}

static int mds_g_alloc_chunk(gr_store_t* st, uint32_t v, double w, uint8_t type, uint32_t* out_cid)
{
    mds_graph_smeta_t* sm = mds_g_sm(st);
    if (sm->chk_count >= (uint64_t)UINT32_MAX - 1u)
        return GR_ERR_FULL;
    uint32_t cid = (uint32_t)sm->chk_count;
    uint32_t cepp = sm->chk_epp;
    uint32_t pi = gr_fastdiv32_q(cid, cepp, sm->chk_inv);
    if (pi >= sm->chk_parts) {
        uint32_t np = sm->node_parts;
        uint32_t cp = sm->chk_parts;
        size_t need_r = sizeof(mds_gr_rt_hdr_t) + ((size_t)np + (size_t)cp + 1u) * sizeof(uint32_t);
        int rc = gr_store_routing_resize(st, need_r);
        if (rc != GR_OK)
            return rc;
        uint32_t pid = GR_INVALID_ID;
        rc = gr_part_alloc(st, GR_PART_ACTIVE, &pid);
        if (rc != GR_OK)
            return rc;
        void* pbase = NULL;
        rc = gr_part_acquire_rw(st, pid, &pbase);
        if (rc != GR_OK) {
            (void)gr_part_free(st, pid);
            return rc;
        }
        mds_g_init_dpart(st, pid, pbase);
        gr_part_release_rw(st, pid, 1);

        uint8_t* rbase = (uint8_t*)gr_store_routing_ptr(st, NULL);
        mds_gr_rt_hdr_t* rh = (mds_gr_rt_hdr_t*)(void*)rbase;
        uint32_t* rout = (uint32_t*)(void*)(rbase + sizeof(mds_gr_rt_hdr_t));
        rout[np + cp] = pid;
        rh->chk_parts = cp + 1u;
        gr_store_mark_routing_dirty(st, 0u, sizeof(mds_gr_rt_hdr_t));
        gr_store_mark_routing_dirty(st, sizeof(mds_gr_rt_hdr_t) + ((size_t)np + cp) * sizeof(uint32_t),
            sizeof(uint32_t));
        sm = mds_g_sm(st);
        sm->chk_parts = cp + 1u;
        gr_store_mark_meta_dirty(st);
    }

    mds_gr_rt_t rt;
    int rc = mds_g_rt_get(st, sm, &rt);
    if (rc != GR_OK)
        return rc;
    uint32_t off = cid - pi * cepp;
    uint32_t pid = rt.chk_pids[pi];
    void* pbase = NULL;
    rc = gr_part_acquire_rw(st, pid, &pbase);
    if (rc != GR_OK)
        return rc;
    mds_gchunk_t* chk = &mds_g_chk_arr(pbase)[off];
    memset(chk, 0, sizeof(*chk));
    chk->w[0] = w;
    chk->to[0] = v;
    chk->type[0] = type;
    chk->next = GR_INVALID_ID;
    chk->count = 1u;
    gr_dpart_hdr_t* dh = (gr_dpart_hdr_t*)pbase;
    uint32_t need_bytes = MDS_GR_HDR_OFF + (off + 1u) * (uint32_t)sizeof(mds_gchunk_t);
    if (need_bytes > dh->used_bytes) {
        dh->used_bytes = need_bytes;
        gr_part_set_used(st, pid, need_bytes);
    }
    gr_part_release_rw(st, pid, 1);

    sm = mds_g_sm(st);
    sm->chk_count = (uint64_t)cid + 1u;
    gr_store_mark_meta_dirty(st);
    *out_cid = cid;
    return GR_OK;
}

static int mds_g_append_arc(gr_store_t* st, uint32_t u, uint32_t v, double w, uint8_t type)
{
    mds_graph_smeta_t* sm = mds_g_sm(st);
    mds_gr_rt_t rt;
    int rc = mds_g_rt_get(st, sm, &rt);
    if (rc != GR_OK)
        return rc;
    uint32_t npi = 0u, noff = 0u;
    rc = mds_g_node_loc(sm, u, &npi, &noff);
    if (rc != GR_OK)
        return rc;
    uint32_t npid = rt.node_pids[npi];
    void* npbase = NULL;
    rc = gr_part_acquire_rw(st, npid, &npbase);
    if (rc != GR_OK)
        return rc;
    mds_gnode_t* gn = &mds_g_node_arr(npbase)[noff];

    // Fast path 1: fits inside the 3 inline edge slots of the 64B node cache line (0 chunk touches!)
    uint64_t bmask = mds_g_bloom_mask(v);
    if (gn->deg < MDS_GRAPH_INL_CAP) {
        uint32_t s = gn->deg++;
        gn->inl_w[s] = w;
        gn->inl_to[s] = v;
        gn->inl_type[s] = type;
        gn->nbr_bloom |= bmask;
        if (s == 0u) {
            gn->head_chk = GR_INVALID_ID;
            gn->tail_chk = GR_INVALID_ID;
        }
        gr_part_release_rw(st, npid, 1);
        sm = mds_g_sm(st);
        sm->arc_count++;
        if (type != 0u)
            sm->typed_count++;
        gr_store_mark_meta_dirty(st);
        return GR_OK;
    }

    uint32_t deg = gn->deg;
    uint32_t tail_cid = (deg == MDS_GRAPH_INL_CAP) ? GR_INVALID_ID : gn->tail_chk;
    gr_part_release_rw(st, npid, 0);

    // Fast path 2: try appending directly into existing tail chunk (31/32 = 97% of overflow edges!)
    int appended = 0;
    if (tail_cid != GR_INVALID_ID) {
        uint32_t cpi = 0u, coff = 0u;
        rc = mds_g_chk_loc(sm, tail_cid, &cpi, &coff);
        if (rc != GR_OK)
            return rc;
        uint32_t cpid = rt.chk_pids[cpi];
        void* cpbase = NULL;
        rc = gr_part_acquire_rw(st, cpid, &cpbase);
        if (rc != GR_OK)
            return rc;
        mds_gchunk_t* chk = &mds_g_chk_arr(cpbase)[coff];
        if (chk->count > MDS_GRAPH_CHK_CAP) {
            gr_part_release_rw(st, cpid, 0);
            return GR_ERR_CORRUPT;
        }
        if (chk->count < MDS_GRAPH_CHK_CAP) {
            uint32_t c = chk->count++;
            chk->w[c] = w;
            chk->to[c] = v;
            chk->type[c] = type;
            gr_part_release_rw(st, cpid, 1);
            appended = 1;
        } else {
            gr_part_release_rw(st, cpid, 0);
        }
    }

    uint32_t new_cid = GR_INVALID_ID;
    if (!appended) {
        rc = mds_g_alloc_chunk(st, v, w, type, &new_cid);
        if (rc != GR_OK)
            return rc;
        sm = mds_g_sm(st);
        rc = mds_g_rt_get(st, sm, &rt);
        if (rc != GR_OK)
            return rc;
        if (tail_cid != GR_INVALID_ID) {
            uint32_t cpi = 0u, coff = 0u;
            rc = mds_g_chk_loc(sm, tail_cid, &cpi, &coff);
            if (rc != GR_OK)
                return rc;
            uint32_t cpid = rt.chk_pids[cpi];
            void* cpbase = NULL;
            rc = gr_part_acquire_rw(st, cpid, &cpbase);
            if (rc != GR_OK)
                return rc;
            mds_g_chk_arr(cpbase)[coff].next = new_cid;
            gr_part_release_rw(st, cpid, 1);
        }
    }

    // Update node degree & chunk head/tail
    sm = mds_g_sm(st);
    rc = mds_g_rt_get(st, sm, &rt);
    if (rc != GR_OK)
        return rc;
    npid = rt.node_pids[npi];
    rc = gr_part_acquire_rw(st, npid, &npbase);
    if (rc != GR_OK)
        return rc;
    gn = &mds_g_node_arr(npbase)[noff];
    if (!appended) {
        if (tail_cid == GR_INVALID_ID)
            gn->head_chk = new_cid;
        gn->tail_chk = new_cid;
    }
    gn->nbr_bloom |= bmask;
    gn->deg++;
    gr_part_release_rw(st, npid, 1);

    sm = mds_g_sm(st);
    sm->arc_count++;
    if (type != 0u)
        sm->typed_count++;
    gr_store_mark_meta_dirty(st);
    return GR_OK;
}

int mds_graph_add_node(gr_store_t* st, uint32_t* out_id)
{
    if (!st || !out_id)
        return GR_ERR_INVALID;
    if (gr_store_is_readonly(st))
        return GR_ERR_RDONLY;
    uint32_t id = mds_g_sm_const(st)->node_count;
    int rc = mds_g_ensure_nodes(st, id + 1u);
    if (rc == GR_OK)
        *out_id = id;
    return rc;
}

int mds_graph_add_edge(gr_store_t* st, uint32_t u, uint32_t v, double w, uint8_t type)
{
    if (!st || u >= DYN_GRAPH_MAX_NODES || v >= DYN_GRAPH_MAX_NODES || !isfinite(w) || type >= DYN_GRAPH_MAX_TYPES)
        return GR_ERR_INVALID;
    if (gr_store_is_readonly(st))
        return GR_ERR_RDONLY;
    uint32_t need = (u > v ? u : v) + 1u;
    int rc = mds_g_ensure_nodes(st, need);
    if (rc != GR_OK)
        return rc;
    const mds_graph_smeta_t* sm = mds_g_sm_const(st);
    double eff_w = sm->weighted ? w : 1.0;
    rc = mds_g_append_arc(st, u, v, eff_w, type);
    if (rc != GR_OK)
        return rc;
    if (!sm->directed && u != v) {
        rc = mds_g_append_arc(st, v, u, eff_w, type);
        if (rc != GR_OK)
            return rc;
    }
    mds_g_sm(st)->edge_count++;
    gr_store_mark_meta_dirty(st);
    return GR_OK;
}

int mds_graph_has_edge(gr_store_t* st, uint32_t u, uint32_t v, int* out_has)
{
    if (!st || !out_has)
        return GR_ERR_INVALID;
    *out_has = 0;
    const mds_graph_smeta_t* sm = mds_g_sm_const(st);
    if (u >= sm->node_count || v >= sm->node_count)
        return GR_OK;
    mds_gr_rt_t rt;
    int rc = mds_g_rt_get(st, sm, &rt);
    if (rc != GR_OK)
        return rc;

    uint32_t npi = 0u, noff = 0u;
    rc = mds_g_node_loc(sm, u, &npi, &noff);
    if (rc != GR_OK)
        return rc;
    const void* npbase = NULL;
    rc = gr_part_acquire_ro(st, rt.node_pids[npi], &npbase);
    if (rc != GR_OK)
        return rc;
    mds_gnode_t gn = mds_g_node_arr_const(npbase)[noff];
    gr_part_release_ro(st, rt.node_pids[npi]);

    if (gn.deg == 0u)
        return GR_OK;
    // O(1) 64-bit per-node Bloom reject directly from the node cache line (0 chunk touches on miss!)
    uint64_t bmask = mds_g_bloom_mask(v);
    if ((gn.nbr_bloom & bmask) != bmask)
        return GR_OK;

    uint32_t n_inl = gn.deg < MDS_GRAPH_INL_CAP ? gn.deg : MDS_GRAPH_INL_CAP;
    for (uint32_t i = 0u; i < n_inl; i++) {
        if (gn.inl_to[i] == v) {
            *out_has = 1;
            return GR_OK;
        }
    }
    if (gn.deg <= MDS_GRAPH_INL_CAP)
        return GR_OK;

    gr_part_rc_t crc;
    gr_part_rc_init(&crc, st);
    uint32_t cur = gn.head_chk;
    uint64_t steps = 0u;
    while (cur != GR_INVALID_ID) {
        if (__builtin_expect(++steps > sm->chk_count, 0)) {
            gr_part_rc_done(&crc);
            return GR_ERR_CORRUPT;
        }
        uint32_t cpi = 0u, coff = 0u;
        rc = mds_g_chk_loc(sm, cur, &cpi, &coff);
        if (rc == GR_OK)
            rc = gr_part_rc_pin(&crc, rt.chk_pids[cpi]);
        if (rc != GR_OK) {
            gr_part_rc_done(&crc);
            return rc;
        }
        const mds_gchunk_t* chk = &mds_g_chk_arr_const(crc.base)[coff];
        uint32_t cnt = chk->count;
        if (__builtin_expect(cnt > MDS_GRAPH_CHK_CAP, 0)) {
            gr_part_rc_done(&crc);
            return GR_ERR_CORRUPT;
        }
        const uint32_t* to = chk->to;
        for (uint32_t i = 0u; i < cnt; i++) {
            if (to[i] == v) {
                gr_part_rc_done(&crc);
                *out_has = 1;
                return GR_OK;
            }
        }
        cur = chk->next;
    }
    gr_part_rc_done(&crc);
    return GR_OK;
}

int mds_graph_neighbors(gr_store_t* st, uint32_t u, uint32_t** out_nbrs, uint32_t* out_n)
{
    if (!st || !out_nbrs || !out_n)
        return GR_ERR_INVALID;
    *out_nbrs = NULL;
    *out_n = 0u;
    const mds_graph_smeta_t* sm = mds_g_sm_const(st);
    if (u >= sm->node_count)
        return GR_ERR_INVALID;
    mds_gr_rt_t rt;
    int rc = mds_g_rt_get(st, sm, &rt);
    if (rc != GR_OK)
        return rc;

    uint32_t npi = 0u, noff = 0u;
    rc = mds_g_node_loc(sm, u, &npi, &noff);
    if (rc != GR_OK)
        return rc;
    const void* npbase = NULL;
    rc = gr_part_acquire_ro(st, rt.node_pids[npi], &npbase);
    if (rc != GR_OK)
        return rc;
    mds_gnode_t gn = mds_g_node_arr_const(npbase)[noff];
    gr_part_release_ro(st, rt.node_pids[npi]);

    if (gn.deg == 0u)
        return GR_OK;
    if (gn.deg > sm->arc_count)
        return GR_ERR_CORRUPT;

    uint32_t* arr = (uint32_t*)malloc((size_t)gn.deg * sizeof(uint32_t));
    if (!arr)
        return GR_ERR_OOM;

    uint32_t n_inl = gn.deg < MDS_GRAPH_INL_CAP ? gn.deg : MDS_GRAPH_INL_CAP;
    memcpy(arr, gn.inl_to, (size_t)n_inl * sizeof(uint32_t));
    uint32_t k = n_inl;

    if (gn.deg > MDS_GRAPH_INL_CAP) {
        gr_part_rc_t crc;
        gr_part_rc_init(&crc, st);
        uint32_t cur = gn.head_chk;
        uint64_t steps = 0u;
        while (cur != GR_INVALID_ID && k < gn.deg) {
            if (++steps > sm->chk_count) {
                gr_part_rc_done(&crc);
                free(arr);
                return GR_ERR_CORRUPT;
            }
            uint32_t cpi = 0u, coff = 0u;
            rc = mds_g_chk_loc(sm, cur, &cpi, &coff);
            if (rc == GR_OK)
                rc = gr_part_rc_pin(&crc, rt.chk_pids[cpi]);
            if (rc != GR_OK) {
                gr_part_rc_done(&crc);
                free(arr);
                return rc;
            }
            const mds_gchunk_t* chk = &mds_g_chk_arr_const(crc.base)[coff];
            uint32_t cnt = chk->count;
            if (cnt > MDS_GRAPH_CHK_CAP || k + cnt > gn.deg) {
                gr_part_rc_done(&crc);
                free(arr);
                return GR_ERR_CORRUPT;
            }
            if (cnt > 0u)
                memcpy(arr + k, chk->to, (size_t)cnt * sizeof(uint32_t));
            k += cnt;
            cur = chk->next;
        }
        gr_part_rc_done(&crc);
        if (k != gn.deg || cur != GR_INVALID_ID) {
            free(arr);
            return GR_ERR_CORRUPT;
        }
    }
    *out_nbrs = arr;
    *out_n = k;
    return GR_OK;
}

int mds_graph_compact(gr_store_t* st)
{
    if (!st)
        return GR_ERR_INVALID;
    if (gr_store_is_readonly(st))
        return GR_ERR_RDONLY;
    const mds_graph_smeta_t* sm = mds_g_sm_const(st);
    if (sm->magic != MDS_GRAPH_MAGIC)
        return GR_ERR_CORRUPT;
    if (sm->chk_count == 0u || sm->node_count == 0u)
        return GR_OK;

    mds_gr_rt_t rt;
    int rc = mds_g_rt_get(st, sm, &rt);
    if (rc != GR_OK)
        return rc;

    uint32_t n = sm->node_count;
    uint32_t nepp = sm->node_epp;
    uint32_t cepp = sm->chk_epp;
    uint32_t old_cp = sm->chk_parts;
    uint32_t* old_cpids = old_cp ? (uint32_t*)malloc((size_t)old_cp * sizeof(uint32_t)) : NULL;
    if (old_cp && !old_cpids)
        return GR_ERR_OOM;
    if (old_cp)
        memcpy(old_cpids, rt.chk_pids, (size_t)old_cp * sizeof(uint32_t));

    // Pass 1: count exact packed chunks needed in vertex order
    uint64_t new_chk_tot64 = 0u;
    gr_part_rc_t nrc;
    gr_part_rc_init(&nrc, st);
    for (uint32_t u = 0u; u < n; u++) {
        uint32_t npi = 0u, noff = 0u;
        rc = mds_g_node_loc(sm, u, &npi, &noff);
        if (rc == GR_OK)
            rc = gr_part_rc_pin(&nrc, rt.node_pids[npi]);
        if (rc != GR_OK) {
            gr_part_rc_done(&nrc);
            free(old_cpids);
            return rc;
        }
        uint32_t deg = mds_g_node_arr_const(nrc.base)[noff].deg;
        if (deg > MDS_GRAPH_INL_CAP) {
            uint32_t ov = deg - MDS_GRAPH_INL_CAP;
            new_chk_tot64 += (ov + MDS_GRAPH_CHK_CAP - 1u) / MDS_GRAPH_CHK_CAP;
        }
    }
    if (new_chk_tot64 > (uint64_t)UINT32_MAX - 1u) {
        gr_part_rc_done(&nrc);
        free(old_cpids);
        return GR_ERR_FULL;
    }
    uint32_t new_chk_tot = (uint32_t)new_chk_tot64;
    if (new_chk_tot == 0u) {
        gr_part_rc_done(&nrc);
        free(old_cpids);
        return GR_OK;
    }

    uint64_t new_cp64 = ((uint64_t)new_chk_tot + cepp - 1u) / cepp;
    if (new_cp64 > UINT32_MAX) {
        gr_part_rc_done(&nrc);
        free(old_cpids);
        return GR_ERR_FULL;
    }
    uint32_t new_cp = (uint32_t)new_cp64;
    mds_gchunk_t* packed = (mds_gchunk_t*)calloc((size_t)new_chk_tot, sizeof(mds_gchunk_t));
    uint32_t* new_heads = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    uint32_t* new_tails = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    uint32_t* old_heads = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    uint32_t* old_tails = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    if (!packed || !new_heads || !new_tails || !old_heads || !old_tails) {
        gr_part_rc_done(&nrc);
        free(packed);
        free(new_heads);
        free(new_tails);
        free(old_heads);
        free(old_tails);
        free(old_cpids);
        return GR_ERR_OOM;
    }

    // Pass 2: densely pack every vertex's overflow edges into contiguous 8-edge chunks
    gr_part_rc_t crc;
    gr_part_rc_init(&crc, st);
    uint32_t out_cid = 0u;
    for (uint32_t u = 0u; u < n && rc == GR_OK; u++) {
        uint32_t npi = 0u, noff = 0u;
        rc = mds_g_node_loc(sm, u, &npi, &noff);
        if (rc == GR_OK)
            rc = gr_part_rc_pin(&nrc, rt.node_pids[npi]);
        if (rc != GR_OK)
            break;
        mds_gnode_t gn = mds_g_node_arr_const(nrc.base)[noff];
        old_heads[u] = gn.head_chk;
        old_tails[u] = gn.tail_chk;
        if (gn.deg <= MDS_GRAPH_INL_CAP) {
            new_heads[u] = GR_INVALID_ID;
            new_tails[u] = GR_INVALID_ID;
            continue;
        }
        uint32_t exp_ov = gn.deg - MDS_GRAPH_INL_CAP;
        uint32_t copied_ov = 0u;
        uint32_t first_cid = out_cid;
        uint32_t cur_out = out_cid++;
        if (cur_out >= new_chk_tot) {
            rc = GR_ERR_CORRUPT;
            break;
        }
        packed[cur_out].next = GR_INVALID_ID;
        packed[cur_out].count = 0u;

        uint32_t cur = gn.head_chk;
        uint64_t steps = 0u;
        while (cur != GR_INVALID_ID && rc == GR_OK) {
            if (++steps > sm->chk_count) {
                rc = GR_ERR_CORRUPT;
                break;
            }
            uint32_t cpi = 0u, coff = 0u;
            rc = mds_g_chk_loc(sm, cur, &cpi, &coff);
            if (rc == GR_OK)
                rc = gr_part_rc_pin(&crc, rt.chk_pids[cpi]);
            if (rc != GR_OK)
                break;
            const mds_gchunk_t* src = &mds_g_chk_arr_const(crc.base)[coff];
            uint32_t cnt = src->count;
            if (cnt > MDS_GRAPH_CHK_CAP || (uint64_t)copied_ov + cnt > exp_ov) {
                rc = GR_ERR_CORRUPT;
                break;
            }
            for (uint32_t i = 0u; i < cnt; i++) {
                if (packed[cur_out].count == MDS_GRAPH_CHK_CAP) {
                    if (out_cid >= new_chk_tot) {
                        rc = GR_ERR_CORRUPT;
                        break;
                    }
                    packed[cur_out].next = out_cid;
                    cur_out = out_cid++;
                    packed[cur_out].next = GR_INVALID_ID;
                    packed[cur_out].count = 0u;
                }
                uint32_t dst_i = packed[cur_out].count++;
                packed[cur_out].w[dst_i] = src->w[i];
                packed[cur_out].to[dst_i] = src->to[i];
                packed[cur_out].type[dst_i] = src->type[i];
            }
            copied_ov += cnt;
            cur = src->next;
        }
        if (rc == GR_OK && copied_ov != exp_ov)
            rc = GR_ERR_CORRUPT;
        new_heads[u] = first_cid;
        new_tails[u] = cur_out;
    }
    gr_part_rc_done(&crc);
    gr_part_rc_done(&nrc);
    if (rc == GR_OK && out_cid != new_chk_tot)
        rc = GR_ERR_CORRUPT;

    if (rc != GR_OK) {
        free(packed);
        free(new_heads);
        free(new_tails);
        free(old_heads);
        free(old_tails);
        free(old_cpids);
        return rc;
    }

    // Allocate & populate fresh chunk partitions BEFORE mutating routing or nodes
    uint32_t* new_cpids = (uint32_t*)calloc((size_t)new_cp, sizeof(uint32_t));
    if (!new_cpids) {
        free(packed);
        free(new_heads);
        free(new_tails);
        free(old_heads);
        free(old_tails);
        free(old_cpids);
        return GR_ERR_OOM;
    }
    uint32_t alloc_cnt = 0u;
    for (uint32_t p = 0u; p < new_cp; p++) {
        uint32_t pid = GR_INVALID_ID;
        rc = gr_part_alloc(st, GR_PART_ACTIVE, &pid);
        if (rc != GR_OK)
            break;
        new_cpids[alloc_cnt++] = pid;
        uint32_t off = p * cepp;
        if (off >= out_cid) {
            rc = GR_ERR_CORRUPT;
            break;
        }
        uint32_t cnt = (out_cid - off >= cepp) ? cepp : (out_cid - off);
        void* pbase = NULL;
        rc = gr_part_acquire_rw(st, pid, &pbase);
        if (rc != GR_OK)
            break;
        mds_g_init_dpart(st, pid, pbase);
        memcpy(mds_g_chk_arr(pbase), packed + off, (size_t)cnt * sizeof(mds_gchunk_t));
        gr_dpart_hdr_t* dh = (gr_dpart_hdr_t*)pbase;
        dh->used_bytes = MDS_GR_HDR_OFF + cnt * (uint32_t)sizeof(mds_gchunk_t);
        gr_part_set_used(st, pid, dh->used_bytes);
        gr_part_release_rw(st, pid, 1);
    }
    free(packed);

    uint32_t np = mds_g_sm_const(st)->node_parts;
    size_t need_r = sizeof(mds_gr_rt_hdr_t) + ((size_t)np + (size_t)new_cp) * sizeof(uint32_t);
    if (rc == GR_OK)
        rc = gr_store_routing_resize(st, need_r);
    if (rc != GR_OK) {
        for (uint32_t k = 0u; k < alloc_cnt; k++)
            (void)gr_part_free(st, new_cpids[k]);
        free(new_cpids);
        free(new_heads);
        free(new_tails);
        free(old_heads);
        free(old_tails);
        free(old_cpids);
        return rc;
    }

    // Update node head/tail pointers per partition (rollback modified partitions on error)
    uint8_t* rbase = (uint8_t*)gr_store_routing_ptr(st, NULL);
    const uint32_t* npids = (const uint32_t*)(const void*)(rbase + sizeof(mds_gr_rt_hdr_t));
    uint32_t updated_np = 0u;
    for (uint32_t npi = 0u; npi < np; npi++) {
        uint32_t base_u = npi * nepp;
        if (base_u >= n)
            break;
        uint32_t cnt = (base_u + nepp <= n) ? nepp : (n - base_u);
        void* npbase = NULL;
        rc = gr_part_acquire_rw(st, npids[npi], &npbase);
        if (rc != GR_OK)
            break;
        mds_gnode_t* arr = mds_g_node_arr(npbase);
        for (uint32_t i = 0u; i < cnt; i++) {
            uint32_t u = base_u + i;
            if (arr[i].deg > MDS_GRAPH_INL_CAP) {
                arr[i].head_chk = new_heads[u];
                arr[i].tail_chk = new_tails[u];
            }
        }
        gr_part_release_rw(st, npids[npi], 1);
        updated_np = npi + 1u;
    }
    if (rc != GR_OK) {
        for (uint32_t npi = 0u; npi < updated_np; npi++) {
            uint32_t base_u = npi * nepp;
            uint32_t cnt = (base_u + nepp <= n) ? nepp : (n - base_u);
            void* npbase = NULL;
            if (gr_part_acquire_rw(st, npids[npi], &npbase) == GR_OK) {
                mds_gnode_t* arr = mds_g_node_arr(npbase);
                for (uint32_t i = 0u; i < cnt; i++) {
                    uint32_t u = base_u + i;
                    if (arr[i].deg > MDS_GRAPH_INL_CAP) {
                        arr[i].head_chk = old_heads[u];
                        arr[i].tail_chk = old_tails[u];
                    }
                }
                gr_part_release_rw(st, npids[npi], 1);
            }
        }
        for (uint32_t k = 0u; k < alloc_cnt; k++)
            (void)gr_part_free(st, new_cpids[k]);
        free(new_heads);
        free(new_tails);
        free(old_heads);
        free(old_tails);
        free(new_cpids);
        free(old_cpids);
        return rc;
    }
    free(new_heads);
    free(new_tails);
    free(old_heads);
    free(old_tails);

    rbase = (uint8_t*)gr_store_routing_ptr(st, NULL);
    mds_gr_rt_hdr_t* rh = (mds_gr_rt_hdr_t*)(void*)rbase;
    uint32_t* rout = (uint32_t*)(void*)(rbase + sizeof(mds_gr_rt_hdr_t));
    memcpy(rout + np, new_cpids, (size_t)new_cp * sizeof(uint32_t));
    rh->chk_parts = new_cp;
    gr_store_mark_routing_dirty(st, 0u, need_r);

    mds_graph_smeta_t* smw = mds_g_sm(st);
    smw->chk_parts = new_cp;
    smw->chk_count = out_cid;
    gr_store_mark_meta_dirty(st);

    for (uint32_t i = 0u; i < old_cp; i++)
        (void)gr_part_free(st, old_cpids[i]);
    free(new_cpids);
    free(old_cpids);
    return GR_OK;
}

int mds_graph_to_csr(gr_store_t* st, uint32_t type_mask, int with_weights,
    dyn_gk_csr_t* out_csr, uint8_t** out_types)
{
    if (!st || !out_csr)
        return GR_ERR_INVALID;
    memset(out_csr, 0, sizeof(*out_csr));
    if (out_types)
        *out_types = NULL;

    const mds_graph_smeta_t* sm = mds_g_sm_const(st);
    mds_gr_rt_t rt;
    int rc = mds_g_rt_get(st, sm, &rt);
    if (rc != GR_OK)
        return rc;

    uint32_t n = sm->node_count;
    uint64_t m = 0u;
    uint32_t* degs = (uint32_t*)calloc((size_t)(n ? n : 1u), sizeof(uint32_t));
    if (!degs)
        return GR_ERR_OOM;

    uint32_t nepp = sm->node_epp;
    gr_part_rc_t nrc;
    mds_g_pcache_t cpc;
    gr_part_rc_init(&nrc, st);
    mds_g_pc_init(&cpc, st);

    for (uint32_t npi = 0u; npi < sm->node_parts; npi++) {
        uint32_t base_u = npi * nepp;
        if (base_u >= n)
            break;
        uint32_t cnt_u = (base_u + nepp <= n) ? nepp : (n - base_u);
        rc = gr_part_rc_pin(&nrc, rt.node_pids[npi]);
        if (rc != GR_OK)
            goto fail_degs;
        const mds_gnode_t* narr = mds_g_node_arr_const(nrc.base);
        if (type_mask == DYN_GRAPH_ALL_TYPES) {
            for (uint32_t i = 0u; i < cnt_u; i++) {
                uint32_t d = narr[i].deg;
                degs[base_u + i] = d;
                m += d;
            }
        } else {
            for (uint32_t i = 0u; i < cnt_u; i++) {
                const mds_gnode_t* gn = &narr[i];
                uint32_t keep = 0u;
                uint32_t n_inl = gn->deg < MDS_GRAPH_INL_CAP ? gn->deg : MDS_GRAPH_INL_CAP;
                for (uint32_t s = 0u; s < n_inl; s++) {
                    if (gn->inl_type[s] < DYN_GRAPH_MAX_TYPES && (type_mask & (1u << gn->inl_type[s])) != 0u)
                        keep++;
                }
                if (gn->deg > MDS_GRAPH_INL_CAP) {
                    uint32_t cur = gn->head_chk;
                    uint64_t steps = 0u;
                    while (cur != GR_INVALID_ID) {
                        if (++steps > sm->chk_count) {
                            rc = GR_ERR_CORRUPT;
                            goto fail_degs;
                        }
                        uint32_t cpi = 0u, coff = 0u;
                        const void* cbase = NULL;
                        rc = mds_g_chk_loc(sm, cur, &cpi, &coff);
                        if (rc == GR_OK)
                            rc = mds_g_pc_pin(&cpc, rt.chk_pids[cpi], &cbase);
                        if (rc != GR_OK)
                            goto fail_degs;
                        const mds_gchunk_t* chk = &mds_g_chk_arr_const(cbase)[coff];
                        if (chk->count > MDS_GRAPH_CHK_CAP) {
                            rc = GR_ERR_CORRUPT;
                            goto fail_degs;
                        }
                        for (uint32_t s = 0u; s < chk->count; s++) {
                            if (chk->type[s] < DYN_GRAPH_MAX_TYPES && (type_mask & (1u << chk->type[s])) != 0u)
                                keep++;
                        }
                        cur = chk->next;
                    }
                }
                degs[base_u + i] = keep;
                m += keep;
            }
        }
    }

    if (m > (uint64_t)INT32_MAX || n > (uint32_t)INT32_MAX) {
        rc = GR_ERR_FULL;
        goto fail_degs;
    }
    if (dyn_gk_csr_alloc(out_csr, n, m, with_weights) < 0) {
        rc = GR_ERR_OOM;
        goto fail_degs;
    }
    uint8_t* types = NULL;
    if (out_types && sm->typed_count > 0u) {
        types = (uint8_t*)malloc(m ? (size_t)m : 1u);
        if (!types) {
            dyn_gk_csr_free(out_csr);
            rc = GR_ERR_OOM;
            goto fail_degs;
        }
    }

    out_csr->off[0] = 0u;
    for (uint32_t u = 0u; u < n; u++)
        out_csr->off[u + 1u] = out_csr->off[u] + degs[u];
    free(degs);
    degs = NULL;

    for (uint32_t npi = 0u; npi < sm->node_parts; npi++) {
        uint32_t base_u = npi * nepp;
        if (base_u >= n)
            break;
        uint32_t cnt_u = (base_u + nepp <= n) ? nepp : (n - base_u);
        rc = gr_part_rc_pin(&nrc, rt.node_pids[npi]);
        if (rc != GR_OK)
            goto fail_csr;
        const mds_gnode_t* narr = mds_g_node_arr_const(nrc.base);
        for (uint32_t i = 0u; i < cnt_u; i++) {
            uint32_t u = base_u + i;
            const mds_gnode_t* gn = &narr[i];
            uint32_t pos = out_csr->off[u];
            uint32_t lim = out_csr->off[u + 1u];
            uint32_t n_inl = gn->deg < MDS_GRAPH_INL_CAP ? gn->deg : MDS_GRAPH_INL_CAP;
            for (uint32_t s = 0u; s < n_inl; s++) {
                uint8_t tp = gn->inl_type[s];
                if (type_mask == DYN_GRAPH_ALL_TYPES
                    || (tp < DYN_GRAPH_MAX_TYPES && (type_mask & (1u << tp)) != 0u)) {
                    if (pos >= lim || gn->inl_to[s] >= n) {
                        rc = GR_ERR_CORRUPT;
                        goto fail_csr;
                    }
                    out_csr->tgt[pos] = gn->inl_to[s];
                    if (with_weights && out_csr->w)
                        out_csr->w[pos] = gn->inl_w[s];
                    if (types)
                        types[pos] = tp;
                    pos++;
                }
            }
            if (gn->deg <= MDS_GRAPH_INL_CAP) {
                if (pos != lim) {
                    rc = GR_ERR_CORRUPT;
                    goto fail_csr;
                }
                continue;
            }
            uint32_t cur = gn->head_chk;
            uint64_t steps = 0u;
            while (cur != GR_INVALID_ID) {
                if (++steps > sm->chk_count) {
                    rc = GR_ERR_CORRUPT;
                    goto fail_csr;
                }
                uint32_t cpi = 0u, coff = 0u;
                const void* cbase = NULL;
                rc = mds_g_chk_loc(sm, cur, &cpi, &coff);
                if (rc == GR_OK)
                    rc = mds_g_pc_pin(&cpc, rt.chk_pids[cpi], &cbase);
                if (rc != GR_OK)
                    goto fail_csr;
                const mds_gchunk_t* chk = &mds_g_chk_arr_const(cbase)[coff];
                uint32_t c = chk->count;
                if (c > MDS_GRAPH_CHK_CAP) {
                    rc = GR_ERR_CORRUPT;
                    goto fail_csr;
                }
                if (type_mask == DYN_GRAPH_ALL_TYPES) {
                    if (pos + c > lim) {
                        rc = GR_ERR_CORRUPT;
                        goto fail_csr;
                    }
                    for (uint32_t s = 0u; s < c; s++) {
                        if (__builtin_expect(chk->to[s] >= n, 0)) {
                            rc = GR_ERR_CORRUPT;
                            goto fail_csr;
                        }
                    }
                    memcpy(out_csr->tgt + pos, chk->to, (size_t)c * sizeof(uint32_t));
                    if (with_weights && out_csr->w)
                        memcpy(out_csr->w + pos, chk->w, (size_t)c * sizeof(double));
                    if (types)
                        memcpy(types + pos, chk->type, c);
                    pos += c;
                } else {
                    for (uint32_t s = 0u; s < c; s++) {
                        uint8_t tp = chk->type[s];
                        if (tp < DYN_GRAPH_MAX_TYPES && (type_mask & (1u << tp)) != 0u) {
                            if (pos >= lim || chk->to[s] >= n) {
                                rc = GR_ERR_CORRUPT;
                                goto fail_csr;
                            }
                            out_csr->tgt[pos] = chk->to[s];
                            if (with_weights && out_csr->w)
                                out_csr->w[pos] = chk->w[s];
                            if (types)
                                types[pos] = tp;
                            pos++;
                        }
                    }
                }
                cur = chk->next;
            }
            if (pos != lim) {
                rc = GR_ERR_CORRUPT;
                goto fail_csr;
            }
        }
    }

    mds_g_pc_done(&cpc);
    gr_part_rc_done(&nrc);
    if (out_types)
        *out_types = types;
    return GR_OK;

fail_csr:
    free(types);
    dyn_gk_csr_free(out_csr);
fail_degs:
    mds_g_pc_done(&cpc);
    gr_part_rc_done(&nrc);
    free(degs);
    return rc;
}
