#ifndef DYN_WEBAUTHN_MODEL_H
#define DYN_WEBAUTHN_MODEL_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/dyn-hash.h"
#include "core/dyn-webauthnk.h"

#ifndef WM_FAIL
#define WM_FAIL(...) (fprintf(stderr, "webauthn model: " __VA_ARGS__), fprintf(stderr, "\n"), abort())
#endif
#define WM_CHECK(c, ...) do { if (!(c)) WM_FAIL(__VA_ARGS__); } while (0)

typedef struct {
    const uint8_t* p;
    size_t n, i;
} wm_in_t;

static uint8_t wm_u8(wm_in_t* in)
{
    return in->i < in->n ? in->p[in->i++] : 0;
}

static uint32_t wm_below(wm_in_t* in, uint32_t n)
{
    uint32_t v = (uint32_t)wm_u8(in) | ((uint32_t)wm_u8(in) << 8);
    return n ? v % n : 0;
}

typedef struct {
    uint8_t* p;
    size_t n, cap;
} wm_buf_t;

static void wm_put(wm_buf_t* b, const void* s, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 64;
        b->p = (uint8_t*)realloc(b->p, b->cap);
        if (!b->p)
            abort();
    }
    if (n)
        memcpy(b->p + b->n, s, n);
    b->n += n;
}

static void wm_putc(wm_buf_t* b, int c)
{
    uint8_t x = (uint8_t)c;
    wm_put(b, &x, 1);
}

static void wm_head(wm_buf_t* b, unsigned major, uint64_t v)
{
    int extra = v < 24 ? 0 : v < 0x100 ? 1 : v < 0x10000 ? 2 : v < 0x100000000ull ? 4 : 8, i;
    unsigned info = extra == 0 ? (unsigned)v : extra == 1 ? 24u : extra == 2 ? 25u : extra == 4 ? 26u : 27u;
    wm_putc(b, (int)(major << 5 | info));
    for (i = extra - 1; i >= 0; i--)
        wm_putc(b, (int)((v >> (8 * i)) & 0xff));
}

static void wm_text(wm_buf_t* b, const char* s)
{
    wm_head(b, 3, strlen(s));
    wm_put(b, s, strlen(s));
}

static void wm_bytes(wm_buf_t* b, const void* s, size_t n)
{
    wm_head(b, 2, n);
    wm_put(b, s, n);
}

static int wm_utf8(const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        uint32_t cp, min;
        size_t k;
        if (!len || i + len > n)
            return 0;
        cp = len == 1 ? c : len == 2 ? c & 0x1fu : len == 3 ? c & 0x0fu : c & 0x07u;
        for (k = 1; k < len; k++) {
            if ((p[i + k] & 0xc0) != 0x80)
                return 0;
            cp = (cp << 6) | (p[i + k] & 0x3fu);
        }
        min = len == 1 ? 0 : len == 2 ? 0x80 : len == 3 ? 0x800 : 0x10000;
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return 0;
        i += len;
    }
    return 1;
}

static long wm_cbor_end(const uint8_t* p, size_t n, size_t at, int depth, int canon, size_t* items)
{
    unsigned major, info;
    uint64_t v;
    size_t i = at, hl;
    if (depth > 16 || ++*items > 65536 || i >= n)
        return -1;
    major = p[i] >> 5;
    info = p[i] & 31u;
    if (info < 24) {
        v = info;
        hl = 1;
    } else if (info <= 27) {
        size_t w = (size_t)1 << (info - 24), k;
        if (n - i < 1 + w)
            return -1;
        v = 0;
        for (k = 0; k < w; k++)
            v = (v << 8) | p[i + 1 + k];
        hl = 1 + w;
        if ((info == 24 && v < 24) || (info == 25 && v < 256) || (info == 26 && v < 65536) || (info == 27 && v < 4294967296ull))
            return -1;
    } else {
        return -1;
    }
    i += hl;
    if (major == 0 || major == 1)
        return (long)i;
    if (major == 2 || major == 3) {
        if (v > n - i)
            return -1;
        if (major == 3 && !wm_utf8(p + i, (size_t)v))
            return -1;
        return (long)(i + (size_t)v);
    }
    if (major == 4) {
        uint64_t k;
        if (v > n - i)
            return -1;
        for (k = 0; k < v; k++) {
            long e = wm_cbor_end(p, n, i, depth + 1, canon, items);
            if (e < 0)
                return -1;
            i = (size_t)e;
        }
        return (long)i;
    }
    if (major == 5) {
        size_t ks[300], ke[300], c = 0, k, j;
        uint64_t m;
        if (v > (n - i) / 2 || v > 256)
            return -1;
        for (m = 0; m < v; m++) {
            long e;
            unsigned km;
            if (i >= n)
                return -1;
            km = p[i] >> 5;
            if (km != 0 && km != 1 && km != 3)
                return -1;
            e = wm_cbor_end(p, n, i, depth + 1, canon, items);
            if (e < 0)
                return -1;
            ks[c] = i;
            ke[c] = (size_t)e;
            for (j = 0; j < c; j++) {
                if (ke[j] - ks[j] == ke[c] - ks[c] && !memcmp(p + ks[j], p + ks[c], ke[c] - ks[c]))
                    return -1;
            }
            if (canon && c > 0) {
                size_t la = ke[c - 1] - ks[c - 1], lb = ke[c] - ks[c];
                unsigned ma = p[ks[c - 1]] >> 5, mb = p[ks[c]] >> 5;
                int ord = ma != mb ? (ma < mb ? -1 : 1) : la != lb ? (la < lb ? -1 : 1) : memcmp(p + ks[c - 1], p + ks[c], la);
                if (ord >= 0)
                    return -1;
            }
            c++;
            i = (size_t)e;
            e = wm_cbor_end(p, n, i, depth + 1, canon, items);
            if (e < 0)
                return -1;
            i = (size_t)e;
        }
        (void)k;
        return (long)i;
    }
    if (major == 7 && info >= 20 && info <= 22)
        return (long)i;
    return -1;
}

typedef struct {
    int has_type, has_challenge, has_origin, has_cross, has_top, cross;
    char type[96], challenge[96], origin[96], top[96];
} wm_cd_t;

static int wm_json_ws(const uint8_t* p, size_t n, size_t* i)
{
    while (*i < n && (p[*i] == ' ' || p[*i] == '\t' || p[*i] == '\n' || p[*i] == '\r'))
        (*i)++;
    return *i < n;
}

static int wm_json_str(const uint8_t* p, size_t n, size_t* i, char* out, size_t cap)
{
    size_t o = 0;
    if (*i >= n || p[*i] != '"')
        return 0;
    (*i)++;
    while (*i < n && p[*i] != '"') {
        uint32_t c = p[(*i)++], cp;
        if (c < 0x20)
            return 0;
        if (c == '\\') {
            if (*i >= n)
                return 0;
            c = p[(*i)++];
            if (c == 'u') {
                int k;
                cp = 0;
                for (k = 0; k < 4; k++) {
                    int d;
                    if (*i >= n)
                        return 0;
                    d = p[*i] >= '0' && p[*i] <= '9' ? p[*i] - '0' : p[*i] >= 'a' && p[*i] <= 'f' ? p[*i] - 'a' + 10 : p[*i] >= 'A' && p[*i] <= 'F' ? p[*i] - 'A' + 10 : -1;
                    if (d < 0)
                        return 0;
                    cp = cp * 16 + (uint32_t)d;
                    (*i)++;
                }
                if (cp >= 0xd800 && cp < 0xdc00) {
                    uint32_t lo = 0;
                    if (*i + 6 > n || p[*i] != '\\' || p[*i + 1] != 'u')
                        return 0;
                    *i += 2;
                    for (k = 0; k < 4; k++) {
                        int d = p[*i] >= '0' && p[*i] <= '9' ? p[*i] - '0' : p[*i] >= 'a' && p[*i] <= 'f' ? p[*i] - 'a' + 10 : p[*i] >= 'A' && p[*i] <= 'F' ? p[*i] - 'A' + 10 : -1;
                        if (d < 0)
                            return 0;
                        lo = lo * 16 + (uint32_t)d;
                        (*i)++;
                    }
                    if (lo < 0xdc00 || lo > 0xdfff)
                        return 0;
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                    return 0;
                }
                if (cp == 0)
                    cp = 0x110000;
            } else {
                cp = c == 'b' ? 8 : c == 'f' ? 12 : c == 'n' ? 10 : c == 'r' ? 13 : c == 't' ? 9 : (c == '"' || c == '\\' || c == '/') ? c : 0x110001;
                if (cp == 0x110001)
                    return 0;
            }
            if (out) {
                uint8_t tmp[4];
                size_t l = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4, k;
                if (cp == 0x110000) {
                    if (o + 1 < cap)
                        out[o] = 0;
                    o = cap;
                    continue;
                }
                if (l == 1)
                    tmp[0] = (uint8_t)cp;
                else if (l == 2) {
                    tmp[0] = (uint8_t)(0xc0 | (cp >> 6));
                    tmp[1] = (uint8_t)(0x80 | (cp & 63));
                } else if (l == 3) {
                    tmp[0] = (uint8_t)(0xe0 | (cp >> 12));
                    tmp[1] = (uint8_t)(0x80 | ((cp >> 6) & 63));
                    tmp[2] = (uint8_t)(0x80 | (cp & 63));
                } else {
                    tmp[0] = (uint8_t)(0xf0 | (cp >> 18));
                    tmp[1] = (uint8_t)(0x80 | ((cp >> 12) & 63));
                    tmp[2] = (uint8_t)(0x80 | ((cp >> 6) & 63));
                    tmp[3] = (uint8_t)(0x80 | (cp & 63));
                }
                for (k = 0; k < l; k++) {
                    if (o + 1 < cap)
                        out[o] = (char)tmp[k];
                    o++;
                }
            }
            continue;
        }
        if (out) {
            if (o + 1 < cap)
                out[o] = (char)c;
            o++;
        }
    }
    if (*i >= n)
        return 0;
    (*i)++;
    if (out) {
        if (o + 1 > cap)
            return 2;
        out[o] = 0;
    }
    return 1;
}

static int wm_json_val(const uint8_t* p, size_t n, size_t* i, int depth)
{
    if (depth > 32 || !wm_json_ws(p, n, i))
        return 0;
    if (p[*i] == '{' || p[*i] == '[') {
        char close = p[*i] == '{' ? '}' : ']';
        int obj = close == '}';
        (*i)++;
        if (!wm_json_ws(p, n, i))
            return 0;
        if (p[*i] == close) {
            (*i)++;
            return 1;
        }
        for (;;) {
            if (!wm_json_ws(p, n, i))
                return 0;
            if (obj) {
                if (wm_json_str(p, n, i, NULL, 0) != 1 || !wm_json_ws(p, n, i) || p[*i] != ':')
                    return 0;
                (*i)++;
            }
            if (!wm_json_val(p, n, i, depth + 1) || !wm_json_ws(p, n, i))
                return 0;
            if (p[*i] == ',') {
                (*i)++;
                continue;
            }
            if (p[*i] == close) {
                (*i)++;
                return 1;
            }
            return 0;
        }
    }
    if (p[*i] == '"')
        return wm_json_str(p, n, i, NULL, 0) == 1;
    if (n - *i >= 4 && !memcmp(p + *i, "true", 4)) {
        *i += 4;
        return 1;
    }
    if (n - *i >= 5 && !memcmp(p + *i, "false", 5)) {
        *i += 5;
        return 1;
    }
    if (n - *i >= 4 && !memcmp(p + *i, "null", 4)) {
        *i += 4;
        return 1;
    }
    {
        size_t s = *i;
        if (p[*i] == '-')
            (*i)++;
        if (*i >= n)
            return 0;
        if (p[*i] == '0')
            (*i)++;
        else if (p[*i] >= '1' && p[*i] <= '9')
            while (*i < n && p[*i] >= '0' && p[*i] <= '9')
                (*i)++;
        else
            return 0;
        if (*i < n && p[*i] == '.') {
            size_t d;
            (*i)++;
            d = *i;
            while (*i < n && p[*i] >= '0' && p[*i] <= '9')
                (*i)++;
            if (*i == d)
                return 0;
        }
        if (*i < n && (p[*i] == 'e' || p[*i] == 'E')) {
            size_t d;
            (*i)++;
            if (*i < n && (p[*i] == '+' || p[*i] == '-'))
                (*i)++;
            d = *i;
            while (*i < n && p[*i] >= '0' && p[*i] <= '9')
                (*i)++;
            if (*i == d)
                return 0;
        }
        return *i > s;
    }
}

static int wm_json_valid(const uint8_t* p, size_t n)
{
    size_t i = 0;
    if (!wm_json_ws(p, n, &i) || p[i] != '{' || !wm_json_val(p, n, &i, 0))
        return 0;
    wm_json_ws(p, n, &i);
    return i == n;
}

#endif
