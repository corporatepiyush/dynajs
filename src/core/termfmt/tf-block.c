#include "tf-int.h"

typedef struct {
    size_t off, len;
} tf_span_t;

typedef struct {
    const tf_wrap_t* o;
    tf_line_fn emit;
    void* ud;
    dyn_sb_t line;
    tf_span_t* words;
    uint32_t* width;
    uint64_t* cost;
    size_t* next;
    size_t nwords, cap;
    size_t out_bytes, work;
} tf_wr_t;

static uint32_t tf_avail(const tf_wrap_t* o, int first)
{
    uint32_t in = first ? o->indent : o->hang;
    return o->width > in ? o->width - in : 1;
}

static int tf_word_push(tf_wr_t* w, size_t off, size_t len, uint32_t cols)
{
    if (w->nwords >= TF_OPT_WORDS)
        return TF_E_BIG;
    if (w->nwords == w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 64;
        tf_span_t* a = (tf_span_t*)realloc(w->words, nc * sizeof *a);
        uint32_t* b;
        if (!a)
            return TF_E_NOMEM;
        w->words = a;
        b = (uint32_t*)realloc(w->width, nc * sizeof *b);
        if (!b)
            return TF_E_NOMEM;
        w->width = b;
        w->cap = nc;
    }
    w->words[w->nwords].off = off;
    w->words[w->nwords].len = len;
    w->width[w->nwords] = cols;
    w->nwords++;
    return 0;
}

static int tf_line_out(tf_wr_t* w, const char* s, size_t n, int first, int last)
{
    const tf_wrap_t* o = w->o;
    uint32_t avail = tf_avail(o, first), cols, indent = first ? o->indent : o->hang;
    size_t gaps = 0, i, extra = 0, k = 0;
    if (tf_tick(&o->poll, &w->work, n + 64))
        return TF_E_INTR;
    while (n && s[n - 1] == ' ')
        n--;
    cols = tf_width(s, n);
    w->line.n = 0;
    if (o->align == TF_JUSTIFY && !last) {
        size_t lead = 0;
        while (lead < n && s[lead] == ' ')
            lead++;
        for (i = lead + 1; i < n; i++)
            gaps += s[i] != ' ' && s[i - 1] == ' ';
    }
    if (cols < avail) {
        if (o->align == TF_RIGHT)
            indent += avail - cols;
        else if (o->align == TF_CENTER)
            indent += (avail - cols) / 2;
    }
    if (n)
        tf_spaces(&w->line, indent);
    if (gaps && cols < avail) {
        size_t lead = 0, spaces = 0;
        extra = avail - cols;
        while (lead < n && s[lead] == ' ')
            dyn_sb_put(&w->line, s + lead++, 1);
        for (i = lead; i < n; i++) {
            if (s[i] == ' ') {
                spaces++;
                continue;
            }
            if (spaces) {
                size_t add = extra / gaps + (k < extra % gaps);
                tf_spaces(&w->line, spaces + add);
                k++;
                spaces = 0;
            }
            dyn_sb_put(&w->line, s + i, 1);
        }
    } else
        dyn_sb_put(&w->line, s, n);
    if (w->line.oom)
        return TF_E_NOMEM;
    w->out_bytes += w->line.n + 1;
    if (w->out_bytes > TF_OUT_MAX)
        return TF_E_BIG;
    return w->emit(w->ud, w->line.p ? w->line.p : "", w->line.n);
}

typedef struct {
    size_t off, len;
    int got;
} tf_first_t;

static int tf_first_line(void* ud, size_t off, size_t len)
{
    tf_first_t* f = (tf_first_t*)ud;
    f->off = off;
    f->len = len;
    f->got = 1;
    return 1;
}

typedef struct {
    tf_wr_t* w;
    const char* s;
    size_t n;
    size_t held_off, held_len;
    int first, held, rc;
} tf_greedy_t;

static int tf_greedy_line(void* ud, size_t off, size_t len)
{
    tf_greedy_t* g = (tf_greedy_t*)ud;
    if (g->held) {
        g->rc = tf_line_out(g->w, g->s + g->held_off, g->held_len, g->first, 0);
        g->first = 0;
        if (g->rc)
            return 1;
    }
    g->held = 1;
    g->held_off = off;
    g->held_len = len;
    return 0;
}

static int tf_greedy(tf_wr_t* w, const char* s, size_t n)
{
    const tf_wrap_t* o = w->o;
    uw_opts u = uw_opts_default();
    tf_greedy_t g;
    unsigned flags = UW_WRAP_TRIM | (o->hard ? UW_WRAP_HARD : 0);
    int first = 1;
    if (o->indent != o->hang) {
        tf_first_t f = { 0, 0, 0 };
        size_t used;
        (void)uw_wrap(&u, (const uint8_t*)s, n, tf_avail(o, 1), flags, tf_first_line, &f);
        if (!f.got)
            return TF_E_INVAL;
        used = f.off + f.len;
        while (used < n && s[used] == ' ')
            used++;
        {
            int rc = tf_line_out(w, s + f.off, f.len, 1, used >= n);
            if (rc || used >= n)
                return rc;
        }
        s += used;
        n -= used;
        first = 0;
    }
    memset(&g, 0, sizeof g);
    g.w = w;
    g.s = s;
    g.n = n;
    g.first = first;
    if (uw_wrap(&u, (const uint8_t*)s, n, tf_avail(o, first), flags, tf_greedy_line, &g))
        return g.rc ? g.rc : TF_E_INVAL;
    return g.held ? tf_line_out(w, s + g.held_off, g.held_len, g.first, 1) : 0;
}

static int tf_tokens(tf_wr_t* w, const char* s, size_t n)
{
    size_t at = 0;
    uint32_t cap = tf_avail(w->o, 0);
    if (tf_avail(w->o, 1) < cap)
        cap = tf_avail(w->o, 1);
    w->nwords = 0;
    while (at < n) {
        size_t end;
        uint32_t cols;
        int rc;
        while (at < n && s[at] == ' ')
            at++;
        if (at >= n)
            break;
        for (end = at; end < n && s[end] != ' '; end++)
            ;
        if (tf_tick(&w->o->poll, &w->work, end - at + 64))
            return TF_E_INTR;
        cols = tf_width(s + at, end - at);
        while (w->o->hard && cols > cap) {
            uint32_t used = 0;
            size_t k = tf_cut(s + at, end - at, cap, &used);
            if (!k) {
                uw_opts u = uw_opts_default();
                k = uw_next(&u, (const uint8_t*)s + at, end - at, 0, &used);
            }
            used = tf_width(s + at, k);
            rc = tf_word_push(w, at, k, used);
            if (rc)
                return rc;
            at += k;
            cols = cols > used ? cols - used : 0;
        }
        if (end > at) {
            rc = tf_word_push(w, at, end - at, cols);
            if (rc)
                return rc;
        }
        at = end;
    }
    return 0;
}

static int tf_optimal(tf_wr_t* w, const char* s, size_t n)
{
    size_t i, j, nw;
    uint64_t work = 0;
    dyn_sb_t join;
    int rc = tf_tokens(w, s, n);
    if (rc)
        return rc;
    nw = w->nwords;
    if (!nw)
        return tf_line_out(w, s, 0, 1, 1);
    free(w->cost);
    free(w->next);
    w->cost = (uint64_t*)malloc((nw + 1) * sizeof *w->cost);
    w->next = (size_t*)malloc((nw + 1) * sizeof *w->next);
    if (!w->cost || !w->next)
        return TF_E_NOMEM;
    w->cost[nw] = 0;
    for (i = nw; i-- > 0;) {
        uint32_t avail = tf_avail(w->o, i == 0);
        uint64_t len = 0, best = UINT64_MAX;
        size_t pick = i + 1;
        for (j = i; j < nw; j++) {
            uint64_t c, slack;
            len += w->width[j] + (j > i);
            if (len > avail && j > i)
                break;
            slack = len < avail ? avail - len : 0;
            c = j + 1 == nw ? 0 : slack * slack;
            c += w->cost[j + 1];
            if (c < best) {
                best = c;
                pick = j + 1;
            }
            if (len >= avail)
                break;
        }
        w->cost[i] = best;
        w->next[i] = pick;
        if (tf_tick(&w->o->poll, &w->work, j - i + 1))
            return TF_E_INTR;
        work += j - i + 1;
        if (work > TF_OPT_WORK)
            return TF_E_BIG;
    }
    dyn_sb_init(&join);
    for (i = 0; !rc && i < nw; i = j) {
        size_t k;
        j = w->next[i];
        join.n = 0;
        for (k = i; k < j; k++) {
            if (k > i && w->words[k].off != w->words[k - 1].off + w->words[k - 1].len)
                dyn_sb_putc(&join, ' ');
            dyn_sb_put(&join, s + w->words[k].off, w->words[k].len);
        }
        rc = join.oom ? TF_E_NOMEM : tf_line_out(w, join.p ? join.p : "", join.n, i == 0, j == nw);
    }
    dyn_sb_free(&join);
    return rc;
}

int tf_wrap(const char* s, size_t n, const tf_wrap_t* o, tf_line_fn emit, void* ud)
{
    tf_wr_t w;
    dyn_sb_t clean;
    size_t at = 0;
    int rc;
    if (!o->width || o->width > TF_WIDTH_MAX || o->align > TF_JUSTIFY || o->indent > TF_WIDTH_MAX || o->hang > TF_WIDTH_MAX)
        return TF_E_INVAL;
    memset(&w, 0, sizeof w);
    w.o = o;
    w.emit = emit;
    w.ud = ud;
    dyn_sb_init(&w.line);
    dyn_sb_init(&clean);
    rc = tf_clean(&clean, s, n);
    while (!rc) {
        const char* p = clean.p ? clean.p : "";
        const char* nl = at < clean.n ? (const char*)memchr(p + at, '\n', clean.n - at) : NULL;
        size_t len = nl ? (size_t)(nl - (p + at)) : clean.n - at;
        size_t k = 0;
        while (k < len && p[at + k] == ' ')
            k++;
        if (k == len)
            rc = tf_line_out(&w, p + at, 0, 1, 1);
        else
            rc = o->optimal ? tf_optimal(&w, p + at, len) : tf_greedy(&w, p + at, len);
        if (!nl)
            break;
        at += len + 1;
    }
    dyn_sb_free(&w.line);
    dyn_sb_free(&clean);
    free(w.words);
    free(w.width);
    free(w.cost);
    free(w.next);
    return rc;
}

typedef struct {
    dyn_sb_t text;
    tf_span_t* v;
    size_t n, cap;
} tf_lines_t;

static int tf_keep_line(void* ud, const char* s, size_t n)
{
    tf_lines_t* l = (tf_lines_t*)ud;
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 16;
        tf_span_t* v = (tf_span_t*)realloc(l->v, nc * sizeof *v);
        if (!v)
            return TF_E_NOMEM;
        l->v = v;
        l->cap = nc;
    }
    l->v[l->n].off = l->text.n;
    l->v[l->n].len = n;
    l->n++;
    dyn_sb_put(&l->text, s, n);
    return l->text.oom ? TF_E_NOMEM : 0;
}

static void tf_edge(dyn_sb_t* out, const char* left, const char* h, const char* right, uint32_t inner, const char* title, size_t tn)
{
    dyn_sb_puts(out, left);
    if (title && tn && inner >= 4) {
        uint32_t used = 0;
        size_t k = tf_cut(title, tn, inner - 3, &used);
        while (k && title[k - 1] == ' ') {
            k--;
            used--;
        }
        dyn_sb_puts(out, h);
        dyn_sb_putc(out, ' ');
        dyn_sb_put(out, title, k);
        dyn_sb_putc(out, ' ');
        tf_repeat(out, h, inner - 3 - used);
    } else
        tf_repeat(out, h, inner);
    dyn_sb_puts(out, right);
    dyn_sb_putc(out, '\n');
}

int tf_box(const char* s, size_t n, const tf_boxed_t* o, dyn_sb_t* out)
{
    tf_lines_t l;
    tf_wrap_t w;
    dyn_sb_t title;
    size_t i;
    uint32_t content = 0, inner, frame = 2u + 2u * o->pad, tw = 0;
    int rc;
    if (o->border < TF_B_ASCII || o->border > TF_B_DOUBLE || o->align > TF_CENTER || o->width > TF_WIDTH_MAX || o->pad > 256 || (o->width && o->width <= frame))
        return TF_E_INVAL;
    memset(&l, 0, sizeof l);
    dyn_sb_init(&l.text);
    dyn_sb_init(&title);
    rc = o->title ? tf_line_clean(&title, o->title, o->tn) : 0;
    memset(&w, 0, sizeof w);
    w.width = !o->width ? TF_WIDTH_MAX : o->a11y ? o->width : o->width - frame;
    w.hard = 1;
    w.poll = o->poll;
    if (!rc)
        rc = tf_wrap(s, n, &w, tf_keep_line, &l);
    for (i = 0; !rc && i < l.n; i++) {
        uint32_t lw = tf_width(l.text.p + l.v[i].off, l.v[i].len);
        if (lw > content)
            content = lw;
    }
    if (!rc && o->a11y) {
        if (title.n) {
            dyn_sb_put(out, title.p, title.n);
            dyn_sb_puts(out, ":\n");
        }
        for (i = 0; i < l.n; i++) {
            dyn_sb_put(out, l.text.p + l.v[i].off, l.v[i].len);
            dyn_sb_putc(out, '\n');
        }
        rc = tf_ok(out);
    } else if (!rc) {
        const tf_glyphs_t* b = &tf_boxes[o->border - TF_B_ASCII];
        tw = title.n ? tf_width(title.p, title.n) : 0;
        inner = o->width ? o->width - 2 : content + 2 * o->pad;
        if (!o->width && title.n && tw + 3 > inner && tw + 3 <= TF_WIDTH_MAX)
            inner = tw + 3;
        tf_edge(out, b->tl, b->h, b->tr, inner, title.p, title.n);
        for (i = 0; !rc && i < l.n; i++) {
            const char* line = l.text.p + l.v[i].off;
            uint32_t lw = tf_width(line, l.v[i].len), room = inner - 2 * o->pad, pad, pl = 0;
            size_t k = l.v[i].len;
            const char* ell = "";
            if (lw > room) {
                k = tf_cut(line, k, room - 1, &lw);
                ell = o->border == TF_B_ASCII ? "." : "…";
                lw++;
            }
            pad = room - lw;
            if (o->align == TF_RIGHT)
                pl = pad;
            else if (o->align == TF_CENTER)
                pl = pad / 2;
            dyn_sb_puts(out, b->v);
            tf_spaces(out, o->pad + pl);
            dyn_sb_put(out, line, k);
            dyn_sb_puts(out, ell);
            tf_spaces(out, pad - pl + o->pad);
            dyn_sb_puts(out, b->v);
            dyn_sb_putc(out, '\n');
            rc = tf_ok(out);
        }
        if (!rc) {
            tf_edge(out, b->bl, b->h, b->br, inner, NULL, 0);
            rc = tf_ok(out);
        }
    }
    dyn_sb_free(&l.text);
    dyn_sb_free(&title);
    free(l.v);
    return rc;
}

static const char* const tf_guides[3][4] = {
    { "├── ", "└── ", "│   ", "    " },
    { "├── ", "╰── ", "│   ", "    " },
    { "|-- ", "`-- ", "|   ", "    " },
};

typedef struct {
    const tf_tree_t* t;
    dyn_sb_t text, prefix;
    tf_segs_t segs;
    uint8_t* last;
    uint32_t number[TF_DEPTH_MAX + 1];
    size_t work;
} tf_tw_t;

static void tf_prefix(tf_tw_t* w, const uint8_t* anc, unsigned depth, int own)
{
    const char* const* g = tf_guides[w->t->guide];
    unsigned d;
    w->prefix.n = 0;
    for (d = 1; d < depth; d++)
        dyn_sb_puts(&w->prefix, anc[d] ? g[3] : g[2]);
    if (depth)
        dyn_sb_puts(&w->prefix, own >= 0 ? g[own] : anc[depth] ? g[3]
                                                               : g[2]);
}

static int tf_node(tf_tw_t* w, size_t i, uint8_t* anc)
{
    const tf_tree_t* t = w->t;
    const tf_node_t* nd = &t->nodes[i];
    const char* s;
    size_t at = w->text.n, l, n;
    unsigned depth = nd->depth;
    uint32_t gutter, room;
    char num[24];
    int rc = tf_clean(&w->text, t->text + nd->off, nd->n);
    if (rc)
        return rc;
    n = w->text.n - at;
    s = w->text.p ? w->text.p + at : "";
    anc[depth] = w->last[i];
    gutter = depth * (t->a11y ? 2u : 4u);
    if (t->a11y) {
        (void)snprintf(num, sizeof num, "%u. ", ++w->number[depth]);
        if (depth < TF_DEPTH_MAX)
            w->number[depth + 1] = 0;
        gutter += (uint32_t)strlen(num);
    }
    room = !t->width ? UINT32_MAX : t->width > gutter ? t->width - gutter : 1;
    w->segs.n = 0;
    rc = tf_split(&w->segs, s, n, room, t->wrap);
    for (l = 0; !rc && l < w->segs.n; l++) {
        const tf_seg_t* g = &w->segs.v[l];
        const char* seg = s + g->off;
        size_t k = g->len;
        const char* ell = "";
        char sgr[128];
        ptrdiff_t m = 0;
        if (g->w > room) {
            int plain = t->guide == TF_G_ASCII || t->a11y;
            uint32_t ellw = plain ? (room < 3 ? room : 3) : 1;
            ell = plain ? &"..."[3 - ellw] : "…";
            k = tf_cut(seg, k, room - ellw, NULL);
        }
        if (t->a11y) {
            tf_spaces(w->t->out, depth * 2);
            if (!l)
                dyn_sb_puts(w->t->out, num);
            else
                tf_spaces(w->t->out, strlen(num));
        } else {
            tf_prefix(w, anc, depth, l ? -1 : w->last[i]);
            dyn_sb_put(t->out, w->prefix.p, w->prefix.n);
        }
        if (!t->a11y && t->profile.depth != ANSI_DEPTH_NONE && nd->style >= 0 && (k || *ell)) {
            m = ansi_sgr(sgr, sizeof sgr, &t->styles[nd->style], t->profile);
            if (m > 0 && (size_t)m <= sizeof sgr)
                dyn_sb_put(t->out, sgr, (size_t)m);
            else
                m = 0;
        }
        dyn_sb_put(t->out, seg, k);
        dyn_sb_puts(t->out, ell);
        if (m) {
            m = ansi_sgr_reset(sgr, sizeof sgr);
            if (m > 0 && (size_t)m <= sizeof sgr)
                dyn_sb_put(t->out, sgr, (size_t)m);
        }
        dyn_sb_putc(t->out, '\n');
        rc = w->prefix.oom ? TF_E_NOMEM : tf_ok(t->out);
    }
    w->text.n = at;
    return rc;
}

int tf_tree(const tf_tree_t* t)
{
    tf_tw_t* w;
    uint8_t seen[TF_DEPTH_MAX + 2], anc[TF_DEPTH_MAX + 2];
    size_t i;
    int rc = 0;
    if (t->n > TF_NODES_MAX || t->guide > TF_G_ASCII || t->width > TF_WIDTH_MAX)
        return TF_E_BIG;
    for (i = 0; i < t->n; i++)
        if (t->nodes[i].depth > TF_DEPTH_MAX || (i == 0 ? t->nodes[i].depth : t->nodes[i].depth > t->nodes[i - 1].depth + 1u))
            return TF_E_INVAL;
    w = (tf_tw_t*)calloc(1, sizeof *w);
    if (!w)
        return TF_E_NOMEM;
    w->t = t;
    w->last = (uint8_t*)malloc(t->n ? t->n : 1);
    if (!w->last) {
        free(w);
        return TF_E_NOMEM;
    }
    memset(seen, 0, sizeof seen);
    for (i = t->n; i-- > 0;) {
        unsigned d = t->nodes[i].depth;
        w->last[i] = !seen[d];
        seen[d] = 1;
        memset(seen + d + 1, 0, sizeof seen - d - 1);
    }
    memset(anc, 0, sizeof anc);
    w->segs.poll = &t->poll;
    for (i = 0; !rc && i < t->n; i++) {
        rc = tf_tick(&t->poll, &w->work, (size_t)t->nodes[i].n + 64);
        if (!rc)
            rc = tf_node(w, i, anc);
    }
    dyn_sb_free(&w->text);
    dyn_sb_free(&w->prefix);
    free(w->segs.v);
    free(w->last);
    free(w);
    return rc;
}
