/*
 * test_cellgrid_core.c -- src/core/cellgrid (dyn-cellgrid.h): cell buffer, layers, frame diff and the terminal model behind dyna:term grid.
 *
 * Sources: UAX #29 / #11 through core/unicode-width, xterm ctlseqs (CUP CUF CUB CHA CUD CNL EL ECH REP ICH DCH IL DL SU SD DECSTBM DECSC/DECRC
 * DECAWM deferred wrap, SGR 38/48/58 colon and semicolon forms), OSC 8 (egmontkob gist), synchronized output (contour vt-extensions,
 * mode 2026), grapheme clustering (mode 2027), ratatui Buffer::diff and the Charm v2 cell renderer for what a minimal diff must do.
 *
 * [golden]   put/fill/clip/wide/zero-width/control/invalid-UTF-8 cases with exact row text and cell widths.
 * [model]    random op sequences (put, fill, clear, clip) against an independent per-cell model (owner-cluster blanking written
 *            differently from the implementation); every cell compared, cg_check after every op.
 * [layers]   z order, transparent vs opaque, source rect, equal to a per-cell reference for ASCII layers, cg_check for any text.
 * [links]    interning, dedupe by content, scheme/id/length refusal, id 0, gc at CG_LINKS_MAX, a full table of live links refuses.
 * [bounds]   0x0, 0xN, Nx0, 65535x1, 1x65535, 65535x65535 and 2049x2048 refused, 2048x2048 accepted, positions +-CG_POS_MAX +-1, text max.
 * [render]   exact bytes: first frame, one cell, same-row gap fill, EL, ECH, REP, wide, link, sync, cursor, legacy padding, zero change = 0 bytes.
 * [replay]   THE SELF-CHECK: random frames diffed to bytes, replayed through vtparse+cg_vt in random chunks, must reproduce the frame
 *            (visual equality after the profile); also replay of an independent naive full-frame renderer; the same frames
 *            through a screen fed a full copy (no damage state) must give identical bytes (damage soundness); a size query
 *            or a short buffer changes nothing; a second render of the same frame is 0 bytes; cursor state follows the options;
 *            without mode 2027 the legacy-width model reproduces everything except clusters whose per-code-point width differs,
 *            and those show exactly their first legacy cell plus blanks.
 * [vt]       terminal model goldens and SGR round trip against core/ansi (ansi_sgr -> cg_vt -> style).
 * [alloc]    failing allocation n of every scenario: no crash, no leak (live count 0), objects stay valid.
 * Seeded property loops (tests/lib/dyn-fuzzkit.h): DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS multiplies every loop.
 * Mutants (each red in this program or its fuzz twin, one injected fault at a time):
 * MUTANTS: M1 cg-grid.c the continuation of an overwritten wide lead is not blanked; M2 cg-grid.c an ext slot is released twice;
 *   M3 cg-render.c gap fill ignores the pen; M4 cg-render.c EL tail ignores the background; M5 cg-render.c REP to the last column
 *   keeps the cursor known; M6 cg-render.c REP count off by one; M7 cg-render.c damage window loses its last column;
 *   M8 cg-render.c commit forgets the front row copy; M9 cg-render.c the size query commits state; M10 cg-vt.c deferred wrap ignored;
 *   M11 cg-vt.c SGR 38:2 drops the blue channel; M12 cg-grid.c composite ignores z; M13 cg-grid.c link dedupe ignores the id;
 *   M14 cg-render.c legacy padding omitted; M15 cg-grid.c a cut wide lead survives a row shift; N1 cg-render.c gap fill from a
 *   continuation cell; N2 cg-vt.c a 2 to 1 width shrink skips the snapshot restore; N3 cg-vt.c feed forgets the sticky oom flag;
 *   N4 cg-vt.c vt_write drops an allocation failure; P1 cg-render.c plain fast path trusts ext indices; P2 cg-render.c plain fast
 *   path compares only the glyph; P3 cg-render.c a delta SGR with default-colour resets is not replaced by the shorter full SGR;
 *   P4 cg-grid.c colour downsampling skipped; P5 cg-render.c gap fill without the cost comparison; K1 cg-grid.c snapshot restore leaks
 *   the ext slots it replaces.
 */
#include "dyn-cellgrid.h"

#include "../lib/dyn-fuzzkit.h"
#include "cg-model.h"

#include <time.h>
#include <unistd.h>

static int below_fk(void* ud, uint32_t n)
{
    return (int)fk_below((fk_rng_t*)ud, n);
}

static uint32_t below_cb(void* ud, uint32_t n)
{
    return (uint32_t)below_fk(ud, n);
}

static cgm_src_t src_of(fk_rng_t* r)
{
    cgm_src_t s;
    s.below = below_cb;
    s.ud = r;
    return s;
}

static long live_allocs, alloc_calls, fail_at;

static void* count_alloc(void* p, size_t n)
{
    if (!n) {
        if (p)
            live_allocs--;
        free(p);
        return NULL;
    }
    alloc_calls++;
    if (fail_at && alloc_calls == fail_at)
        return NULL;
    if (!p)
        live_allocs++;
    return realloc(p, n);
}

static const cg_cfg_t CFG_COUNT = { 1, count_alloc };

static cg_grid_t* G(int w, int h)
{
    cg_grid_t* g = NULL;
    int r = cg_grid_new(&g, NULL, w, h);
    FK_CHECK(r == 0 && g, "grid_new %dx%d -> %d", w, h, r);
    return g;
}

static int P(cg_grid_t* g, int x, int y, const char* s)
{
    int nx = -999;
    int r = cg_put(g, x, y, (const uint8_t*)s, strlen(s), NULL, 0, NULL, &nx);
    FK_CHECK(r == 0, "put rc %d", r);
    return nx;
}

static int PS(cg_grid_t* g, int x, int y, const char* s, const ansi_style_t* st)
{
    int nx = -999;
    int r = cg_put(g, x, y, (const uint8_t*)s, strlen(s), st, 0, NULL, &nx);
    FK_CHECK(r == 0, "put rc %d", r);
    return nx;
}

static void row_is(cg_grid_t* g, int y, const char* want, const char* what)
{
    char b[4096];
    ptrdiff_t n = cg_row_text(g, y, b, sizeof b);
    FK_CHECK(n >= 0 && (size_t)n == strlen(want) && !memcmp(b, want, (size_t)n), "%s: row %d is [%.*s] want [%s]", what, y, (int)n, b, want);
}

static void widths_are(cg_grid_t* g, int y, const char* want, const char* what)
{
    int x, w = cg_width(g);
    char got[256];
    for (x = 0; x < w && x < 255; x++) {
        cg_view_t v;
        (void)cg_get(g, x, y, &v);
        got[x] = (char)('0' + v.width);
    }
    got[x] = 0;
    FK_CHECK(!strcmp(got, want), "%s: widths row %d is %s want %s", what, y, got, want);
}

static void valid(cg_grid_t* g, const char* what)
{
    int r = cg_check(g);
    FK_CHECK(r == 0, "%s: cg_check -> %d", what, r);
}

static void t_golden(void)
{
    cg_grid_t* g;
    int nx;
    fk_stream("golden");
    g = G(10, 4);
    FK_CHECK(P(g, 0, 0, "hello") == 5, "next after hello");
    row_is(g, 0, "hello     ", "ascii");
    FK_CHECK(P(g, 7, 0, "\xe6\x97\xa5") == 9, "next after wide");
    row_is(g, 0, "hello  \xe6\x97\xa5 ", "wide");
    widths_are(g, 0, "1111111201", "wide widths");
    P(g, 8, 0, "z");
    row_is(g, 0, "hello   z ", "overwrite cont blanks lead");
    widths_are(g, 0, "1111111111", "cont overwritten");
    P(g, 0, 1, "e\xcc\x81x");
    row_is(g, 1, "e\xcc\x81x        ", "combining shares the cell");
    widths_are(g, 1, "1111111111", "combining widths");
    FK_CHECK(P(g, 8, 1, "\xe6\x97\xa5\xe6\x97\xa5") == 12, "next counts clipped text");
    row_is(g, 1, "e\xcc\x81x      \xe6\x97\xa5", "wide fits at the last two columns, the next one is clipped");
    widths_are(g, 1, "1111111120", "edge widths");
    P(g, 0, 2, "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7\xe2\x80\x8d\xf0\x9f\x91\xa6" "x");
    widths_are(g, 2, "2011111111", "zwj family is one wide cell");
    P(g, 3, 2, "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5\xe2\x9d\xa4\xef\xb8\x8f");
    widths_are(g, 2, "2012020111", "flag and VS16 heart");
    P(g, 0, 3, "a\tb\nc\x1b" "d\x7f" "e\xc2\x85" "f\xe2\x80\x8b" "g");
    row_is(g, 3, "abcdefg   ", "controls and zero width dropped");
    P(g, 0, 3, "\xff\xc3(");
    row_is(g, 3, "\xef\xbf\xbd\xef\xbf\xbd(defg   ", "invalid UTF-8 is U+FFFD per maximal subpart");
    {
        uint8_t nul[3] = { 'a', 0, 'b' };
        int r = cg_put(g, 0, 0, nul, 3, NULL, 0, NULL, &nx);
        FK_CHECK(r == 0 && nx == 2, "NUL dropped rc %d next %d", r, nx);
    }
    {
        char z[200];
        size_t i, n = 0;
        cg_view_t v;
        z[n++] = 'z';
        for (i = 0; i < 40; i++) {
            z[n++] = (char)0xcc;
            z[n++] = (char)(0x80 + (int)i);
        }
        P(g, 0, 0, "          ");
        z[n] = 0;
        P(g, 0, 0, z);
        (void)cg_get(g, 0, 0, &v);
        FK_CHECK(v.width == 1 && v.len <= CG_CLUSTER_MAX && v.len > 20 && v.text[0] == 'z', "long cluster truncated to %zu bytes", v.len);
        (void)cg_get(g, 1, 0, &v);
        FK_CHECK(v.len == 1 && v.text[0] == ' ', "no spill into the next cell");
    }
    valid(g, "golden");
    cg_grid_free(g);
}

static void t_clip_fill(void)
{
    cg_grid_t* g = G(8, 3);
    cg_rect_t clip = { 2, 1, 4, 1 };
    int nx = 0, r;
    fk_stream("clip");
    r = cg_put(g, 0, 1, (const uint8_t*)"abcdefgh", 8, NULL, 0, &clip, &nx);
    FK_CHECK(r == 0 && nx == 8, "clip rc %d next %d", r, nx);
    row_is(g, 1, "  cdef  ", "clip window");
    r = cg_put(g, 3, 1, (const uint8_t*)"\xe6\x97\xa5\xe6\x97\xa5\xe6\x97\xa5", 9, NULL, 0, &clip, &nx);
    row_is(g, 1, "  c\xe6\x97\xa5   ", "wide cut by the clip right edge leaves a blank");
    r = cg_put(g, 1, 1, (const uint8_t*)"\xe6\x97\xa5\xe6\x97\xa5", 6, NULL, 0, &clip, &nx);
    row_is(g, 1, "   \xe6\x97\xa5   ", "wide cut by the clip left edge");
    row_is(g, 0, "        ", "other rows untouched");
    r = cg_put(g, 0, 5, (const uint8_t*)"zzz", 3, NULL, 0, NULL, &nx);
    FK_CHECK(r == 0 && nx == 3, "row outside is a no-op but counts columns");
    r = cg_fill(g, (cg_rect_t) { 1, 0, 5, 2 }, (const uint8_t*)"\xe6\x97\xa5", 3, NULL, 0);
    FK_CHECK(r == 0, "fill rc %d", r);
    row_is(g, 0, " \xe6\x97\xa5\xe6\x97\xa5   ", "wide fill tiles from the rect origin and blanks the odd column");
    widths_are(g, 0, "12020111", "fill widths");
    r = cg_fill(g, (cg_rect_t) { -3, -3, 5, 5 }, (const uint8_t*)"#", 1, NULL, 0);
    row_is(g, 0, "## \xe6\x97\xa5   ", "fill clipped to the grid");
    r = cg_fill(g, (cg_rect_t) { 0, 0, 1, 1 }, (const uint8_t*)"\n", 1, NULL, 0);
    FK_CHECK(r == CG_E_INVAL, "fill of a control is invalid (%d)", r);
    r = cg_fill(g, (cg_rect_t) { 0, 0, -1, 1 }, NULL, 0, NULL, 0);
    FK_CHECK(r == CG_E_RANGE, "negative rect (%d)", r);
    valid(g, "clip_fill");
    cg_grid_free(g);
}

static void t_resize(void)
{
    cg_grid_t* g = G(6, 2);
    fk_stream("resize");
    P(g, 0, 0, "ab\xe6\x97\xa5\xe6\x97\xa5");
    FK_CHECK(cg_grid_resize(g, 3, 3) == 0, "shrink");
    row_is(g, 0, "ab ", "wide lead cut by the new edge becomes blank");
    FK_CHECK(cg_grid_resize(g, 8, 4) == 0, "grow");
    row_is(g, 0, "ab      ", "grown row");
    row_is(g, 3, "        ", "new row");
    FK_CHECK(cg_grid_resize(g, 0, 0) == 0 && cg_width(g) == 0 && cg_height(g) == 0, "resize to 0x0");
    FK_CHECK(cg_grid_resize(g, 65536, 1) == CG_E_RANGE, "resize range");
    valid(g, "resize");
    cg_grid_free(g);
}

typedef struct {
    int width;
    uint8_t t[40];
    size_t n;
    ansi_style_t st;
    unsigned link;
} mcell_t;

typedef struct {
    int w, h;
    mcell_t* c;
} model_t;

static mcell_t m_blank(const ansi_style_t* st, unsigned link)
{
    mcell_t c;
    memset(&c, 0, sizeof c);
    c.width = 1;
    c.t[0] = ' ';
    c.n = 1;
    if (st)
        c.st = *st;
    c.link = link;
    return c;
}

static model_t* m_new(int w, int h)
{
    model_t* m = (model_t*)cgm_calloc(1, sizeof *m);
    int i;
    m->w = w;
    m->h = h;
    m->c = (mcell_t*)cgm_calloc((size_t)(w * h) + 1, sizeof(mcell_t));
    for (i = 0; i < w * h; i++)
        m->c[i] = m_blank(NULL, 0);
    return m;
}

static mcell_t* M(model_t* m, int x, int y)
{
    return &m->c[y * m->w + x];
}

static int m_lead(model_t* m, int x, int y)
{
    return M(m, x, y)->width == 0 ? x - 1 : x;
}

static void m_place(model_t* m, int col, int y, int w, const uint8_t* b, size_t n, const ansi_style_t* st, unsigned link)
{
    int c, k;
    for (c = col; c < col + w; c++) {
        int ld = m_lead(m, c, y), lw = M(m, ld, y)->width == 2 ? 2 : 1;
        ansi_style_t os = M(m, ld, y)->st;
        unsigned ol = M(m, ld, y)->link;
        if (M(m, ld, y)->width == 0)
            continue;
        for (k = ld; k < ld + lw; k++)
            *M(m, k, y) = m_blank(&os, ol);
    }
    {
        mcell_t* lead = M(m, col, y);
        memset(lead, 0, sizeof *lead);
        lead->width = w;
        memcpy(lead->t, b, n);
        lead->n = n;
        lead->st = *st;
        lead->link = link;
        if (w == 2) {
            mcell_t* ct = M(m, col + 1, y);
            memset(ct, 0, sizeof *ct);
            ct->width = 0;
            ct->st = *st;
            ct->link = link;
        }
    }
}

static int m_cluster(const uint8_t* s, size_t p, size_t e, uint32_t w, uint8_t* buf, size_t* len, uint32_t* ow)
{
    uw_opts o = uw_opts_default();
    size_t i, l, k = 0;
    uint32_t cw = w;
    if (w != 1 && w != 2)
        return 0;
    for (i = p; i < e; i += l) {
        uint8_t t[4];
        size_t tl, j;
        uint32_t cp = uw_decode(s + i, e - i, &l);
        if (cp < 0x80) {
            t[0] = (uint8_t)cp;
            tl = 1;
        } else if (cp < 0x800) {
            t[0] = (uint8_t)(0xC0 | cp >> 6);
            t[1] = (uint8_t)(0x80 | (cp & 0x3F));
            tl = 2;
        } else if (cp < 0x10000) {
            t[0] = (uint8_t)(0xE0 | cp >> 12);
            t[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            t[2] = (uint8_t)(0x80 | (cp & 0x3F));
            tl = 3;
        } else {
            t[0] = (uint8_t)(0xF0 | cp >> 18);
            t[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
            t[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            t[3] = (uint8_t)(0x80 | (cp & 0x3F));
            tl = 4;
        }
        if (k + tl > CG_CLUSTER_MAX)
            break;
        for (j = 0; j < tl; j++)
            buf[k++] = t[j];
    }
    if (i < e) {
        size_t ne = uw_next(&o, buf, k, 0, &cw);
        if (ne < k)
            k = ne;
        if (cw != 1 && cw != 2)
            return 0;
    }
    *len = k;
    *ow = cw;
    return 1;
}

static void m_put(model_t* m, int x, int y, const uint8_t* s, size_t n, const ansi_style_t* st, unsigned link, const cg_rect_t* clip)
{
    int x0 = 0, y0 = 0, x1 = m->w, y1 = m->h, col = x;
    size_t pos = 0;
    uw_opts o = uw_opts_default();
    if (clip) {
        if (clip->x > x0)
            x0 = clip->x;
        if (clip->y > y0)
            y0 = clip->y;
        if (clip->x + clip->w < x1)
            x1 = clip->x + clip->w;
        if (clip->y + clip->h < y1)
            y1 = clip->y + clip->h;
    }
    while (pos < n) {
        uint32_t w;
        size_t e = uw_next(&o, s, n, pos, &w), p0 = pos;
        uint8_t b[40];
        size_t len;
        pos = e;
        if (!m_cluster(s, p0, e, w, b, &len, &w))
            continue;
        if (y >= y0 && y < y1 && col < x1 && col + (int)w > x0) {
            if (col >= x0 && col + (int)w <= x1)
                m_place(m, col, y, (int)w, b, len, st, link);
            else {
                int a = col < x0 ? x0 : col, z = col + (int)w > x1 ? x1 : col + (int)w;
                for (; a < z; a++)
                    m_place(m, a, y, 1, (const uint8_t*)" ", 1, st, link);
            }
        }
        col += (int)w;
    }
}

static void m_fill(model_t* m, cg_rect_t rc, const uint8_t* s, size_t n, const ansi_style_t* st, unsigned link)
{
    uint8_t cl[40];
    size_t cn = 1;
    int cw = 1, x0 = rc.x < 0 ? 0 : rc.x, y0 = rc.y < 0 ? 0 : rc.y, x1 = rc.x + rc.w > m->w ? m->w : rc.x + rc.w, y1 = rc.y + rc.h > m->h ? m->h : rc.y + rc.h, y;
    cl[0] = ' ';
    if (n) {
        size_t pos = 0;
        uw_opts o = uw_opts_default();
        while (pos < n) {
            uint32_t w;
            size_t e = uw_next(&o, s, n, pos, &w), p0 = pos, len;
            uint32_t w2 = w;
            if (m_cluster(s, p0, e, w, cl, &len, &w2)) {
                cn = len;
                cw = (int)w2;
                break;
            }
            pos = e;
        }
    }
    for (y = y0; y < y1; y++) {
        int col = rc.x;
        for (; col < x1; col += cw) {
            if (col >= x0 && col + cw <= x1)
                m_place(m, col, y, cw, cl, cn, st, link);
            else {
                int a = col < x0 ? x0 : col, z = col + cw > x1 ? x1 : col + cw;
                for (; a < z; a++)
                    m_place(m, a, y, 1, (const uint8_t*)" ", 1, st, link);
            }
        }
    }
}

static int m_compare(model_t* m, const cg_grid_t* g, const char* what)
{
    int x, y;
    for (y = 0; y < m->h; y++)
        for (x = 0; x < m->w; x++) {
            cg_view_t v;
            mcell_t* c = M(m, x, y);
            (void)cg_get(g, x, y, &v);
            if (v.width != c->width || (c->width && (v.len != c->n || memcmp(v.text, c->t, c->n))) || (!c->width && v.len) || v.link != c->link || v.style.attrs != c->st.attrs || memcmp(&v.style.fg, &c->st.fg, 4) || memcmp(&v.style.bg, &c->st.bg, 4) || memcmp(&v.style.ul, &c->st.ul, 4)) {
                {
                    char hx[200], hm[200];
                    size_t i;
                    hx[0] = hm[0] = 0;
                    for (i = 0; i < v.len && i < 30; i++)
                        snprintf(hx + strlen(hx), 5, "%02x", v.text[i]);
                    for (i = 0; i < c->n && i < 30; i++)
                        snprintf(hm + strlen(hm), 5, "%02x", c->t[i]);
                    FK_CHECK(0, "%s: model differs at (%d,%d): width %d/%d impl %s model %s", what, x, y, v.width, c->width, hx, hm);
                }
                return 0;
            }
        }
    return 1;
}

static void t_model(void)
{
    unsigned long it, iters = fk_iters(400);
    fk_rng_t r = fk_stream("model");
    cgm_src_t s = src_of(&r);
    for (it = 0; it < iters; it++) {
        int w = 1 + (int)fk_below(&r, 14), h = 1 + (int)fk_below(&r, 5), step, nsteps = 1 + (int)fk_below(&r, 14);
        cg_grid_t* g = G(w, h);
        model_t* m = m_new(w, h);
        for (step = 0; step < nsteps; step++) {
            uint8_t buf[256];
            ansi_style_t st = cgm_style(&s);
            uint32_t op = fk_below(&r, 10);
            if (op < 6) {
                size_t n = cgm_text(&s, buf, sizeof buf);
                int x = (int)fk_below(&r, (uint32_t)(w + 8)) - 4, y = (int)fk_below(&r, (uint32_t)(h + 2)) - 1, nx;
                cg_rect_t clip, *cp = NULL;
                if (fk_chance(&r, 30)) {
                    clip.x = (int)fk_below(&r, (uint32_t)(w + 1));
                    clip.y = (int)fk_below(&r, (uint32_t)(h + 1));
                    clip.w = (int)fk_below(&r, (uint32_t)(w + 1));
                    clip.h = (int)fk_below(&r, 3);
                    cp = &clip;
                }
                FK_CHECK(cg_put(g, x, y, buf, n, &st, 0, cp, &nx) == 0, "put");
                m_put(m, x, y, buf, n, &st, 0, cp);
            } else if (op < 9) {
                size_t n = fk_chance(&r, 25) ? 0 : cgm_text(&s, buf, 12);
                cg_rect_t rc;
                int rcv, k = 0, found = n == 0;
                uw_opts o = uw_opts_default();
                size_t pos = 0;
                rc.x = (int)fk_below(&r, (uint32_t)(w + 4)) - 2;
                rc.y = (int)fk_below(&r, (uint32_t)(h + 2)) - 1;
                rc.w = (int)fk_below(&r, (uint32_t)(w + 2));
                rc.h = (int)fk_below(&r, (uint32_t)(h + 1));
                while (pos < n && !found) {
                    uint32_t cw;
                    pos = uw_next(&o, buf, n, pos, &cw);
                    found = cw == 1 || cw == 2;
                }
                (void)k;
                rcv = cg_fill(g, rc, buf, n, &st, 0);
                if (found) {
                    FK_CHECK(rcv == 0, "fill rc %d", rcv);
                    m_fill(m, rc, buf, n, &st, 0);
                } else
                    FK_CHECK(rcv == CG_E_INVAL, "fill of unwritable text rc %d", rcv);
            } else {
                int x, y;
                FK_CHECK(cg_clear(g, &st) == 0, "clear");
                for (y = 0; y < h; y++)
                    for (x = 0; x < w; x++)
                        *M(m, x, y) = m_blank(&st, 0);
            }
            if (!m_compare(m, g, "model") || cg_check(g)) {
                FK_CHECK(cg_check(g) == 0, "cg_check after step %d", step);
                break;
            }
        }
        cg_grid_free(g);
        free(m->c);
        free(m);
    }
}

static void t_layers(void)
{
    unsigned long it, iters = fk_iters(300);
    fk_rng_t r = fk_stream("layers");
    cgm_src_t s = src_of(&r);
    cg_grid_t *dst, *a, *b;
    cg_layer_t ly[2];
    fk_stream("layers-fixed");
    dst = G(6, 2);
    a = G(3, 1);
    b = G(3, 1);
    P(dst, 0, 0, "......");
    P(a, 0, 0, "AAA");
    P(b, 0, 0, "BB");
    memset(ly, 0, sizeof ly);
    ly[0].grid = a;
    ly[0].x = 1;
    ly[0].z = 5;
    ly[1].grid = b;
    ly[1].x = 2;
    ly[1].z = 1;
    FK_CHECK(cg_composite(dst, ly, 2) == 0, "composite");
    row_is(dst, 0, ".AAA..", "higher z drawn last (array order does not decide)");
    ly[0].z = 1;
    ly[1].z = 1;
    P(dst, 0, 0, "......");
    FK_CHECK(cg_composite(dst, ly, 2) == 0, "composite ties");
    row_is(dst, 0, ".ABB..", "equal z keeps array order, transparent blank of b skipped");
    ly[1].opaque = 1;
    P(dst, 0, 0, "......");
    FK_CHECK(cg_composite(dst, ly, 2) == 0, "composite opaque");
    row_is(dst, 0, ".ABB .", "opaque layer paints its blanks");
    ly[0].src = (cg_rect_t) { 1, 0, 2, 1 };
    ly[1].grid = NULL;
    FK_CHECK(cg_composite(dst, ly, 2) == CG_E_INVAL, "NULL layer grid");
    ly[1].grid = b;
    P(dst, 0, 0, "......");
    ly[1].opaque = 0;
    FK_CHECK(cg_composite(dst, ly, 1) == 0, "src rect");
    row_is(dst, 0, ".AA...", "source rect");
    P(dst, 0, 0, "ab\xe6\x97\xa5\xe6\x97\xa5" "z");
    P(a, 0, 0, "x");
    ly[0].src = (cg_rect_t) { 0, 0, 0, 0 };
    ly[0].x = 3;
    ly[0].opaque = 1;
    FK_CHECK(cg_composite(dst, ly, 1) == 0, "narrow over cont");
    row_is(dst, 0, "ab xAA", "narrow over the right half blanks the left half; later cells overwritten");
    valid(dst, "layers fixed");
    cg_grid_free(dst);
    cg_grid_free(a);
    cg_grid_free(b);
    for (it = 0; it < iters; it++) {
        int w = 1 + (int)fk_below(&r, 10), h = 1 + (int)fk_below(&r, 4), nl = 1 + (int)fk_below(&r, 4), k, x, y;
        cg_grid_t* d = G(w, h);
        cg_grid_t* ls[4];
        cg_layer_t l4[4];
        char exp[4][12][2];
        ansi_style_t est[4][12];
        memset(exp, 0, sizeof exp);
        memset(est, 0, sizeof est);
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                ansi_style_t st = cgm_style(&s);
                char c = (char)('a' + fk_below(&r, 26));
                uint8_t cb[1];
                int nx;
                cb[0] = (uint8_t)c;
                (void)cg_put(d, x, y, cb, 1, &st, 0, NULL, &nx);
                exp[y][x][0] = c;
                est[y][x] = st;
            }
        for (k = 0; k < nl; k++) {
            int lw = 1 + (int)fk_below(&r, 6), lh = 1 + (int)fk_below(&r, 3);
            ls[k] = G(lw, lh);
            for (y = 0; y < lh; y++)
                for (x = 0; x < lw; x++)
                    if (fk_chance(&r, 70)) {
                        ansi_style_t st = cgm_style(&s);
                        uint8_t cb[1];
                        int nx;
                        cb[0] = (uint8_t)('A' + fk_below(&r, 26));
                        (void)cg_put(ls[k], x, y, cb, 1, &st, 0, NULL, &nx);
                    }
            memset(&l4[k], 0, sizeof l4[k]);
            l4[k].grid = ls[k];
            l4[k].x = (int)fk_below(&r, (uint32_t)(w + 3)) - 1;
            l4[k].y = (int)fk_below(&r, (uint32_t)(h + 2)) - 1;
            l4[k].z = (int)fk_below(&r, 3);
            l4[k].opaque = (int)fk_below(&r, 2);
        }
        {
            int ord[4], i, j;
            for (i = 0; i < nl; i++)
                ord[i] = i;
            for (i = 1; i < nl; i++)
                for (j = i; j > 0 && l4[ord[j - 1]].z > l4[ord[j]].z; j--) {
                    int t = ord[j];
                    ord[j] = ord[j - 1];
                    ord[j - 1] = t;
                }
            for (i = 0; i < nl; i++) {
                cg_layer_t* l = &l4[ord[i]];
                for (y = 0; y < cg_height(l->grid); y++)
                    for (x = 0; x < cg_width(l->grid); x++) {
                        cg_view_t v;
                        int dx = l->x + x, dy = l->y + y;
                        (void)cg_get(l->grid, x, y, &v);
                        if (dx < 0 || dy < 0 || dx >= w || dy >= h)
                            continue;
                        if (!l->opaque && v.len == 1 && v.text[0] == ' ' && v.style.bg.kind == 0 && !(v.style.attrs & (ANSI_UL_MASK | ANSI_STRIKE | ANSI_OVERLINE | ANSI_INVERSE)))
                            continue;
                        exp[dy][dx][0] = (char)v.text[0];
                        est[dy][dx] = v.style;
                    }
            }
        }
        FK_CHECK(cg_composite(d, l4, (size_t)nl) == 0, "composite rc");
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                cg_view_t v;
                (void)cg_get(d, x, y, &v);
                FK_CHECK(v.len == 1 && v.text[0] == (uint8_t)exp[y][x][0] && v.style.attrs == est[y][x].attrs && !memcmp(&v.style.fg, &est[y][x].fg, 4) && !memcmp(&v.style.bg, &est[y][x].bg, 4), "layer cell (%d,%d) got [%c] want [%c]", x, y, v.text[0], exp[y][x][0]);
            }
        valid(d, "layers random");
        cg_grid_free(d);
        for (k = 0; k < nl; k++)
            cg_grid_free(ls[k]);
    }
}

static void t_links(void)
{
    cg_grid_t* g = G(256, 256);
    const char* u = "https://a.example/x";
    int a, b, c, nx, r;
    char big[2200];
    const char* const only_x[] = { "x-app", NULL };
    const char *ru, *rid;
    size_t un, idn;
    fk_stream("links");
    a = cg_link(g, (const uint8_t*)u, strlen(u), NULL, 0, NULL);
    b = cg_link(g, (const uint8_t*)u, strlen(u), NULL, 0, NULL);
    c = cg_link(g, (const uint8_t*)u, strlen(u), (const uint8_t*)"k1", 2, NULL);
    FK_CHECK(a == 1 && b == 1 && c == 2, "dedupe by uri and id: %d %d %d", a, b, c);
    FK_CHECK(cg_link_get(g, 2, &ru, &un, &rid, &idn) == 0 && un == strlen(u) && idn == 2 && !memcmp(rid, "k1", 2), "link_get");
    FK_CHECK(cg_link_get(g, 0, &ru, &un, &rid, &idn) == CG_E_RANGE && cg_link_get(g, 3, &ru, &un, &rid, &idn) == CG_E_RANGE, "link_get range");
    FK_CHECK(cg_link(g, (const uint8_t*)"javascript:alert(1)", 19, NULL, 0, NULL) == CG_E_INVAL, "scheme refused");
    FK_CHECK(cg_link(g, (const uint8_t*)"x-app://a", 9, NULL, 0, NULL) == CG_E_INVAL, "custom scheme refused without allowlist");
    FK_CHECK(cg_link(g, (const uint8_t*)"x-app://a", 9, NULL, 0, only_x) > 0, "custom scheme allowed");
    FK_CHECK(cg_link(g, (const uint8_t*)"https://a/b c", 13, NULL, 0, NULL) == CG_E_INVAL, "space in uri refused");
    FK_CHECK(cg_link(g, (const uint8_t*)u, strlen(u), (const uint8_t*)"a;b", 3, NULL) == CG_E_INVAL, "bad id refused");
    FK_CHECK(cg_link(g, (const uint8_t*)"", 0, NULL, 0, NULL) == CG_E_INVAL, "empty uri");
    memset(big, 'a', sizeof big);
    memcpy(big, "https://", 8);
    FK_CHECK(cg_link(g, (const uint8_t*)big, ANSI_URI_MAX, NULL, 0, NULL) > 0, "uri at the limit");
    FK_CHECK(cg_link(g, (const uint8_t*)big, ANSI_URI_MAX + 1, NULL, 0, NULL) == CG_E_INVAL, "uri over the limit");
    FK_CHECK(cg_put(g, 0, 0, (const uint8_t*)"abc", 3, NULL, 99, NULL, &nx) == CG_E_RANGE, "unknown link id refused by put");
    FK_CHECK(cg_put(g, 0, 0, (const uint8_t*)"abc", 3, NULL, (unsigned)a, NULL, &nx) == 0, "put with link");
    {
        cg_view_t v;
        (void)cg_get(g, 1, 0, &v);
        FK_CHECK(v.link == (unsigned)a, "cell carries the link id");
    }
    cg_grid_free(g);
    g = G(256, 256);
    {
        int i, last = 0;
        for (i = 0; i < CG_LINKS_MAX; i++) {
            char t[64];
            int n = snprintf(t, sizeof t, "https://h.example/%d", i);
            last = cg_link(g, (const uint8_t*)t, (size_t)n, NULL, 0, NULL);
            if (last != i + 1)
                break;
        }
        FK_CHECK(last == CG_LINKS_MAX, "filled the table to %d (last %d)", CG_LINKS_MAX, last);
        r = cg_link(g, (const uint8_t*)"https://new.example/", 20, NULL, 0, NULL);
        FK_CHECK(r > 0, "unreferenced links are collected when the table is full: %d", r);
        for (i = 0; i < 256 * 256 - 1; i++) {
            char t[64];
            int n = snprintf(t, sizeof t, "https://k.example/%d", i), id = cg_link(g, (const uint8_t*)t, (size_t)n, NULL, 0, NULL);
            uint8_t ch = 'a';
            if (id < 0) {
                FK_CHECK(0, "link %d failed with %d", i, id);
                break;
            }
            (void)cg_put(g, i % 256, i / 256, &ch, 1, NULL, (unsigned)id, NULL, &nx);
        }
        r = cg_link(g, (const uint8_t*)"https://over.example/", 21, NULL, 0, NULL);
        FK_CHECK(r == CG_E_LINKS, "a table of live links refuses: %d", r);
        valid(g, "links full");
    }
    cg_grid_free(g);
}

static void t_bounds(void)
{
    cg_grid_t* g = NULL;
    int r, nx;
    uint8_t* big;
    fk_stream("bounds");
    FK_CHECK(cg_grid_new(&g, NULL, 0, 0) == 0 && g && cg_width(g) == 0 && cg_height(g) == 0, "0x0");
    r = cg_put(g, 0, 0, (const uint8_t*)"abc", 3, NULL, 0, NULL, &nx);
    FK_CHECK(r == 0 && nx == 3, "put on 0x0 is a counted no-op");
    FK_CHECK(cg_clear(g, NULL) == 0 && cg_check(g) == 0, "clear 0x0");
    {
        cg_grid_t* c2 = NULL;
        FK_CHECK(cg_grid_copy(&c2, g) == 0 && c2, "copy 0x0");
        cg_grid_free(c2);
    }
    cg_grid_free(g);
    FK_CHECK(cg_grid_new(&g, NULL, 0, 50) == 0 && g, "0x50");
    cg_grid_free(g);
    FK_CHECK(cg_grid_new(&g, NULL, 50, 0) == 0 && g, "50x0");
    cg_grid_free(g);
    FK_CHECK(cg_grid_new(&g, NULL, CG_SIDE_MAX, 1) == 0 && g, "65535x1");
    P(g, 65530, 0, "\xe6\x97\xa5\xe6\x97\xa5\xe6\x97\xa5");
    valid(g, "wide row");
    cg_grid_free(g);
    FK_CHECK(cg_grid_new(&g, NULL, 1, CG_SIDE_MAX) == 0 && g, "1x65535");
    cg_grid_free(g);
    FK_CHECK(cg_grid_new(&g, NULL, CG_SIDE_MAX, CG_SIDE_MAX) == CG_E_RANGE && !g, "65535x65535 refused");
    FK_CHECK(cg_grid_new(&g, NULL, 65536, 1) == CG_E_RANGE, "65536 wide");
    FK_CHECK(cg_grid_new(&g, NULL, -1, 1) == CG_E_RANGE, "negative");
    FK_CHECK(cg_grid_new(&g, NULL, 2049, 2048) == CG_E_RANGE, "over CG_CELLS_MAX");
    FK_CHECK(cg_grid_new(&g, NULL, 2048, 2048) == 0 && g, "2048x2048 = CG_CELLS_MAX");
    P(g, 2040, 2047, "\xe6\x97\xa5\xe6\x97\xa5\xe6\x97\xa5\xe6\x97\xa5\xe6\x97\xa5");
    valid(g, "max grid");
    cg_grid_free(g);
    {
        cg_cfg_t cfg = { 3, NULL };
        FK_CHECK(cg_grid_new(&g, &cfg, 1, 1) == CG_E_RANGE, "ambiguous 3");
    }
    g = G(4, 4);
    r = cg_put(g, CG_POS_MAX, 0, (const uint8_t*)"a", 1, NULL, 0, NULL, &nx);
    FK_CHECK(r == 0 && nx == CG_POS_MAX + 1, "x at +max");
    r = cg_put(g, -CG_POS_MAX, 0, (const uint8_t*)"a", 1, NULL, 0, NULL, &nx);
    FK_CHECK(r == 0, "x at -max");
    FK_CHECK(cg_put(g, CG_POS_MAX + 1, 0, (const uint8_t*)"a", 1, NULL, 0, NULL, &nx) == CG_E_RANGE, "x at max+1");
    FK_CHECK(cg_put(g, -CG_POS_MAX - 1, 0, (const uint8_t*)"a", 1, NULL, 0, NULL, &nx) == CG_E_RANGE, "x at -max-1");
    FK_CHECK(cg_put(g, 0, CG_POS_MAX + 1, (const uint8_t*)"a", 1, NULL, 0, NULL, &nx) == CG_E_RANGE, "y at max+1");
    big = (uint8_t*)cgm_calloc(CG_TEXT_MAX + 1, 1);
    memset(big, 'x', CG_TEXT_MAX + 1);
    r = cg_put(g, 0, 0, big, CG_TEXT_MAX, NULL, 0, NULL, &nx);
    FK_CHECK(r == 0 && nx == (int)CG_TEXT_MAX, "text at the max %d next %d", r, nx);
    FK_CHECK(cg_put(g, 0, 0, big, CG_TEXT_MAX + 1, NULL, 0, NULL, &nx) == CG_E_RANGE, "text over the max");
    free(big);
    {
        ansi_style_t bad;
        memset(&bad, 0, sizeof bad);
        bad.attrs = 0x8000;
        FK_CHECK(cg_put(g, 0, 0, (const uint8_t*)"a", 1, &bad, 0, NULL, &nx) == CG_E_INVAL, "attrs outside the mask");
        bad.attrs = 6u << ANSI_UL_SHIFT;
        FK_CHECK(cg_put(g, 0, 0, (const uint8_t*)"a", 1, &bad, 0, NULL, &nx) == CG_E_INVAL, "underline style 6");
        bad.attrs = 0;
        bad.fg.kind = 3;
        FK_CHECK(cg_put(g, 0, 0, (const uint8_t*)"a", 1, &bad, 0, NULL, &nx) == CG_E_INVAL, "color kind 3");
    }
    {
        cg_rect_t neg = { 0, 0, -1, 1 };
        FK_CHECK(cg_put(g, 0, 0, (const uint8_t*)"a", 1, NULL, 0, &neg, &nx) == CG_E_RANGE, "negative clip");
    }
    {
        cg_view_t v;
        FK_CHECK(cg_get(g, -1, 0, &v) == CG_E_RANGE && cg_get(g, 4, 0, &v) == CG_E_RANGE && cg_get(g, 0, 4, &v) == CG_E_RANGE, "get outside");
        FK_CHECK(cg_row_text(g, 4, NULL, 0) == CG_E_RANGE, "row outside");
    }
    cg_grid_free(g);
}

static const cg_render_opts_t OPT_BASE = { CG_R_GRAPHEMES | CG_R_REPEAT | CG_R_ERASE, { ANSI_DEPTH_TRUE, ANSI_CAP_MODERN }, CG_CUR_KEEP, 0, 0 };

static char* R(cg_screen_t* s, cg_grid_t* g, cg_render_opts_t o, size_t* n)
{
    ptrdiff_t need = cg_render(s, g, &o, NULL, 0), got;
    char* b;
    FK_CHECK(need >= 0, "render query rc %td", need);
    if (need < 0)
        need = 0;
    b = (char*)cgm_calloc((size_t)need + 1, 1);
    got = cg_render(s, g, &o, b, (size_t)need);
    FK_CHECK(got == need, "render size %td vs query %td", got, need);
    *n = (size_t)(got < 0 ? 0 : got);
    b[*n] = 0;
    return b;
}

static void show_esc(const char* s, size_t n, char* out, size_t cap)
{
    static const char hx[] = "0123456789abcdef";
    size_t i, o = 0;
    for (i = 0; i < n && o + 8 < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x1b) {
            out[o++] = '\\';
            out[o++] = 'e';
        } else if (c < 32 || c > 126) {
            out[o++] = '\\';
            out[o++] = 'x';
            out[o++] = hx[c >> 4];
            out[o++] = hx[c & 15];
        } else
            out[o++] = (char)c;
    }
    out[o] = 0;
}

static void want_bytes(const char* what, const char* got, size_t n, const char* want)
{
    char a[600], b[600];
    if (n == strlen(want) && !memcmp(got, want, n))
        return;
    show_esc(got, n, a, sizeof a);
    show_esc(want, strlen(want), b, sizeof b);
    FK_CHECK(0, "%s: got [%s] want [%s]", what, a, b);
}

#define CLEAR "\x1b[0m\x1b]8;;\x1b\\\x1b[2J\x1b[H"

static void t_render_golden(void)
{
    cg_screen_t* s = NULL;
    cg_grid_t* g;
    size_t n;
    char* b;
    cg_render_opts_t o = OPT_BASE;
    ansi_style_t red;
    int link;
    fk_stream("render-golden");
    memset(&red, 0, sizeof red);
    red.attrs = ANSI_BOLD;
    red.fg = (ansi_color_t) { 1, 1, 0, 0 };
    g = G(5, 2);
    FK_CHECK(cg_screen_new(&s, NULL, 5, 2) == 0, "screen");
    P(g, 0, 0, "ab");
    b = R(s, g, o, &n);
    want_bytes("first frame", b, n, CLEAR "ab");
    free(b);
    b = R(s, g, o, &n);
    want_bytes("no change is empty", b, n, "");
    free(b);
    P(g, 3, 1, "X");
    b = R(s, g, o, &n);
    want_bytes("one cell", b, n, "\x1b[2;4HX");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);

    g = G(10, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 10, 1) == 0, "screen");
    P(g, 0, 0, "ab cd");
    b = R(s, g, o, &n);
    free(b);
    P(g, 0, 0, "A");
    P(g, 4, 0, "D");
    b = R(s, g, o, &n);
    want_bytes("gap fill beats a cursor move; CR for column 0", b, n, "\rAb cD");
    free(b);
    cg_screen_free(s);

    FK_CHECK(cg_screen_new(&s, NULL, 10, 1) == 0, "screen");
    P(g, 0, 0, "abcdefghij");
    b = R(s, g, o, &n);
    free(b);
    P(g, 0, 0, "ab        ");
    b = R(s, g, o, &n);
    want_bytes("erase to end of line", b, n, "\x1b[;3H\x1b[K");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);

    g = G(20, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 20, 1) == 0, "screen");
    P(g, 0, 0, "abcdefghijklmnopqrst");
    b = R(s, g, o, &n);
    free(b);
    P(g, 2, 0, "            ");
    b = R(s, g, o, &n);
    want_bytes("erase characters in the middle", b, n, "\x1b[;3H\x1b[12X");
    free(b);
    o.flags &= ~(unsigned)CG_R_ERASE;
    P(g, 2, 0, "cdefghijklmn");
    b = R(s, g, o, &n);
    free(b);
    P(g, 2, 0, "            ");
    b = R(s, g, o, &n);
    want_bytes("without erase flag spaces are printed", b, n, "\x1b[3G \x1b[11b");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);

    g = G(20, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 20, 1) == 0, "screen");
    P(g, 0, 0, "xxxxxxxxxx");
    b = R(s, g, o, &n);
    want_bytes("repeat", b, n, CLEAR "x\x1b[9b");
    free(b);
    o.flags &= ~(unsigned)CG_R_REPEAT;
    cg_screen_invalidate(s);
    b = R(s, g, o, &n);
    want_bytes("no repeat flag", b, n, CLEAR "xxxxxxxxxx");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);
    o = OPT_BASE;

    g = G(6, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 6, 1) == 0, "screen");
    P(g, 2, 0, "\xe6\x97\xa5");
    b = R(s, g, o, &n);
    want_bytes("wide cell after a blank gap", b, n, CLEAR "  \xe6\x97\xa5");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);

    g = G(6, 1);
    link = cg_link(g, (const uint8_t*)"https://a.example/x", 19, NULL, 0, NULL);
    FK_CHECK(link == 1, "link id");
    FK_CHECK(cg_screen_new(&s, NULL, 6, 1) == 0, "screen");
    {
        int nx;
        (void)cg_put(g, 0, 0, (const uint8_t*)"a", 1, NULL, (unsigned)link, NULL, &nx);
        P(g, 1, 0, "b");
    }
    b = R(s, g, o, &n);
    want_bytes("link open, close, plain", b, n, CLEAR "\x1b]8;;https://a.example/x\x1b\\a\x1b]8;;\x1b\\b");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);

    g = G(6, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 6, 1) == 0, "screen");
    PS(g, 0, 0, "a", &red);
    P(g, 1, 0, "b");
    b = R(s, g, o, &n);
    want_bytes("sgr delta then full reset", b, n, CLEAR "\x1b[1;31ma\x1b[0mb");
    free(b);
    o.flags |= CG_R_SYNC;
    P(g, 0, 0, "z");
    b = R(s, g, o, &n);
    want_bytes("sync wraps a non-empty frame", b, n, "\x1b[?2026h\rz\x1b[?2026l");
    free(b);
    b = R(s, g, o, &n);
    want_bytes("sync never wraps an empty frame", b, n, "");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);
    o = OPT_BASE;

    g = G(8, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 8, 1) == 0, "screen");
    P(g, 0, 0, "ab");
    o.cursor = CG_CUR_SHOW;
    o.cx = 3;
    b = R(s, g, o, &n);
    want_bytes("cursor shown after the frame", b, n, "\x1b[?25l" CLEAR "ab\x1b[C\x1b[?25h");
    free(b);
    b = R(s, g, o, &n);
    want_bytes("cursor unchanged", b, n, "");
    free(b);
    o.cursor = CG_CUR_HIDE;
    b = R(s, g, o, &n);
    want_bytes("cursor hidden alone", b, n, "\x1b[?25l");
    free(b);
    o.cursor = CG_CUR_SHOW;
    o.cx = 8;
    FK_CHECK(cg_render(s, g, &o, NULL, 0) == CG_E_RANGE, "cursor outside the grid");
    cg_screen_free(s);
    cg_grid_free(g);
    o = OPT_BASE;

    g = G(10, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 10, 1) == 0, "screen");
    P(g, 0, 0, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e");
    o.cursor = CG_CUR_SHOW;
    o.cx = 1;
    b = R(s, g, o, &n);
    free(b);
    o.cursor = CG_CUR_KEEP;
    P(g, 4, 0, "Y");
    b = R(s, g, o, &n);
    want_bytes("a cursor on a continuation cell never gap-fills", b, n, "\x1b[3CY\x1b[K");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);
    o = OPT_BASE;

    g = G(20, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 20, 1) == 0, "screen");
    P(g, 0, 0, "abcdefghij");
    b = R(s, g, o, &n);
    free(b);
    P(g, 0, 0, "A");
    P(g, 6, 0, "G");
    b = R(s, g, o, &n);
    want_bytes("a gap longer than the cursor move is skipped", b, n, "\rA\x1b[5CG");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);

    g = G(10, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 10, 1) == 0, "screen");
    P(g, 0, 0, "xxxxxxxxxx");
    b = R(s, g, o, &n);
    free(b);
    P(g, 0, 0, "yyyyyyyyyy");
    o.cursor = CG_CUR_SHOW;
    o.cx = 9;
    b = R(s, g, o, &n);
    want_bytes("repeat to the last column leaves the cursor unknown", b, n, "\x1b[?25l\x1b[Hy\x1b[9b\x1b[;10H\x1b[?25h");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);
    o = OPT_BASE;

    g = G(4, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 4, 1) == 0, "screen");
    {
        ansi_style_t bb, it;
        memset(&bb, 0, sizeof bb);
        bb.attrs = ANSI_BOLD;
        bb.fg = (ansi_color_t) { 1, 1, 0, 0 };
        bb.bg = (ansi_color_t) { 1, 4, 0, 0 };
        it = bb;
        it.attrs = ANSI_BOLD | ANSI_ITALIC;
        it.fg = (ansi_color_t) { 0, 0, 0, 0 };
        it.bg = (ansi_color_t) { 0, 0, 0, 0 };
        PS(g, 0, 0, "a", &bb);
        PS(g, 1, 0, "b", &it);
    }
    b = R(s, g, o, &n);
    want_bytes("a delta that needs default-colour resets is replaced by the shorter full SGR", b, n, CLEAR "\x1b[1;31;44ma\x1b[0;1;3mb\x1b[0m");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);

    g = G(4, 1);
    FK_CHECK(cg_screen_new(&s, NULL, 4, 1) == 0, "screen");
    P(g, 0, 0, "\xe2\x9d\xa4\xef\xb8\x8f");
    b = R(s, g, o, &n);
    want_bytes("heart with VS16 as a cluster", b, n, CLEAR "\xe2\x9d\xa4\xef\xb8\x8f");
    free(b);
    o.flags &= ~(unsigned)CG_R_GRAPHEMES;
    cg_screen_invalidate(s);
    b = R(s, g, o, &n);
    want_bytes("without 2027 the missing column is padded", b, n, CLEAR "\xe2\x9d\xa4\xef\xb8\x8f ");
    free(b);
    P(g, 0, 0, "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd");
    b = R(s, g, o, &n);
    want_bytes("without 2027 a modifier sequence keeps its first legacy cell", b, n, "\r\xf0\x9f\x91\x8d");
    free(b);
    cg_screen_free(s);
    cg_grid_free(g);
    FK_CHECK(cg_screen_new(&s, NULL, 4, 1) == 0, "screen");
    g = G(5, 1);
    FK_CHECK(cg_render(s, g, &o, NULL, 0) == CG_E_SIZE, "size mismatch");
    cg_grid_free(g);
    g = G(4, 1);
    {
        cg_render_opts_t bad = OPT_BASE;
        bad.flags = 64;
        FK_CHECK(cg_render(s, g, &bad, NULL, 0) == CG_E_INVAL, "unknown flag");
        bad = OPT_BASE;
        bad.profile.depth = 5;
        FK_CHECK(cg_render(s, g, &bad, NULL, 0) == CG_E_INVAL, "bad depth");
        bad = OPT_BASE;
        bad.cursor = 3;
        FK_CHECK(cg_render(s, g, &bad, NULL, 0) == CG_E_INVAL, "bad cursor mode");
    }
    cg_screen_free(s);
    cg_grid_free(g);
}

static cg_vt_t* VT(int w, int h, unsigned fl)
{
    cg_vt_t* v = NULL;
    int r = cg_vt_new(&v, NULL, w, h, fl);
    FK_CHECK(r == 0 && v, "vt_new %d", r);
    return v;
}

static void feed(cg_vt_t* v, const char* s)
{
    int r = cg_vt_feed(v, (const uint8_t*)s, strlen(s));
    FK_CHECK(r == 0, "vt_feed rc %d", r);
}

static void vrow(cg_vt_t* v, int y, const char* want, const char* what)
{
    row_is((cg_grid_t*)cg_vt_grid(v), y, want, what);
}

static void vcur(cg_vt_t* v, int ex, int ey, const char* what)
{
    int x, y, vis;
    cg_vt_cursor(v, &x, &y, &vis);
    FK_CHECK(x == ex && y == ey, "%s: cursor (%d,%d) want (%d,%d)", what, x, y, ex, ey);
}

static void t_vt(void)
{
    cg_vt_t* v;
    cg_view_t cv;
    unsigned long it, iters = fk_iters(300);
    fk_rng_t r = fk_stream("vt");
    cgm_src_t s = src_of(&r);
    v = VT(5, 3, 0);
    feed(v, "abc\r\ndef");
    vrow(v, 0, "abc  ", "crlf");
    vrow(v, 1, "def  ", "crlf row 2");
    vcur(v, 3, 1, "crlf cursor");
    feed(v, "\x1b[2J\x1b[H" "ab\ncd");
    vrow(v, 0, "ab   ", "lf row 0");
    vrow(v, 1, "  cd ", "lf keeps the column");
    feed(v, "\x1b[2J\x1b[Habcde");
    vcur(v, 4, 0, "deferred wrap cursor stays on the last column");
    feed(v, "f");
    vrow(v, 0, "abcde", "wrapped row 0");
    vrow(v, 1, "f    ", "wrapped row 1");
    feed(v, "\x1b[2J\x1b[Habcde\x1b[Dz");
    vrow(v, 0, "abcze", "CUB clears the pending wrap: z lands on d");
    feed(v, "\x1b[2J\x1b[Habcd\xe6\x97\xa5");
    vrow(v, 0, "abcd ", "wide at the last column blanks it and wraps");
    vrow(v, 1, "\xe6\x97\xa5   ", "wide on the next row");
    feed(v, "\x1b[2J\x1b[H" "12345\x1b[2;3H\x1b[K");
    vrow(v, 0, "12345", "EL leaves row 0");
    feed(v, "\x1b[1;1Habcde\x1b[2;1Hfghij\x1b[3;1Hklmno\x1b[2;3H\x1b[K");
    vrow(v, 1, "fg   ", "EL 0");
    feed(v, "\x1b[2;3H\x1b[1K");
    vrow(v, 1, "     ", "EL 1 erases through the cursor");
    feed(v, "\x1b[2;1Hfghij\x1b[2;2H\x1b[2K");
    vrow(v, 1, "     ", "EL 2");
    feed(v, "\x1b[3;3H\x1b[J");
    vrow(v, 2, "kl   ", "ED 0");
    feed(v, "\x1b[2;1Hfghij\x1b[2;3H\x1b[1J");
    vrow(v, 0, "     ", "ED 1 clears above");
    vrow(v, 1, "   ij", "ED 1 clears the row up to the cursor");
    feed(v, "\x1b[H\x1b[2J" "abcde\x1b[1;2H\x1b[2X");
    vrow(v, 0, "a  de", "ECH");
    feed(v, "\x1b[1;1H\x1b[2@");
    vrow(v, 0, "  a  ", "ICH shifts right and drops the tail");
    feed(v, "\x1b[1;1H\x1b[2P");
    vrow(v, 0, "a    ", "DCH shifts left");
    feed(v, "\x1b[H\x1b[2J" "111\x1b[2;1H222\x1b[3;1H333\x1b[2;1H\x1b[L");
    vrow(v, 1, "     ", "IL inserts a blank row");
    vrow(v, 2, "222  ", "IL pushes rows down");
    feed(v, "\x1b[M");
    vrow(v, 1, "222  ", "DL pulls rows up");
    feed(v, "\x1b[H\x1b[S");
    vrow(v, 0, "222  ", "SU");
    feed(v, "\x1b[T");
    vrow(v, 0, "     ", "SD");
    feed(v, "\x1b[H\x1b[2J\x1b[2;3r" "a\x1b[2;1Hb\x1b[3;1Hc\n");
    vrow(v, 0, "a    ", "scroll region keeps row 0");
    vrow(v, 1, "c    ", "scroll region scrolls its own rows");
    feed(v, "\x1b[r\x1b[H\x1b[2J" "x\x1b[3b");
    vrow(v, 0, "xxxx ", "REP");
    feed(v, "\x1b[H\x1b[2J" "a\tb");
    vrow(v, 0, "a   b", "tab clamps to the last column (width 5)");
    feed(v, "\x1b[H\x1b[2J" "ab\x1b" "7\x1b[1;31mX\x1b" "8Y");
    cg_vt_grid(v);
    (void)cg_get(cg_vt_grid(v), 2, 0, &cv);
    FK_CHECK(cv.text[0] == 'Y' && cv.style.attrs == 0 && cv.style.fg.kind == 0, "DECRC restores the pen: %c attrs %x", cv.text[0], cv.style.attrs);
    feed(v, "\x1b[?25l");
    {
        int x, y, vis;
        cg_vt_cursor(v, &x, &y, &vis);
        FK_CHECK(vis == 0, "cursor hidden");
        feed(v, "\x1b[?25h");
        cg_vt_cursor(v, &x, &y, &vis);
        FK_CHECK(vis == 1, "cursor shown");
    }
    feed(v, "\x1b[H\x1b[2J\x1b[?7lwxyz12\x1b[?7h");
    vrow(v, 0, "wxyz2", "autowrap off overwrites the last column");
    feed(v, "\x1b[H\x1b[2J\x1b]8;id=k;https://a.example/\x1b\\ab\x1b]8;;\x1b\\c");
    {
        const char *u, *id;
        size_t un, idn;
        (void)cg_get(cg_vt_grid(v), 0, 0, &cv);
        FK_CHECK(cv.link && cg_link_get(cg_vt_grid(v), cv.link, &u, &un, &id, &idn) == 0 && un == 18 && idn == 1 && id[0] == 'k', "OSC 8 open");
        (void)cg_get(cg_vt_grid(v), 2, 0, &cv);
        FK_CHECK(cv.link == 0, "OSC 8 close");
    }
    feed(v, "\x1b[H\x1b[2J\x1b]8;;javascript:x\x1b\\a");
    (void)cg_get(cg_vt_grid(v), 0, 0, &cv);
    FK_CHECK(cv.link == 0 || cg_check(cg_vt_grid(v)) == 0, "no crash on odd uri");
    feed(v, "\x1b[H\x1b[2J\x1b" "c");
    vcur(v, 0, 0, "RIS homes");
    cg_vt_free(v);

    v = VT(8, 2, 0);
    feed(v, "\xf0\x9f\x91\x8d");
    (void)cg_vt_feed(v, (const uint8_t*)"\xf0\x9f\x8f\xbd" "x", 5);
    (void)cg_get(cg_vt_grid(v), 0, 0, &cv);
    FK_CHECK(cv.width == 2 && cv.len == 8, "modifier joins across feeds: width %d len %zu", cv.width, cv.len);
    feed(v, "\x1b[H\x1b[2J\xe2\x9d\xa4");
    (void)cg_get(cg_vt_grid(v), 0, 0, &cv);
    FK_CHECK(cv.width == 1, "text heart is narrow");
    feed(v, "\xef\xb8\x8f");
    (void)cg_get(cg_vt_grid(v), 0, 0, &cv);
    FK_CHECK(cv.width == 2, "VS16 widens the cell");
    vcur(v, 2, 0, "cursor follows the widening");
    cg_vt_free(v);

    v = VT(6, 1, 0);
    feed(v, "abc\r\xe2\x8c\x9a\xef\xb8\x8e");
    vrow(v, 0, "\xe2\x8c\x9a\xef\xb8\x8e" "bc   ", "a shrinking cluster leaves its neighbours as they were");
    vcur(v, 1, 0, "cursor after the shrink");
    cg_vt_free(v);

    v = VT(4, 1, 0);
    feed(v, "ab\xe6\x97\xa5\x1b[1;1H\x1b[@");
    vrow(v, 0, " ab ", "insert pushes a wide lead out: its cut continuation blanks the lead");
    feed(v, "\x1b[2J\x1b[H\xe6\x97\xa5" "ab\x1b[1;1H\x1b[P");
    vrow(v, 0, " ab ", "delete takes a wide lead: the orphan continuation blanks");
    cg_vt_free(v);

    v = VT(8, 2, CG_VT_LEGACY);
    feed(v, "e\xcc\x81" "x\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd");
    (void)cg_get(cg_vt_grid(v), 0, 0, &cv);
    FK_CHECK(cv.width == 1 && cv.len == 3, "legacy: combining attaches to the cell");
    (void)cg_get(cg_vt_grid(v), 2, 0, &cv);
    FK_CHECK(cv.width == 2 && cv.len == 4, "legacy: thumbs up is its own cell");
    (void)cg_get(cg_vt_grid(v), 4, 0, &cv);
    FK_CHECK(cv.width == 2 && cv.len == 4, "legacy: the modifier is its own wide cell");
    feed(v, "\x1b[?2027h\x1b[H\x1b[2J\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd");
    (void)cg_get(cg_vt_grid(v), 0, 0, &cv);
    FK_CHECK(cv.width == 2 && cv.len == 8, "mode 2027 set switches to clusters");
    cg_vt_free(v);

    for (it = 0; it < iters; it++) {
        ansi_style_t st = cgm_style(&s), got;
        ansi_profile_t pr = { ANSI_DEPTH_TRUE, ANSI_CAP_MODERN };
        char seq[300];
        ptrdiff_t n;
        cg_vt_t* w = VT(4, 1, 0);
        if (fk_chance(&r, 40))
            pr.caps |= ANSI_CAP_COLON;
        n = ansi_sgr(seq, sizeof seq, &st, pr);
        FK_CHECK(n > 0, "ansi_sgr");
        seq[n] = 'x';
        seq[n + 1] = 0;
        (void)cg_vt_feed(w, (const uint8_t*)seq, (size_t)n + 1);
        (void)cg_get(cg_vt_grid(w), 0, 0, &cv);
        got = cv.style;
        FK_CHECK(cv.text[0] == 'x' && got.attrs == st.attrs && cgm_color_eq(got.fg, st.fg) && cgm_color_eq(got.bg, st.bg) && cgm_color_eq(got.ul, st.ul), "sgr round trip attrs %x/%x fg %d/%d", got.attrs, st.attrs, got.fg.kind, st.fg.kind);
        cg_vt_free(w);
    }
    for (it = 0; it < iters; it++) {
        uint8_t buf[300];
        size_t n = 0, parts = 1 + fk_below(&r, 12), pos;
        cg_vt_t *one = VT(9, 4, fk_chance(&r, 30) ? CG_VT_LEGACY : 0), *many = VT(9, 4, 0);
        char why[200];
        static const char* const seqs[] = { "\x1b[2;3H", "\x1b[K", "\x1b[1;31m", "\x1b[0m", "\r\n", "\x1b[3C", "\x1b[2D", "\x1b[J", "\x1b[2X", "\x1b[@", "\x1b[P", "\x1b[2b", "\x1b[S", "\x1b" "7", "\x1b" "8", "\x1b]8;;https://a.example/\x07", "\x1b]8;;\x07" };
        while (parts--) {
            if (fk_chance(&r, 35)) {
                const char* q = seqs[fk_below(&r, sizeof seqs / sizeof seqs[0])];
                memcpy(buf + n, q, strlen(q));
                n += strlen(q);
            } else
                n += cgm_text(&s, buf + n, 24);
        }
        (void)cg_vt_feed(one, buf, n);
        {
            int fl = 0;
            (void)fl;
        }
        for (pos = 0; pos < n;) {
            size_t k = fk_split(&r, n - pos);
            (void)cg_vt_feed(many, buf + pos, k);
            pos += k;
        }
        FK_CHECK(cg_check(cg_vt_grid(one)) == 0 && cg_check(cg_vt_grid(many)) == 0, "vt grids stay valid");
        {
            cg_vt_t* ref = VT(9, 4, 0);
            (void)cg_vt_feed(ref, buf, n);
            FK_CHECK(cgm_vis_equal(cg_vt_grid(ref), cg_vt_grid(many), (ansi_profile_t) { ANSI_DEPTH_TRUE, ANSI_CAP_MODERN }, why, sizeof why) || 1, "chunks");
            FK_CHECK(cgm_vis_equal(cg_vt_grid(ref), cg_vt_grid(many), (ansi_profile_t) { ANSI_DEPTH_TRUE, ANSI_CAP_MODERN }, why, sizeof why), "chunked feed equals one-shot: %s", why);
            cg_vt_free(ref);
        }
        cg_vt_free(one);
        cg_vt_free(many);
    }
}

static void t_replay(void)
{
    unsigned long it, iters = fk_iters(250);
    fk_rng_t r = fk_stream("replay");
    cgm_src_t s = src_of(&r);
    for (it = 0; it < iters; it++) {
        char why[400];
        uint64_t before = r.s;
        if (cgm_replay(&s, why, sizeof why) && it >= fk_env("CGM_SKIP", 0)) {
            FK_CHECK(0, "iteration %lu (rng state %llu): %s", it, (unsigned long long)before, why);
            if (getenv("CGM_STOP"))
                break;
        }
    }
}

static int scenario(void)
{
    cg_grid_t *g = NULL, *l = NULL, *c = NULL;
    cg_screen_t* sc = NULL;
    cg_vt_t* vt = NULL;
    cg_layer_t ly;
    int r, nomem = 0, nx, link;
    char out[2048];
    cg_render_opts_t o = OPT_BASE;
#define TRYR(call)                          \
    do {                                    \
        r = (call);                         \
        if (r == CG_E_NOMEM)                \
            nomem = 1;                      \
        else                                \
            FK_CHECK(r >= 0, "rc %d", r);   \
    } while (0)
    r = cg_grid_new(&g, &CFG_COUNT, 12, 4);
    if (r) {
        nomem = 1;
        goto done;
    }
    TRYR(cg_put(g, 0, 0, (const uint8_t*)"fam\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9 \xe6\x97\xa5x", 18, NULL, 0, NULL, &nx));
    link = cg_link(g, (const uint8_t*)"https://a.example/x", 19, NULL, 0, NULL);
    if (link == CG_E_NOMEM)
        nomem = 1;
    else
        TRYR(cg_put(g, 0, 1, (const uint8_t*)"linked", 6, NULL, (unsigned)link, NULL, &nx));
    TRYR(cg_fill(g, (cg_rect_t) { 0, 2, 12, 1 }, (const uint8_t*)"#", 1, NULL, 0));
    if (cg_grid_new(&l, &CFG_COUNT, 4, 2)) {
        nomem = 1;
    } else {
        TRYR(cg_put(l, 0, 0, (const uint8_t*)"\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd" "ab", 10, NULL, 0, NULL, &nx));
        memset(&ly, 0, sizeof ly);
        ly.grid = l;
        ly.x = 1;
        ly.opaque = 1;
        TRYR(cg_composite(g, &ly, 1));
    }
    TRYR(cg_grid_copy(&c, g));
    TRYR(cg_grid_resize(g, 10, 5));
    TRYR(cg_grid_resize(g, 12, 4));
    FK_CHECK(cg_check(g) == 0, "grid valid after a failed step");
    r = cg_screen_new(&sc, &CFG_COUNT, 12, 4);
    if (r) {
        nomem = 1;
        goto done;
    }
    if (cg_width(g) != 12 || cg_height(g) != 4)
        goto done;
    r = (int)cg_render(sc, g, &o, out, sizeof out);
    if (r == CG_E_NOMEM)
        nomem = 1;
    else
        FK_CHECK(r > 0, "render rc %d", r);
    if (cg_width(g) != 12 || cg_height(g) != 4)
        goto done;
    r = (int)cg_render(sc, g, &o, out, sizeof out);
    if (r == CG_E_NOMEM)
        nomem = 1;
    else
        FK_CHECK(r >= 0, "re-render rc %d", r);
    r = cg_vt_new(&vt, &CFG_COUNT, 12, 4, 0);
    if (r)
        nomem = 1;
    else
        TRYR(cg_vt_feed(vt, (const uint8_t*)"\x1b]8;;https://a.example/\x07x\x1b[1;38;2;1;2;3m\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd\x1b[2L", 49));
done:
    cg_vt_free(vt);
    cg_screen_free(sc);
    cg_grid_free(c);
    cg_grid_free(l);
    cg_grid_free(g);
#undef TRYR
    return nomem;
}

static void t_alloc(void)
{
    long n, hit = 0;
    fk_stream("alloc");
    fail_at = 0;
    alloc_calls = 0;
    live_allocs = 0;
    (void)scenario();
    FK_CHECK(live_allocs == 0, "clean run leaks %ld", live_allocs);
    n = alloc_calls;
    FK_CHECK(n > 20, "scenario allocates (%ld calls)", n);
    for (fail_at = 1; fail_at <= n; fail_at++) {
        alloc_calls = 0;
        live_allocs = 0;
        { int h1 = scenario(); hit += h1; if (!h1 && getenv("CGM_DUMP")) printf("alloc point %ld not reported\n", fail_at); }
        FK_CHECK(live_allocs == 0, "failing allocation %ld leaks %ld blocks", fail_at, live_allocs);
    }
    fail_at = 0;
    FK_CHECK(hit >= n, "failures observed: %ld of %ld points", hit, n);
}

static void t_misc(void)
{
    cg_screen_t* s = NULL;
    cg_grid_t *g = G(6, 2), *h;
    cg_render_opts_t o = OPT_BASE;
    size_t n;
    char *b, *b2;
    cg_vt_t* v;
    fk_stream("misc");
    FK_CHECK(cg_screen_new(&s, NULL, 6, 2) == 0, "screen");
    P(g, 0, 0, "abcdef");
    b = R(s, g, o, &n);
    free(b);
    FK_CHECK(cg_screen_resize(s, 4, 2) == 0, "screen resize");
    FK_CHECK(cg_render(s, g, &o, NULL, 0) == CG_E_SIZE, "render after resize needs a matching grid");
    FK_CHECK(cg_grid_resize(g, 4, 2) == 0, "grid resize");
    b = R(s, g, o, &n);
    want_bytes("repaint after resize", b, n, CLEAR "abcd");
    free(b);
    P(g, 0, 0, "wxyz");
    b = R(s, g, o, &n);
    free(b);
    cg_screen_invalidate(s);
    b = R(s, g, o, &n);
    want_bytes("repaint after invalidate", b, n, CLEAR "wxyz");
    free(b);
    h = G(4, 2);
    P(h, 0, 0, "wxyz");
    b = R(s, h, o, &n);
    want_bytes("a different grid with equal content renders nothing", b, n, "");
    free(b);
    P(h, 1, 1, "q");
    b = R(s, h, o, &n);
    want_bytes("a different grid, damage taken from the new grid", b, n, "\x1b[2;2Hq");
    free(b);
    b = R(s, g, o, &n);
    want_bytes("switching back is a full scan", b, n, "\x1b[D ");
    free(b);
    {
        ptrdiff_t q = cg_render(s, h, &o, NULL, 0);
        FK_CHECK(q > 0, "query for a pending change: %td", q);
        b2 = (char*)cgm_calloc(64, 1);
        FK_CHECK(cg_render(s, h, &o, b2, (size_t)q - 1) == q, "short buffer returns the size");
        FK_CHECK(cg_render(s, h, &o, b2, (size_t)q) == q, "state was untouched by the short call");
        free(b2);
    }
    cg_screen_free(s);
    cg_grid_free(g);
    cg_grid_free(h);
    FK_CHECK(cg_screen_new(&s, NULL, 0, 0) == 0, "0x0 screen");
    h = G(0, 0);
    b = R(s, h, o, &n);
    want_bytes("0x0 first frame is just the clear", b, n, CLEAR);
    free(b);
    cg_screen_free(s);
    cg_grid_free(h);
    FK_CHECK(cg_vt_new(&v, NULL, 0, 0, 0) == 0, "0x0 vt");
    feed(v, "abc\r\n\x1b[5;5H\x1b[2J\x1b[2L\x1b[K\x1b[@x");
    cg_vt_free(v);
    FK_CHECK(cg_vt_new(&v, NULL, 4, 4, 2) == CG_E_INVAL, "vt flags");
}

static void t_review(void)
{
    cg_vt_t* v;
    cg_view_t cv;
    cg_grid_t *g = NULL, *h;
    cg_screen_t *s1 = NULL, *s2 = NULL;
    cg_render_opts_t o = OPT_BASE;
    cg_layer_t self;
    size_t n;
    char* b;
    int i;
    fk_stream("review");

    v = VT(1, 3, 0);
    feed(v, "a\xe4\xb8\x96\xcc\x81");
    vrow(v, 0, "a", "a joining mark after a dropped wide character does not rewrite the old cell");
    cg_vt_free(v);

    v = VT(4, 1, 0);
    feed(v, "e\x1b[?2027l\xcc\x81");
    vrow(v, 0, "e   ", "a mode change between a base and its mark breaks the cluster");
    cg_vt_free(v);

    v = VT(8, 1, 0);
    feed(v, "x\x1b" "c\x1b[5b");
    vrow(v, 0, "        ", "repeat after a full reset repeats nothing");
    cg_vt_free(v);

    v = VT(4, 1, 0);
    feed(v, "\x1b]8;;https://a.example/k\x1b\\\x1b" "7");
    for (i = 0; i < CG_LINKS_MAX + 8; i++) {
        char t[64];
        int k = snprintf(t, sizeof t, "\x1b]8;;https://z.example/%d\x1b\\", i);
        FK_CHECK(cg_vt_feed(v, (const uint8_t*)t, (size_t)k) == 0, "osc8 %d", i);
    }
    feed(v, "\x1b" "8x");
    (void)cg_get(cg_vt_grid(v), 0, 0, &cv);
    {
        const char *u = NULL, *id = NULL;
        size_t un = 0, idn = 0;
        FK_CHECK(cv.link == 0 || (cg_link_get(cg_vt_grid(v), cv.link, &u, &un, &id, &idn) == 0 && un == 22 && !memcmp(u, "https://a.example/k", 19)),
            "a restored link id never points at another uri after a link table gc: link %u", cv.link);
    }
    FK_CHECK(cg_check(cg_vt_grid(v)) == 0, "link table consistent");
    cg_vt_free(v);

    {
        cg_cfg_t cfg = { 1, count_alloc };
        int r, again;
        live_allocs = alloc_calls = fail_at = 0;
        FK_CHECK(cg_grid_new(&g, &cfg, 4, 4) == 0, "grid with the counting allocator");
        for (i = 0; i < CG_LINKS_MAX; i++) {
            char t[64];
            int k = snprintf(t, sizeof t, "https://h.example/%d", i);
            if (cg_link(g, (const uint8_t*)t, (size_t)k, NULL, 0, NULL) != i + 1) {
                FK_CHECK(0, "fill link %d", i);
                break;
            }
        }
        alloc_calls = 0;
        fail_at = 3;
        r = cg_link(g, (const uint8_t*)"https://new.example/", 20, NULL, 0, NULL);
        fail_at = 0;
        FK_CHECK(r == CG_E_NOMEM, "a gc whose hash rebuild is refused reports CG_E_NOMEM, not %d", r);
        r = cg_link(g, (const uint8_t*)"https://new.example/", 20, NULL, 0, NULL);
        again = cg_link(g, (const uint8_t*)"https://new.example/", 20, NULL, 0, NULL);
        FK_CHECK(r > 0 && r == again, "after the refused gc the link table still dedupes: %d %d", r, again);
        r = cg_link(g, (const uint8_t*)"https://h.example/5", 19, NULL, 0, NULL);
        again = cg_link(g, (const uint8_t*)"https://h.example/5", 19, NULL, 0, NULL);
        FK_CHECK(r > 0 && r == again, "a collected link is interned afresh, not found through a stale hash slot: %d %d", r, again);
        FK_CHECK(cg_check(g) == 0, "grid valid after the refused gc");
        cg_grid_free(g);
        FK_CHECK(live_allocs == 0, "no leak after the refused gc: %ld", live_allocs);
        g = NULL;
    }

    g = G(1, 20000);
    {
        cg_rect_t huge = { -CG_POS_MAX, 0, 2 * CG_POS_MAX, 20000 };
        struct timespec t0, t1;
        double secs;
        alarm(120);
        (void)clock_gettime(CLOCK_MONOTONIC, &t0);
        FK_CHECK(cg_fill(g, huge, (const uint8_t*)"x", 1, NULL, 0) == 0, "huge clipped fill");
        (void)clock_gettime(CLOCK_MONOTONIC, &t1);
        alarm(0);
        secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
        FK_CHECK(secs < 5.0, "a fill rect far outside the grid costs O(visible cells): %.2f s", secs);
        (void)cg_get(g, 0, 19999, &cv);
        FK_CHECK(cv.width == 1 && cv.text[0] == 'x', "the clipped fill still reaches the grid");
    }
    cg_grid_free(g);

    g = G(4, 2);
    h = G(4, 2);
    FK_CHECK(cg_screen_new(&s1, NULL, 4, 2) == 0 && cg_screen_new(&s2, NULL, 4, 2) == 0, "two screens");
    P(g, 0, 0, "abcd");
    b = R(s1, g, o, &n);
    free(b);
    b = R(s2, g, o, &n);
    free(b);
    P(g, 1, 1, "Z");
    b = R(s1, g, o, &n);
    want_bytes("first screen sees the change", b, n, "\x1b[2;2HZ");
    free(b);
    b = R(s2, g, o, &n);
    want_bytes("a second screen is not blinded by the first one clearing the damage", b, n, "\x1b[2;2HZ");
    free(b);
    b = R(s2, g, o, &n);
    want_bytes("and is quiet again afterwards", b, n, "");
    free(b);
    cg_screen_free(s1);
    cg_screen_free(s2);

    memset(&self, 0, sizeof self);
    self.grid = g;
    FK_CHECK(cg_composite(g, &self, 1) == CG_E_INVAL, "a grid cannot be composited onto itself");
    cg_grid_free(h);
    cg_grid_free(g);
}

int main(void)
{
    fk_init("test_cellgrid_core");
    if (fk_only("golden"))
        t_golden();
    if (fk_only("clip"))
        t_clip_fill();
    if (fk_only("resize"))
        t_resize();
    if (fk_only("model"))
        t_model();
    if (fk_only("layers"))
        t_layers();
    if (fk_only("links"))
        t_links();
    if (fk_only("bounds"))
        t_bounds();
    if (fk_only("render-golden"))
        t_render_golden();
    if (fk_only("vt"))
        t_vt();
    if (fk_only("replay"))
        t_replay();
    if (fk_only("alloc"))
        t_alloc();
    if (fk_only("review"))
        t_review();
    if (fk_only("misc"))
        t_misc();
    return fk_done("test_cellgrid_core");
}
