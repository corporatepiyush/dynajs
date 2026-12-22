/*
 * test_layout_core.c -- src/core/layout (dyn-layout.h): flex-style row/column constraint solver behind dyna:term layout.
 *
 * Sources: CSS Flexible Box Layout 1 section 9.7 (resolving flexible lengths: freeze violations, distribute the rest by flex factor),
 * the Cassowary-free integer rule of ratatui layout (Constraint::Length/Percentage/Ratio/Min/Max/Fill, Flex::SpaceBetween/Around/Evenly),
 * and largest-remainder apportionment (Hamilton method, ties to the lower index) for every rounding.
 *
 * [golden]   hand-computed boxes: fill apportionment, percent+gap shrink, min/max water filling, truncation, every justify mode,
 *            cross alignment, borders and padding, nested trees.
 * [model]    random trees (up to 40 nodes, small and 2^30-1 sizes) against an independent model (iterative CSS freeze loop for fill,
 *            __int128 arithmetic, per-parent arrays) on every box and inner box.
 * [props]    children inside the parent's inner box, sizes >= 0, siblings never overlap, children in order, determinism (scratch and output
 *            pre-filled with other bytes), fill children summing to the free space exactly when nothing is capped.
 * [invalid]  every field out of range is LY_E_INVAL, bad parent links, area limits LY_E_RANGE, scratch one byte short LY_E_SIZE, n = 0.
 * [limits]   16 children of LY_SIZE_MAX (128-bit shrink path), 100000 fill children, a 20000 deep chain, LY_NODES_MAX + 1.
 * Seeded property loops (tests/lib/dyn-fuzzkit.h): DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS multiplies every loop.
 * MUTANTS: L1 ly-solve.c shrink uses a plain 64-bit D * rj; L2 ly-solve.c largest remainder ties go to the higher index;
 *   L3 ly-solve.c fill sweep ignores max; L4 ly-solve.c truncation does not clip the gap; L5 ly-solve.c justify around gives inner slots weight 1;
 *   L6 ly-solve.c center offset rounds up; L7 ly-solve.c percent rounds up; L8 ly-solve.c inner box ignores the left border; L9 ly-solve.c cross end alignment off by one.
 */
#include "dyn-layout.h"

#include "../lib/dyn-fuzzkit.h"
#include "ly-model.h"

static uint32_t below_cb(void* ud, uint32_t n)
{
    return fk_below((fk_rng_t*)ud, n);
}

static lym_src_t src_of(fk_rng_t* r)
{
    lym_src_t s;
    s.below = below_cb;
    s.ud = r;
    return s;
}

static ly_size_t Z(int kind, int a, int b)
{
    ly_size_t z;
    memset(&z, 0, sizeof z);
    z.kind = (uint8_t)kind;
    z.a = a;
    z.b = b;
    z.max = LY_NO_MAX;
    return z;
}

static ly_size_t ZMM(ly_size_t z, int min, int max)
{
    z.min = min;
    z.max = max;
    return z;
}

static ly_node_t N(int parent, ly_size_t main)
{
    ly_node_t n;
    memset(&n, 0, sizeof n);
    n.parent = parent;
    n.main = main;
    n.cross = Z(LY_FILL, 1, 0);
    n.align_self = LY_INHERIT;
    return n;
}

static int solve_n(const ly_node_t* nd, size_t n, ly_rect_t area, ly_box_t* out)
{
    size_t sc = ly_scratch_size(n);
    void* mem = lym_calloc(sc, 1);
    int r = ly_solve(nd, n, area, out, mem, sc);
    free(mem);
    return r;
}

static int expect_boxes(const char* what, const ly_node_t* nd, size_t n, ly_rect_t area, const ly_rect_t* want)
{
    ly_box_t out[64];
    size_t i;
    int r = solve_n(nd, n, area, out), bad = 0;
    FK_CHECK(r == 0, "%s: rc %d", what, r);
    for (i = 0; i < n && r == 0; i++)
        if (out[i].box.x != want[i].x || out[i].box.y != want[i].y || out[i].box.w != want[i].w || out[i].box.h != want[i].h) {
            FK_CHECK(0, "%s: node %zu got (%d,%d,%d,%d) want (%d,%d,%d,%d)", what, i, out[i].box.x, out[i].box.y, out[i].box.w, out[i].box.h, want[i].x, want[i].y, want[i].w, want[i].h);
            bad = 1;
        }
    return !bad;
}

static void t_golden(void)
{
    ly_node_t nd[8];
    ly_rect_t area = { 0, 0, 80, 24 };
    fk_stream("golden");
    nd[0] = N(-1, Z(LY_FILL, 1, 0));
    nd[1] = N(0, Z(LY_FIXED, 10, 0));
    nd[2] = N(0, Z(LY_FILL, 1, 0));
    nd[3] = N(0, Z(LY_FILL, 2, 0));
    {
        ly_rect_t w[4] = { { 0, 0, 80, 24 }, { 0, 0, 10, 24 }, { 10, 0, 23, 24 }, { 33, 0, 47, 24 } };
        expect_boxes("fixed + fill 1:2 over 70 -> 23 + 47 (remainders 1,2)", nd, 4, area, w);
    }
    nd[0] = N(-1, Z(LY_FILL, 1, 0));
    nd[0].border = 15;
    nd[0].pad[0] = 1;
    nd[0].pad[1] = 2;
    nd[0].pad[2] = 3;
    nd[0].pad[3] = 4;
    nd[1] = N(0, Z(LY_FILL, 1, 0));
    {
        ly_rect_t w[2] = { { 0, 0, 20, 10 }, { 5, 2, 12, 4 } };
        expect_boxes("border + padding inner box", nd, 2, (ly_rect_t) { 0, 0, 20, 10 }, w);
    }
    nd[0] = N(-1, Z(LY_FILL, 1, 0));
    nd[0].gap = 2;
    nd[1] = N(0, Z(LY_PERCENT, 50, 0));
    nd[2] = N(0, Z(LY_PERCENT, 50, 0));
    {
        ly_rect_t w[3] = { { 0, 0, 21, 5 }, { 0, 0, 9, 5 }, { 11, 0, 10, 5 } };
        expect_boxes("percent 50+50 gap 2 in 21: 10+10 > 19 shrinks the first", nd, 3, (ly_rect_t) { 0, 0, 21, 5 }, w);
    }
    nd[0] = N(-1, Z(LY_FILL, 1, 0));
    nd[1] = N(0, ZMM(Z(LY_FILL, 1, 0), 0, 10));
    nd[2] = N(0, Z(LY_FILL, 1, 0));
    nd[3] = N(0, Z(LY_FILL, 2, 0));
    {
        ly_rect_t w[4] = { { 0, 0, 100, 1 }, { 0, 0, 10, 1 }, { 10, 0, 30, 1 }, { 40, 0, 60, 1 } };
        expect_boxes("fill max 10 freezes, 90 shared 1:2", nd, 4, (ly_rect_t) { 0, 0, 100, 1 }, w);
    }
    nd[1] = N(0, ZMM(Z(LY_FILL, 1, 0), 50, LY_NO_MAX));
    {
        ly_rect_t w[4] = { { 0, 0, 100, 1 }, { 0, 0, 50, 1 }, { 50, 0, 17, 1 }, { 67, 0, 33, 1 } };
        expect_boxes("fill min 50 freezes, 50 shared 1:2 -> 17 + 33", nd, 4, (ly_rect_t) { 0, 0, 100, 1 }, w);
    }
    {
        int j, modes[6] = { LY_START, LY_END, LY_CENTER, LY_BETWEEN, LY_AROUND, LY_EVENLY };
        static const int xs10[6][3] = { { 0, 2, 4 }, { 4, 6, 8 }, { 2, 4, 6 }, { 0, 4, 8 }, { 1, 4, 7 }, { 1, 4, 7 } };
        static const int xs11[6][3] = { { 0, 2, 4 }, { 5, 7, 9 }, { 2, 4, 6 }, { 0, 5, 9 }, { 1, 5, 8 }, { 2, 5, 8 } };
        for (j = 0; j < 6; j++) {
            ly_rect_t w[4];
            int c, wd;
            for (wd = 10; wd <= 11; wd++) {
                const int* xs = wd == 10 ? xs10[j] : xs11[j];
                nd[0] = N(-1, Z(LY_FILL, 1, 0));
                nd[0].justify = (uint8_t)modes[j];
                w[0] = (ly_rect_t) { 0, 0, wd, 1 };
                for (c = 1; c <= 3; c++) {
                    nd[c] = N(0, Z(LY_FIXED, 2, 0));
                    w[c] = (ly_rect_t) { xs[c - 1], 0, 2, 1 };
                }
                {
                    char what[80];
                    snprintf(what, sizeof what, "justify %d width %d three fixed 2", modes[j], wd);
                    expect_boxes(what, nd, 4, (ly_rect_t) { 0, 0, wd, 1 }, w);
                }
            }
        }
    }
    {
        int al, ys[3] = { 0, 6, 3 };
        for (al = 0; al < 3; al++) {
            ly_rect_t w[2];
            nd[0] = N(-1, Z(LY_FILL, 1, 0));
            nd[0].dir = LY_COLUMN;
            nd[0].align = (uint8_t)al;
            nd[1] = N(0, Z(LY_FIXED, 1, 0));
            nd[1].cross = Z(LY_FIXED, 4, 0);
            w[0] = (ly_rect_t) { 0, 0, 10, 3 };
            w[1] = (ly_rect_t) { ys[al], 0, 4, 1 };
            expect_boxes("column cross alignment", nd, 2, (ly_rect_t) { 0, 0, 10, 3 }, w);
        }
        nd[0].align = LY_START;
        nd[1].align_self = LY_END;
        {
            ly_rect_t w[2] = { { 0, 0, 10, 3 }, { 6, 0, 4, 1 } };
            expect_boxes("align_self overrides align", nd, 2, (ly_rect_t) { 0, 0, 10, 3 }, w);
        }
    }
    nd[0] = N(-1, Z(LY_FILL, 1, 0));
    nd[0].gap = 1;
    nd[1] = N(0, Z(LY_FIXED, 6, 0));
    nd[2] = N(0, Z(LY_FIXED, 6, 0));
    {
        ly_rect_t w[3] = { { 0, 0, 10, 2 }, { 0, 0, 4, 2 }, { 5, 0, 5, 2 } };
        expect_boxes("6+6 gap 1 in 10 shrinks 2+1", nd, 3, (ly_rect_t) { 0, 0, 10, 2 }, w);
    }
    nd[1].main = ZMM(Z(LY_FIXED, 6, 0), 6, LY_NO_MAX);
    nd[2].main = ZMM(Z(LY_FIXED, 6, 0), 6, LY_NO_MAX);
    {
        ly_rect_t w[3] = { { 0, 0, 10, 2 }, { 0, 0, 6, 2 }, { 7, 0, 3, 2 } };
        expect_boxes("unshrinkable 6+6 gap 1 in 10: the last is cut to 3", nd, 3, (ly_rect_t) { 0, 0, 10, 2 }, w);
    }
    nd[0] = N(-1, Z(LY_FILL, 1, 0));
    nd[1] = N(0, Z(LY_FILL, 1, 0));
    nd[1].dir = LY_COLUMN;
    nd[1].border = LY_B_TOP | LY_B_BOTTOM;
    nd[2] = N(1, Z(LY_FILL, 1, 0));
    nd[3] = N(1, Z(LY_FIXED, 2, 0));
    {
        ly_rect_t w[4] = { { 5, 7, 30, 12 }, { 5, 7, 30, 12 }, { 5, 8, 30, 8 }, { 5, 16, 30, 2 } };
        expect_boxes("nested column with top and bottom border, area offset", nd, 4, (ly_rect_t) { 5, 7, 30, 12 }, w);
    }
}

static void t_model(void)
{
    fk_rng_t r = fk_stream("model");
    lym_src_t s = src_of(&r);
    unsigned long it, iters = fk_iters(30000);
    ly_node_t nd[40];
    ly_box_t out[40];
    lym_rect_t mb[40], mi[40];
    for (it = 0; it < iters; it++) {
        int big = fk_below(&r, 6) == 0;
        size_t n = lym_gen(&s, nd, 40, big), sc, i;
        ly_rect_t area;
        void* mem;
        int rc;
        char why[200];
        area.x = (int32_t)fk_below(&r, 101) - 50;
        area.y = (int32_t)fk_below(&r, 101) - 50;
        area.w = big ? (int32_t)(LY_SIZE_MAX - fk_below(&r, 3) * fk_below(&r, 1000)) : (int32_t)fk_below(&r, 121);
        area.h = big ? (int32_t)(LY_SIZE_MAX - fk_below(&r, 3) * fk_below(&r, 1000)) : (int32_t)fk_below(&r, 61);
        if (big && fk_below(&r, 2)) {
            area.x = (int32_t)fk_below(&r, 2) ? LY_SIZE_MAX - (int32_t)fk_below(&r, 3) : -LY_SIZE_MAX + (int32_t)fk_below(&r, 3);
            area.y = -area.x;
        }
        sc = ly_scratch_size(n);
        mem = lym_calloc(sc, 1);
        memset(mem, (int)fk_below(&r, 256), sc);
        memset(out, (int)fk_below(&r, 256), sizeof out);
        rc = ly_solve(nd, n, area, out, mem, sc);
        FK_CHECK(rc == 0, "iteration %lu: rc %d for %zu nodes", it, rc, n);
        if (rc == 0) {
            lym_solve_model(nd, n, (lym_rect_t) { area.x, area.y, area.w, area.h }, mb, mi);
            if (!lym_same(out, mb, mi, n, why, sizeof why))
                FK_CHECK(0, "iteration %lu (%zu nodes, big %d): %s", it, n, big, why);
            if (!lym_props(nd, n, out, why, sizeof why))
                FK_CHECK(0, "iteration %lu property: %s", it, why);
            {
                ly_box_t again[40];
                memset(mem, 0x5a, sc);
                memset(again, 0xa5, sizeof again);
                rc = ly_solve(nd, n, area, again, mem, sc);
                for (i = 0; i < n; i++)
                    if (memcmp(&again[i], &out[i], sizeof again[i]) || rc)
                        FK_CHECK(0, "iteration %lu: not deterministic at node %zu", it, i);
            }
        }
        free(mem);
    }
}

static void t_sum(void)
{
    fk_rng_t r = fk_stream("sum");
    unsigned long it, iters = fk_iters(20000);
    for (it = 0; it < iters; it++) {
        ly_node_t nd[20];
        ly_box_t out[20];
        size_t k = 1 + fk_below(&r, 19), i;
        int gap = (int)fk_below(&r, 4), tm = (int)fk_below(&r, 200), fixed_sum = 0, row = (int)fk_below(&r, 2), wsum = 0;
        int64_t total = 0, lo = 1 << 30, hi = -1;
        nd[0] = N(-1, Z(LY_FILL, 1, 0));
        nd[0].dir = (uint8_t)(row ? LY_ROW : LY_COLUMN);
        nd[0].gap = gap;
        for (i = 1; i <= k; i++) {
            int w = 1 + (int)fk_below(&r, 5);
            if (fk_below(&r, 4) == 0) {
                int f = (int)fk_below(&r, 10);
                nd[i] = N(0, Z(LY_FIXED, f, 0));
                fixed_sum += f;
            } else {
                nd[i] = N(0, Z(LY_FILL, w, 0));
                wsum += w;
            }
        }
        if (!wsum || fixed_sum + gap * (int)(k - 1) > tm)
            continue;
        FK_CHECK(solve_n(nd, k + 1, (ly_rect_t) { 0, 0, row ? tm : 7, row ? 7 : tm }, out) == 0, "solve");
        for (i = 1; i <= k; i++) {
            int64_t sz = row ? out[i].box.w : out[i].box.h;
            total += sz;
            if (nd[i].main.kind == LY_FILL) {
                int64_t share = (int64_t)(tm - fixed_sum - gap * (int)(k - 1)) * nd[i].main.a;
                int64_t fl = share / wsum;
                FK_CHECK(sz == fl || sz == fl + 1, "fill %zu size %lld not floor/ceil of %lld/%d", i, (long long)sz, (long long)share, wsum);
                if (sz < lo)
                    lo = sz;
                if (sz > hi)
                    hi = sz;
            }
        }
        FK_CHECK(total + gap * (int)(k - 1) == tm, "children %lld + gaps != parent %d", (long long)total, tm);
        (void)lo;
        (void)hi;
    }
}

static void t_invalid(void)
{
    ly_node_t nd[3], bad[3];
    ly_box_t out[3];
    ly_rect_t area = { 0, 0, 10, 10 };
    int k;
    char scratch[4096];
    fk_stream("invalid");
    nd[0] = N(-1, Z(LY_FILL, 1, 0));
    nd[1] = N(0, Z(LY_FILL, 1, 0));
    nd[2] = N(0, Z(LY_FILL, 1, 0));
    FK_CHECK(ly_solve(nd, 3, area, out, scratch, sizeof scratch) == 0, "base case");
    FK_CHECK(ly_solve(NULL, 0, area, NULL, NULL, 0) == 0, "n = 0 needs nothing");
    FK_CHECK(ly_scratch_size((size_t)LY_NODES_MAX + 1) == 0, "scratch size above the limit is 0");
    FK_CHECK(ly_scratch_size(3) <= sizeof scratch, "scratch size small");
    FK_CHECK(ly_solve(nd, 3, area, out, scratch, ly_scratch_size(3) - 1) == LY_E_SIZE, "scratch one byte short");
    FK_CHECK(ly_solve(nd, 3, area, out, scratch, ly_scratch_size(3)) == 0, "scratch exact");
    FK_CHECK(ly_solve(nd, (size_t)LY_NODES_MAX + 1, area, out, scratch, sizeof scratch) == LY_E_RANGE, "n above LY_NODES_MAX");
    FK_CHECK(ly_solve(nd, 3, (ly_rect_t) { 0, 0, -1, 1 }, out, scratch, sizeof scratch) == LY_E_RANGE, "w -1");
    FK_CHECK(ly_solve(nd, 3, (ly_rect_t) { 0, 0, 1, -1 }, out, scratch, sizeof scratch) == LY_E_RANGE, "h -1");
    FK_CHECK(ly_solve(nd, 3, (ly_rect_t) { 0, 0, LY_SIZE_MAX + 1, 1 }, out, scratch, sizeof scratch) == LY_E_RANGE, "w max+1");
    FK_CHECK(ly_solve(nd, 3, (ly_rect_t) { 0, 0, LY_SIZE_MAX, LY_SIZE_MAX }, out, scratch, sizeof scratch) == 0, "w,h max");
    FK_CHECK(ly_solve(nd, 3, (ly_rect_t) { LY_SIZE_MAX + 1, 0, 1, 1 }, out, scratch, sizeof scratch) == LY_E_RANGE, "x max+1");
    FK_CHECK(ly_solve(nd, 3, (ly_rect_t) { -LY_SIZE_MAX - 1, 0, 1, 1 }, out, scratch, sizeof scratch) == LY_E_RANGE, "x -max-1");
    FK_CHECK(ly_solve(nd, 3, (ly_rect_t) { 0, LY_SIZE_MAX + 1, 1, 1 }, out, scratch, sizeof scratch) == LY_E_RANGE, "y max+1");
    FK_CHECK(ly_solve(nd, 3, (ly_rect_t) { -LY_SIZE_MAX, -LY_SIZE_MAX, LY_SIZE_MAX, LY_SIZE_MAX }, out, scratch, sizeof scratch) == 0, "corner");
#define BAD(label, stmt)                                                                    \
    do {                                                                                    \
        memcpy(bad, nd, sizeof bad);                                                        \
        stmt;                                                                               \
        FK_CHECK(ly_solve(bad, 3, area, out, scratch, sizeof scratch) == LY_E_INVAL, "%s", label); \
    } while (0)
    BAD("root with a parent", bad[0].parent = 0);
    BAD("child without parent", bad[1].parent = -1);
    BAD("parent = self", bad[1].parent = 1);
    BAD("forward parent", bad[1].parent = 2);
    BAD("parent far out", bad[2].parent = 1000000);
    BAD("parent -2", bad[2].parent = -2);
    BAD("main kind 4", bad[1].main.kind = 4);
    BAD("cross kind 200", bad[1].cross.kind = 200);
    BAD("fixed a -1", bad[1].main = Z(LY_FIXED, -1, 0));
    BAD("fixed a max+1", bad[1].main = Z(LY_FIXED, LY_SIZE_MAX + 1, 0));
    BAD("percent 101", bad[1].main = Z(LY_PERCENT, 101, 0));
    BAD("percent -1", bad[1].main = Z(LY_PERCENT, -1, 0));
    BAD("ratio b 0", bad[1].main = Z(LY_RATIO, 0, 0));
    BAD("ratio a > b", bad[1].main = Z(LY_RATIO, 3, 2));
    BAD("ratio a -1", bad[1].main = Z(LY_RATIO, -1, 2));
    BAD("ratio b max+1", bad[1].main = Z(LY_RATIO, 1, LY_SIZE_MAX + 1));
    BAD("fill weight 1025", bad[1].main = Z(LY_FILL, LY_WEIGHT_MAX + 1, 0));
    BAD("fill weight -1", bad[1].main = Z(LY_FILL, -1, 0));
    BAD("min -1", bad[1].main.min = -1);
    BAD("min max+1", bad[1].main.min = LY_SIZE_MAX + 1);
    BAD("max -2", bad[1].main.max = -2);
    BAD("max < min", (bad[1].main.min = 5, bad[1].main.max = 4));
    BAD("max above limit", bad[1].main.max = LY_SIZE_MAX + 1);
    BAD("dir 2", bad[1].dir = 2);
    BAD("justify 6", bad[1].justify = 6);
    BAD("align 3", bad[1].align = 3);
    BAD("align_self 3", bad[1].align_self = 3);
    BAD("align_self 254", bad[1].align_self = 254);
    BAD("border 16", bad[1].border = 16);
    BAD("gap -1", bad[1].gap = -1);
    BAD("gap max+1", bad[1].gap = LY_SIZE_MAX + 1);
    for (k = 0; k < 4; k++) {
        BAD("pad -1", bad[2].pad[k] = -1);
        BAD("pad max+1", bad[2].pad[k] = LY_SIZE_MAX + 1);
    }
#undef BAD
    memcpy(bad, nd, sizeof bad);
    bad[1].main = Z(LY_FIXED, LY_SIZE_MAX, 0);
    bad[1].pad[0] = LY_SIZE_MAX;
    bad[1].gap = LY_SIZE_MAX;
    bad[2].main = Z(LY_FILL, LY_WEIGHT_MAX, 0);
    FK_CHECK(ly_solve(bad, 3, area, out, scratch, sizeof scratch) == 0, "limit values accepted");
}

static void t_limits(void)
{
    fk_stream("limits");
    {
        enum { K = 17 };
        ly_node_t nd[K + 1];
        ly_box_t out[K + 1];
        lym_rect_t mb[K + 1], mi[K + 1];
        char why[200];
        int i, row;
        for (row = 0; row < 2; row++) {
            nd[0] = N(-1, Z(LY_FILL, 1, 0));
            nd[0].dir = (uint8_t)(row ? LY_ROW : LY_COLUMN);
            for (i = 1; i <= K; i++)
                nd[i] = N(0, ZMM(Z(LY_FIXED, LY_SIZE_MAX, 0), i % 3 ? 0 : 1, LY_NO_MAX));
            FK_CHECK(solve_n(nd, K + 1, (ly_rect_t) { 0, 0, LY_SIZE_MAX, LY_SIZE_MAX }, out) == 0, "huge fixed");
            lym_solve_model(nd, K + 1, (lym_rect_t) { 0, 0, LY_SIZE_MAX, LY_SIZE_MAX }, mb, mi);
            FK_CHECK(lym_same(out, mb, mi, K + 1, why, sizeof why), "128-bit shrink path: %s", why);
            FK_CHECK(lym_props(nd, K + 1, out, why, sizeof why), "limits props: %s", why);
        }
    }
    {
        size_t n = 100001, i;
        ly_node_t* nd = (ly_node_t*)lym_calloc(n, sizeof *nd);
        ly_box_t* out = (ly_box_t*)lym_calloc(n, sizeof *out);
        int64_t tot = 0;
        nd[0] = N(-1, Z(LY_FILL, 1, 0));
        for (i = 1; i < n; i++)
            nd[i] = N(0, Z(LY_FILL, 1, 0));
        FK_CHECK(solve_n(nd, n, (ly_rect_t) { 0, 0, 1000003, 3 }, out) == 0, "100000 children");
        for (i = 1; i < n; i++)
            tot += out[i].box.w;
        FK_CHECK(tot == 1000003, "100000 fill children share 1000003 exactly, got %lld", (long long)tot);
        free(nd);
        free(out);
    }
    {
        size_t n = 20000, i;
        ly_node_t* nd = (ly_node_t*)lym_calloc(n, sizeof *nd);
        ly_box_t* out = (ly_box_t*)lym_calloc(n, sizeof *out);
        nd[0] = N(-1, Z(LY_FILL, 1, 0));
        for (i = 1; i < n; i++) {
            nd[i] = N((int)i - 1, Z(LY_FILL, 1, 0));
            nd[i].dir = (uint8_t)(i & 1);
            nd[i].border = LY_B_LEFT | LY_B_TOP;
        }
        FK_CHECK(solve_n(nd, n, (ly_rect_t) { 0, 0, 30000, 30000 }, out) == 0, "deep chain");
        FK_CHECK(out[n - 1].box.w >= 0 && out[n - 1].box.w <= 30000 - 9000, "deep chain leaf shrinks %d", out[n - 1].box.w);
        free(nd);
        free(out);
    }
    {
        ly_node_t nd[1];
        ly_box_t out[1];
        nd[0] = N(-1, Z(LY_FILL, 1, 0));
        FK_CHECK(solve_n(nd, 1, (ly_rect_t) { -7, 9, 0, 0 }, out) == 0 && out[0].box.x == -7 && out[0].box.y == 9 && out[0].box.w == 0 && out[0].inner.w == 0, "single node, empty area");
    }
}

int main(void)
{
    fk_init("test_layout_core");
    if (fk_only("golden"))
        t_golden();
    if (fk_only("model"))
        t_model();
    if (fk_only("sum"))
        t_sum();
    if (fk_only("invalid"))
        t_invalid();
    if (fk_only("limits"))
        t_limits();
    return fk_done("test_layout_core");
}
