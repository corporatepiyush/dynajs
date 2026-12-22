#include "mds-linear.h"

#include <math.h>
#include <stdlib.h>

static inline uint64_t mds_lin_fastdiv_inv(uint32_t d)
{
    return (UINT64_MAX / (uint64_t)d) + 1ull;
}

static inline uint32_t mds_lin_div_u32(uint32_t x, uint32_t d, uint64_t inv, uint32_t* out_rem)
{
    uint32_t q = (uint32_t)(((__uint128_t)x * (__uint128_t)inv) >> 64);
    *out_rem = x - q * d;
    return q;
}

static inline uint32_t mds_lin_div_u64(uint64_t x, uint32_t d, uint64_t inv, uint32_t* out_rem)
{
    uint32_t q = (uint32_t)(((__uint128_t)x * (__uint128_t)inv) >> 64);
    *out_rem = (uint32_t)(x - (uint64_t)q * (uint64_t)d);
    return q;
}

static inline int mds_lin_dpart_valid(const lin_store_t* st, uint32_t pid, lin_kind_t kind, const void* pbase)
{
    const lin_dpart_hdr_t* dh = (const lin_dpart_hdr_t*)pbase;
    uint32_t psize = lin_store_part_size(st);
    return dh->magic == LIN_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)kind
        && dh->used_bytes >= MDS_LIN_DPART_HDR_OFF && dh->used_bytes <= psize;
}

static int mds_lin_validate_parts(lin_store_t* st, const uint32_t* pids, uint32_t nparts, lin_kind_t kind,
    uint32_t blob_part)
{
    uint32_t pcnt = lin_store_part_count(st);
    if (blob_part != LIN_INVALID_ID && blob_part >= pcnt)
        return LIN_ERR_CORRUPT;
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return LIN_ERR_OOM;
    if (blob_part != LIN_INVALID_ID)
        seen[blob_part] = 1u;
    for (uint32_t p = 0u; p < nparts; p++) {
        uint32_t pid = pids[p];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return LIN_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const lin_part_entry_t* pe = lin_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & LIN_PART_FREE) != 0u) {
            free(seen);
            return LIN_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = lin_part_acquire_ro(st, pid, &pbase);
        if (rc != LIN_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_lin_dpart_valid(st, pid, kind, pbase);
        lin_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return LIN_ERR_CORRUPT;
        }
    }
    free(seen);
    return LIN_OK;
}

static inline int mds_lin_alloc_dpart(lin_store_t* st, lin_kind_t kind, uint32_t* out_pid)
{
    uint32_t pid = LIN_INVALID_ID;
    int rc = lin_part_alloc(st, LIN_PART_ACTIVE, &pid);
    if (rc != LIN_OK)
        return rc;
    void* pbase = NULL;
    rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK) {
        (void)lin_part_free(st, pid);
        return rc;
    }
    lin_dpart_hdr_init((lin_dpart_hdr_t*)pbase, pid, kind, MDS_LIN_DPART_HDR_OFF);
    lin_part_set_used(st, pid, MDS_LIN_DPART_HDR_OFF);
    lin_part_release_rw(st, pid, 1);
    *out_pid = pid;
    return LIN_OK;
}

static inline void mds_lin_bump_used(lin_store_t* st, uint32_t pid, void* pbase, uint32_t need_used)
{
    lin_dpart_hdr_t* dh = (lin_dpart_hdr_t*)pbase;
    if (need_used > dh->used_bytes) {
        dh->used_bytes = need_used;
        lin_part_set_used(st, pid, need_used);
    }
}

// =========================================================================
// Deque & RingBuffer (64B-hdr partitioned circular lin_dval_t array)
// =========================================================================

static inline mds_circ_smeta_t* mds_circ_sm(lin_store_t* st)
{
    return (mds_circ_smeta_t*)lin_store_smeta(st);
}

static inline const mds_circ_smeta_t* mds_circ_sm_const(const lin_store_t* st)
{
    return (const mds_circ_smeta_t*)lin_store_smeta_const(st);
}

static inline const uint32_t* mds_circ_pids(const lin_store_t* st)
{
    return (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
}

static inline lin_dval_t* mds_circ_arr_rw(void* pbase)
{
    return (lin_dval_t*)(void*)((uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline const lin_dval_t* mds_circ_arr_ro(const void* pbase)
{
    return (const lin_dval_t*)(const void*)((const uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline uint64_t mds_circ_wrap(uint64_t x, uint64_t cap, uint32_t fixed_cap)
{
    if (!fixed_cap)
        return x & (cap - 1u);
    return (x >= cap) ? (x - cap) : x;
}

static int mds_circ_read(lin_store_t* st, uint64_t slot, lin_dval_t* out)
{
    const mds_circ_smeta_t* sm = mds_circ_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u64(slot, sm->epp, sm->epp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return LIN_ERR_CORRUPT;
    uint32_t pid = mds_circ_pids(st)[pi];
    const void* pbase = NULL;
    int rc = lin_part_acquire_ro(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    *out = mds_circ_arr_ro(pbase)[loc];
    lin_part_release_ro(st, pid);
    return LIN_OK;
}

static int mds_circ_write(lin_store_t* st, uint64_t slot, lin_dval_t val)
{
    const mds_circ_smeta_t* sm = mds_circ_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u64(slot, sm->epp, sm->epp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return LIN_ERR_CORRUPT;
    uint32_t pid = mds_circ_pids(st)[pi];
    void* pbase = NULL;
    int rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_circ_arr_rw(pbase)[loc] = val;
    mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(lin_dval_t));
    lin_part_release_rw(st, pid, 1);
    return LIN_OK;
}

static int mds_circ_alloc_parts(lin_store_t* st, uint32_t num_parts, lin_kind_t kind, uint32_t** out_pids)
{
    uint32_t* pids = (uint32_t*)calloc((size_t)(num_parts ? num_parts : 1u), sizeof(uint32_t));
    if (!pids)
        return LIN_ERR_OOM;
    for (uint32_t i = 0u; i < num_parts; i++) {
        uint32_t pid = LIN_INVALID_ID;
        int rc = mds_lin_alloc_dpart(st, kind, &pid);
        if (rc != LIN_OK) {
            for (uint32_t j = 0u; j < i; j++)
                (void)lin_part_free(st, pids[j]);
            free(pids);
            return rc;
        }
        pids[i] = pid;
    }
    *out_pids = pids;
    return LIN_OK;
}

static inline void mds_lin_clear_dead_blob(lin_store_t* st, uint32_t* active_blob_part)
{
    uint32_t bp = *active_blob_part;
    if (bp == LIN_INVALID_ID)
        return;
    const lin_part_entry_t* bpe = lin_store_part_entry_const(st, bp);
    if (!bpe || (bpe->flags & LIN_PART_FREE) != 0u) {
        *active_blob_part = LIN_INVALID_ID;
        lin_store_mark_meta_dirty(st);
    }
}

static inline void mds_lin_release_dval(lin_store_t* st, uint32_t* active_blob_part, lin_dval_t v)
{
    if (!lin_dval_is_ref(v))
        return;
    lin_dval_release(st, v);
    mds_lin_clear_dead_blob(st, active_blob_part);
}

static int mds_deq_repack_to(lin_store_t* st, uint64_t new_cap, int clone_blobs)
{
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    mds_lin_clear_dead_blob(st, &sm->active_blob_part);
    uint32_t epp = sm->epp;
    uint64_t inv = sm->epp_inv;
    uint32_t fixed = sm->fixed_cap;
    lin_kind_t kind = fixed ? LIN_KIND_RINGBUFFER : LIN_KIND_DEQUE;
    uint32_t new_np = (uint32_t)((new_cap + epp - 1u) / epp);
    uint32_t old_np = sm->num_parts;
    uint32_t* old_pids = (uint32_t*)calloc((size_t)(old_np ? old_np : 1u), sizeof(uint32_t));
    if (!old_pids)
        return LIN_ERR_OOM;
    if (old_np > 0u)
        memcpy(old_pids, mds_circ_pids(st), (size_t)old_np * sizeof(uint32_t));

    uint64_t len = sm->len;
    uint64_t head = sm->head;
    uint64_t old_cap = sm->cap;
    lin_dval_t* old_refs = NULL;
    lin_dval_t* new_refs = NULL;
    size_t nrefs = 0u;
    uint32_t new_blob = LIN_INVALID_ID;

    uint32_t* new_pids = NULL;
    int rc = mds_circ_alloc_parts(st, new_np, kind, &new_pids);
    if (rc != LIN_OK) {
        free(old_pids);
        return rc;
    }

    if (clone_blobs && len > 0u) {
        if ((size_t)len > SIZE_MAX / sizeof(lin_dval_t)) {
            rc = LIN_ERR_OOM;
        } else {
            old_refs = (lin_dval_t*)malloc((size_t)len * sizeof(lin_dval_t));
            new_refs = (lin_dval_t*)malloc((size_t)len * sizeof(lin_dval_t));
            if (!old_refs || !new_refs)
                rc = LIN_ERR_OOM;
        }
    }

    uint64_t copied = 0u;
    while (copied < len && old_cap > 0u && rc == LIN_OK) {
        uint64_t s = mds_circ_wrap(head + copied, old_cap, fixed);
        uint32_t s_off = 0u, d_off = 0u;
        uint32_t spi = mds_lin_div_u64(s, epp, inv, &s_off);
        uint32_t dpi = mds_lin_div_u64(copied, epp, inv, &d_off);
        uint64_t chunk = len - copied;
        if (old_cap - s < chunk)
            chunk = old_cap - s;
        if ((uint64_t)(epp - s_off) < chunk)
            chunk = epp - s_off;
        if ((uint64_t)(epp - d_off) < chunk)
            chunk = epp - d_off;

        const void* obase = NULL;
        rc = lin_part_acquire_ro(st, old_pids[spi], &obase);
        if (rc != LIN_OK)
            break;
        if (!clone_blobs) {
            void* nbase = NULL;
            rc = lin_part_acquire_rw(st, new_pids[dpi], &nbase);
            if (rc != LIN_OK) {
                lin_part_release_ro(st, old_pids[spi]);
                break;
            }
            memcpy(mds_circ_arr_rw(nbase) + d_off, mds_circ_arr_ro(obase) + s_off, (size_t)chunk * sizeof(lin_dval_t));
            mds_lin_bump_used(st, new_pids[dpi], nbase,
                MDS_LIN_DPART_HDR_OFF + (d_off + (uint32_t)chunk) * (uint32_t)sizeof(lin_dval_t));
            lin_part_release_rw(st, new_pids[dpi], 1);
            lin_part_release_ro(st, old_pids[spi]);
        } else {
            lin_dval_t* tmp = (lin_dval_t*)malloc((size_t)chunk * sizeof(lin_dval_t));
            if (!tmp) {
                lin_part_release_ro(st, old_pids[spi]);
                rc = LIN_ERR_OOM;
                break;
            }
            memcpy(tmp, mds_circ_arr_ro(obase) + s_off, (size_t)chunk * sizeof(lin_dval_t));
            lin_part_release_ro(st, old_pids[spi]);
            for (size_t k = 0u; k < (size_t)chunk; k++) {
                if (lin_dval_is_ref(tmp[k])) {
                    lin_dval_t cl = lin_dval_undef();
                    rc = lin_dval_clone(st, &new_blob, tmp[k], &cl);
                    if (rc != LIN_OK)
                        break;
                    old_refs[nrefs] = tmp[k];
                    new_refs[nrefs] = cl;
                    nrefs++;
                    tmp[k] = cl;
                }
            }
            if (rc == LIN_OK) {
                void* nbase = NULL;
                rc = lin_part_acquire_rw(st, new_pids[dpi], &nbase);
                if (rc == LIN_OK) {
                    memcpy(mds_circ_arr_rw(nbase) + d_off, tmp, (size_t)chunk * sizeof(lin_dval_t));
                    mds_lin_bump_used(st, new_pids[dpi], nbase,
                        MDS_LIN_DPART_HDR_OFF + (d_off + (uint32_t)chunk) * (uint32_t)sizeof(lin_dval_t));
                    lin_part_release_rw(st, new_pids[dpi], 1);
                }
            }
            free(tmp);
        }
        copied += chunk;
    }

    if (rc == LIN_OK) {
        rc = lin_store_routing_resize(st, (size_t)new_np * sizeof(uint32_t));
        if (rc == LIN_OK) {
            memcpy(lin_store_routing_ptr(st, NULL), new_pids, (size_t)new_np * sizeof(uint32_t));
            lin_store_mark_routing_dirty(st, 0u, (size_t)new_np * sizeof(uint32_t));
            sm = mds_circ_sm(st);
            sm->cap = new_cap;
            sm->head = 0u;
            sm->num_parts = new_np;
            if (clone_blobs) {
                for (size_t i = 0u; i < nrefs; i++)
                    lin_dval_release(st, old_refs[i]);
                sm->active_blob_part = new_blob;
            }
            lin_store_mark_meta_dirty(st);
            for (uint32_t i = 0u; i < old_np; i++)
                (void)lin_part_free(st, old_pids[i]);
            if (clone_blobs)
                lin_store_val_sweep(st, 0);
        }
    }
    if (rc != LIN_OK) {
        for (size_t i = 0u; i < nrefs; i++)
            lin_dval_release(st, new_refs[i]);
        for (uint32_t i = 0u; i < new_np; i++)
            (void)lin_part_free(st, new_pids[i]);
        if (clone_blobs)
            lin_store_val_sweep(st, 0);
    }
    free(old_refs);
    free(new_refs);
    free(new_pids);
    free(old_pids);
    return rc;
}

static int mds_deq_grow(lin_store_t* st, uint64_t min_cap)
{
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (min_cap > (1ull << 28))
        return LIN_ERR_FULL;
    uint64_t new_cap = sm->cap ? sm->cap : 16u;
    while (new_cap < min_cap)
        new_cap <<= 1;
    if (new_cap > (1ull << 28))
        return LIN_ERR_FULL;
    return mds_deq_repack_to(st, new_cap, 0);
}

int mds_deq_init(lin_store_t* st, uint64_t init_cap, int fixed_ring)
{
    if (!st)
        return LIN_ERR_INVALID;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    uint32_t want_magic = fixed_ring ? MDS_RING_MAGIC : MDS_DEQ_MAGIC;
    if (sm->magic == want_magic)
        return LIN_OK;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    uint64_t cap = init_cap;
    if (fixed_ring) {
        if (cap == 0u || cap > (1ull << 28))
            return LIN_ERR_INVALID;
    } else {
        if (cap > (1ull << 28))
            return LIN_ERR_INVALID;
        uint64_t p2 = 16u;
        while (p2 < cap)
            p2 <<= 1;
        cap = p2;
    }
    uint32_t psize = lin_store_part_size(st);
    if (psize <= MDS_LIN_DPART_HDR_OFF + 32u)
        return LIN_ERR_INVALID;
    uint32_t epp = (psize - MDS_LIN_DPART_HDR_OFF) / (uint32_t)sizeof(lin_dval_t);
    uint32_t np = (uint32_t)((cap + epp - 1u) / epp);
    lin_kind_t kind = fixed_ring ? LIN_KIND_RINGBUFFER : LIN_KIND_DEQUE;
    uint32_t* pids = NULL;
    int rc = mds_circ_alloc_parts(st, np, kind, &pids);
    if (rc != LIN_OK)
        return rc;
    rc = lin_store_routing_resize(st, (size_t)np * sizeof(uint32_t));
    if (rc != LIN_OK) {
        for (uint32_t i = 0u; i < np; i++)
            (void)lin_part_free(st, pids[i]);
        free(pids);
        return rc;
    }
    memcpy(lin_store_routing_ptr(st, NULL), pids, (size_t)np * sizeof(uint32_t));
    lin_store_mark_routing_dirty(st, 0u, (size_t)np * sizeof(uint32_t));
    free(pids);

    sm = mds_circ_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = want_magic;
    sm->fixed_cap = fixed_ring ? 1u : 0u;
    sm->cap = cap;
    sm->epp = epp;
    sm->num_parts = np;
    sm->active_blob_part = LIN_INVALID_ID;
    sm->epp_inv = mds_lin_fastdiv_inv(epp);
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_deq_validate_open(lin_store_t* st, int fixed_ring)
{
    if (!st)
        return LIN_ERR_CORRUPT;
    const mds_circ_smeta_t* sm = mds_circ_sm_const(st);
    uint32_t want_magic = fixed_ring ? MDS_RING_MAGIC : MDS_DEQ_MAGIC;
    uint32_t psize = lin_store_part_size(st);
    uint32_t exp_epp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 4) : 0u;
    if (sm->magic != want_magic || sm->fixed_cap != (fixed_ring ? 1u : 0u) || sm->cap == 0u
        || sm->cap > (1ull << 28) || sm->len > sm->cap || sm->head >= sm->cap
        || exp_epp < 2u || sm->epp != exp_epp || sm->epp_inv != mds_lin_fastdiv_inv(exp_epp))
        return LIN_ERR_CORRUPT;
    if (!fixed_ring && (sm->cap & (sm->cap - 1u)) != 0u)
        return LIN_ERR_CORRUPT;
    uint32_t exp_np = (uint32_t)((sm->cap + exp_epp - 1u) / exp_epp);
    if (sm->num_parts != exp_np)
        return LIN_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, &rb);
    if (!pids || rb < (size_t)exp_np * sizeof(uint32_t))
        return LIN_ERR_CORRUPT;
    return mds_lin_validate_parts(st, pids, exp_np, fixed_ring ? LIN_KIND_RINGBUFFER : LIN_KIND_DEQUE,
        sm->active_blob_part);
}

int mds_deq_compact(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    const mds_circ_smeta_t* sm = mds_circ_sm_const(st);
    uint64_t new_cap = sm->cap;
    if (!sm->fixed_cap) {
        uint64_t p2 = 16u;
        while (p2 < sm->len)
            p2 <<= 1;
        new_cap = p2;
    }
    return mds_deq_repack_to(st, new_cap, 1);
}

uint32_t* mds_circ_blob_part_ptr(lin_store_t* st)
{
    return &mds_circ_sm(st)->active_blob_part;
}

int mds_deq_push_back(lin_store_t* st, lin_dval_t val)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len >= sm->cap) {
        if (sm->fixed_cap)
            return LIN_ERR_FULL;
        int rc = mds_deq_grow(st, sm->cap ? (sm->cap << 1) : 16u);
        if (rc != LIN_OK)
            return rc;
        sm = mds_circ_sm(st);
    }
    uint64_t slot = mds_circ_wrap(sm->head + sm->len, sm->cap, sm->fixed_cap);
    int rc = mds_circ_write(st, slot, val);
    if (rc != LIN_OK)
        return rc;
    mds_circ_sm(st)->len++;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_deq_push_front(lin_store_t* st, lin_dval_t val)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len >= sm->cap) {
        if (sm->fixed_cap)
            return LIN_ERR_FULL;
        int rc = mds_deq_grow(st, sm->cap ? (sm->cap << 1) : 16u);
        if (rc != LIN_OK)
            return rc;
        sm = mds_circ_sm(st);
    }
    uint64_t nhead = (sm->head == 0u) ? (sm->cap - 1u) : (sm->head - 1u);
    int rc = mds_circ_write(st, nhead, val);
    if (rc != LIN_OK)
        return rc;
    sm = mds_circ_sm(st);
    sm->head = nhead;
    sm->len++;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_ring_push(lin_store_t* st, lin_dval_t val)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len == sm->cap) {
        uint64_t h = sm->head;
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u64(h, sm->epp, sm->epp_inv, &loc);
        if (__builtin_expect(pi >= sm->num_parts, 0))
            return LIN_ERR_CORRUPT;
        uint32_t pid = mds_circ_pids(st)[pi];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, pid, &pbase);
        if (rc != LIN_OK)
            return rc;
        lin_dval_t* arr = mds_circ_arr_rw(pbase);
        lin_dval_t old_v = arr[loc];
        arr[loc] = val;
        mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(lin_dval_t));
        lin_part_release_rw(st, pid, 1);
        sm = mds_circ_sm(st);
        sm->head = (h + 1u == sm->cap) ? 0u : (h + 1u);
        lin_store_mark_meta_dirty(st);
        if (lin_dval_is_ref(old_v))
            mds_lin_release_dval(st, &mds_circ_sm(st)->active_blob_part, old_v);
        return LIN_OK;
    }
    uint64_t slot = mds_circ_wrap(sm->head + sm->len, sm->cap, 1u);
    int rc = mds_circ_write(st, slot, val);
    if (rc != LIN_OK)
        return rc;
    mds_circ_sm(st)->len++;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_deq_pop_front(lin_store_t* st, lin_dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ok = 0;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len == 0u)
        return LIN_OK;
    int rc = mds_circ_read(st, sm->head, out_val);
    if (rc != LIN_OK)
        return rc;
    sm->head = (sm->head + 1u == sm->cap) ? 0u : (sm->head + 1u);
    sm->len--;
    lin_store_mark_meta_dirty(st);
    *out_ok = 1;
    return LIN_OK;
}

int mds_deq_pop_back(lin_store_t* st, lin_dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ok = 0;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len == 0u)
        return LIN_OK;
    uint64_t slot = mds_circ_wrap(sm->head + sm->len - 1u, sm->cap, sm->fixed_cap);
    int rc = mds_circ_read(st, slot, out_val);
    if (rc != LIN_OK)
        return rc;
    sm->len--;
    lin_store_mark_meta_dirty(st);
    *out_ok = 1;
    return LIN_OK;
}

int mds_deq_get(lin_store_t* st, uint64_t idx, lin_dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return LIN_ERR_INVALID;
    *out_ok = 0;
    const mds_circ_smeta_t* sm = mds_circ_sm_const(st);
    if (idx >= sm->len)
        return LIN_OK;
    uint64_t slot = mds_circ_wrap(sm->head + idx, sm->cap, sm->fixed_cap);
    int rc = mds_circ_read(st, slot, out_val);
    if (rc != LIN_OK)
        return rc;
    *out_ok = 1;
    return LIN_OK;
}

int mds_deq_rotate(lin_store_t* st, int64_t k)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    uint64_t n = sm->len;
    if (n <= 1u)
        return LIN_OK;
    int64_t rem = k % (int64_t)n;
    if (rem < 0)
        rem += (int64_t)n;
    uint64_t shift = (uint64_t)rem;
    if (shift == 0u)
        return LIN_OK;
    if (n == sm->cap) {
        sm->head = (sm->head + n - shift) % n;
        lin_store_mark_meta_dirty(st);
        return LIN_OK;
    }
    if (shift <= n - shift) {
        for (uint64_t i = 0u; i < shift; i++) {
            lin_dval_t v = lin_dval_undef();
            int ok = 0;
            int rc = mds_deq_pop_back(st, &v, &ok);
            if (rc != LIN_OK)
                return rc;
            rc = mds_deq_push_front(st, v);
            if (rc != LIN_OK)
                return rc;
        }
    } else {
        uint64_t left = n - shift;
        for (uint64_t i = 0u; i < left; i++) {
            lin_dval_t v = lin_dval_undef();
            int ok = 0;
            int rc = mds_deq_pop_front(st, &v, &ok);
            if (rc != LIN_OK)
                return rc;
            rc = mds_deq_push_back(st, v);
            if (rc != LIN_OK)
                return rc;
        }
    }
    return LIN_OK;
}

int mds_deq_clear(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_circ_smeta_t saved = *mds_circ_sm(st);
    for (uint64_t i = 0u; i < saved.len; i++) {
        uint64_t slot = mds_circ_wrap(saved.head + i, saved.cap, saved.fixed_cap);
        lin_dval_t dv = lin_dval_undef();
        if (mds_circ_read(st, slot, &dv) == LIN_OK && lin_dval_is_ref(dv))
            lin_dval_release(st, dv);
    }
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0u; p < saved.num_parts; p++)
        (void)lin_part_free(st, pids[p]);
    lin_store_val_sweep(st, 0);
    memset(mds_circ_sm(st), 0, sizeof(mds_circ_smeta_t));
    return mds_deq_init(st, saved.fixed_cap ? saved.cap : 16u, (int)saved.fixed_cap);
}

// =========================================================================
// Unrolled 62-Slot Doubly-Linked List (1024-byte blocks + 64B dpart_hdr)
// =========================================================================

static inline mds_list_smeta_t* mds_ls_sm(lin_store_t* st)
{
    return (mds_list_smeta_t*)lin_store_smeta(st);
}

static inline const mds_list_smeta_t* mds_ls_sm_const(const lin_store_t* st)
{
    return (const mds_list_smeta_t*)lin_store_smeta_const(st);
}

static inline mds_list_blk_t* mds_ls_blks_rw(void* pbase)
{
    return (mds_list_blk_t*)(void*)((uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline const mds_list_blk_t* mds_ls_blks_ro(const void* pbase)
{
    return (const mds_list_blk_t*)(const void*)((const uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static int mds_ls_blk_locate(const lin_store_t* st, uint32_t id, uint32_t* out_pid, uint32_t* out_loc)
{
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u32(id, sm->blk_epp, sm->blk_epp_inv, &loc);
    if (__builtin_expect(pi >= sm->blk_parts, 0))
        return LIN_ERR_CORRUPT;
    *out_pid = ((const uint32_t*)lin_store_routing_ptr_const(st, NULL))[pi];
    *out_loc = loc;
    return LIN_OK;
}

static int mds_ls_alloc_blk(lin_store_t* st, uint32_t* out_id)
{
    mds_list_smeta_t* sm = mds_ls_sm(st);
    if (sm->free_head != LIN_INVALID_ID) {
        uint32_t id = sm->free_head;
        uint32_t pid = LIN_INVALID_ID, loc = 0u;
        int rc = mds_ls_blk_locate(st, id, &pid, &loc);
        if (rc != LIN_OK)
            return rc;
        const void* pbase = NULL;
        rc = lin_part_acquire_ro(st, pid, &pbase);
        if (rc != LIN_OK)
            return rc;
        uint32_t nxt = mds_ls_blks_ro(pbase)[loc].next;
        lin_part_release_ro(st, pid);
        mds_ls_sm(st)->free_head = nxt;
        *out_id = id;
        return LIN_OK;
    }
    uint32_t id = sm->blk_used;
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u32(id, sm->blk_epp, sm->blk_epp_inv, &loc);
    if (pi >= sm->blk_parts) {
        mds_lin_clear_dead_blob(st, &sm->active_blob_part);
        uint32_t pid = LIN_INVALID_ID;
        int rc = mds_lin_alloc_dpart(st, LIN_KIND_LIST, &pid);
        if (rc != LIN_OK)
            return rc;
        uint32_t np = sm->blk_parts;
        rc = lin_store_routing_resize(st, (size_t)(np + 1u) * sizeof(uint32_t));
        if (rc != LIN_OK) {
            (void)lin_part_free(st, pid);
            return rc;
        }
        ((uint32_t*)lin_store_routing_ptr(st, NULL))[np] = pid;
        lin_store_mark_routing_dirty(st, (size_t)np * sizeof(uint32_t), sizeof(uint32_t));
        sm = mds_ls_sm(st);
        sm->blk_parts = np + 1u;
    }
    sm->blk_used++;
    *out_id = id;
    return LIN_OK;
}

static int mds_ls_set_neighbor_link(lin_store_t* st, uint32_t id, int set_next, uint32_t target)
{
    uint32_t pid = LIN_INVALID_ID, loc = 0u;
    int rc = mds_ls_blk_locate(st, id, &pid, &loc);
    if (rc != LIN_OK)
        return rc;
    void* pbase = NULL;
    rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_list_blk_t* b = &mds_ls_blks_rw(pbase)[loc];
    if (set_next)
        b->next = target;
    else
        b->prev = target;
    lin_part_release_rw(st, pid, 1);
    return LIN_OK;
}

int mds_list_init(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    if (sm->magic == MDS_LIST_MAGIC)
        return LIN_OK;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    uint32_t psize = lin_store_part_size(st);
    uint32_t epp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) / (uint32_t)sizeof(mds_list_blk_t))
                                                   : 0u;
    if (epp < 2u)
        return LIN_ERR_INVALID;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_LIST_MAGIC;
    sm->head = LIN_INVALID_ID;
    sm->tail = LIN_INVALID_ID;
    sm->free_head = LIN_INVALID_ID;
    sm->blk_epp = epp;
    sm->blk_epp_inv = mds_lin_fastdiv_inv(epp);
    sm->active_blob_part = LIN_INVALID_ID;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_list_validate_open(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_CORRUPT;
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    uint32_t psize = lin_store_part_size(st);
    uint32_t exp_epp = (psize > MDS_LIN_DPART_HDR_OFF)
        ? ((psize - MDS_LIN_DPART_HDR_OFF) / (uint32_t)sizeof(mds_list_blk_t)) : 0u;
    if (sm->magic != MDS_LIST_MAGIC || exp_epp < 2u || sm->blk_epp != exp_epp
        || sm->blk_epp_inv != mds_lin_fastdiv_inv(exp_epp))
        return LIN_ERR_CORRUPT;
    if ((uint64_t)sm->blk_used > (uint64_t)sm->blk_parts * (uint64_t)exp_epp)
        return LIN_ERR_CORRUPT;
    if (sm->len == 0u && (sm->head != LIN_INVALID_ID || sm->tail != LIN_INVALID_ID))
        return LIN_ERR_CORRUPT;
    if (sm->len > 0u && (sm->head == LIN_INVALID_ID || sm->tail == LIN_INVALID_ID
        || sm->head >= sm->blk_used || sm->tail >= sm->blk_used))
        return LIN_ERR_CORRUPT;
    if (sm->free_head != LIN_INVALID_ID && sm->free_head >= sm->blk_used)
        return LIN_ERR_CORRUPT;

    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, &rb);
    if (sm->blk_parts > 0u && (!pids || rb < (size_t)sm->blk_parts * sizeof(uint32_t)))
        return LIN_ERR_CORRUPT;
    int rc = mds_lin_validate_parts(st, pids, sm->blk_parts, LIN_KIND_LIST, sm->active_blob_part);
    if (rc != LIN_OK)
        return rc;

    uint8_t* blk_seen = sm->blk_used ? (uint8_t*)calloc((size_t)sm->blk_used, 1u) : NULL;
    if (sm->blk_used && !blk_seen)
        return LIN_ERR_OOM;

    uint64_t count_sum = 0u;
    uint32_t cur = sm->head;
    uint32_t prev = LIN_INVALID_ID;
    lin_part_rc_t prc;
    lin_part_rc_init(&prc, st);
    while (cur != LIN_INVALID_ID) {
        if (cur >= sm->blk_used || blk_seen[cur]) {
            lin_part_rc_done(&prc);
            free(blk_seen);
            return LIN_ERR_CORRUPT;
        }
        blk_seen[cur] = 1u;
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u32(cur, exp_epp, sm->blk_epp_inv, &loc);
        rc = lin_part_rc_pin(&prc, pids[pi]);
        if (rc != LIN_OK) {
            lin_part_rc_done(&prc);
            free(blk_seen);
            return rc;
        }
        const lin_dpart_hdr_t* dh = (const lin_dpart_hdr_t*)prc.base;
        uint32_t end_off = MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(mds_list_blk_t);
        if (end_off > dh->used_bytes) {
            lin_part_rc_done(&prc);
            free(blk_seen);
            return LIN_ERR_CORRUPT;
        }
        const mds_list_blk_t* b = &mds_ls_blks_ro(prc.base)[loc];
        if (b->prev != prev || b->count == 0u || b->count > MDS_LIST_BLK_CAP
            || (uint32_t)b->head_off + (uint32_t)b->count > MDS_LIST_BLK_CAP) {
            lin_part_rc_done(&prc);
            free(blk_seen);
            return LIN_ERR_CORRUPT;
        }
        count_sum += b->count;
        prev = cur;
        cur = b->next;
    }
    if (prev != sm->tail || count_sum != sm->len) {
        lin_part_rc_done(&prc);
        free(blk_seen);
        return LIN_ERR_CORRUPT;
    }
    // Validate free block list: no cycles, no overlap with live blocks, all within dh->used_bytes
    uint32_t fcur = sm->free_head;
    while (fcur != LIN_INVALID_ID) {
        if (fcur >= sm->blk_used || blk_seen[fcur]) {
            lin_part_rc_done(&prc);
            free(blk_seen);
            return LIN_ERR_CORRUPT;
        }
        blk_seen[fcur] = 1u;
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u32(fcur, exp_epp, sm->blk_epp_inv, &loc);
        rc = lin_part_rc_pin(&prc, pids[pi]);
        if (rc != LIN_OK) {
            lin_part_rc_done(&prc);
            free(blk_seen);
            return rc;
        }
        const lin_dpart_hdr_t* dh = (const lin_dpart_hdr_t*)prc.base;
        uint32_t end_off = MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(mds_list_blk_t);
        if (end_off > dh->used_bytes) {
            lin_part_rc_done(&prc);
            free(blk_seen);
            return LIN_ERR_CORRUPT;
        }
        fcur = mds_ls_blks_ro(prc.base)[loc].next;
    }
    lin_part_rc_done(&prc);
    free(blk_seen);
    return LIN_OK;
}

uint32_t* mds_list_blob_part_ptr(lin_store_t* st)
{
    return &mds_ls_sm(st)->active_blob_part;
}

int mds_list_push_back(lin_store_t* st, lin_dval_t val)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_list_smeta_t* sm = mds_ls_sm(st);

    if (sm->tail != LIN_INVALID_ID) {
        uint32_t pid = LIN_INVALID_ID, loc = 0u;
        int rc = mds_ls_blk_locate(st, sm->tail, &pid, &loc);
        if (rc != LIN_OK)
            return rc;
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_list_blk_t* b = &mds_ls_blks_rw(pbase)[loc];
        if ((uint32_t)b->head_off + (uint32_t)b->count < MDS_LIST_BLK_CAP) {
            b->vals[b->head_off + b->count] = val;
            b->count++;
            lin_part_release_rw(st, pid, 1);
            sm->len++;
            lin_store_mark_meta_dirty(st);
            return LIN_OK;
        }
        if (b->head_off > 0u && b->count < MDS_LIST_BLK_CAP) {
            memmove(b->vals, b->vals + b->head_off, (size_t)b->count * sizeof(lin_dval_t));
            b->head_off = 0u;
            b->vals[b->count++] = val;
            lin_part_release_rw(st, pid, 1);
            sm->len++;
            lin_store_mark_meta_dirty(st);
            return LIN_OK;
        }
        lin_part_release_rw(st, pid, 0);
    }

    uint32_t id = LIN_INVALID_ID;
    int rc = mds_ls_alloc_blk(st, &id);
    if (rc != LIN_OK)
        return rc;
    sm = mds_ls_sm(st);
    uint32_t old_tail = sm->tail;
    uint32_t pid = LIN_INVALID_ID, loc = 0u;
    rc = mds_ls_blk_locate(st, id, &pid, &loc);
    if (rc != LIN_OK)
        return rc;
    void* pbase = NULL;
    rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_list_blk_t* nb = &mds_ls_blks_rw(pbase)[loc];
    nb->prev = old_tail;
    nb->next = LIN_INVALID_ID;
    nb->head_off = 0u;
    nb->count = 1u;
    nb->flags = 0u;
    nb->vals[0] = val;
    mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(mds_list_blk_t));
    lin_part_release_rw(st, pid, 1);

    if (old_tail != LIN_INVALID_ID) {
        rc = mds_ls_set_neighbor_link(st, old_tail, 1, id);
        if (rc != LIN_OK)
            return rc;
    } else {
        sm->head = id;
    }
    sm->tail = id;
    sm->len++;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_list_push_front(lin_store_t* st, lin_dval_t val)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_list_smeta_t* sm = mds_ls_sm(st);

    if (sm->head != LIN_INVALID_ID) {
        uint32_t pid = LIN_INVALID_ID, loc = 0u;
        int rc = mds_ls_blk_locate(st, sm->head, &pid, &loc);
        if (rc != LIN_OK)
            return rc;
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_list_blk_t* b = &mds_ls_blks_rw(pbase)[loc];
        if (b->head_off > 0u) {
            b->head_off--;
            b->vals[b->head_off] = val;
            b->count++;
            lin_part_release_rw(st, pid, 1);
            sm->len++;
            lin_store_mark_meta_dirty(st);
            return LIN_OK;
        }
        if (b->count < MDS_LIST_BLK_CAP) {
            uint16_t noff = (uint16_t)(MDS_LIST_BLK_CAP - b->count);
            memmove(b->vals + noff, b->vals, (size_t)b->count * sizeof(lin_dval_t));
            b->head_off = (uint16_t)(noff - 1u);
            b->vals[b->head_off] = val;
            b->count++;
            lin_part_release_rw(st, pid, 1);
            sm->len++;
            lin_store_mark_meta_dirty(st);
            return LIN_OK;
        }
        lin_part_release_rw(st, pid, 0);
    }

    uint32_t id = LIN_INVALID_ID;
    int rc = mds_ls_alloc_blk(st, &id);
    if (rc != LIN_OK)
        return rc;
    sm = mds_ls_sm(st);
    uint32_t old_head = sm->head;
    uint32_t pid = LIN_INVALID_ID, loc = 0u;
    rc = mds_ls_blk_locate(st, id, &pid, &loc);
    if (rc != LIN_OK)
        return rc;
    void* pbase = NULL;
    rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_list_blk_t* nb = &mds_ls_blks_rw(pbase)[loc];
    nb->prev = LIN_INVALID_ID;
    nb->next = old_head;
    nb->head_off = MDS_LIST_BLK_CAP - 1u;
    nb->count = 1u;
    nb->flags = 0u;
    nb->vals[MDS_LIST_BLK_CAP - 1u] = val;
    mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(mds_list_blk_t));
    lin_part_release_rw(st, pid, 1);

    if (old_head != LIN_INVALID_ID) {
        rc = mds_ls_set_neighbor_link(st, old_head, 0, id);
        if (rc != LIN_OK)
            return rc;
    } else {
        sm->tail = id;
    }
    sm->head = id;
    sm->len++;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_list_pop_front(lin_store_t* st, lin_dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ok = 0;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    if (sm->head == LIN_INVALID_ID || sm->len == 0u)
        return LIN_OK;

    uint32_t id = sm->head;
    uint32_t pid = LIN_INVALID_ID, loc = 0u;
    int rc = mds_ls_blk_locate(st, id, &pid, &loc);
    if (rc != LIN_OK)
        return rc;
    void* pbase = NULL;
    rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_list_blk_t* b = &mds_ls_blks_rw(pbase)[loc];
    if (b->count == 0u || (uint32_t)b->head_off + (uint32_t)b->count > MDS_LIST_BLK_CAP) {
        lin_part_release_rw(st, pid, 0);
        return LIN_ERR_CORRUPT;
    }
    lin_dval_t popped = b->vals[b->head_off];
    uint32_t nxt = b->next;
    int emptied = (b->count == 1u);
    if (!emptied) {
        b->head_off++;
        b->count--;
        lin_part_release_rw(st, pid, 1);
        *out_val = popped;
        sm->len--;
        lin_store_mark_meta_dirty(st);
        *out_ok = 1;
        return LIN_OK;
    }
    lin_part_release_rw(st, pid, 0);

    // Update neighbor link BEFORE unlinking and recycling emptied block so IO errors leave list intact
    if (nxt != LIN_INVALID_ID) {
        rc = mds_ls_set_neighbor_link(st, nxt, 0, LIN_INVALID_ID);
        if (rc != LIN_OK)
            return rc;
    }
    rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK) {
        if (nxt != LIN_INVALID_ID)
            (void)mds_ls_set_neighbor_link(st, nxt, 0, id);
        return rc;
    }
    b = &mds_ls_blks_rw(pbase)[loc];
    b->count = 0u;
    b->prev = LIN_INVALID_ID;
    b->next = sm->free_head;
    b->head_off = 0u;
    lin_part_release_rw(st, pid, 1);

    sm->head = nxt;
    if (nxt == LIN_INVALID_ID)
        sm->tail = LIN_INVALID_ID;
    sm->free_head = id;
    sm->len--;
    lin_store_mark_meta_dirty(st);
    *out_val = popped;
    *out_ok = 1;
    return LIN_OK;
}

int mds_list_pop_back(lin_store_t* st, lin_dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ok = 0;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    if (sm->tail == LIN_INVALID_ID || sm->len == 0u)
        return LIN_OK;

    uint32_t id = sm->tail;
    uint32_t pid = LIN_INVALID_ID, loc = 0u;
    int rc = mds_ls_blk_locate(st, id, &pid, &loc);
    if (rc != LIN_OK)
        return rc;
    void* pbase = NULL;
    rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_list_blk_t* b = &mds_ls_blks_rw(pbase)[loc];
    if (b->count == 0u || (uint32_t)b->head_off + (uint32_t)b->count > MDS_LIST_BLK_CAP) {
        lin_part_release_rw(st, pid, 0);
        return LIN_ERR_CORRUPT;
    }
    lin_dval_t popped = b->vals[b->head_off + b->count - 1u];
    uint32_t prv = b->prev;
    int emptied = (b->count == 1u);
    if (!emptied) {
        b->count--;
        lin_part_release_rw(st, pid, 1);
        *out_val = popped;
        sm->len--;
        lin_store_mark_meta_dirty(st);
        *out_ok = 1;
        return LIN_OK;
    }
    lin_part_release_rw(st, pid, 0);

    if (prv != LIN_INVALID_ID) {
        rc = mds_ls_set_neighbor_link(st, prv, 1, LIN_INVALID_ID);
        if (rc != LIN_OK)
            return rc;
    }
    rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK) {
        if (prv != LIN_INVALID_ID)
            (void)mds_ls_set_neighbor_link(st, prv, 1, id);
        return rc;
    }
    b = &mds_ls_blks_rw(pbase)[loc];
    b->count = 0u;
    b->prev = LIN_INVALID_ID;
    b->next = sm->free_head;
    b->head_off = 0u;
    lin_part_release_rw(st, pid, 1);

    sm->tail = prv;
    if (prv == LIN_INVALID_ID)
        sm->head = LIN_INVALID_ID;
    sm->free_head = id;
    sm->len--;
    lin_store_mark_meta_dirty(st);
    *out_val = popped;
    *out_ok = 1;
    return LIN_OK;
}

int mds_list_front(lin_store_t* st, lin_dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    if (sm->head == LIN_INVALID_ID || sm->len == 0u)
        return LIN_OK;
    uint32_t pid = LIN_INVALID_ID, loc = 0u;
    int rc = mds_ls_blk_locate(st, sm->head, &pid, &loc);
    if (rc != LIN_OK)
        return rc;
    const void* pbase = NULL;
    rc = lin_part_acquire_ro(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    const mds_list_blk_t* b = &mds_ls_blks_ro(pbase)[loc];
    if (b->count == 0u || b->head_off >= MDS_LIST_BLK_CAP) {
        lin_part_release_ro(st, pid);
        return LIN_ERR_CORRUPT;
    }
    *out_val = b->vals[b->head_off];
    lin_part_release_ro(st, pid);
    *out_ok = 1;
    return LIN_OK;
}

int mds_list_back(lin_store_t* st, lin_dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    if (sm->tail == LIN_INVALID_ID || sm->len == 0u)
        return LIN_OK;
    uint32_t pid = LIN_INVALID_ID, loc = 0u;
    int rc = mds_ls_blk_locate(st, sm->tail, &pid, &loc);
    if (rc != LIN_OK)
        return rc;
    const void* pbase = NULL;
    rc = lin_part_acquire_ro(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    const mds_list_blk_t* b = &mds_ls_blks_ro(pbase)[loc];
    if (b->count == 0u || (uint32_t)b->head_off + (uint32_t)b->count > MDS_LIST_BLK_CAP) {
        lin_part_release_ro(st, pid);
        return LIN_ERR_CORRUPT;
    }
    *out_val = b->vals[b->head_off + b->count - 1u];
    lin_part_release_ro(st, pid);
    *out_ok = 1;
    return LIN_OK;
}

int mds_list_reverse(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    uint32_t cur = sm->head;
    uint32_t steps = 0u;
    while (cur != LIN_INVALID_ID) {
        if (++steps > sm->blk_used)
            return LIN_ERR_CORRUPT;
        uint32_t pid = LIN_INVALID_ID, loc = 0u;
        int rc = mds_ls_blk_locate(st, cur, &pid, &loc);
        if (rc != LIN_OK)
            return rc;
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_list_blk_t* b = &mds_ls_blks_rw(pbase)[loc];
        uint32_t nxt = b->next;
        b->next = b->prev;
        b->prev = nxt;
        uint32_t c = b->count;
        lin_dval_t* v = b->vals + b->head_off;
        for (uint32_t i = 0u; i < (c >> 1); i++) {
            lin_dval_t t = v[i];
            v[i] = v[c - 1u - i];
            v[c - 1u - i] = t;
        }
        lin_part_release_rw(st, pid, 1);
        cur = nxt;
    }
    uint32_t tmp = sm->head;
    sm->head = sm->tail;
    sm->tail = tmp;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_list_clear(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    uint32_t cur = sm->head;
    while (cur != LIN_INVALID_ID) {
        uint32_t pid = LIN_INVALID_ID, loc = 0u;
        if (mds_ls_blk_locate(st, cur, &pid, &loc) != LIN_OK)
            break;
        const void* pbase = NULL;
        if (lin_part_acquire_ro(st, pid, &pbase) != LIN_OK)
            break;
        const mds_list_blk_t* b = &mds_ls_blks_ro(pbase)[loc];
        uint32_t nxt = b->next;
        uint16_t cnt = b->count;
        uint16_t ho = b->head_off;
        lin_dval_t refs[MDS_LIST_BLK_CAP];
        uint16_t nref = 0u;
        if (cnt <= MDS_LIST_BLK_CAP && (uint32_t)ho + (uint32_t)cnt <= MDS_LIST_BLK_CAP) {
            for (uint16_t i = 0u; i < cnt; i++) {
                if (lin_dval_is_ref(b->vals[ho + i]))
                    refs[nref++] = b->vals[ho + i];
            }
        }
        lin_part_release_ro(st, pid);
        for (uint16_t i = 0u; i < nref; i++)
            lin_dval_release(st, refs[i]);
        cur = nxt;
    }
    uint32_t bp_cnt = sm->blk_parts;
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0u; p < bp_cnt; p++)
        (void)lin_part_free(st, pids[p]);
    lin_store_val_sweep(st, 0);
    (void)lin_store_routing_resize(st, 0u);
    memset(mds_ls_sm(st), 0, sizeof(mds_list_smeta_t));
    return mds_list_init(st);
}

int mds_list_to_array(lin_store_t* st, int reverse, lin_dval_t** out_vals, size_t* out_n)
{
    *out_vals = NULL;
    *out_n = 0u;
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    if (sm->len == 0u)
        return LIN_OK;
    if ((size_t)sm->len > SIZE_MAX / sizeof(lin_dval_t))
        return LIN_ERR_OOM;
    lin_dval_t* arr = (lin_dval_t*)malloc((size_t)sm->len * sizeof(lin_dval_t));
    if (!arr)
        return LIN_ERR_OOM;

    uint32_t cur = reverse ? sm->tail : sm->head;
    lin_part_rc_t prc;
    lin_part_rc_init(&prc, st);
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->blk_epp;
    uint64_t inv = sm->blk_epp_inv;
    size_t n = 0u;
    uint32_t steps = 0u;
    while (cur != LIN_INVALID_ID && n < sm->len) {
        if (++steps > sm->blk_used) {
            lin_part_rc_done(&prc);
            free(arr);
            return LIN_ERR_CORRUPT;
        }
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u32(cur, epp, inv, &loc);
        if (pi >= sm->blk_parts) {
            lin_part_rc_done(&prc);
            free(arr);
            return LIN_ERR_CORRUPT;
        }
        int rc = lin_part_rc_pin(&prc, pids[pi]);
        if (rc != LIN_OK) {
            lin_part_rc_done(&prc);
            free(arr);
            return rc;
        }
        const mds_list_blk_t* b = &mds_ls_blks_ro(prc.base)[loc];
        if ((uint32_t)b->head_off + (uint32_t)b->count > MDS_LIST_BLK_CAP || n + b->count > sm->len) {
            lin_part_rc_done(&prc);
            free(arr);
            return LIN_ERR_CORRUPT;
        }
        if (!reverse) {
            memcpy(arr + n, b->vals + b->head_off, (size_t)b->count * sizeof(lin_dval_t));
            n += b->count;
            cur = b->next;
        } else {
            for (uint32_t k = b->count; k-- > 0u;)
                arr[n++] = b->vals[b->head_off + k];
            cur = b->prev;
        }
    }
    lin_part_rc_done(&prc);
    *out_vals = arr;
    *out_n = n;
    return LIN_OK;
}

int mds_list_compact(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;

    mds_list_smeta_t* sm = mds_ls_sm(st);
    uint64_t len = sm->len;
    if (len == 0u)
        return mds_list_clear(st);

    uint32_t old_np = sm->blk_parts;
    uint32_t* old_pids = old_np ? (uint32_t*)malloc((size_t)old_np * sizeof(uint32_t)) : NULL;
    if (old_np && !old_pids)
        return LIN_ERR_OOM;
    if (old_np > 0u)
        memcpy(old_pids, lin_store_routing_ptr_const(st, NULL), (size_t)old_np * sizeof(uint32_t));

    lin_dval_t* vals = NULL;
    size_t n = 0u;
    int rc = mds_list_to_array(st, 0, &vals, &n);
    if (rc != LIN_OK) {
        free(old_pids);
        return rc;
    }

    lin_dval_t* fresh = (lin_dval_t*)malloc((n ? n : 1u) * sizeof(lin_dval_t));
    if (!fresh) {
        free(vals);
        free(old_pids);
        return LIN_ERR_OOM;
    }
    uint32_t new_blob = LIN_INVALID_ID;
    size_t cloned = 0u;
    for (size_t i = 0u; i < n; i++) {
        fresh[i] = vals[i];
        if (lin_dval_is_ref(vals[i])) {
            rc = lin_dval_clone(st, &new_blob, vals[i], &fresh[i]);
            if (rc != LIN_OK)
                break;
        }
        cloned++;
    }

    uint32_t epp = sm->blk_epp;
    uint32_t nblks = (uint32_t)((n + MDS_LIST_BLK_CAP - 1u) / MDS_LIST_BLK_CAP);
    uint32_t new_np = (nblks + epp - 1u) / epp;
    uint32_t* new_pids = (rc == LIN_OK) ? (uint32_t*)calloc((size_t)(new_np ? new_np : 1u), sizeof(uint32_t)) : NULL;
    if (rc == LIN_OK && !new_pids)
        rc = LIN_ERR_OOM;
    uint32_t alloc_np = 0u;
    for (uint32_t p = 0u; rc == LIN_OK && p < new_np; p++) {
        uint32_t pid = LIN_INVALID_ID;
        rc = mds_lin_alloc_dpart(st, LIN_KIND_LIST, &pid);
        if (rc != LIN_OK)
            break;
        new_pids[alloc_np++] = pid;
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid, &pbase);
        if (rc != LIN_OK)
            break;
        uint32_t b0 = p * epp;
        uint32_t bcnt = (b0 + epp <= nblks) ? epp : (nblks - b0);
        mds_list_blk_t* blks = mds_ls_blks_rw(pbase);
        for (uint32_t j = 0u; j < bcnt; j++) {
            uint32_t bid = b0 + j;
            size_t v0 = (size_t)bid * MDS_LIST_BLK_CAP;
            size_t take = n - v0;
            if (take > MDS_LIST_BLK_CAP)
                take = MDS_LIST_BLK_CAP;
            blks[j].prev = (bid == 0u) ? LIN_INVALID_ID : (bid - 1u);
            blks[j].next = (bid + 1u < nblks) ? (bid + 1u) : LIN_INVALID_ID;
            blks[j].head_off = 0u;
            blks[j].count = (uint16_t)take;
            blks[j].flags = 0u;
            memcpy(blks[j].vals, fresh + v0, take * sizeof(lin_dval_t));
        }
        mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + bcnt * (uint32_t)sizeof(mds_list_blk_t));
        lin_part_release_rw(st, pid, 1);
    }

    if (rc == LIN_OK) {
        rc = lin_store_routing_resize(st, (size_t)new_np * sizeof(uint32_t));
        if (rc == LIN_OK) {
            memcpy(lin_store_routing_ptr(st, NULL), new_pids, (size_t)new_np * sizeof(uint32_t));
            lin_store_mark_routing_dirty(st, 0u, (size_t)new_np * sizeof(uint32_t));
            for (size_t i = 0u; i < n; i++) {
                if (lin_dval_is_ref(vals[i]))
                    lin_dval_release(st, vals[i]);
            }
            sm = mds_ls_sm(st);
            sm->head = 0u;
            sm->tail = nblks - 1u;
            sm->free_head = LIN_INVALID_ID;
            sm->blk_used = nblks;
            sm->blk_parts = new_np;
            sm->active_blob_part = new_blob;
            lin_store_mark_meta_dirty(st);
            for (uint32_t i = 0u; i < old_np; i++)
                (void)lin_part_free(st, old_pids[i]);
            lin_store_val_sweep(st, 0);
        }
    }
    if (rc != LIN_OK) {
        for (size_t i = 0u; i < cloned; i++) {
            if (lin_dval_is_ref(vals[i]) && lin_dval_is_ref(fresh[i]))
                lin_dval_release(st, fresh[i]);
        }
        for (uint32_t i = 0u; i < alloc_np; i++)
            (void)lin_part_free(st, new_pids[i]);
        lin_store_val_sweep(st, 0);
    }
    free(new_pids);
    free(fresh);
    free(vals);
    free(old_pids);
    return rc;
}

// =========================================================================
// 4-ary Heap over lin_dval_t (64B-hdr partitioned, 2x shallower than binary)
// =========================================================================

static inline mds_heap_smeta_t* mds_hp_sm(lin_store_t* st)
{
    return (mds_heap_smeta_t*)lin_store_smeta(st);
}

static inline const mds_heap_smeta_t* mds_hp_sm_const(const lin_store_t* st)
{
    return (const mds_heap_smeta_t*)lin_store_smeta_const(st);
}

static inline lin_dval_t* mds_hp_arr_rw(void* pbase)
{
    return (lin_dval_t*)(void*)((uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline const lin_dval_t* mds_hp_arr_ro(const void* pbase)
{
    return (const lin_dval_t*)(const void*)((const uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static int mds_hp_ensure_cap(lin_store_t* st, uint64_t need, lin_kind_t kind)
{
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (need <= sm->cap)
        return LIN_OK;
    mds_lin_clear_dead_blob(st, &sm->active_blob_part);
    uint32_t epp = sm->epp;
    uint32_t want_parts = (uint32_t)((need + epp - 1u) / epp);
    uint32_t old_parts = sm->num_parts;
    if (want_parts <= old_parts) {
        sm->cap = (uint64_t)old_parts * epp;
        return LIN_OK;
    }
    uint32_t add = want_parts - old_parts;
    uint32_t* fresh_pids = (uint32_t*)calloc((size_t)add, sizeof(uint32_t));
    if (!fresh_pids)
        return LIN_ERR_OOM;
    uint32_t alloc_ok = 0u;
    int rc = LIN_OK;
    for (uint32_t i = 0u; i < add; i++) {
        rc = mds_lin_alloc_dpart(st, kind, &fresh_pids[i]);
        if (rc != LIN_OK)
            break;
        alloc_ok++;
    }
    if (rc == LIN_OK)
        rc = lin_store_routing_resize(st, (size_t)want_parts * sizeof(uint32_t));
    if (rc != LIN_OK) {
        for (uint32_t i = 0u; i < alloc_ok; i++)
            (void)lin_part_free(st, fresh_pids[i]);
        free(fresh_pids);
        return rc;
    }
    uint32_t* rt = (uint32_t*)lin_store_routing_ptr(st, NULL);
    memcpy(rt + old_parts, fresh_pids, (size_t)add * sizeof(uint32_t));
    free(fresh_pids);
    lin_store_mark_routing_dirty(st, (size_t)old_parts * sizeof(uint32_t), (size_t)add * sizeof(uint32_t));
    sm = mds_hp_sm(st);
    sm->num_parts = want_parts;
    sm->cap = (uint64_t)want_parts * epp;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_heap_raw_get(lin_store_t* st, uint64_t idx, lin_dval_t* out_val)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u64(idx, sm->epp, sm->epp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return LIN_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)lin_store_routing_ptr_const(st, NULL))[pi];
    const void* pbase = NULL;
    int rc = lin_part_acquire_ro(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    *out_val = mds_hp_arr_ro(pbase)[loc];
    lin_part_release_ro(st, pid);
    return LIN_OK;
}

int mds_heap_raw_set(lin_store_t* st, uint64_t idx, lin_dval_t val)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u64(idx, sm->epp, sm->epp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return LIN_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)lin_store_routing_ptr_const(st, NULL))[pi];
    void* pbase = NULL;
    int rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_hp_arr_rw(pbase)[loc] = val;
    mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(lin_dval_t));
    lin_part_release_rw(st, pid, 1);
    return LIN_OK;
}

int mds_heap_raw_push(lin_store_t* st, lin_dval_t val)
{
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    int rc = mds_hp_ensure_cap(st, mds_hp_sm_const(st)->len + 1u, LIN_KIND_HEAP);
    if (rc != LIN_OK)
        return rc;
    uint64_t idx = mds_hp_sm_const(st)->len;
    rc = mds_heap_raw_set(st, idx, val);
    if (rc != LIN_OK)
        return rc;
    mds_hp_sm(st)->len++;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_heap_raw_pop(lin_store_t* st, lin_dval_t* out_val)
{
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return LIN_ERR_NOTFOUND;
    int rc = mds_heap_raw_get(st, sm->len - 1u, out_val);
    if (rc != LIN_OK)
        return rc;
    sm->len--;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

static int mds_hp_sift_up(lin_store_t* st, uint64_t idx)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    uint64_t inv = sm->epp_inv;

    if (__builtin_expect(idx < epp && sm->num_parts > 0u, 1)) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        lin_dval_t* arr = mds_hp_arr_rw(pbase);
        lin_dval_t val = arr[idx];
        int moved = 0;
        while (idx > 0u) {
            uint64_t par = (idx - 1u) >> 2;
            lin_dval_t pv = arr[par];
            if (lin_dval_cmp(st, val, pv) >= 0)
                break;
            arr[idx] = pv;
            idx = par;
            moved = 1;
        }
        if (moved)
            arr[idx] = val;
        lin_part_release_rw(st, pid0, moved);
        return LIN_OK;
    }

    lin_dval_t val = lin_dval_undef();
    int rc = mds_heap_raw_get(st, idx, &val);
    if (rc != LIN_OK)
        return rc;
    int moved = 0;
    while (idx >= epp) {
        uint64_t par = (idx - 1u) >> 2;
        lin_dval_t pv = lin_dval_undef();
        rc = mds_heap_raw_get(st, par, &pv);
        if (rc != LIN_OK)
            return rc;
        if (lin_dval_cmp(st, val, pv) >= 0)
            return moved ? mds_heap_raw_set(st, idx, val) : LIN_OK;
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u64(idx, epp, inv, &loc);
        uint32_t pid = pids[pi];
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_hp_arr_rw(pbase)[loc] = pv;
        lin_part_release_rw(st, pid, 1);
        idx = par;
        moved = 1;
    }
    if (idx < epp && sm->num_parts > 0u) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        lin_dval_t* arr = mds_hp_arr_rw(pbase);
        while (idx > 0u) {
            uint64_t par = (idx - 1u) >> 2;
            lin_dval_t pv = arr[par];
            if (lin_dval_cmp(st, val, pv) >= 0)
                break;
            arr[idx] = pv;
            idx = par;
            moved = 1;
        }
        if (moved)
            arr[idx] = val;
        lin_part_release_rw(st, pid0, moved);
        return LIN_OK;
    }
    return moved ? mds_heap_raw_set(st, idx, val) : LIN_OK;
}

static int mds_hp_sift_down(lin_store_t* st, uint64_t idx, uint64_t len)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    uint64_t inv = sm->epp_inv;

    lin_dval_t val = lin_dval_undef();
    int moved = 0;
    int rc = LIN_OK;

    if (idx < epp && sm->num_parts > 0u) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        lin_dval_t* arr = mds_hp_arr_rw(pbase);
        val = arr[idx];
        for (;;) {
            uint64_t c0 = (idx << 2) + 1u;
            if (c0 >= len) {
                if (moved)
                    arr[idx] = val;
                lin_part_release_rw(st, pid0, moved);
                return LIN_OK;
            }
            uint64_t c1 = c0 + 4u;
            if (c1 > len)
                c1 = len;
            if (c1 > epp) {
                if (moved)
                    arr[idx] = val;
                lin_part_release_rw(st, pid0, moved);
                break;
            }
            uint64_t best = c0;
            lin_dval_t best_v = arr[c0];
            for (uint64_t c = c0 + 1u; c < c1; c++) {
                lin_dval_t cv = arr[c];
                if (lin_dval_cmp(st, cv, best_v) < 0) {
                    best = c;
                    best_v = cv;
                }
            }
            if (lin_dval_cmp(st, val, best_v) <= 0) {
                if (moved)
                    arr[idx] = val;
                lin_part_release_rw(st, pid0, moved);
                return LIN_OK;
            }
            arr[idx] = best_v;
            idx = best;
            moved = 1;
        }
    } else {
        rc = mds_heap_raw_get(st, idx, &val);
        if (rc != LIN_OK)
            return rc;
    }

    lin_part_rc_t rrc;
    lin_part_rc_init(&rrc, st);
    for (;;) {
        uint64_t c0 = (idx << 2) + 1u;
        if (c0 >= len)
            break;
        uint64_t c1 = c0 + 4u;
        if (c1 > len)
            c1 = len;
        uint32_t loc0 = 0u;
        uint32_t pi0 = mds_lin_div_u64(c0, epp, inv, &loc0);
        rc = lin_part_rc_pin(&rrc, pids[pi0]);
        if (rc != LIN_OK) {
            lin_part_rc_done(&rrc);
            return rc;
        }
        uint64_t best = c0;
        lin_dval_t best_v = mds_hp_arr_ro(rrc.base)[loc0];
        uint32_t nch = (uint32_t)(c1 - c0);
        if (loc0 + nch <= epp) {
            const lin_dval_t* arr = mds_hp_arr_ro(rrc.base);
            for (uint32_t k = 1u; k < nch; k++) {
                lin_dval_t cv = arr[loc0 + k];
                if (lin_dval_cmp(st, cv, best_v) < 0) {
                    best = c0 + k;
                    best_v = cv;
                }
            }
        } else {
            for (uint64_t c = c0 + 1u; c < c1; c++) {
                uint32_t loc = 0u;
                uint32_t pi = mds_lin_div_u64(c, epp, inv, &loc);
                rc = lin_part_rc_pin(&rrc, pids[pi]);
                if (rc != LIN_OK) {
                    lin_part_rc_done(&rrc);
                    return rc;
                }
                lin_dval_t cv = mds_hp_arr_ro(rrc.base)[loc];
                if (lin_dval_cmp(st, cv, best_v) < 0) {
                    best = c;
                    best_v = cv;
                }
            }
        }
        if (lin_dval_cmp(st, val, best_v) <= 0)
            break;
        lin_part_rc_done(&rrc);
        rc = mds_heap_raw_set(st, idx, best_v);
        if (rc != LIN_OK)
            return rc;
        idx = best;
        moved = 1;
    }
    lin_part_rc_done(&rrc);
    return moved ? mds_heap_raw_set(st, idx, val) : LIN_OK;
}

int mds_heap_init(lin_store_t* st, uint64_t init_cap)
{
    if (!st)
        return LIN_ERR_INVALID;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->magic == MDS_HEAP_MAGIC)
        return LIN_OK;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    uint32_t psize = lin_store_part_size(st);
    uint32_t epp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 4) : 0u;
    if (epp < 2u)
        return LIN_ERR_INVALID;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_HEAP_MAGIC;
    sm->epp = epp;
    sm->epp_inv = mds_lin_fastdiv_inv(epp);
    sm->active_blob_part = LIN_INVALID_ID;
    if (init_cap > 0u) {
        int rc = mds_hp_ensure_cap(st, init_cap, LIN_KIND_HEAP);
        if (rc != LIN_OK)
            return rc;
    }
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_heap_validate_open(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_CORRUPT;
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t psize = lin_store_part_size(st);
    uint32_t exp_epp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 4) : 0u;
    if (sm->magic != MDS_HEAP_MAGIC || exp_epp < 2u || sm->epp != exp_epp
        || sm->epp_inv != mds_lin_fastdiv_inv(exp_epp)
        || sm->len > sm->cap || sm->cap != (uint64_t)sm->num_parts * (uint64_t)exp_epp)
        return LIN_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, &rb);
    if (sm->num_parts > 0u && (!pids || rb < (size_t)sm->num_parts * sizeof(uint32_t)))
        return LIN_ERR_CORRUPT;
    return mds_lin_validate_parts(st, pids, sm->num_parts, LIN_KIND_HEAP, sm->active_blob_part);
}

int mds_heap_compact(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    uint64_t len = sm->len;
    if (len == 0u)
        return mds_heap_clear(st);

    uint32_t epp = sm->epp;
    uint32_t old_np = sm->num_parts;
    uint32_t new_np = (uint32_t)((len + epp - 1u) / epp);
    uint32_t* old_pids = old_np ? (uint32_t*)malloc((size_t)old_np * sizeof(uint32_t)) : NULL;
    if (old_np && !old_pids)
        return LIN_ERR_OOM;
    if (old_np > 0u)
        memcpy(old_pids, lin_store_routing_ptr_const(st, NULL), (size_t)old_np * sizeof(uint32_t));

    if ((size_t)len > SIZE_MAX / sizeof(lin_dval_t)) {
        free(old_pids);
        return LIN_ERR_OOM;
    }
    lin_dval_t* orig = (lin_dval_t*)malloc((size_t)len * sizeof(lin_dval_t));
    lin_dval_t* fresh = (lin_dval_t*)malloc((size_t)len * sizeof(lin_dval_t));
    if (!orig || !fresh) {
        free(orig);
        free(fresh);
        free(old_pids);
        return LIN_ERR_OOM;
    }
    int rc = LIN_OK;
    size_t copied = 0u;
    for (uint32_t p = 0u; p < old_np && copied < len; p++) {
        const void* pbase = NULL;
        rc = lin_part_acquire_ro(st, old_pids[p], &pbase);
        if (rc != LIN_OK)
            break;
        size_t take = (size_t)len - copied;
        if (take > epp)
            take = epp;
        memcpy(orig + copied, mds_hp_arr_ro(pbase), take * sizeof(lin_dval_t));
        lin_part_release_ro(st, old_pids[p]);
        copied += take;
    }
    if (rc == LIN_OK && copied != (size_t)len)
        rc = LIN_ERR_CORRUPT;

    uint32_t new_blob = LIN_INVALID_ID;
    size_t cloned = 0u;
    for (size_t i = 0u; rc == LIN_OK && i < (size_t)len; i++) {
        fresh[i] = orig[i];
        if (lin_dval_is_ref(orig[i])) {
            rc = lin_dval_clone(st, &new_blob, orig[i], &fresh[i]);
            if (rc != LIN_OK)
                break;
        }
        cloned++;
    }

    uint32_t* new_pids = (rc == LIN_OK) ? (uint32_t*)calloc(new_np, sizeof(uint32_t)) : NULL;
    if (rc == LIN_OK && !new_pids)
        rc = LIN_ERR_OOM;
    uint32_t alloc_np = 0u;
    for (uint32_t p = 0u; rc == LIN_OK && p < new_np; p++) {
        uint32_t pid = LIN_INVALID_ID;
        rc = mds_lin_alloc_dpart(st, LIN_KIND_HEAP, &pid);
        if (rc != LIN_OK)
            break;
        new_pids[alloc_np++] = pid;
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid, &pbase);
        if (rc != LIN_OK)
            break;
        size_t start = (size_t)p * epp;
        size_t take = (size_t)len - start;
        if (take > epp)
            take = epp;
        memcpy(mds_hp_arr_rw(pbase), fresh + start, take * sizeof(lin_dval_t));
        mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (uint32_t)take * (uint32_t)sizeof(lin_dval_t));
        lin_part_release_rw(st, pid, 1);
    }

    if (rc == LIN_OK) {
        rc = lin_store_routing_resize(st, (size_t)new_np * sizeof(uint32_t));
        if (rc == LIN_OK) {
            memcpy(lin_store_routing_ptr(st, NULL), new_pids, (size_t)new_np * sizeof(uint32_t));
            lin_store_mark_routing_dirty(st, 0u, (size_t)new_np * sizeof(uint32_t));
            for (size_t i = 0u; i < (size_t)len; i++) {
                if (lin_dval_is_ref(orig[i]))
                    lin_dval_release(st, orig[i]);
            }
            sm = mds_hp_sm(st);
            sm->num_parts = new_np;
            sm->cap = (uint64_t)new_np * epp;
            sm->active_blob_part = new_blob;
            lin_store_mark_meta_dirty(st);
            for (uint32_t i = 0u; i < old_np; i++)
                (void)lin_part_free(st, old_pids[i]);
            lin_store_val_sweep(st, 0);
        }
    }
    if (rc != LIN_OK) {
        for (size_t i = 0u; i < cloned; i++) {
            if (lin_dval_is_ref(orig[i]) && lin_dval_is_ref(fresh[i]))
                lin_dval_release(st, fresh[i]);
        }
        for (uint32_t i = 0u; i < alloc_np; i++)
            (void)lin_part_free(st, new_pids[i]);
        lin_store_val_sweep(st, 0);
    }
    free(new_pids);
    free(orig);
    free(fresh);
    free(old_pids);
    return rc;
}

uint32_t* mds_heap_blob_part_ptr(lin_store_t* st)
{
    return &mds_hp_sm(st)->active_blob_part;
}

int mds_heap_push(lin_store_t* st, lin_dval_t val)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    int rc = mds_heap_raw_push(st, val);
    if (rc != LIN_OK)
        return rc;
    return mds_hp_sift_up(st, mds_hp_sm_const(st)->len - 1u);
}

int mds_heap_push_many(lin_store_t* st, const lin_dval_t* vals, size_t n)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    if (n == 0u)
        return LIN_OK;
    uint64_t old_len = mds_hp_sm_const(st)->len;
    int rc = mds_hp_ensure_cap(st, old_len + (uint64_t)n, LIN_KIND_HEAP);
    if (rc != LIN_OK)
        return rc;
    const mds_heap_smeta_t* smc = mds_hp_sm_const(st);
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint32_t epp = smc->epp;
    uint64_t inv = smc->epp_inv;
    uint32_t cur_pid = LIN_INVALID_ID;
    void* cur_base = NULL;
    uint32_t cur_high = 0u;
    for (size_t i = 0u; i < n; i++) {
        uint64_t pos = old_len + (uint64_t)i;
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u64(pos, epp, inv, &loc);
        uint32_t pid = pids[pi];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != LIN_INVALID_ID) {
                mds_lin_bump_used(st, cur_pid, cur_base,
                    MDS_LIN_DPART_HDR_OFF + cur_high * (uint32_t)sizeof(lin_dval_t));
                lin_part_release_rw(st, cur_pid, 1);
            }
            rc = lin_part_acquire_rw(st, pid, &cur_base);
            if (rc != LIN_OK)
                return rc;
            cur_pid = pid;
            cur_high = 0u;
        }
        mds_hp_arr_rw(cur_base)[loc] = vals[i];
        if (loc + 1u > cur_high)
            cur_high = loc + 1u;
    }
    if (cur_pid != LIN_INVALID_ID) {
        mds_lin_bump_used(st, cur_pid, cur_base, MDS_LIN_DPART_HDR_OFF + cur_high * (uint32_t)sizeof(lin_dval_t));
        lin_part_release_rw(st, cur_pid, 1);
    }

    uint64_t nlen = old_len + (uint64_t)n;
    mds_hp_sm(st)->len = nlen;
    uint64_t start = (nlen > 1u) ? (((nlen - 2u) >> 2) + 1u) : 0u;
    for (uint64_t i = start; i-- > 0u;) {
        rc = mds_hp_sift_down(st, i, nlen);
        if (rc != LIN_OK) {
            mds_hp_sm(st)->len = old_len;
            return rc;
        }
    }
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_heap_pop(lin_store_t* st, lin_dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ok = 0;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return LIN_OK;
    int rc = mds_heap_raw_get(st, 0u, out_val);
    if (rc != LIN_OK)
        return rc;
    uint64_t nlen = sm->len - 1u;
    sm->len = nlen;
    if (nlen > 0u) {
        lin_dval_t last = lin_dval_undef();
        rc = mds_heap_raw_get(st, nlen, &last);
        if (rc != LIN_OK)
            return rc;
        rc = mds_heap_raw_set(st, 0u, last);
        if (rc != LIN_OK)
            return rc;
        rc = mds_hp_sift_down(st, 0u, nlen);
        if (rc != LIN_OK)
            return rc;
    }
    lin_store_mark_meta_dirty(st);
    *out_ok = 1;
    return LIN_OK;
}

int mds_heap_peek(lin_store_t* st, lin_dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    if (mds_hp_sm_const(st)->len == 0u)
        return LIN_OK;
    int rc = mds_heap_raw_get(st, 0u, out_val);
    if (rc != LIN_OK)
        return rc;
    *out_ok = 1;
    return LIN_OK;
}

int mds_heap_push_pop(lin_store_t* st, lin_dval_t val, lin_dval_t* out_val)
{
    if (!st || !out_val)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u) {
        *out_val = val;
        return LIN_OK;
    }
    lin_dval_t root = lin_dval_undef();
    int rc = mds_heap_raw_get(st, 0u, &root);
    if (rc != LIN_OK)
        return rc;
    if (lin_dval_cmp(st, val, root) <= 0) {
        *out_val = val;
        return LIN_OK;
    }
    *out_val = root;
    rc = mds_heap_raw_set(st, 0u, val);
    if (rc != LIN_OK)
        return rc;
    rc = mds_hp_sift_down(st, 0u, sm->len);
    lin_store_mark_meta_dirty(st);
    return rc;
}

int mds_heap_replace(lin_store_t* st, lin_dval_t val, lin_dval_t* out_val, int* out_had)
{
    if (!st || !out_val || !out_had)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_had = 0;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return mds_heap_push(st, val);
    int rc = mds_heap_raw_get(st, 0u, out_val);
    if (rc != LIN_OK)
        return rc;
    *out_had = 1;
    rc = mds_heap_raw_set(st, 0u, val);
    if (rc != LIN_OK)
        return rc;
    rc = mds_hp_sift_down(st, 0u, sm->len);
    lin_store_mark_meta_dirty(st);
    return rc;
}

static inline int mds_hp_sort_lt(lin_store_t* st, int reverse, lin_dval_t a, lin_dval_t b)
{
    int c = lin_dval_cmp(st, a, b);
    return reverse ? (c > 0) : (c < 0);
}

static void mds_hp_sort_dvals(lin_store_t* st, lin_dval_t* a, size_t n, int reverse)
{
    for (size_t start = n >> 1; start-- > 0u;) {
        size_t i = start;
        lin_dval_t v = a[i];
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= n)
                break;
            if (c + 1u < n && mds_hp_sort_lt(st, reverse, a[c], a[c + 1u]))
                c++;
            if (!mds_hp_sort_lt(st, reverse, v, a[c]))
                break;
            a[i] = a[c];
            i = c;
        }
        a[i] = v;
    }
    for (size_t end = n; end-- > 1u;) {
        lin_dval_t v = a[end];
        a[end] = a[0];
        size_t i = 0u;
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= end)
                break;
            if (c + 1u < end && mds_hp_sort_lt(st, reverse, a[c], a[c + 1u]))
                c++;
            if (!mds_hp_sort_lt(st, reverse, v, a[c]))
                break;
            a[i] = a[c];
            i = c;
        }
        a[i] = v;
    }
}

typedef struct {
    lin_dval_t val;
    uint64_t idx;
} mds_hp_cand_t;

static void mds_hp_cand_up(lin_store_t* st, mds_hp_cand_t* h, size_t i)
{
    while (i > 0u) {
        size_t p = (i - 1u) >> 1;
        if (lin_dval_cmp(st, h[i].val, h[p].val) >= 0)
            break;
        mds_hp_cand_t t = h[i];
        h[i] = h[p];
        h[p] = t;
        i = p;
    }
}

static void mds_hp_cand_down(lin_store_t* st, mds_hp_cand_t* h, size_t n, size_t i)
{
    for (;;) {
        size_t l = (i << 1) + 1u;
        if (l >= n)
            break;
        size_t r = l + 1u;
        size_t best = l;
        if (r < n && lin_dval_cmp(st, h[r].val, h[l].val) < 0)
            best = r;
        if (lin_dval_cmp(st, h[i].val, h[best].val) <= 0)
            break;
        mds_hp_cand_t t = h[i];
        h[i] = h[best];
        h[best] = t;
        i = best;
    }
}

int mds_heap_top_n(lin_store_t* st, size_t k, int reverse, lin_dval_t** out_vals, size_t* out_n)
{
    *out_vals = NULL;
    *out_n = 0u;
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    if (sm->len == 0u || k == 0u)
        return LIN_OK;
    size_t len = (size_t)sm->len;
    size_t take = k < len ? k : len;

    if (!reverse && take * 6u < len) {
        if (take > SIZE_MAX / sizeof(lin_dval_t) || take > (SIZE_MAX - 4u) / (4u * sizeof(mds_hp_cand_t)))
            return LIN_ERR_OOM;
        lin_dval_t* out = (lin_dval_t*)malloc(take * sizeof(lin_dval_t));
        size_t hcap = take * 4u + 4u;
        mds_hp_cand_t* cand = (mds_hp_cand_t*)malloc(hcap * sizeof(mds_hp_cand_t));
        if (!out || !cand) {
            free(out);
            free(cand);
            return LIN_ERR_OOM;
        }
        lin_dval_t root = lin_dval_undef();
        int rc = mds_heap_raw_get(st, 0u, &root);
        if (rc != LIN_OK) {
            free(out);
            free(cand);
            return rc;
        }
        size_t cn = 1u;
        cand[0].val = root;
        cand[0].idx = 0u;
        size_t got = 0u;
        while (got < take && cn > 0u) {
            mds_hp_cand_t top = cand[0];
            cand[0] = cand[--cn];
            if (cn > 0u)
                mds_hp_cand_down(st, cand, cn, 0u);
            out[got++] = top.val;
            if (got == take)
                break;
            uint64_t c0 = (top.idx << 2) + 1u;
            for (uint64_t c = c0; c < c0 + 4u && c < sm->len && cn < hcap; c++) {
                lin_dval_t cv = lin_dval_undef();
                rc = mds_heap_raw_get(st, c, &cv);
                if (rc != LIN_OK) {
                    free(out);
                    free(cand);
                    return rc;
                }
                cand[cn].val = cv;
                cand[cn].idx = c;
                mds_hp_cand_up(st, cand, cn);
                cn++;
            }
        }
        free(cand);
        *out_vals = out;
        *out_n = got;
        return LIN_OK;
    }

    if (len > SIZE_MAX / sizeof(lin_dval_t))
        return LIN_ERR_OOM;
    lin_dval_t* all = (lin_dval_t*)malloc(len * sizeof(lin_dval_t));
    if (!all)
        return LIN_ERR_OOM;
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    size_t copied = 0u;
    for (uint32_t p = 0u; p < sm->num_parts && copied < len; p++) {
        const void* pbase = NULL;
        int rc = lin_part_acquire_ro(st, pids[p], &pbase);
        if (rc != LIN_OK) {
            free(all);
            return rc;
        }
        size_t chunk = len - copied;
        if (chunk > epp)
            chunk = epp;
        memcpy(all + copied, mds_hp_arr_ro(pbase), chunk * sizeof(lin_dval_t));
        lin_part_release_ro(st, pids[p]);
        copied += chunk;
    }
    if (copied < len) {
        free(all);
        return LIN_ERR_CORRUPT;
    }
    mds_hp_sort_dvals(st, all, len, reverse);
    *out_vals = all;
    *out_n = take;
    return LIN_OK;
}

int mds_heap_clear(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_heap_smeta_t saved = *mds_hp_sm(st);
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint64_t done = 0u;
    for (uint32_t p = 0u; p < saved.num_parts && done < saved.len; p++) {
        const void* pbase = NULL;
        if (lin_part_acquire_ro(st, pids[p], &pbase) == LIN_OK) {
            uint64_t take = saved.len - done;
            if (take > saved.epp)
                take = saved.epp;
            lin_dval_t* tmp = (lin_dval_t*)malloc((size_t)take * sizeof(lin_dval_t));
            if (tmp)
                memcpy(tmp, mds_hp_arr_ro(pbase), (size_t)take * sizeof(lin_dval_t));
            lin_part_release_ro(st, pids[p]);
            if (tmp) {
                for (uint64_t i = 0u; i < take; i++) {
                    if (lin_dval_is_ref(tmp[i]))
                        lin_dval_release(st, tmp[i]);
                }
                free(tmp);
            }
            done += take;
        }
    }
    for (uint32_t p = 0u; p < saved.num_parts; p++)
        (void)lin_part_free(st, pids[p]);
    lin_store_val_sweep(st, 0);
    (void)lin_store_routing_resize(st, 0u);
    memset(mds_hp_sm(st), 0, sizeof(mds_heap_smeta_t));
    return mds_heap_init(st, 0u);
}

// =========================================================================
// MinMaxHeap (partition-0 in-place + hole-moving sift + 64B dpart_hdr)
// =========================================================================

static inline mds_mmh_entry_t* mds_mmh_arr_rw(void* pbase)
{
    return (mds_mmh_entry_t*)(void*)((uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline const mds_mmh_entry_t* mds_mmh_arr_ro(const void* pbase)
{
    return (const mds_mmh_entry_t*)(const void*)((const uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline int mds_mmh_is_min_level(uint64_t idx)
{
    uint32_t lvl = 63u - (uint32_t)__builtin_clzll(idx + 1u);
    return (lvl & 1u) == 0u;
}

static int mds_mmh_get(lin_store_t* st, uint64_t idx, mds_mmh_entry_t* out)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u64(idx, sm->epp, sm->epp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return LIN_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)lin_store_routing_ptr_const(st, NULL))[pi];
    const void* pbase = NULL;
    int rc = lin_part_acquire_ro(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    *out = mds_mmh_arr_ro(pbase)[loc];
    lin_part_release_ro(st, pid);
    return LIN_OK;
}

static int mds_mmh_set(lin_store_t* st, uint64_t idx, const mds_mmh_entry_t* in)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u64(idx, sm->epp, sm->epp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return LIN_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)lin_store_routing_ptr_const(st, NULL))[pi];
    void* pbase = NULL;
    int rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_mmh_arr_rw(pbase)[loc] = *in;
    mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(mds_mmh_entry_t));
    lin_part_release_rw(st, pid, 1);
    return LIN_OK;
}

static int mds_mmh_push_up_dir(lin_store_t* st, uint64_t i, int is_min, mds_mmh_entry_t cur)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t epp = sm->epp;
    int moved = 0;

    while (i >= 3u && i >= epp) {
        uint64_t gp = (((i - 1u) >> 1) - 1u) >> 1;
        mds_mmh_entry_t eg;
        int rc = mds_mmh_get(st, gp, &eg);
        if (rc != LIN_OK)
            return rc;
        if (is_min ? (cur.prio < eg.prio) : (cur.prio > eg.prio)) {
            rc = mds_mmh_set(st, i, &eg);
            if (rc != LIN_OK)
                return rc;
            i = gp;
            moved = 1;
        } else {
            return moved ? mds_mmh_set(st, i, &cur) : LIN_OK;
        }
    }

    if (i < epp && sm->num_parts > 0u) {
        uint32_t pid0 = ((const uint32_t*)lin_store_routing_ptr_const(st, NULL))[0];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_mmh_entry_t* arr = mds_mmh_arr_rw(pbase);
        while (i >= 3u) {
            uint64_t gp = (((i - 1u) >> 1) - 1u) >> 1;
            if (is_min ? (cur.prio < arr[gp].prio) : (cur.prio > arr[gp].prio)) {
                arr[i] = arr[gp];
                i = gp;
                moved = 1;
            } else {
                break;
            }
        }
        if (moved) {
            arr[i] = cur;
            mds_lin_bump_used(st, pid0, pbase, MDS_LIN_DPART_HDR_OFF + (uint32_t)(i + 1u) * (uint32_t)sizeof(mds_mmh_entry_t));
        }
        lin_part_release_rw(st, pid0, moved);
        return LIN_OK;
    }
    return moved ? mds_mmh_set(st, i, &cur) : LIN_OK;
}

static int mds_mmh_push_up(lin_store_t* st, uint64_t i, mds_mmh_entry_t ei)
{
    if (i == 0u)
        return LIN_OK;
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t epp = sm->epp;
    if (__builtin_expect(i < epp && sm->num_parts > 0u, 1)) {
        uint32_t pid0 = ((const uint32_t*)lin_store_routing_ptr_const(st, NULL))[0];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_mmh_entry_t* arr = mds_mmh_arr_rw(pbase);
        uint64_t p = (i - 1u) >> 1;
        int is_min = mds_mmh_is_min_level(i);
        int dir_min = is_min;
        int moved = 0;
        if (is_min ? (ei.prio > arr[p].prio) : (ei.prio < arr[p].prio)) {
            arr[i] = arr[p];
            i = p;
            dir_min = !is_min;
            moved = 1;
        }
        while (i >= 3u) {
            uint64_t gp = (((i - 1u) >> 1) - 1u) >> 1;
            if (dir_min ? (ei.prio < arr[gp].prio) : (ei.prio > arr[gp].prio)) {
                arr[i] = arr[gp];
                i = gp;
                moved = 1;
            } else {
                break;
            }
        }
        if (moved)
            arr[i] = ei;
        lin_part_release_rw(st, pid0, moved);
        return LIN_OK;
    }

    uint64_t p = (i - 1u) >> 1;
    mds_mmh_entry_t ep;
    int rc = mds_mmh_get(st, p, &ep);
    if (rc != LIN_OK)
        return rc;
    int is_min = mds_mmh_is_min_level(i);
    if (is_min ? (ei.prio > ep.prio) : (ei.prio < ep.prio)) {
        rc = mds_mmh_set(st, i, &ep);
        if (rc != LIN_OK)
            return rc;
        rc = mds_mmh_set(st, p, &ei);
        if (rc != LIN_OK)
            return rc;
        return mds_mmh_push_up_dir(st, p, !is_min, ei);
    }
    return mds_mmh_push_up_dir(st, i, is_min, ei);
}

static int mds_mmh_push_down(lin_store_t* st, uint64_t i, uint64_t len, int has_cur, mds_mmh_entry_t cur_in)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    uint64_t inv = sm->epp_inv;
    mds_mmh_entry_t cur_e = cur_in;
    int dirty = has_cur;

    // Partition-0 in-place fast path: covers top 9-11 levels in ONE SINGLE RW pin!
    if (i < epp && sm->num_parts > 0u) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_mmh_entry_t* arr = mds_mmh_arr_rw(pbase);
        if (!has_cur)
            cur_e = arr[i];
        int p0_mod = 0;
        int finished = 0;
        for (;;) {
            uint64_t l = (i << 1) + 1u;
            if (l >= len) {
                finished = 1;
                break;
            }
            uint64_t gc = (l << 1) + 1u;
            uint64_t max_touch = (gc < len) ? ((gc + 3u < len) ? (gc + 3u) : (len - 1u))
                                            : ((l + 1u < len) ? (l + 1u) : l);
            if (max_touch >= epp)
                break;

            int is_min = mds_mmh_is_min_level(i);
            uint64_t best = l;
            double best_p = arr[l].prio;
            if (l + 1u < len && (is_min ? (arr[l + 1u].prio < best_p) : (arr[l + 1u].prio > best_p))) {
                best = l + 1u;
                best_p = arr[best].prio;
            }
            for (uint64_t g = gc; g < gc + 4u && g < len; g++) {
                if (is_min ? (arr[g].prio < best_p) : (arr[g].prio > best_p)) {
                    best = g;
                    best_p = arr[g].prio;
                }
            }
            if (best >= gc) {
                if (is_min ? (best_p < cur_e.prio) : (best_p > cur_e.prio)) {
                    arr[i] = arr[best];
                    p0_mod = 1;
                    dirty = 1;
                    uint64_t bp = (best - 1u) >> 1;
                    if (is_min ? (cur_e.prio > arr[bp].prio) : (cur_e.prio < arr[bp].prio)) {
                        mds_mmh_entry_t tmp = arr[bp];
                        arr[bp] = cur_e;
                        cur_e = tmp;
                    }
                    i = best;
                    continue;
                }
                finished = 1;
                break;
            }
            if (is_min ? (best_p < cur_e.prio) : (best_p > cur_e.prio)) {
                arr[i] = arr[best];
                i = best;
                p0_mod = 1;
                dirty = 1;
            }
            finished = 1;
            break;
        }
        if (finished) {
            if (dirty) {
                arr[i] = cur_e;
                p0_mod = 1;
                mds_lin_bump_used(st, pid0, pbase,
                    MDS_LIN_DPART_HDR_OFF + (uint32_t)(i + 1u) * (uint32_t)sizeof(mds_mmh_entry_t));
            }
            lin_part_release_rw(st, pid0, p0_mod);
            return LIN_OK;
        }
        lin_part_release_rw(st, pid0, p0_mod);
        has_cur = 1;
    }

    if (!has_cur) {
        int rc = mds_mmh_get(st, i, &cur_e);
        if (rc != LIN_OK)
            return rc;
    }

    // Multi-partition hole-moving sift with RO pin cursor
    lin_part_rc_t rrc;
    lin_part_rc_init(&rrc, st);
    for (;;) {
        uint64_t l = (i << 1) + 1u;
        if (l >= len)
            break;
        int is_min = mds_mmh_is_min_level(i);
        uint64_t cands[6];
        uint32_t nc = 0u;
        cands[nc++] = l;
        if (l + 1u < len)
            cands[nc++] = l + 1u;
        uint64_t gc = (l << 1) + 1u;
        for (uint32_t g = 0u; g < 4u && gc + g < len; g++)
            cands[nc++] = gc + g;

        uint64_t best = cands[0];
        mds_mmh_entry_t best_e;
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u64(best, epp, inv, &loc);
        int rc = lin_part_rc_pin(&rrc, pids[pi]);
        if (rc != LIN_OK) {
            lin_part_rc_done(&rrc);
            return rc;
        }
        best_e = mds_mmh_arr_ro(rrc.base)[loc];
        for (uint32_t c = 1u; c < nc; c++) {
            pi = mds_lin_div_u64(cands[c], epp, inv, &loc);
            rc = lin_part_rc_pin(&rrc, pids[pi]);
            if (rc != LIN_OK) {
                lin_part_rc_done(&rrc);
                return rc;
            }
            mds_mmh_entry_t ce = mds_mmh_arr_ro(rrc.base)[loc];
            if (is_min ? (ce.prio < best_e.prio) : (ce.prio > best_e.prio)) {
                best = cands[c];
                best_e = ce;
            }
        }
        lin_part_rc_done(&rrc);

        if (best >= gc) {
            if (is_min ? (best_e.prio < cur_e.prio) : (best_e.prio > cur_e.prio)) {
                rc = mds_mmh_set(st, i, &best_e);
                if (rc != LIN_OK)
                    return rc;
                dirty = 1;
                uint64_t bp = (best - 1u) >> 1;
                mds_mmh_entry_t bpe;
                rc = mds_mmh_get(st, bp, &bpe);
                if (rc != LIN_OK)
                    return rc;
                if (is_min ? (cur_e.prio > bpe.prio) : (cur_e.prio < bpe.prio)) {
                    rc = mds_mmh_set(st, bp, &cur_e);
                    if (rc != LIN_OK)
                        return rc;
                    cur_e = bpe;
                }
                i = best;
                continue;
            }
            break;
        }
        if (is_min ? (best_e.prio < cur_e.prio) : (best_e.prio > cur_e.prio)) {
            rc = mds_mmh_set(st, i, &best_e);
            if (rc != LIN_OK)
                return rc;
            i = best;
            dirty = 1;
        }
        break;
    }
    lin_part_rc_done(&rrc);
    return dirty ? mds_mmh_set(st, i, &cur_e) : LIN_OK;
}

int mds_mmh_init(lin_store_t* st, uint64_t init_cap)
{
    if (!st)
        return LIN_ERR_INVALID;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->magic == MDS_MMH_MAGIC)
        return LIN_OK;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    uint32_t psize = lin_store_part_size(st);
    uint32_t epp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 5) : 0u;
    if (epp < 2u)
        return LIN_ERR_INVALID;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_MMH_MAGIC;
    sm->epp = epp;
    sm->epp_inv = mds_lin_fastdiv_inv(epp);
    sm->active_blob_part = LIN_INVALID_ID;
    if (init_cap > 0u) {
        int rc = mds_hp_ensure_cap(st, init_cap, LIN_KIND_MINMAXHEAP);
        if (rc != LIN_OK)
            return rc;
    }
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_mmh_validate_open(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_CORRUPT;
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t psize = lin_store_part_size(st);
    uint32_t exp_epp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 5) : 0u;
    if (sm->magic != MDS_MMH_MAGIC || exp_epp < 2u || sm->epp != exp_epp
        || sm->epp_inv != mds_lin_fastdiv_inv(exp_epp)
        || sm->len > sm->cap || sm->cap != (uint64_t)sm->num_parts * (uint64_t)exp_epp)
        return LIN_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, &rb);
    if (sm->num_parts > 0u && (!pids || rb < (size_t)sm->num_parts * sizeof(uint32_t)))
        return LIN_ERR_CORRUPT;
    return mds_lin_validate_parts(st, pids, sm->num_parts, LIN_KIND_MINMAXHEAP, sm->active_blob_part);
}

int mds_mmh_compact(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    uint64_t len = sm->len;
    if (len == 0u)
        return mds_mmh_clear(st);

    uint32_t epp = sm->epp;
    uint32_t old_np = sm->num_parts;
    uint32_t new_np = (uint32_t)((len + epp - 1u) / epp);
    uint32_t* old_pids = old_np ? (uint32_t*)malloc((size_t)old_np * sizeof(uint32_t)) : NULL;
    if (old_np && !old_pids)
        return LIN_ERR_OOM;
    if (old_np > 0u)
        memcpy(old_pids, lin_store_routing_ptr_const(st, NULL), (size_t)old_np * sizeof(uint32_t));

    mds_mmh_entry_t* orig = NULL;
    size_t n = 0u;
    int rc = mds_mmh_raw_entries(st, &orig, &n);
    if (rc != LIN_OK) {
        free(old_pids);
        return rc;
    }
    mds_mmh_entry_t* fresh = (mds_mmh_entry_t*)malloc((n ? n : 1u) * sizeof(mds_mmh_entry_t));
    if (!fresh) {
        free(orig);
        free(old_pids);
        return LIN_ERR_OOM;
    }
    uint32_t new_blob = LIN_INVALID_ID;
    size_t cloned = 0u;
    for (size_t i = 0u; i < n; i++) {
        fresh[i] = orig[i];
        if (lin_dval_is_ref(orig[i].val)) {
            rc = lin_dval_clone(st, &new_blob, orig[i].val, &fresh[i].val);
            if (rc != LIN_OK)
                break;
        }
        cloned++;
    }

    uint32_t* new_pids = (rc == LIN_OK) ? (uint32_t*)calloc(new_np, sizeof(uint32_t)) : NULL;
    if (rc == LIN_OK && !new_pids)
        rc = LIN_ERR_OOM;
    uint32_t alloc_np = 0u;
    for (uint32_t p = 0u; rc == LIN_OK && p < new_np; p++) {
        uint32_t pid = LIN_INVALID_ID;
        rc = mds_lin_alloc_dpart(st, LIN_KIND_MINMAXHEAP, &pid);
        if (rc != LIN_OK)
            break;
        new_pids[alloc_np++] = pid;
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid, &pbase);
        if (rc != LIN_OK)
            break;
        size_t start = (size_t)p * epp;
        size_t take = n - start;
        if (take > epp)
            take = epp;
        memcpy(mds_mmh_arr_rw(pbase), fresh + start, take * sizeof(mds_mmh_entry_t));
        mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (uint32_t)take * (uint32_t)sizeof(mds_mmh_entry_t));
        lin_part_release_rw(st, pid, 1);
    }

    if (rc == LIN_OK) {
        rc = lin_store_routing_resize(st, (size_t)new_np * sizeof(uint32_t));
        if (rc == LIN_OK) {
            memcpy(lin_store_routing_ptr(st, NULL), new_pids, (size_t)new_np * sizeof(uint32_t));
            lin_store_mark_routing_dirty(st, 0u, (size_t)new_np * sizeof(uint32_t));
            for (size_t i = 0u; i < n; i++) {
                if (lin_dval_is_ref(orig[i].val))
                    lin_dval_release(st, orig[i].val);
            }
            sm = mds_hp_sm(st);
            sm->num_parts = new_np;
            sm->cap = (uint64_t)new_np * epp;
            sm->active_blob_part = new_blob;
            lin_store_mark_meta_dirty(st);
            for (uint32_t i = 0u; i < old_np; i++)
                (void)lin_part_free(st, old_pids[i]);
            lin_store_val_sweep(st, 0);
        }
    }
    if (rc != LIN_OK) {
        for (size_t i = 0u; i < cloned; i++) {
            if (lin_dval_is_ref(orig[i].val) && lin_dval_is_ref(fresh[i].val))
                lin_dval_release(st, fresh[i].val);
        }
        for (uint32_t i = 0u; i < alloc_np; i++)
            (void)lin_part_free(st, new_pids[i]);
        lin_store_val_sweep(st, 0);
    }
    free(new_pids);
    free(orig);
    free(fresh);
    free(old_pids);
    return rc;
}

uint32_t* mds_mmh_blob_part_ptr(lin_store_t* st)
{
    return &mds_hp_sm(st)->active_blob_part;
}

int mds_mmh_push(lin_store_t* st, double prio, lin_dval_t val)
{
    if (!st || isnan(prio))
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    uint64_t idx = mds_hp_sm_const(st)->len;
    int rc = mds_hp_ensure_cap(st, idx + 1u, LIN_KIND_MINMAXHEAP);
    if (rc != LIN_OK)
        return rc;
    mds_mmh_entry_t e = { prio, 0u, val };
    rc = mds_mmh_set(st, idx, &e);
    if (rc != LIN_OK)
        return rc;
    mds_hp_sm(st)->len = idx + 1u;
    rc = mds_mmh_push_up(st, idx, e);
    lin_store_mark_meta_dirty(st);
    return rc;
}

int mds_mmh_push_many(lin_store_t* st, const double* prios, const lin_dval_t* vals, size_t n)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    if (n == 0u)
        return LIN_OK;
    for (size_t i = 0u; i < n; i++) {
        if (isnan(prios[i]))
            return LIN_ERR_INVALID;
    }
    uint64_t old_len = mds_hp_sm_const(st)->len;
    int rc = mds_hp_ensure_cap(st, old_len + (uint64_t)n, LIN_KIND_MINMAXHEAP);
    if (rc != LIN_OK)
        return rc;
    const mds_heap_smeta_t* smc = mds_hp_sm_const(st);
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint32_t epp = smc->epp;
    uint64_t inv = smc->epp_inv;
    uint32_t cur_pid = LIN_INVALID_ID;
    void* cur_base = NULL;
    uint32_t cur_high = 0u;
    for (size_t i = 0u; i < n; i++) {
        uint64_t pos = old_len + (uint64_t)i;
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u64(pos, epp, inv, &loc);
        uint32_t pid = pids[pi];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != LIN_INVALID_ID) {
                mds_lin_bump_used(st, cur_pid, cur_base,
                    MDS_LIN_DPART_HDR_OFF + cur_high * (uint32_t)sizeof(mds_mmh_entry_t));
                lin_part_release_rw(st, cur_pid, 1);
            }
            rc = lin_part_acquire_rw(st, pid, &cur_base);
            if (rc != LIN_OK)
                return rc;
            cur_pid = pid;
            cur_high = 0u;
        }
        mds_mmh_entry_t e = { prios[i], 0u, vals[i] };
        mds_mmh_arr_rw(cur_base)[loc] = e;
        if (loc + 1u > cur_high)
            cur_high = loc + 1u;
    }
    if (cur_pid != LIN_INVALID_ID) {
        mds_lin_bump_used(st, cur_pid, cur_base,
            MDS_LIN_DPART_HDR_OFF + cur_high * (uint32_t)sizeof(mds_mmh_entry_t));
        lin_part_release_rw(st, cur_pid, 1);
    }
    uint64_t nlen = old_len + (uint64_t)n;
    mds_hp_sm(st)->len = nlen;
    mds_mmh_entry_t z = { 0.0, 0u, lin_dval_undef() };
    for (uint64_t i = nlen >> 1; i-- > 0u;) {
        rc = mds_mmh_push_down(st, i, nlen, 0, z);
        if (rc != LIN_OK) {
            mds_hp_sm(st)->len = old_len;
            return rc;
        }
    }
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

static int mds_mmh_max_idx(lin_store_t* st, uint64_t* out_idx, mds_mmh_entry_t* out_e)
{
    uint64_t len = mds_hp_sm_const(st)->len;
    uint32_t pid0 = ((const uint32_t*)lin_store_routing_ptr_const(st, NULL))[0];
    const void* pbase = NULL;
    int rc = lin_part_acquire_ro(st, pid0, &pbase);
    if (rc != LIN_OK)
        return rc;
    const mds_mmh_entry_t* arr = mds_mmh_arr_ro(pbase);
    if (len == 1u) {
        *out_idx = 0u;
        *out_e = arr[0];
    } else if (len == 2u) {
        *out_idx = 1u;
        *out_e = arr[1];
    } else if (arr[1].prio >= arr[2].prio) {
        *out_idx = 1u;
        *out_e = arr[1];
    } else {
        *out_idx = 2u;
        *out_e = arr[2];
    }
    lin_part_release_ro(st, pid0);
    return LIN_OK;
}

int mds_mmh_peek_min(lin_store_t* st, double* out_prio, lin_dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    if (mds_hp_sm_const(st)->len == 0u)
        return LIN_OK;
    mds_mmh_entry_t e;
    int rc = mds_mmh_get(st, 0u, &e);
    if (rc != LIN_OK)
        return rc;
    if (out_prio)
        *out_prio = e.prio;
    if (out_val)
        *out_val = e.val;
    *out_ok = 1;
    return LIN_OK;
}

int mds_mmh_peek_max(lin_store_t* st, double* out_prio, lin_dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    if (mds_hp_sm_const(st)->len == 0u)
        return LIN_OK;
    uint64_t idx = 0u;
    mds_mmh_entry_t e;
    int rc = mds_mmh_max_idx(st, &idx, &e);
    if (rc != LIN_OK)
        return rc;
    if (out_prio)
        *out_prio = e.prio;
    if (out_val)
        *out_val = e.val;
    *out_ok = 1;
    return LIN_OK;
}

int mds_mmh_pop_min(lin_store_t* st, double* out_prio, lin_dval_t* out_val, int* out_ok)
{
    if (!st || !out_ok)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ok = 0;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return LIN_OK;
    mds_mmh_entry_t e;
    int rc = mds_mmh_get(st, 0u, &e);
    if (rc != LIN_OK)
        return rc;
    uint64_t nlen = sm->len - 1u;
    sm->len = nlen;
    if (nlen > 0u) {
        mds_mmh_entry_t last;
        rc = mds_mmh_get(st, nlen, &last);
        if (rc != LIN_OK)
            return rc;
        rc = mds_mmh_push_down(st, 0u, nlen, 1, last);
        if (rc != LIN_OK)
            return rc;
    }
    lin_store_mark_meta_dirty(st);
    if (out_prio)
        *out_prio = e.prio;
    if (out_val)
        *out_val = e.val;
    *out_ok = 1;
    return LIN_OK;
}

int mds_mmh_pop_max(lin_store_t* st, double* out_prio, lin_dval_t* out_val, int* out_ok)
{
    if (!st || !out_ok)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ok = 0;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return LIN_OK;
    uint64_t idx = 0u;
    mds_mmh_entry_t e;
    int rc = mds_mmh_max_idx(st, &idx, &e);
    if (rc != LIN_OK)
        return rc;
    uint64_t nlen = sm->len - 1u;
    sm->len = nlen;
    if (idx < nlen) {
        mds_mmh_entry_t last;
        rc = mds_mmh_get(st, nlen, &last);
        if (rc != LIN_OK)
            return rc;
        rc = mds_mmh_push_down(st, idx, nlen, 1, last);
        if (rc != LIN_OK)
            return rc;
    }
    lin_store_mark_meta_dirty(st);
    if (out_prio)
        *out_prio = e.prio;
    if (out_val)
        *out_val = e.val;
    *out_ok = 1;
    return LIN_OK;
}

int mds_mmh_raw_entries(lin_store_t* st, mds_mmh_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    if (sm->len == 0u)
        return LIN_OK;
    size_t len = (size_t)sm->len;
    if (len > SIZE_MAX / sizeof(mds_mmh_entry_t))
        return LIN_ERR_OOM;
    mds_mmh_entry_t* arr = (mds_mmh_entry_t*)malloc(len * sizeof(mds_mmh_entry_t));
    if (!arr)
        return LIN_ERR_OOM;
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    size_t copied = 0u;
    for (uint32_t p = 0u; p < sm->num_parts && copied < len; p++) {
        const void* pbase = NULL;
        int rc = lin_part_acquire_ro(st, pids[p], &pbase);
        if (rc != LIN_OK) {
            free(arr);
            return rc;
        }
        size_t take = len - copied;
        if (take > epp)
            take = epp;
        memcpy(arr + copied, mds_mmh_arr_ro(pbase), take * sizeof(mds_mmh_entry_t));
        lin_part_release_ro(st, pids[p]);
        copied += take;
    }
    *out_items = arr;
    *out_n = len;
    return LIN_OK;
}

static int mds_mmh_cmp_asc(const void* a, const void* b)
{
    double x = ((const mds_mmh_entry_t*)a)->prio;
    double y = ((const mds_mmh_entry_t*)b)->prio;
    return (x > y) - (x < y);
}

static int mds_mmh_cmp_desc(const void* a, const void* b)
{
    double x = ((const mds_mmh_entry_t*)a)->prio;
    double y = ((const mds_mmh_entry_t*)b)->prio;
    return (x < y) - (x > y);
}

int mds_mmh_sorted(lin_store_t* st, int reverse, mds_mmh_entry_t** out_items, size_t* out_n)
{
    int rc = mds_mmh_raw_entries(st, out_items, out_n);
    if (rc != LIN_OK || *out_n <= 1u)
        return rc;
    qsort(*out_items, *out_n, sizeof(mds_mmh_entry_t), reverse ? mds_mmh_cmp_desc : mds_mmh_cmp_asc);
    return LIN_OK;
}

int mds_mmh_clear(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_heap_smeta_t saved = *mds_hp_sm(st);
    const uint32_t* pids = (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
    uint64_t done = 0u;
    for (uint32_t p = 0u; p < saved.num_parts && done < saved.len; p++) {
        const void* pbase = NULL;
        if (lin_part_acquire_ro(st, pids[p], &pbase) == LIN_OK) {
            uint64_t take = saved.len - done;
            if (take > saved.epp)
                take = saved.epp;
            mds_mmh_entry_t* tmp = (mds_mmh_entry_t*)malloc((size_t)take * sizeof(mds_mmh_entry_t));
            if (tmp)
                memcpy(tmp, mds_mmh_arr_ro(pbase), (size_t)take * sizeof(mds_mmh_entry_t));
            lin_part_release_ro(st, pids[p]);
            if (tmp) {
                for (uint64_t i = 0u; i < take; i++) {
                    if (lin_dval_is_ref(tmp[i].val))
                        lin_dval_release(st, tmp[i].val);
                }
                free(tmp);
            }
            done += take;
        }
    }
    for (uint32_t p = 0u; p < saved.num_parts; p++)
        (void)lin_part_free(st, pids[p]);
    lin_store_val_sweep(st, 0);
    (void)lin_store_routing_resize(st, 0u);
    memset(mds_hp_sm(st), 0, sizeof(mds_heap_smeta_t));
    return mds_mmh_init(st, 0u);
}

// =========================================================================
// IndexedHeap (zero-is-empty hash table: 0=EMPTY, pos+1=LIVE, 0xFFFFFFFF=TOMB)
// =========================================================================

#define MDS_IXH_EMPTY 0u
#define MDS_IXH_TOMB 0xFFFFFFFFu

static inline mds_ixh_smeta_t* mds_ix_sm(lin_store_t* st)
{
    return (mds_ixh_smeta_t*)lin_store_smeta(st);
}

static inline const mds_ixh_smeta_t* mds_ix_sm_const(const lin_store_t* st)
{
    return (const mds_ixh_smeta_t*)lin_store_smeta_const(st);
}

static inline const uint32_t* mds_ix_hpids(const lin_store_t* st)
{
    return (const uint32_t*)lin_store_routing_ptr_const(st, NULL);
}

static inline const uint32_t* mds_ix_mpids(const lin_store_t* st, const mds_ixh_smeta_t* sm)
{
    return mds_ix_hpids(st) + sm->heap_parts;
}

static inline mds_ixh_entry_t* mds_ix_harr_rw(void* pbase)
{
    return (mds_ixh_entry_t*)(void*)((uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline const mds_ixh_entry_t* mds_ix_harr_ro(const void* pbase)
{
    return (const mds_ixh_entry_t*)(const void*)((const uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline mds_ixh_hslot_t* mds_ix_marr_rw(void* pbase)
{
    return (mds_ixh_hslot_t*)(void*)((uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline const mds_ixh_hslot_t* mds_ix_marr_ro(const void* pbase)
{
    return (const mds_ixh_hslot_t*)(const void*)((const uint8_t*)pbase + MDS_LIN_DPART_HDR_OFF);
}

static inline mds_ixh_hslot_t mds_ix_mslot_ro(const void* pbase, uint32_t loc)
{
    const lin_dpart_hdr_t* dh = (const lin_dpart_hdr_t*)pbase;
    if (MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(mds_ixh_hslot_t) > dh->used_bytes) {
        mds_ixh_hslot_t z = { 0u, MDS_IXH_EMPTY };
        return z;
    }
    return mds_ix_marr_ro(pbase)[loc];
}

static inline uint32_t mds_ix_hash_u32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static inline int mds_ix_better(int is_max, const mds_ixh_entry_t* a, const mds_ixh_entry_t* b)
{
    if (a->prio != b->prio)
        return is_max ? (a->prio > b->prio) : (a->prio < b->prio);
    return a->id < b->id;
}

static int mds_ix_hget(lin_store_t* st, uint32_t pos, mds_ixh_entry_t* out)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u32(pos, sm->heap_epp, sm->heap_inv, &loc);
    if (__builtin_expect(pi >= sm->heap_parts, 0))
        return LIN_ERR_CORRUPT;
    uint32_t pid = mds_ix_hpids(st)[pi];
    const void* pbase = NULL;
    int rc = lin_part_acquire_ro(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    *out = mds_ix_harr_ro(pbase)[loc];
    lin_part_release_ro(st, pid);
    return LIN_OK;
}

static int mds_ix_hset(lin_store_t* st, uint32_t pos, const mds_ixh_entry_t* in)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_lin_div_u32(pos, sm->heap_epp, sm->heap_inv, &loc);
    if (__builtin_expect(pi >= sm->heap_parts, 0))
        return LIN_ERR_CORRUPT;
    uint32_t pid = mds_ix_hpids(st)[pi];
    void* pbase = NULL;
    int rc = lin_part_acquire_rw(st, pid, &pbase);
    if (rc != LIN_OK)
        return rc;
    mds_ix_harr_rw(pbase)[loc] = *in;
    mds_lin_bump_used(st, pid, pbase, MDS_LIN_DPART_HDR_OFF + (loc + 1u) * (uint32_t)sizeof(mds_ixh_entry_t));
    lin_part_release_rw(st, pid, 1);
    return LIN_OK;
}

static int mds_ix_map_find(lin_store_t* st, uint32_t id, uint32_t* out_slot, uint32_t* out_pos, int* out_found)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return LIN_OK;
    const uint32_t* mpids = mds_ix_mpids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t mepp = sm->hash_epp;
    uint64_t minv = sm->hash_inv;
    uint32_t idx = mds_ix_hash_u32(id) & mask;
    uint32_t tomb = LIN_INVALID_ID;
    lin_part_rc_t prc;
    lin_part_rc_init(&prc, st);
    for (uint32_t step = 0u; step < sm->hash_cap; step++) {
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u32(idx, mepp, minv, &loc);
        if (__builtin_expect(pi >= sm->hash_parts, 0)) {
            lin_part_rc_done(&prc);
            return LIN_ERR_CORRUPT;
        }
        int rc = lin_part_rc_pin(&prc, mpids[pi]);
        if (rc != LIN_OK) {
            lin_part_rc_done(&prc);
            return rc;
        }
        mds_ixh_hslot_t sl = mds_ix_mslot_ro(prc.base, loc);
        if (sl.pos == MDS_IXH_EMPTY) {
            lin_part_rc_done(&prc);
            if (out_slot)
                *out_slot = (tomb != LIN_INVALID_ID) ? tomb : idx;
            return LIN_OK;
        }
        if (sl.pos == MDS_IXH_TOMB) {
            if (tomb == LIN_INVALID_ID)
                tomb = idx;
        } else {
            if (__builtin_expect(sl.pos - 1u >= sm->size, 0)) {
                lin_part_rc_done(&prc);
                return LIN_ERR_CORRUPT;
            }
            if (sl.id == id) {
                lin_part_rc_done(&prc);
                if (out_slot)
                    *out_slot = idx;
                if (out_pos)
                    *out_pos = sl.pos - 1u;
                *out_found = 1;
                return LIN_OK;
            }
        }
        idx = (idx + 1u) & mask;
    }
    lin_part_rc_done(&prc);
    if (out_slot)
        *out_slot = tomb;
    return LIN_OK;
}

static int mds_ix_map_set_pos(lin_store_t* st, uint32_t id, uint32_t new_pos)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    const uint32_t* mpids = mds_ix_mpids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t mepp = sm->hash_epp;
    uint64_t minv = sm->hash_inv;
    uint32_t enc_pos = new_pos + 1u;

    uint32_t idx = mds_ix_hash_u32(id) & mask;
    uint32_t tomb = LIN_INVALID_ID;
    uint32_t cur_pid = LIN_INVALID_ID;
    void* cur_base = NULL;
    for (uint32_t step = 0u; step < sm->hash_cap; step++) {
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u32(idx, mepp, minv, &loc);
        if (__builtin_expect(pi >= sm->hash_parts, 0)) {
            if (cur_pid != LIN_INVALID_ID)
                lin_part_release_rw(st, cur_pid, 0);
            return LIN_ERR_CORRUPT;
        }
        uint32_t pid = mpids[pi];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != LIN_INVALID_ID)
                lin_part_release_rw(st, cur_pid, 0);
            int rc = lin_part_acquire_rw(st, pid, &cur_base);
            if (rc != LIN_OK)
                return rc;
            cur_pid = pid;
        }
        mds_ixh_hslot_t sl = mds_ix_mslot_ro(cur_base, loc);
        if (sl.pos == MDS_IXH_EMPTY) {
            uint32_t dst = (tomb != LIN_INVALID_ID) ? tomb : idx;
            uint32_t dloc = 0u;
            uint32_t dpi = mds_lin_div_u32(dst, mepp, minv, &dloc);
            uint32_t dpid = mpids[dpi];
            if (dpid != cur_pid) {
                lin_part_release_rw(st, cur_pid, 0);
                int rc = lin_part_acquire_rw(st, dpid, &cur_base);
                if (rc != LIN_OK)
                    return rc;
                cur_pid = dpid;
            }
            mds_ixh_hslot_t* dsl = &mds_ix_marr_rw(cur_base)[dloc];
            mds_ixh_smeta_t* smw = mds_ix_sm(st);
            if (tomb != LIN_INVALID_ID && smw->hash_tombs > 0u)
                smw->hash_tombs--;
            smw->hash_used++;
            dsl->id = id;
            dsl->pos = enc_pos;
            mds_lin_bump_used(st, cur_pid, cur_base,
                MDS_LIN_DPART_HDR_OFF + (dloc + 1u) * (uint32_t)sizeof(mds_ixh_hslot_t));
            lin_part_release_rw(st, cur_pid, 1);
            return LIN_OK;
        }
        if (sl.pos == MDS_IXH_TOMB) {
            if (tomb == LIN_INVALID_ID)
                tomb = idx;
        } else if (sl.id == id) {
            mds_ix_marr_rw(cur_base)[loc].pos = enc_pos;
            lin_part_release_rw(st, cur_pid, 1);
            return LIN_OK;
        }
        idx = (idx + 1u) & mask;
    }
    if (cur_pid != LIN_INVALID_ID)
        lin_part_release_rw(st, cur_pid, 0);
    if (tomb != LIN_INVALID_ID) {
        uint32_t dloc = 0u;
        uint32_t dpi = mds_lin_div_u32(tomb, mepp, minv, &dloc);
        uint32_t dpid = mpids[dpi];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, dpid, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_ixh_hslot_t* dsl = &mds_ix_marr_rw(pbase)[dloc];
        mds_ixh_smeta_t* smw = mds_ix_sm(st);
        if (smw->hash_tombs > 0u)
            smw->hash_tombs--;
        smw->hash_used++;
        dsl->id = id;
        dsl->pos = enc_pos;
        mds_lin_bump_used(st, dpid, pbase, MDS_LIN_DPART_HDR_OFF + (dloc + 1u) * (uint32_t)sizeof(mds_ixh_hslot_t));
        lin_part_release_rw(st, dpid, 1);
        return LIN_OK;
    }
    return LIN_ERR_FULL;
}

typedef struct {
    uint32_t pi;
    uint32_t idx0;
    uint32_t id;
    uint32_t enc_pos;
} mds_ix_mv_t;

static int mds_ix_map_update_batch(lin_store_t* st, const mds_ixh_hslot_t* moves, uint32_t nm)
{
    if (nm == 0u)
        return LIN_OK;
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    const uint32_t* mpids = mds_ix_mpids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t mepp = sm->hash_epp;
    uint64_t minv = sm->hash_inv;

    if (__builtin_expect(sm->hash_parts == 1u && sm->hash_cap > 0u, 1)) {
        uint32_t pid0 = mpids[0];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_ixh_hslot_t* slots = mds_ix_marr_rw(pbase);
        uint32_t used_s = (((const lin_dpart_hdr_t*)pbase)->used_bytes - MDS_LIN_DPART_HDR_OFF) >> 3;
        for (uint32_t m = 0u; m < nm; m++) {
            uint32_t id = moves[m].id;
            uint32_t idx = mds_ix_hash_u32(id) & mask;
            for (uint32_t step = 0u; step < sm->hash_cap; step++) {
                if (idx >= used_s || slots[idx].pos == MDS_IXH_EMPTY)
                    break;
                if (slots[idx].pos != MDS_IXH_TOMB && slots[idx].id == id) {
                    slots[idx].pos = moves[m].pos + 1u;
                    break;
                }
                idx = (idx + 1u) & mask;
            }
        }
        lin_part_release_rw(st, pid0, 1);
        return LIN_OK;
    }

    // Sort <= 36 moves by home hash partition so moves on the same partition share 1 RW pin!
    mds_ix_mv_t mv[40];
    uint32_t cnt = nm < 40u ? nm : 40u;
    for (uint32_t m = 0u; m < cnt; m++) {
        uint32_t idx0 = mds_ix_hash_u32(moves[m].id) & mask;
        uint32_t rem = 0u;
        mv[m].pi = mds_lin_div_u32(idx0, mepp, minv, &rem);
        mv[m].idx0 = idx0;
        mv[m].id = moves[m].id;
        mv[m].enc_pos = moves[m].pos + 1u;
    }
    for (uint32_t i = 1u; i < cnt; i++) {
        mds_ix_mv_t key = mv[i];
        uint32_t j = i;
        while (j > 0u && mv[j - 1u].pi > key.pi) {
            mv[j] = mv[j - 1u];
            j--;
        }
        mv[j] = key;
    }

    uint32_t cur_pid = LIN_INVALID_ID;
    void* cur_base = NULL;
    int cur_mod = 0;
    for (uint32_t m = 0u; m < cnt; m++) {
        uint32_t idx = mv[m].idx0;
        uint32_t id = mv[m].id;
        for (uint32_t step = 0u; step < sm->hash_cap; step++) {
            uint32_t loc = 0u;
            uint32_t pi = mds_lin_div_u32(idx, mepp, minv, &loc);
            if (__builtin_expect(pi >= sm->hash_parts, 0)) {
                if (cur_pid != LIN_INVALID_ID)
                    lin_part_release_rw(st, cur_pid, cur_mod);
                return LIN_ERR_CORRUPT;
            }
            uint32_t pid = mpids[pi];
            if (pid != cur_pid || !cur_base) {
                if (cur_pid != LIN_INVALID_ID)
                    lin_part_release_rw(st, cur_pid, cur_mod);
                int rc = lin_part_acquire_rw(st, pid, &cur_base);
                if (rc != LIN_OK)
                    return rc;
                cur_pid = pid;
                cur_mod = 0;
            }
            mds_ixh_hslot_t sl = mds_ix_mslot_ro(cur_base, loc);
            if (sl.pos == MDS_IXH_EMPTY)
                break;
            if (sl.pos != MDS_IXH_TOMB && sl.id == id) {
                mds_ix_marr_rw(cur_base)[loc].pos = mv[m].enc_pos;
                cur_mod = 1;
                break;
            }
            idx = (idx + 1u) & mask;
        }
    }
    if (cur_pid != LIN_INVALID_ID)
        lin_part_release_rw(st, cur_pid, cur_mod);
    return LIN_OK;
}

static int mds_ix_map_del(lin_store_t* st, uint32_t id)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return LIN_OK;
    const uint32_t* mpids = mds_ix_mpids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t mepp = sm->hash_epp;
    uint64_t minv = sm->hash_inv;
    uint32_t idx = mds_ix_hash_u32(id) & mask;
    uint32_t cur_pid = LIN_INVALID_ID;
    void* cur_base = NULL;
    for (uint32_t step = 0u; step < sm->hash_cap; step++) {
        uint32_t loc = 0u;
        uint32_t pi = mds_lin_div_u32(idx, mepp, minv, &loc);
        if (__builtin_expect(pi >= sm->hash_parts, 0)) {
            if (cur_pid != LIN_INVALID_ID)
                lin_part_release_rw(st, cur_pid, 0);
            return LIN_ERR_CORRUPT;
        }
        uint32_t pid = mpids[pi];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != LIN_INVALID_ID)
                lin_part_release_rw(st, cur_pid, 0);
            int rc = lin_part_acquire_rw(st, pid, &cur_base);
            if (rc != LIN_OK)
                return rc;
            cur_pid = pid;
        }
        mds_ixh_hslot_t sl = mds_ix_mslot_ro(cur_base, loc);
        if (sl.pos == MDS_IXH_EMPTY) {
            lin_part_release_rw(st, cur_pid, 0);
            return LIN_OK;
        }
        if (sl.pos != MDS_IXH_TOMB && sl.id == id) {
            mds_ix_marr_rw(cur_base)[loc].pos = MDS_IXH_TOMB;
            lin_part_release_rw(st, cur_pid, 1);
            mds_ixh_smeta_t* m = mds_ix_sm(st);
            if (m->hash_used > 0u)
                m->hash_used--;
            m->hash_tombs++;
            return LIN_OK;
        }
        idx = (idx + 1u) & mask;
    }
    if (cur_pid != LIN_INVALID_ID)
        lin_part_release_rw(st, cur_pid, 0);
    return LIN_OK;
}

static int mds_ix_rehash(lin_store_t* st, uint32_t new_cap)
{
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    uint32_t hp = sm->heap_parts;
    uint32_t old_mp = sm->hash_parts;
    uint32_t mepp = sm->hash_epp;
    uint64_t minv = sm->hash_inv;
    uint32_t new_mp = (new_cap + mepp - 1u) / mepp;

    uint32_t* hpids = (uint32_t*)calloc((size_t)(hp ? hp : 1u), sizeof(uint32_t));
    uint32_t* old_mpids = (uint32_t*)calloc((size_t)(old_mp ? old_mp : 1u), sizeof(uint32_t));
    uint32_t* new_mpids = (uint32_t*)calloc((size_t)(new_mp ? new_mp : 1u), sizeof(uint32_t));
    if (!hpids || !old_mpids || !new_mpids) {
        free(hpids);
        free(old_mpids);
        free(new_mpids);
        return LIN_ERR_OOM;
    }
    if (hp > 0u)
        memcpy(hpids, mds_ix_hpids(st), (size_t)hp * sizeof(uint32_t));
    if (old_mp > 0u)
        memcpy(old_mpids, mds_ix_mpids(st, sm), (size_t)old_mp * sizeof(uint32_t));

    // Zero-is-empty: 0 page faults on 64 MiB hash partitions!
    int rc = LIN_OK;
    uint32_t alloc_mp = 0u;
    for (uint32_t i = 0u; i < new_mp; i++) {
        uint32_t pid = LIN_INVALID_ID;
        rc = mds_lin_alloc_dpart(st, LIN_KIND_INDEXEDHEAP, &pid);
        if (rc != LIN_OK)
            break;
        new_mpids[alloc_mp++] = pid;
    }

    if (rc == LIN_OK) {
        uint32_t mask = new_cap - 1u;
        uint32_t sz = sm->size;
        uint32_t hepp = sm->heap_epp;
        uint64_t hinv = sm->heap_inv;
        lin_part_rc_t hrc;
        lin_part_rc_init(&hrc, st);
        uint32_t cur_mpid = LIN_INVALID_ID;
        void* cur_mbase = NULL;
        for (uint32_t pos = 0u; pos < sz && rc == LIN_OK; pos++) {
            uint32_t hloc = 0u;
            uint32_t hpi = mds_lin_div_u32(pos, hepp, hinv, &hloc);
            rc = lin_part_rc_pin(&hrc, hpids[hpi]);
            if (rc != LIN_OK)
                break;
            mds_ixh_entry_t e = mds_ix_harr_ro(hrc.base)[hloc];
            uint32_t idx = mds_ix_hash_u32(e.id) & mask;
            for (;;) {
                uint32_t mloc = 0u;
                uint32_t mpi = mds_lin_div_u32(idx, mepp, minv, &mloc);
                uint32_t pid = new_mpids[mpi];
                if (pid != cur_mpid || !cur_mbase) {
                    if (cur_mpid != LIN_INVALID_ID)
                        lin_part_release_rw(st, cur_mpid, 1);
                    rc = lin_part_acquire_rw(st, pid, &cur_mbase);
                    if (rc != LIN_OK) {
                        cur_mpid = LIN_INVALID_ID;
                        cur_mbase = NULL;
                        break;
                    }
                    cur_mpid = pid;
                }
                mds_ixh_hslot_t* sl = &mds_ix_marr_rw(cur_mbase)[mloc];
                if (sl->pos == MDS_IXH_EMPTY) {
                    sl->id = e.id;
                    sl->pos = pos + 1u;
                    mds_lin_bump_used(st, cur_mpid, cur_mbase,
                        MDS_LIN_DPART_HDR_OFF + (mloc + 1u) * (uint32_t)sizeof(mds_ixh_hslot_t));
                    break;
                }
                idx = (idx + 1u) & mask;
            }
        }
        if (cur_mpid != LIN_INVALID_ID)
            lin_part_release_rw(st, cur_mpid, 1);
        lin_part_rc_done(&hrc);
    }

    if (rc == LIN_OK) {
        rc = lin_store_routing_resize(st, (size_t)(hp + new_mp) * sizeof(uint32_t));
        if (rc == LIN_OK) {
            uint32_t* rt = (uint32_t*)lin_store_routing_ptr(st, NULL);
            if (hp > 0u)
                memcpy(rt, hpids, (size_t)hp * sizeof(uint32_t));
            memcpy(rt + hp, new_mpids, (size_t)new_mp * sizeof(uint32_t));
            lin_store_mark_routing_dirty(st, 0u, (size_t)(hp + new_mp) * sizeof(uint32_t));
            sm = mds_ix_sm(st);
            sm->hash_cap = new_cap;
            sm->hash_parts = new_mp;
            sm->hash_used = sm->size;
            sm->hash_tombs = 0u;
            lin_store_mark_meta_dirty(st);
            for (uint32_t i = 0u; i < old_mp; i++)
                (void)lin_part_free(st, old_mpids[i]);
        }
    }
    if (rc != LIN_OK) {
        for (uint32_t i = 0u; i < alloc_mp; i++)
            (void)lin_part_free(st, new_mpids[i]);
    }
    free(hpids);
    free(old_mpids);
    free(new_mpids);
    return rc;
}

static int mds_ix_ensure_heap(lin_store_t* st, uint32_t need)
{
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if (need <= sm->heap_cap)
        return LIN_OK;
    uint32_t hepp = sm->heap_epp;
    uint32_t want_hp = (need + hepp - 1u) / hepp;
    uint32_t old_hp = sm->heap_parts;
    uint32_t mp = sm->hash_parts;
    uint32_t add_hp = want_hp - old_hp;
    uint32_t* mpids = (uint32_t*)calloc((size_t)(mp ? mp : 1u), sizeof(uint32_t));
    uint32_t* new_hpids = (uint32_t*)calloc((size_t)(add_hp ? add_hp : 1u), sizeof(uint32_t));
    if (!mpids || !new_hpids) {
        free(mpids);
        free(new_hpids);
        return LIN_ERR_OOM;
    }
    if (mp > 0u)
        memcpy(mpids, mds_ix_mpids(st, sm), (size_t)mp * sizeof(uint32_t));

    uint32_t alloc_n = 0u;
    int rc = LIN_OK;
    for (uint32_t i = 0u; i < add_hp; i++) {
        uint32_t pid = LIN_INVALID_ID;
        rc = mds_lin_alloc_dpart(st, LIN_KIND_INDEXEDHEAP, &pid);
        if (rc != LIN_OK)
            break;
        new_hpids[alloc_n++] = pid;
    }
    if (rc == LIN_OK)
        rc = lin_store_routing_resize(st, (size_t)(want_hp + mp) * sizeof(uint32_t));
    if (rc != LIN_OK) {
        for (uint32_t i = 0u; i < alloc_n; i++)
            (void)lin_part_free(st, new_hpids[i]);
        free(mpids);
        free(new_hpids);
        return rc;
    }
    uint32_t* rt = (uint32_t*)lin_store_routing_ptr(st, NULL);
    if (add_hp > 0u)
        memcpy(rt + old_hp, new_hpids, (size_t)add_hp * sizeof(uint32_t));
    if (mp > 0u)
        memcpy(rt + want_hp, mpids, (size_t)mp * sizeof(uint32_t));
    lin_store_mark_routing_dirty(st, 0u, (size_t)(want_hp + mp) * sizeof(uint32_t));
    free(mpids);
    free(new_hpids);
    sm = mds_ix_sm(st);
    sm->heap_parts = want_hp;
    sm->heap_cap = want_hp * hepp;
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

static int mds_ix_sift_up_pos(lin_store_t* st, uint32_t pos, int include_self, uint32_t* out_pos)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    int is_max = (int)sm->is_max;
    const uint32_t* hpids = mds_ix_hpids(st);
    uint32_t hepp = sm->heap_epp;
    mds_ixh_hslot_t moves[36];
    uint32_t nm = 0u;

    if (__builtin_expect(pos < hepp && sm->heap_parts > 0u, 1)) {
        uint32_t pid0 = hpids[0];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_ixh_entry_t* arr = mds_ix_harr_rw(pbase);
        mds_ixh_entry_t e = arr[pos];
        while (pos > 0u) {
            uint32_t par = (pos - 1u) >> 1;
            mds_ixh_entry_t pe = arr[par];
            if (!mds_ix_better(is_max, &e, &pe))
                break;
            arr[pos] = pe;
            moves[nm++] = (mds_ixh_hslot_t) { pe.id, pos };
            pos = par;
        }
        if (nm > 0u)
            arr[pos] = e;
        lin_part_release_rw(st, pid0, nm > 0u);
        if (out_pos)
            *out_pos = pos;
        if (nm > 0u && include_self)
            moves[nm++] = (mds_ixh_hslot_t) { e.id, pos };
        return mds_ix_map_update_batch(st, moves, nm);
    }

    mds_ixh_entry_t e;
    int rc = mds_ix_hget(st, pos, &e);
    if (rc != LIN_OK)
        return rc;
    while (pos >= hepp) {
        uint32_t par = (pos - 1u) >> 1;
        mds_ixh_entry_t pe;
        rc = mds_ix_hget(st, par, &pe);
        if (rc != LIN_OK)
            return rc;
        if (!mds_ix_better(is_max, &e, &pe))
            goto done_up;
        rc = mds_ix_hset(st, pos, &pe);
        if (rc != LIN_OK)
            return rc;
        moves[nm++] = (mds_ixh_hslot_t) { pe.id, pos };
        pos = par;
    }
    if (pos < hepp && sm->heap_parts > 0u) {
        uint32_t pid0 = hpids[0];
        void* pbase = NULL;
        rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_ixh_entry_t* arr = mds_ix_harr_rw(pbase);
        while (pos > 0u) {
            uint32_t par = (pos - 1u) >> 1;
            mds_ixh_entry_t pe = arr[par];
            if (!mds_ix_better(is_max, &e, &pe))
                break;
            arr[pos] = pe;
            moves[nm++] = (mds_ixh_hslot_t) { pe.id, pos };
            pos = par;
        }
        if (nm > 0u)
            arr[pos] = e;
        lin_part_release_rw(st, pid0, nm > 0u);
        if (out_pos)
            *out_pos = pos;
        if (nm > 0u && include_self)
            moves[nm++] = (mds_ixh_hslot_t) { e.id, pos };
        return mds_ix_map_update_batch(st, moves, nm);
    }
done_up:
    if (out_pos)
        *out_pos = pos;
    if (nm > 0u) {
        rc = mds_ix_hset(st, pos, &e);
        if (rc != LIN_OK)
            return rc;
        if (include_self)
            moves[nm++] = (mds_ixh_hslot_t) { e.id, pos };
        return mds_ix_map_update_batch(st, moves, nm);
    }
    return LIN_OK;
}

static int mds_ix_sift_up(lin_store_t* st, uint32_t pos)
{
    return mds_ix_sift_up_pos(st, pos, 1, NULL);
}

static int mds_ix_sift_down_entry(lin_store_t* st, uint32_t pos, uint32_t sz, int has_e, mds_ixh_entry_t e_in)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    int is_max = (int)sm->is_max;
    const uint32_t* hpids = mds_ix_hpids(st);
    uint32_t hepp = sm->heap_epp;
    uint64_t hinv = sm->heap_inv;
    mds_ixh_hslot_t moves[36];
    uint32_t nm = 0u;
    mds_ixh_entry_t e = e_in;

    if (__builtin_expect(pos < hepp && sm->heap_parts > 0u, 1)) {
        uint32_t pid0 = hpids[0];
        void* pbase = NULL;
        int rc = lin_part_acquire_rw(st, pid0, &pbase);
        if (rc != LIN_OK)
            return rc;
        mds_ixh_entry_t* arr = mds_ix_harr_rw(pbase);
        if (!has_e)
            e = arr[pos];
        int stopped_in_p0 = 0;
        for (;;) {
            uint32_t l = (pos << 1) + 1u;
            if (l >= sz) {
                stopped_in_p0 = 1;
                break;
            }
            uint32_t r = l + 1u;
            if (r >= hepp && (r < sz || l >= hepp))
                break;
            mds_ixh_entry_t best_e = arr[l];
            uint32_t best = l;
            if (r < sz) {
                mds_ixh_entry_t re = arr[r];
                if (mds_ix_better(is_max, &re, &best_e)) {
                    best = r;
                    best_e = re;
                }
            }
            if (!mds_ix_better(is_max, &best_e, &e)) {
                stopped_in_p0 = 1;
                break;
            }
            arr[pos] = best_e;
            moves[nm++] = (mds_ixh_hslot_t) { best_e.id, pos };
            pos = best;
        }
        if (stopped_in_p0) {
            if (nm > 0u || has_e) {
                arr[pos] = e;
                moves[nm++] = (mds_ixh_hslot_t) { e.id, pos };
            }
            lin_part_release_rw(st, pid0, (nm > 0u || has_e) ? 1 : 0);
            return mds_ix_map_update_batch(st, moves, nm);
        }
        lin_part_release_rw(st, pid0, nm > 0u ? 1 : 0);
        has_e = 1;
    }

    if (!has_e) {
        int rc = mds_ix_hget(st, pos, &e);
        if (rc != LIN_OK)
            return rc;
    }
    lin_part_rc_t rrc;
    lin_part_rc_init(&rrc, st);
    int rc = LIN_OK;
    for (;;) {
        uint32_t l = (pos << 1) + 1u;
        if (l >= sz)
            break;
        uint32_t r = l + 1u;
        uint32_t lloc = 0u;
        uint32_t lpi = mds_lin_div_u32(l, hepp, hinv, &lloc);
        rc = lin_part_rc_pin(&rrc, hpids[lpi]);
        if (rc != LIN_OK) {
            lin_part_rc_done(&rrc);
            return rc;
        }
        mds_ixh_entry_t best_e = mds_ix_harr_ro(rrc.base)[lloc];
        uint32_t best = l;
        if (r < sz) {
            uint32_t rloc = 0u;
            uint32_t rpi = mds_lin_div_u32(r, hepp, hinv, &rloc);
            rc = lin_part_rc_pin(&rrc, hpids[rpi]);
            if (rc != LIN_OK) {
                lin_part_rc_done(&rrc);
                return rc;
            }
            mds_ixh_entry_t re = mds_ix_harr_ro(rrc.base)[rloc];
            if (mds_ix_better(is_max, &re, &best_e)) {
                best = r;
                best_e = re;
            }
        }
        if (!mds_ix_better(is_max, &best_e, &e))
            break;
        lin_part_rc_done(&rrc);
        rc = mds_ix_hset(st, pos, &best_e);
        if (rc != LIN_OK)
            return rc;
        moves[nm++] = (mds_ixh_hslot_t) { best_e.id, pos };
        pos = best;
    }
    lin_part_rc_done(&rrc);
    if (nm > 0u || has_e) {
        rc = mds_ix_hset(st, pos, &e);
        if (rc != LIN_OK)
            return rc;
        moves[nm++] = (mds_ixh_hslot_t) { e.id, pos };
        return mds_ix_map_update_batch(st, moves, nm);
    }
    return LIN_OK;
}

static int mds_ix_sift_down(lin_store_t* st, uint32_t pos, uint32_t sz)
{
    mds_ixh_entry_t z = { 0u, 0u, 0.0 };
    return mds_ix_sift_down_entry(st, pos, sz, 0, z);
}

int mds_ixh_init(lin_store_t* st, int is_max, uint32_t init_cap)
{
    if (!st || init_cap > (1u << 28))
        return LIN_ERR_INVALID;
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if (sm->magic == MDS_IXH_MAGIC)
        return LIN_OK;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    uint32_t psize = lin_store_part_size(st);
    uint32_t hepp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 4) : 0u;
    uint32_t mepp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 3) : 0u;
    if (hepp < 2u || mepp < 2u)
        return LIN_ERR_INVALID;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_IXH_MAGIC;
    sm->is_max = is_max ? 1u : 0u;
    sm->heap_epp = hepp;
    sm->hash_epp = mepp;
    sm->heap_inv = mds_lin_fastdiv_inv(hepp);
    sm->hash_inv = mds_lin_fastdiv_inv(mepp);
    uint32_t hcap = 16u;
    while (hcap < init_cap * 2u)
        hcap <<= 1;
    int rc = mds_ix_rehash(st, hcap);
    if (rc != LIN_OK)
        return rc;
    if (init_cap > 0u) {
        rc = mds_ix_ensure_heap(st, init_cap);
        if (rc != LIN_OK)
            return rc;
    }
    lin_store_mark_meta_dirty(st);
    return LIN_OK;
}

int mds_ixh_validate_open(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_CORRUPT;
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    uint32_t psize = lin_store_part_size(st);
    uint32_t exp_hepp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 4) : 0u;
    uint32_t exp_mepp = (psize > MDS_LIN_DPART_HDR_OFF) ? ((psize - MDS_LIN_DPART_HDR_OFF) >> 3) : 0u;
    if (sm->magic != MDS_IXH_MAGIC || sm->is_max > 1u || exp_hepp < 2u || exp_mepp < 2u
        || sm->heap_epp != exp_hepp || sm->hash_epp != exp_mepp
        || sm->heap_inv != mds_lin_fastdiv_inv(exp_hepp)
        || sm->hash_inv != mds_lin_fastdiv_inv(exp_mepp)
        || sm->size > sm->heap_cap
        || (uint64_t)sm->heap_parts * (uint64_t)exp_hepp != (uint64_t)sm->heap_cap
        || sm->hash_cap == 0u || !lin_is_pow2_u32(sm->hash_cap)
        || sm->hash_parts != (uint32_t)(((uint64_t)sm->hash_cap + exp_mepp - 1u) / exp_mepp)
        || sm->hash_used != sm->size
        || (uint64_t)sm->hash_used + (uint64_t)sm->hash_tombs > (uint64_t)sm->hash_cap)
        return LIN_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* rt = (const uint32_t*)lin_store_routing_ptr_const(st, &rb);
    uint64_t total_p = (uint64_t)sm->heap_parts + (uint64_t)sm->hash_parts;
    if (!rt || total_p > UINT32_MAX || rb < (size_t)total_p * sizeof(uint32_t))
        return LIN_ERR_CORRUPT;
    int rc = mds_lin_validate_parts(st, rt, (uint32_t)total_p, LIN_KIND_INDEXEDHEAP, LIN_INVALID_ID);
    if (rc != LIN_OK)
        return rc;

    // Verify heap entries (!isnan) and exact bijection between live hash slots and heap[0..size-1]
    uint32_t sz = sm->size;
    uint32_t* heap_ids = sz ? (uint32_t*)malloc((size_t)sz * sizeof(uint32_t)) : NULL;
    uint8_t* pos_seen = sz ? (uint8_t*)calloc((size_t)sz, 1u) : NULL;
    if (sz && (!heap_ids || !pos_seen)) {
        free(heap_ids);
        free(pos_seen);
        return LIN_ERR_OOM;
    }

    uint32_t copied = 0u;
    for (uint32_t p = 0u; p < sm->heap_parts && copied < sz && rc == LIN_OK; p++) {
        const void* pbase = NULL;
        rc = lin_part_acquire_ro(st, rt[p], &pbase);
        if (rc != LIN_OK)
            break;
        const lin_dpart_hdr_t* dh = (const lin_dpart_hdr_t*)pbase;
        uint32_t rem = sz - copied;
        uint32_t take = rem > exp_hepp ? exp_hepp : rem;
        uint32_t need_ub = MDS_LIN_DPART_HDR_OFF + take * (uint32_t)sizeof(mds_ixh_entry_t);
        if (dh->used_bytes < need_ub) {
            rc = LIN_ERR_CORRUPT;
        } else {
            const mds_ixh_entry_t* arr = mds_ix_harr_ro(pbase);
            for (uint32_t j = 0u; j < take; j++) {
                if (isnan(arr[j].prio)) {
                    rc = LIN_ERR_CORRUPT;
                    break;
                }
                heap_ids[copied + j] = arr[j].id;
            }
        }
        lin_part_release_ro(st, rt[p]);
        copied += take;
    }
    if (rc == LIN_OK && copied != sz)
        rc = LIN_ERR_CORRUPT;

    const uint32_t* mpids = rt + sm->heap_parts;
    uint32_t live_cnt = 0u, tomb_cnt = 0u;
    uint32_t m_idx = 0u;
    for (uint32_t p = 0u; p < sm->hash_parts && m_idx < sm->hash_cap && rc == LIN_OK; p++) {
        const void* pbase = NULL;
        rc = lin_part_acquire_ro(st, mpids[p], &pbase);
        if (rc != LIN_OK)
            break;
        const lin_dpart_hdr_t* dh = (const lin_dpart_hdr_t*)pbase;
        uint32_t rem = sm->hash_cap - m_idx;
        uint32_t take = rem > exp_mepp ? exp_mepp : rem;
        uint32_t used_s = (dh->used_bytes > MDS_LIN_DPART_HDR_OFF)
            ? ((dh->used_bytes - MDS_LIN_DPART_HDR_OFF) / (uint32_t)sizeof(mds_ixh_hslot_t)) : 0u;
        if (used_s > take)
            used_s = take;
        const mds_ixh_hslot_t* marr = (const mds_ixh_hslot_t*)(const void*)((const uint8_t*)pbase
            + MDS_LIN_DPART_HDR_OFF);
        for (uint32_t j = 0u; j < used_s; j++) {
            uint32_t enc = marr[j].pos;
            if (enc == MDS_IXH_EMPTY)
                continue;
            if (enc == MDS_IXH_TOMB) {
                tomb_cnt++;
                continue;
            }
            uint32_t hpos = enc - 1u;
            if (hpos >= sz || pos_seen[hpos] || heap_ids[hpos] != marr[j].id) {
                rc = LIN_ERR_CORRUPT;
                break;
            }
            pos_seen[hpos] = 1u;
            live_cnt++;
        }
        lin_part_release_ro(st, mpids[p]);
        m_idx += take;
    }
    free(heap_ids);
    free(pos_seen);
    if (rc != LIN_OK)
        return rc;
    return (live_cnt == sm->hash_used && tomb_cnt == sm->hash_tombs) ? LIN_OK : LIN_ERR_CORRUPT;
}

int mds_ixh_compact(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    uint32_t sz = sm->size;
    if (sz == 0u)
        return mds_ixh_clear(st);

    uint32_t old_hp = sm->heap_parts;
    uint32_t hepp = sm->heap_epp;
    uint32_t new_hp = (sz + hepp - 1u) / hepp;

    if (new_hp < old_hp) {
        uint32_t mp = sm->hash_parts;
        uint32_t* dead_hp = (uint32_t*)malloc((size_t)(old_hp - new_hp) * sizeof(uint32_t));
        uint32_t* mpids = mp ? (uint32_t*)malloc((size_t)mp * sizeof(uint32_t)) : NULL;
        if (!dead_hp || (mp && !mpids)) {
            free(dead_hp);
            free(mpids);
            return LIN_ERR_OOM;
        }
        const uint32_t* cur_rt = mds_ix_hpids(st);
        memcpy(dead_hp, cur_rt + new_hp, (size_t)(old_hp - new_hp) * sizeof(uint32_t));
        if (mp > 0u)
            memcpy(mpids, cur_rt + old_hp, (size_t)mp * sizeof(uint32_t));
        int rc = lin_store_routing_resize(st, (size_t)(new_hp + mp) * sizeof(uint32_t));
        if (rc != LIN_OK) {
            free(dead_hp);
            free(mpids);
            return rc;
        }
        uint32_t* nrt = (uint32_t*)lin_store_routing_ptr(st, NULL);
        if (mp > 0u)
            memcpy(nrt + new_hp, mpids, (size_t)mp * sizeof(uint32_t));
        lin_store_mark_routing_dirty(st, 0u, (size_t)(new_hp + mp) * sizeof(uint32_t));
        sm = mds_ix_sm(st);
        sm->heap_parts = new_hp;
        sm->heap_cap = new_hp * hepp;
        lin_store_mark_meta_dirty(st);
        for (uint32_t i = 0u; i < old_hp - new_hp; i++)
            (void)lin_part_free(st, dead_hp[i]);
        free(dead_hp);
        free(mpids);
    }

    uint32_t want_hcap = 16u;
    while ((uint64_t)want_hcap < (uint64_t)sz * 2u && want_hcap < (1u << 30))
        want_hcap <<= 1;
    return mds_ix_rehash(st, want_hcap);
}

int mds_ixh_push(lin_store_t* st, uint32_t id, double prio)
{
    if (!st || isnan(prio))
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;

    uint32_t pos = 0u;
    int found = 0;
    int rc = mds_ix_map_find(st, id, NULL, &pos, &found);
    if (rc != LIN_OK)
        return rc;
    if (found) {
        mds_ixh_entry_t old_e;
        rc = mds_ix_hget(st, pos, &old_e);
        if (rc != LIN_OK)
            return rc;
        if (old_e.prio == prio)
            return LIN_OK;
        mds_ixh_entry_t ne = { id, 0u, prio };
        rc = mds_ix_hset(st, pos, &ne);
        if (rc != LIN_OK)
            return rc;
        int is_max = (int)mds_ix_sm_const(st)->is_max;
        if (mds_ix_better(is_max, &ne, &old_e))
            rc = mds_ix_sift_up(st, pos);
        else
            rc = mds_ix_sift_down(st, pos, mds_ix_sm_const(st)->size);
        lin_store_mark_meta_dirty(st);
        return rc;
    }

    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if ((uint64_t)(sm->hash_used + sm->hash_tombs + 1u) * 10u >= (uint64_t)sm->hash_cap * 7u) {
        if (sm->hash_used * 2u >= sm->hash_cap && sm->hash_cap >= (1u << 30))
            return LIN_ERR_FULL;
        uint32_t nc = (sm->hash_used * 2u >= sm->hash_cap) ? (sm->hash_cap << 1) : sm->hash_cap;
        rc = mds_ix_rehash(st, nc);
        if (rc != LIN_OK)
            return rc;
        sm = mds_ix_sm(st);
    }
    uint32_t sz = sm->size;
    rc = mds_ix_ensure_heap(st, sz + 1u);
    if (rc != LIN_OK)
        return rc;
    mds_ixh_entry_t ne = { id, 0u, prio };
    rc = mds_ix_hset(st, sz, &ne);
    if (rc != LIN_OK)
        return rc;
    mds_ix_sm(st)->size = sz + 1u;
    uint32_t final_pos = sz;
    rc = mds_ix_sift_up_pos(st, sz, 0, &final_pos);
    if (rc == LIN_OK)
        rc = mds_ix_map_set_pos(st, id, final_pos);
    lin_store_mark_meta_dirty(st);
    return rc;
}

int mds_ixh_push_many(lin_store_t* st, const uint32_t* ids, const double* prios, size_t n)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    for (size_t i = 0u; i < n; i++) {
        if (isnan(prios[i]))
            return LIN_ERR_INVALID;
    }
    for (size_t i = 0u; i < n; i++) {
        int rc = mds_ixh_push(st, ids[i], prios[i]);
        if (rc != LIN_OK)
            return rc;
    }
    return LIN_OK;
}

int mds_ixh_update_many(lin_store_t* st, const uint32_t* ids, const double* prios, size_t n, uint32_t* out_changed)
{
    if (!st || !out_changed)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_changed = 0u;
    for (size_t i = 0u; i < n; i++) {
        if (isnan(prios[i]))
            return LIN_ERR_TYPE;
    }
    uint32_t ch = 0u;
    for (size_t i = 0u; i < n; i++) {
        uint32_t pos = 0u;
        int found = 0;
        int rc = mds_ix_map_find(st, ids[i], NULL, &pos, &found);
        if (rc != LIN_OK)
            return rc;
        if (!found)
            continue;
        mds_ixh_entry_t old_e;
        rc = mds_ix_hget(st, pos, &old_e);
        if (rc != LIN_OK)
            return rc;
        if (old_e.prio == prios[i])
            continue;
        rc = mds_ixh_push(st, ids[i], prios[i]);
        if (rc != LIN_OK)
            return rc;
        ch++;
    }
    *out_changed = ch;
    return LIN_OK;
}

int mds_ixh_decrease_many(lin_store_t* st, const uint32_t* ids, const double* prios, size_t n, uint32_t* out_changed)
{
    if (!st || !out_changed)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_changed = 0u;
    for (size_t i = 0u; i < n; i++) {
        if (isnan(prios[i]))
            return LIN_ERR_TYPE;
    }
    int is_max = (int)mds_ix_sm_const(st)->is_max;
    uint32_t ch = 0u;
    for (size_t i = 0u; i < n; i++) {
        uint32_t pos = 0u;
        int found = 0;
        int rc = mds_ix_map_find(st, ids[i], NULL, &pos, &found);
        if (rc != LIN_OK)
            return rc;
        if (found) {
            mds_ixh_entry_t old_e;
            rc = mds_ix_hget(st, pos, &old_e);
            if (rc != LIN_OK)
                return rc;
            int improves = is_max ? (prios[i] > old_e.prio) : (prios[i] < old_e.prio);
            if (!improves)
                continue;
        }
        rc = mds_ixh_push(st, ids[i], prios[i]);
        if (rc != LIN_OK)
            return rc;
        ch++;
    }
    *out_changed = ch;
    return LIN_OK;
}

int mds_ixh_priority(lin_store_t* st, uint32_t id, double* out_prio, int* out_found)
{
    *out_found = 0;
    uint32_t pos = 0u;
    int found = 0;
    int rc = mds_ix_map_find(st, id, NULL, &pos, &found);
    if (rc != LIN_OK || !found)
        return rc;
    mds_ixh_entry_t e;
    rc = mds_ix_hget(st, pos, &e);
    if (rc != LIN_OK)
        return rc;
    *out_prio = e.prio;
    *out_found = 1;
    return LIN_OK;
}

int mds_ixh_priority_many(lin_store_t* st, const uint32_t* ids, size_t n, double* out_prios)
{
    for (size_t i = 0u; i < n; i++) {
        double p = 0.0;
        int found = 0;
        int rc = mds_ixh_priority(st, ids[i], &p, &found);
        if (rc != LIN_OK)
            return rc;
        out_prios[i] = found ? p : (double)NAN;
    }
    return LIN_OK;
}

int mds_ixh_has_many(lin_store_t* st, const uint32_t* ids, size_t n, uint8_t* out_has)
{
    for (size_t i = 0u; i < n; i++) {
        int found = 0;
        int rc = mds_ix_map_find(st, ids[i], NULL, NULL, &found);
        if (rc != LIN_OK)
            return rc;
        out_has[i] = (uint8_t)found;
    }
    return LIN_OK;
}

int mds_ixh_del(lin_store_t* st, uint32_t id, int* out_existed)
{
    if (!st || !out_existed)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_existed = 0;
    uint32_t pos = 0u;
    int found = 0;
    int rc = mds_ix_map_find(st, id, NULL, &pos, &found);
    if (rc != LIN_OK || !found)
        return rc;

    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if (sm->size == 0u || pos >= sm->size)
        return LIN_ERR_CORRUPT;
    uint32_t nsz = sm->size - 1u;
    rc = mds_ix_map_del(st, id);
    if (rc != LIN_OK)
        return rc;
    sm = mds_ix_sm(st);
    sm->size = nsz;
    if (pos < nsz) {
        mds_ixh_entry_t last;
        rc = mds_ix_hget(st, nsz, &last);
        if (rc != LIN_OK)
            return rc;
        if (pos == 0u) {
            rc = mds_ix_sift_down_entry(st, 0u, nsz, 1, last);
            if (rc != LIN_OK)
                return rc;
        } else {
            rc = mds_ix_hset(st, pos, &last);
            if (rc != LIN_OK)
                return rc;
            uint32_t npos = pos;
            rc = mds_ix_sift_up_pos(st, pos, 1, &npos);
            if (rc != LIN_OK)
                return rc;
            if (npos == pos) {
                rc = mds_ix_sift_down_entry(st, pos, nsz, 1, last);
                if (rc != LIN_OK)
                    return rc;
            }
        }
    }
    lin_store_mark_meta_dirty(st);
    *out_existed = 1;
    return LIN_OK;
}

int mds_ixh_del_many(lin_store_t* st, const uint32_t* ids, size_t n, uint32_t* out_removed)
{
    if (!st || !out_removed)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    uint32_t rem = 0u;
    for (size_t i = 0u; i < n; i++) {
        int ex = 0;
        int rc = mds_ixh_del(st, ids[i], &ex);
        if (rc != LIN_OK)
            return rc;
        if (ex)
            rem++;
    }
    *out_removed = rem;
    return LIN_OK;
}

int mds_ixh_peek(lin_store_t* st, uint32_t* out_id, double* out_prio, int* out_ok)
{
    *out_ok = 0;
    if (mds_ix_sm_const(st)->size == 0u)
        return LIN_OK;
    mds_ixh_entry_t e;
    int rc = mds_ix_hget(st, 0u, &e);
    if (rc != LIN_OK)
        return rc;
    if (out_id)
        *out_id = e.id;
    if (out_prio)
        *out_prio = e.prio;
    *out_ok = 1;
    return LIN_OK;
}

int mds_ixh_pop(lin_store_t* st, uint32_t* out_id, double* out_prio, int* out_ok)
{
    *out_ok = 0;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if (sm->size == 0u)
        return LIN_OK;
    mds_ixh_entry_t root;
    int rc = mds_ix_hget(st, 0u, &root);
    if (rc != LIN_OK)
        return rc;
    uint32_t nsz = sm->size - 1u;
    rc = mds_ix_map_del(st, root.id);
    if (rc != LIN_OK)
        return rc;
    mds_ix_sm(st)->size = nsz;
    if (nsz > 0u) {
        mds_ixh_entry_t last;
        rc = mds_ix_hget(st, nsz, &last);
        if (rc != LIN_OK)
            return rc;
        rc = mds_ix_sift_down_entry(st, 0u, nsz, 1, last);
        if (rc != LIN_OK)
            return rc;
    }
    lin_store_mark_meta_dirty(st);
    if (out_id)
        *out_id = root.id;
    if (out_prio)
        *out_prio = root.prio;
    *out_ok = 1;
    return LIN_OK;
}

int mds_ixh_pop_many(lin_store_t* st, size_t n, uint32_t** out_ids, double** out_prios, size_t* out_cnt)
{
    if (!st || !out_ids || !out_cnt)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ids = NULL;
    if (out_prios)
        *out_prios = NULL;
    *out_cnt = 0u;
    uint32_t sz = mds_ix_sm_const(st)->size;
    size_t take = n < sz ? n : sz;
    if (take == 0u)
        return LIN_OK;
    if (take > SIZE_MAX / sizeof(double))
        return LIN_ERR_OOM;
    uint32_t* ids = (uint32_t*)malloc(take * sizeof(uint32_t));
    double* prios = out_prios ? (double*)malloc(take * sizeof(double)) : NULL;
    if (!ids || (out_prios && !prios)) {
        free(ids);
        free(prios);
        return LIN_ERR_OOM;
    }
    size_t got = 0u;
    for (size_t i = 0u; i < take; i++) {
        uint32_t id = 0u;
        double pr = 0.0;
        int ok = 0;
        int rc = mds_ixh_pop(st, &id, &pr, &ok);
        if (rc != LIN_OK) {
            free(ids);
            free(prios);
            return rc;
        }
        if (!ok)
            break;
        ids[got] = id;
        if (prios)
            prios[got] = pr;
        got++;
    }
    *out_ids = ids;
    if (out_prios)
        *out_prios = prios;
    *out_cnt = got;
    return LIN_OK;
}

static int mds_ix_push_u32(uint32_t** arr, size_t* n, size_t* cap, uint32_t v)
{
    if (*n == *cap) {
        size_t nc = *cap ? (*cap << 1) : 32u;
        if (nc < *cap || nc > SIZE_MAX / sizeof(uint32_t))
            return LIN_ERR_OOM;
        uint32_t* ni = *arr ? (uint32_t*)realloc(*arr, nc * sizeof(uint32_t))
                            : (uint32_t*)malloc(nc * sizeof(uint32_t));
        if (!ni)
            return LIN_ERR_OOM;
        *arr = ni;
        *cap = nc;
    }
    (*arr)[(*n)++] = v;
    return LIN_OK;
}

int mds_ixh_pop_until(lin_store_t* st, double limit, size_t max_n, uint32_t** out_ids, size_t* out_cnt)
{
    if (!st || !out_ids || !out_cnt)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    *out_ids = NULL;
    *out_cnt = 0u;
    if (isnan(limit))
        return LIN_OK;
    int is_max = (int)mds_ix_sm_const(st)->is_max;
    uint32_t* ids = NULL;
    size_t n = 0u, cap = 0u;
    while (n < max_n) {
        uint32_t id = 0u;
        double pr = 0.0;
        int ok = 0;
        int rc = mds_ixh_peek(st, &id, &pr, &ok);
        if (rc != LIN_OK) {
            free(ids);
            return rc;
        }
        if (!ok || (is_max ? (pr < limit) : (pr > limit)))
            break;
        rc = mds_ixh_pop(st, &id, &pr, &ok);
        if (rc != LIN_OK) {
            free(ids);
            return rc;
        }
        rc = mds_ix_push_u32(&ids, &n, &cap, id);
        if (rc != LIN_OK) {
            free(ids);
            return rc;
        }
    }
    *out_ids = ids;
    *out_cnt = n;
    return LIN_OK;
}

int mds_ixh_entries(lin_store_t* st, mds_ixh_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    if (sm->size == 0u)
        return LIN_OK;
    mds_ixh_entry_t* arr = (mds_ixh_entry_t*)calloc((size_t)sm->size, sizeof(mds_ixh_entry_t));
    if (!arr)
        return LIN_ERR_OOM;
    const uint32_t* hpids = mds_ix_hpids(st);
    uint32_t hepp = sm->heap_epp;
    size_t copied = 0u;
    for (uint32_t p = 0u; p < sm->heap_parts && copied < sm->size; p++) {
        const void* pbase = NULL;
        int rc = lin_part_acquire_ro(st, hpids[p], &pbase);
        if (rc != LIN_OK) {
            free(arr);
            return rc;
        }
        size_t take = (size_t)sm->size - copied;
        if (take > hepp)
            take = hepp;
        memcpy(arr + copied, mds_ix_harr_ro(pbase), take * sizeof(mds_ixh_entry_t));
        lin_part_release_ro(st, hpids[p]);
        copied += take;
    }
    *out_items = arr;
    *out_n = (size_t)sm->size;
    return LIN_OK;
}

static int mds_ix_cmp_min(const void* a, const void* b)
{
    const mds_ixh_entry_t* x = (const mds_ixh_entry_t*)a;
    const mds_ixh_entry_t* y = (const mds_ixh_entry_t*)b;
    if (x->prio != y->prio)
        return x->prio < y->prio ? -1 : 1;
    return (x->id > y->id) - (x->id < y->id);
}

static int mds_ix_cmp_max(const void* a, const void* b)
{
    const mds_ixh_entry_t* x = (const mds_ixh_entry_t*)a;
    const mds_ixh_entry_t* y = (const mds_ixh_entry_t*)b;
    if (x->prio != y->prio)
        return x->prio > y->prio ? -1 : 1;
    return (x->id > y->id) - (x->id < y->id);
}

int mds_ixh_top_n(lin_store_t* st, size_t k, uint32_t** out_ids, size_t* out_cnt)
{
    *out_ids = NULL;
    *out_cnt = 0u;
    if (k == 0u)
        return LIN_OK;
    mds_ixh_entry_t* all = NULL;
    size_t n = 0u;
    int rc = mds_ixh_entries(st, &all, &n);
    if (rc != LIN_OK || n == 0u) {
        free(all);
        return rc;
    }
    int is_max = (int)mds_ix_sm_const(st)->is_max;
    qsort(all, n, sizeof(mds_ixh_entry_t), is_max ? mds_ix_cmp_max : mds_ix_cmp_min);
    size_t take = k < n ? k : n;
    uint32_t* ids = (uint32_t*)malloc(take * sizeof(uint32_t));
    if (!ids) {
        free(all);
        return LIN_ERR_OOM;
    }
    for (size_t i = 0u; i < take; i++)
        ids[i] = all[i].id;
    free(all);
    *out_ids = ids;
    *out_cnt = take;
    return LIN_OK;
}

int mds_ixh_clear(lin_store_t* st)
{
    if (!st)
        return LIN_ERR_INVALID;
    if (lin_store_is_readonly(st))
        return LIN_ERR_RDONLY;
    int is_max = (int)mds_ix_sm_const(st)->is_max;
    uint32_t pc = lin_store_part_count(st);
    for (uint32_t p = 0u; p < pc; p++)
        (void)lin_part_free(st, p);
    (void)lin_store_routing_resize(st, 0u);
    memset(mds_ix_sm(st), 0, sizeof(mds_ixh_smeta_t));
    return mds_ixh_init(st, is_max, 0u);
}
