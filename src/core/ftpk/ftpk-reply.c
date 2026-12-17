#include "../dyn-ftpk.h"

#include <string.h>

static int digit(uint8_t c)
{
    return c >= '0' && c <= '9';
}

void ftpk_rp_init(ftpk_rp_t* r)
{
    ftpk_buf_init(&r->text);
    r->line = 0;
    r->code = r->done = 0;
}

void ftpk_rp_reset(ftpk_rp_t* r)
{
    r->text.n = 0;
    r->text.oom = 0;
    r->line = 0;
    r->code = r->done = 0;
}

void ftpk_rp_free(ftpk_rp_t* r)
{
    ftpk_buf_free(&r->text);
    ftpk_rp_reset(r);
}

static int rp_line(ftpk_rp_t* r)
{
    const uint8_t* l;
    size_t n = r->text.n - r->line;
    int code = 0;
    if (n && r->text.p[r->text.n - 1] == '\r') {
        r->text.n--;
        n--;
    }
    l = (const uint8_t*)r->text.p + r->line;
    if (n >= 3 && digit(l[0]) && digit(l[1]) && digit(l[2]))
        code = (l[0] - '0') * 100 + (l[1] - '0') * 10 + (l[2] - '0');
    if (!r->code) {
        if (code < 100 || code > 599 || (n > 3 && l[3] != ' ' && l[3] != '-'))
            return FTPK_EBAD;
        r->code = code;
        if (n <= 3 || l[3] == ' ') {
            r->done = 1;
            return FTPK_OK;
        }
    } else if (code == r->code && n > 3 && l[3] == ' ') {
        r->done = 1;
        return FTPK_OK;
    }
    if (ftpk_buf_put(&r->text, "\n", 1))
        return FTPK_ENOMEM;
    r->line = r->text.n;
    return FTPK_NEED;
}

int ftpk_rp_feed(ftpk_rp_t* r, const uint8_t* in, size_t n, size_t* used)
{
    size_t i = 0;
    *used = 0;
    if (r->done)
        return FTPK_OK;
    while (i < n) {
        const uint8_t* nl = (const uint8_t*)memchr(in + i, '\n', n - i);
        size_t k = nl ? (size_t)(nl - (in + i)) : n - i;
        int rc;
        if (memchr(in + i, 0, k))
            return FTPK_EBAD;
        if (k > FTPK_REPLY_LINE_MAX - (r->text.n - r->line) || r->text.n > FTPK_REPLY_MAX || k > FTPK_REPLY_MAX - r->text.n)
            return FTPK_ELONG;
        if (ftpk_buf_put(&r->text, in + i, k))
            return FTPK_ENOMEM;
        i += k;
        if (!nl)
            break;
        i++;
        rc = rp_line(r);
        if (rc != FTPK_NEED) {
            *used = i;
            return rc;
        }
    }
    *used = i;
    return FTPK_NEED;
}

void ftpk_rp_last(const ftpk_rp_t* r, const char** text, size_t* n)
{
    size_t len = r->text.n - r->line;
    size_t skip = len > 4 ? 4 : len;
    *text = r->text.p ? r->text.p + r->line + skip : "";
    *n = len - skip;
}

int ftpk_pwd_parse(const uint8_t* s, size_t n, char* out, size_t cap, size_t* outn)
{
    size_t i, k = 0;
    if (!n || !cap || s[0] != '"')
        return FTPK_EBAD;
    for (i = 1; i < n; i++) {
        if (s[i] == '"') {
            if (i + 1 >= n || s[i + 1] != '"') {
                out[k] = 0;
                *outn = k;
                return FTPK_OK;
            }
            i++;
        }
        if (k + 1 >= cap)
            return FTPK_ELONG;
        out[k++] = (char)s[i];
    }
    return FTPK_EBAD;
}

static int word(const uint8_t* s, size_t n, const char* w, int prefix)
{
    size_t i, wn = strlen(w);
    if (n < wn || (!prefix && n != wn))
        return 0;
    for (i = 0; i < wn; i++) {
        uint8_t a = s[i], b = (uint8_t)w[i];
        if (a >= 'A' && a <= 'Z')
            a = (uint8_t)(a + 32);
        if (b >= 'A' && b <= 'Z')
            b = (uint8_t)(b + 32);
        if (a != b)
            return 0;
    }
    return 1;
}

static int number(const uint8_t* s, size_t n, unsigned base, uint64_t max, uint64_t* out)
{
    uint64_t v = 0;
    size_t i;
    if (!n)
        return -1;
    for (i = 0; i < n; i++) {
        unsigned d = (unsigned)s[i] - '0';
        if (d >= base || v > (max - d) / base)
            return -1;
        v = v * base + d;
    }
    *out = v;
    return 0;
}

static uint8_t type_of(const uint8_t* v, size_t n)
{
    if (word(v, n, "file", 0))
        return FTPK_T_FILE;
    if (word(v, n, "dir", 0))
        return FTPK_T_DIR;
    if (word(v, n, "cdir", 0))
        return FTPK_T_CDIR;
    if (word(v, n, "pdir", 0))
        return FTPK_T_PDIR;
    if (word(v, n, "OS.unix=slink", 1) || word(v, n, "OS.unix=symlink", 1))
        return FTPK_T_LINK;
    return FTPK_T_OTHER;
}

static void fact(ftpk_mlsx_t* e, const uint8_t* k, size_t kn, const uint8_t* v, size_t vn)
{
    uint64_t u;
    int64_t t;
    if (word(k, kn, "type", 0)) {
        e->type = type_of(v, vn);
        e->have |= FTPK_F_TYPE;
    } else if (word(k, kn, "size", 0)) {
        if (!number(v, vn, 10, UINT64_MAX, &u)) {
            e->size = u;
            e->have |= FTPK_F_SIZE;
        }
    } else if (word(k, kn, "modify", 0)) {
        if (ftpk_time_parse(v, vn, &t) == FTPK_OK) {
            e->mtime = t;
            e->have |= FTPK_F_MODIFY;
        }
    } else if (word(k, kn, "perm", 0)) {
        e->perm = v;
        e->permn = vn;
        e->have |= FTPK_F_PERM;
    } else if (word(k, kn, "UNIX.mode", 0)) {
        if (!number(v, vn, 8, 0177777, &u)) {
            e->mode = (uint32_t)u;
            e->have |= FTPK_F_MODE;
        }
    }
}

int ftpk_mlsx_parse(const uint8_t* s, size_t n, ftpk_mlsx_t* e)
{
    size_t i = 0;
    memset(e, 0, sizeof *e);
    if (!n || memchr(s, 0, n) || memchr(s, '\r', n) || memchr(s, '\n', n))
        return FTPK_EBAD;
    while (i < n && s[i] != ' ') {
        const uint8_t* semi = (const uint8_t*)memchr(s + i, ';', n - i);
        const uint8_t* eq;
        size_t len;
        if (!semi)
            return FTPK_EBAD;
        len = (size_t)(semi - (s + i));
        eq = (const uint8_t*)memchr(s + i, '=', len);
        if (!eq || eq == s + i || memchr(s + i, ' ', len))
            return FTPK_EBAD;
        fact(e, s + i, (size_t)(eq - (s + i)), eq + 1, (size_t)(semi - eq - 1));
        i += len + 1;
    }
    if (i >= n || n - i < 2)
        return FTPK_EBAD;
    e->name = s + i + 1;
    e->namen = n - i - 1;
    return FTPK_OK;
}

int ftpk_name_is_leaf(const uint8_t* s, size_t n)
{
    if (!n || memchr(s, '/', n))
        return 0;
    return !(s[0] == '.' && (n == 1 || (n == 2 && s[1] == '.')));
}
