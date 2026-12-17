#include "core/dyn-cronk.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void die(const char* why, int line)
{
    fprintf(stderr, "fuzz_cronk oracle: %s (line %d)\n", why, line);
    abort();
}

#define MUST(c, why)         \
    do {                     \
        if (!(c))            \
            die(why, __LINE__); \
    } while (0)

typedef struct {
    uint64_t bits[5];

} model_t;

static const int m_lo[5] = { 0, 0, 1, 1, 0 };
static const int m_hi[5] = { 59, 23, 31, 12, 7 };

static int model_item(const char* s, size_t n, int f, model_t* m)
{
    size_t i = 0;
    int a, b, step = 1, range = 0;
    long v;
    int lo = m_lo[f], hi = m_hi[f], have;
    if (n == 0)
        return 0;
    if (s[0] == '*') {
        a = lo;
        b = hi;
        i = 1;
        range = 1;
    } else {
        v = 0;
        have = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9' && have < 5) {
            v = v * 10 + (s[i] - '0');
            i++;
            have++;
        }
        if (!have || have > 4 || v < lo || v > hi)
            return 0;
        a = b = (int)v;
        if (i < n && s[i] == '-') {
            i++;
            v = 0;
            have = 0;
            while (i < n && s[i] >= '0' && s[i] <= '9' && have < 5) {
                v = v * 10 + (s[i] - '0');
                i++;
                have++;
            }
            if (!have || have > 4 || v < lo || v > hi || v < a)
                return 0;
            b = (int)v;
            range = 1;
        }
    }
    if (i < n && s[i] == '/') {
        i++;
        v = 0;
        have = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9' && have < 5) {
            v = v * 10 + (s[i] - '0');
            i++;
            have++;
        }
        if (!have || have > 4 || v < 1 || !range)
            return 0;
        step = (int)v;
    }
    if (i != n)
        return 0;
    for (int k = a; k <= b; k += step)
        m->bits[f] |= (uint64_t)1 << (f == 4 ? k % 7 : k);
    return 1;
}

static int model_parse(const char* s, size_t n, model_t* m)
{
    size_t i = 0;
    int f = 0;
    memset(m, 0, sizeof *m);
    while (i < n) {
        size_t st, e, from;
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
        if (i >= n)
            break;
        st = i;
        while (i < n && s[i] != ' ' && s[i] != '\t')
            i++;
        if (f == 5)
            return 0;
        from = st;
        for (e = st; e <= i; e++) {
            if (e == i || s[e] == ',') {
                if (!model_item(s + from, e - from, f, m))
                    return 0;
                from = e + 1;
            }
        }
        f++;
    }
    return f == 5;
}

static int first_star(const char* s, size_t n, int field)
{
    size_t i = 0;
    int f = 0;
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
        if (i >= n)
            break;
        if (f == field)
            return s[i] == '*';
        while (i < n && s[i] != ' ' && s[i] != '\t')
            i++;
        f++;
    }
    return 0;
}

static uint64_t rd64(const uint8_t* p, size_t n)
{
    uint64_t v = 0;
    size_t i;
    for (i = 0; i < n && i < 8; i++)
        v = (v << 8) | p[i];
    return v;
}

static int ref_match(const cronk_t* c, int64_t L)
{
    time_t tt = (time_t)L;
    struct tm tm;
    int dm, wm;
    gmtime_r(&tt, &tm);
    if (!((c->sec >> tm.tm_sec) & 1) || !((c->min >> tm.tm_min) & 1) || !((c->hour >> tm.tm_hour) & 1) || !((c->mon >> (tm.tm_mon + 1)) & 1))
        return 0;
    dm = (int)((c->dom >> tm.tm_mday) & 1);
    wm = (c->dow >> tm.tm_wday) & 1;
    return (c->dayAnd || c->domStar || c->dowStar) ? (dm && wm) : (dm || wm);
}

static void check_zone(const cronk_tz_t* tz, uint64_t seed)
{
    int k;
    for (k = 0; k < 24; k++) {
        int64_t t = (int64_t)((seed >> 3) % 8000000000ULL) - 2000000000LL + (int64_t)k * 86400 * 17, u = 0, ge = 0, tt = 0, L;
        int32_t off = cronk_tz_offset(tz, t, NULL), oa = 0;
        int r;
        MUST(off > -100000 && off < 100000, "offset out of bounds");
        L = t + off;
        r = cronk_tz_local(tz, L, &u, &ge);
        if (r == 0 || r == 1) {
            MUST(u + cronk_tz_offset(tz, u, NULL) == L, "local->utc does not map back");
            MUST(u <= t, "first occurrence after the instant itself");
        } else {
            MUST(r == 2, "local result code");
            MUST(u + cronk_tz_offset(tz, u, NULL) == ge, "gap end local time");
            MUST(L < ge || t >= u, "an existing local time reported in a gap");
        }
        if (cronk_tz_next_transition(tz, t, &tt, &oa)) {
            MUST(tt > t, "transition not after the query");
            MUST(cronk_tz_offset(tz, tt, NULL) == oa, "offset after transition");
        }
    }
}

static void do_expr(const uint8_t* d, size_t n)
{
    static const char* const zones[] = { NULL, "+05:30", "-0800" };
    static const char* const posix[] = { "EST5EDT,M3.2.0,M11.1.0", "<+0330>-3:30", "CET-1CEST,M3.5.0,M10.5.0/3", "AEST-10AEDT,M10.1.0,M4.1.0/3" };
    unsigned fl = 0;
    cronk_t c;
    char err[96];
    const char* s;
    size_t len;
    cronk_tz_t* tz = NULL;
    int64_t after, nxt, prv;
    uint64_t sd;
    if (n < 12)
        return;
    if (d[1] & 1)
        fl |= CRONK_EXT;
    if (d[1] & 2)
        fl |= CRONK_DAY_AND;
    if ((d[1] >> 2 & 3) == 1)
        fl |= CRONK_F5;
    if ((d[1] >> 2 & 3) == 2)
        fl |= CRONK_F6;
    sd = rd64(d + 2, 6);
    s = (const char*)d + 8;
    len = n - 8 < CRONK_MAX_EXPR + 4 ? n - 8 : CRONK_MAX_EXPR + 4;
    {
        int rc = cronk_parse(s, len, fl, &c, err, sizeof err);
        model_t m;
        int plain = len > 0 && len <= CRONK_MAX_EXPR;
        size_t i;
        for (i = 0; i < len; i++)
            if (!(s[i] == ' ' || s[i] == '\t' || s[i] == '*' || s[i] == ',' || s[i] == '-' || s[i] == '/' || (s[i] >= '0' && s[i] <= '9')))
                plain = 0;
        if (plain && !(fl & (CRONK_F6))) {
            int ok = model_parse(s, len, &m);
            if (ok) {
                MUST(rc == 0, "model accepts, parser refuses");
                MUST(c.min == m.bits[0] && c.hour == m.bits[1] && c.dom == m.bits[2] && c.mon == m.bits[3] && c.dow == (uint8_t)m.bits[4], "field sets differ from the model");
                MUST(c.domStar == (uint8_t)first_star(s, len, 2) && c.dowStar == (uint8_t)first_star(s, len, 4), "star flags differ");
            } else if (!(fl & CRONK_EXT)) {
                MUST(rc != 0 || c.hasSec, "model refuses a 5-field expression the parser accepts");
            }
        }
        if (rc != 0)
            return;
    }
    MUST((c.sec >> 60) == 0 && (c.min >> 60) == 0 && (c.hour >> 24) == 0 && (c.dom & 1) == 0 && (c.dom >> 32) == 0 && (c.mon & 1) == 0 && (c.mon >> 13) == 0 && (c.dow >> 7) == 0, "bitset out of range");
    MUST(c.sec != 0 && c.min != 0 && c.hour != 0 && c.mon != 0, "empty required field");
    if (sd & 1) {
        size_t zi = (size_t)((sd >> 1) % (sizeof zones / sizeof zones[0] + sizeof posix / sizeof posix[0]));
        if (zi < sizeof zones / sizeof zones[0]) {
            if (zones[zi])
                tz = cronk_tz_load(zones[zi], strlen(zones[zi]), NULL, 0);
        } else {
            const char* p = posix[zi - sizeof zones / sizeof zones[0]];
            tz = cronk_tz_from_posix(p, strlen(p));
        }
    }
    after = (int64_t)((sd >> 8) % 4000000000ULL) - 500000000LL;
    nxt = cronk_next(&c, tz, after);
    if (nxt != CRONK_NONE) {
        MUST(nxt > after, "next not after");
        MUST(cronk_matches(&c, tz, nxt), "next does not match");
        MUST(cronk_prev(&c, tz, nxt + 1) == nxt, "prev(next+1) != next");
        prv = cronk_prev(&c, tz, nxt);
        if (prv != CRONK_NONE) {
            MUST(prv < nxt, "prev not before");
            MUST(cronk_next(&c, tz, prv) == nxt, "next(prev) != next");
        }
        if (!tz && !c.reboot && c.sec == 1 && !(c.domL | c.domW | c.domLW | c.dowLast) && !memcmp(c.dowNth, "\0\0\0\0\0\0\0", 7) && nxt - after <= 90 * 86400) {
            int64_t t;
            for (t = (after / 60 + 1) * 60; t < nxt; t += 60)
                MUST(!ref_match(&c, t), "fire missed by next()");
            MUST(ref_match(&c, nxt), "reference disagrees with next()");
        }
    } else if (c.reboot) {
        MUST(cronk_prev(&c, tz, after) == CRONK_NONE, "reboot prev");
    }
    if (tz)
        check_zone(tz, sd);
    cronk_tz_unref(tz);
}

static void do_tz(const uint8_t* d, size_t n, int file)
{
    cronk_tz_t* tz = NULL;
    uint64_t sd;
    if (n < 9)
        return;
    sd = rd64(d + 1, 7);
    if (file) {
        if (cronk_tz_parse_file(d + 8, n - 8, &tz) != 0)
            return;
    } else {
        char buf[130];
        size_t len = n - 8 < 128 ? n - 8 : 128;
        memcpy(buf, d + 8, len);
        buf[len] = 0;
        tz = cronk_tz_from_posix(buf, len);
        if (!tz)
            return;
    }
    check_zone(tz, sd);
    cronk_tz_unref(tz);
}

typedef struct {
    const uint8_t* p;
    size_t n;
} feed_t;

static uint32_t take(feed_t* f, uint32_t bound)
{
    uint32_t v = 0;
    int i;
    for (i = 0; i < 2 && f->n; i++, f->n--)
        v = v << 8 | *f->p++;
    return v % bound;
}

static uint8_t* put32(uint8_t* p, uint32_t v)
{
    int i;
    for (i = 24; i >= 0; i -= 8)
        *p++ = (uint8_t)(v >> i);
    return p;
}

static uint8_t* put64(uint8_t* p, int64_t v)
{
    return put32(put32(p, (uint32_t)((uint64_t)v >> 32)), (uint32_t)v);
}

static uint8_t* put_head(uint8_t* p, uint8_t ver, uint32_t leap, uint32_t times, uint32_t types)
{
    memcpy(p, "TZif", 4);
    p[4] = ver;
    memset(p + 5, 0, 23);
    p = put32(p + 28, leap);
    p = put32(p, times);
    p = put32(p, types);
    return put32(p, 4);
}

static void do_built(const uint8_t* d, size_t n)
{
    static const char* const foot[] = { "", "UTC0", "EST5EDT,M3.2.0,M11.1.0", "IST-1GMT0,M10.5.0,M3.5.0/1", "EST5EDT,0/0,J365/25", "XXX3EDT4,0/0,J365/23", "<+0330>-3:30",
        "<-03>3<-02>,M3.5.0/-2,M10.5.0/-1", "EET-2EEST,M3.4.4/50,M10.4.4/50", "AAA3BBB,0/1,0/2", "AAA-14BBB,J1/-167,J365/167" };
    feed_t f = { d + 1, n - 1 };
    uint8_t buf[1024], *p = buf, ver = (uint8_t)('2' + take(&f, 3));
    int32_t off[4];
    int64_t at[24], posix[24], lat[6], lc[6], t = -(int64_t)take(&f, 65535) * 40000;
    uint8_t idx[24];
    uint32_t nty = 1 + take(&f, 4), nt = take(&f, 25), nl = take(&f, 7), i, k;
    const char* ft = foot[take(&f, sizeof foot / sizeof foot[0])];
    cronk_tz_t *tz = NULL, *pt = NULL;
    int good = 1, rc;
    int64_t corr, occ = take(&f, 65535) * 1000LL;
    int32_t first = take(&f, 2) ? 1 : -1;
    if (take(&f, 8) == 0)
        first = 27;
    for (i = 0; i < nty; i++)
        off[i] = (int32_t)take(&f, 2 * 57600) - 57600;
    for (i = 0; i < nt; i++) {
        t += 1 + (int64_t)take(&f, 65535) * (take(&f, 4) ? 3000 : 1);
        at[i] = t;
        idx[i] = (uint8_t)take(&f, nty);
    }
    for (i = 0; i < nl; i++) {
        occ += 1 + (int64_t)take(&f, 65535) * 3000;
        lat[i] = occ;
        lc[i] = i ? lc[i - 1] + (take(&f, 2) ? 1 : -1) : first;
    }
    if (nl > 1 && take(&f, 4) == 0) {
        lc[nl - 1] = lc[nl - 2];
        if (ver < '4')
            good = 0;
    }
    p = put_head(p, ver, 0, 0, 1);
    memset(p, 0, 10);
    p += 10;
    p = put_head(p, ver, nl, nt, nty);
    for (i = 0; i < nt; i++)
        p = put64(p, at[i]);
    for (i = 0; i < nt; i++)
        *p++ = idx[i];
    for (i = 0; i < nty; i++) {
        p = put32(p, (uint32_t)off[i]);
        *p++ = 0;
        *p++ = 0;
    }
    memset(p, 0, 4);
    p += 4;
    for (i = 0; i < nl; i++) {
        p = put64(p, lat[i]);
        p = put32(p, (uint32_t)lc[i]);
    }
    *p++ = '\n';
    memcpy(p, ft, strlen(ft));
    p += strlen(ft);
    *p++ = '\n';
    if (*ft) {
        pt = cronk_tz_from_posix(ft, strlen(ft));
        if (!pt)
            good = 0;
    }
    for (i = 0; i < nt; i++) {
        corr = nl && lc[0] != 1 && lc[0] != -1 ? lc[0] - (lc[0] > 0 ? 1 : -1) : 0;
        for (k = 0; k < nl; k++)
            if (lat[k] <= at[i])
                corr = lc[k];
        posix[i] = at[i] - corr;
        if (i && posix[i] <= posix[i - 1])
            good = 0;
        if (i >= 12 && posix[i] - posix[i - 12] <= 200000)
            good = 0;
    }
    rc = cronk_tz_parse_file(buf, (size_t)(p - buf), &tz);
    MUST((rc == 0) == good, "built file: accept differs from the model");
    if (rc == 0) {
        for (i = 0; i < nt; i++) {
            if (i + 1 < nt || !*ft)
                MUST(cronk_tz_offset(tz, posix[i], NULL) == off[idx[i]], "offset at a transition");
            if (i && posix[i] - posix[i - 1] > 1)
                MUST(cronk_tz_offset(tz, posix[i] - 1, NULL) == off[idx[i - 1]], "offset before a transition");
        }
        if (nt)
            MUST(cronk_tz_offset(tz, posix[0] - 1, NULL) == off[0], "offset before the first transition is type 0");
        for (i = 0; i < nt; i++)
            check_zone(tz, (uint64_t)(posix[i] + 2000000000LL - 86400) << 3);
        check_zone(tz, take(&f, 65535) * 1000003ULL);
    }
    cronk_tz_unref(tz);
    cronk_tz_unref(pt);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size < 2 || size > 70000)
        return 0;
    switch (data[0] % 4) {
    case 0:
        do_expr(data, size);
        break;
    case 1:
        do_tz(data, size, 0);
        break;
    case 3:
        do_built(data, size);
        break;
    default:
        do_tz(data, size, 1);
        break;
    }
    return 0;
}
