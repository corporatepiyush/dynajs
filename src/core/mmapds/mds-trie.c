#include "mds-trie.h"

#include <stdlib.h>

static inline uint32_t mds_tr_shift(const mds_store_t* st)
{
    return mds_store_part_shift(st) - 5u;
}

static int mds_tr_read(mds_store_t* st, uint32_t nid, mds_trie_node_t* out)
{
    const mds_trie_smeta_t* sm = (const mds_trie_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_tr_shift(st);
    uint32_t pi = nid >> sh;
    if (nid >= sm->node_count || pi >= sm->num_parts)
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_trie_node_t*)pbase)[nid & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_tr_write(mds_store_t* st, uint32_t nid, const mds_trie_node_t* in)
{
    const mds_trie_smeta_t* sm = (const mds_trie_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_tr_shift(st);
    uint32_t pi = nid >> sh;
    if (nid >= sm->node_count || pi >= sm->num_parts)
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_trie_node_t*)pbase)[nid & ((1u << sh) - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static inline int mds_tr_rc_read(mds_part_rc_t* rc, const uint32_t* pids, uint32_t num_parts,
    uint32_t node_count, uint32_t sh, uint32_t mask, uint32_t nid, mds_trie_node_t* out)
{
    uint32_t pi = nid >> sh;
    if (__builtin_expect(nid >= node_count || pi >= num_parts, 0))
        return MDS_ERR_CORRUPT;
    int err = mds_part_rc_pin(rc, pids[pi]);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    *out = ((const mds_trie_node_t*)rc->base)[nid & mask];
    return MDS_OK;
}

static int mds_tr_find_child_rc(mds_part_rc_t* rc, const uint32_t* pids, uint32_t num_parts,
    uint32_t node_count, uint32_t sh, uint32_t mask, uint32_t parent_id, uint8_t ch, uint32_t* out_cid)
{
    *out_cid = MDS_INVALID_ID;
    mds_trie_node_t p;
    int err = mds_tr_rc_read(rc, pids, num_parts, node_count, sh, mask, parent_id, &p);
    if (err != MDS_OK)
        return err;
    uint32_t cur = p.first_child;
    for (uint32_t steps = 0u; cur != MDS_INVALID_ID; steps++) {
        if (__builtin_expect(steps >= node_count, 0))
            return MDS_ERR_CORRUPT;
        mds_trie_node_t c;
        err = mds_tr_rc_read(rc, pids, num_parts, node_count, sh, mask, cur, &c);
        if (err != MDS_OK)
            return err;
        if (c.ch == ch) {
            *out_cid = cur;
            return MDS_OK;
        }
        if (c.ch > ch)
            return MDS_OK;
        cur = c.next_sibling;
    }
    return MDS_OK;
}

static int mds_tr_alloc_node(mds_store_t* st, uint8_t ch, uint32_t* out_nid)
{
    mds_trie_smeta_t* sm = (mds_trie_smeta_t*)mds_store_smeta(st);
    mds_trie_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.first_child = MDS_INVALID_ID;
    nd.next_sibling = MDS_INVALID_ID;
    nd.ch = ch;
    nd.val = dval_undef();

    if (sm->free_head != MDS_INVALID_ID) {
        uint32_t nid = sm->free_head;
        mds_trie_node_t old;
        int rc = mds_tr_read(st, nid, &old);
        if (rc != MDS_OK)
            return rc;
        sm->free_head = old.next_sibling;
        rc = mds_tr_write(st, nid, &nd);
        if (rc != MDS_OK)
            return rc;
        mds_store_mark_meta_dirty(st);
        *out_nid = nid;
        return MDS_OK;
    }

    uint32_t nid = sm->node_count;
    if (nid == UINT32_MAX)
        return MDS_ERR_FULL;
    uint32_t pslot = nid >> mds_tr_shift(st);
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
        sm = (mds_trie_smeta_t*)mds_store_smeta(st);
        sm->num_parts = new_np;
    }
    sm->node_count = nid + 1u;
    int rc = mds_tr_write(st, nid, &nd);
    if (rc != MDS_OK)
        return rc;
    mds_store_mark_meta_dirty(st);
    *out_nid = nid;
    return MDS_OK;
}

static void mds_tr_free_node(mds_store_t* st, uint32_t nid)
{
    mds_trie_smeta_t* sm = (mds_trie_smeta_t*)mds_store_smeta(st);
    mds_trie_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.first_child = MDS_INVALID_ID;
    nd.next_sibling = sm->free_head;
    if (mds_tr_write(st, nid, &nd) == MDS_OK) {
        sm->free_head = nid;
        mds_store_mark_meta_dirty(st);
    }
}

int mds_trie_init(mds_store_t* st, uint32_t key_mode)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_trie_smeta_t* sm = (mds_trie_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_TRIE_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t npp = mds_store_part_size(st) / (uint32_t)sizeof(mds_trie_node_t);
    sm->magic = MDS_TRIE_MAGIC;
    sm->key_mode = key_mode;
    sm->root_id = MDS_INVALID_ID;
    sm->cidr_root_id = MDS_INVALID_ID;
    sm->node_count = 0u;
    sm->free_head = MDS_INVALID_ID;
    sm->nodes_per_part = npp;
    sm->num_parts = 0u;
    sm->active_blob_part = MDS_INVALID_ID;
    sm->size = 0u;

    uint32_t r0 = MDS_INVALID_ID, r1 = MDS_INVALID_ID;
    int rc = mds_tr_alloc_node(st, 0u, &r0);
    if (rc == MDS_OK)
        rc = mds_tr_alloc_node(st, 0u, &r1);
    if (rc != MDS_OK)
        return rc;
    sm = (mds_trie_smeta_t*)mds_store_smeta(st);
    sm->root_id = r0;
    sm->cidr_root_id = r1;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint64_t mds_trie_size(const mds_store_t* st)
{
    return st ? ((const mds_trie_smeta_t*)mds_store_smeta_const(st))->size : 0u;
}

uint32_t* mds_trie_blob_part_ptr(mds_store_t* st)
{
    return &((mds_trie_smeta_t*)mds_store_smeta(st))->active_blob_part;
}

static int mds_tr_insert_child(mds_store_t* st, uint32_t parent_id, uint8_t ch, uint32_t* out_cid)
{
    mds_trie_node_t p;
    int rc = mds_tr_read(st, parent_id, &p);
    if (rc != MDS_OK)
        return rc;

    uint32_t max_steps = ((const mds_trie_smeta_t*)mds_store_smeta_const(st))->node_count;
    uint32_t prev = MDS_INVALID_ID;
    uint32_t cur = p.first_child;
    for (uint32_t steps = 0u; cur != MDS_INVALID_ID; steps++) {
        if (steps >= max_steps)
            return MDS_ERR_CORRUPT;
        mds_trie_node_t c;
        rc = mds_tr_read(st, cur, &c);
        if (rc != MDS_OK)
            return rc;
        if (c.ch == ch) {
            *out_cid = cur;
            return MDS_OK;
        }
        if (c.ch > ch)
            break;
        prev = cur;
        cur = c.next_sibling;
    }

    uint32_t nid = MDS_INVALID_ID;
    rc = mds_tr_alloc_node(st, ch, &nid);
    if (rc != MDS_OK)
        return rc;
    mds_trie_node_t nn;
    rc = mds_tr_read(st, nid, &nn);
    if (rc != MDS_OK)
        return rc;
    nn.next_sibling = cur;
    rc = mds_tr_write(st, nid, &nn);
    if (rc != MDS_OK)
        return rc;

    if (prev == MDS_INVALID_ID) {
        rc = mds_tr_read(st, parent_id, &p);
        if (rc != MDS_OK)
            return rc;
        p.first_child = nid;
        rc = mds_tr_write(st, parent_id, &p);
    } else {
        mds_trie_node_t pr;
        rc = mds_tr_read(st, prev, &pr);
        if (rc != MDS_OK)
            return rc;
        pr.next_sibling = nid;
        rc = mds_tr_write(st, prev, &pr);
    }
    if (rc == MDS_OK)
        *out_cid = nid;
    return rc;
}

int mds_trie_set(mds_store_t* st, int use_cidr, const uint8_t* key, size_t len, dval_t val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t spath[256];
    uint32_t* hpath = NULL;
    uint32_t* path = spath;
    if (len >= 256u) {
        if (len >= SIZE_MAX / sizeof(uint32_t))
            return MDS_ERR_OOM;
        hpath = (uint32_t*)malloc((len + 1u) * sizeof(uint32_t));
        if (!hpath)
            return MDS_ERR_OOM;
        path = hpath;
    }

    const mds_trie_smeta_t* sm = (const mds_trie_smeta_t*)mds_store_smeta_const(st);
    uint32_t cur = use_cidr ? sm->cidr_root_id : sm->root_id;
    path[0] = cur;
    int rc = MDS_OK;
    for (size_t i = 0; i < len; i++) {
        uint32_t nxt = MDS_INVALID_ID;
        rc = mds_tr_insert_child(st, cur, key[i], &nxt);
        if (rc != MDS_OK) {
            free(hpath);
            return rc;
        }
        cur = nxt;
        path[i + 1u] = cur;
    }

    mds_trie_node_t leaf;
    rc = mds_tr_read(st, cur, &leaf);
    if (rc != MDS_OK) {
        free(hpath);
        return rc;
    }
    int is_new = !leaf.has_val;
    dval_t old_val = leaf.val;
    leaf.has_val = 1u;
    leaf.val = val;
    rc = mds_tr_write(st, cur, &leaf);
    if (rc != MDS_OK) {
        free(hpath);
        return rc;
    }
    if (!is_new && dval_is_ref(old_val) && (old_val.lo != val.lo || old_val.hi != val.hi))
        dval_release(st, old_val);

    if (is_new) {
        for (size_t i = 0; i <= len; i++) {
            mds_trie_node_t nd;
            if (mds_tr_read(st, path[i], &nd) == MDS_OK) {
                nd.sub_count++;
                (void)mds_tr_write(st, path[i], &nd);
            }
        }
        mds_trie_smeta_t* smw = (mds_trie_smeta_t*)mds_store_smeta(st);
        smw->size++;
        mds_store_mark_meta_dirty(st);
    }
    free(hpath);
    return MDS_OK;
}

int mds_trie_get(mds_store_t* st, int use_cidr, const uint8_t* key, size_t len, dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_trie_smeta_t* sm = (const mds_trie_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_tr_shift(st);
    uint32_t mask = (1u << sh) - 1u;
    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t cur = use_cidr ? sm->cidr_root_id : sm->root_id;

    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);
    int rc = MDS_OK;
    for (size_t i = 0; i < len; i++) {
        uint32_t nxt = MDS_INVALID_ID;
        rc = mds_tr_find_child_rc(&prc, pids, np, nc, sh, mask, cur, key[i], &nxt);
        if (rc != MDS_OK || nxt == MDS_INVALID_ID) {
            mds_part_rc_done(&prc);
            return rc;
        }
        cur = nxt;
    }
    mds_trie_node_t nd;
    rc = mds_tr_rc_read(&prc, pids, np, nc, sh, mask, cur, &nd);
    mds_part_rc_done(&prc);
    if (rc != MDS_OK)
        return rc;
    if (nd.has_val) {
        *out_found = 1;
        if (out_val)
            *out_val = nd.val;
    }
    return MDS_OK;
}

static int mds_tr_unlink_child(mds_store_t* st, uint32_t parent_id, uint32_t child_id)
{
    mds_trie_node_t p;
    int rc = mds_tr_read(st, parent_id, &p);
    if (rc != MDS_OK)
        return rc;
    uint32_t max_steps = ((const mds_trie_smeta_t*)mds_store_smeta_const(st))->node_count;
    uint32_t prev = MDS_INVALID_ID;
    uint32_t cur = p.first_child;
    for (uint32_t steps = 0u; cur != MDS_INVALID_ID; steps++) {
        if (steps >= max_steps)
            return MDS_ERR_CORRUPT;
        mds_trie_node_t c;
        rc = mds_tr_read(st, cur, &c);
        if (rc != MDS_OK)
            return rc;
        if (cur == child_id) {
            if (prev == MDS_INVALID_ID) {
                p.first_child = c.next_sibling;
                rc = mds_tr_write(st, parent_id, &p);
            } else {
                mds_trie_node_t pr;
                rc = mds_tr_read(st, prev, &pr);
                if (rc == MDS_OK) {
                    pr.next_sibling = c.next_sibling;
                    rc = mds_tr_write(st, prev, &pr);
                }
            }
            if (rc == MDS_OK)
                mds_tr_free_node(st, child_id);
            return rc;
        }
        prev = cur;
        cur = c.next_sibling;
    }
    return MDS_OK;
}

int mds_trie_delete(mds_store_t* st, int use_cidr, const uint8_t* key, size_t len, int* out_existed)
{
    if (!st || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_existed = 0;

    uint32_t spath[256];
    uint32_t* hpath = NULL;
    uint32_t* path = spath;
    if (len >= 256u) {
        if (len >= SIZE_MAX / sizeof(uint32_t))
            return MDS_ERR_OOM;
        hpath = (uint32_t*)malloc((len + 1u) * sizeof(uint32_t));
        if (!hpath)
            return MDS_ERR_OOM;
        path = hpath;
    }

    const mds_trie_smeta_t* sm = (const mds_trie_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_tr_shift(st);
    uint32_t mask = (1u << sh) - 1u;
    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t cur = use_cidr ? sm->cidr_root_id : sm->root_id;
    path[0] = cur;

    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);
    int rc = MDS_OK;
    for (size_t i = 0; i < len; i++) {
        uint32_t nxt = MDS_INVALID_ID;
        rc = mds_tr_find_child_rc(&prc, pids, np, nc, sh, mask, cur, key[i], &nxt);
        if (rc != MDS_OK || nxt == MDS_INVALID_ID) {
            mds_part_rc_done(&prc);
            free(hpath);
            return rc;
        }
        cur = nxt;
        path[i + 1u] = cur;
    }
    mds_trie_node_t leaf;
    rc = mds_tr_rc_read(&prc, pids, np, nc, sh, mask, cur, &leaf);
    mds_part_rc_done(&prc);
    if (rc != MDS_OK || !leaf.has_val) {
        free(hpath);
        return rc;
    }
    dval_t old_val = leaf.val;
    leaf.has_val = 0u;
    leaf.val = dval_undef();
    rc = mds_tr_write(st, cur, &leaf);
    if (rc != MDS_OK) {
        free(hpath);
        return rc;
    }
    if (dval_is_ref(old_val))
        dval_release(st, old_val);

    // Decrement sub_count and prune dead branch nodes bottom-up
    for (size_t i = len + 1u; i-- > 0u;) {
        mds_trie_node_t nd;
        if (mds_tr_read(st, path[i], &nd) == MDS_OK) {
            if (nd.sub_count > 0u)
                nd.sub_count--;
            (void)mds_tr_write(st, path[i], &nd);
            if (i > 0u && nd.sub_count == 0u && !nd.has_val && nd.first_child == MDS_INVALID_ID)
                (void)mds_tr_unlink_child(st, path[i - 1u], path[i]);
        }
    }
    mds_trie_smeta_t* smw = (mds_trie_smeta_t*)mds_store_smeta(st);
    if (smw->size > 0u)
        smw->size--;
    mds_store_mark_meta_dirty(st);
    free(hpath);
    *out_existed = 1;
    return MDS_OK;
}

int mds_trie_has_prefix(mds_store_t* st, const uint8_t* pfx, size_t len, int* out_has)
{
    if (!st || !out_has)
        return MDS_ERR_INVALID;
    *out_has = 0;
    const mds_trie_smeta_t* sm = (const mds_trie_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_tr_shift(st);
    uint32_t mask = (1u << sh) - 1u;
    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t cur = sm->root_id;

    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);
    for (size_t i = 0; i < len; i++) {
        uint32_t nxt = MDS_INVALID_ID;
        int rc = mds_tr_find_child_rc(&prc, pids, np, nc, sh, mask, cur, pfx[i], &nxt);
        if (rc != MDS_OK || nxt == MDS_INVALID_ID) {
            mds_part_rc_done(&prc);
            return rc;
        }
        cur = nxt;
    }
    mds_trie_node_t nd;
    int rc = mds_tr_rc_read(&prc, pids, np, nc, sh, mask, cur, &nd);
    mds_part_rc_done(&prc);
    if (rc != MDS_OK)
        return rc;
    *out_has = (nd.sub_count > 0u) ? 1 : 0;
    return MDS_OK;
}

int mds_trie_longest_prefix(mds_store_t* st, int use_cidr, const uint8_t* key, size_t len,
    size_t* out_match_len, dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    if (out_match_len)
        *out_match_len = 0u;
    const mds_trie_smeta_t* sm = (const mds_trie_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_tr_shift(st);
    uint32_t mask = (1u << sh) - 1u;
    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t cur = use_cidr ? sm->cidr_root_id : sm->root_id;

    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);
    mds_trie_node_t nd;
    int rc = mds_tr_rc_read(&prc, pids, np, nc, sh, mask, cur, &nd);
    if (rc != MDS_OK) {
        mds_part_rc_done(&prc);
        return rc;
    }
    if (nd.has_val) {
        *out_found = 1;
        if (out_match_len)
            *out_match_len = 0u;
        if (out_val)
            *out_val = nd.val;
    }
    for (size_t i = 0; i < len; i++) {
        uint32_t nxt = MDS_INVALID_ID;
        rc = mds_tr_find_child_rc(&prc, pids, np, nc, sh, mask, cur, key[i], &nxt);
        if (rc != MDS_OK || nxt == MDS_INVALID_ID)
            break;
        cur = nxt;
        rc = mds_tr_rc_read(&prc, pids, np, nc, sh, mask, cur, &nd);
        if (rc != MDS_OK)
            break;
        if (nd.has_val) {
            *out_found = 1;
            if (out_match_len)
                *out_match_len = i + 1u;
            if (out_val)
                *out_val = nd.val;
        }
    }
    mds_part_rc_done(&prc);
    return rc;
}

typedef struct {
    mds_store_t* st;
    mds_part_rc_t* prc;
    const uint32_t* pids;
    uint32_t num_parts;
    uint32_t node_count;
    uint32_t sh;
    uint32_t mask;
    uint8_t* buf;
    size_t blen;
    size_t bcap;
    mds_trie_entry_t* out;
    size_t n;
    size_t cap;
    int err;
} mds_tr_walk_t;

typedef struct {
    uint32_t nid;
    uint32_t next_child;
    uint8_t entered;
} mds_tr_frame_t;

static void mds_tr_walk_iter(mds_tr_walk_t* w, uint32_t root_nid)
{
    size_t scap = 64u;
    size_t sp = 0u;
    mds_tr_frame_t* stk = (mds_tr_frame_t*)malloc(scap * sizeof(mds_tr_frame_t));
    if (!stk) {
        w->err = MDS_ERR_OOM;
        return;
    }
    stk[sp].nid = root_nid;
    stk[sp].next_child = MDS_INVALID_ID;
    stk[sp].entered = 0u;
    sp++;
    uint32_t visited = 0u;

    while (sp > 0u && w->err == MDS_OK) {
        mds_tr_frame_t* f = &stk[sp - 1u];
        if (!f->entered) {
            if (++visited > w->node_count) {
                w->err = MDS_ERR_CORRUPT;
                break;
            }
            mds_trie_node_t nd;
            w->err = mds_tr_rc_read(w->prc, w->pids, w->num_parts, w->node_count, w->sh, w->mask, f->nid, &nd);
            if (w->err != MDS_OK)
                break;
            if (nd.has_val) {
                if (w->n == w->cap) {
                    if (w->cap > SIZE_MAX / (2u * sizeof(mds_trie_entry_t))) {
                        w->err = MDS_ERR_OOM;
                        break;
                    }
                    size_t nc = w->cap ? (w->cap << 1) : 32u;
                    mds_trie_entry_t* no = (mds_trie_entry_t*)realloc(w->out, nc * sizeof(mds_trie_entry_t));
                    if (!no) {
                        w->err = MDS_ERR_OOM;
                        break;
                    }
                    w->out = no;
                    w->cap = nc;
                }
                uint8_t* kcopy = (uint8_t*)malloc(w->blen ? w->blen : 1u);
                if (!kcopy) {
                    w->err = MDS_ERR_OOM;
                    break;
                }
                if (w->blen > 0u)
                    memcpy(kcopy, w->buf, w->blen);
                w->out[w->n].key = kcopy;
                w->out[w->n].key_len = w->blen;
                w->out[w->n].val = nd.val;
                w->n++;
            }
            f->next_child = nd.first_child;
            f->entered = 1u;
        }

        if (f->next_child == MDS_INVALID_ID) {
            sp--;
            if (sp > 0u && w->blen > 0u)
                w->blen--;
            continue;
        }

        uint32_t child = f->next_child;
        mds_trie_node_t cnd;
        w->err = mds_tr_rc_read(w->prc, w->pids, w->num_parts, w->node_count, w->sh, w->mask, child, &cnd);
        if (w->err != MDS_OK)
            break;
        f->next_child = cnd.next_sibling;

        if (w->blen == w->bcap) {
            if (w->bcap > SIZE_MAX / 2u) {
                w->err = MDS_ERR_OOM;
                break;
            }
            size_t nc = w->bcap ? (w->bcap << 1) : 64u;
            uint8_t* nb = (uint8_t*)realloc(w->buf, nc);
            if (!nb) {
                w->err = MDS_ERR_OOM;
                break;
            }
            w->buf = nb;
            w->bcap = nc;
        }
        w->buf[w->blen++] = cnd.ch;

        if (sp == scap) {
            if (scap > SIZE_MAX / (2u * sizeof(mds_tr_frame_t))) {
                w->err = MDS_ERR_OOM;
                break;
            }
            size_t nc = scap << 1;
            mds_tr_frame_t* ns = (mds_tr_frame_t*)realloc(stk, nc * sizeof(mds_tr_frame_t));
            if (!ns) {
                w->err = MDS_ERR_OOM;
                break;
            }
            stk = ns;
            scap = nc;
        }
        stk[sp].nid = child;
        stk[sp].next_child = MDS_INVALID_ID;
        stk[sp].entered = 0u;
        sp++;
    }
    free(stk);
}

int mds_trie_with_prefix(mds_store_t* st, const uint8_t* pfx, size_t len,
    mds_trie_entry_t** out_entries, size_t* out_n)
{
    if (!st || !out_entries || !out_n)
        return MDS_ERR_INVALID;
    *out_entries = NULL;
    *out_n = 0u;
    const mds_trie_smeta_t* sm = (const mds_trie_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_tr_shift(st);
    uint32_t mask = (1u << sh) - 1u;
    uint32_t np = sm->num_parts;
    uint32_t nc = sm->node_count;
    uint32_t cur = sm->root_id;

    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);
    for (size_t i = 0; i < len; i++) {
        uint32_t nxt = MDS_INVALID_ID;
        int rc = mds_tr_find_child_rc(&prc, pids, np, nc, sh, mask, cur, pfx[i], &nxt);
        if (rc != MDS_OK || nxt == MDS_INVALID_ID) {
            mds_part_rc_done(&prc);
            return rc;
        }
        cur = nxt;
    }

    mds_tr_walk_t w;
    memset(&w, 0, sizeof(w));
    w.st = st;
    w.prc = &prc;
    w.pids = pids;
    w.num_parts = np;
    w.node_count = nc;
    w.sh = sh;
    w.mask = mask;
    w.bcap = len + 64u;
    w.buf = (uint8_t*)malloc(w.bcap);
    if (!w.buf) {
        mds_part_rc_done(&prc);
        return MDS_ERR_OOM;
    }
    if (len > 0u)
        memcpy(w.buf, pfx, len);
    w.blen = len;
    mds_tr_walk_iter(&w, cur);
    mds_part_rc_done(&prc);
    free(w.buf);
    if (w.err != MDS_OK) {
        mds_trie_entries_free(w.out, w.n);
        return w.err;
    }
    *out_entries = w.out;
    *out_n = w.n;
    return MDS_OK;
}

void mds_trie_entries_free(mds_trie_entry_t* entries, size_t n)
{
    if (!entries)
        return;
    for (size_t i = 0; i < n; i++)
        free(entries[i].key);
    free(entries);
}

int mds_trie_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t km = ((const mds_trie_smeta_t*)mds_store_smeta_const(st))->key_mode;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_store_smeta(st), 0, sizeof(mds_trie_smeta_t));
    return mds_trie_init(st, km);
}
