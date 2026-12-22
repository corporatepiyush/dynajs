/*
 * test_cronk_zones.c -- src/core/cronk zone reader against RFC 9636, POSIX TZ and the system tools.
 * Oracles: zdump(8) over every installed zone, libc localtime_r for "local", a 400-year brute force for POSIX-TZ footers,
 * hand-built TZif files (RFC 9636 appendix B.4 and B.5 values, leap-second tables).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"
#include "dyn-cronk.h"

typedef struct {
    int32_t off;
    uint8_t dst;
} ttype_t;

typedef struct {
    char ver;
    const char* magic2;
    int ntype;
    ttype_t type[8];
    int ntrans;
    int64_t at[32];
    uint8_t idx[32];
    int nleap;
    int64_t leap_at[8];
    int32_t leap_corr[8];
    int charcnt;
    const char* footer;
} tzspec_t;

static uint8_t* w32(uint8_t* p, uint32_t v)
{
    int i;
    for (i = 24; i >= 0; i -= 8)
        *p++ = (uint8_t)(v >> i);
    return p;
}

static uint8_t* w64(uint8_t* p, uint64_t v)
{
    return w32(w32(p, (uint32_t)(v >> 32)), (uint32_t)v);
}

static uint8_t* whead(uint8_t* p, const char* magic, char ver, uint32_t leap, uint32_t times, uint32_t types, uint32_t chars)
{
    memcpy(p, magic, 4);
    p[4] = (uint8_t)ver;
    memset(p + 5, 0, 15);
    p += 20;
    p = w32(p, 0);
    p = w32(p, 0);
    p = w32(p, leap);
    p = w32(p, times);
    p = w32(p, types);
    return w32(p, chars);
}

static size_t tz_build(const tzspec_t* s, uint8_t* out)
{
    uint8_t* p = out;
    int i;
    p = whead(p, "TZif", s->ver, 0, 0, 1, 4);
    memset(p, 0, 6);
    memcpy(p + 6, "UTC", 4);
    p += 10;
    p = whead(p, s->magic2 ? s->magic2 : "TZif", s->ver, (uint32_t)s->nleap, (uint32_t)s->ntrans, (uint32_t)s->ntype, (uint32_t)s->charcnt);
    for (i = 0; i < s->ntrans; i++)
        p = w64(p, (uint64_t)s->at[i]);
    for (i = 0; i < s->ntrans; i++)
        *p++ = s->idx[i];
    for (i = 0; i < s->ntype; i++) {
        p = w32(p, (uint32_t)s->type[i].off);
        *p++ = s->type[i].dst;
        *p++ = 0;
    }
    memset(p, 0, (size_t)s->charcnt);
    p += s->charcnt;
    for (i = 0; i < s->nleap; i++) {
        p = w64(p, (uint64_t)s->leap_at[i]);
        p = w32(p, (uint32_t)s->leap_corr[i]);
    }
    *p++ = '\n';
    memcpy(p, s->footer, strlen(s->footer));
    p += strlen(s->footer);
    *p++ = '\n';
    return (size_t)(p - out);
}

static cronk_tz_t* tz_open(const tzspec_t* s)
{
    uint8_t buf[2048];
    cronk_tz_t* tz = NULL;
    size_t n = tz_build(s, buf);
    if (cronk_tz_parse_file(buf, n, &tz) != 0)
        return NULL;
    return tz;
}

static tzspec_t spec0(const char* footer)
{
    tzspec_t s;
    memset(&s, 0, sizeof s);
    s.ver = '2';
    s.ntype = 1;
    s.charcnt = 4;
    s.footer = footer;
    return s;
}

static int64_t utc(int y, int mo, int d, int h, int mi, int sec)
{
    return cronk_days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec;
}

static cronk_tz_t* posix_tz(const char* s)
{
    return cronk_tz_from_posix(s, strlen(s));
}

static void test_all_year(void)
{
    static const struct {
        const char* s;
        int32_t off;
    } v[] = {
        { "EST5EDT,0/0,J365/25", -14400 },
        { "XXX3EDT4,0/0,J365/23", -14400 },
        { "EST3EDT,0/0,J365/25", -7200 },
        { "<-03>3<-02>,J1/0,J365/25", -7200 },
        { "EST5EDT,0/0,J365/49", -14400 },
        { "IST-1GMT0,0/0,J365/23", 0 },
    };
    size_t i;
    int k;
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        cronk_tz_t* tz = posix_tz(v[i].s);
        int64_t t = utc(2024, 12, 31, 0, 0, 0), tt = 0;
        int32_t oa = 0;
        int bad = 0, dst = 0;
        FK_CHECK(tz != NULL, "all-year DST footer accepted: %s", v[i].s);
        if (!tz)
            continue;
        for (k = 0; k < 2000; k++, t += 3600 + 7)
            bad += cronk_tz_offset(tz, t, &dst) != v[i].off || !dst;
        FK_CHECK(!bad, "%s: %d instants with another offset or no DST flag", v[i].s, bad);
        FK_CHECK(!cronk_tz_next_transition(tz, utc(2030, 1, 1, 0, 0, 0), &tt, &oa), "%s has no transitions", v[i].s);
        cronk_tz_unref(tz);
    }
}

static void test_spill(void)
{
    cronk_tz_t* tz = posix_tz("AAA0BBB,J1/-167,J1/-100");
    int64_t after = utc(2031, 1, 1, 0, 0, 0) - 50 * 3600, tt = 0;
    int32_t oa = 0;
    FK_CHECK(tz != NULL, "rules that fall in the previous year parse");
    if (!tz)
        return;
    FK_CHECK(cronk_tz_next_transition(tz, after, &tt, &oa) && tt == utc(2032, 1, 1, 0, 0, 0) - 167 * 3600 && oa == 3600,
        "the next event belongs to the year after next: %lld", (long long)tt);
    FK_CHECK(cronk_tz_offset(tz, after, NULL) == 0, "standard time between the events");
    cronk_tz_unref(tz);
    tz = posix_tz("AAA0BBB,365/100,365/167");
    FK_CHECK(tz != NULL, "rules that fall in the next year parse");
    if (!tz)
        return;
    after = utc(2103, 1, 1, 0, 0, 0) + 200 * 3600;
    FK_CHECK(cronk_tz_offset(tz, utc(2103, 1, 1, 0, 0, 0) + 120 * 3600, NULL) == 3600, "the governing event is two years back in the loop");
    FK_CHECK(cronk_tz_offset(tz, after, NULL) == 0, "and ends");
    cronk_tz_unref(tz);
}

typedef struct {
    int type, m, w, d, j;
    int32_t time;
} mrule_t;

static int m_leap(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

static int64_t m_rule(int y, const mrule_t* r)
{
    int64_t day, jan1 = ((int64_t)(y - 1970) * 365 + (y - 1969) / 4 - (y - 1901) / 100 + (y - 1601) / 400) * 86400;
    if (r->type == 1) {
        day = r->j - 1 + (m_leap(y) && r->j >= 60);
    } else if (r->type == 2) {
        day = r->j;
    } else {
        static const int len[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        int i, first, dom = 0, seen = 0, n = len[r->m - 1] + (r->m == 2 && m_leap(y)), d;
        day = 0;
        for (i = 0; i < r->m - 1; i++)
            day += len[i] + (i == 1 && m_leap(y));
        first = (int)(((jan1 / 86400 + day) % 7 + 11) % 7);
        for (d = 1; d <= n; d++)
            if ((first + d - 1) % 7 == r->d) {
                dom = d;
                if (++seen == r->w)
                    break;
            }
        day += dom - 1;
    }
    return jan1 + day * 86400 + r->time;
}

static void m_gen(fk_rng_t* r, mrule_t* x, char* out, size_t cap)
{
    int h;
    memset(x, 0, sizeof *x);
    x->type = (int)fk_below(r, 3);
    h = fk_chance(r, 80) ? (int)fk_below(r, 27) - 1 : (int)fk_below(r, 335) - 167;
    x->time = h * 3600;
    if (x->type == 0) {
        x->m = 1 + (int)fk_below(r, 12);
        x->w = 1 + (int)fk_below(r, 5);
        x->d = (int)fk_below(r, 7);
        snprintf(out, cap, "M%d.%d.%d/%d", x->m, x->w, x->d, h);
    } else if (x->type == 1) {
        x->j = fk_chance(r, 30) ? (fk_chance(r, 50) ? 1 : 365) : 1 + (int)fk_below(r, 365);
        snprintf(out, cap, "J%d/%d", x->j, h);
    } else {
        x->j = fk_chance(r, 30) ? (fk_chance(r, 50) ? 0 : 365) : (int)fk_below(r, 366);
        snprintf(out, cap, "%d/%d", x->j, h);
    }
}

#define M_Y0 2000
#define M_Y1 2400

static void test_footer_model(void)
{
    static const int delta[] = { 3600, 3600, 3600, -3600, 1800, 7200 };
    static int64_t s[M_Y1 - M_Y0 + 4], e[M_Y1 - M_Y0 + 4];
    fk_rng_t r = fk_stream("footer_model");
    unsigned long i, N = fk_iters(6000), kept = 0, perm = 0, refused = 0;
    for (i = 0; i < N; i++) {
        mrule_t a, b;
        char ra[32], rb[32], text[96], hb[16];
        int std_h = (int)fk_below(&r, 27) - 12, dl = delta[fk_below(&r, 6)], y, k, all = 1, alt = 1, ld = -1;
        int64_t last = INT64_MIN;
        int32_t std = std_h * 3600, dst = std + dl;
        cronk_tz_t* tz;
        m_gen(&r, &a, ra, sizeof ra);
        m_gen(&r, &b, rb, sizeof rb);
        if (fk_chance(&r, 8)) {
            a.type = 2;
            a.j = 0;
            a.time = 0;
            snprintf(ra, sizeof ra, "0/0");
            b.type = 1;
            b.j = 365;
            b.time = 86400 + dl;
            if (dl % 3600)
                snprintf(rb, sizeof rb, "J365/%d:30", b.time / 3600);
            else
                snprintf(rb, sizeof rb, "J365/%d", b.time / 3600);
        }
        snprintf(hb, sizeof hb, "%s%d%s", dst > 0 ? "-" : "", abs(dst) / 3600, dst % 3600 ? ":30" : "");
        snprintf(text, sizeof text, "AAA%dBBB%s,%s,%s", -std_h, hb, ra, rb);
        for (y = M_Y0; y <= M_Y1 + 1; y++) {
            s[y - M_Y0] = m_rule(y, &a) - std;
            e[y - M_Y0] = m_rule(y, &b) - dst;
        }
        for (y = M_Y0; y <= M_Y1; y++) {
            int64_t sy = s[y - M_Y0], ey = e[y - M_Y0], t[2];
            int d[2];
            if (sy >= ey || ey < s[y - M_Y0 + 1])
                all = 0;
            t[0] = sy < ey ? sy : ey;
            d[0] = sy < ey;
            t[1] = sy < ey ? ey : sy;
            d[1] = sy >= ey;
            for (k = 0; k < 2; k++) {
                if (t[k] <= last || d[k] == ld)
                    alt = 0;
                last = t[k];
                ld = d[k];
            }
        }
        tz = posix_tz(text);
        FK_CHECK((tz != NULL) == (all || alt), "accept differs from the 400-year model: %s (all=%d alt=%d)", text, all, alt);
        if (!tz) {
            refused++;
            continue;
        }
        kept++;
        perm += (unsigned long)all;
        for (k = 0; k < 40; k++) {
            int yy = M_Y0 + 2 + (int)fk_below(&r, M_Y1 - M_Y0 - 4), want = 0;
            int64_t t = utc(yy, 1, 1, 0, 0, 0) + (int64_t)fk_below(&r, 366 * 86400u), best = INT64_MIN, tt = 0, nxt = INT64_MAX;
            int32_t oa = 0;
            int j;
            if (k & 1) {
                int64_t edge = fk_chance(&r, 50) ? s[yy - M_Y0] : e[yy - M_Y0];
                t = edge + (int64_t)fk_below(&r, 3) - 1;
            }
            for (j = yy - M_Y0 - 2; j <= yy - M_Y0 + 2; j++) {
                if (s[j] <= t && s[j] > best) {
                    best = s[j];
                    want = 1;
                }
                if (e[j] <= t && e[j] > best) {
                    best = e[j];
                    want = 0;
                }
                if (s[j] > t && s[j] < nxt)
                    nxt = s[j];
                if (e[j] > t && e[j] < nxt)
                    nxt = e[j];
            }
            if (all)
                want = 1;
            FK_CHECK(cronk_tz_offset(tz, t, NULL) == (want ? dst : std), "%s at %lld: %d", text, (long long)t, cronk_tz_offset(tz, t, NULL));
            if (!all)
                FK_CHECK(cronk_tz_next_transition(tz, t, &tt, &oa) && tt == nxt, "%s next after %lld: %lld want %lld", text, (long long)t, (long long)tt, (long long)nxt);
        }
        cronk_tz_unref(tz);
    }
    FK_CHECK(kept > N / 4 && perm > N / 50 && refused > N / 100, "model reaches all classes: kept %lu all-year %lu refused %lu", kept, perm, refused);
}

static void test_rfc9636(void)
{
    tzspec_t s;
    cronk_tz_t* tz;
    uint8_t buf[2048], *m;
    size_t n;
    int k;
    s = spec0("IST-2IDT,M3.4.4/26,M10.5.0");
    s.ver = '3';
    s.ntype = 2;
    s.type[1].off = 7200;
    s.ntrans = 1;
    s.at[0] = 2145916800;
    s.idx[0] = 1;
    s.charcnt = 8;
    tz = tz_open(&s);
    FK_CHECK(tz != NULL, "B.4 Jerusalem parses");
    if (tz) {
        FK_CHECK(cronk_tz_offset(tz, 2145916799, NULL) == 0 && cronk_tz_offset(tz, 2145916800, NULL) == 7200, "B.4 transition");
        FK_CHECK(cronk_tz_offset(tz, utc(2038, 7, 1, 0, 0, 0), NULL) == 10800, "B.4 footer summer");
        cronk_tz_unref(tz);
    }
    s = spec0("GMT0BST,M3.5.0/1,M10.5.0");
    s.ver = '4';
    s.ntype = 2;
    s.ntrans = 1;
    s.at[0] = 1640995227;
    s.idx[0] = 1;
    s.type[1].off = 0;
    s.nleap = 2;
    s.leap_at[0] = 1483228826;
    s.leap_corr[0] = 27;
    s.leap_at[1] = 1719532827;
    s.leap_corr[1] = 27;
    s.charcnt = 8;
    tz = tz_open(&s);
    FK_CHECK(tz != NULL, "B.5 London v4 with a truncated, expiring leap table parses");
    cronk_tz_unref(tz);
    s.type[0].off = -3600;
    tz = tz_open(&s);
    FK_CHECK(tz && cronk_tz_offset(tz, 1640995199, NULL) == -3600 && cronk_tz_offset(tz, 1640995200, NULL) == 0, "B.5 transition converted from leap time to POSIX time");
    cronk_tz_unref(tz);
    s = spec0("");
    s.ntype = 2;
    s.type[1].off = 3600;
    s.ntrans = 2;
    s.at[0] = 100000000;
    s.at[1] = 1000000027;
    s.idx[0] = 0;
    s.idx[1] = 1;
    s.nleap = 3;
    s.leap_at[0] = 78796800;
    s.leap_corr[0] = 1;
    s.leap_at[1] = 94694401;
    s.leap_corr[1] = 2;
    s.leap_at[2] = 900000000;
    s.leap_corr[2] = 3;
    tz = tz_open(&s);
    FK_CHECK(tz && cronk_tz_offset(tz, 1000000023, NULL) == 0 && cronk_tz_offset(tz, 1000000024, NULL) == 3600, "right/ style transition is corrected by 3 s");
    cronk_tz_unref(tz);
    for (k = 0; k < 6; k++) {
        tzspec_t b = s;
        if (k == 0)
            b.leap_at[0] = -1;
        else if (k == 1)
            b.leap_at[1] = b.leap_at[0];
        else if (k == 2)
            b.leap_corr[1] = 3;
        else if (k == 3)
            b.leap_corr[2] = 2;
        else if (k == 4) {
            b.ver = '4';
            b.leap_corr[1] = 1;
        } else {
            b.at[0] = 1000000026;
            b.leap_at[2] = 1000000027;
        }
        tz = tz_open(&b);
        FK_CHECK(tz == NULL, "bad leap table %d refused", k);
        cronk_tz_unref(tz);
    }
    s = spec0("UTC0");
    tz = tz_open(&s);
    FK_CHECK(tz != NULL, "control file parses");
    cronk_tz_unref(tz);
    s.magic2 = "TZig";
    FK_CHECK(tz_open(&s) == NULL, "second header magic is checked");
    s.magic2 = NULL;
    s.charcnt = 0;
    FK_CHECK(tz_open(&s) == NULL, "charcnt 0 refused");
    s = spec0("EST5EDT,M3.2.0,M11.1.0");
    s.ntype = 2;
    s.type[1].off = -18000;
    s.type[0].off = -14400;
    s.ntrans = 1;
    s.at[0] = utc(2030, 1, 15, 0, 0, 0);
    s.idx[0] = 1;
    n = tz_build(&s, buf);
    for (k = 0; k < 8; k++) {
        m = (uint8_t*)malloc(n + (size_t)k);
        if (!m)
            continue;
        memcpy(m + k, buf, n);
        tz = NULL;
        FK_CHECK(cronk_tz_parse_file(m + k, n, &tz) == 0 && tz && cronk_tz_offset(tz, s.at[0], NULL) == -18000, "alignment %d", k);
        cronk_tz_unref(tz);
        free(m);
    }
}

static void test_last_transition_seam(void)
{
    tzspec_t s = spec0("EST5EDT,M3.2.0,M11.1.0");
    cronk_tz_t* tz;
    int64_t at = utc(2030, 7, 1, 0, 0, 0), t, u = 0, ge = 0, tt = 0;
    int32_t oa = 0;
    int bad = 0;
    s.ntype = 2;
    s.type[0].off = -14400;
    s.type[1].off = -21600;
    s.ntrans = 1;
    s.at[0] = at;
    s.idx[0] = 1;
    tz = tz_open(&s);
    FK_CHECK(tz != NULL, "a file whose footer disagrees with its last transition parses");
    if (!tz)
        return;
    FK_CHECK(cronk_tz_next_transition(tz, at - 1, &tt, &oa) && tt == at && cronk_tz_offset(tz, at, NULL) == oa, "offset at the last transition equals the reported one");
    for (t = at - 100 * 3600; t < at + 200 * 86400; t += 1800) {
        int64_t l = t + cronk_tz_offset(tz, t, NULL);
        int r = cronk_tz_local(tz, l, &u, &ge);
        bad += r == 2 || u + cronk_tz_offset(tz, u, NULL) != l;
    }
    FK_CHECK(!bad, "%d local times do not map back around the seam", bad);
    FK_CHECK(cronk_tz_offset(tz, utc(2031, 7, 1, 0, 0, 0), NULL) == -14400, "the footer governs once its next event passes");
    cronk_tz_unref(tz);
}

static void test_clusters(void)
{
    fk_rng_t r = fk_stream("clusters");
    unsigned long i, N = fk_iters(4000), kept = 0, refused = 0;
    for (i = 0; i < N; i++) {
        tzspec_t s = spec0("");
        cronk_tz_t* tz;
        int64_t t = utc(2030, 1, 1, 0, 0, 0), u = 0, ge = 0, l;
        int k, packed = 0, step = fk_chance(&r, 50) ? 2000 : 20000;
        s.ntype = 4;
        for (k = 0; k < 4; k++)
            s.type[k].off = (int32_t)fk_below(&r, 2 * 93599) - 93599;
        s.ntrans = 1 + (int)fk_below(&r, 32);
        for (k = 0; k < s.ntrans; k++) {
            t += 1 + (int64_t)fk_below(&r, (uint32_t)step);
            s.at[k] = t;
            s.idx[k] = (uint8_t)fk_below(&r, 4);
            packed |= k >= 12 && s.at[k] - s.at[k - 12] <= 200000;
        }
        tz = tz_open(&s);
        FK_CHECK((tz == NULL) == packed, "packed transitions: %d transitions, packed=%d", s.ntrans, packed);
        if (!tz) {
            refused++;
            continue;
        }
        kept++;
        for (k = 0; k < 40; k++) {
            int rc;
            l = s.at[fk_below(&r, (uint32_t)s.ntrans)] + (int64_t)fk_below(&r, 400000) - 200000;
            rc = cronk_tz_local(tz, l, &u, &ge);
            FK_CHECK(u + cronk_tz_offset(tz, u, NULL) == (rc == 2 ? ge : l), "local time %lld maps back (rc=%d, %d transitions)", (long long)l, rc, s.ntrans);
        }
        cronk_tz_unref(tz);
    }
    FK_CHECK(kept > N / 10 && refused > N / 20, "both outcomes reached: %lu kept %lu refused", kept, refused);
}

static int month_of(const char* m)
{
    static const char t[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char* p = strstr(t, m);
    return p ? (int)(p - t) / 3 + 1 : 0;
}

static unsigned long zd_zones, zd_points, zd_bad;

static int zdump_seen(const char* path)
{
    static uint64_t seen[1024];
    static int n;
    uint64_t h = 1469598103934665603ULL;
    int c, i;
    FILE* f = fopen(path, "rb");
    if (!f)
        return 1;
    while ((c = fgetc(f)) != EOF)
        h = (h ^ (uint64_t)c) * 1099511628211ULL;
    fclose(f);
    for (i = 0; i < n; i++)
        if (seen[i] == h)
            return 1;
    if (n < 1024)
        seen[n++] = h;
    return 0;
}

typedef struct {
    FILE* fp;
    cronk_tz_t* tz;
    char name[72];
} zjob_t;

static zjob_t zd_job[8];
static int zd_njob;

static void zdump_drain(void)
{
    char line[256], mon[4], wd[4];
    int d, h, mi, sec, y, i;
    for (i = 0; i < zd_njob; i++) {
        zjob_t* j = &zd_job[i];
        while (fgets(line, sizeof line, j->fp)) {
            const char* ut = strstr(line, " UT = ");
            const char* off = strstr(line, "gmtoff=");
            const char* p = strchr(line, ' ');
            if (!ut || !off || !p || sscanf(p, " %3s %3s %d %d:%d:%d %d", wd, mon, &d, &h, &mi, &sec, &y) != 7 || y < 1902 || y > 2099)
                continue;
            zd_points++;
            if (cronk_tz_offset(j->tz, utc(y, month_of(mon), d, h, mi, sec), NULL) != atoi(off + 7)) {
                if (zd_bad++ < 5)
                    printf("zdump differs: %s %s", j->name, line);
            }
        }
        pclose(j->fp);
        cronk_tz_unref(j->tz);
    }
    zd_njob = 0;
}

static void zdump_zone(const char* name, const char* path)
{
    char cmd[256], err[96];
    cronk_tz_t* tz = cronk_tz_load(name, strlen(name), err, sizeof err);
    FILE* fp;
    FK_CHECK(tz != NULL, "installed zone %s loads: %s", name, err);
    if (!tz)
        return;
    if (zdump_seen(path)) {
        cronk_tz_unref(tz);
        return;
    }
    snprintf(cmd, sizeof cmd, "zdump -v -c 1920,2060 %s 2>/dev/null", name);
    fp = popen(cmd, "r");
    if (!fp) {
        cronk_tz_unref(tz);
        return;
    }
    zd_zones++;
    zd_job[zd_njob].fp = fp;
    zd_job[zd_njob].tz = tz;
    snprintf(zd_job[zd_njob].name, sizeof zd_job[0].name, "%s", name);
    if (++zd_njob == 8)
        zdump_drain();
}

static void zdump_walk(const char* dir, const char* rel)
{
    char path[1024], sub[256], magic[4];
    DIR* d;
    struct dirent* e;
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    d = opendir(path);
    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        struct stat sb;
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "posix") || !strcmp(e->d_name, "right"))
            continue;
        if (snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", e->d_name) >= (int)sizeof sub)
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, sub);
        if (stat(path, &sb) != 0)
            continue;
        if (S_ISDIR(sb.st_mode)) {
            zdump_walk(dir, sub);
        } else if (S_ISREG(sb.st_mode) && strlen(sub) <= 64) {
            FILE* f = fopen(path, "rb");
            int tzif = f && fread(magic, 1, 4, f) == 4 && !memcmp(magic, "TZif", 4);
            if (f)
                fclose(f);
            if (tzif)
                zdump_zone(sub, path);
        }
    }
    closedir(d);
}

static void test_zdump(void)
{
    if (system("command -v zdump >/dev/null 2>&1") != 0 || access("/usr/share/zoneinfo/Europe/London", R_OK) != 0 || getenv("TZDIR")) {
        printf("SKIP test_zdump: needs zdump, /usr/share/zoneinfo and TZDIR unset\n");
        return;
    }
    zdump_walk("/usr/share/zoneinfo", "");
    zdump_drain();
    printf("test_zdump: %lu zones, %lu instants\n", zd_zones, zd_points);
    FK_CHECK(!zd_bad, "%lu instants differ from zdump", zd_bad);
    FK_CHECK(zd_zones > 100 && zd_points > 10000, "zdump produced data: %lu zones %lu instants", zd_zones, zd_points);
}

static cronk_tz_t* local_zone(const char* tzv, char* err, size_t cap)
{
    if (tzv)
        setenv("TZ", tzv, 1);
    else
        unsetenv("TZ");
    return cronk_tz_load("local", 5, err, cap);
}

static void local_is(const char* tzv, int64_t t, int32_t want)
{
    char err[96];
    cronk_tz_t* tz = local_zone(tzv, err, sizeof err);
    FK_CHECK(tz && cronk_tz_offset(tz, t, NULL) == want, "TZ=%s gives %d (%s)", tzv, want, tz ? "wrong offset" : err);
    cronk_tz_unref(tz);
}

static void local_refused(const char* tzv)
{
    char err[96];
    cronk_tz_t* tz = local_zone(tzv, err, sizeof err);
    FK_CHECK(tz == NULL && err[0], "TZ=%s is refused with a message", tzv);
    cronk_tz_unref(tz);
}

static void test_local(const char* dir)
{
    fk_rng_t r = fk_stream("local");
    char err[96], path[512], colon[520];
    const char* saved = getenv("TZ");
    char keep[256];
    cronk_tz_t* tz;
    tzspec_t s = spec0("XXX-3:30");
    uint8_t buf[2048];
    size_t n;
    FILE* f;
    int k, bad = 0;
    snprintf(keep, sizeof keep, "%s", saved ? saved : "");
    tz = local_zone(NULL, err, sizeof err);
    FK_CHECK(tz != NULL, "local with TZ unset loads: %s", err);
    tzset();
    for (k = 0; tz && k < 3000; k++) {
        time_t t = (time_t)fk_below(&r, 2100000000u);
        struct tm tm;
        if (localtime_r(&t, &tm))
            bad += cronk_tz_offset(tz, (int64_t)t, NULL) != (int32_t)tm.tm_gmtoff;
    }
    FK_CHECK(!bad, "local differs from localtime_r at %d instants", bad);
    {
        cronk_tz_t* again = local_zone(NULL, err, sizeof err);
        FK_CHECK(again == tz, "/etc/localtime is read once");
        cronk_tz_unref(again);
    }
    cronk_tz_unref(tz);
    FK_CHECK(cronk_tz_load("/etc/localtime", 14, err, sizeof err) == NULL && cronk_tz_cached("/etc/localtime", 14) == NULL, "a path is never a zone name, cached or not");
    local_refused("local");
    local_refused(":local");
    local_refused("Nope/Nowhere");
    local_refused("/nonexistent/zone");
    local_is("", 1720000000, 0);
    local_is(":", 1720000000, 0);
    local_is("EST5EDT,0/0,J365/25", 1700000000, -14400);
    local_is("JST-9", 1700000000, 32400);
    snprintf(path, sizeof path, "%s/custom", dir);
    snprintf(colon, sizeof colon, ":%s", path);
    n = tz_build(&s, buf);
    f = fopen(path, "wb");
    FK_CHECK(f && fwrite(buf, 1, n, f) == n, "write zone file");
    if (f)
        fclose(f);
    local_is(path, 1700000000, 12600);
    local_is(colon, 1700000000, 12600);
    unlink(path);
    if (access("/usr/share/zoneinfo/Asia/Kolkata", R_OK) == 0) {
        local_is("Asia/Kolkata", 1700000000, 19800);
        local_is(":Asia/Kolkata", 1700000000, 19800);
        local_is("/usr/share/zoneinfo/Asia/Kolkata", 1700000000, 19800);
    }
    if (saved)
        setenv("TZ", keep, 1);
    else
        unsetenv("TZ");
}

static void test_fifo(const char* dir)
{
    char path[512], err[96], far[600];
    cronk_tz_t* tz;
    snprintf(path, sizeof path, "%s/FifoZone", dir);
    if (mkfifo(path, 0600) != 0) {
        printf("SKIP test_fifo: mkfifo failed\n");
        return;
    }
    alarm(20);
    tz = cronk_tz_load_in(dir, "FifoZone", 8, err, sizeof err);
    alarm(0);
    FK_CHECK(tz == NULL && !strcmp(err, "unknown time zone"), "a FIFO is not a zone and does not block: %s", err);
    unlink(path);
    memset(far, 'a', sizeof far - 1);
    far[sizeof far - 1] = 0;
    tz = cronk_tz_load_in(far, "FifoZone", 8, err, sizeof err);
    FK_CHECK(tz == NULL, "an over-long TZDIR is skipped");
}

static void test_cached(void)
{
    char err[96];
    cronk_tz_t *a, *b;
    if (access("/usr/share/zoneinfo/Pacific/Chatham", R_OK) != 0)
        return;
    FK_CHECK(cronk_tz_cached("Pacific/Chatham", 15) == NULL, "not cached before load");
    a = cronk_tz_load("Pacific/Chatham", 15, err, sizeof err);
    b = cronk_tz_cached("Pacific/Chatham", 15);
    FK_CHECK(a && a == b, "cached returns the loaded zone");
    FK_CHECK(!cronk_tz_cached("Pacific/Chatham\0x", 17) && !cronk_tz_cached("../Pacific/Chatham", 18) && !cronk_tz_cached(NULL, 0), "cached refuses bad names");
    cronk_tz_unref(a);
    cronk_tz_unref(b);
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int main(void)
{
    char dir[256];
    char cwd[160] = "";
    const char* base = getenv("TMPDIR");
    fk_init("test_cronk_zones");
    if ((!base || *base != '/') && !getcwd(cwd, sizeof cwd))
        return 1;
    snprintf(dir, sizeof dir, "%s%s%s/cronk-zones-%ld", cwd, *cwd ? "/" : "", base && *base ? base : ".obj", (long)getpid());
    if (mkdir(dir, 0700) != 0) {
        printf("cannot create %s\n", dir);
        return 1;
    }
    if (fk_only("test_all_year")) {
        double t0 = now_s();
        test_all_year();
        printf("test_all_year %.2fs\n", now_s() - t0);
    }
    if (fk_only("test_spill"))
        test_spill();
    if (fk_only("test_footer_model")) {
        double t0 = now_s();
        test_footer_model();
        printf("test_footer_model %.2fs\n", now_s() - t0);
    }
    if (fk_only("test_rfc9636")) {
        double t0 = now_s();
        test_rfc9636();
        printf("test_rfc9636 %.2fs\n", now_s() - t0);
    }
    if (fk_only("test_last_transition_seam")) {
        double t0 = now_s();
        test_last_transition_seam();
        printf("test_last_transition_seam %.2fs\n", now_s() - t0);
    }
    if (fk_only("test_clusters"))
        test_clusters();
    if (fk_only("test_cached")) {
        double t0 = now_s();
        test_cached();
        printf("test_cached %.2fs\n", now_s() - t0);
    }
    if (fk_only("test_local")) {
        double t0 = now_s();
        test_local(dir);
        printf("test_local %.2fs\n", now_s() - t0);
    }
    if (fk_only("test_fifo")) {
        double t0 = now_s();
        test_fifo(dir);
        printf("test_fifo %.2fs\n", now_s() - t0);
    }
    if (fk_only("test_zdump")) {
        double t0 = now_s();
        test_zdump();
        printf("test_zdump %.2fs\n", now_s() - t0);
    }
    rmdir(dir);
    return fk_done("test_cronk_zones");
}
