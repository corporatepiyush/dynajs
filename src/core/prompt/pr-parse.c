#include <math.h>

#include "pr-int.h"

static int blank(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void trim(const uint8_t** s, size_t* n)
{
    while (*n && blank((*s)[0])) {
        (*s)++;
        (*n)--;
    }
    while (*n && blank((*s)[*n - 1]))
        (*n)--;
}

static int ieq(const uint8_t* s, size_t n, const char* w)
{
    size_t i;
    if (strlen(w) != n)
        return 0;
    for (i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c >= 'A' && c <= 'Z')
            c = (uint8_t)(c + 32);
        if (c != (uint8_t)w[i])
            return 0;
    }
    return 1;
}

int pr_parse_yesno(const uint8_t* s, size_t n)
{
    trim(&s, &n);
    if (!n)
        return 2;
    if (ieq(s, n, "y") || ieq(s, n, "yes"))
        return 1;
    if (ieq(s, n, "n") || ieq(s, n, "no"))
        return 0;
    return -1;
}

typedef struct {
    uint32_t lo, hi;
} range_t;

static int rcmp(const void* a, const void* b)
{
    const range_t *x = (const range_t*)a, *y = (const range_t*)b;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : x->hi < y->hi ? -1 : x->hi > y->hi;
}

static int num(const uint8_t* s, size_t n, size_t* i, uint32_t* v)
{
    size_t k = *i;
    uint64_t x = 0;
    while (k < n && s[k] >= '0' && s[k] <= '9') {
        x = x * 10 + (uint64_t)(s[k] - '0');
        if (x > 0xFFFFFFFFu)
            x = 0xFFFFFFFFu;
        k++;
    }
    if (k == *i)
        return 0;
    *i = k;
    *v = (uint32_t)x;
    return 1;
}

long pr_parse_choices(const uint8_t* s, size_t n, size_t count, int single, uint32_t* out, size_t cap)
{
    range_t r[PR_CHOICES_MAX];
    size_t nr = 0, i = 0, m = 0, k;
    int sep = 1;
    trim(&s, &n);
    if (!n)
        return PR_E_SYNTAX;
    while (i < n) {
        uint32_t a, b;
        if (s[i] == ',' || blank(s[i])) {
            sep = 1;
            i++;
            continue;
        }
        if (!sep)
            return PR_E_SYNTAX;
        if (!num(s, n, &i, &a))
            return PR_E_SYNTAX;
        b = a;
        if (i < n && s[i] == '-') {
            i++;
            if (single || !num(s, n, &i, &b))
                return PR_E_SYNTAX;
        }
        if (i < n && !blank(s[i]) && s[i] != ',')
            return PR_E_SYNTAX;
        if (a < 1 || b < a || b > count)
            return a > b ? PR_E_SYNTAX : PR_E_ARG;
        if (nr == PR_CHOICES_MAX)
            return PR_E_BIG;
        r[nr].lo = a - 1;
        r[nr].hi = b - 1;
        nr++;
        sep = 0;
        if (single && (nr > 1))
            return PR_E_SYNTAX;
    }
    if (!nr)
        return PR_E_SYNTAX;
    qsort(r, nr, sizeof r[0], rcmp);
    for (k = 0, i = 0; k < nr; k++) {
        if (i && r[k].lo <= r[i - 1].hi + 1) {
            if (r[k].hi > r[i - 1].hi)
                r[i - 1].hi = r[k].hi;
        } else {
            r[i++] = r[k];
        }
    }
    for (k = 0; k < i; k++) {
        uint32_t x;
        for (x = r[k].lo;; x++) {
            if (m >= cap)
                return PR_E_BIG;
            out[m++] = x;
            if (x == r[k].hi)
                break;
        }
    }
    return (long)m;
}

int pr_parse_number(const uint8_t* s, size_t n, unsigned flags, double* out)
{
    char buf[PR_NUMBER_MAX + 1];
    size_t i = 0, d = 0, f = 0;
    int frac = 0, expo = 0;
    double v;
    trim(&s, &n);
    if (!n || n > PR_NUMBER_MAX)
        return PR_E_SYNTAX;
    if (s[i] == '+' || s[i] == '-')
        i++;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        i++;
        d++;
    }
    if (i < n && s[i] == '.') {
        frac = 1;
        i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            i++;
            f++;
        }
    }
    if (!d && !f)
        return PR_E_SYNTAX;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        size_t e = 0;
        expo = 1;
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-'))
            i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            i++;
            e++;
        }
        if (!e)
            return PR_E_SYNTAX;
    }
    if (i != n)
        return PR_E_SYNTAX;
    if ((flags & PR_N_INTEGER) && (frac || expo))
        return PR_E_SYNTAX;
    memcpy(buf, s, n);
    buf[n] = 0;
    v = strtod(buf, NULL);
    if (!isfinite(v))
        return PR_E_SYNTAX;
    if (flags & PR_N_INTEGER) {
        size_t z = 0;
        const uint8_t* g = s + (s[0] == '+' || s[0] == '-');
        size_t gn = n - (size_t)(g - s);
        while (z + 1 < gn && g[z] == '0')
            z++;
        if (gn - z > 16 || (gn - z == 16 && memcmp(g + z, "9007199254740992", 16) > 0))
            return PR_E_SYNTAX;
    }
    *out = v;
    return 0;
}

int pr_a11y_resolve(int override_, const char* env_a11y, const char* env_term, int* source)
{
    int dummy;
    if (!source)
        source = &dummy;
    if (override_ == 0 || override_ == 1) {
        *source = 1;
        return override_;
    }
    if (env_a11y && *env_a11y) {
        size_t n = strlen(env_a11y);
        *source = 2;
        return !(ieq((const uint8_t*)env_a11y, n, "0") || ieq((const uint8_t*)env_a11y, n, "false") || ieq((const uint8_t*)env_a11y, n, "off") || ieq((const uint8_t*)env_a11y, n, "no"));
    }
    if (env_term && !strcmp(env_term, "dumb")) {
        *source = 3;
        return 1;
    }
    *source = 0;
    return 0;
}

int pr_color_resolve(const char* env_no_color, const char* env_term)
{
    if (env_no_color && *env_no_color)
        return 0;
    if (env_term && !strcmp(env_term, "dumb"))
        return 0;
    return 1;
}
