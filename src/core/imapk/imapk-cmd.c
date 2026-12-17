#include "../dyn-imapk.h"
#include "../dyn-mailk.h"
#include "imapk-int.h"

#include <stdio.h>
#include <string.h>

void imapk_cmd_init(imapk_cmd_t* c, const imapk_cfg_t* cfg)
{
    memset(c, 0, sizeof *c);
    imapk_buf_init(&c->b, cfg);
    c->flags = cfg ? cfg->flags : 0;
}

void imapk_cmd_free(imapk_cmd_t* c)
{
    if (c->sync)
        c->b.fn(c->b.ud, c->sync, 0);
    c->sync = NULL;
    c->nsync = c->synccap = 0;
    imapk_buf_free(&c->b);
}

void imapk_cmd_reset(imapk_cmd_t* c)
{
    c->b.n = 0;
    c->b.oom = 0;
    c->err = 0;
    c->nsync = 0;
}

static int cm_put(imapk_cmd_t* c, const void* s, size_t n)
{
    if (c->err)
        return c->err;
    if (imapk_buf_put(&c->b, s, n) != IMAPK_OK)
        c->err = IMAPK_ENOMEM;
    return c->err;
}

static int cm_fail(imapk_cmd_t* c, int rc)
{
    if (!c->err)
        c->err = rc;
    return c->err;
}

int imapk_tag(char* out, size_t cap, uint32_t n)
{
    int k = snprintf(out, cap, "A%04u", (unsigned)n);
    return k > 0 && (size_t)k < cap ? k : IMAPK_EBAD;
}

int imapk_cmd_begin(imapk_cmd_t* c, const char* tag, const char* verb)
{
    size_t tn = strlen(tag), vn = strlen(verb), i;
    if (!tn || tn > 32 || !vn || verb[0] == ' ' || verb[vn - 1] == ' ')
        return cm_fail(c, IMAPK_EBAD);
    for (i = 0; i < tn; i++)
        if ((!imapk_atom_char((uint8_t)tag[i]) && tag[i] != ']') || tag[i] == '+')
            return cm_fail(c, IMAPK_EBAD);
    for (i = 0; i < vn; i++)
        if (!imapk_atom_char((uint8_t)verb[i]) && !(verb[i] == ' ' && verb[i - 1] != ' '))
            return cm_fail(c, IMAPK_EBAD);
    cm_put(c, tag, tn);
    cm_put(c, " ", 1);
    return cm_put(c, verb, vn);
}

int imapk_cmd_sp(imapk_cmd_t* c)
{
    return cm_put(c, " ", 1);
}

int imapk_cmd_open(imapk_cmd_t* c)
{
    return cm_put(c, "(", 1);
}

int imapk_cmd_close(imapk_cmd_t* c)
{
    return cm_put(c, ")", 1);
}

int imapk_cmd_atom(imapk_cmd_t* c, const char* s, size_t n)
{
    size_t i;
    if (!n)
        return cm_fail(c, IMAPK_EBAD);
    for (i = 0; i < n; i++)
        if (!imapk_atom_char((uint8_t)s[i]))
            return cm_fail(c, IMAPK_EBAD);
    return cm_put(c, s, n);
}

int imapk_cmd_raw(imapk_cmd_t* c, const char* s, size_t n)
{
    size_t i;
    if (!n)
        return cm_fail(c, IMAPK_EBAD);
    for (i = 0; i < n; i++)
        if ((uint8_t)s[i] < 0x20 || (uint8_t)s[i] > 0x7e)
            return cm_fail(c, IMAPK_EBAD);
    return cm_put(c, s, n);
}

int imapk_cmd_num(imapk_cmd_t* c, uint64_t v)
{
    char b[24];
    int k;
    if (v > IMAPK_NUM64_MAX)
        return cm_fail(c, IMAPK_EBAD);
    k = snprintf(b, sizeof b, "%llu", (unsigned long long)v);
    return cm_put(c, b, (size_t)k);
}

static int cm_quotable(const imapk_cmd_t* c, const uint8_t* s, size_t n)
{
    size_t i = 0;
    if (n > IMAPK_QUOTED_MAX)
        return 0;
    while (i < n) {
        if (s[i] >= 0x80) {
            int k;
            if (!(c->flags & IMAPK_F_UTF8) || (k = mailk_utf8_len(s + i, n - i)) <= 1)
                return 0;
            i += (size_t)k;
            continue;
        }
        if (!s[i] || s[i] == '\r' || s[i] == '\n')
            return 0;
        i++;
    }
    return 1;
}

int imapk_cmd_literal(imapk_cmd_t* c, const char* s, size_t n, int binary)
{
    char h[32];
    int k, plus = (c->flags & IMAPK_F_LITPLUS) || ((c->flags & IMAPK_F_LITMINUS) && n <= IMAPK_LITMINUS_MAX);
    if (c->err)
        return c->err;
    if (binary ? !(c->flags & IMAPK_F_BINARY) : memchr(s, 0, n) != NULL)
        return cm_fail(c, IMAPK_EBAD);
    if ((uint64_t)n > IMAPK_NUM64_MAX)
        return cm_fail(c, IMAPK_ELONG);
    k = snprintf(h, sizeof h, "%s{%llu%s}\r\n", binary ? "~" : "", (unsigned long long)n, plus ? "+" : "");
    if (cm_put(c, h, (size_t)k))
        return c->err;
    if (!plus) {
        if (c->nsync == c->synccap) {
            uint32_t nc = c->synccap ? c->synccap * 2 : 4;
            void* q = c->b.fn(c->b.ud, c->sync, nc * sizeof *c->sync);
            if (!q)
                return cm_fail(c, IMAPK_ENOMEM);
            c->sync = q;
            c->synccap = nc;
        }
        c->sync[c->nsync++] = c->b.n;
    }
    return cm_put(c, s, n);
}

int imapk_cmd_string(imapk_cmd_t* c, const char* s, size_t n)
{
    size_t i, run = 0;
    if (!cm_quotable(c, (const uint8_t*)s, n))
        return imapk_cmd_literal(c, s, n, 0);
    cm_put(c, "\"", 1);
    for (i = 0; i < n; i++)
        if (s[i] == '"' || s[i] == '\\') {
            cm_put(c, s + run, i - run);
            cm_put(c, "\\", 1);
            run = i;
        }
    cm_put(c, s + run, n - run);
    return cm_put(c, "\"", 1);
}

int imapk_cmd_astring(imapk_cmd_t* c, const char* s, size_t n)
{
    size_t i;
    if (!n || (n == 3 && imapk__ci((const uint8_t*)s, n, "NIL")))
        return imapk_cmd_string(c, s, n);
    for (i = 0; i < n; i++)
        if ((!imapk_atom_char((uint8_t)s[i]) && s[i] != ']') || s[i] == '[')
            return imapk_cmd_string(c, s, n);
    return cm_put(c, s, n);
}

int imapk_cmd_mailbox(imapk_cmd_t* c, const char* s, size_t n)
{
    imapk_buf_t t;
    int rc;
    if (c->err)
        return c->err;
    if (c->flags & IMAPK_F_UTF8) {
        size_t i;
        uint32_t cp;
        int k;
        for (i = 0; i < n; i += (size_t)k)
            if ((k = imapk__utf8_cp((const uint8_t*)s + i, n - i, &cp)) <= 0 || !cp)
                return cm_fail(c, IMAPK_EBAD);
        return imapk_cmd_astring(c, s, n);
    }
    t = c->b;
    t.p = NULL;
    t.n = t.cap = 0;
    t.oom = 0;
    rc = imapk_mutf7_encode(&t, s, n);
    if (rc == IMAPK_OK)
        rc = imapk_cmd_astring(c, t.p ? t.p : "", t.n);
    else
        cm_fail(c, rc);
    imapk_buf_free(&t);
    return rc;
}

int imapk_cmd_flag(imapk_cmd_t* c, const char* s, size_t n)
{
    if (n >= 2 && s[0] == '\\') {
        size_t i;
        for (i = 1; i < n; i++)
            if (!imapk_atom_char((uint8_t)s[i]))
                return cm_fail(c, IMAPK_EBAD);
        return cm_put(c, s, n);
    }
    return imapk_cmd_atom(c, s, n);
}

int imapk_cmd_seqset(imapk_cmd_t* c, const uint32_t* v, size_t n)
{
    size_t i = 0;
    char b[32];
    if (!n)
        return cm_fail(c, IMAPK_EBAD);
    while (i < n) {
        size_t j = i;
        int k;
        if (!v[i] || (i && v[i] <= v[i - 1]))
            return cm_fail(c, IMAPK_EBAD);
        while (j + 1 < n && v[j + 1] == v[j] + 1u && v[j + 1] > v[j])
            j++;
        if (j > i)
            k = snprintf(b, sizeof b, "%s%u:%u", i ? "," : "", (unsigned)v[i], (unsigned)v[j]);
        else
            k = snprintf(b, sizeof b, "%s%u", i ? "," : "", (unsigned)v[i]);
        if (cm_put(c, b, (size_t)k))
            return c->err;
        i = j + 1;
    }
    return IMAPK_OK;
}

static const char cm_mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";

static int cm_mdays(int y, int m)
{
    static const int md[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) ? 29 : md[m - 1];
}

int imapk_cmd_date(imapk_cmd_t* c, int y, int m, int d)
{
    char b[24];
    int k;
    if (y < 0 || y > 9999 || m < 1 || m > 12 || d < 1 || d > cm_mdays(y, m))
        return cm_fail(c, IMAPK_EBAD);
    k = snprintf(b, sizeof b, "%d-%.3s-%04d", d, cm_mon + 3 * (m - 1), y);
    return cm_put(c, b, (size_t)k);
}

int imapk_cmd_datetime(imapk_cmd_t* c, int64_t unix_sec, int tz_min)
{
    char b[40];
    int64_t t, z, era, doe, yoe, doy, mp, y, sod;
    int m, d, k, a = tz_min < 0 ? -tz_min : tz_min;
    if (a > 23 * 60 + 59 || unix_sec < -62167219200LL - 86400 || unix_sec > 253402300799LL + 86400)
        return cm_fail(c, IMAPK_EBAD);
    t = unix_sec + (int64_t)tz_min * 60;
    z = (t >= 0 ? t : t - 86399) / 86400;
    sod = t - z * 86400;
    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y += m <= 2;
    if (y < 0 || y > 9999)
        return cm_fail(c, IMAPK_EBAD);
    k = snprintf(b, sizeof b, "\"%02d-%.3s-%04d %02d:%02d:%02d %c%02d%02d\"", d, cm_mon + 3 * (m - 1), (int)y, (int)(sod / 3600),
        (int)(sod / 60 % 60), (int)(sod % 60), tz_min < 0 ? '-' : '+', a / 60, a % 60);
    return cm_put(c, b, (size_t)k);
}

int imapk_cmd_end(imapk_cmd_t* c)
{
    return cm_put(c, "\r\n", 2);
}

int imapk_section_take(imapk_buf_t* seen, const char* s, size_t n, int64_t origin, int64_t count, int binary)
{
    char tail[48];
    const char *key, *var;
    size_t i, at = seen->n;
    int k;
    if (n && memchr(s, 0, n))
        return IMAPK_EBAD;
    for (i = 0; i < n; i++) {
        char ch = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
        (void)imapk_buf_put(seen, &ch, 1);
    }
    k = snprintf(tail, sizeof tail, "<%lld>", (long long)origin);
    (void)imapk_buf_put(seen, tail, (size_t)k + 1);
    k = snprintf(tail, sizeof tail, "%d:%lld", !!binary, (long long)count);
    if (imapk_buf_put(seen, tail, (size_t)k + 1) != IMAPK_OK)
        return IMAPK_ENOMEM;
    key = seen->p + at;
    var = key + strlen(key) + 1;
    for (i = 0; i < at;) {
        const char* ok = seen->p + i;
        const char* ov = ok + strlen(ok) + 1;
        if (!strcmp(ok, key) && strcmp(ov, var))
            return 1;
        i = (size_t)(ov - seen->p) + strlen(ov) + 1;
    }
    return 0;
}
