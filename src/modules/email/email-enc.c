#include "email-internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void eb_init(EBuf* b, size_t max)
{
    memset(b, 0, sizeof *b);
    b->max = max;
}

void eb_free(EBuf* b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

static int eb_grow(EBuf* b, size_t extra)
{
    size_t need, cap, limit_cap;
    uint8_t* np;
    if (b->bad)
        return -1;
    if (extra > b->max || b->n > b->max - extra) {
        b->bad = EB_LIMIT;
        return -1;
    }
    need = b->n + extra + 1;
    if (need <= b->cap)
        return 0;
    limit_cap = b->max < SIZE_MAX ? b->max + 1 : SIZE_MAX;
    cap = b->cap ? b->cap : 64;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    if (cap > limit_cap)
        cap = limit_cap;
    if (cap < need)
        cap = need;
    np = realloc(b->p, cap);
    if (!np) {
        b->bad = EB_NOMEM;
        return -1;
    }
    b->p = np;
    b->cap = cap;
    return 0;
}

void eb_reserve(EBuf* b, size_t extra)
{
    size_t avail, need;
    uint8_t* np;
    if (b->bad || extra == 0)
        return;
    avail = b->n < b->max ? b->max - b->n : 0;
    if (extra > avail)
        extra = avail;
    if (extra == 0 || extra >= SIZE_MAX - b->n)
        return;
    need = b->n + extra + 1;
    if (need <= b->cap)
        return;
    np = realloc(b->p, need);
    if (!np)
        return;
    b->p = np;
    b->cap = need;
}

int eb_put(EBuf* b, const void* data, size_t n)
{
    if (eb_grow(b, n))
        return -1;
    if (n)
        memcpy(b->p + b->n, data, n);
    b->n += n;
    b->p[b->n] = 0;
    return 0;
}

int eb_putc(EBuf* b, int c)
{
    uint8_t ch = (uint8_t)c;
    return eb_put(b, &ch, 1);
}

int eb_puts(EBuf* b, const char* s)
{
    return eb_put(b, s, strlen(s));
}

uint8_t* eb_take(EBuf* b, size_t* n)
{
    uint8_t* p = b->p;
    if (!p && !b->bad && eb_grow(b, 0) == 0)
        p = b->p;
    if (p)
        p[b->n] = 0;
    if (n)
        *n = b->n;
    b->p = NULL;
    b->n = b->cap = 0;
    return p;
}

int ec_grow(void** p, size_t n, size_t esz)
{
    void* np;
    size_t cap;
    if (n != 0 && (n < 8 || (n & (n - 1))))
        return 0;
    cap = n ? n * 2 : 8;
    if (n > SIZE_MAX / 2 || esz == 0 || cap > SIZE_MAX / esz)
        return -1;
    np = realloc(*p, cap * esz);
    if (!np)
        return -1;
    *p = np;
    return 0;
}

void ee_set(EmailErr* e, EmailRc rc, size_t offset, const char* msg)
{
    if (!e || e->rc != ER_OK)
        return;
    e->rc = rc;
    e->offset = offset;
    snprintf(e->msg, sizeof e->msg, "%s", msg);
}

static const int8_t hex_lut[256] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
     0,  1,  2,  3,  4,  5,  6,  7,  8,  9, -1, -1, -1, -1, -1, -1,
    -1, 10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, 10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};

static const int8_t b64_lut[256] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, 62, -1, 63,
    52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -2, -1, -1,
    -1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, 63,
    -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};

int qp_decode(const uint8_t* in, size_t n, int header, EBuf* out)
{
    size_t i = 0, line_start = out->n, floor = out->n;
    eb_reserve(out, n);
    while (i < n) {
        uint8_t c = in[i];
        if (c == '=') {
            int h1 = i + 1 < n ? hex_lut[in[i + 1]] : -1, h2 = i + 2 < n ? hex_lut[in[i + 2]] : -1;
            if (h1 >= 0 && h2 >= 0) {
                if (out->cap > out->n + 1 && out->n < out->max) {
                    out->p[out->n++] = (uint8_t)((h1 << 4) | h2);
                } else if (eb_putc(out, (h1 << 4) | h2))
                    return -1;
                floor = out->n;
                i += 3;
                continue;
            }
            if (i + 1 < n && in[i + 1] == '\n') {
                i += 2;
                continue;
            }
            if (i + 2 < n && in[i + 1] == '\r' && in[i + 2] == '\n') {
                i += 3;
                continue;
            }
            if (i + 1 == n) {
                i++;
                continue;
            }
            if (eb_putc(out, '='))
                return -1;
            i++;
            continue;
        }
        if (c == '\n' || (c == '\r' && i + 1 < n && in[i + 1] == '\n')) {
            size_t keep = floor > line_start ? floor : line_start;
            while (out->n > keep && (out->p[out->n - 1] == ' ' || out->p[out->n - 1] == '\t'))
                out->n--;
            if (c == '\r') {
                if (eb_put(out, "\r\n", 2))
                    return -1;
                i += 2;
            } else {
                if (eb_putc(out, '\n'))
                    return -1;
                i++;
            }
            line_start = floor = out->n;
            continue;
        }
        if (header && c == '_') {
            if (eb_putc(out, ' '))
                return -1;
            i++;
            continue;
        }
        {
            size_t run_start = i;
            if (header) {
                while (i < n && in[i] != '=' && in[i] != '\n' && in[i] != '\r' && in[i] != '_')
                    i++;
            } else {
                while (i < n && in[i] != '=' && in[i] != '\n' && in[i] != '\r')
                    i++;
            }
            if (i == run_start)
                i++;
            {
                size_t rlen = i - run_start;
                if (out->cap > out->n + rlen && out->n + rlen <= out->max) {
                    memcpy(out->p + out->n, in + run_start, rlen);
                    out->n += rlen;
                } else if (eb_put(out, in + run_start, rlen))
                    return -1;
            }
        }
    }
    if (!header) {
        size_t keep = floor > line_start ? floor : line_start;
        while (out->n > keep && (out->p[out->n - 1] == ' ' || out->p[out->n - 1] == '\t'))
            out->n--;
    }
    if (out->p)
        out->p[out->n] = 0;
    return 0;
}

static int put_qp_byte(EBuf* out, uint8_t c)
{
    static const char hx[] = "0123456789ABCDEF";
    char t[3] = { '=', hx[c >> 4], hx[c & 15] };
    return eb_put(out, t, 3);
}

int qp_encode(const uint8_t* in, size_t n, int header, size_t max_line, EBuf* out)
{
    static const char hx[] = "0123456789ABCDEF";
    size_t i, col = 0, lim = max_line > 1 ? max_line - 1 : 1;
    if (header) {
        eb_reserve(out, n * 3);
        for (i = 0; i < n; i++) {
            uint8_t c = in[i];
            int rc;
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '!' || c == '*' || c == '+' || c == '-' || c == '/')
                rc = eb_putc(out, c);
            else if (c == ' ')
                rc = eb_putc(out, '_');
            else
                rc = put_qp_byte(out, c);
            if (rc)
                return -1;
        }
        return 0;
    }
    eb_reserve(out, n + (n >> 2) + 64);
    for (i = 0; i < n; i++) {
        uint8_t c = in[i];
        int nl = c == '\n' || (c == '\r' && i + 1 < n && in[i + 1] == '\n');
        size_t w;
        int lit;
        if (nl) {
            if (out->cap > out->n + 2 && out->n + 2 <= out->max) {
                out->p[out->n++] = '\r';
                out->p[out->n++] = '\n';
            } else if (eb_put(out, "\r\n", 2))
                return -1;
            if (c == '\r')
                i++;
            col = 0;
            continue;
        }
        if (c == ' ' || c == '\t') {
            int last = i + 1 == n || in[i + 1] == '\n' || (in[i + 1] == '\r' && i + 2 < n && in[i + 2] == '\n');
            lit = !last;
        } else
            lit = c >= 33 && c <= 126 && c != '=';
        w = lit ? 1 : 3;
        if (out->cap > out->n + 6 && out->n + 6 <= out->max) {
            uint8_t* dst = out->p + out->n;
            if (col + w > lim) {
                dst[0] = '=';
                dst[1] = '\r';
                dst[2] = '\n';
                dst += 3;
                col = 0;
            }
            if (lit) {
                *dst++ = c;
            } else {
                dst[0] = '=';
                dst[1] = (uint8_t)hx[c >> 4];
                dst[2] = (uint8_t)hx[c & 15];
                dst += 3;
            }
            out->n = (size_t)(dst - out->p);
        } else {
            if (col + w > lim) {
                if (eb_put(out, "=\r\n", 3))
                    return -1;
                col = 0;
            }
            if (lit ? eb_putc(out, c) : put_qp_byte(out, c))
                return -1;
        }
        col += w;
    }
    if (out->p)
        out->p[out->n] = 0;
    return 0;
}

int b64_decode_lenient(const uint8_t* in, size_t n, EBuf* out)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t i = 0;
    eb_reserve(out, (n / 4) * 3 + 3);
    while (i < n) {
        if (bits == 0 && i + 4 <= n && out->cap > out->n + 3 && out->n + 3 <= out->max) {
            int v0 = b64_lut[in[i]], v1 = b64_lut[in[i + 1]], v2 = b64_lut[in[i + 2]], v3 = b64_lut[in[i + 3]];
            if ((v0 | v1 | v2 | v3) >= 0) {
                uint32_t w = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) | ((uint32_t)v2 << 6) | (uint32_t)v3;
                uint8_t* dst = out->p + out->n;
                dst[0] = (uint8_t)(w >> 16);
                dst[1] = (uint8_t)(w >> 8);
                dst[2] = (uint8_t)w;
                out->n += 3;
                i += 4;
                continue;
            }
        }
        {
            int v = b64_lut[in[i++]];
            if (v == -2)
                break;
            if (v < 0)
                continue;
            acc = (acc << 6) | (uint32_t)v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                if (out->cap > out->n + 1 && out->n < out->max)
                    out->p[out->n++] = (uint8_t)((acc >> bits) & 0xff);
                else if (eb_putc(out, (acc >> bits) & 0xff))
                    return -1;
            }
        }
    }
    if (out->p)
        out->p[out->n] = 0;
    return 0;
}

int b64_encode_lines(const uint8_t* in, size_t n, size_t width, EBuf* out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0, groups, per_line = 0, lines = 0, total, col = 0;
    uint8_t* p;
    if (n == 0)
        return 0;
    groups = (n - 1) / 3 + 1;
    if (groups > SIZE_MAX / 4) {
        out->bad = EB_LIMIT;
        return -1;
    }
    total = groups * 4;
    if (width) {
        per_line = width / 4;
        if (per_line == 0)
            per_line = 1;
        lines = (groups + per_line - 1) / per_line;
        if (lines > (SIZE_MAX - total) / 2) {
            out->bad = EB_LIMIT;
            return -1;
        }
        total += lines * 2;
    }
    if (eb_grow(out, total))
        return -1;
    p = out->p + out->n;
    while (i + 3 <= n) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        if (width && col == per_line) {
            *p++ = '\r';
            *p++ = '\n';
            col = 0;
        }
        p[0] = (uint8_t)t[(v >> 18) & 63];
        p[1] = (uint8_t)t[(v >> 12) & 63];
        p[2] = (uint8_t)t[(v >> 6) & 63];
        p[3] = (uint8_t)t[v & 63];
        p += 4;
        col++;
        i += 3;
    }
    if (i < n) {
        size_t take = n - i;
        uint32_t v = (uint32_t)in[i] << 16;
        if (take > 1)
            v |= (uint32_t)in[i + 1] << 8;
        if (width && col == per_line) {
            *p++ = '\r';
            *p++ = '\n';
        }
        p[0] = (uint8_t)t[(v >> 18) & 63];
        p[1] = (uint8_t)t[(v >> 12) & 63];
        p[2] = (uint8_t)(take > 1 ? t[(v >> 6) & 63] : '=');
        p[3] = '=';
        p += 4;
    }
    if (width) {
        *p++ = '\r';
        *p++ = '\n';
    }
    out->n = (size_t)(p - out->p);
    out->p[out->n] = 0;
    return 0;
}

int utf8_valid(const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c;
        size_t need;
        uint32_t cp;
        while (i + 8 <= n) {
            uint64_t w;
            memcpy(&w, p + i, 8);
            if (w & 0x8080808080808080ULL)
                break;
            i += 8;
        }
        if (i >= n)
            break;
        c = p[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        if (c >= 0xc2 && c <= 0xdf) {
            need = 1;
            cp = c & 0x1f;
        } else if (c >= 0xe0 && c <= 0xef) {
            need = 2;
            cp = c & 0x0f;
        } else if (c >= 0xf0 && c <= 0xf4) {
            need = 3;
            cp = c & 0x07;
        } else
            return 0;
        if (need >= n - i)
            return 0;
        for (size_t k = 1; k <= need; k++) {
            if (i + k >= n || (p[i + k] & 0xc0) != 0x80)
                return 0;
            cp = (cp << 6) | (p[i + k] & 0x3f);
        }
        if ((need == 2 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (need == 3 && (cp < 0x10000 || cp > 0x10ffff)))
            return 0;
        i += need + 1;
    }
    return 1;
}

static int put_cp(EBuf* out, uint32_t cp)
{
    uint8_t t[4];
    size_t k;
    if (cp < 0x80) {
        t[0] = (uint8_t)cp;
        k = 1;
    } else if (cp < 0x800) {
        t[0] = (uint8_t)(0xc0 | (cp >> 6));
        t[1] = (uint8_t)(0x80 | (cp & 0x3f));
        k = 2;
    } else if (cp < 0x10000) {
        t[0] = (uint8_t)(0xe0 | (cp >> 12));
        t[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
        t[2] = (uint8_t)(0x80 | (cp & 0x3f));
        k = 3;
    } else {
        t[0] = (uint8_t)(0xf0 | (cp >> 18));
        t[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3f));
        t[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
        t[3] = (uint8_t)(0x80 | (cp & 0x3f));
        k = 4;
    }
    return eb_put(out, t, k);
}

static const uint16_t cp1252_hi[32] = { 0x20ac, 0x81, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039, 0x152, 0x8d, 0x17d, 0x8f,
    0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e, 0x178 };

static int ieq(const char* a, size_t an, const char* b)
{
    size_t i, bn = strlen(b);
    if (an != bn)
        return 0;
    for (i = 0; i < an; i++) {
        char c = a[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
        if (c != b[i])
            return 0;
    }
    return 1;
}

int charset_to_utf8(const char* name, size_t nlen, const uint8_t* in, size_t n, EBuf* out, int* known)
{
    size_t i;
    int mode = -1;
    if (ieq(name, nlen, "utf-8") || ieq(name, nlen, "utf8"))
        mode = 0;
    else if (ieq(name, nlen, "us-ascii") || ieq(name, nlen, "ascii") || ieq(name, nlen, "ansi_x3.4-1968"))
        mode = 1;
    else if (ieq(name, nlen, "iso-8859-1") || ieq(name, nlen, "latin1") || ieq(name, nlen, "iso8859-1") || ieq(name, nlen, "l1"))
        mode = 2;
    else if (ieq(name, nlen, "windows-1252") || ieq(name, nlen, "cp1252"))
        mode = 3;
    else if (ieq(name, nlen, "iso-8859-15") || ieq(name, nlen, "latin9"))
        mode = 4;
    *known = mode >= 0;
    if (mode == 0) {
        if (utf8_valid(in, n))
            return eb_put(out, in, n);
        eb_reserve(out, n + 16);
        i = 0;
        while (i < n) {
            size_t run = i;
            while (i < n) {
                uint8_t c = in[i];
                if (c < 0x80) {
                    i++;
                    continue;
                }
                {
                    size_t need = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc2 ? 1 : 0;
                    if (need && need < n - i && utf8_valid(in + i, need + 1)) {
                        i += need + 1;
                        continue;
                    }
                }
                break;
            }
            if (i > run && eb_put(out, in + run, i - run))
                return -1;
            if (i < n) {
                if (put_cp(out, 0xfffd))
                    return -1;
                i++;
            }
        }
        return 0;
    }
    eb_reserve(out, n);
    for (i = 0; i < n;) {
        size_t run = i;
        while (i < n && in[i] < 0x80)
            i++;
        if (i > run && eb_put(out, in + run, i - run))
            return -1;
        if (i < n) {
            uint32_t cp = in[i++];
            if (mode == 1)
                cp = 0xfffd;
            else if (mode == 3 && cp < 0xa0)
                cp = cp1252_hi[cp - 0x80];
            else if (mode == 4) {
                switch (cp) {
                case 0xa4: cp = 0x20ac; break;
                case 0xa6: cp = 0x160; break;
                case 0xa8: cp = 0x161; break;
                case 0xb4: cp = 0x17d; break;
                case 0xb8: cp = 0x17e; break;
                case 0xbc: cp = 0x152; break;
                case 0xbd: cp = 0x153; break;
                case 0xbe: cp = 0x178; break;
                default: break;
                }
            }
            if (put_cp(out, cp))
                return -1;
        }
    }
    return 0;
}

static int is_ws(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Parses an encoded word starting at in[i] ("=?"); returns its length, or 0 if it is not one.
static size_t parse_word(const uint8_t* in, size_t n, size_t i, size_t* cs, size_t* cslen, int* enc, size_t* tx, size_t* txlen)
{
    size_t p = i + 2, s = p;
    while (p < n && in[p] != '?' && in[p] != '*' && !is_ws(in[p]) && p - s < 64)
        p++;
    if (p >= n || p == s)
        return 0;
    *cs = s;
    *cslen = p - s;
    if (in[p] == '*') {
        while (p < n && in[p] != '?' && !is_ws(in[p]))
            p++;
    }
    if (p + 2 >= n || in[p] != '?' || in[p + 2] != '?')
        return 0;
    *enc = in[p + 1] | 0x20;
    if (*enc != 'b' && *enc != 'q')
        return 0;
    p += 3;
    *tx = p;
    while (p + 1 < n && !(in[p] == '?' && in[p + 1] == '=') && !is_ws(in[p]) && p - *tx < 4096)
        p++;
    if (p + 1 >= n || in[p] != '?' || in[p + 1] != '=')
        return 0;
    *txlen = p - *tx;
    return p + 2 - i;
}

int decode_words(const uint8_t* in, size_t n, EBuf* out, size_t* words_left, int* flags)
{
    size_t i = 0, ws_start = 0, ws_len = 0;
    int prev_word = 0;
    while (i < n) {
        size_t cs, cslen, tx, txlen, wl;
        int enc;
        if (in[i] == '=' && i + 1 < n && in[i + 1] == '?' && (wl = parse_word(in, n, i, &cs, &cslen, &enc, &tx, &txlen)) != 0 && *words_left > 0) {
            EBuf raw;
            int known = 1, rc;
            if (ws_len && !prev_word && eb_put(out, in + ws_start, ws_len))
                return -1;
            (*words_left)--;
            eb_init(&raw, out->max);
            rc = enc == 'b' ? b64_decode_lenient(in + tx, txlen, &raw) : qp_decode(in + tx, txlen, 1, &raw);
            if (!rc)
                rc = charset_to_utf8((const char*)in + cs, cslen, raw.p ? raw.p : (const uint8_t*)"", raw.n, out, &known);
            if (!known)
                *flags |= EC_ANOM_CHARSET;
            if (rc) {
                out->bad = out->bad ? out->bad : raw.bad;
                eb_free(&raw);
                return -1;
            }
            eb_free(&raw);
            ws_len = 0;
            prev_word = 1;
            i += wl;
            continue;
        }
        if (in[i] == '=' && i + 1 < n && in[i + 1] == '?' && parse_word(in, n, i, &cs, &cslen, &enc, &tx, &txlen) && *words_left == 0)
            *flags |= EC_ANOM_WORD_CAP;
        if (is_ws(in[i])) {
            if (ws_len == 0)
                ws_start = i;
            ws_len++;
            i++;
            continue;
        }
        if (ws_len && (!prev_word || !(in[i] == '=' && i + 1 < n && in[i + 1] == '?' && parse_word(in, n, i, &cs, &cslen, &enc, &tx, &txlen)))) {
            if (eb_put(out, in + ws_start, ws_len))
                return -1;
        }
        ws_len = 0;
        if (eb_putc(out, in[i]))
            return -1;
        prev_word = 0;
        i++;
    }
    if (ws_len && eb_put(out, in + ws_start, ws_len))
        return -1;
    return 0;
}

int words_prefer_b(const uint8_t* in, size_t n)
{
    size_t i, q = 0;
    for (i = 0; i < n; i++) {
        uint8_t c = in[i];
        q += ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '!' || c == '*' || c == '+' || c == '-' || c == '/' || c == ' ') ? 1 : 3;
    }
    return 4 * ((n + 2) / 3) < q;
}

int encode_words(const uint8_t* in, size_t n, int use_b, EBuf* out)
{
    size_t i = 0;
    int first = 1;
    while (i < n) {
        // Take whole UTF-8 characters while the encoded word stays within 75 characters.
        size_t j = i, qlen = 0;
        size_t limit = use_b ? 45 : 0;
        for (;;) {
            size_t cl = 1, cost;
            if (j >= n)
                break;
            if (in[j] >= 0xf0)
                cl = 4;
            else if (in[j] >= 0xe0)
                cl = 3;
            else if (in[j] >= 0xc0)
                cl = 2;
            if (j + cl > n)
                cl = n - j;
            if (use_b)
                cost = cl;
            else {
                size_t k;
                cost = 0;
                for (k = 0; k < cl; k++) {
                    uint8_t c = in[j + k];
                    cost += ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '!' || c == '*' || c == '+' || c == '-' || c == '/' || c == ' ') ? 1 : 3;
                }
            }
            if (use_b ? (j - i + cost > limit) : (qlen + cost > 63))
                break;
            qlen += cost;
            j += cl;
        }
        if (j == i)
            j = i + 1;
        if (!first && eb_putc(out, ' '))
            return -1;
        first = 0;
        if (eb_puts(out, use_b ? "=?UTF-8?B?" : "=?UTF-8?Q?"))
            return -1;
        if (use_b) {
            EBuf t;
            eb_init(&t, out->max);
            if (b64_encode_lines(in + i, j - i, 0, &t) || eb_put(out, t.p, t.n)) {
                eb_free(&t);
                return -1;
            }
            eb_free(&t);
        } else if (qp_encode(in + i, j - i, 1, 0, out))
            return -1;
        if (eb_puts(out, "?="))
            return -1;
        i = j;
    }
    return 0;
}

// Appends a valid UTF-8 character to out unless it is a control, bidi mark, or invalid byte sequence.
static size_t fn_copy_char(const uint8_t* p, size_t n, EBuf* out, int* drop)
{
    uint32_t cp = p[0];
    size_t len = 1;
    if (cp >= 0x80) {
        if (cp >= 0xc2 && cp <= 0xdf && n >= 2 && (p[1] & 0xc0) == 0x80) {
            cp = ((cp & 0x1f) << 6) | (p[1] & 0x3f);
            len = 2;
        } else if (cp >= 0xe0 && cp <= 0xef && n >= 3 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
            uint32_t v = ((cp & 0x0f) << 12) | ((uint32_t)(p[1] & 0x3f) << 6) | (p[2] & 0x3f);
            if (v >= 0x800 && !(v >= 0xd800 && v <= 0xdfff)) {
                cp = v;
                len = 3;
            } else {
                *drop = 1;
                return 1;
            }
        } else if (cp >= 0xf0 && cp <= 0xf4 && n >= 4 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
            uint32_t v = ((cp & 0x07) << 18) | ((uint32_t)(p[1] & 0x3f) << 12) | ((uint32_t)(p[2] & 0x3f) << 6) | (p[3] & 0x3f);
            if (v >= 0x10000 && v <= 0x10ffff) {
                cp = v;
                len = 4;
            } else {
                *drop = 1;
                return 1;
            }
        } else {
            *drop = 1;
            return 1;
        }
    }
    *drop = cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp < 0xa0) || cp == 0x61c || cp == 0x200e || cp == 0x200f || (cp >= 0x202a && cp <= 0x202e)
        || (cp >= 0x2066 && cp <= 0x2069) || cp == 0xfeff || cp == 0x2028 || cp == 0x2029;
    if (!*drop)
        (void)eb_put(out, p, len);
    return len;
}

uint8_t* safe_filename(const uint8_t* in, size_t n, size_t* outn)
{
    size_t start = 0, i, len;
    EBuf b;
    uint8_t* r;
    *outn = 0;
    for (i = 0; i < n; i++) {
        if (in[i] == '/' || in[i] == '\\')
            start = i + 1;
    }
    eb_init(&b, 4096);
    for (i = start; i < n;) {
        int drop = 0;
        i += fn_copy_char(in + i, n - i, &b, &drop);
    }
    if (b.bad) {
        eb_free(&b);
        return NULL;
    }
    // No leading dots or spaces (hidden or traversal names) and no trailing dots or spaces (Windows).
    for (start = 0; start < b.n && (b.p[start] == '.' || b.p[start] == ' '); start++) { }
    len = b.n;
    while (len > start && (b.p[len - 1] == '.' || b.p[len - 1] == ' '))
        len--;
    if (len - start > 255) {
        len = start + 255;
        while (len > start && (b.p[len] & 0xc0) == 0x80)
            len--;
    }
    if (len <= start) {
        eb_free(&b);
        return NULL;
    }
    r = malloc(len - start + 1);
    if (r) {
        memcpy(r, b.p + start, len - start);
        r[len - start] = 0;
        *outn = len - start;
    }
    eb_free(&b);
    return r;
}
