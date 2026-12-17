/*
 * img-model.h -- independent decoders and reference computations for core/image-cells (tests and the libFuzzer harness).
 * Nothing here calls the encoders: a naive strict base64 decoder, a kitty APC transmission reader (APC splitting by core/vtparse only),
 * a DEC sixel interpreter, an iTerm2 OSC 1337 reader, an SGR + glyph reader for the cell renderers, and brute-force references
 * (best two-colour quadrant partition, luminance split for braille, box resampling, nearest grid colour).
 */
#ifndef IMG_MODEL_H
#define IMG_MODEL_H

#include "img-alloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-ansi.h"
#include "dyn-image-cells.h"
#include "dyn-vtparse.h"

static int imb_val(int c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

static long imb_decode(const uint8_t* s, size_t n, uint8_t* out)
{
    size_t i, o = 0;
    if (n % 4)
        return -1;
    for (i = 0; i < n; i += 4) {
        int a = imb_val(s[i]), b = imb_val(s[i + 1]), c, d;
        unsigned v;
        if (a < 0 || b < 0)
            return -1;
        if (s[i + 2] == '=') {
            if (i + 4 != n || s[i + 3] != '=' || (b & 15))
                return -1;
            out[o++] = (uint8_t)(a << 2 | b >> 4);
            break;
        }
        c = imb_val(s[i + 2]);
        if (c < 0)
            return -1;
        if (s[i + 3] == '=') {
            if (i + 4 != n || (c & 3))
                return -1;
            out[o++] = (uint8_t)(a << 2 | b >> 4);
            out[o++] = (uint8_t)((b & 15) << 4 | c >> 2);
            break;
        }
        d = imb_val(s[i + 3]);
        if (d < 0)
            return -1;
        v = (unsigned)a << 18 | (unsigned)b << 12 | (unsigned)c << 6 | (unsigned)d;
        out[o++] = (uint8_t)(v >> 16);
        out[o++] = (uint8_t)(v >> 8);
        out[o++] = (uint8_t)v;
    }
    return (long)o;
}

typedef struct {
    int has[128];
    int64_t v[128];
    uint8_t* data;
    size_t n;
    int nseq, bad, maxchunk;
    char why[96];
} imk_t;

typedef struct {
    uint8_t* b[64];
    size_t n[64];
    int cnt, over;
} imk_apcs_t;

static void imk_cb(void* ud, const vtp_event_t* ev)
{
    imk_apcs_t* a = (imk_apcs_t*)ud;
    if (ev->kind == VTP_APC) {
        if (a->cnt < 64) {
            a->b[a->cnt] = (uint8_t*)ima_malloc(ev->len + 1);
            memcpy(a->b[a->cnt], ev->data, ev->len);
            a->n[a->cnt++] = ev->len;
        } else
            a->over = 1;
    } else
        a->over = 1;
}

static void imk_fail(imk_t* t, const char* w)
{
    if (!t->bad)
        snprintf(t->why, sizeof t->why, "%s", w);
    t->bad = 1;
}

static int imk_parse_keys(const uint8_t* c, size_t n, int64_t* v, int* has)
{
    size_t i = 0;
    memset(has, 0, 128 * sizeof *has);
    while (i < n) {
        int k = c[i++], neg = 0;
        int64_t x = 0;
        if (k < 'A' || k > 'z' || has[k] || i >= n || c[i++] != '=')
            return -1;
        if (i < n && c[i] == '-') {
            neg = 1;
            i++;
        }
        if (i < n && (c[i] < '0' || c[i] > '9') && c[i] != ',' && !neg) {
            x = c[i++];
        } else {
            size_t d = 0;
            while (i < n && c[i] >= '0' && c[i] <= '9') {
                x = x * 10 + (c[i++] - '0');
                d++;
                if (x > ((int64_t)1 << 40))
                    return -1;
            }
            if (!d)
                return -1;
            if (neg)
                x = -x;
        }
        v[k] = x;
        has[k] = 1;
        if (i < n) {
            if (c[i] != ',' || i + 1 == n)
                return -1;
            i++;
        }
    }
    return 0;
}

static void imk_read(const uint8_t* s, size_t len, imk_t* t)
{
    vtp_t* p = vtp_new(NULL);
    imk_apcs_t a;
    int i, last = 0;
    size_t cap = 0;
    memset(t, 0, sizeof *t);
    memset(&a, 0, sizeof a);
    vtp_feed(p, s, len, imk_cb, &a);
    vtp_finish(p, imk_cb, &a);
    vtp_free(p);
    if (a.over || !a.cnt)
        imk_fail(t, "not only APC sequences");
    t->nseq = a.cnt;
    for (i = 0; i < a.cnt && !t->bad; i++) {
        const uint8_t* d = a.b[i];
        size_t n = a.n[i], semi = 0, k;
        int64_t v[128];
        int has[128];
        long m;
        if (!n || d[0] != 'G') {
            imk_fail(t, "APC does not start with G");
            break;
        }
        while (semi < n && d[semi] != ';')
            semi++;
        if (imk_parse_keys(d + 1, (semi < n ? semi : n) - 1, v, has)) {
            imk_fail(t, "bad control data");
            break;
        }
        if (last) {
            imk_fail(t, "sequence after the last chunk");
            break;
        }
        if (i == 0)
            for (k = 0; k < 128; k++) {
                t->has[k] = has[k];
                t->v[k] = v[k];
            }
        else {
            for (k = 0; k < 128; k++)
                if (has[k] && k != 'm' && !(k == 'a' && t->has['a'] && t->v['a'] == 'f' && v['a'] == 'f'))
                    imk_fail(t, "follow-up chunk carries a key other than m");
            if (t->has['a'] && t->v['a'] == 'f' && !has['a'])
                imk_fail(t, "frame follow-up chunk lacks a=f");
        }
        last = !(has['m'] && v['m'] == 1);
        if (has['m'] && v['m'] != 0 && v['m'] != 1)
            imk_fail(t, "m is not 0 or 1");
        if (semi < n) {
            size_t pl = n - semi - 1;
            if ((int)pl > t->maxchunk)
                t->maxchunk = (int)pl;
            if (pl > 4096 || (!last && pl % 4) || (!last && !pl))
                imk_fail(t, "chunk size rule");
            if (cap < t->n + pl) {
                cap = (t->n + pl) * 2 + 64;
                t->data = (uint8_t*)ima_realloc(t->data, cap);
            }
            m = imb_decode(d + semi + 1, pl, t->data ? t->data + t->n : NULL);
            if (m < 0)
                imk_fail(t, "payload is not canonical base64");
            else
                t->n += (size_t)m;
        } else if (i == 0 && !(has['a'] && v['a'] == 'a'))
            imk_fail(t, "no payload separator");
    }
    if (!t->bad && !last)
        imk_fail(t, "final chunk missing");
    for (i = 0; i < a.cnt; i++)
        free(a.b[i]);
}

typedef struct {
    int w, h, bad, p2, rw, rh, ncol, defined[256];
    uint8_t* rgb;
    uint8_t* painted;
    uint8_t pal[256][3];
    char why[96];
} ims_t;

static void ims_fail(ims_t* t, const char* w)
{
    if (!t->bad)
        snprintf(t->why, sizeof t->why, "%s", w);
    t->bad = 1;
}

static long ims_num(const uint8_t* s, size_t n, size_t* i)
{
    long v = 0;
    int d = 0;
    while (*i < n && s[*i] >= '0' && s[*i] <= '9') {
        v = v * 10 + (s[(*i)++] - '0');
        d = 1;
        if (v > 100000000)
            return -2;
    }
    return d ? v : -1;
}

static void ims_free(ims_t* t)
{
    free(t->rgb);
    free(t->painted);
    t->rgb = t->painted = NULL;
}

static void ims_decode(const uint8_t* s, size_t n, ims_t* t)
{
    size_t i = 0;
    int cur = -1, x = 0, band = 0, maxw = 0, cap_w = 0, cap_h = 0;
    long params[3] = { -1, -1, -1 };
    int np = 0;
    memset(t, 0, sizeof *t);
    if (n < 5 || s[0] != 0x1b || s[1] != 'P') {
        ims_fail(t, "no DCS");
        return;
    }
    i = 2;
    while (i < n && s[i] != 'q') {
        long v = ims_num(s, n, &i);
        if (np < 3)
            params[np] = v;
        np++;
        if (i < n && s[i] == ';')
            i++;
        else if (i < n && s[i] != 'q') {
            ims_fail(t, "bad DCS parameter");
            return;
        }
    }
    if (i >= n) {
        ims_fail(t, "no q");
        return;
    }
    t->p2 = params[1] < 0 ? 0 : (int)params[1];
    if (t->p2 > 2)
        ims_fail(t, "P2");
    i++;
    if (n < 2 || s[n - 2] != 0x1b || s[n - 1] != '\\') {
        ims_fail(t, "no ST");
        return;
    }
    n -= 2;
    if (i < n && s[i] == '"') {
        long a[4];
        int k;
        i++;
        for (k = 0; k < 4; k++) {
            a[k] = ims_num(s, n, &i);
            if (a[k] < 0 || (k < 3 && (i >= n || s[i] != ';'))) {
                ims_fail(t, "raster attributes");
                return;
            }
            if (k < 3)
                i++;
        }
        if (a[0] != 1 || a[1] != 1 || a[2] < 1 || a[3] < 1 || a[2] > 70000 || a[3] > 70000) {
            ims_fail(t, "raster values");
            return;
        }
        t->rw = (int)a[2];
        t->rh = (int)a[3];
    } else {
        ims_fail(t, "no raster attributes");
        return;
    }
    cap_w = t->rw;
    cap_h = (t->rh + 5) / 6 * 6;
    t->rgb = (uint8_t*)ima_calloc((size_t)cap_w * (size_t)cap_h, 3);
    t->painted = (uint8_t*)ima_calloc((size_t)cap_w * (size_t)cap_h, 1);
    t->w = cap_w;
    t->h = t->rh;
    while (i < n && !t->bad) {
        int c = s[i];
        if (c >= '?' && c <= '~') {
            i++;
            goto paint1;
        }
        if (c == '!') {
            long r;
            i++;
            r = ims_num(s, n, &i);
            if (r < 1 || i >= n || s[i] < '?' || s[i] > '~') {
                ims_fail(t, "repeat");
                break;
            }
            c = s[i++];
            {
                long k;
                for (k = 0; k < r && !t->bad; k++) {
                    int bits = c - '?', b;
                    if (cur < 0) {
                        ims_fail(t, "paint before colour select");
                        break;
                    }
                    if (x >= cap_w) {
                        ims_fail(t, "beyond raster width");
                        break;
                    }
                    for (b = 0; b < 6; b++)
                        if (bits >> b & 1) {
                            size_t o = (size_t)(band * 6 + b) * (size_t)cap_w + (size_t)x;
                            if (band * 6 + b >= t->rh)
                                ims_fail(t, "painted below the raster height");
                            else if (t->painted[o])
                                ims_fail(t, "pixel painted twice");
                            else {
                                t->painted[o] = 1;
                                memcpy(t->rgb + o * 3, t->pal[cur], 3);
                            }
                        }
                    x++;
                    if (x > maxw)
                        maxw = x;
                }
            }
            continue;
        }
        if (c == '$') {
            x = 0;
            i++;
            continue;
        }
        if (c == '-') {
            x = 0;
            band++;
            i++;
            if (band * 6 >= cap_h)
                ims_fail(t, "more bands than the raster");
            continue;
        }
        if (c == '#') {
            long idx, v[3];
            int k;
            i++;
            idx = ims_num(s, n, &i);
            if (idx < 0 || idx > 255) {
                ims_fail(t, "colour index");
                break;
            }
            if (i < n && s[i] == ';') {
                i++;
                if (ims_num(s, n, &i) != 2) {
                    ims_fail(t, "only RGB definitions");
                    break;
                }
                for (k = 0; k < 3; k++) {
                    if (i >= n || s[i] != ';') {
                        ims_fail(t, "colour definition");
                        break;
                    }
                    i++;
                    v[k] = ims_num(s, n, &i);
                    if (v[k] < 0 || v[k] > 100) {
                        ims_fail(t, "percent out of range");
                        break;
                    }
                }
                if (t->bad)
                    break;
                for (k = 0; k < 3; k++)
                    t->pal[idx][k] = (uint8_t)((v[k] * 255 + 50) / 100);
                t->defined[idx] = 1;
            } else if (!t->defined[idx]) {
                ims_fail(t, "colour used before definition");
                break;
            }
            cur = (int)idx;
            continue;
        }
        ims_fail(t, "unexpected byte");
        break;
    paint1:
        {
            int bits = c - '?', b;
            if (bits && cur < 0) {
                ims_fail(t, "paint before colour select");
                break;
            }
            if (x >= cap_w) {
                ims_fail(t, "beyond raster width");
                break;
            }
            for (b = 0; b < 6; b++)
                if (bits >> b & 1) {
                    size_t o = (size_t)(band * 6 + b) * (size_t)cap_w + (size_t)x;
                    if (band * 6 + b >= t->rh)
                        ims_fail(t, "painted below the raster height");
                    else if (t->painted[o])
                        ims_fail(t, "pixel painted twice");
                    else {
                        t->painted[o] = 1;
                        memcpy(t->rgb + o * 3, t->pal[cur], 3);
                    }
                }
            x++;
            if (x > maxw)
                maxw = x;
        }
    }
    (void)maxw;
}

typedef struct {
    uint32_t cp;
    ansi_color_t fg, bg;
} imc_cell_t;

typedef struct {
    imc_cell_t* c;
    int cols, rows, bad;
    char why[96];
} imc_t;

static void imc_free(imc_t* t)
{
    free(t->c);
    t->c = NULL;
}

static void imc_decode(const uint8_t* s, size_t n, int depth, imc_t* t)
{
    size_t i = 0, cap = 0, cnt = 0;
    ansi_color_t fg = { 0, 0, 0, 0 }, bg = { 0, 0, 0, 0 };
    int col = 0, rows = 1, cols = -1;
    (void)depth;
    memset(t, 0, sizeof *t);
    while (i < n && !t->bad) {
        if (s[i] == 0x1b) {
            long p[16];
            int np = 0, k;
            if (i + 1 >= n || s[i + 1] != '[') {
                snprintf(t->why, sizeof t->why, "stray ESC");
                t->bad = 1;
                break;
            }
            i += 2;
            memset(p, 0, sizeof p);
            for (;;) {
                if (i >= n) {
                    t->bad = 1;
                    snprintf(t->why, sizeof t->why, "unterminated CSI");
                    break;
                }
                if (s[i] >= '0' && s[i] <= '9') {
                    if (np == 0)
                        np = 1;
                    p[np - 1] = p[np - 1] * 10 + (s[i++] - '0');
                } else if (s[i] == ';') {
                    if (np == 0)
                        np = 1;
                    if (np < 16)
                        np++;
                    i++;
                } else
                    break;
            }
            if (t->bad)
                break;
            if (i >= n || s[i] != 'm') {
                t->bad = 1;
                snprintf(t->why, sizeof t->why, "CSI other than SGR");
                break;
            }
            i++;
            if (!np)
                np = 1;
            for (k = 0; k < np; k++) {
                long c = p[k];
                if (c == 0) {
                    fg = (ansi_color_t) { 0, 0, 0, 0 };
                    bg = fg;
                } else if ((c == 38 || c == 48) && k + 4 < np + 0 && p[k + 1] == 2) {
                    ansi_color_t col2 = { 2, (uint8_t)p[k + 2], (uint8_t)p[k + 3], (uint8_t)p[k + 4] };
                    if (c == 38)
                        fg = col2;
                    else
                        bg = col2;
                    k += 4;
                } else if ((c == 38 || c == 48) && k + 2 < np + 0 && p[k + 1] == 5) {
                    ansi_color_t col2 = { 1, (uint8_t)p[k + 2], 0, 0 };
                    if (c == 38)
                        fg = col2;
                    else
                        bg = col2;
                    k += 2;
                } else if ((c >= 30 && c <= 37) || (c >= 90 && c <= 97))
                    fg = (ansi_color_t) { 1, (uint8_t)(c < 90 ? c - 30 : c - 90 + 8), 0, 0 };
                else if ((c >= 40 && c <= 47) || (c >= 100 && c <= 107))
                    bg = (ansi_color_t) { 1, (uint8_t)(c < 100 ? c - 40 : c - 100 + 8), 0, 0 };
                else {
                    t->bad = 1;
                    snprintf(t->why, sizeof t->why, "unknown SGR %ld", c);
                }
            }
            continue;
        }
        if (s[i] == '\n') {
            if (cols < 0)
                cols = col;
            else if (cols != col) {
                t->bad = 1;
                snprintf(t->why, sizeof t->why, "ragged rows");
            }
            col = 0;
            rows++;
            i++;
            continue;
        }
        {
            uint32_t cp;
            int l;
            if (s[i] < 0x20 || s[i] == 0x7f) {
                t->bad = 1;
                snprintf(t->why, sizeof t->why, "control byte");
                break;
            }
            if (s[i] < 0x80) {
                cp = s[i];
                l = 1;
            } else if ((s[i] & 0xE0) == 0xC0) {
                cp = s[i] & 0x1F;
                l = 2;
            } else if ((s[i] & 0xF0) == 0xE0) {
                cp = s[i] & 0x0F;
                l = 3;
            } else {
                cp = s[i] & 7;
                l = 4;
            }
            if (i + (size_t)l > n) {
                t->bad = 1;
                break;
            }
            for (int q = 1; q < l; q++)
                cp = cp << 6 | (s[i + (size_t)q] & 63);
            i += (size_t)l;
            if (cnt == cap) {
                cap = cap ? cap * 2 : 64;
                t->c = (imc_cell_t*)ima_realloc(t->c, cap * sizeof *t->c);
            }
            t->c[cnt].cp = cp;
            t->c[cnt].fg = fg;
            t->c[cnt].bg = bg;
            cnt++;
            col++;
        }
    }
    if (cols < 0)
        cols = col;
    else if (cols != col && !t->bad) {
        t->bad = 1;
        snprintf(t->why, sizeof t->why, "ragged last row");
    }
    t->cols = cols;
    t->rows = rows;
    if ((size_t)cols * (size_t)rows != cnt && !t->bad) {
        t->bad = 1;
        snprintf(t->why, sizeof t->why, "cell count");
    }
}

static void imq_px(const ic_img_t* im, int alpha_cut, int has_bg, const uint8_t* bg, int x, int y, uint8_t* rgb, int* opaque)
{
    const uint8_t* p;
    int cut = alpha_cut ? alpha_cut : 128, i;
    if (x >= im->w || y >= im->h) {
        *opaque = 0;
        rgb[0] = rgb[1] = rgb[2] = 0;
        return;
    }
    p = im->px + (im->stride ? im->stride : (size_t)im->w * (size_t)im->channels) * (size_t)y + (size_t)x * (size_t)im->channels;
    for (i = 0; i < 3; i++)
        rgb[i] = p[i];
    *opaque = 1;
    if (im->channels == 4) {
        if (has_bg) {
            for (i = 0; i < 3; i++)
                rgb[i] = (uint8_t)((p[i] * p[3] + bg[i] * (255 - p[3]) + 127) / 255);
        } else
            *opaque = p[3] >= cut;
    }
}

static uint32_t imq_sse_mask(const uint8_t (*c)[3], int n, unsigned mask, int* mean_out)
{
    unsigned s[3] = { 0, 0, 0 }, cnt = 0;
    uint32_t e = 0;
    int i, j, m[3];
    for (i = 0; i < n; i++)
        if (mask >> i & 1u) {
            for (j = 0; j < 3; j++)
                s[j] += c[i][j];
            cnt++;
        }
    for (j = 0; j < 3; j++)
        m[j] = cnt ? (int)((s[j] + cnt / 2) / cnt) : 0;
    for (i = 0; i < n; i++)
        if (mask >> i & 1u)
            for (j = 0; j < 3; j++)
                e += (uint32_t)((c[i][j] - m[j]) * (c[i][j] - m[j]));
    if (mean_out)
        memcpy(mean_out, m, sizeof m);
    return e;
}

static const char* imq_median_map_check(const ic_img_t* im, int alpha_cut, int has_bg, const uint8_t* bg, int colors, const ic_indexed_t* ix)
{
    uint32_t* cnt = (uint32_t*)ima_calloc(65536, sizeof *cnt);
    uint64_t* sum = (uint64_t*)ima_calloc(65536 * 3, sizeof *sum);
    uint8_t* seen = (uint8_t*)ima_calloc((size_t)1 << 21, 1);
    int* res = (int*)ima_malloc(65536 * sizeof *res);
    const char* msg = NULL;
    int x, y, nd = 0, trans = 0, np, k;
    for (k = 0; k < 65536; k++)
        res[k] = -1;
    for (y = 0; y < im->h; y++)
        for (x = 0; x < im->w; x++) {
            uint8_t rgb[3];
            int op;
            unsigned key, ex;
            imq_px(im, alpha_cut, has_bg, bg, x, y, rgb, &op);
            if (!op) {
                trans = 1;
                continue;
            }
            key = (unsigned)(((rgb[0] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[2] >> 3));
            cnt[key]++;
            for (k = 0; k < 3; k++)
                sum[key * 3 + (unsigned)k] += rgb[k];
            ex = (unsigned)rgb[0] << 16 | (unsigned)rgb[1] << 8 | rgb[2];
            if (!(seen[ex >> 3] >> (ex & 7) & 1)) {
                seen[ex >> 3] = (uint8_t)(seen[ex >> 3] | 1u << (ex & 7));
                nd++;
            }
        }
    np = ix->ncol - (ix->transparent >= 0 ? 1 : 0);
    if (nd > 0 && (nd + trans > colors || np < 1)) {
        if (np < 1)
            msg = "no palette";
        for (y = 0; y < im->h && !msg; y++)
            for (x = 0; x < im->w && !msg; x++) {
                uint8_t rgb[3];
                int op, i, best = 1 << 30, bi = 0, m[3];
                unsigned key;
                imq_px(im, alpha_cut, has_bg, bg, x, y, rgb, &op);
                if (!op)
                    continue;
                key = (unsigned)(((rgb[0] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[2] >> 3));
                if (res[key] < 0) {
                    for (k = 0; k < 3; k++)
                        m[k] = (int)((sum[key * 3 + (unsigned)k] + cnt[key] / 2) / cnt[key]);
                    for (i = 0; i < np; i++) {
                        int d = 0;
                        for (k = 0; k < 3; k++)
                            d += (m[k] - ix->pal[i][k]) * (m[k] - ix->pal[i][k]);
                        if (d < best) {
                            best = d;
                            bi = i;
                        }
                    }
                    res[key] = bi;
                }
                if (ix->idx[(size_t)y * (size_t)im->w + (size_t)x] != res[key])
                    msg = "pixel not mapped to the nearest palette entry of its 5-6-5 bin mean";
            }
    }
    free(cnt);
    free(sum);
    free(seen);
    free(res);
    return msg;
}

#endif
