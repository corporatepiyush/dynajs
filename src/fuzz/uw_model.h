#ifndef UW_MODEL_H
#define UW_MODEL_H

#include "core/dyn-unicode-width.h"

#include <stdlib.h>
#include <string.h>

typedef uint32_t (*um_prop_fn)(uint32_t cp);

static um_prop_fn um_prop;

static size_t um_decode_all(const uint8_t* s, size_t n, uint32_t* cp, size_t* off)
{
    size_t m = 0, i = 0, start = 0;
    uint32_t c = 0, need = 0, seen = 0, lo = 0x80, hi = 0xBF;
    while (i < n) {
        uint32_t b = s[i];
        if (!need) {
            start = i;
            if (b <= 0x7F) {
                off[m] = i;
                cp[m++] = b;
            } else if (b >= 0xC2 && b <= 0xDF) {
                need = 1;
                c = b & 0x1F;
            } else if (b >= 0xE0 && b <= 0xEF) {
                if (b == 0xE0)
                    lo = 0xA0;
                if (b == 0xED)
                    hi = 0x9F;
                need = 2;
                c = b & 0x0F;
            } else if (b >= 0xF0 && b <= 0xF4) {
                if (b == 0xF0)
                    lo = 0x90;
                if (b == 0xF4)
                    hi = 0x8F;
                need = 3;
                c = b & 0x07;
            } else {
                off[m] = i;
                cp[m++] = 0xFFFD;
            }
            i++;
            continue;
        }
        if (b < lo || b > hi) {
            off[m] = start;
            cp[m++] = 0xFFFD;
            need = seen = c = 0;
            lo = 0x80;
            hi = 0xBF;
            continue;
        }
        lo = 0x80;
        hi = 0xBF;
        c = c << 6 | (b & 0x3F);
        seen++;
        i++;
        if (seen == need) {
            off[m] = start;
            cp[m++] = c;
            need = seen = c = 0;
        }
    }
    if (need) {
        off[m] = start;
        cp[m++] = 0xFFFD;
    }
    off[m] = n;
    return m;
}

static int um_join(const uint32_t* c, size_t i)
{
    uint32_t a = c[i - 1], b = c[i];
    uint32_t pa = um_prop(a), pb = um_prop(b), ga = UW_P_GCB(pa), gb = UW_P_GCB(pb);
    size_t j;
    if (ga == UW_G_CR && gb == UW_G_LF)
        return 1;
    if (ga == UW_G_CR || ga == UW_G_LF || ga == UW_G_CONTROL)
        return 0;
    if (gb == UW_G_CR || gb == UW_G_LF || gb == UW_G_CONTROL)
        return 0;
    if (ga == UW_G_L && (gb == UW_G_L || gb == UW_G_V || gb == UW_G_LV || gb == UW_G_LVT))
        return 1;
    if ((ga == UW_G_LV || ga == UW_G_V) && (gb == UW_G_V || gb == UW_G_T))
        return 1;
    if ((ga == UW_G_LVT || ga == UW_G_T) && gb == UW_G_T)
        return 1;
    if (gb == UW_G_EXTEND || gb == UW_G_ZWJ || gb == UW_G_SPACING)
        return 1;
    if (ga == UW_G_PREPEND)
        return 1;
    if (UW_P_INCB(pb) == UW_INCB_CONSONANT) {
        j = i;
        while (j > 0 && UW_P_INCB(um_prop(c[j - 1])) == UW_INCB_EXTEND)
            j--;
        if (j > 0 && UW_P_INCB(um_prop(c[j - 1])) == UW_INCB_LINKER)
            return 1;
    }
    if (ga == UW_G_ZWJ && UW_P_EXTPICT(pb)) {
        j = i - 1;
        while (j > 0 && UW_P_GCB(um_prop(c[j - 1])) == UW_G_EXTEND)
            j--;
        if (j > 0 && UW_P_EXTPICT(um_prop(c[j - 1])))
            return 1;
    }
    if (ga == UW_G_RI && gb == UW_G_RI) {
        size_t k = 0;
        j = i;
        while (j > 0 && UW_P_GCB(um_prop(c[j - 1])) == UW_G_RI) {
            k++;
            j--;
        }
        if (k & 1u)
            return 1;
    }
    return 0;
}

static void um_segment(const uint32_t* c, size_t m, uint8_t* brk)
{
    size_t i;
    for (i = 0; i < m; i++)
        brk[i] = i == 0 ? 1 : !um_join(c, i);
}

static uint32_t um_cluster_width(const uint32_t* c, size_t a, size_t b, uint32_t amb)
{
    size_t i, base = b;
    uint32_t w, bp, fe0f = 0, fe0e = 0, emod = 0, zwj = 0, zep = 0, rics = 0;
    if (b - a == 1 && (c[a] == 9 || c[a] == 10))
        return c[a] == 9 ? UW_W_TAB : UW_W_NL;
    if (b - a == 2 && c[a] == 13 && c[a + 1] == 10)
        return UW_W_NL;
    for (i = a; i < b; i++)
        if (UW_P_WIDTH(um_prop(c[i]))) {
            base = i;
            break;
        }
    if (base == b)
        return 0;
    bp = um_prop(c[base]);
    w = UW_P_WIDTH(bp);
    if (w == 3)
        w = amb;
    for (i = base + 1; i < b; i++) {
        uint32_t p = um_prop(c[i]);
        if (c[i] == 0xFE0F)
            fe0f = 1;
        if (c[i] == 0xFE0E)
            fe0e = 1;
        if (UW_P_EMOJI_MOD(p))
            emod = 1;
        if (zwj && UW_P_EMOJI_PRES(p))
            zep = 1;
        if (UW_P_GCB(p) == UW_G_RI)
            rics++;
        if (UW_P_GCB(p) == UW_G_ZWJ)
            zwj = 1;
    }
    if (w == 1 && ((fe0f && UW_P_EMOJI(bp)) || (emod && UW_P_EMOJI_MOD_BASE(bp)) || (zep && UW_P_EXTPICT(bp)) || (rics && UW_P_GCB(bp) == UW_G_RI)))
        w = 2;
    else if (w == 2 && fe0e && UW_P_EMOJI_PRES(bp))
        w = 1;
    return w;
}

enum { UM_UNITS = 256 };

static size_t um_put8(uint32_t c, uint8_t* o)
{
    if (c < 0x80) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (uint8_t)(0xC0 | c >> 6);
        o[1] = (uint8_t)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (uint8_t)(0xE0 | c >> 12);
        o[1] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
        o[2] = (uint8_t)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | c >> 18);
    o[1] = (uint8_t)(0x80 | (c >> 12 & 0x3F));
    o[2] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
    o[3] = (uint8_t)(0x80 | (c & 0x3F));
    return 4;
}

static inline const char* um_diff_utf16(const uint16_t* u, size_t n, const uw_opts* o)
{
    uint8_t b[UM_UNITS * 3];
    size_t at8[UM_UNITS + 1], at16[UM_UNITS + 1];
    size_t m = 0, i = 0, nb = 0, j = 0;
    uint64_t a = 0, z = 0;
    while (i < n && m < UM_UNITS) {
        uint32_t c = u[i];
        at16[m] = i++;
        at8[m++] = nb;
        if (c >= 0xD800 && c <= 0xDBFF && i < n && u[i] >= 0xDC00 && u[i] <= 0xDFFF)
            c = 0x10000 + ((c - 0xD800) << 10) + (u[i++] - 0xDC00u);
        else if (c >= 0xD800 && c <= 0xDFFF)
            c = 0xFFFD;
        nb += um_put8(c, b + nb);
    }
    at16[m] = i;
    at8[m] = nb;
    while (j < m) {
        uint32_t w8, w16;
        size_t e8 = uw_next(o, b, nb, at8[j], &w8);
        size_t e16 = uw_next16(o, u, i, at16[j], &w16);
        while (j < m && at8[j] < e8)
            j++;
        if (at8[j] != e8 || at16[j] != e16)
            return "uw_next16 boundary differs from uw_next";
        if (w8 != w16)
            return "uw_next16 width differs from uw_next";
    }
    if (uw_width(o, b, nb, &a) || uw_width16(o, u, i, &z) || a != z)
        return "uw_width16 differs from uw_width";
    return NULL;
}

static inline const char* um_diff_latin1(const uint8_t* s, size_t n, uint32_t ambiguous)
{
    uint8_t b[UM_UNITS * 2];
    size_t at8[UM_UNITS + 1];
    size_t i, nb = 0, j = 0;
    uint64_t a = 0;
    uw_opts o = uw_opts_default();
    o.ambiguous = ambiguous;
    o.tab = 0;
    if (n > UM_UNITS)
        n = UM_UNITS;
    for (i = 0; i < n; i++) {
        at8[i] = nb;
        nb += um_put8(s[i], b + nb);
    }
    at8[n] = nb;
    while (j < n) {
        uint32_t w8, w1;
        size_t e8 = uw_next(&o, b, nb, at8[j], &w8);
        size_t e1 = uw_next_latin1(s, n, j, ambiguous, &w1);
        if (e1 > n || at8[e1] != e8)
            return "uw_next_latin1 boundary differs from uw_next";
        if (w8 != w1)
            return "uw_next_latin1 width differs from uw_next";
        j = e1;
    }
    if (uw_width(&o, b, nb, &a) || a != uw_width_latin1(s, n, ambiguous))
        return "uw_width_latin1 differs from uw_width";
    return NULL;
}

#endif
