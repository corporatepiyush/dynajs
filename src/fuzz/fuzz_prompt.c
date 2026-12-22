#include "../../tests/lib/dyn-fuzzkit.h"
#include "../../tests/term/prompt-model.h"

#include <sanitizer/allocator_interface.h>

#define MAXIN 2048
#define MAXITEMS 24

static void die(const char* m)
{
    fprintf(stderr, "oracle: %s\n", m);
    abort();
}

static const char* const alpha[] = { "a", "b", "c", "A", "B", "0", "1", " ", "/", "_", "-", ".", "ab", "\xc3\xa9", "\xc3\x89", "\xe4\xb8\xad", "\xff", "\xf0\x9f\x98\x80", "\xc3", "\x89", "\xe4\xb8", "\xad", "x", "X", "ca" };
#define NALPHA ((int)(sizeof alpha / sizeof alpha[0]))

static void dump(const char* w, const uint8_t* b, size_t n)
{
    size_t i;
    fprintf(stderr, "%s [", w);
    for (i = 0; i < n; i++)
        fprintf(stderr, "%02x", b[i]);
    fprintf(stderr, "]\n");
}

typedef struct {
    const uint8_t* d;
    size_t n, i;
} rd_t;

static int rd_has(const rd_t* r)
{
    return r->i < r->n;
}

static uint8_t rd_byte(rd_t* r)
{
    return r->i < r->n ? r->d[r->i++] : 0;
}

static size_t rd_text(rd_t* r, uint8_t* out, size_t maxcp)
{
    size_t k = 0, cp = rd_byte(r) % (maxcp + 1), i;
    for (i = 0; i < cp; i++) {
        const char* a = alpha[rd_byte(r) % NALPHA];
        size_t l = strlen(a);
        memcpy(out + k, a, l);
        k += l;
    }
    return k;
}

static long f_calls, f_at, f_live, p_calls, p_at;

typedef struct {
    size_t n;
    max_align_t pad;
} ahdr;

static void* f_alloc(void* p, size_t n)
{
    ahdr* h = p ? (ahdr*)p - 1 : NULL;
    ahdr* q;
    if (!n) {
        if (h) {
            f_live--;
            free(h);
        }
        return NULL;
    }
    f_calls++;
    if (f_at && f_calls == f_at)
        return NULL;
    q = (ahdr*)realloc(h, sizeof(ahdr) + n);
    if (!q)
        return NULL;
    if (!h)
        f_live++;
    q->n = n;
    return q + 1;
}

static int f_poll(void* ud)
{
    (void)ud;
    p_calls++;
    return p_at && p_calls == p_at;
}

static void check_state(const pr_list_t* l, size_t n)
{
    uint32_t out[MAXITEMS + 1];
    size_t k = pr_list_result(l, out, MAXITEMS), i;
    long cur = pr_list_current(l);
    if (pr_list_count(l) != n)
        die("count");
    if (pr_list_matches(l) > n)
        die("matches over count");
    if (cur < -1 || cur >= (long)n)
        die("current out of range");
    for (i = 0; i < k && i < MAXITEMS; i++)
        if (out[i] >= n)
            die("result index out of range");
    if (pr_list_nsel(l) > n)
        die("nsel over count");
}

static void model_pass(rd_t* r)
{
    uint8_t flags = rd_byte(r), lim = rd_byte(r);
    int multi = flags & 1, wrap = (flags >> 1) & 1;
    size_t minsel = multi ? lim & 3 : 0, maxsel = multi && (lim & 4) ? 1 + (size_t)((lim >> 3) & 3) : 0;
    size_t n = 1 + rd_byte(r) % MAXITEMS, i;
    pr_list_cfg_t cfg;
    pr_list_t* l;
    pm_list_t m;
    uint8_t qbuf[64];
    size_t qn = 0;
    memset(&cfg, 0, sizeof cfg);
    cfg.flags = (multi ? PR_L_MULTI : 0) | (wrap ? PR_L_WRAP : 0);
    cfg.min_sel = (uint32_t)minsel;
    cfg.max_sel = (uint32_t)maxsel;
    l = pr_list_new(&cfg);
    if (!l)
        die("list_new");
    pm_list_init(&m, multi, wrap, minsel, maxsel);
    for (i = 0; i < n; i++) {
        uint8_t s[64];
        size_t k = rd_text(r, s, 8);
        int dis = rd_byte(r) % 7 == 0;
        if (pr_list_add(l, s, k, NULL, 0, dis))
            die("add");
        pm_add(&m, s, k, dis);
    }
    while (rd_has(r)) {
        uint8_t b = rd_byte(r);
        int kind = b >> 4;
        unsigned ev, mev;
        if (kind < 3) {
            qn = rd_text(r, qbuf, 4);
            {
                long got = pr_list_set_query(l, qbuf, qn);
                pm_query(&m, qbuf, qn);
                if (got != (long)m.nv)
                    die("query match count");
            }
        } else if (kind < 10) {
            int cmd = (b & 15) % PR_C_COUNT;
            ev = pr_list_cmd(l, cmd);
            mev = pm_cmd(&m, cmd);
            if (ev != mev)
                die("command events");
        } else if (kind == 10 && multi) {
            size_t idx = rd_byte(r) % n;
            int on = b & 1, want = 0, got = pr_list_select(l, idx, on);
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
            if (got != want)
                die("select result");
        } else if (kind == 11) {
            size_t idx = rd_byte(r) % n, p;
            int got = pr_list_goto(l, idx), want = PR_E_ARG;
            if (!m.dis[idx])
                for (p = 0; p < m.nv; p++)
                    if (m.view[p] == idx) {
                        want = 0;
                        m.cur = (long)p;
                    }
            if (got != want)
                die("goto result");
        } else {
            pr_list_view_t v;
            size_t rows = 1 + (b & 15), cols = 1 + rd_byte(r) % 40;
            if (pr_list_render(l, cols, rows, (b >> 4) & 3, &v))
                die("render");
            if (v.total != m.nv || v.nlines > rows)
                die("render shape");
            m.page = rows;
        }
        if (pr_list_matches(l) != m.nv)
            die("matches");
        if (pr_list_current(l) != (m.cur < 0 ? -1 : (long)m.view[m.cur]))
            die("current");
        if (pr_list_nsel(l) != m.nsel)
            die("nsel");
        {
            uint32_t a[MAXITEMS + 1], c[MAXITEMS + 1];
            size_t na = pr_list_result(l, a, MAXITEMS), nb = pm_result(&m, c);
            if (na != nb || memcmp(a, c, nb * sizeof *a))
                die("result");
            if (pr_list_accept(l) != (multi ? (m.nsel < minsel ? PR_E_MIN : 0) : (m.cur < 0 ? PR_E_EMPTY : 0)))
                die("accept");
        }
    }
    pr_list_free(l);
    pm_list_free(&m);
}

static void fuzzy_pass(rd_t* r)
{
    int round;
    for (round = 0; round < 4 && rd_has(r); round++) {
        uint8_t q[64], s[96];
        size_t nq = rd_text(r, q, 5), ns = rd_text(r, s, 11);
        pr_fz_t* fz;
        int32_t sc = -77, sc2 = -77;
        uint32_t ncp = 0, mt, pos[PR_FZ_QMAX];
        size_t np = 99;
        long ms = 0;
        int want, got;
        if (pr_fz_new(&fz, NULL, q, nq))
            die("fz_new");
        want = pm_fuzzy(q, nq, s, ns, &ms, &mt);
        got = pr_fz_score(fz, s, ns, &sc, &ncp);
        if (got != want || (want && sc != ms) || ncp != mt) {
            dump("query", q, nq);
            dump("item", s, ns);
            fprintf(stderr, "core %d/%d/%u model %d/%ld/%u\n", got, (int)sc, ncp, want, ms, mt);
            die("fuzzy score");
        }
        got = pr_fz_match(fz, s, ns, &sc2, pos, PR_FZ_QMAX, &np);
        if (got != want)
            die("fuzzy match flag");
        if (got == 1 && nq && (sc2 != sc || np != pr_fz_len(fz) || pm_check_align(q, nq, s, ns, pos, np) != sc2))
            die("fuzzy alignment");
        pr_fz_free(fz);
    }
}

static void parse_pass(rd_t* r)
{
    uint8_t buf[80], mark[64];
    size_t n = rd_byte(r) % 40, i, count;
    char z[81];
    double dv = 0, want = 0;
    uint32_t out[64];
    int single, w;
    long got, wl, j;
    for (i = 0; i < n; i++)
        buf[i] = (uint8_t)" \t,-0123456789yYnNesoE+.\nx"[rd_byte(r) % 26];
    memcpy(z, buf, n);
    z[n] = 0;
    if (pr_parse_yesno(buf, n) != pm_yesno(z))
        die("yesno");
    got = pr_parse_number(buf, n, 0, &dv);
    w = pm_number(buf, n, &want);
    if (got != w || (w == 0 && dv != want)) {
        dump("number input", buf, n);
        fprintf(stderr, "core %ld model %d\n", got, w);
        die("number");
    }
    (void)pr_parse_number(buf, n, PR_N_INTEGER, &dv);
    count = 1 + rd_byte(r) % 20;
    single = rd_byte(r) & 1;
    got = pr_parse_choices(buf, n, count, single, out, 64);
    wl = pm_choices(buf, n, count, single, mark);
    if (got != wl) {
        dump("choices input", buf, n);
        fprintf(stderr, "count %zu single %d core %ld model %ld\n", count, single, got, wl);
        die("choices result");
    }
    for (j = 0; j < got; j++)
        if (out[j] >= 64 || !mark[out[j]] || (j && out[j] <= out[j - 1]))
            die("choices order or range");
}

static void robust_pass(rd_t* r)
{
    uint8_t flags = rd_byte(r);
    pr_list_cfg_t cfg;
    pr_list_t* l;
    size_t n = 0, i, ops = 0;
    memset(&cfg, 0, sizeof cfg);
    cfg.flags = (flags & 1 ? PR_L_MULTI : 0) | (flags & 2 ? PR_L_WRAP : 0);
    cfg.env.alloc = f_alloc;
    cfg.env.poll = f_poll;
    f_calls = p_calls = f_live = 0;
    f_at = 1 + rd_byte(r) % 60;
    p_at = (flags & 4) ? 1 + rd_byte(r) % 4 : 0;
    if (flags & 8)
        f_at = 0;
    l = pr_list_new(&cfg);
    if (!l) {
        if (f_live)
            die("leak after failed list_new");
        return;
    }
    for (i = 0; i < MAXITEMS && rd_has(r); i++) {
        uint8_t s[64];
        size_t k = rd_text(r, s, 8);
        if (pr_list_add(l, s, k, NULL, 0, rd_byte(r) % 5 == 0) == 0)
            n++;
        check_state(l, n);
    }
    while (rd_has(r) && ops++ < 40) {
        uint8_t b = rd_byte(r);
        if (b < 100) {
            uint8_t q[64];
            size_t qn = rd_text(r, q, 4), mb = pr_list_matches(l), nsel = pr_list_nsel(l);
            long cur = pr_list_current(l), got = pr_list_set_query(l, q, qn);
            if (got < 0 && (pr_list_matches(l) != mb || pr_list_current(l) != cur || pr_list_nsel(l) != nsel))
                die("failed query changed the list");
        } else if (b < 200) {
            (void)pr_list_cmd(l, b % PR_C_COUNT);
        } else {
            pr_list_view_t v;
            (void)pr_list_render(l, 1 + b % 30, 1 + b % 7, b & 3, &v);
        }
        check_state(l, n);
    }
    f_at = 0;
    p_at = 0;
    pr_list_free(l);
    if (f_live)
        die("allocator imbalance after free");
}

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    double d;
    uint32_t out[4];
    (void)argc;
    (void)argv;
    (void)pr_parse_number((const uint8_t*)"1.5e3", 5, 0, &d);
    (void)pr_parse_number((const uint8_t*)"1", 1, PR_N_INTEGER, &d);
    (void)pr_parse_choices((const uint8_t*)"1", 1, 3, 0, out, 4);
    (void)pr_parse_yesno((const uint8_t*)"y", 1);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before;
    rd_t r;
    if (size < 4)
        return 0;
    before = __sanitizer_get_current_allocated_bytes();
    r.d = data + 1;
    r.n = (size - 1 > MAXIN ? MAXIN : size - 1);
    r.i = 0;
    switch (data[0] % 4) {
    case 0:
        model_pass(&r);
        break;
    case 1:
        fuzzy_pass(&r);
        break;
    case 2:
        parse_pass(&r);
        break;
    default:
        robust_pass(&r);
        break;
    }
    if (__sanitizer_get_current_allocated_bytes() != before)
        die("prompt core leaked");
    return 0;
}
