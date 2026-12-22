#include <errno.h>
#include <math.h>

#include "args-int.h"

static int lower_eq(const char* s, size_t n, const char* w)
{
    size_t i;
    if (strlen(w) != n)
        return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z')
            c = (unsigned char)(c + 32);
        if (c != (unsigned char)w[i])
            return 0;
    }
    return 1;
}

int args_bool_parse(const char* s, size_t n, int* out)
{
    static const char* const yes[] = { "1", "true", "yes", "on" };
    static const char* const no[] = { "0", "false", "no", "off" };
    size_t i;
    for (i = 0; i < 4; i++) {
        if (lower_eq(s, n, yes[i])) {
            *out = 1;
            return ARGS_E_OK;
        }
        if (lower_eq(s, n, no[i])) {
            *out = 0;
            return ARGS_E_OK;
        }
    }
    return ARGS_E_INVALID_VALUE;
}

static int int_parse(const char* s, size_t n, int64_t* out)
{
    size_t i = 0;
    int neg = 0;
    uint64_t v = 0, lim;
    if (n == 0)
        return ARGS_E_INVALID_VALUE;
    if (s[0] == '+' || s[0] == '-') {
        neg = s[0] == '-';
        i = 1;
    }
    if (i == n)
        return ARGS_E_INVALID_VALUE;
    for (; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return ARGS_E_INVALID_VALUE;
    lim = neg ? (uint64_t)INT64_MAX + 1u : (uint64_t)INT64_MAX;
    for (i = (s[0] == '+' || s[0] == '-') ? 1u : 0u; i < n; i++) {
        unsigned d = (unsigned)(s[i] - '0');
        if (v > (lim - d) / 10u)
            return ARGS_E_OUT_OF_RANGE;
        v = v * 10u + d;
    }
    *out = neg ? (int64_t)(0u - v) : (int64_t)v;
    return ARGS_E_OK;
}

static int float_grammar(const char* s, size_t n)
{
    size_t i = 0, d = 0;
    if (i < n && (s[i] == '+' || s[i] == '-'))
        i++;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        i++;
        d++;
    }
    if (i < n && s[i] == '.') {
        i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            i++;
            d++;
        }
    }
    if (!d)
        return 0;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        size_t e = 0;
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-'))
            i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            i++;
            e++;
        }
        if (!e)
            return 0;
    }
    return i == n;
}

static int float_parse(const char* s, size_t n, double* out)
{
    char buf[512];
    char* end;
    double d;
    if (!float_grammar(s, n))
        return ARGS_E_INVALID_VALUE;
    if (n >= sizeof buf)
        return ARGS_E_OUT_OF_RANGE;
    memcpy(buf, s, n);
    buf[n] = 0;
    errno = 0;
    d = strtod(buf, &end);
    if (*end || !isfinite(d))
        return ARGS_E_OUT_OF_RANGE;
    *out = d;
    return ARGS_E_OK;
}

int args_scalar_parse(uint32_t type, const char* const* choices, uint32_t n_choices, uint32_t has_range, int64_t imin, int64_t imax, double fmin, double fmax, const char* s, size_t n,
    args_val* out)
{
    uint32_t i;
    int rc, b;
    memset(out, 0, sizeof *out);
    switch (type) {
    case ARGS_T_STRING:
        out->s = s;
        out->n = n;
        return ARGS_E_OK;
    case ARGS_T_PATH:
        if (!n)
            return ARGS_E_INVALID_VALUE;
        out->s = s;
        out->n = n;
        return ARGS_E_OK;
    case ARGS_T_INT:
    case ARGS_T_COUNT:
        rc = int_parse(s, n, &out->i);
        if (rc)
            return rc;
        if (type == ARGS_T_COUNT && out->i < 0)
            return ARGS_E_OUT_OF_RANGE;
        if (((has_range & ARGS_R_MIN) && out->i < imin) || ((has_range & ARGS_R_MAX) && out->i > imax))
            return ARGS_E_OUT_OF_RANGE;
        return ARGS_E_OK;
    case ARGS_T_FLOAT:
        rc = float_parse(s, n, &out->d);
        if (rc)
            return rc;
        if (((has_range & ARGS_R_MIN) && out->d < fmin) || ((has_range & ARGS_R_MAX) && out->d > fmax))
            return ARGS_E_OUT_OF_RANGE;
        return ARGS_E_OK;
    case ARGS_T_BOOL:
        rc = args_bool_parse(s, n, &b);
        if (!rc)
            out->i = b;
        return rc;
    case ARGS_T_ENUM:
        for (i = 0; i < n_choices; i++)
            if (strlen(choices[i]) == n && memcmp(choices[i], s, n) == 0) {
                out->s = choices[i];
                out->n = n;
                return ARGS_E_OK;
            }
        return ARGS_E_INVALID_CHOICE;
    default:
        return ARGS_E_INVALID_VALUE;
    }
}

int args_number_like(const char* s)
{
    size_t n = strlen(s);
    if (n < 2 || s[0] != '-' || !((s[1] >= '0' && s[1] <= '9') || s[1] == '.'))
        return 0;
    return float_grammar(s + 1, n - 1);
}

const char* args_value_hint(uint32_t type)
{
    switch (type) {
    case ARGS_T_INT:
    case ARGS_T_COUNT:
        return "INT";
    case ARGS_T_FLOAT:
        return "NUM";
    case ARGS_T_PATH:
        return "PATH";
    case ARGS_T_ENUM:
        return "CHOICE";
    default:
        return "VALUE";
    }
}

const char* args_opt_vname(const args_opt* o, char* buf, size_t cap)
{
    size_t i, n;
    if (o->placeholder)
        return o->placeholder;
    n = strlen(o->name);
    if (n >= cap)
        n = cap - 1u;
    for (i = 0; i < n; i++) {
        char c = o->name[i];
        buf[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    buf[n] = 0;
    return buf;
}
