#include "mds-lru.h"
#include "mds-alloc.h"

#include <stdlib.h>

static inline uint32_t mds_lru_nshift(const mds_store_t* st)
{
    return mds_store_part_shift(st) - 6u;
}

static inline uint32_t mds_lru_hshift(const mds_store_t* st)
{
    return mds_store_part_shift(st) - 4u;
}

static mds_lru_smeta_t* mds_lru_sm(mds_store_t* st)
{
    return (mds_lru_smeta_t*)mds_store_smeta(st);
}

static const mds_lru_smeta_t* mds_lru_sm_const(const mds_store_t* st)
{
    return (const mds_lru_smeta_t*)mds_store_smeta_const(st);
}

// Routing layout: [node_pids[node_parts], hash_pids[hash_parts]]
static const uint32_t* mds_lru_node_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_lru_hash_pids(const mds_store_t* st, const mds_lru_smeta_t* sm)
{
    return mds_lru_node_pids(st) + sm->node_parts;
}

static int mds_lru_read_node(mds_store_t* st, uint32_t id, mds_lru_node_t* out)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    uint32_t nsh = mds_lru_nshift(st);
    uint32_t pi = id >> nsh;
    if (id >= sm->node_used || pi >= sm->node_parts)
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_lru_node_pids(st)[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_lru_node_t*)pbase)[id & ((1u << nsh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_lru_write_node(mds_store_t* st, uint32_t id, const mds_lru_node_t* in)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    uint32_t nsh = mds_lru_nshift(st);
    uint32_t pi = id >> nsh;
    if (id >= sm->node_used || pi >= sm->node_parts)
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_lru_node_pids(st)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_lru_node_t*)pbase)[id & ((1u << nsh) - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_lru_alloc_htable(mds_store_t* st, uint32_t cap, uint32_t* out_hp, uint32_t** out_pids)
{
    uint32_t hsh = mds_lru_hshift(st);
    uint32_t hepp = 1u << hsh;
    uint32_t hp = (cap + hepp - 1u) >> hsh;
    uint32_t* pids = (uint32_t*)calloc((size_t)(hp ? hp : 1u), sizeof(uint32_t));
    if (!pids)
        return MDS_ERR_OOM;
    for (uint32_t i = 0; i < hp; i++) {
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
        memset(pbase, 0, mds_store_part_size(st));
        mds_part_release_rw(st, pid, 1);
        pids[i] = pid;
    }
    *out_hp = hp;
    *out_pids = pids;
    return MDS_OK;
}

static int mds_lru_rehash(mds_store_t* st, uint32_t new_cap)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    uint32_t old_hp = sm->hash_parts;
    uint32_t old_hc = sm->hash_cap;
    uint32_t np = sm->node_parts;

    uint32_t* npids = (uint32_t*)calloc((size_t)(np ? np : 1u), sizeof(uint32_t));
    uint32_t* old_hpids = (uint32_t*)calloc((size_t)(old_hp ? old_hp : 1u), sizeof(uint32_t));
    if (!npids || !old_hpids) {
        free(npids);
        free(old_hpids);
        return MDS_ERR_OOM;
    }
    if (np > 0u)
        memcpy(npids, mds_lru_node_pids(st), (size_t)np * sizeof(uint32_t));
    if (old_hp > 0u)
        memcpy(old_hpids, mds_lru_hash_pids(st, sm), (size_t)old_hp * sizeof(uint32_t));

    uint32_t new_hp = 0u;
    uint32_t* new_hpids = NULL;
    int rc = mds_lru_alloc_htable(st, new_cap, &new_hp, &new_hpids);
    if (rc != MDS_OK) {
        free(npids);
        free(old_hpids);
        return rc;
    }

    uint32_t mask = new_cap - 1u;
    uint32_t hsh = mds_lru_hshift(st);
    uint32_t hmask = (1u << hsh) - 1u;
    uint32_t live = 0u;
    mds_part_rc_t orc;
    mds_part_rc_init(&orc, st);
    if (old_hp > 0u && new_hp == 1u) {
        void* nbase = NULL;
        rc = mds_part_acquire_rw(st, new_hpids[0], &nbase);
        if (rc == MDS_OK) {
            mds_lru_hslot_t* nslots = (mds_lru_hslot_t*)nbase;
            for (uint32_t i = 0; i < old_hc && rc == MDS_OK; i++) {
                uint32_t pi = i >> hsh;
                if (pi >= old_hp)
                    break;
                rc = mds_part_rc_pin(&orc, old_hpids[pi]);
                if (rc != MDS_OK)
                    break;
                mds_lru_hslot_t sl = ((const mds_lru_hslot_t*)orc.base)[i & hmask];
                if (sl.state != 1u)
                    continue;
                uint32_t idx = (uint32_t)sl.hash & mask;
                uint32_t step = 0u;
                for (; step < new_cap; step++) {
                    if (nslots[idx].state == 0u) {
                        nslots[idx] = sl;
                        live++;
                        break;
                    }
                    idx = (idx + 1u) & mask;
                }
                if (step >= new_cap)
                    rc = MDS_ERR_CORRUPT;
            }
            mds_part_release_rw(st, new_hpids[0], 1);
        }
    } else {
        for (uint32_t i = 0; old_hp > 0u && i < old_hc && rc == MDS_OK; i++) {
            uint32_t pi = i >> hsh;
            if (pi >= old_hp)
                break;
            rc = mds_part_rc_pin(&orc, old_hpids[pi]);
            if (rc != MDS_OK)
                break;
            mds_lru_hslot_t sl = ((const mds_lru_hslot_t*)orc.base)[i & hmask];
            if (sl.state != 1u)
                continue;
            uint32_t idx = (uint32_t)sl.hash & mask;
            uint32_t step = 0u;
            for (; step < new_cap; step++) {
                uint32_t npi = idx >> hsh;
                if (npi >= new_hp) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                void* nbase = NULL;
                rc = mds_part_acquire_rw(st, new_hpids[npi], &nbase);
                if (rc != MDS_OK)
                    break;
                mds_lru_hslot_t* dst = &((mds_lru_hslot_t*)nbase)[idx & hmask];
                if (dst->state == 0u) {
                    *dst = sl;
                    mds_part_release_rw(st, new_hpids[npi], 1);
                    live++;
                    break;
                }
                mds_part_release_rw(st, new_hpids[npi], 0);
                idx = (idx + 1u) & mask;
            }
            if (rc == MDS_OK && step >= new_cap)
                rc = MDS_ERR_CORRUPT;
        }
    }
    mds_part_rc_done(&orc);

    if (rc != MDS_OK) {
        for (uint32_t i = 0; i < new_hp; i++)
            (void)mds_part_free(st, new_hpids[i]);
        free(new_hpids);
        free(npids);
        free(old_hpids);
        return rc;
    }

    rc = mds_store_routing_resize(st, (size_t)(np + new_hp) * sizeof(uint32_t));
    if (rc != MDS_OK) {
        for (uint32_t i = 0; i < new_hp; i++)
            (void)mds_part_free(st, new_hpids[i]);
        free(new_hpids);
        free(npids);
        free(old_hpids);
        return rc;
    }
    uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
    if (np > 0u)
        memcpy(rt, npids, (size_t)np * sizeof(uint32_t));
    memcpy(rt + np, new_hpids, (size_t)new_hp * sizeof(uint32_t));
    sm = mds_lru_sm(st);
    sm->hash_cap = new_cap;
    sm->hash_parts = new_hp;
    sm->hash_used = live;
    mds_store_mark_meta_dirty(st);

    for (uint32_t i = 0; i < old_hp; i++)
        (void)mds_part_free(st, old_hpids[i]);
    free(new_hpids);
    free(npids);
    free(old_hpids);
    return MDS_OK;
}

static uint64_t mds_lru_lkey_hash(const mds_lru_key_t* k)
{
    if (k->kind == (uint8_t)MDS_VAL_F64)
        return mds_mix64(mds_f64_to_ord(dval_as_f64(k->num_dv)) ^ 0x4000000000000004ull);
    uint64_t salt = (k->kind == (uint8_t)MDS_VAL_STR_REF) ? 0x5000000000000005ull : 0x6000000000000006ull;
    return mds_hash_bytes(k->raw, k->len) ^ salt;
}

static int mds_lru_lkey_eq(mds_store_t* st, dval_t dv, const mds_lru_key_t* k)
{
    uint8_t t = dval_tag(dv);
    if (k->kind == (uint8_t)MDS_VAL_F64)
        return t == (uint8_t)MDS_VAL_F64
            && mds_f64_to_ord(dval_as_f64(dv)) == mds_f64_to_ord(dval_as_f64(k->num_dv));
    if (k->kind == (uint8_t)MDS_VAL_STR_REF) {
        if (t == (uint8_t)MDS_VAL_STR_INLINE) {
            char tmp[15];
            size_t ilen = dval_inline_str_bytes(dv, tmp);
            return ilen == k->len && (k->len == 0u || memcmp(tmp, k->raw, k->len) == 0);
        }
        if (t != (uint8_t)MDS_VAL_STR_REF)
            return 0;
    } else {
        if (t != (uint8_t)MDS_VAL_BYTES_REF)
            return 0;
    }
    if (dval_ref_len(dv) != k->len)
        return 0;
    if (k->len == 0u)
        return 1;
    if ((dval_meta(dv) & MDS_VAL_META_CHUNKED) == 0u) {
        uint32_t pid = dval_ref_part(dv);
        const void* pbase = NULL;
        if (mds_part_acquire_ro(st, pid, &pbase) != MDS_OK)
            return 0;
        const mds_palloc_hdr_t* ph = (const mds_palloc_hdr_t*)pbase;
        uint32_t ulen = 0u;
        const void* ptr = (ph->part_size == mds_store_part_size(st))
            ? mds_palloc_ptr_const(pbase, dval_ref_off(dv), &ulen)
            : NULL;
        int eq = (ptr && ulen == k->len && memcmp(ptr, k->raw, k->len) == 0);
        mds_part_release_ro(st, pid);
        return eq;
    }
    uint8_t* buf = NULL;
    size_t blen = 0u;
    if (dval_read_payload(st, dv, &buf, &blen) != MDS_OK)
        return 0;
    int eq = (blen == k->len && memcmp(buf, k->raw, k->len) == 0);
    free(buf);
    return eq;
}

static int mds_lru_hash_find_lkey(mds_store_t* st, uint64_t h, const mds_lru_key_t* k,
    uint32_t* out_nid, mds_lru_node_t* out_nd, int* out_found)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return MDS_OK;
    const uint32_t* npids = mds_lru_node_pids(st);
    const uint32_t* hpids = npids + sm->node_parts;
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hsh = mds_lru_hshift(st);
    uint32_t hmask = (1u << hsh) - 1u;
    uint32_t nsh = mds_lru_nshift(st);
    uint32_t nmask = (1u << nsh) - 1u;
    uint32_t idx = (uint32_t)h & mask;

    mds_part_rc_t hrc;
    mds_part_rc_t nrc;
    mds_part_rc_init(&hrc, st);
    mds_part_rc_init(&nrc, st);
    int rc = MDS_OK;
    for (uint32_t step = 0; step < sm->hash_cap; step++) {
        uint32_t hpi = idx >> hsh;
        if (__builtin_expect(hpi >= sm->hash_parts, 0)) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        rc = mds_part_rc_pin(&hrc, hpids[hpi]);
        if (rc != MDS_OK)
            break;
        mds_lru_hslot_t sl = ((const mds_lru_hslot_t*)hrc.base)[idx & hmask];
        if (sl.state == 0u)
            break;
        if (sl.state == 1u && sl.hash == h) {
            uint32_t nid = sl.node_id;
            uint32_t npi = nid >> nsh;
            if (__builtin_expect(nid >= sm->node_used || npi >= sm->node_parts, 0)) {
                rc = MDS_ERR_CORRUPT;
                break;
            }
            rc = mds_part_rc_pin(&nrc, npids[npi]);
            if (rc != MDS_OK)
                break;
            mds_lru_node_t nd = ((const mds_lru_node_t*)nrc.base)[nid & nmask];
            if (mds_lru_lkey_eq(st, nd.key, k)) {
                if (out_nid)
                    *out_nid = nid;
                if (out_nd)
                    *out_nd = nd;
                *out_found = 1;
                break;
            }
        }
        idx = (idx + 1u) & mask;
    }
    mds_part_rc_done(&nrc);
    mds_part_rc_done(&hrc);
    return rc;
}

static int mds_lru_hash_find(mds_store_t* st, uint64_t h, dval_t key, uint32_t* out_slot, uint32_t* out_nid, int* out_found)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return MDS_OK;
    const uint32_t* npids = mds_lru_node_pids(st);
    const uint32_t* hpids = npids + sm->node_parts;
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hsh = mds_lru_hshift(st);
    uint32_t hmask = (1u << hsh) - 1u;
    uint32_t nsh = mds_lru_nshift(st);
    uint32_t nmask = (1u << nsh) - 1u;
    uint32_t idx = (uint32_t)h & mask;
    uint32_t first_tomb = MDS_INVALID_ID;

    mds_part_rc_t hrc;
    mds_part_rc_t nrc;
    mds_part_rc_init(&hrc, st);
    mds_part_rc_init(&nrc, st);
    int rc = MDS_OK;
    for (uint32_t step = 0; step < sm->hash_cap; step++) {
        uint32_t hpi = idx >> hsh;
        if (__builtin_expect(hpi >= sm->hash_parts, 0)) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        rc = mds_part_rc_pin(&hrc, hpids[hpi]);
        if (rc != MDS_OK)
            break;
        mds_lru_hslot_t sl = ((const mds_lru_hslot_t*)hrc.base)[idx & hmask];
        if (sl.state == 0u) {
            if (out_slot)
                *out_slot = (first_tomb != MDS_INVALID_ID) ? first_tomb : idx;
            goto done;
        }
        if (sl.state == 2u) {
            if (first_tomb == MDS_INVALID_ID)
                first_tomb = idx;
        } else if (sl.hash == h) {
            uint32_t nid = sl.node_id;
            uint32_t npi = nid >> nsh;
            if (__builtin_expect(nid >= sm->node_used || npi >= sm->node_parts, 0)) {
                rc = MDS_ERR_CORRUPT;
                break;
            }
            rc = mds_part_rc_pin(&nrc, npids[npi]);
            if (rc != MDS_OK)
                break;
            mds_lru_node_t nd = ((const mds_lru_node_t*)nrc.base)[nid & nmask];
            if (dval_eq(st, nd.key, key)) {
                if (out_slot)
                    *out_slot = idx;
                if (out_nid)
                    *out_nid = nid;
                *out_found = 1;
                goto done;
            }
        }
        idx = (idx + 1u) & mask;
    }
    if (rc == MDS_OK && out_slot)
        *out_slot = first_tomb;
done:
    mds_part_rc_done(&nrc);
    mds_part_rc_done(&hrc);
    return rc;
}

static int mds_lru_hash_del_nid(mds_store_t* st, uint64_t h, uint32_t nid)
{
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return MDS_OK;
    const uint32_t* hpids = mds_lru_hash_pids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hsh = mds_lru_hshift(st);
    uint32_t hmask = (1u << hsh) - 1u;
    uint32_t idx = (uint32_t)h & mask;
    if (sm->hash_parts == 1u) {
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, hpids[0], &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_lru_hslot_t* slots = (mds_lru_hslot_t*)pbase;
        int dirty = 0;
        for (uint32_t step = 0; step < sm->hash_cap; step++) {
            if (slots[idx].state == 0u)
                break;
            if (slots[idx].state == 1u && slots[idx].node_id == nid) {
                slots[idx].state = 2u;
                slots[idx].node_id = MDS_INVALID_ID;
                dirty = 1;
                break;
            }
            idx = (idx + 1u) & mask;
        }
        mds_part_release_rw(st, hpids[0], dirty);
        return MDS_OK;
    }
    for (uint32_t step = 0; step < sm->hash_cap; step++) {
        uint32_t hpi = idx >> hsh;
        if (hpi >= sm->hash_parts)
            return MDS_ERR_CORRUPT;
        uint32_t pid = hpids[hpi];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_lru_hslot_t* sl = &((mds_lru_hslot_t*)pbase)[idx & hmask];
        if (sl->state == 0u) {
            mds_part_release_rw(st, pid, 0);
            return MDS_OK;
        }
        if (sl->state == 1u && sl->node_id == nid) {
            sl->state = 2u;
            sl->node_id = MDS_INVALID_ID;
            mds_part_release_rw(st, pid, 1);
            return MDS_OK;
        }
        mds_part_release_rw(st, pid, 0);
        idx = (idx + 1u) & mask;
    }
    return MDS_OK;
}

static int mds_lru_alloc_node(mds_store_t* st, uint32_t* out_nid)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->free_head != MDS_INVALID_ID) {
        uint32_t nid = sm->free_head;
        mds_lru_node_t nd;
        int rc = mds_lru_read_node(st, nid, &nd);
        if (rc != MDS_OK)
            return rc;
        sm->free_head = nd.next;
        *out_nid = nid;
        return MDS_OK;
    }
    uint32_t nid = sm->node_used;
    if (nid == UINT32_MAX)
        return MDS_ERR_FULL;
    uint32_t pi = nid >> mds_lru_nshift(st);
    if (pi >= sm->node_parts) {
        uint32_t new_pid = MDS_INVALID_ID;
        int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &new_pid);
        if (rc != MDS_OK)
            return rc;
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, new_pid, &pbase);
        if (rc != MDS_OK) {
            (void)mds_part_free(st, new_pid);
            return rc;
        }
        memset(pbase, 0, mds_store_part_size(st));
        mds_part_release_rw(st, new_pid, 1);

        uint32_t old_np = sm->node_parts;
        uint32_t hp = sm->hash_parts;
        uint32_t* hpids = (uint32_t*)calloc((size_t)(hp ? hp : 1u), sizeof(uint32_t));
        if (!hpids) {
            (void)mds_part_free(st, new_pid);
            return MDS_ERR_OOM;
        }
        if (hp > 0u)
            memcpy(hpids, mds_lru_hash_pids(st, sm), (size_t)hp * sizeof(uint32_t));
        rc = mds_store_routing_resize(st, (size_t)(old_np + 1u + hp) * sizeof(uint32_t));
        if (rc != MDS_OK) {
            free(hpids);
            (void)mds_part_free(st, new_pid);
            return rc;
        }
        uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
        rt[old_np] = new_pid;
        if (hp > 0u)
            memcpy(rt + old_np + 1u, hpids, (size_t)hp * sizeof(uint32_t));
        free(hpids);
        sm = mds_lru_sm(st);
        sm->node_parts = old_np + 1u;
    }
    sm->node_used++;
    *out_nid = nid;
    return MDS_OK;
}

static int mds_lru_dll_unlink(mds_store_t* st, uint32_t nid, const mds_lru_node_t* nd)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (nd->prev != MDS_INVALID_ID) {
        mds_lru_node_t p;
        int rc = mds_lru_read_node(st, nd->prev, &p);
        if (rc != MDS_OK)
            return rc;
        p.next = nd->next;
        rc = mds_lru_write_node(st, nd->prev, &p);
        if (rc != MDS_OK)
            return rc;
    } else {
        sm->head = nd->next;
    }
    if (nd->next != MDS_INVALID_ID) {
        mds_lru_node_t nx;
        int rc = mds_lru_read_node(st, nd->next, &nx);
        if (rc != MDS_OK)
            return rc;
        nx.prev = nd->prev;
        rc = mds_lru_write_node(st, nd->next, &nx);
        if (rc != MDS_OK)
            return rc;
    } else {
        sm->tail = nd->prev;
    }
    (void)nid;
    return MDS_OK;
}

static int mds_lru_dll_push_front(mds_store_t* st, uint32_t nid, mds_lru_node_t* nd)
{
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    nd->prev = MDS_INVALID_ID;
    nd->next = sm->head;
    if (sm->head != MDS_INVALID_ID) {
        mds_lru_node_t old_h;
        int rc = mds_lru_read_node(st, sm->head, &old_h);
        if (rc != MDS_OK)
            return rc;
        old_h.prev = nid;
        rc = mds_lru_write_node(st, sm->head, &old_h);
        if (rc != MDS_OK)
            return rc;
    } else {
        sm->tail = nid;
    }
    sm->head = nid;
    return mds_lru_write_node(st, nid, nd);
}

static int mds_lru_drop_node(mds_store_t* st, uint32_t nid, int release_vals, dval_t* out_k, dval_t* out_v)
{
    mds_lru_node_t nd;
    int rc = mds_lru_read_node(st, nid, &nd);
    if (rc != MDS_OK)
        return rc;
    rc = mds_lru_dll_unlink(st, nid, &nd);
    if (rc != MDS_OK)
        return rc;
    rc = mds_lru_hash_del_nid(st, nd.hash, nid);
    if (rc != MDS_OK)
        return rc;

    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->size > 0u)
        sm->size--;
    if (sm->calc_size >= (uint64_t)nd.entry_size)
        sm->calc_size -= (uint64_t)nd.entry_size;
    else
        sm->calc_size = 0u;

    dval_t k = nd.key;
    dval_t v = nd.val;
    memset(&nd, 0, sizeof(nd));
    nd.next = sm->free_head;
    nd.prev = MDS_INVALID_ID;
    sm->free_head = nid;
    rc = mds_lru_write_node(st, nid, &nd);
    if (rc != MDS_OK)
        return rc;
    mds_store_mark_meta_dirty(st);

    if (out_k)
        *out_k = k;
    if (out_v)
        *out_v = v;
    if (release_vals) {
        if (dval_is_ref(k))
            dval_release(st, k);
        if (dval_is_ref(v))
            dval_release(st, v);
    }
    return MDS_OK;
}

int mds_lru_init(mds_store_t* st, uint32_t capacity, uint64_t default_ttl_ms, uint64_t max_size, uint32_t flags)
{
    if (!st || capacity == 0u)
        return MDS_ERR_INVALID;
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    if (sm->magic == MDS_LRU_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_LRU_MAGIC;
    sm->flags = flags;
    sm->capacity = capacity;
    sm->head = MDS_INVALID_ID;
    sm->tail = MDS_INVALID_ID;
    sm->free_head = MDS_INVALID_ID;
    sm->node_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_lru_node_t);
    sm->hash_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_lru_hslot_t);
    sm->active_blob_part = MDS_INVALID_ID;
    sm->default_ttl_ms = default_ttl_ms;
    sm->max_size = max_size;

    uint32_t hcap = 16u;
    while (hcap < capacity * 2u && hcap < 64u)
        hcap <<= 1;
    int rc = mds_lru_rehash(st, hcap);
    if (rc != MDS_OK)
        return rc;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint32_t* mds_lru_blob_part_ptr(mds_store_t* st)
{
    return &mds_lru_sm(st)->active_blob_part;
}

static uint64_t mds_lru_sat_add(uint64_t a, uint64_t b)
{
    return (a > UINT64_MAX - b) ? UINT64_MAX : (a + b);
}

int mds_lru_get(mds_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int touch, dval_t* out_val,
    int* out_found, int* out_release_val)
{
    if (!st || !key || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    if (out_release_val)
        *out_release_val = 0;
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    uint64_t h = mds_lru_lkey_hash(key);
    uint32_t nid = MDS_INVALID_ID;
    mds_lru_node_t nd;
    int found = 0;
    int rc = mds_lru_hash_find_lkey(st, h, key, &nid, &nd, &found);
    if (rc != MDS_OK)
        return rc;
    if (!found) {
        if (touch && !mds_store_is_readonly(st)) {
            sm->misses++;
            mds_store_mark_meta_dirty(st);
        }
        return MDS_OK;
    }

    int is_expired = (nd.expire_ms != 0u && now_ms >= nd.expire_ms);
    if (is_expired) {
        if ((sm->flags & MDS_LRU_FLAG_ALLOW_STALE) != 0u) {
            if (out_val)
                *out_val = nd.val;
            *out_found = 1;
            if (touch && !mds_store_is_readonly(st)) {
                sm->expired++;
                dval_t drop_k = dval_undef();
                dval_t drop_v = dval_undef();
                rc = mds_lru_drop_node(st, nid, 0, &drop_k, &drop_v);
                if (rc != MDS_OK)
                    return rc;
                if (dval_is_ref(drop_k))
                    dval_release(st, drop_k);
                if (out_release_val) {
                    *out_release_val = dval_is_ref(drop_v) ? 1 : 0;
                } else if (dval_is_ref(drop_v)) {
                    dval_release(st, drop_v);
                }
            }
            return MDS_OK;
        }
        if (touch && !mds_store_is_readonly(st)) {
            sm->expired++;
            sm->misses++;
            rc = mds_lru_drop_node(st, nid, 1, NULL, NULL);
            if (rc != MDS_OK)
                return rc;
        }
        return MDS_OK;
    }

    if (out_val)
        *out_val = nd.val;
    *out_found = 1;
    if (touch && !mds_store_is_readonly(st)) {
        sm->hits++;
        if ((sm->flags & MDS_LRU_FLAG_UPDATE_AGE) != 0u && sm->default_ttl_ms > 0u)
            nd.expire_ms = mds_lru_sat_add(now_ms, sm->default_ttl_ms);
        if (sm->head != nid) {
            if (sm->node_parts == 1u) {
                if (nid >= sm->node_used || nd.prev == nid || nd.next == nid
                    || (nd.prev != MDS_INVALID_ID && nd.prev >= sm->node_used)
                    || (nd.next != MDS_INVALID_ID && nd.next >= sm->node_used)
                    || (sm->head != MDS_INVALID_ID && sm->head >= sm->node_used))
                    return MDS_ERR_CORRUPT;
                uint32_t npid = mds_lru_node_pids(st)[0];
                void* npbase = NULL;
                rc = mds_part_acquire_rw(st, npid, &npbase);
                if (rc != MDS_OK)
                    return rc;
                mds_lru_node_t* nodes = (mds_lru_node_t*)npbase;
                if (nd.prev != MDS_INVALID_ID)
                    nodes[nd.prev].next = nd.next;
                else
                    sm->head = nd.next;
                if (nd.next != MDS_INVALID_ID)
                    nodes[nd.next].prev = nd.prev;
                else
                    sm->tail = nd.prev;
                nodes[nid].prev = MDS_INVALID_ID;
                nodes[nid].next = sm->head;
                nodes[nid].expire_ms = nd.expire_ms;
                if (sm->head != MDS_INVALID_ID)
                    nodes[sm->head].prev = nid;
                else
                    sm->tail = nid;
                sm->head = nid;
                mds_part_release_rw(st, npid, 1);
            } else {
                rc = mds_lru_dll_unlink(st, nid, &nd);
                if (rc != MDS_OK)
                    return rc;
                rc = mds_lru_dll_push_front(st, nid, &nd);
                if (rc != MDS_OK)
                    return rc;
            }
        } else if ((sm->flags & MDS_LRU_FLAG_UPDATE_AGE) != 0u && sm->default_ttl_ms > 0u) {
            rc = mds_lru_write_node(st, nid, &nd);
            if (rc != MDS_OK)
                return rc;
        }
        mds_store_mark_meta_dirty(st);
    }
    return MDS_OK;
}

int mds_lru_put(mds_store_t* st, dval_t key, dval_t val, uint64_t now_ms, int has_ttl, uint64_t ttl_ms,
    uint32_t entry_size, mds_lru_kv_t** out_evicted, size_t* out_evicted_n)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_evicted)
        *out_evicted = NULL;
    if (out_evicted_n)
        *out_evicted_n = 0u;

    mds_lru_smeta_t* sm = mds_lru_sm(st);
    uint64_t use_ttl = has_ttl ? ttl_ms : sm->default_ttl_ms;
    uint64_t exp_ms = use_ttl > 0u ? mds_lru_sat_add(now_ms, use_ttl) : 0u;

    uint64_t h = dval_hash(st, key);
    uint32_t slot = MDS_INVALID_ID;
    uint32_t nid = MDS_INVALID_ID;
    int found = 0;
    int rc = mds_lru_hash_find(st, h, key, &slot, &nid, &found);
    if (rc != MDS_OK)
        return rc;

    // Entry larger than maxSize is not stored and drops any existing entry
    if (sm->max_size > 0u && (uint64_t)entry_size > sm->max_size) {
        if (found)
            (void)mds_lru_drop_node(st, nid, 1, NULL, NULL);
        if (dval_is_ref(key))
            dval_release(st, key);
        if (dval_is_ref(val))
            dval_release(st, val);
        return MDS_OK;
    }

    if (found) {
        mds_lru_node_t nd;
        rc = mds_lru_read_node(st, nid, &nd);
        if (rc != MDS_OK)
            return rc;
        dval_t old_v = nd.val;
        uint32_t old_sz = nd.entry_size;
        if (dval_is_ref(key) && (key.lo != nd.key.lo || key.hi != nd.key.hi))
            dval_release(st, key);
        nd.val = val;
        nd.entry_size = entry_size;
        nd.expire_ms = exp_ms;
        if (sm->calc_size >= (uint64_t)old_sz)
            sm->calc_size -= (uint64_t)old_sz;
        else
            sm->calc_size = 0u;
        sm->calc_size += (uint64_t)entry_size;

        if (sm->head != nid) {
            rc = mds_lru_dll_unlink(st, nid, &nd);
            if (rc != MDS_OK)
                return rc;
            rc = mds_lru_dll_push_front(st, nid, &nd);
            if (rc != MDS_OK)
                return rc;
        } else {
            rc = mds_lru_write_node(st, nid, &nd);
            if (rc != MDS_OK)
                return rc;
        }
        if (dval_is_ref(old_v) && (old_v.lo != val.lo || old_v.hi != val.hi))
            dval_release(st, old_v);
    } else {
        if ((uint64_t)(sm->hash_used + 1u) * 10u >= (uint64_t)sm->hash_cap * 7u) {
            uint32_t new_cap = sm->hash_cap;
            if ((uint64_t)(sm->size + 1u) * 2u >= (uint64_t)sm->hash_cap) {
                if (sm->hash_cap >= (1u << 30))
                    return MDS_ERR_FULL;
                new_cap = sm->hash_cap << 1;
            }
            rc = mds_lru_rehash(st, new_cap);
            if (rc != MDS_OK)
                return rc;
            rc = mds_lru_hash_find(st, h, key, &slot, &nid, &found);
            if (rc != MDS_OK)
                return rc;
        }
        if (slot == MDS_INVALID_ID)
            return MDS_ERR_CORRUPT;
        rc = mds_lru_alloc_node(st, &nid);
        if (rc != MDS_OK)
            return rc;
        sm = mds_lru_sm(st);
        mds_lru_node_t nd;
        memset(&nd, 0, sizeof(nd));
        nd.key = key;
        nd.val = val;
        nd.entry_size = entry_size;
        nd.state = 1u;
        nd.expire_ms = exp_ms;
        nd.hash = h;
        rc = mds_lru_dll_push_front(st, nid, &nd);
        if (rc != MDS_OK)
            return rc;

        const uint32_t* hpids = mds_lru_hash_pids(st, sm);
        uint32_t hsh = mds_lru_hshift(st);
        uint32_t hpi = slot >> hsh;
        if (hpi >= sm->hash_parts)
            return MDS_ERR_CORRUPT;
        uint32_t hpid = hpids[hpi];
        void* hbase = NULL;
        rc = mds_part_acquire_rw(st, hpid, &hbase);
        if (rc != MDS_OK)
            return rc;
        mds_lru_hslot_t* dst = &((mds_lru_hslot_t*)hbase)[slot & ((1u << hsh) - 1u)];
        if (dst->state == 0u)
            sm->hash_used++;
        dst->hash = h;
        dst->node_id = nid;
        dst->state = 1u;
        mds_part_release_rw(st, hpid, 1);

        sm->size++;
        sm->calc_size += (uint64_t)entry_size;
    }

    // Evict from LRU tail while over capacity or maxSize (never evict the entry just inserted at head)
    mds_lru_kv_t* ev = NULL;
    size_t ev_n = 0u, ev_cap = 0u;
    sm = mds_lru_sm(st);
    while (sm->tail != MDS_INVALID_ID && sm->tail != nid
        && (sm->size > sm->capacity || (sm->max_size > 0u && sm->calc_size > sm->max_size))) {
        uint32_t victim = sm->tail;
        dval_t vk = dval_undef(), vv = dval_undef();
        int keep_ev = (out_evicted != NULL);
        rc = mds_lru_drop_node(st, victim, keep_ev ? 0 : 1, &vk, &vv);
        if (rc != MDS_OK)
            break;
        sm = mds_lru_sm(st);
        sm->evictions++;
        if (keep_ev) {
            if (ev_n == ev_cap) {
                size_t nc = ev_cap ? (ev_cap << 1) : 8u;
                mds_lru_kv_t* ne = ev ? (mds_lru_kv_t*)realloc(ev, nc * sizeof(mds_lru_kv_t))
                                      : (mds_lru_kv_t*)malloc(nc * sizeof(mds_lru_kv_t));
                if (!ne) {
                    if (dval_is_ref(vk))
                        dval_release(st, vk);
                    if (dval_is_ref(vv))
                        dval_release(st, vv);
                    continue;
                }
                ev = ne;
                ev_cap = nc;
            }
            ev[ev_n].key = vk;
            ev[ev_n].val = vv;
            ev_n++;
        }
    }
    mds_store_mark_meta_dirty(st);
    if (out_evicted)
        *out_evicted = ev;
    if (out_evicted_n)
        *out_evicted_n = ev_n;
    return rc;
}

int mds_lru_has(mds_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int* out_has)
{
    if (!st || !key || !out_has)
        return MDS_ERR_INVALID;
    *out_has = 0;
    uint64_t h = mds_lru_lkey_hash(key);
    uint32_t nid = MDS_INVALID_ID;
    mds_lru_node_t nd;
    int found = 0;
    int rc = mds_lru_hash_find_lkey(st, h, key, &nid, &nd, &found);
    if (rc != MDS_OK || !found)
        return rc;
    if (nd.expire_ms != 0u && now_ms >= nd.expire_ms)
        return MDS_OK;
    *out_has = 1;
    return MDS_OK;
}

int mds_lru_del(mds_store_t* st, const mds_lru_key_t* key, int* out_existed)
{
    if (!st || !key || !out_existed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_existed = 0;
    uint64_t h = mds_lru_lkey_hash(key);
    uint32_t nid = MDS_INVALID_ID;
    int found = 0;
    int rc = mds_lru_hash_find_lkey(st, h, key, &nid, NULL, &found);
    if (rc != MDS_OK || !found)
        return rc;
    rc = mds_lru_drop_node(st, nid, 1, NULL, NULL);
    if (rc != MDS_OK)
        return rc;
    *out_existed = 1;
    return MDS_OK;
}

int mds_lru_rem_ttl(mds_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int* out_found, int* out_infinite, uint64_t* out_ms)
{
    if (!st || !key || !out_found || !out_infinite || !out_ms)
        return MDS_ERR_INVALID;
    *out_found = 0;
    *out_infinite = 0;
    *out_ms = 0u;
    uint64_t h = mds_lru_lkey_hash(key);
    uint32_t nid = MDS_INVALID_ID;
    mds_lru_node_t nd;
    int found = 0;
    int rc = mds_lru_hash_find_lkey(st, h, key, &nid, &nd, &found);
    if (rc != MDS_OK || !found)
        return rc;
    if (nd.expire_ms == 0u) {
        *out_found = 1;
        *out_infinite = 1;
        return MDS_OK;
    }
    if (now_ms >= nd.expire_ms)
        return MDS_OK;
    *out_found = 1;
    *out_ms = nd.expire_ms - now_ms;
    return MDS_OK;
}

int mds_lru_purge_expired(mds_store_t* st, uint64_t now_ms, uint32_t* out_removed)
{
    if (!st || !out_removed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_removed = 0u;
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    uint32_t max_steps = sm->size;
    uint32_t cur = sm->head;
    uint32_t rem = 0u;
    for (uint32_t steps = 0u; cur != MDS_INVALID_ID; steps++) {
        if (steps >= max_steps)
            return MDS_ERR_CORRUPT;
        mds_lru_node_t nd;
        int rc = mds_lru_read_node(st, cur, &nd);
        if (rc != MDS_OK)
            return rc;
        uint32_t next = nd.next;
        if (nd.expire_ms != 0u && now_ms >= nd.expire_ms) {
            rc = mds_lru_drop_node(st, cur, 1, NULL, NULL);
            if (rc != MDS_OK)
                return rc;
            sm = mds_lru_sm(st);
            sm->expired++;
            rem++;
        }
        cur = next;
    }
    *out_removed = rem;
    return MDS_OK;
}

int mds_lru_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_lru_smeta_t saved = *mds_lru_sm(st);
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    mds_lru_smeta_t* sm = mds_lru_sm(st);
    memset(sm, 0, sizeof(*sm));
    int rc = mds_lru_init(st, saved.capacity, saved.default_ttl_ms, saved.max_size, saved.flags);
    if (rc != MDS_OK)
        return rc;
    sm = mds_lru_sm(st);
    sm->hits = saved.hits;
    sm->misses = saved.misses;
    sm->evictions = saved.evictions;
    sm->expired = saved.expired;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_lru_entries(mds_store_t* st, uint64_t now_ms, int reverse, mds_lru_kv_t** out_items, size_t* out_n)
{
    if (!st || !out_items || !out_n)
        return MDS_ERR_INVALID;
    *out_items = NULL;
    *out_n = 0u;
    const mds_lru_smeta_t* sm = mds_lru_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    mds_lru_kv_t* arr = (mds_lru_kv_t*)malloc((size_t)sm->size * sizeof(mds_lru_kv_t));
    if (!arr)
        return MDS_ERR_OOM;
    const uint32_t* npids = mds_lru_node_pids(st);
    uint32_t nsh = mds_lru_nshift(st);
    uint32_t nmask = (1u << nsh) - 1u;
    mds_part_rc_t nrc;
    mds_part_rc_init(&nrc, st);
    uint32_t cur = reverse ? sm->tail : sm->head;
    size_t n = 0u;
    int rc = MDS_OK;
    for (uint32_t steps = 0u; cur != MDS_INVALID_ID && steps < sm->size; steps++) {
        uint32_t pi = cur >> nsh;
        if (cur >= sm->node_used || pi >= sm->node_parts) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        rc = mds_part_rc_pin(&nrc, npids[pi]);
        if (rc != MDS_OK)
            break;
        mds_lru_node_t nd = ((const mds_lru_node_t*)nrc.base)[cur & nmask];
        if (nd.expire_ms == 0u || now_ms < nd.expire_ms) {
            arr[n].key = nd.key;
            arr[n].val = nd.val;
            n++;
        }
        cur = reverse ? nd.prev : nd.next;
    }
    mds_part_rc_done(&nrc);
    if (rc != MDS_OK) {
        free(arr);
        return rc;
    }
    *out_items = arr;
    *out_n = n;
    return MDS_OK;
}
