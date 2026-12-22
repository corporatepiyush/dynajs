#include "core/dyn-ftpk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(const char* why)
{
    fprintf(stderr, "fuzz_ftpk_path oracle: %s\n", why);
    abort();
}

static int ref_utf8(const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t cp = 0;
        size_t len, k;
        if (p[i] < 0x80) {
            i++;
            continue;
        }
        len = (p[i] & 0xE0) == 0xC0 ? 2 : (p[i] & 0xF0) == 0xE0 ? 3 : (p[i] & 0xF8) == 0xF0 ? 4 : 0;
        if (!len || i + len > n)
            return 0;
        cp = p[i] & (len == 2 ? 0x1Fu : len == 3 ? 0x0Fu : 0x07u);
        for (k = 1; k < len; k++) {
            if ((p[i + k] & 0xC0) != 0x80)
                return 0;
            cp = cp << 6 | (p[i + k] & 0x3Fu);
        }
        if (cp < (len == 2 ? 0x80u : len == 3 ? 0x800u : 0x10000u) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        i += len;
    }
    return 1;
}

typedef struct {
    size_t off[2100], len[2100];
    int n;
} stk_t;

static size_t joined(const stk_t* s)
{
    size_t t = 0;
    int i;
    if (!s->n)
        return 1;
    for (i = 0; i < s->n; i++)
        t += 1 + s->len[i];
    return t;
}

static int ref_walk(stk_t* s, const uint8_t* base, const uint8_t* p, size_t n, size_t cap)
{
    size_t i = 0;
    while (i < n) {
        size_t st;
        while (i < n && p[i] == '/')
            i++;
        st = i;
        while (i < n && p[i] != '/')
            i++;
        if (i == st)
            continue;
        if (i - st == 1 && p[st] == '.')
            continue;
        if (i - st == 2 && p[st] == '.' && p[st + 1] == '.') {
            if (!s->n)
                return FTPK_EESCAPE;
            s->n--;
            continue;
        }
        if (i - st > FTPK_NAME_MAX)
            return FTPK_ELONG;
        if (s->n >= 2100)
            return FTPK_ELONG;
        s->off[s->n] = (size_t)(p + st - base);
        s->len[s->n] = i - st;
        s->n++;
        if (joined(s) >= cap)
            return FTPK_ELONG;
    }
    return FTPK_OK;
}

static int ref_resolve(const char* cwd, size_t cwdn, const uint8_t* arg, size_t argn, size_t cap, char* out, size_t* on)
{
    static uint8_t both[2 * 8192 + 2];
    static stk_t s;
    size_t i, o = 0;
    int rc;
    for (i = 0; i < argn; i++)
        if (arg[i] < 0x20 || arg[i] == 0x7F)
            return FTPK_EBAD;
    if (!ref_utf8(arg, argn))
        return FTPK_EBAD;
    memcpy(both, cwd, cwdn);
    memcpy(both + cwdn, arg, argn);
    s.n = 0;
    if (!(argn && arg[0] == '/')) {
        rc = ref_walk(&s, both, both, cwdn, cap);
        if (rc)
            return rc;
    }
    rc = ref_walk(&s, both, both + cwdn, argn, cap);
    if (rc)
        return rc;
    if (!s.n)
        out[o++] = '/';
    for (i = 0; i < (size_t)s.n; i++) {
        out[o++] = '/';
        memcpy(out + o, both + s.off[i], s.len[i]);
        o += s.len[i];
    }
    out[o] = 0;
    *on = o;
    return FTPK_OK;
}

static void invariants(const char* p, size_t n)
{
    size_t i;
    if (!n || p[0] != '/' || strlen(p) != n)
        fz_die("result not absolute or NUL inside");
    if (n > 1 && p[n - 1] == '/')
        fz_die("trailing slash");
    for (i = 0; i + 1 < n; i++)
        if (p[i] == '/' && p[i + 1] == '/')
            fz_die("empty component");
    for (i = 0; i < n; i++)
        if ((uint8_t)p[i] < 0x20 || p[i] == 0x7F)
            fz_die("control byte in result");
    if (strstr(p, "/../") || strstr(p, "/./") || (n >= 3 && !strcmp(p + n - 3, "/..")) || (n >= 2 && !strcmp(p + n - 2, "/.")))
        fz_die("dot segment in result");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static char out[8200], ref[8200], again[8200];
    size_t cap, cut, cwdn, argn, on = 0, rn = 0, an = 0;
    char cwd[8200];
    const uint8_t* arg;
    int rc, rr;
    if (size < 2 || size > 8000)
        return 0;
    cap = data[0] & 0x80 ? FTPK_PATH_MAX : (size_t)(data[0] & 0x7F) + 2;
    cut = data[1] % (size - 1);
    if (ftpk_path_resolve("/", 1, data + 2, cut > size - 2 ? 0 : cut, cwd, sizeof cwd, &cwdn) != FTPK_OK) {
        cwd[0] = '/';
        cwd[1] = 0;
        cwdn = 1;
    }
    arg = data + 2 + (cut > size - 2 ? 0 : cut);
    argn = size - 2 - (size_t)(arg - data - 2);
    rc = ftpk_path_resolve(cwd, cwdn, arg, argn, out, cap, &on);
    rr = ref_resolve(cwd, cwdn, arg, argn, cap, ref, &rn);
    if (rc != rr)
        fz_die("result code differs from the reference model");
    if (ftpk_utf8_valid(arg, argn) != ref_utf8(arg, argn))
        fz_die("UTF-8 validator differs from the reference");
    if (rc != FTPK_OK)
        return 0;
    if (on != rn || memcmp(out, ref, on))
        fz_die("path differs from the reference model");
    if (on >= cap)
        fz_die("result over cap");
    invariants(out, on);
    if (ftpk_path_resolve("/", 1, (const uint8_t*)out, on, again, sizeof again, &an) != FTPK_OK || an != on || memcmp(again, out, on))
        fz_die("resolve is not idempotent");
    if (ftpk_path_resolve(out, on, (const uint8_t*)"", 0, again, sizeof again, &an) != FTPK_OK || an != on || memcmp(again, out, on))
        fz_die("empty argument does not yield cwd");
    {
        size_t b = ftpk_path_base(out, on);
        if (b == 0 || out[b - 1] != '/' || memchr(out + b, '/', on - b))
            fz_die("basename split");
    }
    {
        int64_t t = (((int64_t)data[0] << 24) | ((int64_t)data[1] << 16) | ((int64_t)(size > 2 ? data[2] : 0) << 8)) % 253402300799LL, back = 0;
        char tv[15];
        ftpk_time_val(tv, t);
        if (ftpk_time_parse((const uint8_t*)tv, 14, &back) != FTPK_OK || back != t)
            fz_die("time-val round trip");
        if (ftpk_time_parse(arg, argn, &back) == FTPK_OK) {
            ftpk_time_val(tv, back);
            if (memcmp(tv, arg, 14) && !(arg[12] == '6' && arg[13] == '0'))
                fz_die("time-val parse/format mismatch");
        }
    }
    return 0;
}
