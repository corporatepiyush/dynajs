#include "ic-int.h"

#define CELLS_MAX ((size_t)1 << 22)

typedef struct {
    int pw, ph;
} shape_t;

static const shape_t SHAPES[3] = { { 1, 2 }, { 2, 2 }, { 2, 4 } };

static const char* const QUAD[16] = { " ", "\xe2\x96\x98", "\xe2\x96\x9d", "\xe2\x96\x80", "\xe2\x96\x96", "\xe2\x96\x8c", "\xe2\x96\x9e", "\xe2\x96\x9b",
    "\xe2\x96\x97", "\xe2\x96\x9a", "\xe2\x96\x90", "\xe2\x96\x9c", "\xe2\x96\x84", "\xe2\x96\x99", "\xe2\x96\x9f", "\xe2\x96\x88" };

static int opts_ok(const ic_cells_t* o)
{
    return o->mode >= IC_C_HALF && o->mode <= IC_C_BRAILLE && o->cols >= 0 && o->rows >= 0 && o->cols <= IC_DIM_MAX && o->rows <= IC_DIM_MAX;
}

static int target(const ic_img_t* im, const ic_cells_t* o, int* tw, int* th)
{
    shape_t s = SHAPES[o->mode];
    int64_t w = im->w, h = im->h, cw, ch;
    if (!o->cols && !o->rows) {
        *tw = im->w;
        *th = im->h;
        return 0;
    }
    cw = o->cols ? (int64_t)o->cols * s.pw : 0;
    ch = o->rows ? (int64_t)o->rows * s.ph : 0;
    if (cw && (!ch || cw * h <= ch * w)) {
        *tw = (int)cw;
        *th = (int)((h * cw + w / 2) / w);
        if (*th < 1)
            *th = 1;
    } else {
        *th = (int)ch;
        *tw = (int)((w * ch + h / 2) / h);
        if (*tw < 1)
            *tw = 1;
    }
    if (*tw > im->w || *th > im->h) {
        *tw = im->w;
        *th = im->h;
    }
    return 0;
}

int ic_cells_dims(const ic_img_t* im, const ic_cells_t* o, int* cols, int* rows)
{
    shape_t s;
    int tw, th, rc = ic_img_ok(im);
    if (rc)
        return rc;
    if (!opts_ok(o))
        return IC_E_INVAL;
    s = SHAPES[o->mode];
    target(im, o, &tw, &th);
    *cols = (tw + s.pw - 1) / s.pw;
    *rows = (th + s.ph - 1) / s.ph;
    if ((size_t)*cols * (size_t)*rows > CELLS_MAX)
        return IC_E_RANGE;
    return 0;
}

static int resample(const ic_img_t* im, const ic_pix_t* k, int tw, int th, uint8_t* dst, ic_alloc_fn alloc)
{
    int* xs = (int*)ic_realloc(alloc, NULL, ((size_t)tw + 1) * sizeof *xs);
    int* ys = (int*)ic_realloc(alloc, NULL, ((size_t)th + 1) * sizeof *ys);
    int tx, ty;
    (void)k;
    if (!xs || !ys) {
        ic_realloc(alloc, xs, 0);
        ic_realloc(alloc, ys, 0);
        return IC_E_NOMEM;
    }
    for (tx = 0; tx <= tw; tx++)
        xs[tx] = (int)((int64_t)tx * im->w / tw);
    for (ty = 0; ty <= th; ty++)
        ys[ty] = (int)((int64_t)ty * im->h / th);
    for (ty = 0; ty < th; ty++) {
        int y0 = ys[ty], y1 = ys[ty + 1] > y0 ? ys[ty + 1] : y0 + 1;
        for (tx = 0; tx < tw; tx++) {
            int x0 = xs[tx], x1 = xs[tx + 1] > x0 ? xs[tx + 1] : x0 + 1, sx, sy;
            uint64_t sa = 0, sr = 0, sg = 0, sb = 0, cnt = (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
            uint8_t* d = dst + ((size_t)ty * (size_t)tw + (size_t)tx) * 4;
            if (y1 > im->h)
                y1 = im->h;
            if (x1 > im->w)
                x1 = im->w;
            for (sy = y0; sy < y1; sy++) {
                const uint8_t* p = ic_px(im, x0, sy);
                for (sx = x0; sx < x1; sx++, p += im->channels) {
                    uint64_t a = im->channels == 4 ? p[3] : 255;
                    sa += a;
                    sr += a * p[0];
                    sg += a * p[1];
                    sb += a * p[2];
                }
            }
            if (!sa) {
                memset(d, 0, 4);
                continue;
            }
            d[0] = (uint8_t)((sr + sa / 2) / sa);
            d[1] = (uint8_t)((sg + sa / 2) / sa);
            d[2] = (uint8_t)((sb + sa / 2) / sa);
            d[3] = (uint8_t)((sa + cnt / 2) / cnt);
        }
    }
    ic_realloc(alloc, xs, 0);
    ic_realloc(alloc, ys, 0);
    return 0;
}

typedef struct {
    int op[8];
    uint8_t c[8][3];
    int n;
} cellpx_t;

static ansi_color_t rgb_color(const uint8_t* c)
{
    ansi_color_t r;
    r.kind = 2;
    r.a = c[0];
    r.b = c[1];
    r.c = c[2];
    return r;
}

static void mean_of(const cellpx_t* cp, unsigned mask, uint8_t* out)
{
    unsigned s[3] = { 0, 0, 0 }, n = 0;
    int i;
    for (i = 0; i < cp->n; i++)
        if (mask >> i & 1u) {
            s[0] += cp->c[i][0];
            s[1] += cp->c[i][1];
            s[2] += cp->c[i][2];
            n++;
        }
    if (!n) {
        out[0] = out[1] = out[2] = 0;
        return;
    }
    out[0] = (uint8_t)((s[0] + n / 2) / n);
    out[1] = (uint8_t)((s[1] + n / 2) / n);
    out[2] = (uint8_t)((s[2] + n / 2) / n);
}

static uint64_t sse_of(const cellpx_t* cp, unsigned mask)
{
    uint8_t m[3];
    uint64_t e = 0;
    int i, j;
    mean_of(cp, mask, m);
    for (i = 0; i < cp->n; i++)
        if (mask >> i & 1u)
            for (j = 0; j < 3; j++) {
                int d = (int)cp->c[i][j] - m[j];
                e += (uint64_t)(d * d);
            }
    return e;
}

static int lum(const uint8_t* c)
{
    return c[0] * 299 + c[1] * 587 + c[2] * 114;
}

typedef struct {
    const char* glyph;
    size_t glen;
    int has_fg, has_bg;
    uint8_t fg[3], bg[3];
    char buf[4];
} cell_t;

static void cell_half(const cellpx_t* cp, cell_t* o)
{
    unsigned opq = 0;
    int i;
    for (i = 0; i < 2; i++)
        opq |= (unsigned)(cp->op[i] != 0) << i;
    o->glyph = " ";
    o->glen = 1;
    if (opq == 0)
        return;
    if (opq == 1) {
        o->glyph = QUAD[3];
        o->glen = 3;
        o->has_fg = 1;
        memcpy(o->fg, cp->c[0], 3);
    } else if (opq == 2) {
        o->glyph = QUAD[12];
        o->glen = 3;
        o->has_fg = 1;
        memcpy(o->fg, cp->c[1], 3);
    } else if (!memcmp(cp->c[0], cp->c[1], 3)) {
        o->has_bg = 1;
        memcpy(o->bg, cp->c[0], 3);
    } else {
        o->glyph = QUAD[3];
        o->glen = 3;
        o->has_fg = o->has_bg = 1;
        memcpy(o->fg, cp->c[0], 3);
        memcpy(o->bg, cp->c[1], 3);
    }
}

static void cell_quad(const cellpx_t* cp, cell_t* o)
{
    unsigned opq = 0, f = 0;
    int i;
    for (i = 0; i < 4; i++)
        opq |= (unsigned)(cp->op[i] != 0) << i;
    o->glyph = " ";
    o->glen = 1;
    if (!opq)
        return;
    if (opq != 15) {
        f = opq;
        o->has_fg = 1;
        mean_of(cp, opq, o->fg);
    } else {
        static const unsigned cand[8] = { 1, 3, 5, 9, 7, 11, 13, 15 };
        uint64_t best = sse_of(cp, 15);
        unsigned bm = 15;
        for (i = 0; i < 7; i++) {
            uint64_t e = sse_of(cp, cand[i]) + sse_of(cp, 15u ^ cand[i]);
            if (e < best) {
                best = e;
                bm = cand[i];
            }
        }
        if (bm == 15) {
            o->has_bg = 1;
            mean_of(cp, 15, o->bg);
            return;
        }
        f = bm;
        o->has_fg = o->has_bg = 1;
        mean_of(cp, bm, o->fg);
        mean_of(cp, 15u ^ bm, o->bg);
    }
    o->glyph = QUAD[f];
    o->glen = f ? 3 : 1;
}

static void cell_braille(const cellpx_t* cp, cell_t* o)
{
    static const unsigned dot[8] = { 0x01, 0x08, 0x02, 0x10, 0x04, 0x20, 0x40, 0x80 };
    unsigned opq = 0, lit = 0, bits = 0;
    long sum = 0;
    int i, n = 0;
    for (i = 0; i < 8; i++)
        if (cp->op[i]) {
            opq |= 1u << i;
            sum += lum(cp->c[i]);
            n++;
        }
    if (!opq) {
        o->glyph = " ";
        o->glen = 1;
        return;
    }
    if (opq == 255) {
        for (i = 0; i < 8; i++)
            if ((long)lum(cp->c[i]) * n > sum)
                lit |= 1u << i;
    } else
        lit = opq;
    if (!lit)
        lit = opq;
    for (i = 0; i < 8; i++)
        if (lit >> i & 1u)
            bits |= dot[i];
    {
        uint32_t cp_ = 0x2800u + bits;
        o->buf[0] = (char)(0xE0 | (cp_ >> 12));
        o->buf[1] = (char)(0x80 | ((cp_ >> 6) & 63));
        o->buf[2] = (char)(0x80 | (cp_ & 63));
        o->glyph = o->buf;
        o->glen = 3;
    }
    o->has_fg = 1;
    mean_of(cp, lit, o->fg);
    if (opq == 255) {
        o->has_bg = 1;
        if (lit == 255)
            memcpy(o->bg, o->fg, 3);
        else
            mean_of(cp, 255u ^ lit, o->bg);
    }
}

static int same_color(ansi_color_t a, ansi_color_t b)
{
    return a.kind == b.kind && a.a == b.a && a.b == b.b && a.c == b.c;
}

ptrdiff_t ic_cells(char* out, size_t cap, const ic_img_t* img, const ic_cells_t* o, ic_alloc_fn alloc)
{
    iw_t w;
    ic_pix_t k;
    ic_img_t src = *img;
    shape_t s;
    uint8_t* buf = NULL;
    int cols, rows, tw, th, cx, cy, i, rc, per;
    ansi_color_t pfg = { 0, 0, 0, 0 }, pbg = { 0, 0, 0, 0 };
    ansi_style_t st;
    rc = ic_cells_dims(img, o, &cols, &rows);
    if (rc)
        return rc;
    rc = ic_pix_init(&k, img, o->alpha_cut, o->has_bg, o->bg);
    if (rc)
        return rc;
    s = SHAPES[o->mode];
    per = s.pw * s.ph;
    target(img, o, &tw, &th);
    if (tw != img->w || th != img->h) {
        buf = (uint8_t*)ic_realloc(alloc, NULL, (size_t)tw * (size_t)th * 4);
        if (!buf)
            return IC_E_NOMEM;
        rc = resample(img, &k, tw, th, buf, alloc);
        if (rc) {
            ic_realloc(alloc, buf, 0);
            return rc;
        }
        src.px = buf;
        src.w = tw;
        src.h = th;
        src.channels = 4;
        src.stride = 0;
        rc = ic_pix_init(&k, &src, o->alpha_cut, o->has_bg, o->bg);
        if (rc) {
            ic_realloc(alloc, buf, 0);
            return rc;
        }
    }
    memset(&st, 0, sizeof st);
    iw_init(&w, out, cap);
    for (cy = 0; cy < rows; cy++) {
        if (cy)
            iw_c(&w, '\n');
        for (cx = 0; cx < cols; cx++) {
            cellpx_t cp;
            cell_t cell;
            ansi_color_t nfg = { 0, 0, 0, 0 }, nbg = { 0, 0, 0, 0 };
            memset(&cell, 0, sizeof cell);
            memset(&cp, 0, sizeof cp);
            cp.n = per;
            for (i = 0; i < per; i++) {
                int px = cx * s.pw + i % s.pw, py = cy * s.ph + i / s.pw;
                cp.op[i] = 0;
                if (px < src.w && py < src.h)
                    cp.op[i] = ic_pix(&k, ic_px(&src, px, py), cp.c[i]);
            }
            if (o->mode == IC_C_HALF)
                cell_half(&cp, &cell);
            else if (o->mode == IC_C_QUAD)
                cell_quad(&cp, &cell);
            else
                cell_braille(&cp, &cell);
            if (cell.has_fg)
                nfg = ansi_color_down(rgb_color(cell.fg), o->profile.depth);
            if (cell.has_bg)
                nbg = ansi_color_down(rgb_color(cell.bg), o->profile.depth);
            if (!same_color(nfg, pfg) || !same_color(nbg, pbg)) {
                ptrdiff_t n;
                char t[96];
                st.fg = nfg;
                st.bg = nbg;
                n = ansi_sgr(t, sizeof t, &st, o->profile);
                if (n < 0 || (size_t)n > sizeof t) {
                    ic_realloc(alloc, buf, 0);
                    return IC_E_INVAL;
                }
                iw_mem(&w, t, (size_t)n);
                pfg = nfg;
                pbg = nbg;
            }
            iw_mem(&w, cell.glyph, cell.glen);
        }
        if (pfg.kind || pbg.kind) {
            iw_str(&w, "\x1b[0m");
            pfg = pbg = (ansi_color_t) { 0, 0, 0, 0 };
        }
    }
    ic_realloc(alloc, buf, 0);
    return iw_done(&w);
}
