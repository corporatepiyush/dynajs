#include "../../tests/term/tty-model.h"

#include "dyn-termkeys.h"

#include <sanitizer/allocator_interface.h>
#include <stdlib.h>

static void die(const char* m)
{
    fprintf(stderr, "oracle: %s\n", m);
    abort();
}

static void modes_from(const uint8_t* s, size_t n, dyn_tty_modes_t* m)
{
    uint8_t b[4] = { 0, 0, 0, 0 };
    memcpy(b, s, n < 4 ? n : 4);
    m->bits = b[0] & DYN_TTY_BITS_ALL;
    m->mouse = b[1] & 3;
    m->kitty = b[2] & 1 ? 0 : 1 + (b[3] % 31);
}

static void same_modes(const dyn_tty_modes_t* a, const dyn_tty_modes_t* b, const char* what)
{
    if (a->bits != b->bits || a->mouse != b->mouse || a->kitty != b->kitty)
        die(what);
}

static void modes_mode(const uint8_t* s, size_t n)
{
    dyn_tty_modes_t zero, a, b, cur, before;
    uint8_t* buf;
    uint8_t undo[DYN_TTY_UNDO_MAX];
    term_t t;
    char why[160];
    ptrdiff_t k, k2;
    size_t u, i;
    memset(&zero, 0, sizeof zero);
    modes_from(s, n, &a);
    modes_from(n > 4 ? s + 4 : s, n > 4 ? n - 4 : 0, &b);
    buf = (uint8_t*)malloc(512);
    if (!buf)
        abort();
    cur = zero;
    memset(&t, 0, sizeof t);
    k = dyn_tty_modes_apply(&cur, &a, buf, 512);
    if (k < 0)
        die("apply zero->A failed");
    same_modes(&cur, &a, "cur != A after apply");
    tm_run(&t, buf, (size_t)k);
    if (!tm_eq(&t, &a, why, sizeof why))
        die(why);
    free(buf);
    {
        dyn_tty_modes_t cp = a;
        uint8_t tmp[512];
        k2 = dyn_tty_modes_apply(&cp, &b, tmp, sizeof tmp);
    }
    if (k2 < 0)
        die("apply A->B failed");
    buf = (uint8_t*)malloc((size_t)k2 + 1);
    if (!buf)
        abort();
    before = cur;
    if (k2 > 0) {
        dyn_tty_modes_t probe = cur;
        uint8_t* tight = (uint8_t*)malloc((size_t)k2);
        if (!tight)
            abort();
        if (dyn_tty_modes_apply(&probe, &b, tight, (size_t)k2 - 1) != -1)
            die("a one-byte-short buffer must fail");
        same_modes(&probe, &before, "a failed apply changed *cur");
        if (dyn_tty_modes_apply(&probe, &b, tight, (size_t)k2) != k2)
            die("an exact buffer must succeed with the same count");
        free(tight);
    }
    k = dyn_tty_modes_apply(&cur, &b, buf, (size_t)k2 + 1);
    if (k != k2)
        die("apply is not deterministic");
    same_modes(&cur, &b, "cur != B after apply");
    tm_run(&t, buf, (size_t)k);
    if (!tm_eq(&t, &b, why, sizeof why))
        die(why);
    if (a.bits == b.bits && a.mouse == b.mouse && a.kitty == b.kitty && k != 0)
        die("unchanged state emitted bytes");
    before = cur;
    u = dyn_tty_modes_undo(&cur, undo, sizeof undo);
    same_modes(&cur, &before, "undo changed *cur");
    for (i = 0; i < u; i++)
        if (undo[i] == 0)
            die("NUL in undo");
    tm_run(&t, undo, u);
    if (!tm_eq(&t, &zero, why, sizeof why))
        die(why);
    if (u > 0 && dyn_tty_modes_undo(&cur, undo, u - 1) > u - 1)
        die("undo wrote beyond its cap");
    {
        dyn_tty_modes_t bad = { DYN_TTY_BITS_ALL + 1, 0, 0 }, c2 = b;
        if (dyn_tty_modes_apply(&c2, &bad, undo, sizeof undo) != -1)
            die("unknown bit accepted");
        bad.bits = 0;
        bad.mouse = 4;
        if (dyn_tty_modes_apply(&c2, &bad, undo, sizeof undo) != -1)
            die("mouse level 4 accepted");
        bad.mouse = 0;
        bad.kitty = 32;
        if (dyn_tty_modes_apply(&c2, &bad, undo, sizeof undo) != -1)
            die("kitty flags 32 accepted");
        same_modes(&c2, &b, "a refused apply changed *cur");
    }
    free(buf);
}

typedef struct {
    dyn_tty_probe_t* p;
    int passed;
} fe_t;

static void cb(void* ud, const tk_event_t* e)
{
    fe_t* f = (fe_t*)ud;
    if (!dyn_tty_probe_feed(f->p, e))
        f->passed++;
}

static const int MODES[6] = { 2026, 2004, 1004, 1006, 2048, 2031 };

static void probe_mode(const uint8_t* s, size_t n, uint8_t sel)
{
    dyn_tty_probe_t p;
    uint8_t q[DYN_TTY_QUERY_MAX];
    char item[96];
    fe_t f;
    tk_t* d = tk_new(NULL);
    size_t i = 0;
    int want[6] = { 0, 0, 0, 0, 0, 0 }, kitty = 0, fg = 0, bg = 0, scheme = 0, px = 0, ver = 0, da1 = 0;
    unsigned kf = 0;
    if (!d)
        abort();
    (void)dyn_tty_probe_begin(&p, 100, 50 + sel, q, sizeof q);
    f.p = &p;
    f.passed = 0;
    while (i < n) {
        uint8_t k = s[i++] % 14, v1 = i < n ? s[i++] : 0, v2 = i < n ? s[i++] : 0;
        int live = !da1, len = 0;
        if (k < 6) {
            int st = v1 % 6;
            len = snprintf(item, sizeof item, "\x1b[?%d;%d$y", MODES[k], st);
            if (live)
                want[k] = st >= 1 && st <= 3;
        } else if (k == 6) {
            len = snprintf(item, sizeof item, "\x1b[?%uu", (unsigned)v1 % 40);
            if (live) {
                kitty = 1;
                kf = (unsigned)(v1 % 40) & 31;
            }
        } else if (k == 7) {
            len = snprintf(item, sizeof item, "\x1bP>|v%u\x1b\\", (unsigned)v1);
            if (live)
                ver = 1;
        } else if (k == 8) {
            len = snprintf(item, sizeof item, "\x1b]10;rgb:%02x%02x/00/00\x1b\\", v1, v2);
            if (live)
                fg = 1;
        } else if (k == 9) {
            len = snprintf(item, sizeof item, "\x1b]11;rgb:00/%02x%02x/00\x07", v1, v2);
            if (live)
                bg = 1;
        } else if (k == 10) {
            len = snprintf(item, sizeof item, "\x1b[?997;%d" "n", 1 + v1 % 2);
            if (live)
                scheme = 1;
        } else if (k == 11) {
            len = snprintf(item, sizeof item, "\x1b[4;%u;%ut", 1u + v1, 1u + v2);
            if (live)
                px = 1;
        } else if (k == 12) {
            len = snprintf(item, sizeof item, "\x1b[?%u;%uc", 1u + v1 % 64, (unsigned)v2);
            if (live)
                da1 = 1;
        } else {
            len = snprintf(item, sizeof item, "%c", 'a' + v1 % 26);
        }
        (void)tk_feed(d, (const uint8_t*)item, (size_t)len, cb, &f);
        (void)dyn_tty_probe_poll(&p, 100);
    }
    if (p.done != da1 || p.caps.complete != da1)
        die("done/complete != DA1 seen");
    if (p.caps.sync != want[0] || p.caps.paste != want[1] || p.caps.focus != want[2] || p.caps.sgr_mouse != want[3] || p.caps.resize != want[4] || p.caps.scheme_mode != want[5])
        die("mode flags differ from the model");
    if (p.caps.kitty != kitty || (kitty && p.caps.kitty_flags != kf))
        die("kitty differs from the model");
    if (p.caps.has_fg != fg || p.caps.has_bg != bg || !!p.caps.scheme != scheme || p.caps.has_pixels != px || !!p.caps.version_len != ver)
        die("colors, scheme, pixels or version differ from the model");
    if (p.caps.version_len > DYN_TTY_VERSION_MAX || p.caps.nda1 > 8)
        die("caps bounds");
    if (!da1 && !dyn_tty_probe_poll(&p, 100 + 50 + sel))
        die("the deadline did not end the probe");
    tk_free(d);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before;
    if (size < 2)
        return 0;
    before = __sanitizer_get_current_allocated_bytes();
    if (size > 4096)
        size = 4096;
    if (data[0] & 1)
        modes_mode(data + 2, size - 2);
    else
        probe_mode(data + 2, size - 2, data[1]);
    if (__sanitizer_get_current_allocated_bytes() != before)
        die("leaked");
    return 0;
}
