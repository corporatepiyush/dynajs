#include "tf-int.h"

#include "../markdown/markdown.h"

#define MR_LINKS 66
#define MR_CODE_FG 6
#define MR_GRID_COLS 256
#define MR_GRID_CELLS ((size_t)1 << 16)

typedef struct {
    size_t at, end;
    uint32_t url, urlen;
    uint16_t attrs;
    uint8_t code;
} mr_span_t;

typedef struct {
    size_t at;
    uint32_t url, urlen, disp, displen;
    uint8_t hyper, show, refused;
} mr_link_t;

typedef struct {
    char marker[24];
    uint8_t quote, marked, markw, para;
} mr_frame_t;

typedef struct {
    uint64_t ol;
    uint8_t ordered;
} mr_list_t;

typedef struct {
    const tf_md_t* o;
    dyn_sb_t* out;
    dyn_sb_t text, urls, raw, san, cells;
    mr_span_t* span;
    size_t ns, caps, mark, next, code_end;
    mr_link_t link[MR_LINKS];
    tf_cell_t* cell;
    size_t ncell, capcell, ncols, row;
    mr_frame_t frame[MD_NEST_MAX + 1];
    mr_list_t list[MD_NEST_MAX + 1];
    uint32_t nframe, nlist, gap_n, over, nlink, em, strong, del;
    uint8_t align[MR_GRID_COLS];
    uint8_t styled, inl, pre, code, heading, wrote, gap, table, linear, head, skip_nl;
    int rc;
    size_t work;
} mr_r_t;

static void mr_fail(mr_r_t* r, int rc)
{
    if (!r->rc)
        r->rc = rc;
}

static int mr_ok(mr_r_t* r)
{
    if (r->text.oom || r->urls.oom || r->raw.oom || r->san.oom || r->cells.oom)
        mr_fail(r, TF_E_NOMEM);
    else
        mr_fail(r, tf_ok(r->out));
    return !r->rc;
}

static void mr_trim_out(mr_r_t* r)
{
    while (r->out->n && r->out->p[r->out->n - 1] == ' ')
        r->out->n--;
}

static uint32_t mr_prefix_to(mr_r_t* r, uint32_t depth, int print, int mark)
{
    const char* bar = r->o->a11y ? "> " : r->o->ascii ? "| "
                                                      : "│ ";
    uint32_t i, used = 0, items = 0, cap = r->o->width / 2;
    for (i = 0; i < depth; i++) {
        mr_frame_t* f = &r->frame[i];
        uint32_t w = f->quote ? 2 : f->markw;
        if (used + w > cap && (f->quote || items))
            continue;
        used += w;
        items += !f->quote;
        if (!print)
            continue;
        if (f->quote) {
            dyn_sb_puts(r->out, bar);
        } else if (f->marked || !mark) {
            tf_spaces(r->out, f->markw);
        } else {
            dyn_sb_puts(r->out, f->marker);
            f->marked = 1;
        }
    }
    return used;
}

static void mr_prefix(mr_r_t* r)
{
    (void)mr_prefix_to(r, r->nframe, 1, 1);
}

static uint32_t mr_avail(mr_r_t* r)
{
    uint32_t used = mr_prefix_to(r, r->nframe, 0, 0);
    return r->o->width > used ? r->o->width - used : 1;
}

static void mr_sep(mr_r_t* r)
{
    if (r->gap && r->wrote) {
        (void)mr_prefix_to(r, r->gap_n, 1, 0);
        mr_trim_out(r);
        dyn_sb_putc(r->out, '\n');
    }
    r->gap = 0;
    r->wrote = 1;
}

static void mr_close_block(mr_r_t* r)
{
    r->gap = 1;
    r->gap_n = r->nframe;
}

static mr_frame_t* mr_push_frame(mr_r_t* r, int quote)
{
    mr_frame_t* f;
    if (r->nframe >= MD_NEST_MAX)
        return NULL;
    f = &r->frame[r->nframe++];
    memset(f, 0, sizeof *f);
    f->quote = (uint8_t)quote;
    return f;
}

static void mr_pop_frame(mr_r_t* r)
{
    if (r->nframe)
        r->nframe--;
    if (r->gap_n > r->nframe)
        r->gap_n = r->nframe;
}

static void mr_after_block(mr_r_t* r)
{
    r->inl = r->nframe && !r->frame[r->nframe - 1].quote;
}

static unsigned mr_attrs(const mr_r_t* r)
{
    unsigned a = 0;
    if (r->em)
        a |= ANSI_ITALIC;
    if (r->strong || r->heading)
        a |= ANSI_BOLD;
    if (r->del)
        a |= ANSI_STRIKE;
    if (r->heading == 1)
        a |= ANSI_UL_SINGLE << ANSI_UL_SHIFT;
    return a;
}

static const mr_link_t* mr_top_link(const mr_r_t* r)
{
    return r->nlink ? &r->link[r->nlink - 1] : NULL;
}

static void mr_cut(mr_r_t* r)
{
    const mr_link_t* l = mr_top_link(r);
    unsigned a;
    mr_span_t* s;
    if (r->mark >= r->text.n)
        return;
    if (!r->styled || r->table) {
        r->mark = r->text.n;
        return;
    }
    a = mr_attrs(r);
    if (l && l->hyper)
        a |= ANSI_UL_SINGLE << ANSI_UL_SHIFT;
    if (a || r->code || (l && l->hyper)) {
        if (r->ns == r->caps) {
            size_t nc = r->caps ? r->caps * 2 : 32;
            s = (mr_span_t*)realloc(r->span, nc * sizeof *s);
            if (!s) {
                mr_fail(r, TF_E_NOMEM);
                return;
            }
            r->span = s;
            r->caps = nc;
        }
        s = &r->span[r->ns++];
        s->at = r->mark;
        s->end = r->text.n;
        s->attrs = (uint16_t)a;
        s->code = r->code;
        s->url = l && l->hyper ? l->url : 0;
        s->urlen = l && l->hyper ? l->urlen : 0;
    }
    r->mark = r->text.n;
}

static void mr_put(mr_r_t* r, const char* s, size_t n)
{
    dyn_sb_put(&r->text, s, n);
}

static void mr_mark(mr_r_t* r, const char* m)
{
    if ((!r->styled || r->table) && !r->o->a11y && !r->pre)
        mr_put(r, m, strlen(m));
}

static void mr_rtrim(mr_r_t* r)
{
    unsigned i;
    while (r->text.n > r->code_end && r->text.p[r->text.n - 1] == ' ')
        r->text.n--;
    while (r->ns && r->span[r->ns - 1].at >= r->text.n)
        r->ns--;
    if (r->ns && r->span[r->ns - 1].end > r->text.n)
        r->span[r->ns - 1].end = r->text.n;
    if (r->mark > r->text.n)
        r->mark = r->text.n;
    for (i = 0; i < r->nlink; i++)
        if (r->link[i].at > r->text.n)
            r->link[i].at = r->text.n;
}

static const char* mr_unescape(mr_r_t* r, const char* s, size_t n, size_t* on)
{
    static const struct {
        const char* e;
        uint8_t n;
        char c;
    } E[] = { { "&amp;", 5, '&' }, { "&lt;", 4, '<' }, { "&gt;", 4, '>' }, { "&quot;", 6, '"' } };
    size_t i = 0, run = 0, k;
    const char* amp = n ? (const char*)memchr(s, '&', n) : NULL;
    if (!amp) {
        *on = n;
        return s;
    }
    r->raw.n = 0;
    while (amp) {
        i = (size_t)(amp - s);
        for (k = 0; k < sizeof E / sizeof E[0]; k++)
            if (n - i >= E[k].n && !memcmp(amp, E[k].e, E[k].n))
                break;
        if (k < sizeof E / sizeof E[0]) {
            dyn_sb_put(&r->raw, s + run, i - run);
            dyn_sb_putc(&r->raw, E[k].c);
            run = i + E[k].n;
            i = run;
        } else
            i++;
        amp = i < n ? (const char*)memchr(s + i, '&', n - i) : NULL;
    }
    dyn_sb_put(&r->raw, s + run, n - run);
    *on = r->raw.n;
    return r->raw.p ? r->raw.p : "";
}

static const char* mr_clean(mr_r_t* r, const char* s, size_t n, size_t* on)
{
    unsigned bad = 0;
    size_t i;
    ptrdiff_t m;
    for (i = 0; i < n; i++)
        bad |= (unsigned)((uint8_t)(s[i] - 0x20) > 0x5e) & (unsigned)(s[i] != '\n');
    if (!bad) {
        *on = n;
        return s;
    }
    if (!dyn_sb_reserve((void**)&r->san.p, &r->san.cap, n * 3 + 1, 64)) {
        r->san.oom = 1;
        *on = 0;
        return "";
    }
    m = ansi_sanitize(r->san.p, n * 3, (const uint8_t*)s, n, ANSI_SAN_KEEP_NL | ANSI_SAN_KEEP_TAB | ANSI_SAN_STRIP_SEQ);
    *on = m < 0 ? 0 : (size_t)m;
    return r->san.p;
}

static void mr_inline_text(mr_r_t* r, const char* s, size_t n)
{
    size_t i = 0, k;
    while (i < n) {
        for (k = i; k < n && s[k] != '\n' && s[k] != '\t'; k++)
            ;
        mr_put(r, s + i, k - i);
        if (k >= n)
            return;
        if (s[k] == '\n' && !r->code) {
            mr_rtrim(r);
            mr_put(r, " ", 1);
        } else
            mr_put(r, " ", 1);
        i = k + 1;
    }
}

static void mr_data(mr_r_t* r, const char* s, size_t n)
{
    size_t un, cn;
    const char* u;
    if (!r->inl && !r->pre)
        return;
    if (!r->pre) {
        if (r->skip_nl && n && s[0] == '\n') {
            s++;
            n--;
        }
        while (!r->text.n && n && s[0] == '\n') {
            s++;
            n--;
        }
        r->skip_nl = 0;
        if (!n)
            return;
    }
    u = mr_unescape(r, s, n, &un);
    u = mr_clean(r, u, un, &cn);
    if (r->pre)
        mr_put(r, u, cn);
    else
        mr_inline_text(r, u, cn);
}

static void mr_seq(mr_r_t* r, ptrdiff_t (*fn)(char*, size_t))
{
    char b[16];
    ptrdiff_t n = fn(b, sizeof b);
    if (n > 0 && (size_t)n <= sizeof b)
        dyn_sb_put(r->out, b, (size_t)n);
}

static void mr_sgr(mr_r_t* r, unsigned attrs, int code)
{
    ansi_style_t st;
    char b[128];
    ptrdiff_t n;
    memset(&st, 0, sizeof st);
    st.attrs = attrs;
    if (code) {
        st.fg.kind = 1;
        st.fg.a = MR_CODE_FG;
    }
    n = ansi_sgr(b, sizeof b, &st, r->o->profile);
    if (n > 0 && (size_t)n <= sizeof b)
        dyn_sb_put(r->out, b, (size_t)n);
}

static void mr_paint(mr_r_t* r, const mr_span_t* sp, size_t a, size_t b)
{
    char esc[ANSI_URI_MAX + 32];
    ptrdiff_t n = 0;
    int styled = sp->attrs || sp->code;
    if (sp->urlen)
        n = ansi_link_open(esc, sizeof esc, r->urls.p + sp->url, sp->urlen, NULL, 0, NULL);
    if (n > 0 && (size_t)n <= sizeof esc)
        dyn_sb_put(r->out, esc, (size_t)n);
    if (styled)
        mr_sgr(r, sp->attrs, sp->code);
    dyn_sb_put(r->out, r->text.p + a, b - a);
    if (styled)
        mr_seq(r, ansi_sgr_reset);
    if (n > 0)
        mr_seq(r, ansi_link_close);
}

static int mr_line(void* ud, size_t off, size_t len)
{
    mr_r_t* r = (mr_r_t*)ud;
    size_t at = off, end = off + len, i;
    mr_prefix(r);
    while (r->next < r->ns && r->span[r->next].end <= off)
        r->next++;
    for (i = r->next; i < r->ns && r->span[i].at < end; i++) {
        size_t a = r->span[i].at > at ? r->span[i].at : at, b = r->span[i].end < end ? r->span[i].end : end;
        if (a >= b)
            continue;
        dyn_sb_put(r->out, r->text.p + at, a - at);
        mr_paint(r, &r->span[i], a, b);
        at = b;
    }
    if (end > at)
        dyn_sb_put(r->out, r->text.p + at, end - at);
    if (!len)
        mr_trim_out(r);
    dyn_sb_putc(r->out, '\n');
    return !mr_ok(r);
}

static void mr_reset_block(mr_r_t* r)
{
    r->text.n = 0;
    r->urls.n = 0;
    r->ns = 0;
    r->mark = 0;
    r->next = 0;
    r->code_end = 0;
}

static void mr_wrap(mr_r_t* r)
{
    uw_opts u = uw_opts_default();
    if (uw_wrap(&u, (const uint8_t*)(r->text.p ? r->text.p : ""), r->text.n, mr_avail(r), UW_WRAP_HARD | UW_WRAP_TRIM,
            mr_line, r))
        mr_fail(r, TF_E_INVAL);
    mr_reset_block(r);
}

static void mr_flush(mr_r_t* r)
{
    mr_cut(r);
    if (!mr_ok(r))
        return;
    mr_sep(r);
    mr_wrap(r);
}

static void mr_code_line(mr_r_t* r, const char* s, size_t n)
{
    size_t i = 0, k;
    uint64_t col = 0;
    while (i < n) {
        for (k = i; k < n && s[k] != '\t'; k++)
            ;
        dyn_sb_put(r->out, s + i, k - i);
        if (k >= n)
            return;
        col += tf_width(s + i, k - i);
        tf_spaces(r->out, 4 - (size_t)(col % 4));
        col += 4 - col % 4;
        i = k + 1;
    }
}

static void mr_code_block(mr_r_t* r)
{
    const char* s = r->text.p;
    size_t n = r->text.n, at = 0;
    if (n)
        mr_sep(r);
    while (at < n && mr_ok(r)) {
        const char* nl = (const char*)memchr(s + at, '\n', n - at);
        size_t len = nl ? (size_t)(nl - (s + at)) : n - at;
        mr_prefix(r);
        if (len) {
            dyn_sb_puts(r->out, "    ");
            if (r->styled)
                mr_sgr(r, 0, 1);
            mr_code_line(r, s + at, len);
            if (r->styled)
                mr_seq(r, ansi_sgr_reset);
        } else
            mr_trim_out(r);
        dyn_sb_putc(r->out, '\n');
        at += len + 1;
    }
    mr_reset_block(r);
    mr_close_block(r);
}

static void mr_rule(mr_r_t* r)
{
    mr_sep(r);
    mr_prefix(r);
    if (r->o->a11y)
        dyn_sb_puts(r->out, "---");
    else
        tf_repeat(r->out, r->o->ascii ? "-" : "─", mr_avail(r));
    dyn_sb_putc(r->out, '\n');
    mr_close_block(r);
}

static void mr_row_line(mr_r_t* r, const tf_cell_t* c, size_t n)
{
    size_t j;
    mr_reset_block(r);
    for (j = 0; j < n; j++) {
        if (j)
            mr_put(r, " | ", 3);
        mr_put(r, r->cells.p + c[j].off, c[j].n);
    }
    if (mr_ok(r))
        mr_wrap(r);
}

static void mr_go_linear(mr_r_t* r)
{
    size_t i;
    r->linear = 1;
    mr_sep(r);
    for (i = 0; i + r->ncols <= r->ncell && !r->rc; i += r->ncols)
        mr_row_line(r, r->cell + i, r->ncols);
    r->ncell = 0;
    r->cells.n = 0;
}

static int mr_add_cell(mr_r_t* r, const char* s, size_t n)
{
    tf_cell_t* c;
    if (r->ncell == r->capcell) {
        size_t nc = r->capcell ? r->capcell * 2 : 32;
        if (nc > TF_CELLS_MAX) {
            mr_fail(r, TF_E_BIG);
            return -1;
        }
        c = (tf_cell_t*)realloc(r->cell, nc * sizeof *c);
        if (!c) {
            mr_fail(r, TF_E_NOMEM);
            return -1;
        }
        r->cell = c;
        r->capcell = nc;
    }
    c = &r->cell[r->ncell++];
    c->off = r->cells.n;
    c->n = (uint32_t)n;
    c->style = -1;
    dyn_sb_put(&r->cells, s, n);
    return 0;
}

static void mr_end_cell(mr_r_t* r)
{
    r->inl = 0;
    if (r->head || !r->ncols || r->ncell - r->row < r->ncols)
        (void)mr_add_cell(r, r->text.p ? r->text.p : "", r->text.n);
    mr_reset_block(r);
}

static void mr_end_row(mr_r_t* r)
{
    if (!mr_ok(r))
        return;
    if (r->head) {
        r->head = 0;
        r->ncols = r->ncell;
        if (!r->ncols) {
            r->linear = 1;
            mr_sep(r);
        } else if (r->ncols > MR_GRID_COLS)
            mr_go_linear(r);
        return;
    }
    while (r->ncell - r->row < r->ncols)
        if (mr_add_cell(r, "", 0))
            return;
    if (r->linear) {
        mr_row_line(r, r->cell + r->row, r->ncell - r->row);
        r->ncell = r->row = 0;
        r->cells.n = 0;
    } else if (r->ncell >= MR_GRID_CELLS)
        mr_go_linear(r);
}

static void mr_grid(mr_r_t* r)
{
    tf_table_t t;
    tf_col_t cols[MR_GRID_COLS];
    ansi_style_t bold;
    dyn_sb_t tmp;
    size_t at = 0;
    int rc;
    memset(&t, 0, sizeof t);
    memset(&bold, 0, sizeof bold);
    memset(cols, 0, sizeof cols);
    bold.attrs = ANSI_BOLD;
    for (at = 0; at < r->ncols; at++) {
        cols[at].style = -1;
        cols[at].align = r->align[at];
    }
    mr_sep(r);
    t.text = r->cells.p ? r->cells.p : "";
    t.head = r->cell;
    t.cells = r->cell + r->ncols;
    t.cols = cols;
    t.styles = &bold;
    t.ncols = r->ncols;
    t.nrows = r->ncell / r->ncols - 1;
    t.profile = r->o->profile;
    if (!r->styled)
        t.profile.depth = ANSI_DEPTH_NONE;
    t.width = mr_avail(r);
    t.border = (uint8_t)(r->o->ascii ? TF_B_ASCII : TF_B_UNICODE);
    t.wrap = 1;
    t.a11y = r->o->a11y;
    dyn_sb_init(&tmp);
    rc = tf_table(&t, &tmp);
    if (rc)
        mr_fail(r, rc);
    for (at = 0; at < tmp.n && mr_ok(r);) {
        const char* nl = (const char*)memchr(tmp.p + at, '\n', tmp.n - at);
        size_t len = nl ? (size_t)(nl - (tmp.p + at)) : tmp.n - at;
        mr_prefix(r);
        dyn_sb_put(r->out, tmp.p + at, len);
        dyn_sb_putc(r->out, '\n');
        at += len + 1;
    }
    dyn_sb_free(&tmp);
}

static void mr_end_table(mr_r_t* r)
{
    if (!r->linear && r->ncols && mr_ok(r))
        mr_grid(r);
    r->table = 0;
    r->ncell = 0;
    r->cells.n = 0;
    mr_close_block(r);
}

static int mr_scheme_ok(const char* u, size_t n, int* relative)
{
    char probe[40];
    size_t k = 0;
    while (k < n && u[k] != ':' && u[k] != '/' && u[k] != '?' && u[k] != '#')
        k++;
    *relative = k >= n || u[k] != ':';
    if (*relative || !k || k + 2 > sizeof probe)
        return 0;
    memcpy(probe, u, k);
    probe[k] = ':';
    probe[k + 1] = 'x';
    return ansi_link_open(NULL, 0, probe, k + 2, NULL, 0, NULL) > 0;
}

static void mr_link_open(mr_r_t* r, const char* h, size_t hn, int image)
{
    static const char hex[] = "0123456789ABCDEF";
    mr_link_t* l;
    size_t n, cn, i;
    const char *u, *c;
    int allowed, relative;
    mr_cut(r);
    if (r->nlink >= MR_LINKS) {
        r->over++;
        return;
    }
    l = &r->link[r->nlink++];
    memset(l, 0, sizeof *l);
    l->at = r->text.n;
    if (image && r->nlink > 1) {
        l->url = l[-1].url;
        l->urlen = l[-1].urlen;
        l->hyper = l[-1].hyper;
        return;
    }
    u = mr_unescape(r, h, hn, &n);
    c = mr_clean(r, u, n, &cn);
    l->disp = (uint32_t)r->urls.n;
    for (i = 0; i < cn; i++)
        dyn_sb_put(&r->urls, c[i] == '\t' || c[i] == '\n' ? " " : c + i, 1);
    l->displen = (uint32_t)(r->urls.n - l->disp);
    l->url = (uint32_t)r->urls.n;
    for (i = 0; i < n; i++) {
        uint8_t b = (uint8_t)u[i];
        if (b > 0x20 && b < 0x7f)
            dyn_sb_putc(&r->urls, (char)b);
        else {
            char e[3];
            e[0] = '%';
            e[1] = hex[b >> 4];
            e[2] = hex[b & 15];
            dyn_sb_put(&r->urls, e, 3);
        }
    }
    l->urlen = (uint32_t)(r->urls.n - l->url);
    if (r->urls.oom || !l->urlen)
        return;
    allowed = mr_scheme_ok(r->urls.p + l->url, l->urlen, &relative);
    l->hyper = allowed && r->styled && r->o->links && !r->table
        && ansi_link_open(NULL, 0, r->urls.p + l->url, l->urlen, NULL, 0, NULL) > 0;
    l->show = !l->hyper && (allowed || relative) && l->displen;
    l->refused = !image && !allowed && !relative;
}

static void mr_drop_from(mr_r_t* r, size_t at)
{
    r->text.n = at;
    while (r->ns && r->span[r->ns - 1].at >= at)
        r->ns--;
    if (r->mark > at)
        r->mark = at;
}

static void mr_link_close(mr_r_t* r)
{
    const mr_link_t* l = mr_top_link(r);
    const char* d;
    size_t tn;
    if (!r->over && l && l->hyper && r->text.n == l->at && !r->urls.oom)
        mr_put(r, r->urls.p + l->disp, l->displen);
    mr_cut(r);
    if (r->over) {
        r->over--;
        return;
    }
    if (!r->nlink)
        return;
    l = &r->link[--r->nlink];
    if (!(l->show || l->refused) || r->urls.oom || r->text.oom)
        return;
    d = r->urls.p + l->disp;
    tn = r->text.n - l->at;
    if (tn == l->displen && !memcmp(r->text.p + l->at, d, tn)) {
        if (l->refused) {
            mr_drop_from(r, l->at);
            mr_put(r, "<", 1);
            mr_put(r, d, l->displen);
            mr_put(r, ">", 1);
        }
        return;
    }
    if (!l->show)
        return;
    if (l->displen == tn + 7 && !memcmp(d, "mailto:", 7) && !memcmp(r->text.p + l->at, d + 7, tn))
        return;
    mr_put(r, " (", 2);
    mr_put(r, r->urls.p + l->disp, l->displen);
    mr_put(r, ")", 1);
}

static const char* mr_attr(const char* t, size_t n, const char* key, size_t* vn)
{
    size_t k = strlen(key), i;
    *vn = 0;
    for (i = 0; i + k <= n; i++)
        if (!memcmp(t + i, key, k)) {
            const char* v = t + i + k;
            const char* q = (const char*)memchr(v, '"', n - i - k);
            *vn = q ? (size_t)(q - v) : n - i - k;
            return v;
        }
    return "";
}

static void mr_image(mr_r_t* r, const char* t, size_t n)
{
    size_t sn, an, un, cn, i;
    const char* src = mr_attr(t, n, " src=\"", &sn);
    const char* alt = mr_attr(t, n, " alt=\"", &an);
    const char* u;
    if (!r->inl)
        return;
    mr_link_open(r, src, sn, 1);
    u = mr_unescape(r, alt, an, &un);
    u = mr_clean(r, u, un, &cn);
    mr_put(r, "[image: ", 8);
    for (i = 0; i < cn; i++)
        mr_put(r, u[i] == '\n' || u[i] == '\t' ? " " : u + i, 1);
    mr_put(r, "]", 1);
    mr_link_close(r);
}

static void mr_block_start(mr_r_t* r)
{
    if (r->inl && r->text.n)
        mr_flush(r);
    r->inl = 0;
}

static void mr_item_open(mr_r_t* r)
{
    mr_list_t* l = r->nlist ? &r->list[r->nlist - 1] : NULL;
    mr_frame_t* f;
    mr_block_start(r);
    f = mr_push_frame(r, 0);
    if (!f)
        return;
    if (l && l->ordered)
        (void)snprintf(f->marker, sizeof f->marker, "%llu. ", (unsigned long long)l->ol++);
    else
        (void)snprintf(f->marker, sizeof f->marker, "%s", r->o->ascii || r->o->a11y ? "- " : "• ");
    f->markw = l && l->ordered ? (uint8_t)strlen(f->marker) : 2;
    r->inl = 1;
}

static void mr_item_close(mr_r_t* r)
{
    int loose;
    if (!r->nframe || r->frame[r->nframe - 1].quote)
        return;
    if (r->text.n || !r->frame[r->nframe - 1].marked)
        mr_flush(r);
    loose = r->frame[r->nframe - 1].para;
    mr_pop_frame(r);
    r->inl = 0;
    r->gap = (uint8_t)loose;
    r->gap_n = r->nframe;
}

static void mr_list_tag(mr_r_t* r, int ordered, int open, const char* t, size_t n)
{
    mr_list_t* l;
    size_t vn, i;
    const char* v;
    if (!open) {
        if (r->nlist)
            r->nlist--;
        if (!r->nlist)
            mr_close_block(r);
        mr_after_block(r);
        return;
    }
    mr_block_start(r);
    if (r->nlist > MD_NEST_MAX)
        return;
    l = &r->list[r->nlist++];
    l->ordered = (uint8_t)ordered;
    l->ol = 1;
    v = mr_attr(t, n, " start=\"", &vn);
    if (ordered && vn)
        for (l->ol = 0, i = 0; i < vn; i++)
            l->ol = l->ol * 10 + (uint64_t)(v[i] - '0');
}

static void mr_heading(mr_r_t* r, int level, int open)
{
    char h[24];
    if (!open) {
        mr_flush(r);
        r->heading = 0;
        mr_close_block(r);
        mr_after_block(r);
        return;
    }
    mr_block_start(r);
    r->inl = 1;
    r->heading = (uint8_t)level;
    if (r->styled)
        return;
    if (r->o->a11y)
        (void)snprintf(h, sizeof h, "Heading %d: ", level);
    else
        (void)snprintf(h, sizeof h, "%.*s ", level, "######");
    mr_put(r, h, strlen(h));
}

static void mr_style_tag(mr_r_t* r, uint32_t* depth, const char* mark, int open)
{
    mr_cut(r);
    if (open) {
        mr_mark(r, mark);
        (*depth)++;
        return;
    }
    if (*depth)
        (*depth)--;
    mr_mark(r, mark);
}

static void mr_inline_code(mr_r_t* r, int open)
{
    if (open) {
        mr_mark(r, "`");
        mr_cut(r);
        r->code = 1;
        return;
    }
    mr_cut(r);
    r->code = 0;
    mr_mark(r, "`");
    r->code_end = r->text.n;
}

static void mr_cell_tag(mr_r_t* r, int open, const char* t, size_t n)
{
    size_t vn;
    const char* v;
    if (!open) {
        mr_end_cell(r);
        return;
    }
    v = mr_attr(t, n, " align=\"", &vn);
    if (r->head && r->ncell < MR_GRID_COLS)
        r->align[r->ncell] = !vn ? TF_LEFT : v[0] == 'r' ? TF_RIGHT
            : v[0] == 'c'                                ? TF_CENTER
                                                         : TF_LEFT;
    mr_reset_block(r);
    r->inl = 1;
}

#define MR_IS(lit) (k == sizeof(lit) - 1 && !memcmp(name, lit, sizeof(lit) - 1))

static void mr_block_tag(mr_r_t* r, const char* name, size_t k, int open, const char* t, size_t n)
{
    if (MR_IS("p")) {
        if (open) {
            mr_block_start(r);
            if (r->nframe && !r->frame[r->nframe - 1].quote)
                r->frame[r->nframe - 1].para = 1;
            r->inl = 1;
        } else {
            mr_flush(r);
            mr_close_block(r);
            mr_after_block(r);
        }
    } else if (k == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
        mr_heading(r, name[1] - '0', open);
    } else if (MR_IS("li")) {
        if (open)
            mr_item_open(r);
        else
            mr_item_close(r);
    } else if (MR_IS("ul") || MR_IS("ol")) {
        mr_list_tag(r, name[0] == 'o', open, t, n);
    } else if (MR_IS("blockquote")) {
        if (open) {
            mr_block_start(r);
            (void)mr_push_frame(r, 1);
        } else {
            mr_pop_frame(r);
            mr_after_block(r);
        }
    } else if (MR_IS("hr")) {
        mr_block_start(r);
        mr_rule(r);
        mr_after_block(r);
    } else if (MR_IS("pre")) {
        if (open) {
            mr_block_start(r);
            r->pre = 1;
        } else {
            r->pre = 0;
            mr_code_block(r);
            mr_after_block(r);
        }
    } else if (MR_IS("table")) {
        if (open) {
            mr_block_start(r);
            r->table = r->head = 1;
            r->linear = 0;
            r->ncell = r->ncols = 0;
            r->cells.n = 0;
        } else {
            mr_end_table(r);
            mr_after_block(r);
        }
    } else if (MR_IS("tr")) {
        if (open)
            r->row = r->ncell;
        else
            mr_end_row(r);
    } else if (MR_IS("th") || MR_IS("td")) {
        mr_cell_tag(r, open, t, n);
    }
}

static void mr_tag(mr_r_t* r, const char* t, size_t n)
{
    int open = !(n && t[0] == '/');
    const char* name = t + !open;
    size_t k = 0, rest = n - !open, vn;
    while (k < rest && name[k] != ' ')
        k++;
    if (MR_IS("em")) {
        mr_style_tag(r, &r->em, "*", open);
    } else if (MR_IS("strong")) {
        mr_style_tag(r, &r->strong, "**", open);
    } else if (MR_IS("del")) {
        mr_style_tag(r, &r->del, "~~", open);
    } else if (MR_IS("code")) {
        if (!r->pre)
            mr_inline_code(r, open);
    } else if (MR_IS("a")) {
        if (open) {
            const char* v = mr_attr(t, n, " href=\"", &vn);
            mr_link_open(r, v, vn, 0);
        } else
            mr_link_close(r);
    } else if (MR_IS("img")) {
        mr_image(r, t, n);
    } else if (MR_IS("br")) {
        mr_rtrim(r);
        mr_put(r, "\n", 1);
        r->skip_nl = 1;
    } else
        mr_block_tag(r, name, k, open, t, n);
}

static int mr_tick(mr_r_t* r, size_t units)
{
    int rc = tf_tick(&r->o->poll, &r->work, units);
    if (rc)
        r->rc = rc;
    return rc;
}

static void mr_walk(mr_r_t* r, const char* h, size_t n)
{
    size_t at = 0;
    while (at < n && !r->rc) {
        const char* lt = (const char*)memchr(h + at, '<', n - at);
        const char* gt;
        size_t end = lt ? (size_t)(lt - h) : n;
        if (end > at)
            mr_data(r, h + at, end - at);
        if (!lt)
            return;
        gt = (const char*)memchr(lt, '>', n - end);
        if (!gt)
            return;
        mr_tag(r, lt + 1, (size_t)(gt - lt - 1));
        if (mr_tick(r, (size_t)(gt - h) + 1 - at + 64))
            return;
        at = (size_t)(gt - h) + 1;
        if (r->text.oom || r->urls.oom || r->raw.oom || r->san.oom || r->cells.oom)
            mr_fail(r, TF_E_NOMEM);
    }
}

int tf_markdown(const char* s, size_t n, const tf_md_t* o, dyn_sb_t* out)
{
    mr_r_t* r;
    hb_t html;
    int rc;
    if (!o->width || o->width > TF_WIDTH_MAX)
        return TF_E_INVAL;
    if (n > MD_MAX_INPUT)
        return TF_E_BIG;
    simd_init();
    r = (mr_r_t*)calloc(1, sizeof *r);
    if (!r)
        return TF_E_NOMEM;
    r->o = o;
    r->out = out;
    r->styled = !o->a11y && o->profile.depth != ANSI_DEPTH_NONE;
    hb_init(&html);
    if (dyn_md_render_html_raw_urls(s, n, &html))
        mr_fail(r, TF_E_NOMEM);
    else
        mr_walk(r, (const char*)html.p, html.n);
    (void)mr_ok(r);
    rc = r->rc;
    hb_free(&html);
    dyn_sb_free(&r->text);
    dyn_sb_free(&r->urls);
    dyn_sb_free(&r->raw);
    dyn_sb_free(&r->san);
    dyn_sb_free(&r->cells);
    free(r->span);
    free(r->cell);
    free(r);
    return rc;
}
