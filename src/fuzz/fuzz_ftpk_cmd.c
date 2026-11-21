#include "core/dyn-ftpk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(const char* why)
{
    fprintf(stderr, "fuzz_ftpk_cmd oracle: %s\n", why);
    abort();
}

typedef struct {
    int rc[64];
    size_t len[64], off[64];
    uint8_t bytes[32768];
    size_t nb;
    int nl;
} lines_t;

static void rec(lines_t* L, int rc, const uint8_t* p, size_t n)
{
    if (L->nl >= 64)
        return;
    L->rc[L->nl] = rc;
    L->off[L->nl] = L->nb;
    L->len[L->nl] = rc == FTPK_ELONG ? 0 : n;
    if (rc != FTPK_ELONG) {
        if (L->nb + n > sizeof L->bytes)
            fz_die("record overflow");
        memcpy(L->bytes + L->nb, p, n);
        L->nb += n;
    }
    L->nl++;
}

static void ref_lex(const uint8_t* in, size_t n, size_t cap, lines_t* L)
{
    uint8_t cur[512];
    size_t cn = 0, i = 0;
    int bad = 0, lng = 0;
    while (i < n && L->nl < 64) {
        uint8_t b = in[i];
        if (b == 0xFF) {
            if (i + 1 >= n)
                return;
            if (in[i + 1] == 0xFF) {
                if (cn < cap)
                    cur[cn++] = 0xFF;
                else
                    lng = 1;
                i += 2;
            } else if (in[i + 1] >= 251)
                i += 3;
            else if (in[i + 1] == 250) {
                size_t j = i + 2;
                while (j + 1 < n && !(in[j] == 0xFF && in[j + 1] == 240)) {
                    if (in[j] == 0xFF)
                        j++;
                    j++;
                }
                if (j + 1 >= n)
                    return;
                i = j + 2;
            } else
                i += 2;
            continue;
        }
        if (b == '\r') {
            if (i + 1 >= n)
                return;
            if (in[i + 1] == '\n') {
                rec(L, lng ? FTPK_ELONG : bad ? FTPK_EBAD : FTPK_OK, cur, cn);
                cn = 0;
                bad = lng = 0;
                i += 2;
                continue;
            }
            if (in[i + 1] == 0) {
                if (cn < cap)
                    cur[cn++] = '\r';
                else
                    lng = 1;
                i += 2;
                continue;
            }
            bad = 1;
            i++;
            continue;
        }
        if (b == '\n') {
            rec(L, lng ? FTPK_ELONG : FTPK_EBAD, cur, cn);
            cn = 0;
            bad = lng = 0;
            i++;
            continue;
        }
        if (cn < cap)
            cur[cn++] = b;
        else
            lng = 1;
        i++;
    }
}

static void kit_lex(const uint8_t* in, size_t n, size_t cap, const uint8_t* cuts, size_t ncuts, lines_t* L)
{
    uint8_t buf[512];
    ftpk_lex_t lx;
    size_t pos = 0, k = 0;
    ftpk_lex_init(&lx, buf, cap);
    while (pos < n && L->nl < 64) {
        size_t step = ncuts ? (size_t)(cuts[k++ % ncuts] % 23) + 1 : n - pos, used = 0, off = 0;
        if (step > n - pos)
            step = n - pos;
        while (off < step && L->nl < 64) {
            int rc = ftpk_lex_feed(&lx, in + pos + off, step - off, &used);
            if (used == 0 || used > step - off)
                fz_die("lexer used no input or overran");
            off += used;
            if (rc == FTPK_NEED) {
                if (off != step)
                    fz_die("NEED before input end");
                break;
            }
            if (lx.n > cap)
                fz_die("line over cap");
            rec(L, rc, lx.line, lx.n);
        }
        pos += step;
    }
}

static void same(const lines_t* a, const lines_t* b, const char* what)
{
    int i;
    if (a->nl != b->nl)
        fz_die(what);
    for (i = 0; i < a->nl; i++)
        if (a->rc[i] != b->rc[i] || a->len[i] != b->len[i] || memcmp(a->bytes + a->off[i], b->bytes + b->off[i], a->len[i]))
            fz_die(what);
}

static void check_cmd(const uint8_t* p, size_t n)
{
    ftpk_cmd_t c;
    size_t i;
    int rc = ftpk_cmd_parse(p, n, &c);
    if (rc != FTPK_OK)
        return;
    if (!c.name[0] || strlen(c.name) > 4)
        fz_die("verb length");
    for (i = 0; c.name[i]; i++)
        if (c.name[i] < 'A' || c.name[i] > 'Z')
            fz_die("verb not upper alpha");
    if (c.verb && strcmp(ftpk_verb_name(c.verb), c.name))
        fz_die("verb table mismatch");
    if (c.has_arg) {
        if (c.arg != p + strlen(c.name) + 1 || c.argn != n - strlen(c.name) - 1)
            fz_die("argument span");
        for (i = 0; i < c.argn; i++)
            if (c.arg[i] < 0x20 || c.arg[i] == 0x7F)
                fz_die("control byte in argument");
    } else if (n != strlen(c.name))
        fz_die("trailing bytes without argument");
}

static void check_reply(const uint8_t* p, size_t n, int code)
{
    ftpk_buf_t b;
    uint8_t lb[16384];
    ftpk_lex_t lx;
    size_t off = 0, used;
    int lines = 0, last = 0;
    ftpk_buf_init(&b);
    if (ftpk_reply(&b, code, (const char*)p, n) != FTPK_OK)
        fz_die("reply format failed");
    ftpk_lex_init(&lx, lb, sizeof lb);
    while (off < b.n) {
        int rc = ftpk_lex_feed(&lx, (const uint8_t*)b.p + off, b.n - off, &used);
        off += used;
        if (rc == FTPK_NEED)
            fz_die("reply without final CRLF");
        if (rc != FTPK_OK)
            fz_die("reply line does not re-lex");
        if (last)
            fz_die("text after the final reply line");
        if (lines == 0 && (lx.n < 4 || memcmp(lx.line, b.p, 3) || (lx.line[3] != ' ' && lx.line[3] != '-')))
            fz_die("first line code");
        if (lines > 0 && lx.n && lx.line[0] >= '0' && lx.line[0] <= '9' && (lx.n < 4 || memcmp(lx.line, b.p, 3) || lx.line[3] != ' '))
            fz_die("intermediate line starts with a digit");
        if (lx.n >= 4 && !memcmp(lx.line, b.p, 3) && lx.line[3] == ' ')
            last = 1;
        lines++;
    }
    if (!last)
        fz_die("no final reply line");
    ftpk_buf_free(&b);
}

static void check_ascii(const uint8_t* p, size_t n, const uint8_t* cuts, size_t nc)
{
    uint8_t *o, *x;
    if (n > (1u << 24))
        return;
    o = (uint8_t*)malloc(2 * n + 2);
    x = (uint8_t*)malloc(2 * n + 2);
    uint8_t* y = (uint8_t*)malloc(n + 2);
    ftpk_ascii_t s1 = { 0 }, s2 = { 0 }, s3 = { 0 };
    size_t on = 0, xn = 0, yn = 0, pos = 0, k = 0, i;
    if (!o || !x || !y)
        fz_die("oom");
    while (pos < n) {
        size_t st = nc ? (size_t)cuts[k++ % nc] % 7 + 1 : n;
        if (st > n - pos)
            st = n - pos;
        on += ftpk_ascii_out(&s1, p + pos, st, o + on);
        pos += st;
    }
    for (i = 0; i < on; i++)
        if (o[i] == '\n' && (i == 0 || o[i - 1] != '\r'))
            fz_die("bare LF after TYPE A out");
    pos = 0;
    while (pos < on) {
        size_t st = nc ? (size_t)cuts[k++ % nc] % 5 + 1 : on;
        if (st > on - pos)
            st = on - pos;
        xn += ftpk_ascii_in(&s2, o + pos, st, x + xn);
        pos += st;
    }
    xn += ftpk_ascii_in_end(&s2, x + xn);
    yn = ftpk_ascii_in(&s3, p, n, y);
    yn += ftpk_ascii_in_end(&s3, y + yn);
    if (xn != yn || memcmp(x, y, xn))
        fz_die("in(out(x)) != in(x)");
    free(o);
    free(x);
    free(y);
}

static void check_addr(const uint8_t* p, size_t n)
{
    ftpk_addr_t a, b;
    char t[128];
    size_t k;
    uint16_t port;
    int rc;
    if (ftpk_port_parse(p, n, &a) == FTPK_OK) {
        k = ftpk_port_format(t, sizeof t, &a);
        if (!k || ftpk_port_parse((const uint8_t*)t, k, &b) != FTPK_OK || memcmp(&a, &b, sizeof a))
            fz_die("PORT round trip");
        k = ftpk_pasv_format(t, sizeof t, a.ip, a.port);
        if (!k || ftpk_pasv_parse((const uint8_t*)t, k, &b) != FTPK_OK || memcmp(&a, &b, sizeof a))
            fz_die("PASV round trip");
    }
    rc = ftpk_eprt_parse(p, n, &a);
    if (rc == FTPK_OK) {
        if ((a.fam != 4 && a.fam != 6) || a.port == 0)
            fz_die("EPRT fields");
        k = ftpk_eprt_format(t, sizeof t, &a);
        if (!k || ftpk_eprt_parse((const uint8_t*)t, k, &b) != FTPK_OK || memcmp(&a, &b, sizeof a))
            fz_die("EPRT round trip");
        k = ftpk_epsv_format(t, sizeof t, a.port);
        if (!k || ftpk_epsv_parse((const uint8_t*)t, k, &port) != FTPK_OK || port != a.port)
            fz_die("EPSV round trip");
    }
    rc = ftpk_epsv_arg(p, n);
    if (rc != FTPK_EBAD && rc != FTPK_ERANGE && (rc < 0 || rc > 3))
        fz_die("EPSV argument");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    lines_t a, b, c;
    size_t cap, nc, n, i;
    const uint8_t *cuts, *in;
    if (size < 3)
        return 0;
    cap = (size_t)data[0] % 64 + 1;
    if (data[0] & 0x80)
        cap = 512;
    nc = data[1] % 8;
    if (2 + nc > size)
        return 0;
    cuts = data + 2;
    in = data + 2 + nc;
    n = size - 2 - nc;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    memset(&c, 0, sizeof c);
    ref_lex(in, n, cap, &a);
    kit_lex(in, n, cap, cuts, nc, &b);
    kit_lex(in, n, cap, NULL, 0, &c);
    if (a.nl < 64) {
        same(&a, &b, "chunked lexer differs from the reference model");
        same(&a, &c, "one-shot lexer differs from the reference model");
    }
    for (i = 0; i < (size_t)c.nl; i++)
        if (c.rc[i] == FTPK_OK)
            check_cmd(c.bytes + c.off[i], c.len[i]);
    check_cmd(in, n);
    check_reply(in, n > 2048 ? 2048 : n, 100 + data[0] % 900);
    check_ascii(in, n, cuts, nc);
    check_addr(in, n);
    return 0;
}
