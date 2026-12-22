#include "mds-ivt.h"

#include <math.h>
#include <stdlib.h>

static inline double mds_ivt_norm_zero(double x)
{
    return (x == 0.0) ? 0.0 : x;
}

// =========================================================================
// Standalone Partitioned IntervalTree
// - 64B ivt_dpart_hdr_t + 32B mds_ivt_phdr_t + progressive-end SoA (lo[], hi[], val[])
// - Meta-resident idx.mds SoA routing: min_lo[], max_hi[], prefix_max_hi[], part_ids[]
//   -> O(log P) prefix_max_hi binary search skips all non-overlapping prefix partitions!
// =========================================================================

#define MDS_IVT_RT_MAGIC 0x49565254u
#define MDS_IVT_DATA_OFF 96u

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t cap;
    uint32_t part_end;
    uint32_t flags;
    uint32_t pad;
    uint64_t reserved;
} mds_ivt_phdr_t;

_Static_assert(sizeof(mds_ivt_phdr_t) == 32, "mds_ivt_phdr_t must be 32 bytes");
_Static_assert(sizeof(ivt_dpart_hdr_t) + sizeof(mds_ivt_phdr_t) == MDS_IVT_DATA_OFF, "ivt data offset");

typedef struct {
    uint32_t magic;
    uint32_t num_parts;
    uint32_t cap_parts;
    uint32_t reserved0;
    uint64_t reserved1;
} mds_ivt_rt_hdr_t;

_Static_assert(sizeof(mds_ivt_rt_hdr_t) == 24, "mds_ivt_rt_hdr_t must be 24 bytes");

typedef struct {
    mds_ivt_rt_hdr_t* hdr;
    uint64_t* min_lo;
    uint64_t* max_hi;
    uint64_t* prefix_max_hi;
    uint32_t* part_ids;
    size_t off_min;
    size_t off_max;
    size_t off_pmax;
    size_t off_pids;
    size_t total_bytes;
} mds_ivt_rt_t;

static inline mds_ivt_smeta_t* mds_iv_sm(ivt_store_t* st)
{
    return (mds_ivt_smeta_t*)ivt_store_smeta(st);
}

static inline const mds_ivt_smeta_t* mds_iv_sm_const(const ivt_store_t* st)
{
    return (const mds_ivt_smeta_t*)ivt_store_smeta_const(st);
}

static inline ivt_dpart_hdr_t* mds_iv_dhdr(void* pbase)
{
    return (ivt_dpart_hdr_t*)pbase;
}

static inline const ivt_dpart_hdr_t* mds_iv_dhdr_const(const void* pbase)
{
    return (const ivt_dpart_hdr_t*)pbase;
}

static inline mds_ivt_phdr_t* mds_iv_phdr(void* pbase)
{
    return (mds_ivt_phdr_t*)(void*)((uint8_t*)pbase + sizeof(ivt_dpart_hdr_t));
}

static inline const mds_ivt_phdr_t* mds_iv_phdr_const(const void* pbase)
{
    return (const mds_ivt_phdr_t*)(const void*)((const uint8_t*)pbase + sizeof(ivt_dpart_hdr_t));
}

static inline uint32_t mds_iv_cap_for_end(uint32_t part_end)
{
    return (part_end > MDS_IVT_DATA_OFF) ? ((part_end - MDS_IVT_DATA_OFF) / (uint32_t)sizeof(mds_ivt_entry_t)) : 0u;
}

static inline uint32_t mds_iv_pow2_fit(uint64_t count, uint32_t psize)
{
    uint64_t need = (uint64_t)MDS_IVT_DATA_OFF + count * (uint64_t)sizeof(mds_ivt_entry_t);
    uint32_t e = IVT_MIN_PART_SIZE;
    while ((uint64_t)e < need && e < psize)
        e <<= 1;
    if (e > psize)
        e = psize;
    return e;
}

static inline double* mds_iv_los(void* pbase)
{
    return (double*)(void*)((uint8_t*)pbase + MDS_IVT_DATA_OFF);
}

static inline const double* mds_iv_los_const(const void* pbase)
{
    return (const double*)(const void*)((const uint8_t*)pbase + MDS_IVT_DATA_OFF);
}

static inline double* mds_iv_his(void* pbase, uint32_t cap)
{
    return (double*)(void*)((uint8_t*)pbase + MDS_IVT_DATA_OFF + (size_t)cap * sizeof(double));
}

static inline const double* mds_iv_his_const(const void* pbase, uint32_t cap)
{
    return (const double*)(const void*)((const uint8_t*)pbase + MDS_IVT_DATA_OFF + (size_t)cap * sizeof(double));
}

static inline ivt_dval_t* mds_iv_vals(void* pbase, uint32_t cap)
{
    return (ivt_dval_t*)(void*)((uint8_t*)pbase + MDS_IVT_DATA_OFF + (size_t)cap * 2u * sizeof(double));
}

static inline const ivt_dval_t* mds_iv_vals_const(const void* pbase, uint32_t cap)
{
    return (const ivt_dval_t*)(const void*)((const uint8_t*)pbase + MDS_IVT_DATA_OFF + (size_t)cap * 2u * sizeof(double));
}

static inline int mds_iv_rt_layout(uint32_t cap_parts, mds_ivt_rt_t* out)
{
    if (cap_parts == 0u || cap_parts > (1u << 22))
        return IVT_ERR_CORRUPT;
    size_t cap = (size_t)cap_parts;
    size_t off = sizeof(mds_ivt_rt_hdr_t);
    out->off_min = off;
    off += cap * sizeof(uint64_t);
    out->off_max = off;
    off += cap * sizeof(uint64_t);
    out->off_pmax = off;
    off += cap * sizeof(uint64_t);
    out->off_pids = off;
    off += cap * sizeof(uint32_t);
    out->total_bytes = off;
    return IVT_OK;
}

static inline int mds_iv_rt_bind(void* base, size_t rbytes, mds_ivt_rt_t* out)
{
    if (__builtin_expect(!base || rbytes < sizeof(mds_ivt_rt_hdr_t), 0))
        return IVT_ERR_CORRUPT;
    mds_ivt_rt_hdr_t* h = (mds_ivt_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_IVT_RT_MAGIC || h->reserved0 != 0u || h->reserved1 != 0u
            || h->num_parts > h->cap_parts, 0))
        return IVT_ERR_CORRUPT;
    if (__builtin_expect(mds_iv_rt_layout(h->cap_parts, out) != IVT_OK || out->total_bytes > rbytes, 0))
        return IVT_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    out->hdr = h;
    out->min_lo = (uint64_t*)(void*)(p + out->off_min);
    out->max_hi = (uint64_t*)(void*)(p + out->off_max);
    out->prefix_max_hi = (uint64_t*)(void*)(p + out->off_pmax);
    out->part_ids = (uint32_t*)(void*)(p + out->off_pids);
    return IVT_OK;
}

static inline int mds_iv_rt_get(ivt_store_t* st, mds_ivt_rt_t* out)
{
    size_t rb = 0u;
    void* base = ivt_store_routing_ptr(st, &rb);
    return mds_iv_rt_bind(base, rb, out);
}

static inline int mds_iv_rt_get_const(const ivt_store_t* st, mds_ivt_rt_t* out)
{
    size_t rb = 0u;
    const void* base = ivt_store_routing_ptr_const(st, &rb);
    return mds_iv_rt_bind((void*)(uintptr_t)base, rb, out);
}

static int mds_iv_rt_ensure(ivt_store_t* st, uint32_t min_parts)
{
    mds_ivt_rt_t old_rt;
    int rc = mds_iv_rt_get(st, &old_rt);
    if (rc != IVT_OK)
        return rc;
    uint32_t np = old_rt.hdr->num_parts;
    uint32_t old_cap = old_rt.hdr->cap_parts;
    if (old_cap >= min_parts)
        return IVT_OK;
    uint32_t new_cap = old_cap;
    while (new_cap < min_parts) {
        if (new_cap > (1u << 21))
            return IVT_ERR_FULL;
        new_cap <<= 1;
    }
    mds_ivt_rt_t nlay;
    rc = mds_iv_rt_layout(new_cap, &nlay);
    if (rc != IVT_OK)
        return rc;
    uint8_t* snap = (uint8_t*)malloc(old_rt.total_bytes);
    if (!snap)
        return IVT_ERR_OOM;
    memcpy(snap, old_rt.hdr, old_rt.total_bytes);
    rc = ivt_store_routing_resize(st, nlay.total_bytes);
    if (rc != IVT_OK) {
        free(snap);
        return rc;
    }
    mds_ivt_rt_t src;
    rc = mds_iv_rt_bind(snap, old_rt.total_bytes, &src);
    if (rc != IVT_OK) {
        free(snap);
        return rc;
    }
    void* nbase = ivt_store_routing_ptr(st, NULL);
    memset(nbase, 0, nlay.total_bytes);
    mds_ivt_rt_hdr_t* nh = (mds_ivt_rt_hdr_t*)nbase;
    nh->magic = MDS_IVT_RT_MAGIC;
    nh->num_parts = np;
    nh->cap_parts = new_cap;
    mds_ivt_rt_t dst;
    rc = mds_iv_rt_bind(nbase, nlay.total_bytes, &dst);
    if (rc != IVT_OK) {
        free(snap);
        return rc;
    }
    if (np > 0u) {
        memcpy(dst.min_lo, src.min_lo, (size_t)np * sizeof(uint64_t));
        memcpy(dst.max_hi, src.max_hi, (size_t)np * sizeof(uint64_t));
        memcpy(dst.prefix_max_hi, src.prefix_max_hi, (size_t)np * sizeof(uint64_t));
        memcpy(dst.part_ids, src.part_ids, (size_t)np * sizeof(uint32_t));
    }
    free(snap);
    ivt_store_mark_routing_dirty(st, 0u, dst.total_bytes);
    return IVT_OK;
}

static inline int mds_iv_part_valid(const ivt_store_t* st, uint32_t pid, const void* pbase)
{
    uint32_t ps = ivt_store_part_size(st);
    const ivt_dpart_hdr_t* dh = mds_iv_dhdr_const(pbase);
    const mds_ivt_phdr_t* ph = mds_iv_phdr_const(pbase);
    if (__builtin_expect(dh->magic != IVT_DPART_MAGIC || dh->part_id != pid
            || dh->ds_kind != (uint32_t)IVT_KIND_INTERVALTREE, 0))
        return 0;
    if (__builtin_expect(ph->magic != MDS_IVT_MAGIC || ph->flags != 0u || ph->pad != 0u || ph->reserved != 0u, 0))
        return 0;
    if (__builtin_expect(ph->part_end < IVT_MIN_PART_SIZE || ph->part_end > ps || !ivt_is_pow2_u32(ph->part_end), 0))
        return 0;
    uint32_t exp_cap = mds_iv_cap_for_end(ph->part_end);
    return ph->cap == exp_cap && ph->count <= ph->cap;
}

static void mds_iv_init_part(ivt_store_t* st, uint32_t pid, void* pbase, uint32_t init_end)
{
    uint32_t ps = ivt_store_part_size(st);
    if (init_end < IVT_MIN_PART_SIZE)
        init_end = IVT_MIN_PART_SIZE;
    if (init_end > ps)
        init_end = ps;
    ivt_dpart_hdr_init(mds_iv_dhdr(pbase), pid, IVT_KIND_INTERVALTREE, init_end);
    mds_ivt_phdr_t* ph = mds_iv_phdr(pbase);
    memset(ph, 0, sizeof(*ph));
    ph->magic = MDS_IVT_MAGIC;
    ph->count = 0u;
    ph->part_end = init_end;
    ph->cap = mds_iv_cap_for_end(init_end);
    ivt_part_set_used(st, pid, init_end);
}

static void mds_iv_resize_part_soa(ivt_store_t* st, uint32_t pid, void* pbase, uint32_t new_end)
{
    mds_ivt_phdr_t* ph = mds_iv_phdr(pbase);
    uint32_t old_cap = ph->cap;
    uint32_t new_cap = mds_iv_cap_for_end(new_end);
    uint32_t cnt = ph->count;
    if (new_cap == old_cap)
        return;
    if (new_cap > old_cap) {
        if (cnt > 0u) {
            memmove(mds_iv_vals(pbase, new_cap), mds_iv_vals(pbase, old_cap), (size_t)cnt * sizeof(ivt_dval_t));
            memmove(mds_iv_his(pbase, new_cap), mds_iv_his(pbase, old_cap), (size_t)cnt * sizeof(double));
        }
    } else {
        if (cnt > 0u) {
            memmove(mds_iv_his(pbase, new_cap), mds_iv_his(pbase, old_cap), (size_t)cnt * sizeof(double));
            memmove(mds_iv_vals(pbase, new_cap), mds_iv_vals(pbase, old_cap), (size_t)cnt * sizeof(ivt_dval_t));
        }
    }
    ph->part_end = new_end;
    ph->cap = new_cap;
    mds_iv_dhdr(pbase)->used_bytes = new_end;
    ivt_part_set_used(st, pid, new_end);
}

static void mds_iv_recompute_prefix_max(ivt_store_t* st, mds_ivt_rt_t* rt, uint32_t start_slot, int monotonic)
{
    uint32_t np = rt->hdr->num_parts;
    uint64_t cur = start_slot ? rt->prefix_max_hi[start_slot - 1u] : 0u;
    uint32_t end_i = start_slot;
    for (uint32_t i = start_slot; i < np; i++) {
        uint64_t mh = rt->max_hi[i];
        if (mh > cur)
            cur = mh;
        if (monotonic && i > start_slot && rt->prefix_max_hi[i] >= cur)
            break;
        if (rt->prefix_max_hi[i] != cur) {
            rt->prefix_max_hi[i] = cur;
            end_i = i + 1u;
        }
    }
    if (end_i > start_slot) {
        ivt_store_mark_routing_dirty(st, rt->off_pmax + (size_t)start_slot * sizeof(uint64_t),
            (size_t)(end_i - start_slot) * sizeof(uint64_t));
    }
}

static void mds_iv_sync_part_meta(ivt_store_t* st, mds_ivt_rt_t* rt, uint32_t pslot, uint32_t pid, void* pbase)
{
    const mds_ivt_phdr_t* ph = mds_iv_phdr_const(pbase);
    uint32_t cnt = ph->count;
    uint64_t mn = 0u, mx = 0u;
    if (cnt > 0u) {
        const double* los = mds_iv_los_const(pbase);
        const double* his = mds_iv_his_const(pbase, ph->cap);
        mn = ivt_f64_to_ord(los[0]);
        mx = ivt_f64_to_ord(his[0]);
        for (uint32_t i = 1u; i < cnt; i++) {
            uint64_t h = ivt_f64_to_ord(his[i]);
            if (h > mx)
                mx = h;
        }
    }
    ivt_dpart_hdr_t* dh = mds_iv_dhdr(pbase);
    dh->item_count = cnt;
    dh->used_bytes = ph->part_end;
    dh->key_lo = mn;
    dh->key_hi = mx;
    ivt_part_entry_t* pe = ivt_store_part_entry(st, pid);
    if (pe) {
        pe->item_count = cnt;
        pe->used_bytes = ph->part_end;
        pe->key_lo = mn;
        pe->key_hi = mx;
        ivt_store_mark_part_meta_dirty(st, pid);
    }
    if (rt && pslot < rt->hdr->num_parts) {
        rt->min_lo[pslot] = mn;
        rt->max_hi[pslot] = mx;
        ivt_store_mark_routing_dirty(st, rt->off_min + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
        ivt_store_mark_routing_dirty(st, rt->off_max + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
        mds_iv_recompute_prefix_max(st, rt, pslot, 0);
    }
}

static inline uint32_t mds_iv_find_part_rt(const mds_ivt_rt_t* rt, uint64_t lok)
{
    uint32_t np = rt->hdr->num_parts;
    if (np <= 1u)
        return 0u;
    const uint64_t* min_lo = rt->min_lo;
    uint32_t l = 0u, r = np - 1u;
    while (l < r) {
        uint32_t mid = l + ((r - l + 1u) >> 1);
        if (min_lo[mid] <= lok)
            l = mid;
        else
            r = mid - 1u;
    }
    return l;
}

static int mds_iv_split_part(ivt_store_t* st, uint32_t pslot)
{
    mds_ivt_rt_t rt;
    int rc = mds_iv_rt_get_const(st, &rt);
    if (rc != IVT_OK || pslot >= rt.hdr->num_parts)
        return IVT_ERR_CORRUPT;
    uint32_t np = rt.hdr->num_parts;
    uint32_t pid0 = rt.part_ids[pslot];

    rc = mds_iv_rt_ensure(st, np + 1u);
    if (rc != IVT_OK)
        return rc;

    uint32_t pid1 = IVT_INVALID_ID;
    rc = ivt_part_alloc(st, IVT_PART_ACTIVE, &pid1);
    if (rc != IVT_OK)
        return rc;
    void* p0 = NULL;
    void* p1 = NULL;
    rc = ivt_part_acquire_rw(st, pid0, &p0);
    if (rc != IVT_OK) {
        (void)ivt_part_free(st, pid1);
        return rc;
    }
    if (!mds_iv_part_valid(st, pid0, p0)) {
        ivt_part_release_rw(st, pid0, 0);
        (void)ivt_part_free(st, pid1);
        return IVT_ERR_CORRUPT;
    }
    rc = ivt_part_acquire_rw(st, pid1, &p1);
    if (rc != IVT_OK) {
        ivt_part_release_rw(st, pid0, 0);
        (void)ivt_part_free(st, pid1);
        return rc;
    }

    rc = mds_iv_rt_get(st, &rt);
    if (rc != IVT_OK || pslot >= rt.hdr->num_parts || rt.hdr->num_parts != np) {
        ivt_part_release_rw(st, pid1, 0);
        ivt_part_release_rw(st, pid0, 0);
        (void)ivt_part_free(st, pid1);
        return rc != IVT_OK ? rc : IVT_ERR_CORRUPT;
    }

    uint32_t ps = ivt_store_part_size(st);
    mds_ivt_phdr_t* h0 = mds_iv_phdr(p0);
    uint32_t left = h0->count / 2u;
    uint32_t right = h0->count - left;
    uint32_t end1 = mds_iv_pow2_fit(right, ps);
    mds_iv_init_part(st, pid1, p1, end1);
    mds_ivt_phdr_t* h1 = mds_iv_phdr(p1);
    uint32_t cap0 = h0->cap;
    uint32_t cap1 = h1->cap;

    memcpy(mds_iv_los(p1), mds_iv_los_const(p0) + left, (size_t)right * sizeof(double));
    memcpy(mds_iv_his(p1, cap1), mds_iv_his_const(p0, cap0) + left, (size_t)right * sizeof(double));
    memcpy(mds_iv_vals(p1, cap1), mds_iv_vals_const(p0, cap0) + left, (size_t)right * sizeof(ivt_dval_t));
    h0->count = left;
    h1->count = right;

    if (pslot + 1u < np) {
        size_t mv = (size_t)(np - pslot - 1u);
        memmove(&rt.min_lo[pslot + 2u], &rt.min_lo[pslot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.max_hi[pslot + 2u], &rt.max_hi[pslot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.prefix_max_hi[pslot + 2u], &rt.prefix_max_hi[pslot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.part_ids[pslot + 2u], &rt.part_ids[pslot + 1u], mv * sizeof(uint32_t));
    }
    rt.part_ids[pslot + 1u] = pid1;
    rt.hdr->num_parts = np + 1u;
    mds_iv_sm(st)->num_parts = np + 1u;
    mds_iv_sync_part_meta(st, &rt, pslot, pid0, p0);
    mds_iv_sync_part_meta(st, &rt, pslot + 1u, pid1, p1);
    ivt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    ivt_store_mark_meta_dirty(st);

    ivt_part_release_rw(st, pid1, 1);
    ivt_part_release_rw(st, pid0, 1);
    return IVT_OK;
}

int mds_ivt_init(ivt_store_t* st)
{
    if (!st)
        return IVT_ERR_INVALID;
    mds_ivt_smeta_t* sm = mds_iv_sm(st);
    if (sm->magic == MDS_IVT_MAGIC)
        return IVT_OK;
    if (ivt_store_is_readonly(st))
        return IVT_ERR_RDONLY;

    uint32_t pid = IVT_INVALID_ID;
    int rc = ivt_part_alloc(st, IVT_PART_ACTIVE, &pid);
    if (rc != IVT_OK)
        return rc;
    void* pbase = NULL;
    rc = ivt_part_acquire_rw(st, pid, &pbase);
    if (rc != IVT_OK) {
        (void)ivt_part_free(st, pid);
        return rc;
    }
    mds_iv_init_part(st, pid, pbase, IVT_MIN_PART_SIZE);
    ivt_part_release_rw(st, pid, 1);

    mds_ivt_rt_t lay;
    rc = mds_iv_rt_layout(4u, &lay);
    if (rc != IVT_OK) {
        (void)ivt_part_free(st, pid);
        return rc;
    }
    rc = ivt_store_routing_resize(st, lay.total_bytes);
    if (rc != IVT_OK) {
        (void)ivt_part_free(st, pid);
        return rc;
    }
    void* rbase = ivt_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_ivt_rt_hdr_t* rh = (mds_ivt_rt_hdr_t*)rbase;
    rh->magic = MDS_IVT_RT_MAGIC;
    rh->num_parts = 1u;
    rh->cap_parts = 4u;
    mds_ivt_rt_t rt;
    rc = mds_iv_rt_bind(rbase, lay.total_bytes, &rt);
    if (rc != IVT_OK) {
        (void)ivt_part_free(st, pid);
        return rc;
    }
    rt.part_ids[0] = pid;
    ivt_store_mark_routing_dirty(st, 0u, lay.total_bytes);

    sm = mds_iv_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_IVT_MAGIC;
    sm->num_parts = 1u;
    sm->active_blob_part = IVT_INVALID_ID;
    ivt_store_mark_meta_dirty(st);
    return IVT_OK;
}

int mds_ivt_validate_open(const ivt_store_t* st)
{
    if (!st)
        return IVT_ERR_CORRUPT;
    const mds_ivt_smeta_t* sm = mds_iv_sm_const(st);
    if (sm->magic != MDS_IVT_MAGIC || sm->flags != 0u || sm->num_parts == 0u)
        return IVT_ERR_CORRUPT;
    mds_ivt_rt_t rt;
    if (mds_iv_rt_get_const(st, &rt) != IVT_OK || rt.hdr->num_parts != sm->num_parts)
        return IVT_ERR_CORRUPT;
    uint32_t pcnt = ivt_store_part_count(st);
    if (sm->active_blob_part != IVT_INVALID_ID && sm->active_blob_part >= pcnt)
        return IVT_ERR_CORRUPT;
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return IVT_ERR_OOM;
    uint64_t total_sz = 0u;
    uint64_t run_pmax = 0u;
    uint64_t prev_min = 0u;
    int prev_nonempty = 0;
    uint32_t np = sm->num_parts;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = rt.part_ids[i];
        if (pid >= pcnt || seen[pid] || pid == sm->active_blob_part) {
            free(seen);
            return IVT_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const ivt_part_entry_t* pe = ivt_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & IVT_PART_FREE) != 0u) {
            free(seen);
            return IVT_ERR_CORRUPT;
        }
        if (np > 1u && pe->item_count == 0u) {
            free(seen);
            return IVT_ERR_CORRUPT;
        }
        if (pe->key_lo != rt.min_lo[i] || pe->key_hi != rt.max_hi[i]) {
            free(seen);
            return IVT_ERR_CORRUPT;
        }
        total_sz += pe->item_count;
        if (pe->item_count > 0u) {
            if (rt.min_lo[i] > rt.max_hi[i]) {
                free(seen);
                return IVT_ERR_CORRUPT;
            }
            if (prev_nonempty && prev_min > rt.min_lo[i]) {
                free(seen);
                return IVT_ERR_CORRUPT;
            }
            prev_min = rt.min_lo[i];
            prev_nonempty = 1;
        } else {
            if (rt.min_lo[i] != 0u || rt.max_hi[i] != 0u || rt.prefix_max_hi[i] != 0u) {
                free(seen);
                return IVT_ERR_CORRUPT;
            }
        }
        if (rt.max_hi[i] > run_pmax)
            run_pmax = rt.max_hi[i];
        if (rt.prefix_max_hi[i] != run_pmax) {
            free(seen);
            return IVT_ERR_CORRUPT;
        }
    }
    free(seen);
    if (total_sz != sm->size)
        return IVT_ERR_CORRUPT;
    return IVT_OK;
}

uint64_t mds_ivt_size(const ivt_store_t* st)
{
    return st ? mds_iv_sm_const(st)->size : 0u;
}

uint32_t* mds_ivt_blob_part_ptr(ivt_store_t* st)
{
    return &mds_iv_sm(st)->active_blob_part;
}

int mds_ivt_insert(ivt_store_t* st, double lo, double hi, ivt_dval_t val)
{
    if (!st || isnan(lo) || isnan(hi) || lo > hi)
        return IVT_ERR_INVALID;
    if (ivt_store_is_readonly(st))
        return IVT_ERR_RDONLY;
    if (mds_iv_sm_const(st)->num_parts == 0u)
        return IVT_ERR_CORRUPT;

    lo = mds_ivt_norm_zero(lo);
    hi = mds_ivt_norm_zero(hi);
    uint64_t lok = ivt_f64_to_ord(lo);
    uint64_t hik = ivt_f64_to_ord(hi);
    uint32_t ps = ivt_store_part_size(st);

    for (int attempt = 0; attempt < 8; attempt++) {
        mds_ivt_rt_t rt;
        int rc = mds_iv_rt_get(st, &rt);
        if (rc != IVT_OK)
            return rc;
        uint32_t pslot = mds_iv_find_part_rt(&rt, lok);
        uint32_t pid = rt.part_ids[pslot];
        void* pbase = NULL;
        rc = ivt_part_acquire_rw(st, pid, &pbase);
        if (rc != IVT_OK)
            return rc;
        if (!mds_iv_part_valid(st, pid, pbase)) {
            ivt_part_release_rw(st, pid, 0);
            return IVT_ERR_CORRUPT;
        }
        mds_ivt_phdr_t* ph = mds_iv_phdr(pbase);
        if (ph->count >= ph->cap) {
            if (ph->part_end < ps) {
                uint32_t new_end = ph->part_end << 1;
                if (new_end > ps)
                    new_end = ps;
                mds_iv_resize_part_soa(st, pid, pbase, new_end);
            } else {
                ivt_part_release_rw(st, pid, 0);
                rc = mds_iv_split_part(st, pslot);
                if (rc != IVT_OK)
                    return rc;
                continue;
            }
        }
        uint32_t cap = ph->cap;
        uint32_t cnt = ph->count;
        double* los = mds_iv_los(pbase);
        double* his = mds_iv_his(pbase, cap);
        ivt_dval_t* vals = mds_iv_vals(pbase, cap);
        uint32_t l = 0u, r = cnt;
        while (l < r) {
            uint32_t mid = l + ((r - l) >> 1);
            if (los[mid] < lo || (los[mid] == lo && his[mid] <= hi))
                l = mid + 1u;
            else
                r = mid;
        }
        if (l < cnt) {
            size_t mv = (size_t)(cnt - l);
            memmove(&los[l + 1u], &los[l], mv * sizeof(double));
            memmove(&his[l + 1u], &his[l], mv * sizeof(double));
            memmove(&vals[l + 1u], &vals[l], mv * sizeof(ivt_dval_t));
        }
        los[l] = lo;
        his[l] = hi;
        vals[l] = val;
        uint32_t new_cnt = cnt + 1u;
        ph->count = new_cnt;

        ivt_dpart_hdr_t* dh = mds_iv_dhdr(pbase);
        dh->item_count = new_cnt;
        uint64_t new_min = (new_cnt == 1u || lok < dh->key_lo) ? lok : dh->key_lo;
        uint64_t new_max = (new_cnt == 1u || hik > dh->key_hi) ? hik : dh->key_hi;
        dh->key_lo = new_min;
        dh->key_hi = new_max;
        ivt_part_release_rw(st, pid, 1);

        ivt_part_entry_t* pe = ivt_store_part_entry(st, pid);
        if (pe) {
            pe->item_count = new_cnt;
            pe->key_lo = new_min;
            pe->key_hi = new_max;
            ivt_store_mark_part_meta_dirty(st, pid);
        }
        if (pslot < rt.hdr->num_parts) {
            int upd_pmax = (new_cnt == 1u || new_max > rt.max_hi[pslot]);
            if (new_cnt == 1u || new_min < rt.min_lo[pslot]) {
                rt.min_lo[pslot] = new_min;
                ivt_store_mark_routing_dirty(st, rt.off_min + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
            }
            if (upd_pmax) {
                rt.max_hi[pslot] = new_max;
                ivt_store_mark_routing_dirty(st, rt.off_max + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
                mds_iv_recompute_prefix_max(st, &rt, pslot, 1);
            }
        }
        mds_iv_sm(st)->size++;
        return IVT_OK;
    }
    return IVT_ERR_FULL;
}

// O(log P + K) augmented interval query: prefix_max_hi binary search + SoA lo[]/hi[] scan!
int mds_ivt_overlapping(ivt_store_t* st, double lo, double hi, mds_ivt_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    if (!st || isnan(lo) || isnan(hi) || lo > hi)
        return IVT_OK;
    if (mds_iv_sm_const(st)->size == 0u)
        return IVT_OK;

    lo = mds_ivt_norm_zero(lo);
    hi = mds_ivt_norm_zero(hi);
    uint64_t lok = ivt_f64_to_ord(lo);
    uint64_t hik = ivt_f64_to_ord(hi);

    mds_ivt_rt_t rt;
    int rc = mds_iv_rt_get_const(st, &rt);
    if (rc != IVT_OK)
        return rc;
    uint32_t np = rt.hdr->num_parts;
    if (np == 0u || rt.prefix_max_hi[np - 1u] < lok)
        return IVT_OK;

    // Binary search first partition whose prefix_max_hi >= lok (skips ALL disjoint left partitions in O(log P)!)
    uint32_t p0 = 0u, p1 = np - 1u;
    while (p0 < p1) {
        uint32_t mid = p0 + ((p1 - p0) >> 1);
        if (rt.prefix_max_hi[mid] < lok)
            p0 = mid + 1u;
        else
            p1 = mid;
    }

    mds_ivt_entry_t* arr = NULL;
    size_t n = 0u, cap = 0u;
    for (uint32_t p = p0; p < np; p++) {
        if (rt.min_lo[p] > hik)
            break;
        if (rt.max_hi[p] < lok)
            continue;
        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = ivt_part_acquire_ro(st, pid, &pbase);
        if (rc != IVT_OK) {
            free(arr);
            return rc;
        }
        if (!mds_iv_part_valid(st, pid, pbase)) {
            ivt_part_release_ro(st, pid);
            free(arr);
            return IVT_ERR_CORRUPT;
        }
        const mds_ivt_phdr_t* ph = mds_iv_phdr_const(pbase);
        uint32_t cnt = ph->count;
        uint32_t pcap = ph->cap;
        const double* los = mds_iv_los_const(pbase);
        const double* his = mds_iv_his_const(pbase, pcap);
        const ivt_dval_t* vals = mds_iv_vals_const(pbase, pcap);

        // Upper bound on sorted los[] where los[i] <= hi (skip all non-overlapping right tail!)
        uint32_t u0 = 0u, u1 = cnt;
        while (u0 < u1) {
            uint32_t mid = u0 + ((u1 - u0) >> 1);
            if (los[mid] <= hi)
                u0 = mid + 1u;
            else
                u1 = mid;
        }
        for (uint32_t i = 0u; i < u0; i++) {
            if (his[i] >= lo) {
                if (n == cap) {
                    size_t nc = cap ? (cap << 1) : 32u;
                    if (nc > SIZE_MAX / sizeof(mds_ivt_entry_t)) {
                        ivt_part_release_ro(st, pid);
                        free(arr);
                        return IVT_ERR_OOM;
                    }
                    mds_ivt_entry_t* na = arr ? (mds_ivt_entry_t*)realloc(arr, nc * sizeof(mds_ivt_entry_t))
                                              : (mds_ivt_entry_t*)malloc(nc * sizeof(mds_ivt_entry_t));
                    if (!na) {
                        ivt_part_release_ro(st, pid);
                        free(arr);
                        return IVT_ERR_OOM;
                    }
                    arr = na;
                    cap = nc;
                }
                arr[n].lo = los[i];
                arr[n].hi = his[i];
                arr[n].val = vals[i];
                n++;
            }
        }
        ivt_part_release_ro(st, pid);
    }
    *out_items = arr;
    *out_n = n;
    return IVT_OK;
}

int mds_ivt_clear(ivt_store_t* st)
{
    if (!st)
        return IVT_ERR_INVALID;
    if (ivt_store_is_readonly(st))
        return IVT_ERR_RDONLY;

    mds_ivt_rt_t rt;
    uint32_t* pids = NULL;
    uint32_t np = 0u;
    if (mds_iv_rt_get_const(st, &rt) == IVT_OK && rt.hdr->num_parts > 0u) {
        np = rt.hdr->num_parts;
        pids = (uint32_t*)malloc((size_t)np * sizeof(uint32_t));
        if (!pids)
            return IVT_ERR_OOM;
        memcpy(pids, rt.part_ids, (size_t)np * sizeof(uint32_t));
    }
    if (mds_iv_sm_const(st)->size > 0u && pids) {
        ivt_dval_t* refs = NULL;
        size_t nrefs = 0u, caprefs = 0u;
        for (uint32_t i = 0u; i < np; i++) {
            const void* pbase = NULL;
            if (ivt_part_acquire_ro(st, pids[i], &pbase) != IVT_OK)
                continue;
            if (mds_iv_part_valid(st, pids[i], pbase)) {
                const mds_ivt_phdr_t* ph = mds_iv_phdr_const(pbase);
                const ivt_dval_t* vals = mds_iv_vals_const(pbase, ph->cap);
                uint32_t cnt = ph->count;
                for (uint32_t k = 0u; k < cnt; k++) {
                    if (ivt_dval_is_ref(vals[k])) {
                        if (nrefs == caprefs) {
                            size_t nc = caprefs ? (caprefs << 1) : 64u;
                            ivt_dval_t* nr = refs ? (ivt_dval_t*)realloc(refs, nc * sizeof(ivt_dval_t))
                                              : (ivt_dval_t*)malloc(nc * sizeof(ivt_dval_t));
                            if (!nr)
                                break;
                            refs = nr;
                            caprefs = nc;
                        }
                        refs[nrefs++] = vals[k];
                    }
                }
            }
            ivt_part_release_ro(st, pids[i]);
            for (size_t r = 0u; r < nrefs; r++)
                ivt_dval_release(st, refs[r]);
            nrefs = 0u;
        }
        free(refs);
    }
    for (uint32_t i = 0u; i < np; i++)
        (void)ivt_part_free(st, pids[i]);
    free(pids);
    ivt_store_val_sweep(st, 0);

    size_t rb = 0u;
    void* rbase = ivt_store_routing_ptr(st, &rb);
    if (rbase && rb >= sizeof(mds_ivt_rt_hdr_t)) {
        memset(rbase, 0, sizeof(mds_ivt_rt_hdr_t));
        ivt_store_mark_routing_dirty(st, 0u, sizeof(mds_ivt_rt_hdr_t));
    }
    memset(mds_iv_sm(st), 0, sizeof(mds_ivt_smeta_t));
    return mds_ivt_init(st);
}

static int mds_iv_rebuild_routing(ivt_store_t* st, const uint32_t* pids, uint32_t np)
{
    if (np == 0u)
        return IVT_ERR_CORRUPT;
    uint32_t cap = 4u;
    while (cap < np) {
        if (cap > (1u << 21))
            return IVT_ERR_FULL;
        cap <<= 1;
    }
    mds_ivt_rt_t lay;
    int rc = mds_iv_rt_layout(cap, &lay);
    if (rc != IVT_OK)
        return rc;

    // Stage complete routing image in heap in ONE O(P) pass before touching idx.mds!
    uint8_t* stage = (uint8_t*)calloc(1u, lay.total_bytes);
    if (!stage)
        return IVT_ERR_OOM;
    mds_ivt_rt_hdr_t* srh = (mds_ivt_rt_hdr_t*)(void*)stage;
    srh->magic = MDS_IVT_RT_MAGIC;
    srh->num_parts = np;
    srh->cap_parts = cap;
    mds_ivt_rt_t srt;
    rc = mds_iv_rt_bind(stage, lay.total_bytes, &srt);
    if (rc != IVT_OK) {
        free(stage);
        return rc;
    }

    uint64_t total_sz = 0u;
    uint64_t run_pmax = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = pids[i];
        const void* pbase = NULL;
        rc = ivt_part_acquire_ro(st, pid, &pbase);
        if (rc != IVT_OK) {
            free(stage);
            return rc;
        }
        if (!mds_iv_part_valid(st, pid, pbase)) {
            ivt_part_release_ro(st, pid);
            free(stage);
            return IVT_ERR_CORRUPT;
        }
        const mds_ivt_phdr_t* ph = mds_iv_phdr_const(pbase);
        uint32_t cnt = ph->count;
        uint64_t mn = 0u, mx = 0u;
        if (cnt > 0u) {
            const double* los = mds_iv_los_const(pbase);
            const double* his = mds_iv_his_const(pbase, ph->cap);
            mn = ivt_f64_to_ord(los[0]);
            mx = ivt_f64_to_ord(his[0]);
            for (uint32_t k = 1u; k < cnt; k++) {
                uint64_t h = ivt_f64_to_ord(his[k]);
                if (h > mx)
                    mx = h;
            }
        }
        if (mx > run_pmax)
            run_pmax = mx;
        srt.part_ids[i] = pid;
        srt.min_lo[i] = mn;
        srt.max_hi[i] = mx;
        srt.prefix_max_hi[i] = run_pmax;
        total_sz += cnt;
        ivt_part_release_ro(st, pid);
    }

    rc = ivt_store_routing_resize(st, lay.total_bytes);
    if (rc != IVT_OK) {
        free(stage);
        return rc;
    }
    void* rbase = ivt_store_routing_ptr(st, NULL);
    memcpy(rbase, stage, lay.total_bytes);
    free(stage);

    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = pids[i];
        void* pbase = NULL;
        if (ivt_part_acquire_rw(st, pid, &pbase) == IVT_OK) {
            mds_iv_sync_part_meta(st, NULL, i, pid, pbase);
            ivt_part_release_rw(st, pid, 1);
        }
    }
    mds_iv_sm(st)->num_parts = np;
    mds_iv_sm(st)->size = total_sz;
    ivt_store_mark_routing_dirty(st, 0u, lay.total_bytes);
    ivt_store_mark_meta_dirty(st);
    return IVT_OK;
}

typedef struct {
    uint32_t part_idx;
    uint32_t val_idx;
    ivt_dval_t old_dv;
    ivt_dval_t fresh_dv;
} mds_iv_swap_t;

_Static_assert(sizeof(mds_iv_swap_t) == 40, "mds_iv_swap_t must be 40 bytes");

int mds_ivt_compact(ivt_store_t* st)
{
    if (!st)
        return IVT_ERR_INVALID;
    if (ivt_store_is_readonly(st))
        return IVT_ERR_RDONLY;
    mds_ivt_rt_t rt;
    int rc = mds_iv_rt_get_const(st, &rt);
    if (rc != IVT_OK || rt.hdr->num_parts == 0u)
        return rc;

    uint32_t ps = ivt_store_part_size(st);
    uint32_t max_cap = mds_iv_cap_for_end(ps);
    uint32_t merge_budget = (max_cap * 85u) / 100u;
    uint32_t np = rt.hdr->num_parts;
    uint32_t* pids = (uint32_t*)calloc((size_t)np, sizeof(uint32_t));
    if (!pids)
        return IVT_ERR_OOM;
    memcpy(pids, rt.part_ids, (size_t)np * sizeof(uint32_t));

    int mutated = 0;

    // Pass 1: Merge adjacent sparse partitions & shrink part_end to minimum power of 2
    uint32_t out_n = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid1 = pids[i];
        void* p1 = NULL;
        rc = ivt_part_acquire_rw(st, pid1, &p1);
        if (rc != IVT_OK) {
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            goto rebuild_rt;
        }
        if (!mds_iv_part_valid(st, pid1, p1)) {
            ivt_part_release_rw(st, pid1, 0);
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            rc = IVT_ERR_CORRUPT;
            goto rebuild_rt;
        }
        mds_ivt_phdr_t* h1 = mds_iv_phdr(p1);
        if (h1->count == 0u && (out_n > 0u || i + 1u < np)) {
            ivt_part_release_rw(st, pid1, 0);
            (void)ivt_part_free(st, pid1);
            mutated = 1;
            continue;
        }
        if (out_n == 0u) {
            uint32_t want = mds_iv_pow2_fit(h1->count, ps);
            if (want < h1->part_end) {
                mds_iv_resize_part_soa(st, pid1, p1, want);
                ivt_part_release_rw(st, pid1, 1);
                mutated = 1;
            } else {
                ivt_part_release_rw(st, pid1, 0);
            }
            pids[out_n++] = pid1;
            continue;
        }
        uint32_t pid0 = pids[out_n - 1u];
        void* p0 = NULL;
        rc = ivt_part_acquire_rw(st, pid0, &p0);
        if (rc != IVT_OK) {
            ivt_part_release_rw(st, pid1, 0);
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            goto rebuild_rt;
        }
        if (!mds_iv_part_valid(st, pid0, p0)) {
            ivt_part_release_rw(st, pid0, 0);
            ivt_part_release_rw(st, pid1, 0);
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            rc = IVT_ERR_CORRUPT;
            goto rebuild_rt;
        }
        mds_ivt_phdr_t* h0 = mds_iv_phdr(p0);
        uint64_t comb = (uint64_t)h0->count + (uint64_t)h1->count;
        if (comb <= (uint64_t)merge_budget) {
            uint32_t want = mds_iv_pow2_fit(comb, ps);
            if (h0->part_end < want)
                mds_iv_resize_part_soa(st, pid0, p0, want);
            uint32_t cap0 = h0->cap;
            uint32_t cap1 = h1->cap;
            uint32_t c0 = h0->count;
            uint32_t c1 = h1->count;
            memcpy(mds_iv_los(p0) + c0, mds_iv_los_const(p1), (size_t)c1 * sizeof(double));
            memcpy(mds_iv_his(p0, cap0) + c0, mds_iv_his_const(p1, cap1), (size_t)c1 * sizeof(double));
            memcpy(mds_iv_vals(p0, cap0) + c0, mds_iv_vals_const(p1, cap1), (size_t)c1 * sizeof(ivt_dval_t));
            h0->count = c0 + c1;
            ivt_part_release_rw(st, pid0, 1);
            ivt_part_release_rw(st, pid1, 0);
            (void)ivt_part_free(st, pid1);
            mutated = 1;
        } else {
            uint32_t want = mds_iv_pow2_fit(h1->count, ps);
            if (want < h1->part_end) {
                mds_iv_resize_part_soa(st, pid1, p1, want);
                ivt_part_release_rw(st, pid1, 1);
                mutated = 1;
            } else {
                ivt_part_release_rw(st, pid1, 0);
            }
            ivt_part_release_rw(st, pid0, 0);
            pids[out_n++] = pid1;
        }
    }
    np = out_n;

    // Pass 2: Defragment external value blobs if fragmented (> 1 wasted blob partition)
    uint32_t pcnt = ivt_store_part_count(st);
    uint8_t* bseen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    uint64_t live_blob_bytes = 0u;
    uint64_t n_blob_parts = 0u;
    if (bseen) {
        for (uint32_t i = 0u; i < np; i++) {
            const void* pbase = NULL;
            if (ivt_part_acquire_ro(st, pids[i], &pbase) != IVT_OK)
                continue;
            const mds_ivt_phdr_t* ph = mds_iv_phdr_const(pbase);
            const ivt_dval_t* vals = mds_iv_vals_const(pbase, ph->cap);
            uint32_t cnt = ph->count;
            for (uint32_t k = 0u; k < cnt; k++) {
                ivt_dval_t v = vals[k];
                if (ivt_dval_is_ref(v)) {
                    uint32_t bpid = ivt_dval_ref_part(v);
                    uint32_t blen = ivt_dval_ref_len(v);
                    live_blob_bytes += (uint64_t)blen + 16u;
                    if (bpid < pcnt && !bseen[bpid]) {
                        bseen[bpid] = 1u;
                        n_blob_parts++;
                    }
                    if ((ivt_dval_meta(v) & IVT_VAL_META_CHUNKED) != 0u && blen > ps)
                        n_blob_parts += (uint64_t)(blen / ps);
                }
            }
            ivt_part_release_ro(st, pids[i]);
        }
        free(bseen);
    }
    if (n_blob_parts > 0u && n_blob_parts * (uint64_t)ps > live_blob_bytes + (uint64_t)ps) {
        uint32_t new_active = IVT_INVALID_ID;
        mds_iv_swap_t* swaps = NULL;
        size_t n_swaps = 0u, cap_swaps = 0u;
        for (uint32_t i = 0u; i < np && rc == IVT_OK; i++) {
            void* pbase = NULL;
            rc = ivt_part_acquire_rw(st, pids[i], &pbase);
            if (rc != IVT_OK)
                break;
            mds_ivt_phdr_t* ph = mds_iv_phdr(pbase);
            ivt_dval_t* vals = mds_iv_vals(pbase, ph->cap);
            uint32_t cnt = ph->count;
            int dirty = 0;
            for (uint32_t k = 0u; k < cnt; k++) {
                ivt_dval_t cur = vals[k];
                if (ivt_dval_is_ref(cur)) {
                    if (n_swaps == cap_swaps) {
                        size_t nc = cap_swaps ? (cap_swaps << 1) : 64u;
                        if (nc > SIZE_MAX / sizeof(mds_iv_swap_t)) {
                            rc = IVT_ERR_OOM;
                            break;
                        }
                        mds_iv_swap_t* nr = swaps ? (mds_iv_swap_t*)realloc(swaps, nc * sizeof(mds_iv_swap_t))
                                                  : (mds_iv_swap_t*)malloc(nc * sizeof(mds_iv_swap_t));
                        if (!nr) {
                            rc = IVT_ERR_OOM;
                            break;
                        }
                        swaps = nr;
                        cap_swaps = nc;
                    }
                    ivt_dval_t fresh = ivt_dval_undef();
                    rc = ivt_dval_clone(st, &new_active, cur, &fresh);
                    if (rc != IVT_OK)
                        break;
                    swaps[n_swaps].part_idx = i;
                    swaps[n_swaps].val_idx = k;
                    swaps[n_swaps].old_dv = cur;
                    swaps[n_swaps].fresh_dv = fresh;
                    n_swaps++;
                    vals[k] = fresh;
                    dirty = 1;
                }
            }
            ivt_part_release_rw(st, pids[i], dirty);
        }
        if (rc == IVT_OK) {
            for (size_t s = 0u; s < n_swaps; s++)
                ivt_dval_release(st, swaps[s].old_dv);
            if (new_active != IVT_INVALID_ID)
                mds_iv_sm(st)->active_blob_part = new_active;
        } else {
            for (size_t s = 0u; s < n_swaps; s++) {
                void* pbase = NULL;
                if (ivt_part_acquire_rw(st, pids[swaps[s].part_idx], &pbase) == IVT_OK) {
                    mds_ivt_phdr_t* ph = mds_iv_phdr(pbase);
                    mds_iv_vals(pbase, ph->cap)[swaps[s].val_idx] = swaps[s].old_dv;
                    ivt_part_release_rw(st, pids[swaps[s].part_idx], 1);
                }
                ivt_dval_release(st, swaps[s].fresh_dv);
            }
        }
        free(swaps);
    }

rebuild_rt:
    {
        int rrc = (rc == IVT_OK || mutated) ? mds_iv_rebuild_routing(st, pids, np) : IVT_OK;
        free(pids);
        return (rc != IVT_OK) ? rc : rrc;
    }
}
