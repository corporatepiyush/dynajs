#include "mds-trie.h"

#include <stdlib.h>

#define MDS_TR_RT_MAGIC 0x4D445449u
#define MDS_TR_HDR_OFF 64u
#define MDS_TR_FLAG_LIVE 1u

// Meta-resident idx.mds header: 256-way root table (0 partition touches on byte-0 miss!) + part_ids[]
typedef struct {
    uint32_t magic;
    uint32_t num_parts;
    uint32_t part_cap;
    uint32_t flags;
    uint32_t root256[256];
} mds_tr_rt_hdr_t;

_Static_assert(sizeof(mds_tr_rt_hdr_t) == 1040, "mds_tr_rt_hdr_t must be 1040 bytes");

typedef struct {
    mds_tr_rt_hdr_t* hdr;
    uint32_t* part_ids;
    size_t total_bytes;
} mds_tr_rt_t;

static inline mds_trie_smeta_t* mds_tr_sm(tr_store_t* st)
{
    return (mds_trie_smeta_t*)tr_store_smeta(st);
}

static inline const mds_trie_smeta_t* mds_tr_sm_const(const tr_store_t* st)
{
    return (const mds_trie_smeta_t*)tr_store_smeta_const(st);
}

static inline uint32_t mds_tr_expected_npp(const tr_store_t* st)
{
    uint32_t psize = tr_store_part_size(st);
    return (psize > MDS_TR_HDR_OFF) ? ((psize - MDS_TR_HDR_OFF) / (uint32_t)sizeof(mds_trie_node_t)) : 0u;
}

static inline tr_dpart_hdr_t* mds_tr_dhdr(void* pbase)
{
    return (tr_dpart_hdr_t*)pbase;
}

static inline const tr_dpart_hdr_t* mds_tr_dhdr_const(const void* pbase)
{
    return (const tr_dpart_hdr_t*)pbase;
}

static inline mds_trie_node_t* mds_tr_nodes_ptr(void* pbase)
{
    return (mds_trie_node_t*)(void*)((uint8_t*)pbase + MDS_TR_HDR_OFF);
}

static inline const mds_trie_node_t* mds_tr_nodes_const(const void* pbase)
{
    return (const mds_trie_node_t*)(const void*)((const uint8_t*)pbase + MDS_TR_HDR_OFF);
}

static void mds_tr_init_dpart(tr_store_t* st, uint32_t pid, void* pbase, uint32_t used_bytes)
{
    tr_dpart_hdr_t* dh = mds_tr_dhdr(pbase);
    memset(dh, 0, sizeof(*dh));
    dh->magic = TR_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = tr_store_hdr_const(st)->ds_kind;
    dh->used_bytes = used_bytes;
    tr_part_set_used(st, pid, used_bytes);
}

static int mds_tr_dpart_valid(const tr_store_t* st, uint32_t pid, const void* pbase)
{
    const tr_dpart_hdr_t* dh = mds_tr_dhdr_const(pbase);
    uint32_t psize = tr_store_part_size(st);
    uint32_t kind = tr_store_hdr_const(st)->ds_kind;
    return dh->magic == TR_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == kind
        && dh->used_bytes >= MDS_TR_HDR_OFF && dh->used_bytes <= psize;
}

static inline void mds_tr_release_val(tr_store_t* st, tr_dval_t v)
{
    if (!tr_dval_is_ref(v))
        return;
    uint32_t bpid = tr_dval_ref_part(v);
    tr_dval_release(st, v);
    mds_trie_smeta_t* sm = mds_tr_sm(st);
    if (sm->active_blob_part == bpid) {
        const tr_part_entry_t* pe = tr_store_part_entry_const(st, bpid);
        if (!pe || (pe->flags & TR_PART_FREE) != 0u)
            sm->active_blob_part = TR_INVALID_ID;
    }
}

static inline int mds_tr_rt_bind(void* base, size_t rlen, mds_tr_rt_t* out)
{
    if (__builtin_expect(!base || rlen < sizeof(mds_tr_rt_hdr_t), 0))
        return TR_ERR_CORRUPT;
    mds_tr_rt_hdr_t* h = (mds_tr_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_TR_RT_MAGIC || h->flags != 0u
            || h->part_cap > (1u << 24) || h->num_parts > h->part_cap, 0))
        return TR_ERR_CORRUPT;
    size_t tot = sizeof(mds_tr_rt_hdr_t) + (size_t)h->part_cap * sizeof(uint32_t);
    if (__builtin_expect(tot > rlen, 0))
        return TR_ERR_CORRUPT;
    out->hdr = h;
    out->part_ids = (uint32_t*)(void*)((uint8_t*)base + sizeof(mds_tr_rt_hdr_t));
    out->total_bytes = tot;
    return TR_OK;
}

static inline int mds_tr_rt_get(tr_store_t* st, mds_tr_rt_t* out)
{
    size_t rlen = 0u;
    void* base = tr_store_routing_ptr(st, &rlen);
    return mds_tr_rt_bind(base, rlen, out);
}

static inline int mds_tr_rt_get_const(const tr_store_t* st, mds_tr_rt_t* out)
{
    size_t rlen = 0u;
    const void* base = tr_store_routing_ptr_const(st, &rlen);
    return mds_tr_rt_bind((void*)(uintptr_t)base, rlen, out);
}

static int mds_tr_rt_ensure(tr_store_t* st, uint32_t min_parts)
{
    mds_tr_rt_t cur;
    int rc = mds_tr_rt_get(st, &cur);
    if (rc != TR_OK)
        return rc;
    if (min_parts <= cur.hdr->part_cap)
        return TR_OK;
    uint32_t ncap = cur.hdr->part_cap ? cur.hdr->part_cap : 4u;
    while (ncap < min_parts) {
        if (ncap >= (1u << 24))
            return TR_ERR_FULL;
        ncap <<= 1;
    }
    size_t nbytes = sizeof(mds_tr_rt_hdr_t) + (size_t)ncap * sizeof(uint32_t);
    uint8_t* snap = (uint8_t*)malloc(cur.total_bytes);
    if (!snap)
        return TR_ERR_OOM;
    memcpy(snap, cur.hdr, cur.total_bytes);
    rc = tr_store_routing_resize(st, nbytes);
    if (rc != TR_OK) {
        free(snap);
        return rc;
    }
    void* nbase = tr_store_routing_ptr(st, NULL);
    memcpy(nbase, snap, cur.total_bytes);
    memset((uint8_t*)nbase + cur.total_bytes, 0, nbytes - cur.total_bytes);
    free(snap);
    mds_tr_rt_hdr_t* nh = (mds_tr_rt_hdr_t*)nbase;
    nh->part_cap = ncap;
    tr_store_mark_routing_dirty(st, 0u, nbytes);
    return TR_OK;
}

static inline void mds_tr_loc(uint32_t nid, uint32_t npp, uint64_t inv, uint32_t* out_pi, uint32_t* out_off)
{
    uint32_t pi = tr_fastdiv32_q(nid, npp, inv);
    *out_pi = pi;
    *out_off = nid - pi * npp;
}

static inline int mds_tr_rc_read(tr_part_rc_t* rc, const uint32_t* pids, uint32_t num_parts,
    uint32_t node_count, uint32_t npp, uint64_t inv, uint32_t nid, mds_trie_node_t* out)
{
    if (__builtin_expect(nid >= node_count || npp == 0u, 0))
        return TR_ERR_CORRUPT;
    uint32_t pi = 0u, off = 0u;
    mds_tr_loc(nid, npp, inv, &pi, &off);
    if (__builtin_expect(pi >= num_parts, 0))
        return TR_ERR_CORRUPT;
    int err = tr_part_rc_pin(rc, pids[pi]);
    if (__builtin_expect(err != TR_OK, 0))
        return err;
    *out = mds_tr_nodes_const(rc->base)[off];
    return TR_OK;
}

static int mds_tr_read(tr_store_t* st, uint32_t nid, mds_trie_node_t* out)
{
    const mds_trie_smeta_t* sm = mds_tr_sm_const(st);
    uint32_t npp = sm->nodes_per_part;
    if (__builtin_expect(nid >= sm->node_count || npp == 0u, 0))
        return TR_ERR_CORRUPT;
    uint32_t pi = 0u, off = 0u;
    mds_tr_loc(nid, npp, tr_fastdiv32_inv(npp), &pi, &off);
    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get_const(st, &rt);
    if (rc != TR_OK || pi >= rt.hdr->num_parts)
        return TR_ERR_CORRUPT;
    uint32_t pid = rt.part_ids[pi];
    const void* pbase = NULL;
    rc = tr_part_acquire_ro(st, pid, &pbase);
    if (rc != TR_OK)
        return rc;
    *out = mds_tr_nodes_const(pbase)[off];
    tr_part_release_ro(st, pid);
    return TR_OK;
}

static int mds_tr_write(tr_store_t* st, uint32_t nid, const mds_trie_node_t* in)
{
    const mds_trie_smeta_t* sm = mds_tr_sm_const(st);
    uint32_t npp = sm->nodes_per_part;
    if (__builtin_expect(nid >= sm->node_count || npp == 0u, 0))
        return TR_ERR_CORRUPT;
    uint32_t pi = 0u, off = 0u;
    mds_tr_loc(nid, npp, tr_fastdiv32_inv(npp), &pi, &off);
    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get_const(st, &rt);
    if (rc != TR_OK || pi >= rt.hdr->num_parts)
        return TR_ERR_CORRUPT;
    uint32_t pid = rt.part_ids[pi];
    void* pbase = NULL;
    rc = tr_part_acquire_rw(st, pid, &pbase);
    if (rc != TR_OK)
        return rc;
    mds_tr_nodes_ptr(pbase)[off] = *in;
    uint32_t end_b = MDS_TR_HDR_OFF + (off + 1u) * (uint32_t)sizeof(mds_trie_node_t);
    tr_dpart_hdr_t* dh = mds_tr_dhdr(pbase);
    if (end_b > dh->used_bytes) {
        dh->used_bytes = end_b;
        tr_part_set_used(st, pid, end_b);
    }
    tr_part_release_rw(st, pid, 1);
    return TR_OK;
}

static int mds_tr_alloc_node(tr_store_t* st, const mds_trie_node_t* init_nd, uint32_t* out_nid)
{
    mds_trie_smeta_t* sm = mds_tr_sm(st);
    if (sm->free_head != TR_INVALID_ID) {
        uint32_t nid = sm->free_head;
        if (nid >= sm->node_count)
            return TR_ERR_CORRUPT;
        mds_trie_node_t old;
        int rc = mds_tr_read(st, nid, &old);
        if (rc != TR_OK)
            return rc;
        if ((old.flags & MDS_TR_FLAG_LIVE) != 0u || old.next_sibling == nid
            || (old.next_sibling != TR_INVALID_ID && old.next_sibling >= sm->node_count))
            return TR_ERR_CORRUPT;
        sm = mds_tr_sm(st);
        sm->free_head = old.next_sibling;
        rc = mds_tr_write(st, nid, init_nd);
        if (rc != TR_OK) {
            mds_tr_sm(st)->free_head = nid;
            return rc;
        }
        tr_store_mark_meta_dirty(st);
        *out_nid = nid;
        return TR_OK;
    }

    uint32_t nid = sm->node_count;
    uint32_t npp = sm->nodes_per_part;
    if (nid == UINT32_MAX || npp == 0u)
        return TR_ERR_FULL;
    uint32_t pslot = nid / npp;
    if (pslot >= sm->num_parts) {
        uint32_t new_np = sm->num_parts + 1u;
        int rc = mds_tr_rt_ensure(st, new_np);
        if (rc != TR_OK)
            return rc;
        uint32_t pid = TR_INVALID_ID;
        rc = tr_part_alloc(st, TR_PART_ACTIVE, &pid);
        if (rc != TR_OK)
            return rc;
        if (mds_tr_sm(st)->active_blob_part == pid)
            mds_tr_sm(st)->active_blob_part = TR_INVALID_ID;
        void* pbase = NULL;
        rc = tr_part_acquire_rw(st, pid, &pbase);
        if (rc != TR_OK) {
            (void)tr_part_free(st, pid);
            return rc;
        }
        // Only touch 64B header; never memset(psize) so 64 MiB partitions stay demand-paged
        mds_tr_init_dpart(st, pid, pbase, MDS_TR_HDR_OFF);
        tr_part_release_rw(st, pid, 1);

        mds_tr_rt_t rt;
        rc = mds_tr_rt_get(st, &rt);
        if (rc != TR_OK) {
            (void)tr_part_free(st, pid);
            return rc;
        }
        rt.part_ids[pslot] = pid;
        rt.hdr->num_parts = new_np;
        tr_store_mark_routing_dirty(st, 0u, sizeof(mds_tr_rt_hdr_t) + (size_t)new_np * sizeof(uint32_t));
        sm = mds_tr_sm(st);
        sm->num_parts = new_np;
    }
    sm = mds_tr_sm(st);
    sm->node_count = nid + 1u;
    int rc = mds_tr_write(st, nid, init_nd);
    if (rc != TR_OK) {
        mds_tr_sm(st)->node_count = nid;
        return rc;
    }
    tr_store_mark_meta_dirty(st);
    *out_nid = nid;
    return TR_OK;
}

static void mds_tr_free_node(tr_store_t* st, uint32_t nid)
{
    mds_trie_smeta_t* sm = mds_tr_sm(st);
    mds_trie_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.first_child = TR_INVALID_ID;
    nd.next_sibling = sm->free_head;
    if (mds_tr_write(st, nid, &nd) == TR_OK) {
        sm->free_head = nid;
        tr_store_mark_meta_dirty(st);
    }
}

static inline void mds_tr_set_root256(tr_store_t* st, uint8_t b, uint32_t nid)
{
    mds_tr_rt_t rt;
    if (mds_tr_rt_get(st, &rt) == TR_OK) {
        rt.hdr->root256[b] = nid;
        tr_store_mark_routing_dirty(st, offsetof(mds_tr_rt_hdr_t, root256) + (size_t)b * sizeof(uint32_t),
            sizeof(uint32_t));
    }
}

static int mds_tr_find_child_rc(tr_part_rc_t* rc, const uint32_t* pids, uint32_t num_parts,
    uint32_t node_count, uint32_t npp, uint64_t inv, uint32_t first_child, uint8_t ch,
    uint32_t* out_cid, mds_trie_node_t* out_nd)
{
    *out_cid = TR_INVALID_ID;
    uint32_t cur = first_child;
    for (uint32_t steps = 0u; cur != TR_INVALID_ID; steps++) {
        if (__builtin_expect(steps >= node_count, 0))
            return TR_ERR_CORRUPT;
        mds_trie_node_t c;
        int err = mds_tr_rc_read(rc, pids, num_parts, node_count, npp, inv, cur, &c);
        if (err != TR_OK)
            return err;
        if (__builtin_expect(c.pfx_len == 0u || c.pfx_len > MDS_TRIE_EDGE_MAX, 0))
            return TR_ERR_CORRUPT;
        if (c.pfx[0] == ch) {
            *out_cid = cur;
            if (out_nd)
                *out_nd = c;
            return TR_OK;
        }
        if (c.pfx[0] > ch)
            return TR_OK;
        cur = c.next_sibling;
    }
    return TR_OK;
}

int mds_trie_init(tr_store_t* st, uint32_t key_mode)
{
    if (!st)
        return TR_ERR_INVALID;
    mds_trie_smeta_t* sm = mds_tr_sm(st);
    if (sm->magic == MDS_TRIE_MAGIC)
        return TR_OK;
    if (tr_store_is_readonly(st))
        return TR_ERR_RDONLY;

    uint32_t npp = mds_tr_expected_npp(st);
    if (npp == 0u)
        return TR_ERR_INVALID;

    size_t rbytes = sizeof(mds_tr_rt_hdr_t) + 4u * sizeof(uint32_t);
    int rc = tr_store_routing_resize(st, rbytes);
    if (rc != TR_OK)
        return rc;
    void* rbase = tr_store_routing_ptr(st, NULL);
    memset(rbase, 0, rbytes);
    mds_tr_rt_hdr_t* rh = (mds_tr_rt_hdr_t*)rbase;
    rh->magic = MDS_TR_RT_MAGIC;
    rh->num_parts = 0u;
    rh->part_cap = 4u;
    for (uint32_t i = 0u; i < 256u; i++)
        rh->root256[i] = TR_INVALID_ID;
    tr_store_mark_routing_dirty(st, 0u, rbytes);

    sm = mds_tr_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_TRIE_MAGIC;
    sm->key_mode = key_mode;
    sm->root_id = TR_INVALID_ID;
    sm->cidr_root_id = TR_INVALID_ID;
    sm->node_count = 0u;
    sm->free_head = TR_INVALID_ID;
    sm->nodes_per_part = npp;
    sm->num_parts = 0u;
    sm->active_blob_part = TR_INVALID_ID;
    sm->size = 0u;

    mds_trie_node_t root_nd;
    memset(&root_nd, 0, sizeof(root_nd));
    root_nd.first_child = TR_INVALID_ID;
    root_nd.next_sibling = TR_INVALID_ID;
    root_nd.flags = MDS_TR_FLAG_LIVE;
    root_nd.val = tr_dval_undef();

    uint32_t r0 = TR_INVALID_ID, r1 = TR_INVALID_ID;
    rc = mds_tr_alloc_node(st, &root_nd, &r0);
    if (rc == TR_OK)
        rc = mds_tr_alloc_node(st, &root_nd, &r1);
    if (rc != TR_OK)
        return rc;
    sm = mds_tr_sm(st);
    sm->root_id = r0;
    sm->cidr_root_id = r1;
    tr_store_mark_meta_dirty(st);
    return TR_OK;
}

int mds_trie_validate_open(tr_store_t* st)
{
    if (!st)
        return TR_ERR_CORRUPT;
    const mds_trie_smeta_t* sm = mds_tr_sm_const(st);
    uint32_t exp_npp = mds_tr_expected_npp(st);
    if (sm->magic != MDS_TRIE_MAGIC || sm->key_mode > 1u || exp_npp == 0u || sm->nodes_per_part != exp_npp)
        return TR_ERR_CORRUPT;
    if (sm->node_count < 2u || sm->root_id >= sm->node_count || sm->cidr_root_id >= sm->node_count
        || sm->root_id == sm->cidr_root_id)
        return TR_ERR_CORRUPT;
    if ((uint64_t)sm->node_count > (uint64_t)sm->num_parts * (uint64_t)sm->nodes_per_part)
        return TR_ERR_CORRUPT;
    if (sm->free_head != TR_INVALID_ID && sm->free_head >= sm->node_count)
        return TR_ERR_CORRUPT;

    mds_tr_rt_t rt;
    if (mds_tr_rt_get_const(st, &rt) != TR_OK || rt.hdr->num_parts != sm->num_parts)
        return TR_ERR_CORRUPT;
    for (uint32_t b = 0u; b < 256u; b++) {
        uint32_t cid = rt.hdr->root256[b];
        if (cid != TR_INVALID_ID && cid >= sm->node_count)
            return TR_ERR_CORRUPT;
    }

    uint32_t pcnt = tr_store_part_count(st);
    if (sm->active_blob_part != TR_INVALID_ID && sm->active_blob_part >= pcnt)
        return TR_ERR_CORRUPT;
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return TR_ERR_OOM;
    if (sm->active_blob_part != TR_INVALID_ID) {
        const tr_part_entry_t* bpe = tr_store_part_entry_const(st, sm->active_blob_part);
        if (bpe && (bpe->flags & TR_PART_FREE) == 0u)
            seen[sm->active_blob_part] = 1u;
    }

    for (uint32_t i = 0u; i < sm->num_parts; i++) {
        uint32_t pid = rt.part_ids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return TR_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const tr_part_entry_t* pe = tr_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & TR_PART_FREE) != 0u) {
            free(seen);
            return TR_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = tr_part_acquire_ro(st, pid, &pbase);
        if (rc != TR_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_tr_dpart_valid(st, pid, pbase);
        tr_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return TR_ERR_CORRUPT;
        }
    }
    free(seen);

    for (uint32_t b = 0u; b < 256u; b++) {
        uint32_t cid = rt.hdr->root256[b];
        if (cid == TR_INVALID_ID)
            continue;
        if (cid == sm->root_id || cid == sm->cidr_root_id)
            return TR_ERR_CORRUPT;
        for (uint32_t j = 0u; j < b; j++) {
            if (rt.hdr->root256[j] == cid)
                return TR_ERR_CORRUPT;
        }
        mds_trie_node_t nd;
        int rc = mds_tr_read(st, cid, &nd);
        if (rc != TR_OK)
            return rc;
        if (nd.pfx_len == 0u || nd.pfx_len > MDS_TRIE_EDGE_MAX || nd.pfx[0] != (uint8_t)b)
            return TR_ERR_CORRUPT;
    }
    return TR_OK;
}

uint64_t mds_trie_size(const tr_store_t* st)
{
    return st ? mds_tr_sm_const(st)->size : 0u;
}

uint32_t* mds_trie_blob_part_ptr(tr_store_t* st)
{
    return &mds_tr_sm(st)->active_blob_part;
}

static int mds_tr_alloc_chain(tr_store_t* st, const uint8_t* bytes, size_t len, tr_dval_t val, uint32_t* out_head)
{
    if (len == 0u)
        return TR_ERR_INVALID;
    size_t n_nodes = (len + MDS_TRIE_EDGE_MAX - 1u) / MDS_TRIE_EDGE_MAX;
    uint32_t sids[16];
    sids[0] = TR_INVALID_ID;
    uint32_t* hids = NULL;
    uint32_t* ids = sids;
    if (n_nodes > 16u) {
        hids = (uint32_t*)malloc(n_nodes * sizeof(uint32_t));
        if (!hids)
            return TR_ERR_OOM;
        hids[0] = TR_INVALID_ID;
        ids = hids;
    }

    int rc = TR_OK;
    size_t created = 0u;
    for (size_t i = n_nodes; i-- > 0u;) {
        size_t start = i * MDS_TRIE_EDGE_MAX;
        size_t chunk = len - start;
        if (chunk > MDS_TRIE_EDGE_MAX)
            chunk = MDS_TRIE_EDGE_MAX;
        int is_leaf = (i + 1u == n_nodes);
        mds_trie_node_t nd;
        memset(&nd, 0, sizeof(nd));
        nd.first_child = is_leaf ? TR_INVALID_ID : ids[i + 1u];
        nd.next_sibling = TR_INVALID_ID;
        nd.sub_count = 1u;
        nd.pfx_len = (uint8_t)chunk;
        nd.has_val = is_leaf ? 1u : 0u;
        nd.flags = MDS_TR_FLAG_LIVE;
        tr_copy_small_le16(nd.pfx, bytes + start, chunk);
        nd.val = is_leaf ? val : tr_dval_undef();
        uint32_t nid = TR_INVALID_ID;
        rc = mds_tr_alloc_node(st, &nd, &nid);
        if (rc != TR_OK) {
            for (size_t k = i + 1u; k < n_nodes; k++)
                mds_tr_free_node(st, ids[k]);
            free(hids);
            return rc;
        }
        ids[i] = nid;
        created++;
    }
    (void)created;
    *out_head = ids[0];
    free(hids);
    return TR_OK;
}

static int mds_tr_link_child_sorted(tr_store_t* st, uint32_t parent_id, uint32_t child_id, uint8_t first_byte)
{
    mds_trie_node_t p;
    int rc = mds_tr_read(st, parent_id, &p);
    if (rc != TR_OK)
        return rc;
    uint32_t max_steps = mds_tr_sm_const(st)->node_count;
    uint32_t prev = TR_INVALID_ID;
    uint32_t cur = p.first_child;
    for (uint32_t steps = 0u; cur != TR_INVALID_ID; steps++) {
        if (steps >= max_steps)
            return TR_ERR_CORRUPT;
        mds_trie_node_t c;
        rc = mds_tr_read(st, cur, &c);
        if (rc != TR_OK)
            return rc;
        if (c.pfx_len == 0u)
            return TR_ERR_CORRUPT;
        if (c.pfx[0] > first_byte)
            break;
        prev = cur;
        cur = c.next_sibling;
    }

    mds_trie_node_t ch;
    rc = mds_tr_read(st, child_id, &ch);
    if (rc != TR_OK)
        return rc;
    ch.next_sibling = cur;
    rc = mds_tr_write(st, child_id, &ch);
    if (rc != TR_OK)
        return rc;

    if (prev == TR_INVALID_ID) {
        p.first_child = child_id;
        return mds_tr_write(st, parent_id, &p);
    }
    mds_trie_node_t pr;
    rc = mds_tr_read(st, prev, &pr);
    if (rc != TR_OK)
        return rc;
    pr.next_sibling = child_id;
    return mds_tr_write(st, prev, &pr);
}

static int mds_tr_inc_path(tr_store_t* st, const uint32_t* path, size_t plen)
{
    for (size_t i = 0u; i < plen; i++) {
        mds_trie_node_t nd;
        int rc = mds_tr_read(st, path[i], &nd);
        if (rc != TR_OK)
            return rc;
        nd.sub_count++;
        rc = mds_tr_write(st, path[i], &nd);
        if (rc != TR_OK)
            return rc;
    }
    return TR_OK;
}

int mds_trie_set(tr_store_t* st, int use_cidr, const uint8_t* key, size_t len, tr_dval_t val)
{
    if (!st || (!key && len > 0u))
        return TR_ERR_INVALID;
    if (tr_store_is_readonly(st))
        return TR_ERR_RDONLY;

    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get(st, &rt);
    if (rc != TR_OK)
        return rc;
    const mds_trie_smeta_t* smc = mds_tr_sm_const(st);
    uint32_t root = use_cidr ? smc->cidr_root_id : smc->root_id;

    if (len == 0u) {
        mds_trie_node_t rnd;
        rc = mds_tr_read(st, root, &rnd);
        if (rc != TR_OK)
            return rc;
        int is_new = !rnd.has_val;
        tr_dval_t old_val = rnd.val;
        rnd.has_val = 1u;
        rnd.val = val;
        if (is_new)
            rnd.sub_count++;
        rc = mds_tr_write(st, root, &rnd);
        if (rc != TR_OK)
            return rc;
        if (!is_new && (old_val.lo != val.lo || old_val.hi != val.hi))
            mds_tr_release_val(st, old_val);
        if (is_new) {
            mds_tr_sm(st)->size++;
            tr_store_mark_meta_dirty(st);
        }
        return TR_OK;
    }

    uint32_t spath[256];
    uint32_t* hpath = NULL;
    uint32_t* path = spath;
    size_t pcap = 256u;
    size_t plen = 0u;
    path[plen++] = root;

    uint32_t parent = root;
    size_t pos = 0u;
    uint32_t npp = smc->nodes_per_part;
    uint64_t inv = tr_fastdiv32_inv(npp);

    for (;;) {
        smc = mds_tr_sm_const(st);
        rc = mds_tr_rt_get(st, &rt);
        if (rc != TR_OK) {
            free(hpath);
            return rc;
        }
        uint32_t cid = TR_INVALID_ID;
        mds_trie_node_t cnd;
        if (!use_cidr && parent == root) {
            cid = rt.hdr->root256[key[0]];
            if (cid != TR_INVALID_ID) {
                rc = mds_tr_read(st, cid, &cnd);
                if (rc != TR_OK) {
                    free(hpath);
                    return rc;
                }
            }
        } else {
            mds_trie_node_t pnd;
            rc = mds_tr_read(st, parent, &pnd);
            if (rc != TR_OK) {
                free(hpath);
                return rc;
            }
            tr_part_rc_t prc;
            tr_part_rc_init(&prc, st);
            rc = mds_tr_find_child_rc(&prc, rt.part_ids, smc->num_parts, smc->node_count, npp, inv,
                pnd.first_child, key[pos], &cid, &cnd);
            tr_part_rc_done(&prc);
            if (rc != TR_OK) {
                free(hpath);
                return rc;
            }
        }

        if (cid == TR_INVALID_ID) {
            uint32_t chain_head = TR_INVALID_ID;
            rc = mds_tr_alloc_chain(st, key + pos, len - pos, val, &chain_head);
            if (rc != TR_OK) {
                free(hpath);
                return rc;
            }
            if (!use_cidr && parent == root) {
                mds_tr_set_root256(st, key[0], chain_head);
            } else {
                rc = mds_tr_link_child_sorted(st, parent, chain_head, key[pos]);
                if (rc != TR_OK) {
                    mds_tr_free_node(st, chain_head);
                    free(hpath);
                    return rc;
                }
            }
            rc = mds_tr_inc_path(st, path, plen);
            free(hpath);
            if (rc != TR_OK)
                return rc;
            mds_tr_sm(st)->size++;
            tr_store_mark_meta_dirty(st);
            return TR_OK;
        }

        if (cnd.pfx_len == 0u || cnd.pfx_len > MDS_TRIE_EDGE_MAX || cnd.pfx[0] != key[pos]) {
            free(hpath);
            return TR_ERR_CORRUPT;
        }
        size_t rem = len - pos;
        size_t max_lcp = (rem < (size_t)cnd.pfx_len) ? rem : (size_t)cnd.pfx_len;
        size_t lcp = 1u;
        while (lcp < max_lcp && cnd.pfx[lcp] == key[pos + lcp])
            lcp++;

        if (lcp == (size_t)cnd.pfx_len) {
            pos += lcp;
            if (pos == len) {
                int is_new = !cnd.has_val;
                tr_dval_t old_val = cnd.val;
                cnd.has_val = 1u;
                cnd.val = val;
                if (is_new)
                    cnd.sub_count++;
                rc = mds_tr_write(st, cid, &cnd);
                if (rc != TR_OK) {
                    free(hpath);
                    return rc;
                }
                if (!is_new && (old_val.lo != val.lo || old_val.hi != val.hi))
                    mds_tr_release_val(st, old_val);
                if (is_new) {
                    rc = mds_tr_inc_path(st, path, plen);
                    free(hpath);
                    if (rc != TR_OK)
                        return rc;
                    mds_tr_sm(st)->size++;
                    tr_store_mark_meta_dirty(st);
                    return TR_OK;
                }
                free(hpath);
                return TR_OK;
            }
            if (plen == pcap) {
                size_t nc = pcap << 1;
                uint32_t* np = hpath ? (uint32_t*)realloc(hpath, nc * sizeof(uint32_t))
                                     : (uint32_t*)malloc(nc * sizeof(uint32_t));
                if (!np) {
                    free(hpath);
                    return TR_ERR_OOM;
                }
                if (!hpath)
                    memcpy(np, spath, plen * sizeof(uint32_t));
                hpath = np;
                path = np;
                pcap = nc;
            }
            path[plen++] = cid;
            parent = cid;
            continue;
        }

        // Edge split at lcp < cnd.pfx_len: keep cid in place (zero parent/root256 relink!)
        mds_trie_node_t suf;
        memset(&suf, 0, sizeof(suf));
        suf.first_child = cnd.first_child;
        suf.next_sibling = TR_INVALID_ID;
        suf.sub_count = cnd.sub_count;
        suf.pfx_len = (uint8_t)(cnd.pfx_len - (uint8_t)lcp);
        suf.has_val = cnd.has_val;
        suf.flags = MDS_TR_FLAG_LIVE;
        tr_copy_small_le16(suf.pfx, cnd.pfx + lcp, suf.pfx_len);
        suf.val = cnd.val;

        uint32_t suf_id = TR_INVALID_ID;
        rc = mds_tr_alloc_node(st, &suf, &suf_id);
        if (rc != TR_OK) {
            free(hpath);
            return rc;
        }

        pos += lcp;
        if (pos == len) {
            cnd.pfx_len = (uint8_t)lcp;
            cnd.first_child = suf_id;
            cnd.has_val = 1u;
            cnd.val = val;
            cnd.sub_count++;
            rc = mds_tr_write(st, cid, &cnd);
            if (rc != TR_OK) {
                mds_tr_free_node(st, suf_id);
                free(hpath);
                return rc;
            }
        } else {
            uint32_t br_head = TR_INVALID_ID;
            rc = mds_tr_alloc_chain(st, key + pos, len - pos, val, &br_head);
            if (rc != TR_OK) {
                mds_tr_free_node(st, suf_id);
                free(hpath);
                return rc;
            }
            // Link the two children (suf_id and br_head) in ascending pfx[0] order
            uint32_t first_c = suf_id;
            if (key[pos] < suf.pfx[0]) {
                mds_trie_node_t br;
                rc = mds_tr_read(st, br_head, &br);
                if (rc == TR_OK) {
                    br.next_sibling = suf_id;
                    rc = mds_tr_write(st, br_head, &br);
                }
                first_c = br_head;
            } else {
                suf.next_sibling = br_head;
                rc = mds_tr_write(st, suf_id, &suf);
            }
            if (rc != TR_OK) {
                mds_tr_free_node(st, suf_id);
                mds_tr_free_node(st, br_head);
                free(hpath);
                return rc;
            }
            cnd.pfx_len = (uint8_t)lcp;
            cnd.first_child = first_c;
            cnd.has_val = 0u;
            cnd.val = tr_dval_undef();
            cnd.sub_count++;
            rc = mds_tr_write(st, cid, &cnd);
            if (rc != TR_OK) {
                mds_tr_free_node(st, suf_id);
                mds_tr_free_node(st, br_head);
                free(hpath);
                return rc;
            }
        }

        rc = mds_tr_inc_path(st, path, plen);
        free(hpath);
        if (rc != TR_OK)
            return rc;
        mds_tr_sm(st)->size++;
        tr_store_mark_meta_dirty(st);
        return TR_OK;
    }
}

int mds_trie_get(tr_store_t* st, int use_cidr, const uint8_t* key, size_t len, tr_dval_t* out_val, int* out_found)
{
    if (!st || !out_found || (!key && len > 0u))
        return TR_ERR_INVALID;
    *out_found = 0;
    const mds_trie_smeta_t* sm = mds_tr_sm_const(st);
    if (sm->size == 0u)
        return TR_OK;
    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get_const(st, &rt);
    if (rc != TR_OK)
        return rc;

    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t npp = sm->nodes_per_part;
    uint64_t inv = tr_fastdiv32_inv(npp);
    uint32_t cur = TR_INVALID_ID;
    mds_trie_node_t nd;

    if (!use_cidr && len > 0u) {
        cur = rt.hdr->root256[key[0]];
        if (cur == TR_INVALID_ID)
            return TR_OK;
    }

    tr_part_rc_t prc;
    tr_part_rc_init(&prc, st);

    if (len == 0u) {
        uint32_t r = use_cidr ? sm->cidr_root_id : sm->root_id;
        rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, r, &nd);
        tr_part_rc_done(&prc);
        if (rc != TR_OK)
            return rc;
        if (nd.has_val) {
            *out_found = 1;
            if (out_val)
                *out_val = nd.val;
        }
        return TR_OK;
    }

    if (use_cidr) {
        mds_trie_node_t cr;
        rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, sm->cidr_root_id, &cr);
        if (rc == TR_OK)
            rc = mds_tr_find_child_rc(&prc, rt.part_ids, np, nc, npp, inv, cr.first_child, key[0], &cur, &nd);
        if (rc != TR_OK || cur == TR_INVALID_ID) {
            tr_part_rc_done(&prc);
            return rc;
        }
    } else {
        rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, cur, &nd);
        if (rc != TR_OK) {
            tr_part_rc_done(&prc);
            return rc;
        }
    }

    size_t pos = 0u;
    for (;;) {
        if (__builtin_expect(nd.pfx_len == 0u || nd.pfx_len > MDS_TRIE_EDGE_MAX, 0)) {
            rc = TR_ERR_CORRUPT;
            break;
        }
        if (len - pos < (size_t)nd.pfx_len || memcmp(nd.pfx, key + pos, nd.pfx_len) != 0)
            break;
        pos += nd.pfx_len;
        if (pos == len) {
            if (nd.has_val) {
                *out_found = 1;
                if (out_val)
                    *out_val = nd.val;
            }
            break;
        }
        uint32_t nxt = TR_INVALID_ID;
        rc = mds_tr_find_child_rc(&prc, rt.part_ids, np, nc, npp, inv, nd.first_child, key[pos], &nxt, &nd);
        if (rc != TR_OK || nxt == TR_INVALID_ID)
            break;
    }
    tr_part_rc_done(&prc);
    return rc;
}

static int mds_tr_unlink_child(tr_store_t* st, uint32_t parent_id, uint32_t child_id)
{
    mds_trie_node_t p;
    int rc = mds_tr_read(st, parent_id, &p);
    if (rc != TR_OK)
        return rc;
    uint32_t max_steps = mds_tr_sm_const(st)->node_count;
    uint32_t prev = TR_INVALID_ID;
    uint32_t cur = p.first_child;
    for (uint32_t steps = 0u; cur != TR_INVALID_ID; steps++) {
        if (steps >= max_steps)
            return TR_ERR_CORRUPT;
        mds_trie_node_t c;
        rc = mds_tr_read(st, cur, &c);
        if (rc != TR_OK)
            return rc;
        if (cur == child_id) {
            if (prev == TR_INVALID_ID) {
                p.first_child = c.next_sibling;
                rc = mds_tr_write(st, parent_id, &p);
            } else {
                mds_trie_node_t pr;
                rc = mds_tr_read(st, prev, &pr);
                if (rc == TR_OK) {
                    pr.next_sibling = c.next_sibling;
                    rc = mds_tr_write(st, prev, &pr);
                }
            }
            if (rc == TR_OK)
                mds_tr_free_node(st, child_id);
            return rc;
        }
        prev = cur;
        cur = c.next_sibling;
    }
    return TR_OK;
}

int mds_trie_delete(tr_store_t* st, int use_cidr, const uint8_t* key, size_t len, int* out_existed)
{
    if (!st || !out_existed || (!key && len > 0u))
        return TR_ERR_INVALID;
    if (tr_store_is_readonly(st))
        return TR_ERR_RDONLY;
    *out_existed = 0;

    const mds_trie_smeta_t* sm = mds_tr_sm_const(st);
    if (sm->size == 0u)
        return TR_OK;
    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get(st, &rt);
    if (rc != TR_OK)
        return rc;

    uint32_t root = use_cidr ? sm->cidr_root_id : sm->root_id;
    if (len == 0u) {
        mds_trie_node_t rnd;
        rc = mds_tr_read(st, root, &rnd);
        if (rc != TR_OK || !rnd.has_val)
            return rc;
        tr_dval_t old_val = rnd.val;
        rnd.has_val = 0u;
        rnd.val = tr_dval_undef();
        if (rnd.sub_count > 0u)
            rnd.sub_count--;
        rc = mds_tr_write(st, root, &rnd);
        if (rc != TR_OK)
            return rc;
        mds_tr_release_val(st, old_val);
        mds_trie_smeta_t* smw = mds_tr_sm(st);
        if (smw->size > 0u)
            smw->size--;
        tr_store_mark_meta_dirty(st);
        *out_existed = 1;
        return TR_OK;
    }

    uint32_t spath[256];
    uint32_t* hpath = NULL;
    uint32_t* path = spath;
    size_t pcap = 256u;
    size_t plen = 0u;
    path[plen++] = root;

    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t npp = sm->nodes_per_part;
    uint64_t inv = tr_fastdiv32_inv(npp);

    uint32_t cur = TR_INVALID_ID;
    mds_trie_node_t nd;
    if (!use_cidr) {
        cur = rt.hdr->root256[key[0]];
        if (cur == TR_INVALID_ID)
            return TR_OK;
    }

    tr_part_rc_t prc;
    tr_part_rc_init(&prc, st);
    if (use_cidr) {
        mds_trie_node_t cr;
        rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, root, &cr);
        if (rc == TR_OK)
            rc = mds_tr_find_child_rc(&prc, rt.part_ids, np, nc, npp, inv, cr.first_child, key[0], &cur, &nd);
        if (rc != TR_OK || cur == TR_INVALID_ID) {
            tr_part_rc_done(&prc);
            return rc;
        }
    } else {
        rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, cur, &nd);
        if (rc != TR_OK) {
            tr_part_rc_done(&prc);
            return rc;
        }
    }

    size_t pos = 0u;
    int matched = 0;
    for (;;) {
        if (nd.pfx_len == 0u || nd.pfx_len > MDS_TRIE_EDGE_MAX) {
            rc = TR_ERR_CORRUPT;
            break;
        }
        if (len - pos < (size_t)nd.pfx_len || memcmp(nd.pfx, key + pos, nd.pfx_len) != 0)
            break;
        if (plen == pcap) {
            size_t nc2 = pcap << 1;
            uint32_t* np2 = hpath ? (uint32_t*)realloc(hpath, nc2 * sizeof(uint32_t))
                                  : (uint32_t*)malloc(nc2 * sizeof(uint32_t));
            if (!np2) {
                rc = TR_ERR_OOM;
                break;
            }
            if (!hpath)
                memcpy(np2, spath, plen * sizeof(uint32_t));
            hpath = np2;
            path = np2;
            pcap = nc2;
        }
        path[plen++] = cur;
        pos += nd.pfx_len;
        if (pos == len) {
            matched = 1;
            break;
        }
        uint32_t nxt = TR_INVALID_ID;
        rc = mds_tr_find_child_rc(&prc, rt.part_ids, np, nc, npp, inv, nd.first_child, key[pos], &nxt, &nd);
        if (rc != TR_OK || nxt == TR_INVALID_ID)
            break;
        cur = nxt;
    }
    tr_part_rc_done(&prc);
    if (rc != TR_OK || !matched || !nd.has_val) {
        free(hpath);
        return rc;
    }

    tr_dval_t old_val = nd.val;
    nd.has_val = 0u;
    nd.val = tr_dval_undef();
    rc = mds_tr_write(st, cur, &nd);
    if (rc != TR_OK) {
        free(hpath);
        return rc;
    }
    mds_tr_release_val(st, old_val);

    // Decrement sub_count, prune empty leaves, and coalesce 1-child internal radix nodes bottom-up
    for (size_t i = plen; i-- > 0u;) {
        mds_trie_node_t cur_nd;
        if (mds_tr_read(st, path[i], &cur_nd) != TR_OK)
            break;
        if (cur_nd.sub_count > 0u)
            cur_nd.sub_count--;
        if (i > 0u && cur_nd.sub_count == 0u && !cur_nd.has_val && cur_nd.first_child == TR_INVALID_ID) {
            if (!use_cidr && i == 1u) {
                mds_tr_set_root256(st, cur_nd.pfx[0], TR_INVALID_ID);
                mds_tr_free_node(st, path[i]);
            } else {
                (void)mds_tr_unlink_child(st, path[i - 1u], path[i]);
            }
            continue;
        }
        if (i > 0u && !cur_nd.has_val && cur_nd.first_child != TR_INVALID_ID) {
            mds_trie_node_t ch;
            if (mds_tr_read(st, cur_nd.first_child, &ch) == TR_OK
                && ch.next_sibling == TR_INVALID_ID
                && (uint32_t)cur_nd.pfx_len + (uint32_t)ch.pfx_len <= MDS_TRIE_EDGE_MAX) {
                uint32_t ch_id = cur_nd.first_child;
                tr_copy_small_le16(cur_nd.pfx + cur_nd.pfx_len, ch.pfx, ch.pfx_len);
                cur_nd.pfx_len = (uint8_t)(cur_nd.pfx_len + ch.pfx_len);
                cur_nd.first_child = ch.first_child;
                cur_nd.has_val = ch.has_val;
                cur_nd.val = ch.val;
                if (mds_tr_write(st, path[i], &cur_nd) == TR_OK)
                    mds_tr_free_node(st, ch_id);
                continue;
            }
        }
        (void)mds_tr_write(st, path[i], &cur_nd);
    }

    mds_trie_smeta_t* smw = mds_tr_sm(st);
    if (smw->size > 0u)
        smw->size--;
    tr_store_mark_meta_dirty(st);
    free(hpath);
    *out_existed = 1;
    return TR_OK;
}

int mds_trie_has_prefix(tr_store_t* st, const uint8_t* pfx, size_t len, int* out_has)
{
    if (!st || !out_has || (!pfx && len > 0u))
        return TR_ERR_INVALID;
    *out_has = 0;
    const mds_trie_smeta_t* sm = mds_tr_sm_const(st);
    if (sm->size == 0u)
        return TR_OK;
    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get_const(st, &rt);
    if (rc != TR_OK)
        return rc;

    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t npp = sm->nodes_per_part;
    uint64_t inv = tr_fastdiv32_inv(npp);
    if (len == 0u) {
        mds_trie_node_t rnd;
        rc = mds_tr_read(st, sm->root_id, &rnd);
        if (rc == TR_OK)
            *out_has = (rnd.sub_count > 0u) ? 1 : 0;
        return rc;
    }

    uint32_t cur = rt.hdr->root256[pfx[0]];
    if (cur == TR_INVALID_ID)
        return TR_OK;

    tr_part_rc_t prc;
    tr_part_rc_init(&prc, st);
    mds_trie_node_t nd;
    rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, cur, &nd);
    size_t pos = 0u;
    while (rc == TR_OK) {
        if (nd.pfx_len == 0u || nd.pfx_len > MDS_TRIE_EDGE_MAX) {
            rc = TR_ERR_CORRUPT;
            break;
        }
        size_t rem = len - pos;
        size_t clen = (rem < (size_t)nd.pfx_len) ? rem : (size_t)nd.pfx_len;
        if (memcmp(nd.pfx, pfx + pos, clen) != 0)
            break;
        pos += clen;
        if (pos == len) {
            *out_has = (nd.sub_count > 0u) ? 1 : 0;
            break;
        }
        uint32_t nxt = TR_INVALID_ID;
        rc = mds_tr_find_child_rc(&prc, rt.part_ids, np, nc, npp, inv, nd.first_child, pfx[pos], &nxt, &nd);
        if (rc != TR_OK || nxt == TR_INVALID_ID)
            break;
    }
    tr_part_rc_done(&prc);
    return rc;
}

int mds_trie_longest_prefix(tr_store_t* st, int use_cidr, const uint8_t* key, size_t len,
    size_t* out_match_len, tr_dval_t* out_val, int* out_found)
{
    if (!st || !out_found || (!key && len > 0u))
        return TR_ERR_INVALID;
    *out_found = 0;
    if (out_match_len)
        *out_match_len = 0u;
    const mds_trie_smeta_t* sm = mds_tr_sm_const(st);
    if (sm->size == 0u)
        return TR_OK;
    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get_const(st, &rt);
    if (rc != TR_OK)
        return rc;

    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t npp = sm->nodes_per_part;
    uint64_t inv = tr_fastdiv32_inv(npp);
    uint32_t root = use_cidr ? sm->cidr_root_id : sm->root_id;

    tr_part_rc_t prc;
    tr_part_rc_init(&prc, st);
    mds_trie_node_t nd;
    rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, root, &nd);
    if (rc != TR_OK) {
        tr_part_rc_done(&prc);
        return rc;
    }
    if (nd.has_val) {
        *out_found = 1;
        if (out_match_len)
            *out_match_len = 0u;
        if (out_val)
            *out_val = nd.val;
    }
    if (len == 0u) {
        tr_part_rc_done(&prc);
        return TR_OK;
    }

    uint32_t cur = TR_INVALID_ID;
    if (!use_cidr) {
        cur = rt.hdr->root256[key[0]];
        if (cur == TR_INVALID_ID) {
            tr_part_rc_done(&prc);
            return TR_OK;
        }
        rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, cur, &nd);
    } else {
        rc = mds_tr_find_child_rc(&prc, rt.part_ids, np, nc, npp, inv, nd.first_child, key[0], &cur, &nd);
    }
    if (rc != TR_OK || cur == TR_INVALID_ID) {
        tr_part_rc_done(&prc);
        return rc;
    }

    size_t pos = 0u;
    for (;;) {
        if (nd.pfx_len == 0u || nd.pfx_len > MDS_TRIE_EDGE_MAX) {
            rc = TR_ERR_CORRUPT;
            break;
        }
        if (len - pos < (size_t)nd.pfx_len || memcmp(nd.pfx, key + pos, nd.pfx_len) != 0)
            break;
        pos += nd.pfx_len;
        if (nd.has_val) {
            *out_found = 1;
            if (out_match_len)
                *out_match_len = pos;
            if (out_val)
                *out_val = nd.val;
        }
        if (pos == len)
            break;
        uint32_t nxt = TR_INVALID_ID;
        rc = mds_tr_find_child_rc(&prc, rt.part_ids, np, nc, npp, inv, nd.first_child, key[pos], &nxt, &nd);
        if (rc != TR_OK || nxt == TR_INVALID_ID)
            break;
    }
    tr_part_rc_done(&prc);
    return rc;
}

typedef struct {
    tr_part_rc_t* prc;
    const uint32_t* pids;
    uint64_t inv;
    uint8_t* buf;
    size_t blen;
    size_t bcap;
    mds_trie_entry_t* out;
    size_t n;
    size_t cap;
    uint32_t num_parts;
    uint32_t node_count;
    uint32_t npp;
    int err;
} mds_tr_walk_t;

typedef struct {
    uint32_t nid;
    uint32_t next_child;
    uint32_t pop_len;
    uint8_t entered;
    uint8_t pad0[3];
} mds_tr_frame_t;

_Static_assert(sizeof(mds_tr_frame_t) == 16, "mds_tr_frame_t must be 16 bytes");

static int mds_tr_walk_emit(mds_tr_walk_t* w, tr_dval_t val)
{
    if (w->n == w->cap) {
        if (w->cap > SIZE_MAX / (2u * sizeof(mds_trie_entry_t)))
            return TR_ERR_OOM;
        size_t nc = w->cap ? (w->cap << 1) : 32u;
        mds_trie_entry_t* no = (mds_trie_entry_t*)realloc(w->out, nc * sizeof(mds_trie_entry_t));
        if (!no)
            return TR_ERR_OOM;
        w->out = no;
        w->cap = nc;
    }
    uint8_t* kcopy = (uint8_t*)malloc(w->blen ? w->blen : 1u);
    if (!kcopy)
        return TR_ERR_OOM;
    if (w->blen > 0u)
        memcpy(kcopy, w->buf, w->blen);
    w->out[w->n].key = kcopy;
    w->out[w->n].key_len = w->blen;
    w->out[w->n].val = val;
    w->n++;
    return TR_OK;
}

static int mds_tr_walk_push_bytes(mds_tr_walk_t* w, const uint8_t* src, size_t n)
{
    if (n == 0u)
        return TR_OK;
    if (w->blen > SIZE_MAX - n)
        return TR_ERR_OOM;
    if (w->blen + n > w->bcap) {
        size_t nc = w->bcap ? w->bcap : 64u;
        while (nc < w->blen + n) {
            if (nc > SIZE_MAX / 2u)
                return TR_ERR_OOM;
            nc <<= 1;
        }
        uint8_t* nb = (uint8_t*)realloc(w->buf, nc);
        if (!nb)
            return TR_ERR_OOM;
        w->buf = nb;
        w->bcap = nc;
    }
    memcpy(w->buf + w->blen, src, n);
    w->blen += n;
    return TR_OK;
}

static void mds_tr_walk_subtree(mds_tr_walk_t* w, uint32_t root_nid, uint32_t init_pop)
{
    size_t scap = 64u;
    size_t sp = 0u;
    mds_tr_frame_t* stk = (mds_tr_frame_t*)malloc(scap * sizeof(mds_tr_frame_t));
    if (!stk) {
        w->err = TR_ERR_OOM;
        return;
    }
    stk[sp].nid = root_nid;
    stk[sp].next_child = TR_INVALID_ID;
    stk[sp].pop_len = init_pop;
    stk[sp].entered = 0u;
    sp++;
    uint32_t visited = 0u;

    while (sp > 0u && w->err == TR_OK) {
        mds_tr_frame_t* f = &stk[sp - 1u];
        if (!f->entered) {
            if (++visited > w->node_count) {
                w->err = TR_ERR_CORRUPT;
                break;
            }
            mds_trie_node_t nd;
            w->err = mds_tr_rc_read(w->prc, w->pids, w->num_parts, w->node_count, w->npp, w->inv, f->nid, &nd);
            if (w->err != TR_OK)
                break;
            if (nd.has_val) {
                w->err = mds_tr_walk_emit(w, nd.val);
                if (w->err != TR_OK)
                    break;
            }
            f->next_child = nd.first_child;
            f->entered = 1u;
        }

        if (f->next_child == TR_INVALID_ID) {
            uint32_t pop = f->pop_len;
            sp--;
            if (w->blen >= pop)
                w->blen -= pop;
            continue;
        }

        uint32_t child = f->next_child;
        mds_trie_node_t cnd;
        w->err = mds_tr_rc_read(w->prc, w->pids, w->num_parts, w->node_count, w->npp, w->inv, child, &cnd);
        if (w->err != TR_OK)
            break;
        if (cnd.pfx_len == 0u || cnd.pfx_len > MDS_TRIE_EDGE_MAX) {
            w->err = TR_ERR_CORRUPT;
            break;
        }
        f->next_child = cnd.next_sibling;

        w->err = mds_tr_walk_push_bytes(w, cnd.pfx, cnd.pfx_len);
        if (w->err != TR_OK)
            break;

        if (sp == scap) {
            if (scap > SIZE_MAX / (2u * sizeof(mds_tr_frame_t))) {
                w->err = TR_ERR_OOM;
                break;
            }
            size_t nc = scap << 1;
            mds_tr_frame_t* ns = (mds_tr_frame_t*)realloc(stk, nc * sizeof(mds_tr_frame_t));
            if (!ns) {
                w->err = TR_ERR_OOM;
                break;
            }
            stk = ns;
            scap = nc;
        }
        stk[sp].nid = child;
        stk[sp].next_child = TR_INVALID_ID;
        stk[sp].pop_len = cnd.pfx_len;
        stk[sp].entered = 0u;
        sp++;
    }
    free(stk);
}

int mds_trie_with_prefix(tr_store_t* st, const uint8_t* pfx, size_t len,
    mds_trie_entry_t** out_entries, size_t* out_n)
{
    if (!st || !out_entries || !out_n || (!pfx && len > 0u))
        return TR_ERR_INVALID;
    *out_entries = NULL;
    *out_n = 0u;
    const mds_trie_smeta_t* sm = mds_tr_sm_const(st);
    if (sm->size == 0u)
        return TR_OK;
    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get_const(st, &rt);
    if (rc != TR_OK)
        return rc;

    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t npp = sm->nodes_per_part;
    uint64_t inv = tr_fastdiv32_inv(npp);

    tr_part_rc_t prc;
    tr_part_rc_init(&prc, st);

    mds_tr_walk_t w;
    memset(&w, 0, sizeof(w));
    w.prc = &prc;
    w.pids = rt.part_ids;
    w.num_parts = np;
    w.node_count = nc;
    w.npp = npp;
    w.inv = inv;
    w.bcap = len + 64u;
    w.buf = (uint8_t*)malloc(w.bcap);
    if (!w.buf) {
        tr_part_rc_done(&prc);
        return TR_ERR_OOM;
    }

    if (len == 0u) {
        mds_trie_node_t rnd;
        rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, sm->root_id, &rnd);
        if (rc == TR_OK && rnd.has_val)
            rc = mds_tr_walk_emit(&w, rnd.val);
        for (uint32_t b = 0u; b < 256u && rc == TR_OK && w.err == TR_OK; b++) {
            uint32_t cid = rt.hdr->root256[b];
            if (cid == TR_INVALID_ID)
                continue;
            mds_trie_node_t cnd;
            rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, cid, &cnd);
            if (rc != TR_OK)
                break;
            if (cnd.pfx_len == 0u || cnd.pfx_len > MDS_TRIE_EDGE_MAX) {
                rc = TR_ERR_CORRUPT;
                break;
            }
            w.blen = 0u;
            rc = mds_tr_walk_push_bytes(&w, cnd.pfx, cnd.pfx_len);
            if (rc == TR_OK)
                mds_tr_walk_subtree(&w, cid, cnd.pfx_len);
        }
        tr_part_rc_done(&prc);
        free(w.buf);
        if (rc != TR_OK)
            w.err = rc;
        if (w.err != TR_OK) {
            mds_trie_entries_free(w.out, w.n);
            return w.err;
        }
        *out_entries = w.out;
        *out_n = w.n;
        return TR_OK;
    }

    uint32_t cur = rt.hdr->root256[pfx[0]];
    if (cur == TR_INVALID_ID) {
        tr_part_rc_done(&prc);
        free(w.buf);
        return TR_OK;
    }
    mds_trie_node_t nd;
    rc = mds_tr_rc_read(&prc, rt.part_ids, np, nc, npp, inv, cur, &nd);
    size_t pos = 0u;
    size_t tail_off = 0u;
    size_t tail_len = 0u;
    int found = 0;
    while (rc == TR_OK) {
        if (nd.pfx_len == 0u || nd.pfx_len > MDS_TRIE_EDGE_MAX) {
            rc = TR_ERR_CORRUPT;
            break;
        }
        size_t rem = len - pos;
        size_t clen = (rem < (size_t)nd.pfx_len) ? rem : (size_t)nd.pfx_len;
        if (memcmp(nd.pfx, pfx + pos, clen) != 0)
            break;
        pos += clen;
        if (pos == len) {
            tail_off = clen;
            tail_len = (size_t)nd.pfx_len - clen;
            found = 1;
            break;
        }
        uint32_t nxt = TR_INVALID_ID;
        rc = mds_tr_find_child_rc(&prc, rt.part_ids, np, nc, npp, inv, nd.first_child, pfx[pos], &nxt, &nd);
        if (rc != TR_OK || nxt == TR_INVALID_ID)
            break;
        cur = nxt;
    }
    if (rc == TR_OK && found) {
        rc = mds_tr_walk_push_bytes(&w, pfx, len);
        if (rc == TR_OK && tail_len > 0u)
            rc = mds_tr_walk_push_bytes(&w, nd.pfx + tail_off, tail_len);
        if (rc == TR_OK)
            mds_tr_walk_subtree(&w, cur, 0u);
    }
    tr_part_rc_done(&prc);
    free(w.buf);
    if (rc != TR_OK)
        w.err = rc;
    if (w.err != TR_OK) {
        mds_trie_entries_free(w.out, w.n);
        return w.err;
    }
    *out_entries = w.out;
    *out_n = w.n;
    return TR_OK;
}

void mds_trie_entries_free(mds_trie_entry_t* entries, size_t n)
{
    if (!entries)
        return;
    for (size_t i = 0u; i < n; i++)
        free(entries[i].key);
    free(entries);
}

// Pin-safe clear: releases external refs via stack batch, frees ONLY own node partitions
int mds_trie_clear(tr_store_t* st)
{
    if (!st)
        return TR_ERR_INVALID;
    if (tr_store_is_readonly(st))
        return TR_ERR_RDONLY;

    mds_trie_smeta_t saved = *mds_tr_sm_const(st);
    mds_tr_rt_t rt;
    uint32_t* pids = NULL;
    uint32_t np = 0u;
    if (mds_tr_rt_get_const(st, &rt) == TR_OK) {
        np = rt.hdr->num_parts;
        if (np > 0u) {
            pids = (uint32_t*)malloc((size_t)np * sizeof(uint32_t));
            if (!pids)
                return TR_ERR_OOM;
            memcpy(pids, rt.part_ids, (size_t)np * sizeof(uint32_t));
        }
        if (saved.size > 0u && np > 0u && saved.nodes_per_part > 0u) {
            tr_dval_t batch[256];
            for (uint32_t pi = 0u; pi < np; pi++) {
                uint32_t base_id = pi * saved.nodes_per_part;
                if (base_id >= saved.node_count)
                    break;
                uint32_t take = saved.node_count - base_id;
                if (take > saved.nodes_per_part)
                    take = saved.nodes_per_part;
                uint32_t pos = 0u;
                while (pos < take) {
                    size_t nb = 0u;
                    const void* pbase = NULL;
                    if (tr_part_acquire_ro(st, pids[pi], &pbase) != TR_OK)
                        break;
                    const mds_trie_node_t* nodes = mds_tr_nodes_const(pbase);
                    for (; pos < take; pos++) {
                        if ((nodes[pos].flags & MDS_TR_FLAG_LIVE) != 0u && nodes[pos].has_val
                            && tr_dval_is_ref(nodes[pos].val)) {
                            batch[nb++] = nodes[pos].val;
                            if (nb == 256u) {
                                pos++;
                                break;
                            }
                        }
                    }
                    tr_part_release_ro(st, pids[pi]);
                    for (size_t r = 0u; r < nb; r++)
                        mds_tr_release_val(st, batch[r]);
                }
            }
        }
    }

    for (uint32_t i = 0u; i < np; i++)
        (void)tr_part_free(st, pids[i]);
    free(pids);
    tr_store_val_sweep(st, 0);

    size_t rb = 0u;
    void* rbase = tr_store_routing_ptr(st, &rb);
    if (rbase && rb >= sizeof(mds_tr_rt_hdr_t)) {
        memset(rbase, 0, sizeof(mds_tr_rt_hdr_t));
        tr_store_mark_routing_dirty(st, 0u, sizeof(mds_tr_rt_hdr_t));
    }
    memset(mds_tr_sm(st), 0, sizeof(mds_trie_smeta_t));
    return mds_trie_init(st, saved.key_mode);
}

// Subtree-clustered DFS compaction: packs live radix nodes in preorder, defrags blobs, reclaims freed parts
typedef struct {
    mds_trie_node_t* nodes;
    tr_dval_t* old_vals;
    uint32_t n;
    uint32_t cap;
} mds_tr_cbuf_t;

static int mds_tr_cbuf_push(mds_tr_cbuf_t* b, const mds_trie_node_t* nd, tr_dval_t old_v, uint32_t* out_id)
{
    if (b->n == b->cap) {
        uint32_t nc = b->cap ? (b->cap << 1) : 64u;
        if (nc <= b->cap)
            return TR_ERR_OOM;
        mds_trie_node_t* nn = b->nodes ? (mds_trie_node_t*)realloc(b->nodes, (size_t)nc * sizeof(mds_trie_node_t))
                                       : (mds_trie_node_t*)malloc((size_t)nc * sizeof(mds_trie_node_t));
        if (!nn)
            return TR_ERR_OOM;
        b->nodes = nn;
        tr_dval_t* no = b->old_vals ? (tr_dval_t*)realloc(b->old_vals, (size_t)nc * sizeof(tr_dval_t))
                                 : (tr_dval_t*)malloc((size_t)nc * sizeof(tr_dval_t));
        if (!no)
            return TR_ERR_OOM;
        b->old_vals = no;
        b->cap = nc;
    }
    uint32_t id = b->n++;
    b->nodes[id] = *nd;
    b->old_vals[id] = old_v;
    *out_id = id;
    return TR_OK;
}

typedef struct {
    uint32_t old_nid;
    uint32_t new_nid;
    uint32_t old_next_child;
    uint32_t last_new_child;
} mds_tr_cframe_t;

static int mds_tr_compact_dfs(tr_store_t* st, tr_part_rc_t* prc, const uint32_t* old_pids, uint32_t old_np,
    uint32_t old_nc, uint32_t npp, uint64_t inv, uint32_t start_old, uint8_t* seen_nodes,
    uint32_t* new_blob_part, mds_tr_cbuf_t* out, uint32_t* out_new_root)
{
    if (start_old >= old_nc || (seen_nodes[start_old >> 3] & (1u << (start_old & 7u))) != 0u)
        return TR_ERR_CORRUPT;
    seen_nodes[start_old >> 3] |= (uint8_t)(1u << (start_old & 7u));
    mds_trie_node_t rnd;
    int rc = mds_tr_rc_read(prc, old_pids, old_np, old_nc, npp, inv, start_old, &rnd);
    if (rc != TR_OK)
        return rc;
    tr_dval_t orig_v = rnd.has_val ? rnd.val : tr_dval_undef();
    if (rnd.has_val && tr_dval_is_ref(rnd.val)) {
        tr_dval_t fresh = tr_dval_undef();
        rc = tr_dval_clone(st, new_blob_part, rnd.val, &fresh);
        if (rc != TR_OK)
            return rc;
        rnd.val = fresh;
    }
    uint32_t first_old_child = rnd.first_child;
    rnd.first_child = TR_INVALID_ID;
    rnd.next_sibling = TR_INVALID_ID;
    uint32_t new_root = 0u;
    rc = mds_tr_cbuf_push(out, &rnd, orig_v, &new_root);
    if (rc != TR_OK) {
        if (rnd.has_val && tr_dval_is_ref(rnd.val))
            tr_dval_release(st, rnd.val);
        return rc;
    }

    size_t scap = 64u, sp = 0u;
    mds_tr_cframe_t* stk = (mds_tr_cframe_t*)malloc(scap * sizeof(mds_tr_cframe_t));
    if (!stk)
        return TR_ERR_OOM;
    stk[sp].old_nid = start_old;
    stk[sp].new_nid = new_root;
    stk[sp].old_next_child = first_old_child;
    stk[sp].last_new_child = TR_INVALID_ID;
    sp++;
    uint32_t visited = 1u;

    while (sp > 0u && rc == TR_OK) {
        mds_tr_cframe_t* f = &stk[sp - 1u];
        if (f->old_next_child == TR_INVALID_ID) {
            sp--;
            continue;
        }
        if (++visited > old_nc) {
            rc = TR_ERR_CORRUPT;
            break;
        }
        uint32_t oc = f->old_next_child;
        if (oc >= old_nc || (seen_nodes[oc >> 3] & (1u << (oc & 7u))) != 0u) {
            rc = TR_ERR_CORRUPT;
            break;
        }
        seen_nodes[oc >> 3] |= (uint8_t)(1u << (oc & 7u));
        mds_trie_node_t cnd;
        rc = mds_tr_rc_read(prc, old_pids, old_np, old_nc, npp, inv, oc, &cnd);
        if (rc != TR_OK)
            break;
        f->old_next_child = cnd.next_sibling;
        uint32_t oc_first = cnd.first_child;
        tr_dval_t c_orig = cnd.has_val ? cnd.val : tr_dval_undef();
        if (cnd.has_val && tr_dval_is_ref(cnd.val)) {
            tr_dval_t fresh = tr_dval_undef();
            rc = tr_dval_clone(st, new_blob_part, cnd.val, &fresh);
            if (rc != TR_OK)
                break;
            cnd.val = fresh;
        }
        cnd.first_child = TR_INVALID_ID;
        cnd.next_sibling = TR_INVALID_ID;
        uint32_t nc_id = 0u;
        rc = mds_tr_cbuf_push(out, &cnd, c_orig, &nc_id);
        if (rc != TR_OK) {
            if (cnd.has_val && tr_dval_is_ref(cnd.val))
                tr_dval_release(st, cnd.val);
            break;
        }
        if (f->last_new_child == TR_INVALID_ID)
            out->nodes[f->new_nid].first_child = nc_id;
        else
            out->nodes[f->last_new_child].next_sibling = nc_id;
        f->last_new_child = nc_id;

        if (oc_first != TR_INVALID_ID) {
            if (sp == scap) {
                size_t ncap = scap << 1;
                mds_tr_cframe_t* ns = (mds_tr_cframe_t*)realloc(stk, ncap * sizeof(mds_tr_cframe_t));
                if (!ns) {
                    rc = TR_ERR_OOM;
                    break;
                }
                stk = ns;
                scap = ncap;
            }
            stk[sp].old_nid = oc;
            stk[sp].new_nid = nc_id;
            stk[sp].old_next_child = oc_first;
            stk[sp].last_new_child = TR_INVALID_ID;
            sp++;
        }
    }
    free(stk);
    *out_new_root = new_root;
    return rc;
}

int mds_trie_compact(tr_store_t* st)
{
    if (!st)
        return TR_ERR_INVALID;
    if (tr_store_is_readonly(st))
        return TR_ERR_RDONLY;

    mds_trie_smeta_t* sm = mds_tr_sm(st);
    uint32_t npp = sm->nodes_per_part;
    if (npp == 0u)
        return TR_ERR_CORRUPT;
    mds_tr_rt_t rt;
    int rc = mds_tr_rt_get_const(st, &rt);
    if (rc != TR_OK)
        return rc;

    uint32_t old_np = rt.hdr->num_parts;
    uint32_t old_nc = sm->node_count;
    uint32_t* old_pids = NULL;
    if (old_np > 0u) {
        old_pids = (uint32_t*)malloc((size_t)old_np * sizeof(uint32_t));
        if (!old_pids)
            return TR_ERR_OOM;
        memcpy(old_pids, rt.part_ids, (size_t)old_np * sizeof(uint32_t));
    }
    uint32_t old_r256[256];
    memcpy(old_r256, rt.hdr->root256, sizeof(old_r256));

    uint64_t inv = tr_fastdiv32_inv(npp);
    uint32_t new_r256[256];
    for (uint32_t b = 0u; b < 256u; b++)
        new_r256[b] = TR_INVALID_ID;

    mds_tr_cbuf_t cb;
    memset(&cb, 0, sizeof(cb));
    uint32_t new_blob_part = TR_INVALID_ID;
    uint32_t new_root = TR_INVALID_ID;
    uint32_t new_cidr_root = TR_INVALID_ID;

    tr_part_rc_t prc;
    tr_part_rc_init(&prc, st);

    size_t seen_b = ((size_t)old_nc + 7u) >> 3;
    uint8_t* seen_nodes = (uint8_t*)calloc(seen_b ? seen_b : 1u, 1u);
    if (!seen_nodes) {
        tr_part_rc_done(&prc);
        free(old_pids);
        return TR_ERR_OOM;
    }

    // Copy main root_id, then each root256[b] subtree in DFS preorder (subtree-clustered!)
    mds_trie_node_t main_r;
    if (sm->root_id >= old_nc) {
        rc = TR_ERR_CORRUPT;
    } else {
        seen_nodes[sm->root_id >> 3] |= (uint8_t)(1u << (sm->root_id & 7u));
        rc = mds_tr_rc_read(&prc, old_pids, old_np, old_nc, npp, inv, sm->root_id, &main_r);
    }
    if (rc == TR_OK) {
        tr_dval_t orig_v = main_r.has_val ? main_r.val : tr_dval_undef();
        if (main_r.has_val && tr_dval_is_ref(main_r.val)) {
            tr_dval_t fresh = tr_dval_undef();
            rc = tr_dval_clone(st, &new_blob_part, main_r.val, &fresh);
            if (rc == TR_OK)
                main_r.val = fresh;
        }
        main_r.first_child = TR_INVALID_ID;
        main_r.next_sibling = TR_INVALID_ID;
        if (rc == TR_OK) {
            rc = mds_tr_cbuf_push(&cb, &main_r, orig_v, &new_root);
            if (rc != TR_OK && main_r.has_val && tr_dval_is_ref(main_r.val))
                tr_dval_release(st, main_r.val);
        }
    }
    for (uint32_t b = 0u; b < 256u && rc == TR_OK; b++) {
        if (old_r256[b] == TR_INVALID_ID)
            continue;
        rc = mds_tr_compact_dfs(st, &prc, old_pids, old_np, old_nc, npp, inv, old_r256[b], seen_nodes,
            &new_blob_part, &cb, &new_r256[b]);
    }
    if (rc == TR_OK) {
        rc = mds_tr_compact_dfs(st, &prc, old_pids, old_np, old_nc, npp, inv, sm->cidr_root_id, seen_nodes,
            &new_blob_part, &cb, &new_cidr_root);
    }
    free(seen_nodes);
    tr_part_rc_done(&prc);

    uint32_t new_np = (cb.n + npp - 1u) / npp;
    uint32_t* new_pids = (rc == TR_OK && new_np) ? (uint32_t*)malloc((size_t)new_np * sizeof(uint32_t)) : NULL;
    if (rc == TR_OK && new_np && !new_pids)
        rc = TR_ERR_OOM;
    uint32_t alloc_np = 0u;
    if (rc == TR_OK) {
        for (uint32_t pi = 0u; pi < new_np; pi++) {
            uint32_t pid = TR_INVALID_ID;
            rc = tr_part_alloc(st, TR_PART_ACTIVE, &pid);
            if (rc != TR_OK)
                break;
            if (mds_tr_sm(st)->active_blob_part == pid)
                mds_tr_sm(st)->active_blob_part = TR_INVALID_ID;
            new_pids[alloc_np++] = pid;
            void* pbase = NULL;
            rc = tr_part_acquire_rw(st, pid, &pbase);
            if (rc != TR_OK)
                break;
            uint32_t base_id = pi * npp;
            uint32_t take = cb.n - base_id;
            if (take > npp)
                take = npp;
            mds_tr_init_dpart(st, pid, pbase, MDS_TR_HDR_OFF + take * (uint32_t)sizeof(mds_trie_node_t));
            memcpy(mds_tr_nodes_ptr(pbase), cb.nodes + base_id, (size_t)take * sizeof(mds_trie_node_t));
            tr_part_release_rw(st, pid, 1);
        }
    }

    uint32_t new_pcap = new_np < 4u ? 4u : new_np;
    size_t rbytes = sizeof(mds_tr_rt_hdr_t) + (size_t)new_pcap * sizeof(uint32_t);
    if (rc == TR_OK) {
        rc = tr_store_routing_resize(st, rbytes);
        if (rc == TR_OK) {
            void* rdst = tr_store_routing_ptr(st, NULL);
            memset(rdst, 0, rbytes);
            mds_tr_rt_hdr_t* nh = (mds_tr_rt_hdr_t*)rdst;
            nh->magic = MDS_TR_RT_MAGIC;
            nh->num_parts = new_np;
            nh->part_cap = new_pcap;
            memcpy(nh->root256, new_r256, sizeof(new_r256));
            if (new_np > 0u)
                memcpy((uint8_t*)rdst + sizeof(mds_tr_rt_hdr_t), new_pids, (size_t)new_np * sizeof(uint32_t));
            tr_store_mark_routing_dirty(st, 0u, rbytes);
        }
    }

    if (rc != TR_OK) {
        for (uint32_t i = 0u; i < cb.n; i++) {
            if (cb.nodes[i].has_val && tr_dval_is_ref(cb.nodes[i].val))
                tr_dval_release(st, cb.nodes[i].val);
        }
        for (uint32_t i = 0u; i < alloc_np; i++)
            (void)tr_part_free(st, new_pids[i]);
        tr_store_val_sweep(st, 0);
        free(new_pids);
        free(cb.nodes);
        free(cb.old_vals);
        free(old_pids);
        return rc;
    }

    sm = mds_tr_sm(st);
    sm->root_id = new_root;
    sm->cidr_root_id = new_cidr_root;
    sm->node_count = cb.n;
    sm->free_head = TR_INVALID_ID;
    sm->num_parts = new_np;
    for (uint32_t i = 0u; i < cb.n; i++) {
        if (tr_dval_is_ref(cb.old_vals[i]))
            mds_tr_release_val(st, cb.old_vals[i]);
    }
    sm = mds_tr_sm(st);
    sm->active_blob_part = new_blob_part;
    tr_store_mark_meta_dirty(st);
    for (uint32_t i = 0u; i < old_np; i++)
        (void)tr_part_free(st, old_pids[i]);
    tr_store_val_sweep(st, 0);

    free(new_pids);
    free(cb.nodes);
    free(cb.old_vals);
    free(old_pids);
    return TR_OK;
}
