#include "common.h"
#include "core/simdk/simdk-scalar.c"
#include "core/dyn-utf8step.h"
#include "core/dyn-imapk.h"
#include "core/imapk/imapk-int.h"
#include "core/dyn-mailk.h"

simd_t simd;

#define MAXN 5

static int in(uint8_t c, uint8_t a, uint8_t b) { return c >= a && c <= b; }

static int m_len(const uint8_t* p, size_t n)
{
    uint8_t c;
    if (n == 0)
        return 0;
    c = p[0];
    if (c <= 0x7F)
        return 1;
    if (in(c, 0xC2, 0xDF))
        return n >= 2 && in(p[1], 0x80, 0xBF) ? 2 : 0;
    if (c == 0xE0)
        return n >= 3 && in(p[1], 0xA0, 0xBF) && in(p[2], 0x80, 0xBF) ? 3 : 0;
    if (in(c, 0xE1, 0xEC) || c == 0xEE || c == 0xEF)
        return n >= 3 && in(p[1], 0x80, 0xBF) && in(p[2], 0x80, 0xBF) ? 3 : 0;
    if (c == 0xED)
        return n >= 3 && in(p[1], 0x80, 0x9F) && in(p[2], 0x80, 0xBF) ? 3 : 0;
    if (c == 0xF0)
        return n >= 4 && in(p[1], 0x90, 0xBF) && in(p[2], 0x80, 0xBF) && in(p[3], 0x80, 0xBF) ? 4 : 0;
    if (in(c, 0xF1, 0xF3))
        return n >= 4 && in(p[1], 0x80, 0xBF) && in(p[2], 0x80, 0xBF) && in(p[3], 0x80, 0xBF) ? 4 : 0;
    if (c == 0xF4)
        return n >= 4 && in(p[1], 0x80, 0x8F) && in(p[2], 0x80, 0xBF) && in(p[3], 0x80, 0xBF) ? 4 : 0;
    return 0;
}

static uint32_t m_cp(const uint8_t* p, int k)
{
    if (k == 1)
        return p[0];
    if (k == 2)
        return ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
    if (k == 3)
        return ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    return ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
}

void h_utf8_len(void)
{
    FV_BUF(b, n, MAXN);
    int want = m_len(b, n), got = mailk_utf8_len(b, n);
    uint32_t cp = 0;
    int k;
    __CPROVER_assert(got == want, "mailk_utf8_len equals the Unicode table 3-7 model");
    k = imapk__utf8_cp(b, n, &cp);
    __CPROVER_assert(k == want, "imapk__utf8_cp length equals the model");
    if (k > 0)
        __CPROVER_assert(cp == m_cp(b, k), "imapk__utf8_cp scalar value equals the model");
}

void h_utf8_validate(void)
{
    FV_BUF(b, n, MAXN);
    size_t i = 0, r = simd_scalar_validate_utf8(b, n);
    int k;
    while (i < n && (k = m_len(b + i, n - i)) > 0)
        i += (size_t)k;
    __CPROVER_assert(r == i, "validate returns the offset of the first ill-formed byte");
}

void h_utf8_next(void)
{
    FV_BUF(b, n, MAXN);
    int wtf8 = nondet_int() & 1;
    const uint8_t* np = NULL;
    uint32_t cp;
    int k;
    __CPROVER_assume(n >= 1);
    cp = dyn_utf8_next(b, b + n, wtf8, &np);
    __CPROVER_assert(np > b && np <= b + n, "step advances and stays inside the input");
    k = m_len(b, n);
    if (k > 0) {
        __CPROVER_assert(np == b + k && cp == m_cp(b, k), "well-formed sequence decodes to the model");
    } else if (!wtf8) {
        __CPROVER_assert(cp == 0xFFFD, "ill-formed prefix gives one replacement character");
    } else {
        __CPROVER_assert(cp == 0xFFFD || (cp >= 0xD800 && cp <= 0xDFFF), "wtf8 yields replacement or a surrogate unit");
    }
}

static size_t put_cp(uint8_t* o, uint32_t cp)
{
    if (cp < 0x80) {
        o[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (uint8_t)(0xC0 | (cp >> 6));
        o[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (uint8_t)(0xE0 | (cp >> 12));
        o[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | (cp >> 18));
    o[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (uint8_t)(0x80 | (cp & 0x3F));
    return 4;
}

static void* fv_arena(void* ud, void* p, size_t n)
{
    (void)p;
    return n == 0 || n > 64 ? NULL : ud;
}

static void fv_buf_init(imapk_buf_t* b, uint8_t* arena)
{
    imapk_cfg_t cfg;
    imapk_cfg_default(&cfg);
    cfg.realloc_fn = fv_arena;
    cfg.ud = arena;
    imapk_buf_init(b, &cfg);
}

#ifndef NCP
#define NCP 1
#endif
#ifndef C0
#define C0 0
#endif
#ifndef C1
#define C1 0
#endif

static void pick_cp(uint32_t* cp, int cls)
{
    *cp = nondet_u32();
    if (cls == 0)
        __CPROVER_assume(*cp >= 0x20 && *cp <= 0x7e);
    else if (cls == 1)
        __CPROVER_assume((*cp >= 1 && *cp <= 0x1f) || *cp == 0x7f);
    else if (cls == 2)
        __CPROVER_assume(*cp >= 0x80 && *cp <= 0x7ff);
    else if (cls == 3)
        __CPROVER_assume(*cp >= 0x800 && *cp <= 0xFFFF && !(*cp >= 0xD800 && *cp <= 0xDFFF));
    else
        __CPROVER_assume(*cp >= 0x10000 && *cp <= 0x10FFFF);
}

void h_mutf7_round(void)
{
    uint8_t b[8], ae[64], ad[64];
    size_t n = 0, k;
    imapk_buf_t e, d;
    uint32_t cp;
    pick_cp(&cp, C0);
    n += put_cp(b + n, cp);
    if (NCP > 1) {
        pick_cp(&cp, C1);
        n += put_cp(b + n, cp);
    }
    fv_buf_init(&e, ae);
    fv_buf_init(&d, ad);
    __CPROVER_assert(imapk_mutf7_encode(&e, (const char*)b, n) == IMAPK_OK, "valid text encodes");
    __CPROVER_assert(e.n <= 8 * NCP, "encoded length bound");
    for (k = 0; k < 8 * NCP; k++)
        if (k < e.n)
            __CPROVER_assert((uint8_t)e.p[k] >= 0x20 && (uint8_t)e.p[k] <= 0x7e, "output is printable ASCII");
    __CPROVER_assert(imapk_mutf7_decode(&d, e.p, e.n) == IMAPK_OK, "own output decodes");
    __CPROVER_assert(d.n == n && memcmp(d.p, b, n) == 0, "mUTF-7 round trip");
    imapk_buf_free(&e);
    imapk_buf_free(&d);
}

#ifndef ND
#define ND 6
#endif
#ifndef RESTRICT
#define RESTRICT 0
#endif

void h_mutf7_decode(void)
{
    uint8_t b[ND];
    size_t n = ND, k;
    imapk_buf_t e, d;
    uint8_t ae[64], ad[64];
    int rc;
    for (k = 0; k < n; k++) {
        b[k] = nondet_u8();
        __CPROVER_assume(b[k] >= 0x20 && b[k] <= 0x7e);
        if (RESTRICT)
            __CPROVER_assume(b[k] == '&' || b[k] == '-' || b[k] == 'A' || b[k] == 'O' || b[k] == 'k' || b[k] == 'E' || b[k] == '8' || b[k] == '+' || b[k] == ',');
    }
    fv_buf_init(&e, ae);
    fv_buf_init(&d, ad);
    rc = imapk_mutf7_decode(&d, (const char*)b, n);
    if (rc == IMAPK_OK) {
        __CPROVER_assert(imapk_mutf7_encode(&e, d.p ? d.p : "", d.n) == IMAPK_OK, "decoded text re-encodes");
        __CPROVER_assert(e.n == n && memcmp(e.p, b, n) == 0, "decoder accepts only the canonical form");
    }
    imapk_buf_free(&e);
    imapk_buf_free(&d);
}
