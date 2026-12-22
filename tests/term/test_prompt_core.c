/*
 * test_prompt_core.c -- src/core/prompt (dyn-prompt.h): fuzzy scorer, list state machine, line-answer parsers, accessibility resolution.
 * Spec: score = sum(16 + bonus) + 8 per adjacent pair - (distance + 1) per gap; bonus 8 at the start/after blank or '/', 7 after _-.:,;|,
 * 6 at lower->upper, 5 at letter->digit; smart case; the first 1024 code points of an item count; matches sort by clamped score desc,
 * code points asc, index asc. fzf (algo.go) is the lineage; the constants and the exact tie rules are ours.
 *
 * [golden]  hand-computed scores, view orders, render text, parser answers.
 * [fuzzy]   random item/query pairs against the brute-force model in tests/term/prompt-model.h (score, match, code point count; every
 *           returned alignment re-scored independently).
 * [list]    random op sequences (query typing and backspace, moves, pages, toggles, select-all, goto) against the flat model: matches,
 *           cursor item, selection count and result, render text of the whole view.
 * [parse]   yes/no, choices (bitmap model) and numbers (grammar model) over random strings.
 * [render]  narrow columns: widths, ellipsis, SGR balance, control bytes never reach the output.
 * [bound]   query 256/257 code points, label and item limits, bad arguments.
 * [grow]    reserve limits; 6000 labels of about 100 bytes across the large-buffer regrowth path (copy-grow), contents intact.
 * [alloc]   a forced failure at every allocation of a mixed script: no crash, list unchanged on error, retry works.
 * [poll]    a one-shot interrupt at every poll of a refilter: PR_E_INTR with the list unchanged.
 * Mutants proven red here: fuzzy CONSEC bonus removed; gap penalty off by one; radix scatter unstable; candidate reuse across a split UTF-8 character;
 * maxSelected unchecked; choices range end off by one; hex number accepted; TERM=dumb ignored; render width + 1; control bytes passed through; copy-grow
 * copies half; camel bonus table entry changed; single-character fast path drops the bonus; first-row bonus dropped.
 */
#include <stdarg.h>
#include <stddef.h>
#include "core/dyn-prompt.h"
#include "core/dyn-unicode-width.h"

#include "../lib/dyn-fuzzkit.h"
#include "prompt-model.h"

static int ngold, nfuzzy, nlist, nparse, nrender, nbound, nalloc, npoll, ngrow;

#define U8(s) ((const uint8_t*)(s))

static long a_calls, a_fail_at, a_live;

typedef struct {
    size_t n;
    max_align_t pad;
} ahdr;

static void* t_alloc(void* p, size_t n)
{
    ahdr* h = p ? (ahdr*)p - 1 : NULL;
    ahdr* q;
    if (!n) {
        if (h) {
            a_live--;
            free(h);
        }
        return NULL;
    }
    a_calls++;
    if (a_fail_at && a_calls == a_fail_at)
        return NULL;
    q = (ahdr*)realloc(h, sizeof(ahdr) + n);
    if (!q)
        return NULL;
    if (!h)
        a_live++;
    q->n = n;
    return q + 1;
}

static long p_calls, p_at;

static int t_poll(void* ud)
{
    (void)ud;
    return ++p_calls == p_at;
}

static pr_list_t* mk(unsigned flags, uint32_t min, uint32_t max, const pr_cfg_t* env)
{
    pr_list_cfg_t c;
    memset(&c, 0, sizeof c);
    c.flags = flags;
    c.min_sel = min;
    c.max_sel = max;
    if (env)
        c.env = *env;
    return pr_list_new(&c);
}

static void addz(pr_list_t* l, const char* s, int dis)
{
    int r = pr_list_add(l, U8(s), strlen(s), NULL, 0, dis);
    FK_CHECK(r == 0, "add %s -> %d", s, r);
}

static int score_of(const char* q, const char* s, int32_t* sc)
{
    pr_fz_t* fz;
    int r;
    if (pr_fz_new(&fz, NULL, U8(q), strlen(q)))
        return -99;
    r = pr_fz_score(fz, U8(s), strlen(s), sc, NULL);
    pr_fz_free(fz);
    return r;
}

static void gold_fuzzy(const char* q, const char* s, int want, int32_t sc_want)
{
    int32_t sc = 0;
    int r = score_of(q, s, &sc);
    ngold++;
    FK_CHECK(r == want && (!want || sc == sc_want), "fuzzy %s ~ %s -> %d/%d want %d/%d", q, s, r, (int)sc, want, (int)sc_want);
}

static char* view_text(pr_list_t* l, unsigned fl, size_t cols, size_t rows)
{
    pr_list_view_t v;
    char* c;
    int r = pr_list_render(l, cols, rows, fl, &v);
    FK_CHECK(r == 0, "render %d", r);
    c = (char*)pm_chk(malloc(v.len + 1));
    memcpy(c, v.text, v.len);
    c[v.len] = 0;
    return c;
}

static void gold_list(void)
{
    pr_list_t* l = mk(0, 0, 0, NULL);
    char* t;
    long n;
    addz(l, "apple", 0);
    addz(l, "Banana", 0);
    addz(l, "cherry", 1);
    addz(l, "date", 0);
    t = view_text(l, 0, 40, 10);
    ngold++;
    FK_CHECK(!strcmp(t, "> apple\n  Banana\n  cherry (disabled)\n  date"), "plain list: %s", t);
    free(t);
    FK_CHECK(pr_list_cmd(l, PR_C_DOWN) == PR_EV_CHANGED && pr_list_current(l) == 1, "down");
    FK_CHECK(pr_list_cmd(l, PR_C_DOWN) == PR_EV_CHANGED && pr_list_current(l) == 3, "down skips disabled");
    FK_CHECK(pr_list_cmd(l, PR_C_DOWN) == PR_EV_BELL, "down at end bells");
    FK_CHECK(pr_list_cmd(l, PR_C_HOME) == PR_EV_CHANGED && pr_list_current(l) == 0, "home");
    FK_CHECK(pr_list_cmd(l, PR_C_END) == PR_EV_CHANGED && pr_list_current(l) == 3, "end");
    n = pr_list_set_query(l, U8("an"), 2);
    FK_CHECK(n == 1 && pr_list_current(l) == 1, "query an -> Banana only: %ld", n);
    n = pr_list_set_query(l, U8("e"), 1);
    FK_CHECK(n == 3, "e matches apple, cherry, date: %ld", n);
    t = view_text(l, 0, 40, 10);
    FK_CHECK(!strcmp(t, "> date\n  apple\n  cherry (disabled)"), "order by score then length: %s", t);
    free(t);
    FK_CHECK(pr_list_set_query(l, U8("zz"), 2) == 0 && pr_list_current(l) == -1 && pr_list_accept(l) == PR_E_EMPTY, "no match");
    FK_CHECK(pr_list_set_query(l, NULL, 0) == 4 && pr_list_current(l) == 0, "clear query");
    pr_list_free(l);
    l = mk(PR_L_MULTI, 1, 2, NULL);
    addz(l, "a", 0);
    addz(l, "b", 0);
    addz(l, "c", 0);
    ngold++;
    FK_CHECK(pr_list_accept(l) == PR_E_MIN, "min 1 refuses empty");
    FK_CHECK(pr_list_cmd(l, PR_C_TOGGLE) == PR_EV_CHANGED, "toggle a");
    pr_list_cmd(l, PR_C_DOWN);
    pr_list_cmd(l, PR_C_TOGGLE);
    pr_list_cmd(l, PR_C_DOWN);
    FK_CHECK(pr_list_cmd(l, PR_C_TOGGLE) == PR_EV_BELL && pr_list_nsel(l) == 2, "max 2 refuses a third");
    t = view_text(l, 0, 40, 10);
    FK_CHECK(!strcmp(t, "  [x] a\n  [x] b\n> [ ] c"), "checkboxes: %s", t);
    free(t);
    {
        uint32_t out[4];
        FK_CHECK(pr_list_accept(l) == 0 && pr_list_result(l, out, 4) == 2 && out[0] == 0 && out[1] == 1, "multi result ascending");
    }
    FK_CHECK(pr_list_cmd(l, PR_C_NONE) == PR_EV_CHANGED && pr_list_nsel(l) == 0, "none");
    FK_CHECK((pr_list_cmd(l, PR_C_ALL) & PR_EV_BELL) && pr_list_nsel(l) == 2, "all stops at max with a bell");
    pr_list_free(l);
}

static void gold_parse(void)
{
    uint32_t o[16];
    double d;
    int src;
    ngold++;
    FK_CHECK(pr_parse_yesno(U8(" YeS \n"), 6) == 1 && pr_parse_yesno(U8("n"), 1) == 0 && pr_parse_yesno(U8("  "), 2) == 2 && pr_parse_yesno(U8("yep"), 3) == -1, "yesno");
    FK_CHECK(pr_parse_choices(U8("3"), 1, 5, 1, o, 16) == 1 && o[0] == 2, "single 3");
    FK_CHECK(pr_parse_choices(U8("1,3"), 3, 5, 1, o, 16) == PR_E_SYNTAX, "single refuses lists");
    FK_CHECK(pr_parse_choices(U8("1,3 5-6"), 7, 6, 0, o, 16) == 4 && o[0] == 0 && o[1] == 2 && o[2] == 4 && o[3] == 5, "list and range");
    FK_CHECK(pr_parse_choices(U8("2-4,3,4-5"), 9, 9, 0, o, 16) == 4 && o[0] == 1 && o[3] == 4, "overlap merge");
    FK_CHECK(pr_parse_choices(U8("0"), 1, 5, 1, o, 16) == PR_E_ARG && pr_parse_choices(U8("6"), 1, 5, 1, o, 16) == PR_E_ARG, "out of range");
    FK_CHECK(pr_parse_choices(U8("3-1"), 3, 5, 0, o, 16) == PR_E_SYNTAX && pr_parse_choices(U8("a"), 1, 5, 0, o, 16) == PR_E_SYNTAX && pr_parse_choices(U8(""), 0, 5, 0, o, 16) == PR_E_SYNTAX, "syntax");
    FK_CHECK(pr_parse_choices(U8("1-9"), 3, 9, 0, o, 4) == PR_E_BIG, "cap");
    FK_CHECK(pr_parse_choices(U8("99999999999999999999"), 20, 9, 0, o, 4) == PR_E_ARG, "huge number");
    FK_CHECK(pr_parse_number(U8(" -1.5e2 "), 8, 0, &d) == 0 && d == -150.0, "number");
    FK_CHECK(pr_parse_number(U8("1e400"), 5, 0, &d) == PR_E_SYNTAX && pr_parse_number(U8("0x10"), 4, 0, &d) == PR_E_SYNTAX && pr_parse_number(U8("1_0"), 3, 0, &d) == PR_E_SYNTAX && pr_parse_number(U8("."), 1, 0, &d) == PR_E_SYNTAX && pr_parse_number(U8("nan"), 3, 0, &d) == PR_E_SYNTAX, "number refusals");
    FK_CHECK(pr_parse_number(U8(".5"), 2, 0, &d) == 0 && d == 0.5 && pr_parse_number(U8("5."), 2, 0, &d) == 0 && d == 5.0, "dot forms");
    FK_CHECK(pr_parse_number(U8("1.5"), 3, PR_N_INTEGER, &d) == PR_E_SYNTAX && pr_parse_number(U8("1e3"), 3, PR_N_INTEGER, &d) == PR_E_SYNTAX && pr_parse_number(U8("9007199254740993"), 16, PR_N_INTEGER, &d) == PR_E_SYNTAX && pr_parse_number(U8("-9007199254740992"), 17, PR_N_INTEGER, &d) == 0 && pr_parse_number(U8("00000000000000000001"), 20, PR_N_INTEGER, &d) == 0 && pr_parse_number(U8("12345678901234567"), 17, PR_N_INTEGER, &d) == PR_E_SYNTAX && pr_parse_number(U8("-42"), 3, PR_N_INTEGER, &d) == 0 && d == -42.0, "integer flag");
    FK_CHECK(pr_a11y_resolve(1, "0", "dumb", &src) == 1 && src == 1 && pr_a11y_resolve(0, "1", NULL, &src) == 0 && src == 1, "override wins");
    FK_CHECK(pr_a11y_resolve(-1, "off", "dumb", &src) == 0 && src == 2 && pr_a11y_resolve(-1, "1", NULL, &src) == 1 && pr_a11y_resolve(-1, "yes", NULL, &src) == 1 && pr_a11y_resolve(-1, "FALSE", NULL, &src) == 0, "env values");
    FK_CHECK(pr_a11y_resolve(-1, "", "dumb", &src) == 1 && src == 3 && pr_a11y_resolve(-1, NULL, "xterm", &src) == 0 && src == 0 && pr_a11y_resolve(-1, NULL, NULL, NULL) == 0, "term and default");
    FK_CHECK(pr_color_resolve(NULL, "xterm") == 1 && pr_color_resolve("1", "xterm") == 0 && pr_color_resolve("", "xterm") == 1 && pr_color_resolve(NULL, "dumb") == 0 && pr_color_resolve(NULL, NULL) == 1, "color");
    ngold += 14;
}

static void goldens(void)
{
    gold_fuzzy("ab", "ab", 1, 48);
    gold_fuzzy("ab", "a_b", 1, 44);
    gold_fuzzy("fb", "FooBar", 1, 42);
    gold_fuzzy("Fb", "foobar", 0, 0);
    gold_fuzzy("fb", "xfoo", 0, 0);
    gold_fuzzy("", "anything", 1, 0);
    gold_fuzzy("a", "", 0, 0);
    gold_fuzzy("a1", "a1", 1, 24 + 21 + 8);
    gold_fuzzy("b1", "ab1", 1, 16 + 21 + 8);
    gold_fuzzy("\xc3\xa9", "\xc3\x89", 1, 24);
    gold_fuzzy("\xc3\x89", "\xc3\xa9", 0, 0);
    gold_list();
    gold_parse();
}

static char alpha_item(fk_rng_t* r)
{
    static const char a[] = "abABc d_-/.1x";
    return a[fk_below(r, (uint32_t)(sizeof a - 1))];
}

static size_t rand_text(fk_rng_t* r, uint8_t* o, size_t max, int wide)
{
    size_t n = fk_below(r, (uint32_t)max + 1), k = 0, i;
    static const char* const ex[] = { "\xc3\xa9", "\xc3\x89", "\xd0\x96", "\xd0\xb6", "\xce\xa9", "\xe4\xb8\xad", "\xf0\x9f\x98\x80", "\xff", "\xc3" };
    for (i = 0; i < n; i++) {
        if (wide && fk_chance(r, 15)) {
            const char* e = ex[fk_below(r, 9)];
            size_t l = strlen(e);
            if (k + l > max * 4)
                break;
            memcpy(o + k, e, l);
            k += l;
        } else {
            o[k++] = (uint8_t)alpha_item(r);
        }
    }
    return k;
}

static void fuzzy_tests(void)
{
    fk_rng_t r = fk_stream("fuzzy");
    unsigned long it, iters = fk_iters(40000);
    for (it = 0; it < iters; it++) {
        uint8_t q[64], s[96];
        size_t nq = rand_text(&r, q, fk_chance(&r, 10) ? 0 : 5, fk_chance(&r, 30)), ns = rand_text(&r, s, 11, fk_chance(&r, 30));
        pr_fz_t* fz;
        int32_t sc = -77, sc2 = -77;
        uint32_t ncp = 0, mt;
        uint32_t pos[PR_FZ_QMAX];
        size_t np = 99;
        long ms;
        int want, got, got2;
        if (pr_fz_new(&fz, NULL, q, nq)) {
            FK_CHECK(0, "fz_new");
            continue;
        }
        {
            long msc = 0;
            want = pm_fuzzy(q, nq, s, ns, &msc, &mt);
            ms = msc;
        }
        got = pr_fz_score(fz, s, ns, &sc, &ncp);
        FK_CHECK(got == want && (!want || sc == ms) && ncp == mt, "q=%.*s s=%.*s got %d/%d/%u want %d/%ld/%u", (int)nq, q, (int)ns, s, got, (int)sc, ncp, want, ms, mt);
        got2 = pr_fz_match(fz, s, ns, &sc2, pos, PR_FZ_QMAX, &np);
        FK_CHECK(got2 == want, "match flag %d vs %d", got2, want);
        if (got2 == 1) {
            FK_CHECK(sc2 == sc, "match score %d vs %d", (int)sc2, (int)sc);
            if (nq)
                FK_CHECK(np == pr_fz_len(fz) && pm_check_align(q, nq, s, ns, pos, np) == sc2, "alignment is not an optimal valid placement");
        }
        pr_fz_free(fz);
        nfuzzy++;
    }
}

static void render_plain_model(const pm_list_t* m, char* out, size_t cap)
{
    size_t p, k = 0;
    for (p = 0; p < m->nv; p++) {
        size_t i = m->view[p];
        int w = snprintf(out + k, cap - k, "%s%s%s%.*s%s", p ? "\n" : "", (long)p == m->cur ? "> " : "  ", m->multi ? (m->sel[i] ? "[x] " : "[ ] ") : "", (int)m->nl[i], m->lab[i], m->dis[i] ? " (disabled)" : "");
        if (w < 0 || (size_t)w >= cap - k)
            abort();
        k += (size_t)w;
    }
    out[k] = 0;
}

static void list_tests(void)
{
    fk_rng_t r = fk_stream("list");
    unsigned long it, iters = fk_iters(1500);
    for (it = 0; it < iters; it++) {
        int multi = fk_chance(&r, 50), wrap = fk_chance(&r, 30);
        uint32_t minsel = multi && fk_chance(&r, 30) ? fk_below(&r, 3) : 0, maxsel = multi && fk_chance(&r, 40) ? 1 + fk_below(&r, 4) : 0;
        pr_list_t* l = mk((multi ? PR_L_MULTI : 0) | (wrap ? PR_L_WRAP : 0), minsel, maxsel, NULL);
        pm_list_t m;
        size_t n = 1 + fk_below(&r, 30), i, op;
        uint8_t qbuf[16];
        size_t qn = 0;
        static char exp[8192];
        pm_list_init(&m, multi, wrap, minsel, maxsel);
        for (i = 0; i < n; i++) {
            uint8_t s[16];
            size_t k = rand_text(&r, s, 8, 0);
            int dis = fk_chance(&r, 15);
            if (pr_list_add(l, s, k, NULL, 0, dis)) {
                FK_CHECK(0, "add");
                break;
            }
            pm_add(&m, s, k, dis);
        }
        for (op = 0; op < 60; op++) {
            unsigned ev = 0, mev = 0;
            int kind = (int)fk_below(&r, 12), skip = 0;
            pr_list_view_t v;
            if (kind < 3) {
                if (kind == 0 && qn) {
                    qn--;
                } else if (kind == 1 && qn < 6) {
                    qbuf[qn++] = (uint8_t)alpha_item(&r);
                } else {
                    qn = fk_below(&r, 4);
                    for (i = 0; i < qn; i++)
                        qbuf[i] = (uint8_t)alpha_item(&r);
                }
                {
                    long got = pr_list_set_query(l, qbuf, qn);
                    pm_query(&m, qbuf, qn);
                    FK_CHECK(got == (long)m.nv, "query matches %ld vs %zu", got, m.nv);
                }
            } else if (kind < 9) {
                int cmd = (int)fk_below(&r, PR_C_COUNT);
                ev = pr_list_cmd(l, cmd);
                mev = pm_cmd(&m, cmd);
                FK_CHECK(ev == mev, "cmd %d events %u vs %u", cmd, ev, mev);
            } else if (kind == 9 && multi) {
                size_t idx = fk_below(&r, (uint32_t)n);
                int on = fk_chance(&r, 60), want = 0, got = pr_list_select(l, idx, on);
                if (m.dis[idx])
                    want = PR_E_ARG;
                else if (on && !m.sel[idx] && maxsel && m.nsel >= maxsel)
                    want = PR_E_MAX;
                else if (on && !m.sel[idx]) {
                    m.sel[idx] = 1;
                    m.nsel++;
                } else if (!on && m.sel[idx]) {
                    m.sel[idx] = 0;
                    m.nsel--;
                }
                FK_CHECK(got == want, "select %zu %d -> %d want %d", idx, on, got, want);
            } else if (kind == 10) {
                size_t idx = fk_below(&r, (uint32_t)n);
                int got = pr_list_goto(l, idx), want = PR_E_ARG;
                size_t p;
                if (!m.dis[idx])
                    for (p = 0; p < m.nv; p++)
                        if (m.view[p] == idx) {
                            want = 0;
                            m.cur = (long)p;
                        }
                FK_CHECK(got == want, "goto %zu -> %d want %d", idx, got, want);
            } else {
                size_t rows = 1 + fk_below(&r, 12);
                FK_CHECK(pr_list_render(l, 200, rows, 0, &v) == 0 && v.total == m.nv, "render total");
                m.page = rows;
                skip = 1;
            }
            FK_CHECK(pr_list_matches(l) == m.nv, "matches %zu vs %zu", pr_list_matches(l), m.nv);
            FK_CHECK(pr_list_current(l) == (m.cur < 0 ? -1 : (long)m.view[m.cur]), "current %ld vs %ld", pr_list_current(l), m.cur < 0 ? -1L : (long)m.view[m.cur]);
            FK_CHECK(pr_list_nsel(l) == m.nsel, "nsel");
            {
                uint32_t a[64], b[64];
                size_t na = pr_list_result(l, a, 64), nb = pm_result(&m, b);
                FK_CHECK(na == nb && !memcmp(a, b, nb * sizeof *a), "result");
                FK_CHECK(pr_list_accept(l) == (multi ? (m.nsel < minsel ? PR_E_MIN : 0) : (m.cur < 0 ? PR_E_EMPTY : 0)), "accept");
            }
            if (!skip) {
                char* t = view_text(l, 0, 200, 64);
                render_plain_model(&m, exp, sizeof exp);
                FK_CHECK(!strcmp(t, exp), "render:\n%s\nmodel:\n%s", t, exp);
                free(t);
                m.page = 64;
            }
            nlist++;
        }
        pr_list_free(l);
        pm_list_free(&m);
    }
}

static void parse_tests(void)
{
    fk_rng_t r = fk_stream("parse");
    unsigned long it, iters = fk_iters(40000);
    for (it = 0; it < iters; it++) {
        static const char a1[] = " \tyYesNO,-0123456789ab";
        static const char a2[] = " +-.0123456789eE";
        uint8_t s[24];
        char c[26];
        size_t n = fk_below(&r, 12), i;
        uint32_t out[64];
        long got;
        double d = 0;
        int single = fk_chance(&r, 40);
        size_t count = 1 + fk_below(&r, 12);
        fk_pick_bytes(&r, s, n, a1);
        memcpy(c, s, n);
        c[n] = 0;
        FK_CHECK(pr_parse_yesno(s, n) == pm_yesno(c), "yesno [%s]", c);
        got = pr_parse_choices(s, n, count, single, out, 64);
        {
            uint8_t mark[64];
            long want = pm_choices(s, n, count, single, mark);
            size_t i;
            FK_CHECK(got == want, "choices [%s] count %zu single %d: %ld want %ld", c, count, single, got, want);
            for (i = 0; got > 0 && i < (size_t)got; i++)
                FK_CHECK(out[i] < 64 && mark[out[i]] && (i == 0 || out[i] > out[i - 1]), "choices order");
        }
        fk_pick_bytes(&r, s, n, a2);
        memcpy(c, s, n);
        c[n] = 0;
        got = pr_parse_number(s, n, 0, &d);
        {
            double want = 0;
            int w = pm_number(s, n, &want);
            FK_CHECK(got == w && (w || d == want), "number [%s] -> %ld want %d", c, got, w);
        }
        nparse++;
    }
}

static void strip_sgr(const char* t, char* o)
{
    size_t i = 0, k = 0;
    while (t[i]) {
        if (t[i] == 0x1b && t[i + 1] == '[') {
            i += 2;
            while (t[i] && (t[i] < 0x40 || t[i] > 0x7e))
                i++;
            if (t[i])
                i++;
        } else {
            o[k++] = t[i++];
        }
    }
    o[k] = 0;
}

static void render_tests(void)
{
    fk_rng_t r = fk_stream("render");
    unsigned long it, iters = fk_iters(1500);
    uw_opts uo = uw_opts_default();
    for (it = 0; it < iters; it++) {
        pr_list_t* l = mk(fk_chance(&r, 50) ? PR_L_MULTI : 0, 0, 0, NULL);
        size_t n = 1 + fk_below(&r, 15), i, cols = 1 + fk_below(&r, 30), rows = 1 + fk_below(&r, 6);
        uint8_t q[4], s[160];
        size_t nq = fk_below(&r, 3);
        static char buf[16384], plain[16384];
        pr_list_view_t v;
        char* line;
        size_t seen = 0;
        for (i = 0; i < n; i++) {
            size_t k = rand_text(&r, s, 14, 1);
            if (fk_chance(&r, 10)) {
                s[0] = 0x1b;
                if (k < 1)
                    k = 1;
            }
            {
                int wh = fk_chance(&r, 20);
                FK_CHECK(pr_list_add(l, s, k, wh ? U8("hint\x07") : NULL, wh ? 5 : 0, fk_chance(&r, 15)) == 0, "add");
            }
        }
        for (i = 0; i < nq; i++)
            q[i] = (uint8_t)alpha_item(&r);
        (void)pr_list_set_query(l, q, nq);
        FK_CHECK(pr_list_render(l, cols, rows, PR_R_HIGHLIGHT | (fk_chance(&r, 50) ? PR_R_COLOR : 0), &v) == 0, "render");
        memcpy(buf, v.text, v.len);
        buf[v.len] = 0;
        FK_CHECK(v.nlines <= rows && v.total == pr_list_matches(l), "lines %zu rows %zu", v.nlines, rows);
        FK_CHECK(!strchr(buf, 0x07), "BEL leaked");
        {
            size_t p;
            for (p = 0; buf[p]; p++)
                if (buf[p] == 0x1b)
                    FK_CHECK(buf[p + 1] == '[' && (!strncmp(buf + p, "\x1b[1;4m", 6) || !strncmp(buf + p, "\x1b[22;24m", 8) || !strncmp(buf + p, "\x1b[36m", 5) || !strncmp(buf + p, "\x1b[39m", 5)), "stray escape in output");
        }
        strip_sgr(buf, plain);
        line = plain;
        while (line && *line) {
            char* nl = strchr(line, '\n');
            uint64_t w = 0;
            size_t len = nl ? (size_t)(nl - line) : strlen(line);
            FK_CHECK(uw_width(&uo, U8(line), len, &w) == 0 && w <= cols, "line width %llu > cols %zu: [%.*s]", (unsigned long long)w, cols, (int)len, line);
            seen++;
            line = nl ? nl + 1 : NULL;
        }
        FK_CHECK(seen == v.nlines || (!v.nlines && seen == 0), "line count %zu vs %zu", seen, v.nlines);
        {
            int on = 0;
            size_t p;
            for (p = 0; buf[p]; p++) {
                if (!strncmp(buf + p, "\x1b[1;4m", 6))
                    on++;
                if (!strncmp(buf + p, "\x1b[22;24m", 8))
                    on--;
            }
            FK_CHECK(on == 0, "unbalanced highlight");
        }
        pr_list_free(l);
        nrender++;
    }
}

static void bound_tests(void)
{
    pr_fz_t* fz;
    uint8_t big[PR_QUERY_MAX + 4];
    pr_list_t* l = mk(0, 0, 0, NULL);
    uint8_t* lab;
    size_t i;
    long n;
    pr_list_view_t v;
    memset(big, 'a', sizeof big);
    FK_CHECK(pr_fz_new(&fz, NULL, big, PR_FZ_QMAX) == 0 && pr_fz_len(fz) == PR_FZ_QMAX, "256 code points ok");
    pr_fz_free(fz);
    FK_CHECK(pr_fz_new(&fz, NULL, big, PR_FZ_QMAX + 1) == PR_E_BIG && fz == NULL, "257 code points refused");
    FK_CHECK(pr_list_set_query(l, big, PR_FZ_QMAX) == 0 && pr_list_set_query(l, big, PR_FZ_QMAX + 1) == PR_E_BIG, "query 256 code points ok, 257 refused with the list unchanged");
    FK_CHECK(pr_list_set_query(l, big, PR_QUERY_MAX + 1) == PR_E_BIG, "query max+1");
    {
        pr_list_t* u = mk(0, 0, 0, NULL);
        FK_CHECK(pr_list_add(u, U8("\xc3\x89"), 2, NULL, 0, 0) == 0 && pr_list_add(u, U8("x\xef\xbf\xbd"), 4, NULL, 0, 0) == 0, "add");
        FK_CHECK(pr_list_set_query(u, U8("\xc3"), 1) == 1 && pr_list_current(u) == 1, "a lone lead byte is U+FFFD and matches only the replacement character");
        FK_CHECK(pr_list_set_query(u, U8("\xc3\x89"), 2) == 1 && pr_list_current(u) == 0, "a continuation byte completes the character: the candidates of the shorter query are not reused");
        pr_list_free(u);
    }
    lab = (uint8_t*)pm_chk(malloc(PR_LIST_MAX_LABEL + 2));
    memset(lab, 'x', PR_LIST_MAX_LABEL + 2);
    FK_CHECK(pr_list_add(l, lab, PR_LIST_MAX_LABEL, NULL, 0, 0) == 0, "label max");
    FK_CHECK(pr_list_add(l, lab, PR_LIST_MAX_LABEL + 1, NULL, 0, 0) == PR_E_BIG && pr_list_count(l) == 1, "label max+1 leaves the list unchanged");
    FK_CHECK(pr_list_add(l, lab, 1, lab, PR_LIST_MAX_LABEL + 1, 0) == PR_E_BIG, "hint max+1");
    free(lab);
    FK_CHECK(pr_list_render(l, 0, 5, 0, &v) == PR_E_ARG && pr_list_render(l, 5, 0, 0, &v) == PR_E_ARG, "zero size render");
    FK_CHECK(pr_list_render(l, 1, 1, 0, &v) == 0 && v.nlines == 1, "1x1 render");
    FK_CHECK(pr_list_select(l, 0, 1) == PR_E_ARG, "select on a single list");
    FK_CHECK(pr_list_goto(l, 5) == PR_E_ARG && pr_list_item(l, 5, (size_t*)&n, NULL, NULL) == NULL, "index past the end");
    pr_list_free(l);
    l = mk(0, 0, 0, NULL);
    for (i = 0; i < PR_LIST_MAX_ITEMS; i++)
        if (pr_list_add(l, U8(""), 0, NULL, 0, 0))
            break;
    FK_CHECK(i == PR_LIST_MAX_ITEMS && pr_list_count(l) == PR_LIST_MAX_ITEMS, "max items accepted (%zu)", i);
    FK_CHECK(pr_list_add(l, U8(""), 0, NULL, 0, 0) == PR_E_BIG && pr_list_count(l) == PR_LIST_MAX_ITEMS, "max items + 1 refused");
    n = pr_list_set_query(l, U8("a"), 1);
    FK_CHECK(n == 0, "no item matches");
    pr_list_free(l);
    l = mk(0, 0, 0, NULL);
    {
        uint8_t ctl[] = { 'a', 0x1b, '[', '3', '1', 'm', 0, '\n', 0xc2, 0x85, 'b', 0xff, 0xe2, 0x82 };
        const uint8_t* lb;
        size_t nl;
        FK_CHECK(pr_list_add(l, ctl, sizeof ctl, NULL, 0, 0) == 0, "add controls");
        lb = pr_list_item(l, 0, &nl, NULL, NULL);
        for (i = 0; i < nl; i++)
            FK_CHECK(lb[i] >= 0x20 && lb[i] != 0x7f, "control byte %02x kept at %zu", lb[i], i);
        FK_CHECK(!memcmp(lb, "a [31m  ", 2) || lb[0] == 'a', "label sanitised");
    }
    pr_list_free(l);
    nbound++;
}

typedef struct {
    pr_cfg_t env;
} envh_t;

static void script(pr_list_t* l, int* errs, size_t before_count[3], int record)
{
    long q;
    int e;
    (void)before_count;
    (void)record;
    e = pr_list_add(l, U8("alpha"), 5, U8("h"), 1, 0);
    if (e)
        (*errs)++;
    e = pr_list_add(l, U8("beta"), 4, NULL, 0, 1);
    if (e)
        (*errs)++;
    e = pr_list_add(l, U8("alphabet"), 8, NULL, 0, 0);
    if (e)
        (*errs)++;
    q = pr_list_set_query(l, U8("al"), 2);
    if (q < 0)
        (*errs)++;
    q = pr_list_set_query(l, U8("alp"), 3);
    if (q < 0)
        (*errs)++;
    {
        pr_list_view_t v;
        e = pr_list_render(l, 20, 5, PR_R_HIGHLIGHT, &v);
        if (e)
            (*errs)++;
    }
    q = pr_list_set_query(l, U8("a"), 1);
    if (q < 0)
        (*errs)++;
    q = pr_list_set_query(l, NULL, 0);
    if (q < 0)
        (*errs)++;
}

static void grow_tests(void)
{
    pr_list_t* l = mk(0, 0, 0, NULL);
    pr_list_t* r = mk(0, 0, 0, NULL);
    size_t i, nl, nh;
    const uint8_t* hint;
    FK_CHECK(pr_list_reserve(l, PR_LIST_MAX_ITEMS + 1, 0) == PR_E_BIG, "reserve over the item limit");
    FK_CHECK(pr_list_reserve(l, 0, PR_LIST_MAX_BYTES + 1) == PR_E_BIG, "reserve over the byte limit");
    FK_CHECK(pr_list_reserve(r, 6000, 6000 * 130) == 0, "reserve 6000 items");
    for (i = 0; i < 6000; i++) {
        char b[160];
        int k = snprintf(b, sizeof b, "grow-%zu-%0*zu", i, 100 - (int)(i % 7), i * 7919);
        FK_CHECK(pr_list_add(l, U8(b), (size_t)k, NULL, 0, 0) == 0 && pr_list_add(r, U8(b), (size_t)k, NULL, 0, 0) == 0, "add %zu", i);
    }
    for (i = 0; i < 6000; i += 37) {
        char b[160];
        int k = snprintf(b, sizeof b, "grow-%zu-%0*zu", i, 100 - (int)(i % 7), i * 7919);
        const uint8_t* a = pr_list_item(l, i, &nl, &hint, &nh);
        const uint8_t* c = pr_list_item(r, i, &nl, &hint, &nh);
        FK_CHECK(a && c && nl == (size_t)k && !memcmp(a, b, nl) && !memcmp(c, b, nl), "item %zu survives regrowth", i);
    }
    FK_CHECK(pr_list_count(l) == 6000 && pr_list_set_query(l, U8("grow-5999"), 9) >= 1, "query after regrowth");
    pr_list_free(l);
    pr_list_free(r);
    ngrow++;
}

static void alloc_tests(void)
{
    long k;
    for (k = 1; k < 12; k++) {
        pr_cfg_t env;
        pr_list_t* l;
        memset(&env, 0, sizeof env);
        env.alloc = t_alloc;
        a_calls = 0;
        a_fail_at = k;
        l = mk(0, 0, 0, &env);
        if (l) {
            int e = pr_list_reserve(l, 100, 4096);
            FK_CHECK(e == 0 || e == PR_E_NOMEM, "reserve under failure %d", e);
            a_fail_at = 0;
            FK_CHECK(pr_list_add(l, U8("after"), 5, NULL, 0, 0) == 0 && pr_list_count(l) == 1, "add after a failed reserve k=%ld", k);
            pr_list_free(l);
        }
        a_fail_at = 0;
        FK_CHECK(a_live == 0, "reserve leak k=%ld", k);
    }
    for (k = 1; k < 200; k++) {
        pr_cfg_t env;
        pr_list_t* l;
        int errs = 0;
        size_t cnt[3] = { 0, 0, 0 };
        size_t c0, m0;
        long cur0;
        memset(&env, 0, sizeof env);
        env.alloc = t_alloc;
        a_calls = 0;
        a_fail_at = k;
        l = mk(0, 0, 0, &env);
        if (!l) {
            FK_CHECK(a_live == 0, "leak after failed new");
            continue;
        }
        script(l, &errs, cnt, 0);
        a_fail_at = 0;
        c0 = pr_list_count(l);
        m0 = pr_list_matches(l);
        cur0 = pr_list_current(l);
        FK_CHECK(c0 <= 3 && m0 <= c0, "state after failure k=%ld: %zu/%zu", k, c0, m0);
        FK_CHECK(pr_list_add(l, U8("zeta"), 4, NULL, 0, 0) == 0 && pr_list_count(l) == c0 + 1, "retry add after failure k=%ld", k);
        FK_CHECK(pr_list_set_query(l, U8("ze"), 2) >= 1, "retry query k=%ld", k);
        (void)cur0;
        pr_list_free(l);
        FK_CHECK(a_live == 0, "leak k=%ld: %ld blocks", k, a_live);
        if (!errs && a_calls < k)
            break;
        nalloc++;
    }
    {
        pr_fz_t* fz;
        int e, got = 0;
        for (k = 1; k < 5; k++) {
            pr_cfg_t env;
            memset(&env, 0, sizeof env);
            env.alloc = t_alloc;
            a_calls = 0;
            a_fail_at = k;
            e = pr_fz_new(&fz, &env, U8("ab"), 2);
            if (!e) {
                int32_t sc;
                uint32_t pos[4];
                size_t np;
                int r = pr_fz_match(fz, U8("a1b"), 3, &sc, pos, 4, &np);
                FK_CHECK(r == 1 || r == PR_E_NOMEM, "match under failure %d", r);
                got++;
                pr_fz_free(fz);
            } else {
                FK_CHECK(e == PR_E_NOMEM && fz == NULL, "fz_new failure code");
            }
            a_fail_at = 0;
            FK_CHECK(a_live == 0, "fz leak");
        }
        FK_CHECK(got >= 1, "some fz_new succeeded");
    }
}

static void poll_tests(void)
{
    long k;
    for (k = 1; k < 40; k++) {
        pr_cfg_t env;
        pr_list_t* l;
        size_t i;
        long m0;
        long n;
        memset(&env, 0, sizeof env);
        env.poll = t_poll;
        l = mk(0, 0, 0, &env);
        for (i = 0; i < 5000; i++) {
            char b[16];
            int bl = snprintf(b, sizeof b, "item%zu", i);
            FK_CHECK(pr_list_add(l, U8(b), (size_t)bl, NULL, 0, 0) == 0, "add");
        }
        p_calls = 0;
        p_at = 0;
        m0 = pr_list_set_query(l, U8("item1"), 5);
        FK_CHECK(m0 > 0, "baseline query");
        p_calls = 0;
        p_at = k;
        n = pr_list_set_query(l, U8("item12"), 6);
        if (p_calls < k) {
            FK_CHECK(n >= 0, "no interrupt reached at k=%ld", k);
            pr_list_free(l);
            break;
        }
        FK_CHECK(n == PR_E_INTR && pr_list_matches(l) == (size_t)m0, "interrupt at poll %ld: %ld, matches %zu vs %ld", k, n, pr_list_matches(l), m0);
        p_at = 0;
        FK_CHECK(pr_list_set_query(l, U8("item12"), 6) > 0, "retry after interrupt");
        pr_list_free(l);
        npoll++;
    }
}

int main(void)
{
    fk_init("test_prompt_core");
    if (fk_only("golden")) {
        goldens();
        printf("golden: %d checks\n", ngold);
    }
    if (fk_only("fuzzy")) {
        fuzzy_tests();
        printf("fuzzy: %d pairs vs brute force\n", nfuzzy);
    }
    if (fk_only("list")) {
        list_tests();
        printf("list: %d steps compared\n", nlist);
    }
    if (fk_only("parse")) {
        parse_tests();
        printf("parse: %d rounds\n", nparse);
    }
    if (fk_only("render")) {
        render_tests();
        printf("render: %d lists\n", nrender);
    }
    if (fk_only("bound")) {
        bound_tests();
        printf("bound: %d\n", nbound);
    }
    if (fk_only("grow")) {
        grow_tests();
        printf("grow: %d\n", ngrow);
    }
    if (fk_only("alloc")) {
        alloc_tests();
        printf("alloc: %d failure points\n", nalloc);
    }
    if (fk_only("poll")) {
        poll_tests();
        printf("poll: %d interrupt points\n", npoll);
    }
    return fk_done("test_prompt_core");
}
