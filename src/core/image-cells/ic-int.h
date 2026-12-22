#ifndef IC_INT_H
#define IC_INT_H

#include <stdlib.h>
#include <string.h>

#include "../dyn-image-cells.h"

typedef struct {
    char* p;
    size_t cap, n;
    unsigned keys;
} iw_t;

static inline void iw_init(iw_t* w, char* p, size_t cap)
{
    w->p = p;
    w->cap = p ? cap : 0;
    w->n = 0;
    w->keys = 0;
}

static inline void iw_c(iw_t* w, char c)
{
    if (w->n < w->cap)
        w->p[w->n] = c;
    w->n++;
}

static inline void iw_mem(iw_t* w, const void* s, size_t n)
{
    if (w->n < w->cap)
        memcpy(w->p + w->n, s, n < w->cap - w->n ? n : w->cap - w->n);
    w->n += n;
}

static inline void iw_str(iw_t* w, const char* s)
{
    iw_mem(w, s, strlen(s));
}

static inline void iw_u(iw_t* w, uint64_t v)
{
    char t[20];
    int k = 0;
    do {
        t[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (k)
        iw_c(w, t[--k]);
}

static inline void iw_i(iw_t* w, int64_t v)
{
    if (v < 0) {
        iw_c(w, '-');
        iw_u(w, (uint64_t)0 - (uint64_t)v);
    } else
        iw_u(w, (uint64_t)v);
}

static inline void iw_key(iw_t* w, char k, int64_t v)
{
    if (w->keys++)
        iw_c(w, ',');
    iw_c(w, k);
    iw_c(w, '=');
    iw_i(w, v);
}

static inline void iw_keyc(iw_t* w, char k, int v)
{
    if (w->keys++)
        iw_c(w, ',');
    iw_c(w, k);
    iw_c(w, '=');
    iw_c(w, (char)v);
}

static inline void iw_utf8(iw_t* w, uint32_t c)
{
    if (c < 0x80)
        iw_c(w, (char)c);
    else if (c < 0x800) {
        iw_c(w, (char)(0xC0 | (c >> 6)));
        iw_c(w, (char)(0x80 | (c & 63)));
    } else if (c < 0x10000) {
        iw_c(w, (char)(0xE0 | (c >> 12)));
        iw_c(w, (char)(0x80 | ((c >> 6) & 63)));
        iw_c(w, (char)(0x80 | (c & 63)));
    } else {
        iw_c(w, (char)(0xF0 | (c >> 18)));
        iw_c(w, (char)(0x80 | ((c >> 12) & 63)));
        iw_c(w, (char)(0x80 | ((c >> 6) & 63)));
        iw_c(w, (char)(0x80 | (c & 63)));
    }
}

static inline ptrdiff_t iw_done(const iw_t* w)
{
    return w->n > (size_t)PTRDIFF_MAX ? IC_E_BIG : (ptrdiff_t)w->n;
}

static inline void* ic_realloc(ic_alloc_fn f, void* p, size_t n)
{
    if (f)
        return f(p, n);
    if (!n) {
        free(p);
        return NULL;
    }
    if (!p)
        return malloc(n);
    return realloc(p, n);
}

static inline const uint8_t* ic_px(const ic_img_t* im, int x, int y)
{
    size_t st = im->stride ? im->stride : (size_t)im->w * (size_t)im->channels;
    return im->px + (size_t)y * st + (size_t)x * (size_t)im->channels;
}

int ic_img_ok(const ic_img_t* im);

typedef struct {
    int ch, cut, has_bg;
    uint8_t bg[3];
} ic_pix_t;

static inline int ic_pix(const ic_pix_t* k, const uint8_t* p, uint8_t* rgb)
{
    if (k->ch == 3) {
        rgb[0] = p[0];
        rgb[1] = p[1];
        rgb[2] = p[2];
        return 1;
    }
    if (k->has_bg) {
        unsigned a = p[3], i;
        for (i = 0; i < 3; i++)
            rgb[i] = (uint8_t)((p[i] * a + k->bg[i] * (255u - a) + 127u) / 255u);
        return 1;
    }
    rgb[0] = p[0];
    rgb[1] = p[1];
    rgb[2] = p[2];
    return p[3] >= k->cut;
}

int ic_pix_init(ic_pix_t* k, const ic_img_t* im, int alpha_cut, int has_bg, const uint8_t* bg);
extern const uint32_t ic_diacritics[IC_PLACEHOLDERS];

#endif
