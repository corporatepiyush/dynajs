#include "tf-int.h"

const tf_glyphs_t tf_boxes[] = {
    { "+", "+", "+", "+", "+", "+", "+", "+", "+", "-", "|" },
    { "┌", "┬", "┐", "├", "┼", "┤", "└", "┴", "┘", "─", "│" },
    { "╭", "┬", "╮", "├", "┼", "┤", "╰", "┴", "╯", "─", "│" },
    { "┏", "┳", "┓", "┣", "╋", "┫", "┗", "┻", "┛", "━", "┃" },
    { "╔", "╦", "╗", "╠", "╬", "╣", "╚", "╩", "╝", "═", "║" },
};

void tf_fit(uint32_t* w, const uint32_t* f, size_t n, uint64_t avail)
{
    uint64_t sum = 0, floors = 0, rem;
    uint32_t lo = 0, hi = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        sum += w[i];
        floors += f[i];
        if (w[i] > hi)
            hi = w[i];
    }
    if (sum <= avail)
        return;
    if (floors >= avail) {
        memcpy(w, f, n * sizeof *w);
        return;
    }
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1) / 2;
        uint64_t s = 0;
        for (i = 0; i < n; i++) {
            uint32_t c = w[i] < mid ? w[i] : mid;
            s += c > f[i] ? c : f[i];
        }
        if (s <= avail)
            lo = mid;
        else
            hi = mid - 1;
    }
    rem = avail;
    for (i = 0; i < n; i++) {
        uint32_t c = w[i] < lo ? w[i] : lo;
        rem -= c > f[i] ? c : f[i];
    }
    for (i = 0; i < n; i++) {
        uint32_t c = w[i] < lo ? w[i] : lo;
        if (c < f[i])
            c = f[i];
        else if (rem && w[i] > c) {
            c++;
            rem--;
        }
        w[i] = c;
    }
}

typedef struct {
    const tf_table_t* t;
    dyn_sb_t* out;
    dyn_sb_t text;
    tf_cell_t* cell;
    uint32_t* w;
    uint32_t* fl;
    size_t* seg0;
    size_t* segn;
    tf_segs_t segs;
    size_t nhead, ncells, work;
    int rich;
} tf_tr_t;

static int tf_measure(tf_tr_t* r)
{
    const tf_table_t* t = r->t;
    size_t i, nc = t->ncols;
    for (i = 0; i < r->ncells; i++) {
        const tf_cell_t* c = i < r->nhead ? &t->head[i] : &t->cells[i - r->nhead];
        size_t at = r->text.n, j = i % nc, p = 0, len;
        const char* s;
        uint32_t g;
        int rc = tf_tick(&t->poll, &r->work, (size_t)c->n + 64);
        if (!rc)
            rc = tf_clean(&r->text, t->text + c->off, c->n);
        if (rc)
            return rc;
        len = r->text.n - at;
        r->cell[i].off = at;
        r->cell[i].n = (uint32_t)len;
        r->cell[i].style = c->style;
        if (!len)
            continue;
        s = r->text.p + at;
        g = tf_widest(s, len);
        if (g > r->fl[j])
            r->fl[j] = g;
        for (;;) {
            const char* nl = p < len ? (const char*)memchr(s + p, '\n', len - p) : NULL;
            size_t k = nl ? (size_t)(nl - (s + p)) : len - p;
            uint32_t lw = tf_width(s + p, k);
            if (lw > r->w[j])
                r->w[j] = lw;
            if (!nl)
                break;
            p += k + 1;
        }
    }
    return 0;
}

static void tf_widths(tf_tr_t* r)
{
    const tf_table_t* t = r->t;
    size_t j;
    uint64_t over = 0;
    for (j = 0; j < t->ncols; j++) {
        const tf_col_t* c = &t->cols[j];
        uint32_t w = r->w[j], f = r->fl[j] ? r->fl[j] : 1;
        if (c->width)
            w = c->width;
        else {
            if (c->max && w > c->max)
                w = c->max;
            if (w < c->min)
                w = c->min;
        }
        if (c->min > f)
            f = c->min;
        if (f > w || c->width)
            f = w;
        r->w[j] = w;
        r->fl[j] = f;
    }
    if (!t->width)
        return;
    if (t->border >= TF_B_ASCII)
        over = (uint64_t)t->ncols * 3 + 1;
    else
        over = (uint64_t)(t->ncols - 1) * 2;
    tf_fit(r->w, r->fl, t->ncols, t->width > over ? t->width - over : 0);
}

typedef struct {
    const char* ell;
    size_t keep;
    uint32_t used;
} tf_clip_t;

static tf_clip_t tf_clip(const tf_table_t* t, const char* s, size_t n, uint32_t have, uint32_t w)
{
    tf_clip_t c;
    int plain = t->border == TF_B_ASCII || t->a11y;
    uint32_t ellw, got = 0;
    c.ell = "";
    c.keep = n;
    c.used = have;
    if (have <= w)
        return c;
    ellw = plain ? (w < 3 ? w : 3) : (w ? 1u : 0u);
    c.ell = !ellw ? "" : plain ? &"..."[3 - ellw] : "…";
    c.keep = tf_cut(s, n, w - ellw, &got);
    c.used = got + ellw;
    return c;
}

static void tf_text(tf_tr_t* r, int32_t style, const char* s, tf_clip_t c)
{
    const tf_table_t* t = r->t;
    char sgr[128];
    ptrdiff_t m = 0;
    if (r->rich && style >= 0 && (c.keep || *c.ell)) {
        m = ansi_sgr(sgr, sizeof sgr, &t->styles[style], t->profile);
        if (m > 0 && (size_t)m <= sizeof sgr)
            dyn_sb_put(r->out, sgr, (size_t)m);
        else
            m = 0;
    }
    dyn_sb_put(r->out, s, c.keep);
    dyn_sb_puts(r->out, c.ell);
    if (m) {
        m = ansi_sgr_reset(sgr, sizeof sgr);
        if (m > 0 && (size_t)m <= sizeof sgr)
            dyn_sb_put(r->out, sgr, (size_t)m);
    }
}

static int tf_row(tf_tr_t* r, size_t row, int is_head)
{
    const tf_table_t* t = r->t;
    const tf_glyphs_t* b = t->border >= TF_B_ASCII ? &tf_boxes[t->border - TF_B_ASCII] : NULL;
    const tf_cell_t* cells = r->cell + row * t->ncols;
    size_t j, l, height = 1;
    int rc;
    r->segs.n = 0;
    for (j = 0; j < t->ncols; j++) {
        if (tf_tick(&t->poll, &r->work, (size_t)cells[j].n + 64))
            return TF_E_INTR;
        r->seg0[j] = r->segs.n;
        r->segn[j] = 0;
        if (cells[j].n) {
            rc = tf_split(&r->segs, r->text.p + cells[j].off, cells[j].n, r->w[j], t->wrap);
            if (rc)
                return rc;
            r->segn[j] = r->segs.n - r->seg0[j];
            if (r->segn[j] > height)
                height = r->segn[j];
        }
    }
    for (l = 0; l < height; l++) {
        if (b)
            dyn_sb_puts(r->out, b->v);
        for (j = 0; j < t->ncols; j++) {
            const tf_seg_t* g = l < r->segn[j] ? &r->segs.v[r->seg0[j] + l] : NULL;
            uint32_t w = r->w[j], pad, pl = 0, pr;
            int align = t->cols[j].align;
            const char* s = g ? r->text.p + cells[j].off + g->off : "";
            tf_clip_t c = tf_clip(t, s, g ? g->len : 0, g ? g->w : 0, w);
            int32_t st = cells[j].style >= 0 ? cells[j].style : is_head ? t->head_style : t->cols[j].style;
            pad = w > c.used ? w - c.used : 0;
            if (align == TF_RIGHT)
                pl = pad;
            else if (align == TF_CENTER)
                pl = pad / 2;
            pr = pad - pl;
            if (b)
                dyn_sb_putc(r->out, ' ');
            tf_spaces(r->out, pl);
            if (g && w)
                tf_text(r, st, s, c);
            if (b) {
                tf_spaces(r->out, pr);
                dyn_sb_putc(r->out, ' ');
                dyn_sb_puts(r->out, b->v);
            } else if (j + 1 < t->ncols) {
                tf_spaces(r->out, pr);
                tf_spaces(r->out, 2);
            }
        }
        dyn_sb_putc(r->out, '\n');
        rc = tf_ok(r->out);
        if (rc)
            return rc;
    }
    return 0;
}

static int tf_rule(tf_tr_t* r, const char* left, const char* mid, const char* right, const char* h)
{
    const tf_table_t* t = r->t;
    size_t j;
    int boxed = t->border >= TF_B_ASCII;
    dyn_sb_puts(r->out, left);
    for (j = 0; j < t->ncols; j++) {
        if (j)
            dyn_sb_puts(r->out, mid);
        tf_repeat(r->out, h, (size_t)r->w[j] + (boxed ? 2 : 0));
    }
    dyn_sb_puts(r->out, right);
    dyn_sb_putc(r->out, '\n');
    return tf_ok(r->out);
}

static int tf_grid(tf_tr_t* r)
{
    const tf_table_t* t = r->t;
    const tf_glyphs_t* b = t->border >= TF_B_ASCII ? &tf_boxes[t->border - TF_B_ASCII] : NULL;
    size_t i, hr = r->nhead ? 1 : 0, rows = t->nrows + hr;
    int rc = b ? tf_rule(r, b->tl, b->tm, b->tr, b->h) : 0;
    for (i = 0; !rc && i < rows; i++) {
        if (i && (i == hr || t->row_sep)) {
            if (b)
                rc = tf_rule(r, b->ml, b->mm, b->mr, b->h);
            else if (t->border == TF_B_SIMPLE)
                rc = tf_rule(r, "", "  ", "", "-");
            else if (i != hr || t->row_sep)
                dyn_sb_putc(r->out, '\n');
        }
        if (!rc)
            rc = tf_row(r, i, i < hr);
    }
    if (!rc && hr && !t->nrows && t->border == TF_B_SIMPLE)
        rc = tf_rule(r, "", "  ", "", "-");
    if (!rc && b)
        rc = tf_rule(r, b->bl, b->bm, b->br, b->h);
    return rc;
}

static void tf_flat(dyn_sb_t* out, const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        dyn_sb_putc(out, s[i] == '\n' ? ' ' : s[i]);
}

static int tf_plain(tf_tr_t* r)
{
    const tf_table_t* t = r->t;
    size_t i, j, nc = t->ncols;
    int rc = 0;
    if (!t->nrows && r->nhead) {
        dyn_sb_puts(r->out, "columns: ");
        for (j = 0; j < nc; j++) {
            if (j)
                dyn_sb_puts(r->out, "; ");
            tf_flat(r->out, r->text.p + r->cell[j].off, r->cell[j].n);
        }
        dyn_sb_putc(r->out, '\n');
    }
    for (i = 0; !rc && i < t->nrows; i++) {
        const tf_cell_t* cells = r->cell + r->nhead + i * nc;
        char num[32];
        if (tf_tick(&t->poll, &r->work, nc * 64))
            return TF_E_INTR;
        (void)snprintf(num, sizeof num, "%llu. ", (unsigned long long)(t->first + i + 1));
        dyn_sb_puts(r->out, num);
        for (j = 0; j < nc; j++) {
            if (j)
                dyn_sb_puts(r->out, "; ");
            if (r->nhead && r->cell[j].n) {
                tf_flat(r->out, r->text.p + r->cell[j].off, r->cell[j].n);
                dyn_sb_puts(r->out, ": ");
            }
            tf_flat(r->out, r->text.p + cells[j].off, cells[j].n);
        }
        dyn_sb_putc(r->out, '\n');
        rc = tf_ok(r->out);
    }
    return rc;
}

int tf_table(const tf_table_t* t, dyn_sb_t* out)
{
    tf_tr_t r;
    size_t nc = t->ncols;
    int rc;
    if (!nc)
        return tf_ok(out);
    if (nc > TF_COLS_MAX || t->nrows > TF_CELLS_MAX / nc || t->border > TF_B_DOUBLE || t->width > TF_WIDTH_MAX)
        return TF_E_BIG;
    memset(&r, 0, sizeof r);
    r.t = t;
    r.out = out;
    r.segs.poll = &t->poll;
    r.nhead = t->head ? nc : 0;
    r.ncells = r.nhead + t->nrows * nc;
    r.rich = !t->a11y && t->profile.depth != ANSI_DEPTH_NONE;
    r.cell = (tf_cell_t*)malloc((r.ncells ? r.ncells : 1) * sizeof *r.cell);
    r.w = (uint32_t*)calloc(nc, sizeof *r.w);
    r.fl = (uint32_t*)calloc(nc, sizeof *r.fl);
    r.seg0 = (size_t*)calloc(nc, sizeof *r.seg0);
    r.segn = (size_t*)calloc(nc, sizeof *r.segn);
    dyn_sb_init(&r.text);
    dyn_sb_put(&r.text, " ", 1);
    rc = !r.cell || !r.w || !r.fl || !r.seg0 || !r.segn || r.text.oom ? TF_E_NOMEM : tf_measure(&r);
    if (!rc) {
        if (t->a11y)
            rc = tf_plain(&r);
        else {
            tf_widths(&r);
            rc = tf_grid(&r);
        }
    }
    if (!rc)
        rc = tf_ok(out);
    dyn_sb_free(&r.text);
    free(r.segs.v);
    free(r.cell);
    free(r.w);
    free(r.fl);
    free(r.seg0);
    free(r.segn);
    return rc;
}
