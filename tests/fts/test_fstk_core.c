/* test_fstk_core: FST build/lookup/prefix/fuzzy vs brute-force models, hostile images, limits, allocation faults. */
#include "core/dyn-fstk.h"
#include "core/dyn-hash.h"
#include "../lib/dyn-fuzzkit.h"
#include "fstk_oom.h"

#include <dirent.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#undef malloc
#undef calloc
#undef realloc
#undef free

static long t_fail_at = -1, t_allocs, t_live;

static int t_deny(void)
{
    return t_fail_at >= 0 && t_allocs++ == t_fail_at;
}

void* fstk_t_malloc(size_t n)
{
    void* p = t_deny() ? NULL : malloc(n);
    t_live += p != NULL;
    return p;
}

void* fstk_t_calloc(size_t a, size_t b)
{
    void* p = t_deny() ? NULL : calloc(a, b);
    t_live += p != NULL;
    return p;
}

void* fstk_t_realloc(void* old, size_t n)
{
    void* p = t_deny() ? NULL : realloc(old, n);
    t_live += p != NULL && !old;
    return p;
}

void fstk_t_free(void* p)
{
    t_live -= p != NULL;
    free(p);
}

#define W 24

static void* need(void* p)
{
    if (!p) {
        printf("test_fstk_core: out of memory\n");
        exit(1);
    }
    return p;
}

typedef struct {
    uint8_t* b;
    size_t len;
    uint32_t cp[W];
    int ncp;
    uint64_t v;
} term_t;

typedef struct {
    term_t* t;
    size_t n;
} set_t;

static const uint32_t uni[] = { 'a', 'b', 0xE9, 0xDF, 0x20AC, 0x4E2D, 0x1F600, 0xFFFD, 0, 0x7F, 0x80, 0x7FF,
    0x800, 0xD7FF, 0xE000, 0xFFFF, 0x10000, 0x10FFFF };

static size_t enc(uint32_t c, uint8_t* o)
{
    if (c < 0x80) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (uint8_t)(0xC0 | (c >> 6));
        o[1] = (uint8_t)(0x80 | (c & 63));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (uint8_t)(0xE0 | (c >> 12));
        o[1] = (uint8_t)(0x80 | ((c >> 6) & 63));
        o[2] = (uint8_t)(0x80 | (c & 63));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | (c >> 18));
    o[1] = (uint8_t)(0x80 | ((c >> 12) & 63));
    o[2] = (uint8_t)(0x80 | ((c >> 6) & 63));
    o[3] = (uint8_t)(0x80 | (c & 63));
    return 4;
}

/* Reference validity: decode leniently, then require the shortest re-encoding of scalar values to match. */
static int ref_decode(const uint8_t* s, size_t n, uint32_t* out, int cap)
{
    size_t i = 0;
    int m = 0;
    while (i < n) {
        unsigned c = s[i], k = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : 9;
        uint32_t cp = k == 0 ? c : c & (0x3Fu >> k);
        uint8_t re[4];
        size_t j;
        if (k == 9 || k >= n - i || m >= cap)
            return -1;
        for (j = 1; j <= k; j++)
            cp = (cp << 6) | (s[i + j] & 0x3F);
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) || enc(cp, re) != k + 1 || memcmp(re, s + i, k + 1))
            return -1;
        out[m++] = cp;
        i += k + 1;
    }
    return m;
}

static unsigned ref_distance(const uint32_t* a, int n, const uint32_t* b, int m, int trans)
{
    unsigned d[W + 8][W + 8];
    int i, j;
    for (i = 0; i <= n; i++)
        for (j = 0; j <= m; j++) {
            unsigned v;
            if (!i || !j) {
                d[i][j] = (unsigned)(i + j);
                continue;
            }
            v = d[i - 1][j - 1] + (a[i - 1] != b[j - 1]);
            if (d[i - 1][j] + 1 < v)
                v = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < v)
                v = d[i][j - 1] + 1;
            if (trans && i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && d[i - 2][j - 2] + 1 < v)
                v = d[i - 2][j - 2] + 1;
            d[i][j] = v;
        }
    return d[n][m];
}

static int bytes_cmp(const uint8_t* a, size_t al, const uint8_t* b, size_t bl)
{
    size_t n = al < bl ? al : bl;
    int c = n ? memcmp(a, b, n) : 0;
    return c ? c : (al > bl) - (al < bl);
}

static int term_cmp(const void* a, const void* b)
{
    const term_t* x = a;
    const term_t* y = b;
    return bytes_cmp(x->b, x->len, y->b, y->len);
}

/* kind 0 "ab", 1 lower case, 2 Unicode code points, 3 raw bytes */
static void gen_bytes(fk_rng_t* r, int kind, uint8_t* o, size_t* len, unsigned maxc)
{
    unsigned i, n = fk_below(r, maxc + 1);
    size_t l = 0;
    for (i = 0; i < n; i++) {
        if (kind == 0)
            o[l++] = (uint8_t)('a' + fk_below(r, 2));
        else if (kind == 1)
            o[l++] = (uint8_t)('a' + fk_below(r, 26));
        else if (kind == 2)
            l += enc(uni[fk_below(r, sizeof uni / sizeof uni[0])], o + l);
        else
            o[l++] = (uint8_t)fk_next(r);
    }
    *len = l;
}

static void set_value(fk_rng_t* r, set_t* s, int vk)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        s->t[i].v = vk == 0 ? i : vk == 1 ? fk_next(r) : vk == 2 ? fk_below(r, 3) : vk == 3 ? 12345 : UINT64_MAX - fk_below(r, 2);
}

static set_t gen_set(fk_rng_t* r, size_t want, int kind, unsigned maxc)
{
    set_t s;
    size_t i, w = 0;
    s.t = need(calloc(want ? want : 1, sizeof *s.t));
    for (i = 0; i < want; i++) {
        uint8_t buf[W * 4];
        size_t l;
        gen_bytes(r, kind, buf, &l, maxc);
        s.t[i].b = need(malloc(l ? l : 1));
        memcpy(s.t[i].b, buf, l);
        s.t[i].len = l;
    }
    qsort(s.t, want, sizeof *s.t, term_cmp);
    for (i = 0; i < want; i++) {
        if (w && !term_cmp(&s.t[i], &s.t[w - 1])) {
            free(s.t[i].b);
            continue;
        }
        s.t[w] = s.t[i];
        s.t[w].ncp = ref_decode(s.t[w].b, s.t[w].len, s.t[w].cp, W);
        w++;
    }
    s.n = w;
    return s;
}

static void free_set(set_t* s)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        free(s->t[i].b);
    free(s->t);
}

static int build(const set_t* s, uint8_t** img, size_t* len)
{
    fstk_builder_t* b = fstk_builder_new(NULL);
    size_t i;
    int rc = b ? FSTK_OK : FSTK_E_NOMEM;
    *img = NULL;
    for (i = 0; !rc && i < s->n; i++)
        rc = fstk_builder_add(b, s->t[i].b, s->t[i].len, s->t[i].v);
    if (!rc)
        rc = fstk_builder_finish(b, img, len);
    fstk_builder_free(b);
    return rc;
}

/* Number of states of the minimal subsequential automaton: distinct min-normalized residuals of all prefixes. */
typedef struct {
    uint8_t* p;
    size_t len;
} res_t;

static int res_cmp(const void* a, const void* b)
{
    const res_t* x = a;
    const res_t* y = b;
    return bytes_cmp(x->p, x->len, y->p, y->len);
}

static uint32_t ref_states(const set_t* s)
{
    size_t i, j, pl, ns = 0, cap = 1;
    uint32_t distinct = 0;
    res_t* res;
    if (!s->n)
        return 1;
    for (i = 0; i < s->n; i++)
        cap += s->t[i].len;
    res = need(calloc(cap, sizeof *res));
    for (i = 0; i < s->n; i++) {
        for (pl = 1; pl <= s->t[i].len; pl++) {
            uint64_t min = UINT64_MAX;
            size_t bytes = 0, at = 0;
            if (i && s->t[i - 1].len >= pl && !memcmp(s->t[i - 1].b, s->t[i].b, pl))
                continue;
            for (j = i; j < s->n && s->t[j].len >= pl && !memcmp(s->t[j].b, s->t[i].b, pl); j++) {
                bytes += s->t[j].len - pl + 16;
                if (s->t[j].v < min)
                    min = s->t[j].v;
            }
            res[ns].p = need(malloc(bytes));
            for (j = i; j < s->n && s->t[j].len >= pl && !memcmp(s->t[j].b, s->t[i].b, pl); j++) {
                uint64_t l = s->t[j].len - pl, v = s->t[j].v - min;
                memcpy(res[ns].p + at, &l, 8);
                memcpy(res[ns].p + at + 8, s->t[j].b + pl, l);
                memcpy(res[ns].p + at + 8 + l, &v, 8);
                at += 16 + l;
            }
            res[ns++].len = at;
        }
    }
    qsort(res, ns, sizeof *res, res_cmp);
    for (i = 0; i < ns; i++)
        distinct += !i || res_cmp(&res[i], &res[i - 1]);
    for (i = 0; i < ns; i++)
        free(res[i].p);
    free(res);
    return distinct + 1;
}

static void check_prefix(const fstk_t* f, const set_t* s, const uint8_t* p, size_t plen, size_t budget)
{
    fstk_iter_t* it = NULL;
    fstk_hit_t h;
    size_t i;
    int rc = fstk_prefix(f, p, plen, &it);
    FK_CHECK(rc == FSTK_OK, "prefix rc %d", rc);
    if (rc)
        return;
    for (i = 0; i < s->n; i++) {
        const term_t* t = &s->t[i];
        if (t->len < plen || (plen && memcmp(t->b, p, plen)))
            continue;
        while ((rc = fstk_iter_next(it, budget, &h)) == FSTK_MORE)
            ;
        FK_CHECK(rc == FSTK_HIT && !bytes_cmp(h.term, h.len, t->b, t->len) && h.value == t->v && !h.distance,
            "prefix term %zu rc %d", i, rc);
        if (rc != FSTK_HIT)
            break;
    }
    while ((rc = fstk_iter_next(it, budget, &h)) == FSTK_MORE)
        ;
    FK_CHECK(rc == FSTK_DONE, "prefix extra rc %d plen %zu", rc, plen);
    FK_CHECK(fstk_iter_next(it, budget, &h) == FSTK_DONE, "done is sticky");
    fstk_iter_free(it);
}

static unsigned long fuzzy_hits[3][2];

static void check_fuzzy(const fstk_t* f, const set_t* s, const uint8_t* q, size_t qlen, unsigned k, int trans, size_t budget)
{
    uint32_t qc[W + 4];
    int qm = ref_decode(q, qlen, qc, W + 4);
    fstk_iter_t* it = NULL;
    fstk_hit_t h;
    size_t i;
    int rc = fstk_fuzzy(f, q, qlen, k, trans, &it);
    if (qm < 0) {
        FK_CHECK(rc == FSTK_E_UTF8 && !it, "bad query accepted rc %d", rc);
        return;
    }
    FK_CHECK(rc == FSTK_OK, "fuzzy rc %d", rc);
    if (rc)
        return;
    for (i = 0; i < s->n; i++) {
        const term_t* t = &s->t[i];
        unsigned d;
        if (t->ncp < 0)
            continue;
        d = ref_distance(t->cp, t->ncp, qc, qm, trans);
        if (d > k)
            continue;
        while ((rc = fstk_iter_next(it, budget, &h)) == FSTK_MORE)
            ;
        FK_CHECK(rc == FSTK_HIT && !bytes_cmp(h.term, h.len, t->b, t->len) && h.value == t->v && h.distance == d,
            "fuzzy k=%u t=%d term %zu want d=%u rc %d got d=%u", k, trans, i, d, rc, rc == FSTK_HIT ? h.distance : 99);
        fuzzy_hits[k][trans]++;
        if (rc != FSTK_HIT)
            break;
    }
    while ((rc = fstk_iter_next(it, budget, &h)) == FSTK_MORE)
        ;
    FK_CHECK(rc == FSTK_DONE, "fuzzy extra k=%u t=%d rc %d", k, trans, rc);
    fstk_iter_free(it);
}

/* A query near a term: up to three random code-point edits, swaps included. */
static size_t near_query(fk_rng_t* r, const set_t* s, int kind, uint8_t* out)
{
    uint32_t c[W + 8];
    int m = 0, e, i;
    size_t l = 0;
    if (s->n) {
        const term_t* t = &s->t[fk_below(r, (uint32_t)s->n)];
        m = t->ncp < 0 ? 0 : t->ncp > 16 ? 16 : t->ncp;
        memcpy(c, t->cp, (size_t)m * sizeof c[0]);
    }
    for (e = (int)fk_below(r, 4); e; e--) {
        uint32_t x = kind == 2 ? uni[fk_below(r, sizeof uni / sizeof uni[0])] : 'a' + fk_below(r, kind ? 26 : 2);
        int at = (int)fk_below(r, (uint32_t)m + 1);
        switch (fk_below(r, 4)) {
        case 0:
            memmove(c + at + 1, c + at, (size_t)(m - at) * sizeof c[0]);
            c[at] = x;
            m++;
            break;
        case 1:
            if (at < m) {
                memmove(c + at, c + at + 1, (size_t)(m - at - 1) * sizeof c[0]);
                m--;
            }
            break;
        case 2:
            if (at < m)
                c[at] = x;
            break;
        default:
            if (at + 1 < m) {
                x = c[at];
                c[at] = c[at + 1];
                c[at + 1] = x;
            }
            break;
        }
    }
    for (i = 0; i < m; i++)
        l += enc(c[i], out + l);
    return l;
}

static int all_utf8(const set_t* s)
{
    static uint32_t cp[70000];
    size_t i;
    for (i = 0; i < s->n; i++)
        if (ref_decode(s->t[i].b, s->t[i].len, cp, 70000) < 0)
            return 0;
    return 1;
}

/* open_utf8 must accept exactly the sets whose every term the reference decodes. */
static void check_utf8(const uint8_t* img, size_t len, int want)
{
    fstk_t g;
    int rc = fstk_open_utf8(&g, img, len);
    FK_CHECK(rc == (want ? FSTK_OK : FSTK_E_FORMAT), "open_utf8 rc %d want valid %d", rc, want);
}

/* Every string of up to three bytes, and four-byte ones, over the class boundaries of the UTF-8 table. */
static void test_utf8(void)
{
    static const uint8_t al[] = { 0x00, 0x41, 0x7F, 0x80, 0x8F, 0x90, 0x9F, 0xA0, 0xBF, 0xC0, 0xC1, 0xC2, 0xDF,
        0xE0, 0xE1, 0xEC, 0xED, 0xEE, 0xEF, 0xF0, 0xF1, 0xF3, 0xF4, 0xF5, 0xFF };
    size_t na = sizeof al, total = na * na * na * na, x, l, i;
    for (l = 1; l <= 4; l++) {
        size_t count = 1;
        for (i = 0; i < l; i++)
            count *= na;
        for (x = 0; x < count && x < total; x++) {
            uint8_t w[4], *img = NULL;
            uint32_t cp[4];
            size_t d = x, len = 0;
            fstk_builder_t* b;
            int rc;
            for (i = l; i--; d /= na)
                w[i] = al[d % na];
            if (l == 4 && w[0] < 0xF0)
                continue;
            b = need(fstk_builder_new(NULL));
            rc = fstk_builder_add(b, w, l, 1);
            if (!rc)
                rc = fstk_builder_finish(b, &img, &len);
            fstk_builder_free(b);
            FK_CHECK(rc == FSTK_OK, "utf8 build %d", rc);
            if (!rc)
                check_utf8(img, len, ref_decode(w, l, cp, 4) >= 0);
            free(img);
        }
    }
}

static void check_set(fk_rng_t* r, set_t* s, int kind, int minimal, unsigned probes)
{
    uint8_t* img;
    size_t len, i;
    fstk_t f;
    uint64_t v;
    unsigned p;
    int rc = build(s, &img, &len);
    FK_CHECK(rc == FSTK_OK, "build rc %d n %zu", rc, s->n);
    if (rc)
        return;
    rc = fstk_open(&f, img, len);
    FK_CHECK(rc == FSTK_OK, "open rc %d n %zu kind %d", rc, s->n, kind);
    if (rc) {
        free(img);
        return;
    }
    FK_CHECK(f.n_terms == s->n, "n_terms");
    check_utf8(img, len, all_utf8(s));
    if (minimal)
        FK_CHECK(f.n_nodes == ref_states(s), "not minimal: %u nodes, reference %u (n %zu kind %d)", f.n_nodes,
            ref_states(s), s->n, kind);
    for (i = 0; i < s->n; i++) {
        v = ~s->t[i].v;
        FK_CHECK(fstk_get(&f, s->t[i].b, s->t[i].len, &v) == 1 && v == s->t[i].v, "get %zu", i);
    }
    check_prefix(&f, s, NULL, 0, 0);
    for (p = 0; p < probes; p++) {
        uint8_t q[W * 4 + 64];
        size_t ql, lo = 0, hi = s->n, budget = p & 1 ? 1 + fk_below(r, 7) : 0;
        int found;
        if (p & 2)
            gen_bytes(r, kind, q, &ql, 8);
        else
            ql = near_query(r, s, kind, q);
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (bytes_cmp(s->t[mid].b, s->t[mid].len, q, ql) < 0)
                lo = mid + 1;
            else
                hi = mid;
        }
        found = lo < s->n && !bytes_cmp(s->t[lo].b, s->t[lo].len, q, ql);
        rc = fstk_get(&f, q, ql, &v);
        FK_CHECK(rc == found && (!found || v == s->t[lo].v), "probe get rc %d found %d", rc, found);
        check_prefix(&f, s, q, fk_below(r, (uint32_t)ql + 1), budget);
        check_fuzzy(&f, s, q, ql, fk_below(r, 3), (int)fk_below(r, 2), budget);
    }
    free(img);
}

static void test_differential(void)
{
    fk_rng_t r = fk_stream("differential");
    unsigned long it, rounds = fk_iters(600);
    for (it = 0; it < rounds; it++) {
        int kind = (int)fk_below(&r, 4), vk = (int)fk_below(&r, 5);
        size_t n = fk_below(&r, it % 8 ? 40 : 300);
        set_t s = gen_set(&r, n, kind, fk_below(&r, 4) ? 6 : 14);
        set_value(&r, &s, vk);
        check_set(&r, &s, kind, 1, 24);
        free_set(&s);
    }
    for (it = 0; it < 4; it++) {
        set_t s = gen_set(&r, 20000, (int)it, 9);
        set_value(&r, &s, (int)it % 2);
        check_set(&r, &s, (int)it, 0, 40);
        free_set(&s);
    }
    for (it = 0; it < 6; it++)
        FK_CHECK(fuzzy_hits[it / 2][it % 2] > 100, "fuzzy coverage k=%lu t=%lu only %lu hits", it / 2, it % 2,
            fuzzy_hits[it / 2][it % 2]);
}

/* Fixed image: any change to the format or to the builder's choices must be deliberate. */
static const uint8_t golden[] = {
    0x44, 0x59, 0x4e, 0x41, 0x46, 0x53, 0x54, 0x31, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0b, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x93, 0x42, 0x7d, 0xde, 0x00, 0x00, 0x00, 0x00, 0x40, 0x01, 0x01, 0x74, 0x11, 0x41, 0x00, 0x02,
    0x01, 0x06, 0x72, 0x74, 0x11, 0x02, 0xe1, 0x0f, 0x67, 0x10, 0x01, 0xef, 0x14, 0xa9, 0x10, 0x01,
    0x01, 0xc3, 0x10, 0x01, 0xf4, 0x01, 0xa9, 0x10, 0x01, 0x01, 0x04, 0x05, 0x13, 0x0e, 0x01, 0x63,
    0x64, 0xc3, 0x11, 0x03,
};

static set_t fixed_set(const char* const* w, size_t n)
{
    set_t s;
    size_t i;
    s.t = need(calloc(n, sizeof *s.t));
    s.n = n;
    for (i = 0; i < n; i++) {
        s.t[i].len = strlen(w[i]);
        s.t[i].b = need(malloc(s.t[i].len ? s.t[i].len : 1));
        memcpy(s.t[i].b, w[i], s.t[i].len);
        s.t[i].ncp = ref_decode(s.t[i].b, s.t[i].len, s.t[i].cp, W);
        s.t[i].v = i + 1;
    }
    return s;
}

static void test_golden(void)
{
    static const char* const words[] = { "car", "cart", "cat", "dog", "\xc3\xa9t\xc3\xa9" };
    set_t s = fixed_set(words, 5);
    uint8_t* img;
    size_t len;
    fk_stream("golden");
    FK_CHECK(build(&s, &img, &len) == FSTK_OK, "build");
    FK_CHECK(len == sizeof golden && !memcmp(img, golden, len), "image bytes changed (%zu)", len);
    free(img);
    free_set(&s);
}

static void seal(uint8_t* img, size_t len)
{
    uint32_t crc = dyn_crc32c(img, 32);
    unsigned i;
    crc = dyn_crc32c_update(crc, img + 40, len - 40);
    for (i = 0; i < 4; i++)
        img[32 + i] = (uint8_t)(crc >> (8 * i));
}

/* Header + hand-written body, CRC sealed, in an exact allocation. */
static uint8_t* image_of(const uint8_t* body, size_t blen, uint64_t terms, uint32_t nodes, uint32_t maxl, size_t* len)
{
    uint8_t* img = need(calloc(1, 40 + blen));
    unsigned i;
    memcpy(img, "DYNAFST1", 8);
    for (i = 0; i < 8; i++) {
        img[8 + i] = (uint8_t)(terms >> (8 * i));
        img[24 + i] = (uint8_t)((uint64_t)blen >> (8 * i));
    }
    for (i = 0; i < 4; i++) {
        img[16 + i] = (uint8_t)(nodes >> (8 * i));
        img[20 + i] = (uint8_t)(maxl >> (8 * i));
    }
    memcpy(img + 40, body, blen);
    *len = 40 + blen;
    seal(img, *len);
    return img;
}

static void expect_image(const char* what, int want, const uint8_t* body, size_t blen, uint64_t terms, uint32_t nodes,
    uint32_t maxl)
{
    size_t len;
    uint8_t* img = image_of(body, blen, terms, nodes, maxl, &len);
    fstk_t f;
    int rc = fstk_open(&f, img, len);
    FK_CHECK(rc == want, "%s: open rc %d want %d", what, rc, want);
    FK_CHECK(rc == FSTK_OK || (!f.body && fstk_get(&f, NULL, 0, NULL) == FSTK_E_ARG), "%s: failed open leaves a view",
        what);
    free(img);
}

static void test_handmade(void)
{
    static const uint8_t leaf_a[] = { 0x40, 0x80 | 'a' };
    static const uint8_t empty[] = { 0x00 };
    static const uint8_t two[] = { 0x40, 1, 1, 'a', 'b', 0x10, 0x02 };
    static const uint8_t unsorted[] = { 0x40, 1, 1, 'b', 'a', 0x10, 0x02 };
    static const uint8_t dup[] = { 0x40, 1, 1, 'a', 'a', 0x10, 0x02 };
    static const uint8_t delta0[] = { 0x40, 0, 'a', 0x10, 0x01 };
    static const uint8_t deltabig[] = { 0x40, 9, 'a', 0x10, 0x01 };
    static const uint8_t midnode[] = { 0x40, 0x80 | 'a', 'b', 'c', 2, 3, 0x10, 0x02 };
    static const uint8_t deadend[] = { 0x00, 0x80 | 'a' };
    static const uint8_t orphan[] = { 0x40, 0x40, 1, 'a', 0x10, 0x01 };
    static const uint8_t chain_first[] = { 0x80 | 'a' };
    static const uint8_t fout_notfinal[] = { 0x40, 5, 1, 'a', 0x11, 0x21 };
    static const uint8_t wide_tw[] = { 0x40, 1, 0, 0, 0, 0, 'a', 0x50, 0x01 };
    static const uint8_t cut_ext[] = { 0x1F };
    static const uint8_t cut_w[] = { 0x01 };
    static const uint8_t cut_arcs[] = { 0x40, 'a', 0x10, 0x05 };
    static const uint8_t wide4[] = { 0x40, 1, 0, 0, 0, 'a', 0x40, 0x01 };

    fk_stream("handmade");
    expect_image("4-byte target", FSTK_OK, wide4, sizeof wide4, 1, 2, 1);
    expect_image("leaf", FSTK_OK, leaf_a, sizeof leaf_a, 1, 2, 1);
    expect_image("empty set", FSTK_OK, empty, sizeof empty, 0, 1, 0);
    expect_image("two", FSTK_OK, two, sizeof two, 2, 2, 1);
    expect_image("unsorted labels", FSTK_E_FORMAT, unsorted, sizeof unsorted, 2, 2, 1);
    expect_image("duplicate labels", FSTK_E_FORMAT, dup, sizeof dup, 2, 2, 1);
    expect_image("delta 0", FSTK_E_FORMAT, delta0, sizeof delta0, 1, 2, 1);
    expect_image("delta past start", FSTK_E_FORMAT, deltabig, sizeof deltabig, 1, 2, 1);
    expect_image("target inside a node", FSTK_E_FORMAT, midnode, sizeof midnode, 2, 3, 2);
    expect_image("dead end", FSTK_E_FORMAT, deadend, sizeof deadend, 0, 2, 1);
    expect_image("unreachable node", FSTK_E_FORMAT, orphan, sizeof orphan, 1, 3, 1);
    expect_image("chain with no target", FSTK_E_FORMAT, chain_first, sizeof chain_first, 1, 1, 0);
    expect_image("final output on non-final", FSTK_E_FORMAT, fout_notfinal, sizeof fout_notfinal, 1, 2, 1);
    expect_image("target width 5", FSTK_E_FORMAT, wide_tw, sizeof wide_tw, 1, 2, 1);
    expect_image("truncated count", FSTK_E_FORMAT, cut_ext, sizeof cut_ext, 0, 1, 0);
    expect_image("truncated widths", FSTK_E_FORMAT, cut_w, sizeof cut_w, 0, 1, 0);
    expect_image("truncated arcs", FSTK_E_FORMAT, cut_arcs, sizeof cut_arcs, 1, 2, 1);
    expect_image("term count", FSTK_E_FORMAT, leaf_a, sizeof leaf_a, 2, 2, 1);
    expect_image("node count low", FSTK_E_FORMAT, leaf_a, sizeof leaf_a, 1, 1, 0);
    expect_image("node count high", FSTK_E_FORMAT, two, sizeof two, 2, 3, 1);
    expect_image("max_len low", FSTK_E_FORMAT, leaf_a, sizeof leaf_a, 1, 2, 0);
    expect_image("max_len high", FSTK_E_FORMAT, two, sizeof two, 2, 2, 2);

    /* 2^levels paths in a few bytes per level: count check without enumeration */
    {
        uint8_t body[1 + 40 * 7];
        size_t at = 1, len;
        unsigned lv, levels;
        body[0] = 0x40;
        for (lv = 0; lv < 40; lv++) {
            static const uint8_t node[] = { 1, 1, 'a', 'b', 0x10, 0x02 };
            memcpy(body + at, node, sizeof node);
            if (lv == 0)
                body[at] = body[at + 1] = 1;
            at += sizeof node;
        }
        for (levels = 20; levels <= 40; levels += 20) {
            uint8_t* img;
            fstk_t f;
            fstk_iter_t* it = NULL;
            fstk_hit_t h;
            int rc, more = 0, i;
            img = image_of(body, 1 + 6 * levels, (uint64_t)1 << (levels < 32 ? levels : 31), levels + 1, levels, &len);
            rc = fstk_open(&f, img, len);
            FK_CHECK(rc == (levels == 20 ? FSTK_OK : FSTK_E_FORMAT), "2^%u paths: rc %d", levels, rc);
            if (!rc && fstk_fuzzy(&f, (const uint8_t*)"zzzz", 4, 2, 0, &it) == FSTK_OK) {
                for (i = 0; i < 100000 && (rc = fstk_iter_next(it, 10, &h)) != FSTK_DONE; i++)
                    more += rc == FSTK_MORE;
                FK_CHECK(more > 0 && rc == FSTK_DONE, "budget yields");
                fstk_iter_free(it);
            }
            free(img);
        }
    }
}

static void exercise_attached(const uint8_t* img, size_t len, fk_rng_t* r)
{
    fstk_t f;
    fstk_iter_t* it;
    fstk_hit_t h;
    unsigned mode, n;
    uint64_t v;
    uint8_t q[16];
    size_t ql;
    if (fstk_attach(&f, img, len))
        return;
    gen_bytes(r, 1, q, &ql, 6);
    fstk_get(&f, q, ql, &v);
    for (mode = 0; mode < 2; mode++) {
        it = NULL;
        if (mode ? fstk_fuzzy(&f, q, ql, 2, 1, &it) : fstk_prefix(&f, q, ql ? 1 : 0, &it))
            continue;
        for (n = 0; n < 2000; n++) {
            int rc = fstk_iter_next(it, 32, &h);
            if (rc == FSTK_DONE || rc < 0) {
                FK_CHECK(rc == FSTK_DONE || fstk_iter_next(it, 0, &h) == rc, "errors are permanent");
                break;
            }
            if (rc == FSTK_HIT) {
                volatile uint8_t sink = h.len ? (uint8_t)(h.term[0] ^ h.term[h.len - 1]) : 0;
                (void)sink;
                FK_CHECK(h.len <= f.max_len, "hit length");
            }
        }
        fstk_iter_free(it);
    }
}

static void test_hostile(void)
{
    static const char* const words[] = { "", "a", "car", "cart", "cat", "dog", "dogs", "\xc3\xa9t\xc3\xa9" };
    fk_rng_t r = fk_stream("hostile");
    set_t s = fixed_set(words, 8);
    uint8_t *img, *m;
    size_t len, cut, i;
    unsigned long it, rounds = fk_iters(40000);
    fstk_t f;
    int off;

    FK_CHECK(build(&s, &img, &len) == FSTK_OK, "build");
    for (cut = 0; cut < len; cut++) {
        m = need(malloc(cut ? cut : 1));
        memcpy(m, img, cut);
        FK_CHECK(fstk_open(&f, m, cut) == FSTK_E_FORMAT, "truncation at %zu accepted", cut);
        FK_CHECK(fstk_attach(&f, m, cut) == FSTK_E_FORMAT, "truncation at %zu attached", cut);
        free(m);
    }
    for (i = 0; i < len * 8; i++) {
        img[i / 8] ^= (uint8_t)(1u << (i % 8));
        FK_CHECK(fstk_open(&f, img, len) == FSTK_E_FORMAT, "bit %zu flip accepted", i);
        img[i / 8] ^= (uint8_t)(1u << (i % 8));
    }
    for (off = 0; off < 8; off++) {
        m = need(malloc(len + (size_t)off));
        memcpy(m + off, img, len);
        FK_CHECK(fstk_open(&f, m + off, len) == FSTK_OK, "offset %d", off);
        check_prefix(&f, &s, NULL, 0, 0);
        check_fuzzy(&f, &s, (const uint8_t*)"cat", 3, 1, 1, 0);
        free(m);
    }
    /* max_len one off in either direction, resealed: only the height check can tell */
    {
        uint8_t keep = img[20];
        for (off = -1; off <= 1; off += 2) {
            img[20] = (uint8_t)(keep + off);
            seal(img, len);
            FK_CHECK(fstk_open(&f, img, len) == FSTK_E_FORMAT, "max_len %+d accepted", off);
        }
        img[20] = keep;
        seal(img, len);
        FK_CHECK(f.body == NULL && fstk_open(&f, img, len) == FSTK_OK, "resealed original");
    }
    m = need(malloc(len));
    for (it = 0; it < rounds; it++) {
        memcpy(m, img, len);
        fk_mutate(&r, m + 8, len - 8, 1 + fk_below(&r, 4));
        if (fk_chance(&r, 85)) {
            memcpy(m + 24, img + 24, 8);
            seal(m, len);
        }
        if (fstk_open(&f, m, len) == FSTK_OK) {
            fstk_iter_t* iter = NULL;
            fstk_hit_t h;
            uint64_t v, count = 0;
            uint8_t last[64];
            size_t ll = 0;
            int rc = fstk_prefix(&f, NULL, 0, &iter);
            while (!rc && (rc = fstk_iter_next(iter, 0, &h)) == FSTK_HIT && count <= f.n_terms) {
                FK_CHECK(fstk_get(&f, h.term, h.len, &v) == 1 && v == h.value, "accepted image: get differs");
                FK_CHECK(!count || bytes_cmp(last, ll, h.term, h.len) < 0, "accepted image: order");
                ll = h.len < sizeof last ? h.len : sizeof last;
                memcpy(last, h.term, ll);
                count++;
                rc = FSTK_OK;
            }
            FK_CHECK(rc == FSTK_DONE && count == f.n_terms, "accepted image: %llu terms of %llu rc %d",
                (unsigned long long)count, (unsigned long long)f.n_terms, rc);
            fstk_iter_free(iter);
        }
        exercise_attached(m, len, &r);
    }
    free(m);
    free(img);
    free_set(&s);
}

static void test_limits(void)
{
    fk_rng_t r = fk_stream("limits");
    fstk_limits_t lim = { 4, 0 };
    fstk_builder_t* b = fstk_builder_new(&lim);
    fstk_t f;
    uint8_t *img = NULL, *big;
    size_t len = 0, full, i;
    uint64_t v;
    fstk_iter_t* it = NULL;
    fstk_hit_t h;

    FK_CHECK(fstk_builder_add(b, (const uint8_t*)"abcde", 5, 1) == FSTK_E_LIMIT, "max+1 term");
    FK_CHECK(fstk_builder_add(b, NULL, 1, 1) == FSTK_E_ARG, "null term");
    FK_CHECK(fstk_builder_add(b, NULL, 0, 9) == FSTK_OK, "empty term first");
    FK_CHECK(fstk_builder_add(b, NULL, 0, 9) == FSTK_E_ORDER, "empty twice");
    FK_CHECK(fstk_builder_add(b, (const uint8_t*)"b", 1, 2) == FSTK_OK, "after a refused term");
    FK_CHECK(fstk_builder_add(b, (const uint8_t*)"b", 1, 2) == FSTK_E_ORDER, "equal");
    FK_CHECK(fstk_builder_add(b, (const uint8_t*)"a", 1, 2) == FSTK_E_ORDER, "smaller");
    FK_CHECK(fstk_builder_add(b, NULL, 0, 2) == FSTK_E_ORDER, "empty late");
    FK_CHECK(fstk_builder_add(b, (const uint8_t*)"bcde", 4, 3) == FSTK_OK, "max term");
    FK_CHECK(fstk_builder_add(b, (const uint8_t*)"bcd", 3, 3) == FSTK_E_ORDER, "prefix of previous");
    FK_CHECK(fstk_builder_add(b, (const uint8_t*)"c\0d", 3, 4) == FSTK_OK, "NUL inside");
    FK_CHECK(fstk_builder_finish(b, &img, &len) == FSTK_OK, "finish");
    FK_CHECK(fstk_builder_finish(b, &img, &len) == FSTK_E_ARG, "finish twice");
    FK_CHECK(fstk_builder_add(b, (const uint8_t*)"z", 1, 1) == FSTK_E_ARG, "add after finish");
    fstk_builder_free(b);
    FK_CHECK(fstk_open(&f, img, len) == FSTK_OK && f.n_terms == 4 && f.max_len == 4, "open");
    FK_CHECK(fstk_get(&f, (const uint8_t*)"c\0d", 3, &v) == 1 && v == 4, "NUL get");
    FK_CHECK(fstk_get(&f, (const uint8_t*)"c", 1, &v) == 0, "NUL prefix is absent");
    FK_CHECK(fstk_get(&f, (const uint8_t*)"bcdef", 5, &v) == 0, "longer than max_len");
    FK_CHECK(fstk_fuzzy(&f, (const uint8_t*)"b", 1, 3, 0, &it) == FSTK_E_ARG && !it, "3 edits");
    FK_CHECK(fstk_fuzzy(&f, (const uint8_t*)"\xed\xa0\x80", 3, 1, 0, &it) == FSTK_E_UTF8, "surrogate");
    FK_CHECK(fstk_fuzzy(&f, (const uint8_t*)"\xc0\x80", 2, 1, 0, &it) == FSTK_E_UTF8, "overlong");
    FK_CHECK(fstk_fuzzy(&f, (const uint8_t*)"\xe4\xb8", 2, 1, 0, &it) == FSTK_E_UTF8, "cut");
    FK_CHECK(fstk_fuzzy(&f, (const uint8_t*)"\x80", 1, 1, 0, &it) == FSTK_E_UTF8, "continuation");
    FK_CHECK(fstk_fuzzy(&f, (const uint8_t*)"\xf4\x90\x80\x80", 4, 1, 0, &it) == FSTK_E_UTF8, "past 10FFFF");
    big = need(calloc(1, FSTK_MAX_TERM + 1));
    FK_CHECK(fstk_fuzzy(&f, big, FSTK_MAX_TERM + 1, 1, 0, &it) == FSTK_E_LIMIT, "query max+1");
    FK_CHECK(fstk_iter_next(NULL, 0, &h) == FSTK_E_ARG, "null iterator");
    free(img);

    /* every byte as a one-byte term: 256 arcs on the root, the extended count */
    b = fstk_builder_new(NULL);
    for (i = 0; i < 256; i++) {
        uint8_t c = (uint8_t)i;
        FK_CHECK(fstk_builder_add(b, &c, 1, i * 3) == FSTK_OK, "byte %zu", i);
    }
    FK_CHECK(fstk_builder_finish(b, &img, &len) == FSTK_OK && fstk_open(&f, img, len) == FSTK_OK, "256 arcs");
    fstk_builder_free(b);
    for (i = 0; i < 256; i++) {
        uint8_t c = (uint8_t)i;
        FK_CHECK(fstk_get(&f, &c, 1, &v) == 1 && v == i * 3, "arc %zu of 256", i);
    }
    free(img);

    /* FSTK_MAX_TERM and one past it */
    for (i = 0; i <= FSTK_MAX_TERM; i++)
        big[i] = 'x';
    b = fstk_builder_new(NULL);
    FK_CHECK(fstk_builder_add(b, big, FSTK_MAX_TERM + 1, 1) == FSTK_E_LIMIT, "65536");
    FK_CHECK(fstk_builder_add(b, big, FSTK_MAX_TERM, 77) == FSTK_OK, "65535");
    FK_CHECK(fstk_builder_finish(b, &img, &len) == FSTK_OK, "finish long");
    fstk_builder_free(b);
    FK_CHECK(fstk_open(&f, img, len) == FSTK_OK && f.max_len == FSTK_MAX_TERM, "open long");
    FK_CHECK(fstk_get(&f, big, FSTK_MAX_TERM, &v) == 1 && v == 77, "get long");
    FK_CHECK(fstk_fuzzy(&f, big, FSTK_MAX_TERM - 2, 2, 0, &it) == FSTK_OK, "fuzzy long");
    FK_CHECK(fstk_iter_next(it, 0, &h) == FSTK_HIT && h.len == FSTK_MAX_TERM && h.distance == 2, "fuzzy long hit");
    fstk_iter_free(it);
    free(img);
    free(big);

    /* max_image: exact size works, one byte less fails and stays failed */
    {
        set_t s = gen_set(&r, 300, 2, 6);
        set_value(&r, &s, 1);
        FK_CHECK(build(&s, &img, &full) == FSTK_OK, "build");
        free(img);
        img = NULL;
        for (i = 0; i < 2; i++) {
            int rc = FSTK_OK;
            size_t k;
            lim.max_term = 0;
            lim.max_image = full - i;
            b = fstk_builder_new(&lim);
            for (k = 0; !rc && k < s.n; k++)
                rc = fstk_builder_add(b, s.t[k].b, s.t[k].len, s.t[k].v);
            if (!rc)
                rc = fstk_builder_finish(b, &img, &len);
            FK_CHECK(rc == (i ? FSTK_E_LIMIT : FSTK_OK), "max_image-%zu rc %d", i, rc);
            if (i)
                FK_CHECK(fstk_builder_add(b, (const uint8_t*)"\xff\xff", 2, 1) == FSTK_E_LIMIT, "stays failed");
            else {
                free(img);
                img = NULL;
            }
            fstk_builder_free(b);
        }
        free_set(&s);
    }
}

static void test_faults(void)
{
    fk_rng_t r = fk_stream("faults");
    set_t s = gen_set(&r, 3000, 2, 9);
    long k, nomem = 0, swallowed = 0, base = t_live;
    set_value(&r, &s, 1);
    for (k = 0; k < 4000; k++) {
        fstk_builder_t* b;
        uint8_t* img = NULL;
        size_t len = 0, i;
        fstk_t f;
        fstk_iter_t *p = NULL, *z = NULL;
        int rc, hit;
        t_fail_at = k;
        t_allocs = 0;
        b = fstk_builder_new(NULL);
        rc = b ? FSTK_OK : FSTK_E_NOMEM;
        for (i = 0; !rc && i < s.n; i++)
            rc = fstk_builder_add(b, s.t[i].b, s.t[i].len, s.t[i].v);
        if (!rc)
            rc = fstk_builder_finish(b, &img, &len);
        if (rc == FSTK_E_NOMEM && b) {
            FK_CHECK(fstk_builder_add(b, (const uint8_t*)"\xff", 1, 0) == FSTK_E_NOMEM, "poisoned add k %ld", k);
            FK_CHECK(fstk_builder_finish(b, &img, &len) == FSTK_E_NOMEM, "poisoned finish k %ld", k);
        }
        fstk_builder_free(b);
        if (!rc)
            rc = fstk_open(&f, img, len);
        if (!rc)
            rc = fstk_prefix(&f, s.t[0].b, 0, &p);
        if (!rc)
            rc = fstk_fuzzy(&f, s.t[1].b, s.t[1].len, 1, 1, &z);
        hit = t_allocs > k;
        t_fail_at = -1;
        FK_CHECK(rc == FSTK_OK || rc == FSTK_E_NOMEM, "fault %ld rc %d", k, rc);
        swallowed += hit && rc == FSTK_OK;
        nomem += rc == FSTK_E_NOMEM;
        fstk_iter_free(p);
        fstk_iter_free(z);
        fstk_t_free(img);
        if (!hit)
            break;
    }
    /* finish shrinks the image with realloc; keeping the larger block is the one tolerated failure */
    FK_CHECK(k < 4000 && swallowed == 1 && nomem == k - 1 && nomem > 8, "fault sweep k %ld nomem %ld swallowed %ld", k, nomem, swallowed);
    FK_CHECK(t_live == base, "leak: %ld live blocks", t_live - base);
    free_set(&s);
}

static void test_replay(void)
{
    fk_rng_t r = fk_stream("replay");
    unsigned long it, rounds = fk_iters(20000);
    DIR* d = opendir("src/fuzz/corpus_fstk");
    struct dirent* e;
    static uint8_t buf[4096];
    unsigned files = 0;
    for (it = 0; it < rounds; it++) {
        size_t n = fk_size(&r, 600);
        uint8_t* in = need(malloc(n ? n : 1));
        fk_bytes(&r, in, n);
        LLVMFuzzerTestOneInput(in, n);
        free(in);
    }
    while (d && (e = readdir(d))) {
        char path[512];
        FILE* fp;
        size_t n;
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof path, "src/fuzz/corpus_fstk/%s", e->d_name);
        fp = fopen(path, "rb");
        if (!fp)
            continue;
        n = fread(buf, 1, sizeof buf, fp);
        fclose(fp);
        LLVMFuzzerTestOneInput(buf, n);
        files++;
    }
    if (d)
        closedir(d);
    else
        printf("replay: no src/fuzz/corpus_fstk (run.sh fstk-seeds writes it)\n");
    (void)files;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    fk_init("test_fstk_core");
    if (fk_only("utf8"))
        test_utf8();
    if (fk_only("golden"))
        test_golden();
    if (fk_only("handmade"))
        test_handmade();
    if (fk_only("limits"))
        test_limits();
    if (fk_only("faults"))
        test_faults();
    if (fk_only("hostile"))
        test_hostile();
    if (fk_only("differential"))
        test_differential();
    if (fk_only("replay"))
        test_replay();
    return fk_done("test_fstk_core");
}
