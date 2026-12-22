#include "cg-int.h"

#define CG_EL_MIN 5
#define CG_ECH_MIN 10
#define CG_GAP_MAX 16
#define CG_INVISIBLE_ATTRS (ANSI_BOLD | ANSI_DIM | ANSI_ITALIC | ANSI_BLINK | ANSI_HIDDEN)

struct cg_screen {
    cg_alloc_fn alloc;
    cg_grid_t* front;
    ansi_style_t pen;
    int pen_known, cx, cy, cur_known, cur_vis, need_clear;
    ansi_profile_t shown_pr;
    unsigned shown_gr;
    int shown_set;
    uint64_t back_id;
    uint32_t back_gen;
    int32_t* first;
    size_t first_cap;
};

typedef struct {
    char* p;
    size_t cap, n;
} wr_t;

typedef struct {
    wr_t w;
    unsigned flags;
    ansi_profile_t pr;
    const cg_grid_t* back;
    const cg_grid_t* front;
    int fblank;
    ansi_style_t pen;
    int pen_known;
    unsigned pen_link;
    int cx, cy, known;
    int cur_vis;
    int plain;
} rc_t;

static const cg_cell_t BLANK = { 0, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, 0, 0, 1, { 0, 0, 0 } };

static void w_mem(wr_t* w, const void* s, size_t n)
{
    if (w->p && w->n + n <= w->cap)
        memcpy(w->p + w->n, s, n);
    w->n += n;
}

static void w_str(wr_t* w, const char* s)
{
    w_mem(w, s, strlen(s));
}

static char* w_reserve(wr_t* w, size_t n)
{
    char* r = w->p && w->n + n <= w->cap ? w->p + w->n : NULL;
    w->n += n;
    return r;
}

static int fmt_u(char* o, unsigned v)
{
    char t[10];
    int k = 0, n = 0;
    do {
        t[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (k)
        o[n++] = t[--k];
    return n;
}

static int digits(unsigned v)
{
    int n = 1;
    while (v >= 10) {
        v /= 10;
        n++;
    }
    return n;
}

typedef struct {
    char b[32];
    int n;
} cand_t;

static void cand_csi(cand_t* c, int num, int omit_one, char fin)
{
    c->n = 0;
    c->b[c->n++] = 0x1b;
    c->b[c->n++] = '[';
    if (!(omit_one && num == 1))
        c->n += fmt_u(c->b + c->n, (unsigned)num);
    c->b[c->n++] = fin;
}

static void cand_cup(cand_t* c, int row, int col)
{
    c->n = 0;
    c->b[c->n++] = 0x1b;
    c->b[c->n++] = '[';
    if (!(row == 1 && col == 1)) {
        if (row != 1)
            c->n += fmt_u(c->b + c->n, (unsigned)row);
        if (col != 1) {
            c->b[c->n++] = ';';
            c->n += fmt_u(c->b + c->n, (unsigned)col);
        }
    }
    c->b[c->n++] = 'H';
}

static void cand_lit(cand_t* c, const char* s)
{
    c->n = (int)strlen(s);
    memcpy(c->b, s, (size_t)c->n);
}

static void cand_pair(cand_t* c, const char* pre, const cand_t* t)
{
    int k = (int)strlen(pre);
    memcpy(c->b, pre, (size_t)k);
    memcpy(c->b + k, t->b, (size_t)t->n);
    c->n = k + t->n;
}

static void move_to(rc_t* r, int x, int y)
{
    cand_t best, c, t;
    int have = 0;
    if (r->known && y == r->cy && x == r->cx)
        return;
    cand_cup(&best, y + 1, x + 1);
    have = 1;
    if (r->known) {
#define TRY(expr)                              \
    do {                                       \
        expr;                                  \
        if (!have || c.n < best.n) {           \
            best = c;                          \
            have = 1;                          \
        }                                      \
    } while (0)
        if (y == r->cy) {
            if (x > r->cx)
                TRY(cand_csi(&c, x - r->cx, 1, 'C'));
            else {
                TRY(cand_csi(&c, r->cx - x, 1, 'D'));
                if ((r->flags & CG_R_CTRL) && x == r->cx - 1)
                    TRY(cand_lit(&c, "\b"));
            }
            TRY(cand_csi(&c, x + 1, 1, 'G'));
            if (x == 0)
                TRY(cand_lit(&c, "\r"));
        } else if (y > r->cy) {
            if (x == r->cx)
                TRY(cand_csi(&c, y - r->cy, 1, 'B'));
            if (x == 0) {
                if ((r->flags & CG_R_CTRL) && y == r->cy + 1)
                    TRY(cand_lit(&c, "\r\n"));
                cand_csi(&t, y - r->cy, 1, 'B');
                TRY(cand_pair(&c, "\r", &t));
            }
        } else {
            if (x == r->cx)
                TRY(cand_csi(&c, r->cy - y, 1, 'A'));
            if (x == 0) {
                cand_csi(&t, r->cy - y, 1, 'A');
                TRY(cand_pair(&c, "\r", &t));
            }
        }
#undef TRY
    }
    w_mem(&r->w, best.b, (size_t)best.n);
    r->cx = x;
    r->cy = y;
    r->known = 1;
}

static int move_cost(const rc_t* r, int x, int y)
{
    rc_t t = *r;
    t.w.p = NULL;
    t.w.cap = 0;
    t.w.n = 0;
    move_to(&t, x, y);
    return (int)t.w.n;
}

static int style_eq(const ansi_style_t* a, const ansi_style_t* b)
{
    return a->attrs == b->attrs && !memcmp(&a->fg, &b->fg, 4) && !memcmp(&a->bg, &b->bg, 4) && !memcmp(&a->ul, &b->ul, 4);
}

static ansi_style_t target_style(const rc_t* r, const cg_cell_t* c)
{
    ansi_style_t s, raw;
    cg_cell_style(c, &raw);
    s = cg_quant(&raw, &r->pr);
    if (r->pen_known) {
        if (!(s.attrs & ANSI_UL_MASK))
            s.ul = r->pen.ul;
        if (c->g == 0 && !(c->attrs & CG_ATTR_VISIBLE_BLANK)) {
            s.fg = r->pen.fg;
            s.attrs = (s.attrs & ~(unsigned)CG_INVISIBLE_ATTRS) | (r->pen.attrs & CG_INVISIBLE_ATTRS);
        }
    }
    return s;
}

static void pen_set(rc_t* r, const ansi_style_t* q)
{
    char full[200], delta[200];
    ptrdiff_t fn = 0, dn = -1;
    int extras = 0;
    if (r->pen_known && style_eq(&r->pen, q))
        return;
    if (r->pen_known && !((r->pen.attrs & 0xffu) & ~q->attrs)) {
        ansi_style_t d;
        unsigned u0 = (r->pen.attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT, u1 = (q->attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT;
        char tmp[200], par[200];
        size_t pn = 0;
        ptrdiff_t tn;
        int ok = 1;
        memset(&d, 0, sizeof d);
        d.attrs = q->attrs & 0xffu & ~r->pen.attrs;
        if (u1 != u0 && u1)
            d.attrs |= u1 << ANSI_UL_SHIFT;
        if (memcmp(&r->pen.fg, &q->fg, 4) && q->fg.kind)
            d.fg = q->fg;
        if (memcmp(&r->pen.bg, &q->bg, 4) && q->bg.kind)
            d.bg = q->bg;
        if (memcmp(&r->pen.ul, &q->ul, 4) && q->ul.kind)
            d.ul = q->ul;
        tn = ansi_sgr(tmp, sizeof tmp, &d, r->pr);
        if (tn < 0 || (size_t)tn > sizeof tmp)
            ok = 0;
        if (ok && tn > 4) {
            memcpy(par, tmp + 4, (size_t)tn - 5);
            pn = (size_t)tn - 5;
        }
        if (ok) {
            size_t k = 0;
            char* o = delta;
            o[k++] = 0x1b;
            o[k++] = '[';
            if (pn) {
                memcpy(o + k, par, pn);
                k += pn;
            }
#define ADDP(s)                      \
    do {                             \
        extras = 1;                  \
        if (k > 2)                   \
            o[k++] = ';';            \
        memcpy(o + k, s, strlen(s)); \
        k += strlen(s);              \
    } while (0)
            if (q->fg.kind == 0 && r->pen.fg.kind)
                ADDP("39");
            if (q->bg.kind == 0 && r->pen.bg.kind)
                ADDP("49");
            if (q->ul.kind == 0 && r->pen.ul.kind)
                ADDP("59");
            if (u0 && !u1)
                ADDP("24");
#undef ADDP
            o[k++] = 'm';
            dn = k > 2 ? (ptrdiff_t)k : -1;
        }
    }
    if (dn > 0 && !extras) {
        w_mem(&r->w, delta, (size_t)dn);
        r->pen = *q;
        r->pen_known = 1;
        return;
    }
    fn = ansi_sgr(full, sizeof full, q, r->pr);
    if (fn < 0 || (size_t)fn > sizeof full)
        return;
    if (dn > 0 && dn < fn)
        w_mem(&r->w, delta, (size_t)dn);
    else
        w_mem(&r->w, full, (size_t)fn);
    r->pen = *q;
    r->pen_known = 1;
}

static void link_set(rc_t* r, unsigned id)
{
    const cg_linkrec_t* rec;
    const char* sch[2];
    ptrdiff_t n;
    char* o;
    if (id == r->pen_link)
        return;
    if (!id) {
        w_str(&r->w, "\x1b]8;;\x1b\\");
        r->pen_link = 0;
        return;
    }
    rec = cg_link_rec(r->back, id);
    if (!rec)
        return;
    sch[0] = rec->scheme;
    sch[1] = NULL;
    n = ansi_link_open(NULL, 0, rec->uri, rec->un, rec->id, rec->idn, sch);
    if (n < 0)
        return;
    o = w_reserve(&r->w, (size_t)n);
    if (o)
        (void)ansi_link_open(o, (size_t)n, rec->uri, rec->un, rec->id, rec->idn, sch);
    r->pen_link = id;
}

static void norm_cell(cg_cell_t* c, const ansi_profile_t* pr)
{
    ansi_style_t s, q;
    cg_cell_style(c, &s);
    q = cg_quant(&s, pr);
    if (!(q.attrs & ANSI_UL_MASK))
        q.ul = (ansi_color_t) { 0, 0, 0, 0 };
    if (c->g == 0 && c->width == 1 && !(q.attrs & CG_ATTR_VISIBLE_BLANK)) {
        q.fg = (ansi_color_t) { 0, 0, 0, 0 };
        q.attrs &= ~(unsigned)CG_INVISIBLE_ATTRS;
    }
    c->fg = q.fg;
    c->bg = q.bg;
    c->ul = q.ul;
    c->attrs = (uint16_t)q.attrs;
}

static int cell_equal(const rc_t* r, const cg_cell_t* b, const cg_cell_t* f)
{
    cg_cell_t x, y;
    if (r->plain) {
        if (!memcmp(b, f, sizeof *b))
            return 1;
        if (b->g != f->g || b->width != f->width || b->link != f->link)
            return 0;
    }
    if (cg_cell_same(r->back, b, r->front, f))
        return 1;
    x = *b;
    y = *f;
    norm_cell(&x, &r->pr);
    norm_cell(&y, &r->pr);
    return cg_cell_same(r->back, &x, r->front, &y);
}

static const cg_cell_t* fcell(const rc_t* r, int x, int y)
{
    return r->fblank ? &BLANK : cg_row(r->front, y) + x;
}

static int has_special(const cg_grid_t* g)
{
    return g->ext_live || g->lk_n;
}

static int first_changed(const rc_t* r, int y, int lo, int hi)
{
    const cg_cell_t* b = cg_row(r->back, y);
    int x;
    if (!r->fblank && !has_special(r->back) && !has_special(r->front)) {
        const cg_cell_t* f = cg_row(r->front, y);
        if (!memcmp(b + lo, f + lo, (size_t)(hi - lo) * sizeof(cg_cell_t)))
            return -1;
    }
    for (x = lo; x < hi; x++)
        if (!cell_equal(r, &b[x], fcell(r, x, y)))
            return x;
    return -1;
}

static int erasable(const cg_cell_t* c)
{
    return cg_cell_blank_plain(c);
}

static ansi_style_t blank_style(const rc_t* r, ansi_color_t bg)
{
    ansi_style_t s;
    memset(&s, 0, sizeof s);
    if (r->pen_known) {
        s.fg = r->pen.fg;
        s.ul = r->pen.ul;
        s.attrs = r->pen.attrs & CG_INVISIBLE_ATTRS;
    }
    s.bg = bg;
    return s;
}

static ansi_color_t bg_q(const rc_t* r, const cg_cell_t* c)
{
    ansi_style_t s;
    cg_cell_style(c, &s);
    return cg_quant(&s, &r->pr).bg;
}

static int col_eq(ansi_color_t a, ansi_color_t b)
{
    return a.kind == b.kind && a.a == b.a && a.b == b.b && a.c == b.c;
}

static void emit_text(rc_t* r, const cg_cell_t* c)
{
    uint8_t tmp[4];
    size_t n;
    const uint8_t* t = cg_cell_text(r->back, c, tmp, &n);
    w_mem(&r->w, t, n);
}

static void emit_cell(rc_t* r, const cg_cell_t* c, int x, int y)
{
    ansi_style_t q = target_style(r, c);
    move_to(r, x, y);
    pen_set(r, &q);
    link_set(r, c->link);
    emit_text(r, c);
    r->cx = x + c->width;
    if (r->cx >= r->back->w)
        r->known = 0;
}

static int gap_cost(const rc_t* r, const cg_cell_t* row, int from, int to)
{
    int x, total = 0;
    if (to - from > CG_GAP_MAX || !r->pen_known || (from < to && row[from].width == 0))
        return -1;
    for (x = from; x < to; x++) {
        const cg_cell_t* c = &row[x];
        ansi_style_t q;
        uint8_t tmp[4];
        size_t n;
        if (c->width == 0)
            continue;
        if (c->link != r->pen_link)
            return -1;
        if (!(r->flags & CG_R_GRAPHEMES) && (c->g & CG_EXT))
            return -1;
        q = target_style(r, c);
        if (!style_eq(&q, &r->pen))
            return -1;
        (void)cg_cell_text(r->back, c, tmp, &n);
        if (c->g & CG_EXT)
            n = r->back->ext[c->g & ~CG_EXT].len;
        total += (int)n;
    }
    return total;
}

static int rep_run(const rc_t* r, const cg_cell_t* row, int x, int limit)
{
    int k = 1;
    const cg_cell_t* c = &row[x];
    if (c->width != 1 || (c->g & CG_EXT))
        return 1;
    while (x + k < limit && row[x + k].width == 1 && !(row[x + k].g & CG_EXT) && row[x + k].g == c->g && row[x + k].attrs == c->attrs && row[x + k].link == c->link && cg_cell_style_eq(&row[x + k], c))
        k++;
    (void)r;
    return k;
}

static int emit_legacy(rc_t* r, const cg_cell_t* c, int x, int y)
{
    const cg_ext_t* e = &r->back->ext[c->g & ~CG_EXT];
    size_t st = 0, i, len, keep;
    uint32_t basew = 0;
    int pad, k;
    ansi_style_t q;
    while (st < e->len && !uw_cp_width(uw_decode(e->b + st, e->len - st, &len), r->back->amb))
        st += len;
    i = st;
    while (i < e->len) {
        uint32_t cw = uw_cp_width(uw_decode(e->b + i, e->len - i, &len), r->back->amb);
        if (cw) {
            if (basew)
                break;
            basew = cw;
        }
        i += len;
    }
    keep = i - st;
    if (!basew || basew > (uint32_t)c->width) {
        keep = 0;
        pad = c->width;
    } else
        pad = c->width - (int)basew;
    if (st == 0 && keep == e->len && !pad)
        return 0;
    q = target_style(r, c);
    move_to(r, x, y);
    pen_set(r, &q);
    link_set(r, c->link);
    w_mem(&r->w, e->b + st, keep);
    for (k = 0; k < pad; k++)
        w_str(&r->w, " ");
    r->cx = x + c->width;
    if (r->cx >= r->back->w)
        r->known = 0;
    return 1;
}

static void draw_row(rc_t* r, int y, int start)
{
    const cg_cell_t* row = cg_row(r->back, y);
    int w = r->back->w, x = start, tail = w, haveel = 0;
    if (r->flags & CG_R_ERASE) {
        if (w > 0 && erasable(&row[w - 1])) {
            ansi_color_t tb = bg_q(r, &row[w - 1]);
            tail = w;
            while (tail > 0 && erasable(&row[tail - 1]) && col_eq(bg_q(r, &row[tail - 1]), tb))
                tail--;
            haveel = tail < w;
        }
    }
    while (x < w) {
        const cg_cell_t* c = &row[x];
        if (c->width == 0) {
            x++;
            continue;
        }
        if (cell_equal(r, c, fcell(r, x, y))) {
            x++;
            continue;
        }
        if (haveel && x >= tail && w - x >= CG_EL_MIN) {
            ansi_style_t q = blank_style(r, bg_q(r, &row[w - 1]));
            move_to(r, x, y);
            pen_set(r, &q);
            w_str(&r->w, "\x1b[K");
            x = w;
            continue;
        }
        if ((r->flags & CG_R_ERASE) && erasable(c)) {
            ansi_color_t bq = bg_q(r, c);
            int k = 1;
            while (x + k < w && erasable(&row[x + k]) && col_eq(bg_q(r, &row[x + k]), bq))
                k++;
            if (k >= CG_ECH_MIN) {
                ansi_style_t q = blank_style(r, bq);
                char nb[16];
                int nn;
                move_to(r, x, y);
                pen_set(r, &q);
                nb[0] = 0x1b;
                nb[1] = '[';
                nn = 2 + fmt_u(nb + 2, (unsigned)k);
                nb[nn++] = 'X';
                w_mem(&r->w, nb, (size_t)nn);
                x += k;
                continue;
            }
        }
        {
            int gx = r->known && r->cy == y && r->cx < x ? gap_cost(r, row, r->cx, x) : -1;
            if (gx >= 0 && (gx < 3 || gx < move_cost(r, x, y))) {
                int g;
                for (g = r->cx; g < x;) {
                    const cg_cell_t* gc = &row[g];
                    if (gc->width == 0) {
                        g++;
                        continue;
                    }
                    emit_text(r, gc);
                    g += gc->width;
                }
                r->cx = x;
            }
        }
        if (!(r->flags & CG_R_GRAPHEMES) && (c->g & CG_EXT) && emit_legacy(r, c, x, y)) {
            x += c->width;
            continue;
        }
        {
            int k = (r->flags & CG_R_REPEAT) ? rep_run(r, row, x, w) : 1;
            uint8_t tmp[4];
            size_t n;
            emit_cell(r, c, x, y);
            (void)cg_cell_text(r->back, c, tmp, &n);
            if (k > 1 && (size_t)(k - 1) * n > (size_t)(3 + digits((unsigned)(k - 1)))) {
                char nb[16];
                int nn = 2;
                nb[0] = 0x1b;
                nb[1] = '[';
                nn += fmt_u(nb + 2, (unsigned)(k - 1));
                nb[nn++] = 'b';
                w_mem(&r->w, nb, (size_t)nn);
                r->cx = x + k;
                if (r->cx >= w)
                    r->known = 0;
                x += k;
                continue;
            }
        }
        x += c->width;
    }
}

static int profile_ok(const ansi_profile_t* p)
{
    return (p->depth == ANSI_DEPTH_NONE || p->depth == ANSI_DEPTH_16 || p->depth == ANSI_DEPTH_256 || p->depth == ANSI_DEPTH_TRUE) && !(p->caps & ~(unsigned)(ANSI_CAP_MODERN | ANSI_CAP_COLON));
}

int cg_screen_new(cg_screen_t** out, const cg_cfg_t* cfg, int w, int h)
{
    cg_screen_t* s;
    int r;
    *out = NULL;
    s = (cg_screen_t*)cg_mem(cfg ? cfg->alloc : NULL, NULL, sizeof *s);
    if (!s)
        return CG_E_NOMEM;
    memset(s, 0, sizeof *s);
    s->alloc = cfg ? cfg->alloc : NULL;
    r = cg_grid_new(&s->front, cfg, w, h);
    if (r) {
        (void)cg_mem(s->alloc, s, 0);
        return r;
    }
    cg_damage_clear(s->front);
    s->cur_vis = -1;
    s->need_clear = 1;
    *out = s;
    return 0;
}

void cg_screen_free(cg_screen_t* s)
{
    if (!s)
        return;
    cg_grid_free(s->front);
    (void)cg_mem(s->alloc, s->first, 0);
    (void)cg_mem(s->alloc, s, 0);
}

void cg_screen_invalidate(cg_screen_t* s)
{
    s->need_clear = 1;
    s->pen_known = 0;
    s->cur_known = 0;
    s->cur_vis = -1;
}

int cg_screen_resize(cg_screen_t* s, int w, int h)
{
    int r = cg_grid_resize(s->front, w, h);
    if (r)
        return r;
    cg_screen_invalidate(s);
    return 0;
}

const cg_grid_t* cg_screen_front(const cg_screen_t* s)
{
    return s->front;
}

ptrdiff_t cg_render(cg_screen_t* s, cg_grid_t* back, const cg_render_opts_t* o, char* out, size_t cap)
{
    rc_t r;
    int h = back->h, y, nonempty = 0, any_full, r2 = 0, clear;
    int32_t* first;
    ansi_profile_t def = { ANSI_DEPTH_TRUE, ANSI_CAP_MODERN };
    unsigned flags = o ? o->flags : 0;
    int cursor = o ? o->cursor : CG_CUR_KEEP;
    if (back->w != s->front->w || back->h != s->front->h)
        return CG_E_SIZE;
    if ((flags & ~(unsigned)CG_R_ALL) || (o && !profile_ok(&o->profile)) || cursor < CG_CUR_KEEP || cursor > CG_CUR_SHOW)
        return CG_E_INVAL;
    if (cursor == CG_CUR_SHOW && (o->cx < 0 || o->cy < 0 || o->cx >= back->w || o->cy >= back->h))
        return CG_E_RANGE;
    memset(&r, 0, sizeof r);
    r.w.p = out;
    r.w.cap = out ? cap : 0;
    if (!out)
        cap = 0;
    r.flags = flags;
    r.pr = o ? o->profile : def;
    r.back = back;
    r.front = s->front;
    clear = s->need_clear || (s->shown_set && (memcmp(&s->shown_pr, &r.pr, sizeof r.pr) || s->shown_gr != (flags & CG_R_GRAPHEMES)));
    r.fblank = clear;
    r.pen = s->pen;
    r.pen_known = s->pen_known;
    r.cx = s->cx;
    r.cy = s->cy;
    r.known = s->cur_known;
    r.cur_vis = s->cur_vis;
    r.plain = !has_special(back) && !has_special(s->front);
    any_full = clear || s->back_id != back->id || s->back_gen != back->dgen;
    if ((size_t)h > s->first_cap) {
        int32_t* np = (int32_t*)cg_mem(s->alloc, s->first, (size_t)h * 4);
        if (!np)
            return CG_E_NOMEM;
        s->first = np;
        s->first_cap = (size_t)h;
    }
    first = s->first;
    for (y = 0; y < h; y++) {
        int lo = any_full ? 0 : back->dlo[y], hi = any_full ? back->w : back->dhi[y];
        first[y] = -1;
        if (lo < hi) {
            if (hi > back->w)
                hi = back->w;
            first[y] = first_changed(&r, y, lo, hi);
            if (first[y] >= 0)
                nonempty = 1;
        }
    }
    if (nonempty || clear) {
        if (flags & CG_R_SYNC) {
            char* o2 = w_reserve(&r.w, 8);
            if (o2)
                (void)ansi_mode(o2, 8, ANSI_MODE_SYNC, 1, 1);
        }
        if (cursor != CG_CUR_KEEP && r.cur_vis != 0) {
            char* o2 = w_reserve(&r.w, 6);
            if (o2)
                (void)ansi_mode(o2, 6, ANSI_MODE_CURSOR, 0, 1);
            r.cur_vis = 0;
        }
        if (clear) {
            w_str(&r.w, "\x1b[0m\x1b]8;;\x1b\\\x1b[2J\x1b[H");
            memset(&r.pen, 0, sizeof r.pen);
            r.pen_known = 1;
            r.pen_link = 0;
            r.cx = r.cy = 0;
            r.known = 1;
        }
        for (y = 0; y < h; y++)
            if (first[y] >= 0)
                draw_row(&r, y, first[y]);
        link_set(&r, 0);
        if (!(flags & CG_R_KEEP_PEN)) {
            ansi_style_t z;
            memset(&z, 0, sizeof z);
            if (!r.pen_known || !style_eq(&r.pen, &z)) {
                w_str(&r.w, "\x1b[0m");
                r.pen = z;
                r.pen_known = 1;
            }
        }
    }
    if (cursor == CG_CUR_SHOW) {
        if (!r.known || r.cx != o->cx || r.cy != o->cy)
            move_to(&r, o->cx, o->cy);
        if (r.cur_vis != 1) {
            char* o2 = w_reserve(&r.w, 6);
            if (o2)
                (void)ansi_mode(o2, 6, ANSI_MODE_CURSOR, 1, 1);
            r.cur_vis = 1;
        }
    } else if (cursor == CG_CUR_HIDE && r.cur_vis != 0) {
        char* o2 = w_reserve(&r.w, 6);
        if (o2)
            (void)ansi_mode(o2, 6, ANSI_MODE_CURSOR, 0, 1);
        r.cur_vis = 0;
    }
    if ((nonempty || clear) && (flags & CG_R_SYNC)) {
        char* o2 = w_reserve(&r.w, 8);
        if (o2)
            (void)ansi_mode(o2, 8, ANSI_MODE_SYNC, 0, 1);
    }
    if (r.w.n > cap) {
        return (ptrdiff_t)r.w.n;
    }
    if (clear)
        cg_grid_reset_blank(s->front);
    for (y = 0; y < h && !r2; y++) {
        if (first[y] >= 0)
            r2 = cg_row_copy(s->front, y, back);
    }
    if (r2) {
        cg_screen_invalidate(s);
        return r2;
    }
    cg_damage_clear(back);
    s->back_id = back->id;
    s->back_gen = back->dgen;
    s->need_clear = 0;
    s->shown_pr = r.pr;
    s->shown_gr = flags & CG_R_GRAPHEMES;
    s->shown_set = 1;
    s->pen = r.pen;
    s->pen_known = r.pen_known;
    s->cx = r.cx;
    s->cy = r.cy;
    s->cur_known = r.known;
    s->cur_vis = r.cur_vis;
    return (ptrdiff_t)r.w.n;
}
