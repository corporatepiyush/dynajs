#include "core/dyn-fstk.h"
#include "core/dyn-hash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define MUST(c)                                                  \
    do {                                                         \
        if (!(c)) {                                              \
            fprintf(stderr, "fuzz_fstk oracle: line %d\n", __LINE__); \
            abort();                                             \
        }                                                        \
    } while (0)

#define N_TERMS 48
#define T_MAX 40

typedef struct {
    uint8_t b[T_MAX];
    size_t len;
    uint64_t v;
} term_t;

/* Reference decoder: value and length checks on the decoded scalar, no shared tables with the kernel. */
static int ref_decode(const uint8_t* s, size_t n, uint32_t* out)
{
    size_t i = 0;
    int m = 0;
    while (i < n) {
        unsigned c = s[i], k = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : 9;
        uint32_t cp = k == 0 ? c : c & (0x3Fu >> k);
        size_t j;
        if (k == 9 || k >= n - i)
            return -1;
        for (j = 1; j <= k; j++) {
            if ((s[i + j] & 0xC0) != 0x80)
                return -1;
            cp = (cp << 6) | (s[i + j] & 0x3F);
        }
        if ((k == 1 && cp < 0x80) || (k == 2 && cp < 0x800) || (k == 3 && cp < 0x10000) || cp > 0x10FFFF
            || (cp >= 0xD800 && cp <= 0xDFFF))
            return -1;
        out[m++] = cp;
        i += k + 1;
    }
    return m;
}

static unsigned ref_distance(const uint32_t* a, int n, const uint32_t* b, int m, int trans)
{
    static unsigned d[T_MAX + 1][T_MAX + 1];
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

static int term_cmp(const void* pa, const void* pb)
{
    const term_t* a = pa;
    const term_t* b = pb;
    int c = memcmp(a->b, b->b, a->len < b->len ? a->len : b->len);
    return c ? c : (a->len > b->len) - (a->len < b->len);
}

/* Fuzzy results equal the brute force over the model, in order. */
static void check_fuzzy(const fstk_t* f, const term_t* t, size_t n, const uint8_t* q, size_t qlen, unsigned k, int trans)
{
    uint32_t qc[T_MAX], tc[T_MAX];
    int qm = ref_decode(q, qlen, qc), tm;
    fstk_iter_t* it = NULL;
    fstk_hit_t h;
    size_t i;
    int rc = fstk_fuzzy(f, q, qlen, k, trans, &it);

    if (qm < 0) {
        MUST(rc == FSTK_E_UTF8 && !it);
        return;
    }
    if (rc == FSTK_E_NOMEM)
        return;
    MUST(rc == FSTK_OK);
    for (i = 0; i < n; i++) {
        unsigned d;
        tm = ref_decode(t[i].b, t[i].len, tc);
        if (tm < 0)
            continue;
        d = ref_distance(tc, tm, qc, qm, trans);
        if (d > k)
            continue;
        MUST(fstk_iter_next(it, 0, &h) == FSTK_HIT);
        MUST(h.len == t[i].len && !memcmp(h.term, t[i].b, h.len) && h.value == t[i].v && h.distance == d);
    }
    MUST(fstk_iter_next(it, 0, &h) == FSTK_DONE);
    fstk_iter_free(it);
}

static void check_prefix(const fstk_t* f, const term_t* t, size_t n, const uint8_t* p, size_t plen, size_t budget)
{
    fstk_iter_t* it = NULL;
    fstk_hit_t h;
    size_t i, spins = 0;
    int rc = fstk_prefix(f, p, plen, &it);

    if (rc == FSTK_E_NOMEM)
        return;
    MUST(rc == FSTK_OK);
    for (i = 0; i < n; i++) {
        if (t[i].len < plen || memcmp(t[i].b, p, plen))
            continue;
        while ((rc = fstk_iter_next(it, budget, &h)) == FSTK_MORE)
            MUST(++spins < 100000);
        MUST(rc == FSTK_HIT && h.len == t[i].len && !memcmp(h.term, t[i].b, h.len) && h.value == t[i].v);
    }
    while ((rc = fstk_iter_next(it, budget, &h)) == FSTK_MORE)
        MUST(++spins < 100000);
    MUST(rc == FSTK_DONE);
    fstk_iter_free(it);
}

static size_t parse_term(const uint8_t** pp, const uint8_t* end, unsigned alpha, term_t* t)
{
    static const char* const sym[] = { "a", "b", "c", "\xc3\xa9", "\xe4\xb8\xad", "\xf0\x9f\x98\x80", "\xef\xbf\xbd", "d" };
    const uint8_t* p = *pp;
    size_t n, i;
    if (p >= end)
        return 0;
    n = *p++ % 12u;
    t->len = 0;
    for (i = 0; i < n && p < end; i++, p++) {
        if (alpha == 0) {
            t->b[t->len++] = *p;
        } else {
            const char* s = sym[alpha == 1 ? *p % 3u : *p & 7u];
            size_t k = strlen(s);
            if (t->len + k > T_MAX)
                break;
            memcpy(t->b + t->len, s, k);
            t->len += k;
        }
    }
    t->v = p < end ? *p++ : 7;
    if (t->v > 250)
        t->v = UINT64_MAX - (255 - t->v);
    *pp = p;
    return 1;
}

static void run_model(const uint8_t* data, size_t size)
{
    static term_t t[N_TERMS];
    const uint8_t* p = data + 2;
    const uint8_t* end = data + size;
    unsigned alpha = (data[0] >> 2) % 3u, k = (data[0] >> 4) % 3u, trans = (data[0] >> 6) & 1u;
    term_t q;
    size_t n = 0, i, w = 0, ilen = 0;
    fstk_builder_t* b;
    uint8_t* img = NULL;
    fstk_t f;
    uint64_t v;

    if (size < 2 || !parse_term(&p, end, alpha, &q))
        return;
    while (n < N_TERMS && parse_term(&p, end, alpha, &t[n]))
        n++;
    b = fstk_builder_new(NULL);
    if (!b)
        return;
    if (data[0] & 0x80) {
        /* unsorted input: exactly the terms above the last accepted one go in */
        for (i = 0; i < n; i++) {
            int want = !w || term_cmp(&t[i], &t[w - 1]) > 0;
            int rc = fstk_builder_add(b, t[i].b, t[i].len, t[i].v);
            if (rc == FSTK_E_NOMEM)
                goto done;
            MUST(rc == (want ? FSTK_OK : FSTK_E_ORDER));
            if (want)
                t[w++] = t[i];
        }
    } else {
        qsort(t, n, sizeof t[0], term_cmp);
        for (i = 0; i < n; i++) {
            if (w && !term_cmp(&t[i], &t[w - 1]))
                continue;
            t[w] = t[i];
            if (fstk_builder_add(b, t[w].b, t[w].len, t[w].v) != FSTK_OK)
                goto done;
            w++;
        }
    }
    n = w;
    if (fstk_builder_finish(b, &img, &ilen) != FSTK_OK)
        goto done;
    {
        int rc = fstk_open(&f, img, ilen);
        if (rc == FSTK_E_NOMEM)
            goto done;
        MUST(rc == FSTK_OK && f.n_terms == n);
    }
    {
        fstk_t g;
        uint32_t cp[T_MAX];
        int valid = 1, rc;
        for (i = 0; i < n; i++)
            valid &= ref_decode(t[i].b, t[i].len, cp) >= 0;
        rc = fstk_open_utf8(&g, img, ilen);
        MUST(rc == FSTK_E_NOMEM || rc == (valid ? FSTK_OK : FSTK_E_FORMAT));
    }
    for (i = 0; i < n; i++)
        MUST(fstk_get(&f, t[i].b, t[i].len, &v) == 1 && v == t[i].v);
    {
        int found = 0;
        for (i = 0; i < n; i++)
            found |= !term_cmp(&q, &t[i]);
        MUST(fstk_get(&f, q.b, q.len, &v) == found);
    }
    check_prefix(&f, t, n, q.b, data[1] % (q.len + 1), data[1] >> 5);
    check_prefix(&f, t, n, q.b, 0, 0);
    check_fuzzy(&f, t, n, q.b, q.len, k, (int)trans);
done:
    free(img);
    fstk_builder_free(b);
}

/* A validated image must enumerate exactly n_terms ascending terms that all look up to their values. */
static void check_opened(const fstk_t* f, const uint8_t* q, size_t qlen, unsigned k, int trans)
{
    static term_t t[N_TERMS];
    fstk_iter_t* it = NULL;
    fstk_hit_t h;
    size_t n = 0, steps = 0;
    uint64_t v;
    int rc = fstk_prefix(f, NULL, 0, &it);

    if (rc == FSTK_E_NOMEM)
        return;
    MUST(rc == FSTK_OK);
    while (n < N_TERMS && steps++ < 4096) {
        rc = fstk_iter_next(it, 16, &h);
        if (rc == FSTK_MORE)
            continue;
        if (rc != FSTK_HIT)
            break;
        MUST(fstk_get(f, h.term, h.len, &v) == 1 && v == h.value);
        if (h.len > T_MAX)
            break;
        t[n].len = h.len;
        memcpy(t[n].b, h.term, h.len);
        t[n].v = h.value;
        MUST(!n || term_cmp(&t[n - 1], &t[n]) < 0);
        n++;
    }
    MUST(rc >= 0);
    fstk_iter_free(it);
    if (rc == FSTK_DONE) {
        MUST(n == f->n_terms);
        check_fuzzy(f, t, n, q, qlen, k, trans);
    }
}

static void walk_unchecked(const fstk_t* f, const uint8_t* q, size_t qlen, unsigned k, int trans)
{
    fstk_iter_t* it[2] = { NULL, NULL };
    fstk_hit_t h;
    uint64_t v;
    unsigned i, n;

    fstk_get(f, q, qlen, &v);
    fstk_prefix(f, q, qlen / 2, &it[0]);
    fstk_fuzzy(f, q, qlen, k, trans, &it[1]);
    for (i = 0; i < 2; i++) {
        for (n = 0; it[i] && n < 256; n++) {
            int rc = fstk_iter_next(it[i], 64, &h);
            if (rc == FSTK_DONE || rc < 0)
                break;
            if (rc == FSTK_HIT) {
                MUST(h.len <= f->max_len);
                if (h.len)
                    v ^= (uint64_t)h.term[0] + h.term[h.len - 1];
            }
        }
        fstk_iter_free(it[i]);
    }
}

static void le(uint8_t* p, uint64_t v, unsigned w)
{
    unsigned i;
    for (i = 0; i < w; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* data[1] = query length, then the query, then the image. */
static void run_image(const uint8_t* data, size_t size)
{
    unsigned k = (data[0] >> 4) % 3u, trans = (data[0] >> 6) & 1u;
    size_t qlen, ilen;
    const uint8_t* q;
    uint8_t* img;
    fstk_t f;

    if (size < 2)
        return;
    qlen = data[1] % 16u;
    if (qlen > size - 2)
        qlen = size - 2;
    q = data + 2;
    ilen = size - 2 - qlen;
    img = malloc(ilen ? ilen : 1);
    if (!img)
        return;
    if (ilen)
        memcpy(img, q + qlen, ilen);
    if ((data[0] & 4) && ilen > 40) {
        uint32_t crc;
        memcpy(img, "DYNAFST1", 8);
        le(img + 24, ilen - 40, 8);
        le(img + 36, 0, 4);
        crc = dyn_crc32c(img, 32);
        le(img + 32, dyn_crc32c_update(crc, img + 40, ilen - 40), 4);
    }
    if (fstk_open_utf8(&f, img, ilen) == FSTK_OK) {
        static uint32_t cp[FSTK_MAX_TERM];
        fstk_iter_t* it;
        fstk_hit_t h;
        int left = 64;
        if (fstk_prefix(&f, NULL, 0, &it) == FSTK_OK) {
            while (left-- && fstk_iter_next(it, 4096, &h) == FSTK_HIT)
                MUST(ref_decode(h.term, h.len, cp) >= 0);
            fstk_iter_free(it);
        }
        MUST(fstk_open(&f, img, ilen) != FSTK_E_FORMAT);
    }
    if (fstk_open(&f, img, ilen) == FSTK_OK)
        check_opened(&f, q, qlen, k, (int)trans);
    if (fstk_attach(&f, img, ilen) == FSTK_OK)
        walk_unchecked(&f, q, qlen, k, (int)trans);
    free(img);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (!size)
        return 0;
    if ((data[0] & 3) == 0)
        run_image(data, size);
    else
        run_model(data, size);
    return 0;
}
