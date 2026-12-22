/*
 * prompt-model.h -- independent reference model for src/core/prompt, shared by test_prompt_core.c and src/fuzz/fuzz_prompt.c.
 * Fuzzy: brute force over every placement of the query in the item (exponential, small inputs) scoring each by the documented formula
 * (16 per match + position bonus, +8 per adjacent pair, -(distance+1) per gap), own class and case-fold tables; matching is smart-case.
 * List: flat arrays, the view rebuilt from scratch with an insertion sort by (clamped score desc, code points asc, index asc),
 * cursor/selection rules written as plain loops. Parsers: character-by-character grammar checks and a bitmap for choices.
 */
#ifndef PROMPT_MODEL_H
#define PROMPT_MODEL_H

#include "dyn-prompt.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PM_NEG (-1000000000)

static inline uint32_t pm_fold(uint32_t c)
{
    if (c >= 'A' && c <= 'Z')
        return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7)
        return c + 32;
    if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2)
        return c + 32;
    if (c >= 0x410 && c <= 0x42F)
        return c + 32;
    if (c >= 0x400 && c <= 0x40F)
        return c + 80;
    return c;
}

static inline void* pm_chk(void* p)
{
    if (!p)
        abort();
    return p;
}

enum { PM_WS, PM_PATH, PM_DELIM, PM_LOW, PM_UP, PM_DIG, PM_OTH };

static inline int pm_cls(uint32_t c)
{
    if (c == ' ' || c == '\t')
        return PM_WS;
    if (c == '/' || c == '\\')
        return PM_PATH;
    if (c == '_' || c == '-' || c == '.' || c == ':' || c == ',' || c == ';' || c == '|')
        return PM_DELIM;
    if (c >= '0' && c <= '9')
        return PM_DIG;
    if (c < 0x80)
        return c >= 'a' && c <= 'z' ? PM_LOW : c >= 'A' && c <= 'Z' ? PM_UP : PM_OTH;
    return pm_fold(c) != c ? PM_UP : PM_LOW;
}

static inline int pm_bonus(const uint32_t* s, size_t p)
{
    int cur = pm_cls(s[p]), prev;
    if (cur == PM_WS || cur == PM_PATH || cur == PM_DELIM)
        return 0;
    if (p == 0)
        return 8;
    prev = pm_cls(s[p - 1]);
    if (prev == PM_WS || prev == PM_PATH)
        return 8;
    if (prev == PM_DELIM)
        return 7;
    if (prev == PM_LOW && cur == PM_UP)
        return 6;
    if ((prev == PM_LOW || prev == PM_UP) && cur == PM_DIG)
        return 5;
    return 0;
}

static inline size_t pm_cps(const uint8_t* s, size_t n, uint32_t* out, size_t cap, uint32_t* total)
{
    size_t i = 0, k = 0;
    uint32_t t = 0;
    while (i < n) {
        uint32_t c = 0xFFFD;
        size_t l = 1, need = 0, j;
        uint8_t b = s[i], lo = 0x80, hi = 0xBF;
        if (b < 0x80) {
            c = b;
        } else {
            if (b >= 0xC2 && b <= 0xDF) {
                need = 1;
                c = b & 0x1F;
            } else if (b >= 0xE0 && b <= 0xEF) {
                need = 2;
                c = b & 0x0F;
                if (b == 0xE0)
                    lo = 0xA0;
                if (b == 0xED)
                    hi = 0x9F;
            } else if (b >= 0xF0 && b <= 0xF4) {
                need = 3;
                c = b & 0x07;
                if (b == 0xF0)
                    lo = 0x90;
                if (b == 0xF4)
                    hi = 0x8F;
            }
            if (need) {
                int ok = 1;
                for (j = 1; j <= need; j++) {
                    if (i + j >= n || s[i + j] < lo || s[i + j] > hi) {
                        ok = 0;
                        break;
                    }
                    c = (c << 6) | (s[i + j] & 0x3F);
                    lo = 0x80;
                    hi = 0xBF;
                }
                if (ok) {
                    l = need + 1;
                } else {
                    c = 0xFFFD;
                    l = j;
                }
            }
        }
        if (k < cap)
            out[k++] = c;
        t++;
        i += l;
    }
    *total = t;
    return k;
}

typedef struct {
    const uint32_t *q, *s;
    size_t nq, ns;
    int sens;
} pm_fz_t;

static inline int pm_eq(const pm_fz_t* f, size_t i, size_t j)
{
    return f->sens ? f->q[i] == f->s[j] : pm_fold(f->q[i]) == pm_fold(f->s[j]);
}

static inline long pm_rec(const pm_fz_t* f, size_t i, long prev)
{
    long best = PM_NEG;
    size_t p;
    if (i == f->nq)
        return 0;
    for (p = (size_t)(prev + 1); p < f->ns; p++) {
        long here, rest;
        if (!pm_eq(f, i, p))
            continue;
        here = 16 + pm_bonus(f->s, p);
        if (i > 0)
            here += (long)p == prev + 1 ? 8 : -((long)p - prev + 1);
        rest = pm_rec(f, i + 1, (long)p);
        if (rest > PM_NEG && here + rest > best)
            best = here + rest;
    }
    return best;
}

static inline int pm_fuzzy(const uint8_t* q, size_t nq, const uint8_t* s, size_t ns, long* score, uint32_t* total)
{
    uint32_t qc[PR_FZ_QMAX + 1], sc[PR_FZ_SMAX], qt, st;
    pm_fz_t f;
    size_t i;
    long r;
    f.nq = pm_cps(q, nq, qc, PR_FZ_QMAX + 1, &qt);
    f.ns = pm_cps(s, ns, sc, PR_FZ_SMAX, &st);
    f.q = qc;
    f.s = sc;
    f.sens = 0;
    for (i = 0; i < f.nq; i++)
        if (pm_fold(qc[i]) != qc[i])
            f.sens = 1;
    *total = st;
    if (!f.nq) {
        *score = 0;
        return 1;
    }
    r = pm_rec(&f, 0, -1);
    if (r <= PM_NEG)
        return 0;
    *score = r;
    return 1;
}

static inline long pm_check_align(const uint8_t* q, size_t nq, const uint8_t* s, size_t ns, const uint32_t* pos, size_t np)
{
    uint32_t qc[PR_FZ_QMAX + 1], sc[PR_FZ_SMAX], qt, st;
    pm_fz_t f;
    size_t i;
    long sum = 0;
    f.nq = pm_cps(q, nq, qc, PR_FZ_QMAX + 1, &qt);
    f.ns = pm_cps(s, ns, sc, PR_FZ_SMAX, &st);
    f.q = qc;
    f.s = sc;
    f.sens = 0;
    for (i = 0; i < f.nq; i++)
        if (pm_fold(qc[i]) != qc[i])
            f.sens = 1;
    if (np != f.nq)
        return PM_NEG;
    for (i = 0; i < np; i++) {
        if (pos[i] >= f.ns || (i && pos[i] <= pos[i - 1]) || !pm_eq(&f, i, pos[i]))
            return PM_NEG;
        sum += 16 + pm_bonus(sc, pos[i]);
        if (i)
            sum += pos[i] == pos[i - 1] + 1 ? 8 : -((long)pos[i] - (long)pos[i - 1] + 1);
    }
    return sum;
}

typedef struct {
    uint8_t** lab;
    size_t* nl;
    uint8_t* dis;
    uint8_t* sel;
    size_t n, cap;
    int multi, wrap;
    size_t minsel, maxsel;
    uint8_t q[PR_QUERY_MAX];
    size_t nq;
    size_t* view;
    size_t nv;
    long cur;
    size_t nsel;
    size_t page;
} pm_list_t;

static inline void pm_list_init(pm_list_t* m, int multi, int wrap, size_t minsel, size_t maxsel)
{
    memset(m, 0, sizeof *m);
    m->multi = multi;
    m->wrap = wrap;
    m->minsel = minsel;
    m->maxsel = maxsel;
    m->cur = -1;
    m->page = 10;
}

static inline void pm_list_free(pm_list_t* m)
{
    size_t i;
    for (i = 0; i < m->n; i++)
        free(m->lab[i]);
    free(m->lab);
    free(m->nl);
    free(m->dis);
    free(m->sel);
    free(m->view);
}

static inline long pm_first(const pm_list_t* m)
{
    size_t p;
    for (p = 0; p < m->nv; p++)
        if (!m->dis[m->view[p]])
            return (long)p;
    return -1;
}

static inline void pm_rebuild(pm_list_t* m)
{
    size_t i, k = 0, j;
    long* keys = (long*)pm_chk(malloc((m->n + 1) * sizeof(long)));
    free(m->view);
    m->view = (size_t*)pm_chk(malloc((m->n + 1) * sizeof(size_t)));
    for (i = 0; i < m->n; i++) {
        long sc;
        uint32_t tot;
        if (pm_fuzzy(m->q, m->nq, m->lab[i], m->nl[i], &sc, &tot)) {
            long cl = sc < -32768 ? -32768 : sc > 32767 ? 32767 : sc;
            keys[i] = ((65535 - (cl + 32768)) << 16) | (tot > 65535 ? 65535 : tot);
            if (!m->nq)
                keys[i] = 0;
            m->view[k++] = i;
        }
    }
    for (i = 1; i < k; i++) {
        size_t v = m->view[i];
        j = i;
        while (j > 0 && (keys[m->view[j - 1]] > keys[v] || (keys[m->view[j - 1]] == keys[v] && m->view[j - 1] > v))) {
            m->view[j] = m->view[j - 1];
            j--;
        }
        m->view[j] = v;
    }
    m->nv = k;
    free(keys);
    m->cur = pm_first(m);
}

static inline void pm_add(pm_list_t* m, const uint8_t* s, size_t n, int dis)
{
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 8;
        m->lab = (uint8_t**)pm_chk(realloc(m->lab, m->cap * sizeof *m->lab));
        m->nl = (size_t*)pm_chk(realloc(m->nl, m->cap * sizeof *m->nl));
        m->dis = (uint8_t*)pm_chk(realloc(m->dis, m->cap));
        m->sel = (uint8_t*)pm_chk(realloc(m->sel, m->cap));
    }
    m->lab[m->n] = (uint8_t*)pm_chk(malloc(n + 1));
    memcpy(m->lab[m->n], s, n);
    m->nl[m->n] = n;
    m->dis[m->n] = (uint8_t)dis;
    m->sel[m->n] = 0;
    m->n++;
    m->nq = 0;
    pm_rebuild(m);
}

static inline void pm_query(pm_list_t* m, const uint8_t* q, size_t n)
{
    memcpy(m->q, q, n);
    m->nq = n;
    pm_rebuild(m);
}

static inline int pm_ok(const pm_list_t* m, size_t p)
{
    return !m->dis[m->view[p]];
}

static inline unsigned pm_setcur(pm_list_t* m, long p)
{
    if (p == m->cur)
        return 0;
    m->cur = p;
    return PR_EV_CHANGED;
}

static inline unsigned pm_cmd(pm_list_t* m, int cmd)
{
    long p, nv = (long)m->nv, c = m->cur, t;
    unsigned ev = 0;
    size_t i;
    switch (cmd) {
    case PR_C_UP:
    case PR_C_DOWN: {
        int d = cmd == PR_C_UP ? -1 : 1;
        if (c < 0)
            return PR_EV_BELL;
        for (p = c + d; p >= 0 && p < nv; p += d)
            if (pm_ok(m, (size_t)p))
                return pm_setcur(m, p);
        if (m->wrap) {
            for (p = d > 0 ? 0 : nv - 1; p != c; p += d)
                if (pm_ok(m, (size_t)p))
                    return pm_setcur(m, p);
        }
        return PR_EV_BELL;
    }
    case PR_C_PAGE_UP:
        if (c < 0)
            return PR_EV_BELL;
        t = c > (long)m->page ? c - (long)m->page : 0;
        for (p = t; p < c; p++)
            if (pm_ok(m, (size_t)p))
                return pm_setcur(m, p);
        for (p = t - 1; p >= 0; p--)
            if (pm_ok(m, (size_t)p))
                return pm_setcur(m, p);
        return PR_EV_BELL;
    case PR_C_PAGE_DOWN:
        if (c < 0)
            return PR_EV_BELL;
        t = c + (long)m->page < nv ? c + (long)m->page : nv - 1;
        for (p = t; p > c; p--)
            if (pm_ok(m, (size_t)p))
                return pm_setcur(m, p);
        for (p = t + 1; p < nv; p++)
            if (pm_ok(m, (size_t)p))
                return pm_setcur(m, p);
        return PR_EV_BELL;
    case PR_C_HOME:
        p = pm_first(m);
        return p < 0 ? PR_EV_BELL : pm_setcur(m, p);
    case PR_C_END:
        for (p = nv - 1; p >= 0; p--)
            if (pm_ok(m, (size_t)p))
                return pm_setcur(m, p);
        return PR_EV_BELL;
    case PR_C_TOGGLE:
        if (!m->multi || c < 0)
            return PR_EV_BELL;
        i = m->view[c];
        if (m->sel[i]) {
            m->sel[i] = 0;
            m->nsel--;
            return PR_EV_CHANGED;
        }
        if (m->maxsel && m->nsel >= m->maxsel)
            return PR_EV_BELL;
        m->sel[i] = 1;
        m->nsel++;
        return PR_EV_CHANGED;
    case PR_C_ALL: {
        int all = 1, any = 0;
        if (!m->multi)
            return PR_EV_BELL;
        for (p = 0; p < nv; p++)
            if (pm_ok(m, (size_t)p)) {
                any = 1;
                if (!m->sel[m->view[p]])
                    all = 0;
            }
        if (!any)
            return PR_EV_BELL;
        for (p = 0; p < nv; p++) {
            i = m->view[p];
            if (m->dis[i])
                continue;
            if (all) {
                m->sel[i] = 0;
                m->nsel--;
                ev = PR_EV_CHANGED;
            } else if (!m->sel[i]) {
                if (m->maxsel && m->nsel >= m->maxsel) {
                    ev |= PR_EV_BELL;
                    break;
                }
                m->sel[i] = 1;
                m->nsel++;
                ev |= PR_EV_CHANGED;
            }
        }
        return ev;
    }
    case PR_C_NONE:
        if (!m->multi)
            return PR_EV_BELL;
        if (!m->nsel)
            return 0;
        for (i = 0; i < m->n; i++)
            m->sel[i] = 0;
        m->nsel = 0;
        return PR_EV_CHANGED;
    default:
        return PR_EV_BELL;
    }
}

static inline size_t pm_result(const pm_list_t* m, uint32_t* out)
{
    size_t i, k = 0;
    if (!m->multi) {
        if (m->cur < 0)
            return 0;
        out[0] = (uint32_t)m->view[m->cur];
        return 1;
    }
    for (i = 0; i < m->n; i++)
        if (m->sel[i])
            out[k++] = (uint32_t)i;
    return k;
}

static inline int pm_yesno(const char* s)
{
    char b[16];
    size_t a = 0, e = strlen(s), n, k;
    while (a < e && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
        a++;
    while (e > a && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n'))
        e--;
    n = e - a;
    if (!n)
        return 2;
    if (n > 3)
        return -1;
    for (k = 0; k < n; k++)
        b[k] = s[a + k] >= 'A' && s[a + k] <= 'Z' ? (char)(s[a + k] + 32) : s[a + k];
    b[n] = 0;
    if (!strcmp(b, "y") || !strcmp(b, "yes"))
        return 1;
    if (!strcmp(b, "n") || !strcmp(b, "no"))
        return 0;
    return -1;
}

static inline int pm_blank(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline long pm_choices(const uint8_t* s, size_t n, size_t count, int single, uint8_t* mark)
{
    size_t p = 0, ntok = 0, i, want = 0;
    memset(mark, 0, 64);
    while (p < n) {
        long x = 0, y;
        size_t st;
        if (pm_blank(s[p]) || s[p] == ',') {
            p++;
            continue;
        }
        st = p;
        while (p < n && s[p] >= '0' && s[p] <= '9') {
            x = x * 10 + (s[p] - '0');
            if (x > 0xFFFFFFFFL)
                x = 0xFFFFFFFFL;
            p++;
        }
        if (p == st)
            return PR_E_SYNTAX;
        y = x;
        if (p < n && s[p] == '-') {
            size_t st2;
            if (single)
                return PR_E_SYNTAX;
            st2 = ++p;
            y = 0;
            while (p < n && s[p] >= '0' && s[p] <= '9') {
                y = y * 10 + (s[p] - '0');
                if (y > 0xFFFFFFFFL)
                    y = 0xFFFFFFFFL;
                p++;
            }
            if (p == st2)
                return PR_E_SYNTAX;
        }
        if (p < n && !pm_blank(s[p]) && s[p] != ',')
            return PR_E_SYNTAX;
        if (x < 1 || y < x || y > (long)count)
            return y < x ? PR_E_SYNTAX : PR_E_ARG;
        ntok++;
        if (single && ntok > 1)
            return PR_E_SYNTAX;
        for (i = (size_t)x; i <= (size_t)y; i++)
            mark[i - 1] = 1;
    }
    if (!ntok)
        return PR_E_SYNTAX;
    for (i = 0; i < 64; i++)
        want += mark[i];
    return (long)want;
}

static inline int pm_number(const uint8_t* s, size_t n, double* out)
{
    size_t a = 0, b = n, p, dg = 0, fr = 0, ex = 0;
    int ok;
    char tmp[PR_NUMBER_MAX + 2];
    double want;
    while (a < b && pm_blank(s[a]))
        a++;
    while (b > a && pm_blank(s[b - 1]))
        b--;
    p = a;
    if (p < b && (s[p] == '+' || s[p] == '-'))
        p++;
    while (p < b && s[p] >= '0' && s[p] <= '9')
        p++, dg++;
    if (p < b && s[p] == '.') {
        p++;
        while (p < b && s[p] >= '0' && s[p] <= '9')
            p++, fr++;
    }
    ok = dg + fr > 0;
    if (ok && p < b && (s[p] == 'e' || s[p] == 'E')) {
        p++;
        if (p < b && (s[p] == '+' || s[p] == '-'))
            p++;
        while (p < b && s[p] >= '0' && s[p] <= '9')
            p++, ex++;
        ok = ex > 0;
    }
    if (!(ok && p == b && b > a) || b - a > PR_NUMBER_MAX)
        return PR_E_SYNTAX;
    memcpy(tmp, s + a, b - a);
    tmp[b - a] = 0;
    want = strtod(tmp, NULL);
    if (!isfinite(want))
        return PR_E_SYNTAX;
    *out = want;
    return 0;
}

#endif
