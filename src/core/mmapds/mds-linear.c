#include "mds-linear.h"

#include <math.h>
#include <stdlib.h>

// =========================================================================
// Deque & RingBuffer (partitioned circular dval_t array)
// =========================================================================

static mds_circ_smeta_t* mds_circ_sm(mds_store_t* st)
{
    return (mds_circ_smeta_t*)mds_store_smeta(st);
}

static const mds_circ_smeta_t* mds_circ_sm_const(const mds_store_t* st)
{
    return (const mds_circ_smeta_t*)mds_store_smeta_const(st);
}

static const uint32_t* mds_circ_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static inline uint32_t mds_lin_sh(const mds_store_t* st, uint32_t elem_shift)
{
    return mds_store_part_shift(st) - elem_shift;
}

static int mds_circ_read(mds_store_t* st, uint64_t slot, dval_t* out)
{
    const mds_circ_smeta_t* sm = mds_circ_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint64_t pi = slot >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_circ_pids(st)[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const dval_t*)pbase)[slot & ((1ull << sh) - 1ull)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_circ_write(mds_store_t* st, uint64_t slot, dval_t val)
{
    const mds_circ_smeta_t* sm = mds_circ_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint64_t pi = slot >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_circ_pids(st)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((dval_t*)pbase)[slot & ((1ull << sh) - 1ull)] = val;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_circ_alloc_parts(mds_store_t* st, uint32_t num_parts, uint32_t** out_pids)
{
    uint32_t* pids = (uint32_t*)calloc((size_t)(num_parts ? num_parts : 1u), sizeof(uint32_t));
    if (!pids)
        return MDS_ERR_OOM;
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t i = 0; i < num_parts; i++) {
        uint32_t pid = MDS_INVALID_ID;
        int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK) {
            for (uint32_t j = 0; j < i; j++)
                (void)mds_part_free(st, pids[j]);
            free(pids);
            return rc;
        }
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            for (uint32_t j = 0; j <= i; j++)
                (void)mds_part_free(st, pids[j]);
            free(pids);
            return rc;
        }
        memset(pbase, 0, psize);
        mds_part_release_rw(st, pid, 1);
        pids[i] = pid;
    }
    *out_pids = pids;
    return MDS_OK;
}

static int mds_deq_grow(mds_store_t* st, uint64_t min_cap)
{
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    uint64_t new_cap = sm->cap ? sm->cap : 16u;
    while (new_cap < min_cap)
        new_cap <<= 1;
    uint32_t epp = sm->epp;
    uint32_t new_np = (uint32_t)((new_cap + epp - 1u) / epp);
    uint32_t old_np = sm->num_parts;
    uint32_t* old_pids = (uint32_t*)calloc((size_t)(old_np ? old_np : 1u), sizeof(uint32_t));
    if (!old_pids)
        return MDS_ERR_OOM;
    if (old_np > 0u)
        memcpy(old_pids, mds_circ_pids(st), (size_t)old_np * sizeof(uint32_t));

    uint32_t* new_pids = NULL;
    int rc = mds_circ_alloc_parts(st, new_np, &new_pids);
    if (rc != MDS_OK) {
        free(old_pids);
        return rc;
    }

    uint64_t len = sm->len;
    uint64_t head = sm->head;
    uint64_t old_cap = sm->cap;
    uint32_t sh = mds_lin_sh(st, 4u);
    uint64_t mask = (1ull << sh) - 1ull;
    uint64_t copied = 0u;
    while (copied < len && old_cap > 0u && rc == MDS_OK) {
        uint64_t s = (head + copied) % old_cap;
        uint64_t s_off = s & mask;
        uint64_t d_off = copied & mask;
        uint64_t chunk = len - copied;
        if (old_cap - s < chunk)
            chunk = old_cap - s;
        if ((1ull << sh) - s_off < chunk)
            chunk = (1ull << sh) - s_off;
        if ((1ull << sh) - d_off < chunk)
            chunk = (1ull << sh) - d_off;
        const void* obase = NULL;
        rc = mds_part_acquire_ro(st, old_pids[s >> sh], &obase);
        if (rc != MDS_OK)
            break;
        void* nbase = NULL;
        rc = mds_part_acquire_rw(st, new_pids[copied >> sh], &nbase);
        if (rc != MDS_OK) {
            mds_part_release_ro(st, old_pids[s >> sh]);
            break;
        }
        memcpy(((dval_t*)nbase) + d_off, ((const dval_t*)obase) + s_off, (size_t)chunk * sizeof(dval_t));
        mds_part_release_rw(st, new_pids[copied >> sh], 1);
        mds_part_release_ro(st, old_pids[s >> sh]);
        copied += chunk;
    }

    if (rc == MDS_OK) {
        rc = mds_store_routing_resize(st, (size_t)new_np * sizeof(uint32_t));
        if (rc == MDS_OK) {
            memcpy(mds_store_routing_ptr(st, NULL), new_pids, (size_t)new_np * sizeof(uint32_t));
            sm = mds_circ_sm(st);
            sm->cap = new_cap;
            sm->head = 0u;
            sm->num_parts = new_np;
            mds_store_mark_meta_dirty(st);
            for (uint32_t i = 0; i < old_np; i++)
                (void)mds_part_free(st, old_pids[i]);
        }
    }
    if (rc != MDS_OK) {
        for (uint32_t i = 0; i < new_np; i++)
            (void)mds_part_free(st, new_pids[i]);
    }
    free(new_pids);
    free(old_pids);
    return rc;
}

int mds_deq_init(mds_store_t* st, uint64_t init_cap, int fixed_ring)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    uint32_t want_magic = fixed_ring ? MDS_RING_MAGIC : MDS_DEQ_MAGIC;
    if (sm->magic == want_magic)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint64_t cap = init_cap;
    if (fixed_ring) {
        if (cap == 0u || cap > (1ull << 62))
            return MDS_ERR_INVALID;
    } else {
        if (cap > (1ull << 62))
            return MDS_ERR_INVALID;
        uint64_t p2 = 16u;
        while (p2 < cap)
            p2 <<= 1;
        cap = p2;
    }
    memset(sm, 0, sizeof(*sm));
    sm->magic = want_magic;
    sm->fixed_cap = fixed_ring ? 1u : 0u;
    sm->cap = cap;
    sm->epp = mds_store_part_size(st) / (uint32_t)sizeof(dval_t);
    sm->active_blob_part = MDS_INVALID_ID;
    uint32_t np = (uint32_t)((cap + sm->epp - 1u) / sm->epp);
    uint32_t* pids = NULL;
    int rc = mds_circ_alloc_parts(st, np, &pids);
    if (rc != MDS_OK)
        return rc;
    rc = mds_store_routing_resize(st, (size_t)np * sizeof(uint32_t));
    if (rc != MDS_OK) {
        for (uint32_t i = 0; i < np; i++)
            (void)mds_part_free(st, pids[i]);
        free(pids);
        return rc;
    }
    memcpy(mds_store_routing_ptr(st, NULL), pids, (size_t)np * sizeof(uint32_t));
    free(pids);
    mds_circ_sm(st)->num_parts = np;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint32_t* mds_circ_blob_part_ptr(mds_store_t* st)
{
    return &mds_circ_sm(st)->active_blob_part;
}

int mds_deq_push_back(mds_store_t* st, dval_t val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len >= sm->cap) {
        int rc = mds_deq_grow(st, sm->cap ? (sm->cap << 1) : 16u);
        if (rc != MDS_OK)
            return rc;
        sm = mds_circ_sm(st);
    }
    uint64_t slot = (sm->head + sm->len) & (sm->cap - 1u);
    int rc = mds_circ_write(st, slot, val);
    if (rc != MDS_OK)
        return rc;
    mds_circ_sm(st)->len++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_deq_push_front(mds_store_t* st, dval_t val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len >= sm->cap) {
        int rc = mds_deq_grow(st, sm->cap ? (sm->cap << 1) : 16u);
        if (rc != MDS_OK)
            return rc;
        sm = mds_circ_sm(st);
    }
    uint64_t nhead = (sm->head == 0u) ? (sm->cap - 1u) : (sm->head - 1u);
    int rc = mds_circ_write(st, nhead, val);
    if (rc != MDS_OK)
        return rc;
    sm = mds_circ_sm(st);
    sm->head = nhead;
    sm->len++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_ring_push(mds_store_t* st, dval_t val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len == sm->cap) {
        dval_t old_v = dval_undef();
        int rc = mds_circ_read(st, sm->head, &old_v);
        if (rc != MDS_OK)
            return rc;
        rc = mds_circ_write(st, sm->head, val);
        if (rc != MDS_OK)
            return rc;
        sm = mds_circ_sm(st);
        sm->head = (sm->head + 1u) % sm->cap;
        mds_store_mark_meta_dirty(st);
        if (dval_is_ref(old_v))
            dval_release(st, old_v);
        return MDS_OK;
    }
    uint64_t slot = (sm->head + sm->len) % sm->cap;
    int rc = mds_circ_write(st, slot, val);
    if (rc != MDS_OK)
        return rc;
    mds_circ_sm(st)->len++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_deq_pop_front(mds_store_t* st, dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ok = 0;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len == 0u)
        return MDS_OK;
    int rc = mds_circ_read(st, sm->head, out_val);
    if (rc != MDS_OK)
        return rc;
    sm->head = (sm->head + 1u) % sm->cap;
    sm->len--;
    mds_store_mark_meta_dirty(st);
    *out_ok = 1;
    return MDS_OK;
}

int mds_deq_pop_back(mds_store_t* st, dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ok = 0;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    if (sm->len == 0u)
        return MDS_OK;
    uint64_t slot = (sm->head + sm->len - 1u) % sm->cap;
    int rc = mds_circ_read(st, slot, out_val);
    if (rc != MDS_OK)
        return rc;
    sm->len--;
    mds_store_mark_meta_dirty(st);
    *out_ok = 1;
    return MDS_OK;
}

int mds_deq_get(mds_store_t* st, uint64_t idx, dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return MDS_ERR_INVALID;
    *out_ok = 0;
    const mds_circ_smeta_t* sm = mds_circ_sm_const(st);
    if (idx >= sm->len)
        return MDS_OK;
    int rc = mds_circ_read(st, (sm->head + idx) % sm->cap, out_val);
    if (rc != MDS_OK)
        return rc;
    *out_ok = 1;
    return MDS_OK;
}

int mds_deq_rotate(mds_store_t* st, int64_t k)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    uint64_t n = sm->len;
    if (n <= 1u)
        return MDS_OK;
    int64_t rem = k % (int64_t)n;
    if (rem < 0)
        rem += (int64_t)n;
    uint64_t shift = (uint64_t)rem;
    if (shift == 0u)
        return MDS_OK;
    // O(1) rotation when buffer is full!
    if (n == sm->cap) {
        sm->head = (sm->head + n - shift) % n;
        mds_store_mark_meta_dirty(st);
        return MDS_OK;
    }
    if (shift <= n - shift) {
        for (uint64_t i = 0; i < shift; i++) {
            dval_t v = dval_undef();
            int ok = 0;
            int rc = mds_deq_pop_back(st, &v, &ok);
            if (rc != MDS_OK)
                return rc;
            rc = mds_deq_push_front(st, v);
            if (rc != MDS_OK)
                return rc;
        }
    } else {
        uint64_t left = n - shift;
        for (uint64_t i = 0; i < left; i++) {
            dval_t v = dval_undef();
            int ok = 0;
            int rc = mds_deq_pop_front(st, &v, &ok);
            if (rc != MDS_OK)
                return rc;
            rc = mds_deq_push_back(st, v);
            if (rc != MDS_OK)
                return rc;
        }
    }
    return MDS_OK;
}

int mds_deq_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_circ_smeta_t saved = *mds_circ_sm(st);
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    mds_circ_smeta_t* sm = mds_circ_sm(st);
    memset(sm, 0, sizeof(*sm));
    return mds_deq_init(st, saved.fixed_cap ? saved.cap : 16u, (int)saved.fixed_cap);
}

// =========================================================================
// Doubly-Linked List
// =========================================================================

static mds_list_smeta_t* mds_ls_sm(mds_store_t* st)
{
    return (mds_list_smeta_t*)mds_store_smeta(st);
}

static const mds_list_smeta_t* mds_ls_sm_const(const mds_store_t* st)
{
    return (const mds_list_smeta_t*)mds_store_smeta_const(st);
}

static int mds_ls_read(mds_store_t* st, uint32_t id, mds_list_node_t* out)
{
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 5u);
    uint32_t pi = id >> sh;
    if (__builtin_expect(pi >= sm->node_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_list_node_t*)pbase)[id & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_ls_write(mds_store_t* st, uint32_t id, const mds_list_node_t* in)
{
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 5u);
    uint32_t pi = id >> sh;
    if (__builtin_expect(pi >= sm->node_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_list_node_t*)pbase)[id & ((1u << sh) - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_ls_alloc(mds_store_t* st, uint32_t* out_id)
{
    mds_list_smeta_t* sm = mds_ls_sm(st);
    if (sm->free_head != MDS_INVALID_ID) {
        uint32_t id = sm->free_head;
        mds_list_node_t nd;
        int rc = mds_ls_read(st, id, &nd);
        if (rc != MDS_OK)
            return rc;
        sm->free_head = nd.next;
        *out_id = id;
        return MDS_OK;
    }
    uint32_t id = sm->node_used;
    uint32_t pi = id >> mds_lin_sh(st, 5u);
    if (pi >= sm->node_parts) {
        uint32_t pid = MDS_INVALID_ID;
        int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK) {
            (void)mds_part_free(st, pid);
            return rc;
        }
        memset(pbase, 0, mds_store_part_size(st));
        mds_part_release_rw(st, pid, 1);
        uint32_t np = sm->node_parts;
        rc = mds_store_routing_resize(st, (size_t)(np + 1u) * sizeof(uint32_t));
        if (rc != MDS_OK) {
            (void)mds_part_free(st, pid);
            return rc;
        }
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[np] = pid;
        sm = mds_ls_sm(st);
        sm->node_parts = np + 1u;
    }
    sm->node_used++;
    *out_id = id;
    return MDS_OK;
}

int mds_list_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    if (sm->magic == MDS_LIST_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_LIST_MAGIC;
    sm->head = MDS_INVALID_ID;
    sm->tail = MDS_INVALID_ID;
    sm->free_head = MDS_INVALID_ID;
    sm->node_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_list_node_t);
    sm->active_blob_part = MDS_INVALID_ID;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint32_t* mds_list_blob_part_ptr(mds_store_t* st)
{
    return &mds_ls_sm(st)->active_blob_part;
}

int mds_list_push_front(mds_store_t* st, dval_t val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t id = MDS_INVALID_ID;
    int rc = mds_ls_alloc(st, &id);
    if (rc != MDS_OK)
        return rc;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    mds_list_node_t nd = { val, MDS_INVALID_ID, sm->head, 1u, 0u };
    if (sm->head != MDS_INVALID_ID) {
        mds_list_node_t oh;
        rc = mds_ls_read(st, sm->head, &oh);
        if (rc != MDS_OK)
            return rc;
        oh.prev = id;
        rc = mds_ls_write(st, sm->head, &oh);
        if (rc != MDS_OK)
            return rc;
    } else {
        sm->tail = id;
    }
    sm->head = id;
    sm->len++;
    rc = mds_ls_write(st, id, &nd);
    mds_store_mark_meta_dirty(st);
    return rc;
}

int mds_list_push_back(mds_store_t* st, dval_t val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t id = MDS_INVALID_ID;
    int rc = mds_ls_alloc(st, &id);
    if (rc != MDS_OK)
        return rc;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    mds_list_node_t nd = { val, sm->tail, MDS_INVALID_ID, 1u, 0u };
    if (sm->tail != MDS_INVALID_ID) {
        mds_list_node_t ot;
        rc = mds_ls_read(st, sm->tail, &ot);
        if (rc != MDS_OK)
            return rc;
        ot.next = id;
        rc = mds_ls_write(st, sm->tail, &ot);
        if (rc != MDS_OK)
            return rc;
    } else {
        sm->head = id;
    }
    sm->tail = id;
    sm->len++;
    rc = mds_ls_write(st, id, &nd);
    mds_store_mark_meta_dirty(st);
    return rc;
}

int mds_list_pop_front(mds_store_t* st, dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ok = 0;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    if (sm->head == MDS_INVALID_ID)
        return MDS_OK;
    uint32_t id = sm->head;
    mds_list_node_t nd;
    int rc = mds_ls_read(st, id, &nd);
    if (rc != MDS_OK)
        return rc;
    *out_val = nd.val;
    sm->head = nd.next;
    if (sm->head != MDS_INVALID_ID) {
        mds_list_node_t nh;
        rc = mds_ls_read(st, sm->head, &nh);
        if (rc != MDS_OK)
            return rc;
        nh.prev = MDS_INVALID_ID;
        rc = mds_ls_write(st, sm->head, &nh);
        if (rc != MDS_OK)
            return rc;
    } else {
        sm->tail = MDS_INVALID_ID;
    }
    memset(&nd, 0, sizeof(nd));
    nd.next = sm->free_head;
    sm->free_head = id;
    sm->len--;
    rc = mds_ls_write(st, id, &nd);
    mds_store_mark_meta_dirty(st);
    *out_ok = 1;
    return rc;
}

int mds_list_pop_back(mds_store_t* st, dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ok = 0;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    if (sm->tail == MDS_INVALID_ID)
        return MDS_OK;
    uint32_t id = sm->tail;
    mds_list_node_t nd;
    int rc = mds_ls_read(st, id, &nd);
    if (rc != MDS_OK)
        return rc;
    *out_val = nd.val;
    sm->tail = nd.prev;
    if (sm->tail != MDS_INVALID_ID) {
        mds_list_node_t nt;
        rc = mds_ls_read(st, sm->tail, &nt);
        if (rc != MDS_OK)
            return rc;
        nt.next = MDS_INVALID_ID;
        rc = mds_ls_write(st, sm->tail, &nt);
        if (rc != MDS_OK)
            return rc;
    } else {
        sm->head = MDS_INVALID_ID;
    }
    memset(&nd, 0, sizeof(nd));
    nd.next = sm->free_head;
    sm->free_head = id;
    sm->len--;
    rc = mds_ls_write(st, id, &nd);
    mds_store_mark_meta_dirty(st);
    *out_ok = 1;
    return rc;
}

int mds_list_front(mds_store_t* st, dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    if (sm->head == MDS_INVALID_ID)
        return MDS_OK;
    mds_list_node_t nd;
    int rc = mds_ls_read(st, sm->head, &nd);
    if (rc != MDS_OK)
        return rc;
    *out_val = nd.val;
    *out_ok = 1;
    return MDS_OK;
}

int mds_list_back(mds_store_t* st, dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    if (sm->tail == MDS_INVALID_ID)
        return MDS_OK;
    mds_list_node_t nd;
    int rc = mds_ls_read(st, sm->tail, &nd);
    if (rc != MDS_OK)
        return rc;
    *out_val = nd.val;
    *out_ok = 1;
    return MDS_OK;
}

int mds_list_reverse(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_list_smeta_t* sm = mds_ls_sm(st);
    uint32_t cur = sm->head;
    uint64_t steps = 0u;
    while (cur != MDS_INVALID_ID) {
        if (++steps > sm->len)
            return MDS_ERR_CORRUPT;
        mds_list_node_t nd;
        int rc = mds_ls_read(st, cur, &nd);
        if (rc != MDS_OK)
            return rc;
        uint32_t next = nd.next;
        nd.next = nd.prev;
        nd.prev = next;
        rc = mds_ls_write(st, cur, &nd);
        if (rc != MDS_OK)
            return rc;
        cur = next;
    }
    uint32_t tmp = sm->head;
    sm->head = sm->tail;
    sm->tail = tmp;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_list_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_ls_sm(st), 0, sizeof(mds_list_smeta_t));
    return mds_list_init(st);
}

int mds_list_to_array(mds_store_t* st, int reverse, dval_t** out_vals, size_t* out_n)
{
    *out_vals = NULL;
    *out_n = 0u;
    const mds_list_smeta_t* sm = mds_ls_sm_const(st);
    if (sm->len == 0u)
        return MDS_OK;
    dval_t* arr = (dval_t*)malloc((size_t)sm->len * sizeof(dval_t));
    if (!arr)
        return MDS_ERR_OOM;
    uint32_t cur = reverse ? sm->tail : sm->head;
    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_lin_sh(st, 5u);
    uint32_t mask = (1u << sh) - 1u;
    size_t n = 0u;
    while (cur != MDS_INVALID_ID && n < sm->len) {
        uint32_t pi = cur >> sh;
        if (pi >= sm->node_parts) {
            mds_part_rc_done(&prc);
            free(arr);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&prc, pids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&prc);
            free(arr);
            return rc;
        }
        const mds_list_node_t* nd = &((const mds_list_node_t*)prc.base)[cur & mask];
        arr[n++] = nd->val;
        cur = reverse ? nd->prev : nd->next;
    }
    mds_part_rc_done(&prc);
    *out_vals = arr;
    *out_n = n;
    return MDS_OK;
}

// =========================================================================
// Binary Heap over dval_t (partitioned)
// =========================================================================

static mds_heap_smeta_t* mds_hp_sm(mds_store_t* st)
{
    return (mds_heap_smeta_t*)mds_store_smeta(st);
}

static const mds_heap_smeta_t* mds_hp_sm_const(const mds_store_t* st)
{
    return (const mds_heap_smeta_t*)mds_store_smeta_const(st);
}

static int mds_hp_ensure_cap(mds_store_t* st, uint64_t need)
{
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (need <= sm->cap)
        return MDS_OK;
    uint32_t epp = sm->epp;
    uint32_t want_parts = (uint32_t)((need + epp - 1u) / epp);
    uint32_t old_parts = sm->num_parts;
    if (want_parts <= old_parts) {
        sm->cap = (uint64_t)old_parts * epp;
        return MDS_OK;
    }
    int rc = mds_store_routing_resize(st, (size_t)want_parts * sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t p = old_parts; p < want_parts; p++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        memset(pbase, 0, psize);
        mds_part_release_rw(st, pid, 1);
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[p] = pid;
        mds_hp_sm(st)->num_parts = p + 1u;
    }
    sm = mds_hp_sm(st);
    sm->cap = (uint64_t)sm->num_parts * epp;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_heap_raw_get(mds_store_t* st, uint64_t idx, dval_t* out_val)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint64_t pi = idx >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out_val = ((const dval_t*)pbase)[idx & ((1ull << sh) - 1ull)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

int mds_heap_raw_set(mds_store_t* st, uint64_t idx, dval_t val)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint64_t pi = idx >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((dval_t*)pbase)[idx & ((1ull << sh) - 1ull)] = val;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

int mds_heap_raw_push(mds_store_t* st, dval_t val)
{
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    int rc = mds_hp_ensure_cap(st, mds_hp_sm_const(st)->len + 1u);
    if (rc != MDS_OK)
        return rc;
    uint64_t idx = mds_hp_sm_const(st)->len;
    rc = mds_heap_raw_set(st, idx, val);
    if (rc != MDS_OK)
        return rc;
    mds_hp_sm(st)->len++;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_heap_raw_pop(mds_store_t* st, dval_t* out_val)
{
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return MDS_ERR_NOTFOUND;
    int rc = mds_heap_raw_get(st, sm->len - 1u, out_val);
    if (rc != MDS_OK)
        return rc;
    sm->len--;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_hp_sift_up(mds_store_t* st, uint64_t idx)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint64_t mask = (1ull << sh) - 1ull;

    // Single-partition fast path: entire sift runs in-place under 1 RW pin
    if (__builtin_expect((idx >> sh) == 0u && sm->num_parts > 0u, 1)) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        dval_t* arr = (dval_t*)pbase;
        dval_t val = arr[idx];
        int moved = 0;
        while (idx > 0u) {
            uint64_t parent = (idx - 1u) >> 1;
            dval_t pv = arr[parent];
            if (dval_cmp(st, val, pv) >= 0)
                break;
            arr[idx] = pv;
            idx = parent;
            moved = 1;
        }
        if (moved)
            arr[idx] = val;
        mds_part_release_rw(st, pid0, moved);
        return MDS_OK;
    }

    dval_t val = dval_undef();
    int rc = mds_heap_raw_get(st, idx, &val);
    if (rc != MDS_OK)
        return rc;
    int moved = 0;
    while (idx > 0u) {
        uint64_t parent = (idx - 1u) >> 1;
        if ((idx >> sh) == 0u) {
            uint32_t pid0 = pids[0];
            void* pbase = NULL;
            rc = mds_part_acquire_rw(st, pid0, &pbase);
            if (rc != MDS_OK)
                return rc;
            dval_t* arr = (dval_t*)pbase;
            while (idx > 0u) {
                uint64_t par = (idx - 1u) >> 1;
                dval_t pv = arr[par];
                if (dval_cmp(st, val, pv) >= 0)
                    break;
                arr[idx] = pv;
                idx = par;
            }
            arr[idx] = val;
            mds_part_release_rw(st, pid0, 1);
            return MDS_OK;
        }
        dval_t pv = dval_undef();
        rc = mds_heap_raw_get(st, parent, &pv);
        if (rc != MDS_OK)
            return rc;
        if (dval_cmp(st, val, pv) >= 0)
            break;
        uint32_t pid = pids[idx >> sh];
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        ((dval_t*)pbase)[idx & mask] = pv;
        mds_part_release_rw(st, pid, 1);
        idx = parent;
        moved = 1;
    }
    return moved ? mds_heap_raw_set(st, idx, val) : MDS_OK;
}

static int mds_hp_sift_down(mds_store_t* st, uint64_t idx, uint64_t len)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint64_t epp = 1ull << sh;

    // Single-partition fast path: entire sift runs in-place under 1 RW pin
    if (__builtin_expect(len <= epp && sm->num_parts > 0u, 1)) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        dval_t* arr = (dval_t*)pbase;
        dval_t val = arr[idx];
        int moved = 0;
        for (;;) {
            uint64_t l = (idx << 1) + 1u;
            if (l >= len)
                break;
            uint64_t r = l + 1u;
            uint64_t best = l;
            dval_t best_v = arr[l];
            if (r < len) {
                dval_t rv = arr[r];
                if (dval_cmp(st, rv, best_v) < 0) {
                    best = r;
                    best_v = rv;
                }
            }
            if (dval_cmp(st, val, best_v) <= 0)
                break;
            arr[idx] = best_v;
            idx = best;
            moved = 1;
        }
        if (moved)
            arr[idx] = val;
        mds_part_release_rw(st, pid0, moved);
        return MDS_OK;
    }

    // Multi-partition: run top levels inside partition 0 under 1 pin, then finish with pinned RO cursor
    dval_t val = dval_undef();
    int rc = MDS_OK;
    int moved = 0;
    if (idx < epp && sm->num_parts > 0u) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        dval_t* arr = (dval_t*)pbase;
        val = arr[idx];
        for (;;) {
            uint64_t l = (idx << 1) + 1u;
            if (l >= len) {
                if (moved)
                    arr[idx] = val;
                mds_part_release_rw(st, pid0, moved);
                return MDS_OK;
            }
            uint64_t r = l + 1u;
            if (r >= epp || l >= epp) {
                if (moved)
                    arr[idx] = val;
                mds_part_release_rw(st, pid0, moved);
                break;
            }
            uint64_t best = l;
            dval_t best_v = arr[l];
            if (r < len) {
                dval_t rv = arr[r];
                if (dval_cmp(st, rv, best_v) < 0) {
                    best = r;
                    best_v = rv;
                }
            }
            if (dval_cmp(st, val, best_v) <= 0) {
                if (moved)
                    arr[idx] = val;
                mds_part_release_rw(st, pid0, moved);
                return MDS_OK;
            }
            arr[idx] = best_v;
            idx = best;
            moved = 1;
        }
    } else {
        rc = mds_heap_raw_get(st, idx, &val);
        if (rc != MDS_OK)
            return rc;
    }

    uint64_t mask = epp - 1ull;
    mds_part_rc_t rrc;
    mds_part_rc_init(&rrc, st);
    for (;;) {
        uint64_t l = (idx << 1) + 1u;
        if (l >= len)
            break;
        uint64_t r = l + 1u;
        rc = mds_part_rc_pin(&rrc, pids[l >> sh]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&rrc);
            return rc;
        }
        dval_t best_v = ((const dval_t*)rrc.base)[l & mask];
        uint64_t best = l;
        if (r < len) {
            rc = mds_part_rc_pin(&rrc, pids[r >> sh]);
            if (rc != MDS_OK) {
                mds_part_rc_done(&rrc);
                return rc;
            }
            dval_t rv = ((const dval_t*)rrc.base)[r & mask];
            if (dval_cmp(st, rv, best_v) < 0) {
                best = r;
                best_v = rv;
            }
        }
        if (dval_cmp(st, val, best_v) <= 0)
            break;
        mds_part_rc_done(&rrc);
        rc = mds_heap_raw_set(st, idx, best_v);
        if (rc != MDS_OK)
            return rc;
        idx = best;
        moved = 1;
    }
    mds_part_rc_done(&rrc);
    return moved ? mds_heap_raw_set(st, idx, val) : MDS_OK;
}

int mds_heap_init(mds_store_t* st, uint64_t init_cap)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->magic == MDS_HEAP_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_HEAP_MAGIC;
    sm->epp = mds_store_part_size(st) / (uint32_t)sizeof(dval_t);
    sm->active_blob_part = MDS_INVALID_ID;
    if (init_cap > 0u) {
        int rc = mds_hp_ensure_cap(st, init_cap);
        if (rc != MDS_OK)
            return rc;
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint32_t* mds_heap_blob_part_ptr(mds_store_t* st)
{
    return &mds_hp_sm(st)->active_blob_part;
}

int mds_heap_push(mds_store_t* st, dval_t val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    int rc = mds_heap_raw_push(st, val);
    if (rc != MDS_OK)
        return rc;
    return mds_hp_sift_up(st, mds_hp_sm_const(st)->len - 1u);
}

int mds_heap_push_many(mds_store_t* st, const dval_t* vals, size_t n)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (n == 0u)
        return MDS_OK;
    uint64_t old_len = mds_hp_sm_const(st)->len;
    int rc = mds_hp_ensure_cap(st, old_len + (uint64_t)n);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint64_t mask = (1ull << sh) - 1ull;
    uint32_t cur_pid = MDS_INVALID_ID;
    void* cur_base = NULL;
    for (size_t i = 0; i < n; i++) {
        uint64_t pos = old_len + (uint64_t)i;
        uint32_t pid = pids[pos >> sh];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != MDS_INVALID_ID)
                mds_part_release_rw(st, cur_pid, 1);
            rc = mds_part_acquire_rw(st, pid, &cur_base);
            if (rc != MDS_OK)
                return rc;
            cur_pid = pid;
        }
        ((dval_t*)cur_base)[pos & mask] = vals[i];
    }
    if (cur_pid != MDS_INVALID_ID)
        mds_part_release_rw(st, cur_pid, 1);

    uint64_t nlen = old_len + (uint64_t)n;
    mds_hp_sm(st)->len = nlen;
    // Floyd O(N) heapify
    for (uint64_t i = nlen >> 1; i-- > 0u;) {
        rc = mds_hp_sift_down(st, i, nlen);
        if (rc != MDS_OK) {
            mds_hp_sm(st)->len = old_len;
            return rc;
        }
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_heap_pop(mds_store_t* st, dval_t* out_val, int* out_ok)
{
    if (!st || !out_val || !out_ok)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ok = 0;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return MDS_OK;
    int rc = mds_heap_raw_get(st, 0u, out_val);
    if (rc != MDS_OK)
        return rc;
    uint64_t nlen = sm->len - 1u;
    sm->len = nlen;
    if (nlen > 0u) {
        dval_t last = dval_undef();
        rc = mds_heap_raw_get(st, nlen, &last);
        if (rc != MDS_OK)
            return rc;
        rc = mds_heap_raw_set(st, 0u, last);
        if (rc != MDS_OK)
            return rc;
        rc = mds_hp_sift_down(st, 0u, nlen);
        if (rc != MDS_OK)
            return rc;
    }
    mds_store_mark_meta_dirty(st);
    *out_ok = 1;
    return MDS_OK;
}

int mds_heap_peek(mds_store_t* st, dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    if (mds_hp_sm_const(st)->len == 0u)
        return MDS_OK;
    int rc = mds_heap_raw_get(st, 0u, out_val);
    if (rc != MDS_OK)
        return rc;
    *out_ok = 1;
    return MDS_OK;
}

int mds_heap_push_pop(mds_store_t* st, dval_t val, dval_t* out_val)
{
    if (!st || !out_val)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u) {
        *out_val = val;
        return MDS_OK;
    }
    dval_t root = dval_undef();
    int rc = mds_heap_raw_get(st, 0u, &root);
    if (rc != MDS_OK)
        return rc;
    if (dval_cmp(st, val, root) <= 0) {
        *out_val = val;
        return MDS_OK;
    }
    *out_val = root;
    rc = mds_heap_raw_set(st, 0u, val);
    if (rc != MDS_OK)
        return rc;
    rc = mds_hp_sift_down(st, 0u, sm->len);
    mds_store_mark_meta_dirty(st);
    return rc;
}

int mds_heap_replace(mds_store_t* st, dval_t val, dval_t* out_val, int* out_had)
{
    if (!st || !out_val || !out_had)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_had = 0;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return mds_heap_push(st, val);
    int rc = mds_heap_raw_get(st, 0u, out_val);
    if (rc != MDS_OK)
        return rc;
    *out_had = 1;
    rc = mds_heap_raw_set(st, 0u, val);
    if (rc != MDS_OK)
        return rc;
    rc = mds_hp_sift_down(st, 0u, sm->len);
    mds_store_mark_meta_dirty(st);
    return rc;
}

// Context-aware heapsort eliminates _Thread_local TLS overhead while keeping O(N log N) worst-case
static inline int mds_hp_sort_lt(mds_store_t* st, int reverse, dval_t a, dval_t b)
{
    int c = dval_cmp(st, a, b);
    return reverse ? (c > 0) : (c < 0);
}

static void mds_hp_sort_dvals(mds_store_t* st, dval_t* a, size_t n, int reverse)
{
    for (size_t start = n >> 1; start-- > 0u;) {
        size_t i = start;
        dval_t v = a[i];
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
        dval_t v = a[end];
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
    dval_t val;
    uint64_t idx;
} mds_hp_cand_t;

static void mds_hp_cand_up(mds_store_t* st, mds_hp_cand_t* h, size_t i)
{
    while (i > 0u) {
        size_t p = (i - 1u) >> 1;
        if (dval_cmp(st, h[i].val, h[p].val) >= 0)
            break;
        mds_hp_cand_t t = h[i];
        h[i] = h[p];
        h[p] = t;
        i = p;
    }
}

static void mds_hp_cand_down(mds_store_t* st, mds_hp_cand_t* h, size_t n, size_t i)
{
    for (;;) {
        size_t l = (i << 1) + 1u;
        if (l >= n)
            break;
        size_t r = l + 1u;
        size_t best = l;
        if (r < n && dval_cmp(st, h[r].val, h[l].val) < 0)
            best = r;
        if (dval_cmp(st, h[i].val, h[best].val) <= 0)
            break;
        mds_hp_cand_t t = h[i];
        h[i] = h[best];
        h[best] = t;
        i = best;
    }
}

int mds_heap_top_n(mds_store_t* st, size_t k, int reverse, dval_t** out_vals, size_t* out_n)
{
    *out_vals = NULL;
    *out_n = 0u;
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    if (sm->len == 0u || k == 0u)
        return MDS_OK;
    size_t len = (size_t)sm->len;
    size_t take = k < len ? k : len;

    // O(k log k) frontier extraction when k << N instead of copying & sorting all N elements
    if (!reverse && take * 4u < len) {
        dval_t* out = (dval_t*)malloc(take * sizeof(dval_t));
        size_t hcap = take * 2u + 2u;
        mds_hp_cand_t* cand = (mds_hp_cand_t*)malloc(hcap * sizeof(mds_hp_cand_t));
        if (!out || !cand) {
            free(out);
            free(cand);
            return MDS_ERR_OOM;
        }
        dval_t root = dval_undef();
        int rc = mds_heap_raw_get(st, 0u, &root);
        if (rc != MDS_OK) {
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
            uint64_t l = (top.idx << 1) + 1u;
            uint64_t r = l + 1u;
            if (l < sm->len && cn < hcap) {
                dval_t lv = dval_undef();
                rc = mds_heap_raw_get(st, l, &lv);
                if (rc != MDS_OK) {
                    free(out);
                    free(cand);
                    return rc;
                }
                cand[cn].val = lv;
                cand[cn].idx = l;
                mds_hp_cand_up(st, cand, cn);
                cn++;
            }
            if (r < sm->len && cn < hcap) {
                dval_t rv = dval_undef();
                rc = mds_heap_raw_get(st, r, &rv);
                if (rc != MDS_OK) {
                    free(out);
                    free(cand);
                    return rc;
                }
                cand[cn].val = rv;
                cand[cn].idx = r;
                mds_hp_cand_up(st, cand, cn);
                cn++;
            }
        }
        free(cand);
        *out_vals = out;
        *out_n = got;
        return MDS_OK;
    }

    dval_t* all = (dval_t*)malloc(len * sizeof(dval_t));
    if (!all)
        return MDS_ERR_OOM;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    size_t copied = 0u;
    for (uint32_t p = 0; p < sm->num_parts && copied < len; p++) {
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pids[p], &pbase);
        if (rc != MDS_OK) {
            free(all);
            return rc;
        }
        size_t chunk = len - copied;
        if (chunk > epp)
            chunk = epp;
        memcpy(all + copied, pbase, chunk * sizeof(dval_t));
        mds_part_release_ro(st, pids[p]);
        copied += chunk;
    }
    if (copied < len) {
        free(all);
        return MDS_ERR_CORRUPT;
    }
    mds_hp_sort_dvals(st, all, len, reverse);
    *out_vals = all;
    *out_n = take;
    return MDS_OK;
}

int mds_heap_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_hp_sm(st), 0, sizeof(mds_heap_smeta_t));
    return mds_heap_init(st, 0u);
}

// =========================================================================
// MinMaxHeap (Atkinson-Sack-Santoro-Strothotte)
// =========================================================================

static inline int mds_mmh_is_min_level(uint64_t idx)
{
    uint32_t lvl = 63u - (uint32_t)__builtin_clzll(idx + 1u);
    return (lvl & 1u) == 0u;
}

static int mds_mmh_get(mds_store_t* st, uint64_t idx, mds_mmh_entry_t* out)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 5u);
    uint64_t pi = idx >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_mmh_entry_t*)pbase)[idx & ((1ull << sh) - 1ull)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_mmh_set(mds_store_t* st, uint64_t idx, const mds_mmh_entry_t* in)
{
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 5u);
    uint64_t pi = idx >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_mmh_entry_t*)pbase)[idx & ((1ull << sh) - 1ull)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_mmh_swap(mds_store_t* st, uint64_t a, uint64_t b)
{
    mds_mmh_entry_t ea, eb;
    int rc = mds_mmh_get(st, a, &ea);
    if (rc != MDS_OK)
        return rc;
    rc = mds_mmh_get(st, b, &eb);
    if (rc != MDS_OK)
        return rc;
    rc = mds_mmh_set(st, a, &eb);
    if (rc != MDS_OK)
        return rc;
    return mds_mmh_set(st, b, &ea);
}

static int mds_mmh_push_up_min(mds_store_t* st, uint64_t i)
{
    while (i >= 3u) {
        uint64_t gp = (((i - 1u) >> 1) - 1u) >> 1;
        mds_mmh_entry_t ei, eg;
        int rc = mds_mmh_get(st, i, &ei);
        if (rc != MDS_OK)
            return rc;
        rc = mds_mmh_get(st, gp, &eg);
        if (rc != MDS_OK)
            return rc;
        if (ei.prio < eg.prio) {
            rc = mds_mmh_swap(st, i, gp);
            if (rc != MDS_OK)
                return rc;
            i = gp;
        } else {
            break;
        }
    }
    return MDS_OK;
}

static int mds_mmh_push_up_max(mds_store_t* st, uint64_t i)
{
    while (i >= 3u) {
        uint64_t gp = (((i - 1u) >> 1) - 1u) >> 1;
        mds_mmh_entry_t ei, eg;
        int rc = mds_mmh_get(st, i, &ei);
        if (rc != MDS_OK)
            return rc;
        rc = mds_mmh_get(st, gp, &eg);
        if (rc != MDS_OK)
            return rc;
        if (ei.prio > eg.prio) {
            rc = mds_mmh_swap(st, i, gp);
            if (rc != MDS_OK)
                return rc;
            i = gp;
        } else {
            break;
        }
    }
    return MDS_OK;
}

static int mds_mmh_push_up(mds_store_t* st, uint64_t i)
{
    if (i == 0u)
        return MDS_OK;
    uint64_t p = (i - 1u) >> 1;
    mds_mmh_entry_t ei, ep;
    int rc = mds_mmh_get(st, i, &ei);
    if (rc != MDS_OK)
        return rc;
    rc = mds_mmh_get(st, p, &ep);
    if (rc != MDS_OK)
        return rc;
    if (mds_mmh_is_min_level(i)) {
        if (ei.prio > ep.prio) {
            rc = mds_mmh_swap(st, i, p);
            if (rc != MDS_OK)
                return rc;
            return mds_mmh_push_up_max(st, p);
        }
        return mds_mmh_push_up_min(st, i);
    }
    if (ei.prio < ep.prio) {
        rc = mds_mmh_swap(st, i, p);
        if (rc != MDS_OK)
            return rc;
        return mds_mmh_push_up_min(st, p);
    }
    return mds_mmh_push_up_max(st, i);
}

static int mds_mmh_push_down(mds_store_t* st, uint64_t i, uint64_t len)
{
    for (;;) {
        uint64_t l = (i << 1) + 1u;
        if (l >= len)
            break;
        int is_min = mds_mmh_is_min_level(i);
        // Check children and grandchildren for smallest (min level) or largest (max level)
        uint64_t cands[6];
        uint32_t nc = 0u;
        cands[nc++] = l;
        if (l + 1u < len)
            cands[nc++] = l + 1u;
        uint64_t gc = (l << 1) + 1u;
        for (uint32_t g = 0; g < 4u && gc + g < len; g++)
            cands[nc++] = gc + g;

        uint64_t best = cands[0];
        mds_mmh_entry_t best_e;
        int rc = mds_mmh_get(st, best, &best_e);
        if (rc != MDS_OK)
            return rc;
        for (uint32_t c = 1u; c < nc; c++) {
            mds_mmh_entry_t ce;
            rc = mds_mmh_get(st, cands[c], &ce);
            if (rc != MDS_OK)
                return rc;
            if (is_min ? (ce.prio < best_e.prio) : (ce.prio > best_e.prio)) {
                best = cands[c];
                best_e = ce;
            }
        }
        mds_mmh_entry_t cur_e;
        rc = mds_mmh_get(st, i, &cur_e);
        if (rc != MDS_OK)
            return rc;
        int is_gc = (best >= gc);
        if (is_gc) {
            if (is_min ? (best_e.prio < cur_e.prio) : (best_e.prio > cur_e.prio)) {
                rc = mds_mmh_swap(st, i, best);
                if (rc != MDS_OK)
                    return rc;
                uint64_t bp = (best - 1u) >> 1;
                mds_mmh_entry_t bpe;
                rc = mds_mmh_get(st, bp, &bpe);
                if (rc != MDS_OK)
                    return rc;
                // cur_e is now sitting at best
                if (is_min ? (cur_e.prio > bpe.prio) : (cur_e.prio < bpe.prio)) {
                    rc = mds_mmh_swap(st, best, bp);
                    if (rc != MDS_OK)
                        return rc;
                }
                i = best;
                continue;
            }
            break;
        }
        if (is_min ? (best_e.prio < cur_e.prio) : (best_e.prio > cur_e.prio)) {
            rc = mds_mmh_swap(st, i, best);
            if (rc != MDS_OK)
                return rc;
        }
        break;
    }
    return MDS_OK;
}

int mds_mmh_init(mds_store_t* st, uint64_t init_cap)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->magic == MDS_MMH_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_MMH_MAGIC;
    sm->epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_mmh_entry_t);
    sm->active_blob_part = MDS_INVALID_ID;
    if (init_cap > 0u) {
        int rc = mds_hp_ensure_cap(st, init_cap);
        if (rc != MDS_OK)
            return rc;
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint32_t* mds_mmh_blob_part_ptr(mds_store_t* st)
{
    return &mds_hp_sm(st)->active_blob_part;
}

int mds_mmh_push(mds_store_t* st, double prio, dval_t val)
{
    if (!st || isnan(prio))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint64_t idx = mds_hp_sm_const(st)->len;
    int rc = mds_hp_ensure_cap(st, idx + 1u);
    if (rc != MDS_OK)
        return rc;
    mds_mmh_entry_t e = { prio, 0u, val };
    rc = mds_mmh_set(st, idx, &e);
    if (rc != MDS_OK)
        return rc;
    mds_hp_sm(st)->len = idx + 1u;
    rc = mds_mmh_push_up(st, idx);
    mds_store_mark_meta_dirty(st);
    return rc;
}

int mds_mmh_push_many(mds_store_t* st, const double* prios, const dval_t* vals, size_t n)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (n == 0u)
        return MDS_OK;
    for (size_t i = 0; i < n; i++) {
        if (isnan(prios[i]))
            return MDS_ERR_INVALID;
    }
    uint64_t old_len = mds_hp_sm_const(st)->len;
    int rc = mds_hp_ensure_cap(st, old_len + (uint64_t)n);
    if (rc != MDS_OK)
        return rc;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_lin_sh(st, 5u);
    uint64_t mask = (1ull << sh) - 1ull;
    uint32_t cur_pid = MDS_INVALID_ID;
    void* cur_base = NULL;
    for (size_t i = 0; i < n; i++) {
        uint64_t pos = old_len + (uint64_t)i;
        uint32_t pid = pids[pos >> sh];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != MDS_INVALID_ID)
                mds_part_release_rw(st, cur_pid, 1);
            rc = mds_part_acquire_rw(st, pid, &cur_base);
            if (rc != MDS_OK)
                return rc;
            cur_pid = pid;
        }
        mds_mmh_entry_t e = { prios[i], 0u, vals[i] };
        ((mds_mmh_entry_t*)cur_base)[pos & mask] = e;
    }
    if (cur_pid != MDS_INVALID_ID)
        mds_part_release_rw(st, cur_pid, 1);
    uint64_t nlen = old_len + (uint64_t)n;
    mds_hp_sm(st)->len = nlen;
    for (uint64_t i = nlen >> 1; i-- > 0u;) {
        rc = mds_mmh_push_down(st, i, nlen);
        if (rc != MDS_OK) {
            mds_hp_sm(st)->len = old_len;
            return rc;
        }
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_mmh_max_idx(mds_store_t* st, uint64_t* out_idx, mds_mmh_entry_t* out_e)
{
    uint64_t len = mds_hp_sm_const(st)->len;
    if (len == 1u) {
        *out_idx = 0u;
        return mds_mmh_get(st, 0u, out_e);
    }
    if (len == 2u) {
        *out_idx = 1u;
        return mds_mmh_get(st, 1u, out_e);
    }
    mds_mmh_entry_t e1, e2;
    int rc = mds_mmh_get(st, 1u, &e1);
    if (rc != MDS_OK)
        return rc;
    rc = mds_mmh_get(st, 2u, &e2);
    if (rc != MDS_OK)
        return rc;
    if (e1.prio >= e2.prio) {
        *out_idx = 1u;
        *out_e = e1;
    } else {
        *out_idx = 2u;
        *out_e = e2;
    }
    return MDS_OK;
}

int mds_mmh_peek_min(mds_store_t* st, double* out_prio, dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    if (mds_hp_sm_const(st)->len == 0u)
        return MDS_OK;
    mds_mmh_entry_t e;
    int rc = mds_mmh_get(st, 0u, &e);
    if (rc != MDS_OK)
        return rc;
    if (out_prio)
        *out_prio = e.prio;
    if (out_val)
        *out_val = e.val;
    *out_ok = 1;
    return MDS_OK;
}

int mds_mmh_peek_max(mds_store_t* st, double* out_prio, dval_t* out_val, int* out_ok)
{
    *out_ok = 0;
    if (mds_hp_sm_const(st)->len == 0u)
        return MDS_OK;
    uint64_t idx = 0u;
    mds_mmh_entry_t e;
    int rc = mds_mmh_max_idx(st, &idx, &e);
    if (rc != MDS_OK)
        return rc;
    if (out_prio)
        *out_prio = e.prio;
    if (out_val)
        *out_val = e.val;
    *out_ok = 1;
    return MDS_OK;
}

int mds_mmh_pop_min(mds_store_t* st, double* out_prio, dval_t* out_val, int* out_ok)
{
    if (!st || !out_ok)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ok = 0;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return MDS_OK;
    mds_mmh_entry_t e;
    int rc = mds_mmh_get(st, 0u, &e);
    if (rc != MDS_OK)
        return rc;
    uint64_t nlen = sm->len - 1u;
    sm->len = nlen;
    if (nlen > 0u) {
        mds_mmh_entry_t last;
        rc = mds_mmh_get(st, nlen, &last);
        if (rc != MDS_OK)
            return rc;
        rc = mds_mmh_set(st, 0u, &last);
        if (rc != MDS_OK)
            return rc;
        rc = mds_mmh_push_down(st, 0u, nlen);
        if (rc != MDS_OK)
            return rc;
    }
    mds_store_mark_meta_dirty(st);
    if (out_prio)
        *out_prio = e.prio;
    if (out_val)
        *out_val = e.val;
    *out_ok = 1;
    return MDS_OK;
}

int mds_mmh_pop_max(mds_store_t* st, double* out_prio, dval_t* out_val, int* out_ok)
{
    if (!st || !out_ok)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ok = 0;
    mds_heap_smeta_t* sm = mds_hp_sm(st);
    if (sm->len == 0u)
        return MDS_OK;
    uint64_t idx = 0u;
    mds_mmh_entry_t e;
    int rc = mds_mmh_max_idx(st, &idx, &e);
    if (rc != MDS_OK)
        return rc;
    uint64_t nlen = sm->len - 1u;
    sm->len = nlen;
    if (idx < nlen) {
        mds_mmh_entry_t last;
        rc = mds_mmh_get(st, nlen, &last);
        if (rc != MDS_OK)
            return rc;
        rc = mds_mmh_set(st, idx, &last);
        if (rc != MDS_OK)
            return rc;
        rc = mds_mmh_push_down(st, idx, nlen);
        if (rc != MDS_OK)
            return rc;
    }
    mds_store_mark_meta_dirty(st);
    if (out_prio)
        *out_prio = e.prio;
    if (out_val)
        *out_val = e.val;
    *out_ok = 1;
    return MDS_OK;
}

int mds_mmh_raw_entries(mds_store_t* st, mds_mmh_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    const mds_heap_smeta_t* sm = mds_hp_sm_const(st);
    if (sm->len == 0u)
        return MDS_OK;
    size_t len = (size_t)sm->len;
    mds_mmh_entry_t* arr = (mds_mmh_entry_t*)malloc(len * sizeof(mds_mmh_entry_t));
    if (!arr)
        return MDS_ERR_OOM;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    size_t copied = 0u;
    for (uint32_t p = 0; p < sm->num_parts && copied < len; p++) {
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pids[p], &pbase);
        if (rc != MDS_OK) {
            free(arr);
            return rc;
        }
        size_t take = len - copied;
        if (take > epp)
            take = epp;
        memcpy(arr + copied, pbase, take * sizeof(mds_mmh_entry_t));
        mds_part_release_ro(st, pids[p]);
        copied += take;
    }
    *out_items = arr;
    *out_n = len;
    return MDS_OK;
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

int mds_mmh_sorted(mds_store_t* st, int reverse, mds_mmh_entry_t** out_items, size_t* out_n)
{
    int rc = mds_mmh_raw_entries(st, out_items, out_n);
    if (rc != MDS_OK || *out_n <= 1u)
        return rc;
    qsort(*out_items, *out_n, sizeof(mds_mmh_entry_t), reverse ? mds_mmh_cmp_desc : mds_mmh_cmp_asc);
    return MDS_OK;
}

int mds_mmh_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_hp_sm(st), 0, sizeof(mds_heap_smeta_t));
    return mds_mmh_init(st, 0u);
}

// =========================================================================
// IndexedHeap (uint32 id -> double prio, partitioned binary heap + hash map)
// =========================================================================

#define MDS_IXH_EMPTY 0xFFFFFFFFu
#define MDS_IXH_TOMB 0xFFFFFFFEu

static mds_ixh_smeta_t* mds_ix_sm(mds_store_t* st)
{
    return (mds_ixh_smeta_t*)mds_store_smeta(st);
}

static const mds_ixh_smeta_t* mds_ix_sm_const(const mds_store_t* st)
{
    return (const mds_ixh_smeta_t*)mds_store_smeta_const(st);
}

static const uint32_t* mds_ix_hpids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_ix_mpids(const mds_store_t* st, const mds_ixh_smeta_t* sm)
{
    return mds_ix_hpids(st) + sm->heap_parts;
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

static int mds_ix_hget(mds_store_t* st, uint32_t pos, mds_ixh_entry_t* out)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint32_t pi = pos >> sh;
    if (__builtin_expect(pi >= sm->heap_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_ix_hpids(st)[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_ixh_entry_t*)pbase)[pos & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_ix_hset(mds_store_t* st, uint32_t pos, const mds_ixh_entry_t* in)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    uint32_t sh = mds_lin_sh(st, 4u);
    uint32_t pi = pos >> sh;
    if (__builtin_expect(pi >= sm->heap_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_ix_hpids(st)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_ixh_entry_t*)pbase)[pos & ((1u << sh) - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_ix_map_find(mds_store_t* st, uint32_t id, uint32_t* out_slot, uint32_t* out_pos, int* out_found)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return MDS_OK;
    const uint32_t* mpids = mds_ix_mpids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t sh = mds_lin_sh(st, 3u);
    uint32_t pmask = (1u << sh) - 1u;
    uint32_t idx = mds_ix_hash_u32(id) & mask;
    uint32_t tomb = MDS_INVALID_ID;
    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);
    for (uint32_t step = 0; step < sm->hash_cap; step++) {
        uint32_t pi = idx >> sh;
        if (__builtin_expect(pi >= sm->hash_parts, 0)) {
            mds_part_rc_done(&prc);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&prc, mpids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&prc);
            return rc;
        }
        mds_ixh_hslot_t sl = ((const mds_ixh_hslot_t*)prc.base)[idx & pmask];
        if (sl.pos == MDS_IXH_EMPTY) {
            mds_part_rc_done(&prc);
            if (out_slot)
                *out_slot = (tomb != MDS_INVALID_ID) ? tomb : idx;
            return MDS_OK;
        }
        if (sl.pos == MDS_IXH_TOMB) {
            if (tomb == MDS_INVALID_ID)
                tomb = idx;
        } else if (sl.id == id) {
            mds_part_rc_done(&prc);
            if (out_slot)
                *out_slot = idx;
            if (out_pos)
                *out_pos = sl.pos;
            *out_found = 1;
            return MDS_OK;
        }
        idx = (idx + 1u) & mask;
    }
    mds_part_rc_done(&prc);
    if (out_slot)
        *out_slot = tomb;
    return MDS_OK;
}

static int mds_ix_map_set_pos(mds_store_t* st, uint32_t id, uint32_t new_pos)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    const uint32_t* mpids = mds_ix_mpids(st, sm);
    uint32_t sh = mds_lin_sh(st, 3u);
    uint32_t pmask = (1u << sh) - 1u;

    // Single hash-partition fast path: probe & update in 1 RW pin
    if (__builtin_expect(sm->hash_parts == 1u && sm->hash_cap > 0u, 1)) {
        uint32_t pid0 = mpids[0];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_ixh_hslot_t* slots = (mds_ixh_hslot_t*)pbase;
        uint32_t mask = sm->hash_cap - 1u;
        uint32_t idx = mds_ix_hash_u32(id) & mask;
        uint32_t tomb = MDS_INVALID_ID;
        for (uint32_t step = 0u; step < sm->hash_cap; step++) {
            mds_ixh_hslot_t* sl = &slots[idx];
            if (sl->pos == MDS_IXH_EMPTY) {
                uint32_t dst = (tomb != MDS_INVALID_ID) ? tomb : idx;
                mds_ixh_smeta_t* smw = mds_ix_sm(st);
                if (slots[dst].pos == MDS_IXH_TOMB && smw->hash_tombs > 0u)
                    smw->hash_tombs--;
                smw->hash_used++;
                slots[dst].id = id;
                slots[dst].pos = new_pos;
                mds_part_release_rw(st, pid0, 1);
                return MDS_OK;
            }
            if (sl->pos == MDS_IXH_TOMB) {
                if (tomb == MDS_INVALID_ID)
                    tomb = idx;
            } else if (sl->id == id) {
                sl->pos = new_pos;
                mds_part_release_rw(st, pid0, 1);
                return MDS_OK;
            }
            idx = (idx + 1u) & mask;
        }
        if (tomb != MDS_INVALID_ID) {
            mds_ixh_smeta_t* smw = mds_ix_sm(st);
            if (smw->hash_tombs > 0u)
                smw->hash_tombs--;
            smw->hash_used++;
            slots[tomb].id = id;
            slots[tomb].pos = new_pos;
            mds_part_release_rw(st, pid0, 1);
            return MDS_OK;
        }
        mds_part_release_rw(st, pid0, 0);
        return MDS_ERR_FULL;
    }

    uint32_t slot = MDS_INVALID_ID;
    int found = 0;
    int rc = mds_ix_map_find(st, id, &slot, NULL, &found);
    if (rc != MDS_OK)
        return rc;
    if (slot == MDS_INVALID_ID)
        return MDS_ERR_FULL;
    uint32_t pid = mpids[slot >> sh];
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    mds_ixh_hslot_t* sl = &((mds_ixh_hslot_t*)pbase)[slot & pmask];
    if (!found) {
        if (sl->pos == MDS_IXH_TOMB && mds_ix_sm(st)->hash_tombs > 0u)
            mds_ix_sm(st)->hash_tombs--;
        mds_ix_sm(st)->hash_used++;
    }
    sl->id = id;
    sl->pos = new_pos;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_ix_map_update_batch(mds_store_t* st, const mds_ixh_hslot_t* moves, uint32_t nm)
{
    if (nm == 0u)
        return MDS_OK;
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    const uint32_t* mpids = mds_ix_mpids(st, sm);
    if (__builtin_expect(sm->hash_parts == 1u && sm->hash_cap > 0u, 1)) {
        uint32_t pid0 = mpids[0];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_ixh_hslot_t* slots = (mds_ixh_hslot_t*)pbase;
        uint32_t mask = sm->hash_cap - 1u;
        for (uint32_t m = 0u; m < nm; m++) {
            uint32_t id = moves[m].id;
            uint32_t idx = mds_ix_hash_u32(id) & mask;
            for (uint32_t step = 0u; step < sm->hash_cap; step++) {
                if (slots[idx].pos == MDS_IXH_EMPTY)
                    break;
                if (slots[idx].pos != MDS_IXH_TOMB && slots[idx].id == id) {
                    slots[idx].pos = moves[m].pos;
                    break;
                }
                idx = (idx + 1u) & mask;
            }
        }
        mds_part_release_rw(st, pid0, 1);
        return MDS_OK;
    }
    for (uint32_t m = 0u; m < nm; m++) {
        int rc = mds_ix_map_set_pos(st, moves[m].id, moves[m].pos);
        if (rc != MDS_OK)
            return rc;
    }
    return MDS_OK;
}

static int mds_ix_map_del(mds_store_t* st, uint32_t id)
{
    uint32_t slot = MDS_INVALID_ID;
    int found = 0;
    int rc = mds_ix_map_find(st, id, &slot, NULL, &found);
    if (rc != MDS_OK || !found)
        return rc;
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    const uint32_t* mpids = mds_ix_mpids(st, sm);
    uint32_t sh = mds_lin_sh(st, 3u);
    uint32_t pid = mpids[slot >> sh];
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_ixh_hslot_t*)pbase)[slot & ((1u << sh) - 1u)].pos = MDS_IXH_TOMB;
    mds_part_release_rw(st, pid, 1);
    mds_ixh_smeta_t* m = mds_ix_sm(st);
    if (m->hash_used > 0u)
        m->hash_used--;
    m->hash_tombs++;
    return MDS_OK;
}

static int mds_ix_rehash(mds_store_t* st, uint32_t new_cap)
{
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    uint32_t hp = sm->heap_parts;
    uint32_t old_mp = sm->hash_parts;
    uint32_t mepp = sm->hash_epp;
    uint32_t new_mp = (new_cap + mepp - 1u) / mepp;

    uint32_t* hpids = (uint32_t*)calloc((size_t)(hp ? hp : 1u), sizeof(uint32_t));
    uint32_t* old_mpids = (uint32_t*)calloc((size_t)(old_mp ? old_mp : 1u), sizeof(uint32_t));
    uint32_t* new_mpids = (uint32_t*)calloc((size_t)(new_mp ? new_mp : 1u), sizeof(uint32_t));
    if (!hpids || !old_mpids || !new_mpids) {
        free(hpids);
        free(old_mpids);
        free(new_mpids);
        return MDS_ERR_OOM;
    }
    if (hp > 0u)
        memcpy(hpids, mds_ix_hpids(st), (size_t)hp * sizeof(uint32_t));
    if (old_mp > 0u)
        memcpy(old_mpids, mds_ix_mpids(st, sm), (size_t)old_mp * sizeof(uint32_t));

    int rc = MDS_OK;
    uint32_t alloc_mp = 0u;
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t i = 0; i < new_mp; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            break;
        new_mpids[alloc_mp++] = pid;
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            break;
        memset(pbase, 0xFF, psize);
        mds_part_release_rw(st, pid, 1);
    }

    if (rc == MDS_OK) {
        uint32_t mask = new_cap - 1u;
        uint32_t sz = sm->size;
        uint32_t hsh = mds_lin_sh(st, 4u);
        uint32_t hmask = (1u << hsh) - 1u;
        uint32_t msh = mds_lin_sh(st, 3u);
        uint32_t mmask = (1u << msh) - 1u;
        mds_part_rc_t hrc;
        mds_part_rc_init(&hrc, st);
        uint32_t cur_mpid = MDS_INVALID_ID;
        void* cur_mbase = NULL;
        for (uint32_t pos = 0; pos < sz && rc == MDS_OK; pos++) {
            rc = mds_part_rc_pin(&hrc, hpids[pos >> hsh]);
            if (rc != MDS_OK)
                break;
            mds_ixh_entry_t e = ((const mds_ixh_entry_t*)hrc.base)[pos & hmask];
            uint32_t idx = mds_ix_hash_u32(e.id) & mask;
            for (;;) {
                uint32_t pid = new_mpids[idx >> msh];
                if (pid != cur_mpid || !cur_mbase) {
                    if (cur_mpid != MDS_INVALID_ID)
                        mds_part_release_rw(st, cur_mpid, 1);
                    rc = mds_part_acquire_rw(st, pid, &cur_mbase);
                    if (rc != MDS_OK) {
                        cur_mpid = MDS_INVALID_ID;
                        cur_mbase = NULL;
                        break;
                    }
                    cur_mpid = pid;
                }
                mds_ixh_hslot_t* sl = &((mds_ixh_hslot_t*)cur_mbase)[idx & mmask];
                if (sl->pos == MDS_IXH_EMPTY) {
                    sl->id = e.id;
                    sl->pos = pos;
                    break;
                }
                idx = (idx + 1u) & mask;
            }
        }
        if (cur_mpid != MDS_INVALID_ID)
            mds_part_release_rw(st, cur_mpid, 1);
        mds_part_rc_done(&hrc);
    }

    if (rc == MDS_OK) {
        rc = mds_store_routing_resize(st, (size_t)(hp + new_mp) * sizeof(uint32_t));
        if (rc == MDS_OK) {
            uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
            if (hp > 0u)
                memcpy(rt, hpids, (size_t)hp * sizeof(uint32_t));
            memcpy(rt + hp, new_mpids, (size_t)new_mp * sizeof(uint32_t));
            sm = mds_ix_sm(st);
            sm->hash_cap = new_cap;
            sm->hash_parts = new_mp;
            sm->hash_used = sm->size;
            sm->hash_tombs = 0u;
            mds_store_mark_meta_dirty(st);
            for (uint32_t i = 0; i < old_mp; i++)
                (void)mds_part_free(st, old_mpids[i]);
        }
    }
    if (rc != MDS_OK) {
        for (uint32_t i = 0; i < alloc_mp; i++)
            (void)mds_part_free(st, new_mpids[i]);
    }
    free(hpids);
    free(old_mpids);
    free(new_mpids);
    return rc;
}

static int mds_ix_ensure_heap(mds_store_t* st, uint32_t need)
{
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if (need <= sm->heap_cap)
        return MDS_OK;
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
        return MDS_ERR_OOM;
    }
    if (mp > 0u)
        memcpy(mpids, mds_ix_mpids(st, sm), (size_t)mp * sizeof(uint32_t));

    uint32_t psize = mds_store_part_size(st);
    uint32_t alloc_n = 0u;
    int rc = MDS_OK;
    for (uint32_t i = 0u; i < add_hp; i++) {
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
        memset(pbase, 0, psize);
        mds_part_release_rw(st, pid, 1);
        new_hpids[alloc_n++] = pid;
    }
    if (rc == MDS_OK)
        rc = mds_store_routing_resize(st, (size_t)(want_hp + mp) * sizeof(uint32_t));
    if (rc != MDS_OK) {
        for (uint32_t i = 0u; i < alloc_n; i++)
            (void)mds_part_free(st, new_hpids[i]);
        free(mpids);
        free(new_hpids);
        return rc;
    }
    uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
    if (add_hp > 0u)
        memcpy(rt + old_hp, new_hpids, (size_t)add_hp * sizeof(uint32_t));
    if (mp > 0u)
        memcpy(rt + want_hp, mpids, (size_t)mp * sizeof(uint32_t));
    free(mpids);
    free(new_hpids);
    sm = mds_ix_sm(st);
    sm->heap_parts = want_hp;
    sm->heap_cap = want_hp * hepp;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_ix_sift_up_pos(mds_store_t* st, uint32_t pos, int include_self, uint32_t* out_pos)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    int is_max = (int)sm->is_max;
    const uint32_t* hpids = mds_ix_hpids(st);
    uint32_t hsh = mds_lin_sh(st, 4u);
    uint32_t hepp = 1u << hsh;
    mds_ixh_hslot_t moves[36];
    uint32_t nm = 0u;

    if (__builtin_expect(pos < hepp && sm->heap_parts > 0u, 1)) {
        uint32_t pid0 = hpids[0];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_ixh_entry_t* arr = (mds_ixh_entry_t*)pbase;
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
        mds_part_release_rw(st, pid0, nm > 0u);
        if (out_pos)
            *out_pos = pos;
        if (nm > 0u && include_self)
            moves[nm++] = (mds_ixh_hslot_t) { e.id, pos };
        return mds_ix_map_update_batch(st, moves, nm);
    }

    mds_ixh_entry_t e;
    int rc = mds_ix_hget(st, pos, &e);
    if (rc != MDS_OK)
        return rc;
    // Climb multi-partition levels until we reach partition 0 (top 10 levels live in hpids[0])
    while (pos >= hepp) {
        uint32_t par = (pos - 1u) >> 1;
        mds_ixh_entry_t pe;
        rc = mds_ix_hget(st, par, &pe);
        if (rc != MDS_OK)
            return rc;
        if (!mds_ix_better(is_max, &e, &pe))
            goto done_up;
        rc = mds_ix_hset(st, pos, &pe);
        if (rc != MDS_OK)
            return rc;
        moves[nm++] = (mds_ixh_hslot_t) { pe.id, pos };
        pos = par;
    }
    if (pos < hepp && sm->heap_parts > 0u) {
        uint32_t pid0 = hpids[0];
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_ixh_entry_t* arr = (mds_ixh_entry_t*)pbase;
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
        mds_part_release_rw(st, pid0, nm > 0u);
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
        if (rc != MDS_OK)
            return rc;
        if (include_self)
            moves[nm++] = (mds_ixh_hslot_t) { e.id, pos };
        return mds_ix_map_update_batch(st, moves, nm);
    }
    return MDS_OK;
}

static int mds_ix_sift_up(mds_store_t* st, uint32_t pos)
{
    return mds_ix_sift_up_pos(st, pos, 1, NULL);
}

static int mds_ix_sift_down_entry(mds_store_t* st, uint32_t pos, uint32_t sz, int has_e, mds_ixh_entry_t e_in)
{
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    int is_max = (int)sm->is_max;
    const uint32_t* hpids = mds_ix_hpids(st);
    uint32_t hsh = mds_lin_sh(st, 4u);
    uint32_t hepp = 1u << hsh;
    mds_ixh_hslot_t moves[36];
    uint32_t nm = 0u;
    mds_ixh_entry_t e = e_in;

    // Pin partition 0 ONCE for all top levels (0..hepp-1 = top 10 levels even for 10M+ items!)
    if (__builtin_expect(pos < hepp && sm->heap_parts > 0u, 1)) {
        uint32_t pid0 = hpids[0];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid0, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_ixh_entry_t* arr = (mds_ixh_entry_t*)pbase;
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
            mds_part_release_rw(st, pid0, (nm > 0u || has_e) ? 1 : 0);
            return mds_ix_map_update_batch(st, moves, nm);
        }
        mds_part_release_rw(st, pid0, nm > 0u ? 1 : 0);
        has_e = 1;
    }

    if (!has_e) {
        int rc = mds_ix_hget(st, pos, &e);
        if (rc != MDS_OK)
            return rc;
    }
    uint32_t hmask = hepp - 1u;
    mds_part_rc_t rrc;
    mds_part_rc_init(&rrc, st);
    int rc = MDS_OK;
    for (;;) {
        uint32_t l = (pos << 1) + 1u;
        if (l >= sz)
            break;
        uint32_t r = l + 1u;
        rc = mds_part_rc_pin(&rrc, hpids[l >> hsh]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&rrc);
            return rc;
        }
        mds_ixh_entry_t best_e = ((const mds_ixh_entry_t*)rrc.base)[l & hmask];
        uint32_t best = l;
        if (r < sz) {
            rc = mds_part_rc_pin(&rrc, hpids[r >> hsh]);
            if (rc != MDS_OK) {
                mds_part_rc_done(&rrc);
                return rc;
            }
            mds_ixh_entry_t re = ((const mds_ixh_entry_t*)rrc.base)[r & hmask];
            if (mds_ix_better(is_max, &re, &best_e)) {
                best = r;
                best_e = re;
            }
        }
        if (!mds_ix_better(is_max, &best_e, &e))
            break;
        mds_part_rc_done(&rrc);
        rc = mds_ix_hset(st, pos, &best_e);
        if (rc != MDS_OK)
            return rc;
        moves[nm++] = (mds_ixh_hslot_t) { best_e.id, pos };
        pos = best;
    }
    mds_part_rc_done(&rrc);
    if (nm > 0u || has_e) {
        rc = mds_ix_hset(st, pos, &e);
        if (rc != MDS_OK)
            return rc;
        moves[nm++] = (mds_ixh_hslot_t) { e.id, pos };
        return mds_ix_map_update_batch(st, moves, nm);
    }
    return MDS_OK;
}

static int mds_ix_sift_down(mds_store_t* st, uint32_t pos, uint32_t sz)
{
    mds_ixh_entry_t z = { 0u, 0u, 0.0 };
    return mds_ix_sift_down_entry(st, pos, sz, 0, z);
}

int mds_ixh_init(mds_store_t* st, int is_max, uint32_t init_cap)
{
    if (!st || init_cap > (1u << 29))
        return MDS_ERR_INVALID;
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if (sm->magic == MDS_IXH_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_IXH_MAGIC;
    sm->is_max = is_max ? 1u : 0u;
    sm->heap_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_ixh_entry_t);
    sm->hash_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_ixh_hslot_t);
    uint32_t hcap = 16u;
    while (hcap < init_cap * 2u)
        hcap <<= 1;
    int rc = mds_ix_rehash(st, hcap);
    if (rc != MDS_OK)
        return rc;
    if (init_cap > 0u) {
        rc = mds_ix_ensure_heap(st, init_cap);
        if (rc != MDS_OK)
            return rc;
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_ixh_push(mds_store_t* st, uint32_t id, double prio)
{
    if (!st || isnan(prio))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t pos = 0u;
    int found = 0;
    int rc = mds_ix_map_find(st, id, NULL, &pos, &found);
    if (rc != MDS_OK)
        return rc;
    if (found) {
        mds_ixh_entry_t old_e;
        rc = mds_ix_hget(st, pos, &old_e);
        if (rc != MDS_OK)
            return rc;
        if (old_e.prio == prio)
            return MDS_OK;
        mds_ixh_entry_t ne = { id, 0u, prio };
        rc = mds_ix_hset(st, pos, &ne);
        if (rc != MDS_OK)
            return rc;
        int is_max = (int)mds_ix_sm_const(st)->is_max;
        if (mds_ix_better(is_max, &ne, &old_e))
            rc = mds_ix_sift_up(st, pos);
        else
            rc = mds_ix_sift_down(st, pos, mds_ix_sm_const(st)->size);
        mds_store_mark_meta_dirty(st);
        return rc;
    }

    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if ((uint64_t)(sm->hash_used + sm->hash_tombs + 1u) * 10u >= (uint64_t)sm->hash_cap * 7u) {
        if (sm->hash_used * 2u >= sm->hash_cap && sm->hash_cap >= (1u << 30))
            return MDS_ERR_FULL;
        uint32_t nc = (sm->hash_used * 2u >= sm->hash_cap) ? (sm->hash_cap << 1) : sm->hash_cap;
        rc = mds_ix_rehash(st, nc);
        if (rc != MDS_OK)
            return rc;
        sm = mds_ix_sm(st);
    }
    uint32_t sz = sm->size;
    rc = mds_ix_ensure_heap(st, sz + 1u);
    if (rc != MDS_OK)
        return rc;
    mds_ixh_entry_t ne = { id, 0u, prio };
    rc = mds_ix_hset(st, sz, &ne);
    if (rc != MDS_OK)
        return rc;
    mds_ix_sm(st)->size = sz + 1u;
    uint32_t final_pos = sz;
    rc = mds_ix_sift_up_pos(st, sz, 0, &final_pos);
    if (rc == MDS_OK)
        rc = mds_ix_map_set_pos(st, id, final_pos);
    mds_store_mark_meta_dirty(st);
    return rc;
}

int mds_ixh_push_many(mds_store_t* st, const uint32_t* ids, const double* prios, size_t n)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    for (size_t i = 0; i < n; i++) {
        if (isnan(prios[i]))
            return MDS_ERR_INVALID;
    }
    for (size_t i = 0; i < n; i++) {
        int rc = mds_ixh_push(st, ids[i], prios[i]);
        if (rc != MDS_OK)
            return rc;
    }
    return MDS_OK;
}

int mds_ixh_update_many(mds_store_t* st, const uint32_t* ids, const double* prios, size_t n, uint32_t* out_changed)
{
    if (!st || !out_changed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_changed = 0u;
    for (size_t i = 0; i < n; i++) {
        if (isnan(prios[i]))
            return MDS_ERR_TYPE;
    }
    uint32_t ch = 0u;
    for (size_t i = 0; i < n; i++) {
        uint32_t pos = 0u;
        int found = 0;
        int rc = mds_ix_map_find(st, ids[i], NULL, &pos, &found);
        if (rc != MDS_OK)
            return rc;
        if (!found)
            continue;
        mds_ixh_entry_t old_e;
        rc = mds_ix_hget(st, pos, &old_e);
        if (rc != MDS_OK)
            return rc;
        if (old_e.prio == prios[i])
            continue;
        rc = mds_ixh_push(st, ids[i], prios[i]);
        if (rc != MDS_OK)
            return rc;
        ch++;
    }
    *out_changed = ch;
    return MDS_OK;
}

int mds_ixh_decrease_many(mds_store_t* st, const uint32_t* ids, const double* prios, size_t n, uint32_t* out_changed)
{
    if (!st || !out_changed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_changed = 0u;
    for (size_t i = 0; i < n; i++) {
        if (isnan(prios[i]))
            return MDS_ERR_TYPE;
    }
    int is_max = (int)mds_ix_sm_const(st)->is_max;
    uint32_t ch = 0u;
    for (size_t i = 0; i < n; i++) {
        uint32_t pos = 0u;
        int found = 0;
        int rc = mds_ix_map_find(st, ids[i], NULL, &pos, &found);
        if (rc != MDS_OK)
            return rc;
        if (found) {
            mds_ixh_entry_t old_e;
            rc = mds_ix_hget(st, pos, &old_e);
            if (rc != MDS_OK)
                return rc;
            int improves = is_max ? (prios[i] > old_e.prio) : (prios[i] < old_e.prio);
            if (!improves)
                continue;
        }
        rc = mds_ixh_push(st, ids[i], prios[i]);
        if (rc != MDS_OK)
            return rc;
        ch++;
    }
    *out_changed = ch;
    return MDS_OK;
}

int mds_ixh_priority(mds_store_t* st, uint32_t id, double* out_prio, int* out_found)
{
    *out_found = 0;
    uint32_t pos = 0u;
    int found = 0;
    int rc = mds_ix_map_find(st, id, NULL, &pos, &found);
    if (rc != MDS_OK || !found)
        return rc;
    mds_ixh_entry_t e;
    rc = mds_ix_hget(st, pos, &e);
    if (rc != MDS_OK)
        return rc;
    *out_prio = e.prio;
    *out_found = 1;
    return MDS_OK;
}

int mds_ixh_priority_many(mds_store_t* st, const uint32_t* ids, size_t n, double* out_prios)
{
    for (size_t i = 0; i < n; i++) {
        double p = 0.0;
        int found = 0;
        int rc = mds_ixh_priority(st, ids[i], &p, &found);
        if (rc != MDS_OK)
            return rc;
        out_prios[i] = found ? p : (double)NAN;
    }
    return MDS_OK;
}

int mds_ixh_has_many(mds_store_t* st, const uint32_t* ids, size_t n, uint8_t* out_has)
{
    for (size_t i = 0; i < n; i++) {
        int found = 0;
        int rc = mds_ix_map_find(st, ids[i], NULL, NULL, &found);
        if (rc != MDS_OK)
            return rc;
        out_has[i] = (uint8_t)found;
    }
    return MDS_OK;
}

int mds_ixh_del(mds_store_t* st, uint32_t id, int* out_existed)
{
    if (!st || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_existed = 0;
    uint32_t pos = 0u;
    int found = 0;
    int rc = mds_ix_map_find(st, id, NULL, &pos, &found);
    if (rc != MDS_OK || !found)
        return rc;

    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    uint32_t nsz = sm->size - 1u;
    rc = mds_ix_map_del(st, id);
    if (rc != MDS_OK)
        return rc;
    sm = mds_ix_sm(st);
    sm->size = nsz;
    if (pos < nsz) {
        mds_ixh_entry_t last;
        rc = mds_ix_hget(st, nsz, &last);
        if (rc != MDS_OK)
            return rc;
        if (pos == 0u) {
            rc = mds_ix_sift_down_entry(st, 0u, nsz, 1, last);
            if (rc != MDS_OK)
                return rc;
        } else {
            rc = mds_ix_hset(st, pos, &last);
            if (rc != MDS_OK)
                return rc;
            uint32_t npos = pos;
            rc = mds_ix_sift_up_pos(st, pos, 1, &npos);
            if (rc != MDS_OK)
                return rc;
            if (npos == pos) {
                rc = mds_ix_sift_down_entry(st, pos, nsz, 1, last);
                if (rc != MDS_OK)
                    return rc;
            }
        }
    }
    mds_store_mark_meta_dirty(st);
    *out_existed = 1;
    return MDS_OK;
}

int mds_ixh_del_many(mds_store_t* st, const uint32_t* ids, size_t n, uint32_t* out_removed)
{
    if (!st || !out_removed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t rem = 0u;
    for (size_t i = 0; i < n; i++) {
        int ex = 0;
        int rc = mds_ixh_del(st, ids[i], &ex);
        if (rc != MDS_OK)
            return rc;
        if (ex)
            rem++;
    }
    *out_removed = rem;
    return MDS_OK;
}

int mds_ixh_peek(mds_store_t* st, uint32_t* out_id, double* out_prio, int* out_ok)
{
    *out_ok = 0;
    if (mds_ix_sm_const(st)->size == 0u)
        return MDS_OK;
    mds_ixh_entry_t e;
    int rc = mds_ix_hget(st, 0u, &e);
    if (rc != MDS_OK)
        return rc;
    if (out_id)
        *out_id = e.id;
    if (out_prio)
        *out_prio = e.prio;
    *out_ok = 1;
    return MDS_OK;
}

int mds_ixh_pop(mds_store_t* st, uint32_t* out_id, double* out_prio, int* out_ok)
{
    *out_ok = 0;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_ixh_smeta_t* sm = mds_ix_sm(st);
    if (sm->size == 0u)
        return MDS_OK;
    mds_ixh_entry_t root;
    int rc = mds_ix_hget(st, 0u, &root);
    if (rc != MDS_OK)
        return rc;
    uint32_t nsz = sm->size - 1u;
    rc = mds_ix_map_del(st, root.id);
    if (rc != MDS_OK)
        return rc;
    mds_ix_sm(st)->size = nsz;
    if (nsz > 0u) {
        mds_ixh_entry_t last;
        rc = mds_ix_hget(st, nsz, &last);
        if (rc != MDS_OK)
            return rc;
        rc = mds_ix_sift_down_entry(st, 0u, nsz, 1, last);
        if (rc != MDS_OK)
            return rc;
    }
    mds_store_mark_meta_dirty(st);
    if (out_id)
        *out_id = root.id;
    if (out_prio)
        *out_prio = root.prio;
    *out_ok = 1;
    return MDS_OK;
}

int mds_ixh_pop_many(mds_store_t* st, size_t n, uint32_t** out_ids, double** out_prios, size_t* out_cnt)
{
    if (!st || !out_ids || !out_cnt)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ids = NULL;
    if (out_prios)
        *out_prios = NULL;
    *out_cnt = 0u;
    uint32_t sz = mds_ix_sm_const(st)->size;
    size_t take = n < sz ? n : sz;
    if (take == 0u)
        return MDS_OK;
    uint32_t* ids = (uint32_t*)malloc(take * sizeof(uint32_t));
    double* prios = out_prios ? (double*)malloc(take * sizeof(double)) : NULL;
    if (!ids || (out_prios && !prios)) {
        free(ids);
        free(prios);
        return MDS_ERR_OOM;
    }
    size_t got = 0u;
    for (size_t i = 0; i < take; i++) {
        uint32_t id = 0u;
        double pr = 0.0;
        int ok = 0;
        int rc = mds_ixh_pop(st, &id, &pr, &ok);
        if (rc != MDS_OK) {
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
    return MDS_OK;
}

int mds_ixh_pop_until(mds_store_t* st, double limit, size_t max_n, uint32_t** out_ids, size_t* out_cnt)
{
    if (!st || !out_ids || !out_cnt)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_ids = NULL;
    *out_cnt = 0u;
    if (isnan(limit))
        return MDS_OK;
    int is_max = (int)mds_ix_sm_const(st)->is_max;
    uint32_t* ids = NULL;
    size_t n = 0u, cap = 0u;
    while (n < max_n) {
        uint32_t id = 0u;
        double pr = 0.0;
        int ok = 0;
        int rc = mds_ixh_peek(st, &id, &pr, &ok);
        if (rc != MDS_OK) {
            free(ids);
            return rc;
        }
        if (!ok || (is_max ? (pr < limit) : (pr > limit)))
            break;
        rc = mds_ixh_pop(st, &id, &pr, &ok);
        if (rc != MDS_OK) {
            free(ids);
            return rc;
        }
        if (n == cap) {
            size_t nc = cap ? (cap << 1) : 32u;
            uint32_t* ni = ids ? (uint32_t*)realloc(ids, nc * sizeof(uint32_t))
                               : (uint32_t*)malloc(nc * sizeof(uint32_t));
            if (!ni) {
                free(ids);
                return MDS_ERR_OOM;
            }
            ids = ni;
            cap = nc;
        }
        ids[n++] = id;
    }
    *out_ids = ids;
    *out_cnt = n;
    return MDS_OK;
}

int mds_ixh_entries(mds_store_t* st, mds_ixh_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    const mds_ixh_smeta_t* sm = mds_ix_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    mds_ixh_entry_t* arr = (mds_ixh_entry_t*)malloc((size_t)sm->size * sizeof(mds_ixh_entry_t));
    if (!arr)
        return MDS_ERR_OOM;
    const uint32_t* hpids = mds_ix_hpids(st);
    uint32_t hepp = sm->heap_epp;
    size_t copied = 0u;
    for (uint32_t p = 0; p < sm->heap_parts && copied < sm->size; p++) {
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, hpids[p], &pbase);
        if (rc != MDS_OK) {
            free(arr);
            return rc;
        }
        size_t take = (size_t)sm->size - copied;
        if (take > hepp)
            take = hepp;
        memcpy(arr + copied, pbase, take * sizeof(mds_ixh_entry_t));
        mds_part_release_ro(st, hpids[p]);
        copied += take;
    }
    *out_items = arr;
    *out_n = (size_t)sm->size;
    return MDS_OK;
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

int mds_ixh_top_n(mds_store_t* st, size_t k, uint32_t** out_ids, size_t* out_cnt)
{
    *out_ids = NULL;
    *out_cnt = 0u;
    if (k == 0u)
        return MDS_OK;
    mds_ixh_entry_t* all = NULL;
    size_t n = 0u;
    int rc = mds_ixh_entries(st, &all, &n);
    if (rc != MDS_OK || n == 0u) {
        free(all);
        return rc;
    }
    int is_max = (int)mds_ix_sm_const(st)->is_max;
    qsort(all, n, sizeof(mds_ixh_entry_t), is_max ? mds_ix_cmp_max : mds_ix_cmp_min);
    size_t take = k < n ? k : n;
    uint32_t* ids = (uint32_t*)malloc(take * sizeof(uint32_t));
    if (!ids) {
        free(all);
        return MDS_ERR_OOM;
    }
    for (size_t i = 0; i < take; i++)
        ids[i] = all[i].id;
    free(all);
    *out_ids = ids;
    *out_cnt = take;
    return MDS_OK;
}

int mds_ixh_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    int is_max = (int)mds_ix_sm_const(st)->is_max;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_ix_sm(st), 0, sizeof(mds_ixh_smeta_t));
    return mds_ixh_init(st, is_max, 0u);
}
