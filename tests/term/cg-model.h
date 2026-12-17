#ifndef CG_MODEL_H
#define CG_MODEL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-ansi.h"
#include "dyn-cellgrid.h"
#include "dyn-unicode-width.h"

typedef struct {
    uint32_t (*below)(void* ud, uint32_t n);
    void* ud;
} cgm_src_t;

static uint32_t cgm_r(cgm_src_t* s, uint32_t n)
{
    return n ? s->below(s->ud, n) : 0;
}

static const char* const CGM_ATOMS[] = {
    "a", "b", "hello", " ", "  ", "x", "Zebra", "0123456789",
    "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", "\xed\x95\x9c\xea\xb5\xad", "\xef\xbd\x97\xef\xbd\x89\xef\xbd\x84\xef\xbd\x85",
    "e\xcc\x81", "a\xcc\x81\xcc\x82\xcc\x83", "\xf0\x9f\x98\x80", "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd", "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7\xe2\x80\x8d\xf0\x9f\x91\xa6",
    "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5", "\xe2\x9d\xa4\xef\xb8\x8f", "1\xef\xb8\x8f\xe2\x83\xa3", "\xe2\x98\xba\xef\xb8\x8e", "\xe2\x9d\xa4",
    "\xe1\x84\x80\xe1\x85\xa1\xe1\x86\xa8", "\xe0\xa4\x95\xe0\xa5\x8d\xe0\xa4\xb7", "\xd8\x80" "a", "\xce\xb1\xce\xb2", "\xe2\x80\xa6",
    "\n", "\t", "\r\n", "\x1b[31m", "\x1b]0;t\x07", "\x7f", "\xc2\x85", "\xc2\x9b" "31m",
    "\xe2\x80\x8b", "\xe2\x80\x8d", "\xef\xb8\x8f", "\xcc\x81",
    "\xff", "\xc3", "\xe2\x82", "\xed\xa0\x80", "\xf0\x9f\x98", "\xc0\x80",
    "\xe2\x80\xaa\xe2\x80\xae", "\xe2\x9a\xa1", "\xe2\x9a\xa0\xef\xb8\x8f", "\xf0\x9f\xa7\x91\xe2\x80\x8d\xf0\x9f\x92\xbb", "\xf0\x9f\x8f\xb4\xf3\xa0\x81\xa7\xf3\xa0\x81\xa2\xf3\xa0\x81\xa5\xf3\xa0\x81\xae\xf3\xa0\x81\xa7\xf3\xa0\x81\xbf"
};
#define CGM_NATOMS (sizeof(CGM_ATOMS) / sizeof(CGM_ATOMS[0]))


static size_t cgm_text(cgm_src_t* s, uint8_t* buf, size_t cap)
{
    size_t n = 0, parts = 1 + cgm_r(s, 8);
    while (parts--) {
        uint32_t k = cgm_r(s, 100);
        if (k < 3 && n + 80 < cap) {
            size_t i;
            buf[n++] = 'z';
            for (i = 0; i < 40; i++) {
                buf[n++] = 0xcc;
                buf[n++] = (uint8_t)(0x80 + (cgm_r(s, 0x30)));
            }
        } else if (k < 6 && n < cap) {
            buf[n++] = 0;
        } else {
            const char* a = CGM_ATOMS[cgm_r(s, (uint32_t)CGM_NATOMS)];
            size_t l = strlen(a);
            if (n + l > cap)
                break;
            memcpy(buf + n, a, l);
            n += l;
        }
    }
    return n;
}

static ansi_color_t cgm_color(cgm_src_t* s)
{
    ansi_color_t c = { 0, 0, 0, 0 };
    uint32_t k = cgm_r(s, 10);
    if (k < 4)
        return c;
    if (k < 7) {
        c.kind = 1;
        c.a = (uint8_t)(cgm_r(s, 4) == 0 ? cgm_r(s, 256) : cgm_r(s, 16));
        return c;
    }
    c.kind = 2;
    c.a = (uint8_t)cgm_r(s, 4) * 85;
    c.b = (uint8_t)cgm_r(s, 4) * 85;
    c.c = (uint8_t)cgm_r(s, 4) * 85;
    if (cgm_r(s, 5) == 0) {
        c.a = (uint8_t)cgm_r(s, 256);
        c.b = (uint8_t)cgm_r(s, 256);
    }
    return c;
}

static ansi_style_t cgm_style(cgm_src_t* s)
{
    ansi_style_t st;
    memset(&st, 0, sizeof st);
    if (cgm_r(s, 3) == 0)
        return st;
    st.fg = cgm_color(s);
    st.bg = cgm_color(s);
    if (cgm_r(s, 2))
        st.attrs = cgm_r(s, 256) & (cgm_r(s, 3) ? 0x13u : 0xffu);
    if (cgm_r(s, 3) == 0) {
        st.attrs |= cgm_r(s, 6) << ANSI_UL_SHIFT;
        st.ul = cgm_color(s);
    }
    return st;
}

static const char* const CGM_URIS[] = { "https://a.example/x", "http://b.example/", "mailto:u%40e.example", "https://c.example/long/path?q=1", "x-app://thing" };

static int cgm_link(cgm_src_t* s, cg_grid_t* g)
{
    uint32_t i = cgm_r(s, 5);
    static const char* const sch[] = { "https", "http", "mailto", "x-app", NULL };
    char id[8] = "";
    size_t idn = 0;
    int r;
    if (cgm_r(s, 3) == 0) {
        id[0] = (char)('a' + cgm_r(s, 3));
        idn = 1;
    }
    r = cg_link(g, (const uint8_t*)CGM_URIS[i], strlen(CGM_URIS[i]), (const uint8_t*)id, idn, sch);
    return r > 0 ? r : 0;
}

static void cgm_mutate(cgm_src_t* s, cg_grid_t* g, int depth)
{
    uint8_t buf[512];
    int w = cg_width(g), h = cg_height(g);
    uint32_t op = cgm_r(s, 100);
    ansi_style_t st = cgm_style(s);
    unsigned link = cgm_r(s, 4) == 0 ? (unsigned)cgm_link(s, g) : 0;
    int nx;
    if (op < 55) {
        size_t n = cgm_text(s, buf, sizeof buf);
        int x = (int)cgm_r(s, (uint32_t)(w + 8)) - 4, y = (int)cgm_r(s, (uint32_t)(h + 2)) - 1;
        cg_rect_t clip, *cp = NULL;
        if (cgm_r(s, 4) == 0) {
            clip.x = (int)cgm_r(s, (uint32_t)(w + 1));
            clip.y = (int)cgm_r(s, (uint32_t)(h + 1));
            clip.w = (int)cgm_r(s, (uint32_t)(w + 1));
            clip.h = (int)cgm_r(s, 3);
            cp = &clip;
        }
        (void)cg_put(g, x, y, buf, n, &st, link, cp, &nx);
    } else if (op < 70) {
        size_t n = cgm_r(s, 3) == 0 ? 0 : cgm_text(s, buf, 12);
        cg_rect_t r;
        r.x = (int)cgm_r(s, (uint32_t)(w + 4)) - 2;
        r.y = (int)cgm_r(s, (uint32_t)(h + 2)) - 1;
        r.w = (int)cgm_r(s, (uint32_t)(w + 2));
        r.h = (int)cgm_r(s, (uint32_t)(h + 1));
        (void)cg_fill(g, r, buf, n, &st, link);
    } else if (op < 74) {
        if (cgm_r(s, 3) == 0)
            (void)cg_clear(g, &st);
    } else if (op < 90 && depth < 2) {
        int lw = 1 + (int)cgm_r(s, 8), lh = 1 + (int)cgm_r(s, 4), k, nl = 1 + (int)cgm_r(s, 3);
        cg_grid_t* ls[3] = { NULL, NULL, NULL };
        cg_layer_t ly[3];
        for (k = 0; k < nl; k++) {
            int j;
            if (cg_grid_new(&ls[k], NULL, lw, lh))
                return;
            for (j = 0; j < 3; j++)
                cgm_mutate(s, ls[k], depth + 1);
            memset(&ly[k], 0, sizeof ly[k]);
            ly[k].grid = ls[k];
            ly[k].x = (int)cgm_r(s, (uint32_t)(w + 4)) - 2;
            ly[k].y = (int)cgm_r(s, (uint32_t)(h + 2)) - 1;
            ly[k].z = (int)cgm_r(s, 3);
            ly[k].opaque = (int)cgm_r(s, 2);
            if (cgm_r(s, 3) == 0) {
                ly[k].src.x = (int)cgm_r(s, 3);
                ly[k].src.y = (int)cgm_r(s, 2);
                ly[k].src.w = 1 + (int)cgm_r(s, (uint32_t)lw);
                ly[k].src.h = 1 + (int)cgm_r(s, (uint32_t)lh);
            }
        }
        (void)cg_composite(g, ly, (size_t)nl);
        for (k = 0; k < nl; k++)
            cg_grid_free(ls[k]);
    } else {
        size_t n = cgm_text(s, buf, 40);
        (void)cg_put(g, (int)cgm_r(s, (uint32_t)(w + 1)), (int)cgm_r(s, (uint32_t)(h + 1)), buf, n, NULL, 0, NULL, &nx);
    }
}

static ansi_profile_t cgm_profile(cgm_src_t* s)
{
    static const int depths[] = { ANSI_DEPTH_TRUE, ANSI_DEPTH_256, ANSI_DEPTH_16, ANSI_DEPTH_NONE, ANSI_DEPTH_TRUE };
    ansi_profile_t p;
    p.depth = depths[cgm_r(s, 5)];
    p.caps = ANSI_CAP_MODERN;
    if (cgm_r(s, 4) == 0)
        p.caps &= ~(unsigned)ANSI_CAP_UL_STYLES;
    if (cgm_r(s, 4) == 0)
        p.caps &= ~(unsigned)ANSI_CAP_UL_COLOR;
    if (cgm_r(s, 4) == 0)
        p.caps &= ~(unsigned)ANSI_CAP_OVERLINE;
    if (cgm_r(s, 3) == 0)
        p.caps |= ANSI_CAP_COLON;
    return p;
}

static void* cgm_calloc(size_t n, size_t sz)
{
    void* p;
    if (sz && n > (size_t)-1 / sz)
        abort();
    p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p)
        abort();
    return p;
}

static void* cgm_realloc(void* p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        abort();
    return p;
}

typedef struct {
    char* p;
    size_t n, cap;
} cgm_buf_t;

static void cgm_put(cgm_buf_t* b, const void* s, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 64;
        b->p = (char*)cgm_realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
}

static void cgm_naive(const cg_grid_t* g, ansi_profile_t pr, cgm_buf_t* out)
{
    int x, y, w = cg_width(g), h = cg_height(g);
    char t[256];
    ptrdiff_t n;
    cgm_put(out, "\x1b[0m\x1b[2J", 8);
    for (y = 0; y < h; y++) {
        n = snprintf(t, sizeof t, "\x1b[%d;1H", y + 1);
        cgm_put(out, t, (size_t)n);
        for (x = 0; x < w; x++) {
            cg_view_t v;
            (void)cg_get(g, x, y, &v);
            if (v.width == 0)
                continue;
            n = ansi_sgr(t, sizeof t, &v.style, pr);
            cgm_put(out, t, (size_t)n);
            if (v.link) {
                const char *u, *id;
                size_t un, idn;
                char sch[40];
                const char* sl[2];
                size_t k = 0;
                (void)cg_link_get(g, v.link, &u, &un, &id, &idn);
                while (k < un && u[k] != ':')
                    k++;
                memcpy(sch, u, k);
                sch[k] = 0;
                for (n = 0; sch[n]; n++)
                    if (sch[n] >= 'A' && sch[n] <= 'Z')
                        sch[n] = (char)(sch[n] + 32);
                sl[0] = sch;
                sl[1] = NULL;
                {
                    char lb[2300];
                    n = ansi_link_open(lb, sizeof lb, u, un, id, idn, sl);
                    cgm_put(out, lb, (size_t)n);
                }
            }
            cgm_put(out, v.text, v.len);
            if (v.link)
                cgm_put(out, "\x1b]8;;\x1b\\", 7);
        }
    }
    cgm_put(out, "\x1b[0m", 4);
}

static int cgm_color_eq(ansi_color_t a, ansi_color_t b)
{
    return a.kind == b.kind && (a.kind == 0 || (a.a == b.a && (a.kind == 1 || (a.b == b.b && a.c == b.c))));
}

static ansi_style_t cgm_vis(ansi_style_t s, const cg_view_t* v, ansi_profile_t pr)
{
    unsigned ul;
    int blank = v->len == 1 && v->text[0] == ' ' && v->width == 1;
    s.fg = ansi_color_down(s.fg, pr.depth);
    s.bg = ansi_color_down(s.bg, pr.depth);
    s.ul = (pr.caps & ANSI_CAP_UL_COLOR) ? ansi_color_down(s.ul, pr.depth) : (ansi_color_t) { 0, 0, 0, 0 };
    ul = (s.attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT;
    if (ul > ANSI_UL_SINGLE && !(pr.caps & ANSI_CAP_UL_STYLES))
        s.attrs = (s.attrs & ~(unsigned)ANSI_UL_MASK) | (ANSI_UL_SINGLE << ANSI_UL_SHIFT);
    if (!(pr.caps & ANSI_CAP_OVERLINE))
        s.attrs &= ~(unsigned)ANSI_OVERLINE;
    if (!(s.attrs & ANSI_UL_MASK))
        s.ul = (ansi_color_t) { 0, 0, 0, 0 };
    if (blank && !(s.attrs & (ANSI_UL_MASK | ANSI_STRIKE | ANSI_OVERLINE | ANSI_INVERSE))) {
        s.fg = (ansi_color_t) { 0, 0, 0, 0 };
        s.attrs &= ~(unsigned)(ANSI_BOLD | ANSI_DIM | ANSI_ITALIC | ANSI_BLINK | ANSI_HIDDEN);
    }
    return s;
}

static int cgm_fx = -1, cgm_fy = -1;

static int cgm_cell_eq(const cg_grid_t* a, const cg_grid_t* b, int x, int y, ansi_profile_t pr, char* why, size_t whycap)
{
    cg_view_t p, q;
    ansi_style_t s, t;
    (void)cg_get(a, x, y, &p);
    (void)cg_get(b, x, y, &q);
    s = cgm_vis(p.style, &p, pr);
    t = cgm_vis(q.style, &q, pr);
    if (p.width != q.width || p.len != q.len || memcmp(p.text, q.text, p.len) || s.attrs != t.attrs || !cgm_color_eq(s.fg, t.fg) || !cgm_color_eq(s.bg, t.bg) || !cgm_color_eq(s.ul, t.ul)) {
        cgm_fx = x;
        cgm_fy = y;
        snprintf(why, whycap, "cell (%d,%d): width %d/%d len %zu/%zu attrs %x/%x fg %d:%d/%d:%d bg %d:%d/%d:%d ul %d/%d", x, y, p.width, q.width, p.len, q.len, s.attrs, t.attrs, s.fg.kind, s.fg.a, t.fg.kind, t.fg.a, s.bg.kind, s.bg.a, t.bg.kind, t.bg.a, s.ul.kind, t.ul.kind);
        return 0;
    }
    if ((p.link == 0) != (q.link == 0)) {
        snprintf(why, whycap, "cell (%d,%d): link presence", x, y);
        return 0;
    }
    if (p.link) {
        const char *u1, *i1, *u2, *i2;
        size_t n1, m1, n2, m2;
        (void)cg_link_get(a, p.link, &u1, &n1, &i1, &m1);
        (void)cg_link_get(b, q.link, &u2, &n2, &i2, &m2);
        if (n1 != n2 || m1 != m2 || memcmp(u1, u2, n1) || memcmp(i1, i2, m1)) {
            snprintf(why, whycap, "cell (%d,%d): link target", x, y);
            return 0;
        }
    }
    return 1;
}

static int cgm_vis_equal(const cg_grid_t* a, const cg_grid_t* b, ansi_profile_t pr, char* why, size_t whycap)
{
    int x, y;
    if (cg_width(a) != cg_width(b) || cg_height(a) != cg_height(b)) {
        snprintf(why, whycap, "size %dx%d vs %dx%d", cg_width(a), cg_height(a), cg_width(b), cg_height(b));
        return 0;
    }
    for (y = 0; y < cg_height(a); y++)
        for (x = 0; x < cg_width(a); x++)
            if (!cgm_cell_eq(a, b, x, y, pr, why, whycap))
                return 0;
    return 1;
}

static int cgm_legacy_ok(const cg_grid_t* back, const cg_grid_t* vt, ansi_profile_t pr, char* why, size_t whycap)
{
    int x, y, w = cg_width(back), h = cg_height(back);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            cg_view_t v, q;
            size_t st = 0, i, len;
            uint32_t basew = 0;
            int k;
            (void)cg_get(back, x, y, &v);
            if (v.width == 0)
                continue;
            while (st < v.len && !uw_cp_width(uw_decode(v.text + st, v.len - st, &len), 1))
                st += len;
            i = st;
            while (i < v.len) {
                uint32_t cw = uw_cp_width(uw_decode(v.text + i, v.len - i, &len), 1);
                if (cw) {
                    if (basew)
                        break;
                    basew = cw;
                }
                i += len;
            }
            if (st == 0 && i == v.len && basew == (uint32_t)v.width) {
                for (k = 0; k < v.width; k++)
                    if (!cgm_cell_eq(back, vt, x + k, y, pr, why, whycap))
                        return 0;
                continue;
            }
            if (basew && basew <= (uint32_t)v.width) {
                (void)cg_get(vt, x, y, &q);
                if (q.width != (int)basew || q.len != i - st || memcmp(q.text, v.text + st, i - st)) {
                    snprintf(why, whycap, "legacy cell (%d,%d): prefix expected len %zu width %u got len %zu width %d", x, y, i - st, basew, q.len, q.width);
                    return 0;
                }
                k = (int)basew;
            } else
                k = 0;
            for (; k < v.width; k++) {
                (void)cg_get(vt, x + k, y, &q);
                if (q.width != 1 || q.len != 1 || q.text[0] != ' ') {
                    snprintf(why, whycap, "legacy cell (%d,%d): column %d not blank", x, y, k);
                    return 0;
                }
            }
        }
    return 1;
}

static size_t cgm_split(cgm_src_t* s, size_t left)
{
    return left <= 1 ? left : 1 + cgm_r(s, (uint32_t)(left < 300 ? left : 300));
}

static int cgm_joinable(const cg_grid_t* g)
{
    int x, y;
    for (y = 0; y < cg_height(g); y++)
        for (x = 0; x < cg_width(g); x++) {
            cg_view_t a, b;
            uint8_t buf[80];
            uw_opts o = uw_opts_default();
            uint32_t w;
            (void)cg_get(g, x, y, &a);
            if (a.width == 1 && x == cg_width(g) - 1 && a.len > 1) {
                size_t cl;
                (void)uw_decode(a.text, a.len, &cl);
                (void)uw_next(&o, a.text, cl, 0, &w);
                if (w == 2)
                    return 1;
            }
            if (!a.width || x + a.width >= cg_width(g))
                continue;
            (void)cg_get(g, x + a.width, y, &b);
            if (!b.width || (a.text[a.len - 1] < 0x80 && b.text[0] < 0x80))
                continue;
            memcpy(buf, a.text, a.len);
            memcpy(buf + a.len, b.text, b.len);
            if (uw_next(&o, buf, a.len + b.len, 0, &w) > a.len)
                return 1;
        }
    return 0;
}

static int cgm_has_mismatch(const cg_grid_t* g)
{
    int x, y;
    for (y = 0; y < cg_height(g); y++)
        for (x = 0; x < cg_width(g); x++) {
            cg_view_t v;
            size_t i = 0, len;
            int ncp = 0;
            (void)cg_get(g, x, y, &v);
            while (v.width && i < v.len) {
                (void)uw_decode(v.text + i, v.len - i, &len);
                i += len;
                ncp++;
            }
            if (ncp > 1)
                return 1;
        }
    return 0;
}

static int cgm_feed_chunks(cgm_src_t* s, cg_vt_t* v, const char* b, size_t n)
{
    size_t pos;
    for (pos = 0; pos < n;) {
        size_t k = cgm_split(s, n - pos);
        if (cg_vt_feed(v, (const uint8_t*)b + pos, k))
            return -1;
        pos += k;
    }
    return 0;
}

#define CGM_FAIL(...) (snprintf(why, whycap, __VA_ARGS__), 1)

static int cgm_replay(cgm_src_t* s, char* why, size_t whycap)
{
    int big = cgm_r(s, 20) == 0, w = 1 + (int)cgm_r(s, big ? 120 : 40), h = 1 + (int)cgm_r(s, big ? 30 : 10), f, nf = 1 + (int)cgm_r(s, 7), rc = 0;
    cg_grid_t *back = NULL, *copy = NULL;
    cg_screen_t *s1 = NULL, *s2 = NULL;
    cg_vt_t *vt = NULL, *vl = NULL;
    cgm_buf_t nv = { NULL, 0, 0 };
    char *b1 = NULL, *b2 = NULL, sub[300];
    size_t cap = 0;
    ptrdiff_t last_n = 0;
    int poisoned = 0;
    int dirty = 0;
    unsigned last_flags = 0;
    why[0] = 0;
    if (cg_grid_new(&back, NULL, w, h) || cg_screen_new(&s1, NULL, w, h) || cg_screen_new(&s2, NULL, w, h) || cg_vt_new(&vt, NULL, w, h, 0) || cg_vt_new(&vl, NULL, w, h, CG_VT_LEGACY))
        return CGM_FAIL("setup");
    for (f = 0; f < nf && !rc; f++) {
        cg_render_opts_t o;
        ptrdiff_t q, n1, n2, again;
        int k, nm = cgm_r(s, 6) == 0 ? 20 : (int)cgm_r(s, 5);
        char tmp[8];
        o.flags = (cgm_r(s, 2) ? CG_R_SYNC : 0) | (cgm_r(s, 10) < 7 ? CG_R_GRAPHEMES : 0) | (cgm_r(s, 2) ? CG_R_REPEAT : 0) | (cgm_r(s, 2) ? CG_R_ERASE : 0) | (cgm_r(s, 2) ? CG_R_KEEP_PEN : 0) | (cgm_r(s, 2) ? CG_R_CTRL : 0);
        o.profile = cgm_profile(s);
        o.cursor = (int)cgm_r(s, 3);
        o.cx = (int)cgm_r(s, (uint32_t)w);
        o.cy = (int)cgm_r(s, (uint32_t)h);
        for (k = 0; k < nm; k++)
            cgm_mutate(s, back, 0);
        if (f && cgm_r(s, 12) == 0) {
            cg_screen_invalidate(s1);
            cg_screen_invalidate(s2);
            cg_vt_free(vt);
            cg_vt_free(vl);
            if (cg_vt_new(&vt, NULL, w, h, 0) || cg_vt_new(&vl, NULL, w, h, CG_VT_LEGACY))
                return CGM_FAIL("vt");
            poisoned = 0;
            dirty = 0;
            (void)tmp;
        }
        if (cg_check(back))
            return CGM_FAIL("frame %d: back grid invalid (%d)", f, cg_check(back));
        poisoned |= cgm_joinable(back);
        if (!(o.flags & CG_R_GRAPHEMES))
            dirty |= cgm_has_mismatch(back);
        q = cg_render(s1, back, &o, NULL, 0);
        if (q < 0) {
            rc = CGM_FAIL("frame %d: size query rc %td", f, q);
            break;
        }
        if ((size_t)q + 1 > cap) {
            cap = (size_t)q * 2 + 64;
            b1 = (char*)cgm_realloc(b1, cap);
            b2 = (char*)cgm_realloc(b2, cap);
        }
        if (q > 0 && cg_render(s1, back, &o, b1, (size_t)q - 1) != q) {
            rc = CGM_FAIL("frame %d: short buffer did not return the needed size", f);
            break;
        }
        n1 = cg_render(s1, back, &o, b1, cap);
        if (getenv("CGM_DUMP")) {
            ptrdiff_t ii;
            printf("FRAME %d flags %x cursor %d (%d,%d) n=%td: ", f, o.flags, o.cursor, o.cx, o.cy, n1);
            for (ii = 0; ii < n1 && ii < 400; ii++)
                printf(b1[ii] == 0x1b ? "\\e" : (unsigned char)b1[ii] < 32 || (unsigned char)b1[ii] > 126 ? "\\x%02x" : "%c", (unsigned char)b1[ii]);
            printf("\n");
        }
        last_n = n1;
        last_flags = o.flags;
        if (cg_grid_copy(&copy, back)) {
            rc = CGM_FAIL("copy");
            break;
        }
        n2 = cg_render(s2, copy, &o, b2, cap);
        cg_grid_free(copy);
        copy = NULL;
        if (n1 != q || n2 != n1 || memcmp(b1, b2, (size_t)n1)) {
            rc = CGM_FAIL("frame %d: damage-driven render (%td bytes, query %td) differs from the full-scan render (%td bytes)", f, n1, q, n2);
            break;
        }
        if (cgm_feed_chunks(s, vt, b1, (size_t)n1) || cgm_feed_chunks(s, vl, b1, (size_t)n1)) {
            rc = CGM_FAIL("feed");
            break;
        }
        again = cg_render(s1, back, &o, b2, cap);
        if (again != 0)
            rc = CGM_FAIL("frame %d: second render of the same frame gave %td bytes", f, again);
        if (!rc && !poisoned && (o.flags & CG_R_GRAPHEMES) && !cgm_vis_equal(back, cg_vt_grid(vt), o.profile, sub, sizeof sub))
            rc = CGM_FAIL("frame %d replay (2027): %s", f, sub);
        if (!rc && !poisoned && !(o.flags & CG_R_GRAPHEMES) && !cgm_legacy_ok(back, cg_vt_grid(vl), o.profile, sub, sizeof sub))
            rc = CGM_FAIL("frame %d replay (legacy): %s", f, sub);
        if (!rc && !poisoned && !(o.flags & CG_R_GRAPHEMES) && !dirty && !cgm_vis_equal(back, cg_vt_grid(vt), o.profile, sub, sizeof sub))
            rc = CGM_FAIL("frame %d replay (no clusters, 2027 model): %s", f, sub);
        if (!rc && (cg_check(cg_vt_grid(vt)) || cg_check(cg_vt_grid(vl))))
            rc = CGM_FAIL("frame %d: terminal model grid invalid", f);
        if (!rc && !poisoned) {
            int cx, cy, vis;
            cg_vt_cursor((o.flags & CG_R_GRAPHEMES) ? vt : vl, &cx, &cy, &vis);
            if (o.cursor == CG_CUR_SHOW && (cx != o.cx || cy != o.cy || !vis))
                rc = CGM_FAIL("frame %d: cursor (%d,%d,%d) want (%d,%d,1)", f, cx, cy, vis, o.cx, o.cy);
            if (o.cursor == CG_CUR_HIDE && vis)
                rc = CGM_FAIL("frame %d: cursor not hidden", f);
        }
        if (!rc) {
            int hb = n1 >= 8 && !memcmp(b1, "\x1b[?2026h", 8), he = n1 >= 8 && !memcmp(b1 + n1 - 8, "\x1b[?2026l", 8);
            if (hb != he || (hb && !(o.flags & CG_R_SYNC)))
                rc = CGM_FAIL("frame %d: sync wrapper begin %d end %d flag %d", f, hb, he, (int)(o.flags & CG_R_SYNC));
        }
        if (!rc && !poisoned) {
            cg_vt_t* nvt = NULL;
            nv.n = 0;
            cgm_naive(back, o.profile, &nv);
            if (cg_vt_new(&nvt, NULL, w, h, 0) || cgm_feed_chunks(s, nvt, nv.p, nv.n))
                rc = CGM_FAIL("naive feed");
            else if (!cgm_vis_equal(back, cg_vt_grid(nvt), o.profile, sub, sizeof sub))
                rc = CGM_FAIL("frame %d: naive renderer replay differs (model vs naive disagree): %s", f, sub);
            cg_vt_free(nvt);
        }
    }
    if (rc && getenv("CGM_DUMP")) {
        if (cgm_fx >= 0) {
            cg_view_t bv, fv, tv;
            (void)cg_get(back, cgm_fx, cgm_fy, &bv);
            (void)cg_get(cg_screen_front(s1), cgm_fx, cgm_fy, &fv);
            (void)cg_get(cg_vt_grid(vt), cgm_fx, cgm_fy, &tv);
            printf("at (%d,%d) back[w%d len%zu a%x fg%d:%d bg%d:%d ul%d:%d] front[w%d len%zu a%x fg%d:%d bg%d:%d ul%d:%d] vt[w%d len%zu a%x fg%d:%d bg%d:%d]\n", cgm_fx, cgm_fy, bv.width, bv.len, bv.style.attrs, bv.style.fg.kind, bv.style.fg.a, bv.style.bg.kind, bv.style.bg.a, bv.style.ul.kind, bv.style.ul.a, fv.width, fv.len, fv.style.attrs, fv.style.fg.kind, fv.style.fg.a, fv.style.bg.kind, fv.style.bg.a, fv.style.ul.kind, fv.style.ul.a, tv.width, tv.len, tv.style.attrs, tv.style.fg.kind, tv.style.fg.a, tv.style.bg.kind, tv.style.bg.a);
        }
        int yy;
        size_t ii;
        printf("--- dump: %dx%d flags %x bytes %td\n", w, h, last_flags, last_n);
        for (yy = 0; yy < h; yy++) {
            char rb[600];
            ptrdiff_t m = cg_row_text(back, yy, rb, sizeof rb - 1);
            printf("row %2d [%.*s]\n", yy, (int)(m > 0 ? m : 0), rb);
        }
        for (ii = 0; ii < (size_t)(last_n > 0 ? last_n : 0) && ii < 2000; ii++)
            printf(b1[ii] == 0x1b ? "\\e" : (unsigned char)b1[ii] < 32 || (unsigned char)b1[ii] > 126 ? "\\x%02x" : "%c", (unsigned char)b1[ii]);
        printf("\n");
    }
    cg_grid_free(back);
    cg_screen_free(s1);
    cg_screen_free(s2);
    cg_vt_free(vt);
    cg_vt_free(vl);
    free(b1);
    free(b2);
    free(nv.p);
    return rc;
}

#endif
