// Independent reference model of core/args for one fixed command (see am_spec): written from the documented GNU rules, sharing no code with src/core/args.
// am_expect() renders the outcome of an argv as canonical text, am_dump() renders the real args_result the same way; the two must be equal byte for byte.
#ifndef ARGS_MODEL_H
#define ARGS_MODEL_H

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "args/args.h"
#include "dyn-sb.h"

enum { AM_ALL, AM_BETA, AM_VERB, AM_NUM, AM_NAME, AM_LIST, AM_COLOR, AM_RATIO, AM_IMP, AM_ONCE, AM_NOPT };
enum { AK_BOOL, AK_NEGBOOL, AK_COUNT, AK_INT, AK_STR, AK_LIST, AK_ENUM, AK_FLOAT, AK_IMPSTR, AK_ONCE };
enum { AM_FABBREV = 1, AM_FPOSIX = 2 };

typedef struct {
    const char* lng;
    char sh;
    int kind;
} am_def;

static const am_def am_defs[AM_NOPT] = {
    { "all", 'a', AK_BOOL }, { "beta", 'b', AK_NEGBOOL }, { "verbose", 'v', AK_COUNT }, { "num", 'n', AK_INT }, { "name", 's', AK_STR },
    { "list", 'l', AK_LIST }, { "color", 'c', AK_ENUM }, { "ratio", 'r', AK_FLOAT }, { "imp", 'i', AK_IMPSTR }, { "once", 'o', AK_ONCE },
};

static const char* const am_colors[3] = { "red", "green", "blue" };
static const char* const am_descs[AM_NOPT] = {
    "Include every entry, even the ones whose names begin with a dot.", "Enable the beta behaviour; --no-beta switches it off again.", "Print more detail; repeat the flag for more.",
    "How many things to do, between -1000 and 1000.", "A free-form name.\nSecond paragraph of the description, long enough to need wrapping at narrow widths.",
    "Comma separated items; the option may repeat.", "Pick a colour.", "A ratio between -100 and 100.", "Takes a value only with an equals sign or glued to the short flag.", "May be given once.",
};

static args_spec* am_spec(void)
{
    static const char* const ch[3] = { "red", "green", "blue" };
    static const char* const ik[1] = { "dflt" };
    args_spec* s = args_spec_new();
    args_status st;
    args_cmd_def cd;
    args_opt_def d;
    args_pos_def pd;
    int i;
    memset(&cd, 0, sizeof cd);
    cd.name = "prog";
    cd.version = "1.0";
    cd.description = "A model command with one option of every kind.\nIt exists to be compared with an independent reference parser.";
    cd.epilog = "See the reference model for the rules.";
    if (!s || args_cmd_set(args_spec_root(s), &cd, &st))
        abort();
    for (i = 0; i < AM_NOPT; i++) {
        char sh[2] = { am_defs[i].sh, 0 };
        static char shs[AM_NOPT][2];
        memcpy(shs[i], sh, 2);
        memset(&d, 0, sizeof d);
        d.name = am_defs[i].lng;
        d.short_name = shs[i];
        d.description = am_descs[i];
        switch (am_defs[i].kind) {
        case AK_BOOL:
            d.type = ARGS_T_BOOL;
            break;
        case AK_NEGBOOL:
            d.type = ARGS_T_BOOL;
            d.flags = ARGS_F_NEGATABLE;
            break;
        case AK_COUNT:
            d.type = ARGS_T_COUNT;
            break;
        case AK_INT:
            d.type = ARGS_T_INT;
            d.has_range = ARGS_R_MIN | ARGS_R_MAX;
            d.imin = -1000;
            d.imax = 1000;
            break;
        case AK_STR:
            d.type = ARGS_T_STRING;
            break;
        case AK_LIST:
            d.type = ARGS_T_LIST;
            d.item_type = ARGS_T_STRING;
            d.delimiter = ',';
            break;
        case AK_ENUM:
            d.type = ARGS_T_ENUM;
            d.choices = ch;
            d.n_choices = 3;
            break;
        case AK_FLOAT:
            d.type = ARGS_T_FLOAT;
            d.has_range = ARGS_R_MIN | ARGS_R_MAX;
            d.fmin = -100.0;
            d.fmax = 100.0;
            break;
        case AK_IMPSTR:
            d.type = ARGS_T_STRING;
            d.implicit = ik[0];
            break;
        default:
            d.type = ARGS_T_STRING;
            d.flags = ARGS_F_REPEAT_ERROR;
            break;
        }
        if (args_opt_add(args_spec_root(s), &d, &st))
            abort();
    }
    memset(&pd, 0, sizeof pd);
    pd.name = "src";
    pd.description = "The source to read.";
    pd.type = ARGS_T_STRING;
    pd.flags = ARGS_F_REQUIRED;
    if (args_pos_add(args_spec_root(s), &pd, &st))
        abort();
    memset(&pd, 0, sizeof pd);
    pd.name = "rest";
    pd.description = "More sources, all of them optional.";
    pd.type = ARGS_T_STRING;
    pd.flags = ARGS_F_VARIADIC;
    if (args_pos_add(args_spec_root(s), &pd, &st))
        abort();
    if (args_spec_finalize(s, &st))
        abort();
    (void)am_colors;
    return s;
}

typedef struct {
    const char* p;
    size_t n;
} am_s;

#define AM_MAXI 70000

typedef struct {
    const char* err;
    int stop, action, have[AM_NOPT];
    long long iv[AM_NOPT];
    double dv[AM_NOPT];
    am_s sv[AM_NOPT];
    am_s* li;
    size_t nli;
    am_s src;
    int has_src;
    am_s* rest;
    size_t nrest;
    long dd;
    long npos;
} am_t;

static int am_fgram(const char* s, size_t n, int sign)
{
    size_t i = 0, dg = 0;
    if (sign && i < n && (s[i] == '+' || s[i] == '-'))
        i++;
    while (i < n && isdigit((unsigned char)s[i]))
        i++, dg++;
    if (i < n && s[i] == '.') {
        i++;
        while (i < n && isdigit((unsigned char)s[i]))
            i++, dg++;
    }
    if (!dg)
        return 0;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        size_t ed = 0;
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-'))
            i++;
        while (i < n && isdigit((unsigned char)s[i]))
            i++, ed++;
        if (!ed)
            return 0;
    }
    return i == n;
}

static int am_numlike(const char* t, size_t n)
{
    return n >= 2 && t[0] == '-' && (isdigit((unsigned char)t[1]) || t[1] == '.') && am_fgram(t + 1, n - 1, 0);
}

static int am_ieq(const char* s, size_t n, const char* w)
{
    size_t i;
    if (strlen(w) != n)
        return 0;
    for (i = 0; i < n; i++)
        if (tolower((unsigned char)s[i]) != w[i])
            return 0;
    return 1;
}

static const char* am_bool(const char* s, size_t n, int* out)
{
    static const char* const y[] = { "1", "true", "yes", "on" };
    static const char* const f[] = { "0", "false", "no", "off" };
    int i;
    for (i = 0; i < 4; i++) {
        if (am_ieq(s, n, y[i])) {
            *out = 1;
            return NULL;
        }
        if (am_ieq(s, n, f[i])) {
            *out = 0;
            return NULL;
        }
    }
    return "invalid-value";
}

static const char* am_int(const char* s, size_t n, long long lo, long long hi, long long* out)
{
    char buf[40];
    char* end;
    size_t i = 0, z = 0;
    int neg = 0;
    long long v;
    if (n && (s[0] == '+' || s[0] == '-'))
        i = 1;
    if (i == n)
        return "invalid-value";
    for (; i < n; i++)
        if (!isdigit((unsigned char)s[i]))
            return "invalid-value";
    if (s[0] == '+' || s[0] == '-') {
        neg = s[0] == '-';
        z = 1;
    }
    while (z + 1 < n && s[z] == '0')
        z++;
    if (n - z >= 20)
        return "out-of-range";
    buf[0] = neg ? '-' : '+';
    memcpy(buf + 1, s + z, n - z);
    buf[n - z + 1] = 0;
    errno = 0;
    v = strtoll(buf, &end, 10);
    if (errno == ERANGE)
        return "out-of-range";
    if (v < lo || v > hi)
        return "out-of-range";
    *out = v;
    return NULL;
}

static const char* am_float(const char* s, size_t n, double* out)
{
    char buf[520];
    double v;
    if (!am_fgram(s, n, 1))
        return "invalid-value";
    if (n >= 512)
        return "out-of-range";
    memcpy(buf, s, n);
    buf[n] = 0;
    v = strtod(buf, NULL);
    if (!isfinite(v) || v < -100.0 || v > 100.0)
        return "out-of-range";
    *out = v;
    return NULL;
}

static const char* am_store(am_t* m, int o, const char* v, size_t n)
{
    const char* e = NULL;
    switch (am_defs[o].kind) {
    case AK_INT:
        if ((e = am_int(v, n, -1000, 1000, &m->iv[o])))
            return e;
        break;
    case AK_FLOAT:
        if ((e = am_float(v, n, &m->dv[o])))
            return e;
        break;
    case AK_ENUM: {
        int k, ok = 0;
        for (k = 0; k < 3; k++)
            if (strlen(am_colors[k]) == n && !memcmp(am_colors[k], v, n))
                ok = 1;
        if (!ok)
            return "invalid-choice";
        m->sv[o].p = v;
        m->sv[o].n = n;
        break;
    }
    case AK_LIST: {
        size_t i = 0;
        if (!m->have[o])
            m->nli = 0;
        m->have[o] = 1;
        if (n == 0)
            return NULL;
        for (;;) {
            size_t j = i;
            while (j < n && v[j] != ',')
                j++;
            m->li[m->nli].p = v + i;
            m->li[m->nli].n = j - i;
            m->nli++;
            if (j >= n)
                break;
            i = j + 1;
        }
        return NULL;
    }
    default:
        m->sv[o].p = v;
        m->sv[o].n = n;
        break;
    }
    m->have[o] = 1;
    return NULL;
}

static const char* am_value_opt(am_t* m, int o, const char* val, size_t vl, int argc, const char* const* argv, int* i, int shortopt_has_rest)
{
    if (!val) {
        if (am_defs[o].kind == AK_IMPSTR) {
            val = "dflt";
            vl = 4;
        } else {
            if (*i + 1 >= argc)
                return "missing-value";
            (*i)++;
            val = argv[*i];
            vl = strlen(val);
        }
    }
    (void)shortopt_has_rest;
    if (am_defs[o].kind == AK_ONCE && m->have[o])
        return "repeated";
    return am_store(m, o, val, vl);
}

static int am_find_long(const char* name, size_t nl)
{
    int i;
    for (i = 0; i < AM_NOPT; i++)
        if (strlen(am_defs[i].lng) == nl && !memcmp(am_defs[i].lng, name, nl))
            return i;
    if (nl == 4 && !memcmp(name, "help", 4))
        return 100;
    if (nl == 7 && !memcmp(name, "version", 7))
        return 101;
    return -1;
}

static const char* am_long(am_t* m, const char* t, size_t n, int argc, const char* const* argv, int* i, unsigned fl)
{
    const char* name = t + 2;
    const char* eq = memchr(name, '=', n - 2);
    size_t nl = eq ? (size_t)(eq - name) : n - 2;
    const char* val = eq ? eq + 1 : NULL;
    size_t vl = eq ? n - 2 - nl - 1 : 0;
    int o = am_find_long(name, nl), neg = 0;
    if (o < 0 && nl > 3 && !memcmp(name, "no-", 3) && am_find_long(name + 3, nl - 3) == AM_BETA) {
        o = AM_BETA;
        neg = 1;
    }
    if (o < 0 && (fl & AM_FABBREV) && nl > 0) {
        static const char* const nm[12] = { "all", "beta", "verbose", "num", "name", "list", "color", "ratio", "imp", "once", "help", "version" };
        int k, hits = 0, last = -1;
        for (k = 0; k < 12; k++)
            if (strlen(nm[k]) >= nl && !memcmp(nm[k], name, nl)) {
                hits++;
                last = k;
            }
        if (hits > 1)
            return "ambiguous-option";
        if (hits == 1)
            o = last < 10 ? last : 100 + (last - 10);
    }
    if (o < 0)
        return "unknown-option";
    if (o >= 100) {
        if (val)
            return "unexpected-value";
        m->stop = 1;
        m->action = o == 100 ? 1 : 2;
        return NULL;
    }
    switch (am_defs[o].kind) {
    case AK_BOOL:
    case AK_NEGBOOL: {
        int b = 1;
        const char* e;
        if (neg) {
            if (val)
                return "unexpected-value";
            m->iv[o] = 0;
        } else {
            if (val && (e = am_bool(val, vl, &b)))
                return e;
            m->iv[o] = b;
        }
        m->have[o] = 1;
        return NULL;
    }
    case AK_COUNT:
        if (val)
            return "unexpected-value";
        m->iv[o]++;
        m->have[o] = 1;
        return NULL;
    default:
        return am_value_opt(m, o, val, vl, argc, argv, i, 0);
    }
}

static int am_find_short(unsigned ch)
{
    int i;
    for (i = 0; i < AM_NOPT; i++)
        if ((unsigned)(unsigned char)am_defs[i].sh == ch)
            return i;
    if (ch == 'h')
        return 100;
    if (ch == 'V')
        return 101;
    return -1;
}

static const char* am_short(am_t* m, const char* t, size_t n, int argc, const char* const* argv, int* i)
{
    size_t k;
    for (k = 1; k < n; k++) {
        unsigned ch = (unsigned char)t[k];
        int o = ch < 0x80 ? am_find_short(ch) : -1;
        if (o < 0)
            return "unknown-option";
        if (o >= 100) {
            m->stop = 1;
            m->action = o == 100 ? 1 : 2;
            return NULL;
        }
        switch (am_defs[o].kind) {
        case AK_BOOL:
        case AK_NEGBOOL:
            m->iv[o] = 1;
            m->have[o] = 1;
            break;
        case AK_COUNT:
            m->iv[o]++;
            m->have[o] = 1;
            break;
        default:
            if (k + 1 < n) {
                if (am_defs[o].kind == AK_ONCE && m->have[o])
                    return "repeated";
                return am_store(m, o, t + k + 1, n - k - 1);
            }
            return am_value_opt(m, o, NULL, 0, argc, argv, i, 1);
        }
    }
    return NULL;
}

static void am_run(am_t* m, int argc, const char* const* argv, unsigned fl)
{
    int i, nomore = 0;
    m->dd = -1;
    for (i = 0; i < argc && !m->err && !m->stop; i++) {
        const char* t = argv[i];
        size_t n = strlen(t);
        if (!nomore && n >= 2 && t[0] == '-') {
            if (t[1] == '-') {
                if (n == 2) {
                    nomore = 1;
                    m->dd = m->npos;
                    continue;
                }
                m->err = am_long(m, t, n, argc, argv, &i, fl);
                continue;
            }
            if (!am_numlike(t, n)) {
                m->err = am_short(m, t, n, argc, argv, &i);
                continue;
            }
        }
        if (fl & AM_FPOSIX)
            nomore = 1;
        if (!m->has_src) {
            m->has_src = 1;
            m->src.p = t;
            m->src.n = n;
        } else {
            m->rest[m->nrest].p = t;
            m->rest[m->nrest].n = n;
            m->nrest++;
        }
        m->npos++;
    }
    if (!m->err && !m->action && !m->has_src)
        m->err = "missing-argument";
}

static void* am_must(void* p)
{
    if (!p)
        abort();
    return p;
}

static void am_cat(char* out, size_t cap, const char* s, size_t n)
{
    static const char hx[] = "0123456789abcdef";
    size_t o = strlen(out), i;
    for (i = 0; i < n && o + 6 < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c < 0x7f && c != '\\')
            out[o++] = (char)c;
        else {
            out[o++] = '\\';
            out[o++] = 'x';
            out[o++] = hx[c >> 4];
            out[o++] = hx[c & 15u];
        }
        out[o] = 0;
    }
}

static void am_put(char* out, size_t cap, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
static void am_put(char* out, size_t cap, const char* fmt, ...)
{
    size_t o = strlen(out);
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(out + o, cap - o, fmt, ap);
    va_end(ap);
}

static void am_render(char* out, size_t cap, const char* name, int kind, int have, long long iv, double dv, const am_s* sv, const am_s* li, size_t nli)
{
    size_t k;
    if (!have)
        return;
    am_put(out, cap, "%s=", name);
    switch (kind) {
    case AK_BOOL:
    case AK_NEGBOOL:
    case AK_COUNT:
    case AK_INT:
        am_put(out, cap, "%lld", iv);
        break;
    case AK_FLOAT:
        am_put(out, cap, "%.17g", dv);
        break;
    case AK_LIST:
        am_put(out, cap, "[");
        for (k = 0; k < nli; k++) {
            if (k)
                am_put(out, cap, "|");
            am_cat(out, cap, li[k].p, li[k].n);
        }
        am_put(out, cap, "]");
        break;
    default:
        am_cat(out, cap, sv->p, sv->n);
        break;
    }
    am_put(out, cap, "\n");
}

static void am_expect(int argc, const char* const* argv, unsigned fl, char* out, size_t cap)
{
    am_t* m = am_must(calloc(1, sizeof *m));
    int o;
    size_t k;
    m->li = am_must(calloc(AM_MAXI, sizeof(am_s)));
    m->rest = am_must(calloc((size_t)argc + 1u, sizeof(am_s)));
    am_run(m, argc, argv, fl);
    out[0] = 0;
    if (m->err)
        am_put(out, cap, "ERR %s\n", m->err);
    else if (m->action)
        am_put(out, cap, m->action == 1 ? "HELP\n" : "VERSION\n");
    else {
        am_put(out, cap, "OK\n");
        for (o = 0; o < AM_NOPT; o++)
            am_render(out, cap, am_defs[o].lng, am_defs[o].kind, m->have[o], m->iv[o], m->dv[o], &m->sv[o], m->li, m->nli);
        am_put(out, cap, "src=");
        am_cat(out, cap, m->src.p, m->src.n);
        am_put(out, cap, "\n");
        if (m->nrest) {
            am_put(out, cap, "rest=[");
            for (k = 0; k < m->nrest; k++) {
                if (k)
                    am_put(out, cap, "|");
                am_cat(out, cap, m->rest[k].p, m->rest[k].n);
            }
            am_put(out, cap, "]\n");
        }
        am_put(out, cap, "dd=%ld\n", m->dd);
    }
    free(m->li);
    free(m->rest);
    free(m);
}

static void am_dump(const args_result* r, char* out, size_t cap)
{
    uint32_t i, j, n, src;
    const args_val* v;
    out[0] = 0;
    if (args_res_code(r)) {
        am_put(out, cap, "ERR %s\n", args_res_error_name(args_res_code(r)));
        return;
    }
    if (args_res_action(r) == ARGS_ACT_HELP) {
        am_put(out, cap, "HELP\n");
        return;
    }
    if (args_res_action(r) == ARGS_ACT_VERSION) {
        am_put(out, cap, "VERSION\n");
        return;
    }
    am_put(out, cap, "OK\n");
    for (i = 0; i < args_res_nopts(r); i++) {
        const args_opt* o = args_res_opt(r, i, &src, &n, &v);
        uint32_t t = args_opt_type(o);
        if (src != ARGS_SRC_CLI)
            continue;
        am_put(out, cap, "%s=", args_opt_name(o));
        if (t == ARGS_T_FLOAT)
            am_put(out, cap, "%.17g", v[0].d);
        else if (t == ARGS_T_BOOL || t == ARGS_T_COUNT || t == ARGS_T_INT)
            am_put(out, cap, "%lld", (long long)v[0].i);
        else if (t == ARGS_T_LIST) {
            am_put(out, cap, "[");
            for (j = 0; j < n; j++) {
                if (j)
                    am_put(out, cap, "|");
                am_cat(out, cap, v[j].s, v[j].n);
            }
            am_put(out, cap, "]");
        } else
            am_cat(out, cap, v[0].s, v[0].n);
        am_put(out, cap, "\n");
    }
    for (i = 0; i < args_res_npos(r); i++) {
        const args_pos* p = args_res_pos(r, i, &src, &n, &v);
        if (!n)
            continue;
        am_put(out, cap, "%s=", args_pos_name(p));
        if (args_pos_flags(p) & ARGS_F_VARIADIC) {
            am_put(out, cap, "[");
            for (j = 0; j < n; j++) {
                if (j)
                    am_put(out, cap, "|");
                am_cat(out, cap, v[j].s, v[j].n);
            }
            am_put(out, cap, "]");
        } else
            am_cat(out, cap, v[0].s, v[0].n);
        am_put(out, cap, "\n");
    }
    am_put(out, cap, "dd=%lld\n", (long long)args_res_dashdash(r));
}

static const char* const am_vocab[] = {
    "--all", "--beta", "--no-beta", "--verbose", "--num", "--num=5", "--num=", "--num=1e3", "--num=+7", "--num=99999999999999999999", "--num=-1000", "--num=1001",
    "--name", "--name=x", "--list=a,b", "--list", "--list=", "--list=,", "--color=red", "--color=pink", "--color", "--ratio=1.5", "--ratio=1e400", "--ratio=.5", "--ratio=100.5",
    "--imp", "--imp=z", "--once=1", "--once", "-a", "-b", "-v", "-vvv", "-n5", "-n", "-n-3", "-n=5", "-s", "-sfoo", "-abc", "-ab", "-ba", "-l1,2", "-cgreen", "-r2.5", "-i", "-ix", "-o", "-ox",
    "-h", "-V", "--help", "--version", "--", "-", "--=", "--=x", "-5", "-.5", "-5e", "-+5", "-1e5", "--ver", "--v", "--n", "--na", "--no", "--no-", "--no-be", "--beta=0", "--beta=yes",
    "--beta=maybe", "--verbose=1", "--no-beta=1", "--all=off", "--all=TRUE", "x", "y", "", " ", "a b", "\xff", "-\xff", "-\xc3\xa9", "--\xc3\xa9", "0", "5", "-0", "=", "-=", "-vn", "-vn3",
    "-nv", "-ah", "-hv", "--help=1", "-ac5",
};

#ifdef DYN_FUZZKIT_H
static size_t am_gen(fk_rng_t* r, uint8_t* buf, size_t cap)
{
    size_t o = 0, nt = fk_below(r, 14), i;
    buf[o++] = (uint8_t)fk_below(r, 4);
    for (i = 0; i < nt && o + 40 < cap; i++) {
        uint32_t k = fk_below(r, 100);
        if (k < 70) {
            const char* v = am_vocab[fk_below(r, (uint32_t)(sizeof am_vocab / sizeof am_vocab[0]))];
            size_t l = strlen(v);
            memcpy(buf + o, v, l);
            o += l;
        } else if (k < 85) {
            size_t l = fk_below(r, 10);
            fk_pick_bytes(r, buf + o, l, "-=a1.,eE+ nbvlcrisohV");
            o += l;
        } else {
            size_t l = fk_below(r, 9), j;
            for (j = 0; j < l; j++)
                buf[o + j] = (uint8_t)(1 + fk_below(r, 255));
            o += l;
        }
        buf[o++] = 0;
    }
    return o;
}
#endif

static char am_last[48];

static inline int am_check(const args_spec* sp, const uint8_t* d, size_t n, int verbose)
{
    const char** argv;
    if (n > 4096)
        return 1;
    argv = am_must(calloc(n + 2, sizeof(char*)));
    char* copy = am_must(malloc(n + 2));
    static char want[65536], got[65536], got2[65536];
    size_t cap = sizeof want, i, argc = 0;
    unsigned fl = n ? d[0] & 3u : 0;
    args_parse_opts po;
    args_result* r;
    int bad = 0;
    memset(&po, 0, sizeof po);
    po.flags = ((fl & AM_FABBREV) ? ARGS_P_ABBREV : 0u) | ((fl & AM_FPOSIX) ? ARGS_P_POSIX : 0u);
    if (n > 1)
        memcpy(copy, d + 1, n - 1);
    copy[n > 1 ? n - 1 : 0] = 0;
    if (n > 1) {
        char* p = copy;
        char* e = copy + (n - 1);
        while (p < e) {
            argv[argc++] = p;
            p += strlen(p) + 1;
        }
    }
    am_expect((int)argc, (const char* const*)argv, fl, want, cap);
    snprintf(am_last, sizeof am_last, "%.*s", (int)strcspn(want, "\n"), want);
    r = args_parse(sp, &po, (uint32_t)argc, (const char* const*)argv);
    if (!r) {
        bad = 1;
        fprintf(stderr, "args_parse returned NULL\n");
    } else {
        am_dump(r, got, cap);
        if (strcmp(want, got)) {
            bad = 1;
            fprintf(stderr, "MODEL MISMATCH flags=%u argv:", fl);
            for (i = 0; i < argc; i++)
                fprintf(stderr, " [%s]", argv[i]);
            fprintf(stderr, "\n--- model\n%s--- real\n%s", want, got);
        }
        if (args_res_code(r)) {
            dyn_sb_t sb;
            dyn_sb_init(&sb);
            if (args_error_text(r, 20u + (uint32_t)(n % 100u), &sb) || !sb.n || strncmp(sb.p, "error: ", 7)) {
                bad = 1;
                fprintf(stderr, "args_error_text failed\n");
            }
            dyn_sb_free(&sb);
        }
        args_result_free(r);
        r = args_parse(sp, &po, (uint32_t)argc, (const char* const*)argv);
        if (r) {
            am_dump(r, got2, cap);
            if (strcmp(got, got2)) {
                bad = 1;
                fprintf(stderr, "NONDETERMINISTIC\n");
            }
            args_result_free(r);
        }
    }
    (void)verbose;
    free(argv);
    free(copy);
    return bad;
}

#endif
