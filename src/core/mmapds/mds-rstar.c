#include "mds-rstar.h"

#include <math.h>
#include <stdlib.h>

#define MDS_RS_RT_MAGIC 0x4D525352u
#define MDS_RS_HDR_OFF 64u
#define MDS_RS_CAP (MDS_RSTAR_M + 1u)

// Per-node on-disk SoA header (16 bytes, followed by uint64_t vals[17], double lo[dims*17], double hi[dims*17])
typedef struct {
    uint32_t level;
    uint32_t count;
    uint32_t next_free;
    uint32_t pad0;
} mds_rs_nhdr_t;

_Static_assert(sizeof(mds_rs_nhdr_t) == 16, "mds_rs_nhdr_t must be 16 bytes");

// Meta-resident idx.mds header: [hdr(16B) | root_node_mirror(node_bytes) | pad8 | pids[num_parts]]
typedef struct {
    uint32_t magic;
    uint32_t num_parts;
    uint32_t root_level;
    uint32_t root_count;
} mds_rs_rt_hdr_t;

_Static_assert(sizeof(mds_rs_rt_hdr_t) == 16, "mds_rs_rt_hdr_t must be 16 bytes");

typedef struct {
    double b[2u * MDS_RSTAR_MAX_DIMS];
    uint64_t val;
} mds_rs_entry_t;

// Stack/scratch unpacked node for mutations (splits, reinsertions, removals)
typedef struct {
    uint32_t level;
    uint32_t count;
    uint32_t next_free;
    uint32_t pad0;
    mds_rs_entry_t e[MDS_RS_CAP];
} mds_rs_node_t;

static inline uint32_t mds_rs_calc_node_bytes(uint32_t dims)
{
    return (uint32_t)sizeof(mds_rs_nhdr_t) + MDS_RS_CAP * (uint32_t)sizeof(uint64_t)
        + 2u * dims * MDS_RS_CAP * (uint32_t)sizeof(double);
}

static inline uint32_t mds_rs_pids_off(uint32_t node_bytes)
{
    return ((uint32_t)sizeof(mds_rs_rt_hdr_t) + node_bytes + 7u) & ~7u;
}

static inline mds_rstar_smeta_t* mds_rs_sm(rst_store_t* st)
{
    return (mds_rstar_smeta_t*)rst_store_smeta(st);
}

static inline const mds_rstar_smeta_t* mds_rs_sm_const(const rst_store_t* st)
{
    return (const mds_rstar_smeta_t*)rst_store_smeta_const(st);
}

static inline const uint64_t* mds_rs_raw_vals_const(const uint8_t* raw)
{
    return (const uint64_t*)(const void*)(raw + sizeof(mds_rs_nhdr_t));
}

static inline uint64_t* mds_rs_raw_vals(uint8_t* raw)
{
    return (uint64_t*)(void*)(raw + sizeof(mds_rs_nhdr_t));
}

static inline const double* mds_rs_raw_lo_const(const uint8_t* raw)
{
    return (const double*)(const void*)(raw + sizeof(mds_rs_nhdr_t) + MDS_RS_CAP * sizeof(uint64_t));
}

static inline double* mds_rs_raw_lo(uint8_t* raw)
{
    return (double*)(void*)(raw + sizeof(mds_rs_nhdr_t) + MDS_RS_CAP * sizeof(uint64_t));
}

static inline const double* mds_rs_raw_hi_const(const uint8_t* raw, uint32_t dims)
{
    return mds_rs_raw_lo_const(raw) + (size_t)dims * MDS_RS_CAP;
}

static inline double* mds_rs_raw_hi(uint8_t* raw, uint32_t dims)
{
    return mds_rs_raw_lo(raw) + (size_t)dims * MDS_RS_CAP;
}

static void mds_rs_unpack_node(uint32_t dims, const uint8_t* raw, mds_rs_node_t* out)
{
    const mds_rs_nhdr_t* h = (const mds_rs_nhdr_t*)(const void*)raw;
    out->level = h->level;
    out->count = h->count;
    out->next_free = h->next_free;
    out->pad0 = 0u;
    uint32_t cnt = h->count <= MDS_RS_CAP ? h->count : MDS_RS_CAP;
    const uint64_t* vals = mds_rs_raw_vals_const(raw);
    const double* lo = mds_rs_raw_lo_const(raw);
    const double* hi = mds_rs_raw_hi_const(raw, dims);
    for (uint32_t i = 0u; i < cnt; i++) {
        out->e[i].val = vals[i];
        for (uint32_t d = 0u; d < dims; d++) {
            out->e[i].b[d] = lo[(size_t)d * MDS_RS_CAP + i];
            out->e[i].b[dims + d] = hi[(size_t)d * MDS_RS_CAP + i];
        }
    }
}

static void mds_rs_pack_node(uint32_t dims, uint32_t node_bytes, const mds_rs_node_t* in, uint8_t* raw)
{
    memset(raw, 0, node_bytes);
    mds_rs_nhdr_t* h = (mds_rs_nhdr_t*)(void*)raw;
    h->level = in->level;
    h->count = in->count;
    h->next_free = in->next_free;
    h->pad0 = 0u;
    uint32_t cnt = in->count <= MDS_RS_CAP ? in->count : MDS_RS_CAP;
    uint64_t* vals = mds_rs_raw_vals(raw);
    double* lo = mds_rs_raw_lo(raw);
    double* hi = mds_rs_raw_hi(raw, dims);
    for (uint32_t i = 0u; i < cnt; i++) {
        vals[i] = in->e[i].val;
        for (uint32_t d = 0u; d < dims; d++) {
            lo[(size_t)d * MDS_RS_CAP + i] = in->e[i].b[d];
            hi[(size_t)d * MDS_RS_CAP + i] = in->e[i].b[dims + d];
        }
    }
}

static int mds_rs_meta_ok(const rst_store_t* st, const mds_rstar_smeta_t* sm)
{
    if (__builtin_expect(sm->magic != MDS_RSTAR_MAGIC || sm->dims < 1u || sm->dims > MDS_RSTAR_MAX_DIMS
            || sm->nodes_per_part == 0u || sm->node_bytes != mds_rs_calc_node_bytes(sm->dims), 0))
        return 0;
    size_t rlen = 0u;
    const void* rbase = rst_store_routing_ptr_const(st, &rlen);
    uint32_t poff = mds_rs_pids_off(sm->node_bytes);
    if (__builtin_expect(!rbase || (uint64_t)poff + (uint64_t)sm->num_parts * 4ull > rlen, 0))
        return 0;
    const mds_rs_rt_hdr_t* rh = (const mds_rs_rt_hdr_t*)rbase;
    return rh->magic == MDS_RS_RT_MAGIC && rh->num_parts == sm->num_parts;
}

static inline const uint32_t* mds_rs_pids_const(const rst_store_t* st, const mds_rstar_smeta_t* sm)
{
    const uint8_t* rbase = (const uint8_t*)rst_store_routing_ptr_const(st, NULL);
    return (const uint32_t*)(const void*)(rbase + mds_rs_pids_off(sm->node_bytes));
}

static inline const uint8_t* mds_rs_root_mirror_const(const rst_store_t* st)
{
    const uint8_t* rbase = (const uint8_t*)rst_store_routing_ptr_const(st, NULL);
    return rbase + sizeof(mds_rs_rt_hdr_t);
}

static void mds_rs_sync_root_mirror(rst_store_t* st, const uint8_t* raw_root)
{
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    uint8_t* rbase = (uint8_t*)rst_store_routing_ptr(st, NULL);
    mds_rs_rt_hdr_t* rh = (mds_rs_rt_hdr_t*)(void*)rbase;
    const mds_rs_nhdr_t* nh = (const mds_rs_nhdr_t*)(const void*)raw_root;
    rh->root_level = nh->level;
    rh->root_count = nh->count;
    memcpy(rbase + sizeof(mds_rs_rt_hdr_t), raw_root, sm->node_bytes);
    rst_store_mark_routing_dirty(st, 0u, (size_t)sizeof(mds_rs_rt_hdr_t) + sm->node_bytes);
}

static void mds_rs_recompute_root_box(rst_store_t* st, const uint8_t* raw_root)
{
    mds_rstar_smeta_t* sm = mds_rs_sm(st);
    const mds_rs_nhdr_t* nh = (const mds_rs_nhdr_t*)(const void*)raw_root;
    uint32_t cnt = nh->count;
    uint32_t dims = sm->dims;
    if (cnt == 0u) {
        sm->root_valid = 0u;
        memset(sm->root_lo, 0, sizeof(sm->root_lo));
        memset(sm->root_hi, 0, sizeof(sm->root_hi));
        rst_store_mark_meta_dirty(st);
        return;
    }
    if (cnt > MDS_RS_CAP)
        cnt = MDS_RS_CAP;
    const double* lo = mds_rs_raw_lo_const(raw_root);
    const double* hi = mds_rs_raw_hi_const(raw_root, dims);
    for (uint32_t d = 0u; d < dims; d++) {
        const double* ld = lo + (size_t)d * MDS_RS_CAP;
        const double* hd = hi + (size_t)d * MDS_RS_CAP;
        double mn = ld[0];
        double mx = hd[0];
        for (uint32_t i = 1u; i < cnt; i++) {
            if (ld[i] < mn)
                mn = ld[i];
            if (hd[i] > mx)
                mx = hd[i];
        }
        sm->root_lo[d] = mn;
        sm->root_hi[d] = mx;
    }
    sm->root_valid = 1u;
    rst_store_mark_meta_dirty(st);
}

static void mds_rs_init_dpart(rst_store_t* st, uint32_t pid, void* pbase)
{
    rst_dpart_hdr_t* dh = (rst_dpart_hdr_t*)pbase;
    memset(dh, 0, sizeof(*dh));
    dh->magic = RST_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)RST_KIND_RSTARTREE;
    dh->used_bytes = MDS_RS_HDR_OFF;
    rst_part_set_used(st, pid, MDS_RS_HDR_OFF);
}

static int mds_rs_dpart_valid(const rst_store_t* st, uint32_t pid, const void* pbase)
{
    const rst_dpart_hdr_t* dh = (const rst_dpart_hdr_t*)pbase;
    uint32_t psize = rst_store_part_size(st);
    return dh->magic == RST_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)RST_KIND_RSTARTREE
        && dh->used_bytes >= MDS_RS_HDR_OFF && dh->used_bytes <= psize;
}

static inline int mds_rs_locate(const mds_rstar_smeta_t* sm, uint32_t nid, uint32_t* out_pslot, uint32_t* out_off)
{
    if (__builtin_expect(nid >= sm->node_count || sm->nodes_per_part == 0u, 0))
        return RST_ERR_CORRUPT;
    uint32_t npp = sm->nodes_per_part;
    uint32_t pslot = rst_fastdiv32_q(nid, npp, sm->npp_inv);
    if (__builtin_expect(pslot >= sm->num_parts, 0))
        return RST_ERR_CORRUPT;
    *out_pslot = pslot;
    *out_off = nid - pslot * npp;
    return RST_OK;
}

static int mds_rs_read_node(rst_store_t* st, uint32_t nid, mds_rs_node_t* out)
{
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    uint32_t pslot = 0u, off = 0u;
    int rc = mds_rs_locate(sm, nid, &pslot, &off);
    if (rc != RST_OK)
        return rc;
    uint32_t pid = mds_rs_pids_const(st, sm)[pslot];
    const void* pbase = NULL;
    rc = rst_part_acquire_ro(st, pid, &pbase);
    if (rc != RST_OK)
        return rc;
    const uint8_t* raw = (const uint8_t*)pbase + MDS_RS_HDR_OFF + (size_t)off * sm->node_bytes;
    const mds_rs_nhdr_t* nh = (const mds_rs_nhdr_t*)(const void*)raw;
    if (__builtin_expect(nh->count > MDS_RS_CAP, 0)) {
        rst_part_release_ro(st, pid);
        return RST_ERR_CORRUPT;
    }
    mds_rs_unpack_node(sm->dims, raw, out);
    rst_part_release_ro(st, pid);
    return RST_OK;
}

static int mds_rs_write_node(rst_store_t* st, uint32_t nid, const mds_rs_node_t* in)
{
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    uint32_t pslot = 0u, off = 0u;
    int rc = mds_rs_locate(sm, nid, &pslot, &off);
    if (rc != RST_OK)
        return rc;
    uint32_t pid = mds_rs_pids_const(st, sm)[pslot];
    void* pbase = NULL;
    rc = rst_part_acquire_rw(st, pid, &pbase);
    if (rc != RST_OK)
        return rc;
    uint32_t nb = sm->node_bytes;
    uint8_t* raw = (uint8_t*)pbase + MDS_RS_HDR_OFF + (size_t)off * nb;
    mds_rs_pack_node(sm->dims, nb, in, raw);
    rst_dpart_hdr_t* dh = (rst_dpart_hdr_t*)pbase;
    uint32_t need = MDS_RS_HDR_OFF + (off + 1u) * nb;
    if (need > dh->used_bytes) {
        dh->used_bytes = need;
        rst_part_set_used(st, pid, need);
    }
    if (nid == sm->root_id)
        mds_rs_sync_root_mirror(st, raw);
    rst_part_release_rw(st, pid, 1);
    return RST_OK;
}

static int mds_rs_alloc_node(rst_store_t* st, uint32_t* out_nid)
{
    mds_rstar_smeta_t* sm = mds_rs_sm(st);
    if (sm->free_head != RST_INVALID_ID) {
        uint32_t nid = sm->free_head;
        if (nid >= sm->node_count || nid == sm->root_id)
            return RST_ERR_CORRUPT;
        mds_rs_node_t nd;
        int rc = mds_rs_read_node(st, nid, &nd);
        if (rc != RST_OK)
            return rc;
        uint32_t next_free = nd.next_free;
        if (next_free != RST_INVALID_ID && (next_free >= sm->node_count || next_free == nid))
            return RST_ERR_CORRUPT;
        memset(&nd, 0, sizeof(nd));
        nd.next_free = RST_INVALID_ID;
        rc = mds_rs_write_node(st, nid, &nd);
        if (rc != RST_OK)
            return rc;
        sm = mds_rs_sm(st);
        sm->free_head = next_free;
        rst_store_mark_meta_dirty(st);
        *out_nid = nid;
        return RST_OK;
    }

    if (sm->node_count >= UINT32_MAX - 1u)
        return RST_ERR_FULL;
    uint32_t nid = sm->node_count;
    uint32_t npp = sm->nodes_per_part;
    uint32_t pslot = rst_fastdiv32_q(nid, npp, sm->npp_inv);
    if (pslot >= sm->num_parts) {
        uint32_t new_np = sm->num_parts + 1u;
        uint32_t poff = mds_rs_pids_off(sm->node_bytes);
        int rc = rst_store_routing_resize(st, (size_t)poff + (size_t)new_np * sizeof(uint32_t));
        if (rc != RST_OK)
            return rc;
        uint32_t pid = RST_INVALID_ID;
        rc = rst_part_alloc(st, RST_PART_ACTIVE, &pid);
        if (rc != RST_OK)
            return rc;
        void* pbase = NULL;
        rc = rst_part_acquire_rw(st, pid, &pbase);
        if (rc != RST_OK) {
            (void)rst_part_free(st, pid);
            return rc;
        }
        mds_rs_init_dpart(st, pid, pbase);
        rst_part_release_rw(st, pid, 1);

        sm = mds_rs_sm(st);
        uint8_t* rbase = (uint8_t*)rst_store_routing_ptr(st, NULL);
        mds_rs_rt_hdr_t* rh = (mds_rs_rt_hdr_t*)(void*)rbase;
        uint32_t* pids = (uint32_t*)(void*)(rbase + poff);
        pids[pslot] = pid;
        rh->num_parts = new_np;
        rst_store_mark_routing_dirty(st, 0u, sizeof(mds_rs_rt_hdr_t));
        rst_store_mark_routing_dirty(st, (size_t)poff + (size_t)pslot * sizeof(uint32_t), sizeof(uint32_t));
        sm->num_parts = new_np;
    }
    sm->node_count = nid + 1u;
    mds_rs_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.next_free = RST_INVALID_ID;
    int rc = mds_rs_write_node(st, nid, &nd);
    if (rc != RST_OK) {
        mds_rs_sm(st)->node_count = nid;
        return rc;
    }
    rst_store_mark_meta_dirty(st);
    *out_nid = nid;
    return RST_OK;
}

static void mds_rs_free_node(rst_store_t* st, uint32_t nid)
{
    mds_rstar_smeta_t* sm = mds_rs_sm(st);
    mds_rs_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.next_free = sm->free_head;
    if (mds_rs_write_node(st, nid, &nd) == RST_OK) {
        mds_rs_sm(st)->free_head = nid;
        rst_store_mark_meta_dirty(st);
    }
}

static void mds_rs_box_of(uint32_t dims, const mds_rs_node_t* n, double* b)
{
    for (uint32_t d = 0u; d < dims; d++) {
        b[d] = (double)INFINITY;
        b[dims + d] = -(double)INFINITY;
    }
    for (uint32_t i = 0u; i < n->count; i++) {
        for (uint32_t d = 0u; d < dims; d++) {
            if (n->e[i].b[d] < b[d])
                b[d] = n->e[i].b[d];
            if (n->e[i].b[dims + d] > b[dims + d])
                b[dims + d] = n->e[i].b[dims + d];
        }
    }
}

static inline double mds_rs_area(uint32_t dims, const double* b)
{
    double a = 1.0;
    for (uint32_t d = 0u; d < dims; d++) {
        double ext = b[dims + d] - b[d];
        if (ext <= 0.0)
            return 0.0;
        a *= ext;
    }
    return a;
}

static inline double mds_rs_margin(uint32_t dims, const double* b)
{
    double m = 0.0;
    for (uint32_t d = 0u; d < dims; d++)
        m += b[dims + d] - b[d];
    return m;
}

static inline double mds_rs_overlap(uint32_t dims, const double* a, const double* b)
{
    double o = 1.0;
    for (uint32_t d = 0u; d < dims; d++) {
        double lo = a[d] > b[d] ? a[d] : b[d];
        double hi = a[dims + d] < b[dims + d] ? a[dims + d] : b[dims + d];
        if (hi <= lo)
            return 0.0;
        o *= hi - lo;
    }
    return o;
}

static inline void mds_rs_union(uint32_t dims, double* dst, const double* a, const double* b)
{
    for (uint32_t d = 0u; d < dims; d++) {
        dst[d] = a[d] < b[d] ? a[d] : b[d];
        dst[dims + d] = a[dims + d] > b[dims + d] ? a[dims + d] : b[dims + d];
    }
}

static inline int mds_rs_contains(uint32_t dims, const double* outer, const double* inner)
{
    for (uint32_t d = 0u; d < dims; d++) {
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

static uint32_t mds_rs_choose_raw(uint32_t dims, uint32_t level, uint32_t cnt,
    const double* lo_arr, const double* hi_arr, const double* b)
{
    uint32_t best = 0u;
    double eb[2u * MDS_RSTAR_MAX_DIMS];
    double jb[2u * MDS_RSTAR_MAX_DIMS];
    double bu[2u * MDS_RSTAR_MAX_DIMS];
    if (level == 1u) {
        double best_ov = (double)INFINITY;
        double best_ae = (double)INFINITY;
        double best_a = (double)INFINITY;
        for (uint32_t i = 0u; i < cnt; i++) {
            for (uint32_t d = 0u; d < dims; d++) {
                eb[d] = lo_arr[(size_t)d * MDS_RS_CAP + i];
                eb[dims + d] = hi_arr[(size_t)d * MDS_RS_CAP + i];
            }
            double ov = 0.0;
            double a = mds_rs_area(dims, eb);
            int cont = mds_rs_contains(dims, eb, b);
            double ae = 0.0;
            if (!cont) {
                mds_rs_union(dims, bu, eb, b);
                ae = mds_rs_sub_safe(mds_rs_area(dims, bu), a);
                for (uint32_t j = 0u; j < cnt && ov <= best_ov; j++) {
                    if (j == i)
                        continue;
                    for (uint32_t d = 0u; d < dims; d++) {
                        jb[d] = lo_arr[(size_t)d * MDS_RS_CAP + j];
                        jb[dims + d] = hi_arr[(size_t)d * MDS_RS_CAP + j];
                    }
                    double grown = mds_rs_overlap(dims, bu, jb);
                    if (grown != 0.0)
                        ov += mds_rs_sub_safe(grown, mds_rs_overlap(dims, eb, jb));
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
        for (uint32_t i = 0u; i < cnt; i++) {
            for (uint32_t d = 0u; d < dims; d++) {
                eb[d] = lo_arr[(size_t)d * MDS_RS_CAP + i];
                eb[dims + d] = hi_arr[(size_t)d * MDS_RS_CAP + i];
            }
            double a = mds_rs_area(dims, eb);
            int cont = mds_rs_contains(dims, eb, b);
            double ae = 0.0;
            if (!cont) {
                mds_rs_union(dims, bu, eb, b);
                ae = mds_rs_sub_safe(mds_rs_area(dims, bu), a);
            }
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
    for (uint32_t d = 0u; d < dims; d++) {
        b[d] = (double)INFINITY;
        b[dims + d] = -(double)INFINITY;
    }
    for (uint32_t i = from; i < to; i++) {
        for (uint32_t d = 0u; d < dims; d++) {
            if (e[i].b[d] < b[d])
                b[d] = e[i].b[d];
            if (e[i].b[dims + d] > b[dims + d])
                b[dims + d] = e[i].b[dims + d];
        }
    }
}

static int mds_rs_split(rst_store_t* st, uint32_t dims, mds_rs_node_t* n, uint32_t* out_nid, mds_rs_node_t* out_nn)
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

    for (uint32_t axis = 0u; axis < dims; axis++) {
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
    if (rc != RST_OK)
        return rc;
    memset(out_nn, 0, sizeof(*out_nn));
    out_nn->level = n->level;
    out_nn->count = total - best_k;
    out_nn->next_free = RST_INVALID_ID;
    memcpy(out_nn->e, n->e + best_k, (size_t)out_nn->count * sizeof(mds_rs_entry_t));
    n->count = best_k;
    return RST_OK;
}

static int mds_rs_update_ancestors(rst_store_t* st, uint32_t dims, const uint32_t* path_ids,
    const uint32_t* idx, uint32_t depth, const mds_rs_node_t* child)
{
    mds_rs_node_t cur = *child;
    for (uint32_t i = depth; i-- > 0u;) {
        mds_rs_node_t p;
        int rc = mds_rs_read_node(st, path_ids[i], &p);
        if (rc != RST_OK)
            return rc;
        mds_rs_box_of(dims, &cur, p.e[idx[i]].b);
        rc = mds_rs_write_node(st, path_ids[i], &p);
        if (rc != RST_OK)
            return rc;
        cur = p;
    }
    return RST_OK;
}

static int mds_rs_insert_at(rst_store_t* st, const mds_rs_entry_t* in, uint32_t level, uint8_t* reinserted);

static int mds_rs_overflow(rst_store_t* st, uint32_t dims, uint32_t* path_ids, uint32_t* idx,
    uint32_t depth, uint8_t* reinserted)
{
    for (;;) {
        mds_rs_node_t n;
        int rc = mds_rs_read_node(st, path_ids[depth], &n);
        if (rc != RST_OK)
            return rc;
        if (n.count <= MDS_RSTAR_M)
            break;
        if (depth > 0u && !reinserted[n.level]) {
            double center[MDS_RSTAR_MAX_DIMS];
            double nb[2u * MDS_RSTAR_MAX_DIMS];
            double dist[MDS_RS_CAP];
            mds_rs_entry_t out[MDS_RSTAR_REINSERT];
            uint32_t lv = n.level;
            reinserted[lv] = 1u;
            mds_rs_box_of(dims, &n, nb);
            for (uint32_t d = 0u; d < dims; d++)
                center[d] = nb[d] * 0.5 + nb[dims + d] * 0.5;
            for (uint32_t i = 0u; i < n.count; i++) {
                double s = 0.0;
                double mx = 0.0;
                double diffs[MDS_RSTAR_MAX_DIMS];
                for (uint32_t d = 0u; d < dims; d++) {
                    double ec = n.e[i].b[d] * 0.5 + n.e[i].b[dims + d] * 0.5;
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
                        for (uint32_t d = 0u; d < dims; d++) {
                            double t = diffs[d] * inv;
                            sc += t * t;
                        }
                        dist[i] = mx * sqrt(sc);
                    }
                } else {
                    dist[i] = sqrt(s);
                }
            }
            for (uint32_t j = 0u; j < MDS_RSTAR_REINSERT; j++) {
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
            if (rc != RST_OK)
                return rc;
            rc = mds_rs_update_ancestors(st, dims, path_ids, idx, depth, &n);
            if (rc != RST_OK)
                return rc;
            for (uint32_t j = MDS_RSTAR_REINSERT; j-- > 0u;) {
                rc = mds_rs_insert_at(st, &out[j], lv, reinserted);
                if (rc != RST_OK)
                    return rc;
            }
            return RST_OK;
        }
        uint32_t nn_id = RST_INVALID_ID;
        mds_rs_node_t nn;
        rc = mds_rs_split(st, dims, &n, &nn_id, &nn);
        if (rc != RST_OK)
            return rc;
        rc = mds_rs_write_node(st, path_ids[depth], &n);
        if (rc != RST_OK)
            return rc;
        rc = mds_rs_write_node(st, nn_id, &nn);
        if (rc != RST_OK)
            return rc;

        if (depth == 0u) {
            uint32_t rid = RST_INVALID_ID;
            rc = mds_rs_alloc_node(st, &rid);
            if (rc != RST_OK)
                return rc;
            mds_rs_node_t r;
            memset(&r, 0, sizeof(r));
            r.level = n.level + 1u;
            r.count = 2u;
            r.next_free = RST_INVALID_ID;
            r.e[0].val = path_ids[0];
            mds_rs_box_of(dims, &n, r.e[0].b);
            r.e[1].val = nn_id;
            mds_rs_box_of(dims, &nn, r.e[1].b);
            mds_rstar_smeta_t* sm = mds_rs_sm(st);
            sm->root_id = rid;
            sm->height = r.level + 1u;
            rc = mds_rs_write_node(st, rid, &r);
            if (rc != RST_OK)
                return rc;
            rst_store_mark_meta_dirty(st);
            return RST_OK;
        }
        mds_rs_node_t p;
        rc = mds_rs_read_node(st, path_ids[depth - 1u], &p);
        if (rc != RST_OK)
            return rc;
        mds_rs_box_of(dims, &n, p.e[idx[depth - 1u]].b);
        p.e[p.count].val = nn_id;
        mds_rs_box_of(dims, &nn, p.e[p.count].b);
        p.count++;
        rc = mds_rs_write_node(st, path_ids[depth - 1u], &p);
        if (rc != RST_OK)
            return rc;
        depth--;
        rc = mds_rs_update_ancestors(st, dims, path_ids, idx, depth, &p);
        if (rc != RST_OK)
            return rc;
    }
    return RST_OK;
}

static int mds_rs_insert_at(rst_store_t* st, const mds_rs_entry_t* in, uint32_t level, uint8_t* reinserted)
{
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return RST_ERR_CORRUPT;
    uint32_t dims = sm->dims;
    uint32_t npp = sm->nodes_per_part;
    uint64_t npp_inv = sm->npp_inv;
    uint32_t nb = sm->node_bytes;
    const uint32_t* pids = mds_rs_pids_const(st, sm);
    uint32_t path_ids[64];
    uint32_t idx[64];
    uint32_t depth = 0u;
    uint32_t nid = sm->root_id;
    path_ids[0] = nid;

    uint32_t leaf_cnt = 0u;
    for (;;) {
        if (__builtin_expect(nid >= sm->node_count, 0))
            return RST_ERR_CORRUPT;
        uint32_t pslot = rst_fastdiv32_q(nid, npp, npp_inv);
        if (__builtin_expect(pslot >= sm->num_parts, 0))
            return RST_ERR_CORRUPT;
        uint32_t pid = pids[pslot];
        void* pbase = NULL;
        int rc = rst_part_acquire_rw(st, pid, &pbase);
        if (rc != RST_OK)
            return rc;
        uint32_t off = nid - pslot * npp;
        uint8_t* raw = (uint8_t*)pbase + MDS_RS_HDR_OFF + (size_t)off * nb;
        mds_rs_nhdr_t* nh = (mds_rs_nhdr_t*)(void*)raw;
        if (__builtin_expect(nh->level >= 64u, 0)) {
            rst_part_release_rw(st, pid, 0);
            return RST_ERR_CORRUPT;
        }
        uint64_t* vals = mds_rs_raw_vals(raw);
        double* lo_arr = mds_rs_raw_lo(raw);
        double* hi_arr = mds_rs_raw_hi(raw, dims);
        if (nh->level > level) {
            if (__builtin_expect(depth >= 63u || nh->count == 0u || nh->count > MDS_RSTAR_M, 0)) {
                rst_part_release_rw(st, pid, 0);
                return RST_ERR_CORRUPT;
            }
            uint32_t c = mds_rs_choose_raw(dims, nh->level, nh->count, lo_arr, hi_arr, in->b);
            idx[depth] = c;
            int grew = 0;
            for (uint32_t d = 0u; d < dims; d++) {
                double* lp = &lo_arr[(size_t)d * MDS_RS_CAP + c];
                double* hp = &hi_arr[(size_t)d * MDS_RS_CAP + c];
                if (in->b[d] < *lp) {
                    *lp = in->b[d];
                    grew = 1;
                }
                if (in->b[dims + d] > *hp) {
                    *hp = in->b[dims + d];
                    grew = 1;
                }
            }
            uint32_t next_nid = (uint32_t)vals[c];
            if (grew && nid == sm->root_id)
                mds_rs_sync_root_mirror(st, raw);
            rst_part_release_rw(st, pid, grew);
            nid = next_nid;
            path_ids[++depth] = nid;
            continue;
        }
        if (__builtin_expect(nh->count > MDS_RSTAR_M, 0)) {
            rst_part_release_rw(st, pid, 0);
            return RST_ERR_CORRUPT;
        }
        uint32_t slot = nh->count++;
        vals[slot] = in->val;
        for (uint32_t d = 0u; d < dims; d++) {
            lo_arr[(size_t)d * MDS_RS_CAP + slot] = in->b[d];
            hi_arr[(size_t)d * MDS_RS_CAP + slot] = in->b[dims + d];
        }
        leaf_cnt = nh->count;
        if (nid == sm->root_id)
            mds_rs_sync_root_mirror(st, raw);
        rst_part_release_rw(st, pid, 1);
        break;
    }
    if (leaf_cnt <= MDS_RSTAR_M)
        return RST_OK;
    int ov_rc = mds_rs_overflow(st, dims, path_ids, idx, depth, reinserted);
    if (ov_rc != RST_OK) {
        mds_rs_node_t rb;
        if (mds_rs_read_node(st, path_ids[depth], &rb) == RST_OK && rb.count > MDS_RSTAR_M) {
            rb.count = MDS_RSTAR_M;
            (void)mds_rs_write_node(st, path_ids[depth], &rb);
        }
    }
    return ov_rc;
}

int mds_rstar_init(rst_store_t* st, uint32_t dims)
{
    if (!st || dims < 1u || dims > MDS_RSTAR_MAX_DIMS)
        return RST_ERR_INVALID;
    mds_rstar_smeta_t* sm = mds_rs_sm(st);
    if (sm->magic == MDS_RSTAR_MAGIC)
        return RST_OK;
    if (rst_store_is_readonly(st))
        return RST_ERR_RDONLY;

    uint32_t psize = rst_store_part_size(st);
    uint32_t nb = mds_rs_calc_node_bytes(dims);
    if (psize <= MDS_RS_HDR_OFF + nb)
        return RST_ERR_INVALID;
    uint32_t npp = (psize - MDS_RS_HDR_OFF) / nb;
    if (npp == 0u)
        return RST_ERR_INVALID;
    uint32_t poff = mds_rs_pids_off(nb);

    int rc = rst_store_routing_resize(st, (size_t)poff + sizeof(uint32_t));
    if (rc != RST_OK)
        return rc;
    uint32_t pid = RST_INVALID_ID;
    rc = rst_part_alloc(st, RST_PART_ACTIVE, &pid);
    if (rc != RST_OK)
        return rc;

    void* pbase = NULL;
    rc = rst_part_acquire_rw(st, pid, &pbase);
    if (rc != RST_OK) {
        (void)rst_part_free(st, pid);
        return rc;
    }
    mds_rs_init_dpart(st, pid, pbase);
    uint8_t* raw0 = (uint8_t*)pbase + MDS_RS_HDR_OFF;
    memset(raw0, 0, nb);
    mds_rs_nhdr_t* nh = (mds_rs_nhdr_t*)(void*)raw0;
    nh->next_free = RST_INVALID_ID;
    rst_dpart_hdr_t* dh = (rst_dpart_hdr_t*)pbase;
    dh->used_bytes = MDS_RS_HDR_OFF + nb;
    rst_part_set_used(st, pid, dh->used_bytes);
    rst_part_release_rw(st, pid, 1);

    uint8_t* rbase = (uint8_t*)rst_store_routing_ptr(st, NULL);
    memset(rbase, 0, (size_t)poff + sizeof(uint32_t));
    mds_rs_rt_hdr_t* rh = (mds_rs_rt_hdr_t*)(void*)rbase;
    rh->magic = MDS_RS_RT_MAGIC;
    rh->num_parts = 1u;
    rh->root_level = 0u;
    rh->root_count = 0u;
    ((mds_rs_nhdr_t*)(void*)(rbase + sizeof(mds_rs_rt_hdr_t)))->next_free = RST_INVALID_ID;
    ((uint32_t*)(void*)(rbase + poff))[0] = pid;
    rst_store_mark_routing_dirty(st, 0u, (size_t)poff + sizeof(uint32_t));

    sm = mds_rs_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_RSTAR_MAGIC;
    sm->dims = dims;
    sm->root_id = 0u;
    sm->height = 1u;
    sm->node_count = 1u;
    sm->free_head = RST_INVALID_ID;
    sm->nodes_per_part = npp;
    sm->num_parts = 1u;
    sm->node_bytes = nb;
    sm->root_valid = 0u;
    sm->size = 0u;
    sm->npp_inv = rst_fastdiv32_inv(npp);
    rst_store_mark_meta_dirty(st);
    return RST_OK;
}

int mds_rstar_validate_open(rst_store_t* st)
{
    if (!st)
        return RST_ERR_CORRUPT;
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    if (sm->magic != MDS_RSTAR_MAGIC || sm->dims < 1u || sm->dims > MDS_RSTAR_MAX_DIMS
        || sm->root_valid > 1u || sm->height < 1u || sm->height > 64u)
        return RST_ERR_CORRUPT;
    uint32_t exp_nb = mds_rs_calc_node_bytes(sm->dims);
    uint32_t psize = rst_store_part_size(st);
    if (psize <= MDS_RS_HDR_OFF + exp_nb)
        return RST_ERR_CORRUPT;
    uint32_t exp_npp = (psize - MDS_RS_HDR_OFF) / exp_nb;
    if (sm->node_bytes != exp_nb || sm->nodes_per_part != exp_npp || exp_npp == 0u
        || sm->npp_inv != rst_fastdiv32_inv(exp_npp))
        return RST_ERR_CORRUPT;
    if (sm->num_parts == 0u || sm->node_count == 0u || sm->root_id >= sm->node_count)
        return RST_ERR_CORRUPT;
    if ((uint64_t)sm->node_count > (uint64_t)sm->num_parts * (uint64_t)exp_npp)
        return RST_ERR_CORRUPT;
    if (sm->free_head != RST_INVALID_ID && sm->free_head >= sm->node_count)
        return RST_ERR_CORRUPT;
    if (sm->root_valid) {
        for (uint32_t d = 0u; d < sm->dims; d++) {
            if (!isfinite(sm->root_lo[d]) || !isfinite(sm->root_hi[d]) || !(sm->root_lo[d] <= sm->root_hi[d]))
                return RST_ERR_CORRUPT;
        }
    }

    size_t rlen = 0u;
    const uint8_t* rbase = (const uint8_t*)rst_store_routing_ptr_const(st, &rlen);
    uint32_t poff = mds_rs_pids_off(exp_nb);
    if (!rbase || (uint64_t)poff + (uint64_t)sm->num_parts * sizeof(uint32_t) > rlen)
        return RST_ERR_CORRUPT;
    const mds_rs_rt_hdr_t* rh = (const mds_rs_rt_hdr_t*)(const void*)rbase;
    if (rh->magic != MDS_RS_RT_MAGIC || rh->num_parts != sm->num_parts || rh->root_count > MDS_RSTAR_M
        || rh->root_level >= 64u || rh->root_level + 1u != sm->height)
        return RST_ERR_CORRUPT;

    const uint32_t* pids = (const uint32_t*)(const void*)(rbase + poff);
    uint32_t pcnt = rst_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return RST_ERR_OOM;
    for (uint32_t i = 0u; i < sm->num_parts; i++) {
        uint32_t pid = pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return RST_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const rst_part_entry_t* pe = rst_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & RST_PART_FREE) != 0u) {
            free(seen);
            return RST_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = rst_part_acquire_ro(st, pid, &pbase);
        if (rc != RST_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_rs_dpart_valid(st, pid, pbase);
        rst_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return RST_ERR_CORRUPT;
        }
    }
    free(seen);

    // Verify root node on data partition matches idx.mds mirror header
    uint32_t rslot = 0u, roff = 0u;
    if (mds_rs_locate(sm, sm->root_id, &rslot, &roff) != RST_OK)
        return RST_ERR_CORRUPT;
    const void* rpbase = NULL;
    int rc = rst_part_acquire_ro(st, pids[rslot], &rpbase);
    if (rc != RST_OK)
        return rc;
    const uint8_t* raw_root = (const uint8_t*)rpbase + MDS_RS_HDR_OFF + (size_t)roff * exp_nb;
    const mds_rs_nhdr_t* rnh = (const mds_rs_nhdr_t*)(const void*)raw_root;
    const mds_rs_nhdr_t* mnh = (const mds_rs_nhdr_t*)(const void*)(rbase + sizeof(mds_rs_rt_hdr_t));
    int root_ok = (rnh->level == rh->root_level && rnh->count == rh->root_count
        && mnh->level == rh->root_level && mnh->count == rh->root_count
        && memcmp(raw_root, mnh, exp_nb) == 0);
    rst_part_release_ro(st, pids[rslot]);
    if (!root_ok)
        return RST_ERR_CORRUPT;
    if (sm->size == 0u && rh->root_count != 0u)
        return RST_ERR_CORRUPT;
    if (sm->size > 0u && rh->root_count == 0u)
        return RST_ERR_CORRUPT;

    // Validate free-list chain: no cycles, no root clobber, every free node empty
    if (sm->free_head != RST_INVALID_ID) {
        uint8_t* fvis = (uint8_t*)calloc(sm->node_count, 1u);
        if (!fvis)
            return RST_ERR_OOM;
        uint32_t cur = sm->free_head;
        uint32_t steps = 0u;
        while (cur != RST_INVALID_ID) {
            if (++steps > sm->node_count || cur >= sm->node_count || cur == sm->root_id || fvis[cur]) {
                free(fvis);
                return RST_ERR_CORRUPT;
            }
            fvis[cur] = 1u;
            uint32_t fslot = 0u, foff = 0u;
            if (mds_rs_locate(sm, cur, &fslot, &foff) != RST_OK) {
                free(fvis);
                return RST_ERR_CORRUPT;
            }
            const void* fpbase = NULL;
            rc = rst_part_acquire_ro(st, pids[fslot], &fpbase);
            if (rc != RST_OK) {
                free(fvis);
                return rc;
            }
            const mds_rs_nhdr_t* fnh = (const mds_rs_nhdr_t*)(const void*)((const uint8_t*)fpbase + MDS_RS_HDR_OFF
                + (size_t)foff * exp_nb);
            uint32_t fcnt = fnh->count;
            uint32_t fnxt = fnh->next_free;
            rst_part_release_ro(st, pids[fslot]);
            if (fcnt != 0u) {
                free(fvis);
                return RST_ERR_CORRUPT;
            }
            cur = fnxt;
        }
        free(fvis);
    }
    return RST_OK;
}

int mds_rstar_insert(rst_store_t* st, const double* lo, const double* hi, uint64_t id)
{
    if (!st || !lo || !hi)
        return RST_ERR_INVALID;
    if (rst_store_is_readonly(st))
        return RST_ERR_RDONLY;
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return RST_ERR_CORRUPT;
    uint32_t dims = sm->dims;
    mds_rs_entry_t e;
    memset(&e, 0, sizeof(e));
    for (uint32_t d = 0u; d < dims; d++) {
        if (!isfinite(lo[d]) || !isfinite(hi[d]) || !(lo[d] <= hi[d]))
            return RST_ERR_INVALID;
        e.b[d] = lo[d];
        e.b[dims + d] = hi[d];
    }
    e.val = id;
    uint8_t reinserted[64];
    memset(reinserted, 0, sizeof(reinserted));
    int rc = mds_rs_insert_at(st, &e, 0u, reinserted);
    if (rc != RST_OK)
        return rc;
    mds_rstar_smeta_t* smw = mds_rs_sm(st);
    if (!smw->root_valid) {
        for (uint32_t d = 0u; d < dims; d++) {
            smw->root_lo[d] = lo[d];
            smw->root_hi[d] = hi[d];
        }
        smw->root_valid = 1u;
    } else {
        for (uint32_t d = 0u; d < dims; d++) {
            if (lo[d] < smw->root_lo[d])
                smw->root_lo[d] = lo[d];
            if (hi[d] > smw->root_hi[d])
                smw->root_hi[d] = hi[d];
        }
    }
    smw->size++;
    rst_store_mark_meta_dirty(st);
    return RST_OK;
}

static int mds_rs_find_leaf(rst_store_t* st, uint32_t dims, uint32_t root_nid, uint32_t node_count, const double* b,
    uint64_t id, uint32_t* path_ids, uint32_t* idx, uint32_t start_depth, uint32_t* out_depth, uint32_t* out_i,
    int* out_found)
{
    uint32_t stack_nid[64];
    uint32_t stack_pos[64];
    mds_rs_node_t* stack_nodes = (mds_rs_node_t*)calloc(64u, sizeof(mds_rs_node_t));
    if (!stack_nodes)
        return RST_ERR_OOM;
    uint32_t sp = 0u;
    uint32_t visited = 0u;
    stack_nid[0] = root_nid;
    stack_pos[0] = UINT32_MAX;
    int rc = RST_OK;
    while (rc == RST_OK) {
        uint32_t depth = start_depth + sp;
        if (depth >= 64u) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        if (stack_pos[sp] == UINT32_MAX) {
            if (++visited > node_count) {
                rc = RST_ERR_CORRUPT;
                break;
            }
            rc = mds_rs_read_node(st, stack_nid[sp], &stack_nodes[sp]);
            if (rc != RST_OK)
                break;
            if (sp > 0u && stack_nodes[sp].level + 1u != stack_nodes[sp - 1u].level) {
                rc = RST_ERR_CORRUPT;
                break;
            }
            path_ids[depth] = stack_nid[sp];
            if (stack_nodes[sp].level == 0u) {
                const mds_rs_node_t* n = &stack_nodes[sp];
                for (uint32_t i = 0u; i < n->count; i++) {
                    if (n->e[i].val != id)
                        continue;
                    int same = 1;
                    for (uint32_t d = 0u; d < 2u * dims; d++) {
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
                        return RST_OK;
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
                rc = RST_ERR_CORRUPT;
                break;
            }
            sp++;
            stack_nid[sp] = (uint32_t)cur->e[i].val;
            stack_pos[sp] = UINT32_MAX;
            pushed = 1;
            break;
        }
        if (rc != RST_OK)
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
    for (uint32_t i = 0u; i < n->count; i++) {
        if (*cnt == *cap) {
            size_t nc = *cap ? (*cap << 1) : 32u;
            mds_rs_entry_t* nb = (mds_rs_entry_t*)realloc(*buf, nc * sizeof(mds_rs_entry_t));
            if (!nb)
                return RST_ERR_OOM;
            *buf = nb;
            uint32_t* nl = (uint32_t*)realloc(*levels, nc * sizeof(uint32_t));
            if (!nl)
                return RST_ERR_OOM;
            *levels = nl;
            *cap = nc;
        }
        (*buf)[*cnt] = n->e[i];
        (*levels)[*cnt] = n->level;
        (*cnt)++;
    }
    return RST_OK;
}

int mds_rstar_remove(rst_store_t* st, const double* lo, const double* hi, uint64_t id, int* out_removed)
{
    if (!st || !lo || !hi || !out_removed)
        return RST_ERR_INVALID;
    if (rst_store_is_readonly(st))
        return RST_ERR_RDONLY;
    *out_removed = 0;
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return RST_ERR_CORRUPT;
    uint32_t dims = sm->dims;
    double b[2u * MDS_RSTAR_MAX_DIMS];
    for (uint32_t d = 0u; d < dims; d++) {
        if (!isfinite(lo[d]) || !isfinite(hi[d]) || !(lo[d] <= hi[d]))
            return RST_ERR_INVALID;
        b[d] = lo[d];
        b[dims + d] = hi[d];
    }
    if (sm->size == 0u)
        return RST_OK;
    if (sm->root_valid) {
        for (uint32_t d = 0u; d < dims; d++) {
            if (b[d] < sm->root_lo[d] || b[dims + d] > sm->root_hi[d])
                return RST_OK;
        }
    }

    uint32_t path_ids[64];
    uint32_t idx[64];
    uint32_t depth = 0u, pos = 0u;
    int found = 0;
    int rc = mds_rs_find_leaf(st, dims, sm->root_id, sm->node_count, b, id, path_ids, idx, 0u, &depth, &pos, &found);
    if (rc != RST_OK || !found)
        return rc;

    mds_rs_node_t leaf;
    rc = mds_rs_read_node(st, path_ids[depth], &leaf);
    if (rc != RST_OK)
        return rc;
    leaf.e[pos] = leaf.e[leaf.count - 1u];
    leaf.count--;
    rc = mds_rs_write_node(st, path_ids[depth], &leaf);
    if (rc != RST_OK)
        return rc;

    mds_rs_entry_t* orphans = NULL;
    uint32_t* levels = NULL;
    size_t norph = 0u, cap = 0u;

    while (depth > 0u) {
        mds_rs_node_t n, p;
        rc = mds_rs_read_node(st, path_ids[depth], &n);
        if (rc != RST_OK)
            break;
        rc = mds_rs_read_node(st, path_ids[depth - 1u], &p);
        if (rc != RST_OK)
            break;
        if (n.count < MDS_RSTAR_MIN) {
            rc = mds_rs_collect_orphans(&n, &orphans, &levels, &norph, &cap);
            if (rc != RST_OK)
                break;
            p.e[idx[depth - 1u]] = p.e[p.count - 1u];
            p.count--;
            rc = mds_rs_write_node(st, path_ids[depth - 1u], &p);
            if (rc != RST_OK)
                break;
            mds_rs_free_node(st, path_ids[depth]);
        } else {
            mds_rs_box_of(dims, &n, p.e[idx[depth - 1u]].b);
            rc = mds_rs_write_node(st, path_ids[depth - 1u], &p);
            if (rc != RST_OK)
                break;
        }
        depth--;
    }

    if (rc == RST_OK) {
        mds_rstar_smeta_t* smw = mds_rs_sm(st);
        if (smw->size > 0u)
            smw->size--;
        for (;;) {
            mds_rs_node_t rt;
            rc = mds_rs_read_node(st, smw->root_id, &rt);
            if (rc != RST_OK)
                break;
            if (rt.level > 0u && rt.count == 1u) {
                uint32_t old_root = smw->root_id;
                uint32_t new_root = (uint32_t)rt.e[0].val;
                smw->root_id = new_root;
                smw->height = rt.level;
                mds_rs_node_t nrt;
                rc = mds_rs_read_node(st, new_root, &nrt);
                if (rc != RST_OK)
                    break;
                rc = mds_rs_write_node(st, new_root, &nrt);
                if (rc != RST_OK)
                    break;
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
        rst_store_mark_meta_dirty(st);
    }

    for (size_t k = 0u; k < norph && rc == RST_OK; k++) {
        mds_rstar_smeta_t* smw = mds_rs_sm(st);
        mds_rs_node_t rt;
        rc = mds_rs_read_node(st, smw->root_id, &rt);
        if (rc != RST_OK)
            break;
        uint8_t reinserted[64];
        memset(reinserted, 1, sizeof(reinserted));
        if (levels[k] == 0u || levels[k] <= rt.level) {
            rc = mds_rs_insert_at(st, &orphans[k], levels[k], reinserted);
        } else {
            mds_rs_node_t sub;
            rc = mds_rs_read_node(st, (uint32_t)orphans[k].val, &sub);
            if (rc == RST_OK) {
                if (sub.level >= levels[k]) {
                    rc = RST_ERR_CORRUPT;
                    break;
                }
                rc = mds_rs_collect_orphans(&sub, &orphans, &levels, &norph, &cap);
                mds_rs_free_node(st, (uint32_t)orphans[k].val);
            }
        }
    }

    if (rc == RST_OK)
        mds_rs_recompute_root_box(st, mds_rs_root_mirror_const(st));

    free(orphans);
    free(levels);
    if (rc == RST_OK)
        *out_removed = 1;
    return rc;
}

typedef struct {
    rst_store_t* st;
    const void* ptrs[32];
    uint32_t pids[32];
    uint32_t mask;
    uint32_t pad0;
} mds_rs_pcache_t;

static inline void mds_rs_pc_init(mds_rs_pcache_t* pc, rst_store_t* st)
{
    uint32_t psize = rst_store_part_size(st);
    pc->st = st;
    pc->mask = (psize <= 262144u) ? 31u : (psize <= 1048576u) ? 7u : 1u;
    pc->pad0 = 0u;
    for (uint32_t i = 0u; i <= pc->mask; i++) {
        pc->pids[i] = RST_INVALID_ID;
        pc->ptrs[i] = NULL;
    }
}

static inline int mds_rs_pc_pin(mds_rs_pcache_t* pc, uint32_t pid, const void** out_base)
{
    if (__builtin_expect(pid == RST_INVALID_ID, 0))
        return RST_ERR_CORRUPT;
    uint32_t s = pid & pc->mask;
    if (__builtin_expect(pc->pids[s] == pid && pc->ptrs[s] != NULL, 1)) {
        *out_base = pc->ptrs[s];
        return RST_OK;
    }
    if (pc->pids[s] != RST_INVALID_ID) {
        rst_part_release_ro(pc->st, pc->pids[s]);
        pc->pids[s] = RST_INVALID_ID;
        pc->ptrs[s] = NULL;
    }
    const void* base = NULL;
    int rc = rst_part_acquire_ro(pc->st, pid, &base);
    if (__builtin_expect(rc != RST_OK, 0))
        return rc;
    pc->pids[s] = pid;
    pc->ptrs[s] = base;
    *out_base = base;
    return RST_OK;
}

static inline void mds_rs_pc_done(mds_rs_pcache_t* pc)
{
    for (uint32_t i = 0u; i <= pc->mask; i++) {
        if (pc->pids[i] != RST_INVALID_ID) {
            rst_part_release_ro(pc->st, pc->pids[i]);
            pc->pids[i] = RST_INVALID_ID;
            pc->ptrs[i] = NULL;
        }
    }
}

static inline int mds_rs_raw_entry_intersects(uint32_t dims, const double* lo_arr, const double* hi_arr,
    uint32_t i, const double* qlo, const double* qhi)
{
    if (hi_arr[i] < qlo[0] || lo_arr[i] > qhi[0])
        return 0;
    for (uint32_t d = 1u; d < dims; d++) {
        size_t off = (size_t)d * MDS_RS_CAP + i;
        if (hi_arr[off] < qlo[d] || lo_arr[off] > qhi[d])
            return 0;
    }
    return 1;
}

static int mds_rs_push_u64(uint64_t** buf, size_t* cnt, size_t* cap, uint64_t v)
{
    if (*cnt == *cap) {
        size_t nc = *cap ? (*cap << 1) : 32u;
        if (nc > SIZE_MAX / sizeof(uint64_t))
            return RST_ERR_OOM;
        uint64_t* ni = (uint64_t*)realloc(*buf, nc * sizeof(uint64_t));
        if (!ni)
            return RST_ERR_OOM;
        *buf = ni;
        *cap = nc;
    }
    (*buf)[(*cnt)++] = v;
    return RST_OK;
}

static int mds_rs_push_u32(uint32_t** buf, size_t* cnt, size_t* cap, uint32_t v)
{
    if (*cnt == *cap) {
        size_t nc = *cap ? (*cap << 1) : 128u;
        if (nc > SIZE_MAX / sizeof(uint32_t))
            return RST_ERR_OOM;
        uint32_t* ns = (uint32_t*)realloc(*buf, nc * sizeof(uint32_t));
        if (!ns)
            return RST_ERR_OOM;
        *buf = ns;
        *cap = nc;
    }
    (*buf)[(*cnt)++] = v;
    return RST_OK;
}

int mds_rstar_search(rst_store_t* st, const double* lo, const double* hi, uint64_t** out_ids, size_t* out_n)
{
    if (!st || !lo || !hi || !out_ids || !out_n)
        return RST_ERR_INVALID;
    *out_ids = NULL;
    *out_n = 0u;
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return RST_ERR_CORRUPT;
    uint32_t dims = sm->dims;
    for (uint32_t d = 0u; d < dims; d++) {
        if (!isfinite(lo[d]) || !isfinite(hi[d]) || !(lo[d] <= hi[d]))
            return RST_ERR_INVALID;
    }
    if (sm->size == 0u)
        return RST_OK;
    // O(1) meta-resident global root MBR early-exit (0 data partition acquires!)
    if (sm->root_valid) {
        for (uint32_t d = 0u; d < dims; d++) {
            if (sm->root_hi[d] < lo[d] || hi[d] < sm->root_lo[d])
                return RST_OK;
        }
    }

    const uint8_t* root_raw = mds_rs_root_mirror_const(st);
    const mds_rs_nhdr_t* rnh = (const mds_rs_nhdr_t*)(const void*)root_raw;
    if (__builtin_expect(rnh->count > MDS_RSTAR_M, 0))
        return RST_ERR_CORRUPT;

    uint64_t* out_ids_buf = NULL;
    size_t out_cnt = 0u, out_cap = 0u;

    // Height-1 fast path: entire tree is in the idx.mds root mirror (0 data partition acquires!)
    if (rnh->level == 0u) {
        const uint64_t* rvals = mds_rs_raw_vals_const(root_raw);
        const double* rlo = mds_rs_raw_lo_const(root_raw);
        const double* rhi = mds_rs_raw_hi_const(root_raw, dims);
        for (uint32_t i = 0u; i < rnh->count; i++) {
            if (!mds_rs_raw_entry_intersects(dims, rlo, rhi, i, lo, hi))
                continue;
            int prc = mds_rs_push_u64(&out_ids_buf, &out_cnt, &out_cap, rvals[i]);
            if (prc != RST_OK) {
                free(out_ids_buf);
                return prc;
            }
        }
        *out_ids = out_ids_buf;
        *out_n = out_cnt;
        return RST_OK;
    }

    const uint32_t* pids = mds_rs_pids_const(st, sm);
    uint32_t npp = sm->nodes_per_part;
    uint64_t npp_inv = sm->npp_inv;
    uint32_t nb = sm->node_bytes;

    size_t scap = 128u;
    uint32_t* stack = (uint32_t*)malloc(scap * sizeof(uint32_t));
    if (!stack)
        return RST_ERR_OOM;
    size_t sp = 0u;

    // Seed stack from meta-resident root mirror & batch-prefetch matching child partitions
    const uint64_t* rvals = mds_rs_raw_vals_const(root_raw);
    const double* rlo = mds_rs_raw_lo_const(root_raw);
    const double* rhi = mds_rs_raw_hi_const(root_raw, dims);
    uint32_t pf_pids[MDS_RSTAR_M];
    size_t pf_n = 0u;
    for (uint32_t i = rnh->count; i > 0u; i--) {
        uint32_t idx = i - 1u;
        if (!mds_rs_raw_entry_intersects(dims, rlo, rhi, idx, lo, hi))
            continue;
        uint32_t cid = (uint32_t)rvals[idx];
        stack[sp++] = cid;
        if (cid < sm->node_count) {
            uint32_t ps = rst_fastdiv32_q(cid, npp, npp_inv);
            if (ps < sm->num_parts && pf_n < MDS_RSTAR_M)
                pf_pids[pf_n++] = pids[ps];
        }
    }
    if (sp == 0u) {
        free(stack);
        return RST_OK;
    }
    if (pf_n > 1u)
        rst_part_prefetch(st, pf_pids, pf_n, 0);

    mds_rs_pcache_t pc;
    mds_rs_pc_init(&pc, st);
    int rc = RST_OK;
    uint32_t visited = 0u;

    while (sp > 0u && rc == RST_OK) {
        if (__builtin_expect(++visited > sm->node_count, 0)) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        uint32_t nid = stack[--sp];
        if (__builtin_expect(nid >= sm->node_count, 0)) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        uint32_t pslot = rst_fastdiv32_q(nid, npp, npp_inv);
        if (__builtin_expect(pslot >= sm->num_parts, 0)) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        const void* pbase = NULL;
        rc = mds_rs_pc_pin(&pc, pids[pslot], &pbase);
        if (rc != RST_OK)
            break;
        const uint8_t* raw = (const uint8_t*)pbase + MDS_RS_HDR_OFF + (size_t)(nid - pslot * npp) * nb;
        const mds_rs_nhdr_t* nh = (const mds_rs_nhdr_t*)(const void*)raw;
        uint32_t cnt = nh->count;
        if (__builtin_expect(cnt > MDS_RSTAR_M, 0)) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        const uint64_t* vals = mds_rs_raw_vals_const(raw);
        const double* lo_arr = mds_rs_raw_lo_const(raw);
        const double* hi_arr = mds_rs_raw_hi_const(raw, dims);
        if (nh->level == 0u) {
            for (uint32_t i = 0u; i < cnt; i++) {
                if (!mds_rs_raw_entry_intersects(dims, lo_arr, hi_arr, i, lo, hi))
                    continue;
                rc = mds_rs_push_u64(&out_ids_buf, &out_cnt, &out_cap, vals[i]);
                if (rc != RST_OK)
                    break;
            }
        } else {
            for (uint32_t i = cnt; i > 0u; i--) {
                uint32_t idx = i - 1u;
                if (!mds_rs_raw_entry_intersects(dims, lo_arr, hi_arr, idx, lo, hi))
                    continue;
                rc = mds_rs_push_u32(&stack, &sp, &scap, (uint32_t)vals[idx]);
                if (rc != RST_OK)
                    break;
            }
        }
    }
    mds_rs_pc_done(&pc);
    free(stack);
    if (rc != RST_OK) {
        free(out_ids_buf);
        return rc;
    }
    *out_ids = out_ids_buf;
    *out_n = out_cnt;
    return RST_OK;
}

static inline double mds_rs_mindist_raw(uint32_t dims, const double* lo_arr, const double* hi_arr,
    uint32_t idx, const double* p)
{
    double s = 0.0;
    double mx = 0.0;
    double cs[MDS_RSTAR_MAX_DIMS];
    for (uint32_t d = 0u; d < dims; d++) {
        size_t off = (size_t)d * MDS_RS_CAP + idx;
        double c = 0.0;
        double lv = lo_arr[off];
        double hv = hi_arr[off];
        if (p[d] < lv)
            c = lv - p[d];
        else if (p[d] > hv)
            c = p[d] - hv;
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
        for (uint32_t d = 0u; d < dims; d++) {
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
    uint32_t is_node;
    uint32_t pad0;
} mds_rs_qitem_t;

static int mds_rs_q_push(mds_rs_qitem_t** q, size_t* qn, size_t* qcap, mds_rs_qitem_t it)
{
    if (*qn == *qcap) {
        size_t nc = *qcap << 1;
        if (nc > SIZE_MAX / sizeof(mds_rs_qitem_t))
            return RST_ERR_OOM;
        mds_rs_qitem_t* nq = (mds_rs_qitem_t*)realloc(*q, nc * sizeof(mds_rs_qitem_t));
        if (!nq)
            return RST_ERR_OOM;
        *q = nq;
        *qcap = nc;
    }
    mds_rs_qitem_t* arr = *q;
    size_t j = (*qn)++;
    while (j > 0u) {
        size_t p = (j - 1u) >> 1;
        if (arr[p].dist <= it.dist)
            break;
        arr[j] = arr[p];
        j = p;
    }
    arr[j] = it;
    return RST_OK;
}

int mds_rstar_nearest(rst_store_t* st, const double* point, size_t k, uint64_t* out_ids, double* out_dists, size_t* out_n)
{
    if (!st || !point || !out_ids || !out_dists || !out_n)
        return RST_ERR_INVALID;
    *out_n = 0u;
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return RST_ERR_CORRUPT;
    uint32_t dims = sm->dims;
    for (uint32_t d = 0u; d < dims; d++) {
        if (!isfinite(point[d]))
            return RST_ERR_INVALID;
    }
    if (k == 0u || sm->size == 0u)
        return RST_OK;

    const uint8_t* root_raw = mds_rs_root_mirror_const(st);
    const mds_rs_nhdr_t* rnh = (const mds_rs_nhdr_t*)(const void*)root_raw;
    if (__builtin_expect(rnh->count > MDS_RSTAR_M, 0))
        return RST_ERR_CORRUPT;

    size_t qcap = 64u, qn = 0u, found = 0u;
    mds_rs_qitem_t* q = (mds_rs_qitem_t*)malloc(qcap * sizeof(mds_rs_qitem_t));
    if (!q)
        return RST_ERR_OOM;

    // Seed priority queue directly from meta-resident root mirror (0 root data partition acquire!)
    int rc = RST_OK;
    {
        const uint64_t* rvals = mds_rs_raw_vals_const(root_raw);
        const double* rlo = mds_rs_raw_lo_const(root_raw);
        const double* rhi = mds_rs_raw_hi_const(root_raw, dims);
        uint32_t is_nd = rnh->level ? 1u : 0u;
        for (uint32_t e = 0u; e < rnh->count; e++) {
            mds_rs_qitem_t it = { mds_rs_mindist_raw(dims, rlo, rhi, e, point), rvals[e], is_nd, 0u };
            rc = mds_rs_q_push(&q, &qn, &qcap, it);
            if (rc != RST_OK) {
                free(q);
                return rc;
            }
        }
    }

    uint32_t npp = sm->nodes_per_part;
    uint64_t npp_inv = sm->npp_inv;
    uint32_t nb = sm->node_bytes;
    const uint32_t* pids = mds_rs_pids_const(st, sm);
    mds_rs_pcache_t pc;
    mds_rs_pc_init(&pc, st);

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
        if (__builtin_expect(++visited > sm->node_count, 0)) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        uint32_t cid = (uint32_t)top.val;
        if (__builtin_expect(cid >= sm->node_count, 0)) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        uint32_t pslot = rst_fastdiv32_q(cid, npp, npp_inv);
        if (__builtin_expect(pslot >= sm->num_parts, 0)) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        const void* pbase = NULL;
        rc = mds_rs_pc_pin(&pc, pids[pslot], &pbase);
        if (rc != RST_OK)
            break;
        const uint8_t* raw = (const uint8_t*)pbase + MDS_RS_HDR_OFF + (size_t)(cid - pslot * npp) * nb;
        const mds_rs_nhdr_t* nh = (const mds_rs_nhdr_t*)(const void*)raw;
        uint32_t cnt = nh->count;
        if (__builtin_expect(cnt > MDS_RSTAR_M, 0)) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        const uint64_t* vals = mds_rs_raw_vals_const(raw);
        const double* lo_arr = mds_rs_raw_lo_const(raw);
        const double* hi_arr = mds_rs_raw_hi_const(raw, dims);
        uint32_t is_nd = nh->level ? 1u : 0u;
        for (uint32_t e = 0u; e < cnt; e++) {
            mds_rs_qitem_t it = { mds_rs_mindist_raw(dims, lo_arr, hi_arr, e, point), vals[e], is_nd, 0u };
            rc = mds_rs_q_push(&q, &qn, &qcap, it);
            if (rc != RST_OK)
                break;
        }
        if (rc != RST_OK)
            break;
    }
    mds_rs_pc_done(&pc);
    free(q);
    if (rc == RST_OK)
        *out_n = found;
    return rc;
}

// ============================================================================
// Hilbert / Morton Spatial Bulk-Load Compaction (reclaims dead parts + clusters spatially!)
// ============================================================================

static uint64_t mds_rs_hilbert2d(uint32_t x, uint32_t y)
{
    uint64_t d = 0u;
    for (uint32_t s = 1u << 30; s > 0u; s >>= 1) {
        uint32_t rx = (x & s) ? 1u : 0u;
        uint32_t ry = (y & s) ? 1u : 0u;
        d = (d << 2) | (uint64_t)((3u * rx) ^ ry);
        if (ry == 0u) {
            if (rx == 1u) {
                x = 0x7FFFFFFFu - x;
                y = 0x7FFFFFFFu - y;
            }
            uint32_t tmp = x;
            x = y;
            y = tmp;
        }
    }
    return d;
}

static uint64_t mds_rs_spatial_code(uint32_t dims, const double* b, const double* glo_half, const double* gspan_half)
{
    if (dims == 1u) {
        double c = b[0] * 0.5 + b[1] * 0.5;
        uint64_t u = 0u;
        memcpy(&u, &c, 8u);
        return (u >> 63) ? ~u : (u ^ 0x8000000000000000ull);
    }
    if (dims == 2u) {
        double cx = b[0] * 0.5 + b[2] * 0.5;
        double cy = b[1] * 0.5 + b[3] * 0.5;
        double nx = gspan_half[0] > 0.0 ? (cx * 0.5 - glo_half[0]) / gspan_half[0] : 0.0;
        double ny = gspan_half[1] > 0.0 ? (cy * 0.5 - glo_half[1]) / gspan_half[1] : 0.0;
        if (nx < 0.0)
            nx = 0.0;
        if (nx > 1.0)
            nx = 1.0;
        if (ny < 0.0)
            ny = 0.0;
        if (ny > 1.0)
            ny = 1.0;
        return mds_rs_hilbert2d((uint32_t)(nx * 2147483647.0), (uint32_t)(ny * 2147483647.0));
    }
    // General N-D Morton Z-order interleaving across 64 bits
    uint32_t bpd = 64u / dims;
    uint32_t maxv = (bpd >= 31u) ? 0x7FFFFFFFu : ((1u << bpd) - 1u);
    uint32_t q[MDS_RSTAR_MAX_DIMS];
    for (uint32_t d = 0u; d < dims; d++) {
        double c = b[d] * 0.5 + b[dims + d] * 0.5;
        double nv = gspan_half[d] > 0.0 ? (c * 0.5 - glo_half[d]) / gspan_half[d] : 0.0;
        if (nv < 0.0)
            nv = 0.0;
        if (nv > 1.0)
            nv = 1.0;
        q[d] = (uint32_t)(nv * (double)maxv);
    }
    uint64_t code = 0u;
    for (uint32_t bit = bpd; bit-- > 0u;) {
        for (uint32_t d = 0u; d < dims; d++)
            code = (code << 1) | ((uint64_t)((q[d] >> bit) & 1u));
    }
    return code;
}

typedef struct {
    uint64_t code;
    uint64_t val;
    uint32_t idx;
    uint32_t pad0;
} mds_rs_sort_item_t;

static int mds_rs_sort_item_cmp(const void* a, const void* b)
{
    const mds_rs_sort_item_t* x = (const mds_rs_sort_item_t*)a;
    const mds_rs_sort_item_t* y = (const mds_rs_sort_item_t*)b;
    if (x->code != y->code)
        return x->code < y->code ? -1 : 1;
    if (x->val != y->val)
        return x->val < y->val ? -1 : 1;
    return (x->idx > y->idx) - (x->idx < y->idx);
}

static int mds_rs_collect_all_leaves(rst_store_t* st, const mds_rstar_smeta_t* sm,
    mds_rs_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    if (sm->size == 0u)
        return RST_OK;
    if (sm->size > SIZE_MAX / sizeof(mds_rs_entry_t))
        return RST_ERR_OOM;

    size_t cap = (size_t)sm->size;
    mds_rs_entry_t* items = (mds_rs_entry_t*)malloc(cap * sizeof(mds_rs_entry_t));
    if (!items)
        return RST_ERR_OOM;

    uint32_t dims = sm->dims;
    uint32_t npp = sm->nodes_per_part;
    uint64_t npp_inv = sm->npp_inv;
    uint32_t nb = sm->node_bytes;
    const uint32_t* pids = mds_rs_pids_const(st, sm);

    size_t scap = 64u, sp = 0u;
    uint32_t* stack = (uint32_t*)malloc(scap * sizeof(uint32_t));
    if (!stack) {
        free(items);
        return RST_ERR_OOM;
    }
    stack[sp++] = sm->root_id;

    rst_part_rc_t prc;
    rst_part_rc_init(&prc, st);
    size_t cnt = 0u;
    uint32_t visited = 0u;
    int rc = RST_OK;

    while (sp > 0u && rc == RST_OK) {
        if (++visited > sm->node_count) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        uint32_t nid = stack[--sp];
        if (nid >= sm->node_count) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        uint32_t pslot = rst_fastdiv32_q(nid, npp, npp_inv);
        if (pslot >= sm->num_parts) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        rc = rst_part_rc_pin(&prc, pids[pslot]);
        if (rc != RST_OK)
            break;
        const uint8_t* raw = (const uint8_t*)prc.base + MDS_RS_HDR_OFF + (size_t)(nid - pslot * npp) * nb;
        const mds_rs_nhdr_t* nh = (const mds_rs_nhdr_t*)(const void*)raw;
        if (nh->count > MDS_RSTAR_M) {
            rc = RST_ERR_CORRUPT;
            break;
        }
        const uint64_t* vals = mds_rs_raw_vals_const(raw);
        const double* lo_arr = mds_rs_raw_lo_const(raw);
        const double* hi_arr = mds_rs_raw_hi_const(raw, dims);
        if (nh->level == 0u) {
            for (uint32_t i = 0u; i < nh->count; i++) {
                if (cnt >= cap) {
                    rc = RST_ERR_CORRUPT;
                    break;
                }
                items[cnt].val = vals[i];
                for (uint32_t d = 0u; d < dims; d++) {
                    items[cnt].b[d] = lo_arr[(size_t)d * MDS_RS_CAP + i];
                    items[cnt].b[dims + d] = hi_arr[(size_t)d * MDS_RS_CAP + i];
                }
                cnt++;
            }
        } else {
            for (uint32_t i = nh->count; i > 0u; i--) {
                if (sp == scap) {
                    size_t ncap = scap << 1;
                    uint32_t* ns = (uint32_t*)realloc(stack, ncap * sizeof(uint32_t));
                    if (!ns) {
                        rc = RST_ERR_OOM;
                        break;
                    }
                    stack = ns;
                    scap = ncap;
                }
                stack[sp++] = (uint32_t)vals[i - 1u];
            }
        }
    }
    rst_part_rc_done(&prc);
    free(stack);
    if (rc != RST_OK || cnt != (size_t)sm->size) {
        free(items);
        return (rc != RST_OK) ? rc : RST_ERR_CORRUPT;
    }
    *out_items = items;
    *out_n = cnt;
    return RST_OK;
}

// Compute balanced group counts for packing n entries into nodes of capacity M with last >= MDS_RSTAR_MIN
static uint32_t mds_rs_pack_groups(size_t n, uint32_t* out_last2_first, uint32_t* out_last2_second)
{
    uint32_t ng = (uint32_t)((n + MDS_RSTAR_M - 1u) / MDS_RSTAR_M);
    uint32_t rem = (uint32_t)(n - (size_t)(ng - 1u) * MDS_RSTAR_M);
    if (ng >= 2u && rem < MDS_RSTAR_MIN) {
        uint32_t sum = MDS_RSTAR_M + rem;
        *out_last2_first = sum >> 1;
        *out_last2_second = sum - *out_last2_first;
    } else {
        *out_last2_first = MDS_RSTAR_M;
        *out_last2_second = rem;
    }
    return ng;
}

int mds_rstar_compact(rst_store_t* st)
{
    if (!st)
        return RST_ERR_INVALID;
    if (rst_store_is_readonly(st))
        return RST_ERR_RDONLY;
    const mds_rstar_smeta_t* sm = mds_rs_sm_const(st);
    if (!mds_rs_meta_ok(st, sm))
        return RST_ERR_CORRUPT;

    uint32_t dims = sm->dims;
    uint32_t nb = sm->node_bytes;
    uint32_t npp = sm->nodes_per_part;
    uint32_t poff = mds_rs_pids_off(nb);
    uint32_t old_np = sm->num_parts;

    uint32_t* old_pids = old_np ? (uint32_t*)malloc((size_t)old_np * sizeof(uint32_t)) : NULL;
    if (old_np && !old_pids)
        return RST_ERR_OOM;
    if (old_np)
        memcpy(old_pids, mds_rs_pids_const(st, sm), (size_t)old_np * sizeof(uint32_t));

    // Empty tree reset: single clean empty root partition
    if (sm->size == 0u) {
        uint32_t pid = RST_INVALID_ID;
        int rc = rst_part_alloc(st, RST_PART_ACTIVE, &pid);
        if (rc != RST_OK) {
            free(old_pids);
            return rc;
        }
        void* pbase = NULL;
        rc = rst_part_acquire_rw(st, pid, &pbase);
        if (rc != RST_OK) {
            (void)rst_part_free(st, pid);
            free(old_pids);
            return rc;
        }
        mds_rs_init_dpart(st, pid, pbase);
        uint8_t* raw0 = (uint8_t*)pbase + MDS_RS_HDR_OFF;
        memset(raw0, 0, nb);
        ((mds_rs_nhdr_t*)(void*)raw0)->next_free = RST_INVALID_ID;
        rst_dpart_hdr_t* dh = (rst_dpart_hdr_t*)pbase;
        dh->used_bytes = MDS_RS_HDR_OFF + nb;
        rst_part_set_used(st, pid, dh->used_bytes);
        rst_part_release_rw(st, pid, 1);

        rc = rst_store_routing_resize(st, (size_t)poff + sizeof(uint32_t));
        if (rc != RST_OK) {
            (void)rst_part_free(st, pid);
            free(old_pids);
            return rc;
        }
        uint8_t* rbase = (uint8_t*)rst_store_routing_ptr(st, NULL);
        memset(rbase, 0, (size_t)poff + sizeof(uint32_t));
        mds_rs_rt_hdr_t* rh = (mds_rs_rt_hdr_t*)(void*)rbase;
        rh->magic = MDS_RS_RT_MAGIC;
        rh->num_parts = 1u;
        ((mds_rs_nhdr_t*)(void*)(rbase + sizeof(mds_rs_rt_hdr_t)))->next_free = RST_INVALID_ID;
        ((uint32_t*)(void*)(rbase + poff))[0] = pid;
        rst_store_mark_routing_dirty(st, 0u, (size_t)poff + sizeof(uint32_t));

        mds_rstar_smeta_t* smw = mds_rs_sm(st);
        smw->root_id = 0u;
        smw->height = 1u;
        smw->node_count = 1u;
        smw->free_head = RST_INVALID_ID;
        smw->num_parts = 1u;
        smw->root_valid = 0u;
        memset(smw->root_lo, 0, sizeof(smw->root_lo));
        memset(smw->root_hi, 0, sizeof(smw->root_hi));
        rst_store_mark_meta_dirty(st);
        for (uint32_t i = 0u; i < old_np; i++)
            (void)rst_part_free(st, old_pids[i]);
        free(old_pids);
        return RST_OK;
    }

    mds_rs_entry_t* raw_items = NULL;
    size_t n = 0u;
    int rc = mds_rs_collect_all_leaves(st, sm, &raw_items, &n);
    if (rc != RST_OK) {
        free(old_pids);
        return rc;
    }

    if (n > (size_t)UINT32_MAX) {
        free(raw_items);
        free(old_pids);
        return RST_ERR_FULL;
    }

    double glo[MDS_RSTAR_MAX_DIMS];
    double ghi[MDS_RSTAR_MAX_DIMS];
    double glo_half[MDS_RSTAR_MAX_DIMS];
    double gspan_half[MDS_RSTAR_MAX_DIMS];
    for (uint32_t d = 0u; d < dims; d++) {
        glo[d] = raw_items[0].b[d];
        ghi[d] = raw_items[0].b[dims + d];
    }
    for (size_t i = 1u; i < n; i++) {
        for (uint32_t d = 0u; d < dims; d++) {
            if (raw_items[i].b[d] < glo[d])
                glo[d] = raw_items[i].b[d];
            if (raw_items[i].b[dims + d] > ghi[d])
                ghi[d] = raw_items[i].b[dims + d];
        }
    }
    for (uint32_t d = 0u; d < dims; d++) {
        glo_half[d] = glo[d] * 0.5;
        double sp = ghi[d] * 0.5 - glo_half[d];
        gspan_half[d] = isfinite(sp) && sp > 0.0 ? sp : 0.0;
    }

    mds_rs_sort_item_t* sitems = (mds_rs_sort_item_t*)malloc(n * sizeof(mds_rs_sort_item_t));
    if (!sitems) {
        free(raw_items);
        free(old_pids);
        return RST_ERR_OOM;
    }
    for (size_t i = 0u; i < n; i++) {
        sitems[i].code = mds_rs_spatial_code(dims, raw_items[i].b, glo_half, gspan_half);
        sitems[i].val = raw_items[i].val;
        sitems[i].idx = (uint32_t)i;
        sitems[i].pad0 = 0u;
    }
    qsort(sitems, n, sizeof(mds_rs_sort_item_t), mds_rs_sort_item_cmp);

    // Pre-compute total node count bottom-up so we allocate exact partitions once!
    uint32_t level_counts[64];
    uint32_t height = 0u;
    size_t cur_n = n;
    uint64_t tot_nodes64 = 0u;
    for (;;) {
        uint32_t f2 = 0u, s2 = 0u;
        uint32_t ng = mds_rs_pack_groups(cur_n, &f2, &s2);
        level_counts[height++] = ng;
        tot_nodes64 += ng;
        if (ng == 1u || height >= 64u)
            break;
        cur_n = ng;
    }
    if (tot_nodes64 > UINT32_MAX - 1u) {
        free(sitems);
        free(raw_items);
        free(old_pids);
        return RST_ERR_FULL;
    }
    uint32_t tot_nodes = (uint32_t)tot_nodes64;
    uint64_t new_np64 = ((uint64_t)tot_nodes + npp - 1u) / npp;
    if (new_np64 > UINT32_MAX) {
        free(sitems);
        free(raw_items);
        free(old_pids);
        return RST_ERR_FULL;
    }
    uint32_t new_np = (uint32_t)new_np64;

    // Build all packed nodes in a compact contiguous buffer first (roll-back safe on OOM!)
    uint8_t* node_buf = (uint8_t*)calloc((size_t)tot_nodes, nb);
    mds_rs_entry_t* cur_level = (mds_rs_entry_t*)malloc(n * sizeof(mds_rs_entry_t));
    mds_rs_entry_t* next_level = (mds_rs_entry_t*)malloc((size_t)level_counts[0] * sizeof(mds_rs_entry_t));
    if (!node_buf || !cur_level || !next_level) {
        free(node_buf);
        free(cur_level);
        free(next_level);
        free(sitems);
        free(raw_items);
        free(old_pids);
        return RST_ERR_OOM;
    }
    for (size_t i = 0u; i < n; i++)
        cur_level[i] = raw_items[sitems[i].idx];
    free(sitems);
    free(raw_items);

    uint32_t next_nid = 0u;
    size_t cur_cnt = n;
    for (uint32_t lv = 0u; lv < height; lv++) {
        uint32_t f2 = 0u, s2 = 0u;
        uint32_t ng = mds_rs_pack_groups(cur_cnt, &f2, &s2);
        size_t pos = 0u;
        for (uint32_t g = 0u; g < ng; g++) {
            uint32_t gsz = MDS_RSTAR_M;
            if (ng >= 2u && g == ng - 2u)
                gsz = f2;
            else if (g == ng - 1u)
                gsz = s2;
            mds_rs_node_t nd;
            memset(&nd, 0, sizeof(nd));
            nd.level = lv;
            nd.count = gsz;
            nd.next_free = RST_INVALID_ID;
            memcpy(nd.e, cur_level + pos, (size_t)gsz * sizeof(mds_rs_entry_t));
            pos += gsz;
            uint32_t nid = next_nid++;
            mds_rs_pack_node(dims, nb, &nd, node_buf + (size_t)nid * nb);

            next_level[g].val = nid;
            mds_rs_box_of(dims, &nd, next_level[g].b);
        }
        if (lv + 1u < height) {
            memcpy(cur_level, next_level, (size_t)ng * sizeof(mds_rs_entry_t));
            cur_cnt = ng;
        }
    }
    uint32_t new_root_id = next_nid - 1u;
    free(cur_level);
    free(next_level);

    // Allocate & write fresh partitions BEFORE resizing routing or freeing old partitions
    uint32_t* new_pids = (uint32_t*)calloc((size_t)new_np, sizeof(uint32_t));
    if (!new_pids) {
        free(node_buf);
        free(old_pids);
        return RST_ERR_OOM;
    }
    uint32_t alloc_cnt = 0u;
    for (uint32_t p = 0u; p < new_np; p++) {
        uint32_t pid = RST_INVALID_ID;
        rc = rst_part_alloc(st, RST_PART_ACTIVE, &pid);
        if (rc != RST_OK)
            break;
        new_pids[alloc_cnt++] = pid;
        uint32_t off = p * npp;
        uint32_t cnt = (off + npp <= tot_nodes) ? npp : (tot_nodes - off);
        void* pbase = NULL;
        rc = rst_part_acquire_rw(st, pid, &pbase);
        if (rc != RST_OK)
            break;
        mds_rs_init_dpart(st, pid, pbase);
        memcpy((uint8_t*)pbase + MDS_RS_HDR_OFF, node_buf + (size_t)off * nb, (size_t)cnt * nb);
        rst_dpart_hdr_t* dh = (rst_dpart_hdr_t*)pbase;
        dh->used_bytes = MDS_RS_HDR_OFF + cnt * nb;
        rst_part_set_used(st, pid, dh->used_bytes);
        rst_part_release_rw(st, pid, 1);
    }
    if (rc == RST_OK) {
        size_t need_r = (size_t)poff + (size_t)new_np * sizeof(uint32_t);
        rc = rst_store_routing_resize(st, need_r);
    }
    if (rc != RST_OK) {
        for (uint32_t k = 0u; k < alloc_cnt; k++)
            (void)rst_part_free(st, new_pids[k]);
        free(new_pids);
        free(node_buf);
        free(old_pids);
        return rc;
    }

    // Commit new routing + root mirror + smeta, then free old partitions
    const uint8_t* raw_root = node_buf + (size_t)new_root_id * nb;
    const mds_rs_nhdr_t* rnh = (const mds_rs_nhdr_t*)(const void*)raw_root;
    uint8_t* rbase = (uint8_t*)rst_store_routing_ptr(st, NULL);
    mds_rs_rt_hdr_t* rh = (mds_rs_rt_hdr_t*)(void*)rbase;
    rh->magic = MDS_RS_RT_MAGIC;
    rh->num_parts = new_np;
    rh->root_level = rnh->level;
    rh->root_count = rnh->count;
    memcpy(rbase + sizeof(mds_rs_rt_hdr_t), raw_root, nb);
    memcpy(rbase + poff, new_pids, (size_t)new_np * sizeof(uint32_t));
    rst_store_mark_routing_dirty(st, 0u, (size_t)poff + (size_t)new_np * sizeof(uint32_t));

    mds_rstar_smeta_t* smw = mds_rs_sm(st);
    smw->root_id = new_root_id;
    smw->height = height;
    smw->node_count = tot_nodes;
    smw->free_head = RST_INVALID_ID;
    smw->num_parts = new_np;
    for (uint32_t d = 0u; d < dims; d++) {
        smw->root_lo[d] = glo[d];
        smw->root_hi[d] = ghi[d];
    }
    smw->root_valid = 1u;
    rst_store_mark_meta_dirty(st);

    for (uint32_t i = 0u; i < old_np; i++)
        (void)rst_part_free(st, old_pids[i]);
    free(new_pids);
    free(node_buf);
    free(old_pids);
    return RST_OK;
}
