#include "sketchk.h"
#include "../dyn-hash.h"
#include "../textk/textk.h"

#include <stdlib.h>
#include <string.h>

#define SK_WORD_INLINE 128u
#define SK_WINDOW 256u
#define SK_RING (DYN_SK_MAX_SHINGLE - 1u)

_Static_assert((DYN_SK_MAX_SHINGLE & SK_RING) == 0, "the token ring is indexed by masking");

static const uint8_t sk_fold[128] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 0, 0, 0, 0, 0, 0,
    0, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
    112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 0, 0, 0, 0, 95,
    0, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
    112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 0, 0, 0, 0, 0,
};

enum { SK_SEP, SK_LETTER, SK_MARK, SK_SOLO, SK_IGNORE };

typedef struct {
    const dyn_sk_featopt_t* o;
    dyn_sk_feat_fn fn;
    void* ctx;
    int rc;
    int open;
    int gap;
    unsigned nout;
    uint64_t ntok;
    size_t wn;
    size_t wcap;
    uint8_t* w;
    size_t cn;
    uint64_t ring[DYN_SK_MAX_SHINGLE];
    uint32_t start[DYN_SK_MAX_SHINGLE];
    uint8_t winline[SK_WORD_INLINE];
    uint8_t window[SK_WINDOW];
    uint64_t out[DYN_SK_BATCH];
} sk_feat_t;

static void sk_flush(sk_feat_t* f)
{
    if (!f->rc && f->fn(f->ctx, f->out, f->nout))
        f->rc = DYN_SK_STOP;
    f->nout = 0;
}

static void sk_emit(sk_feat_t* f, uint64_t h)
{
    f->out[f->nout++] = h;
    if (f->nout == DYN_SK_BATCH)
        sk_flush(f);
}

static inline uint64_t sk_rotl(uint64_t x, unsigned r)
{
    return (x << r) | (x >> (64u - r));
}

static inline uint64_t sk_shingle_short(const sk_feat_t* f, uint64_t first, unsigned m)
{
    const uint64_t p1 = 0x9E3779B185EBCA87ull, p2 = 0xC2B2AE3D27D4EB4Full, p3 = 0x165667B19E3779F9ull, p4 = 0x85EBCA77C2B2AE63ull, p5 = 0x27D4EB2F165667C5ull;
    uint64_t h = f->o->seed + p5 + 8u * m;
    unsigned i;
    for (i = 0; i < m; i++) {
        h ^= sk_rotl(f->ring[(first + i) & SK_RING] * p2, 31) * p1;
        h = sk_rotl(h, 27) * p1 + p4;
    }
    h ^= h >> 33;
    h *= p2;
    h ^= h >> 29;
    h *= p3;
    return h ^ (h >> 32);
}

static uint64_t sk_shingle(const sk_feat_t* f, uint64_t first, unsigned m)
{
    uint8_t b[8 * DYN_SK_MAX_SHINGLE];
    unsigned i, k;
    if (m == 1)
        return f->ring[first & SK_RING];
    if (m < 4)
        return sk_shingle_short(f, first, m);
    for (i = 0; i < m; i++) {
        uint64_t h = f->ring[(first + i) & SK_RING];
        for (k = 0; k < 8; k++)
            b[8 * i + k] = (uint8_t)(h >> (8 * k));
    }
    return dyn_xxh64(b, 8 * (size_t)m, f->o->seed);
}

static void sk_token(sk_feat_t* f, uint64_t h)
{
    unsigned size = f->o->size;
    f->ring[f->ntok & SK_RING] = h;
    f->ntok++;
    if (f->ntok >= size)
        sk_emit(f, sk_shingle(f, f->ntok - size, size));
}

static void sk_word_end(sk_feat_t* f)
{
    if (f->wn) {
        sk_token(f, dyn_xxh64_short(f->w, f->wn, f->o->seed));
        f->wn = 0;
    }
}

static uint8_t* sk_word_room(sk_feat_t* f, size_t add)
{
    size_t cap = f->wcap;
    uint8_t* p;
    if (add <= f->wcap - f->wn)
        return f->w + f->wn;
    while (cap - f->wn < add) {
        if (cap > SIZE_MAX / 2) {
            f->rc = DYN_SK_E_NOMEM;
            return NULL;
        }
        cap *= 2;
    }
    p = f->w == f->winline ? malloc(cap) : realloc(f->w, cap);
    if (!p) {
        f->rc = DYN_SK_E_NOMEM;
        return NULL;
    }
    if (f->w == f->winline)
        memcpy(p, f->winline, f->wn);
    f->w = p;
    f->wcap = cap;
    return p + f->wn;
}

static void sk_unit(sk_feat_t* f, const uint8_t p[4], size_t n)
{
    unsigned size = f->o->size;
    size_t i;
    if (f->cn + 4 > SK_WINDOW) {
        uint32_t keep = size > 1 ? f->start[(f->ntok - (size - 1)) & SK_RING] : (uint32_t)f->cn;
        memmove(f->window, f->window + keep, f->cn - keep);
        f->cn -= keep;
        for (i = 0; i < DYN_SK_MAX_SHINGLE; i++)
            f->start[i] -= keep;
    }
    f->start[f->ntok & SK_RING] = (uint32_t)f->cn;
    memcpy(f->window + f->cn, p, 4);
    f->cn += n;
    f->ntok++;
    if (f->ntok >= size) {
        uint32_t at = f->start[(f->ntok - size) & SK_RING];
        sk_emit(f, dyn_xxh64_short(f->window + at, f->cn - at, f->o->seed));
    }
}

static void sk_char(sk_feat_t* f, const uint8_t p[4], size_t n)
{
    static const uint8_t space[4] = { ' ' };
    if (f->gap && f->ntok)
        sk_unit(f, space, 1);
    f->gap = 0;
    sk_unit(f, p, n);
}

static void sk_break(sk_feat_t* f)
{
    f->open = 0;
    f->gap = 1;
    if (f->o->unit == DYN_SK_WORD)
        sk_word_end(f);
}

static int sk_within(uint32_t cp, const uint32_t (*r)[2], size_t n)
{
    size_t i;
    for (i = 0; i < n && cp >= r[i][0]; i++)
        if (cp <= r[i][1])
            return 1;
    return 0;
}

static const uint32_t sk_skipped[][2] = { { 0x34F, 0x34F }, { 0x115F, 0x1160 }, { 0x17B4, 0x17B5 }, { 0x180B, 0x180F }, { 0xFE00, 0xFE0F }, { 0x1F3FB, 0x1F3FF },
    { 0xE0000, 0xE0FFF } };

static const uint32_t sk_starts[][2] = { { 0x391, 0x3C9 }, { 0x410, 0x44F }, { 0xE01, 0xE2E }, { 0x1100, 0x1112 }, { 0x3000, 0x3002 }, { 0x3041, 0x3096 },
    { 0x30A1, 0x30FA }, { 0x3400, 0x4DBF }, { 0x4E00, 0x9FFF }, { 0xAC00, 0xD7A3 }, { 0xFF01, 0xFF5E }, { 0xFF66, 0xFF9D } };

static int sk_class(uint32_t cp)
{
    unsigned gc;
    if (cp == 0xFFFDu)
        return SK_SEP;
    if ((cp < 0x1810u || cp >= 0xFE00u) && sk_within(cp, sk_skipped, sizeof sk_skipped / sizeof sk_skipped[0]))
        return SK_IGNORE;
    gc = dyn_tk_gc(cp);
    if (gc == DYN_TK_GC_LO && ((cp >= 0x3400u && cp <= 0x4DBFu) || (cp >= 0x4E00u && cp <= 0x9FFFu) || (cp >= 0xF900u && cp <= 0xFAFFu) || (cp >= 0x20000u && cp <= 0x3FFFFu)))
        return SK_SOLO;
    if (gc <= DYN_TK_GC_LO || (gc >= DYN_TK_GC_ND && gc <= DYN_TK_GC_PC))
        return SK_LETTER;
    if (gc <= DYN_TK_GC_ME)
        return SK_MARK;
    if (gc == DYN_TK_GC_SO)
        return SK_SOLO;
    if (gc == DYN_TK_GC_CF && cp != 0x200Bu)
        return SK_IGNORE;
    return SK_SEP;
}

static size_t sk_put(uint8_t* o, uint32_t c)
{
    if (c < 0x80u) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800u) {
        o[0] = (uint8_t)(0xC0u | (c >> 6));
        o[1] = (uint8_t)(0x80u | (c & 63u));
        return 2;
    }
    if (c < 0x10000u) {
        o[0] = (uint8_t)(0xE0u | (c >> 12));
        o[1] = (uint8_t)(0x80u | ((c >> 6) & 63u));
        o[2] = (uint8_t)(0x80u | (c & 63u));
        return 3;
    }
    o[0] = (uint8_t)(0xF0u | (c >> 18));
    o[1] = (uint8_t)(0x80u | ((c >> 12) & 63u));
    o[2] = (uint8_t)(0x80u | ((c >> 6) & 63u));
    o[3] = (uint8_t)(0x80u | (c & 63u));
    return 4;
}

static void sk_keep(sk_feat_t* f, uint32_t cp)
{
    uint8_t b[4] = { 0 };
    size_t n = sk_put(b, dyn_tk_lower(cp));
    if (f->o->unit == DYN_SK_CHAR) {
        sk_char(f, b, n);
    } else {
        uint8_t* d = sk_word_room(f, n);
        if (d) {
            memcpy(d, b, n);
            f->wn += n;
        }
    }
}

static size_t sk_ascii(sk_feat_t* f, const uint8_t* p, size_t i, size_t end)
{
    size_t j = i;
    if (!sk_fold[p[i]]) {
        do
            j++;
        while (j < end && p[j] < 0x80u && !sk_fold[p[j]]);
        sk_break(f);
        return j;
    }
    f->open = 1;
    if (f->o->unit == DYN_SK_CHAR) {
        for (; j < end && p[j] < 0x80u && sk_fold[p[j]] && !f->rc; j++) {
            uint8_t b[4] = { sk_fold[p[j]] };
            sk_char(f, b, 1);
        }
        return j;
    }
    while (j < end && p[j] < 0x80u && sk_fold[p[j]]) {
        uint8_t* d = sk_word_room(f, 1);
        size_t k, room = f->wcap - f->wn;
        if (!d)
            break;
        if (room > end - j)
            room = end - j;
        for (k = 0; k < room && p[j + k] < 0x80u && sk_fold[p[j + k]]; k++)
            d[k] = sk_fold[p[j + k]];
        f->wn += k;
        j += k;
    }
    return j;
}

static void sk_text(sk_feat_t* f, const uint8_t* p, size_t n, size_t poll)
{
    size_t i = 0;
    while (i < n && !f->rc) {
        size_t end = n - i > poll ? i + poll : n;
        while (i < end && !f->rc) {
            uint32_t cp;
            if (p[i] < 0x80u) {
                i = sk_ascii(f, p, i, end);
                continue;
            }
            cp = dyn_tk_utf8_next(p, n, &i);
            switch (sk_class(cp)) {
            case SK_LETTER:
                f->open = 1;
                sk_keep(f, cp);
                break;
            case SK_MARK:
                if (f->open)
                    sk_keep(f, cp);
                break;
            case SK_SOLO:
                f->open = 0;
                if (f->o->unit == DYN_SK_WORD)
                    sk_word_end(f);
                sk_keep(f, cp);
                if (f->o->unit == DYN_SK_WORD)
                    sk_word_end(f);
                break;
            case SK_SEP:
                sk_break(f);
                break;
            default:
                break;
            }
        }
        sk_flush(f);
    }
}

static size_t sk_cut(const uint8_t* s, size_t n, size_t at)
{
    size_t i;
    for (i = at; i < n; i++) {
        size_t k = i;
        if (s[i] < 0x80u)
            return i;
        if (s[i] >= 0xC0u && sk_within(dyn_tk_utf8_next(s, n, &k), sk_starts, sizeof sk_starts / sizeof sk_starts[0]))
            return i;
    }
    return n;
}

static void sk_finish(sk_feat_t* f)
{
    unsigned size = f->o->size;
    if (f->o->unit == DYN_SK_WORD) {
        sk_word_end(f);
        if (f->ntok && f->ntok < size)
            sk_emit(f, sk_shingle(f, 0, (unsigned)f->ntok));
    } else if (f->ntok && f->ntok < size) {
        sk_emit(f, dyn_xxh64(f->window, f->cn, f->o->seed));
    }
    if (f->nout)
        sk_flush(f);
}

int dyn_sk_features(const uint8_t* s, size_t n, const dyn_sk_featopt_t* o, dyn_sk_feat_fn fn, void* ctx)
{
    sk_feat_t f;
    size_t pos = 0, chunk;
    if (!o || !fn || (!s && n) || (o->unit != DYN_SK_WORD && o->unit != DYN_SK_CHAR) || !o->size || o->size > DYN_SK_MAX_SHINGLE)
        return DYN_SK_E_ARG;
    chunk = o->chunk ? o->chunk : DYN_SK_CHUNK;
    f.o = o;
    f.fn = fn;
    f.ctx = ctx;
    f.rc = DYN_SK_OK;
    f.open = 0;
    f.gap = 0;
    f.nout = 0;
    f.ntok = 0;
    f.wn = 0;
    f.wcap = SK_WORD_INLINE;
    f.w = f.winline;
    f.cn = 0;
    memset(f.start, 0, sizeof f.start);
    while (pos < n && !f.rc) {
        size_t end = n - pos > chunk ? sk_cut(s, n, pos + chunk) : n;
        uint8_t* norm = NULL;
        size_t nn = 0;
        int r = dyn_tk_normalize(DYN_TK_NFKC, s + pos, end - pos, &norm, &nn);
        if (r < 0) {
            f.rc = DYN_SK_E_NOMEM;
            break;
        }
        if (r)
            sk_text(&f, s + pos, end - pos, chunk);
        else
            sk_text(&f, norm, nn, chunk);
        dyn_tk_free_buf(norm);
        pos = end;
    }
    if (!f.rc)
        sk_finish(&f);
    if (f.w != f.winline)
        free(f.w);
    return f.rc;
}
