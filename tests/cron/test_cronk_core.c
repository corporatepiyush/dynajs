/*
 * test_cronk_core.c -- src/core/cronk (dyna:cron kernels): expression parser, TZif/POSIX-TZ zone reader, next/prev fire search.
 * Oracles: a generator that writes the expression text and the allowed value sets side by side (so the parser is never its own
 * reference), a brute-force scan of UTC minutes/seconds with gmtime_r as the calendar, and DST vectors from the tz database
 * (US 2024-03-10 07:00Z and 2024-11-03 06:00Z, EU 2024-03-31 01:00Z, Lord_Howe half-hour DST, Apia 2011-12-30 skipped day).
 * Semantics under test: a matching local time fires once (first occurrence in a repeated hour); matching local times inside a
 * skipped interval fire once at the first instant after it. Forced allocation failure: every malloc/calloc of zone loading fails in turn.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../lib/dyn-fuzzkit.h"
#include "dyn-cronk.h"

#undef malloc
#undef calloc

static int g_fail_at, g_count;

void* cron_t_malloc(size_t n)
{
    if (g_fail_at && ++g_count == g_fail_at)
        return NULL;
    return malloc(n);
}

void* cron_t_calloc(size_t a, size_t b)
{
    if (g_fail_at && ++g_count == g_fail_at)
        return NULL;
    return calloc(a, b);
}

static int have_zones;

static cronk_tz_t* zone(const char* n)
{
    char err[96];
    return cronk_tz_load(n, strlen(n), err, sizeof err);
}

static int64_t T(int y, int mo, int d, int h, int mi, int s)
{
    return cronk_days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
}

static int parse_ok(const char* s, unsigned fl, cronk_t* c)
{
    char err[96];
    return cronk_parse(s, strlen(s), fl, c, err, sizeof err) == 0;
}

static int64_t nx(const char* expr, unsigned fl, const cronk_tz_t* tz, int64_t after)
{
    cronk_t c;
    if (!parse_ok(expr, fl, &c))
        return -1;
    return cronk_next(&c, tz, after);
}

static void test_parse(void)
{
    static const char* const good[] = {
        "* * * * *", "*/5 * * * *", "0 0 1 1 *", "0-59/15 0-23/2 1-31/3 1-12/5 0-6", "1,2,3 4,5 6 7 mon-fri", "0 0 * JAN,feb MON,tue",
        "  5   4 \t* * *  ", "0 0 29 2 *", "59 23 31 12 7", "0 0 * * 0-7", "*/1 */1 */1 */1 */1", "@hourly", "@DAILY", "@reboot",
        "@yearly", "@annually", "@monthly", "@weekly", "@midnight", "* * * * * *", "*/10 0 0 * * *", "0 30 9 * * MON-FRI" };
    static const char* const bad[] = {
        "", " ", "* * * *", "* * * * * * *", "60 * * * *", "* 24 * * *", "* * 0 * *", "* * 32 * *", "* * * 0 *", "* * * 13 *", "* * * * 8",
        "5-3 * * * *", "*/0 * * * *", "*/ * * * *", "1/5 * * * *", ", * * * *", "1,,2 * * * *", "1, * * * *", "a * * * *", "* * * FOO *",
        "* * * * MONDAY", "@foo", "@daily x", "@", "-1 * * * *", "1-2-3 * * * *", "* * L * *", "* * * * 5L", "* * * * 1#2", "* * 15W * *", "?? * * * *",
        "* * ? * *", "1 2 3 4 5 6 7", "\x01 * * * *", "99999 * * * *", "1x * * * *", "*/-1 * * * *", "1-* * * * *" };
    size_t i;
    cronk_t c;
    for (i = 0; i < sizeof good / sizeof good[0]; i++)
        FK_CHECK(parse_ok(good[i], 0, &c), "should parse: %s", good[i]);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        FK_CHECK(!parse_ok(bad[i], 0, &c), "should fail: %s", bad[i]);
    FK_CHECK(!parse_ok("* * * * *", CRONK_F6, &c), "F6 refuses 5 fields");
    FK_CHECK(!parse_ok("* * * * * *", CRONK_F5, &c), "F5 refuses 6 fields");
    FK_CHECK(parse_ok("* * * * *", CRONK_F5, &c) && parse_ok("* * * * * *", CRONK_F6, &c), "F5/F6 accept their count");
    FK_CHECK(cronk_parse("* * * * *\0x", 11, 0, &c, NULL, 0) != 0, "NUL byte refused");
    FK_CHECK(cronk_parse(NULL, 0, 0, &c, NULL, 0) != 0, "NULL refused");
    {
        char big[CRONK_MAX_EXPR + 2];
        memset(big, ' ', sizeof big);
        memcpy(big, "* * * * *", 9);
        FK_CHECK(cronk_parse(big, CRONK_MAX_EXPR, 0, &c, NULL, 0) == 0, "max length accepted");
        FK_CHECK(cronk_parse(big, CRONK_MAX_EXPR + 1, 0, &c, NULL, 0) != 0, "max+1 refused");
    }
    FK_CHECK(parse_ok("* * L * *", CRONK_EXT, &c) && parse_ok("* * L-3 * *", CRONK_EXT, &c) && parse_ok("* * LW * *", CRONK_EXT, &c), "ext L forms");
    FK_CHECK(parse_ok("* * 15W * *", CRONK_EXT, &c) && parse_ok("* * * * 5L", CRONK_EXT, &c) && parse_ok("* * * * FRI#2", CRONK_EXT, &c), "ext W L # forms");
    FK_CHECK(parse_ok("* * * * FRIL", CRONK_EXT, &c) && parse_ok("* * ? * mon", CRONK_EXT, &c) && parse_ok("5/15 * * * *", CRONK_EXT, &c), "ext FRIL ? a/n");
    FK_CHECK(!parse_ok("* * L-0 * *", CRONK_EXT, &c) && !parse_ok("* * * * 5#6", CRONK_EXT, &c) && !parse_ok("* * * * 5#0", CRONK_EXT, &c) && !parse_ok("* * 0W * *", CRONK_EXT, &c) && !parse_ok("* * * * L", CRONK_EXT, &c), "ext range errors");
}

static void test_utc_vectors(void)
{
    FK_CHECK(nx("* * * * *", 0, NULL, 0) == 60, "every minute from epoch");
    FK_CHECK(nx("*/15 * * * *", 0, NULL, T(2024, 1, 1, 0, 14, 59)) == T(2024, 1, 1, 0, 15, 0), "quarter");
    FK_CHECK(nx("0 0 29 2 *", 0, NULL, T(2024, 3, 1, 0, 0, 0)) == T(2028, 2, 29, 0, 0, 0), "leap day");
    FK_CHECK(nx("0 0 29 2 *", 0, NULL, T(2096, 3, 1, 0, 0, 0)) == T(2104, 2, 29, 0, 0, 0), "leap day skips 2100");
    FK_CHECK(nx("0 0 31 * *", 0, NULL, T(2024, 4, 1, 0, 0, 0)) == T(2024, 5, 31, 0, 0, 0), "day 31 skips April");
    FK_CHECK(nx("0 0 30 2 *", 0, NULL, 0) == CRONK_NONE, "Feb 30 never fires");
    FK_CHECK(nx("@reboot", 0, NULL, 0) == CRONK_NONE, "reboot has no calendar fire");
    FK_CHECK(nx("0 12 * * 1", 0, NULL, T(2024, 1, 1, 12, 0, 0)) == T(2024, 1, 8, 12, 0, 0), "strictly after");
    FK_CHECK(nx("0 0 13 * 5", 0, NULL, T(2024, 9, 1, 0, 0, 0)) == T(2024, 9, 6, 0, 0, 0), "dom OR dow: Friday before the 13th");
    FK_CHECK(nx("0 0 13 * 5", CRONK_DAY_AND, NULL, T(2024, 1, 1, 0, 0, 0)) == T(2024, 9, 13, 0, 0, 0), "dom AND dow: Friday 13th");
    FK_CHECK(nx("0 0 */2 * 1", 0, NULL, T(2024, 1, 2, 0, 0, 0)) == T(2024, 1, 15, 0, 0, 0), "star-prefixed dom field counts as star (AND)");
    FK_CHECK(nx("30 4 1,15 * 5", 0, NULL, T(2024, 6, 1, 4, 30, 0)) == T(2024, 6, 7, 4, 30, 0), "list dom OR dow");
    FK_CHECK(nx("*/20 * * * * *", 0, NULL, T(2024, 1, 1, 0, 0, 40)) == T(2024, 1, 1, 0, 1, 0), "seconds rollover");
    FK_CHECK(nx("0 0 L * *", CRONK_EXT, NULL, T(2024, 2, 1, 0, 0, 0)) == T(2024, 2, 29, 0, 0, 0), "L leap February");
    FK_CHECK(nx("0 0 L-2 * *", CRONK_EXT, NULL, T(2024, 4, 1, 0, 0, 0)) == T(2024, 4, 28, 0, 0, 0), "L-2");
    FK_CHECK(nx("0 0 LW * *", CRONK_EXT, NULL, T(2024, 6, 1, 0, 0, 0)) == T(2024, 6, 28, 0, 0, 0), "LW June 2024 (30th is Sunday)");
    FK_CHECK(nx("0 0 15W * *", CRONK_EXT, NULL, T(2024, 6, 1, 0, 0, 0)) == T(2024, 6, 14, 0, 0, 0), "15W Saturday -> Friday");
    FK_CHECK(nx("0 0 1W * *", CRONK_EXT, NULL, T(2024, 6, 1, 0, 0, 0) - 1) == T(2024, 6, 3, 0, 0, 0), "1W Saturday -> Monday (no month crossing)");
    FK_CHECK(nx("0 0 30W * *", CRONK_EXT, NULL, T(2024, 6, 1, 0, 0, 0)) == T(2024, 6, 28, 0, 0, 0), "30W Sunday at month end -> Friday");
    FK_CHECK(nx("0 0 * * 5L", CRONK_EXT, NULL, T(2024, 6, 1, 0, 0, 0)) == T(2024, 6, 28, 0, 0, 0), "last Friday");
    FK_CHECK(nx("0 0 * * 5#2", CRONK_EXT, NULL, T(2024, 6, 1, 0, 0, 0)) == T(2024, 6, 14, 0, 0, 0), "second Friday");
    FK_CHECK(nx("0 0 * * 5#5", CRONK_EXT, NULL, T(2024, 6, 1, 0, 0, 0)) == T(2024, 8, 30, 0, 0, 0), "fifth Friday skips months without one");
    FK_CHECK(nx("5/20 * * * *", CRONK_EXT, NULL, 0) == 300, "a/n runs to the field maximum");
}

static void test_prev(void)
{
    cronk_t c;
    int64_t t = T(2024, 6, 15, 12, 34, 56);
    FK_CHECK(parse_ok("*/5 * * * *", 0, &c) && cronk_prev(&c, NULL, t) == T(2024, 6, 15, 12, 30, 0), "prev */5");
    FK_CHECK(cronk_prev(&c, NULL, T(2024, 6, 15, 12, 30, 0)) == T(2024, 6, 15, 12, 25, 0), "prev is strictly before");
    FK_CHECK(parse_ok("0 0 29 2 *", 0, &c) && cronk_prev(&c, NULL, T(2024, 2, 29, 0, 0, 0)) == T(2020, 2, 29, 0, 0, 0), "prev leap day");
    FK_CHECK(parse_ok("0 0 1 1 *", 0, &c) && cronk_prev(&c, NULL, T(2024, 1, 1, 0, 0, 1)) == T(2024, 1, 1, 0, 0, 0), "prev just after");
    FK_CHECK(parse_ok("@reboot", 0, &c) && cronk_prev(&c, NULL, 100) == CRONK_NONE, "prev reboot");
    FK_CHECK(parse_ok("* * * * *", 0, &c) && cronk_next(&c, NULL, CRONK_TIME_MAX + 1) == CRONK_NONE && cronk_prev(&c, NULL, -CRONK_TIME_MAX - 1) == CRONK_NONE, "out of range");
    FK_CHECK(cronk_matches(&c, NULL, 120) && !cronk_matches(&c, NULL, 121), "matches");
}

static int nth_sunday(int y, int m, int n)
{
    int d, seen = 0, last = 0;
    for (d = 1; d <= 31; d++) {
        time_t tt = (time_t)T(y, m, d, 12, 0, 0);
        struct tm tm;
        gmtime_r(&tt, &tm);
        if (tm.tm_mon != m - 1)
            break;
        if (tm.tm_wday == 0) {
            last = d;
            if (++seen == n)
                return d;
        }
    }
    return last;
}

static void test_tz_vectors(void)
{
    cronk_tz_t *ny, *lon, *syd, *lh, *apia, *kol, *kat;
    int isdst = 0;
    if (!have_zones)
        return;
    ny = zone("America/New_York");
    lon = zone("Europe/London");
    syd = zone("Australia/Sydney");
    lh = zone("Australia/Lord_Howe");
    apia = zone("Pacific/Apia");
    kol = zone("Asia/Kolkata");
    kat = zone("Asia/Kathmandu");
    FK_CHECK(ny && lon && syd && lh && apia && kol && kat, "zones load");
    if (!(ny && lon && syd && lh && apia && kol && kat))
        return;
    FK_CHECK(cronk_tz_offset(ny, T(2024, 3, 10, 6, 59, 59), &isdst) == -18000 && !isdst, "NY before spring forward");
    FK_CHECK(cronk_tz_offset(ny, T(2024, 3, 10, 7, 0, 0), &isdst) == -14400 && isdst, "NY after spring forward");
    FK_CHECK(cronk_tz_offset(ny, T(2024, 11, 3, 5, 59, 59), NULL) == -14400 && cronk_tz_offset(ny, T(2024, 11, 3, 6, 0, 0), NULL) == -18000, "NY fall back");
    FK_CHECK(cronk_tz_offset(ny, T(2093, 7, 1, 0, 0, 0), NULL) == -14400 && cronk_tz_offset(ny, T(2093, 1, 1, 0, 0, 0), NULL) == -18000, "NY far future via footer");
    {
        int s = nth_sunday(2093, 3, 2), e = nth_sunday(2093, 11, 1), ls = nth_sunday(2093, 3, 0), le = nth_sunday(2093, 10, 0);
        FK_CHECK(cronk_tz_offset(ny, T(2093, 3, s, 6, 59, 59), NULL) == -18000 && cronk_tz_offset(ny, T(2093, 3, s, 7, 0, 0), NULL) == -14400, "NY footer spring forward at 07:00Z");
        FK_CHECK(cronk_tz_offset(ny, T(2093, 11, e, 5, 59, 59), NULL) == -14400 && cronk_tz_offset(ny, T(2093, 11, e, 6, 0, 0), NULL) == -18000, "NY footer fall back at 06:00Z");
        FK_CHECK(cronk_tz_offset(lon, T(2093, 3, ls, 0, 59, 59), NULL) == 0 && cronk_tz_offset(lon, T(2093, 3, ls, 1, 0, 0), NULL) == 3600, "London footer spring forward at 01:00Z");
        FK_CHECK(cronk_tz_offset(lon, T(2093, 10, le, 0, 59, 59), NULL) == 3600 && cronk_tz_offset(lon, T(2093, 10, le, 1, 0, 0), NULL) == 0, "London footer fall back at 01:00Z");
    }
    FK_CHECK(cronk_tz_offset(ny, T(1800, 1, 1, 0, 0, 0), NULL) == -17762, "NY LMT before first transition");
    FK_CHECK(cronk_tz_offset(lon, T(2024, 3, 31, 1, 0, 0), NULL) == 3600 && cronk_tz_offset(lon, T(2024, 10, 27, 1, 0, 0), NULL) == 0, "London transitions");
    FK_CHECK(cronk_tz_offset(syd, T(2024, 10, 5, 15, 59, 59), NULL) == 36000 && cronk_tz_offset(syd, T(2024, 10, 5, 16, 0, 0), NULL) == 39600, "Sydney southern spring");
    FK_CHECK(cronk_tz_offset(lh, T(2024, 1, 1, 0, 0, 0), NULL) == 39600 && cronk_tz_offset(lh, T(2024, 7, 1, 0, 0, 0), NULL) == 37800, "Lord Howe 30 minute DST");
    FK_CHECK(cronk_tz_offset(kol, T(2024, 7, 1, 0, 0, 0), NULL) == 19800 && cronk_tz_offset(kat, T(2024, 7, 1, 0, 0, 0), NULL) == 20700, "fixed half and 45 minute zones");
    {
        int64_t t0 = T(2024, 3, 10, 2, 30, 0) - 0, u = 0, ge = 0;
        FK_CHECK(cronk_tz_local(ny, t0, &u, &ge) == 2 && u == T(2024, 3, 10, 7, 0, 0) && ge == T(2024, 3, 10, 3, 0, 0), "NY 02:30 is in the gap");
        FK_CHECK(cronk_tz_local(ny, T(2024, 11, 3, 1, 30, 0), &u, &ge) == 1 && u == T(2024, 11, 3, 5, 30, 0), "NY 01:30 repeats, first occurrence");
        FK_CHECK(cronk_tz_local(ny, T(2024, 6, 1, 12, 0, 0), &u, &ge) == 0 && u == T(2024, 6, 1, 16, 0, 0), "NY plain");
    }
    FK_CHECK(nx("30 2 * * *", 0, ny, T(2024, 3, 9, 8, 0, 0)) == T(2024, 3, 10, 7, 0, 0), "NY 02:30 on 2024-03-10 runs at 03:00 EDT");
    FK_CHECK(nx("30 2 * * *", 0, ny, T(2024, 3, 10, 7, 0, 0)) == T(2024, 3, 11, 6, 30, 0), "and only once");
    FK_CHECK(nx("0 3 * * *", 0, ny, T(2024, 3, 9, 8, 0, 0)) == T(2024, 3, 10, 7, 0, 0) && nx("0 3 * * *", 0, ny, T(2024, 3, 10, 7, 0, 0)) == T(2024, 3, 11, 7, 0, 0), "gap job and 03:00 job coalesce");
    FK_CHECK(nx("*/15 2 * * *", 0, ny, T(2024, 3, 9, 8, 0, 0)) == T(2024, 3, 10, 7, 0, 0) && nx("*/15 2 * * *", 0, ny, T(2024, 3, 10, 7, 0, 0)) == T(2024, 3, 11, 6, 0, 0), "four skipped quarter hours fire once");
    FK_CHECK(nx("30 1 * * *", 0, ny, T(2024, 11, 2, 12, 0, 0)) == T(2024, 11, 3, 5, 30, 0) && nx("30 1 * * *", 0, ny, T(2024, 11, 3, 5, 30, 0)) == T(2024, 11, 4, 6, 30, 0), "repeated 01:30 fires once (first)");
    FK_CHECK(nx("30 1 * * *", 0, ny, T(2024, 11, 3, 6, 10, 0)) == T(2024, 11, 4, 6, 30, 0), "inside the second pass the repeated time does not fire");
    FK_CHECK(nx("0 * * * *", 0, ny, T(2024, 11, 3, 5, 0, 0)) == T(2024, 11, 3, 7, 0, 0), "hourly: second-pass 01:00 does not fire, next is 02:00 EST");
    FK_CHECK(nx("0 * * * *", 0, ny, T(2024, 11, 3, 3, 30, 0)) == T(2024, 11, 3, 4, 0, 0) && nx("0 * * * *", 0, ny, T(2024, 11, 3, 4, 0, 0)) == T(2024, 11, 3, 5, 0, 0), "hourly before the overlap");
    FK_CHECK(nx("0 0 * * *", 0, ny, T(2024, 11, 3, 4, 0, 0)) == T(2024, 11, 4, 5, 0, 0), "midnight after fall back uses EST");
    {
        cronk_t c;
        FK_CHECK(parse_ok("30 2 * * *", 0, &c) && cronk_prev(&c, ny, T(2024, 3, 10, 7, 0, 1)) == T(2024, 3, 10, 7, 0, 0) && cronk_prev(&c, ny, T(2024, 3, 10, 7, 0, 0)) == T(2024, 3, 9, 7, 30, 0), "prev around the gap");
        FK_CHECK(parse_ok("30 1 * * *", 0, &c) && cronk_prev(&c, ny, T(2024, 11, 3, 6, 40, 0)) == T(2024, 11, 3, 5, 30, 0), "prev in the second pass");
        FK_CHECK(parse_ok("50 1 * * *", 0, &c) && cronk_prev(&c, ny, T(2024, 11, 3, 6, 10, 0)) == T(2024, 11, 3, 5, 50, 0), "prev in the second pass sees the whole first pass");
        FK_CHECK(parse_ok("0 * * * *", 0, &c) && cronk_prev(&c, ny, T(2024, 11, 3, 7, 0, 0)) == T(2024, 11, 3, 5, 0, 0), "prev hourly across overlap");
        FK_CHECK(parse_ok("0 3 * * *", 0, &c) && cronk_matches(&c, ny, T(2024, 3, 10, 7, 0, 0)) && !cronk_matches(&c, ny, T(2024, 3, 10, 6, 0, 0)), "matches at the gap end");
        FK_CHECK(parse_ok("30 1 * * *", 0, &c) && cronk_next(&c, lon, T(2024, 3, 30, 12, 0, 0)) == T(2024, 3, 31, 1, 0, 0), "London 01:30 skipped on 2024-03-31 runs at 02:00 BST (01:00Z)");
        FK_CHECK(parse_ok("30 1 * * *", 0, &c) && cronk_next(&c, lon, T(2024, 10, 26, 12, 0, 0)) == T(2024, 10, 27, 0, 30, 0), "London 01:30 repeats on 2024-10-27: first (BST)");
        FK_CHECK(parse_ok("15 2 * * *", 0, &c) && cronk_next(&c, lh, T(2024, 10, 5, 12, 0, 0)) == T(2024, 10, 5, 15, 30, 0), "Lord Howe 02:15 skipped on 2024-10-06 runs at the 30 minute gap end");
        FK_CHECK(parse_ok("45 2 * * *", 0, &c) && cronk_next(&c, lh, T(2024, 10, 5, 12, 0, 0)) == T(2024, 10, 5, 15, 45, 0), "Lord Howe 02:45 exists");
        FK_CHECK(parse_ok("0 12 30 12 *", 0, &c) && cronk_next(&c, apia, T(2011, 12, 1, 0, 0, 0)) == T(2011, 12, 30, 10, 0, 0), "Apia skipped 2011-12-30: the job runs at the first valid instant");
        FK_CHECK(parse_ok("0 12 31 12 *", 0, &c) && cronk_next(&c, apia, T(2011, 12, 1, 0, 0, 0)) == T(2011, 12, 30, 22, 0, 0), "Apia 2011-12-31 12:00 is UTC+14");
        FK_CHECK(parse_ok("0 9 * * *", 0, &c) && cronk_next(&c, kol, T(2024, 6, 1, 0, 0, 0)) == T(2024, 6, 1, 3, 30, 0), "Kolkata 09:00");
    }
    cronk_tz_unref(ny);
    cronk_tz_unref(lon);
    cronk_tz_unref(syd);
    cronk_tz_unref(lh);
    cronk_tz_unref(apia);
    cronk_tz_unref(kol);
    cronk_tz_unref(kat);
}

static void test_posix(void)
{
    static const struct {
        const char* s;
        int64_t t;
        int32_t off;
    } v[] = {
        { "EST5EDT,M3.2.0,M11.1.0", 1710054000, -14400 },
        { "EST5EDT,M3.2.0,M11.1.0", 1710053999, -18000 },
        { "EST5EDT", 1720000000, -14400 },
        { "<+0530>-5:30", 0, 19800 },
        { "UTC0", 0, 0 },
        { "AEST-10AEDT,M10.1.0,M4.1.0/3", 1704067200, 39600 },
        { "AEST-10AEDT,M10.1.0,M4.1.0/3", 1719792000, 36000 },
        { "<-03>3<-02>,M3.5.0/-2,M10.5.0/-1", 1711846799, -10800 },
        { "<-03>3<-02>,M3.5.0/-2,M10.5.0/-1", 1711846800, -7200 },
        { "IST-1GMT0,M10.5.0,M3.5.0/1", 1720000000, 3600 },
        { "IST-1GMT0,M10.5.0,M3.5.0/1", 1704067200, 0 },
        { "CET-1CEST,M3.5.0,M10.5.0/3", 1720000000, 7200 },
        { "EST5EDT,J60/2,300", 1720000000, -14400 },
        { "XXX3YYY,0/0,365/-24", 1720000000, 0 },
    };
    size_t i;
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        cronk_tz_t* tz = cronk_tz_from_posix(v[i].s, strlen(v[i].s));
        if (strncmp(v[i].s, "XXX", 3) == 0) {
            if (tz)
                cronk_tz_unref(tz);
            continue;
        }
        FK_CHECK(tz != NULL, "posix parses: %s", v[i].s);
        if (tz) {
            int32_t o = cronk_tz_offset(tz, v[i].t, NULL);
            FK_CHECK(o == v[i].off, "posix %s at %lld: %d want %d", v[i].s, (long long)v[i].t, o, v[i].off);
            cronk_tz_unref(tz);
        }
    }
    {
        static const char* const bad[] = { "", "E5", "EST", "EST5EDT,M13.1.0,M11.1.0", "EST5EDT,M3.6.0,M11.1.0", "EST5EDT,M3.2.7,M11.1.0", "EST5EDT,M3.2.0", "EST5EDT,M3.2.0,M11.1.0,x",
            "EST25", "EST5:60", "<EST5", "EST5EDT,J0,J1", "EST5EDT,J366,J1", "EST5EDT,M3.2.0/200,M11.1.0", "EST5EDT,M3.2.0/1,M3.2.0/2", "EST5EDT,J1/1,J1/2", "EST5EDT,0/1,0/2" };
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            cronk_tz_t* tz = cronk_tz_from_posix(bad[i], strlen(bad[i]));
            FK_CHECK(tz == NULL, "posix should fail: %s", bad[i]);
            cronk_tz_unref(tz);
        }
    }
}

static void test_names(void)
{
    static const char* const bad[] = { "", "/etc/passwd", "../x", "a/../b", "a//b", "a/", "..", ".", "a/./b", "Europe/Lon\x01", "A B", "UTC\0x", "Nope/Nowhere" };
    static const char* const fixed[] = { "UTC", "utc", "Z", "+05:30", "-0800", "+01", "-23:59" };
    static const int32_t fo[] = { 0, 0, 0, 19800, -28800, 3600, -86340 };
    size_t i;
    char err[96];
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        size_t n = strlen(bad[i]);
        cronk_tz_t* tz;
        if (i == 11)
            n = 5;
        tz = cronk_tz_load(bad[i], n, err, sizeof err);
        FK_CHECK(tz == NULL && err[0], "zone name refused: %s", bad[i]);
        cronk_tz_unref(tz);
    }
    for (i = 0; i < sizeof fixed / sizeof fixed[0]; i++) {
        cronk_tz_t* tz = cronk_tz_load(fixed[i], strlen(fixed[i]), err, sizeof err);
        FK_CHECK(tz && cronk_tz_offset(tz, 1700000000, NULL) == fo[i], "fixed zone %s", fixed[i]);
        cronk_tz_unref(tz);
    }
    {
        static const char* const badfix[] = { "+24:00", "+05:60", "+5", "+123", "+05:3", "+05:300", "-" };
        for (i = 0; i < sizeof badfix / sizeof badfix[0]; i++) {
            cronk_tz_t* tz = cronk_tz_load(badfix[i], strlen(badfix[i]), err, sizeof err);
            FK_CHECK(tz == NULL, "bad fixed zone %s", badfix[i]);
            cronk_tz_unref(tz);
        }
    }
}

typedef struct {
    char sec[60], min[60], hour[24], dom[32], mon[13], dow[7];
    int domstar, dowstar, hasSec;
    char text[256];
} ref_t;

static const char* const MN[] = { "", "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
static const char* const DN[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };

static size_t cat(char* out, size_t cap, size_t o, const char* s)
{
    size_t n = strlen(s);
    if (o + n + 1 > cap)
        n = cap > o + 1 ? cap - o - 1 : 0;
    memcpy(out + o, s, n);
    out[o + n] = 0;
    return o + n;
}

static void gen_field(fk_rng_t* r, char* set, int lo, int hi, int kind, char* out, size_t cap, int* star)
{
    int nitems = 1 + (int)fk_below(r, 3), i;
    size_t o = 0;
    *star = 0;
    for (i = 0; i < nitems; i++) {
        int form = (int)fk_below(r, 6), a = lo + (int)fk_below(r, (uint32_t)(hi - lo + 1)), b = lo + (int)fk_below(r, (uint32_t)(hi - lo + 1)), st = 1 + (int)fk_below(r, 7), v;
        char piece[48];
        if (a > b) {
            int t = a;
            a = b;
            b = t;
        }
        if (i > 0 && form < 2)
            form = 2;
        if (form == 0 && i == 0) {
            snprintf(piece, sizeof piece, "*");
            for (v = lo; v <= hi; v++)
                set[v % (kind == 5 ? 7 : 100)] = 1;
            *star = 1;
        } else if (form == 1 && i == 0) {
            snprintf(piece, sizeof piece, "*/%d", st);
            for (v = lo; v <= hi; v += st)
                set[v % (kind == 5 ? 7 : 100)] = 1;
            *star = 1;
        } else if (form == 2 || form == 5) {
            if (kind == 4 && fk_chance(r, 50))
                snprintf(piece, sizeof piece, "%s", MN[a]);
            else if (kind == 5 && a < 7 && fk_chance(r, 50))
                snprintf(piece, sizeof piece, "%s", DN[a]);
            else
                snprintf(piece, sizeof piece, "%d", a);
            set[a % (kind == 5 ? 7 : 100)] = 1;
        } else if (form == 3) {
            snprintf(piece, sizeof piece, "%d-%d", a, b);
            for (v = a; v <= b; v++)
                set[v % (kind == 5 ? 7 : 100)] = 1;
        } else {
            snprintf(piece, sizeof piece, "%d-%d/%d", a, b, st);
            for (v = a; v <= b; v += st)
                set[v % (kind == 5 ? 7 : 100)] = 1;
        }
        o = cat(out, cap, o, i ? "," : "");
        o = cat(out, cap, o, piece);
    }
}

static void gen_ref(fk_rng_t* r, ref_t* g, int allow_sec)
{
    char f[6][96];
    int st[6], k = 0;
    size_t o = 0;
    memset(g, 0, sizeof *g);
    g->hasSec = allow_sec && fk_chance(r, 25);
    if (g->hasSec) {
        gen_field(r, g->sec, 0, 59, 0, f[k], sizeof f[k], &st[k]);
        k++;
    } else
        g->sec[0] = 1;
    gen_field(r, g->min, 0, 59, 1, f[k], sizeof f[k], &st[k]);
    k++;
    gen_field(r, g->hour, 0, 23, 2, f[k], sizeof f[k], &st[k]);
    k++;
    gen_field(r, g->dom, 1, 31, 3, f[k], sizeof f[k], &g->domstar);
    k++;
    gen_field(r, g->mon, 1, 12, 4, f[k], sizeof f[k], &st[k]);
    k++;
    gen_field(r, g->dow, 0, 7, 5, f[k], sizeof f[k], &g->dowstar);
    k++;
    if (fk_chance(r, 40)) {
        int pick = (int)fk_below(r, 60);
        memset(g->min, 0, sizeof g->min);
        g->min[pick] = 1;
        snprintf(f[g->hasSec], sizeof f[0], "%d", pick);
    }
    {
        int i;
        for (i = 0; i < k; i++)
        {
            o = cat(g->text, sizeof g->text, o, i ? " " : "");
            o = cat(g->text, sizeof g->text, o, f[i]);
        }
    }
}

static int ref_local_match(const ref_t* g, int64_t L)
{
    time_t tt = (time_t)L;
    struct tm tm;
    int dm, wm;
    gmtime_r(&tt, &tm);
    if (!g->sec[tm.tm_sec] || !g->min[tm.tm_min] || !g->hour[tm.tm_hour] || !g->mon[tm.tm_mon + 1])
        return 0;
    dm = g->dom[tm.tm_mday];
    wm = g->dow[tm.tm_wday];
    return (g->domstar || g->dowstar) ? (dm && wm) : (dm || wm);
}

static int ref_first_occurrence(const cronk_tz_t* tz, int64_t u)
{
    int64_t L = u + cronk_tz_offset(tz, u, NULL);
    int k;
    for (k = -1; k <= 1; k++) {
        int32_t o = cronk_tz_offset(tz, u + k * 86400, NULL);
        int64_t c = L - o;
        if (c < u && cronk_tz_offset(tz, c, NULL) == o)
            return 0;
    }
    return 1;
}

static int ref_fires(const ref_t* g, const cronk_tz_t* tz, int64_t u, int step)
{
    int32_t oa = cronk_tz_offset(tz, u, NULL), ob = cronk_tz_offset(tz, u - 1, NULL);
    if (ref_local_match(g, u + oa) && ref_first_occurrence(tz, u))
        return 1;
    if (oa > ob) {
        int64_t L;
        int64_t hi = u + oa;
        for (L = u + ob; L < hi; L += step)
            if (ref_local_match(g, L))
                return 1;
    }
    return 0;
}

static int64_t ref_next(const ref_t* g, const cronk_tz_t* tz, int64_t after, int64_t span)
{
    int step = g->hasSec ? 1 : 60;
    int64_t u = after + 1, lim = after + span;
    if (step == 60)
        u = (after / 60 + 1) * 60;
    for (; u <= lim; u += step)
        if (ref_fires(g, tz, u, step))
            return u;
    return CRONK_NONE;
}

static void test_differential(void)
{
    static const char* const zn[] = { "America/New_York", "Europe/London", "Australia/Lord_Howe", "Australia/Sydney", "Asia/Kolkata", "America/Sao_Paulo", "Pacific/Auckland" };
    int64_t trans[7];
    fk_rng_t r = fk_stream("differential");
    unsigned long n, N = fk_iters(400);
    cronk_tz_t* zs[7] = { 0 };
    int zi, bad = 0;
    trans[0] = T(2024, 11, 3, 6, 0, 0);
    trans[1] = T(2024, 10, 27, 1, 0, 0);
    trans[2] = T(2025, 4, 5, 15, 0, 0);
    trans[3] = T(2024, 10, 5, 16, 0, 0);
    trans[4] = T(2024, 6, 1, 0, 0, 0);
    trans[5] = T(2018, 11, 4, 3, 0, 0);
    trans[6] = T(2024, 9, 28, 14, 0, 0);
    for (zi = 0; zi < 7; zi++)
        zs[zi] = have_zones ? zone(zn[zi]) : NULL;
    for (n = 0; n < N && bad < 5; n++) {
        ref_t g;
        cronk_t c;
        const cronk_tz_t* tz = NULL;
        int64_t after, span, got, want;
        char err[96];
        gen_ref(&r, &g, 1);
        if (cronk_parse(g.text, strlen(g.text), 0, &c, err, sizeof err) != 0) {
            FK_CHECK(0, "generated expression refused: '%s': %s", g.text, err);
            bad++;
            continue;
        }
        if (have_zones && fk_chance(&r, 60)) {
            zi = (int)fk_below(&r, 7);
            tz = zs[zi];
            after = trans[zi] - 86400 * 2 + (int64_t)fk_below(&r, 86400 * 3) / 60 * 60;
            span = 86400 * 6;
        } else {
            after = T(1990, 1, 1, 0, 0, 0) + (int64_t)fk_below(&r, 1u << 30) * 8;
            span = 86400LL * (g.hasSec ? 3 : 800);
        }
        if (g.hasSec && tz)
            span = 86400 * 2;
        got = cronk_next(&c, tz, after);
        want = ref_next(&g, tz, after, span);
        if (want != CRONK_NONE) {
            FK_CHECK(got == want, "next('%s', tz=%s, after=%lld) got %lld want %lld", g.text, cronk_tz_name(tz), (long long)after, (long long)got, (long long)want);
            if (got != want)
                bad++;
        } else {
            FK_CHECK(got == CRONK_NONE || got > after + span, "next('%s') returned %lld inside an empty reference window", g.text, (long long)got);
        }
        if (got != CRONK_NONE) {
            int64_t p = cronk_prev(&c, tz, got + 1);
            int64_t q = cronk_prev(&c, tz, got);
            FK_CHECK(p == got, "prev(next+1) '%s' tz=%s got %lld want %lld", g.text, cronk_tz_name(tz), (long long)p, (long long)got);
            FK_CHECK(q == CRONK_NONE || q < got, "prev(next) not before");
            if (q != CRONK_NONE)
                FK_CHECK(cronk_next(&c, tz, q) == got, "next(prev(x)) == x '%s' tz=%s", g.text, cronk_tz_name(tz));
            FK_CHECK(cronk_matches(&c, tz, got), "matches(next)");
        }
    }
    for (zi = 0; zi < 7; zi++)
        cronk_tz_unref(zs[zi]);
}

static void test_scaling(void)
{
    cronk_t c;
    int64_t t = T(2000, 1, 1, 0, 0, 0), start = t;
    int i;
    FK_CHECK(parse_ok("0 0 * * 1", 0, &c), "parse weekly");
    for (i = 0; i < 1000000; i++) {
        int64_t n = cronk_next(&c, NULL, t);
        if (n == CRONK_NONE || n <= t || (n - start) % 604800 != (T(2000, 1, 3, 0, 0, 0) - start) % 604800) {
            FK_CHECK(0, "1M iteration step %d: %lld", i, (long long)n);
            break;
        }
        t = n;
    }
    FK_CHECK(t == T(2000, 1, 3, 0, 0, 0) + 999999LL * 604800, "1M iterations land on the 1000000th Monday");
}

static void test_tz_fuzz(void)
{
    static const char* const files[] = { "America/New_York", "Europe/London", "Australia/Lord_Howe", "Asia/Tokyo" };
    fk_rng_t r = fk_stream("tzfuzz");
    unsigned long i, N = fk_iters(3000);
    size_t f;
    if (!have_zones)
        return;
    for (f = 0; f < sizeof files / sizeof files[0]; f++) {
        char path[256];
        FILE* fp;
        uint8_t* buf = (uint8_t*)malloc(1 << 16);
        if (!buf)
            continue;
        size_t n;
        snprintf(path, sizeof path, "/usr/share/zoneinfo/%s", files[f]);
        fp = fopen(path, "rb");
        if (!fp) {
            free(buf);
            continue;
        }
        n = fread(buf, 1, 1 << 16, fp);
        fclose(fp);
        for (i = 0; i < N; i++) {
            uint8_t* m = (uint8_t*)malloc(n + 8);
            cronk_tz_t* tz = NULL;
            size_t len = n;
            if (!m)
                break;
            memcpy(m, buf, n);
            fk_mutate(&r, m, n, 1 + fk_below(&r, 6));
            if (fk_chance(&r, 30))
                len = fk_below(&r, (uint32_t)n + 1);
            if (cronk_tz_parse_file(m, len, &tz) == 0 && tz) {
                int64_t t = (int64_t)fk_below(&r, 1u << 31) * 4 - (1LL << 32), u = 0, ge = 0, nt = 0;
                int32_t oa = 0;
                (void)cronk_tz_offset(tz, t, NULL);
                FK_CHECK((unsigned)cronk_tz_local(tz, t, &u, &ge) <= 2, "mutated file: local result in range");
                FK_CHECK((unsigned)cronk_tz_next_transition(tz, t, &nt, &oa) <= 1, "mutated file: transition result in range");
                cronk_tz_unref(tz);
            }
            free(m);
        }
        free(buf);
    }
}

static void test_oom(void)
{
    int k, ok = 0, failed = 0;
    FILE* fp = fopen("/usr/share/zoneinfo/America/New_York", "rb");
    uint8_t buf[8192];
    size_t n;
    cronk_tz_t* tz;
    if (!fp)
        return;
    n = fread(buf, 1, sizeof buf, fp);
    fclose(fp);
    for (k = 1; k < 40; k++) {
        int rc;
        tz = NULL;
        g_count = 0;
        g_fail_at = k;
        rc = cronk_tz_parse_file(buf, n, &tz);
        g_fail_at = 0;
        if (rc == 0) {
            FK_CHECK(tz != NULL, "success returns a zone");
            cronk_tz_unref(tz);
            ok++;
        } else {
            FK_CHECK(rc == -2 && tz == NULL, "alloc failure at %d returns -2 and no zone (rc=%d)", k, rc);
            failed++;
        }
        tz = NULL;
        g_count = 0;
        g_fail_at = k;
        tz = cronk_tz_from_posix("EST5EDT,M3.2.0,M11.1.0", 22);
        g_fail_at = 0;
        cronk_tz_unref(tz);
    }
    FK_CHECK(failed >= 4 && ok >= 1, "allocation failure sweep exercised failure (%d) and success (%d)", failed, ok);
    setenv("TZ", ":/usr/share/zoneinfo/Asia/Tokyo", 1);
    for (k = 0; k < 2; k++) {
        const char* name = k ? "local" : "Europe/Oslo";
        char err[96];
        int nth, refused = 0;
        tz = NULL;
        for (nth = 1; nth < 40 && !tz; nth++) {
            g_count = 0;
            g_fail_at = nth;
            tz = cronk_tz_load(name, strlen(name), err, sizeof err);
            g_fail_at = 0;
            if (!tz) {
                FK_CHECK(!strcmp(err, "out of memory"), "%s: allocation %d reports out of memory: %s", name, nth, err);
                refused++;
            }
        }
        FK_CHECK(tz != NULL && refused >= 5, "%s: every allocation failed once (%d), then it loaded", name, refused);
        cronk_tz_unref(tz);
    }
    unsetenv("TZ");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static size_t mkin(uint8_t* out, int mode, int flags, uint64_t seed, const char* text)
{
    size_t n = strlen(text), i;
    out[0] = (uint8_t)mode;
    out[1] = (uint8_t)flags;
    for (i = 0; i < 6; i++)
        out[2 + i] = (uint8_t)(seed >> (8 * (5 - i)));
    if (mode == 1 || mode == 2) {
        out[1] = (uint8_t)(seed >> 48);
        for (i = 0; i < 6; i++)
            out[2 + i] = (uint8_t)(seed >> (8 * (5 - i)));
    }
    memcpy(out + 8, text, n);
    return 8 + n;
}

static void test_fuzz_replay(void)
{
    static const char* const exprs[] = { "*/15 0-6 1,15 * 1-5", "30 2 * * *", "0 9 * JAN-MAR MON-FRI", "0 0 L-3 * 5#2", "*/7 * * * * *", "@weekly", "0 0 29 2 1", "59 23 31 12 7", "1-59/2 */3 10-20 2,4,6 0-6" };
    static const char* const posix[] = { "EST5EDT,M3.2.0,M11.1.0", "<-03>3<-02>,M3.5.0/-2,M10.5.0/-1", "AEST-10AEDT,M10.1.0,M4.1.0/3", "UTC0" };
    fk_rng_t r = fk_stream("fuzz_replay");
    unsigned long i, N = fk_iters(30000);
    uint8_t buf[256];
    for (i = 0; i < N; i++) {
        size_t n, k = fk_below(&r, 4);
        uint64_t sd = fk_next(&r);
        if (k < 3)
            n = mkin(buf, 0, (int)fk_below(&r, 16), sd, exprs[fk_below(&r, sizeof exprs / sizeof exprs[0])]);
        else
            n = mkin(buf, 1, 0, sd, posix[fk_below(&r, sizeof posix / sizeof posix[0])]);
        if (fk_chance(&r, 70))
            fk_mutate(&r, buf + 8, n - 8, 1 + fk_below(&r, 4));
        if (fk_chance(&r, 10))
            n = 8 + fk_below(&r, (uint32_t)(n - 7));
        (void)LLVMFuzzerTestOneInput(buf, n);
    }
    for (i = 0; i < N / 10; i++) {
        fk_bytes(&r, buf, sizeof buf);
        (void)LLVMFuzzerTestOneInput(buf, 1 + fk_below(&r, sizeof buf));
    }
}

int main(void)
{
    cronk_tz_t* probe;
    fk_init("test_cronk_core");
    probe = cronk_tz_load("America/New_York", 16, NULL, 0);
    have_zones = probe != NULL;
    cronk_tz_unref(probe);
    if (!have_zones)
        printf("no system zoneinfo: zone cases skipped\n");
    if (fk_only("test_parse")) {
        clock_t t0 = clock();
        test_parse();
        printf("test_parse %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_utc_vectors")) {
        clock_t t0 = clock();
        test_utc_vectors();
        printf("test_utc_vectors %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_prev")) {
        clock_t t0 = clock();
        test_prev();
        printf("test_prev %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_posix")) {
        clock_t t0 = clock();
        test_posix();
        printf("test_posix %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_names")) {
        clock_t t0 = clock();
        test_names();
        printf("test_names %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_tz_vectors")) {
        clock_t t0 = clock();
        test_tz_vectors();
        printf("test_tz_vectors %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_differential")) {
        clock_t t0 = clock();
        test_differential();
        printf("test_differential %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_scaling")) {
        clock_t t0 = clock();
        test_scaling();
        printf("test_scaling %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_tz_fuzz")) {
        clock_t t0 = clock();
        test_tz_fuzz();
        printf("test_tz_fuzz %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_fuzz_replay")) {
        clock_t t1 = clock();
        test_fuzz_replay();
        printf("test_fuzz_replay %.2fs\n", (double)(clock() - t1) / CLOCKS_PER_SEC);
    }
    if (fk_only("test_oom")) {
        clock_t t0 = clock();
        test_oom();
        printf("test_oom %.2fs\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    }
    return fk_done("test_cronk_core");
}
