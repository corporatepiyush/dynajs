#include "common.h"
#include "core/dyn-imapk.h"
#include "modules/imap/imap-set.h"

static int m_num(const uint8_t* s, size_t n, int star_ok, uint32_t* v)
{
    uint64_t x = 0;
    size_t i;
    if (n == 1 && s[0] == '*' && star_ok) {
        *v = 0;
        return 1;
    }
    if (n == 0 || n > 10 || s[0] < '1' || s[0] > '9')
        return 0;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return 0;
        x = x * 10 + (uint64_t)(s[i] - '0');
    }
    if (x > 0xFFFFFFFFull)
        return 0;
    *v = (uint32_t)x;
    return 1;
}

static int m_piece(const uint8_t* s, size_t n, int star_ok, imapk_range_t* r)
{
    size_t c;
    for (c = 0; c < n && s[c] != ':'; c++)
        ;
    if (!m_num(s, c, star_ok, &r->lo))
        return 0;
    if (c == n) {
        r->hi = r->lo;
        return 1;
    }
    return m_num(s + c + 1, n - c - 1, star_ok, &r->hi);
}

#define MAXP 4

static int m_parse(const uint8_t* s, size_t n, unsigned fl, imapk_range_t* out, size_t* cnt, int* last)
{
    size_t a = 0, i;
    *cnt = 0;
    *last = 0;
    if ((fl & IMAPK_SEQ_DOLLAR) && n == 1 && s[0] == '$') {
        *last = 1;
        return 1;
    }
    if (n == 0)
        return 0;
    for (i = 0; i <= n; i++) {
        if (i == n || s[i] == ',') {
            if (*cnt >= MAXP)
                return -1;
            if (!m_piece(s + a, i - a, (fl & IMAPK_SEQ_STAR) != 0, &out[*cnt]))
                return 0;
            (*cnt)++;
            a = i + 1;
        }
    }
    return 1;
}

void h_parse(void)
{
    FV_BUF(s, n, 6);
    unsigned fl = (unsigned)nondet_int() & 3u;
    imapk_range_t got[MAXP], want[MAXP];
    size_t gc = 99, wc, k;
    int last, mv, rc;
    mv = m_parse(s, n, fl, want, &wc, &last);
    __CPROVER_assume(mv >= 0);
    rc = imapk_seqset_parse((const char*)s, n, fl, got, MAXP, &gc);
    if (last) {
        __CPROVER_assert(rc == IMAPK_SEQ_LAST && gc == 0, "dollar form");
        return;
    }
    if (!mv) {
        __CPROVER_assert(rc == IMAPK_EBAD, "rejects exactly the model's invalid sets");
        return;
    }
    __CPROVER_assert(rc == IMAPK_OK && gc == wc, "accepts the model's valid sets with the same count");
    for (k = 0; k < wc; k++)
        __CPROVER_assert(got[k].lo == want[k].lo && got[k].hi == want[k].hi, "ranges equal the model");
}

void h_parse_cap(void)
{
    FV_BUF(s, n, 8);
    unsigned fl = (unsigned)nondet_int() & 3u;
    size_t cap = nondet_size(), cnt = 77, full = 88;
    imapk_range_t out[2];
    int rc, rc0;
    __CPROVER_assume(cap <= 2);
    rc = imapk_seqset_parse((const char*)s, n, fl, out, cap, &cnt);
    rc0 = imapk_seqset_parse((const char*)s, n, fl, NULL, 0, &full);
    __CPROVER_assert(rc == rc0, "cap does not change the verdict");
    if (rc == IMAPK_OK)
        __CPROVER_assert(cnt == full, "count is independent of cap");
}

#ifndef ND
#define ND 10
#endif
#ifndef PFX
#define PFX 0
#endif

void h_num_edge(void)
{
    uint8_t d[ND];
    size_t n = ND, i;
    uint64_t x = 0;
    imapk_range_t r;
    size_t cnt;
    int rc;
    for (i = 0; i < n; i++) {
        d[i] = nondet_u8();
        __CPROVER_assume(d[i] >= '0' && d[i] <= '9');
        if (i < PFX)
            __CPROVER_assume(d[i] == "4294967295"[i]);
        x = x * 10 + (uint64_t)(d[i] - '0');
    }
    rc = imapk_seqset_parse((const char*)d, n, 0, &r, 1, &cnt);
    if (d[0] == '0' || x > 0xFFFFFFFFull || n > 10)
        __CPROVER_assert(rc == IMAPK_EBAD, "number out of u32 or with leading zero or more than 10 digits is rejected");
    else
        __CPROVER_assert(rc == IMAPK_OK && cnt == 1 && r.lo == (uint32_t)x && r.hi == (uint32_t)x, "in-range number parses exactly");
}

void h_has(void)
{
    imapk_range_t r[2];
    uint32_t x = nondet_u32(), star = nondet_u32(), a, b, lo, hi;
    size_t n = nondet_size(), k;
    int want = 0;
    __CPROVER_assume(n <= 2);
    for (k = 0; k < n; k++) {
        r[k].lo = nondet_u32();
        r[k].hi = nondet_u32();
        a = r[k].lo ? r[k].lo : star;
        b = r[k].hi ? r[k].hi : star;
        lo = a < b ? a : b;
        hi = a < b ? b : a;
        if (lo <= x && x <= hi)
            want = 1;
    }
    __CPROVER_assert((imapk_seqset_has(r, n, x, star) != 0) == want, "has equals the model");
}

static const char* const NUMS[] = { "1", "2", "9", "10", "4294967294", "4294967295" };
static const uint32_t NUMV[] = { 1u, 2u, 9u, 10u, 4294967294u, 4294967295u };

static void edge_case(size_t i, size_t j, size_t cap)
{
    char buf[24];
    size_t cnt = 0, k, la = strlen(NUMS[i]), lb = strlen(NUMS[j]);
    uint32_t* v = NULL;
    uint32_t a = NUMV[i] < NUMV[j] ? NUMV[i] : NUMV[j], b = NUMV[i] < NUMV[j] ? NUMV[j] : NUMV[i];
    int rc;
    memcpy(buf, NUMS[i], la);
    buf[la] = ':';
    memcpy(buf + la + 1, NUMS[j], lb);
    rc = imap_set_expand(buf, la + 1 + lb, &v, &cnt, cap);
    if ((uint64_t)b - a + 1 > cap) {
        __CPROVER_assert(rc == -3 && v == NULL && cnt == 0, "over-cap expansion refused without output");
        return;
    }
    __CPROVER_assert(rc == 0 && cnt == (size_t)(b - a) + 1, "count is the width");
    for (k = 0; k < cnt; k++)
        __CPROVER_assert(v[k] == a + (uint32_t)k, "ascending run");
    free(v);
}

void h_expand_edge(void)
{
    size_t i = nondet_size(), j = nondet_size(), cap = nondet_size(), ci, cj;
    __CPROVER_assume(i < 6 && j < 6 && cap <= 5);
    for (ci = 0; ci < 6; ci++)
        for (cj = 0; cj < 6; cj++)
            if (i == ci && j == cj)
                edge_case(ci, cj, cap);
}

#ifndef TPL
#define TPL "#:#"
#endif

void h_expand(void)
{
    uint8_t s[sizeof TPL];
    size_t n = sizeof TPL - 1, cnt = 5, cap = nondet_size(), k, wc;
    uint32_t* v = NULL;
    imapk_range_t want[MAXP];
    int rc, last, mv, ok;
    uint64_t total = 0;
    __CPROVER_assume(cap <= 6);
    for (k = 0; k < n; k++) {
        if (TPL[k] == '#') {
            s[k] = nondet_u8();
            __CPROVER_assume(s[k] >= '1' && s[k] <= '4');
        } else
            s[k] = (uint8_t)TPL[k];
    }
    mv = m_parse(s, n, 0, want, &wc, &last);
    __CPROVER_assume(mv >= 0);
    rc = imap_set_expand((const char*)s, n, &v, &cnt, cap);
    if (!mv) {
        __CPROVER_assert(rc == -1 && v == NULL && cnt == 0, "invalid set refused");
        return;
    }
    for (k = 0; k < wc; k++)
        total += (uint64_t)(want[k].lo > want[k].hi ? want[k].lo - want[k].hi : want[k].hi - want[k].lo) + 1u;
    if (total > cap) {
        __CPROVER_assert(rc == -3 && v == NULL && cnt == 0, "over-cap refused without output");
        return;
    }
    ok = rc == 0 && cnt == total;
    __CPROVER_assert(ok, "expansion count equals the model");
    {
        size_t o = 0;
        for (k = 0; k < wc; k++) {
            uint32_t a = want[k].lo < want[k].hi ? want[k].lo : want[k].hi, b = want[k].lo < want[k].hi ? want[k].hi : want[k].lo, x;
            for (x = a; x <= b; x++)
                __CPROVER_assert(v[o++] == x, "values in range order");
        }
    }
    free(v);
}

#ifndef KK
#define KK 2
#endif

void h_append(void)
{
    uint32_t add[3] = { 1, 2, 3 };
    size_t capn = nondet_size(), n = nondet_size(), k = KK, cap = nondet_size(), i;
    uint32_t* v;
    int rc;
    __CPROVER_assume(capn <= 2 && n <= capn && cap <= 8);
    v = malloc((capn ? capn : 1) * sizeof *v);
    __CPROVER_assume(v != NULL);
    for (i = 0; i < n; i++)
        v[i] = 100 + (uint32_t)i;
    {
        size_t n0 = n;
        rc = imap_u32_append(&v, &n, &capn, add, k, cap);
        __CPROVER_assert((rc == 0) == (n0 + k <= cap), "refuses exactly when over the cap");
        if (rc == 0) {
            __CPROVER_assert(n == n0 + k && n <= cap && n <= capn, "append bookkeeping");
            for (i = 0; i < n0; i++)
                __CPROVER_assert(v[i] == 100 + (uint32_t)i, "old content kept");
            for (i = 0; i < k; i++)
                __CPROVER_assert(v[n0 + i] == add[i], "new content copied");
        } else {
            __CPROVER_assert(rc == -3 && n == n0, "refusal leaves the length");
        }
    }
    free(v);
}
