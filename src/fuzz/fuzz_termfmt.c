#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-termfmt.h"
#include "dyn-unicode-width.h"

#define NC 6
#define NR 6
#define NCELL ((NR + 1) * NC)
#define ARENA 8192

typedef struct {
    const uint8_t* p;
    size_t n, pos;
} src_t;

static uint32_t take(src_t* s, uint32_t n)
{
    uint32_t v = s->pos < s->n ? s->p[s->pos++] : 0;
    if (n > 256 && s->pos < s->n)
        v = v << 8 | s->p[s->pos++];
    return n ? v % n : 0;
}

static void die(const char* why)
{
    fprintf(stderr, "oracle: %s\n", why);
    abort();
}

static const char* const TOK[] = { "a", "b", "q", " ", " ", " ", "\n", "é", "e\xcc\x81", "日", "本", "🎉", "x", ".", "0", "👨\xe2\x80\x8d👩" };
#define NTOK 16

static uint64_t width_of(const char* s, size_t n)
{
    uw_opts o = uw_opts_default();
    uint64_t c = 0;
    if (uw_width(&o, (const uint8_t*)s, n, &c))
        die("uw_width");
    return c;
}

static size_t strip_sgr(const char* s, size_t n, char* out)
{
    size_t i, w = 0;
    for (i = 0; i < n; i++) {
        if (s[i] == 0x1b) {
            if (i + 1 >= n || s[i + 1] != '[')
                die("a non-SGR escape");
            for (i += 2; i < n && (s[i] == ';' || s[i] == ':' || (s[i] >= '0' && s[i] <= '9')); i++)
                ;
            if (i >= n || s[i] != 'm')
                die("an unterminated or non-m sequence");
            continue;
        }
        out[w++] = s[i];
    }
    return w;
}

static size_t squeeze(const char* s, size_t n, char* out, size_t w)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] != ' ' && s[i] != '\n')
            out[w++] = s[i];
    return w;
}

static void naive_fit(uint32_t* w, const uint32_t* f, size_t n, uint64_t avail)
{
    for (;;) {
        uint64_t sum = 0;
        size_t j, best = n;
        for (j = 0; j < n; j++)
            sum += w[j];
        if (sum <= avail)
            return;
        for (j = 0; j < n; j++)
            if (w[j] > f[j] && (best == n || w[j] >= w[best]))
                best = j;
        if (best == n)
            return;
        w[best]--;
    }
}

static void fit_case(src_t* s)
{
    uint32_t w[8], f[8], a[8], b[8];
    size_t j, n = 1 + take(s, 8);
    uint64_t avail;
    for (j = 0; j < n; j++) {
        w[j] = take(s, 400);
        f[j] = take(s, w[j] + 1);
    }
    avail = take(s, 1500);
    memcpy(a, w, n * sizeof *w);
    memcpy(b, w, n * sizeof *w);
    tf_fit(a, f, n, avail);
    naive_fit(b, f, n, avail);
    if (memcmp(a, b, n * sizeof *a))
        die("tf_fit differs from the one-column-at-a-time model");
}

static void gen_table(src_t* s)
{
    static char arena[ARENA];
    static tf_cell_t cells[NCELL];
    tf_col_t cols[NC];
    ansi_style_t styles[2];
    tf_table_t t;
    dyn_sb_t out, again;
    uint32_t w[NC], f[NC];
    size_t nc = 1 + take(s, NC), nr = take(s, NR + 1), head = take(s, 2), i, j, at = 0, expect_w = 0;
    char *plain, *got, *want;
    int rc, styled;
    for (i = 0; i < (nr + head) * nc; i++) {
        uint32_t k = take(s, 8) == 0 ? take(s, 60) : take(s, 8);
        cells[i].off = at;
        while (k-- && at + 16 < ARENA) {
            const char* tk = TOK[take(s, NTOK)];
            memcpy(arena + at, tk, strlen(tk));
            at += strlen(tk);
        }
        cells[i].n = (uint32_t)(at - cells[i].off);
        cells[i].style = take(s, 5) == 0 ? (int32_t)take(s, 2) : -1;
    }
    memset(styles, 0, sizeof styles);
    styles[0].attrs = ANSI_BOLD;
    styles[1].fg.kind = 2;
    styles[1].fg.a = 7;
    memset(cols, 0, sizeof cols);
    for (j = 0; j < nc; j++) {
        cols[j].style = take(s, 5) == 0 ? 1 : -1;
        cols[j].align = (uint8_t)take(s, 3);
        if (take(s, 5) == 0)
            cols[j].width = 1 + take(s, 12);
        if (take(s, 5) == 0)
            cols[j].min = 1 + take(s, 8);
        if (take(s, 5) == 0)
            cols[j].max = cols[j].min + 1 + take(s, 8);
    }
    memset(&t, 0, sizeof t);
    t.text = arena;
    t.head = head ? cells : NULL;
    t.cells = cells + head * nc;
    t.cols = cols;
    t.styles = styles;
    t.nrows = nr;
    t.ncols = nc;
    t.head_style = take(s, 3) == 0 ? 0 : -1;
    t.width = take(s, 2) ? 1 + take(s, 90) : 0;
    t.border = (uint8_t)take(s, 7);
    t.row_sep = (uint8_t)take(s, 2);
    t.wrap = (uint8_t)take(s, 2);
    t.a11y = (uint8_t)(take(s, 8) == 0);
    t.profile.depth = take(s, 2) ? ANSI_DEPTH_TRUE : ANSI_DEPTH_NONE;
    t.profile.caps = ANSI_CAP_MODERN;
    styled = t.profile.depth != ANSI_DEPTH_NONE && !t.a11y;
    dyn_sb_init(&out);
    dyn_sb_init(&again);
    rc = tf_table(&t, &out);
    if (rc)
        die("tf_table failed on a small table");
    if (tf_table(&t, &again) || again.n != out.n || (out.n && memcmp(again.p, out.p, out.n)))
        die("not deterministic");
    plain = (char*)malloc(out.n + 1);
    got = (char*)malloc(out.n + 1);
    want = (char*)malloc(ARENA);
    if (!plain || !got || !want)
        die("oom");
    if (!styled && out.n && memchr(out.p, 0x1b, out.n))
        die("an escape without styles");
    {
        size_t pn = strip_sgr(out.p, out.n, plain);
        if (styled) {
            tf_table_t u = t;
            u.profile.depth = ANSI_DEPTH_NONE;
            again.n = 0;
            if (tf_table(&u, &again) || again.n != pn || (pn && memcmp(again.p, plain, pn)))
                die("strip(styled) differs from plain");
        }
        for (i = 0; i < pn; i++)
            if ((uint8_t)plain[i] < 0x20 && plain[i] != '\n')
                die("a control byte in the output");
        if (!t.a11y) {
            for (j = 0; j < nc; j++) {
                uint32_t nat = 0, g = 0, fl;
                for (i = 0; i < nr + head; i++) {
                    const tf_cell_t* c = &cells[i * nc + j];
                    size_t p = 0, k = 0;
                    for (;;) {
                        uint64_t lw;
                        for (k = p; k < c->n && arena[c->off + k] != '\n'; k++)
                            ;
                        lw = width_of(arena + c->off + p, k - p);
                        if (lw > nat)
                            nat = (uint32_t)lw;
                        if (k >= c->n)
                            break;
                        p = k + 1;
                    }
                    for (p = 0; p < c->n;) {
                        uw_opts o = uw_opts_default();
                        uint32_t cw;
                        size_t e = uw_next(&o, (const uint8_t*)arena + c->off, c->n, p, &cw);
                        if (cw != UW_W_NL && cw > g)
                            g = cw;
                        p = e;
                    }
                }
                fl = g ? g : 1;
                w[j] = nat;
                if (cols[j].width)
                    w[j] = cols[j].width;
                else {
                    if (cols[j].max && w[j] > cols[j].max)
                        w[j] = cols[j].max;
                    if (w[j] < cols[j].min)
                        w[j] = cols[j].min;
                }
                if (cols[j].min > fl)
                    fl = cols[j].min;
                f[j] = cols[j].width || fl > w[j] ? w[j] : fl;
            }
            if (t.width) {
                uint64_t over = t.border >= TF_B_ASCII ? nc * 3 + 1 : (nc - 1) * 2;
                naive_fit(w, f, nc, t.width > over ? t.width - over : 0);
            }
            for (j = 0; j < nc; j++)
                expect_w += w[j];
        }
        if (t.border >= TF_B_ASCII && !t.a11y) {
            size_t p = 0, k, gn = 0, wn = 0, col;
            const char* bar = t.border == TF_B_ASCII ? "|" : t.border == TF_B_HEAVY ? "┃" : t.border == TF_B_DOUBLE ? "║"
                                                                                                                     : "│";
            size_t bl = strlen(bar);
            expect_w += nc * 3 + 1;
            for (; p < pn; p = k + 1) {
                for (k = p; k < pn && plain[k] != '\n'; k++)
                    ;
                if (width_of(plain + p, k - p) != expect_w)
                    die("a bordered line has the wrong width");
            }
            for (col = 0; col < nc; col++) {
                int cut = 0;
                gn = wn = 0;
                for (i = 0; i < nr + head; i++) {
                    const tf_cell_t* c = &cells[i * nc + col];
                    wn = squeeze(arena + c->off, c->n, want, wn);
                    for (p = 0; p < c->n;) {
                        uw_opts o = uw_opts_default();
                        uint32_t cw;
                        size_t e = uw_next(&o, (const uint8_t*)arena + c->off, c->n, p, &cw);
                        if (cw != UW_W_NL && cw > w[col])
                            cut = 1;
                        p = e;
                    }
                    for (p = 0; !t.wrap && p < c->n; p = k + 1) {
                        for (k = p; k < c->n && arena[c->off + k] != '\n'; k++)
                            ;
                        if (width_of(arena + c->off + p, k - p) > w[col])
                            cut = 1;
                    }
                }
                if (cut || !w[col])
                    continue;
                for (p = 0; p < pn; p = k + 1) {
                    size_t q, idx = 0, from = 0;
                    for (k = p; k < pn && plain[k] != '\n'; k++)
                        ;
                    if (k - p < bl || memcmp(plain + p, bar, bl))
                        continue;
                    for (q = p + bl; q + bl <= k; q++)
                        if (!memcmp(plain + q, bar, bl)) {
                            if (idx == col) {
                                size_t m;
                                for (m = (from ? from : p + bl); m < q; m++)
                                    if (plain[m] != ' ')
                                        got[gn++] = plain[m];
                            }
                            idx++;
                            from = q + bl;
                            q += bl - 1;
                        }
                }
                if (gn != wn || memcmp(got, want, wn))
                    die("wrapping lost or reordered cell content");
            }
        } else if (!t.a11y && t.border == TF_B_SIMPLE && pn) {
            size_t p, k;
            for (p = 0; p < pn; p = k + 1) {
                for (k = p; k < pn && plain[k] != '\n'; k++)
                    ;
                if (width_of(plain + p, k - p) > expect_w + (nc - 1) * 2)
                    die("a simple line is wider than the columns");
            }
        }
    }
    free(plain);
    free(got);
    free(want);
    dyn_sb_free(&out);
    dyn_sb_free(&again);
}

static void hostile_case(src_t* s)
{
    static char arena[ARENA];
    tf_cell_t cells[4];
    tf_col_t cols[2];
    tf_table_t t;
    dyn_sb_t out;
    size_t i, at = 0, n, p;
    for (i = 0; i < 4; i++) {
        uint32_t k = take(s, 200);
        cells[i].off = at;
        while (k-- && at < ARENA)
            arena[at++] = (char)take(s, 256);
        cells[i].n = (uint32_t)(at - cells[i].off);
        cells[i].style = -1;
    }
    memset(cols, 0, sizeof cols);
    cols[0].style = cols[1].style = -1;
    memset(&t, 0, sizeof t);
    t.text = arena;
    t.cells = cells;
    t.cols = cols;
    t.nrows = 2;
    t.ncols = 2;
    t.head_style = -1;
    t.width = take(s, 60);
    t.border = (uint8_t)take(s, 7);
    t.wrap = (uint8_t)take(s, 2);
    t.a11y = (uint8_t)take(s, 2);
    dyn_sb_init(&out);
    if (tf_table(&t, &out))
        die("hostile bytes made tf_table fail");
    for (i = 0; i < out.n;) {
        uint32_t cp = uw_decode((const uint8_t*)out.p + i, out.n - i, &n);
        if (cp != '\n' && (cp < 0x20 || (cp >= 0x7f && cp < 0xa0)))
            die("a control code point reached the output");
        if (cp == 0xfffd && (n != 3 || (uint8_t)out.p[i] != 0xef))
            die("the output is not valid UTF-8");
        i += n;
    }
    dyn_sb_free(&out);
    p = take(s, 2);
    dyn_sb_init(&out);
    if (tf_line_clean(&out, arena, p ? at : at / 2))
        die("tf_line_clean");
    for (i = 0; i < out.n; i++)
        if ((uint8_t)out.p[i] < 0x20 || out.p[i] == 0x7f)
            die("a control byte survived tf_line_clean");
    dyn_sb_free(&out);
}

typedef struct {
    dyn_sb_t text;
    size_t end[2048];
    size_t n;
} lines_t;

static int keep_line(void* ud, const char* s, size_t n)
{
    lines_t* l = (lines_t*)ud;
    if (l->n >= 2048)
        return TF_E_BIG;
    dyn_sb_put(&l->text, s, n);
    l->end[l->n++] = l->text.n;
    return 0;
}

static uint64_t ragged(const lines_t* l, uint32_t width)
{
    uint64_t c = 0;
    size_t i, at = 0;
    for (i = 0; i + 1 < l->n; i++) {
        uint64_t w = width_of(l->text.p ? l->text.p + at : "", l->end[i] - at);
        if (w < width)
            c += (width - w) * (width - w);
        at = l->end[i];
    }
    return c;
}

static size_t gen_text(src_t* s, char* out, size_t cap, uint32_t max)
{
    uint32_t k = take(s, max);
    size_t at = 0;
    while (k-- && at + 16 < cap) {
        const char* tk = TOK[take(s, NTOK)];
        memcpy(out + at, tk, strlen(tk));
        at += strlen(tk);
    }
    return at;
}

static void wrap_case(src_t* s)
{
    static char text[ARENA], a[4 * ARENA], b[ARENA];
    static lines_t l, g;
    tf_wrap_t o;
    size_t n = gen_text(s, text, ARENA, 300), i, at, an = 0, bn;
    uint32_t widest = 0;
    memset(&o, 0, sizeof o);
    o.width = 1 + take(s, 40);
    o.align = (uint8_t)take(s, 4);
    o.optimal = (uint8_t)take(s, 2);
    o.hard = (uint8_t)take(s, 2);
    o.indent = take(s, 4) == 0 ? take(s, 6) : 0;
    o.hang = take(s, 4) == 0 ? take(s, 6) : o.indent;
    l.n = 0;
    l.text.n = 0;
    if (tf_wrap(text, n, &o, keep_line, &l))
        die("tf_wrap failed");
    for (i = 0; i < n;) {
        uw_opts u = uw_opts_default();
        uint32_t w;
        i = uw_next(&u, (const uint8_t*)text, n, i, &w);
        if (w != UW_W_NL && w > widest)
            widest = w;
    }
    for (i = 0, at = 0; i < l.n; i++) {
        const char* p = l.text.p ? l.text.p + at : "";
        size_t len = l.end[i] - at;
        uint64_t w = width_of(p, len), in = o.indent > o.hang ? o.indent : o.hang;
        uint64_t limit = o.width > in + widest ? o.width : in + widest;
        if (memchr(p, '\n', len))
            die("a newline inside a line");
        if (o.hard && w > limit)
            die("a wrapped line is too wide");
        an = squeeze(p, len, a, an);
        at = l.end[i];
    }
    bn = squeeze(text, n, b, 0);
    if (an != bn || memcmp(a, b, an))
        die("wrap lost or reordered content");
    if (o.optimal && !o.align && !o.indent && !o.hang && o.width > 24 && !memchr(text, '\n', n)) {
        size_t p, run = 0, longest = 0;
        for (p = 0; p < n; p++) {
            run = text[p] == ' ' ? 0 : run + 1;
            longest = run > longest ? run : longest;
        }
        if (longest <= 16) {
            tf_wrap_t q = o;
            char flat[ARENA];
            size_t fn = 0;
            for (p = 0; p < n; p++)
                if (text[p] != ' ' || (fn && flat[fn - 1] != ' '))
                    flat[fn++] = text[p];
            q.optimal = 0;
            g.n = 0;
            g.text.n = 0;
            l.n = 0;
            l.text.n = 0;
            if (tf_wrap(flat, fn, &q, keep_line, &g) || tf_wrap(flat, fn, &o, keep_line, &l))
                die("tf_wrap failed");
            if (ragged(&l, o.width) > ragged(&g, o.width))
                die("optimal is more ragged than greedy");
        }
    }
}

static void box_case(src_t* s)
{
    static char text[ARENA], title[256];
    tf_boxed_t o;
    dyn_sb_t out;
    size_t n = gen_text(s, text, ARENA, 200), tn = gen_text(s, title, sizeof title, 20), p, k;
    uint64_t want = 0;
    int rc;
    memset(&o, 0, sizeof o);
    o.border = (uint8_t)(TF_B_ASCII + take(s, 5));
    o.align = (uint8_t)take(s, 3);
    o.pad = take(s, 4);
    o.width = take(s, 2) ? 2 * o.pad + 4 + take(s, 40) : 0;
    o.title = take(s, 2) ? title : NULL;
    o.tn = o.title ? tn : 0;
    dyn_sb_init(&out);
    rc = tf_box(text, n, &o, &out);
    if (rc)
        die("tf_box failed");
    for (p = 0; p < out.n; p = k + 1) {
        uint64_t w;
        for (k = p; k < out.n && out.p[k] != '\n'; k++)
            ;
        w = width_of(out.p + p, k - p);
        if (!want)
            want = o.width ? o.width : w;
        if (w != want)
            die("a box line has the wrong width");
    }
    dyn_sb_free(&out);
}

static void tree_case(src_t* s)
{
    static char text[ARENA];
    tf_node_t nodes[64];
    tf_tree_t t;
    dyn_sb_t out;
    size_t n = 1 + take(s, 64), i, at = 0, lines = 0, expected = 0;
    unsigned depth = 0;
    memset(&t, 0, sizeof t);
    for (i = 0; i < n; i++) {
        size_t k = gen_text(s, text + at, ARENA - at, 12), j;
        nodes[i].off = at;
        nodes[i].n = (uint32_t)k;
        nodes[i].style = -1;
        if (i)
            depth = take(s, depth + 2);
        nodes[i].depth = (uint16_t)depth;
        expected++;
        for (j = 0; j < k; j++)
            expected += text[at + j] == '\n';
        at += k;
    }
    dyn_sb_init(&out);
    t.text = text;
    t.nodes = nodes;
    t.n = n;
    t.guide = (uint8_t)take(s, 3);
    t.a11y = (uint8_t)take(s, 2);
    t.wrap = (uint8_t)take(s, 2);
    t.width = take(s, 2) ? 1 + take(s, 60) : 0;
    t.out = &out;
    if (tf_tree(&t))
        die("tf_tree failed");
    for (i = 0; i < out.n; i++)
        lines += out.p[i] == '\n';
    if (lines < expected || ((!t.width || !t.wrap) && lines != expected))
        die("tree line count");
    dyn_sb_free(&out);
}

typedef struct {
    char buf[512];
    size_t n;
} exp_t;

static void bar_text(exp_t* e, double v, double total, uint64_t el_ms, uint32_t cells, int a11y)
{
    int pct = v >= total ? 100 : (int)(v * 100.0 / total);
    if (a11y) {
        e->n = (size_t)snprintf(e->buf, sizeof e->buf, "L: %d%% (%g/%g)", pct, v, total);
        return;
    }
    {
        uint32_t filled = v >= total ? cells : (uint32_t)(v / total * cells), i;
        char eta[32] = "?";
        memcpy(e->buf, "L [", 3);
        e->n = 3;
        for (i = 0; i < cells; i++)
            e->buf[e->n++] = i < filled ? '#' : '-';
        if (v > 0)
            snprintf(eta, sizeof eta, "%llds", (long long)((double)el_ms / 1000.0 * (total - v) / v));
        {
            char tail[96];
            int tn = snprintf(tail, sizeof tail, "] %d%% %g/%g ETA %s", pct, v, total, eta);
            if (tn < 0 || (size_t)tn >= sizeof tail || e->n + (size_t)tn >= sizeof e->buf)
                die("model line too long");
            memcpy(e->buf + e->n, tail, (size_t)tn);
            e->n += (size_t)tn;
        }
    }
}

static void expect(const dyn_sb_t* out, const char* pre, const exp_t* e, const char* post, int emit)
{
    char want[600];
    size_t n = 0;
    if (emit)
        n = (size_t)snprintf(want, sizeof want, "%s%.*s%s", pre, (int)e->n, e->buf, post);
    if (out->n != n || (n && memcmp(out->p, want, n)))
        die("a progress line differs from the model");
}

static void live_case(src_t* s)
{
    tf_progress_t p;
    exp_t line, last;
    uint64_t now = take(s, 100000), t0 = now, last_emit = now;
    uint32_t interval = take(s, 5000), total = 1 + take(s, 40), cells = 1 + take(s, 30), steps = take(s, 20), i;
    int a11y = (int)take(s, 2), done = 0, started = 0;
    memset(&p, 0, sizeof p);
    p.total = total;
    p.cells = cells;
    p.interval = interval;
    p.mode = (uint8_t)(a11y ? TF_MODE_A11Y : TF_MODE_TEXT);
    if (tf_progress_init(&p, "L", 1, now))
        die("init");
    last.n = 0;
    for (i = 0; i < steps; i++) {
        dyn_sb_t out;
        uint32_t v = take(s, total + 1);
        int rc, final = v >= total, differs;
        now += take(s, 3000);
        dyn_sb_init(&out);
        rc = tf_progress_update(&p, v, now, &out);
        if (done) {
            if (rc != TF_E_INVAL || out.n)
                die("update after finish");
            dyn_sb_free(&out);
            continue;
        }
        if (rc)
            die("update failed");
        bar_text(&line, v, total, now - t0, cells, a11y);
        differs = !started || line.n != last.n || memcmp(line.buf, last.buf, line.n);
        if (a11y) {
            int due = !started || final || now - last_emit >= interval;
            expect(&out, "", &line, "\n", due && differs);
            if (due && differs) {
                last = line;
                last_emit = now;
            }
        } else {
            if (differs) {
                expect(&out, "\r", &line, final ? "\033[K\n" : "\033[K", 1);
                last = line;
            } else if (final) {
                if (out.n != 1 || out.p[0] != '\n')
                    die("final newline");
            } else if (out.n)
                die("unchanged line redrawn");
        }
        started = 1;
        done = final;
        dyn_sb_free(&out);
    }
    {
        tf_status_t st;
        dyn_sb_t out;
        char prev[64] = "";
        int written = 0;
        memset(&st, 0, sizeof st);
        st.mode = TF_MODE_TEXT;
        for (i = 0; i < 8; i++) {
            char txt[64];
            size_t k = take(s, 4), tn;
            tn = (size_t)snprintf(txt, sizeof txt, "s%zu", k);
            dyn_sb_init(&out);
            if (tf_status_set(&st, txt, tn, now, &out))
                die("status set");
            if (!!out.n != (!written || strcmp(prev, txt)))
                die("status redraws exactly on change");
            memcpy(prev, txt, tn + 1);
            written = 1;
            dyn_sb_free(&out);
        }
        tf_status_free(&st);
    }
    tf_progress_free(&p);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    src_t s;
    if (size < 2 || size > 8192)
        return 0;
    s.p = data + 1;
    s.n = size - 1;
    s.pos = 0;
    switch (data[0] % 7) {
    case 0:
    case 1:
        gen_table(&s);
        break;
    case 2:
        hostile_case(&s);
        break;
    case 4:
        wrap_case(&s);
        break;
    case 5:
        box_case(&s);
        break;
    case 6:
        tree_case(&s);
        break;
    default:
        fit_case(&s);
        live_case(&s);
        break;
    }
    return 0;
}
