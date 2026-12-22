#include "mds-suffix.h"

#include <stdlib.h>

#define MDS_SA_EMPTY UINT32_MAX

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
    for (uint32_t i = 0; i < n; i++)
        bkt[s[i]]++;
    for (uint32_t i = 0; i < k; i++) {
        sum += bkt[i];
        bkt[i] = end ? sum : (sum - bkt[i]);
    }
}

static void mds_sa_induce(const uint32_t* s, uint32_t* sa, const uint8_t* t, uint32_t n, uint32_t k, uint32_t* bkt)
{
    mds_sa_buckets(s, n, k, bkt, 0);
    for (uint32_t i = 0; i < n; i++) {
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
    int rc = MDS_ERR_OOM;
    if (!t || !bkt)
        goto out;
    if (n == 0u) {
        rc = MDS_OK;
        goto out;
    }
    if (n == 1u) {
        sa[0] = 0u;
        rc = MDS_OK;
        goto out;
    }
    mds_sa_set_type(t, n - 1u, 1);
    for (size_t idx = (size_t)n - 1u; idx > 0u; idx--) {
        size_t i = idx - 1u;
        mds_sa_set_type(t, (uint32_t)i, s[i] < s[i + 1u] || (s[i] == s[i + 1u] && mds_sa_type_s(t, (uint32_t)(i + 1u))));
    }
    mds_sa_buckets(s, n, k, bkt, 1);
    for (uint32_t i = 0; i < n; i++)
        sa[i] = MDS_SA_EMPTY;
    for (uint32_t i = 1u; i < n; i++) {
        if (mds_sa_is_lms(t, i))
            sa[--bkt[s[i]]] = i;
    }
    mds_sa_induce(s, sa, t, n, k, bkt);

    uint32_t n1 = 0u;
    for (uint32_t i = 0; i < n; i++) {
        if (sa[i] != MDS_SA_EMPTY && mds_sa_is_lms(t, sa[i]))
            sa[n1++] = sa[i];
    }
    names = (uint32_t*)malloc(sizeof(uint32_t) * n);
    if (!names)
        goto out;
    for (uint32_t i = 0; i < n; i++)
        names[i] = MDS_SA_EMPTY;

    uint32_t name = 0u;
    uint32_t prev = MDS_SA_EMPTY;
    for (uint32_t i = 0; i < n1; i++) {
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
    for (uint32_t i = 0, j = 0; i < n; i++) {
        if (names[i] != MDS_SA_EMPTY)
            s1[j++] = names[i];
    }
    if (name < n1) {
        rc = mds_sa_is(s1, sa1, n1, name);
        if (rc != MDS_OK)
            goto out;
    } else {
        for (uint32_t i = 0; i < n1; i++)
            sa1[s1[i]] = i;
    }
    for (uint32_t i = 1u, j = 0u; i < n; i++) {
        if (mds_sa_is_lms(t, i))
            s1[j++] = i;
    }
    for (uint32_t i = 0; i < n1; i++)
        sa1[i] = s1[sa1[i]];
    for (uint32_t i = 0; i < n; i++)
        sa[i] = MDS_SA_EMPTY;
    mds_sa_buckets(s, n, k, bkt, 1);
    for (uint32_t i = n1; i-- > 0u;) {
        uint32_t j = sa1[i];
        sa[--bkt[s[j]]] = j;
    }
    mds_sa_induce(s, sa, t, n, k, bkt);
    rc = MDS_OK;
out:
    free(t);
    free(bkt);
    free(names);
    free(s1);
    free(sa1);
    return rc;
}

typedef struct {
    mds_part_rc_t prc;
    const uint32_t* pids;
    uint32_t shift;
    uint32_t mask;
    uint32_t max_parts;
} mds_sa_rcache_t;

static inline void mds_sa_rc_init(mds_sa_rcache_t* rc, mds_store_t* st, const uint32_t* pids,
    uint32_t shift, uint32_t max_parts)
{
    mds_part_rc_init(&rc->prc, st);
    rc->pids = pids;
    rc->shift = shift;
    rc->mask = (1u << shift) - 1u;
    rc->max_parts = max_parts;
}

static inline int mds_sa_pin(mds_sa_rcache_t* rc, uint32_t idx, uint32_t* out_off)
{
    uint32_t pi = idx >> rc->shift;
    if (__builtin_expect(pi >= rc->max_parts, 0))
        return MDS_ERR_CORRUPT;
    int err = mds_part_rc_pin(&rc->prc, rc->pids[pi]);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    *out_off = idx & rc->mask;
    return MDS_OK;
}

static inline void mds_sa_done(mds_sa_rcache_t* rc)
{
    mds_part_rc_done(&rc->prc);
}

static int mds_sa_write_u8_array(mds_store_t* st, const uint32_t* pids, uint32_t epp, const uint8_t* src, uint32_t n)
{
    uint32_t np = n ? ((n + epp - 1u) / epp) : 0u;
    for (uint32_t p = 0; p < np; p++) {
        uint32_t off = p * epp;
        uint32_t cnt = (off + epp <= n) ? epp : (n - off);
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        memcpy(pbase, src + off, cnt);
        mds_part_release_rw(st, pids[p], 1);
    }
    return MDS_OK;
}

static int mds_sa_write_u32_array(mds_store_t* st, const uint32_t* pids, uint32_t epp, const uint32_t* src, uint32_t n)
{
    uint32_t np = n ? ((n + epp - 1u) / epp) : 0u;
    for (uint32_t p = 0; p < np; p++) {
        uint32_t off = p * epp;
        uint32_t cnt = (off + epp <= n) ? epp : (n - off);
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        memcpy(pbase, src + off, (size_t)cnt * sizeof(uint32_t));
        mds_part_release_rw(st, pids[p], 1);
    }
    return MDS_OK;
}

static const uint32_t* mds_sa_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

int mds_sa_init(mds_store_t* st, const uint8_t* text, size_t n, int is_string, int build_bucket)
{
    if (!st || n >= (size_t)UINT32_MAX - 1u)
        return MDS_ERR_INVALID;
    mds_sa_smeta_t* sm = (mds_sa_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_SA_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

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
    int rc = MDS_OK;

    if (len > 0u) {
        sa = (uint32_t*)malloc((size_t)len * sizeof(uint32_t));
        lcp = (uint32_t*)calloc((size_t)len, sizeof(uint32_t));
        uint32_t* s = (uint32_t*)malloc(((size_t)len + 1u) * sizeof(uint32_t));
        uint32_t* tmp = (uint32_t*)malloc(((size_t)len + 1u) * sizeof(uint32_t));
        if (!sa || !lcp || !s || !tmp) {
            free(s);
            free(tmp);
            rc = MDS_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0; i < len; i++)
            s[i] = (uint32_t)text[i] + 1u;
        s[len] = 0u;
        rc = mds_sa_is(s, tmp, len + 1u, 257u);
        if (rc == MDS_OK)
            memcpy(sa, tmp + 1u, (size_t)len * sizeof(uint32_t));
        free(s);
        free(tmp);
        if (rc != MDS_OK)
            goto out;

        // Kasai's O(n) LCP construction
        uint32_t* rank = (uint32_t*)malloc((size_t)len * sizeof(uint32_t));
        if (!rank) {
            rc = MDS_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0; i < len; i++)
            rank[sa[i]] = i;
        uint32_t h = 0u;
        for (uint32_t i = 0; i < len; i++) {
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
                rc = MDS_ERR_OOM;
                goto out;
            }
            uint32_t u = 0u;
            for (uint32_t i = 0; i < len;) {
                uint8_t c = text[i];
                uint32_t l = c < 0x80u ? 1u : c < 0xE0u ? 2u : c < 0xF0u ? 3u : 4u;
                for (uint32_t j = 0; j < l && i + j < len; j++) {
                    u16_at[i + j] = u;
                    starts[i + j] = (j == 0u) ? 1u : 0u;
                }
                i += l;
                u += (l == 4u) ? 2u : 1u;
            }
            u16_at[len] = u;
            starts[len] = 1u;
            text_units = u;

            // Compute longestRepeat in UTF-16 units over valid UTF-8 start positions
            uint32_t run_min = UINT32_MAX;
            for (uint32_t i = 0; i < len; i++) {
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

        // Always build bucket table for texts >= 1024 bytes when requested (or >= 1024 for disk speedup)
        if (build_bucket && len >= 1024u) {
            bk = (len >= (1u << 18)) ? 2u : 1u;
            uint32_t nb = (bk == 2u) ? 65536u : 256u;
            bkt_len = nb + 1u;
            bkt = (uint32_t*)malloc((size_t)bkt_len * sizeof(uint32_t));
            if (!bkt) {
                rc = MDS_ERR_OOM;
                goto out;
            }
            uint32_t j = 0u;
            for (uint32_t key = 0; key < nb; key++) {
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

    uint32_t psize = mds_store_part_size(st);
    uint32_t u32_epp = psize / 4u;
    uint32_t u8_epp = psize;
    uint32_t text_parts = len ? ((len + u8_epp - 1u) / u8_epp) : 0u;
    uint32_t sa_parts = len ? ((len + u32_epp - 1u) / u32_epp) : 0u;
    uint32_t lcp_parts = sa_parts;
    uint32_t u16_parts = (len && is_string) ? (((len + 1u) + u32_epp - 1u) / u32_epp) : 0u;
    uint32_t starts_parts = (len && is_string) ? (((len + 1u) + u8_epp - 1u) / u8_epp) : 0u;
    uint32_t bkt_parts = bkt_len ? ((bkt_len + u32_epp - 1u) / u32_epp) : 0u;
    uint32_t total_parts = text_parts + sa_parts + lcp_parts + u16_parts + starts_parts + bkt_parts;

    rc = mds_store_routing_resize(st, (size_t)total_parts * sizeof(uint32_t));
    if (rc != MDS_OK)
        goto out;
    for (uint32_t i = 0; i < total_parts; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            goto out;
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[i] = pid;
    }

    const uint32_t* all = mds_sa_pids(st);
    uint32_t off = 0u;
    if (text_parts)
        rc = mds_sa_write_u8_array(st, all + off, u8_epp, text, len);
    off += text_parts;
    if (rc == MDS_OK && sa_parts)
        rc = mds_sa_write_u32_array(st, all + off, u32_epp, sa, len);
    off += sa_parts;
    if (rc == MDS_OK && lcp_parts)
        rc = mds_sa_write_u32_array(st, all + off, u32_epp, lcp, len);
    off += lcp_parts;
    if (rc == MDS_OK && u16_parts)
        rc = mds_sa_write_u32_array(st, all + off, u32_epp, u16_at, len + 1u);
    off += u16_parts;
    if (rc == MDS_OK && starts_parts)
        rc = mds_sa_write_u8_array(st, all + off, u8_epp, starts, len + 1u);
    off += starts_parts;
    if (rc == MDS_OK && bkt_parts)
        rc = mds_sa_write_u32_array(st, all + off, u32_epp, bkt, bkt_len);
    if (rc != MDS_OK)
        goto out;

    sm = (mds_sa_smeta_t*)mds_store_smeta(st);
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
    sm->bkt_parts = bkt_parts;
    sm->u32_epp = u32_epp;
    sm->u8_epp = u8_epp;
    sm->lr_start = lr_start;
    sm->lr_len = lr_len;
    mds_store_set_sequential(st, 1);
    mds_store_mark_meta_dirty(st);

out:
    free(sa);
    free(lcp);
    free(u16_at);
    free(starts);
    free(bkt);
    return rc;
}

static int mds_sa_cmp_prefix(mds_sa_rcache_t* trc, uint32_t byte_len, uint32_t pos, const uint8_t* pat, size_t m, int* out_cmp)
{
    if (__builtin_expect(pos > byte_len, 0))
        return MDS_ERR_CORRUPT;
    uint32_t avail = byte_len - pos;
    size_t len = avail < m ? avail : m;
    uint32_t psize = 1u << trc->shift;
    size_t done = 0u;
    while (done < len) {
        uint32_t cur = pos + (uint32_t)done;
        uint32_t off = 0u;
        int rc = mds_sa_pin(trc, cur, &off);
        if (rc != MDS_OK)
            return rc;
        uint32_t chunk = psize - off;
        if ((size_t)chunk > len - done)
            chunk = (uint32_t)(len - done);
        int c = memcmp(((const uint8_t*)trc->prc.base) + off, pat + done, chunk);
        if (c != 0) {
            *out_cmp = c;
            return MDS_OK;
        }
        done += chunk;
    }
    *out_cmp = (avail < m) ? -1 : 0;
    return MDS_OK;
}

int mds_sa_count(mds_store_t* st, const uint8_t* pat, size_t m, uint32_t* out_count, uint32_t* out_first)
{
    if (!st || !out_count)
        return MDS_ERR_INVALID;
    *out_count = 0u;
    if (out_first)
        *out_first = 0u;
    const mds_sa_smeta_t* sm = (const mds_sa_smeta_t*)mds_store_smeta_const(st);
    if (sm->byte_len == 0u || m == 0u)
        return MDS_OK;

    const uint32_t* all = mds_sa_pids(st);
    const uint32_t* text_pids = all;
    const uint32_t* sa_pids = all + sm->text_parts;
    uint32_t u8_sh = mds_store_part_shift(st);
    uint32_t u32_sh = u8_sh - 2u;
    uint32_t lo = 0u;
    uint32_t hi = sm->byte_len;
    uint32_t end = sm->byte_len;

    if (sm->bkt_parts > 0u && sm->bk >= 1u && sm->bk <= 2u && m >= sm->bk) {
        const uint32_t* bkt_pids = all + sm->text_parts + sm->sa_parts + sm->lcp_parts + sm->u16_parts + sm->starts_parts;
        mds_sa_rcache_t brc;
        mds_sa_rc_init(&brc, st, bkt_pids, u32_sh, sm->bkt_parts);
        uint32_t key = (sm->bk == 1u) ? pat[0] : (((uint32_t)pat[0] << 8) | pat[1]);
        uint32_t off = 0;
        int rc = mds_sa_pin(&brc, key, &off);
        if (rc == MDS_OK) {
            lo = ((const uint32_t*)brc.prc.base)[off];
            rc = mds_sa_pin(&brc, key + 1u, &off);
            if (rc == MDS_OK)
                hi = end = ((const uint32_t*)brc.prc.base)[off];
        }
        mds_sa_done(&brc);
        if (rc != MDS_OK)
            return rc;
        if (lo > end || end > sm->byte_len)
            return MDS_ERR_CORRUPT;
    }

    mds_sa_rcache_t trc;
    mds_sa_rcache_t src;
    mds_sa_rc_init(&trc, st, text_pids, u8_sh, sm->text_parts);
    mds_sa_rc_init(&src, st, sa_pids, u32_sh, sm->sa_parts);
    int rc = MDS_OK;

    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t soff = 0;
        rc = mds_sa_pin(&src, mid, &soff);
        if (rc != MDS_OK)
            goto done;
        uint32_t pos = ((const uint32_t*)src.prc.base)[soff];
        int cmp = 0;
        rc = mds_sa_cmp_prefix(&trc, sm->byte_len, pos, pat, m, &cmp);
        if (rc != MDS_OK)
            goto done;
        if (cmp < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    uint32_t start = lo;
    hi = end;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t soff = 0;
        rc = mds_sa_pin(&src, mid, &soff);
        if (rc != MDS_OK)
            goto done;
        uint32_t pos = ((const uint32_t*)src.prc.base)[soff];
        int cmp = 0;
        rc = mds_sa_cmp_prefix(&trc, sm->byte_len, pos, pat, m, &cmp);
        if (rc != MDS_OK)
            goto done;
        if (cmp <= 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    if (out_first)
        *out_first = start;
    *out_count = lo - start;

done:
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

int mds_sa_find(mds_store_t* st, const uint8_t* pat, size_t m, uint32_t** out_pos, uint32_t* out_count)
{
    if (!st || !out_pos || !out_count)
        return MDS_ERR_INVALID;
    *out_pos = NULL;
    *out_count = 0u;
    uint32_t first = 0u, cnt = 0u;
    int rc = mds_sa_count(st, pat, m, &cnt, &first);
    if (rc != MDS_OK || cnt == 0u)
        return rc;

    const mds_sa_smeta_t* sm = (const mds_sa_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* all = mds_sa_pids(st);
    const uint32_t* sa_pids = all + sm->text_parts;
    const uint32_t* u16_pids = all + sm->text_parts + sm->sa_parts + sm->lcp_parts;

    uint32_t* res = (uint32_t*)malloc((size_t)cnt * sizeof(uint32_t));
    if (!res)
        return MDS_ERR_OOM;

    uint32_t u32_sh = mds_store_part_shift(st) - 2u;
    mds_sa_rcache_t src;
    mds_sa_rcache_t urc;
    mds_sa_rc_init(&src, st, sa_pids, u32_sh, sm->sa_parts);
    mds_sa_rc_init(&urc, st, u16_pids, u32_sh, sm->u16_parts);
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t soff = 0;
        rc = mds_sa_pin(&src, first + i, &soff);
        if (rc != MDS_OK)
            break;
        uint32_t bpos = ((const uint32_t*)src.prc.base)[soff];
        if (bpos >= sm->byte_len) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        if (sm->is_string) {
            uint32_t uoff = 0;
            rc = mds_sa_pin(&urc, bpos, &uoff);
            if (rc != MDS_OK)
                break;
            res[i] = ((const uint32_t*)urc.prc.base)[uoff];
        } else {
            res[i] = bpos;
        }
    }
    mds_sa_done(&src);
    mds_sa_done(&urc);
    if (rc != MDS_OK) {
        free(res);
        return rc;
    }
    qsort(res, cnt, sizeof(uint32_t), mds_u32_cmp);
    *out_pos = res;
    *out_count = cnt;
    return MDS_OK;
}

int mds_sa_array(mds_store_t* st, int want_lcp, uint32_t** out_arr, uint32_t* out_len)
{
    if (!st || !out_arr || !out_len)
        return MDS_ERR_INVALID;
    *out_arr = NULL;
    *out_len = 0u;
    const mds_sa_smeta_t* sm = (const mds_sa_smeta_t*)mds_store_smeta_const(st);
    uint32_t n = sm->byte_len;
    if (n == 0u)
        return MDS_OK;

    uint32_t* out = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    if (!out)
        return MDS_ERR_OOM;

    const uint32_t* all = mds_sa_pids(st);
    const uint32_t* sa_pids = all + sm->text_parts;
    const uint32_t* lcp_pids = sa_pids + sm->sa_parts;
    const uint32_t* u16_pids = lcp_pids + sm->lcp_parts;
    const uint32_t* st_pids = u16_pids + sm->u16_parts;

    uint32_t u8_sh = mds_store_part_shift(st);
    uint32_t u32_sh = u8_sh - 2u;
    mds_sa_rcache_t src;
    mds_sa_rcache_t lrc;
    mds_sa_rcache_t urc;
    mds_sa_rcache_t strc;
    mds_sa_rc_init(&src, st, sa_pids, u32_sh, sm->sa_parts);
    mds_sa_rc_init(&lrc, st, lcp_pids, u32_sh, sm->lcp_parts);
    mds_sa_rc_init(&urc, st, u16_pids, u32_sh, sm->u16_parts);
    mds_sa_rc_init(&strc, st, st_pids, u8_sh, sm->starts_parts);

    uint32_t k = 0u;
    uint32_t run_min = UINT32_MAX;
    int rc = MDS_OK;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t soff = 0;
        rc = mds_sa_pin(&src, i, &soff);
        if (rc != MDS_OK)
            break;
        uint32_t pos = ((const uint32_t*)src.prc.base)[soff];
        if (pos >= n) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        if (want_lcp) {
            uint32_t loff = 0;
            rc = mds_sa_pin(&lrc, i, &loff);
            if (rc != MDS_OK)
                break;
            uint32_t lv = ((const uint32_t*)lrc.prc.base)[loff];
            if (lv < run_min)
                run_min = lv;
        }
        if (sm->is_string) {
            uint32_t st_off = 0;
            rc = mds_sa_pin(&strc, pos, &st_off);
            if (rc != MDS_OK)
                break;
            if (((const uint8_t*)strc.prc.base)[st_off] == 0u)
                continue;
            if (want_lcp) {
                if (run_min > n || pos > n - run_min) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                uint32_t u0 = 0, u1 = 0, uoff = 0;
                rc = mds_sa_pin(&urc, pos, &uoff);
                if (rc != MDS_OK)
                    break;
                u0 = ((const uint32_t*)urc.prc.base)[uoff];
                rc = mds_sa_pin(&urc, pos + run_min, &uoff);
                if (rc != MDS_OK)
                    break;
                u1 = ((const uint32_t*)urc.prc.base)[uoff];
                out[k++] = u1 - u0;
                run_min = UINT32_MAX;
            } else {
                uint32_t uoff = 0;
                rc = mds_sa_pin(&urc, pos, &uoff);
                if (rc != MDS_OK)
                    break;
                out[k++] = ((const uint32_t*)urc.prc.base)[uoff];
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
    if (rc != MDS_OK) {
        free(out);
        return rc;
    }
    *out_arr = out;
    *out_len = k;
    return MDS_OK;
}

int mds_sa_longest_repeat(mds_store_t* st, uint32_t* out_start, uint32_t* out_len, int* out_found)
{
    if (!st || !out_start || !out_len || !out_found)
        return MDS_ERR_INVALID;
    const mds_sa_smeta_t* sm = (const mds_sa_smeta_t*)mds_store_smeta_const(st);
    if (sm->lr_len == 0u) {
        *out_found = 0;
        *out_start = 0u;
        *out_len = 0u;
        return MDS_OK;
    }
    *out_found = 1;
    *out_start = sm->lr_start;
    *out_len = sm->lr_len;
    return MDS_OK;
}
