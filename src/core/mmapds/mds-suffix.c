#include "mds-suffix.h"

#include <stdlib.h>

#define MDS_SA_EMPTY UINT32_MAX
#define MDS_SA_RT_MAGIC 0x4D445349u
#define MDS_SA_HDR_OFF 64u

// Meta-resident idx.mds layout: [hdr | pids[total_parts] | bkt[bkt_len]]
typedef struct {
    uint32_t magic;
    uint32_t total_parts;
    uint32_t bk;
    uint32_t bkt_len;
} mds_sa_rt_hdr_t;

_Static_assert(sizeof(mds_sa_rt_hdr_t) == 16, "mds_sa_rt_hdr_t must be 16 bytes");

typedef struct {
    const mds_sa_rt_hdr_t* hdr;
    const uint32_t* pids;
    const uint32_t* bkt;
    size_t total_bytes;
} mds_sa_rt_t;

static inline mds_sa_smeta_t* mds_sa_sm(sa_store_t* st)
{
    return (mds_sa_smeta_t*)sa_store_smeta(st);
}

static inline const mds_sa_smeta_t* mds_sa_sm_const(const sa_store_t* st)
{
    return (const mds_sa_smeta_t*)sa_store_smeta_const(st);
}

static inline uint32_t mds_sa_expected_u8_epp(const sa_store_t* st)
{
    uint32_t psize = sa_store_part_size(st);
    return (psize > MDS_SA_HDR_OFF) ? (psize - MDS_SA_HDR_OFF) : 0u;
}

static inline uint32_t mds_sa_expected_u32_epp(const sa_store_t* st)
{
    return mds_sa_expected_u8_epp(st) >> 2;
}

static inline const uint8_t* mds_sa_u8_ptr(const void* pbase)
{
    return (const uint8_t*)pbase + MDS_SA_HDR_OFF;
}

static inline const uint32_t* mds_sa_u32_ptr(const void* pbase)
{
    return (const uint32_t*)(const void*)((const uint8_t*)pbase + MDS_SA_HDR_OFF);
}

static void mds_sa_init_dpart(sa_store_t* st, uint32_t pid, void* pbase, uint32_t items, uint32_t used_bytes)
{
    sa_dpart_hdr_t* dh = (sa_dpart_hdr_t*)pbase;
    memset(dh, 0, sizeof(*dh));
    dh->magic = SA_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = (uint32_t)SA_KIND_SUFFIXARRAY;
    dh->item_count = items;
    dh->used_bytes = used_bytes;
    sa_part_set_used(st, pid, used_bytes);
}

static int mds_sa_dpart_valid(const sa_store_t* st, uint32_t pid, const void* pbase)
{
    const sa_dpart_hdr_t* dh = (const sa_dpart_hdr_t*)pbase;
    uint32_t psize = sa_store_part_size(st);
    return dh->magic == SA_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)SA_KIND_SUFFIXARRAY
        && dh->used_bytes >= MDS_SA_HDR_OFF && dh->used_bytes <= psize;
}

static inline int mds_sa_rt_get(const sa_store_t* st, mds_sa_rt_t* out)
{
    size_t rlen = 0u;
    const void* base = sa_store_routing_ptr_const(st, &rlen);
    if (__builtin_expect(!base || rlen < sizeof(mds_sa_rt_hdr_t), 0))
        return SA_ERR_CORRUPT;
    const mds_sa_rt_hdr_t* h = (const mds_sa_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_SA_RT_MAGIC || h->bk > 2u || h->total_parts > (1u << 24)
            || h->bkt_len > 65537u, 0))
        return SA_ERR_CORRUPT;
    size_t tot = sizeof(mds_sa_rt_hdr_t) + ((size_t)h->total_parts + (size_t)h->bkt_len) * sizeof(uint32_t);
    if (__builtin_expect(tot > rlen, 0))
        return SA_ERR_CORRUPT;
    const uint32_t* p = (const uint32_t*)(const void*)((const uint8_t*)base + sizeof(mds_sa_rt_hdr_t));
    out->hdr = h;
    out->pids = p;
    out->bkt = p + h->total_parts;
    out->total_bytes = tot;
    return SA_OK;
}

static inline int mds_sa_type_s(const uint8_t* t, uint32_t i)
{
    return (t[i >> 3] >> (i & 7u)) & 1;
}

static inline void mds_sa_set_type(uint8_t* t, uint32_t i, int s)
{
    if (s)
        t[i >> 3] |= (uint8_t)(1u << (i & 7u));
    else
        t[i >> 3] &= (uint8_t)~(1u << (i & 7u));
}

static inline int mds_sa_is_lms(const uint8_t* t, uint32_t i)
{
    return i > 0u && mds_sa_type_s(t, i) && !mds_sa_type_s(t, i - 1u);
}

static void mds_sa_buckets(const uint32_t* s, uint32_t n, uint32_t k, uint32_t* bkt, int end)
{
    uint32_t sum = 0u;
    memset(bkt, 0, sizeof(uint32_t) * k);
    for (uint32_t i = 0u; i < n; i++)
        bkt[s[i]]++;
    for (uint32_t i = 0u; i < k; i++) {
        sum += bkt[i];
        bkt[i] = end ? sum : (sum - bkt[i]);
    }
}

static void mds_sa_induce(const uint32_t* s, uint32_t* sa, const uint8_t* t, uint32_t n, uint32_t k, uint32_t* bkt)
{
    mds_sa_buckets(s, n, k, bkt, 0);
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t j = sa[i];
        if (j != MDS_SA_EMPTY && j > 0u && !mds_sa_type_s(t, j - 1u))
            sa[bkt[s[j - 1u]]++] = j - 1u;
    }
    mds_sa_buckets(s, n, k, bkt, 1);
    for (size_t idx = n; idx > 0u; idx--) {
        size_t i = idx - 1u;
        uint32_t j = sa[i];
        if (j != MDS_SA_EMPTY && j > 0u && mds_sa_type_s(t, j - 1u))
            sa[--bkt[s[j - 1u]]] = j - 1u;
    }
}

static int mds_sa_is(const uint32_t* s, uint32_t* sa, uint32_t n, uint32_t k)
{
    uint8_t* t = (uint8_t*)calloc((n >> 3) + 1u, 1u);
    uint32_t* bkt = (uint32_t*)malloc(sizeof(uint32_t) * (k ? k : 1u));
    uint32_t* names = NULL;
    uint32_t* s1 = NULL;
    uint32_t* sa1 = NULL;
    int rc = SA_ERR_OOM;
    if (!t || !bkt)
        goto out;
    if (n == 0u) {
        rc = SA_OK;
        goto out;
    }
    if (n == 1u) {
        sa[0] = 0u;
        rc = SA_OK;
        goto out;
    }
    mds_sa_set_type(t, n - 1u, 1);
    for (size_t idx = (size_t)n - 1u; idx > 0u; idx--) {
        size_t i = idx - 1u;
        mds_sa_set_type(t, (uint32_t)i, s[i] < s[i + 1u] || (s[i] == s[i + 1u] && mds_sa_type_s(t, (uint32_t)(i + 1u))));
    }
    mds_sa_buckets(s, n, k, bkt, 1);
    for (uint32_t i = 0u; i < n; i++)
        sa[i] = MDS_SA_EMPTY;
    for (uint32_t i = 1u; i < n; i++) {
        if (mds_sa_is_lms(t, i))
            sa[--bkt[s[i]]] = i;
    }
    mds_sa_induce(s, sa, t, n, k, bkt);

    uint32_t n1 = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        if (sa[i] != MDS_SA_EMPTY && mds_sa_is_lms(t, sa[i]))
            sa[n1++] = sa[i];
    }
    names = (uint32_t*)malloc(sizeof(uint32_t) * n);
    if (!names)
        goto out;
    for (uint32_t i = 0u; i < n; i++)
        names[i] = MDS_SA_EMPTY;

    uint32_t name = 0u;
    uint32_t prev = MDS_SA_EMPTY;
    for (uint32_t i = 0u; i < n1; i++) {
        uint32_t pos = sa[i];
        int diff = 0;
        if (prev == MDS_SA_EMPTY) {
            diff = 1;
        } else {
            for (uint32_t d = 0u;; d++) {
                if (pos + d >= n || prev + d >= n || s[pos + d] != s[prev + d]
                    || mds_sa_type_s(t, pos + d) != mds_sa_type_s(t, prev + d)) {
                    diff = 1;
                    break;
                }
                if (d > 0u && mds_sa_is_lms(t, pos + d))
                    break;
            }
        }
        if (diff) {
            name++;
            prev = pos;
        }
        names[pos] = name - 1u;
    }

    s1 = (uint32_t*)malloc(sizeof(uint32_t) * (n1 + 1u));
    sa1 = (uint32_t*)malloc(sizeof(uint32_t) * (n1 ? n1 : 1u));
    if (!s1 || !sa1)
        goto out;
    for (uint32_t i = 0u, j = 0u; i < n; i++) {
        if (names[i] != MDS_SA_EMPTY)
            s1[j++] = names[i];
    }
    if (name < n1) {
        rc = mds_sa_is(s1, sa1, n1, name);
        if (rc != SA_OK)
            goto out;
    } else {
        for (uint32_t i = 0u; i < n1; i++)
            sa1[s1[i]] = i;
    }
    for (uint32_t i = 1u, j = 0u; i < n; i++) {
        if (mds_sa_is_lms(t, i))
            s1[j++] = i;
    }
    for (uint32_t i = 0u; i < n1; i++)
        sa1[i] = s1[sa1[i]];
    for (uint32_t i = 0u; i < n; i++)
        sa[i] = MDS_SA_EMPTY;
    mds_sa_buckets(s, n, k, bkt, 1);
    for (uint32_t i = n1; i-- > 0u;) {
        uint32_t j = sa1[i];
        sa[--bkt[s[j]]] = j;
    }
    mds_sa_induce(s, sa, t, n, k, bkt);
    rc = SA_OK;
out:
    free(t);
    free(bkt);
    free(names);
    free(s1);
    free(sa1);
    return rc;
}

typedef struct {
    sa_part_rc_t prc;
    const uint32_t* pids;
    uint64_t inv;
    uint32_t epp;
    uint32_t max_parts;
} mds_sa_rcache_t;

static inline void mds_sa_rc_init(mds_sa_rcache_t* rc, sa_store_t* st, const uint32_t* pids,
    uint32_t epp, uint64_t inv, uint32_t max_parts)
{
    sa_part_rc_init(&rc->prc, st);
    rc->pids = pids;
    rc->epp = epp;
    rc->inv = inv;
    rc->max_parts = max_parts;
}

static inline int mds_sa_pin(mds_sa_rcache_t* rc, uint32_t idx, uint32_t* out_off)
{
    if (__builtin_expect(rc->epp == 0u, 0))
        return SA_ERR_CORRUPT;
    uint32_t pi = sa_fastdiv32_q(idx, rc->epp, rc->inv);
    if (__builtin_expect(pi >= rc->max_parts, 0))
        return SA_ERR_CORRUPT;
    int err = sa_part_rc_pin(&rc->prc, rc->pids[pi]);
    if (__builtin_expect(err != SA_OK, 0))
        return err;
    *out_off = idx - pi * rc->epp;
    return SA_OK;
}

static inline void mds_sa_done(mds_sa_rcache_t* rc)
{
    sa_part_rc_done(&rc->prc);
}

static int mds_sa_write_u8_array(sa_store_t* st, const uint32_t* pids, uint32_t epp, const uint8_t* src, uint32_t n)
{
    uint32_t np = n ? ((n + epp - 1u) / epp) : 0u;
    for (uint32_t p = 0u; p < np; p++) {
        uint32_t off = p * epp;
        uint32_t cnt = (off + epp <= n) ? epp : (n - off);
        void* pbase = NULL;
        int rc = sa_part_acquire_rw(st, pids[p], &pbase);
        if (rc != SA_OK)
            return rc;
        mds_sa_init_dpart(st, pids[p], pbase, cnt, MDS_SA_HDR_OFF + cnt);
        memcpy((uint8_t*)pbase + MDS_SA_HDR_OFF, src + off, cnt);
        sa_part_release_rw(st, pids[p], 1);
        rc = sa_part_seal(st, pids[p]);
        if (rc != SA_OK)
            return rc;
    }
    return SA_OK;
}

static int mds_sa_write_u32_array(sa_store_t* st, const uint32_t* pids, uint32_t epp, const uint32_t* src, uint32_t n)
{
    uint32_t np = n ? ((n + epp - 1u) / epp) : 0u;
    for (uint32_t p = 0u; p < np; p++) {
        uint32_t off = p * epp;
        uint32_t cnt = (off + epp <= n) ? epp : (n - off);
        uint32_t bytes = cnt * (uint32_t)sizeof(uint32_t);
        void* pbase = NULL;
        int rc = sa_part_acquire_rw(st, pids[p], &pbase);
        if (rc != SA_OK)
            return rc;
        mds_sa_init_dpart(st, pids[p], pbase, cnt, MDS_SA_HDR_OFF + bytes);
        memcpy((uint8_t*)pbase + MDS_SA_HDR_OFF, src + off, bytes);
        sa_part_release_rw(st, pids[p], 1);
        rc = sa_part_seal(st, pids[p]);
        if (rc != SA_OK)
            return rc;
    }
    return SA_OK;
}

int mds_sa_init(sa_store_t* st, const uint8_t* text, size_t n, int is_string, int build_bucket)
{
    if (!st || n >= (size_t)UINT32_MAX - 1u)
        return SA_ERR_INVALID;
    mds_sa_smeta_t* sm = mds_sa_sm(st);
    if (sm->magic == MDS_SA_MAGIC)
        return SA_OK;
    if (sa_store_is_readonly(st))
        return SA_ERR_RDONLY;

    uint32_t len = (uint32_t)n;
    uint32_t* sa = NULL;
    uint32_t* lcp = NULL;
    uint32_t* u16_at = NULL;
    uint8_t* starts = NULL;
    uint32_t* bkt = NULL;
    uint32_t text_units = len;
    uint32_t bk = 0u;
    uint32_t bkt_len = 0u;
    uint32_t lr_start = 0u;
    uint32_t lr_len = 0u;
    int rc = SA_OK;

    if (len > 0u) {
        sa = (uint32_t*)malloc((size_t)len * sizeof(uint32_t));
        lcp = (uint32_t*)calloc((size_t)len, sizeof(uint32_t));
        uint32_t* s = (uint32_t*)malloc(((size_t)len + 1u) * sizeof(uint32_t));
        uint32_t* tmp = (uint32_t*)malloc(((size_t)len + 1u) * sizeof(uint32_t));
        if (!sa || !lcp || !s || !tmp) {
            free(s);
            free(tmp);
            rc = SA_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0u; i < len; i++)
            s[i] = (uint32_t)text[i] + 1u;
        s[len] = 0u;
        rc = mds_sa_is(s, tmp, len + 1u, 257u);
        if (rc == SA_OK)
            memcpy(sa, tmp + 1u, (size_t)len * sizeof(uint32_t));
        free(s);
        free(tmp);
        if (rc != SA_OK)
            goto out;

        uint32_t* rank = (uint32_t*)malloc((size_t)len * sizeof(uint32_t));
        if (!rank) {
            rc = SA_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0u; i < len; i++)
            rank[sa[i]] = i;
        uint32_t h = 0u;
        for (uint32_t i = 0u; i < len; i++) {
            if (rank[i] == 0u) {
                lcp[0] = 0u;
                h = 0u;
                continue;
            }
            uint32_t j = sa[rank[i] - 1u];
            while (i + h < len && j + h < len && text[i + h] == text[j + h])
                h++;
            lcp[rank[i]] = h;
            if (h > 0u)
                h--;
        }
        free(rank);

        if (is_string) {
            u16_at = (uint32_t*)malloc(((size_t)len + 1u) * sizeof(uint32_t));
            starts = (uint8_t*)malloc((size_t)len + 1u);
            if (!u16_at || !starts) {
                rc = SA_ERR_OOM;
                goto out;
            }
            uint32_t u = 0u;
            for (uint32_t i = 0u; i < len;) {
                uint8_t c = text[i];
                uint32_t l = c < 0x80u ? 1u : c < 0xE0u ? 2u : c < 0xF0u ? 3u : 4u;
                for (uint32_t j = 0u; j < l && i + j < len; j++) {
                    u16_at[i + j] = u;
                    starts[i + j] = (j == 0u) ? 1u : 0u;
                }
                i += l;
                u += (l == 4u) ? 2u : 1u;
            }
            u16_at[len] = u;
            starts[len] = 1u;
            text_units = u;

            uint32_t run_min = UINT32_MAX;
            for (uint32_t i = 0u; i < len; i++) {
                if (lcp[i] < run_min)
                    run_min = lcp[i];
                if (!starts[sa[i]])
                    continue;
                if (i > 0u && run_min > 0u && run_min < UINT32_MAX) {
                    uint32_t pos = sa[i];
                    uint32_t ulen = u16_at[pos + run_min] - u16_at[pos];
                    if (ulen > lr_len) {
                        lr_len = ulen;
                        lr_start = u16_at[pos];
                    }
                }
                run_min = UINT32_MAX;
            }
        } else {
            for (uint32_t i = 1u; i < len; i++) {
                if (lcp[i] > lr_len) {
                    lr_len = lcp[i];
                    lr_start = sa[i];
                }
            }
        }

        // Meta-resident adaptive 1B/2B prefix bucket table directly in idx.mds (0 data part acquire!)
        if (build_bucket && len >= 512u) {
            bk = (len >= 16384u) ? 2u : 1u;
            uint32_t nb = (bk == 2u) ? 65536u : 256u;
            bkt_len = nb + 1u;
            bkt = (uint32_t*)malloc((size_t)bkt_len * sizeof(uint32_t));
            if (!bkt) {
                rc = SA_ERR_OOM;
                goto out;
            }
            uint32_t j = 0u;
            for (uint32_t key = 0u; key < nb; key++) {
                while (j < len) {
                    uint32_t p = sa[j];
                    uint32_t v = (bk == 1u)
                        ? text[p]
                        : (((uint32_t)text[p] << 8) | (p + 1u < len ? text[p + 1u] : 0u));
                    if (v >= key)
                        break;
                    j++;
                }
                bkt[key] = j;
            }
            bkt[nb] = len;
        }
    }

    uint32_t u8_epp = mds_sa_expected_u8_epp(st);
    uint32_t u32_epp = mds_sa_expected_u32_epp(st);
    if (u8_epp == 0u || u32_epp == 0u) {
        rc = SA_ERR_INVALID;
        goto out;
    }
    uint64_t tp64 = len ? (((uint64_t)len + u8_epp - 1u) / u8_epp) : 0u;
    uint64_t sp64 = len ? (((uint64_t)len + u32_epp - 1u) / u32_epp) : 0u;
    uint64_t u16p64 = (len && is_string) ? (((uint64_t)len + 1u + u32_epp - 1u) / u32_epp) : 0u;
    uint64_t stp64 = (len && is_string) ? (((uint64_t)len + 1u + u8_epp - 1u) / u8_epp) : 0u;
    uint64_t tot64 = tp64 + sp64 + sp64 + u16p64 + stp64;
    if (tot64 > (1u << 24)) {
        rc = SA_ERR_FULL;
        goto out;
    }
    uint32_t text_parts = (uint32_t)tp64;
    uint32_t sa_parts = (uint32_t)sp64;
    uint32_t lcp_parts = sa_parts;
    uint32_t u16_parts = (uint32_t)u16p64;
    uint32_t starts_parts = (uint32_t)stp64;
    uint32_t total_parts = (uint32_t)tot64;

    uint32_t* alloc_pids = total_parts ? (uint32_t*)calloc((size_t)total_parts, sizeof(uint32_t)) : NULL;
    if (total_parts && !alloc_pids) {
        rc = SA_ERR_OOM;
        goto out;
    }
    uint32_t alloc_cnt = 0u;
    for (uint32_t i = 0u; i < total_parts; i++) {
        uint32_t pid = SA_INVALID_ID;
        rc = sa_part_alloc(st, SA_PART_ACTIVE, &pid);
        if (rc != SA_OK) {
            for (uint32_t k = 0u; k < alloc_cnt; k++)
                (void)sa_part_free(st, alloc_pids[k]);
            free(alloc_pids);
            goto out;
        }
        alloc_pids[alloc_cnt++] = pid;
    }

    size_t rbytes = sizeof(mds_sa_rt_hdr_t) + ((size_t)total_parts + (size_t)bkt_len) * sizeof(uint32_t);
    rc = sa_store_routing_resize(st, rbytes);
    if (rc != SA_OK) {
        for (uint32_t k = 0u; k < alloc_cnt; k++)
            (void)sa_part_free(st, alloc_pids[k]);
        free(alloc_pids);
        goto out;
    }
    void* rbase = sa_store_routing_ptr(st, NULL);
    memset(rbase, 0, rbytes);
    mds_sa_rt_hdr_t* rh = (mds_sa_rt_hdr_t*)rbase;
    rh->magic = MDS_SA_RT_MAGIC;
    rh->total_parts = total_parts;
    rh->bk = bk;
    rh->bkt_len = bkt_len;

    uint32_t* all = (uint32_t*)(void*)((uint8_t*)rbase + sizeof(mds_sa_rt_hdr_t));
    if (total_parts > 0u && alloc_pids)
        memcpy(all, alloc_pids, (size_t)total_parts * sizeof(uint32_t));
    if (bkt_len > 0u && bkt)
        memcpy(all + total_parts, bkt, (size_t)bkt_len * sizeof(uint32_t));
    sa_store_mark_routing_dirty(st, 0u, rbytes);

    if (alloc_pids && total_parts > 0u) {
        uint32_t off = 0u;
        if (text_parts)
            rc = mds_sa_write_u8_array(st, alloc_pids + off, u8_epp, text, len);
        off += text_parts;
        if (rc == SA_OK && sa_parts)
            rc = mds_sa_write_u32_array(st, alloc_pids + off, u32_epp, sa, len);
        off += sa_parts;
        if (rc == SA_OK && lcp_parts)
            rc = mds_sa_write_u32_array(st, alloc_pids + off, u32_epp, lcp, len);
        off += lcp_parts;
        if (rc == SA_OK && u16_parts)
            rc = mds_sa_write_u32_array(st, alloc_pids + off, u32_epp, u16_at, len + 1u);
        off += u16_parts;
        if (rc == SA_OK && starts_parts)
            rc = mds_sa_write_u8_array(st, alloc_pids + off, u8_epp, starts, len + 1u);
    }
    if (rc != SA_OK) {
        for (uint32_t k = 0u; k < alloc_cnt; k++)
            (void)sa_part_free(st, alloc_pids[k]);
        free(alloc_pids);
        goto out;
    }
    free(alloc_pids);

    sm = mds_sa_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_SA_MAGIC;
    sm->byte_len = len;
    sm->text_units = text_units;
    sm->is_string = is_string ? 1u : 0u;
    sm->bk = bk;
    sm->text_parts = text_parts;
    sm->sa_parts = sa_parts;
    sm->lcp_parts = lcp_parts;
    sm->u16_parts = u16_parts;
    sm->starts_parts = starts_parts;
    sm->bkt_len = bkt_len;
    sm->u32_epp = u32_epp;
    sm->u8_epp = u8_epp;
    sm->lr_start = lr_start;
    sm->lr_len = lr_len;
    sm->u8_inv = sa_fastdiv32_inv(u8_epp);
    sm->u32_inv = sa_fastdiv32_inv(u32_epp);
    sa_store_set_sequential(st, 1);
    sa_store_mark_meta_dirty(st);

out:
    free(sa);
    free(lcp);
    free(u16_at);
    free(starts);
    free(bkt);
    return rc;
}

int mds_sa_validate_open(sa_store_t* st)
{
    if (!st)
        return SA_ERR_CORRUPT;
    const mds_sa_smeta_t* sm = mds_sa_sm_const(st);
    uint32_t exp_u8 = mds_sa_expected_u8_epp(st);
    uint32_t exp_u32 = mds_sa_expected_u32_epp(st);
    if (sm->magic != MDS_SA_MAGIC || sm->is_string > 1u || sm->bk > 2u || exp_u8 == 0u || exp_u32 == 0u
        || sm->u8_epp != exp_u8 || sm->u32_epp != exp_u32
        || sm->u8_inv != sa_fastdiv32_inv(exp_u8) || sm->u32_inv != sa_fastdiv32_inv(exp_u32)
        || sm->byte_len >= UINT32_MAX - 1u)
        return SA_ERR_CORRUPT;
    uint64_t len64 = sm->byte_len;
    uint64_t exp_tp = len64 ? ((len64 + exp_u8 - 1u) / exp_u8) : 0u;
    uint64_t exp_sp = len64 ? ((len64 + exp_u32 - 1u) / exp_u32) : 0u;
    uint64_t exp_u16 = (len64 && sm->is_string) ? (((len64 + 1u) + exp_u32 - 1u) / exp_u32) : 0u;
    uint64_t exp_st = (len64 && sm->is_string) ? (((len64 + 1u) + exp_u8 - 1u) / exp_u8) : 0u;
    uint32_t exp_blen = (sm->bk == 0u) ? 0u : ((sm->bk == 1u) ? 257u : 65537u);
    uint64_t tot64 = exp_tp + exp_sp + exp_sp + exp_u16 + exp_st;
    if (tot64 > (1u << 24) || sm->text_parts != exp_tp || sm->sa_parts != exp_sp || sm->lcp_parts != exp_sp
        || sm->u16_parts != exp_u16 || sm->starts_parts != exp_st || sm->bkt_len != exp_blen)
        return SA_ERR_CORRUPT;
    uint32_t tot = (uint32_t)tot64;

    mds_sa_rt_t rt;
    if (mds_sa_rt_get(st, &rt) != SA_OK)
        return SA_ERR_CORRUPT;
    if (rt.hdr->total_parts != tot || rt.hdr->bk != sm->bk || rt.hdr->bkt_len != sm->bkt_len)
        return SA_ERR_CORRUPT;
    if (sm->bkt_len > 0u) {
        if (rt.bkt[0] > sm->byte_len || rt.bkt[sm->bkt_len - 1u] != sm->byte_len)
            return SA_ERR_CORRUPT;
        for (uint32_t i = 0u; i + 1u < sm->bkt_len; i++) {
            if (rt.bkt[i] > rt.bkt[i + 1u])
                return SA_ERR_CORRUPT;
        }
    }

    uint32_t pcnt = sa_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return SA_ERR_OOM;
    for (uint32_t i = 0u; i < tot; i++) {
        uint32_t pid = rt.pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return SA_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const sa_part_entry_t* pe = sa_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & SA_PART_FREE) != 0u) {
            free(seen);
            return SA_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = sa_part_acquire_ro(st, pid, &pbase);
        if (rc != SA_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_sa_dpart_valid(st, pid, pbase);
        sa_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return SA_ERR_CORRUPT;
        }
    }
    free(seen);
    return SA_OK;
}

static int mds_sa_cmp_prefix(mds_sa_rcache_t* trc, uint32_t byte_len, uint32_t pos, const uint8_t* pat, size_t m, int* out_cmp)
{
    if (__builtin_expect(pos > byte_len, 0))
        return SA_ERR_CORRUPT;
    uint32_t avail = byte_len - pos;
    size_t len = avail < m ? avail : m;
    uint32_t epp = trc->epp;
    size_t done = 0u;
    while (done < len) {
        uint32_t cur = pos + (uint32_t)done;
        uint32_t off = 0u;
        int rc = mds_sa_pin(trc, cur, &off);
        if (rc != SA_OK)
            return rc;
        uint32_t chunk = epp - off;
        if ((size_t)chunk > len - done)
            chunk = (uint32_t)(len - done);
        int c = memcmp(mds_sa_u8_ptr(trc->prc.base) + off, pat + done, chunk);
        if (c != 0) {
            *out_cmp = c;
            return SA_OK;
        }
        done += chunk;
    }
    *out_cmp = (avail < m) ? -1 : 0;
    return SA_OK;
}

static int mds_sa_count_core(const mds_sa_smeta_t* sm, const mds_sa_rt_t* rt, mds_sa_rcache_t* trc,
    mds_sa_rcache_t* src, const uint8_t* pat, size_t m, uint32_t* out_count, uint32_t* out_first)
{
    *out_count = 0u;
    if (out_first)
        *out_first = 0u;
    if (sm->byte_len == 0u || m == 0u)
        return SA_OK;
    if (!pat)
        return SA_ERR_INVALID;

    uint32_t lo = 0u;
    uint32_t hi = sm->byte_len;
    uint32_t end = sm->byte_len;

    // O(1) direct meta-resident 1B/2B bucket narrowing in idx.mds (0 data partition acquire!)
    if (sm->bkt_len > 0u && sm->bk >= 1u && sm->bk <= 2u && m >= sm->bk) {
        uint32_t key = (sm->bk == 1u) ? pat[0] : (((uint32_t)pat[0] << 8) | pat[1]);
        if (key + 1u >= rt->hdr->bkt_len)
            return SA_ERR_CORRUPT;
        lo = rt->bkt[key];
        hi = end = rt->bkt[key + 1u];
        if (lo > end || end > sm->byte_len)
            return SA_ERR_CORRUPT;
        if (lo == end) {
            if (out_first)
                *out_first = lo;
            return SA_OK;
        }
        if (m == sm->bk && (sm->bk == 1u || pat[1] != 0u)) {
            if (out_first)
                *out_first = lo;
            *out_count = end - lo;
            return SA_OK;
        }
    }

    int rc = SA_OK;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t soff = 0u;
        rc = mds_sa_pin(src, mid, &soff);
        if (rc != SA_OK)
            return rc;
        uint32_t pos = mds_sa_u32_ptr(src->prc.base)[soff];
        int cmp = 0;
        rc = mds_sa_cmp_prefix(trc, sm->byte_len, pos, pat, m, &cmp);
        if (rc != SA_OK)
            return rc;
        if (cmp < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    uint32_t start = lo;
    hi = end;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t soff = 0u;
        rc = mds_sa_pin(src, mid, &soff);
        if (rc != SA_OK)
            return rc;
        uint32_t pos = mds_sa_u32_ptr(src->prc.base)[soff];
        int cmp = 0;
        rc = mds_sa_cmp_prefix(trc, sm->byte_len, pos, pat, m, &cmp);
        if (rc != SA_OK)
            return rc;
        if (cmp <= 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    if (out_first)
        *out_first = start;
    *out_count = lo - start;
    return SA_OK;
}

int mds_sa_count(sa_store_t* st, const uint8_t* pat, size_t m, uint32_t* out_count, uint32_t* out_first)
{
    if (!st || !out_count || (!pat && m > 0u))
        return SA_ERR_INVALID;
    *out_count = 0u;
    if (out_first)
        *out_first = 0u;
    const mds_sa_smeta_t* sm = mds_sa_sm_const(st);
    if (sm->byte_len == 0u || m == 0u)
        return SA_OK;

    mds_sa_rt_t rt;
    int rc = mds_sa_rt_get(st, &rt);
    if (rc != SA_OK)
        return rc;

    const uint32_t* text_pids = rt.pids;
    const uint32_t* sa_pids = rt.pids + sm->text_parts;
    mds_sa_rcache_t trc;
    mds_sa_rcache_t src;
    mds_sa_rc_init(&trc, st, text_pids, sm->u8_epp, sm->u8_inv, sm->text_parts);
    mds_sa_rc_init(&src, st, sa_pids, sm->u32_epp, sm->u32_inv, sm->sa_parts);
    rc = mds_sa_count_core(sm, &rt, &trc, &src, pat, m, out_count, out_first);
    mds_sa_done(&trc);
    mds_sa_done(&src);
    return rc;
}

int mds_sa_count_many(sa_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    size_t n, uint32_t* out_counts)
{
    if (!st || (n > 0u && (!offs || !lens || !out_counts)))
        return SA_ERR_INVALID;
    if (n == 0u)
        return SA_OK;
    const mds_sa_smeta_t* sm = mds_sa_sm_const(st);
    if (sm->byte_len == 0u) {
        memset(out_counts, 0, n * sizeof(uint32_t));
        return SA_OK;
    }

    mds_sa_rt_t rt;
    int rc = mds_sa_rt_get(st, &rt);
    if (rc != SA_OK)
        return rc;

    const uint32_t* text_pids = rt.pids;
    const uint32_t* sa_pids = rt.pids + sm->text_parts;
    mds_sa_rcache_t trc;
    mds_sa_rcache_t src;
    mds_sa_rc_init(&trc, st, text_pids, sm->u8_epp, sm->u8_inv, sm->text_parts);
    mds_sa_rc_init(&src, st, sa_pids, sm->u32_epp, sm->u32_inv, sm->sa_parts);
    for (size_t i = 0u; i < n; i++) {
        uint32_t c = 0u;
        uint32_t plen = lens[i];
        if (plen > 0u && !data) {
            rc = SA_ERR_INVALID;
            break;
        }
        rc = mds_sa_count_core(sm, &rt, &trc, &src, plen > 0u ? (data + offs[i]) : NULL, plen, &c, NULL);
        if (rc != SA_OK)
            break;
        out_counts[i] = c;
    }
    mds_sa_done(&trc);
    mds_sa_done(&src);
    return rc;
}

static int mds_u32_cmp(const void* a, const void* b)
{
    uint32_t x = *(const uint32_t*)a;
    uint32_t y = *(const uint32_t*)b;
    return (x > y) - (x < y);
}

int mds_sa_find(sa_store_t* st, const uint8_t* pat, size_t m, uint32_t** out_pos, uint32_t* out_count)
{
    if (!st || !out_pos || !out_count)
        return SA_ERR_INVALID;
    *out_pos = NULL;
    *out_count = 0u;
    uint32_t first = 0u, cnt = 0u;
    int rc = mds_sa_count(st, pat, m, &cnt, &first);
    if (rc != SA_OK || cnt == 0u)
        return rc;

    const mds_sa_smeta_t* sm = mds_sa_sm_const(st);
    mds_sa_rt_t rt;
    rc = mds_sa_rt_get(st, &rt);
    if (rc != SA_OK)
        return rc;
    const uint32_t* sa_pids = rt.pids + sm->text_parts;
    const uint32_t* u16_pids = sa_pids + sm->sa_parts + sm->lcp_parts;

    uint32_t* res = (uint32_t*)malloc((size_t)cnt * sizeof(uint32_t));
    if (!res)
        return SA_ERR_OOM;

    mds_sa_rcache_t src;
    mds_sa_rcache_t urc;
    mds_sa_rc_init(&src, st, sa_pids, sm->u32_epp, sm->u32_inv, sm->sa_parts);
    mds_sa_rc_init(&urc, st, u16_pids, sm->u32_epp, sm->u32_inv, sm->u16_parts);
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t soff = 0u;
        rc = mds_sa_pin(&src, first + i, &soff);
        if (rc != SA_OK)
            break;
        uint32_t bpos = mds_sa_u32_ptr(src.prc.base)[soff];
        if (bpos >= sm->byte_len) {
            rc = SA_ERR_CORRUPT;
            break;
        }
        if (sm->is_string) {
            uint32_t uoff = 0u;
            rc = mds_sa_pin(&urc, bpos, &uoff);
            if (rc != SA_OK)
                break;
            res[i] = mds_sa_u32_ptr(urc.prc.base)[uoff];
        } else {
            res[i] = bpos;
        }
    }
    mds_sa_done(&src);
    mds_sa_done(&urc);
    if (rc != SA_OK) {
        free(res);
        return rc;
    }
    qsort(res, cnt, sizeof(uint32_t), mds_u32_cmp);
    *out_pos = res;
    *out_count = cnt;
    return SA_OK;
}

int mds_sa_array(sa_store_t* st, int want_lcp, uint32_t** out_arr, uint32_t* out_len)
{
    if (!st || !out_arr || !out_len)
        return SA_ERR_INVALID;
    *out_arr = NULL;
    *out_len = 0u;
    const mds_sa_smeta_t* sm = mds_sa_sm_const(st);
    uint32_t n = sm->byte_len;
    if (n == 0u)
        return SA_OK;

    mds_sa_rt_t rt;
    int rc = mds_sa_rt_get(st, &rt);
    if (rc != SA_OK)
        return rc;

    uint32_t* out = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    if (!out)
        return SA_ERR_OOM;

    const uint32_t* sa_pids = rt.pids + sm->text_parts;
    const uint32_t* lcp_pids = sa_pids + sm->sa_parts;
    const uint32_t* u16_pids = lcp_pids + sm->lcp_parts;
    const uint32_t* st_pids = u16_pids + sm->u16_parts;

    mds_sa_rcache_t src, lrc, urc, strc;
    mds_sa_rc_init(&src, st, sa_pids, sm->u32_epp, sm->u32_inv, sm->sa_parts);
    mds_sa_rc_init(&lrc, st, lcp_pids, sm->u32_epp, sm->u32_inv, sm->lcp_parts);
    mds_sa_rc_init(&urc, st, u16_pids, sm->u32_epp, sm->u32_inv, sm->u16_parts);
    mds_sa_rc_init(&strc, st, st_pids, sm->u8_epp, sm->u8_inv, sm->starts_parts);

    uint32_t k = 0u;
    uint32_t run_min = UINT32_MAX;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t soff = 0u;
        rc = mds_sa_pin(&src, i, &soff);
        if (rc != SA_OK)
            break;
        uint32_t pos = mds_sa_u32_ptr(src.prc.base)[soff];
        if (pos >= n) {
            rc = SA_ERR_CORRUPT;
            break;
        }
        if (want_lcp) {
            uint32_t loff = 0u;
            rc = mds_sa_pin(&lrc, i, &loff);
            if (rc != SA_OK)
                break;
            uint32_t lv = mds_sa_u32_ptr(lrc.prc.base)[loff];
            if (lv < run_min)
                run_min = lv;
        }
        if (sm->is_string) {
            uint32_t st_off = 0u;
            rc = mds_sa_pin(&strc, pos, &st_off);
            if (rc != SA_OK)
                break;
            if (mds_sa_u8_ptr(strc.prc.base)[st_off] == 0u)
                continue;
            if (want_lcp) {
                if (run_min > n || pos > n - run_min) {
                    rc = SA_ERR_CORRUPT;
                    break;
                }
                uint32_t uoff = 0u;
                rc = mds_sa_pin(&urc, pos, &uoff);
                if (rc != SA_OK)
                    break;
                uint32_t u0 = mds_sa_u32_ptr(urc.prc.base)[uoff];
                rc = mds_sa_pin(&urc, pos + run_min, &uoff);
                if (rc != SA_OK)
                    break;
                uint32_t u1 = mds_sa_u32_ptr(urc.prc.base)[uoff];
                out[k++] = u1 - u0;
                run_min = UINT32_MAX;
            } else {
                uint32_t uoff = 0u;
                rc = mds_sa_pin(&urc, pos, &uoff);
                if (rc != SA_OK)
                    break;
                out[k++] = mds_sa_u32_ptr(urc.prc.base)[uoff];
            }
        } else {
            out[k++] = want_lcp ? run_min : pos;
            run_min = UINT32_MAX;
        }
    }

    mds_sa_done(&src);
    mds_sa_done(&lrc);
    mds_sa_done(&urc);
    mds_sa_done(&strc);
    if (rc != SA_OK) {
        free(out);
        return rc;
    }
    *out_arr = out;
    *out_len = k;
    return SA_OK;
}

int mds_sa_longest_repeat(sa_store_t* st, uint32_t* out_start, uint32_t* out_len, int* out_found)
{
    if (!st || !out_start || !out_len || !out_found)
        return SA_ERR_INVALID;
    const mds_sa_smeta_t* sm = mds_sa_sm_const(st);
    if (sm->lr_len == 0u) {
        *out_found = 0;
        *out_start = 0u;
        *out_len = 0u;
        return SA_OK;
    }
    *out_found = 1;
    *out_start = sm->lr_start;
    *out_len = sm->lr_len;
    return SA_OK;
}
