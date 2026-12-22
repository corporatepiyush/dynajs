#include "cronk.h"

static int is_leap(int64_t y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

static int dim(int64_t y, int m)
{
    static const uint8_t t[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && is_leap(y) ? 29 : t[(unsigned)(m - 1) % 12];
}

static int64_t fdiv(int64_t a, int64_t b)
{
    int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

static int next_bit(uint64_t bits, int from, int max)
{
    int r;
    if (from > max)
        return -1;
    bits >>= from;
    if (!bits)
        return -1;
    r = from + __builtin_ctzll(bits);
    return r <= max ? r : -1;
}

static int prev_bit(uint64_t bits, int from, int min)
{
    int r;
    if (from < min)
        return -1;
    if (from < 63)
        bits &= ((uint64_t)1 << (from + 1)) - 1;
    if (!bits)
        return -1;
    r = 63 - __builtin_clzll(bits);
    return r >= min ? r : -1;
}

static int weekday(int64_t y, int m, int d)
{
    int64_t days = cronk_days_from_civil(y, m, d);
    return (int)(((days % 7) + 11) % 7);
}

static int nearest_weekday(int64_t y, int m, int n, int last)
{
    int wd;
    if (n > last)
        return 0;
    wd = weekday(y, m, n);
    if (wd == 6)
        return n > 1 ? n - 1 : n + 2;
    if (wd == 0)
        return n < last ? n + 1 : n - 2;
    return n;
}

static int day_ok(const cronk_t* c, int64_t y, int m, int d, int last)
{
    int wd = weekday(y, m, d), dm, wm, k;
    dm = (int)((c->dom >> d) & 1) || (int)((c->domL >> (last - d)) & 1);
    if (!dm && c->domLW) {
        int lw = last, lwd = weekday(y, m, last);
        if (lwd == 6)
            lw -= 1;
        else if (lwd == 0)
            lw -= 2;
        dm = d == lw;
    }
    if (!dm && c->domW) {
        uint64_t w = c->domW;
        while (w && !dm) {
            k = __builtin_ctzll(w);
            w &= w - 1;
            dm = nearest_weekday(y, m, k, last) == d;
        }
    }
    wm = (c->dow >> wd) & 1;
    if (!wm && ((c->dowLast >> wd) & 1) && d + 7 > last)
        wm = 1;
    if (!wm && ((c->dowNth[wd] >> ((d - 1) / 7 + 1)) & 1))
        wm = 1;
    if (c->dayAnd || c->domStar || c->dowStar)
        return dm && wm;
    return dm || wm;
}

static int next_day(const cronk_t* c, int64_t y, int m, int from)
{
    int last = dim(y, m), d;
    for (d = from < 1 ? 1 : from; d <= last; d++)
        if (day_ok(c, y, m, d, last))
            return d;
    return 0;
}

static int prev_day(const cronk_t* c, int64_t y, int m, int from)
{
    int last = dim(y, m), d;
    for (d = from > last ? last : from; d >= 1; d--)
        if (day_ok(c, y, m, d, last))
            return d;
    return 0;
}

static int64_t compose(int64_t y, int mo, int d, int h, int mi, int s)
{
    return cronk_days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
}

int64_t cronk_match_next(const cronk_t* c, int64_t S)
{
    int64_t days = fdiv(S, 86400), sod = S - days * 86400, y, ymax;
    int mo, d, h, mi, s;
    if (c->reboot)
        return CRONK_NONE;
    cronk_civil_from_days(days, &y, &mo, &d);
    h = (int)(sod / 3600);
    mi = (int)((sod % 3600) / 60);
    s = (int)(sod % 60);
    ymax = y + CRONK_YEARS_AHEAD;
    for (;;) {
        int m2, dd, hh, mm, ss;
        if (y > ymax)
            return CRONK_NONE;
        m2 = next_bit(c->mon, mo, 12);
        if (m2 < 0) {
            y++;
            mo = 1;
            d = 1;
            h = mi = s = 0;
            continue;
        }
        if (m2 != mo) {
            mo = m2;
            d = 1;
            h = mi = s = 0;
        }
        dd = next_day(c, y, mo, d);
        if (dd == 0) {
            if (++mo > 12) {
                mo = 1;
                y++;
            }
            d = 1;
            h = mi = s = 0;
            continue;
        }
        if (dd != d) {
            d = dd;
            h = mi = s = 0;
        }
        hh = next_bit(c->hour, h, 23);
        if (hh < 0) {
            d++;
            h = mi = s = 0;
            continue;
        }
        if (hh != h) {
            h = hh;
            mi = s = 0;
        }
        mm = next_bit(c->min, mi, 59);
        if (mm < 0) {
            mi = s = 0;
            if (++h > 23) {
                h = 0;
                d++;
            }
            continue;
        }
        if (mm != mi) {
            mi = mm;
            s = 0;
        }
        ss = next_bit(c->sec, s, 59);
        if (ss < 0) {
            s = 0;
            if (++mi > 59) {
                mi = 0;
                if (++h > 23) {
                    h = 0;
                    d++;
                }
            }
            continue;
        }
        return compose(y, mo, d, h, mi, ss);
    }
}

int64_t cronk_match_prev(const cronk_t* c, int64_t S)
{
    int64_t days = fdiv(S, 86400), sod = S - days * 86400, y, ymin;
    int mo, d, h, mi, s;
    if (c->reboot)
        return CRONK_NONE;
    cronk_civil_from_days(days, &y, &mo, &d);
    h = (int)(sod / 3600);
    mi = (int)((sod % 3600) / 60);
    s = (int)(sod % 60);
    ymin = y - CRONK_YEARS_AHEAD;
    for (;;) {
        int m2, dd, hh, mm, ss, last;
        if (y < ymin)
            return CRONK_NONE;
        m2 = prev_bit(c->mon, mo, 1);
        if (m2 < 0) {
            y--;
            mo = 12;
            d = 31;
            h = 23;
            mi = s = 59;
            continue;
        }
        if (m2 != mo) {
            mo = m2;
            d = 31;
            h = 23;
            mi = s = 59;
        }
        last = dim(y, mo);
        if (d > last) {
            d = last;
            h = 23;
            mi = s = 59;
        }
        dd = prev_day(c, y, mo, d);
        if (dd == 0) {
            if (--mo < 1) {
                mo = 12;
                y--;
            }
            d = 31;
            h = 23;
            mi = s = 59;
            continue;
        }
        if (dd != d) {
            d = dd;
            h = 23;
            mi = s = 59;
        }
        hh = prev_bit(c->hour, h, 0);
        if (hh < 0) {
            d--;
            h = 23;
            mi = s = 59;
            continue;
        }
        if (hh != h) {
            h = hh;
            mi = s = 59;
        }
        mm = prev_bit(c->min, mi, 0);
        if (mm < 0) {
            mi = s = 59;
            if (--h < 0) {
                h = 23;
                d--;
            }
            continue;
        }
        if (mm != mi) {
            mi = mm;
            s = 59;
        }
        ss = prev_bit(c->sec, s, 0);
        if (ss < 0) {
            s = 59;
            if (--mi < 0) {
                mi = 59;
                if (--h < 0) {
                    h = 23;
                    d--;
                }
            }
            continue;
        }
        return compose(y, mo, d, h, mi, ss);
    }
}

static int second_pass_end(const cronk_tz_t* tz, int64_t v, int64_t* end)
{
    int64_t loc = v + cronk_tz_offset(tz, v, NULL), u = 0, ge = 0, T;
    int32_t oa;
    if (cronk_tz_local(tz, loc, &u, &ge) != 1 || u >= v)
        return 0;
    if (!cronk_tz_next_transition(tz, u, &T, &oa))
        return 0;
    *end = T + cronk_tz_offset(tz, T - 1, NULL);
    return 1;
}

int64_t cronk_next(const cronk_t* c, const cronk_tz_t* tz, int64_t after)
{
    int64_t S, L, u = 0, ge = 0;
    int r, iter;
    if (c->reboot || after < -CRONK_TIME_MAX || after > CRONK_TIME_MAX)
        return CRONK_NONE;
    S = after + cronk_tz_offset(tz, after, NULL) + 1;
    for (iter = 0; iter < (1 << 20); iter++) {
        L = cronk_match_next(c, S);
        if (L == CRONK_NONE)
            return CRONK_NONE;
        r = cronk_tz_local(tz, L, &u, &ge);
        if (u > after)
            return u > CRONK_TIME_MAX ? CRONK_NONE : u;
        S = r == 2 && ge > L ? ge : L + 1;
    }
    return CRONK_NONE;
}

int64_t cronk_prev(const cronk_t* c, const cronk_tz_t* tz, int64_t before)
{
    int64_t v = before - 1, U, L, u = 0, ge = 0, end;
    int r, iter;
    if (c->reboot || before < -CRONK_TIME_MAX || before > CRONK_TIME_MAX)
        return CRONK_NONE;
    U = v + cronk_tz_offset(tz, v, NULL);
    if (tz && second_pass_end(tz, v, &end))
        U = end - 1;
    for (iter = 0; iter < (1 << 20); iter++) {
        L = cronk_match_prev(c, U);
        if (L == CRONK_NONE)
            return CRONK_NONE;
        r = cronk_tz_local(tz, L, &u, &ge);
        if (u < before)
            return u < -CRONK_TIME_MAX ? CRONK_NONE : u;
        U = r == 2 ? u + cronk_tz_offset(tz, u - 1, NULL) - 1 : L - 1;
        if (U >= L)
            U = L - 1;
    }
    return CRONK_NONE;
}

int cronk_matches(const cronk_t* c, const cronk_tz_t* tz, int64_t utc)
{
    return cronk_next(c, tz, utc - 1) == utc;
}
