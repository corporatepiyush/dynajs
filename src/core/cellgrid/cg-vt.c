#include "cg-int.h"

#define VT_ARG(ev, i, d) ((i) < (ev)->nparams && (ev)->params[i] > 0 ? (ev)->params[i] : (d))
#define VT_POLL_UNITS ((size_t)1 << 22)
#define VT_PLACE_UNITS 16u

struct cg_vt {
    cg_alloc_fn alloc;
    cg_grid_t* g;
    vtp_t* p;
    int cx, cy, pending, vis, wrap, clusters;
    int oom, abort;
    size_t work;
    int (*poll)(void* ud);
    void* ud;
    unsigned flags;
    int top, bottom;
    ansi_style_t pen;
    unsigned pen_link;
    int sx, sy, spending, sw;
    ansi_style_t spen;
    unsigned splink;
    uint32_t sepoch;
    int last_ok, last_x, last_y, last_w;
    uint8_t last_b[CG_CLUSTER_MAX + 4];
    size_t last_n;
    uint8_t pre_b[CG_CLUSTER_MAX + 4];
    size_t pre_n;
    cg_snap_t snap;
};

static void vt_write(cg_vt_t* v, cg_grid_t* g, int x, int y, const uint8_t* b, size_t n, int width, const ansi_style_t* st, unsigned link)
{
    if (cg_write_cluster(g, x, y, b, n, width, st, link) == CG_E_NOMEM)
        v->oom = 1;
}

static void vt_work(cg_vt_t* v, size_t units)
{
    v->work += units;
    if (v->work < VT_POLL_UNITS)
        return;
    v->work = 0;
    if (v->poll && v->poll(v->ud))
        v->abort = 1;
}

static void vt_scroll(cg_vt_t* v, int top, int bottom, int n, const ansi_style_t* st)
{
    int hh = bottom - top + 1, k = n < 0 ? -n : n;
    if (hh > 0 && k)
        vt_work(v, (size_t)(k < hh ? k : hh) * (size_t)v->g->w + (size_t)hh);
    cg_scroll_rows(v->g, top, bottom, n, st);
}

static void vt_reset_modes(cg_vt_t* v, unsigned flags)
{
    v->cx = v->cy = v->pending = 0;
    v->vis = 1;
    v->wrap = 1;
    v->clusters = !(flags & CG_VT_LEGACY);
    v->top = 0;
    v->bottom = v->g->h - 1;
    memset(&v->pen, 0, sizeof v->pen);
    v->pen_link = 0;
    v->sx = v->sy = v->spending = 0;
    v->sw = 1;
    memset(&v->spen, 0, sizeof v->spen);
    v->splink = 0;
    v->sepoch = 0;
    v->last_ok = 0;
    v->last_n = 0;
    v->last_w = 0;
}

int cg_vt_new(cg_vt_t** out, const cg_cfg_t* cfg, int w, int h, unsigned flags)
{
    cg_vt_t* v;
    vtp_cfg_t pc;
    int r;
    *out = NULL;
    if (flags & ~(unsigned)CG_VT_LEGACY)
        return CG_E_INVAL;
    v = (cg_vt_t*)cg_mem(cfg ? cfg->alloc : NULL, NULL, sizeof *v);
    if (!v)
        return CG_E_NOMEM;
    memset(v, 0, sizeof *v);
    v->alloc = cfg ? cfg->alloc : NULL;
    v->flags = flags;
    r = cg_grid_new(&v->g, cfg, w, h);
    if (r) {
        (void)cg_mem(v->alloc, v, 0);
        return r;
    }
    memset(&pc, 0, sizeof pc);
    pc.alloc = v->alloc;
    v->p = vtp_new(&pc);
    if (!v->p) {
        cg_grid_free(v->g);
        (void)cg_mem(v->alloc, v, 0);
        return CG_E_NOMEM;
    }
    vt_reset_modes(v, flags);
    *out = v;
    return 0;
}

void cg_vt_free(cg_vt_t* v)
{
    if (!v)
        return;
    vtp_free(v->p);
    cg_grid_free(v->g);
    (void)cg_mem(v->alloc, v, 0);
}

const cg_grid_t* cg_vt_grid(const cg_vt_t* v)
{
    return v->g;
}

void cg_vt_cursor(const cg_vt_t* v, int* x, int* y, int* visible)
{
    *x = v->cx;
    *y = v->cy;
    *visible = v->vis;
}

static ansi_style_t erase_style(const cg_vt_t* v)
{
    ansi_style_t s;
    memset(&s, 0, sizeof s);
    s.bg = v->pen.bg;
    return s;
}

static void linefeed(cg_vt_t* v)
{
    v->pending = 0;
    if (v->cy == v->bottom) {
        ansi_style_t e = erase_style(v);
        vt_scroll(v, v->top, v->bottom, 1, &e);
    } else if (v->cy < v->g->h - 1)
        v->cy++;
}

static void reverse_index(cg_vt_t* v)
{
    v->pending = 0;
    if (v->cy == v->top) {
        ansi_style_t e = erase_style(v);
        vt_scroll(v, v->top, v->bottom, -1, &e);
    } else if (v->cy > 0)
        v->cy--;
}

static void place(cg_vt_t* v, const uint8_t* b, size_t n, int width)
{
    cg_grid_t* g = v->g;
    static const uint8_t sp = ' ';
    v->last_ok = 0;
    if (g->w == 0 || g->h == 0)
        return;
    vt_work(v, VT_PLACE_UNITS);
    if (v->pending && v->wrap) {
        v->cx = 0;
        linefeed(v);
    }
    v->pending = 0;
    if (v->cx + width > g->w) {
        if (v->wrap) {
            vt_write(v, g, v->cx, v->cy, &sp, 1, 1, &v->pen, v->pen_link);
            v->cx = 0;
            linefeed(v);
        } else
            v->cx = g->w - width < 0 ? 0 : g->w - width;
    }
    if (v->cx + width > g->w)
        return;
    cg_snap_save(g, v->cx, v->cy, &v->snap);
    vt_write(v, g, v->cx, v->cy, b, n, width, &v->pen, v->pen_link);
    v->last_ok = 1;
    v->last_x = v->cx;
    v->last_y = v->cy;
    v->last_w = width;
    v->last_n = n;
    memcpy(v->last_b, b, n);
    v->cx += width;
    if (v->cx >= g->w) {
        v->cx = g->w - 1;
        v->pending = 1;
    }
}

static void rewrite_last(cg_vt_t* v, const uint8_t* b, size_t n, int width)
{
    cg_grid_t* g = v->g;
    if (width == 2 && v->last_x + 2 > g->w)
        return;
    if (width != v->last_w && cg_snap_restore(g, &v->snap)) {
        v->oom = 1;
        return;
    }
    vt_write(v, g, v->last_x, v->last_y, b, n, width, &v->pen, v->pen_link);
    v->last_n = n;
    memcpy(v->last_b, b, n);
    if (width != v->last_w) {
        v->last_w = width;
        v->cx = v->last_x + width;
        v->pending = 0;
        if (v->cx >= g->w) {
            v->cx = g->w - 1;
            v->pending = 1;
        }
    }
}

static void text_cluster_mode(cg_vt_t* v, const uint8_t* s, size_t n)
{
    size_t pos = 0;
    uw_opts o = uw_opts_default();
    o.ambiguous = v->g->amb;
    while (pos < n && !v->abort) {
        size_t len, e;
        uint32_t w;
        uint8_t joined[CG_CLUSTER_MAX + 8];
        (void)uw_decode(s + pos, n - pos, &len);
        if (v->pre_n) {
            uint8_t pj[CG_CLUSTER_MAX + 8];
            size_t jn = v->pre_n + len, pe;
            uint32_t pw;
            if (jn <= CG_CLUSTER_MAX) {
                memcpy(pj, v->pre_b, v->pre_n);
                memcpy(pj + v->pre_n, s + pos, len);
                pe = uw_next(&o, pj, jn, 0, &pw);
                if (pe == jn) {
                    if (pw == 1 || pw == 2) {
                        v->pre_n = 0;
                        place(v, pj, jn, (int)pw);
                    } else {
                        memcpy(v->pre_b, pj, jn);
                        v->pre_n = jn;
                    }
                    pos += len;
                    continue;
                }
            }
            v->pre_n = 0;
        }
        if (v->last_ok && !(s[pos] < 0x80 && v->last_n == 1 && v->last_b[0] < 0x80)) {
            if (v->last_n + len <= CG_CLUSTER_MAX) {
                size_t jn = v->last_n + len;
                memcpy(joined, v->last_b, v->last_n);
                memcpy(joined + v->last_n, s + pos, len);
                e = uw_next(&o, joined, jn, 0, &w);
                if (e == jn && (w == 1 || w == 2)) {
                    rewrite_last(v, joined, jn, (int)w);
                    pos += len;
                    continue;
                }
            } else {
                uint8_t j2[CG_CLUSTER_MAX + 8];
                memcpy(j2, v->last_b, v->last_n);
                memcpy(j2 + v->last_n, s + pos, len);
                e = uw_next(&o, j2, v->last_n + len, 0, &w);
                if (e == v->last_n + len) {
                    pos += len;
                    continue;
                }
            }
        }
        e = uw_next(&o, s + pos, len, 0, &w);
        if (w == 1 || w == 2)
            place(v, s + pos, len, (int)w);
        else {
            v->last_ok = 0;
            if (len <= CG_CLUSTER_MAX && UW_P_GCB(uw_prop(uw_decode(s + pos, n - pos, &len))) == UW_G_PREPEND) {
                memcpy(v->pre_b, s + pos, len);
                v->pre_n = len;
            }
        }
        pos += len;
    }
}

static void text_legacy_mode(cg_vt_t* v, const uint8_t* s, size_t n)
{
    size_t pos = 0;
    while (pos < n && !v->abort) {
        size_t len;
        uint32_t cp = uw_decode(s + pos, n - pos, &len), w = uw_cp_width(cp, v->g->amb);
        if (w == 0) {
            if (v->last_ok && v->last_n + len <= CG_CLUSTER_MAX) {
                memcpy(v->last_b + v->last_n, s + pos, len);
                v->last_n += len;
                vt_write(v, v->g, v->last_x, v->last_y, v->last_b, v->last_n, v->last_w, &v->pen, v->pen_link);
            }
        } else
            place(v, s + pos, len, (int)w);
        pos += len;
    }
}

static void move_abs(cg_vt_t* v, int x, int y)
{
    int w = v->g->w, h = v->g->h;
    v->cx = x < 0 ? 0 : x >= w ? (w ? w - 1 : 0) : x;
    v->cy = y < 0 ? 0 : y >= h ? (h ? h - 1 : 0) : y;
    v->pending = 0;
    v->last_ok = 0;
}

static void erase_rect(cg_vt_t* v, int x0, int y0, int x1, int y1)
{
    ansi_style_t e = erase_style(v);
    cg_rect_t r;
    r.x = x0;
    r.y = y0;
    r.w = x1 - x0;
    r.h = y1 - y0;
    if (r.w > 0 && r.h > 0) {
        vt_work(v, (size_t)r.w * (size_t)r.h);
        (void)cg_fill(v->g, r, NULL, 0, &e, 0);
    }
}

static ansi_color_t idx_color(int i)
{
    ansi_color_t c = { 1, (uint8_t)i, 0, 0 };
    return c;
}

static void sgr(cg_vt_t* v, const vtp_event_t* ev)
{
    int i, n = ev->nparams;
    if (n == 0) {
        memset(&v->pen, 0, sizeof v->pen);
        return;
    }
    for (i = 0; i < n; i++) {
        int p = ev->params[i] < 0 ? 0 : ev->params[i];
        unsigned bit = 0;
        if (p == 0)
            memset(&v->pen, 0, sizeof v->pen);
        else if (p == 4) {
            int sub = i + 1 < n && ((ev->colon >> (i + 1)) & 1) ? ev->params[i + 1] : -2;
            unsigned ul = sub == -2 ? ANSI_UL_SINGLE : sub < 0 ? 0 : (unsigned)sub;
            if (sub >= 0 || sub == -2) {
                if (ul > ANSI_UL_DASHED)
                    ul = ANSI_UL_SINGLE;
                v->pen.attrs = (v->pen.attrs & ~(unsigned)ANSI_UL_MASK) | (ul << ANSI_UL_SHIFT);
            }
            if (sub != -2)
                i++;
        } else if (p == 21)
            v->pen.attrs = (v->pen.attrs & ~(unsigned)ANSI_UL_MASK) | (ANSI_UL_DOUBLE << ANSI_UL_SHIFT);
        else if (p == 24)
            v->pen.attrs &= ~(unsigned)ANSI_UL_MASK;
        else if (p == 22)
            v->pen.attrs &= ~(unsigned)(ANSI_BOLD | ANSI_DIM);
        else if (p == 23)
            v->pen.attrs &= ~(unsigned)ANSI_ITALIC;
        else if (p == 25)
            v->pen.attrs &= ~(unsigned)ANSI_BLINK;
        else if (p == 27)
            v->pen.attrs &= ~(unsigned)ANSI_INVERSE;
        else if (p == 28)
            v->pen.attrs &= ~(unsigned)ANSI_HIDDEN;
        else if (p == 29)
            v->pen.attrs &= ~(unsigned)ANSI_STRIKE;
        else if (p == 55)
            v->pen.attrs &= ~(unsigned)ANSI_OVERLINE;
        else if (p == 39)
            v->pen.fg = (ansi_color_t) { 0, 0, 0, 0 };
        else if (p == 49)
            v->pen.bg = (ansi_color_t) { 0, 0, 0, 0 };
        else if (p == 59)
            v->pen.ul = (ansi_color_t) { 0, 0, 0, 0 };
        else if (p >= 30 && p <= 37)
            v->pen.fg = idx_color(p - 30);
        else if (p >= 40 && p <= 47)
            v->pen.bg = idx_color(p - 40);
        else if (p >= 90 && p <= 97)
            v->pen.fg = idx_color(p - 90 + 8);
        else if (p >= 100 && p <= 107)
            v->pen.bg = idx_color(p - 100 + 8);
        else if (p == 38 || p == 48 || p == 58) {
            ansi_color_t c = { 0, 0, 0, 0 };
            int ok = 0, colon = i + 1 < n && ((ev->colon >> (i + 1)) & 1), used = 0;
            if (colon) {
                int j = i + 1, k = 0, sub[8];
                while (j < n && ((ev->colon >> j) & 1) && k < 8)
                    sub[k++] = ev->params[j++];
                used = k;
                if (k >= 2 && sub[0] == 5 && sub[1] >= 0 && sub[1] <= 255) {
                    c = idx_color(sub[1]);
                    ok = 1;
                } else if (k >= 4 && sub[0] == 2) {
                    int b0 = k - 3;
                    if (sub[b0] >= 0 && sub[b0] <= 255 && sub[b0 + 1] >= 0 && sub[b0 + 1] <= 255 && sub[b0 + 2] >= 0 && sub[b0 + 2] <= 255) {
                        c.kind = 2;
                        c.a = (uint8_t)sub[b0];
                        c.b = (uint8_t)sub[b0 + 1];
                        c.c = (uint8_t)sub[b0 + 2];
                        ok = 1;
                    }
                }
            } else if (i + 1 < n && ev->params[i + 1] == 5 && i + 2 < n) {
                used = 2;
                if (ev->params[i + 2] >= 0 && ev->params[i + 2] <= 255) {
                    c = idx_color(ev->params[i + 2]);
                    ok = 1;
                }
            } else if (i + 1 < n && ev->params[i + 1] == 2 && i + 4 < n) {
                used = 4;
                if (ev->params[i + 2] >= 0 && ev->params[i + 2] <= 255 && ev->params[i + 3] >= 0 && ev->params[i + 3] <= 255 && ev->params[i + 4] >= 0 && ev->params[i + 4] <= 255) {
                    c.kind = 2;
                    c.a = (uint8_t)ev->params[i + 2];
                    c.b = (uint8_t)ev->params[i + 3];
                    c.c = (uint8_t)ev->params[i + 4];
                    ok = 1;
                }
            } else
                used = n - i - 1;
            if (ok)
                *(p == 38 ? &v->pen.fg : p == 48 ? &v->pen.bg : &v->pen.ul) = c;
            i += used;
        } else {
            bit = p == 1 ? ANSI_BOLD : p == 2 ? ANSI_DIM : p == 3 ? ANSI_ITALIC : p == 5 ? ANSI_BLINK : p == 7 ? ANSI_INVERSE : p == 8 ? ANSI_HIDDEN : p == 9 ? ANSI_STRIKE : p == 53 ? ANSI_OVERLINE : 0;
            v->pen.attrs |= bit;
        }
    }
}

static void osc8(cg_vt_t* v, const uint8_t* d, size_t len)
{
    size_t rest, i, pn;
    const uint8_t *prm, *uri, *id = NULL;
    size_t un, idn = 0;
    uint32_t epoch;
    char sch[CG_LINK_SCHEME_MAX + 1];
    const char* sl[2];
    size_t sn = 0;
    int r;
    if (vtp_osc_split(d, len, &rest) != 8)
        return;
    d += rest;
    len -= rest;
    for (i = 0; i < len && d[i] != ';'; i++)
        ;
    if (i == len)
        return;
    prm = d;
    pn = i;
    uri = d + i + 1;
    un = len - i - 1;
    v->last_ok = 0;
    if (!un) {
        v->pen_link = 0;
        return;
    }
    for (i = 0; i < pn;) {
        size_t j = i;
        while (j < pn && prm[j] != ':')
            j++;
        if (j - i > 3 && !memcmp(prm + i, "id=", 3)) {
            id = prm + i + 3;
            idn = j - i - 3;
        }
        i = j + 1;
    }
    while (sn < un && uri[sn] != ':')
        sn++;
    if (sn == un || sn == 0 || sn > CG_LINK_SCHEME_MAX) {
        v->pen_link = 0;
        return;
    }
    for (i = 0; i < sn; i++)
        sch[i] = (char)(uri[i] >= 'A' && uri[i] <= 'Z' ? uri[i] + 32 : uri[i]);
    sch[sn] = 0;
    sl[0] = sch;
    sl[1] = NULL;
    epoch = v->g->gc_epoch;
    r = cg_link(v->g, uri, un, id, idn, sl);
    if (epoch != v->g->gc_epoch || r == CG_E_LINKS)
        vt_work(v, v->g->n);
    if (r == CG_E_NOMEM)
        v->oom = 1;
    v->pen_link = r > 0 ? (unsigned)r : 0;
}

static void set_mode(cg_vt_t* v, int mode, int on)
{
    if (mode == 7)
        v->wrap = on;
    else if (mode == 25)
        v->vis = on;
    else if (mode == 2027)
        v->clusters = on;
}

static void csi(cg_vt_t* v, const vtp_event_t* ev)
{
    int w = v->g->w, h = v->g->h;
    int a = VT_ARG(ev, 0, 1), b = VT_ARG(ev, 1, 1);
    if (ev->final != 0x62 || ev->ninter || ev->priv)
        v->last_ok = 0;
    if (ev->ninter || (ev->priv && ev->priv != '?')) {
        return;
    }
    if (ev->priv == '?') {
        if (ev->final == 'h' || ev->final == 'l') {
            int i;
            for (i = 0; i < ev->nparams; i++)
                set_mode(v, ev->params[i], ev->final == 'h');
        }
        return;
    }
    if (a > 1 << 20)
        a = 1 << 20;
    if (b > 1 << 20)
        b = 1 << 20;
    switch (ev->final) {
    case 'A':
        move_abs(v, v->cx, v->cy >= v->top && v->cy - a < v->top ? v->top : v->cy - a);
        break;
    case 'B':
        move_abs(v, v->cx, v->cy <= v->bottom && v->cy + a > v->bottom ? v->bottom : v->cy + a);
        break;
    case 'C':
        move_abs(v, v->cx + a, v->cy);
        break;
    case 'D':
        move_abs(v, v->cx - a, v->cy);
        break;
    case 'E':
        move_abs(v, 0, v->cy + a);
        break;
    case 'F':
        move_abs(v, 0, v->cy - a);
        break;
    case 'G':
        move_abs(v, a - 1, v->cy);
        break;
    case 'd':
        move_abs(v, v->cx, a - 1);
        break;
    case 'H':
    case 'f':
        move_abs(v, b - 1, a - 1);
        break;
    case 'J': {
        int m = ev->nparams && ev->params[0] > 0 ? ev->params[0] : 0;
        if (m == 0) {
            erase_rect(v, v->cx, v->cy, w, v->cy + 1);
            erase_rect(v, 0, v->cy + 1, w, h);
        } else if (m == 1) {
            erase_rect(v, 0, 0, w, v->cy);
            erase_rect(v, 0, v->cy, v->cx + 1, v->cy + 1);
        } else if (m == 2 || m == 3)
            erase_rect(v, 0, 0, w, h);
        break;
    }
    case 'K': {
        int m = ev->nparams && ev->params[0] > 0 ? ev->params[0] : 0;
        if (m == 0)
            erase_rect(v, v->cx, v->cy, w, v->cy + 1);
        else if (m == 1)
            erase_rect(v, 0, v->cy, v->cx + 1, v->cy + 1);
        else if (m == 2)
            erase_rect(v, 0, v->cy, w, v->cy + 1);
        break;
    }
    case 'X':
        erase_rect(v, v->cx, v->cy, v->cx + a > w ? w : v->cx + a, v->cy + 1);
        break;
    case '@':
        vt_work(v, (size_t)w);
        if (w && h)
            cg_shift_row(v->g, v->cy, v->cx, a, &(ansi_style_t) { { 0, 0, 0, 0 }, v->pen.bg, { 0, 0, 0, 0 }, 0 });
        break;
    case 'P':
        vt_work(v, (size_t)w);
        if (w && h)
            cg_shift_row(v->g, v->cy, v->cx, -a, &(ansi_style_t) { { 0, 0, 0, 0 }, v->pen.bg, { 0, 0, 0, 0 }, 0 });
        break;
    case 'L':
        if (v->cy >= v->top && v->cy <= v->bottom) {
            ansi_style_t e = erase_style(v);
            vt_scroll(v, v->cy, v->bottom, -a, &e);
        }
        break;
    case 'M':
        if (v->cy >= v->top && v->cy <= v->bottom) {
            ansi_style_t e = erase_style(v);
            vt_scroll(v, v->cy, v->bottom, a, &e);
        }
        break;
    case 'S':
    case 'T': {
        ansi_style_t e = erase_style(v);
        vt_scroll(v, v->top, v->bottom, ev->final == 'S' ? a : -a, &e);
        break;
    }
    case 'b':
        if (v->last_n) {
            int i;
            uint8_t tmp[CG_CLUSTER_MAX + 4];
            size_t n = v->last_n;
            int lw = v->last_w;
            memcpy(tmp, v->last_b, n);
            if (a > 65535)
                a = 65535;
            if (lw > 0) {
                int per = w / lw ? w / lw : 1;
                long full = (long)per * (h + 3);
                if (a > full)
                    a = (int)(full + (a - full) % per);
            }
            for (i = 0; i < a && !v->abort; i++)
                place(v, tmp, n, lw);
        }
        break;
    case 'm':
        sgr(v, ev);
        break;
    case 'r': {
        int t = ev->nparams && ev->params[0] > 0 ? ev->params[0] : 1, bt = ev->nparams > 1 && ev->params[1] > 0 ? ev->params[1] : h;
        if (t < bt && bt <= h) {
            v->top = t - 1;
            v->bottom = bt - 1;
            move_abs(v, 0, 0);
        }
        break;
    }
    case 's':
    case 'u':
        if (!ev->nparams) {
            if (ev->final == 's') {
                v->sx = v->cx;
                v->sy = v->cy;
                v->spending = v->pending;
            } else {
                move_abs(v, v->sx, v->sy);
                v->pending = v->spending;
            }
        }
        break;
    case 'h':
    case 'l':
        break;
    default:
        break;
    }
}

static void esc(cg_vt_t* v, const vtp_event_t* ev)
{
    if (ev->ninter)
        return;
    v->last_ok = 0;
    switch (ev->final) {
    case '7':
        v->sx = v->cx;
        v->sy = v->cy;
        v->spending = v->pending;
        v->spen = v->pen;
        v->splink = v->pen_link;
        v->sepoch = v->g->gc_epoch;
        break;
    case '8':
        move_abs(v, v->sx, v->sy);
        v->pending = v->spending;
        v->pen = v->spen;
        v->pen_link = v->sepoch == v->g->gc_epoch ? v->splink : 0;
        break;
    case 'D':
        linefeed(v);
        break;
    case 'E':
        v->cx = 0;
        linefeed(v);
        break;
    case 'M':
        reverse_index(v);
        break;
    case 'c': {
        vt_work(v, v->g->n);
        (void)cg_clear(v->g, NULL);
        vt_reset_modes(v, v->flags);
        break;
    }
    default:
        break;
    }
}

void cg_vt_set_poll(cg_vt_t* v, int (*poll)(void* ud), void* ud)
{
    v->poll = poll;
    v->ud = ud;
    v->abort = 0;
}

void cg_vt_event(cg_vt_t* v, const vtp_event_t* ev)
{
    if (v->abort)
        return;
    if (ev->kind != VTP_TEXT)
        v->pre_n = 0;
    switch (ev->kind) {
    case VTP_TEXT:
        if (v->clusters)
            text_cluster_mode(v, ev->data, ev->len);
        else
            text_legacy_mode(v, ev->data, ev->len);
        break;
    case VTP_EXEC:
        v->last_ok = 0;
        switch (ev->final) {
        case 0x08:
            if (v->cx > 0)
                v->cx--;
            v->pending = 0;
            break;
        case 0x09: {
            int nx = (v->cx / 8 + 1) * 8;
            v->cx = nx >= v->g->w ? (v->g->w ? v->g->w - 1 : 0) : nx;
            v->pending = 0;
            break;
        }
        case 0x0A:
        case 0x0B:
        case 0x0C:
            linefeed(v);
            break;
        case 0x0D:
            v->cx = 0;
            v->pending = 0;
            break;
        default:
            break;
        }
        break;
    case VTP_ESC:
        esc(v, ev);
        break;
    case VTP_CSI:
        csi(v, ev);
        break;
    case VTP_OSC:
        osc8(v, ev->data, ev->len);
        break;
    case VTP_DCS_START:
    case VTP_DCS_DATA:
    case VTP_DCS_END:
    case VTP_APC:
    case VTP_PM:
    case VTP_SOS:
    case VTP_OVERFLOW:
    default:
        break;
    }
}

static void on_event(void* ud, const vtp_event_t* ev)
{
    cg_vt_event((cg_vt_t*)ud, ev);
}

int cg_vt_feed(cg_vt_t* v, const uint8_t* s, size_t n)
{
    int r = vtp_feed(v->p, s, n, on_event, v) < 0 ? CG_E_NOMEM : 0;
    if (v->oom) {
        v->oom = 0;
        r = CG_E_NOMEM;
    }
    if (v->abort) {
        v->abort = 0;
        r = CG_E_INTR;
    }
    return r;
}
