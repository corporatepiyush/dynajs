#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "cronk.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TZ_FILE_MAX (1 << 20)
#define TZ_CACHE_MAX 32
#define TZ_OFF_MAX 93600
#define TZ_REACH 100000
#define TZ_CLUSTER 12
#ifndef CRONK_LOCALTIME
#define CRONK_LOCALTIME "/etc/localtime"
#endif

typedef struct {
    int type;
    int m, w, d;
    int j;
    int32_t time;
} tz_rule;

struct cronk_tz {
    int refs;
    char name[72];
    int32_t nt, nty;
    int64_t* at;
    uint8_t* idx;
    int32_t* off;
    uint8_t* dst;
    int has_foot, has_dst, all_dst;
    int32_t std_off, dst_off;
    tz_rule start, end;
};

static pthread_mutex_t tz_mu = PTHREAD_MUTEX_INITIALIZER;
static cronk_tz_t* tz_cache[TZ_CACHE_MAX];
static int tz_ncache;

static int is_leap(int64_t y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

int64_t cronk_days_from_civil(int64_t y, int m, int d)
{
    int64_t era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void cronk_civil_from_days(int64_t z, int64_t* y, int* m, int* d)
{
    int64_t era, doe, yoe, doy, mp, yy;
    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    yy = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = yy + (*m <= 2);
}

static int64_t floordiv(int64_t a, int64_t b)
{
    int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

static int64_t year_of(int64_t t)
{
    int64_t y;
    int m, d;
    cronk_civil_from_days(floordiv(t, 86400), &y, &m, &d);
    return y;
}

static int days_in_month(int64_t y, int m)
{
    static const uint8_t t[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && is_leap(y) ? 29 : t[m - 1];
}

static int64_t rule_local(int64_t y, const tz_rule* r)
{
    int64_t days;
    if (r->type == 0) {
        int64_t first = cronk_days_from_civil(y, r->m, 1);
        int wd1 = (int)(((first % 7) + 11) % 7);
        int day = 1 + ((r->d - wd1 + 7) % 7) + (r->w - 1) * 7;
        if (day > days_in_month(y, r->m))
            day -= 7;
        days = first + day - 1;
    } else if (r->type == 1) {
        days = cronk_days_from_civil(y, 1, 1) + r->j - 1 + (is_leap(y) && r->j >= 60);
    } else {
        days = cronk_days_from_civil(y, 1, 1) + r->j;
    }
    return days * 86400 + r->time;
}

static int64_t foot_start(const cronk_tz_t* tz, int64_t y)
{
    return rule_local(y, &tz->start) - tz->std_off;
}

static int64_t foot_end(const cronk_tz_t* tz, int64_t y)
{
    return rule_local(y, &tz->end) - tz->dst_off;
}

static int foot_state(const cronk_tz_t* tz, int64_t t, int64_t* since)
{
    int64_t y = year_of(t + tz->std_off), best = INT64_MIN;
    int k, dst = 0;
    for (k = -2; k <= 1; k++) {
        int64_t s = foot_start(tz, y + k), e = foot_end(tz, y + k);
        if (s <= t && s > best) {
            best = s;
            dst = 1;
        }
        if (e <= t && e > best) {
            best = e;
            dst = 0;
        }
    }
    *since = best;
    return dst;
}

static int foot_finish(cronk_tz_t* tz)
{
    int64_t y, last = INT64_MIN;
    int last_dst = -1, i, alternates = 1, all_year = 1;
    for (y = 2000; y <= 2028; y++) {
        int64_t s = foot_start(tz, y), e = foot_end(tz, y), t[2];
        int d[2];
        if (s >= e || e < foot_start(tz, y + 1))
            all_year = 0;
        t[0] = s < e ? s : e;
        d[0] = s < e;
        t[1] = s < e ? e : s;
        d[1] = s >= e;
        for (i = 0; i < 2; i++) {
            if (t[i] <= last || d[i] == last_dst)
                alternates = 0;
            last = t[i];
            last_dst = d[i];
        }
    }
    if (all_year) {
        tz->std_off = tz->dst_off;
        tz->has_dst = 0;
        tz->all_dst = 1;
        return 0;
    }
    return alternates ? 0 : -1;
}

static uint32_t be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int64_t be64(const uint8_t* p)
{
    return (int64_t)(((uint64_t)be32(p) << 32) | be32(p + 4));
}

static int px_name(const char** pp, const char* e)
{
    const char* p = *pp;
    if (p < e && *p == '<') {
        while (p < e && *p != '>')
            p++;
        if (p >= e)
            return -1;
        p++;
    } else {
        const char* st = p;
        while (p < e && ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')))
            p++;
        if (p - st < 3)
            return -1;
    }
    *pp = p;
    return 0;
}

static int px_num(const char** pp, const char* e, int* v)
{
    const char* p = *pp;
    int n = 0, any = 0;
    while (p < e && *p >= '0' && *p <= '9' && any < 4) {
        n = n * 10 + (*p - '0');
        p++;
        any++;
    }
    if (!any)
        return -1;
    *pp = p;
    *v = n;
    return 0;
}

static int px_hms(const char** pp, const char* e, int maxh, int32_t* out)
{
    const char* p = *pp;
    int sign = 1, h = 0, m = 0, s = 0;
    if (p < e && (*p == '+' || *p == '-')) {
        sign = *p == '-' ? -1 : 1;
        p++;
    }
    if (px_num(&p, e, &h) < 0 || h > maxh)
        return -1;
    if (p < e && *p == ':') {
        p++;
        if (px_num(&p, e, &m) < 0 || m > 59)
            return -1;
        if (p < e && *p == ':') {
            p++;
            if (px_num(&p, e, &s) < 0 || s > 59)
                return -1;
        }
    }
    *out = sign * (h * 3600 + m * 60 + s);
    *pp = p;
    return 0;
}

static int px_rule(const char** pp, const char* e, tz_rule* r)
{
    const char* p = *pp;
    memset(r, 0, sizeof *r);
    r->time = 7200;
    if (p < e && *p == 'M') {
        p++;
        r->type = 0;
        if (px_num(&p, e, &r->m) < 0 || r->m < 1 || r->m > 12 || p >= e || *p++ != '.')
            return -1;
        if (px_num(&p, e, &r->w) < 0 || r->w < 1 || r->w > 5 || p >= e || *p++ != '.')
            return -1;
        if (px_num(&p, e, &r->d) < 0 || r->d > 6)
            return -1;
    } else if (p < e && *p == 'J') {
        p++;
        r->type = 1;
        if (px_num(&p, e, &r->j) < 0 || r->j < 1 || r->j > 365)
            return -1;
    } else {
        r->type = 2;
        if (px_num(&p, e, &r->j) < 0 || r->j > 365)
            return -1;
    }
    if (p < e && *p == '/') {
        p++;
        if (px_hms(&p, e, 167, &r->time) < 0)
            return -1;
    }
    *pp = p;
    return 0;
}

static int px_parse(const char* s, size_t n, cronk_tz_t* tz)
{
    const char* p = s;
    const char* e = s + n;
    int32_t v;
    if (px_name(&p, e) < 0 || px_hms(&p, e, 24, &v) < 0)
        return -1;
    tz->std_off = -v;
    tz->has_foot = 1;
    if (p >= e)
        return 0;
    if (px_name(&p, e) < 0)
        return -1;
    tz->has_dst = 1;
    tz->dst_off = tz->std_off + 3600;
    if (p < e && *p != ',') {
        if (px_hms(&p, e, 24, &v) < 0)
            return -1;
        tz->dst_off = -v;
    }
    if (p >= e) {
        const char* d1 = "M3.2.0";
        const char* d2 = "M11.1.0";
        const char* q = d1;
        if (px_rule(&q, d1 + strlen(d1), &tz->start) < 0)
            return -1;
        q = d2;
        if (px_rule(&q, d2 + strlen(d2), &tz->end) < 0)
            return -1;
        return foot_finish(tz);
    }
    if (*p++ != ',' || px_rule(&p, e, &tz->start) < 0 || p >= e || *p++ != ',' || px_rule(&p, e, &tz->end) < 0)
        return -1;
    return p == e ? foot_finish(tz) : -1;
}

static cronk_tz_t* tz_new(void)
{
    cronk_tz_t* tz = (cronk_tz_t*)calloc(1, sizeof *tz);
    if (tz)
        tz->refs = 1;
    return tz;
}

static void tz_free(cronk_tz_t* tz)
{
    free(tz->at);
    free(tz->idx);
    free(tz->off);
    free(tz->dst);
    free(tz);
}

cronk_tz_t* cronk_tz_ref(cronk_tz_t* tz)
{
    if (tz) {
        pthread_mutex_lock(&tz_mu);
        tz->refs++;
        pthread_mutex_unlock(&tz_mu);
    }
    return tz;
}

void cronk_tz_unref(cronk_tz_t* tz)
{
    int last;
    if (!tz)
        return;
    pthread_mutex_lock(&tz_mu);
    last = --tz->refs == 0;
    pthread_mutex_unlock(&tz_mu);
    if (last)
        tz_free(tz);
}

cronk_tz_t* cronk_tz_from_posix(const char* s, size_t n)
{
    cronk_tz_t* tz = tz_new();
    if (!tz)
        return NULL;
    tz->off = (int32_t*)calloc(1, sizeof(int32_t));
    tz->dst = (uint8_t*)calloc(1, 1);
    if (!tz->off || !tz->dst || px_parse(s, n, tz) < 0) {
        tz_free(tz);
        return NULL;
    }
    tz->nty = 1;
    tz->off[0] = tz->std_off;
    return tz;
}

static cronk_tz_t* tz_fixed(int32_t off, const char* name)
{
    cronk_tz_t* tz = tz_new();
    if (!tz)
        return NULL;
    tz->off = (int32_t*)calloc(1, sizeof(int32_t));
    tz->dst = (uint8_t*)calloc(1, 1);
    if (!tz->off || !tz->dst) {
        tz_free(tz);
        return NULL;
    }
    tz->nty = 1;
    tz->off[0] = off;
    snprintf(tz->name, sizeof tz->name, "%s", name);
    return tz;
}

static int64_t tz_time(const uint8_t* p, size_t tsz)
{
    return tsz == 8 ? be64(p) : (int64_t)(int32_t)be32(p);
}

static int leap_to_posix(cronk_tz_t* tz, const uint8_t* p, uint32_t cnt, size_t tsz, int ver)
{
    size_t rec = tsz + 4;
    int64_t prev = -1, last = 0, corr = 0;
    uint32_t k;
    int32_t i;
    for (k = 0; k < cnt; k++) {
        int64_t occ = tz_time(p + k * rec, tsz), c = (int32_t)be32(p + k * rec + tsz), step = c - last;
        if (occ <= prev)
            return -1;
        if (k && step != 1 && step != -1 && !(step == 0 && ver >= 4 && k == cnt - 1))
            return -1;
        if (!k && c != 1 && c != -1)
            corr = c > 0 ? c - 1 : c + 1;
        prev = occ;
        last = c;
    }
    for (i = 0, k = 0; i < tz->nt; i++) {
        while (k < cnt && tz_time(p + k * rec, tsz) <= tz->at[i]) {
            corr = (int32_t)be32(p + k * rec + tsz);
            k++;
        }
        if (__builtin_sub_overflow(tz->at[i], corr, &tz->at[i]) || (i && tz->at[i] <= tz->at[i - 1]))
            return -1;
        if (i >= TZ_CLUSTER && (uint64_t)tz->at[i] - (uint64_t)tz->at[i - TZ_CLUSTER] <= 2 * TZ_REACH)
            return -1;
    }
    return 0;
}

int cronk_tz_parse_file(const uint8_t* buf, size_t n, cronk_tz_t** out)
{
    uint32_t isut, isstd, leap, timecnt, typecnt, charcnt;
    size_t pos = 0, tsz = 4, lsz = 8, v1, i;
    int ver;
    cronk_tz_t* tz;
    const uint8_t* d;
    *out = NULL;
    if (n < 44 || memcmp(buf, "TZif", 4) != 0)
        return -1;
    ver = buf[4] == 0 ? 1 : buf[4] - '0';
    if (ver < 1 || ver > 9)
        return -1;
    for (;;) {
        if (n < pos + 44 || memcmp(buf + pos, "TZif", 4) != 0)
            return -1;
        isut = be32(buf + pos + 20);
        isstd = be32(buf + pos + 24);
        leap = be32(buf + pos + 28);
        timecnt = be32(buf + pos + 32);
        typecnt = be32(buf + pos + 36);
        charcnt = be32(buf + pos + 40);
        if (typecnt < 1 || typecnt > 256 || timecnt > 8192 || charcnt > 1024 || leap > 128 || (isut != 0 && isut != typecnt) || (isstd != 0 && isstd != typecnt))
            return -1;
        v1 = (size_t)timecnt * tsz + timecnt + (size_t)typecnt * 6 + charcnt + (size_t)leap * lsz + isstd + isut;
        if (n < pos + 44 + v1)
            return -1;
        if (ver >= 2 && tsz == 4) {
            pos += 44 + v1;
            tsz = 8;
            lsz = 12;
            continue;
        }
        break;
    }
    d = buf + pos + 44;
    tz = tz_new();
    if (!tz)
        return -2;
    tz->nt = (int32_t)timecnt;
    tz->nty = (int32_t)typecnt;
    tz->at = (int64_t*)calloc(timecnt ? timecnt : 1, sizeof(int64_t));
    tz->idx = (uint8_t*)calloc(timecnt ? timecnt : 1, 1);
    tz->off = (int32_t*)calloc(typecnt, sizeof(int32_t));
    tz->dst = (uint8_t*)calloc(typecnt, 1);
    if (!tz->at || !tz->idx || !tz->off || !tz->dst) {
        tz_free(tz);
        return -2;
    }
    for (i = 0; i < timecnt; i++) {
        tz->at[i] = tz_time(d + i * tsz, tsz);
        if (i && tz->at[i] <= tz->at[i - 1])
            goto bad;
    }
    d += (size_t)timecnt * tsz;
    for (i = 0; i < timecnt; i++) {
        if (d[i] >= typecnt)
            goto bad;
        tz->idx[i] = d[i];
    }
    d += timecnt;
    for (i = 0; i < typecnt; i++) {
        int32_t o = (int32_t)be32(d + i * 6);
        if (o <= -TZ_OFF_MAX || o >= TZ_OFF_MAX || d[i * 6 + 4] > 1 || d[i * 6 + 5] >= charcnt)
            goto bad;
        tz->off[i] = o;
        tz->dst[i] = d[i * 6 + 4];
    }
    if (leap_to_posix(tz, d + (size_t)typecnt * 6 + charcnt, leap, tsz, ver) < 0)
        goto bad;
    if (tsz == 8) {
        const uint8_t* f = buf + pos + 44 + v1;
        size_t rest = n - (pos + 44 + v1);
        if (rest < 2 || f[0] != '\n')
            goto bad;
        {
            size_t k = 1;
            while (k < rest && f[k] != '\n')
                k++;
            if (k >= rest)
                goto bad;
            if (k > 1) {
                if (k - 1 > 120)
                    goto bad;
                if (px_parse((const char*)f + 1, k - 1, tz) < 0)
                    goto bad;
            }
        }
    }
    *out = tz;
    return 0;
bad:
    tz_free(tz);
    return -1;
}

static int32_t type_off(const cronk_tz_t* tz, int32_t i, int* isdst)
{
    if (isdst)
        *isdst = tz->dst[i];
    return tz->off[i];
}

int32_t cronk_tz_offset(const cronk_tz_t* tz, int64_t t, int* isdst)
{
    int32_t lo, hi;
    if (!tz) {
        if (isdst)
            *isdst = 0;
        return 0;
    }
    if (tz->nt == 0 || t >= tz->at[tz->nt - 1]) {
        int64_t since = INT64_MIN;
        int d = tz->has_dst ? foot_state(tz, t, &since) : 0;
        if (tz->nt == 0 ? tz->has_foot : tz->has_dst && since > tz->at[tz->nt - 1]) {
            if (isdst)
                *isdst = d || tz->all_dst;
            return d ? tz->dst_off : tz->std_off;
        }
        return type_off(tz, tz->nt ? tz->idx[tz->nt - 1] : 0, isdst);
    }
    if (t < tz->at[0])
        return type_off(tz, 0, isdst);
    lo = 0;
    hi = tz->nt - 1;
    while (hi - lo > 1) {
        int32_t mid = lo + (hi - lo) / 2;
        if (tz->at[mid] <= t)
            lo = mid;
        else
            hi = mid;
    }
    return type_off(tz, tz->idx[lo], isdst);
}

int cronk_tz_next_transition(const cronk_tz_t* tz, int64_t after, int64_t* t, int32_t* off_after)
{
    int64_t best = INT64_MAX, y, c;
    int32_t bo = 0;
    int k;
    if (!tz)
        return 0;
    if (tz->nt > 0 && after < tz->at[tz->nt - 1]) {
        int32_t lo = 0, hi = tz->nt - 1;
        while (lo < hi) {
            int32_t mid = lo + (hi - lo) / 2;
            if (tz->at[mid] > after)
                hi = mid;
            else
                lo = mid + 1;
        }
        *t = tz->at[lo];
        *off_after = tz->off[tz->idx[lo]];
        return 1;
    }
    if (!tz->has_foot || !tz->has_dst)
        return 0;
    y = year_of(after + tz->std_off);
    for (k = -1; k <= 2; k++) {
        c = foot_start(tz, y + k);
        if (c > after && c < best) {
            best = c;
            bo = tz->dst_off;
        }
        c = foot_end(tz, y + k);
        if (c > after && c < best) {
            best = c;
            bo = tz->std_off;
        }
    }
    if (best == INT64_MAX)
        return 0;
    *t = best;
    *off_after = bo;
    return 1;
}

int cronk_tz_local(const cronk_tz_t* tz, int64_t L, int64_t* u, int64_t* gap_end)
{
    int64_t st[18], lo = L - TZ_REACH, hi = L + TZ_REACH, t, best = INT64_MAX;
    int32_t of[18], oa;
    int n = 1, i, cnt = 0;
    if (!tz) {
        *u = L;
        return 0;
    }
    st[0] = lo;
    of[0] = cronk_tz_offset(tz, lo, NULL);
    t = lo;
    for (;;) {
        int64_t nt2;
        if (n >= 17 || !cronk_tz_next_transition(tz, t, &nt2, &oa) || nt2 > hi)
            break;
        t = nt2;
        st[n] = nt2;
        of[n] = oa;
        n++;
    }
    for (i = 0; i < n; i++) {
        int64_t e = i + 1 < n ? st[i + 1] : INT64_MAX, c = L - of[i];
        if (c >= st[i] && c < e) {
            cnt++;
            if (c < best)
                best = c;
        }
    }
    if (cnt) {
        *u = best;
        return cnt > 1 ? 1 : 0;
    }
    for (i = 1; i < n; i++) {
        if (L - of[i - 1] >= st[i] && L - of[i] < st[i]) {
            *u = st[i];
            *gap_end = st[i] + of[i];
            return 2;
        }
    }
    *u = L - of[0];
    return 0;
}

const char* cronk_tz_name(const cronk_tz_t* tz)
{
    return tz ? tz->name : "UTC";
}

static int name_ok(const char* s, size_t n)
{
    size_t i;
    if (n == 0 || n > 64 || s[0] == '/')
        return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '+' || c == '-' || c == '.' || c == '/'))
            return 0;
        if (c == '.' && (i == 0 || s[i - 1] == '/') && (i + 1 == n || s[i + 1] == '/' || (s[i + 1] == '.' && (i + 2 == n || s[i + 2] == '/'))))
            return 0;
        if (c == '/' && i + 1 < n && s[i + 1] == '/')
            return 0;
    }
    return s[n - 1] != '/';
}

static int read_file(const char* path, uint8_t** out, size_t* n)
{
    struct stat sb;
    uint8_t* buf;
    size_t got = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return -1;
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode) || sb.st_size <= 0 || sb.st_size > TZ_FILE_MAX) {
        close(fd);
        return -1;
    }
    buf = (uint8_t*)malloc((size_t)sb.st_size);
    if (!buf) {
        close(fd);
        return -2;
    }
    while (got < (size_t)sb.st_size) {
        ssize_t r = read(fd, buf + got, (size_t)sb.st_size - got);
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    if (got != (size_t)sb.st_size) {
        free(buf);
        return -1;
    }
    *out = buf;
    *n = got;
    return 0;
}

static int utc_spec(const char* s, size_t n)
{
    return (n == 3 && (s[0] | 32) == 'u' && (s[1] | 32) == 't' && (s[2] | 32) == 'c') || (n == 1 && s[0] == 'Z');
}

static int fixed_spec(const char* s, size_t n, int32_t* off)
{
    const char* p = s + 1;
    const char* e = s + n;
    int h = 0, m = 0, nd = 0;
    if (n < 3 || (s[0] != '+' && s[0] != '-'))
        return 0;
    while (p < e && *p >= '0' && *p <= '9' && nd < 4) {
        if (nd < 2)
            h = h * 10 + (*p - '0');
        else
            m = m * 10 + (*p - '0');
        p++;
        nd++;
    }
    if (nd == 2 && p < e && *p == ':') {
        p++;
        while (p < e && *p >= '0' && *p <= '9' && nd < 4) {
            m = m * 10 + (*p - '0');
            p++;
            nd++;
        }
        if (nd != 4)
            return 0;
    }
    if ((nd != 2 && nd != 4) || p != e || h > 23 || m > 59)
        return 0;
    *off = (s[0] == '-' ? -1 : 1) * (h * 3600 + m * 60);
    return 1;
}

static cronk_tz_t* cache_get(const char* name)
{
    int i;
    for (i = 0; i < tz_ncache; i++)
        if (strcmp(tz_cache[i]->name, name) == 0) {
            tz_cache[i]->refs++;
            return tz_cache[i];
        }
    return NULL;
}

static void cache_put(cronk_tz_t* tz)
{
    cronk_tz_t* old = NULL;
    int i;
    if (tz_ncache == TZ_CACHE_MAX) {
        old = tz_cache[0];
        for (i = 1; i < TZ_CACHE_MAX; i++)
            tz_cache[i - 1] = tz_cache[i];
        tz_ncache--;
    }
    tz->refs++;
    tz_cache[tz_ncache++] = tz;
    if (old && --old->refs == 0)
        tz_free(old);
}

static void set_err(char* err, size_t cap, const char* msg)
{
    if (err && cap)
        snprintf(err, cap, "%s", msg);
}

static int load_file(const char* path, cronk_tz_t** out)
{
    uint8_t* buf = NULL;
    size_t len = 0;
    int rc = read_file(path, &buf, &len);
    if (rc < 0)
        return rc;
    rc = cronk_tz_parse_file(buf, len, out);
    free(buf);
    return rc == -1 ? -3 : rc;
}

static cronk_tz_t* cache_share(const char* key, cronk_tz_t* tz)
{
    cronk_tz_t* have;
    pthread_mutex_lock(&tz_mu);
    have = cache_get(key);
    if (!have)
        cache_put(tz);
    pthread_mutex_unlock(&tz_mu);
    if (!have)
        return tz;
    tz_free(tz);
    return have;
}

static cronk_tz_t* cache_find(const char* key)
{
    cronk_tz_t* tz;
    pthread_mutex_lock(&tz_mu);
    tz = cache_get(key);
    pthread_mutex_unlock(&tz_mu);
    return tz;
}

static cronk_tz_t* load_named(const char* tzdir, const char* name, size_t n, char* err, size_t cap)
{
    static const char* const dirs[] = { NULL, "/usr/share/zoneinfo", "/var/db/timezone/zoneinfo", "/usr/lib/zoneinfo", "/usr/share/lib/zoneinfo" };
    char path[512];
    size_t d;
    cronk_tz_t* tz = NULL;
    for (d = 0; d < sizeof dirs / sizeof dirs[0]; d++) {
        const char* dir = dirs[d];
        int rc;
        if (d == 0) {
            dir = tzdir;
            if (!dir || !*dir)
                continue;
        }
        if (snprintf(path, sizeof path, "%s/%.*s", dir, (int)n, name) >= (int)sizeof path)
            continue;
        rc = load_file(path, &tz);
        if (rc == -1)
            continue;
        if (rc < 0) {
            set_err(err, cap, rc == -2 ? "out of memory" : "malformed time zone file");
            return NULL;
        }
        snprintf(tz->name, sizeof tz->name, "%.*s", (int)n, name);
        return tz;
    }
    set_err(err, cap, "unknown time zone");
    return NULL;
}

static cronk_tz_t* load_path(const char* path, int* missing, char* err, size_t cap)
{
    cronk_tz_t* tz = NULL;
    size_t len = strlen(path);
    int keyed = len < sizeof tz->name, rc;
    *missing = 0;
    if (keyed && (tz = cache_find(path)) != NULL)
        return tz;
    rc = load_file(path, &tz);
    if (rc < 0) {
        *missing = rc == -1;
        set_err(err, cap, rc == -2 ? "out of memory" : rc == -1 ? "unknown time zone" : "malformed time zone file");
        return NULL;
    }
    snprintf(tz->name, sizeof tz->name, "%.*s", (int)sizeof tz->name - 1, path);
    return keyed ? cache_share(path, tz) : tz;
}

static cronk_tz_t* load_local(char* err, size_t cap)
{
    const char* tzv = getenv("TZ");
    cronk_tz_t* tz;
    int missing = 0;
    size_t n;
    if (!tzv) {
        tz = load_path(CRONK_LOCALTIME, &missing, err, cap);
        return !tz && missing ? cronk_tz_load("UTC", 3, err, cap) : tz;
    }
    if (*tzv == ':')
        tzv++;
    n = strlen(tzv);
    if (n == 0)
        return cronk_tz_load("UTC", 3, err, cap);
    if (*tzv == '/')
        return load_path(tzv, &missing, err, cap);
    if (strcmp(tzv, "local") != 0) {
        tz = cronk_tz_load(tzv, n, err, cap);
        if (tz || (err && cap && !strcmp(err, "out of memory")))
            return tz;
    }
    tz = cronk_tz_from_posix(tzv, n);
    if (tz)
        snprintf(tz->name, sizeof tz->name, "%.*s", n > 70 ? 70 : (int)n, tzv);
    set_err(err, cap, tz ? "" : "unknown time zone");
    return tz;
}

cronk_tz_t* cronk_tz_cached(const char* name, size_t n)
{
    char key[72];
    int32_t off;
    if (name && (utc_spec(name, n) || fixed_spec(name, n, &off)))
        return cronk_tz_load_in(NULL, name, n, NULL, 0);
    if (!name || !name_ok(name, n))
        return NULL;
    snprintf(key, sizeof key, "%.*s", (int)n, name);
    return cache_find(key);
}

cronk_tz_t* cronk_tz_load_in(const char* tzdir, const char* name, size_t n, char* err, size_t cap)
{
    cronk_tz_t* tz;
    int32_t off;
    char key[72];
    if (err && cap)
        err[0] = 0;
    if (!name || n == 0 || n > 64 || memchr(name, 0, n)) {
        set_err(err, cap, "invalid time zone name");
        return NULL;
    }
    if (utc_spec(name, n)) {
        tz = tz_fixed(0, "UTC");
        if (!tz)
            set_err(err, cap, "out of memory");
        return tz;
    }
    if (fixed_spec(name, n, &off)) {
        snprintf(key, sizeof key, "%.*s", (int)n, name);
        tz = tz_fixed(off, key);
        if (!tz)
            set_err(err, cap, "out of memory");
        return tz;
    }
    if (n == 5 && memcmp(name, "local", 5) == 0)
        return load_local(err, cap);
    if (!name_ok(name, n)) {
        set_err(err, cap, "invalid time zone name");
        return NULL;
    }
    snprintf(key, sizeof key, "%.*s", (int)n, name);
    tz = cache_find(key);
    if (tz)
        return tz;
    tz = load_named(tzdir, name, n, err, cap);
    return tz ? cache_share(key, tz) : NULL;
}

cronk_tz_t* cronk_tz_load(const char* name, size_t n, char* err, size_t cap)
{
    return cronk_tz_load_in(getenv("TZDIR"), name, n, err, cap);
}
