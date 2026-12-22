#include "email-internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_ADDRS 10000
#define MAX_COMMENT_DEPTH 64
#define MAX_ADDR_BYTES 320

void eal_free(EAddrList* l)
{
    size_t i;
    for (i = 0; i < l->n; i++) {
        free(l->v[i].name);
        free(l->v[i].addr);
    }
    free(l->v);
    memset(l, 0, sizeof *l);
}

static int is_wsp(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int is_atext(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c >= 0x80 || (c && strchr("!#$%&'*+-/=?^_`{|}~", c));
}

// Skips a comment starting at s[*i] == '('; returns 0 and moves *i past it, or -1 if it is unterminated.
static int skip_comment(const uint8_t* s, size_t n, size_t* i, EBuf* text)
{
    int depth = 0;
    size_t p = *i;
    while (p < n) {
        uint8_t c = s[p];
        if (c == '\\' && p + 1 < n) {
            if (text && depth == 1)
                (void)eb_putc(text, s[p + 1]);
            p += 2;
            continue;
        }
        if (c == '(') {
            if (++depth > MAX_COMMENT_DEPTH)
                return -1;
            if (text && depth > 1)
                (void)eb_putc(text, c);
        } else if (c == ')') {
            if (--depth == 0) {
                *i = p + 1;
                return 0;
            }
            if (text)
                (void)eb_putc(text, c);
        } else if (text && depth >= 1)
            (void)eb_putc(text, c);
        p++;
    }
    return -1;
}

// Skips whitespace and comments; the first comment's text goes to `first` when it is still empty.
static int skip_cfws(const uint8_t* s, size_t n, size_t* i, EBuf* first)
{
    while (*i < n) {
        if (is_wsp(s[*i]))
            (*i)++;
        else if (s[*i] == '(') {
            EBuf tmp;
            int rc;
            eb_init(&tmp, 4096);
            rc = skip_comment(s, n, i, first && first->n == 0 ? &tmp : NULL);
            if (!rc && first && first->n == 0 && tmp.n)
                (void)eb_put(first, tmp.p, tmp.n);
            eb_free(&tmp);
            if (rc)
                return -1;
        } else
            break;
    }
    return 0;
}

// Reads a quoted string at s[*i] == '"' into out (unescaped); -1 if it is unterminated or holds a control character.
static int read_quoted(const uint8_t* s, size_t n, size_t* i, EBuf* out)
{
    size_t p = *i + 1;
    while (p < n) {
        uint8_t c = s[p];
        if (c == '"') {
            *i = p + 1;
            return 0;
        }
        if (c == '\\' && p + 1 < n) {
            c = s[++p];
        }
        if (c == 0 || c == '\r' || c == '\n')
            return -1;
        if (eb_putc(out, c))
            return -1;
        p++;
    }
    return -1;
}

static int need_quote(const uint8_t* s, size_t n)
{
    size_t i;
    if (n == 0)
        return 1;
    for (i = 0; i < n; i++) {
        if (s[i] == '.') {
            if (i == 0 || i + 1 == n || s[i - 1] == '.')
                return 1;
        } else if (!is_atext(s[i]))
            return 1;
    }
    return 0;
}

// Parses an addr-spec (comments and spaces allowed around the parts) into "local@domain" plus the local length.
static int parse_spec(const uint8_t* s, size_t n, EBuf* out, size_t* local_len)
{
    size_t i = 0;
    EBuf local, dom;
    int rc = -1;
    eb_init(&local, MAX_ADDR_BYTES);
    eb_init(&dom, MAX_ADDR_BYTES);
    if (skip_cfws(s, n, &i, NULL))
        goto out;
    for (;;) {
        size_t st;
        if (i >= n)
            goto out;
        if (s[i] == '"') {
            EBuf q;
            int bad;
            eb_init(&q, MAX_ADDR_BYTES);
            bad = read_quoted(s, n, &i, &q);
            if (!bad) {
                if (need_quote(q.p ? q.p : (const uint8_t*)"", q.n) || local.n) {
                    size_t k;
                    if (local.n && local.p[local.n - 1] != '.') {
                        eb_free(&q);
                        goto out;
                    }
                    bad = eb_putc(&local, '"');
                    for (k = 0; !bad && k < q.n; k++) {
                        if (q.p[k] == '"' || q.p[k] == '\\')
                            bad = eb_putc(&local, '\\');
                        if (!bad)
                            bad = eb_putc(&local, q.p[k]);
                    }
                    if (!bad)
                        bad = eb_putc(&local, '"');
                } else
                    bad = eb_put(&local, q.p, q.n);
            }
            eb_free(&q);
            if (bad)
                goto out;
        } else {
            st = i;
            while (i < n && is_atext(s[i]))
                i++;
            if (i == st)
                goto out;
            if (eb_put(&local, s + st, i - st))
                goto out;
        }
        if (skip_cfws(s, n, &i, NULL))
            goto out;
        if (i < n && s[i] == '.') {
            if (eb_putc(&local, '.'))
                goto out;
            i++;
            if (skip_cfws(s, n, &i, NULL))
                goto out;
            continue;
        }
        break;
    }
    if (i >= n || s[i] != '@' || local.n == 0)
        goto out;
    i++;
    if (skip_cfws(s, n, &i, NULL) || i >= n)
        goto out;
    if (s[i] == '[') {
        size_t st = i;
        i++;
        while (i < n && s[i] != ']') {
            if (s[i] == '[' || s[i] == '\\' || s[i] <= ' ')
                goto out;
            i++;
        }
        if (i >= n)
            goto out;
        i++;
        if (eb_put(&dom, s + st, i - st))
            goto out;
    } else {
        size_t st = i;
        for (;;) {
            size_t a = i;
            while (i < n && is_atext(s[i]) && s[i] != '.')
                i++;
            if (i == a)
                goto out;
            if (i < n && s[i] == '.') {
                i++;
                continue;
            }
            break;
        }
        for (; st < i; st++) {
            uint8_t c = s[st];
            if (c >= 'A' && c <= 'Z')
                c = (uint8_t)(c + 32);
            if (eb_putc(&dom, c))
                goto out;
        }
    }
    if (skip_cfws(s, n, &i, NULL) || i != n)
        goto out;
    if (local.n + 1 + dom.n > MAX_ADDR_BYTES)
        goto out;
    if (eb_put(out, local.p, local.n) || eb_putc(out, '@') || eb_put(out, dom.p, dom.n))
        goto out;
    *local_len = local.n;
    rc = 0;
out:
    eb_free(&local);
    eb_free(&dom);
    return rc;
}

int normalize_addr_spec(const uint8_t* s, size_t n, EBuf* out, EmailErr* err)
{
    size_t ll;
    size_t i;
    for (i = 0; i < n; i++) {
        if (s[i] == 0 || s[i] == '\r' || s[i] == '\n' || s[i] == ' ' || s[i] == '<' || s[i] == '>' || s[i] == '(') {
            ee_set(err, ER_SYNTAX, i, "invalid character in an address");
            return -1;
        }
    }
    if (parse_spec(s, n, out, &ll)) {
        ee_set(err, ER_SYNTAX, 0, "not an addr-spec");
        return -1;
    }
    return 0;
}

static int add_addr(EAddrList* l, EAddr* a)
{
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 8;
        EAddr* nv = realloc(l->v, nc * sizeof *nv);
        if (!nv)
            return -1;
        l->v = nv;
        l->cap = nc;
    }
    l->v[l->n++] = *a;
    return 0;
}

// One mailbox item s[0..n): "phrase <spec>", "<spec>" or "spec (comment)".
static int parse_mailbox(const uint8_t* s, size_t n, size_t* words_left, int* flags, EAddrList* out)
{
    size_t i = 0, lt = (size_t)-1, gt = (size_t)-1;
    EBuf phrase, cmt, addr, nm;
    EAddr a;
    int rc = -1;
    size_t ll = 0;
    eb_init(&phrase, 4096);
    eb_init(&cmt, 4096);
    eb_init(&addr, MAX_ADDR_BYTES);
    eb_init(&nm, 8192);
    memset(&a, 0, sizeof a);
    // Locate a top-level angle address and gather the phrase before it.
    while (i < n) {
        uint8_t c = s[i];
        if (is_wsp(c)) {
            i++;
        } else if (c == '(') {
            if (skip_comment(s, n, &i, lt == (size_t)-1 && cmt.n == 0 ? &cmt : NULL))
                goto out;
        } else if (c == '"') {
            EBuf q;
            int bad;
            eb_init(&q, 4096);
            bad = read_quoted(s, n, &i, &q);
            if (!bad && lt == (size_t)-1) {
                if (phrase.n && eb_putc(&phrase, ' '))
                    bad = 1;
                if (!bad && eb_put(&phrase, q.p, q.n))
                    bad = 1;
            }
            eb_free(&q);
            if (bad)
                goto out;
        } else if (c == '<' && lt == (size_t)-1) {
            lt = i;
            i++;
            while (i < n && s[i] != '>') {
                if (s[i] == '"') {
                    EBuf q;
                    int bad;
                    eb_init(&q, 4096);
                    bad = read_quoted(s, n, &i, &q);
                    eb_free(&q);
                    if (bad)
                        goto out;
                } else
                    i++;
            }
            if (i >= n)
                goto out;
            gt = i;
            i++;
        } else if (c == '<' || c == '>') {
            goto out;
        } else {
            size_t st = i;
            while (i < n && !is_wsp(s[i]) && s[i] != '(' && s[i] != '"' && s[i] != '<' && s[i] != '>')
                i++;
            if (lt == (size_t)-1) {
                if (phrase.n && eb_putc(&phrase, ' '))
                    goto out;
                if (eb_put(&phrase, s + st, i - st))
                    goto out;
            } else
                goto out;
        }
    }
    if (lt != (size_t)-1) {
        const uint8_t* sp = s + lt + 1;
        size_t sn = gt - lt - 1, k = 0;
        // An obsolete route ("@a,@b:") before the address is dropped.
        while (k < sn && is_wsp(sp[k]))
            k++;
        if (k < sn && sp[k] == '@') {
            size_t c = k;
            while (c < sn && sp[c] != ':')
                c++;
            if (c >= sn)
                goto out;
            k = c + 1;
        }
        if (parse_spec(sp + k, sn - k, &addr, &ll))
            goto out;
    } else {
        // No angle address: the whole item is the addr-spec; the phrase text is the spec itself, not a name.
        if (parse_spec(s, n, &addr, &ll))
            goto out;
        phrase.n = 0;
    }
    if (phrase.n == 0 && cmt.n) {
        if (eb_put(&phrase, cmt.p, cmt.n))
            goto out;
    }
    if (phrase.n) {
        if (decode_words(phrase.p, phrase.n, &nm, words_left, flags))
            goto out;
        a.name = eb_take(&nm, &a.name_len);
        a.has_name = a.name_len > 0;
        if (!a.name)
            goto out;
    }
    a.addr = eb_take(&addr, &a.addr_len);
    a.local_len = ll;
    if (!a.addr || add_addr(out, &a)) {
        free(a.name);
        free(a.addr);
        goto out;
    }
    rc = 0;
out:
    eb_free(&phrase);
    eb_free(&cmt);
    eb_free(&addr);
    eb_free(&nm);
    return rc;
}

int parse_address_list(const uint8_t* s, size_t n, size_t* words_left, int* flags, EAddrList* out, int* bad, EmailErr* err)
{
    size_t i = 0, st = 0;
    int in_angle = 0;
    memset(out, 0, sizeof *out);
    *bad = 0;
    while (i <= n) {
        uint8_t c = i < n ? s[i] : ',';
        if (i < n && c == '"') {
            EBuf q;
            size_t p = i;
            int rc;
            eb_init(&q, 65536);
            rc = read_quoted(s, n, &p, &q);
            eb_free(&q);
            if (rc) {
                ee_set(err, ER_SYNTAX, i, "unterminated quoted string in an address list");
                *bad = 1;
                return 0;
            }
            i = p;
            continue;
        }
        if (i < n && c == '(') {
            if (skip_comment(s, n, &i, NULL)) {
                ee_set(err, ER_SYNTAX, i, "unterminated comment in an address list");
                *bad = 1;
                return 0;
            }
            continue;
        }
        if (i < n && c == '<')
            in_angle = 1;
        else if (i < n && c == '>')
            in_angle = 0;
        // A group ("name: a, b;") is flattened: its name is skipped and its members are listed.
        if (!in_angle && i < n && c == ':') {
            st = i + 1;
            i++;
            continue;
        }
        if (i == n && in_angle) {
            ee_set(err, ER_SYNTAX, st, "an angle address is not closed");
            *bad = 1;
            return 0;
        }
        if (!in_angle && (c == ',' || c == ';' || i == n)) {
            size_t a = st, b = i;
            while (a < b && is_wsp(s[a]))
                a++;
            while (b > a && is_wsp(s[b - 1]))
                b--;
            if (b > a) {
                if (out->n >= MAX_ADDRS) {
                    ee_set(err, ER_LIMIT, a, "too many addresses");
                    *bad = 1;
                    return 0;
                }
                if (parse_mailbox(s + a, b - a, words_left, flags, out)) {
                    ee_set(err, ER_SYNTAX, a, "malformed address");
                    *bad = 1;
                }
            }
            st = i + 1;
        }
        i++;
    }
    return 0;
}

int name_looks_like_address(const uint8_t* s, size_t n)
{
    size_t i;
    for (i = 1; i + 1 < n; i++) {
        if (s[i] == '@' && !is_wsp(s[i - 1]) && !is_wsp(s[i + 1])) {
            size_t k;
            for (k = i + 2; k + 1 < n; k++) {
                if (s[k] == '.' && !is_wsp(s[k + 1]))
                    return 1;
                if (is_wsp(s[k]))
                    break;
            }
        }
    }
    return 0;
}

int format_mailbox(const EAddr* a, int utf8, EBuf* out, EmailErr* err)
{
    EBuf spec;
    size_t i, ll = 0;
    int ascii = 1, rc = -1;
    eb_init(&spec, MAX_ADDR_BYTES);
    if (normalize_addr_spec(a->addr, a->addr_len, &spec, err))
        goto out;
    for (i = 0; i < spec.n; i++)
        if (spec.p[i] >= 0x80)
            ascii = 0;
    (void)ll;
    if (!ascii && !utf8) {
        ee_set(err, ER_ENCODING, 0, "the address needs SMTPUTF8 (utf8: true)");
        goto out;
    }
    if (a->has_name && a->name_len) {
        int simple = 1, nonascii = 0;
        for (i = 0; i < a->name_len; i++) {
            uint8_t c = a->name[i];
            if (c == 0 || c == '\r' || c == '\n') {
                ee_set(err, ER_HEADER, i, "a display name has a control character");
                goto out;
            }
            if (c >= 0x80)
                nonascii = 1;
            else if (!is_atext(c) && c != ' ')
                simple = 0;
        }
        if (nonascii && !utf8) {
            if (encode_words(a->name, a->name_len, words_prefer_b(a->name, a->name_len), out))
                goto out;
        } else if (simple) {
            if (eb_put(out, a->name, a->name_len))
                goto out;
        } else {
            if (eb_putc(out, '"'))
                goto out;
            for (i = 0; i < a->name_len; i++) {
                if ((a->name[i] == '"' || a->name[i] == '\\') && eb_putc(out, '\\'))
                    goto out;
                if (eb_putc(out, a->name[i]))
                    goto out;
            }
            if (eb_putc(out, '"'))
                goto out;
        }
        if (eb_puts(out, " <") || eb_put(out, spec.p, spec.n) || eb_putc(out, '>'))
            goto out;
    } else if (eb_put(out, spec.p, spec.n))
        goto out;
    rc = 0;
out:
    eb_free(&spec);
    return rc;
}

// ---- dates ----

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    int64_t era;
    unsigned yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153 * (m + (m > 2 ? (unsigned)-3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int64_t* y, unsigned* m, unsigned* d)
{
    int64_t era;
    unsigned doe, yoe, doy, mp;
    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    *y = (int64_t)yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y += *m <= 2;
}

static const char* const month_names[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

static int read_num(const uint8_t* s, size_t n, size_t* i, int minw, int maxw, int* out)
{
    int v = 0, w = 0;
    while (*i < n && s[*i] >= '0' && s[*i] <= '9' && w < maxw) {
        v = v * 10 + (s[*i] - '0');
        (*i)++;
        w++;
    }
    if (w < minw)
        return -1;
    *out = v;
    return 0;
}

int parse_date(const uint8_t* s, size_t n, double* ms)
{
    uint8_t buf[256];
    size_t i = 0, bn = 0, k;
    int day, year, hh, mm, ss = 0, mon = -1, zone = 0, yw;
    unsigned dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int64_t days;
    // Comments and control characters become spaces so the fields can be read in order.
    {
        int depth = 0;
        for (k = 0; k < n && bn + 1 < sizeof buf; k++) {
            uint8_t c = s[k];
            if (c == '(')
                depth++;
            else if (c == ')' && depth)
                depth--;
            else if (!depth)
                buf[bn++] = c < ' ' ? ' ' : c;
        }
        if (depth || k < n)
            return -1;
    }
    while (i < bn && buf[i] == ' ')
        i++;
    if (i < bn && ((buf[i] | 0x20) >= 'a' && (buf[i] | 0x20) <= 'z')) {
        while (i < bn && buf[i] != ',')
            i++;
        if (i >= bn)
            return -1;
        i++;
    }
    while (i < bn && buf[i] == ' ')
        i++;
    if (read_num(buf, bn, &i, 1, 2, &day))
        return -1;
    while (i < bn && buf[i] == ' ')
        i++;
    for (k = 0; k < 12; k++) {
        if (i + 3 <= bn && (buf[i] | 0x20) == (month_names[k][0] | 0x20) && (buf[i + 1] | 0x20) == (month_names[k][1] | 0x20)
            && (buf[i + 2] | 0x20) == (month_names[k][2] | 0x20)) {
            mon = (int)k;
            break;
        }
    }
    if (mon < 0)
        return -1;
    i += 3;
    while (i < bn && (buf[i] | 0x20) >= 'a' && (buf[i] | 0x20) <= 'z')
        i++;
    while (i < bn && buf[i] == ' ')
        i++;
    yw = (int)i;
    if (read_num(buf, bn, &i, 2, 4, &year))
        return -1;
    yw = (int)i - yw;
    if (yw == 2)
        year += year < 50 ? 2000 : 1900;
    else if (yw == 3)
        year += 1900;
    while (i < bn && buf[i] == ' ')
        i++;
    if (read_num(buf, bn, &i, 1, 2, &hh) || i >= bn || buf[i] != ':')
        return -1;
    i++;
    if (read_num(buf, bn, &i, 2, 2, &mm))
        return -1;
    if (i < bn && buf[i] == ':') {
        i++;
        if (read_num(buf, bn, &i, 2, 2, &ss))
            return -1;
    }
    while (i < bn && buf[i] == ' ')
        i++;
    if (i < bn && (buf[i] == '+' || buf[i] == '-')) {
        int sign = buf[i] == '-' ? -1 : 1, zh, zm;
        i++;
        if (read_num(buf, bn, &i, 4, 4, &zh))
            return -1;
        zm = zh % 100;
        zh /= 100;
        if (zm > 59)
            return -1;
        zone = sign * (zh * 60 + zm);
    } else if (i < bn) {
        static const struct {
            const char* n;
            int off;
        } zones[] = { { "UT", 0 }, { "GMT", 0 }, { "EST", -300 }, { "EDT", -240 }, { "CST", -360 }, { "CDT", -300 }, { "MST", -420 }, { "MDT", -360 },
            { "PST", -480 }, { "PDT", -420 } };
        size_t st = i, ln;
        while (i < bn && (buf[i] | 0x20) >= 'a' && (buf[i] | 0x20) <= 'z')
            i++;
        ln = i - st;
        zone = 0;
        for (k = 0; k < sizeof zones / sizeof *zones; k++) {
            if (strlen(zones[k].n) == ln && strncasecmp((const char*)buf + st, zones[k].n, ln) == 0)
                zone = zones[k].off;
        }
    }
    if (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))
        dim[1] = 29;
    if (day < 1 || day > (int)dim[mon] || hh > 23 || mm > 59 || ss > 60 || year < 1)
        return -1;
    if (ss == 60)
        ss = 59;
    days = days_from_civil(year, (unsigned)mon + 1, (unsigned)day);
    *ms = ((double)days * 86400.0 + hh * 3600.0 + mm * 60.0 + ss - zone * 60.0) * 1000.0;
    return 0;
}

void format_date(double ms, char out[40])
{
    static const char* const wd[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    double secs;
    int64_t t, days, rem;
    int64_t y;
    unsigned m, d;
    if (!isfinite(ms))
        ms = 0.0;
    else if (ms < -8.64e15)
        ms = -8.64e15;
    else if (ms > 8.64e15)
        ms = 8.64e15;
    secs = ms / 1000.0;
    t = (int64_t)(secs < 0 ? secs - 0.999999 : secs);
    days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400);
    rem = t - days * 86400;
    civil_from_days(days, &y, &m, &d);
    snprintf(out, 40, "%s, %02u %s %04d %02d:%02d:%02d +0000", wd[(int)((days % 7 + 11) % 7)], d, month_names[m - 1], (int)y, (int)(rem / 3600),
        (int)(rem / 60 % 60), (int)(rem % 60));
}
