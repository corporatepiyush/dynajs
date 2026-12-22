#include "cronk.h"

#include <stdio.h>
#include <string.h>

enum { K_SEC, K_MIN, K_HOUR, K_DOM, K_MON, K_DOW };

static const int k_lo[6] = { 0, 0, 0, 1, 1, 0 };
static const int k_hi[6] = { 59, 59, 23, 31, 12, 7 };
static const char* const k_name[6] = { "second", "minute", "hour", "day-of-month", "month", "day-of-week" };
static const char k_months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
static const char k_days[] = "sunmontuewedthufrisat";

typedef struct {
    const char* p;
    const char* e;
    int kind;
    unsigned flags;
    cronk_t* c;
    char* err;
    size_t cap;
} pctx;

static int fail(pctx* x, const char* what)
{
    if (x->err && x->cap)
        snprintf(x->err, x->cap, "%s field: %s", k_name[x->kind], what);
    return -1;
}

static int lower(int ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
}

static int is_alpha(int ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

static int is_digit(int ch)
{
    return ch >= '0' && ch <= '9';
}

static int parse_value(pctx* x, int* out)
{
    const char* p = x->p;
    if (p < x->e && is_digit((unsigned char)*p)) {
        int v = 0, nd = 0;
        while (p < x->e && is_digit((unsigned char)*p)) {
            if (++nd > 4)
                return fail(x, "number too long");
            v = v * 10 + (*p - '0');
            p++;
        }
        x->p = p;
        *out = v;
        return 0;
    }
    if ((x->kind == K_MON || x->kind == K_DOW) && p + 3 <= x->e && is_alpha((unsigned char)p[0])) {
        const char* tab = x->kind == K_MON ? k_months : k_days;
        int n = x->kind == K_MON ? 12 : 7, i;
        if (p + 3 < x->e && is_alpha((unsigned char)p[3]) && !(x->kind == K_DOW && (p[3] == 'L' || p[3] == 'l') && (p + 4 == x->e || !is_alpha((unsigned char)p[4]))))
            return fail(x, "unknown name");
        for (i = 0; i < n; i++) {
            if (lower((unsigned char)p[0]) == tab[i * 3] && lower((unsigned char)p[1]) == tab[i * 3 + 1] && lower((unsigned char)p[2]) == tab[i * 3 + 2]) {
                *out = x->kind == K_MON ? i + 1 : i;
                x->p = p + 3;
                return 0;
            }
        }
        return fail(x, "unknown name");
    }
    return fail(x, "expected a number or name");
}

static int parse_number(pctx* x, int* out)
{
    if (x->p >= x->e || !is_digit((unsigned char)*x->p))
        return fail(x, "expected a number");
    return parse_value(x, out);
}

static uint64_t* target_bits(pctx* x)
{
    cronk_t* c = x->c;
    switch (x->kind) {
    case K_SEC:
        return &c->sec;
    case K_MIN:
        return &c->min;
    case K_HOUR:
        return &c->hour;
    case K_DOM:
        return &c->dom;
    default:
        return &c->mon;
    }
}

static void set_range(pctx* x, int a, int b, int step)
{
    int i;
    if (x->kind == K_DOW) {
        for (i = a; i <= b; i += step)
            x->c->dow = (uint8_t)(x->c->dow | (1u << (i % 7)));
        return;
    }
    {
        uint64_t* bits = target_bits(x);
        for (i = a; i <= b; i += step)
            *bits |= (uint64_t)1 << i;
    }
}

static int parse_step(pctx* x, int* step)
{
    int v = 0;
    x->p++;
    if (parse_number(x, &v) < 0)
        return -1;
    if (v < 1)
        return fail(x, "step must be at least 1");
    *step = v;
    return 0;
}

static int parse_dom_ext(pctx* x, int* handled)
{
    const char* p = x->p;
    cronk_t* c = x->c;
    *handled = 0;
    if (p < x->e && (*p == 'L' || *p == 'l')) {
        *handled = 1;
        p++;
        if (p < x->e && (*p == 'W' || *p == 'w')) {
            c->domLW = 1;
            x->p = p + 1;
            return 0;
        }
        if (p < x->e && *p == '-') {
            int v = 0;
            x->p = p + 1;
            if (parse_number(x, &v) < 0)
                return -1;
            if (v < 1 || v > 30)
                return fail(x, "L-offset out of range 1-30");
            c->domL |= (uint64_t)1 << v;
            return 0;
        }
        c->domL |= 1;
        x->p = p;
    }
    return 0;
}

static int parse_item(pctx* x, int first)
{
    int a = 0, b = 0, step = 1, lo = k_lo[x->kind], hi = k_hi[x->kind], handled = 0, ext = (x->flags & CRONK_EXT) != 0, range = 0;
    const char* p = x->p;
    if (p >= x->e)
        return fail(x, "empty list item");
    if (ext && x->kind == K_DOM) {
        if (parse_dom_ext(x, &handled) < 0)
            return -1;
        if (handled)
            return 0;
    }
    if (*p == '*' || (*p == '?' && ext && (x->kind == K_DOM || x->kind == K_DOW))) {
        if (first) {
            if (x->kind == K_DOM)
                x->c->domStar = 1;
            if (x->kind == K_DOW)
                x->c->dowStar = 1;
        }
        a = lo;
        b = hi;
        range = 1;
        x->p = p + 1;
    } else {
        if (parse_value(x, &a) < 0)
            return -1;
        p = x->p;
        if (p < x->e && *p == '-') {
            x->p = p + 1;
            if (parse_value(x, &b) < 0)
                return -1;
            range = 1;
        } else {
            b = a;
            if (ext && x->kind == K_DOW && p < x->e && (*p == 'L' || *p == 'l')) {
                if (a < 0 || a > 7)
                    return fail(x, "value out of range");
                x->c->dowLast = (uint8_t)(x->c->dowLast | (1u << (a % 7)));
                x->p = p + 1;
                return 0;
            }
            if (ext && x->kind == K_DOW && p < x->e && *p == '#') {
                int nth = 0;
                x->p = p + 1;
                if (parse_number(x, &nth) < 0)
                    return -1;
                if (a < 0 || a > 7)
                    return fail(x, "value out of range");
                if (nth < 1 || nth > 5)
                    return fail(x, "# occurrence out of range 1-5");
                x->c->dowNth[a % 7] = (uint8_t)(x->c->dowNth[a % 7] | (1u << nth));
                return 0;
            }
            if (ext && x->kind == K_DOM && p < x->e && (*p == 'W' || *p == 'w')) {
                if (a < 1 || a > 31)
                    return fail(x, "value out of range");
                x->c->domW |= (uint64_t)1 << a;
                x->p = p + 1;
                return 0;
            }
        }
        if (a < lo || a > hi || b < lo || b > hi)
            return fail(x, "value out of range");
        if (range && a > b)
            return fail(x, "range start exceeds end");
    }
    if (x->p < x->e && *x->p == '/') {
        if (!range && !ext)
            return fail(x, "a step needs a range or *");
        if (!range)
            b = hi;
        if (parse_step(x, &step) < 0)
            return -1;
    }
    set_range(x, a, b, step);
    return 0;
}

static int parse_field(pctx* x, const char* s, size_t n, int kind)
{
    const char* e = s + n;
    x->kind = kind;
    x->p = s;
    x->e = e;
    for (;;) {
        const char* from = x->p;
        if (parse_item(x, from == s) < 0)
            return -1;
        if (x->p < e && *x->p == ',') {
            x->p++;
            continue;
        }
        break;
    }
    if (x->p != e)
        return fail(x, "unexpected character");
    return 0;
}

static int alias(const char* s, size_t n, const char** expr, int* reboot)
{
    static const struct {
        const char* name;
        const char* expr;
    } t[] = {
        { "@yearly", "0 0 1 1 *" }, { "@annually", "0 0 1 1 *" }, { "@monthly", "0 0 1 * *" },
        { "@weekly", "0 0 * * 0" }, { "@daily", "0 0 * * *" }, { "@midnight", "0 0 * * *" },
        { "@hourly", "0 * * * *" }, { "@reboot", "0 0 1 1 *" }
    };
    size_t i, j;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        size_t m = strlen(t[i].name);
        if (m != n)
            continue;
        for (j = 0; j < m && lower((unsigned char)s[j]) == t[i].name[j]; j++) { }
        if (j == m) {
            *expr = t[i].expr;
            *reboot = strcmp(t[i].name, "@reboot") == 0;
            return 1;
        }
    }
    return 0;
}

int cronk_parse(const char* s, size_t n, unsigned flags, cronk_t* out, char* err, size_t errcap)
{
    const char* tok[6];
    size_t tl[6], i = 0;
    int nt = 0, reboot = 0;
    pctx x;
    cronk_t c;
    memset(&c, 0, sizeof c);
    x.flags = flags;
    x.c = &c;
    x.err = err;
    x.cap = errcap;
    x.kind = K_SEC;
    if (err && errcap)
        err[0] = 0;
    if (!s || n == 0 || n > CRONK_MAX_EXPR) {
        if (err && errcap)
            snprintf(err, errcap, "%s", n == 0 ? "empty expression" : "expression too long");
        return -1;
    }
    for (i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if ((ch < 0x20 && ch != '\t') || ch > 0x7e) {
            if (err && errcap)
                snprintf(err, errcap, "invalid character at offset %zu", i);
            return -1;
        }
    }
    i = 0;
    while (i < n) {
        size_t st;
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
        if (i >= n)
            break;
        st = i;
        while (i < n && s[i] != ' ' && s[i] != '\t')
            i++;
        if (nt == 6) {
            if (err && errcap)
                snprintf(err, errcap, "expected 5 or 6 fields");
            return -1;
        }
        tok[nt] = s + st;
        tl[nt++] = i - st;
    }
    if (nt == 1 && tok[0][0] == '@') {
        const char* ex;
        if (!alias(tok[0], tl[0], &ex, &reboot)) {
            if (err && errcap)
                snprintf(err, errcap, "unknown alias");
            return -1;
        }
        if (cronk_parse(ex, strlen(ex), 0, &c, err, errcap) < 0)
            return -1;
        c.reboot = (uint8_t)reboot;
        c.dayAnd = (uint8_t)((flags & CRONK_DAY_AND) != 0);
        *out = c;
        return 0;
    }
    if (nt != 5 && nt != 6) {
        if (err && errcap)
            snprintf(err, errcap, "expected 5 or 6 fields, got %d", nt);
        return -1;
    }
    if ((nt == 5 && (flags & CRONK_F6)) || (nt == 6 && (flags & CRONK_F5))) {
        if (err && errcap)
            snprintf(err, errcap, "expected %d fields, got %d", nt == 5 ? 6 : 5, nt);
        return -1;
    }
    {
        int f;
        c.hasSec = (uint8_t)(nt == 6);
        if (nt == 5)
            c.sec = 1;
        for (f = 0; f < nt; f++) {
            if (parse_field(&x, tok[f], tl[f], nt == 6 ? f : f + 1) < 0)
                return -1;
        }
    }
    c.dayAnd = (uint8_t)((flags & CRONK_DAY_AND) != 0);
    *out = c;
    return 0;
}
