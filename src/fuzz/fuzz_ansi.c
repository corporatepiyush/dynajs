#include "../../tests/term/ansi-model.h"
#include "dyn-vtparse.h"

#include <sanitizer/allocator_interface.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXIN 4096

typedef struct {
    vtp_event_t ev[8];
    uint8_t dat[8][MAXIN * 4 + 64];
    int n, other, text;
} got_t;

static const char* cur_what = "";

static void die(const char* m)
{
    fprintf(stderr, "oracle: %s (%s)\n", m, cur_what);
    abort();
}

static void on_got(void* ud, const vtp_event_t* e)
{
    got_t* g = (got_t*)ud;
    if (e->kind == VTP_TEXT)
        g->text++;
    else if (!(e->kind == VTP_EXEC && (e->final == '\n' || e->final == '\t')))
        g->other++;
    if (g->n < 8) {
        g->ev[g->n] = *e;
        if (e->data && e->len <= sizeof g->dat[0]) {
            memcpy(g->dat[g->n], e->data, e->len);
            g->ev[g->n].data = g->dat[g->n];
        }
    }
    g->n++;
}

static void parse(const uint8_t* p, size_t n, got_t* g)
{
    vtp_t* v = vtp_new(NULL);
    memset(g, 0, sizeof *g);
    (void)vtp_feed(v, p, n, on_got, g);
    vtp_finish(v, on_got, g);
    vtp_free(v);
}

static const uint8_t* take(const uint8_t** p, size_t* n, size_t k)
{
    const uint8_t* r = *p;
    if (k > *n)
        k = *n;
    *p += k;
    *n -= k;
    return r;
}

static unsigned u8(const uint8_t** p, size_t* n)
{
    unsigned v = 0;
    if (*n) {
        v = **p;
        (*p)++;
        (*n)--;
    }
    return v;
}

static unsigned u16(const uint8_t** p, size_t* n)
{
    unsigned lo = u8(p, n);
    return lo | (u8(p, n) << 8);
}

static ptrdiff_t out_check(const char* what, ptrdiff_t need, char* buf, size_t bufcap, ptrdiff_t (*call)(char*, size_t, const void*), const void* arg)
{
    static char part[MAXIN * 4 + 128];
    ptrdiff_t again;
    size_t cap, k;
    cur_what = what;
    if (need < 0) {
        again = call(buf, bufcap, arg);
        if (again != need)
            die(what);
        return need;
    }
    if ((size_t)need >= bufcap)
        die("encoder output larger than the harness buffer");
    cap = (size_t)need / 2;
    memset(buf, 0xA5, bufcap);
    again = call(buf, cap, arg);
    if (again != need)
        die("a short buffer changes the answer");
    for (k = cap; k < bufcap; k++)
        if ((uint8_t)buf[k] != 0xA5)
            die("write past the cap");
    memcpy(part, buf, cap);
    memset(buf, 0xA5, bufcap);
    again = call(buf, (size_t)need, arg);
    if (again != need)
        die("size query differs from the write");
    for (k = (size_t)need; k < bufcap; k++)
        if ((uint8_t)buf[k] != 0xA5)
            die("write past the size");
    if (memcmp(part, buf, cap))
        die("a short write is not a prefix of the full output");
    return need;
}

typedef struct {
    int a, b, c, d;
    const char *s, *t, *u;
    size_t sn, tn, un;
    const uint8_t* data;
    unsigned fl;
    const ansi_style_t* st;
    ansi_profile_t pr;
    const char* const* schemes;
} args_t;

static ptrdiff_t c_to(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_cursor_to(o, c, a->a, a->b); }
static ptrdiff_t c_move(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_cursor_move(o, c, a->a, a->b); }
static ptrdiff_t c_col(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_cursor_col(o, c, a->a); }
static ptrdiff_t c_ech(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_erase_chars(o, c, a->a); }
static ptrdiff_t c_scroll(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_scroll(o, c, a->a); }
static ptrdiff_t c_region(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_scroll_region(o, c, a->a, a->b); }
static ptrdiff_t c_mode(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_mode(o, c, a->a, a->b, a->c); }
static ptrdiff_t c_shape(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_cursor_shape(o, c, a->a); }
static ptrdiff_t c_prog(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_progress(o, c, a->a, a->b); }
static ptrdiff_t c_sgr(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_sgr(o, c, a->st, a->pr); }
static ptrdiff_t c_link(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_link_open(o, c, a->s, a->sn, a->t, a->tn, a->schemes); }
static ptrdiff_t c_n9(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_notify9(o, c, a->s, a->sn); }
static ptrdiff_t c_n777(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_notify777(o, c, a->s, a->sn, a->t, a->tn); }
static ptrdiff_t c_mark(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_mark(o, c, a->a, a->b, a->s, a->sn); }
static ptrdiff_t c_cwd(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_cwd(o, c, a->t, a->tn, a->s, a->sn); }
static ptrdiff_t c_clip(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_clip_write(o, c, a->s, a->sn, a->data, a->un); }
static ptrdiff_t c_san(char* o, size_t c, const void* v) { const args_t* a = v; return ansi_sanitize(o, c, a->data, a->un, a->fl); }

static int in_range(int v, int lo, int hi)
{
    return v >= lo && v <= hi;
}

static void expect_csi(const char* what, const char* buf, ptrdiff_t n, const char* want)
{
    if (n < 0 || (size_t)n != strlen(want) || memcmp(buf, want, (size_t)n)) {
        fprintf(stderr, "oracle: %s: got %.*s want %s\n", what, n < 0 ? 0 : (int)n, buf, want);
        abort();
    }
}

static int b64val(int c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c + 4 : c == '+' ? 62 : c == '/' ? 63 : -1;
}

static int utf8_ok(const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t b = p[i], lo = 0x80, hi = 0xbf;
        int need;
        if (b < 0x80) {
            i++;
            continue;
        }
        if (b < 0xc2 || b > 0xf4)
            return 0;
        need = b < 0xe0 ? 1 : b < 0xf0 ? 2 : 3;
        if (b == 0xe0)
            lo = 0xa0;
        if (b == 0xed)
            hi = 0x9f;
        if (b == 0xf0)
            lo = 0x90;
        if (b == 0xf4)
            hi = 0x8f;
        i++;
        for (int k = 0; k < need; k++, i++, lo = 0x80, hi = 0xbf)
            if (i >= n || p[i] < lo || p[i] > hi)
                return 0;
    }
    return 1;
}

static int text_ok(const uint8_t* p, size_t n)
{
    size_t i;
    if (!utf8_ok(p, n))
        return 0;
    for (i = 0; i < n; i++)
        if (p[i] < 0x20 || p[i] == 0x7f || (p[i] == 0xc2 && i + 1 < n && p[i + 1] >= 0x80 && p[i + 1] < 0xa0))
            return 0;
    return 1;
}

static int digits_prefix(const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n && p[i] >= '0' && p[i] <= '9')
        i++;
    return i > 0 && (i == n || p[i] == ';');
}

static void check_sgr(const got_t* g, int depth, unsigned caps)
{
    const vtp_event_t* e;
    int i = 0, np;
    if (g->n != 1 || g->ev[0].kind != VTP_CSI || g->ev[0].final != 'm' || g->ev[0].priv || g->ev[0].ninter)
        die("sgr is not one CSI m");
    e = &g->ev[0];
    np = e->nparams;
    if (np < 1 || e->params[0] != 0)
        die("sgr does not start with a reset");
    for (i = 1; i < np; i++) {
        int v = e->params[i];
        if (v == 4 && (i + 1 < np) && ((e->colon >> (i + 1)) & 1)) {
            if (!(caps & ANSI_CAP_UL_STYLES) || e->params[i + 1] < 0 || e->params[i + 1] > 5)
                die("underline style form");
            i++;
            continue;
        }
        if (v == 38 || v == 48 || v == 58) {
            int kind, k, cnt;
            int cl = (i + 1 < np) && ((e->colon >> (i + 1)) & 1);
            if (v == 58 && (!(caps & ANSI_CAP_UL_COLOR) || depth == 0))
                die("underline colour emitted without the capability");
            if (depth == 0)
                die("colour emitted at depth 0");
            if (i + 1 >= np)
                die("truncated extended colour");
            kind = e->params[i + 1];
            if (kind == 5) {
                cnt = 1;
                if (depth < 8 && v != 58)
                    die("256-colour form below depth 8");
            } else if (kind == 2) {
                cnt = cl ? 4 : 3;
                if (depth < 24)
                    die("truecolor form below depth 24");
            } else
                die("unknown extended colour kind");
            if (i + 1 + cnt >= np)
                die("extended colour is short");
            for (k = 0; k < cnt; k++) {
                int x = e->params[i + 2 + k];
                if (k == 0 && cl && kind == 2) {
                    if (x != -1 && x < 0)
                        die("colour space");
                    continue;
                }
                if (x < 0 || x > 255)
                    die("colour channel out of range");
            }
            i += 1 + cnt;
            continue;
        }
        if (!((v >= 1 && v <= 9) || v == 53 || v == 39 || v == 49 || v == 59 || (v >= 30 && v <= 37) || (v >= 40 && v <= 47) || (v >= 90 && v <= 97) || (v >= 100 && v <= 107)))
            die("unknown sgr code");
        if (v == 53 && !(caps & ANSI_CAP_OVERLINE))
            die("overline emitted without the capability");
        if (depth == 0 && ((v >= 30 && v <= 37) || (v >= 40 && v <= 47) || (v >= 90 && v <= 97) || (v >= 100 && v <= 107)))
            die("colour emitted at depth 0");
    }
}

static void one(const uint8_t* data, size_t size)
{
    char buf[MAXIN * 4 + 128], want[96];
    const uint8_t* p = data + 1;
    size_t n = size - 1;
    got_t* g = (got_t*)malloc(sizeof *g);
    args_t a;
    ptrdiff_t k;
    unsigned x, y, z;
    memset(&a, 0, sizeof a);
    switch (data[0] & 15) {
    case 0:
    case 1: {
        size_t on;
        uint8_t* ref = (uint8_t*)malloc(MAXIN * 3 + 8);
        a.fl = u8(&p, &n) & 15;
        a.data = p;
        a.un = n > MAXIN ? MAXIN : n;
        k = out_check("sanitize size", c_san(NULL, 0, &a), buf, sizeof buf, c_san, &a);
        if (k < 0 || (size_t)k > 3 * a.un || (size_t)k > sizeof buf)
            die("sanitize bound");
        if (ref_san(p, a.un, a.fl, ref, &on)) {
            if ((size_t)k != on || memcmp(buf, ref, on))
                die("sanitize differs from the code point reference");
        }
        if (!scan_clean((const uint8_t*)buf, (size_t)k, a.fl) || !utf8_ok((const uint8_t*)buf, (size_t)k))
            die("sanitize left a control byte");
        parse((const uint8_t*)buf, (size_t)k, g);
        if (g->other)
            die("sanitized text parses as more than text");
        {
            char again[MAXIN * 4 + 128];
            a.data = (const uint8_t*)buf;
            a.un = (size_t)k;
            if (ansi_sanitize(again, sizeof again, a.data, a.un, a.fl) != k || memcmp(again, buf, (size_t)k))
                die("sanitize is not idempotent");
        }
        free(ref);
        break;
    }
    case 2:
        x = u16(&p, &n);
        y = u16(&p, &n);
        a.a = (int)x;
        a.b = (int)y;
        k = out_check("cursor_to", ansi_cursor_to(NULL, 0, a.a, a.b), buf, sizeof buf, c_to, &a);
        snprintf(want, sizeof want, "\x1b[%d;%dH", a.a, a.b);
        if (in_range(a.a, 1, 65535) && in_range(a.b, 1, 65535))
            expect_csi("cursor_to", buf, k, want);
        else if (k >= 0)
            die("cursor_to accepted an out-of-range value");
        a.a = "ABCDE"[x % 5];
        a.b = (int)(y % 70000);
        k = out_check("cursor_move", ansi_cursor_move(NULL, 0, a.a, a.b), buf, sizeof buf, c_move, &a);
        if (a.a != 'E' && a.b <= 65535) {
            snprintf(want, sizeof want, a.b ? "\x1b[%d%c" : "", a.b, a.a);
            expect_csi("cursor_move", buf, k, a.b ? want : "");
        } else if (k >= 0)
            die("cursor_move accepted a bad argument");
        a.a = (int)y - 3;
        k = out_check("cursor_col", ansi_cursor_col(NULL, 0, a.a), buf, sizeof buf, c_col, &a);
        if (in_range(a.a, 1, 65535)) {
            snprintf(want, sizeof want, "\x1b[%dG", a.a);
            expect_csi("cursor_col", buf, k, want);
        } else if (k >= 0)
            die("cursor_col accepted an out-of-range value");
        k = out_check("erase_chars", ansi_erase_chars(NULL, 0, a.a), buf, sizeof buf, c_ech, &a);
        if (in_range(a.a, 1, 65535)) {
            snprintf(want, sizeof want, "\x1b[%dX", a.a);
            expect_csi("erase_chars", buf, k, want);
        } else if (k >= 0)
            die("erase_chars accepted an out-of-range value");
        break;
    case 3:
        a.a = (int)u16(&p, &n) - 32768 + (int)(u8(&p, &n) & 1) * 40000;
        k = out_check("scroll", ansi_scroll(NULL, 0, a.a), buf, sizeof buf, c_scroll, &a);
        if (a.a >= -65535 && a.a <= 65535) {
            snprintf(want, sizeof want, a.a > 0 ? "\x1b[%dS" : "\x1b[%dT", a.a > 0 ? a.a : -a.a);
            expect_csi("scroll", buf, k, a.a ? want : "");
        } else if (k >= 0)
            die("scroll accepted an out-of-range value");
        a.a = (int)u16(&p, &n);
        a.b = (int)u16(&p, &n);
        k = out_check("scroll_region", ansi_scroll_region(NULL, 0, a.a, a.b), buf, sizeof buf, c_region, &a);
        if ((a.a == 0 && a.b == 0) || (a.a >= 1 && a.a < a.b && a.b <= 65535)) {
            if (k < 0)
                die("scroll_region refused a valid region");
        } else if (k >= 0)
            die("scroll_region accepted a bad region");
        break;
    case 4:
        a.a = (int)u16(&p, &n) % 10100;
        a.b = (int)(u8(&p, &n) & 1);
        a.c = (int)(u8(&p, &n) & 1);
        k = out_check("mode", ansi_mode(NULL, 0, a.a, a.b, a.c), buf, sizeof buf, c_mode, &a);
        if (in_range(a.a, 1, 9999)) {
            snprintf(want, sizeof want, "\x1b[%s%d%c", a.c ? "?" : "", a.a, a.b ? 'h' : 'l');
            expect_csi("mode", buf, k, want);
        } else if (k >= 0)
            die("mode accepted an out-of-range mode");
        a.a = (int)(u8(&p, &n) % 10) - 1;
        k = out_check("cursor_shape", ansi_cursor_shape(NULL, 0, a.a), buf, sizeof buf, c_shape, &a);
        if (in_range(a.a, 0, 6)) {
            snprintf(want, sizeof want, "\x1b[%d q", a.a);
            expect_csi("cursor_shape", buf, k, want);
        } else if (k >= 0)
            die("cursor_shape accepted a bad shape");
        a.a = (int)(u8(&p, &n) % 8) - 1;
        a.b = (int)(u8(&p, &n) % 110) - 4;
        k = out_check("progress", ansi_progress(NULL, 0, a.a, a.b), buf, sizeof buf, c_prog, &a);
        if (in_range(a.a, 0, 4) && in_range(a.b, 0, 100)) {
            if (k < 0)
                die("progress refused a valid state");
            parse((const uint8_t*)buf, (size_t)k, g);
            if (g->n != 1 || g->ev[0].kind != VTP_OSC || g->ev[0].term != VTP_TERM_ST)
                die("progress is not one OSC ST");
        } else if (k >= 0)
            die("progress accepted a bad argument");
        break;
    case 5: {
        ansi_style_t st;
        static const int depths[4] = { 0, 4, 8, 24 };
        memset(&st, 0, sizeof st);
        x = u16(&p, &n);
        st.attrs = (x & 0xffu) | (((x >> 8) % 7u) << ANSI_UL_SHIFT);
        for (y = 0; y < 3; y++) {
            ansi_color_t* c = y == 0 ? &st.fg : y == 1 ? &st.bg : &st.ul;
            c->kind = (uint8_t)(u8(&p, &n) % 3);
            c->a = (uint8_t)u8(&p, &n);
            c->b = (uint8_t)u8(&p, &n);
            c->c = (uint8_t)u8(&p, &n);
        }
        z = u16(&p, &n);
        a.st = &st;
        a.pr.depth = depths[z & 3];
        a.pr.caps = (z >> 2) & 15;
        k = out_check("sgr", ansi_sgr(NULL, 0, &st, a.pr), buf, sizeof buf, c_sgr, &a);
        if (k < 0) {
            if (((st.attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT) <= 5)
                die("sgr refused a valid style");
            break;
        }
        parse((const uint8_t*)buf, (size_t)k, g);
        check_sgr(g, a.pr.depth, a.pr.caps);
        break;
    }
    case 6: {
        static const char* const sch[] = { "https", "x-my", NULL };
        size_t un = u8(&p, &n) % 96, idn;
        const char* u;
        size_t i, bad = 0, scheme_ok = 0, cl;
        if (un > n)
            un = n;
        u = (const char*)take(&p, &n, un);
        idn = n > 40 ? 40 : n;
        a.s = u;
        a.sn = un;
        a.t = (const char*)p;
        a.tn = idn;
        a.schemes = (data[0] & 16) ? sch : NULL;
        k = out_check("link_open", ansi_link_open(NULL, 0, u, un, (const char*)p, idn, a.schemes), buf, sizeof buf, c_link, &a);
        for (i = 0; i < un; i++)
            if ((uint8_t)u[i] < 0x21 || (uint8_t)u[i] > 0x7e)
                bad = 1;
        for (i = 0; i < idn; i++)
            if (!((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= '0' && p[i] <= '9') || p[i] == '.' || p[i] == '_' || p[i] == '-'))
                bad = 1;
        for (cl = 0; cl < un && u[cl] != ':'; cl++)
            ;
        if (!un)
            bad = 1;
        if (cl < un && cl > 0) {
            static const char* const defs[] = { "http", "https", "mailto", "ftp", "ftps", "sftp", "ssh", "file", "tel", NULL };
            const char* const* lst = a.schemes ? a.schemes : defs;
            for (i = 0; lst[i]; i++) {
                size_t j;
                if (strlen(lst[i]) != cl)
                    continue;
                for (j = 0; j < cl; j++)
                    if ((u[j] | 0x20) != lst[i][j])
                        break;
                if (j == cl)
                    scheme_ok = 1;
            }
        }
        if (!scheme_ok)
            bad = 1;
        if (!bad && k < 0)
            die("link_open refused a valid link");
        if (bad && k >= 0)
            die("link_open accepted an invalid link");
        if (k >= 0) {
            parse((const uint8_t*)buf, (size_t)k, g);
            if (g->n != 1 || g->ev[0].kind != VTP_OSC || g->ev[0].term != VTP_TERM_ST || g->ev[0].len != 2 + (idn ? 3 + idn : 0) + 1 + un)
                die("link_open is not one OSC of the expected size");
            if (memcmp(g->ev[0].data + 2 + (idn ? 3 + idn : 0) + 1, u, un))
                die("link_open uri bytes differ");
        }
        break;
    }
    case 7: {
        size_t sn = n > 200 ? 200 : n;
        int ok9;
        a.s = (const char*)p;
        a.sn = sn;
        k = out_check("notify9", ansi_notify9(NULL, 0, a.s, sn), buf, sizeof buf, c_n9, &a);
        ok9 = sn > 0 && text_ok(p, sn) && !digits_prefix(p, sn);
        if (ok9 && k < 0)
            die("notify9 refused valid text");
        if (!ok9 && k >= 0)
            die("notify9 accepted invalid text");
        if (k >= 0) {
            parse((const uint8_t*)buf, (size_t)k, g);
            if (g->n != 1 || g->ev[0].kind != VTP_OSC || g->ev[0].len != sn + 2 || memcmp(g->ev[0].data + 2, p, sn))
                die("notify9 payload");
        }
        break;
    }
    case 8: {
        size_t tn = n > 60 ? 60 : n, bn;
        int okt, okb;
        a.s = (const char*)p;
        a.sn = tn;
        a.t = (const char*)p + tn;
        a.tn = n - tn > 100 ? 100 : n - tn;
        bn = a.tn;
        k = out_check("notify777", ansi_notify777(NULL, 0, a.s, tn, a.t, bn), buf, sizeof buf, c_n777, &a);
        okt = tn > 0 && text_ok(p, tn) && !memchr(p, ';', tn);
        okb = text_ok(p + tn, bn);
        if ((okt && okb) != (k >= 0))
            die("notify777 verdict");
        if (k >= 0) {
            parse((const uint8_t*)buf, (size_t)k, g);
            if (g->n != 1 || g->ev[0].kind != VTP_OSC || g->ev[0].len != 11 + tn + 1 + bn)
                die("notify777 payload");
        }
        break;
    }
    case 9: {
        size_t on = n > 40 ? 40 : n;
        int kind = "ABCDE"[u8(&p, &n) % 5], ex = (int)(u8(&p, &n) % 260) - 2, okm = 1;
        size_t i;
        on = n > 40 ? 40 : n;
        a.a = kind;
        a.b = ex;
        a.s = (const char*)p;
        a.sn = on;
        k = out_check("mark", ansi_mark(NULL, 0, kind, ex, a.s, on), buf, sizeof buf, c_mark, &a);
        if (kind == 'E')
            okm = 0;
        if (kind == 'D' ? !in_range(ex, -1, 255) : 0)
            okm = 0;
        if (kind != 'D' && ex != -1)
            okm = 0;
        for (i = 0; i < on; i++)
            if (!((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= '0' && p[i] <= '9') || p[i] == '_' || p[i] == '.' || p[i] == '=' || p[i] == ';' || p[i] == '-'))
                okm = 0;
        if (k >= 0 && !okm)
            die("mark accepted a bad argument");
        if (k >= 0) {
            parse((const uint8_t*)buf, (size_t)k, g);
            if (g->n != 1 || g->ev[0].kind != VTP_OSC || g->ev[0].term != VTP_TERM_ST)
                die("mark is not one OSC");
        }
        break;
    }
    case 10: {
        size_t pn = n > 120 ? 120 : n;
        a.s = (const char*)p;
        a.sn = pn;
        a.t = "";
        a.tn = 0;
        k = out_check("cwd", ansi_cwd(NULL, 0, a.t, 0, a.s, pn), buf, sizeof buf, c_cwd, &a);
        if (k >= 0) {
            parse((const uint8_t*)buf, (size_t)k, g);
            if (g->n != 1 || g->ev[0].kind != VTP_OSC || g->ev[0].term != VTP_TERM_ST)
                die("cwd is not one OSC");
            {
                size_t i;
                for (i = 0; i < g->ev[0].len; i++)
                    if (g->ev[0].data[i] < 0x20 || g->ev[0].data[i] > 0x7e)
                        die("cwd payload holds a byte outside the printable ASCII range");
            }
        }
        break;
    }
    case 11: {
        size_t sn = u8(&p, &n) % 10, dn;
        const uint8_t* d;
        size_t i, o = 0;
        uint32_t acc = 0;
        int bits = 0, selok = 1;
        if (sn > n)
            sn = n;
        a.s = (const char*)take(&p, &n, sn);
        a.sn = sn;
        dn = n > 3000 ? 3000 : n;
        d = p;
        a.data = d;
        a.un = dn;
        k = out_check("clip", ansi_clip_write(NULL, 0, a.s, sn, d, dn), buf, sizeof buf, c_clip, &a);
        if (sn > 8)
            selok = 0;
        for (i = 0; i < sn; i++)
            if (!a.s[i] || !strchr("cpqs01234567", a.s[i]))
                selok = 0;
        if (selok != (k >= 0))
            die("clip selection verdict");
        if (k >= 0) {
            size_t pre;
            parse((const uint8_t*)buf, (size_t)k, g);
            if (g->n != 1 || g->ev[0].kind != VTP_OSC || g->ev[0].term != VTP_TERM_ST)
                die("clip is not one OSC");
            pre = 3 + (sn ? sn : 1) + 1;
            for (i = pre; i < g->ev[0].len; i++) {
                int v = b64val(g->ev[0].data[i]);
                if (v < 0) {
                    if (g->ev[0].data[i] != '=')
                        die("clip base64 alphabet");
                    break;
                }
                acc = (acc << 6) | (uint32_t)v;
                bits += 6;
                if (bits >= 8) {
                    bits -= 8;
                    if (o >= dn || d[o] != ((acc >> bits) & 0xff))
                        die("clip data differs from the input");
                    o++;
                }
            }
            if (o != dn)
                die("clip length differs from the input");
            if (g->ev[0].len - pre != 4 * ((dn + 2) / 3))
                die("clip base64 length or padding");
        }
        break;
    }
    case 12:
    case 13:
    case 14:
    default: {
        ansi_color_t c, e;
        int kind = 1 + (int)(data[0] & 1);
        c.kind = (uint8_t)kind;
        c.a = n > 0 ? p[0] : 0;
        c.b = n > 1 ? p[1] : 0;
        c.c = n > 2 ? p[2] : 0;
        if (kind == 2) {
            e = ansi_color_down(c, ANSI_DEPTH_256);
            if (e.kind != 1 || e.a != brute(c.a, c.b, c.c, 16, 256))
                die("color to 256");
            e = ansi_color_down(c, ANSI_DEPTH_16);
            if (e.kind != 1 || e.a != brute(c.a, c.b, c.c, 0, 16))
                die("color to 16");
        } else {
            e = ansi_color_down(c, ANSI_DEPTH_16);
            if (e.kind != 1 || e.a >= 16)
                die("index to 16");
            if (c.a < 16 && e.a != c.a)
                die("a 16-colour index changed");
            e = ansi_color_down(c, ANSI_DEPTH_256);
            if (e.kind != 1 || e.a != c.a)
                die("an index changed at depth 256");
        }
        e = ansi_color_down(c, ANSI_DEPTH_NONE);
        if (e.kind != 0)
            die("depth 0 keeps a colour");
        break;
    }
    }
    free(g);
    (void)size;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before;
    if (size < 2 || size > MAXIN)
        return 0;
    before = __sanitizer_get_current_allocated_bytes();
    one(data, size);
    if (__sanitizer_get_current_allocated_bytes() != before)
        die("leak");
    return 0;
}
