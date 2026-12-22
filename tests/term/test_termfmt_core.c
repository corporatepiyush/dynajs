/*
 * test_termfmt_core.c -- core/termfmt with failing allocations and limit edges: every allocation of table, progress, spinner and status calls is
 * refused once and must yield TF_E_NOMEM (or the same output when the refusal is absorbed), plus the TF_E_BIG and TF_E_INVAL boundaries,
 * native done, and the a11y status hold-back. The sources are included so malloc, calloc and realloc can be hooked.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long t_fail, t_count;
static void* t_malloc(size_t n) { return ++t_count == t_fail ? NULL : malloc(n); }
static void* t_calloc(size_t a, size_t b) { return ++t_count == t_fail ? NULL : calloc(a, b); }
static void* t_realloc(void* p, size_t n) { return ++t_count == t_fail ? NULL : realloc(p, n); }

#define malloc(n) t_malloc(n)
#define calloc(a, b) t_calloc(a, b)
#define realloc(p, n) t_realloc(p, n)
#include "../../src/core/termfmt/tf-block.c"
#include "../../src/core/termfmt/tf-live.c"
#include "../../src/core/termfmt/tf-table.c"
#include "../../src/core/termfmt/tf-text.c"
#undef malloc
#undef calloc
#undef realloc

static int fails;
#define CHECK(c, m)                \
    do {                           \
        if (!(c)) {                \
            fails++;               \
            printf("FAIL %s\n", m); \
        }                          \
    } while (0)

static const char arena[] = "alpha beta gamma delta\n\tz\x1b[1m\xe6\x97\xa5\xe6\x9c\xac y";

static int table_once(dyn_sb_t* out, int wrap, int border, int a11y)
{
    tf_cell_t head[2] = { { 0, 5, -1 }, { 6, 4, 0 } };
    tf_cell_t cells[4] = { { 0, 22, -1 }, { 23, 4, 0 }, { 28, 8, -1 }, { 0, 0, -1 } };
    tf_col_t cols[2];
    ansi_style_t st;
    tf_table_t t;
    memset(cols, 0, sizeof cols);
    memset(&st, 0, sizeof st);
    memset(&t, 0, sizeof t);
    cols[0].style = cols[1].style = -1;
    st.attrs = ANSI_BOLD;
    t.text = arena;
    t.head = head;
    t.cells = cells;
    t.cols = cols;
    t.styles = &st;
    t.nrows = 2;
    t.ncols = 2;
    t.head_style = 0;
    t.width = 14;
    t.border = (uint8_t)border;
    t.wrap = (uint8_t)wrap;
    t.a11y = (uint8_t)a11y;
    t.profile.depth = ANSI_DEPTH_TRUE;
    return tf_table(&t, out);
}

static int live_once(dyn_sb_t* out)
{
    tf_progress_t p;
    tf_spin_t s;
    tf_status_t st;
    int rc;
    memset(&p, 0, sizeof p);
    memset(&s, 0, sizeof s);
    memset(&st, 0, sizeof st);
    p.total = 10;
    p.cells = 8;
    p.mode = TF_MODE_TEXT;
    rc = tf_progress_init(&p, "l\xc3\xa9\x1b", 4, 0);
    if (!rc)
        rc = tf_progress_update(&p, 3, 1000, out);
    if (!rc)
        rc = tf_progress_done(&p, 2000, out);
    tf_progress_free(&p);
    if (!rc)
        rc = tf_spin_init(&s, "t\xc3\xa9", 3);
    if (!rc)
        rc = tf_spin_start(&s, 0, out);
    if (!rc)
        rc = tf_spin_tick(&s, 1, out);
    if (!rc)
        rc = tf_spin_stop(&s, "d\xc3\xa9", 3, out);
    tf_spin_free(&s);
    st.mode = TF_MODE_A11Y;
    st.interval = 100;
    st.width = 4;
    if (!rc)
        rc = tf_status_set(&st, "one\xc3\xa9", 5, 0, out);
    if (!rc)
        rc = tf_status_set(&st, "tw\xc3\xb6", 4, 1, out);
    if (!rc)
        rc = tf_status_done(&st, NULL, 0, out);
    tf_status_free(&st);
    return rc;
}

static void sweep(const char* name, int (*fn)(dyn_sb_t*, int), int arg)
{
    dyn_sb_t good, out;
    long n, total;
    int rc;
    dyn_sb_init(&good);
    t_fail = 0;
    t_count = 0;
    rc = fn(&good, arg);
    CHECK(rc == 0 && good.n, name);
    total = t_count;
    for (n = 1; n <= total; n++) {
        dyn_sb_init(&out);
        t_count = 0;
        t_fail = n;
        rc = fn(&out, arg);
        t_fail = 0;
        CHECK(rc == TF_E_NOMEM || (rc == 0 && out.n == good.n && !memcmp(out.p, good.p, out.n)), name);
        dyn_sb_free(&out);
    }
    printf("  %s: %ld allocations refused one at a time\n", name, total);
    dyn_sb_free(&good);
}

static int table_wrap(dyn_sb_t* o, int border) { return table_once(o, 1, border, 0); }
static int table_cut(dyn_sb_t* o, int border) { return table_once(o, 0, border, 0); }
static int table_a11y(dyn_sb_t* o, int border) { return table_once(o, 1, border, 1); }
static int live_run(dyn_sb_t* o, int unused)
{
    (void)unused;
    return live_once(o);
}

static const char prose[] = "alpha beta gamma delta epsilon zeta eta theta supercalifragilisticexpialidocious\n\n\xe6\x97\xa5\xe6\x9c\xac iota\x1b[2J";

static int count_line(void* ud, const char* s, size_t n)
{
    dyn_sb_t* o = (dyn_sb_t*)ud;
    dyn_sb_put(o, s, n);
    dyn_sb_putc(o, '\n');
    return o->oom ? TF_E_NOMEM : 0;
}

static int wrap_once(dyn_sb_t* out, int optimal)
{
    tf_wrap_t o;
    memset(&o, 0, sizeof o);
    o.width = 13;
    o.optimal = (uint8_t)optimal;
    o.hard = 1;
    o.align = TF_JUSTIFY;
    o.indent = 2;
    return tf_wrap(prose, sizeof prose - 1, &o, count_line, out);
}

static int box_once(dyn_sb_t* out, int a11y)
{
    tf_boxed_t o;
    memset(&o, 0, sizeof o);
    o.title = "Title \x1b[1mT";
    o.tn = strlen(o.title);
    o.width = 17;
    o.pad = 1;
    o.border = TF_B_ROUNDED;
    o.a11y = (uint8_t)a11y;
    return tf_box(prose, sizeof prose - 1, &o, out);
}

static int tree_once(dyn_sb_t* out, int a11y)
{
    tf_node_t nodes[3] = { { 0, 22, -1, 0 }, { 23, 4, 0, 1 }, { 28, 8, -1, 2 } };
    ansi_style_t st;
    tf_tree_t t;
    memset(&st, 0, sizeof st);
    memset(&t, 0, sizeof t);
    st.attrs = ANSI_BOLD;
    t.text = arena;
    t.nodes = nodes;
    t.n = 3;
    t.styles = &st;
    t.profile.depth = ANSI_DEPTH_TRUE;
    t.width = 12;
    t.wrap = 1;
    t.a11y = (uint8_t)a11y;
    t.out = out;
    return tf_tree(&t);
}

static void block_limits(void)
{
    tf_wrap_t w;
    tf_boxed_t b;
    tf_tree_t t;
    tf_node_t nodes[2] = { { 0, 0, -1, 0 }, { 0, 0, -1, 2 } };
    dyn_sb_t out;
    char* big;
    size_t i, n = 2 * (TF_OPT_WORDS + 1);
    memset(&w, 0, sizeof w);
    memset(&b, 0, sizeof b);
    memset(&t, 0, sizeof t);
    dyn_sb_init(&out);
    CHECK(tf_wrap("a", 1, &w, count_line, &out) == TF_E_INVAL, "wrap width 0");
    w.width = TF_WIDTH_MAX + 1;
    CHECK(tf_wrap("a", 1, &w, count_line, &out) == TF_E_INVAL, "wrap width max+1");
    big = (char*)malloc(n);
    if (!big)
        exit(2);
    for (i = 0; i < n; i++)
        big[i] = i % 2 ? ' ' : 'a';
    w.width = 3;
    w.optimal = 1;
    w.hard = 1;
    CHECK(tf_wrap(big, n, &w, count_line, &out) == TF_E_BIG, "optimal words max+1");
    w.width = TF_WIDTH_MAX;
    CHECK(tf_wrap(big, 80000, &w, count_line, &out) == TF_E_BIG, "optimal line-fit budget");
    free(big);
    b.border = TF_B_ROUNDED;
    b.pad = 1;
    b.width = 4;
    CHECK(tf_box("a", 1, &b, &out) == TF_E_INVAL, "box without room");
    t.text = "";
    t.nodes = nodes;
    t.out = &out;
    t.n = 2;
    CHECK(tf_tree(&t) == TF_E_INVAL, "tree depth jumps by two");
    nodes[0].depth = 1;
    t.n = 1;
    CHECK(tf_tree(&t) == TF_E_INVAL, "tree root not at depth 0");
    t.n = TF_NODES_MAX + 1;
    CHECK(tf_tree(&t) == TF_E_BIG, "tree nodes max+1");
    dyn_sb_free(&out);
}

static void limits(void)
{
    tf_table_t t;
    dyn_sb_t out;
    tf_progress_t p;
    tf_col_t col;
    tf_cell_t cell = { 0, 0, -1 };
    uint32_t w = 5, f = 1;
    memset(&t, 0, sizeof t);
    memset(&col, 0, sizeof col);
    col.style = -1;
    t.text = "";
    t.cells = &cell;
    t.cols = &col;
    dyn_sb_init(&out);
    CHECK(tf_table(&t, &out) == 0 && !out.n, "no columns");
    t.ncols = TF_COLS_MAX + 1;
    CHECK(tf_table(&t, &out) == TF_E_BIG, "columns max+1");
    t.ncols = 2;
    t.nrows = TF_CELLS_MAX / 2 + 1;
    CHECK(tf_table(&t, &out) == TF_E_BIG, "cells max+1");
    t.ncols = 1;
    t.nrows = 0;
    t.border = TF_B_DOUBLE + 1;
    CHECK(tf_table(&t, &out) == TF_E_BIG, "unknown border");
    t.border = 0;
    t.width = TF_WIDTH_MAX + 1;
    CHECK(tf_table(&t, &out) == TF_E_BIG, "width max+1");
    tf_fit(&w, &f, 1, 0);
    CHECK(w == 1, "fit floors when nothing fits");
    tf_fit(&w, &f, 0, 0);
    memset(&p, 0, sizeof p);
    p.total = 0;
    CHECK(tf_progress_init(&p, "", 0, 0) == TF_E_INVAL, "total 0");
    p.total = 1;
    p.cells = TF_BAR_MAX + 1;
    CHECK(tf_progress_init(&p, "", 0, 0) == TF_E_INVAL, "cells max+1");
    p.cells = 1;
    p.mode = TF_MODE_NATIVE;
    CHECK(tf_progress_init(&p, "", 0, 0) == 0, "native init");
    CHECK(tf_progress_update(&p, 2, 0, &out) == TF_E_INVAL, "past total");
    CHECK(tf_progress_done(&p, 0, &out) == 0 && !out.n, "native done before any update");
    p.done = 0;
    CHECK(tf_progress_update(&p, 0.5, 0, &out) == 0 && tf_progress_done(&p, 0, &out) == 0, "native update then done");
    CHECK(out.n > 8 && strstr(out.p ? out.p : "", "9;4;1;50") != NULL, "native percent");
    CHECK(out.n > 11 && !memcmp(out.p + out.n - 11, "\x1b]9;4;0;0\x1b\\", 11), "native done removes the bar");
    dyn_sb_free(&out);
    tf_progress_free(&p);
}

int main(void)
{
    int border;
    for (border = TF_B_SIMPLE; border <= TF_B_DOUBLE; border += 3) {
        sweep("table wrap", table_wrap, border);
        sweep("table truncate", table_cut, border);
    }
    sweep("table a11y", table_a11y, TF_B_SIMPLE);
    sweep("live", live_run, 0);
    sweep("wrap greedy", wrap_once, 0);
    sweep("wrap optimal", wrap_once, 1);
    sweep("box", box_once, 0);
    sweep("box a11y", box_once, 1);
    sweep("tree", tree_once, 0);
    sweep("tree a11y", tree_once, 1);
    block_limits();
    limits();
    printf("test_termfmt_core: %d failures\n", fails);
    return fails != 0;
}
