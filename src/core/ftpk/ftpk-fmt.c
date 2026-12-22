#include "../dyn-ftpk.h"
#include "../dyn-sat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ftpk_buf_init(ftpk_buf_t* b)
{
    memset(b, 0, sizeof *b);
}

void ftpk_buf_free(ftpk_buf_t* b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

int ftpk_buf_reserve(ftpk_buf_t* b, size_t extra)
{
    size_t want, nc;
    char* np;
    if (b->oom)
        return FTPK_ENOMEM;
    if (extra > (size_t)-1 - b->n - 1) {
        b->oom = 1;
        return FTPK_ENOMEM;
    }
    want = b->n + extra + 1;
    if (want <= b->cap)
        return FTPK_OK;
    nc = b->cap ? b->cap : 256;
    while (nc < want && nc < DYN_SAT_MAX)
        nc = dyn_sat_mul(nc, 2);
    np = (char*)realloc(b->p, nc);
    if (!np) {
        b->oom = 1;
        return FTPK_ENOMEM;
    }
    b->p = np;
    b->cap = nc;
    return FTPK_OK;
}

int ftpk_buf_put(ftpk_buf_t* b, const void* s, size_t n)
{
    if (ftpk_buf_reserve(b, n) != FTPK_OK)
        return FTPK_ENOMEM;
    if (n)
        memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
    return FTPK_OK;
}

static int put_tel(ftpk_buf_t* b, const char* s, size_t n)
{
    size_t i, run = 0;
    for (i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c == 0xFF || c == '\r' || c == '\n' || c == 0) {
            if (ftpk_buf_put(b, s + run, i - run))
                return FTPK_ENOMEM;
            run = i + 1;
            if (c == 0xFF && ftpk_buf_put(b, "\xFF\xFF", 2))
                return FTPK_ENOMEM;
            if (c == '\r' && ftpk_buf_put(b, "\r\0", 2))
                return FTPK_ENOMEM;
            if ((c == '\n' || c == 0) && ftpk_buf_put(b, " ", 1))
                return FTPK_ENOMEM;
        }
    }
    return ftpk_buf_put(b, s + run, n - run);
}

int ftpk_reply(ftpk_buf_t* b, int code, const char* text, size_t n)
{
    char head[8];
    size_t i = 0, s;
    int first = 1;
    if (code < 100 || code > 999)
        return FTPK_EBAD;
    snprintf(head, sizeof head, "%d", code);
    for (;;) {
        int last;
        s = i;
        while (i < n && text[i] != '\n')
            i++;
        last = i >= n;
        if (first) {
            if (ftpk_buf_put(b, head, 3) || ftpk_buf_put(b, last ? " " : "-", 1))
                return FTPK_ENOMEM;
        } else if (last) {
            if (ftpk_buf_put(b, head, 3) || ftpk_buf_put(b, " ", 1))
                return FTPK_ENOMEM;
        } else if (i > s && text[s] >= '0' && text[s] <= '9' && ftpk_buf_put(b, " ", 1))
            return FTPK_ENOMEM;
        if (put_tel(b, text + s, i - s) || ftpk_buf_put(b, "\r\n", 2))
            return FTPK_ENOMEM;
        first = 0;
        if (last)
            break;
        i++;
    }
    return FTPK_OK;
}

int ftpk_reply_path(ftpk_buf_t* b, int code, const char* path, size_t n, const char* tail)
{
    char head[8];
    size_t i, run = 0;
    if (code < 100 || code > 999)
        return FTPK_EBAD;
    snprintf(head, sizeof head, "%d \"", code);
    if (ftpk_buf_put(b, head, 5))
        return FTPK_ENOMEM;
    for (i = 0; i < n; i++)
        if (path[i] == '"') {
            if (put_tel(b, path + run, i + 1 - run) || ftpk_buf_put(b, "\"", 1))
                return FTPK_ENOMEM;
            run = i + 1;
        }
    if (put_tel(b, path + run, n - run) || ftpk_buf_put(b, "\"", 1))
        return FTPK_ENOMEM;
    if (tail && *tail && (ftpk_buf_put(b, " ", 1) || put_tel(b, tail, strlen(tail))))
        return FTPK_ENOMEM;
    return ftpk_buf_put(b, "\r\n", 2);
}

static void civil(int64_t secs, int* y, int* mo, int* d, int* h, int* mi, int* s)
{
    int64_t days = secs / 86400, rem = secs % 86400, z, era, doe, yoe, doy, mp;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    *h = (int)(rem / 3600);
    *mi = (int)(rem / 60 % 60);
    *s = (int)(rem % 60);
    z = days + 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *mo = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*mo <= 2));
}

static int64_t days_from_civil(int64_t y, int m, int d)
{
    int64_t era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

size_t ftpk_time_val(char out[15], int64_t secs)
{
    int y, mo, d, h, mi, s;
    if (secs < -62135596800LL)
        secs = -62135596800LL;
    if (secs > 253402300799LL)
        secs = 253402300799LL;
    civil(secs, &y, &mo, &d, &h, &mi, &s);
    snprintf(out, 15, "%04d%02d%02d%02d%02d%02d", y, mo, d, h, mi, s);
    return 14;
}

int ftpk_time_parse(const uint8_t* s, size_t n, int64_t* secs)
{
    int v[6], k, i, p = 0;
    static const int w[6] = { 4, 2, 2, 2, 2, 2 };
    static const int mdays[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (n < 14)
        return FTPK_EBAD;
    for (k = 0; k < 6; k++) {
        v[k] = 0;
        for (i = 0; i < w[k]; i++, p++) {
            if (s[p] < '0' || s[p] > '9')
                return FTPK_EBAD;
            v[k] = v[k] * 10 + (s[p] - '0');
        }
    }
    if (n > 14) {
        if (s[14] != '.' || n == 15 || n > 18)
            return FTPK_EBAD;
        for (i = 15; i < (int)n; i++)
            if (s[i] < '0' || s[i] > '9')
                return FTPK_EBAD;
    }
    if (v[0] < 1 || v[1] < 1 || v[1] > 12 || v[2] < 1 || v[2] > mdays[v[1] - 1] || v[3] > 23 || v[4] > 59 || v[5] > 60)
        return FTPK_EBAD;
    if (v[1] == 2 && v[2] == 29 && !((v[0] % 4 == 0 && v[0] % 100 != 0) || v[0] % 400 == 0))
        return FTPK_EBAD;
    *secs = days_from_civil(v[0], v[1], v[2]) * 86400 + v[3] * 3600 + v[4] * 60 + (v[5] > 59 ? 59 : v[5]);
    return FTPK_OK;
}

int ftpk_rest_parse(const uint8_t* s, size_t n, uint64_t* off)
{
    uint64_t v = 0;
    size_t i;
    if (!n || n > 19)
        return FTPK_EBAD;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return FTPK_EBAD;
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    if (v > 9223372036854775807ull)
        return FTPK_ERANGE;
    *off = v;
    return FTPK_OK;
}

static const char* const fact_names[] = { "type", "size", "modify", "perm", "unique", "UNIX.mode" };

static uint8_t lower(uint8_t c)
{
    return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

unsigned ftpk_facts_parse(const uint8_t* s, size_t n)
{
    unsigned m = 0;
    size_t i = 0, st, k;
    while (i < n) {
        st = i;
        while (i < n && s[i] != ';')
            i++;
        for (k = 0; k < sizeof fact_names / sizeof fact_names[0]; k++) {
            size_t ln = strlen(fact_names[k]), j;
            if (ln != i - st)
                continue;
            for (j = 0; j < ln && lower(s[st + j]) == lower((uint8_t)fact_names[k][j]); j++)
                ;
            if (j == ln)
                m |= 1u << k;
        }
        if (i < n)
            i++;
    }
    return m;
}

int ftpk_facts_feat(ftpk_buf_t* b, unsigned mask)
{
    size_t k;
    if (ftpk_buf_put(b, " MLST ", 6))
        return FTPK_ENOMEM;
    for (k = 0; k < sizeof fact_names / sizeof fact_names[0]; k++)
        if (ftpk_buf_put(b, fact_names[k], strlen(fact_names[k])) || ((mask >> k) & 1 ? ftpk_buf_put(b, "*;", 2) : ftpk_buf_put(b, ";", 1)))
            return FTPK_ENOMEM;
    return ftpk_buf_put(b, "\r\n", 2);
}

int ftpk_facts(ftpk_buf_t* b, const ftpk_stat_t* st, unsigned mask, const char* name, size_t n, int fl)
{
    static const char* const tn[] = { "", "file", "dir", "cdir", "pdir", "OS.unix=slink", "OS.unix=other" };
    char t[96];
    int k;
    if ((fl & FTPK_FMT_LEAD) && ftpk_buf_put(b, " ", 1))
        return FTPK_ENOMEM;
    if ((mask & FTPK_F_TYPE) && st->type >= FTPK_T_FILE && st->type <= FTPK_T_OTHER) {
        k = snprintf(t, sizeof t, "type=%s;", tn[st->type]);
        if (ftpk_buf_put(b, t, (size_t)k))
            return FTPK_ENOMEM;
    }
    if ((mask & FTPK_F_SIZE) && st->type == FTPK_T_FILE) {
        k = snprintf(t, sizeof t, "size=%llu;", (unsigned long long)st->size);
        if (ftpk_buf_put(b, t, (size_t)k))
            return FTPK_ENOMEM;
    }
    if (mask & FTPK_F_MODIFY) {
        char tv[15];
        ftpk_time_val(tv, st->mtime);
        k = snprintf(t, sizeof t, "modify=%s;", tv);
        if (ftpk_buf_put(b, t, (size_t)k))
            return FTPK_ENOMEM;
    }
    if ((mask & FTPK_F_PERM) && st->perm && (ftpk_buf_put(b, "perm=", 5) || ftpk_buf_put(b, st->perm, strlen(st->perm)) || ftpk_buf_put(b, ";", 1)))
        return FTPK_ENOMEM;
    if (mask & FTPK_F_UNIQUE) {
        k = snprintf(t, sizeof t, "unique=%llxU%llx;", (unsigned long long)st->dev, (unsigned long long)st->ino);
        if (ftpk_buf_put(b, t, (size_t)k))
            return FTPK_ENOMEM;
    }
    if (mask & FTPK_F_MODE) {
        k = snprintf(t, sizeof t, "UNIX.mode=0%o;", (unsigned)(st->mode & 07777));
        if (ftpk_buf_put(b, t, (size_t)k))
            return FTPK_ENOMEM;
    }
    if (ftpk_buf_put(b, " ", 1) || (fl & FTPK_FMT_TEL ? put_tel(b, name, n) : ftpk_buf_put(b, name, n)))
        return FTPK_ENOMEM;
    return ftpk_buf_put(b, "\r\n", 2);
}

int ftpk_list_line(ftpk_buf_t* b, const ftpk_stat_t* st, int64_t now, const char* name, size_t n, int fl)
{
    static const char* const mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    char t[128], m[11];
    int y, mo, d, h, mi, s, k, i;
    uint32_t md = st->mode;
    m[0] = st->type == FTPK_T_DIR || st->type == FTPK_T_CDIR || st->type == FTPK_T_PDIR ? 'd' : st->type == FTPK_T_LINK ? 'l' : st->type == FTPK_T_FILE ? '-' : '?';
    for (i = 0; i < 9; i++)
        m[1 + i] = (md >> (8 - i)) & 1 ? "rwxrwxrwx"[i] : '-';
    m[10] = 0;
    civil(st->mtime, &y, &mo, &d, &h, &mi, &s);
    if (st->mtime > now || st->mtime < now - 15552000)
        k = snprintf(t, sizeof t, "%s %3u ftp ftp %12llu %s %2d  %04d ", m, st->nlink ? st->nlink : 1, (unsigned long long)st->size, mon[mo - 1], d, y);
    else
        k = snprintf(t, sizeof t, "%s %3u ftp ftp %12llu %s %2d %02d:%02d ", m, st->nlink ? st->nlink : 1, (unsigned long long)st->size, mon[mo - 1], d, h, mi);
    if (k < 0 || (size_t)k >= sizeof t || ftpk_buf_put(b, t, (size_t)k) || (fl & FTPK_FMT_TEL ? put_tel(b, name, n) : ftpk_buf_put(b, name, n)))
        return FTPK_ENOMEM;
    return ftpk_buf_put(b, "\r\n", 2);
}

size_t ftpk_ascii_out(ftpk_ascii_t* st, const uint8_t* in, size_t n, uint8_t* out)
{
    size_t i, o = 0;
    uint8_t cr = st->cr;
    for (i = 0; i < n; i++) {
        uint8_t c = in[i];
        if (c == '\n' && !cr)
            out[o++] = '\r';
        out[o++] = c;
        cr = c == '\r';
    }
    st->cr = cr;
    return o;
}

size_t ftpk_ascii_in(ftpk_ascii_t* st, const uint8_t* in, size_t n, uint8_t* out)
{
    size_t i, o = 0;
    for (i = 0; i < n; i++) {
        uint8_t c = in[i];
        if (st->cr) {
            st->cr = 0;
            if (c != '\n')
                out[o++] = '\r';
        }
        if (c == '\r')
            st->cr = 1;
        else
            out[o++] = c;
    }
    return o;
}

size_t ftpk_ascii_in_end(ftpk_ascii_t* st, uint8_t* out)
{
    if (!st->cr)
        return 0;
    st->cr = 0;
    out[0] = '\r';
    return 1;
}
