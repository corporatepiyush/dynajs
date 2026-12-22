#include "core/dyn-ftpk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(const char* why)
{
    fprintf(stderr, "fuzz_ftpk_reply oracle: %s\n", why);
    abort();
}

typedef struct {
    int rc, code;
    size_t used, off, len;
} ref_t;

static ref_t ref_reply(const uint8_t* d, size_t n)
{
    ref_t r = { FTPK_NEED, 0, 0, 0, 0 };
    size_t i = 0, stored = 0;
    int first = 0;
    while (i < n) {
        size_t j = i, k, len;
        int code = 0, end;
        while (j < n && d[j] != '\n')
            j++;
        k = j - i;
        if (memchr(d + i, 0, k)) {
            r.rc = FTPK_EBAD;
            return r;
        }
        if (k > FTPK_REPLY_LINE_MAX || stored > FTPK_REPLY_MAX || k > FTPK_REPLY_MAX - stored) {
            r.rc = FTPK_ELONG;
            return r;
        }
        if (j == n)
            break;
        len = k && d[j - 1] == '\r' ? k - 1 : k;
        if (len >= 3 && d[i] >= '0' && d[i] <= '9' && d[i + 1] >= '0' && d[i + 1] <= '9' && d[i + 2] >= '0' && d[i + 2] <= '9')
            code = (d[i] - '0') * 100 + (d[i + 1] - '0') * 10 + (d[i + 2] - '0');
        if (!first) {
            if (code < 100 || code > 599 || (len > 3 && d[i + 3] != ' ' && d[i + 3] != '-')) {
                r.rc = FTPK_EBAD;
                return r;
            }
            first = code;
            end = len <= 3 || d[i + 3] == ' ';
        } else
            end = code == first && len > 3 && d[i + 3] == ' ';
        if (end) {
            r.rc = FTPK_OK;
            r.code = first;
            r.used = j + 1;
            r.off = i;
            r.len = len;
            return r;
        }
        stored += len + 1;
        i = j + 1;
    }
    return r;
}

static void one_reply(const uint8_t* d, size_t n, uint32_t split)
{
    ref_t ref = ref_reply(d, n);
    ftpk_rp_t rp;
    size_t i = 0, total = 0;
    int rc = FTPK_NEED;
    ftpk_rp_init(&rp);
    while (i < n && rc == FTPK_NEED) {
        size_t step = 1 + split % 977, used = 0;
        split = split * 1103515245u + 12345u;
        if (step > n - i)
            step = n - i;
        rc = ftpk_rp_feed(&rp, d + i, step, &used);
        if (used > step || (rc == FTPK_NEED && used != step))
            fz_die("reply consumed count");
        total += used;
        i += step;
    }
    if (rc == FTPK_ENOMEM) {
        ftpk_rp_free(&rp);
        return;
    }
    if ((rc < 0) != (ref.rc < 0) || (rc >= 0 && rc != ref.rc))
        fz_die("reply verdict differs from the reference");
    if (rc == FTPK_OK) {
        const char* t;
        size_t tn, skip = ref.len > 4 ? 4 : ref.len;
        ftpk_rp_last(&rp, &t, &tn);
        if (rp.code != ref.code || total != ref.used)
            fz_die("reply code or length");
        if (tn != ref.len - skip || (tn && memcmp(t, d + ref.off + skip, tn)))
            fz_die("reply text");
    }
    ftpk_rp_free(&rp);
}

static void one_mlsx(const uint8_t* d, size_t n)
{
    ftpk_mlsx_t e;
    if (ftpk_mlsx_parse(d, n, &e) != FTPK_OK)
        return;
    if (!e.namen || e.name < d || e.name + e.namen != d + n || e.name[-1] != ' ')
        fz_die("mlsx name is not the tail of the line");
    if (memchr(e.name, 0, e.namen) || memchr(e.name, '\r', e.namen) || memchr(e.name, '\n', e.namen))
        fz_die("mlsx name holds a line byte");
    if ((e.have & FTPK_F_PERM) && (e.perm < d || e.perm + e.permn > e.name))
        fz_die("mlsx perm outside the facts");
    if (ftpk_name_is_leaf(e.name, e.namen) && (memchr(e.name, '/', e.namen) || (e.namen == 2 && !memcmp(e.name, "..", 2))))
        fz_die("leaf test accepted a path");
}

static void one_facts(const uint8_t* d, size_t n)
{
    ftpk_buf_t b;
    ftpk_stat_t st;
    ftpk_mlsx_t e;
    char name[300], perm[] = "elradfmw";
    size_t nn, i, len;
    unsigned mask;
    uint64_t v = 0;
    if (n < 16)
        return;
    memset(&st, 0, sizeof st);
    mask = d[0] & FTPK_F_ALL;
    st.type = (uint8_t)(FTPK_T_FILE + d[1] % 6);
    memcpy(&v, d + 2, 8);
    st.size = v;
    st.mtime = (int64_t)(v % 253402300799ull);
    st.mode = (uint32_t)(d[10] | d[11] << 8) & 07777u;
    st.dev = d[12];
    st.ino = d[13];
    perm[d[14] % 9] = 0;
    st.perm = perm;
    nn = n - 15 < sizeof name ? n - 15 : sizeof name;
    for (i = 0; i < nn; i++)
        name[i] = d[15 + i] == 0 || d[15 + i] == '\r' || d[15 + i] == '\n' ? '_' : (char)d[15 + i];
    ftpk_buf_init(&b);
    if (ftpk_facts(&b, &st, mask, name, nn, 0) == FTPK_OK) {
        len = b.n - 2;
        if (ftpk_mlsx_parse((const uint8_t*)b.p, len, &e) != FTPK_OK)
            fz_die("formatted facts do not parse");
        if (e.namen != nn || memcmp(e.name, name, nn))
            fz_die("name changed in the round trip");
        if ((mask & FTPK_F_TYPE) && e.type != (st.type == FTPK_T_OTHER ? FTPK_T_OTHER : st.type))
            fz_die("type changed");
        if ((mask & FTPK_F_SIZE) && st.type == FTPK_T_FILE && (!(e.have & FTPK_F_SIZE) || e.size != st.size))
            fz_die("size changed");
        if ((mask & FTPK_F_MODIFY) && (!(e.have & FTPK_F_MODIFY) || e.mtime != st.mtime))
            fz_die("modify changed");
        if ((mask & FTPK_F_MODE) && (!(e.have & FTPK_F_MODE) || e.mode != st.mode))
            fz_die("mode changed");
        if ((mask & FTPK_F_PERM) && (e.permn != strlen(perm) || memcmp(e.perm, perm, e.permn)))
            fz_die("perm changed");
    }
    ftpk_buf_free(&b);
}

static void one_pwd(const uint8_t* d, size_t n, uint32_t split)
{
    ftpk_buf_t b;
    char path[1024], out[1100];
    size_t i, pn = n < 1000 ? n : 1000, on = 0;
    const char* t;
    size_t tn, used = 0;
    ftpk_rp_t rp;
    for (i = 0; i < pn; i++)
        path[i] = d[i] == 0 || d[i] == '\r' || d[i] == '\n' || d[i] == 0xFF ? '"' : (char)d[i];
    ftpk_buf_init(&b);
    ftpk_rp_init(&rp);
    if (ftpk_reply_path(&b, 257, path, pn, "is cwd") == FTPK_OK) {
        if (ftpk_rp_feed(&rp, (const uint8_t*)b.p, b.n, &used) == FTPK_OK) {
            ftpk_rp_last(&rp, &t, &tn);
            if (used != b.n || rp.code != 257)
                fz_die("PWD reply not read whole");
            if (ftpk_pwd_parse((const uint8_t*)t, tn, out, sizeof out, &on) != FTPK_OK || on != pn || memcmp(out, path, pn))
                fz_die("PWD path changed");
            if (pn && ftpk_pwd_parse((const uint8_t*)t, tn, out, 1 + split % pn, &on) != FTPK_ELONG)
                fz_die("PWD cap not honoured");
        } else
            fz_die("formatted PWD reply rejected");
    }
    ftpk_rp_free(&rp);
    ftpk_buf_free(&b);
}

static void one_built(const uint8_t* d, size_t n, uint32_t split)
{
    ftpk_buf_t b;
    size_t i, used = 0;
    if (n < 4)
        return;
    ftpk_buf_init(&b);
    if (d[0] & 1) {
        size_t line = 8185u + d[1] % 12u, lines = d[2] % 12u, k;
        int bad = ftpk_buf_put(&b, "250-", 4);
        for (k = 0; !bad && k < lines; k++) {
            if (ftpk_buf_reserve(&b, line + 2))
                break;
            memset(b.p + b.n, ' ', line);
            b.n += line;
            bad = ftpk_buf_put(&b, "\r\n", 2);
        }
        if (!bad && !ftpk_buf_put(&b, "250 end\r\n", 9))
            one_reply((const uint8_t*)b.p, b.n, split);
    } else if (ftpk_reply(&b, 100 + d[1] % 500, (const char*)d + 2, n - 2 < 2000 ? n - 2 : 2000) == FTPK_OK) {
        ftpk_rp_t rp;
        ftpk_rp_init(&rp);
        for (i = 0; i < b.n && b.p[i]; i++)
            ;
        if (i == b.n && (ftpk_rp_feed(&rp, (const uint8_t*)b.p, b.n, &used) != FTPK_OK || used != b.n || rp.code != 100 + d[1] % 500))
            fz_die("formatted reply not read back");
        ftpk_rp_free(&rp);
        one_reply((const uint8_t*)b.p, b.n, split);
    }
    ftpk_buf_free(&b);
}

static int ref_fact(const uint8_t* s, size_t n)
{
    static const char* const names[] = { "type", "size", "modify", "perm", "unique", "unix.mode" };
    int k;
    for (k = 0; k < 6; k++) {
        size_t j, ln = strlen(names[k]);
        if (ln != n)
            continue;
        for (j = 0; j < ln; j++) {
            int c = s[j] >= 'A' && s[j] <= 'Z' ? s[j] + 32 : s[j];
            if (c != names[k][j])
                break;
        }
        if (j == ln)
            return 1 << k;
    }
    return 0;
}

// Listing output for any stat, the fact list and REST parsers, and the time round trip
static void one_stat(const uint8_t* d, size_t n)
{
    static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    ftpk_stat_t st;
    ftpk_buf_t b;
    char tv[15];
    int64_t now, back, want;
    size_t i, start;
    unsigned m = 0;
    uint64_t off = 0, ref = 0;
    int rc;
    if (n < 40)
        return;
    memset(&st, 0, sizeof st);
    st.type = d[0] % 8;
    memcpy(&st.mode, d + 1, 4);
    memcpy(&st.nlink, d + 5, 4);
    memcpy(&st.size, d + 9, 8);
    memcpy(&st.mtime, d + 17, 8);
    memcpy(&st.dev, d + 25, 6);
    st.perm = d[31] & 1 ? "rl" : NULL;
    now = 1700000000 + d[32];
    d += 40;
    n -= 40;
    ftpk_buf_init(&b);
    if (ftpk_list_line(&b, &st, now, (const char*)d, n, 0) == FTPK_OK) {
        const char* p = (const char*)b.p;
        int found = 0;
        if (b.n < n + 2 || memcmp(b.p + b.n - 2, "\r\n", 2) || memcmp(b.p + b.n - 2 - n, d, n))
            fz_die("list line lost its name");
        for (i = 0; i < 36; i += 3)
            for (start = 10; start + 3 < b.n - n; start++)
                found |= !memcmp(p + start, mon + i, 3);
        if (!found)
            fz_die("list line without a month");
    }
    b.n = 0;
    if (ftpk_facts(&b, &st, FTPK_F_ALL, (const char*)d, n, FTPK_FMT_LEAD) == FTPK_OK
        && (b.n < n + 3 || memcmp(b.p + b.n - 2, "\r\n", 2) || memcmp(b.p + b.n - 2 - n, d, n)))
        fz_die("fact line lost its name");
    ftpk_buf_free(&b);
    for (start = 0, i = 0; i <= n; i++)
        if (i == n || d[i] == ';') {
            m |= (unsigned)ref_fact(d + start, i - start);
            start = i + 1;
        }
    if (ftpk_facts_parse(d, n) != m)
        fz_die("fact list differs from the model");
    rc = ftpk_rest_parse(d, n, &off);
    for (i = 0; i < n && d[i] >= '0' && d[i] <= '9'; i++)
        if (i < 19)
            ref = ref * 10 + (uint64_t)(d[i] - '0');
    if (!n || n > 19 || i != n)
        want = FTPK_EBAD;
    else
        want = ref > 9223372036854775807ull ? FTPK_ERANGE : FTPK_OK;
    if (rc != want || (rc == FTPK_OK && off != ref))
        fz_die("REST differs from the model");
    ftpk_time_val(tv, st.mtime);
    want = st.mtime < -62135596800LL ? -62135596800LL : st.mtime > 253402300799LL ? 253402300799LL : st.mtime;
    if (ftpk_time_parse((const uint8_t*)tv, 14, &back) != FTPK_OK || back != want)
        fz_die("time value does not round trip");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    uint32_t split;
    if (size < 2)
        return 0;
    split = data[1];
    switch (data[0] % 6) {
    case 0:
        one_reply(data + 2, size - 2, split);
        break;
    case 1:
        one_mlsx(data + 2, size - 2);
        break;
    case 2:
        one_facts(data + 2, size - 2);
        break;
    case 3:
        one_pwd(data + 2, size - 2, split);
        break;
    case 4:
        one_built(data + 2, size - 2, split);
        break;
    default:
        one_stat(data + 2, size - 2);
        break;
    }
    return 0;
}
