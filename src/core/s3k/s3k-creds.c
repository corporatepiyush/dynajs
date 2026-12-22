#include <string.h>

#include "../dyn-s3k.h"

static int s3k_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static void s3k_trim(const char** p, size_t* n)
{
    while (*n && s3k_blank((*p)[0])) {
        (*p)++;
        (*n)--;
    }
    while (*n && s3k_blank((*p)[*n - 1]))
        (*n)--;
}

static int s3k_ci(const char* a, size_t an, const char* b)
{
    size_t i;
    if (strlen(b) != an)
        return 0;
    for (i = 0; i < an; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z')
            x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z')
            y = (char)(y + 32);
        if (x != y)
            return 0;
    }
    return 1;
}

static int s3k_section_is(const char* p, size_t n, const char* profile, int config_file)
{
    s3k_trim(&p, &n);
    if (config_file && n > 8 && !memcmp(p, "profile", 7) && s3k_blank(p[7])) {
        p += 8;
        n -= 8;
        s3k_trim(&p, &n);
    } else if (config_file && strcmp(profile, "default")) {
        return 0;
    }
    return n == strlen(profile) && !memcmp(p, profile, n);
}

int s3k_ini_get(const char* ini, size_t n, const char* profile, int config_file, const char* key, const char** v, size_t* vn)
{
    size_t at = 0;
    int in = 0, found = 0;
    while (at < n) {
        const char* line = ini + at;
        const char* end = (const char*)memchr(line, '\n', n - at);
        size_t ll = end ? (size_t)(end - line) : n - at;
        int indented = ll && (line[0] == ' ' || line[0] == '\t');
        const char* eq;
        at += ll + 1;
        s3k_trim(&line, &ll);
        if (!ll || line[0] == '#' || line[0] == ';')
            continue;
        if (line[0] == '[' && !indented) {
            const char* close = (const char*)memchr(line, ']', ll);
            in = close && s3k_section_is(line + 1, (size_t)(close - line - 1), profile, config_file);
            continue;
        }
        if (!in || indented)
            continue;
        eq = (const char*)memchr(line, '=', ll);
        if (eq) {
            const char* k = line;
            size_t kn = (size_t)(eq - line), i;
            const char* val = eq + 1;
            size_t valn = ll - kn - 1;
            s3k_trim(&k, &kn);
            if (!s3k_ci(k, kn, key))
                continue;
            for (i = 1; i < valn; i++)
                if ((val[i] == '#' || val[i] == ';') && s3k_blank(val[i - 1])) {
                    valn = i;
                    break;
                }
            s3k_trim(&val, &valn);
            *v = val;
            *vn = valn;
            found = 1;
        }
    }
    return found;
}

typedef struct {
    const char* p;
    size_t n, i;
} s3k_js_t;

static void s3k_js_ws(s3k_js_t* j)
{
    while (j->i < j->n && (s3k_blank(j->p[j->i]) || j->p[j->i] == '\n'))
        j->i++;
}

static int s3k_js_take(s3k_js_t* j, char c)
{
    s3k_js_ws(j);
    if (j->i < j->n && j->p[j->i] == c) {
        j->i++;
        return 1;
    }
    return 0;
}

static int s3k_js_hex4(s3k_js_t* j, uint32_t* out)
{
    int k;
    *out = 0;
    if (j->i + 4 > j->n)
        return 0;
    for (k = 0; k < 4; k++) {
        char c = j->p[j->i++];
        uint32_t d;
        if (c >= '0' && c <= '9')
            d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            d = (uint32_t)(c - 'A' + 10);
        else
            return 0;
        *out = *out * 16 + d;
    }
    return 1;
}

static void s3k_utf8(dyn_sb_t* out, uint32_t c)
{
    char b[4];
    size_t n;
    if (c < 0x80) {
        b[0] = (char)c;
        n = 1;
    } else if (c < 0x800) {
        b[0] = (char)(0xC0 | c >> 6);
        b[1] = (char)(0x80 | (c & 63));
        n = 2;
    } else if (c < 0x10000) {
        b[0] = (char)(0xE0 | c >> 12);
        b[1] = (char)(0x80 | (c >> 6 & 63));
        b[2] = (char)(0x80 | (c & 63));
        n = 3;
    } else {
        b[0] = (char)(0xF0 | c >> 18);
        b[1] = (char)(0x80 | (c >> 12 & 63));
        b[2] = (char)(0x80 | (c >> 6 & 63));
        b[3] = (char)(0x80 | (c & 63));
        n = 4;
    }
    dyn_sb_put(out, b, n);
}

static int s3k_js_string(s3k_js_t* j, dyn_sb_t* out)
{
    if (!s3k_js_take(j, '"'))
        return 0;
    while (j->i < j->n) {
        unsigned char c = (unsigned char)j->p[j->i++];
        if (c == '"')
            return 1;
        if (c < 0x20)
            return 0;
        if (c != '\\') {
            if (out)
                dyn_sb_putc(out, (char)c);
            continue;
        }
        if (j->i >= j->n)
            return 0;
        c = (unsigned char)j->p[j->i++];
        if (c == 'u') {
            uint32_t u, lo;
            if (!s3k_js_hex4(j, &u))
                return 0;
            if (u >= 0xD800 && u < 0xDC00) {
                if (j->i + 2 > j->n || j->p[j->i] != '\\' || j->p[j->i + 1] != 'u')
                    return 0;
                j->i += 2;
                if (!s3k_js_hex4(j, &lo) || lo < 0xDC00 || lo > 0xDFFF)
                    return 0;
                u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
            } else if (u >= 0xDC00 && u <= 0xDFFF) {
                return 0;
            }
            if (out)
                s3k_utf8(out, u);
            continue;
        }
        {
            const char* from = "\"\\/bfnrt";
            const char* to = "\"\\/\b\f\n\r\t";
            const char* f = c ? strchr(from, c) : NULL;
            if (!f)
                return 0;
            if (out)
                dyn_sb_putc(out, to[f - from]);
        }
    }
    return 0;
}

static int s3k_js_scalar(s3k_js_t* j)
{
    size_t st;
    s3k_js_ws(j);
    if (j->i < j->n && j->p[j->i] == '"')
        return s3k_js_string(j, NULL);
    st = j->i;
    while (j->i < j->n && j->p[j->i] != ',' && j->p[j->i] != '}' && !s3k_blank(j->p[j->i]) && j->p[j->i] != '\n') {
        if (j->p[j->i] == '{' || j->p[j->i] == '[' || j->p[j->i] == '"')
            return 0;
        j->i++;
    }
    return j->i > st;
}

int s3k_json_get(const char* p, size_t n, const char* key, dyn_sb_t* out)
{
    s3k_js_t j = { p, n, 0 };
    dyn_sb_t k;
    int found = 0, rc = -1;
    dyn_sb_init(&k);
    if (!s3k_js_take(&j, '{'))
        goto done;
    if (!s3k_js_take(&j, '}')) {
        do {
            k.n = 0;
            if (!s3k_js_string(&j, &k) || !s3k_js_take(&j, ':'))
                goto done;
            s3k_js_ws(&j);
            if (!found && k.n == strlen(key) && !memcmp(k.p, key, k.n) && j.i < j.n && j.p[j.i] == '"') {
                if (!s3k_js_string(&j, out))
                    goto done;
                found = 1;
            } else if (!s3k_js_scalar(&j)) {
                goto done;
            }
        } while (s3k_js_take(&j, ','));
        if (!s3k_js_take(&j, '}'))
            goto done;
    }
    s3k_js_ws(&j);
    rc = j.i == j.n && !k.oom && !out->oom ? found : -1;
done:
    dyn_sb_free(&k);
    return rc;
}

static int s3k_digits(const char* s, int n, int* out)
{
    int i, v = 0;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return 0;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return 1;
}

int64_t s3k_iso8601(const char* s, size_t n)
{
    static const uint8_t mdays[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int y, mo, d, h, mi, se, oh = 0, om = 0, sign = 0;
    size_t i = 19;
    int64_t era, yoe, doy, doe, days;
    if (n < 20 || !s3k_digits(s, 4, &y) || s[4] != '-' || !s3k_digits(s + 5, 2, &mo) || s[7] != '-'
        || !s3k_digits(s + 8, 2, &d) || s[10] != 'T' || !s3k_digits(s + 11, 2, &h) || s[13] != ':'
        || !s3k_digits(s + 14, 2, &mi) || s[16] != ':' || !s3k_digits(s + 17, 2, &se))
        return INT64_MIN;
    if (mo < 1 || mo > 12 || d < 1 || d > mdays[mo - 1] || h > 23 || mi > 59 || se > 60
        || (mo == 2 && d == 29 && (y % 4 || (!(y % 100) && y % 400))))
        return INT64_MIN;
    if (s[i] == '.') {
        size_t first = ++i;
        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
        if (i == first)
            return INT64_MIN;
    }
    if (i + 1 == n && s[i] == 'Z') {
        sign = 0;
    } else if (i + 6 == n && (s[i] == '+' || s[i] == '-') && s3k_digits(s + i + 1, 2, &oh) && s[i + 3] == ':' && s3k_digits(s + i + 4, 2, &om) && oh < 24 && om < 60) {
        sign = s[i] == '+' ? 1 : -1;
    } else {
        return INT64_MIN;
    }
    y -= mo <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    days = era * 146097 + doe - 719468;
    return days * 86400 + h * 3600 + mi * 60 + se - sign * (oh * 3600 + om * 60);
}
