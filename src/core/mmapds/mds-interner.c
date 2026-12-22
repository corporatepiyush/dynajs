#include "mds-interner.h"

#include <stdlib.h>

static const uint32_t* mds_in_id_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_in_hash_pids(const mds_store_t* st, const mds_intern_smeta_t* sm)
{
    return mds_in_id_pids(st) + sm->id_parts;
}

static inline uint32_t mds_in_shift(const mds_store_t* st)
{
    return mds_store_part_shift(st) - 4u;
}

static int mds_in_read_id(mds_store_t* st, uint32_t id, mds_intern_id_rec_t* out)
{
    const mds_intern_smeta_t* sm = (const mds_intern_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_in_shift(st);
    uint32_t pi = id >> sh;
    if (id >= sm->size || pi >= sm->id_parts)
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_in_id_pids(st)[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_intern_id_rec_t*)pbase)[id & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_in_write_id(mds_store_t* st, uint32_t id, const mds_intern_id_rec_t* rec)
{
    const mds_intern_smeta_t* sm = (const mds_intern_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_in_shift(st);
    uint32_t pi = id >> sh;
    if (pi >= sm->id_parts)
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_in_id_pids(st)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_intern_id_rec_t*)pbase)[id & ((1u << sh) - 1u)] = *rec;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_in_str_eq(mds_store_t* st, uint32_t id, const char* s, size_t len, int* out_eq)
{
    mds_intern_id_rec_t rec;
    int rc = mds_in_read_id(st, id, &rec);
    if (rc != MDS_OK)
        return rc;
    if (rec.len != len) {
        *out_eq = 0;
        return MDS_OK;
    }
    if (len == 0u) {
        *out_eq = 1;
        return MDS_OK;
    }
    if ((uint64_t)rec.off + (uint64_t)rec.len > (uint64_t)mds_store_part_size(st))
        return MDS_ERR_CORRUPT;
    const void* pbase = NULL;
    rc = mds_part_acquire_ro(st, rec.part_id, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out_eq = (memcmp(((const uint8_t*)pbase) + rec.off, s, len) == 0) ? 1 : 0;
    mds_part_release_ro(st, rec.part_id);
    return MDS_OK;
}

static int mds_in_alloc_hash_table(mds_store_t* st, uint32_t new_cap, uint32_t* out_parts, uint32_t** out_pids)
{
    uint32_t sh = mds_in_shift(st);
    uint32_t epp = 1u << sh;
    uint32_t np = (new_cap + epp - 1u) >> sh;
    uint32_t* pids = (uint32_t*)malloc((size_t)np * sizeof(uint32_t));
    if (!pids)
        return MDS_ERR_OOM;
    for (uint32_t p = 0; p < np; p++) {
        int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pids[p]);
        if (rc != MDS_OK) {
            for (uint32_t k = 0; k < p; k++)
                (void)mds_part_free(st, pids[k]);
            free(pids);
            return rc;
        }
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pids[p], &pbase);
        if (rc != MDS_OK) {
            for (uint32_t k = 0; k <= p; k++)
                (void)mds_part_free(st, pids[k]);
            free(pids);
            return rc;
        }
        memset(pbase, 0, mds_store_part_size(st));
        mds_part_release_rw(st, pids[p], 1);
    }
    *out_parts = np;
    *out_pids = pids;
    return MDS_OK;
}

static int mds_in_rehash(mds_store_t* st, uint32_t new_cap)
{
    mds_intern_smeta_t* sm = (mds_intern_smeta_t*)mds_store_smeta(st);
    uint32_t old_hp = sm->hash_parts;
    uint32_t old_hc = sm->hash_cap;
    uint32_t id_parts = sm->id_parts;

    uint32_t* old_hpids = (uint32_t*)calloc((size_t)(old_hp ? old_hp : 1u), sizeof(uint32_t));
    uint32_t* id_pids = (uint32_t*)calloc((size_t)(id_parts ? id_parts : 1u), sizeof(uint32_t));
    if (!old_hpids || !id_pids) {
        free(old_hpids);
        free(id_pids);
        return MDS_ERR_OOM;
    }
    if (id_parts > 0u)
        memcpy(id_pids, mds_in_id_pids(st), (size_t)id_parts * sizeof(uint32_t));
    if (old_hp > 0u)
        memcpy(old_hpids, mds_in_hash_pids(st, sm), (size_t)old_hp * sizeof(uint32_t));

    uint32_t new_hp = 0u;
    uint32_t* new_hpids = NULL;
    int rc = mds_in_alloc_hash_table(st, new_cap, &new_hp, &new_hpids);
    if (rc != MDS_OK) {
        free(old_hpids);
        free(id_pids);
        return rc;
    }

    // Reinsert all existing occupied hash slots from old table into new table
    uint32_t mask = new_cap - 1u;
    uint32_t sh = mds_in_shift(st);
    uint32_t smask = (1u << sh) - 1u;
    mds_part_rc_t orc;
    mds_part_rc_init(&orc, st);
    if (old_hp > 0u && new_hp == 1u) {
        void* nbase = NULL;
        rc = mds_part_acquire_rw(st, new_hpids[0], &nbase);
        if (rc == MDS_OK) {
            mds_intern_hslot_t* nslots = (mds_intern_hslot_t*)nbase;
            for (uint32_t i = 0; i < old_hc && rc == MDS_OK; i++) {
                uint32_t pi = i >> sh;
                if (pi >= old_hp)
                    break;
                rc = mds_part_rc_pin(&orc, old_hpids[pi]);
                if (rc != MDS_OK)
                    break;
                mds_intern_hslot_t sl = ((const mds_intern_hslot_t*)orc.base)[i & smask];
                if (sl.state == 0u)
                    continue;
                uint32_t idx = (uint32_t)sl.hash & mask;
                uint32_t step = 0u;
                for (; step < new_cap; step++) {
                    if (nslots[idx].state == 0u) {
                        nslots[idx] = sl;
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
            uint32_t pi = i >> sh;
            if (pi >= old_hp)
                break;
            rc = mds_part_rc_pin(&orc, old_hpids[pi]);
            if (rc != MDS_OK)
                break;
            mds_intern_hslot_t sl = ((const mds_intern_hslot_t*)orc.base)[i & smask];
            if (sl.state == 0u)
                continue;
            uint32_t idx = (uint32_t)sl.hash & mask;
            uint32_t step = 0u;
            for (; step < new_cap; step++) {
                uint32_t npi = idx >> sh;
                if (npi >= new_hp) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                void* nbase = NULL;
                rc = mds_part_acquire_rw(st, new_hpids[npi], &nbase);
                if (rc != MDS_OK)
                    break;
                mds_intern_hslot_t* dst = &((mds_intern_hslot_t*)nbase)[idx & smask];
                if (dst->state == 0u) {
                    *dst = sl;
                    mds_part_release_rw(st, new_hpids[npi], 1);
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

    if (rc == MDS_OK) {
        rc = mds_store_routing_resize(st, (size_t)(id_parts + new_hp) * sizeof(uint32_t));
        if (rc == MDS_OK) {
            uint32_t* rout = (uint32_t*)mds_store_routing_ptr(st, NULL);
            if (id_parts > 0u)
                memcpy(rout, id_pids, (size_t)id_parts * sizeof(uint32_t));
            memcpy(rout + id_parts, new_hpids, (size_t)new_hp * sizeof(uint32_t));
            sm = (mds_intern_smeta_t*)mds_store_smeta(st);
            sm->hash_parts = new_hp;
            sm->hash_cap = new_cap;
            mds_store_mark_meta_dirty(st);
            for (uint32_t p = 0; p < old_hp; p++)
                (void)mds_part_free(st, old_hpids[p]);
        }
    }
    if (rc != MDS_OK) {
        for (uint32_t p = 0; p < new_hp; p++)
            (void)mds_part_free(st, new_hpids[p]);
    }
    free(new_hpids);
    free(old_hpids);
    free(id_pids);
    return rc;
}

int mds_intern_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_intern_smeta_t* sm = (mds_intern_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_INTERN_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t psize = mds_store_part_size(st);
    uint32_t id_epp = psize / (uint32_t)sizeof(mds_intern_id_rec_t);
    uint32_t hash_epp = psize / (uint32_t)sizeof(mds_intern_hslot_t);
    uint32_t init_cap = hash_epp;
    if (init_cap < 1024u)
        init_cap = 1024u;

    uint32_t id_pid = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &id_pid);
    if (rc != MDS_OK)
        return rc;
    uint32_t hp = 0u;
    uint32_t* hpids = NULL;
    rc = mds_in_alloc_hash_table(st, init_cap, &hp, &hpids);
    if (rc != MDS_OK)
        return rc;

    rc = mds_store_routing_resize(st, (size_t)(1u + hp) * sizeof(uint32_t));
    if (rc != MDS_OK) {
        free(hpids);
        return rc;
    }
    uint32_t* rout = (uint32_t*)mds_store_routing_ptr(st, NULL);
    rout[0] = id_pid;
    memcpy(rout + 1u, hpids, (size_t)hp * sizeof(uint32_t));
    free(hpids);

    sm = (mds_intern_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_INTERN_MAGIC;
    sm->size = 0u;
    sm->id_parts = 1u;
    sm->id_epp = id_epp;
    sm->hash_parts = hp;
    sm->hash_epp = hash_epp;
    sm->hash_cap = init_cap;
    sm->active_str_part = MDS_INVALID_ID;
    sm->active_str_off = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_intern_lookup(mds_store_t* st, const char* s, size_t len, uint32_t* out_id, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_intern_smeta_t* sm = (const mds_intern_smeta_t*)mds_store_smeta_const(st);
    if (sm->size == 0u)
        return MDS_OK;

    uint64_t h = mds_hash_bytes(s, len);
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return MDS_ERR_CORRUPT;
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t idx = (uint32_t)h & mask;
    const uint32_t* hpids = mds_in_hash_pids(st, sm);
    uint32_t sh = mds_in_shift(st);
    uint32_t smask = (1u << sh) - 1u;

    mds_part_rc_t hrc;
    mds_part_rc_init(&hrc, st);
    int rc = MDS_OK;
    for (uint32_t probe = 0; probe < sm->hash_cap; probe++) {
        uint32_t hpi = idx >> sh;
        if (__builtin_expect(hpi >= sm->hash_parts, 0)) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        rc = mds_part_rc_pin(&hrc, hpids[hpi]);
        if (rc != MDS_OK)
            break;
        mds_intern_hslot_t sl = ((const mds_intern_hslot_t*)hrc.base)[idx & smask];
        if (sl.state == 0u)
            break;
        if (sl.hash == h) {
            int eq = 0;
            rc = mds_in_str_eq(st, sl.id, s, len, &eq);
            if (rc != MDS_OK)
                break;
            if (eq) {
                if (out_id)
                    *out_id = sl.id;
                *out_found = 1;
                break;
            }
        }
        idx = (idx + 1u) & mask;
    }
    mds_part_rc_done(&hrc);
    return rc;
}

int mds_intern_intern(mds_store_t* st, const char* s, size_t len, uint32_t* out_id)
{
    if (!st || !out_id)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t psize = mds_store_part_size(st);
    if (len > psize)
        return MDS_ERR_FULL;

    uint32_t existing = 0u;
    int found = 0;
    int rc = mds_intern_lookup(st, s, len, &existing, &found);
    if (rc != MDS_OK)
        return rc;
    if (found) {
        *out_id = existing;
        return MDS_OK;
    }

    mds_intern_smeta_t* sm = (mds_intern_smeta_t*)mds_store_smeta(st);
    if ((uint64_t)(sm->size + 1u) * 10u >= (uint64_t)sm->hash_cap * 7u) {
        if (sm->hash_cap > (UINT32_MAX >> 1))
            return MDS_ERR_FULL;
        rc = mds_in_rehash(st, sm->hash_cap << 1);
        if (rc != MDS_OK)
            return rc;
        sm = (mds_intern_smeta_t*)mds_store_smeta(st);
    }

    // Ensure ID table partition capacity
    uint32_t id = sm->size;
    uint32_t sh = mds_in_shift(st);
    if ((id >> sh) >= sm->id_parts) {
        uint32_t npid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &npid);
        if (rc != MDS_OK)
            return rc;
        sm = (mds_intern_smeta_t*)mds_store_smeta(st);
        uint32_t old_ip = sm->id_parts;
        uint32_t old_hp = sm->hash_parts;
        rc = mds_store_routing_resize(st, (size_t)(old_ip + 1u + old_hp) * sizeof(uint32_t));
        if (rc != MDS_OK)
            return rc;
        uint32_t* rout = (uint32_t*)mds_store_routing_ptr(st, NULL);
        memmove(rout + old_ip + 1u, rout + old_ip, (size_t)old_hp * sizeof(uint32_t));
        rout[old_ip] = npid;
        sm = (mds_intern_smeta_t*)mds_store_smeta(st);
        sm->id_parts = old_ip + 1u;
    }

    // Append string bytes to active string arena partition
    uint32_t spid = sm->active_str_part;
    uint32_t soff = sm->active_str_off;
    if (len > 0u) {
        if (spid == MDS_INVALID_ID || (size_t)soff + len > (size_t)psize) {
            rc = mds_part_alloc(st, MDS_PART_ACTIVE, &spid);
            if (rc != MDS_OK)
                return rc;
            soff = 0u;
            sm = (mds_intern_smeta_t*)mds_store_smeta(st);
            sm->active_str_part = spid;
            sm->active_str_off = 0u;
        }
        void* sbase = NULL;
        rc = mds_part_acquire_rw(st, spid, &sbase);
        if (rc != MDS_OK)
            return rc;
        memcpy(((uint8_t*)sbase) + soff, s, len);
        mds_part_release_rw(st, spid, 1);
        sm = (mds_intern_smeta_t*)mds_store_smeta(st);
        sm->active_str_off = soff + (uint32_t)len;
    }

    uint64_t h = mds_hash_bytes(s, len);
    mds_intern_id_rec_t rec = { spid, soff, (uint32_t)len, (uint32_t)h };
    rc = mds_in_write_id(st, id, &rec);
    if (rc != MDS_OK)
        return rc;

    sm = (mds_intern_smeta_t*)mds_store_smeta(st);
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return MDS_ERR_CORRUPT;
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t idx = (uint32_t)h & mask;
    const uint32_t* hpids = mds_in_hash_pids(st, sm);
    uint32_t smask = (1u << sh) - 1u;
    int inserted = 0;
    for (uint32_t probe = 0; probe < sm->hash_cap; probe++) {
        uint32_t hpi = idx >> sh;
        if (hpi >= sm->hash_parts)
            return MDS_ERR_CORRUPT;
        uint32_t hpid = hpids[hpi];
        void* hbase = NULL;
        rc = mds_part_acquire_rw(st, hpid, &hbase);
        if (rc != MDS_OK)
            return rc;
        mds_intern_hslot_t* sl = &((mds_intern_hslot_t*)hbase)[idx & smask];
        if (sl->state == 0u) {
            sl->hash = h;
            sl->id = id;
            sl->state = 1u;
            mds_part_release_rw(st, hpid, 1);
            inserted = 1;
            break;
        }
        mds_part_release_rw(st, hpid, 0);
        idx = (idx + 1u) & mask;
    }
    if (!inserted)
        return MDS_ERR_CORRUPT;

    sm->size = id + 1u;
    mds_store_mark_meta_dirty(st);
    *out_id = id;
    return MDS_OK;
}

int mds_intern_get(mds_store_t* st, uint32_t id, char** out_str, size_t* out_len, int* out_found)
{
    if (!st || !out_str || !out_len || !out_found)
        return MDS_ERR_INVALID;
    *out_str = NULL;
    *out_len = 0u;
    *out_found = 0;
    const mds_intern_smeta_t* sm = (const mds_intern_smeta_t*)mds_store_smeta_const(st);
    if (id >= sm->size)
        return MDS_OK;
    mds_intern_id_rec_t rec;
    int rc = mds_in_read_id(st, id, &rec);
    if (rc != MDS_OK)
        return rc;
    if (rec.len > 0u && (uint64_t)rec.off + (uint64_t)rec.len > (uint64_t)mds_store_part_size(st))
        return MDS_ERR_CORRUPT;
    char* buf = (char*)malloc((size_t)rec.len + 1u);
    if (!buf)
        return MDS_ERR_OOM;
    if (rec.len > 0u) {
        const void* pbase = NULL;
        rc = mds_part_acquire_ro(st, rec.part_id, &pbase);
        if (rc != MDS_OK) {
            free(buf);
            return rc;
        }
        memcpy(buf, ((const uint8_t*)pbase) + rec.off, rec.len);
        mds_part_release_ro(st, rec.part_id);
    }
    buf[rec.len] = '\0';
    *out_str = buf;
    *out_len = rec.len;
    *out_found = 1;
    return MDS_OK;
}

int mds_intern_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_store_smeta(st), 0, sizeof(mds_intern_smeta_t));
    return mds_intern_init(st);
}
