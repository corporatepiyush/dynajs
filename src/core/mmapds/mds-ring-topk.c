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
// ConsistentHash (meta-resident sorted SoA ring in idx.mds + 64B-hdr nodes)
// =========================================================================

#define MDS_CH_RT_MAGIC 0x4D444349u
#define MDS_CH_HDR_OFF 64u

typedef struct {
    uint32_t magic;
    uint32_t node_parts;
    uint32_t node_part_cap;
    uint32_t point_count;
    uint32_t point_cap;
    uint32_t flags;
    uint64_t reserved;
} mds_ch_rt_hdr_t;

_Static_assert(sizeof(mds_ch_rt_hdr_t) == 32, "mds_ch_rt_hdr_t must be 32 bytes");

typedef struct {
    mds_ch_rt_hdr_t* hdr;
    uint32_t* node_pids;
    uint64_t* ring_hashes;
    uint32_t* ring_nidxs;
    size_t off_npids;
    size_t off_hashes;
    size_t off_nidxs;
    size_t total_bytes;
} mds_ch_rt_t;

static inline mds_ch_smeta_t* mds_ch_sm(rtk_store_t* st)
{
    return (mds_ch_smeta_t*)rtk_store_smeta(st);
}

static inline const mds_ch_smeta_t* mds_ch_sm_const(const rtk_store_t* st)
{
    return (const mds_ch_smeta_t*)rtk_store_smeta_const(st);
}

static inline uint32_t mds_ch_expected_nepp(const rtk_store_t* st)
{
    uint32_t psize = rtk_store_part_size(st);
    return (psize > MDS_CH_HDR_OFF) ? ((psize - MDS_CH_HDR_OFF) / (uint32_t)sizeof(mds_ch_node_t)) : 0u;
}

static inline rtk_dpart_hdr_t* mds_ch_dhdr(void* pbase)
{
    return (rtk_dpart_hdr_t*)pbase;
}

static inline const rtk_dpart_hdr_t* mds_ch_dhdr_const(const void* pbase)
{
    return (const rtk_dpart_hdr_t*)pbase;
}

static inline mds_ch_node_t* mds_ch_nodes_ptr(void* pbase)
{
    return (mds_ch_node_t*)(void*)((uint8_t*)pbase + MDS_CH_HDR_OFF);
}

static inline const mds_ch_node_t* mds_ch_nodes_const(const void* pbase)
{
    return (const mds_ch_node_t*)(const void*)((const uint8_t*)pbase + MDS_CH_HDR_OFF);
}

static void mds_ch_init_dpart_hdr(rtk_store_t* st, uint32_t pid, void* pbase, uint32_t used_bytes)
{
    rtk_dpart_hdr_t* dh = mds_ch_dhdr(pbase);
    memset(dh, 0, sizeof(*dh));
    dh->magic = RTK_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)RTK_KIND_CONSISTENTHASH;
    dh->used_bytes = used_bytes;
    rtk_part_set_used(st, pid, used_bytes);
}

static int mds_ch_dpart_valid(const rtk_store_t* st, uint32_t pid, const void* pbase)
{
    const rtk_dpart_hdr_t* dh = mds_ch_dhdr_const(pbase);
    uint32_t psize = rtk_store_part_size(st);
    return dh->magic == RTK_DPART_MAGIC && dh->ds_kind == (uint32_t)RTK_KIND_CONSISTENTHASH
        && dh->part_id == pid && dh->used_bytes >= MDS_CH_HDR_OFF && dh->used_bytes <= psize;
}

static inline size_t mds_ch_align8(size_t n)
{
    return (n + 7u) & ~(size_t)7u;
}

static void mds_ch_release_val(rtk_store_t* st, rtk_dval_t v)
{
    if (!st || !rtk_dval_is_ref(v))
        return;
    uint32_t bpid = rtk_dval_ref_part(v);
    rtk_dval_release(st, v);
    mds_ch_smeta_t* sm = mds_ch_sm(st);
    if (sm->active_blob_part == bpid) {
        const rtk_part_entry_t* pe = rtk_store_part_entry_const(st, bpid);
        if (!pe || (pe->flags & RTK_PART_FREE) != 0u)
            sm->active_blob_part = RTK_INVALID_ID;
    }
}

static int mds_ch_rt_layout(uint32_t np_cap, uint32_t pt_cap, mds_ch_rt_t* out)
{
    if (np_cap > (1u << 24) || pt_cap > MDS_CH_MAX_POINTS)
        return RTK_ERR_FULL;
    size_t np_bytes = (size_t)np_cap * sizeof(uint32_t);
    size_t off_np = sizeof(mds_ch_rt_hdr_t);
    size_t off_h = mds_ch_align8(off_np + np_bytes);
    size_t h_bytes = (size_t)pt_cap * sizeof(uint64_t);
    size_t n_bytes = (size_t)pt_cap * sizeof(uint32_t);
    memset(out, 0, sizeof(*out));
    out->off_npids = off_np;
    out->off_hashes = off_h;
    out->off_nidxs = off_h + h_bytes;
    out->total_bytes = mds_ch_align8(out->off_nidxs + n_bytes);
    return RTK_OK;
}

static int mds_ch_rt_bind(void* base, size_t rlen, mds_ch_rt_t* out)
{
    if (!base || rlen < sizeof(mds_ch_rt_hdr_t))
        return RTK_ERR_CORRUPT;
    mds_ch_rt_hdr_t* h = (mds_ch_rt_hdr_t*)base;
    if (h->magic != MDS_CH_RT_MAGIC || h->node_parts > h->node_part_cap || h->point_count > h->point_cap)
        return RTK_ERR_CORRUPT;
    mds_ch_rt_t lay;
    if (mds_ch_rt_layout(h->node_part_cap, h->point_cap, &lay) != RTK_OK || lay.total_bytes > rlen)
        return RTK_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    lay.hdr = h;
    lay.node_pids = (uint32_t*)(void*)(p + lay.off_npids);
    lay.ring_hashes = (uint64_t*)(void*)(p + lay.off_hashes);
    lay.ring_nidxs = (uint32_t*)(void*)(p + lay.off_nidxs);
    *out = lay;
    return RTK_OK;
}

static int mds_ch_rt_get(rtk_store_t* st, mds_ch_rt_t* out)
{
    size_t rlen = 0u;
    void* base = rtk_store_routing_ptr(st, &rlen);
    return mds_ch_rt_bind(base, rlen, out);
}

static int mds_ch_rt_get_const(const rtk_store_t* st, mds_ch_rt_t* out)
{
    size_t rlen = 0u;
    const void* base = rtk_store_routing_ptr_const(st, &rlen);
    return mds_ch_rt_bind((void*)(uintptr_t)base, rlen, out);
}

static int mds_ch_rt_ensure(rtk_store_t* st, uint32_t min_np, uint32_t min_pts)
{
    mds_ch_rt_t cur;
    int rc = mds_ch_rt_get(st, &cur);
    if (rc != RTK_OK)
        return rc;
    uint32_t n_np = cur.hdr->node_part_cap;
    uint32_t n_pt = cur.hdr->point_cap;
    if (min_np <= n_np && min_pts <= n_pt)
        return RTK_OK;
    if (n_np == 0u)
        n_np = 4u;
    while (n_np < min_np) {
        if (n_np > (UINT32_MAX >> 1))
            return RTK_ERR_FULL;
        n_np <<= 1;
    }
    if (n_pt == 0u)
        n_pt = 256u;
    while (n_pt < min_pts) {
        if (n_pt > (UINT32_MAX >> 1))
            return RTK_ERR_FULL;
        n_pt <<= 1;
    }

    mds_ch_rt_t nlay;
    rc = mds_ch_rt_layout(n_np, n_pt, &nlay);
    if (rc != RTK_OK)
        return rc;

    uint32_t old_np = cur.hdr->node_parts;
    uint32_t old_pc = cur.hdr->point_count;
    uint8_t* tmp = (uint8_t*)calloc(1u, nlay.total_bytes);
    if (!tmp)
        return RTK_ERR_OOM;
    mds_ch_rt_hdr_t* nh = (mds_ch_rt_hdr_t*)(void*)tmp;
    nh->magic = MDS_CH_RT_MAGIC;
    nh->node_parts = old_np;
    nh->node_part_cap = n_np;
    nh->point_count = old_pc;
    nh->point_cap = n_pt;
    if (old_np > 0u)
        memcpy(tmp + nlay.off_npids, cur.node_pids, (size_t)old_np * sizeof(uint32_t));
    if (old_pc > 0u) {
        memcpy(tmp + nlay.off_hashes, cur.ring_hashes, (size_t)old_pc * sizeof(uint64_t));
        memcpy(tmp + nlay.off_nidxs, cur.ring_nidxs, (size_t)old_pc * sizeof(uint32_t));
    }

    rc = rtk_store_routing_resize(st, nlay.total_bytes);
    if (rc != RTK_OK) {
        free(tmp);
        return rc;
    }
    memcpy(rtk_store_routing_ptr(st, NULL), tmp, nlay.total_bytes);
    free(tmp);
    rtk_store_mark_routing_dirty(st, 0u, nlay.total_bytes);
    return RTK_OK;
}

static int mds_ch_read_str(rtk_store_t* st, rtk_dval_t dv, char** out_s, size_t* out_len)
{
    if (rtk_dval_tag(dv) == (uint8_t)RTK_VAL_STR_INLINE) {
        char tmp[16];
        size_t len = rtk_dval_inline_str_bytes(dv, tmp);
        char* s = (char*)calloc(len + 1u, 1u);
        if (!s)
            return RTK_ERR_OOM;
        if (len > 0u)
            rtk_copy_small_le16(s, tmp, len);
        *out_s = s;
        *out_len = len;
        return RTK_OK;
    }
    uint8_t* buf = NULL;
    size_t len = 0u;
    int rc = rtk_dval_read_payload(st, dv, &buf, &len);
    if (rc != RTK_OK)
        return rc;
    *out_s = (char*)buf;
    *out_len = len;
    return RTK_OK;
}

static int mds_ch_read_node(rtk_store_t* st, uint32_t idx, mds_ch_node_t* out)
{
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    uint32_t nepp = sm->node_epp;
    if (nepp == 0u)
        return RTK_ERR_CORRUPT;
    uint32_t pi = (__builtin_expect(idx < nepp, 1)) ? 0u : (idx / nepp);
    uint32_t local = (__builtin_expect(idx < nepp, 1)) ? idx : (idx % nepp);
    mds_ch_rt_t rt;
    int rc = mds_ch_rt_get_const(st, &rt);
    if (rc != RTK_OK || pi >= rt.hdr->node_parts)
        return RTK_ERR_CORRUPT;
    uint32_t pid = rt.node_pids[pi];
    const void* pbase = NULL;
    rc = rtk_part_acquire_ro(st, pid, &pbase);
    if (rc != RTK_OK)
        return rc;
    if (!mds_ch_dpart_valid(st, pid, pbase)) {
        rtk_part_release_ro(st, pid);
        return RTK_ERR_CORRUPT;
    }
    *out = mds_ch_nodes_const(pbase)[local];
    rtk_part_release_ro(st, pid);
    return RTK_OK;
}

static int mds_ch_write_node(rtk_store_t* st, uint32_t idx, const mds_ch_node_t* in)
{
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    uint32_t nepp = sm->node_epp;
    if (nepp == 0u)
        return RTK_ERR_CORRUPT;
    uint32_t pi = (__builtin_expect(idx < nepp, 1)) ? 0u : (idx / nepp);
    uint32_t local = (__builtin_expect(idx < nepp, 1)) ? idx : (idx % nepp);
    mds_ch_rt_t rt;
    int rc = mds_ch_rt_get_const(st, &rt);
    if (rc != RTK_OK || pi >= rt.hdr->node_parts)
        return RTK_ERR_CORRUPT;
    uint32_t pid = rt.node_pids[pi];
    void* pbase = NULL;
    rc = rtk_part_acquire_rw(st, pid, &pbase);
    if (rc != RTK_OK)
        return rc;
    if (!mds_ch_dpart_valid(st, pid, pbase)) {
        rtk_part_release_rw(st, pid, 0);
        return RTK_ERR_CORRUPT;
    }
    mds_ch_nodes_ptr(pbase)[local] = *in;
    uint32_t end_b = MDS_CH_HDR_OFF + (local + 1u) * (uint32_t)sizeof(mds_ch_node_t);
    rtk_dpart_hdr_t* dh = mds_ch_dhdr(pbase);
    if (end_b > dh->used_bytes) {
        dh->used_bytes = end_b;
        rtk_part_set_used(st, pid, end_b);
    }
    rtk_part_release_rw(st, pid, 1);
    return RTK_OK;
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

static void mds_ch_sort_u64(uint64_t* a, size_t n)
{
    for (size_t start = n >> 1; start-- > 0u;) {
        size_t i = start;
        uint64_t v = a[i];
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= n)
                break;
            if (c + 1u < n && a[c] < a[c + 1u])
                c++;
            if (v >= a[c])
                break;
            a[i] = a[c];
            i = c;
        }
        a[i] = v;
    }
    for (size_t end = n; end-- > 1u;) {
        uint64_t v = a[end];
        a[end] = a[0];
        size_t i = 0u;
        for (;;) {
            size_t c = (i << 1) + 1u;
            if (c >= end)
                break;
            if (c + 1u < end && a[c] < a[c + 1u])
                c++;
            if (v >= a[c])
                break;
            a[i] = a[c];
            i = c;
        }
        a[i] = v;
    }
}

static void mds_ch_hash_node_pts(const char* name, size_t len, uint32_t cnt, uint64_t seed, char* hbuf, uint64_t* out_h)
{
    if (len > 0u)
        memcpy(hbuf, name, len);
    hbuf[len] = '#';
    char* d = hbuf + len + 1u;
    size_t nd = 1u;
    d[0] = '0';
    for (uint32_t r = 0u; r < cnt; r++) {
        out_h[r] = mds_xxh64(hbuf, len + 1u + nd, seed);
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

static int mds_ch_node_name_cmp(rtk_store_t* st, uint32_t old_idx, const char* new_name, size_t new_len)
{
    mds_ch_node_t nd;
    if (mds_ch_read_node(st, old_idx, &nd) != RTK_OK)
        return 0;
    if (rtk_dval_tag(nd.name) == (uint8_t)RTK_VAL_STR_INLINE) {
        char tmp[15];
        size_t slen = rtk_dval_inline_str_bytes(nd.name, tmp);
        size_t m = slen < new_len ? slen : new_len;
        int c = m ? memcmp(tmp, new_name, m) : 0;
        if (c != 0)
            return c;
        return (slen < new_len) ? -1 : ((slen > new_len) ? 1 : 0);
    }
    if ((rtk_dval_meta(nd.name) & RTK_VAL_META_CHUNKED) == 0u) {
        const uint8_t* p = NULL;
        size_t slen = 0u;
        uint32_t bpid = RTK_INVALID_ID;
        if (rtk_dval_pin_ro(st, nd.name, &p, &slen, &bpid) != RTK_OK)
            return 0;
        size_t m = slen < new_len ? slen : new_len;
        int c = m ? memcmp(p, new_name, m) : 0;
        rtk_dval_unpin_ro(st, bpid);
        if (c != 0)
            return c;
        return (slen < new_len) ? -1 : ((slen > new_len) ? 1 : 0);
    }
    char* s = NULL;
    size_t slen = 0u;
    if (mds_ch_read_str(st, nd.name, &s, &slen) != RTK_OK)
        return 0;
    size_t m = slen < new_len ? slen : new_len;
    int c = m ? memcmp(s, new_name, m) : 0;
    free(s);
    if (c != 0)
        return c;
    return (slen < new_len) ? -1 : ((slen > new_len) ? 1 : 0);
}

static int mds_ch_rebuild_ring(rtk_store_t* st)
{
    mds_ch_smeta_t* sm = mds_ch_sm(st);
    uint32_t ncnt = sm->node_count;

    if (ncnt == 0u) {
        mds_ch_rt_t rt;
        int rc = mds_ch_rt_get(st, &rt);
        if (rc != RTK_OK)
            return rc;
        rt.hdr->point_count = 0u;
        rtk_store_mark_routing_dirty(st, 0u, sizeof(mds_ch_rt_hdr_t));
        sm->point_count = 0u;
        sm->ring_parts = 0u;
        rtk_store_mark_meta_dirty(st);
        return RTK_OK;
    }

    mds_ch_tmp_node_t* tnodes = (mds_ch_tmp_node_t*)calloc((size_t)ncnt, sizeof(mds_ch_tmp_node_t));
    if (!tnodes)
        return RTK_ERR_OOM;
    uint64_t total_pts = 0u;
    size_t max_nlen = 0u;
    int rc = RTK_OK;
    for (uint32_t i = 0u; i < ncnt; i++) {
        mds_ch_node_t nd;
        rc = mds_ch_read_node(st, i, &nd);
        if (rc != RTK_OK)
            break;
        rc = mds_ch_read_str(st, nd.name, &tnodes[i].name, &tnodes[i].len);
        if (rc != RTK_OK)
            break;
        tnodes[i].weight = nd.weight;
        if (tnodes[i].len > max_nlen)
            max_nlen = tnodes[i].len;
        total_pts += (uint64_t)nd.weight * (uint64_t)sm->replicas;
    }
    if (rc == RTK_OK && total_pts > MDS_CH_MAX_POINTS)
        rc = RTK_ERR_FULL;

    mds_ch_pt_t* pts = NULL;
    char* hbuf = NULL;
    if (rc == RTK_OK) {
        pts = (mds_ch_pt_t*)calloc((size_t)(total_pts ? total_pts : 1u), sizeof(mds_ch_pt_t));
        hbuf = (char*)malloc(max_nlen + 32u);
        if (!pts || !hbuf)
            rc = RTK_ERR_OOM;
    }
    if (rc == RTK_OK) {
        size_t pos = 0u;
        uint64_t seed = sm->seed;
        uint32_t reps = sm->replicas;
        for (uint32_t i = 0u; i < ncnt; i++) {
            uint32_t cnt = tnodes[i].weight * reps;
            size_t len = tnodes[i].len;
            if (len > 0u)
                memcpy(hbuf, tnodes[i].name, len);
            hbuf[len] = '#';
            char* d = hbuf + len + 1u;
            size_t nd = 1u;
            d[0] = '0';
            for (uint32_t r = 0u; r < cnt; r++) {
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
        rc = mds_ch_rt_ensure(st, mds_ch_sm_const(st)->node_parts, (uint32_t)total_pts);
    }

    if (rc == RTK_OK) {
        mds_ch_rt_t rt;
        rc = mds_ch_rt_get(st, &rt);
        if (rc == RTK_OK) {
            for (uint32_t i = 0u; i < (uint32_t)total_pts; i++) {
                rt.ring_hashes[i] = pts[i].hash;
                rt.ring_nidxs[i] = pts[i].node_idx;
            }
            rt.hdr->point_count = (uint32_t)total_pts;
            rtk_store_mark_routing_dirty(st, 0u, rt.total_bytes);
            sm = mds_ch_sm(st);
            sm->point_count = (uint32_t)total_pts;
            sm->ring_parts = 0u;
            rtk_store_mark_meta_dirty(st);
        }
    }
    free(pts);
    free(hbuf);
    for (uint32_t i = 0u; i < ncnt; i++)
        free(tnodes[i].name);
    free(tnodes);
    return rc;
}

int mds_ch_init(rtk_store_t* st, uint32_t replicas, uint64_t seed)
{
    if (!st || replicas == 0u || replicas > 1000u)
        return RTK_ERR_INVALID;
    mds_ch_smeta_t* sm = mds_ch_sm(st);
    if (sm->magic == MDS_CH_MAGIC)
        return RTK_OK;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;

    mds_ch_rt_t lay;
    int rc = mds_ch_rt_layout(4u, 256u, &lay);
    if (rc != RTK_OK)
        return rc;
    rc = rtk_store_routing_resize(st, lay.total_bytes);
    if (rc != RTK_OK)
        return rc;
    void* rbase = rtk_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_ch_rt_hdr_t* rh = (mds_ch_rt_hdr_t*)rbase;
    rh->magic = MDS_CH_RT_MAGIC;
    rh->node_parts = 0u;
    rh->node_part_cap = 4u;
    rh->point_count = 0u;
    rh->point_cap = 256u;
    rtk_store_mark_routing_dirty(st, 0u, lay.total_bytes);

    sm = mds_ch_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_CH_MAGIC;
    sm->replicas = replicas;
    sm->node_epp = mds_ch_expected_nepp(st);
    sm->ring_epp = 0u;
    sm->active_blob_part = RTK_INVALID_ID;
    sm->seed = seed;
    rtk_store_mark_meta_dirty(st);
    return RTK_OK;
}

int mds_ch_validate_open(rtk_store_t* st)
{
    if (!st)
        return RTK_ERR_CORRUPT;
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    uint32_t exp_nepp = mds_ch_expected_nepp(st);
    if (sm->magic != MDS_CH_MAGIC || sm->replicas == 0u || sm->replicas > 1000u
        || exp_nepp == 0u || sm->node_epp != exp_nepp || sm->point_count > MDS_CH_MAX_POINTS)
        return RTK_ERR_CORRUPT;
    if ((uint64_t)sm->node_count > (uint64_t)sm->node_parts * (uint64_t)sm->node_epp)
        return RTK_ERR_CORRUPT;
    mds_ch_rt_t rt;
    if (mds_ch_rt_get_const(st, &rt) != RTK_OK)
        return RTK_ERR_CORRUPT;
    if (rt.hdr->node_parts != sm->node_parts || rt.hdr->point_count != sm->point_count)
        return RTK_ERR_CORRUPT;
    uint32_t pcnt = rtk_store_part_count(st);
    if (sm->active_blob_part != RTK_INVALID_ID && sm->active_blob_part >= pcnt)
        return RTK_ERR_CORRUPT;
    uint8_t* seen_p = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen_p)
        return RTK_ERR_OOM;
    if (sm->active_blob_part != RTK_INVALID_ID)
        seen_p[sm->active_blob_part] = 1u;
    uint64_t expected_pts = 0u;
    for (uint32_t i = 0u; i < sm->node_parts; i++) {
        uint32_t pid = rt.node_pids[i];
        if (pid >= pcnt || seen_p[pid]) {
            free(seen_p);
            return RTK_ERR_CORRUPT;
        }
        seen_p[pid] = 1u;
        const rtk_part_entry_t* pe = rtk_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & RTK_PART_FREE) != 0u) {
            free(seen_p);
            return RTK_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = rtk_part_acquire_ro(st, pid, &pbase);
        if (rc != RTK_OK) {
            free(seen_p);
            return rc;
        }
        int ok = mds_ch_dpart_valid(st, pid, pbase);
        if (ok) {
            uint32_t base_id = i * exp_nepp;
            if (base_id < sm->node_count) {
                uint32_t take = sm->node_count - base_id;
                if (take > exp_nepp)
                    take = exp_nepp;
                const mds_ch_node_t* nodes = mds_ch_nodes_const(pbase);
                for (uint32_t j = 0u; j < take; j++) {
                    if (nodes[j].weight == 0u || nodes[j].weight > 1000u) {
                        ok = 0;
                        break;
                    }
                    expected_pts += (uint64_t)nodes[j].weight * (uint64_t)sm->replicas;
                }
            }
        }
        rtk_part_release_ro(st, pid);
        if (!ok) {
            free(seen_p);
            return RTK_ERR_CORRUPT;
        }
    }
    free(seen_p);
    if (expected_pts != (uint64_t)sm->point_count)
        return RTK_ERR_CORRUPT;
    for (uint32_t i = 0u; i < sm->point_count; i++) {
        if (rt.ring_nidxs[i] >= sm->node_count)
            return RTK_ERR_CORRUPT;
        if (i > 0u && rt.ring_hashes[i] < rt.ring_hashes[i - 1u])
            return RTK_ERR_CORRUPT;
    }
    return RTK_OK;
}

static int mds_ch_find_node(rtk_store_t* st, const char* name, size_t nlen, uint32_t* out_idx)
{
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    uint32_t nepp = sm->node_epp;
    if (nepp == 0u)
        return RTK_ERR_CORRUPT;
    mds_ch_rt_t rt;
    int rc = mds_ch_rt_get_const(st, &rt);
    if (rc != RTK_OK)
        return rc;
    rtk_part_rc_t prc;
    rtk_part_rc_init(&prc, st);
    *out_idx = RTK_INVALID_ID;
    for (uint32_t i = 0u; i < sm->node_count; i++) {
        uint32_t pi = (__builtin_expect(i < nepp, 1)) ? 0u : (i / nepp);
        uint32_t local = (__builtin_expect(i < nepp, 1)) ? i : (i % nepp);
        if (pi >= rt.hdr->node_parts) {
            rc = RTK_ERR_CORRUPT;
            break;
        }
        rc = rtk_part_rc_pin(&prc, rt.node_pids[pi]);
        if (rc != RTK_OK)
            break;
        rtk_dval_t nv = mds_ch_nodes_const(prc.base)[local].name;
        int eq = 0;
        if (rtk_dval_tag(nv) == (uint8_t)RTK_VAL_STR_INLINE) {
            char tmp[15];
            size_t il = rtk_dval_inline_str_bytes(nv, tmp);
            eq = (il == nlen && (nlen == 0u || memcmp(tmp, name, nlen) == 0));
        } else if ((rtk_dval_meta(nv) & RTK_VAL_META_CHUNKED) == 0u) {
            const uint8_t* p = NULL;
            size_t slen = 0u;
            uint32_t bpid = RTK_INVALID_ID;
            rc = rtk_dval_pin_ro(st, nv, &p, &slen, &bpid);
            if (rc != RTK_OK)
                break;
            eq = (slen == nlen && (nlen == 0u || memcmp(p, name, nlen) == 0));
            rtk_dval_unpin_ro(st, bpid);
        } else {
            char* s = NULL;
            size_t slen = 0u;
            rc = mds_ch_read_str(st, nv, &s, &slen);
            if (rc != RTK_OK)
                break;
            eq = (slen == nlen && (nlen == 0u || memcmp(s, name, nlen) == 0));
            free(s);
        }
        if (eq) {
            *out_idx = i;
            break;
        }
    }
    rtk_part_rc_done(&prc);
    return rc;
}

int mds_ch_add_node(rtk_store_t* st, const char* name, size_t nlen, uint32_t weight)
{
    if (!st || (!name && nlen > 0u) || weight == 0u || weight > 1000u)
        return RTK_ERR_INVALID;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;

    uint32_t existing = RTK_INVALID_ID;
    int rc = mds_ch_find_node(st, name, nlen, &existing);
    if (rc != RTK_OK)
        return rc;

    mds_ch_smeta_t* sm = mds_ch_sm(st);
    uint32_t add_cnt = weight * sm->replicas;
    uint64_t new_total = (uint64_t)sm->point_count + (uint64_t)add_cnt;
    if (existing != RTK_INVALID_ID) {
        mds_ch_node_t nd;
        rc = mds_ch_read_node(st, existing, &nd);
        if (rc != RTK_OK)
            return rc;
        if (nd.weight == weight)
            return RTK_OK;
        uint32_t old_weight = nd.weight;
        new_total -= (uint64_t)old_weight * (uint64_t)sm->replicas;
        if (new_total > MDS_CH_MAX_POINTS)
            return RTK_ERR_FULL;
        nd.weight = weight;
        rc = mds_ch_write_node(st, existing, &nd);
        if (rc != RTK_OK)
            return rc;
        rc = mds_ch_rebuild_ring(st);
        if (rc != RTK_OK) {
            nd.weight = old_weight;
            (void)mds_ch_write_node(st, existing, &nd);
        }
        return rc;
    }

    if (new_total > MDS_CH_MAX_POINTS)
        return RTK_ERR_FULL;

    uint32_t idx = sm->node_count;
    uint32_t nepp = sm->node_epp;
    if (nepp == 0u)
        return RTK_ERR_CORRUPT;
    uint32_t pi = idx / nepp;
    int need_part = (pi >= sm->node_parts);

    // Pre-hash & sort only the new node's points before mutating ring
    uint64_t* new_h = (uint64_t*)malloc((size_t)add_cnt * sizeof(uint64_t));
    char* hbuf = (char*)malloc(nlen + 32u);
    if (!new_h || !hbuf) {
        free(new_h);
        free(hbuf);
        return RTK_ERR_OOM;
    }
    mds_ch_hash_node_pts(name, nlen, add_cnt, sm->seed, hbuf, new_h);
    free(hbuf);
    mds_ch_sort_u64(new_h, (size_t)add_cnt);

    rc = mds_ch_rt_ensure(st, need_part ? (sm->node_parts + 1u) : sm->node_parts, (uint32_t)new_total);
    if (rc != RTK_OK) {
        free(new_h);
        return rc;
    }

    if (need_part) {
        uint32_t pid = RTK_INVALID_ID;
        rc = rtk_part_alloc(st, RTK_PART_ACTIVE, &pid);
        if (rc != RTK_OK) {
            free(new_h);
            return rc;
        }
        void* pbase = NULL;
        rc = rtk_part_acquire_rw(st, pid, &pbase);
        if (rc != RTK_OK) {
            (void)rtk_part_free(st, pid);
            free(new_h);
            return rc;
        }
        mds_ch_init_dpart_hdr(st, pid, pbase, MDS_CH_HDR_OFF);
        rtk_part_release_rw(st, pid, 1);

        mds_ch_rt_t rt;
        rc = mds_ch_rt_get(st, &rt);
        if (rc != RTK_OK) {
            (void)rtk_part_free(st, pid);
            free(new_h);
            return rc;
        }
        sm = mds_ch_sm(st);
        rt.node_pids[sm->node_parts] = pid;
        rt.hdr->node_parts = sm->node_parts + 1u;
        rtk_store_mark_routing_dirty(st, 0u, rt.off_npids + (size_t)rt.hdr->node_parts * sizeof(uint32_t));
        sm->node_parts++;
        rtk_store_mark_meta_dirty(st);
    }

    rtk_dval_t nv = rtk_dval_undef();
    rc = rtk_dval_make_str(st, &mds_ch_sm(st)->active_blob_part, name, nlen, &nv);
    if (rc != RTK_OK) {
        free(new_h);
        return rc;
    }
    mds_ch_node_t nd;
    memset(&nd, 0, sizeof(nd));
    nd.name = nv;
    nd.weight = weight;
    nd.active = 1u;
    rc = mds_ch_write_node(st, idx, &nd);
    if (rc != RTK_OK) {
        mds_ch_release_val(st, nv);
        free(new_h);
        return rc;
    }

    // In-place O(N) backward merge of sorted new_h[] into sorted idx.mds SoA ring (0 full-ring alloc!)
    mds_ch_rt_t rt;
    rc = mds_ch_rt_get(st, &rt);
    if (rc != RTK_OK) {
        free(new_h);
        return rc;
    }
    uint32_t i = rt.hdr->point_count;
    uint32_t j = add_cnt;
    uint32_t dst = (uint32_t)new_total;
    uint64_t* rh = rt.ring_hashes;
    uint32_t* rn = rt.ring_nidxs;
    while (j > 0u) {
        if (i == 0u) {
            j--;
            dst--;
            rh[dst] = new_h[j];
            rn[dst] = idx;
            continue;
        }
        uint64_t oh = rh[i - 1u];
        uint64_t nh = new_h[j - 1u];
        int take_old;
        if (oh != nh)
            take_old = (oh > nh);
        else
            take_old = (mds_ch_node_name_cmp(st, rn[i - 1u], name, nlen) > 0);
        dst--;
        if (take_old) {
            i--;
            rh[dst] = oh;
            rn[dst] = rn[i];
        } else {
            j--;
            rh[dst] = nh;
            rn[dst] = idx;
        }
    }
    free(new_h);

    rt.hdr->point_count = (uint32_t)new_total;
    rtk_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    sm = mds_ch_sm(st);
    sm->node_count++;
    sm->point_count = (uint32_t)new_total;
    rtk_store_mark_meta_dirty(st);
    return RTK_OK;
}

int mds_ch_remove_node(rtk_store_t* st, const char* name, size_t nlen, int* out_removed)
{
    if (!st || (!name && nlen > 0u) || !out_removed)
        return RTK_ERR_INVALID;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;
    *out_removed = 0;
    uint32_t idx = RTK_INVALID_ID;
    int rc = mds_ch_find_node(st, name, nlen, &idx);
    if (rc != RTK_OK || idx == RTK_INVALID_ID)
        return rc;

    mds_ch_rt_t rt;
    rc = mds_ch_rt_get(st, &rt);
    if (rc != RTK_OK)
        return rc;

    mds_ch_node_t victim;
    rc = mds_ch_read_node(st, idx, &victim);
    if (rc != RTK_OK)
        return rc;
    uint32_t ncnt = mds_ch_sm(st)->node_count;
    for (uint32_t i = idx; i + 1u < ncnt; i++) {
        mds_ch_node_t nx;
        rc = mds_ch_read_node(st, i + 1u, &nx);
        if (rc != RTK_OK)
            return rc;
        rc = mds_ch_write_node(st, i, &nx);
        if (rc != RTK_OK)
            return rc;
    }

    // In-place O(N) linear filter of idx.mds SoA ring (0 re-hashing, 0 re-sorting!)
    uint32_t old_pc = rt.hdr->point_count;
    uint32_t w = 0u;
    uint64_t* rh = rt.ring_hashes;
    uint32_t* rn = rt.ring_nidxs;
    for (uint32_t r = 0u; r < old_pc; r++) {
        uint32_t ni = rn[r];
        if (ni == idx)
            continue;
        rh[w] = rh[r];
        rn[w] = (ni > idx) ? (ni - 1u) : ni;
        w++;
    }
    rt.hdr->point_count = w;
    rtk_store_mark_routing_dirty(st, 0u, rt.total_bytes);

    mds_ch_smeta_t* sm = mds_ch_sm(st);
    sm->node_count--;
    sm->point_count = w;
    rtk_store_mark_meta_dirty(st);
    mds_ch_release_val(st, victim.name);
    *out_removed = 1;
    return RTK_OK;
}

int mds_ch_has_node(rtk_store_t* st, const char* name, size_t nlen, int* out_has)
{
    if (!st || (!name && nlen > 0u) || !out_has)
        return RTK_ERR_INVALID;
    uint32_t idx = RTK_INVALID_ID;
    int rc = mds_ch_find_node(st, name, nlen, &idx);
    if (rc != RTK_OK)
        return rc;
    *out_has = (idx != RTK_INVALID_ID) ? 1 : 0;
    return RTK_OK;
}

static inline uint32_t mds_ch_bsearch_ring(const uint64_t* hashes, uint32_t npts, uint64_t h)
{
    uint32_t lo = 0u, hi = npts;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (hashes[mid] < h)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return (lo < npts) ? lo : 0u;
}

int mds_ch_get(rtk_store_t* st, const uint8_t* key, size_t klen, uint32_t* out_node_idx, int* out_found)
{
    if (!st || (!key && klen > 0u) || !out_node_idx || !out_found)
        return RTK_ERR_INVALID;
    *out_found = 0;
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    if (sm->point_count == 0u)
        return RTK_OK;
    mds_ch_rt_t rt;
    int rc = mds_ch_rt_get_const(st, &rt);
    if (rc != RTK_OK)
        return rc;
    uint64_t h = mds_xxh64(key, klen, sm->seed);
    uint32_t pos = mds_ch_bsearch_ring(rt.ring_hashes, rt.hdr->point_count, h);
    uint32_t nidx = rt.ring_nidxs[pos];
    if (__builtin_expect(nidx >= sm->node_count, 0))
        return RTK_ERR_CORRUPT;
    *out_node_idx = nidx;
    *out_found = 1;
    return RTK_OK;
}

int mds_ch_get_n(rtk_store_t* st, const uint8_t* key, size_t klen, uint32_t n, uint32_t* out_idxs, uint32_t* out_cnt)
{
    if (!st || (!key && klen > 0u) || (n > 0u && !out_idxs) || !out_cnt)
        return RTK_ERR_INVALID;
    *out_cnt = 0u;
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    if (sm->point_count == 0u || n == 0u)
        return RTK_OK;
    mds_ch_rt_t rt;
    int rc = mds_ch_rt_get_const(st, &rt);
    if (rc != RTK_OK)
        return rc;

    uint32_t ncnt = sm->node_count;
    uint32_t want = n < ncnt ? n : ncnt;
    uint32_t npts = rt.hdr->point_count;
    uint64_t h = mds_xxh64(key, klen, sm->seed);
    uint32_t pos = mds_ch_bsearch_ring(rt.ring_hashes, npts, h);
    const uint32_t* rn = rt.ring_nidxs;

    // Zero-alloc stack bitset for <= 1024 nodes!
    uint64_t seen_stk[16];
    uint64_t* seen = seen_stk;
    size_t words = ((size_t)ncnt + 63u) >> 6;
    if (words <= 16u) {
        memset(seen_stk, 0, words * sizeof(uint64_t));
    } else {
        seen = (uint64_t*)calloc(words, sizeof(uint64_t));
        if (!seen)
            return RTK_ERR_OOM;
    }

    uint32_t found = 0u;
    uint32_t cur = pos;
    for (uint32_t step = 0u; step < npts && found < want; step++) {
        uint32_t nidx = rn[cur];
        if (nidx < ncnt) {
            uint64_t bit = 1ull << (nidx & 63u);
            if ((seen[nidx >> 6] & bit) == 0u) {
                seen[nidx >> 6] |= bit;
                out_idxs[found++] = nidx;
            }
        }
        cur++;
        if (cur == npts)
            cur = 0u;
    }
    if (seen != seen_stk)
        free(seen);
    *out_cnt = found;
    return RTK_OK;
}

int mds_ch_get_many(rtk_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    size_t n, uint32_t* out_idxs)
{
    if (!st || (n > 0u && (!offs || !lens || !out_idxs)))
        return RTK_ERR_INVALID;
    const mds_ch_smeta_t* sm = mds_ch_sm_const(st);
    if (sm->point_count == 0u) {
        for (size_t i = 0u; i < n; i++)
            out_idxs[i] = RTK_INVALID_ID;
        return RTK_OK;
    }
    mds_ch_rt_t rt;
    int rc = mds_ch_rt_get_const(st, &rt);
    if (rc != RTK_OK)
        return rc;
    uint32_t npts = rt.hdr->point_count;
    uint32_t ncnt = sm->node_count;
    uint64_t seed = sm->seed;
    const uint64_t* rh = rt.ring_hashes;
    const uint32_t* rn = rt.ring_nidxs;
    for (size_t i = 0u; i < n; i++) {
        uint64_t h = mds_xxh64(data ? (data + offs[i]) : NULL, lens[i], seed);
        uint32_t pos = mds_ch_bsearch_ring(rh, npts, h);
        uint32_t nidx = rn[pos];
        if (__builtin_expect(nidx >= ncnt, 0))
            return RTK_ERR_CORRUPT;
        out_idxs[i] = nidx;
    }
    return RTK_OK;
}

int mds_ch_node_info(rtk_store_t* st, uint32_t idx, rtk_dval_t* out_name, uint32_t* out_weight)
{
    mds_ch_node_t nd;
    int rc = mds_ch_read_node(st, idx, &nd);
    if (rc != RTK_OK)
        return rc;
    if (out_name)
        *out_name = nd.name;
    if (out_weight)
        *out_weight = nd.weight;
    return RTK_OK;
}

// Pin-safe clear: releases external node name blobs, frees ONLY own node partitions
int mds_ch_clear(rtk_store_t* st)
{
    if (!st)
        return RTK_ERR_INVALID;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;

    mds_ch_smeta_t saved = *mds_ch_sm(st);
    mds_ch_rt_t rt;
    uint32_t* npids = NULL;
    uint32_t np = 0u;
    if (mds_ch_rt_get_const(st, &rt) == RTK_OK) {
        np = rt.hdr->node_parts;
        if (np > 0u) {
            npids = (uint32_t*)malloc((size_t)np * sizeof(uint32_t));
            if (!npids)
                return RTK_ERR_OOM;
            memcpy(npids, rt.node_pids, (size_t)np * sizeof(uint32_t));
        }
        if (saved.node_count > 0u && saved.node_epp > 0u) {
            rtk_dval_t batch[256];
            size_t nb = 0u;
            for (uint32_t i = 0u; i < saved.node_count; i++) {
                mds_ch_node_t nd;
                if (mds_ch_read_node(st, i, &nd) == RTK_OK && rtk_dval_is_ref(nd.name)) {
                    batch[nb++] = nd.name;
                    if (nb == 256u) {
                        for (size_t r = 0u; r < nb; r++)
                            mds_ch_release_val(st, batch[r]);
                        nb = 0u;
                    }
                }
            }
            for (size_t r = 0u; r < nb; r++)
                mds_ch_release_val(st, batch[r]);
        }
    }
    for (uint32_t i = 0u; i < np; i++)
        (void)rtk_part_free(st, npids[i]);
    free(npids);
    rtk_store_val_sweep(st, 0);

    size_t rb = 0u;
    void* rbase = rtk_store_routing_ptr(st, &rb);
    if (rbase && rb >= sizeof(mds_ch_rt_hdr_t)) {
        memset(rbase, 0, sizeof(mds_ch_rt_hdr_t));
        rtk_store_mark_routing_dirty(st, 0u, sizeof(mds_ch_rt_hdr_t));
    }
    memset(mds_ch_sm(st), 0, sizeof(mds_ch_smeta_t));
    return mds_ch_init(st, saved.replicas, saved.seed);
}

// Compact live node partitions, defrag external node name blobs, shrink idx.mds to exact fit
int mds_ch_compact(rtk_store_t* st)
{
    if (!st)
        return RTK_ERR_INVALID;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;

    mds_ch_smeta_t* sm = mds_ch_sm(st);
    uint32_t ncnt = sm->node_count;
    uint32_t nepp = sm->node_epp;
    if (nepp == 0u)
        return RTK_ERR_CORRUPT;
    mds_ch_rt_t rt;
    int rc = mds_ch_rt_get_const(st, &rt);
    if (rc != RTK_OK)
        return rc;

    uint32_t old_np = rt.hdr->node_parts;
    uint32_t pcnt = rt.hdr->point_count;
    uint32_t* old_npids = old_np ? (uint32_t*)malloc((size_t)old_np * sizeof(uint32_t)) : NULL;
    uint64_t* saved_h = pcnt ? (uint64_t*)malloc((size_t)pcnt * sizeof(uint64_t)) : NULL;
    uint32_t* saved_n = pcnt ? (uint32_t*)malloc((size_t)pcnt * sizeof(uint32_t)) : NULL;
    mds_ch_node_t* nodes = ncnt ? (mds_ch_node_t*)malloc((size_t)ncnt * sizeof(mds_ch_node_t)) : NULL;
    mds_ch_node_t* fresh = ncnt ? (mds_ch_node_t*)malloc((size_t)ncnt * sizeof(mds_ch_node_t)) : NULL;
    if ((old_np && !old_npids) || (pcnt && (!saved_h || !saved_n)) || (ncnt && (!nodes || !fresh))) {
        free(old_npids);
        free(saved_h);
        free(saved_n);
        free(nodes);
        free(fresh);
        return RTK_ERR_OOM;
    }
    if (old_np > 0u)
        memcpy(old_npids, rt.node_pids, (size_t)old_np * sizeof(uint32_t));
    if (pcnt > 0u) {
        memcpy(saved_h, rt.ring_hashes, (size_t)pcnt * sizeof(uint64_t));
        memcpy(saved_n, rt.ring_nidxs, (size_t)pcnt * sizeof(uint32_t));
    }

    for (uint32_t i = 0u; i < ncnt; i++) {
        rc = mds_ch_read_node(st, i, &nodes[i]);
        if (rc != RTK_OK)
            break;
    }

    uint32_t new_blob_part = RTK_INVALID_ID;
    uint32_t cloned = 0u;
    if (rc == RTK_OK) {
        for (uint32_t i = 0u; i < ncnt; i++) {
            fresh[i] = nodes[i];
            if (rtk_dval_is_ref(nodes[i].name)) {
                rc = rtk_dval_clone(st, &new_blob_part, nodes[i].name, &fresh[i].name);
                if (rc != RTK_OK)
                    break;
            }
            cloned++;
        }
    }

    uint32_t new_np = ncnt ? ((ncnt + nepp - 1u) / nepp) : 0u;
    uint32_t* new_npids = (rc == RTK_OK && new_np) ? (uint32_t*)malloc((size_t)new_np * sizeof(uint32_t)) : NULL;
    if (rc == RTK_OK && new_np && !new_npids)
        rc = RTK_ERR_OOM;
    uint32_t alloc_np = 0u;
    if (rc == RTK_OK) {
        for (uint32_t pi = 0u; pi < new_np; pi++) {
            uint32_t pid = RTK_INVALID_ID;
            rc = rtk_part_alloc(st, RTK_PART_ACTIVE, &pid);
            if (rc != RTK_OK)
                break;
            new_npids[alloc_np++] = pid;
            void* pbase = NULL;
            rc = rtk_part_acquire_rw(st, pid, &pbase);
            if (rc != RTK_OK)
                break;
            uint32_t base_id = pi * nepp;
            uint32_t take = ncnt - base_id;
            if (take > nepp)
                take = nepp;
            mds_ch_init_dpart_hdr(st, pid, pbase, MDS_CH_HDR_OFF + take * (uint32_t)sizeof(mds_ch_node_t));
            memcpy(mds_ch_nodes_ptr(pbase), fresh + base_id, (size_t)take * sizeof(mds_ch_node_t));
            rtk_part_release_rw(st, pid, 1);
        }
    }

    uint32_t np_cap = new_np < 4u ? 4u : new_np;
    uint32_t pt_cap = pcnt < 256u ? 256u : pcnt;
    mds_ch_rt_t nlay;
    uint8_t* rtmp = NULL;
    if (rc == RTK_OK)
        rc = mds_ch_rt_layout(np_cap, pt_cap, &nlay);
    if (rc == RTK_OK) {
        rtmp = (uint8_t*)calloc(1u, nlay.total_bytes);
        if (!rtmp)
            rc = RTK_ERR_OOM;
    }
    if (rc == RTK_OK) {
        mds_ch_rt_hdr_t* nh = (mds_ch_rt_hdr_t*)(void*)rtmp;
        nh->magic = MDS_CH_RT_MAGIC;
        nh->node_parts = new_np;
        nh->node_part_cap = np_cap;
        nh->point_count = pcnt;
        nh->point_cap = pt_cap;
        if (new_np > 0u)
            memcpy(rtmp + nlay.off_npids, new_npids, (size_t)new_np * sizeof(uint32_t));
        if (pcnt > 0u) {
            memcpy(rtmp + nlay.off_hashes, saved_h, (size_t)pcnt * sizeof(uint64_t));
            memcpy(rtmp + nlay.off_nidxs, saved_n, (size_t)pcnt * sizeof(uint32_t));
        }
        rc = rtk_store_routing_resize(st, nlay.total_bytes);
        if (rc == RTK_OK) {
            memcpy(rtk_store_routing_ptr(st, NULL), rtmp, nlay.total_bytes);
            rtk_store_mark_routing_dirty(st, 0u, nlay.total_bytes);
        }
    }
    free(rtmp);

    if (rc != RTK_OK) {
        for (uint32_t i = 0u; i < cloned; i++) {
            if (rtk_dval_is_ref(nodes[i].name) && rtk_dval_is_ref(fresh[i].name))
                rtk_dval_release(st, fresh[i].name);
        }
        for (uint32_t i = 0u; i < alloc_np; i++)
            (void)rtk_part_free(st, new_npids[i]);
        rtk_store_val_sweep(st, 0);
        free(new_npids);
        free(old_npids);
        free(saved_h);
        free(saved_n);
        free(nodes);
        free(fresh);
        return rc;
    }

    for (uint32_t i = 0u; i < ncnt; i++)
        mds_ch_release_val(st, nodes[i].name);
    sm = mds_ch_sm(st);
    sm->node_parts = new_np;
    sm->ring_parts = 0u;
    if (new_blob_part != RTK_INVALID_ID) {
        sm->active_blob_part = new_blob_part;
    } else if (sm->active_blob_part != RTK_INVALID_ID) {
        const rtk_part_entry_t* bpe = rtk_store_part_entry_const(st, sm->active_blob_part);
        if (!bpe || (bpe->flags & RTK_PART_FREE) != 0u)
            sm->active_blob_part = RTK_INVALID_ID;
    }
    rtk_store_mark_meta_dirty(st);
    for (uint32_t i = 0u; i < old_np; i++)
        (void)rtk_part_free(st, old_npids[i]);
    rtk_store_val_sweep(st, 0);

    free(new_npids);
    free(old_npids);
    free(saved_h);
    free(saved_n);
    free(nodes);
    free(fresh);
    return RTK_OK;
}

// =========================================================================
// TopK Space-Saving Heavy Hitters
// =========================================================================

#define MDS_TK_DPART_HDR_OFF 64u
#define MDS_TK_INIT_HCAP 256u

typedef struct {
    uint32_t magic;
    uint32_t slot_parts;
    uint32_t hash_parts;
    uint32_t heap_cap;
} mds_tk_rt_hdr_t;

_Static_assert(sizeof(mds_tk_rt_hdr_t) == 16u, "mds_tk_rt_hdr_t must be 16 bytes");

static inline uint64_t mds_tk_fastdiv_inv(uint32_t d)
{
    return (UINT64_MAX / (uint64_t)d) + 1ull;
}

static inline uint32_t mds_tk_fastdiv(uint32_t x, uint64_t inv)
{
    return (uint32_t)(((__uint128_t)x * inv) >> 64);
}

static mds_topk_smeta_t* mds_tk_sm(rtk_store_t* st)
{
    return (mds_topk_smeta_t*)rtk_store_smeta(st);
}

static const mds_topk_smeta_t* mds_tk_sm_const(const rtk_store_t* st)
{
    return (const mds_topk_smeta_t*)rtk_store_smeta_const(st);
}

static inline size_t mds_tk_hcnt_off(uint32_t sparts, uint32_t hparts)
{
    size_t raw = sizeof(mds_tk_rt_hdr_t) + ((size_t)sparts + (size_t)hparts) * sizeof(uint32_t);
    return (raw + 7u) & ~(size_t)7u;
}

static inline size_t mds_tk_rt_size(uint32_t sparts, uint32_t hparts, uint32_t hcap)
{
    return mds_tk_hcnt_off(sparts, hparts) + (size_t)hcap * 16u;
}

static inline const mds_tk_rt_hdr_t* mds_tk_rt_hdr_const(const rtk_store_t* st)
{
    return (const mds_tk_rt_hdr_t*)rtk_store_routing_ptr_const(st, NULL);
}

static inline const uint32_t* mds_tk_slot_pids(const rtk_store_t* st)
{
    return (const uint32_t*)((const uint8_t*)rtk_store_routing_ptr_const(st, NULL) + sizeof(mds_tk_rt_hdr_t));
}

static inline const uint32_t* mds_tk_hash_pids(const rtk_store_t* st, const mds_topk_smeta_t* sm)
{
    return mds_tk_slot_pids(st) + sm->slot_parts;
}

static inline void mds_tk_heap_ptrs(rtk_store_t* st, uint64_t** out_cnt, uint32_t** out_slot, uint32_t** out_hpos)
{
    uint8_t* base = (uint8_t*)rtk_store_routing_ptr(st, NULL);
    const mds_tk_rt_hdr_t* hdr = (const mds_tk_rt_hdr_t*)base;
    size_t off = mds_tk_hcnt_off(hdr->slot_parts, hdr->hash_parts);
    *out_cnt = (uint64_t*)(base + off);
    *out_slot = (uint32_t*)(base + off + (size_t)hdr->heap_cap * sizeof(uint64_t));
    *out_hpos = *out_slot + hdr->heap_cap;
}

static inline void mds_tk_heap_ptrs_const(const rtk_store_t* st, const uint64_t** out_cnt,
    const uint32_t** out_slot, const uint32_t** out_hpos)
{
    const uint8_t* base = (const uint8_t*)rtk_store_routing_ptr_const(st, NULL);
    const mds_tk_rt_hdr_t* hdr = (const mds_tk_rt_hdr_t*)base;
    size_t off = mds_tk_hcnt_off(hdr->slot_parts, hdr->hash_parts);
    *out_cnt = (const uint64_t*)(base + off);
    *out_slot = (const uint32_t*)(base + off + (size_t)hdr->heap_cap * sizeof(uint64_t));
    *out_hpos = *out_slot + hdr->heap_cap;
}

static inline mds_topk_slot_t* mds_tk_slot_arr_rw(void* pbase)
{
    return (mds_topk_slot_t*)((uint8_t*)pbase + MDS_TK_DPART_HDR_OFF);
}

static inline const mds_topk_slot_t* mds_tk_slot_arr_ro(const void* pbase)
{
    return (const mds_topk_slot_t*)((const uint8_t*)pbase + MDS_TK_DPART_HDR_OFF);
}

static inline mds_topk_hslot_t* mds_tk_hslot_arr_rw(void* pbase)
{
    return (mds_topk_hslot_t*)((uint8_t*)pbase + MDS_TK_DPART_HDR_OFF);
}

static inline const mds_topk_hslot_t* mds_tk_hslot_arr_ro(const void* pbase)
{
    return (const mds_topk_hslot_t*)((const uint8_t*)pbase + MDS_TK_DPART_HDR_OFF);
}

static inline void mds_tk_bump_used(rtk_store_t* st, uint32_t pid, void* pbase, uint32_t end_off)
{
    rtk_dpart_hdr_t* dh = (rtk_dpart_hdr_t*)pbase;
    if (end_off > dh->used_bytes) {
        dh->used_bytes = end_off;
        rtk_part_set_used(st, pid, end_off);
    }
}

static int mds_tk_ensure_heap_cap(rtk_store_t* st, uint32_t need)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    const mds_tk_rt_hdr_t* hdr = mds_tk_rt_hdr_const(st);
    if (need <= hdr->heap_cap)
        return RTK_OK;
    uint32_t old_cap = hdr->heap_cap;
    uint32_t new_cap = old_cap ? old_cap : MDS_TK_INIT_HCAP;
    while (new_cap < need && new_cap < sm->k) {
        if (new_cap > sm->k / 2u)
            new_cap = sm->k;
        else
            new_cap <<= 1;
    }
    if (new_cap > sm->k)
        new_cap = sm->k;
    uint32_t sparts = hdr->slot_parts;
    uint32_t hparts = hdr->hash_parts;
    size_t off_cnt = mds_tk_hcnt_off(sparts, hparts);
    size_t old_off_slot = off_cnt + (size_t)old_cap * sizeof(uint64_t);
    size_t old_off_hpos = old_off_slot + (size_t)old_cap * sizeof(uint32_t);
    size_t new_off_slot = off_cnt + (size_t)new_cap * sizeof(uint64_t);
    size_t new_off_hpos = new_off_slot + (size_t)new_cap * sizeof(uint32_t);
    size_t new_bytes = mds_tk_rt_size(sparts, hparts, new_cap);

    int rc = rtk_store_routing_resize(st, new_bytes);
    if (rc != RTK_OK)
        return rc;
    uint8_t* base = (uint8_t*)rtk_store_routing_ptr(st, NULL);
    if (old_cap > 0u) {
        memmove(base + new_off_hpos, base + old_off_hpos, (size_t)old_cap * sizeof(uint32_t));
        memmove(base + new_off_slot, base + old_off_slot, (size_t)old_cap * sizeof(uint32_t));
    }
    if (new_cap > old_cap) {
        size_t diff = (size_t)(new_cap - old_cap);
        memset(base + off_cnt + (size_t)old_cap * sizeof(uint64_t), 0, diff * sizeof(uint64_t));
        memset(base + new_off_slot + (size_t)old_cap * sizeof(uint32_t), 0, diff * sizeof(uint32_t));
        memset(base + new_off_hpos + (size_t)old_cap * sizeof(uint32_t), 0, diff * sizeof(uint32_t));
    }
    ((mds_tk_rt_hdr_t*)base)->heap_cap = new_cap;
    rtk_store_mark_meta_dirty(st);
    return RTK_OK;
}

static int mds_tk_read_slot(rtk_store_t* st, uint32_t idx, mds_topk_slot_t* out)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    uint32_t pi = mds_tk_fastdiv(idx, sm->slot_inv);
    if (__builtin_expect(pi >= sm->slot_parts, 0))
        return RTK_ERR_CORRUPT;
    uint32_t lo = idx - pi * sm->slot_epp;
    uint32_t pid = mds_tk_slot_pids(st)[pi];
    const void* pbase = NULL;
    int rc = rtk_part_acquire_ro(st, pid, &pbase);
    if (rc != RTK_OK)
        return rc;
    *out = mds_tk_slot_arr_ro(pbase)[lo];
    rtk_part_release_ro(st, pid);
    return RTK_OK;
}

static int mds_tk_write_slot(rtk_store_t* st, uint32_t idx, const mds_topk_slot_t* in)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    uint32_t pi = mds_tk_fastdiv(idx, sm->slot_inv);
    if (__builtin_expect(pi >= sm->slot_parts, 0))
        return RTK_ERR_CORRUPT;
    uint32_t lo = idx - pi * sm->slot_epp;
    uint32_t pid = mds_tk_slot_pids(st)[pi];
    void* pbase = NULL;
    int rc = rtk_part_acquire_rw(st, pid, &pbase);
    if (rc != RTK_OK)
        return rc;
    mds_tk_slot_arr_rw(pbase)[lo] = *in;
    mds_tk_bump_used(st, pid, pbase, MDS_TK_DPART_HDR_OFF + (lo + 1u) * (uint32_t)sizeof(mds_topk_slot_t));
    rtk_part_release_rw(st, pid, 1);
    return RTK_OK;
}

static inline int mds_tk_inline_cmp(rtk_store_t* st, rtk_dval_t a, rtk_dval_t b)
{
    if (__builtin_expect(rtk_dval_tag(a) == (uint8_t)RTK_VAL_STR_INLINE
            && rtk_dval_tag(b) == (uint8_t)RTK_VAL_STR_INLINE, 1)) {
        char sa[15], sb[15];
        size_t la = rtk_dval_inline_str_bytes(a, sa);
        size_t lb = rtk_dval_inline_str_bytes(b, sb);
        size_t mn = la < lb ? la : lb;
        int c = mn ? memcmp(sa, sb, mn) : 0;
        if (c != 0)
            return c;
        return (la > lb) - (la < lb);
    }
    return rtk_dval_cmp(st, a, b);
}

static int mds_tk_slot_key_lt(rtk_store_t* st, const mds_topk_slot_t* slots_fast, uint32_t sa, uint32_t sb,
    int* out_lt)
{
    if (slots_fast) {
        *out_lt = mds_tk_inline_cmp(st, slots_fast[sa].key, slots_fast[sb].key) < 0;
        return RTK_OK;
    }
    mds_topk_slot_t a, b;
    int rc = mds_tk_read_slot(st, sa, &a);
    if (rc != RTK_OK)
        return rc;
    rc = mds_tk_read_slot(st, sb, &b);
    if (rc != RTK_OK)
        return rc;
    *out_lt = mds_tk_inline_cmp(st, a.key, b.key) < 0;
    return RTK_OK;
}

static int mds_tk_heap_sift_up(rtk_store_t* st, const mds_topk_slot_t* slots_fast, uint32_t idx)
{
    uint64_t* hcnt = NULL;
    uint32_t* hslot = NULL;
    uint32_t* shpos = NULL;
    mds_tk_heap_ptrs(st, &hcnt, &hslot, &shpos);
    uint64_t vc = hcnt[idx];
    uint32_t vs = hslot[idx];
    while (idx > 0u) {
        uint32_t p = (idx - 1u) >> 1;
        int v_less = 0;
        if (vc != hcnt[p]) {
            v_less = (vc < hcnt[p]);
        } else {
            int rc = mds_tk_slot_key_lt(st, slots_fast, vs, hslot[p], &v_less);
            if (rc != RTK_OK) {
                hcnt[idx] = vc;
                hslot[idx] = vs;
                shpos[vs] = idx;
                return rc;
            }
        }
        if (!v_less)
            break;
        hcnt[idx] = hcnt[p];
        hslot[idx] = hslot[p];
        shpos[hslot[idx]] = idx;
        idx = p;
    }
    hcnt[idx] = vc;
    hslot[idx] = vs;
    shpos[vs] = idx;
    return RTK_OK;
}

static int mds_tk_heap_sift_down(rtk_store_t* st, const mds_topk_slot_t* slots_fast, uint32_t n, uint32_t idx)
{
    uint64_t* hcnt = NULL;
    uint32_t* hslot = NULL;
    uint32_t* shpos = NULL;
    mds_tk_heap_ptrs(st, &hcnt, &hslot, &shpos);
    uint64_t vc = hcnt[idx];
    uint32_t vs = hslot[idx];
    for (;;) {
        uint32_t c = (idx << 1) + 1u;
        if (c >= n)
            break;
        uint32_t r = c + 1u;
        if (r < n) {
            int r_less = 0;
            if (hcnt[r] != hcnt[c]) {
                r_less = (hcnt[r] < hcnt[c]);
            } else {
                int rc = mds_tk_slot_key_lt(st, slots_fast, hslot[r], hslot[c], &r_less);
                if (rc != RTK_OK) {
                    hcnt[idx] = vc;
                    hslot[idx] = vs;
                    shpos[vs] = idx;
                    return rc;
                }
            }
            if (r_less)
                c = r;
        }
        int c_less = 0;
        if (hcnt[c] != vc) {
            c_less = (hcnt[c] < vc);
        } else {
            int rc = mds_tk_slot_key_lt(st, slots_fast, hslot[c], vs, &c_less);
            if (rc != RTK_OK) {
                hcnt[idx] = vc;
                hslot[idx] = vs;
                shpos[vs] = idx;
                return rc;
            }
        }
        if (!c_less)
            break;
        hcnt[idx] = hcnt[c];
        hslot[idx] = hslot[c];
        shpos[hslot[idx]] = idx;
        idx = c;
    }
    hcnt[idx] = vc;
    hslot[idx] = vs;
    shpos[vs] = idx;
    return RTK_OK;
}

static int mds_tk_hash_dval(rtk_store_t* st, rtk_dval_t dv, uint64_t* out_h)
{
    if (rtk_dval_tag(dv) == (uint8_t)RTK_VAL_STR_INLINE) {
        char tmp[16];
        size_t len = rtk_dval_inline_str_bytes(dv, tmp);
        *out_h = mds_xxh64(tmp, len, 0u);
        return RTK_OK;
    }
    char* s = NULL;
    size_t slen = 0u;
    int rc = mds_ch_read_str(st, dv, &s, &slen);
    if (rc != RTK_OK)
        return rc;
    *out_h = mds_xxh64(s, slen, 0u);
    free(s);
    return RTK_OK;
}

static int mds_tk_key_eq_raw(rtk_store_t* st, rtk_dval_t dv, const char* key, size_t klen)
{
    if (rtk_dval_tag(dv) == (uint8_t)RTK_VAL_STR_INLINE) {
        char tmp[16];
        size_t ilen = rtk_dval_inline_str_bytes(dv, tmp);
        return ilen == klen && (klen == 0u || memcmp(tmp, key, klen) == 0);
    }
    if (rtk_dval_ref_len(dv) != klen)
        return 0;
    uint8_t* buf = NULL;
    size_t blen = 0u;
    if (rtk_dval_read_payload(st, dv, &buf, &blen) != RTK_OK)
        return 0;
    int eq = (blen == klen && (klen == 0u || memcmp(buf, key, klen) == 0));
    free(buf);
    return eq;
}

static int mds_tk_hash_find(rtk_store_t* st, uint64_t h, const char* key, size_t klen,
    uint32_t* out_hslot, uint32_t* out_sidx, int* out_found)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    *out_found = 0;
    if (sm->hash_cap == 0u || sm->hash_parts == 0u)
        return RTK_OK;
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hepp = sm->hash_epp;
    uint64_t hinv = sm->hash_inv;
    uint32_t idx = (uint32_t)h & mask;
    uint32_t first_tomb = RTK_INVALID_ID;
    int is_inline_key = (klen <= RTK_VAL_INLINE_MAX);
    rtk_dval_t inline_target = is_inline_key ? rtk_dval_make_inline_str(key, klen) : rtk_dval_undef();
    rtk_part_rc_t hrc;
    rtk_part_rc_init(&hrc, st);
    for (uint32_t step = 0u; step < sm->hash_cap; step++) {
        uint32_t pi = mds_tk_fastdiv(idx, hinv);
        if (__builtin_expect(pi >= sm->hash_parts, 0)) {
            rtk_part_rc_done(&hrc);
            return RTK_ERR_CORRUPT;
        }
        int rc = rtk_part_rc_pin(&hrc, hpids[pi]);
        if (rc != RTK_OK) {
            rtk_part_rc_done(&hrc);
            return rc;
        }
        uint32_t lo = idx - pi * hepp;
        const rtk_dpart_hdr_t* dh = (const rtk_dpart_hdr_t*)hrc.base;
        uint32_t end_off = MDS_TK_DPART_HDR_OFF + (lo + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
        if (end_off > dh->used_bytes) {
            rtk_part_rc_done(&hrc);
            if (out_hslot)
                *out_hslot = (first_tomb != RTK_INVALID_ID) ? first_tomb : idx;
            return RTK_OK;
        }
        mds_topk_hslot_t hs = mds_tk_hslot_arr_ro(hrc.base)[lo];
        if (hs.state == 0u) {
            rtk_part_rc_done(&hrc);
            if (out_hslot)
                *out_hslot = (first_tomb != RTK_INVALID_ID) ? first_tomb : idx;
            return RTK_OK;
        }
        if (hs.state == 2u) {
            if (first_tomb == RTK_INVALID_ID)
                first_tomb = idx;
        } else if (hs.state == 1u) {
            if (__builtin_expect(hs.slot_idx >= sm->size, 0)) {
                rtk_part_rc_done(&hrc);
                return RTK_ERR_CORRUPT;
            }
            if (hs.hash == h) {
                mds_topk_slot_t sl;
                rc = mds_tk_read_slot(st, hs.slot_idx, &sl);
                if (rc != RTK_OK) {
                    rtk_part_rc_done(&hrc);
                    return rc;
                }
                int eq = is_inline_key
                    ? (sl.key.lo == inline_target.lo && sl.key.hi == inline_target.hi)
                    : mds_tk_key_eq_raw(st, sl.key, key, klen);
                if (eq) {
                    rtk_part_rc_done(&hrc);
                    if (out_hslot)
                        *out_hslot = idx;
                    if (out_sidx)
                        *out_sidx = hs.slot_idx;
                    *out_found = 1;
                    return RTK_OK;
                }
            }
        } else {
            rtk_part_rc_done(&hrc);
            return RTK_ERR_CORRUPT;
        }
        idx = (idx + 1u) & mask;
    }
    rtk_part_rc_done(&hrc);
    if (out_hslot)
        *out_hslot = first_tomb;
    return RTK_OK;
}

static int mds_tk_hash_put(rtk_store_t* st, uint32_t hslot, uint64_t h, uint32_t sidx)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    uint32_t pi = mds_tk_fastdiv(hslot, sm->hash_inv);
    if (__builtin_expect(pi >= sm->hash_parts, 0))
        return RTK_ERR_CORRUPT;
    uint32_t lo = hslot - pi * sm->hash_epp;
    uint32_t pid = hpids[pi];
    void* pbase = NULL;
    int rc = rtk_part_acquire_rw(st, pid, &pbase);
    if (rc != RTK_OK)
        return rc;
    mds_topk_hslot_t* hs = &mds_tk_hslot_arr_rw(pbase)[lo];
    uint32_t end_off = MDS_TK_DPART_HDR_OFF + (lo + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
    const rtk_dpart_hdr_t* dh = (const rtk_dpart_hdr_t*)pbase;
    if (end_off <= dh->used_bytes && hs->state == 2u && mds_tk_sm(st)->hash_tombs > 0u)
        mds_tk_sm(st)->hash_tombs--;
    hs->hash = h;
    hs->slot_idx = sidx;
    hs->state = 1u;
    mds_tk_bump_used(st, pid, pbase, end_off);
    rtk_part_release_rw(st, pid, 1);
    return RTK_OK;
}

static int mds_tk_hash_del_sidx(rtk_store_t* st, uint64_t h, uint32_t sidx)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hepp = sm->hash_epp;
    uint64_t hinv = sm->hash_inv;
    uint32_t idx = (uint32_t)h & mask;
    for (uint32_t step = 0u; step < sm->hash_cap; step++) {
        uint32_t pi = mds_tk_fastdiv(idx, hinv);
        if (__builtin_expect(pi >= sm->hash_parts, 0))
            return RTK_ERR_CORRUPT;
        uint32_t lo = idx - pi * hepp;
        uint32_t pid = hpids[pi];
        void* pbase = NULL;
        int rc = rtk_part_acquire_rw(st, pid, &pbase);
        if (rc != RTK_OK)
            return rc;
        const rtk_dpart_hdr_t* dh = (const rtk_dpart_hdr_t*)pbase;
        uint32_t end_off = MDS_TK_DPART_HDR_OFF + (lo + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
        if (end_off > dh->used_bytes) {
            rtk_part_release_rw(st, pid, 0);
            return RTK_OK;
        }
        mds_topk_hslot_t* hs = &mds_tk_hslot_arr_rw(pbase)[lo];
        if (hs->state == 0u) {
            rtk_part_release_rw(st, pid, 0);
            return RTK_OK;
        }
        if (hs->state == 1u && hs->slot_idx == sidx) {
            hs->state = 2u;
            hs->slot_idx = RTK_INVALID_ID;
            rtk_part_release_rw(st, pid, 1);
            mds_tk_sm(st)->hash_tombs++;
            return RTK_OK;
        }
        rtk_part_release_rw(st, pid, 0);
        idx = (idx + 1u) & mask;
    }
    return RTK_OK;
}

static int mds_tk_hash_rebuild(rtk_store_t* st)
{
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    for (uint32_t p = 0u; p < sm->hash_parts; p++) {
        void* pbase = NULL;
        int rc = rtk_part_acquire_rw(st, hpids[p], &pbase);
        if (rc != RTK_OK)
            return rc;
        rtk_dpart_hdr_t* dh = (rtk_dpart_hdr_t*)pbase;
        if (dh->used_bytes > MDS_TK_DPART_HDR_OFF) {
            memset((uint8_t*)pbase + MDS_TK_DPART_HDR_OFF, 0, (size_t)(dh->used_bytes - MDS_TK_DPART_HDR_OFF));
            dh->used_bytes = MDS_TK_DPART_HDR_OFF;
        }
        rtk_part_release_rw(st, hpids[p], 1);
    }
    uint32_t mask = sm->hash_cap - 1u;
    uint32_t hepp = sm->hash_epp;
    uint64_t hinv = sm->hash_inv;
    for (uint32_t i = 0u; i < sm->size; i++) {
        mds_topk_slot_t sl;
        memset(&sl, 0, sizeof(sl));
        int rc = mds_tk_read_slot(st, i, &sl);
        if (rc != RTK_OK)
            return rc;
        uint64_t h = 0u;
        rc = mds_tk_hash_dval(st, sl.key, &h);
        if (rc != RTK_OK)
            return rc;
        uint32_t idx = (uint32_t)h & mask;
        for (uint32_t step = 0u; step < sm->hash_cap; step++) {
            uint32_t pi = mds_tk_fastdiv(idx, hinv);
            uint32_t lo = idx - pi * hepp;
            uint32_t pid = hpids[pi];
            void* pbase = NULL;
            rc = rtk_part_acquire_rw(st, pid, &pbase);
            if (rc != RTK_OK)
                return rc;
            rtk_dpart_hdr_t* dh = (rtk_dpart_hdr_t*)pbase;
            uint32_t end_off = MDS_TK_DPART_HDR_OFF + (lo + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
            mds_topk_hslot_t* hs = &mds_tk_hslot_arr_rw(pbase)[lo];
            if (end_off > dh->used_bytes || hs->state == 0u) {
                hs->hash = h;
                hs->slot_idx = i;
                hs->state = 1u;
                mds_tk_bump_used(st, pid, pbase, end_off);
                rtk_part_release_rw(st, pid, 1);
                break;
            }
            rtk_part_release_rw(st, pid, 0);
            idx = (idx + 1u) & mask;
        }
    }
    sm->hash_tombs = 0u;
    return RTK_OK;
}

static int mds_tk_rebuild_heap(rtk_store_t* st)
{
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    uint32_t n = sm->size;
    if (n == 0u)
        return RTK_OK;
    int rc = mds_tk_ensure_heap_cap(st, n);
    if (rc != RTK_OK)
        return rc;
    uint64_t* hcnt = NULL;
    uint32_t* hslot = NULL;
    uint32_t* shpos = NULL;
    mds_tk_heap_ptrs(st, &hcnt, &hslot, &shpos);
    const uint32_t* spids = mds_tk_slot_pids(st);
    uint32_t sepp = sm->slot_epp;
    uint32_t idx = 0u;
    for (uint32_t p = 0u; p < sm->slot_parts && idx < n; p++) {
        const void* pbase = NULL;
        rc = rtk_part_acquire_ro(st, spids[p], &pbase);
        if (rc != RTK_OK)
            return rc;
        const mds_topk_slot_t* arr = mds_tk_slot_arr_ro(pbase);
        uint32_t rem = n - idx;
        uint32_t take = rem > sepp ? sepp : rem;
        for (uint32_t j = 0u; j < take; j++) {
            uint32_t s = idx + j;
            hcnt[s] = arr[j].count;
            hslot[s] = s;
            shpos[s] = s;
        }
        rtk_part_release_ro(st, spids[p]);
        idx += take;
    }
    for (uint32_t i = n >> 1; i-- > 0u;) {
        rc = mds_tk_heap_sift_down(st, NULL, n, i);
        if (rc != RTK_OK)
            return rc;
    }
    return RTK_OK;
}

static inline void mds_tk_release_dval(rtk_store_t* st, rtk_dval_t dv)
{
    if (!rtk_dval_is_ref(dv))
        return;
    rtk_dval_release(st, dv);
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    if (sm->active_blob_part != RTK_INVALID_ID) {
        const rtk_part_entry_t* bpe = rtk_store_part_entry_const(st, sm->active_blob_part);
        if (!bpe || (bpe->flags & RTK_PART_FREE) != 0u) {
            sm->active_blob_part = RTK_INVALID_ID;
            rtk_store_mark_meta_dirty(st);
        }
    }
}

int mds_topk_init(rtk_store_t* st, uint32_t k)
{
    if (!st || k == 0u || k > MDS_TOPK_MAX_K)
        return RTK_ERR_INVALID;
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    if (sm->magic == MDS_TOPK_MAGIC)
        return RTK_OK;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;
    uint32_t psize = rtk_store_part_size(st);
    if (psize <= MDS_TK_DPART_HDR_OFF + (uint32_t)sizeof(mds_topk_slot_t))
        return RTK_ERR_INVALID;
    memset(sm, 0, sizeof(*sm));
    sm->k = k;
    sm->slot_epp = (psize - MDS_TK_DPART_HDR_OFF) >> 5;
    sm->hash_epp = (psize - MDS_TK_DPART_HDR_OFF) >> 4;
    sm->slot_inv = mds_tk_fastdiv_inv(sm->slot_epp);
    sm->hash_inv = mds_tk_fastdiv_inv(sm->hash_epp);
    sm->slot_parts = (k + sm->slot_epp - 1u) / sm->slot_epp;
    uint32_t hcap = 16u;
    while (hcap < k * 2u)
        hcap <<= 1;
    sm->hash_cap = hcap;
    sm->hash_parts = (hcap + sm->hash_epp - 1u) / sm->hash_epp;
    sm->active_blob_part = RTK_INVALID_ID;

    uint32_t init_hcap = k < MDS_TK_INIT_HCAP ? k : MDS_TK_INIT_HCAP;
    uint32_t tot_parts = sm->slot_parts + sm->hash_parts;
    size_t rt_bytes = mds_tk_rt_size(sm->slot_parts, sm->hash_parts, init_hcap);
    int rc = rtk_store_routing_resize(st, rt_bytes);
    if (rc != RTK_OK)
        return rc;
    uint8_t* rbase = (uint8_t*)rtk_store_routing_ptr(st, NULL);
    memset(rbase, 0, rt_bytes);
    mds_tk_rt_hdr_t* hdr = (mds_tk_rt_hdr_t*)rbase;
    hdr->magic = MDS_TK_RT_MAGIC;
    hdr->slot_parts = sm->slot_parts;
    hdr->hash_parts = sm->hash_parts;
    hdr->heap_cap = init_hcap;
    uint32_t* pids = (uint32_t*)(rbase + sizeof(mds_tk_rt_hdr_t));
    for (uint32_t i = 0u; i < tot_parts; i++)
        pids[i] = RTK_INVALID_ID;
    for (uint32_t i = 0u; i < tot_parts; i++) {
        uint32_t pid = RTK_INVALID_ID;
        rc = rtk_part_alloc(st, RTK_PART_ACTIVE, &pid);
        if (rc != RTK_OK)
            return rc;
        void* pbase = NULL;
        rc = rtk_part_acquire_rw(st, pid, &pbase);
        if (rc != RTK_OK) {
            (void)rtk_part_free(st, pid);
            return rc;
        }
        rtk_dpart_hdr_init((rtk_dpart_hdr_t*)pbase, pid, RTK_KIND_TOPK, MDS_TK_DPART_HDR_OFF);
        rtk_part_set_used(st, pid, MDS_TK_DPART_HDR_OFF);
        rtk_part_release_rw(st, pid, 1);
        pids = (uint32_t*)((uint8_t*)rtk_store_routing_ptr(st, NULL) + sizeof(mds_tk_rt_hdr_t));
        pids[i] = pid;
    }
    mds_tk_sm(st)->magic = MDS_TOPK_MAGIC;
    rtk_store_mark_meta_dirty(st);
    return RTK_OK;
}

int mds_topk_validate_open(rtk_store_t* st)
{
    if (!st)
        return RTK_ERR_CORRUPT;
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    if (sm->magic != MDS_TOPK_MAGIC)
        return RTK_ERR_CORRUPT;
    if (sm->k == 0u || sm->k > MDS_TOPK_MAX_K || sm->size > sm->k)
        return RTK_ERR_CORRUPT;
    uint32_t psize = rtk_store_part_size(st);
    if (psize <= MDS_TK_DPART_HDR_OFF + (uint32_t)sizeof(mds_topk_slot_t))
        return RTK_ERR_CORRUPT;
    uint32_t expect_sepp = (psize - MDS_TK_DPART_HDR_OFF) >> 5;
    uint32_t expect_hepp = (psize - MDS_TK_DPART_HDR_OFF) >> 4;
    if (sm->slot_epp != expect_sepp || sm->hash_epp != expect_hepp)
        return RTK_ERR_CORRUPT;
    if (sm->slot_inv != mds_tk_fastdiv_inv(expect_sepp) || sm->hash_inv != mds_tk_fastdiv_inv(expect_hepp))
        return RTK_ERR_CORRUPT;
    uint32_t expect_sparts = (sm->k + expect_sepp - 1u) / expect_sepp;
    uint32_t expect_hcap = 16u;
    while (expect_hcap < sm->k * 2u)
        expect_hcap <<= 1;
    uint32_t expect_hparts = (expect_hcap + expect_hepp - 1u) / expect_hepp;
    if (sm->slot_parts != expect_sparts || sm->hash_cap != expect_hcap || sm->hash_parts != expect_hparts)
        return RTK_ERR_CORRUPT;
    if (sm->hash_tombs > sm->hash_cap)
        return RTK_ERR_CORRUPT;

    size_t rt_bytes = 0u;
    const uint8_t* rbase = (const uint8_t*)rtk_store_routing_ptr_const(st, &rt_bytes);
    if (!rbase || rt_bytes < sizeof(mds_tk_rt_hdr_t))
        return RTK_ERR_CORRUPT;
    const mds_tk_rt_hdr_t* hdr = (const mds_tk_rt_hdr_t*)rbase;
    if (hdr->magic != MDS_TK_RT_MAGIC || hdr->slot_parts != sm->slot_parts || hdr->hash_parts != sm->hash_parts)
        return RTK_ERR_CORRUPT;
    if (hdr->heap_cap == 0u || hdr->heap_cap > sm->k || hdr->heap_cap < sm->size)
        return RTK_ERR_CORRUPT;
    if (rt_bytes != mds_tk_rt_size(sm->slot_parts, sm->hash_parts, hdr->heap_cap))
        return RTK_ERR_CORRUPT;

    uint32_t pcnt = rtk_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc((size_t)pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return RTK_ERR_OOM;

    const uint32_t* spids = mds_tk_slot_pids(st);
    const uint32_t* hpids = mds_tk_hash_pids(st, sm);
    int rc = RTK_OK;
    for (uint32_t p = 0u; p < sm->slot_parts && rc == RTK_OK; p++) {
        uint32_t pid = spids[p];
        if (pid >= pcnt || seen[pid]) {
            rc = RTK_ERR_CORRUPT;
            break;
        }
        seen[pid] = 1u;
        const rtk_part_entry_t* pe = rtk_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & RTK_PART_FREE) != 0u) {
            rc = RTK_ERR_CORRUPT;
            break;
        }
        const void* pbase = NULL;
        rc = rtk_part_acquire_ro(st, pid, &pbase);
        if (rc != RTK_OK)
            break;
        const rtk_dpart_hdr_t* dh = (const rtk_dpart_hdr_t*)pbase;
        if (dh->magic != RTK_DPART_MAGIC || dh->part_id != pid || dh->ds_kind != (uint32_t)RTK_KIND_TOPK
            || dh->used_bytes < MDS_TK_DPART_HDR_OFF || dh->used_bytes > psize
            || dh->used_bytes > pe->used_bytes) {
            rc = RTK_ERR_CORRUPT;
        } else {
            uint64_t base_idx = (uint64_t)p * (uint64_t)expect_sepp;
            if (base_idx < (uint64_t)sm->size) {
                uint32_t rem = sm->size - (uint32_t)base_idx;
                uint32_t take = rem > expect_sepp ? expect_sepp : rem;
                uint32_t need_ub = MDS_TK_DPART_HDR_OFF + take * (uint32_t)sizeof(mds_topk_slot_t);
                if (dh->used_bytes < need_ub)
                    rc = RTK_ERR_CORRUPT;
            }
        }
        rtk_part_release_ro(st, pid);
    }

    for (uint32_t p = 0u; p < sm->hash_parts && rc == RTK_OK; p++) {
        uint32_t pid = hpids[p];
        if (pid >= pcnt || seen[pid]) {
            rc = RTK_ERR_CORRUPT;
            break;
        }
        seen[pid] = 1u;
        const rtk_part_entry_t* pe = rtk_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & RTK_PART_FREE) != 0u) {
            rc = RTK_ERR_CORRUPT;
            break;
        }
        const void* pbase = NULL;
        rc = rtk_part_acquire_ro(st, pid, &pbase);
        if (rc != RTK_OK)
            break;
        const rtk_dpart_hdr_t* dh = (const rtk_dpart_hdr_t*)pbase;
        if (dh->magic != RTK_DPART_MAGIC || dh->part_id != pid || dh->ds_kind != (uint32_t)RTK_KIND_TOPK
            || dh->used_bytes < MDS_TK_DPART_HDR_OFF || dh->used_bytes > psize
            || dh->used_bytes > pe->used_bytes) {
            rc = RTK_ERR_CORRUPT;
        }
        rtk_part_release_ro(st, pid);
    }

    if (rc == RTK_OK && sm->active_blob_part != RTK_INVALID_ID) {
        if (sm->active_blob_part >= pcnt || seen[sm->active_blob_part]) {
            rc = RTK_ERR_CORRUPT;
        } else {
            const rtk_part_entry_t* bpe = rtk_store_part_entry_const(st, sm->active_blob_part);
            if (!bpe || (bpe->flags & RTK_PART_FREE) != 0u)
                rc = RTK_ERR_CORRUPT;
        }
    }
    free(seen);
    if (rc != RTK_OK)
        return rc;

    if (sm->size > 0u) {
        const uint64_t* hcnt = NULL;
        const uint32_t* hslot = NULL;
        const uint32_t* shpos = NULL;
        mds_tk_heap_ptrs_const(st, &hcnt, &hslot, &shpos);
        uint8_t* slot_seen = (uint8_t*)calloc((size_t)sm->size, 1u);
        if (!slot_seen)
            return RTK_ERR_OOM;
        rtk_part_rc_t src;
        rtk_part_rc_init(&src, st);
        for (uint32_t h = 0u; h < sm->size; h++) {
            uint32_t s = hslot[h];
            if (s >= sm->size || slot_seen[s] || shpos[s] != h) {
                rc = RTK_ERR_CORRUPT;
                break;
            }
            slot_seen[s] = 1u;
            if (h > 0u && hcnt[(h - 1u) >> 1] > hcnt[h]) {
                rc = RTK_ERR_CORRUPT;
                break;
            }
            uint32_t pi = mds_tk_fastdiv(s, sm->slot_inv);
            uint32_t lo = s - pi * sm->slot_epp;
            rc = rtk_part_rc_pin(&src, spids[pi]);
            if (rc != RTK_OK)
                break;
            const mds_topk_slot_t* sl = &mds_tk_slot_arr_ro(src.base)[lo];
            uint8_t ktag = rtk_dval_tag(sl->key);
            if (sl->count != hcnt[h] || sl->error > sl->count
                || (ktag != (uint8_t)RTK_VAL_STR_INLINE && ktag != (uint8_t)RTK_VAL_STR_REF)) {
                rc = RTK_ERR_CORRUPT;
                break;
            }
        }
        rtk_part_rc_done(&src);
        free(slot_seen);
    }
    if (rc != RTK_OK)
        return rc;

    // Validate hash partitions: valid states (<= 2), exact bijection with 0..size-1, exact hash_tombs
    uint8_t* hseen = sm->size ? (uint8_t*)calloc((size_t)sm->size, 1u) : NULL;
    if (sm->size && !hseen)
        return RTK_ERR_OOM;
    uint32_t hlive = 0u, htomb = 0u;
    uint32_t hidx = 0u;
    for (uint32_t p = 0u; p < sm->hash_parts && hidx < sm->hash_cap && rc == RTK_OK; p++) {
        const void* pbase = NULL;
        rc = rtk_part_acquire_ro(st, hpids[p], &pbase);
        if (rc != RTK_OK)
            break;
        const rtk_dpart_hdr_t* dh = (const rtk_dpart_hdr_t*)pbase;
        uint32_t rem = sm->hash_cap - hidx;
        uint32_t take = rem > expect_hepp ? expect_hepp : rem;
        uint32_t used_s = (dh->used_bytes > MDS_TK_DPART_HDR_OFF)
            ? ((dh->used_bytes - MDS_TK_DPART_HDR_OFF) / (uint32_t)sizeof(mds_topk_hslot_t)) : 0u;
        if (used_s > take)
            used_s = take;
        const mds_topk_hslot_t* harr = mds_tk_hslot_arr_ro(pbase);
        for (uint32_t j = 0u; j < used_s; j++) {
            uint32_t stv = harr[j].state;
            if (stv == 0u)
                continue;
            if (stv == 2u) {
                htomb++;
                continue;
            }
            if (stv != 1u || harr[j].slot_idx >= sm->size || hseen[harr[j].slot_idx]) {
                rc = RTK_ERR_CORRUPT;
                break;
            }
            hseen[harr[j].slot_idx] = 1u;
            hlive++;
        }
        rtk_part_release_ro(st, hpids[p]);
        hidx += take;
    }
    free(hseen);
    if (rc != RTK_OK)
        return rc;
    return (hlive == sm->size && htomb == sm->hash_tombs) ? RTK_OK : RTK_ERR_CORRUPT;
}

int mds_topk_add(rtk_store_t* st, const char* key, size_t klen, uint64_t n, int* out_evicted,
    char** out_evicted_key, size_t* out_evicted_len)
{
    if (!st || (!key && klen > 0u) || n == 0u)
        return RTK_ERR_INVALID;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;
    if (out_evicted)
        *out_evicted = 0;
    if (out_evicted_key)
        *out_evicted_key = NULL;
    if (out_evicted_len)
        *out_evicted_len = 0u;

    mds_topk_smeta_t* sm = mds_tk_sm(st);
    if (UINT64_MAX - sm->total < n)
        return RTK_ERR_INVALID;

    uint64_t h = mds_xxh64(key, klen, 0u);

    // Fast path when counters and hash index each fit in 1 partition
    if (__builtin_expect(sm->slot_parts == 1u && sm->hash_parts == 1u, 1)) {
        if (sm->size < sm->k && sm->size >= mds_tk_rt_hdr_const(st)->heap_cap) {
            int grc = mds_tk_ensure_heap_cap(st, sm->size + 1u);
            if (grc != RTK_OK)
                return grc;
            sm = mds_tk_sm(st);
        }
        uint32_t spid = mds_tk_slot_pids(st)[0];
        uint32_t hpid = mds_tk_hash_pids(st, sm)[0];
        void* sbase = NULL;
        void* hbase = NULL;
        int rc = rtk_part_acquire_rw(st, spid, &sbase);
        if (rc != RTK_OK)
            return rc;
        rc = rtk_part_acquire_rw(st, hpid, &hbase);
        if (rc != RTK_OK) {
            rtk_part_release_rw(st, spid, 0);
            return rc;
        }
        mds_topk_slot_t* slots = mds_tk_slot_arr_rw(sbase);
        mds_topk_hslot_t* htab = mds_tk_hslot_arr_rw(hbase);
        rtk_dpart_hdr_t* hdh = (rtk_dpart_hdr_t*)hbase;
        uint32_t mask = sm->hash_cap - 1u;
        uint64_t* hcnt = NULL;
        uint32_t* hslot_arr = NULL;
        uint32_t* shpos = NULL;
        mds_tk_heap_ptrs(st, &hcnt, &hslot_arr, &shpos);

        int is_inline_key = (klen <= RTK_VAL_INLINE_MAX);
        rtk_dval_t inline_target = is_inline_key ? rtk_dval_make_inline_str(key, klen) : rtk_dval_undef();
        uint32_t idx = (uint32_t)h & mask;
        uint32_t first_tomb = RTK_INVALID_ID;
        int found = 0;
        uint32_t sidx = 0u;
        for (uint32_t step = 0u; step < sm->hash_cap; step++) {
            uint32_t end_off = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
            if (end_off > hdh->used_bytes) {
                if (first_tomb != RTK_INVALID_ID)
                    idx = first_tomb;
                break;
            }
            mds_topk_hslot_t* hs = &htab[idx];
            if (hs->state == 0u) {
                if (first_tomb != RTK_INVALID_ID)
                    idx = first_tomb;
                break;
            }
            if (hs->state == 2u) {
                if (first_tomb == RTK_INVALID_ID)
                    first_tomb = idx;
            } else if (hs->state == 1u) {
                if (__builtin_expect(hs->slot_idx >= sm->size, 0)) {
                    rtk_part_release_rw(st, hpid, 0);
                    rtk_part_release_rw(st, spid, 0);
                    return RTK_ERR_CORRUPT;
                }
                if (hs->hash == h) {
                    rtk_dval_t sk = slots[hs->slot_idx].key;
                    int eq = is_inline_key
                        ? (sk.lo == inline_target.lo && sk.hi == inline_target.hi)
                        : mds_tk_key_eq_raw(st, sk, key, klen);
                    if (eq) {
                        sidx = hs->slot_idx;
                        found = 1;
                        break;
                    }
                }
            } else {
                rtk_part_release_rw(st, hpid, 0);
                rtk_part_release_rw(st, spid, 0);
                return RTK_ERR_CORRUPT;
            }
            idx = (idx + 1u) & mask;
        }

        if (found) {
            uint64_t new_c = slots[sidx].count + n;
            slots[sidx].count = new_c;
            uint32_t hp = shpos[sidx];
            hcnt[hp] = new_c;
            (void)mds_tk_heap_sift_down(st, slots, sm->size, hp);
            sm->total += n;
            rtk_store_mark_meta_dirty(st);
            rtk_part_release_rw(st, hpid, 0);
            rtk_part_release_rw(st, spid, 1);
            return RTK_OK;
        }

        int need_rehash = ((uint64_t)(sm->size + sm->hash_tombs + 1u) * 4u >= (uint64_t)sm->hash_cap * 3u);
        if (!need_rehash) {
            uint32_t check_end = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
            if (check_end <= hdh->used_bytes && htab[idx].state == 1u && first_tomb == RTK_INVALID_ID)
                need_rehash = 1;
        }
        if (need_rehash) {
            if (hdh->used_bytes > MDS_TK_DPART_HDR_OFF) {
                memset((uint8_t*)hbase + MDS_TK_DPART_HDR_OFF, 0,
                    (size_t)(hdh->used_bytes - MDS_TK_DPART_HDR_OFF));
                hdh->used_bytes = MDS_TK_DPART_HDR_OFF;
            }
            sm->hash_tombs = 0u;
            for (uint32_t j = 0u; j < sm->size; j++) {
                uint64_t sh = 0u;
                rc = mds_tk_hash_dval(st, slots[j].key, &sh);
                if (rc != RTK_OK) {
                    rtk_part_release_rw(st, hpid, 1);
                    rtk_part_release_rw(st, spid, 0);
                    return rc;
                }
                uint32_t p = (uint32_t)sh & mask;
                for (;;) {
                    uint32_t e = MDS_TK_DPART_HDR_OFF + (p + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
                    if (e > hdh->used_bytes || htab[p].state == 0u) {
                        htab[p].hash = sh;
                        htab[p].slot_idx = j;
                        htab[p].state = 1u;
                        mds_tk_bump_used(st, hpid, hbase, e);
                        break;
                    }
                    p = (p + 1u) & mask;
                }
            }
            idx = (uint32_t)h & mask;
            for (;;) {
                uint32_t e = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
                if (e > hdh->used_bytes || htab[idx].state == 0u)
                    break;
                idx = (idx + 1u) & mask;
            }
        }

        rtk_dval_t kv = rtk_dval_undef();
        if (is_inline_key) {
            kv = inline_target;
        } else {
            rc = rtk_dval_make_str(st, &sm->active_blob_part, key, klen, &kv);
            if (rc != RTK_OK) {
                rtk_part_release_rw(st, hpid, 1);
                rtk_part_release_rw(st, spid, 0);
                return rc;
            }
        }

        uint32_t hend = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
        if (sm->size < sm->k) {
            uint32_t ni = sm->size++;
            slots[ni].key = kv;
            slots[ni].count = n;
            slots[ni].error = 0u;
            mds_tk_bump_used(st, spid, sbase, MDS_TK_DPART_HDR_OFF + (ni + 1u) * (uint32_t)sizeof(mds_topk_slot_t));
            if (hend <= hdh->used_bytes && htab[idx].state == 2u && sm->hash_tombs > 0u)
                sm->hash_tombs--;
            htab[idx].hash = h;
            htab[idx].slot_idx = ni;
            htab[idx].state = 1u;
            mds_tk_bump_used(st, hpid, hbase, hend);
            hcnt[ni] = n;
            hslot_arr[ni] = ni;
            shpos[ni] = ni;
            (void)mds_tk_heap_sift_up(st, slots, ni);
            sm->total += n;
            rtk_store_mark_meta_dirty(st);
            rtk_part_release_rw(st, hpid, 1);
            rtk_part_release_rw(st, spid, 1);
            return RTK_OK;
        }

        uint32_t min_i = hslot_arr[0];
        uint64_t min_c = hcnt[0];
        rtk_dval_t old_kv = slots[min_i].key;
        char* ev_s = NULL;
        size_t ev_len = 0u;
        uint64_t old_h = 0u;
        if (out_evicted_key) {
            rc = mds_ch_read_str(st, old_kv, &ev_s, &ev_len);
            if (rc != RTK_OK) {
                mds_tk_release_dval(st, kv);
                rtk_part_release_rw(st, hpid, 1);
                rtk_part_release_rw(st, spid, 0);
                return rc;
            }
            old_h = mds_xxh64(ev_s, ev_len, 0u);
        } else {
            rc = mds_tk_hash_dval(st, old_kv, &old_h);
            if (rc != RTK_OK) {
                mds_tk_release_dval(st, kv);
                rtk_part_release_rw(st, hpid, 1);
                rtk_part_release_rw(st, spid, 0);
                return rc;
            }
        }
        uint32_t dp = (uint32_t)old_h & mask;
        for (uint32_t step = 0u; step < sm->hash_cap; step++) {
            uint32_t de = MDS_TK_DPART_HDR_OFF + (dp + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
            if (de > hdh->used_bytes || htab[dp].state == 0u)
                break;
            if (htab[dp].state == 1u && htab[dp].slot_idx == min_i) {
                htab[dp].state = 2u;
                htab[dp].slot_idx = RTK_INVALID_ID;
                sm->hash_tombs++;
                break;
            }
            dp = (dp + 1u) & mask;
        }
        slots[min_i].key = kv;
        slots[min_i].count = min_c + n;
        slots[min_i].error = min_c;
        if (hend <= hdh->used_bytes && htab[idx].state == 2u && sm->hash_tombs > 0u)
            sm->hash_tombs--;
        htab[idx].hash = h;
        htab[idx].slot_idx = min_i;
        htab[idx].state = 1u;
        mds_tk_bump_used(st, hpid, hbase, hend);
        hcnt[0] = min_c + n;
        (void)mds_tk_heap_sift_down(st, slots, sm->size, 0u);
        sm->total += n;
        rtk_store_mark_meta_dirty(st);
        rtk_part_release_rw(st, hpid, 1);
        rtk_part_release_rw(st, spid, 1);
        mds_tk_release_dval(st, old_kv);
        if (out_evicted)
            *out_evicted = 1;
        if (out_evicted_key)
            *out_evicted_key = ev_s;
        if (out_evicted_len)
            *out_evicted_len = ev_len;
        return RTK_OK;
    }

    // Multi-partition path with O(log k) meta-resident min-heap
    if ((uint64_t)(sm->size + sm->hash_tombs + 1u) * 4u >= (uint64_t)sm->hash_cap * 3u) {
        int rrc = mds_tk_hash_rebuild(st);
        if (rrc != RTK_OK)
            return rrc;
        sm = mds_tk_sm(st);
    }

    uint32_t hslot = RTK_INVALID_ID;
    uint32_t sidx = RTK_INVALID_ID;
    int found = 0;
    int rc = mds_tk_hash_find(st, h, key, klen, &hslot, &sidx, &found);
    if (rc != RTK_OK)
        return rc;

    if (found) {
        mds_topk_slot_t sl;
        rc = mds_tk_read_slot(st, sidx, &sl);
        if (rc != RTK_OK)
            return rc;
        sl.count += n;
        rc = mds_tk_write_slot(st, sidx, &sl);
        if (rc != RTK_OK)
            return rc;
        uint64_t* hcnt = NULL;
        uint32_t* hslot_arr = NULL;
        uint32_t* shpos = NULL;
        mds_tk_heap_ptrs(st, &hcnt, &hslot_arr, &shpos);
        uint32_t hp = shpos[sidx];
        hcnt[hp] = sl.count;
        rc = mds_tk_heap_sift_down(st, NULL, mds_tk_sm_const(st)->size, hp);
        if (rc != RTK_OK)
            return rc;
        mds_tk_sm(st)->total += n;
        rtk_store_mark_meta_dirty(st);
        return RTK_OK;
    }

    if (sm->size < sm->k) {
        if (sm->size >= mds_tk_rt_hdr_const(st)->heap_cap) {
            rc = mds_tk_ensure_heap_cap(st, sm->size + 1u);
            if (rc != RTK_OK)
                return rc;
        }
        if (hslot == RTK_INVALID_ID) {
            rc = mds_tk_hash_rebuild(st);
            if (rc != RTK_OK)
                return rc;
            rc = mds_tk_hash_find(st, h, key, klen, &hslot, &sidx, &found);
            if (rc != RTK_OK)
                return rc;
        }
        rtk_dval_t kv = rtk_dval_undef();
        if (klen <= RTK_VAL_INLINE_MAX) {
            kv = rtk_dval_make_inline_str(key, klen);
        } else {
            rc = rtk_dval_make_str(st, &mds_tk_sm(st)->active_blob_part, key, klen, &kv);
            if (rc != RTK_OK)
                return rc;
        }
        uint32_t new_idx = mds_tk_sm(st)->size;
        mds_topk_slot_t sl = { kv, n, 0u };
        rc = mds_tk_write_slot(st, new_idx, &sl);
        if (rc != RTK_OK) {
            mds_tk_release_dval(st, kv);
            return rc;
        }
        rc = mds_tk_hash_put(st, hslot, h, new_idx);
        if (rc != RTK_OK) {
            mds_tk_release_dval(st, kv);
            return rc;
        }
        uint64_t* hcnt = NULL;
        uint32_t* hslot_arr = NULL;
        uint32_t* shpos = NULL;
        mds_tk_heap_ptrs(st, &hcnt, &hslot_arr, &shpos);
        hcnt[new_idx] = n;
        hslot_arr[new_idx] = new_idx;
        shpos[new_idx] = new_idx;
        sm = mds_tk_sm(st);
        sm->size++;
        rc = mds_tk_heap_sift_up(st, NULL, new_idx);
        if (rc != RTK_OK)
            return rc;
        sm->total += n;
        rtk_store_mark_meta_dirty(st);
        return RTK_OK;
    }

    // O(1) minimum counter lookup via meta-resident min-heap root
    uint64_t* hcnt = NULL;
    uint32_t* hslot_arr = NULL;
    uint32_t* shpos = NULL;
    mds_tk_heap_ptrs(st, &hcnt, &hslot_arr, &shpos);
    uint32_t min_idx = hslot_arr[0];
    uint64_t min_c = hcnt[0];
    mds_topk_slot_t min_sl;
    rc = mds_tk_read_slot(st, min_idx, &min_sl);
    if (rc != RTK_OK)
        return rc;

    char* ev_s = NULL;
    size_t ev_len = 0u;
    uint64_t ev_h = 0u;
    if (out_evicted_key) {
        rc = mds_ch_read_str(st, min_sl.key, &ev_s, &ev_len);
        if (rc != RTK_OK)
            return rc;
        ev_h = mds_xxh64(ev_s, ev_len, 0u);
    } else {
        rc = mds_tk_hash_dval(st, min_sl.key, &ev_h);
        if (rc != RTK_OK)
            return rc;
    }

    rtk_dval_t new_kv = rtk_dval_undef();
    if (klen <= RTK_VAL_INLINE_MAX) {
        new_kv = rtk_dval_make_inline_str(key, klen);
    } else {
        rc = rtk_dval_make_str(st, &mds_tk_sm(st)->active_blob_part, key, klen, &new_kv);
        if (rc != RTK_OK) {
            free(ev_s);
            return rc;
        }
    }

    rc = mds_tk_hash_del_sidx(st, ev_h, min_idx);
    if (rc != RTK_OK) {
        free(ev_s);
        mds_tk_release_dval(st, new_kv);
        return rc;
    }
    if (hslot == RTK_INVALID_ID) {
        rc = mds_tk_hash_rebuild(st);
        if (rc == RTK_OK)
            rc = mds_tk_hash_find(st, h, key, klen, &hslot, &sidx, &found);
        if (rc != RTK_OK) {
            free(ev_s);
            mds_tk_release_dval(st, new_kv);
            return rc;
        }
    }

    rtk_dval_t old_kv = min_sl.key;
    mds_topk_slot_t repl = { new_kv, min_c + n, min_c };
    rc = mds_tk_write_slot(st, min_idx, &repl);
    if (rc != RTK_OK) {
        free(ev_s);
        mds_tk_release_dval(st, new_kv);
        return rc;
    }
    rc = mds_tk_hash_put(st, hslot, h, min_idx);
    if (rc != RTK_OK) {
        free(ev_s);
        return rc;
    }
    mds_tk_release_dval(st, old_kv);
    mds_tk_heap_ptrs(st, &hcnt, &hslot_arr, &shpos);
    hcnt[0] = min_c + n;
    rc = mds_tk_heap_sift_down(st, NULL, mds_tk_sm_const(st)->size, 0u);
    if (rc != RTK_OK) {
        free(ev_s);
        return rc;
    }
    mds_tk_sm(st)->total += n;
    rtk_store_mark_meta_dirty(st);

    if (out_evicted)
        *out_evicted = 1;
    if (out_evicted_key)
        *out_evicted_key = ev_s;
    else
        free(ev_s);
    if (out_evicted_len)
        *out_evicted_len = ev_len;
    return RTK_OK;
}

int mds_topk_add_many(rtk_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    const uint64_t* counts, size_t n)
{
    if (!st)
        return RTK_ERR_INVALID;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;
    uint64_t sum = 0u;
    for (size_t i = 0u; i < n; i++) {
        uint64_t c = counts ? counts[i] : 1u;
        if (c == 0u || UINT64_MAX - sum < c)
            return RTK_ERR_INVALID;
        sum += c;
    }
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    if (UINT64_MAX - sm->total < sum)
        return RTK_ERR_INVALID;
    if (n == 0u)
        return RTK_OK;

    // Pre-grow heap capacity at most once before hot batch loop
    if (sm->size < sm->k) {
        uint64_t want = (uint64_t)sm->size + (uint64_t)n;
        uint32_t need = want > (uint64_t)sm->k ? sm->k : (uint32_t)want;
        if (need > mds_tk_rt_hdr_const(st)->heap_cap) {
            int grc = mds_tk_ensure_heap_cap(st, need);
            if (grc != RTK_OK)
                return grc;
            sm = mds_tk_sm(st);
        }
    }

    // Fast path when counters and hash index each fit in 1 partition
    if (sm->slot_parts == 1u && sm->hash_parts == 1u) {
        uint32_t spid = mds_tk_slot_pids(st)[0];
        uint32_t hpid = mds_tk_hash_pids(st, sm)[0];
        void* sbase = NULL;
        void* hbase = NULL;
        int rc = rtk_part_acquire_rw(st, spid, &sbase);
        if (rc != RTK_OK)
            return rc;
        rc = rtk_part_acquire_rw(st, hpid, &hbase);
        if (rc != RTK_OK) {
            rtk_part_release_rw(st, spid, 0);
            return rc;
        }
        mds_topk_slot_t* slots = mds_tk_slot_arr_rw(sbase);
        mds_topk_hslot_t* htab = mds_tk_hslot_arr_rw(hbase);
        rtk_dpart_hdr_t* hdh = (rtk_dpart_hdr_t*)hbase;
        uint32_t mask = sm->hash_cap - 1u;
        uint32_t tombs = sm->hash_tombs;
        uint64_t* hcnt = NULL;
        uint32_t* hslot_arr = NULL;
        uint32_t* shpos = NULL;
        mds_tk_heap_ptrs(st, &hcnt, &hslot_arr, &shpos);

        for (size_t i = 0u; i < n; i++) {
            const char* key = data ? (const char*)(data + offs[i]) : "";
            size_t klen = lens[i];
            uint64_t c = counts ? counts[i] : 1u;
            uint64_t h = mds_xxh64(key, klen, 0u);
            int is_inline_key = (klen <= RTK_VAL_INLINE_MAX);
            rtk_dval_t inline_target = is_inline_key ? rtk_dval_make_inline_str(key, klen) : rtk_dval_undef();

            uint32_t idx = (uint32_t)h & mask;
            uint32_t first_tomb = RTK_INVALID_ID;
            int found = 0;
            uint32_t sidx = 0u;
            for (uint32_t step = 0u; step < sm->hash_cap; step++) {
                uint32_t e = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
                if (e > hdh->used_bytes) {
                    if (first_tomb != RTK_INVALID_ID)
                        idx = first_tomb;
                    break;
                }
                mds_topk_hslot_t* hs = &htab[idx];
                if (hs->state == 0u) {
                    if (first_tomb != RTK_INVALID_ID)
                        idx = first_tomb;
                    break;
                }
                if (hs->state == 2u) {
                    if (first_tomb == RTK_INVALID_ID)
                        first_tomb = idx;
                } else if (hs->state == 1u) {
                    if (__builtin_expect(hs->slot_idx >= sm->size, 0)) {
                        rc = RTK_ERR_CORRUPT;
                        break;
                    }
                    if (hs->hash == h) {
                        rtk_dval_t sk = slots[hs->slot_idx].key;
                        int eq = is_inline_key
                            ? (sk.lo == inline_target.lo && sk.hi == inline_target.hi)
                            : mds_tk_key_eq_raw(st, sk, key, klen);
                        if (eq) {
                            sidx = hs->slot_idx;
                            found = 1;
                            break;
                        }
                    }
                } else {
                    rc = RTK_ERR_CORRUPT;
                    break;
                }
                idx = (idx + 1u) & mask;
            }
            if (rc != RTK_OK)
                break;

            if (found) {
                uint64_t new_c = slots[sidx].count + c;
                slots[sidx].count = new_c;
                uint32_t hp = shpos[sidx];
                hcnt[hp] = new_c;
                (void)mds_tk_heap_sift_down(st, slots, sm->size, hp);
                sm->total += c;
                continue;
            }

            int need_rehash = ((uint64_t)(sm->size + tombs + 1u) * 4u >= (uint64_t)sm->hash_cap * 3u);
            if (!need_rehash) {
                uint32_t ce = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
                if (ce <= hdh->used_bytes && htab[idx].state == 1u && first_tomb == RTK_INVALID_ID)
                    need_rehash = 1;
            }
            if (need_rehash) {
                if (hdh->used_bytes > MDS_TK_DPART_HDR_OFF) {
                    memset((uint8_t*)hbase + MDS_TK_DPART_HDR_OFF, 0,
                        (size_t)(hdh->used_bytes - MDS_TK_DPART_HDR_OFF));
                    hdh->used_bytes = MDS_TK_DPART_HDR_OFF;
                }
                tombs = 0u;
                for (uint32_t j = 0u; j < sm->size; j++) {
                    uint64_t sh = 0u;
                    rc = mds_tk_hash_dval(st, slots[j].key, &sh);
                    if (rc != RTK_OK)
                        break;
                    uint32_t p = (uint32_t)sh & mask;
                    for (;;) {
                        uint32_t e = MDS_TK_DPART_HDR_OFF + (p + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
                        if (e > hdh->used_bytes || htab[p].state == 0u) {
                            htab[p].hash = sh;
                            htab[p].slot_idx = j;
                            htab[p].state = 1u;
                            mds_tk_bump_used(st, hpid, hbase, e);
                            break;
                        }
                        p = (p + 1u) & mask;
                    }
                }
                if (rc != RTK_OK)
                    break;
                idx = (uint32_t)h & mask;
                for (;;) {
                    uint32_t e = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
                    if (e > hdh->used_bytes || htab[idx].state == 0u)
                        break;
                    idx = (idx + 1u) & mask;
                }
            }

            rtk_dval_t kv = rtk_dval_undef();
            if (is_inline_key) {
                kv = inline_target;
            } else {
                rc = rtk_dval_make_str(st, &sm->active_blob_part, key, klen, &kv);
                if (rc != RTK_OK)
                    break;
            }

            uint32_t hend = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
            if (sm->size < sm->k) {
                uint32_t ni = sm->size++;
                slots[ni].key = kv;
                slots[ni].count = c;
                slots[ni].error = 0u;
                mds_tk_bump_used(st, spid, sbase,
                    MDS_TK_DPART_HDR_OFF + (ni + 1u) * (uint32_t)sizeof(mds_topk_slot_t));
                if (hend <= hdh->used_bytes && htab[idx].state == 2u && tombs > 0u)
                    tombs--;
                htab[idx].hash = h;
                htab[idx].slot_idx = ni;
                htab[idx].state = 1u;
                mds_tk_bump_used(st, hpid, hbase, hend);
                hcnt[ni] = c;
                hslot_arr[ni] = ni;
                shpos[ni] = ni;
                (void)mds_tk_heap_sift_up(st, slots, ni);
                sm->total += c;
                continue;
            }

            uint32_t min_i = hslot_arr[0];
            uint64_t min_c = hcnt[0];
            rtk_dval_t old_kv = slots[min_i].key;
            uint64_t old_h = 0u;
            rc = mds_tk_hash_dval(st, old_kv, &old_h);
            if (rc != RTK_OK) {
                mds_tk_release_dval(st, kv);
                break;
            }
            uint32_t dp = (uint32_t)old_h & mask;
            for (uint32_t step = 0u; step < sm->hash_cap; step++) {
                uint32_t de = MDS_TK_DPART_HDR_OFF + (dp + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
                if (de > hdh->used_bytes || htab[dp].state == 0u)
                    break;
                if (htab[dp].state == 1u && htab[dp].slot_idx == min_i) {
                    htab[dp].state = 2u;
                    htab[dp].slot_idx = RTK_INVALID_ID;
                    tombs++;
                    break;
                }
                dp = (dp + 1u) & mask;
            }
            slots[min_i].key = kv;
            slots[min_i].count = min_c + c;
            slots[min_i].error = min_c;
            if (hend <= hdh->used_bytes && htab[idx].state == 2u && tombs > 0u)
                tombs--;
            htab[idx].hash = h;
            htab[idx].slot_idx = min_i;
            htab[idx].state = 1u;
            mds_tk_bump_used(st, hpid, hbase, hend);
            hcnt[0] = min_c + c;
            (void)mds_tk_heap_sift_down(st, slots, sm->size, 0u);
            sm->total += c;
            mds_tk_release_dval(st, old_kv);
        }

        sm->hash_tombs = tombs;
        rtk_store_mark_meta_dirty(st);
        rtk_part_release_rw(st, hpid, 1);
        rtk_part_release_rw(st, spid, 1);
        return rc;
    }

    for (size_t i = 0u; i < n; i++) {
        uint64_t c = counts ? counts[i] : 1u;
        int rc = mds_topk_add(st, data ? (const char*)(data + offs[i]) : "", lens[i], c, NULL, NULL, NULL);
        if (rc != RTK_OK)
            return rc;
    }
    return RTK_OK;
}

int mds_topk_query(rtk_store_t* st, const char* key, size_t klen, int* out_found,
    uint64_t* out_count, uint64_t* out_error)
{
    if (!st || (!key && klen > 0u) || !out_found)
        return RTK_ERR_INVALID;
    *out_found = 0;
    if (out_count)
        *out_count = 0u;
    if (out_error)
        *out_error = 0u;
    if (mds_tk_sm_const(st)->size == 0u)
        return RTK_OK;
    uint64_t h = mds_xxh64(key, klen, 0u);
    uint32_t sidx = RTK_INVALID_ID;
    int found = 0;
    int rc = mds_tk_hash_find(st, h, key, klen, NULL, &sidx, &found);
    if (rc != RTK_OK || !found)
        return rc;
    mds_topk_slot_t sl;
    rc = mds_tk_read_slot(st, sidx, &sl);
    if (rc != RTK_OK)
        return rc;
    *out_found = 1;
    if (out_count)
        *out_count = sl.count;
    if (out_error)
        *out_error = sl.error;
    return RTK_OK;
}

int mds_topk_query_many(rtk_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    size_t n, double* out_counts, uint8_t* out_has)
{
    if (!st)
        return RTK_ERR_INVALID;
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    if (sm->size == 0u) {
        if (out_counts)
            memset(out_counts, 0, n * sizeof(double));
        if (out_has)
            memset(out_has, 0, n);
        return RTK_OK;
    }
    if (sm->slot_parts == 1u && sm->hash_parts == 1u) {
        uint32_t spid = mds_tk_slot_pids(st)[0];
        uint32_t hpid = mds_tk_hash_pids(st, sm)[0];
        const void* sbase = NULL;
        const void* hbase = NULL;
        int rc = rtk_part_acquire_ro(st, spid, &sbase);
        if (rc != RTK_OK)
            return rc;
        rc = rtk_part_acquire_ro(st, hpid, &hbase);
        if (rc != RTK_OK) {
            rtk_part_release_ro(st, spid);
            return rc;
        }
        const mds_topk_slot_t* slots = mds_tk_slot_arr_ro(sbase);
        const mds_topk_hslot_t* htab = mds_tk_hslot_arr_ro(hbase);
        uint32_t hub = ((const rtk_dpart_hdr_t*)hbase)->used_bytes;
        uint32_t mask = sm->hash_cap - 1u;
        for (size_t i = 0u; i < n; i++) {
            const char* key = data ? (const char*)(data + offs[i]) : "";
            size_t klen = lens[i];
            uint64_t h = mds_xxh64(key, klen, 0u);
            int is_inline_key = (klen <= RTK_VAL_INLINE_MAX);
            rtk_dval_t inline_target = is_inline_key ? rtk_dval_make_inline_str(key, klen) : rtk_dval_undef();
            uint32_t idx = (uint32_t)h & mask;
            int found = 0;
            uint64_t cnt = 0u;
            for (uint32_t step = 0u; step < sm->hash_cap; step++) {
                uint32_t e = MDS_TK_DPART_HDR_OFF + (idx + 1u) * (uint32_t)sizeof(mds_topk_hslot_t);
                if (e > hub)
                    break;
                mds_topk_hslot_t hs = htab[idx];
                if (hs.state == 0u)
                    break;
                if (hs.state == 1u) {
                    if (__builtin_expect(hs.slot_idx >= sm->size, 0)) {
                        rc = RTK_ERR_CORRUPT;
                        break;
                    }
                    if (hs.hash == h) {
                        rtk_dval_t sk = slots[hs.slot_idx].key;
                        int eq = is_inline_key
                            ? (sk.lo == inline_target.lo && sk.hi == inline_target.hi)
                            : mds_tk_key_eq_raw(st, sk, key, klen);
                        if (eq) {
                            found = 1;
                            cnt = slots[hs.slot_idx].count;
                            break;
                        }
                    }
                } else if (hs.state != 2u) {
                    rc = RTK_ERR_CORRUPT;
                    break;
                }
                idx = (idx + 1u) & mask;
            }
            if (rc != RTK_OK)
                break;
            if (out_counts)
                out_counts[i] = found ? (double)cnt : 0.0;
            if (out_has)
                out_has[i] = (uint8_t)found;
        }
        rtk_part_release_ro(st, hpid);
        rtk_part_release_ro(st, spid);
        return rc;
    }
    for (size_t i = 0u; i < n; i++) {
        int found = 0;
        uint64_t cnt = 0u;
        int rc = mds_topk_query(st, data ? (const char*)(data + offs[i]) : "", lens[i], &found, &cnt, NULL);
        if (rc != RTK_OK)
            return rc;
        if (out_counts)
            out_counts[i] = found ? (double)cnt : 0.0;
        if (out_has)
            out_has[i] = (uint8_t)found;
    }
    return RTK_OK;
}

static inline int mds_tk_item_lt(rtk_store_t* st, const mds_topk_item_t* x, const mds_topk_item_t* y)
{
    if (x->count != y->count)
        return x->count > y->count;
    return mds_tk_inline_cmp(st, x->key, y->key) < 0;
}

static void mds_tk_sort_items(rtk_store_t* st, mds_topk_item_t* a, size_t n)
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

int mds_topk_list(rtk_store_t* st, mds_topk_item_t** out_items, size_t* out_n)
{
    if (!st || !out_items || !out_n)
        return RTK_ERR_INVALID;
    *out_items = NULL;
    *out_n = 0u;
    const mds_topk_smeta_t* sm = mds_tk_sm_const(st);
    if (sm->size == 0u)
        return RTK_OK;
    mds_topk_item_t* items = (mds_topk_item_t*)calloc((size_t)sm->size, sizeof(mds_topk_item_t));
    if (!items)
        return RTK_ERR_OOM;
    const uint32_t* spids = mds_tk_slot_pids(st);
    uint32_t sepp = sm->slot_epp;
    uint32_t idx = 0u;
    for (uint32_t p = 0u; p < sm->slot_parts && idx < sm->size; p++) {
        const void* pbase = NULL;
        int rc = rtk_part_acquire_ro(st, spids[p], &pbase);
        if (rc != RTK_OK) {
            free(items);
            return rc;
        }
        const mds_topk_slot_t* arr = mds_tk_slot_arr_ro(pbase);
        uint32_t rem = sm->size - idx;
        uint32_t take = rem > sepp ? sepp : rem;
        for (uint32_t j = 0u; j < take; j++) {
            items[idx + j].key = arr[j].key;
            items[idx + j].count = arr[j].count;
            items[idx + j].error = arr[j].error;
        }
        rtk_part_release_ro(st, spids[p]);
        idx += take;
    }
    if (idx != sm->size) {
        free(items);
        return RTK_ERR_CORRUPT;
    }
    mds_tk_sort_items(st, items, (size_t)sm->size);
    *out_items = items;
    *out_n = (size_t)sm->size;
    return RTK_OK;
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

int mds_topk_merge(rtk_store_t* dst, rtk_store_t* src)
{
    if (!dst || !src || dst == src)
        return RTK_ERR_TYPE;
    if (rtk_store_is_readonly(dst))
        return RTK_ERR_RDONLY;
    const mds_topk_smeta_t* dsm = mds_tk_sm_const(dst);
    const mds_topk_smeta_t* ssm = mds_tk_sm_const(src);
    if (dsm->k != ssm->k)
        return RTK_ERR_TYPE;
    uint32_t k = dsm->k;
    if (UINT64_MAX - dsm->total < ssm->total)
        return RTK_ERR_INVALID;
    uint64_t new_total = dsm->total + ssm->total;

    uint64_t d_min = 0u, s_min = 0u;
    if (dsm->size == k) {
        const uint64_t* dc = NULL;
        const uint32_t* ds = NULL;
        const uint32_t* dh = NULL;
        mds_tk_heap_ptrs_const(dst, &dc, &ds, &dh);
        d_min = dc[0];
    }
    if (ssm->size == k) {
        const uint64_t* sc = NULL;
        const uint32_t* ss = NULL;
        const uint32_t* sh = NULL;
        mds_tk_heap_ptrs_const(src, &sc, &ss, &sh);
        s_min = sc[0];
    }

    size_t max_n = (size_t)dsm->size + (size_t)ssm->size;
    if (max_n == 0u)
        return RTK_OK;
    if (max_n > SIZE_MAX / sizeof(mds_tk_mrec_t))
        return RTK_ERR_OOM;
    mds_tk_mrec_t* recs = (mds_tk_mrec_t*)calloc(max_n, sizeof(mds_tk_mrec_t));
    if (!recs)
        return RTK_ERR_OOM;
    size_t rn = 0u;
    int rc = RTK_OK;

    for (uint32_t i = 0u; i < dsm->size && rc == RTK_OK; i++) {
        mds_topk_slot_t sl;
        memset(&sl, 0, sizeof(sl));
        rc = mds_tk_read_slot(dst, i, &sl);
        if (rc != RTK_OK)
            break;
        char* s = NULL;
        size_t slen = 0u;
        rc = mds_ch_read_str(dst, sl.key, &s, &slen);
        if (rc != RTK_OK)
            break;
        int sfound = 0;
        uint64_t sc = 0u, se = 0u;
        rc = mds_topk_query(src, s, slen, &sfound, &sc, &se);
        if (rc != RTK_OK) {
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

    for (uint32_t i = 0u; i < ssm->size && rc == RTK_OK; i++) {
        mds_topk_slot_t sl;
        memset(&sl, 0, sizeof(sl));
        rc = mds_tk_read_slot(src, i, &sl);
        if (rc != RTK_OK)
            break;
        char* s = NULL;
        size_t slen = 0u;
        rc = mds_ch_read_str(src, sl.key, &s, &slen);
        if (rc != RTK_OK)
            break;
        int dfound = 0;
        rc = mds_topk_query(dst, s, slen, &dfound, NULL, NULL);
        if (rc != RTK_OK || dfound) {
            free(s);
            continue;
        }
        recs[rn].key = s;
        recs[rn].len = slen;
        recs[rn].count = sl.count + d_min;
        recs[rn].error = sl.error + d_min;
        rn++;
    }

    if (rc == RTK_OK) {
        qsort(recs, rn, sizeof(mds_tk_mrec_t), mds_tk_mrec_cmp);
        size_t keep = rn > k ? k : rn;
        uint32_t old_sz = mds_tk_sm_const(dst)->size;
        rtk_dval_t* old_keys = old_sz ? (rtk_dval_t*)calloc((size_t)old_sz, sizeof(rtk_dval_t)) : NULL;
        rtk_dval_t* new_keys = keep ? (rtk_dval_t*)calloc(keep, sizeof(rtk_dval_t)) : NULL;
        if ((old_sz && !old_keys) || (keep && !new_keys)) {
            rc = RTK_ERR_OOM;
        }
        for (uint32_t i = 0u; i < old_sz && rc == RTK_OK; i++) {
            mds_topk_slot_t sl;
            rc = mds_tk_read_slot(dst, i, &sl);
            if (rc == RTK_OK)
                old_keys[i] = sl.key;
        }
        if (rc == RTK_OK && keep > 0u)
            rc = mds_tk_ensure_heap_cap(dst, (uint32_t)keep);
        uint32_t new_blob = RTK_INVALID_ID;
        size_t made = 0u;
        for (size_t i = 0u; i < keep && rc == RTK_OK; i++) {
            if (recs[i].len <= RTK_VAL_INLINE_MAX) {
                new_keys[i] = rtk_dval_make_inline_str(recs[i].key, recs[i].len);
            } else {
                rc = rtk_dval_make_str(dst, &new_blob, recs[i].key, recs[i].len, &new_keys[i]);
                if (rc != RTK_OK)
                    break;
            }
            made++;
        }
        if (rc == RTK_OK) {
            for (size_t i = 0u; i < keep && rc == RTK_OK; i++) {
                mds_topk_slot_t sl = { new_keys[i], recs[i].count, recs[i].error };
                rc = mds_tk_write_slot(dst, (uint32_t)i, &sl);
            }
        }
        if (rc == RTK_OK) {
            for (uint32_t i = 0u; i < old_sz; i++) {
                if (rtk_dval_is_ref(old_keys[i]))
                    rtk_dval_release(dst, old_keys[i]);
            }
            mds_topk_smeta_t* m = mds_tk_sm(dst);
            m->size = (uint32_t)keep;
            m->total = new_total;
            m->active_blob_part = new_blob;
            rc = mds_tk_hash_rebuild(dst);
            if (rc == RTK_OK)
                rc = mds_tk_rebuild_heap(dst);
            rtk_store_mark_meta_dirty(dst);
            rtk_store_val_sweep(dst, 0);
        } else {
            for (size_t i = 0u; i < made; i++) {
                if (rtk_dval_is_ref(new_keys[i]))
                    rtk_dval_release(dst, new_keys[i]);
            }
            rtk_store_val_sweep(dst, 0);
        }
        free(old_keys);
        free(new_keys);
    }

    for (size_t i = 0u; i < rn; i++)
        free(recs[i].key);
    free(recs);
    return rc;
}

int mds_topk_clear(rtk_store_t* st)
{
    if (!st)
        return RTK_ERR_INVALID;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;
    mds_topk_smeta_t saved = *mds_tk_sm(st);
    for (uint32_t i = 0u; i < saved.size; i++) {
        mds_topk_slot_t sl;
        if (mds_tk_read_slot(st, i, &sl) == RTK_OK && rtk_dval_is_ref(sl.key))
            rtk_dval_release(st, sl.key);
    }
    const uint32_t* spids = mds_tk_slot_pids(st);
    const uint32_t* hpids = mds_tk_hash_pids(st, &saved);
    for (uint32_t p = 0u; p < saved.slot_parts; p++)
        (void)rtk_part_free(st, spids[p]);
    for (uint32_t p = 0u; p < saved.hash_parts; p++)
        (void)rtk_part_free(st, hpids[p]);
    rtk_store_val_sweep(st, 0);
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    memset(sm, 0, sizeof(*sm));
    return mds_topk_init(st, saved.k);
}

int mds_topk_compact(rtk_store_t* st)
{
    if (!st)
        return RTK_ERR_INVALID;
    if (rtk_store_is_readonly(st))
        return RTK_ERR_RDONLY;
    mds_topk_smeta_t* sm = mds_tk_sm(st);
    uint32_t sz = sm->size;
    if (sz == 0u) {
        if (sm->hash_tombs > 0u) {
            int rc = mds_tk_hash_rebuild(st);
            if (rc != RTK_OK)
                return rc;
        }
        if (sm->active_blob_part != RTK_INVALID_ID) {
            const rtk_part_entry_t* bpe = rtk_store_part_entry_const(st, sm->active_blob_part);
            if (!bpe || (bpe->flags & RTK_PART_FREE) != 0u)
                sm->active_blob_part = RTK_INVALID_ID;
        }
        rtk_store_mark_meta_dirty(st);
        rtk_store_val_sweep(st, 0);
        return RTK_OK;
    }

    rtk_dval_t* old_keys = (rtk_dval_t*)calloc((size_t)sz, sizeof(rtk_dval_t));
    rtk_dval_t* new_keys = (rtk_dval_t*)calloc((size_t)sz, sizeof(rtk_dval_t));
    if (!old_keys || !new_keys) {
        free(old_keys);
        free(new_keys);
        return RTK_ERR_OOM;
    }

    uint32_t new_blob_part = RTK_INVALID_ID;
    uint32_t cloned = 0u;
    int rc = RTK_OK;
    for (uint32_t i = 0u; i < sz; i++) {
        mds_topk_slot_t sl;
        rc = mds_tk_read_slot(st, i, &sl);
        if (rc != RTK_OK)
            break;
        old_keys[i] = sl.key;
        if (rtk_dval_is_ref(sl.key)) {
            char* s = NULL;
            size_t slen = 0u;
            rc = mds_ch_read_str(st, sl.key, &s, &slen);
            if (rc != RTK_OK)
                break;
            rtk_dval_t nk = rtk_dval_undef();
            rc = rtk_dval_make_str(st, &new_blob_part, s, slen, &nk);
            free(s);
            if (rc != RTK_OK)
                break;
            new_keys[i] = nk;
        } else {
            new_keys[i] = sl.key;
        }
        cloned = i + 1u;
    }

    if (rc != RTK_OK) {
        for (uint32_t i = 0u; i < cloned; i++) {
            if (rtk_dval_is_ref(new_keys[i]))
                rtk_dval_release(st, new_keys[i]);
        }
        free(old_keys);
        free(new_keys);
        return rc;
    }

    // Rewrite slots in partition batches (updating only keys that moved)
    const uint32_t* spids = mds_tk_slot_pids(st);
    uint32_t sepp = sm->slot_epp;
    uint32_t idx = 0u;
    for (uint32_t p = 0u; p < sm->slot_parts && idx < sz; p++) {
        void* pbase = NULL;
        rc = rtk_part_acquire_rw(st, spids[p], &pbase);
        if (rc != RTK_OK)
            break;
        mds_topk_slot_t* arr = mds_tk_slot_arr_rw(pbase);
        uint32_t rem = sz - idx;
        uint32_t take = rem > sepp ? sepp : rem;
        for (uint32_t j = 0u; j < take; j++)
            arr[j].key = new_keys[idx + j];
        rtk_part_release_rw(st, spids[p], 1);
        idx += take;
    }
    if (rc != RTK_OK) {
        // Restore old keys on partial failure and release clones
        uint32_t ridx = 0u;
        for (uint32_t p = 0u; p < sm->slot_parts && ridx < idx; p++) {
            void* pbase = NULL;
            if (rtk_part_acquire_rw(st, spids[p], &pbase) == RTK_OK) {
                mds_topk_slot_t* arr = mds_tk_slot_arr_rw(pbase);
                uint32_t rem = idx - ridx;
                uint32_t take = rem > sepp ? sepp : rem;
                for (uint32_t j = 0u; j < take; j++)
                    arr[j].key = old_keys[ridx + j];
                rtk_part_release_rw(st, spids[p], 1);
            }
            ridx += sepp;
        }
        for (uint32_t i = 0u; i < sz; i++) {
            if (rtk_dval_is_ref(new_keys[i]))
                rtk_dval_release(st, new_keys[i]);
        }
        free(old_keys);
        free(new_keys);
        return rc;
    }

    for (uint32_t i = 0u; i < sz; i++) {
        if (rtk_dval_is_ref(old_keys[i]))
            rtk_dval_release(st, old_keys[i]);
    }
    sm = mds_tk_sm(st);
    sm->active_blob_part = new_blob_part;
    rc = mds_tk_hash_rebuild(st);
    rtk_store_mark_meta_dirty(st);
    rtk_store_val_sweep(st, 0);
    free(old_keys);
    free(new_keys);
    return rc;
}
