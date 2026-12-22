#include "mds-ring-topk.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

// =========================================================================
// Standard XXH64 & Jump Consistent Hash (Lamping & Veach 2014)
// =========================================================================

#define MDS_XXH_P1 0x9E3779B185EBCA87ULL
#define MDS_XXH_P2 0xC2B2AE3D27D4EB4FULL
#define MDS_XXH_P3 0x165667B19E3779F9ULL
#define MDS_XXH_P4 0x85EBCA77C2B2AE63ULL
#define MDS_XXH_P5 0x27D4EB2F165667C5ULL

static inline uint64_t mds_rotl64(uint64_t x, int r)
{
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t mds_xxh_round(uint64_t acc, uint64_t inp)
{
    acc += inp * MDS_XXH_P2;
    acc = mds_rotl64(acc, 31);
    acc *= MDS_XXH_P1;
    return acc;
}

static inline uint64_t mds_xxh_merge(uint64_t acc, uint64_t val)
{
    val = mds_xxh_round(0u, val);
    acc ^= val;
    acc = acc * MDS_XXH_P1 + MDS_XXH_P4;
    return acc;
}

static inline uint64_t mds_rd64le(const uint8_t* p)
{
    uint64_t v = 0u;
    memcpy(&v, p, 8u);
    return v;
}

static inline uint32_t mds_rd32le(const uint8_t* p)
{
    uint32_t v = 0u;
    memcpy(&v, p, 4u);
    return v;
}

uint64_t mds_xxh64(const void* data, size_t len, uint64_t seed)
{
    const uint8_t* p = (const uint8_t*)data;
    size_t rem = len;
    uint64_t h;

    if (rem >= 32u) {
        uint64_t v1 = seed + MDS_XXH_P1 + MDS_XXH_P2;
        uint64_t v2 = seed + MDS_XXH_P2;
        uint64_t v3 = seed;
        uint64_t v4 = seed - MDS_XXH_P1;
        do {
            v1 = mds_xxh_round(v1, mds_rd64le(p));
            v2 = mds_xxh_round(v2, mds_rd64le(p + 8u));
            v3 = mds_xxh_round(v3, mds_rd64le(p + 16u));
            v4 = mds_xxh_round(v4, mds_rd64le(p + 24u));
            p += 32u;
            rem -= 32u;
        } while (rem >= 32u);
        h = mds_rotl64(v1, 1) + mds_rotl64(v2, 7) + mds_rotl64(v3, 12) + mds_rotl64(v4, 18);
        h = mds_xxh_merge(h, v1);
        h = mds_xxh_merge(h, v2);
        h = mds_xxh_merge(h, v3);
        h = mds_xxh_merge(h, v4);
    } else {
        h = seed + MDS_XXH_P5;
    }

    h += (uint64_t)len;
    while (rem >= 8u) {
        h ^= mds_xxh_round(0u, mds_rd64le(p));
        h = mds_rotl64(h, 27) * MDS_XXH_P1 + MDS_XXH_P4;
        p += 8u;
        rem -= 8u;
    }
    if (rem >= 4u) {
        h ^= (uint64_t)mds_rd32le(p) * MDS_XXH_P1;
        h = mds_rotl64(h, 23) * MDS_XXH_P2 + MDS_XXH_P3;
        p += 4u;
        rem -= 4u;
    }
    while (rem > 0u) {
        h ^= (uint64_t)(*p) * MDS_XXH_P5;
        h = mds_rotl64(h, 11) * MDS_XXH_P1;
        p++;
        rem--;
    }
    h ^= h >> 33;
    h *= MDS_XXH_P2;
    h ^= h >> 29;
    h *= MDS_XXH_P3;
    h ^= h >> 32;
    return h;
}

uint32_t mds_chash_jump(const uint8_t* key, size_t len, uint32_t buckets)
{
    if (buckets <= 1u)
        return 0u;
    uint64_t k = mds_xxh64(key, len, 0u);
    int64_t b = -1;
    int64_t j = 0;
    while (j < (int64_t)buckets) {
        b = j;
        k = k * 2862933555777941757ULL + 1ULL;
        j = (int64_t)((double)(b + 1) * ((double)(1LL << 31) / (double)((k >> 33) + 1ULL)));
    }
    return (uint32_t)b;
}

// =========================================================================
// ConsistentHash
// =========================================================================

static mds_ch_smeta_t* mds_ch_sm(mds_store_t* st)
{
    return (mds_ch_smeta_t*)mds_store_smeta(st);
}

static const mds_ch_smeta_t* mds_ch_sm_const(const mds_store_t* st)
{
    return (const mds_ch_smeta_t*)mds_store_smeta_const(st);
}

// Routing layout: [node_pids[node_parts], ring_pids[ring_parts]]
static const uint32_t* mds_ch_node_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_ch_ring_pids(const mds_store_t* st, const mds_ch_smeta_t* sm)
{
    return mds_ch_node_pids(st) + sm->node_parts;
}

static inline uint32_t mds_rt_sh(const mds_store_t* st, uint32_t elem_shift)
{
    return mds_store_part_shift(st) - elem_shift;
}

static int mds_ch_read_str(mds_store_t* st, dval_t dv, char** out_s, size_t* out_len)
{
    if (dval_tag(dv) == (uint8_t)MDS_VAL_STR_INLINE) {
        char tmp[16];
        size_t len = dval_inline_str_bytes(dv, tmp);
        char* s = (char*)calloc(len + 1u, 1u);
        if (!s)
            return MDS_ERR_OOM;
        if (len > 0u)
            mds_copy_small_le16(s, tmp, len);
        *out_s = s;
        *out_len = len;
        return MDS_OK;
    }
    uint8_t* buf = NULL;
    size_t len = 0u;
    int rc = dval_read_payload(st, dv, &buf, &len);
    if (rc != MDS_OK)
        return rc;
    *out_s = (char*)buf;
    *out_len = len;
    return MDS_OK;
}

static int mds_ch_read_node(mds_store_t* st, uint32_t idx, mds_ch_node_t* out)
{
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    uint32_t sh = mds_rt_sh(st, 5u);
    uint32_t pi = idx >> sh;
    if (pi >= sm->node_parts)
        return MDS_ERR_CORRUPT;
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, mds_ch_node_pids(st)[pi], &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_ch_node_t*)pbase)[idx & ((1u << sh) - 1u)];
    mds_part_release_ro(st, mds_ch_node_pids(st)[pi]);
    return MDS_OK;
}

static int mds_ch_write_node(mds_store_t* st, uint32_t idx, const mds_ch_node_t* in)
{
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    uint32_t sh = mds_rt_sh(st, 5u);
    uint32_t pi = idx >> sh;
    if (pi >= sm->node_parts)
        return MDS_ERR_CORRUPT;
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, mds_ch_node_pids(st)[pi], &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_ch_node_t*)pbase)[idx & ((1u << sh) - 1u)] = *in;
    mds_part_release_rw(st, mds_ch_node_pids(st)[pi], 1);
    return MDS_OK;
}

typedef struct {
    char* name;
    size_t len;
    uint32_t weight;
    uint32_t _pad;
    uint64_t _pad2;
} mds_ch_tmp_node_t;

_Static_assert(sizeof(mds_ch_tmp_node_t) == 32u, "mds_ch_tmp_node_t 32B aligned");

static inline int mds_ch_pt_lt(const mds_ch_tmp_node_t* nodes, const mds_ch_pt_t* x, const mds_ch_pt_t* y)
{
    if (x->hash != y->hash)
        return x->hash < y->hash;
    const mds_ch_tmp_node_t* nx = &nodes[x->node_idx];
    const mds_ch_tmp_node_t* ny = &nodes[y->node_idx];
    size_t m = nx->len < ny->len ? nx->len : ny->len;
    int c = m ? memcmp(nx->name, ny->name, m) : 0;
    if (c != 0)
        return c < 0;
    return nx->len < ny->len;
}

// Context-aware heapsort eliminates _Thread_local TLS overhead
static void mds_ch_sort_pts(const mds_ch_tmp_node_t* nodes, mds_ch_pt_t* a, size_t n)
{
    for (size_t start = n >> 1; start-- > 0u;) {
        size_t i = start;
        mds_ch_pt_t v = a[i];
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= n)
                break;
            if (c + 1u < n && mds_ch_pt_lt(nodes, &a[c], &a[c + 1u]))
                c++;
            if (!mds_ch_pt_lt(nodes, &v, &a[c]))
                break;
            a[i] = a[c];
            i = c;
        }
        a[i] = v;
    }
    for (size_t end = n; end-- > 1u;) {
        mds_ch_pt_t v = a[end];
        a[end] = a[0];
        size_t i = 0u;
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= end)
                break;
            if (c + 1u < end && mds_ch_pt_lt(nodes, &a[c], &a[c + 1u]))
                c++;
            if (!mds_ch_pt_lt(nodes, &v, &a[c]))
                break;
            a[i] = a[c];
            i = c;
        }
        a[i] = v;
    }
}

static int mds_ch_rebuild_ring(mds_store_t* st)
{
    mds_ch_smeta_t* sm = mds_ch_sm(st);
    uint32_t ncnt = sm->node_count;
    uint32_t old_rp = sm->ring_parts;
    uint32_t np = sm->node_parts;
    uint32_t repp = sm->ring_epp;

    uint32_t* npids = (uint32_t*)calloc((size_t)(np ? np : 1u), sizeof(uint32_t));
    uint32_t* old_rpids = (uint32_t*)calloc((size_t)(old_rp ? old_rp : 1u), sizeof(uint32_t));
    if (!npids || !old_rpids) {
        free(npids);
        free(old_rpids);
        return MDS_ERR_OOM;
    }
    if (np > 0u)
        memcpy(npids, mds_ch_node_pids(st), (size_t)np * sizeof(uint32_t));
    if (old_rp > 0u)
        memcpy(old_rpids, mds_ch_ring_pids(st, sm), (size_t)old_rp * sizeof(uint32_t));

    if (ncnt == 0u) {
        int rc = mds_store_routing_resize(st, (size_t)np * sizeof(uint32_t));
        if (rc == MDS_OK) {
            if (np > 0u)
                memcpy(mds_store_routing_ptr(st, NULL), npids, (size_t)np * sizeof(uint32_t));
            sm = mds_ch_sm(st);
            sm->ring_parts = 0u;
            sm->point_count = 0u;
            mds_store_mark_meta_dirty(st);
            for (uint32_t i = 0; i < old_rp; i++)
                (void)mds_part_free(st, old_rpids[i]);
        }
        free(npids);
        free(old_rpids);
        return rc;
    }

    mds_ch_tmp_node_t* tnodes = (mds_ch_tmp_node_t*)calloc((size_t)ncnt, sizeof(mds_ch_tmp_node_t));
    if (!tnodes) {
        free(npids);
        free(old_rpids);
        return MDS_ERR_OOM;
    }
    uint64_t total_pts = 0u;
    size_t max_nlen = 0u;
    int rc = MDS_OK;
    for (uint32_t i = 0; i < ncnt; i++) {
        mds_ch_node_t nd;
        rc = mds_ch_read_node(st, i, &nd);
        if (rc != MDS_OK)
            break;
        rc = mds_ch_read_str(st, nd.name, &tnodes[i].name, &tnodes[i].len);
        if (rc != MDS_OK)
            break;
        tnodes[i].weight = nd.weight;
        if (tnodes[i].len > max_nlen)
            max_nlen = tnodes[i].len;
        total_pts += (uint64_t)nd.weight * (uint64_t)sm->replicas;
    }
    if (rc == MDS_OK && total_pts > MDS_CH_MAX_POINTS)
        rc = MDS_ERR_FULL;

    mds_ch_pt_t* pts = NULL;
    char* hbuf = NULL;
    if (rc == MDS_OK) {
        pts = (mds_ch_pt_t*)calloc((size_t)(total_pts ? total_pts : 1u), sizeof(mds_ch_pt_t));
        hbuf = (char*)malloc(max_nlen + 32u);
        if (!pts || !hbuf)
            rc = MDS_ERR_OOM;
    }

    if (rc == MDS_OK) {
        size_t pos = 0u;
        uint64_t seed = sm->seed;
        uint32_t reps = sm->replicas;
        for (uint32_t i = 0; i < ncnt; i++) {
            uint32_t cnt = tnodes[i].weight * reps;
            size_t len = tnodes[i].len;
            if (len > 0u)
                memcpy(hbuf, tnodes[i].name, len);
            hbuf[len] = '#';
            char* d = hbuf + len + 1u;
            size_t nd = 1u;
            d[0] = '0';
            for (uint32_t r = 0; r < cnt; r++) {
                pts[pos].hash = mds_xxh64(hbuf, len + 1u + nd, seed);
                pts[pos].node_idx = i;
                pts[pos].pad = 0u;
                pos++;
                size_t k = nd;
                while (k > 0u) {
                    k--;
                    if (d[k] != '9') {
                        d[k]++;
                        break;
                    }
                    d[k] = '0';
                    if (k == 0u) {
                        d[0] = '1';
                        d[nd++] = '0';
                    }
                }
            }
        }
        mds_ch_sort_pts(tnodes, pts, (size_t)total_pts);
    }

    uint32_t new_rp = rc == MDS_OK ? (uint32_t)((total_pts + repp - 1u) / repp) : 0u;
    uint32_t* new_rpids = NULL;
    if (rc == MDS_OK) {
        new_rpids = (uint32_t*)calloc((size_t)(new_rp ? new_rp : 1u), sizeof(uint32_t));
        if (!new_rpids)
            rc = MDS_ERR_OOM;
    }
    uint32_t alloc_rp = 0u;
    if (rc == MDS_OK) {
        for (uint32_t p = 0; p < new_rp; p++) {
            uint32_t pid = MDS_INVALID_ID;
            rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
            if (rc != MDS_OK)
                break;
            new_rpids[alloc_rp++] = pid;
            void* pbase = NULL;
            rc = mds_part_acquire_rw(st, pid, &pbase);
            if (rc != MDS_OK)
                break;
            size_t start = (size_t)p * repp;
            size_t take = (size_t)total_pts - start;
            if (take > repp)
                take = repp;
            memcpy(pbase, pts + start, take * sizeof(mds_ch_pt_t));
            mds_part_entry_t* pe = mds_store_part_entry(st, pid);
            pe->key_lo = pts[start].hash;
            pe->key_hi = pts[start + take - 1u].hash;
            pe->item_count = (uint32_t)take;
            mds_part_release_rw(st, pid, 1);
        }
    }

    if (rc == MDS_OK) {
        rc = mds_store_routing_resize(st, (size_t)(np + new_rp) * sizeof(uint32_t));
        if (rc == MDS_OK) {
            uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
            if (np > 0u)
                memcpy(rt, npids, (size_t)np * sizeof(uint32_t));
            if (new_rp > 0u)
                memcpy(rt + np, new_rpids, (size_t)new_rp * sizeof(uint32_t));
            sm = mds_ch_sm(st);
            sm->ring_parts = new_rp;
            sm->point_count = (uint32_t)total_pts;
            mds_store_mark_meta_dirty(st);
            for (uint32_t i = 0; i < old_rp; i++)
                (void)mds_part_free(st, old_rpids[i]);
        }
    }
    if (rc != MDS_OK && new_rpids) {
        for (uint32_t i = 0; i < alloc_rp; i++)
            (void)mds_part_free(st, new_rpids[i]);
    }
    free(new_rpids);
    free(pts);
    free(hbuf);
    for (uint32_t i = 0; i < ncnt; i++)
        free(tnodes[i].name);
    free(tnodes);
    free(npids);
    free(old_rpids);
    return rc;
}

int mds_ch_init(mds_store_t* st, uint32_t replicas, uint64_t seed)
{
    if (!st || replicas == 0u || replicas > 1000u)
        return MDS_ERR_INVALID;
    mds_ch_smeta_t* sm = mds_ch_sm(st);
    if (sm->magic == MDS_CH_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_CH_MAGIC;
    sm->replicas = replicas;
    sm->node_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_ch_node_t);
    sm->ring_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_ch_pt_t);
    sm->active_blob_part = MDS_INVALID_ID;
    sm->seed = seed;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_ch_find_node(mds_store_t* st, const char* name, size_t nlen, uint32_t* out_idx)
{
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    for (uint32_t i = 0; i < sm->node_count; i++) {
        mds_ch_node_t nd;
        int rc = mds_ch_read_node(st, i, &nd);
        if (rc != MDS_OK)
            return rc;
        char* s = NULL;
        size_t slen = 0u;
        rc = mds_ch_read_str(st, nd.name, &s, &slen);
        if (rc != MDS_OK)
            return rc;
        int eq = (slen == nlen && (nlen == 0u || memcmp(s, name, nlen) == 0));
        free(s);
        if (eq) {
            *out_idx = i;
            return MDS_OK;
        }
    }
    *out_idx = MDS_INVALID_ID;
    return MDS_OK;
}

int mds_ch_add_node(mds_store_t* st, const char* name, size_t nlen, uint32_t weight)
{
    if (!st || (!name && nlen > 0u) || weight == 0u || weight > 1000u)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t existing = MDS_INVALID_ID;
    int rc = mds_ch_find_node(st, name, nlen, &existing);
    if (rc != MDS_OK)
        return rc;

    mds_ch_smeta_t* sm = mds_ch_sm(st);
    uint64_t new_total = (uint64_t)sm->point_count + (uint64_t)weight * (uint64_t)sm->replicas;
    if (existing != MDS_INVALID_ID) {
        mds_ch_node_t nd;
        rc = mds_ch_read_node(st, existing, &nd);
        if (rc != MDS_OK)
            return rc;
        if (nd.weight == weight)
            return MDS_OK;
        new_total -= (uint64_t)nd.weight * (uint64_t)sm->replicas;
        if (new_total > MDS_CH_MAX_POINTS)
            return MDS_ERR_FULL;
        nd.weight = weight;
        rc = mds_ch_write_node(st, existing, &nd);
        if (rc != MDS_OK)
            return rc;
        return mds_ch_rebuild_ring(st);
    }

    if (new_total > MDS_CH_MAX_POINTS)
        return MDS_ERR_FULL;

    uint32_t idx = sm->node_count;
    uint32_t pi = idx >> mds_rt_sh(st, 5u);
    if (pi >= sm->node_parts) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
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

        uint32_t old_np = sm->node_parts;
        uint32_t rp = sm->ring_parts;
        uint32_t* rpids = (uint32_t*)calloc((size_t)(rp ? rp : 1u), sizeof(uint32_t));
        if (!rpids) {
            (void)mds_part_free(st, pid);
            return MDS_ERR_OOM;
        }
        if (rp > 0u)
            memcpy(rpids, mds_ch_ring_pids(st, sm), (size_t)rp * sizeof(uint32_t));
        rc = mds_store_routing_resize(st, (size_t)(old_np + 1u + rp) * sizeof(uint32_t));
        if (rc != MDS_OK) {
            free(rpids);
            (void)mds_part_free(st, pid);
            return rc;
        }
        uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
        rt[old_np] = pid;
        if (rp > 0u)
            memcpy(rt + old_np + 1u, rpids, (size_t)rp * sizeof(uint32_t));
        free(rpids);
        sm = mds_ch_sm(st);
        sm->node_parts = old_np + 1u;
    }

    dval_t nv = dval_undef();
    rc = dval_make_str(st, &mds_ch_sm(st)->active_blob_part, name, nlen, &nv);
    if (rc != MDS_OK)
        return rc;
    mds_ch_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.name = nv;
    nd.weight = weight;
    nd.active = 1u;
    rc = mds_ch_write_node(st, idx, &nd);
    if (rc != MDS_OK) {
        dval_release(st, nv);
        return rc;
    }
    mds_ch_sm(st)->node_count++;
    return mds_ch_rebuild_ring(st);
}

int mds_ch_remove_node(mds_store_t* st, const char* name, size_t nlen, int* out_removed)
{
    if (!st || (!name && nlen > 0u) || !out_removed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_removed = 0;
    uint32_t idx = MDS_INVALID_ID;
    int rc = mds_ch_find_node(st, name, nlen, &idx);
    if (rc != MDS_OK || idx == MDS_INVALID_ID)
        return rc;

    mds_ch_node_t victim;
    rc = mds_ch_read_node(st, idx, &victim);
    if (rc != MDS_OK)
        return rc;
    uint32_t ncnt = mds_ch_sm(st)->node_count;
    for (uint32_t i = idx; i + 1u < ncnt; i++) {
        mds_ch_node_t nx;
        rc = mds_ch_read_node(st, i + 1u, &nx);
        if (rc != MDS_OK)
            return rc;
        rc = mds_ch_write_node(st, i, &nx);
        if (rc != MDS_OK)
            return rc;
    }
    mds_ch_sm(st)->node_count--;
    if (dval_is_ref(victim.name))
        dval_release(st, victim.name);
    *out_removed = 1;
    return mds_ch_rebuild_ring(st);
}

int mds_ch_has_node(mds_store_t* st, const char* name, size_t nlen, int* out_has)
{
    if (!st || (!name && nlen > 0u) || !out_has)
        return MDS_ERR_INVALID;
    uint32_t idx = MDS_INVALID_ID;
    int rc = mds_ch_find_node(st, name, nlen, &idx);
    if (rc != MDS_OK)
        return rc;
    *out_has = (idx != MDS_INVALID_ID) ? 1 : 0;
    return MDS_OK;
}

// Binary search partition key_hi bounds in meta.mds, then binary search inside that 1 partition
static int mds_ch_find_pos(mds_store_t* st, uint64_t h, uint32_t* out_pos, uint32_t* out_node_idx)
{
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    if (sm->point_count == 0u || sm->ring_parts == 0u)
        return MDS_ERR_NOTFOUND;
    const uint32_t* rpids = mds_ch_ring_pids(st, sm);
    uint32_t rsh = mds_rt_sh(st, 4u);
    uint32_t repp = 1u << rsh;
    uint32_t lo_p = 0u, hi_p = sm->ring_parts;
    while (lo_p < hi_p) {
        uint32_t mid = lo_p + ((hi_p - lo_p) >> 1);
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, rpids[mid]);
        if (!pe)
            return MDS_ERR_CORRUPT;
        if (pe->key_hi < h)
            lo_p = mid + 1u;
        else
            hi_p = mid;
    }
    if (lo_p >= sm->ring_parts) {
        if (out_pos)
            *out_pos = 0u;
        if (out_node_idx) {
            const void* pbase = NULL;
            int rc = mds_part_acquire_ro(st, rpids[0], &pbase);
            if (rc != MDS_OK)
                return rc;
            *out_node_idx = ((const mds_ch_pt_t*)pbase)[0].node_idx;
            mds_part_release_ro(st, rpids[0]);
        }
        return MDS_OK;
    }
    uint32_t pid = rpids[lo_p];
    const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
    if (!pe || pe->item_count > repp)
        return MDS_ERR_CORRUPT;
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    uint32_t cnt = pe->item_count;
    const mds_ch_pt_t* pts = (const mds_ch_pt_t*)pbase;
    uint32_t l = 0u, r = cnt;
    while (l < r) {
        uint32_t m = l + ((r - l) >> 1);
        if (pts[m].hash < h)
            l = m + 1u;
        else
            r = m;
    }
    uint32_t pos = (lo_p << rsh) + l;
    if (pos < sm->point_count && l < cnt) {
        if (out_node_idx)
            *out_node_idx = pts[l].node_idx;
        mds_part_release_ro(st, pid);
        if (out_pos)
            *out_pos = pos;
        return MDS_OK;
    }
    mds_part_release_ro(st, pid);
    if (out_pos)
        *out_pos = 0u;
    if (out_node_idx) {
        rc = mds_part_acquire_ro(st, rpids[0], &pbase);
        if (rc != MDS_OK)
            return rc;
        *out_node_idx = ((const mds_ch_pt_t*)pbase)[0].node_idx;
        mds_part_release_ro(st, rpids[0]);
    }
    return MDS_OK;
}

int mds_ch_get(mds_store_t* st, const uint8_t* key, size_t klen, uint32_t* out_node_idx, int* out_found)
{
    if (!st || (!key && klen > 0u) || !out_node_idx || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    if (sm->point_count == 0u)
        return MDS_OK;
    uint64_t h = mds_xxh64(key, klen, sm->seed);
    int rc = mds_ch_find_pos(st, h, NULL, out_node_idx);
    if (rc != MDS_OK)
        return rc;
    *out_found = 1;
    return MDS_OK;
}

int mds_ch_get_n(mds_store_t* st, const uint8_t* key, size_t klen, uint32_t n, uint32_t* out_idxs, uint32_t* out_cnt)
{
    if (!st || (!key && klen > 0u) || !out_cnt)
        return MDS_ERR_INVALID;
    *out_cnt = 0u;
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    if (sm->point_count == 0u || n == 0u)
        return MDS_OK;
    uint32_t want = n < sm->node_count ? n : sm->node_count;
    uint8_t* seen = (uint8_t*)calloc((size_t)sm->node_count, 1u);
    if (!seen)
        return MDS_ERR_OOM;

    uint64_t h = mds_xxh64(key, klen, sm->seed);
    uint32_t pos = 0u;
    int rc = mds_ch_find_pos(st, h, &pos, NULL);
    if (rc != MDS_OK) {
        free(seen);
        return rc;
    }

    const uint32_t* rpids = mds_ch_ring_pids(st, sm);
    uint32_t rsh = mds_rt_sh(st, 4u);
    uint32_t rmask = (1u << rsh) - 1u;
    uint32_t npts = sm->point_count;
    uint32_t found = 0u;
    mds_part_rc_t prc;
    mds_part_rc_init(&prc, st);

    for (uint32_t step = 0; step < npts && found < want; step++) {
        uint32_t cur = pos + step;
        if (cur >= npts)
            cur -= npts;
        uint32_t pi = cur >> rsh;
        if (pi >= sm->ring_parts) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        rc = mds_part_rc_pin(&prc, rpids[pi]);
        if (rc != MDS_OK)
            break;
        uint32_t nidx = ((const mds_ch_pt_t*)prc.base)[cur & rmask].node_idx;
        if (nidx < sm->node_count && !seen[nidx]) {
            seen[nidx] = 1u;
            out_idxs[found++] = nidx;
        }
    }
    mds_part_rc_done(&prc);
    free(seen);
    *out_cnt = found;
    return rc;
}

int mds_ch_get_many(mds_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    size_t n, uint32_t* out_idxs)
{
    if (!st || (n > 0u && !out_idxs))
        return MDS_ERR_INVALID;
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    if (sm->point_count == 0u) {
        for (size_t i = 0; i < n; i++)
            out_idxs[i] = MDS_INVALID_ID;
        return MDS_OK;
    }
    for (size_t i = 0; i < n; i++) {
        uint32_t idx = MDS_INVALID_ID;
        int found = 0;
        int rc = mds_ch_get(st, data ? (data + offs[i]) : NULL, lens[i], &idx, &found);
        if (rc != MDS_OK)
            return rc;
        out_idxs[i] = found ? idx : MDS_INVALID_ID;
    }
    return MDS_OK;
}

int mds_ch_node_info(mds_store_t* st, uint32_t idx, dval_t* out_name, uint32_t* out_weight)
{
    mds_ch_node_t nd;
    int rc = mds_ch_read_node(st, idx, &nd);
    if (rc != MDS_OK)
        return rc;
    if (out_name)
        *out_name = nd.name;
    if (out_weight)
        *out_weight = nd.weight;
    return MDS_OK;
}

int mds_ch_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_ch_smeta_t saved = *mds_ch_sm(st);
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    mds_ch_smeta_t* sm = mds_ch_sm(st);
    memset(sm, 0, sizeof(*sm));
    return mds_ch_init(st, saved.replicas, saved.seed);
}

// =========================================================================
// TopK Space-Saving Heavy Hitters
// =========================================================================

static mds_topk_smeta_t* mds_tk_sm(mds_store_t* st)
{
    return (mds_topk_smeta_t*)mds_store_smeta(st);
}

static const mds_topk_smeta_t* mds_tk_sm_const(const mds_store_t* st)
{
    return (const mds_topk_smeta_t*)mds_store_smeta_const(st);
}

// Routing layout: [slot_pids[slot_parts], hash_pids[hash_parts]]
static const uint32_t* mds_tk_slot_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_tk_hash_pids(const mds_store_t* st, const mds_topk_smeta_t* sm)
{
    return mds_tk_slot_pids(st) + sm->slot_parts;
}

static int mds_tk_read_slot(mds_store_t* st, uint32_t idx, mds_topk_slot_t* out)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    uint32_t sh = mds_rt_sh(st, 5u);
    uint32_t pi = idx >> sh;
    if (__builtin_expect(pi >= sm->slot_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_tk_slot_pids(st)[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_topk_slot_t*)pbase)[idx & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_tk_write_slot(mds_store_t* st, uint32_t idx, const mds_topk_slot_t* in)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    uint32_t sh = mds_rt_sh(st, 5u);
    uint32_t pi = idx >> sh;
    if (__builtin_expect(pi >= sm->slot_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_tk_slot_pids(st)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_topk_slot_t*)pbase)[idx & ((1u << sh) - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_tk_hash_dval(mds_store_t* st, dval_t dv, uint64_t* out_h)
{
    if (dval_tag(dv) == (uint8_t)MDS_VAL_STR_INLINE) {
        char tmp[16];
        size_t len = dval_inline_str_bytes(dv, tmp);
        *out_h = mds_xxh64(tmp, len, 0u);
        return MDS_OK;
    }
    char* s = NULL;
    size_t slen = 0u;
    int rc = mds_ch_read_str(st, dv, &s, &slen);
    if (rc != MDS_OK)
        return rc;
    *out_h = mds_xxh64(s, slen, 0u);
    free(s);
    return MDS_OK;
}

static int mds_tk_key_eq_raw(mds_store_t* st, dval_t dv, const char* key, size_t klen)
{
    if (dval_tag(dv) == (uint8_t)MDS_VAL_STR_INLINE) {
        char tmp[16];
        size_t ilen = dval_inline_str_bytes(dv, tmp);
        return ilen == klen && (klen == 0u || memcmp(tmp, key, klen) == 0);
    }
    if (dval_ref_len(dv) != klen)
        return 0;
    uint8_t* buf = NULL;
    size_t blen = 0u;
    if (dval_read_payload(st, dv, &buf, &blen) != MDS_OK)
        return 0;
    int eq = (blen == klen && (klen == 0u || memcmp(buf, key, klen) == 0));
    free(buf);
    return eq;
}

static int mds_tk_hash_find(mds_store_t* st, uint64_t h, const char* key, size_t klen,
    uint32_t* out_hslot, uint32_t* out_sidx, int* out_found)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return MDS_OK;
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hsh = mds_rt_sh(st, 4u);
    uint32_t hmask = (1u << hsh) - 1u;
    uint32_t idx = (uint32_t)h & mask;
    uint32_t first_tomb = MDS_INVALID_ID;
    mds_part_rc_t hrc;
    mds_part_rc_init(&hrc, st);
    for (uint32_t step = 0; step < sm->hash_cap; step++) {
        uint32_t pi = idx >> hsh;
        if (__builtin_expect(pi >= sm->hash_parts, 0)) {
            mds_part_rc_done(&hrc);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&hrc, hpids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&hrc);
            return rc;
        }
        mds_topk_hslot_t hs = ((const mds_topk_hslot_t*)hrc.base)[idx & hmask];
        if (hs.state == 0u) {
            mds_part_rc_done(&hrc);
            if (out_hslot)
                *out_hslot = (first_tomb != MDS_INVALID_ID) ? first_tomb : idx;
            return MDS_OK;
        }
        if (hs.state == 2u) {
            if (first_tomb == MDS_INVALID_ID)
                first_tomb = idx;
        } else if (hs.hash == h) {
            mds_topk_slot_t sl;
            rc = mds_tk_read_slot(st, hs.slot_idx, &sl);
            if (rc != MDS_OK) {
                mds_part_rc_done(&hrc);
                return rc;
            }
            if (mds_tk_key_eq_raw(st, sl.key, key, klen)) {
                mds_part_rc_done(&hrc);
                if (out_hslot)
                    *out_hslot = idx;
                if (out_sidx)
                    *out_sidx = hs.slot_idx;
                *out_found = 1;
                return MDS_OK;
            }
        }
        idx = (idx + 1u) & mask;
    }
    mds_part_rc_done(&hrc);
    if (out_hslot)
        *out_hslot = first_tomb;
    return MDS_OK;
}

static int mds_tk_hash_put(mds_store_t* st, uint32_t hslot, uint64_t h, uint32_t sidx)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    uint32_t hsh = mds_rt_sh(st, 4u);
    uint32_t pid = hpids[hslot >> hsh];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    mds_topk_hslot_t* hs = &((mds_topk_hslot_t*)pbase)[hslot & ((1u << hsh) - 1u)];
    if (hs->state == 2u && mds_tk_sm(st)->hash_tombs > 0u)
        mds_tk_sm(st)->hash_tombs--;
    hs->hash = h;
    hs->slot_idx = sidx;
    hs->state = 1u;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_tk_hash_del_sidx(mds_store_t* st, uint64_t h, uint32_t sidx)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hsh = mds_rt_sh(st, 4u);
    uint32_t hmask = (1u << hsh) - 1u;
    uint32_t idx = (uint32_t)h & mask;
    for (uint32_t step = 0; step < sm->hash_cap; step++) {
        uint32_t pid = hpids[idx >> hsh];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_topk_hslot_t* hs = &((mds_topk_hslot_t*)pbase)[idx & hmask];
        if (hs->state == 0u) {
            mds_part_release_rw(st, pid, 0);
            return MDS_OK;
        }
        if (hs->state == 1u && hs->slot_idx == sidx) {
            hs->state = 2u;
            hs->slot_idx = MDS_INVALID_ID;
            mds_part_release_rw(st, pid, 1);
            mds_tk_sm(st)->hash_tombs++;
            return MDS_OK;
        }
        mds_part_release_rw(st, pid, 0);
        idx = (idx + 1u) & mask;
    }
    return MDS_OK;
}

static int mds_tk_hash_rebuild(mds_store_t* st)
{
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t p = 0; p < sm->hash_parts; p++) {
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, hpids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        memset(pbase, 0, psize);
        mds_part_release_rw(st, hpids[p], 1);
    }
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hsh = mds_rt_sh(st, 4u);
    uint32_t hmask = (1u << hsh) - 1u;
    for (uint32_t i = 0; i < sm->size; i++) {
        mds_topk_slot_t sl;
        memset(&sl, 0, sizeof(sl));
        int rc = mds_tk_read_slot(st, i, &sl);
        if (rc != MDS_OK)
            return rc;
        uint64_t h = 0u;
        rc = mds_tk_hash_dval(st, sl.key, &h);
        if (rc != MDS_OK)
            return rc;
        uint32_t idx = (uint32_t)h & mask;
        for (;;) {
            uint32_t pid = hpids[idx >> hsh];
            void* pbase = NULL;
            rc = mds_part_acquire_rw(st, pid, &pbase);
            if (rc != MDS_OK)
                return rc;
            mds_topk_hslot_t* hs = &((mds_topk_hslot_t*)pbase)[idx & hmask];
            if (hs->state == 0u) {
                hs->hash = h;
                hs->slot_idx = i;
                hs->state = 1u;
                mds_part_release_rw(st, pid, 1);
                break;
            }
            mds_part_release_rw(st, pid, 0);
            idx = (idx + 1u) & mask;
        }
    }
    sm->hash_tombs = 0u;
    return MDS_OK;
}

int mds_topk_init(mds_store_t* st, uint32_t k)
{
    if (!st || k == 0u || k > MDS_TOPK_MAX_K)
        return MDS_ERR_INVALID;
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    if (sm->magic == MDS_TOPK_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_TOPK_MAGIC;
    sm->k = k;
    sm->slot_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_topk_slot_t);
    sm->hash_epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_topk_hslot_t);
    sm->slot_parts = (k + sm->slot_epp - 1u) / sm->slot_epp;
    uint32_t hcap = 16u;
    while (hcap < k * 2u)
        hcap <<= 1;
    sm->hash_cap = hcap;
    sm->hash_parts = (hcap + sm->hash_epp - 1u) / sm->hash_epp;
    sm->active_blob_part = MDS_INVALID_ID;

    uint32_t tot_parts = sm->slot_parts + sm->hash_parts;
    int rc = mds_store_routing_resize(st, (size_t)tot_parts * sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    uint32_t* rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
    for (uint32_t i = 0; i < tot_parts; i++)
        rt[i] = MDS_INVALID_ID;
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t i = 0; i < tot_parts; i++) {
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
        rt = (uint32_t*)mds_store_routing_ptr(st, NULL);
        rt[i] = pid;
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static inline int mds_tk_inline_cmp(mds_store_t* st, dval_t a, dval_t b)
{
    if (__builtin_expect(dval_tag(a) == (uint8_t)MDS_VAL_STR_INLINE
            && dval_tag(b) == (uint8_t)MDS_VAL_STR_INLINE, 1)) {
        char sa[15], sb[15];
        size_t la = dval_inline_str_bytes(a, sa);
        size_t lb = dval_inline_str_bytes(b, sb);
        size_t mn = la < lb ? la : lb;
        int c = mn ? memcmp(sa, sb, mn) : 0;
        if (c != 0)
            return c;
        return (la > lb) - (la < lb);
    }
    return dval_cmp(st, a, b);
}

// Min-heap comparator: smaller count wins; ties broken by smaller key bytes
static inline int mds_tk_slot_less(mds_store_t* st, const mds_topk_slot_t* a, const mds_topk_slot_t* b)
{
    if (a->count != b->count)
        return a->count < b->count;
    return mds_tk_inline_cmp(st, a->key, b->key) < 0;
}

static int mds_tk_find_min_slot(mds_store_t* st, uint32_t* out_idx, mds_topk_slot_t* out_sl)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    const uint32_t* spids = mds_tk_slot_pids(st);
    uint32_t sepp = sm->slot_epp;
    uint32_t best_idx = 0u;
    mds_topk_slot_t best;
    memset(&best, 0, sizeof(best));
    int has_best = 0;

    uint32_t idx = 0u;
    for (uint32_t p = 0; p < sm->slot_parts && idx < sm->size; p++) {
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, spids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        const mds_topk_slot_t* arr = (const mds_topk_slot_t*)pbase;
        uint32_t rem = sm->size - idx;
        uint32_t take = rem > sepp ? sepp : rem;
        for (uint32_t j = 0; j < take; j++) {
            if (!has_best || arr[j].count < best.count
                || (arr[j].count == best.count && mds_tk_slot_less(st, &arr[j], &best))) {
                best = arr[j];
                best_idx = idx + j;
                has_best = 1;
            }
        }
        mds_part_release_ro(st, spids[p]);
        idx += take;
    }
    *out_idx = best_idx;
    *out_sl = best;
    return MDS_OK;
}

int mds_topk_add(mds_store_t* st, const char* key, size_t klen, uint64_t n, int* out_evicted,
    char** out_evicted_key, size_t* out_evicted_len)
{
    if (!st || (!key && klen > 0u) || n == 0u)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_evicted)
        *out_evicted = 0;
    if (out_evicted_key)
        *out_evicted_key = NULL;
    if (out_evicted_len)
        *out_evicted_len = 0u;

    mds_topk_smeta_t* sm = mds_tk_sm(st);
    if (UINT64_MAX - sm->total < n)
        return MDS_ERR_INVALID;

    uint64_t h = mds_xxh64(key, klen, 0u);

    // Fast path when counters and hash index each fit in 1 partition (k <= 512 at 16 KiB)
    if (__builtin_expect(sm->slot_parts == 1u && sm->hash_parts == 1u, 1)) {
        uint32_t spid = mds_tk_slot_pids(st)[0];
        uint32_t hpid = mds_tk_hash_pids(st, sm)[0];
        void* sbase = NULL;
        void* hbase = NULL;
        int rc = mds_part_acquire_rw(st, spid, &sbase);
        if (rc != MDS_OK)
            return rc;
        rc = mds_part_acquire_rw(st, hpid, &hbase);
        if (rc != MDS_OK) {
            mds_part_release_rw(st, spid, 0);
            return rc;
        }
        mds_topk_slot_t* slots = (mds_topk_slot_t*)sbase;
        mds_topk_hslot_t* htab = (mds_topk_hslot_t*)hbase;
        uint32_t mask = sm->hash_cap - 1u;

        int is_inline_key = (klen <= MDS_VAL_INLINE_MAX);
        dval_t inline_target = is_inline_key ? dval_make_inline_str(key, klen) : dval_undef();
        uint32_t idx = (uint32_t)h & mask;
        uint32_t first_tomb = MDS_INVALID_ID;
        int found = 0;
        uint32_t sidx = 0u;
        for (uint32_t step = 0; step < sm->hash_cap; step++) {
            mds_topk_hslot_t* hs = &htab[idx];
            if (hs->state == 0u) {
                if (first_tomb != MDS_INVALID_ID)
                    idx = first_tomb;
                break;
            }
            if (hs->state == 2u) {
                if (first_tomb == MDS_INVALID_ID)
                    first_tomb = idx;
            } else if (hs->hash == h) {
                dval_t sk = slots[hs->slot_idx].key;
                int eq = is_inline_key
                    ? (sk.lo == inline_target.lo && sk.hi == inline_target.hi)
                    : mds_tk_key_eq_raw(st, sk, key, klen);
                if (eq) {
                    sidx = hs->slot_idx;
                    found = 1;
                    break;
                }
            }
            idx = (idx + 1u) & mask;
        }

        if (found) {
            slots[sidx].count += n;
            sm->total += n;
            mds_store_mark_meta_dirty(st);
            mds_part_release_rw(st, hpid, 0);
            mds_part_release_rw(st, spid, 1);
            return MDS_OK;
        }

        if ((uint64_t)(sm->size + sm->hash_tombs + 1u) * 4u >= (uint64_t)sm->hash_cap * 3u
            || (htab[idx].state == 1u && first_tomb == MDS_INVALID_ID)) {
            memset(htab, 0, (size_t)sm->hash_cap * sizeof(mds_topk_hslot_t));
            sm->hash_tombs = 0u;
            for (uint32_t j = 0; j < sm->size; j++) {
                uint64_t sh = 0u;
                rc = mds_tk_hash_dval(st, slots[j].key, &sh);
                if (rc != MDS_OK) {
                    mds_part_release_rw(st, hpid, 1);
                    mds_part_release_rw(st, spid, 0);
                    return rc;
                }
                uint32_t p = (uint32_t)sh & mask;
                while (htab[p].state == 1u)
                    p = (p + 1u) & mask;
                htab[p].hash = sh;
                htab[p].slot_idx = j;
                htab[p].state = 1u;
            }
            idx = (uint32_t)h & mask;
            while (htab[idx].state == 1u)
                idx = (idx + 1u) & mask;
        }

        dval_t kv = dval_undef();
        if (klen <= MDS_VAL_INLINE_MAX) {
            kv = dval_make_inline_str(key, klen);
        } else {
            rc = dval_make_str(st, &sm->active_blob_part, key, klen, &kv);
            if (rc != MDS_OK) {
                mds_part_release_rw(st, hpid, 1);
                mds_part_release_rw(st, spid, 0);
                return rc;
            }
        }

        if (sm->size < sm->k) {
            uint32_t ni = sm->size++;
            slots[ni].key = kv;
            slots[ni].count = n;
            slots[ni].error = 0u;
            if (htab[idx].state == 2u && sm->hash_tombs > 0u)
                sm->hash_tombs--;
            htab[idx].hash = h;
            htab[idx].slot_idx = ni;
            htab[idx].state = 1u;
            sm->total += n;
            mds_store_mark_meta_dirty(st);
            mds_part_release_rw(st, hpid, 1);
            mds_part_release_rw(st, spid, 1);
            return MDS_OK;
        }

        uint32_t min_i = 0u;
        uint64_t min_c = slots[0].count;
        for (uint32_t j = 1u; j < sm->size; j++) {
            uint64_t jc = slots[j].count;
            if (jc < min_c || (jc == min_c && mds_tk_inline_cmp(st, slots[j].key, slots[min_i].key) < 0)) {
                min_i = j;
                min_c = jc;
            }
        }
        dval_t old_kv = slots[min_i].key;
        char* ev_s = NULL;
        size_t ev_len = 0u;
        uint64_t old_h = 0u;
        if (out_evicted_key) {
            rc = mds_ch_read_str(st, old_kv, &ev_s, &ev_len);
            if (rc != MDS_OK) {
                if (dval_is_ref(kv))
                    dval_release(st, kv);
                mds_part_release_rw(st, hpid, 1);
                mds_part_release_rw(st, spid, 0);
                return rc;
            }
            old_h = mds_xxh64(ev_s, ev_len, 0u);
        } else {
            rc = mds_tk_hash_dval(st, old_kv, &old_h);
            if (rc != MDS_OK) {
                if (dval_is_ref(kv))
                    dval_release(st, kv);
                mds_part_release_rw(st, hpid, 1);
                mds_part_release_rw(st, spid, 0);
                return rc;
            }
        }
        uint32_t dp = (uint32_t)old_h & mask;
        for (uint32_t step = 0; step < sm->hash_cap; step++) {
            if (htab[dp].state == 0u)
                break;
            if (htab[dp].state == 1u && htab[dp].slot_idx == min_i) {
                htab[dp].state = 2u;
                htab[dp].slot_idx = MDS_INVALID_ID;
                sm->hash_tombs++;
                break;
            }
            dp = (dp + 1u) & mask;
        }
        slots[min_i].key = kv;
        slots[min_i].count = min_c + n;
        slots[min_i].error = min_c;
        if (htab[idx].state == 2u && sm->hash_tombs > 0u)
            sm->hash_tombs--;
        htab[idx].hash = h;
        htab[idx].slot_idx = min_i;
        htab[idx].state = 1u;
        sm->total += n;
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, hpid, 1);
        mds_part_release_rw(st, spid, 1);
        if (dval_is_ref(old_kv))
            dval_release(st, old_kv);
        if (out_evicted)
            *out_evicted = 1;
        if (out_evicted_key)
            *out_evicted_key = ev_s;
        if (out_evicted_len)
            *out_evicted_len = ev_len;
        return MDS_OK;
    }

    if ((uint64_t)(sm->size + sm->hash_tombs + 1u) * 4u >= (uint64_t)sm->hash_cap * 3u) {
        int rrc = mds_tk_hash_rebuild(st);
        if (rrc != MDS_OK)
            return rrc;
        sm = mds_tk_sm(st);
    }

    uint32_t hslot = MDS_INVALID_ID;
    uint32_t sidx = MDS_INVALID_ID;
    int found = 0;
    int rc = mds_tk_hash_find(st, h, key, klen, &hslot, &sidx, &found);
    if (rc != MDS_OK)
        return rc;

    if (found) {
        mds_topk_slot_t sl;
        rc = mds_tk_read_slot(st, sidx, &sl);
        if (rc != MDS_OK)
            return rc;
        sl.count += n;
        rc = mds_tk_write_slot(st, sidx, &sl);
        if (rc != MDS_OK)
            return rc;
        mds_tk_sm(st)->total += n;
        mds_store_mark_meta_dirty(st);
        return MDS_OK;
    }

    if (sm->size < sm->k) {
        if (hslot == MDS_INVALID_ID) {
            rc = mds_tk_hash_rebuild(st);
            if (rc != MDS_OK)
                return rc;
            rc = mds_tk_hash_find(st, h, key, klen, &hslot, &sidx, &found);
            if (rc != MDS_OK)
                return rc;
        }
        dval_t kv = dval_undef();
        rc = dval_make_str(st, &mds_tk_sm(st)->active_blob_part, key, klen, &kv);
        if (rc != MDS_OK)
            return rc;
        uint32_t new_idx = mds_tk_sm(st)->size;
        mds_topk_slot_t sl = { kv, n, 0u };
        rc = mds_tk_write_slot(st, new_idx, &sl);
        if (rc != MDS_OK) {
            dval_release(st, kv);
            return rc;
        }
        rc = mds_tk_hash_put(st, hslot, h, new_idx);
        if (rc != MDS_OK)
            return rc;
        sm = mds_tk_sm(st);
        sm->size++;
        sm->total += n;
        mds_store_mark_meta_dirty(st);
        return MDS_OK;
    }

    // Evict minimum counter (smallest count, ties by key bytes)
    uint32_t min_idx = 0u;
    mds_topk_slot_t min_sl;
    rc = mds_tk_find_min_slot(st, &min_idx, &min_sl);
    if (rc != MDS_OK)
        return rc;

    char* ev_s = NULL;
    size_t ev_len = 0u;
    rc = mds_ch_read_str(st, min_sl.key, &ev_s, &ev_len);
    if (rc != MDS_OK)
        return rc;
    uint64_t ev_h = mds_xxh64(ev_s, ev_len, 0u);

    dval_t new_kv = dval_undef();
    rc = dval_make_str(st, &mds_tk_sm(st)->active_blob_part, key, klen, &new_kv);
    if (rc != MDS_OK) {
        free(ev_s);
        return rc;
    }

    rc = mds_tk_hash_del_sidx(st, ev_h, min_idx);
    if (rc != MDS_OK) {
        free(ev_s);
        dval_release(st, new_kv);
        return rc;
    }
    rc = mds_tk_hash_find(st, h, key, klen, &hslot, &sidx, &found);
    if (rc == MDS_OK && hslot == MDS_INVALID_ID) {
        rc = mds_tk_hash_rebuild(st);
        if (rc == MDS_OK)
            rc = mds_tk_hash_find(st, h, key, klen, &hslot, &sidx, &found);
    }
    if (rc != MDS_OK) {
        free(ev_s);
        dval_release(st, new_kv);
        return rc;
    }

    dval_t old_kv = min_sl.key;
    mds_topk_slot_t repl = { new_kv, min_sl.count + n, min_sl.count };
    rc = mds_tk_write_slot(st, min_idx, &repl);
    if (rc != MDS_OK) {
        free(ev_s);
        dval_release(st, new_kv);
        return rc;
    }
    rc = mds_tk_hash_put(st, hslot, h, min_idx);
    if (rc != MDS_OK) {
        free(ev_s);
        return rc;
    }
    if (dval_is_ref(old_kv))
        dval_release(st, old_kv);
    mds_tk_sm(st)->total += n;
    mds_store_mark_meta_dirty(st);

    if (out_evicted)
        *out_evicted = 1;
    if (out_evicted_key)
        *out_evicted_key = ev_s;
    else
        free(ev_s);
    if (out_evicted_len)
        *out_evicted_len = ev_len;
    return MDS_OK;
}

int mds_topk_add_many(mds_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    const uint64_t* counts, size_t n)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint64_t sum = 0u;
    for (size_t i = 0; i < n; i++) {
        uint64_t c = counts ? counts[i] : 1u;
        if (c == 0u || UINT64_MAX - sum < c)
            return MDS_ERR_INVALID;
        sum += c;
    }
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    if (UINT64_MAX - sm->total < sum)
        return MDS_ERR_INVALID;
    if (n == 0u)
        return MDS_OK;

    // Fast path when counters and hash index each fit in 1 partition (k <= 512 at 16 KiB)
    if (sm->slot_parts == 1u && sm->hash_parts == 1u) {
        uint32_t spid = mds_tk_slot_pids(st)[0];
        uint32_t hpid = mds_tk_hash_pids(st, sm)[0];
        void* sbase = NULL;
        void* hbase = NULL;
        int rc = mds_part_acquire_rw(st, spid, &sbase);
        if (rc != MDS_OK)
            return rc;
        rc = mds_part_acquire_rw(st, hpid, &hbase);
        if (rc != MDS_OK) {
            mds_part_release_rw(st, spid, 0);
            return rc;
        }
        mds_topk_slot_t* slots = (mds_topk_slot_t*)sbase;
        mds_topk_hslot_t* htab = (mds_topk_hslot_t*)hbase;
        uint32_t mask = sm->hash_cap - 1u;
        uint32_t tombs = 0u;
        for (uint32_t j = 0; j < sm->hash_cap; j++) {
            if (htab[j].state == 2u)
                tombs++;
        }

        for (size_t i = 0; i < n; i++) {
            const char* key = data ? (const char*)(data + offs[i]) : "";
            size_t klen = lens[i];
            uint64_t c = counts ? counts[i] : 1u;
            uint64_t h = mds_xxh64(key, klen, 0u);

            // Probe hash table directly in pinned partition memory
            uint32_t idx = (uint32_t)h & mask;
            uint32_t first_tomb = MDS_INVALID_ID;
            int found = 0;
            uint32_t sidx = 0u;
            for (uint32_t step = 0; step < sm->hash_cap; step++) {
                mds_topk_hslot_t* hs = &htab[idx];
                if (hs->state == 0u) {
                    if (first_tomb != MDS_INVALID_ID)
                        idx = first_tomb;
                    break;
                }
                if (hs->state == 2u) {
                    if (first_tomb == MDS_INVALID_ID)
                        first_tomb = idx;
                } else if (hs->hash == h && mds_tk_key_eq_raw(st, slots[hs->slot_idx].key, key, klen)) {
                    sidx = hs->slot_idx;
                    found = 1;
                    break;
                }
                idx = (idx + 1u) & mask;
            }

            if (found) {
                slots[sidx].count += c;
                sm->total += c;
                continue;
            }

            // Rehash in-place if tombstones fill > 25% of table
            if ((uint64_t)(sm->size + tombs + 1u) * 4u >= (uint64_t)sm->hash_cap * 3u) {
                memset(htab, 0, (size_t)sm->hash_cap * sizeof(mds_topk_hslot_t));
                tombs = 0u;
                for (uint32_t j = 0; j < sm->size; j++) {
                    char* s = NULL;
                    size_t sl = 0u;
                    rc = mds_ch_read_str(st, slots[j].key, &s, &sl);
                    if (rc != MDS_OK)
                        break;
                    uint64_t sh = mds_xxh64(s, sl, 0u);
                    free(s);
                    uint32_t p = (uint32_t)sh & mask;
                    while (htab[p].state == 1u)
                        p = (p + 1u) & mask;
                    htab[p].hash = sh;
                    htab[p].slot_idx = j;
                    htab[p].state = 1u;
                }
                if (rc != MDS_OK)
                    break;
                idx = (uint32_t)h & mask;
                while (htab[idx].state == 1u)
                    idx = (idx + 1u) & mask;
            }

            dval_t kv = dval_undef();
            if (klen <= MDS_VAL_INLINE_MAX) {
                kv = dval_make_inline_str(key, klen);
            } else {
                rc = dval_make_str(st, &sm->active_blob_part, key, klen, &kv);
                if (rc != MDS_OK)
                    break;
            }

            if (sm->size < sm->k) {
                uint32_t ni = sm->size++;
                slots[ni].key = kv;
                slots[ni].count = c;
                slots[ni].error = 0u;
                if (htab[idx].state == 2u && tombs > 0u)
                    tombs--;
                htab[idx].hash = h;
                htab[idx].slot_idx = ni;
                htab[idx].state = 1u;
                sm->total += c;
                continue;
            }

            // Evict minimum slot directly in pinned memory
            uint32_t min_i = 0u;
            uint64_t min_c = slots[0].count;
            for (uint32_t j = 1u; j < sm->size; j++) {
                uint64_t jc = slots[j].count;
                if (jc < min_c || (jc == min_c && mds_tk_inline_cmp(st, slots[j].key, slots[min_i].key) < 0)) {
                    min_i = j;
                    min_c = jc;
                }
            }
            dval_t old_kv = slots[min_i].key;
            uint64_t old_h = 0u;
            if (dval_tag(old_kv) == (uint8_t)MDS_VAL_STR_INLINE) {
                char tmp[15] = { 0 };
                size_t tl = dval_inline_str_bytes(old_kv, tmp);
                old_h = mds_xxh64(tmp, tl, 0u);
            } else {
                char* os = NULL;
                size_t ol = 0u;
                rc = mds_ch_read_str(st, old_kv, &os, &ol);
                if (rc != MDS_OK) {
                    if (dval_is_ref(kv))
                        dval_release(st, kv);
                    break;
                }
                old_h = mds_xxh64(os, ol, 0u);
                free(os);
            }
            uint32_t dp = (uint32_t)old_h & mask;
            for (uint32_t step = 0; step < sm->hash_cap; step++) {
                if (htab[dp].state == 0u)
                    break;
                if (htab[dp].state == 1u && htab[dp].slot_idx == min_i) {
                    htab[dp].state = 2u;
                    htab[dp].slot_idx = MDS_INVALID_ID;
                    tombs++;
                    break;
                }
                dp = (dp + 1u) & mask;
            }
            slots[min_i].key = kv;
            slots[min_i].count = min_c + c;
            slots[min_i].error = min_c;
            if (htab[idx].state == 2u && tombs > 0u)
                tombs--;
            htab[idx].hash = h;
            htab[idx].slot_idx = min_i;
            htab[idx].state = 1u;
            sm->total += c;
            if (dval_is_ref(old_kv))
                dval_release(st, old_kv);
        }

        sm->hash_tombs = tombs;
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, hpid, 1);
        mds_part_release_rw(st, spid, 1);
        return rc;
    }

    for (size_t i = 0; i < n; i++) {
        uint64_t c = counts ? counts[i] : 1u;
        int rc = mds_topk_add(st, data ? (const char*)(data + offs[i]) : "", lens[i], c, NULL, NULL, NULL);
        if (rc != MDS_OK)
            return rc;
    }
    return MDS_OK;
}

int mds_topk_query(mds_store_t* st, const char* key, size_t klen, int* out_found,
    uint64_t* out_count, uint64_t* out_error)
{
    if (!st || (!key && klen > 0u) || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    if (out_count)
        *out_count = 0u;
    if (out_error)
        *out_error = 0u;
    if (mds_tk_sm_const(st)->size == 0u)
        return MDS_OK;
    uint64_t h = mds_xxh64(key, klen, 0u);
    uint32_t sidx = MDS_INVALID_ID;
    int found = 0;
    int rc = mds_tk_hash_find(st, h, key, klen, NULL, &sidx, &found);
    if (rc != MDS_OK || !found)
        return rc;
    mds_topk_slot_t sl;
    rc = mds_tk_read_slot(st, sidx, &sl);
    if (rc != MDS_OK)
        return rc;
    *out_found = 1;
    if (out_count)
        *out_count = sl.count;
    if (out_error)
        *out_error = sl.error;
    return MDS_OK;
}

int mds_topk_query_many(mds_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    size_t n, double* out_counts, uint8_t* out_has)
{
    if (!st)
        return MDS_ERR_INVALID;
    for (size_t i = 0; i < n; i++) {
        int found = 0;
        uint64_t cnt = 0u;
        int rc = mds_topk_query(st, data ? (const char*)(data + offs[i]) : "", lens[i], &found, &cnt, NULL);
        if (rc != MDS_OK)
            return rc;
        if (out_counts)
            out_counts[i] = found ? (double)cnt : 0.0;
        if (out_has)
            out_has[i] = (uint8_t)found;
    }
    return MDS_OK;
}

static inline int mds_tk_item_lt(mds_store_t* st, const mds_topk_item_t* x, const mds_topk_item_t* y)
{
    if (x->count != y->count)
        return x->count > y->count;
    return dval_cmp(st, x->key, y->key) < 0;
}

static void mds_tk_sort_items(mds_store_t* st, mds_topk_item_t* a, size_t n)
{
    for (size_t start = n >> 1; start-- > 0u;) {
        size_t i = start;
        mds_topk_item_t v = a[i];
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= n)
                break;
            if (c + 1u < n && mds_tk_item_lt(st, &a[c], &a[c + 1u]))
                c++;
            if (!mds_tk_item_lt(st, &v, &a[c]))
                break;
            a[i] = a[c];
            i = c;
        }
        a[i] = v;
    }
    for (size_t end = n; end-- > 1u;) {
        mds_topk_item_t v = a[end];
        a[end] = a[0];
        size_t i = 0u;
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= end)
                break;
            if (c + 1u < end && mds_tk_item_lt(st, &a[c], &a[c + 1u]))
                c++;
            if (!mds_tk_item_lt(st, &v, &a[c]))
                break;
            a[i] = a[c];
            i = c;
        }
        a[i] = v;
    }
}

int mds_topk_list(mds_store_t* st, mds_topk_item_t** out_items, size_t* out_n)
{
    if (!st || !out_items || !out_n)
        return MDS_ERR_INVALID;
    *out_items = NULL;
    *out_n = 0u;
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;
    mds_topk_item_t* items = (mds_topk_item_t*)malloc((size_t)sm->size * sizeof(mds_topk_item_t));
    if (!items)
        return MDS_ERR_OOM;
    mds_part_rc_t src;
    mds_part_rc_init(&src, st);
    const uint32_t* spids = mds_tk_slot_pids(st);
    uint32_t ssh = mds_rt_sh(st, 5u);
    uint32_t smask = (1u << ssh) - 1u;
    for (uint32_t i = 0; i < sm->size; i++) {
        uint32_t pi = i >> ssh;
        if (pi >= sm->slot_parts) {
            mds_part_rc_done(&src);
            free(items);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&src, spids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&src);
            free(items);
            return rc;
        }
        const mds_topk_slot_t* sl = &((const mds_topk_slot_t*)src.base)[i & smask];
        items[i].key = sl->key;
        items[i].count = sl->count;
        items[i].error = sl->error;
    }
    mds_part_rc_done(&src);
    mds_tk_sort_items(st, items, (size_t)sm->size);
    *out_items = items;
    *out_n = (size_t)sm->size;
    return MDS_OK;
}

typedef struct {
    char* key;
    size_t len;
    uint64_t count;
    uint64_t error;
} mds_tk_mrec_t;

_Static_assert(sizeof(mds_tk_mrec_t) == 32u, "mds_tk_mrec_t 32B");

static int mds_tk_mrec_cmp(const void* a, const void* b)
{
    const mds_tk_mrec_t* x = (const mds_tk_mrec_t*)a;
    const mds_tk_mrec_t* y = (const mds_tk_mrec_t*)b;
    if (x->count != y->count)
        return x->count > y->count ? -1 : 1;
    size_t m = x->len < y->len ? x->len : y->len;
    int c = m ? memcmp(x->key, y->key, m) : 0;
    return c ? c : (x->len > y->len) - (x->len < y->len);
}

int mds_topk_merge(mds_store_t* dst, mds_store_t* src)
{
    if (!dst || !src || dst == src)
        return MDS_ERR_TYPE;
    if (mds_store_is_readonly(dst))
        return MDS_ERR_RDONLY;
    const mds_topk_smeta_t* dsm = mds_tk_sm_const(dst);
    const mds_topk_smeta_t* ssm = mds_tk_sm_const(src);
    if (dsm->k != ssm->k)
        return MDS_ERR_TYPE;
    uint32_t k = dsm->k;
    if (UINT64_MAX - dsm->total < ssm->total)
        return MDS_ERR_INVALID;
    uint64_t new_total = dsm->total + ssm->total;

    uint64_t d_min = 0u, s_min = 0u;
    if (dsm->size == k) {
        uint32_t mi = 0u;
        mds_topk_slot_t ms;
        int rc = mds_tk_find_min_slot(dst, &mi, &ms);
        if (rc != MDS_OK)
            return rc;
        d_min = ms.count;
    }
    if (ssm->size == k) {
        uint32_t mi = 0u;
        mds_topk_slot_t ms;
        int rc = mds_tk_find_min_slot(src, &mi, &ms);
        if (rc != MDS_OK)
            return rc;
        s_min = ms.count;
    }

    size_t max_n = (size_t)dsm->size + (size_t)ssm->size;
    if (max_n == 0u)
        return MDS_OK;
    mds_tk_mrec_t* recs = (mds_tk_mrec_t*)calloc(max_n, sizeof(mds_tk_mrec_t));
    if (!recs)
        return MDS_ERR_OOM;
    size_t rn = 0u;
    int rc = MDS_OK;

    for (uint32_t i = 0; i < dsm->size && rc == MDS_OK; i++) {
        mds_topk_slot_t sl;
        memset(&sl, 0, sizeof(sl));
        rc = mds_tk_read_slot(dst, i, &sl);
        if (rc != MDS_OK)
            break;
        char* s = NULL;
        size_t slen = 0u;
        rc = mds_ch_read_str(dst, sl.key, &s, &slen);
        if (rc != MDS_OK)
            break;
        int sfound = 0;
        uint64_t sc = 0u, se = 0u;
        rc = mds_topk_query(src, s, slen, &sfound, &sc, &se);
        if (rc != MDS_OK) {
            free(s);
            break;
        }
        recs[rn].key = s;
        recs[rn].len = slen;
        if (sfound) {
            recs[rn].count = sl.count + sc;
            recs[rn].error = sl.error + se;
        } else {
            recs[rn].count = sl.count + s_min;
            recs[rn].error = sl.error + s_min;
        }
        rn++;
    }

    for (uint32_t i = 0; i < ssm->size && rc == MDS_OK; i++) {
        mds_topk_slot_t sl;
        memset(&sl, 0, sizeof(sl));
        rc = mds_tk_read_slot(src, i, &sl);
        if (rc != MDS_OK)
            break;
        char* s = NULL;
        size_t slen = 0u;
        rc = mds_ch_read_str(src, sl.key, &s, &slen);
        if (rc != MDS_OK)
            break;
        int dfound = 0;
        rc = mds_topk_query(dst, s, slen, &dfound, NULL, NULL);
        if (rc != MDS_OK || dfound) {
            free(s);
            continue;
        }
        recs[rn].key = s;
        recs[rn].len = slen;
        recs[rn].count = sl.count + d_min;
        recs[rn].error = sl.error + d_min;
        rn++;
    }

    if (rc == MDS_OK) {
        qsort(recs, rn, sizeof(mds_tk_mrec_t), mds_tk_mrec_cmp);
        size_t keep = rn > k ? k : rn;
        rc = mds_topk_clear(dst);
        size_t written = 0u;
        for (size_t i = 0; i < keep && rc == MDS_OK; i++) {
            dval_t kv = dval_undef();
            rc = dval_make_str(dst, &mds_tk_sm(dst)->active_blob_part, recs[i].key, recs[i].len, &kv);
            if (rc != MDS_OK)
                break;
            mds_topk_slot_t sl = { kv, recs[i].count, recs[i].error };
            rc = mds_tk_write_slot(dst, (uint32_t)i, &sl);
            if (rc != MDS_OK) {
                dval_release(dst, kv);
                break;
            }
            written++;
        }
        if (rc == MDS_OK) {
            mds_topk_smeta_t* m = mds_tk_sm(dst);
            m->size = (uint32_t)keep;
            m->total = new_total;
            rc = mds_tk_hash_rebuild(dst);
            mds_store_mark_meta_dirty(dst);
        } else {
            for (size_t i = 0; i < written; i++) {
                mds_topk_slot_t sl;
                if (mds_tk_read_slot(dst, (uint32_t)i, &sl) == MDS_OK && dval_is_ref(sl.key))
                    dval_release(dst, sl.key);
            }
        }
    }

    for (size_t i = 0; i < rn; i++)
        free(recs[i].key);
    free(recs);
    return rc;
}

int mds_topk_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t k = mds_tk_sm_const(st)->k;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    memset(sm, 0, sizeof(*sm));
    return mds_topk_init(st, k);
}
