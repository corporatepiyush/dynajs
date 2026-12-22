#ifndef TEXTK_MODEL_H
#define TEXTK_MODEL_H

#include "../core/textk/textk.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t** tok;
    size_t* len;
    uint32_t n;
} tkm_vocab_t;

typedef struct {
    uint64_t s;
} tkm_rng_t;

static inline uint64_t tkm_next(tkm_rng_t* r)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static inline uint32_t tkm_below(tkm_rng_t* r, uint32_t n)
{
    return n ? (uint32_t)(((tkm_next(r) >> 32) * (uint64_t)n) >> 32) : 0;
}

static inline long tkm_find(const tkm_vocab_t* v, const uint8_t* p, size_t n)
{
    uint32_t i;
    for (i = 0; i < v->n; i++)
        if (v->len[i] == n && memcmp(v->tok[i], p, n) == 0)
            return (long)i;
    return -1;
}

static inline void tkm_free(tkm_vocab_t* v)
{
    uint32_t i;
    for (i = 0; i < v->n; i++)
        free(v->tok[i]);
    free(v->tok);
    free(v->len);
    memset(v, 0, sizeof *v);
}

static inline size_t tkm_b64(const uint8_t* p, size_t n, char* out)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i, o = 0;
    for (i = 0; i < n; i += 3) {
        uint32_t x = (uint32_t)p[i] << 16;
        if (i + 1 < n)
            x |= (uint32_t)p[i + 1] << 8;
        if (i + 2 < n)
            x |= p[i + 2];
        out[o++] = A[(x >> 18) & 63];
        out[o++] = A[(x >> 12) & 63];
        out[o++] = i + 1 < n ? A[(x >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? A[x & 63] : '=';
    }
    return o;
}

static inline char* tkm_serialize(const tkm_vocab_t* v, size_t* outn, int crlf)
{
    size_t cap = 64, n = 0;
    uint32_t i;
    char* b;
    for (i = 0; i < v->n; i++)
        cap += v->len[i] * 2 + 40;
    b = (char*)malloc(cap);
    if (!b)
        return NULL;
    for (i = 0; i < v->n; i++) {
        n += tkm_b64(v->tok[i], v->len[i], b + n);
        n += (size_t)snprintf(b + n, 24, " %u%s", i, crlf ? "\r\n" : "\n");
    }
    *outn = n;
    return b;
}

static inline void tkm_make(tkm_rng_t* r, const char* alphabet, uint32_t extra, size_t maxlen, tkm_vocab_t* v)
{
    uint32_t total = 256 + extra, i, k, m;
    size_t al = strlen(alphabet);
    uint8_t** tok = (uint8_t**)calloc(total, sizeof *tok);
    if (!tok)
        abort();
    size_t* len = (size_t*)calloc(total, sizeof *len);
    if (!len)
        abort();
    m = 0;
    for (i = 0; i < 256; i++) {
        tok[m] = (uint8_t*)malloc(1);
        tok[m][0] = (uint8_t)i;
        len[m++] = 1;
    }
    for (k = 0; k < extra * 4 && m < total; k++) {
        size_t l;
        uint8_t buf[512];
        tkm_vocab_t tmp;
        tmp.tok = tok;
        tmp.len = len;
        tmp.n = m;
        if (tkm_below(r, 4) != 0) {
            uint32_t a = 256 + tkm_below(r, m - 256 + 1), b = tkm_below(r, m);
            if (a >= m)
                a = tkm_below(r, m);
            if (len[a] + len[b] > maxlen)
                continue;
            memcpy(buf, tok[a], len[a]);
            memcpy(buf + len[a], tok[b], len[b]);
            l = len[a] + len[b];
        } else {
            l = 2 + tkm_below(r, (uint32_t)(maxlen > 2 ? maxlen - 1 : 1));
            if (l > maxlen)
                l = maxlen;
            for (i = 0; i < l; i++)
                buf[i] = (uint8_t)alphabet[tkm_below(r, (uint32_t)al)];
        }
        if (tkm_find(&tmp, buf, l) >= 0)
            continue;
        tok[m] = (uint8_t*)malloc(l);
        memcpy(tok[m], buf, l);
        len[m++] = l;
    }
    for (i = m; i > 1; i--) {
        uint32_t j = tkm_below(r, i);
        uint8_t* t = tok[i - 1];
        size_t tl = len[i - 1];
        tok[i - 1] = tok[j];
        len[i - 1] = len[j];
        tok[j] = t;
        len[j] = tl;
    }
    v->tok = tok;
    v->len = len;
    v->n = m;
}

static inline size_t tkm_bpe(const tkm_vocab_t* v, const uint8_t* p, size_t n, uint32_t* out)
{
    size_t start[512], m, i, cnt = 0;
    long whole = tkm_find(v, p, n);
    if (whole >= 0) {
        out[0] = (uint32_t)whole;
        return 1;
    }
    for (i = 0; i < n; i++)
        start[i] = i;
    m = n;
    for (;;) {
        long best = -1;
        size_t bi = 0;
        for (i = 0; i + 1 < m; i++) {
            size_t end = i + 2 < m ? start[i + 2] : n;
            long r = tkm_find(v, p + start[i], end - start[i]);
            if (r >= 0 && (best < 0 || r < best)) {
                best = r;
                bi = i;
            }
        }
        if (best < 0)
            break;
        memmove(start + bi + 1, start + bi + 2, (m - bi - 2) * sizeof start[0]);
        m--;
    }
    for (i = 0; i < m; i++) {
        size_t end = i + 1 < m ? start[i + 1] : n;
        out[cnt++] = (uint32_t)tkm_find(v, p + start[i], end - start[i]);
    }
    return cnt;
}

static inline int tkm_utf8_valid(const uint8_t* s, size_t n, size_t* bad)
{
    size_t i = 0;
    while (i < n) {
        uint32_t c = s[i], cp, min;
        size_t need, k;
        if (c < 0x80) {
            i++;
            continue;
        }
        if (c >= 0xC0 && c < 0xE0) {
            need = 1;
            cp = c & 0x1F;
            min = 0x80;
        } else if (c >= 0xE0 && c < 0xF0) {
            need = 2;
            cp = c & 0x0F;
            min = 0x800;
        } else if (c >= 0xF0 && c < 0xF8) {
            need = 3;
            cp = c & 0x07;
            min = 0x10000;
        } else {
            *bad = i;
            return 0;
        }
        if (i + need >= n)
            goto fail;
        for (k = 1; k <= need; k++) {
            if ((s[i + k] & 0xC0) != 0x80)
                goto fail;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000))
            goto fail;
        i += need + 1;
    }
    return 1;
fail:
    *bad = i;
    return 0;
}

#endif
