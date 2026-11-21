#ifndef DYN_SKETCHK_MODEL_H
#define DYN_SKETCHK_MODEL_H

#include "../core/dyn-hash.h"
#include "../core/sketchk/sketchk.h"
#include "../core/textk/textk.h"
#include "core/dyn-sat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t* h;
    size_t n, cap;
} skm_list_t;

typedef struct {
    uint8_t* p;
    size_t n, cap;
    size_t* at;
    size_t count, acap;
} skm_tokens_t;

static void* skm_grow(void* p, size_t want, size_t* cap, size_t elem)
{
    size_t c = *cap ? *cap : 64;
    if (want <= *cap)
        return p;
    while (c < want)
        c *= 2;
    p = realloc(p, dyn_sat_mul(c, elem));
    if (!p) {
        fprintf(stderr, "model out of memory\n");
        abort();
    }
    *cap = c;
    return p;
}

static void skm_push(skm_list_t* l, uint64_t h)
{
    l->h = skm_grow(l->h, l->n + 1, &l->cap, sizeof *l->h);
    l->h[l->n++] = h;
}

static void skm_bytes(skm_tokens_t* t, const uint8_t* p, size_t n)
{
    t->p = skm_grow(t->p, t->n + n, &t->cap, 1);
    memcpy(t->p + t->n, p, n);
    t->n += n;
}

static void skm_start(skm_tokens_t* t)
{
    t->at = skm_grow(t->at, t->count + 1, &t->acap, sizeof *t->at);
    t->at[t->count++] = t->n;
}

static size_t skm_utf8(uint8_t* o, uint32_t c)
{
    size_t k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4, i;
    static const uint8_t lead[5] = { 0, 0, 0xC0, 0xE0, 0xF0 };
    for (i = k; i-- > 1; c >>= 6)
        o[i] = (uint8_t)(0x80 | (c & 63));
    o[0] = (uint8_t)(lead[k] | c);
    return k;
}

static int skm_ideograph(uint32_t c)
{
    static const uint32_t r[4][2] = { { 0x3400, 0x4DBF }, { 0x4E00, 0x9FFF }, { 0xF900, 0xFAFF }, { 0x20000, 0x3FFFF } };
    unsigned i;
    for (i = 0; i < 4; i++)
        if (c >= r[i][0] && c <= r[i][1])
            return dyn_tk_gc(c) == DYN_TK_GC_LO;
    return 0;
}

static int skm_invisible(uint32_t c)
{
    return c == 0x34F || c == 0x115F || c == 0x1160 || c == 0x17B4 || c == 0x17B5 || (c >= 0x180B && c <= 0x180F) || (c >= 0xFE00 && c <= 0xFE0F)
        || (c >= 0x1F3FB && c <= 0x1F3FF) || (c >= 0xE0000 && c <= 0xE0FFF);
}

static void skm_features(const uint8_t* s, size_t n, int unit, unsigned size, uint64_t seed, skm_list_t* out)
{
    static skm_tokens_t t;
    uint8_t* norm = NULL;
    const uint8_t* p = s;
    size_t i = 0, len = n, m, first, nsh, k;
    int open = 0, gap = 0;
    t.n = 0;
    t.count = 0;
    out->n = 0;
    if (n) {
        int r = dyn_tk_normalize(DYN_TK_NFKC, s, n, &norm, &len);
        if (r < 0)
            abort();
        if (!r)
            p = norm;
        else
            len = n;
    }
    while (i < len) {
        uint32_t c = dyn_tk_utf8_next(p, len, &i);
        unsigned g = dyn_tk_gc(c);
        int solo = skm_ideograph(c) || (g == DYN_TK_GC_SO && c != 0xFFFD);
        int letter = !solo && (g == DYN_TK_GC_LU || g == DYN_TK_GC_LL || g == DYN_TK_GC_LT || g == DYN_TK_GC_LM || g == DYN_TK_GC_LO || g == DYN_TK_GC_ND
                         || g == DYN_TK_GC_NL || g == DYN_TK_GC_NO || g == DYN_TK_GC_PC);
        int mark = g == DYN_TK_GC_MN || g == DYN_TK_GC_MC || g == DYN_TK_GC_ME;
        uint8_t b[4];
        size_t l = skm_utf8(b, dyn_tk_lower(c));
        if ((g == DYN_TK_GC_CF && c != 0x200B) || skm_invisible(c))
            continue;
        if (mark && !open)
            continue;
        if (!solo && !letter && !mark) {
            open = 0;
            gap = 1;
            continue;
        }
        if (unit == DYN_SK_WORD) {
            if (solo || (!open || gap))
                skm_start(&t);
            skm_bytes(&t, b, l);
        } else {
            if (gap && t.count) {
                skm_start(&t);
                skm_bytes(&t, (const uint8_t*)" ", 1);
            }
            skm_start(&t);
            skm_bytes(&t, b, l);
        }
        gap = 0;
        open = !solo;
    }
    m = t.count < size ? t.count : size;
    nsh = t.count ? t.count - m + 1 : 0;
    skm_start(&t);
    t.count--;
    for (first = 0; first < nsh; first++) {
        if (unit == DYN_SK_CHAR) {
            skm_push(out, dyn_xxh64(t.p + t.at[first], t.at[first + m] - t.at[first], seed));
        } else {
            uint8_t le[8 * DYN_SK_MAX_SHINGLE];
            uint64_t h = 0;
            for (k = 0; k < m; k++) {
                size_t j;
                h = dyn_xxh64(t.p + t.at[first + k], t.at[first + k + 1] - t.at[first + k], seed);
                for (j = 0; j < 8; j++)
                    le[8 * k + j] = (uint8_t)(h >> (8 * j));
            }
            skm_push(out, m == 1 ? h : dyn_xxh64(le, 8 * m, seed));
        }
    }
    dyn_tk_free_buf(norm);
}

static uint64_t skm_mix(uint64_t z)
{
    z ^= z >> 30;
    z *= 0xBF58476D1CE4E5B9ull;
    z ^= z >> 27;
    z *= 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static uint64_t skm_unmix(uint64_t z)
{
    z ^= (z >> 31) ^ (z >> 62);
    z *= 0x319642B2D24D8EC3ull;
    z ^= (z >> 27) ^ (z >> 54);
    z *= 0x96DE1B173F119089ull;
    return z ^ (z >> 30) ^ (z >> 60);
}

static uint64_t skm_seedmix(uint64_t seed)
{
    return skm_mix(seed ^ 0x6A09E667F3BCC908ull);
}

static int skm_order(const void* a, const void* b)
{
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return (x > y) - (x < y);
}

static void skm_minhash(const uint64_t* h, size_t n, unsigned k, uint64_t seed, uint32_t* out)
{
    static struct { uint32_t round, value, print; } best[DYN_SK_MAX_HASHES];
    static uint8_t full[DYN_SK_MAX_HASHES];
    static uint64_t* set;
    static size_t cap;
    unsigned filled = 0, i, b;
    size_t a;
    memset(full, 0, k);
    if (n) {
        size_t w = 1;
        set = skm_grow(set, n, &cap, sizeof *set);
        memcpy(set, h, n * sizeof *set);
        qsort(set, n, sizeof *set, skm_order);
        for (a = 1; a < n; a++)
            if (set[a] != set[w - 1])
                set[w++] = set[a];
        n = w;
    }
    for (i = 0; i < 2 * k && filled < k; i++) {
        for (a = 0; a < n; a++) {
            uint64_t x = skm_mix(set[a] ^ skm_seedmix(seed)), y = skm_mix(x + (uint64_t)(i + 1) * 0x9E3779B97F4A7C15ull);
            uint32_t value = (uint32_t)y, print = (uint32_t)(x >> 32);
            if (print == 0xFFFFFFFFu)
                print = 0xFFFFFFFEu;
            b = i < k ? (unsigned)(((y >> 32) * (uint64_t)k) >> 32) : i - k;
            if (full[b] && (best[b].round < i || (best[b].round == i && (best[b].value < value || (best[b].value == value && best[b].print <= print)))))
                continue;
            filled += !full[b];
            full[b] = 1;
            best[b].round = i;
            best[b].value = value;
            best[b].print = print;
        }
    }
    for (b = 0; b < k; b++)
        out[b] = full[b] ? best[b].print : 0xFFFFFFFFu;
}

static void skm_counts(const uint64_t* h, size_t n, uint64_t count[64])
{
    size_t i;
    unsigned b;
    memset(count, 0, 64 * sizeof *count);
    for (i = 0; i < n; i++)
        for (b = 0; b < 64; b++)
            count[b] += (h[i] >> b) & 1;
}

static uint64_t skm_simhash(const uint64_t* h, const int32_t* w, size_t n)
{
    uint64_t v = 0;
    unsigned b;
    size_t i;
    for (b = 0; b < 64; b++) {
        int64_t sum = 0;
        for (i = 0; i < n; i++) {
            int64_t x = w ? w[i] : 1;
            sum += (h[i] >> b) & 1 ? x : -x;
        }
        if (sum > 0)
            v |= (uint64_t)1 << b;
    }
    return v;
}

#endif
