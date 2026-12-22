#include "ansi-internal.h"
#include "../simdk/simdk.h"

size_t ansi_u8len(const uint8_t* p, size_t avail, int* valid)
{
    uint8_t b = p[0], lo = 0x80, hi = 0xbf;
    size_t need, k;
    *valid = 0;
    if (b < 0x80) {
        *valid = 1;
        return 1;
    }
    if (b < 0xc2 || b > 0xf4)
        return 1;
    need = b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
    if (b == 0xe0)
        lo = 0xa0;
    else if (b == 0xed)
        hi = 0x9f;
    else if (b == 0xf0)
        lo = 0x90;
    else if (b == 0xf4)
        hi = 0x8f;
    for (k = 1; k < need; k++) {
        if (k >= avail || p[k] < (k == 1 ? lo : 0x80) || p[k] > (k == 1 ? hi : 0xbf))
            return k;
    }
    *valid = 1;
    return need;
}

int ansi_text_ok(const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        int ok;
        size_t l = ansi_u8len(p + i, n - i, &ok);
        if (!ok)
            return 0;
        if (l == 1 && (p[i] < 0x20 || p[i] == 0x7f))
            return 0;
        if (l == 2 && p[i] == 0xc2 && p[i + 1] < 0xa0)
            return 0;
        i += l;
    }
    return 1;
}

static const uint8_t REPL[3] = { 0xef, 0xbf, 0xbd };

static void put_ctl(aw_t* w, uint8_t c, unsigned flags)
{
    uint8_t pic[3];
    if (!(flags & ANSI_SAN_VISIBLE))
        return;
    pic[0] = 0xe2;
    pic[1] = 0x90;
    pic[2] = c == 0x7f ? 0xa1 : (uint8_t)(0x80 + c);
    aw_mem(w, pic, 3);
}

static size_t skip_string(const uint8_t* s, size_t n, size_t i, int osc)
{
    while (i < n) {
        uint8_t c = s[i];
        if (osc && c == 0x07)
            return i + 1;
        if (c == 0x18 || c == 0x1a)
            return i + 1;
        if (c == 0x1b)
            return i + 1 < n && s[i + 1] == '\\' ? i + 2 : i;
        i++;
    }
    return n;
}

static size_t skip_escape(const uint8_t* s, size_t n, size_t i)
{
    uint8_t c;
    if (i >= n)
        return n;
    c = s[i];
    if (c == '[') {
        i++;
        while (i < n && s[i] >= 0x20 && s[i] <= 0x3f)
            i++;
        return i < n && s[i] >= 0x40 && s[i] <= 0x7e ? i + 1 : i;
    }
    if (c == ']')
        return skip_string(s, n, i + 1, 1);
    if (c == 'P' || c == 'X' || c == '^' || c == '_')
        return skip_string(s, n, i + 1, 0);
    while (i < n && s[i] >= 0x20 && s[i] <= 0x2f)
        i++;
    return i < n && s[i] >= 0x30 && s[i] <= 0x7e ? i + 1 : i;
}

static int bidi_control(const uint8_t* p)
{
    if (p[0] == 0xd8)
        return p[1] == 0x9c;
    if (p[1] == 0x80)
        return p[2] == 0x8e || p[2] == 0x8f || (p[2] >= 0xaa && p[2] <= 0xae);
    return p[1] == 0x81 && p[2] >= 0xa6 && p[2] <= 0xa9;
}

ptrdiff_t ansi_sanitize(char* out, size_t cap, const uint8_t* in, size_t n, unsigned flags)
{
    aw_t w;
    size_t i = 0;
    size_t (*scan_run)(const uint8_t*, size_t);
    if (n > ANSI_IN_MAX)
        return ANSI_E_BIG;
    if (flags & ~(ANSI_SAN_KEEP_NL | ANSI_SAN_KEEP_TAB | ANSI_SAN_VISIBLE | ANSI_SAN_STRIP_SEQ))
        return ANSI_E_RANGE;
    if (!simd.printable_run)
        simd_init();
    scan_run = simd.printable_run;
    aw_init(&w, out, cap);
    while (i < n) {
        uint8_t c = in[i];
        if (c >= 0x20 && c < 0x7f) {
            size_t adv = scan_run(in + i, n - i);
            aw_mem(&w, in + i, adv);
            i += adv;
        } else if (c < 0x80) {
            if (c == 0x1b && (flags & ANSI_SAN_STRIP_SEQ)) {
                i = skip_escape(in, n, i + 1);
                continue;
            }
            if ((c == '\n' && (flags & ANSI_SAN_KEEP_NL)) || (c == '\t' && (flags & ANSI_SAN_KEEP_TAB)))
                aw_c(&w, (char)c);
            else
                put_ctl(&w, c, flags);
            i++;
        } else {
            int ok;
            size_t l = ansi_u8len(in + i, n - i, &ok);
            if (!ok)
                aw_mem(&w, REPL, 3);
            else if ((c == 0xc2 && in[i + 1] < 0xa0) || ((c == 0xd8 || c == 0xe2) && bidi_control(in + i))) {
                if (flags & ANSI_SAN_VISIBLE)
                    aw_mem(&w, REPL, 3);
            } else
                aw_mem(&w, in + i, l);
            i += l;
        }
    }
    return aw_done(&w);
}
