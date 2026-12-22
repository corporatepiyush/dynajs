#ifndef DYN_UNICODE_WIDTH_UW_INT_H
#define DYN_UNICODE_WIDTH_UW_INT_H

#include "unicode-width.h"

#define UW_BLK_SHIFT 7
#define UW_BLK_MASK ((1u << UW_BLK_SHIFT) - 1u)

extern const uint8_t uw_idx[];
extern const uint16_t uw_blk[];

static inline uint32_t uw_prop_raw(uint32_t cp)
{
    return uw_blk[((uint32_t)uw_idx[cp >> UW_BLK_SHIFT] << UW_BLK_SHIFT) | (cp & UW_BLK_MASK)];
}

typedef struct {
    size_t len;
    uint32_t d, q;
    int have;
} uw_carry;

enum { UW_FFFD = 0xFFFDu };

#define UW_KEEP(x) __asm__("" : : "r"(x))
#define UW_SIMPLE_MASK 0x1E7Fu
#define UW_JOIN_OTHER 0x0130u

static const uint16_t uw_join[14] = {
    0x0130,
    0x0000,
    0x0000,
    0x0000,
    0x0130,
    0x0130,
    0x0130,
    0x3FF1,
    0x0130,
    0x3730,
    0x0D30,
    0x0930,
    0x0D30,
    0x0930,
};

static inline __attribute__((always_inline)) uint32_t uw_decode_i(const uint8_t* s, size_t n, size_t* len)
{
    uint32_t b0 = s[0], b1, b2, b3;
    uint32_t lo = 0x80, hi = 0xBF;
    if (b0 < 0x80) {
        *len = 1;
        return b0;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (n < 2 || (s[1] & 0xC0) != 0x80) {
            *len = 1;
            return UW_FFFD;
        }
        *len = 2;
        return (b0 & 0x1Fu) << 6 | (s[1] & 0x3Fu);
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (n >= 3 && (((uint32_t)s[1] ^ 0x80u) | ((uint32_t)s[2] ^ 0x80u)) < 0x40u && !(b0 == 0xE0 && s[1] < 0xA0) && !(b0 == 0xED && s[1] > 0x9F)) {
            *len = 3;
            return (b0 & 0x0Fu) << 12 | ((uint32_t)s[1] & 0x3Fu) << 6 | ((uint32_t)s[2] & 0x3Fu);
        }
        if (b0 == 0xE0)
            lo = 0xA0;
        else if (b0 == 0xED)
            hi = 0x9F;
        if (n < 2 || s[1] < lo || s[1] > hi) {
            *len = 1;
            return UW_FFFD;
        }
        if (n < 3 || (s[2] & 0xC0) != 0x80) {
            *len = 2;
            return UW_FFFD;
        }
        b1 = s[1];
        b2 = s[2];
        *len = 3;
        return (b0 & 0x0Fu) << 12 | (b1 & 0x3Fu) << 6 | (b2 & 0x3Fu);
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (b0 == 0xF0)
            lo = 0x90;
        else if (b0 == 0xF4)
            hi = 0x8F;
        if (n < 2 || s[1] < lo || s[1] > hi) {
            *len = 1;
            return UW_FFFD;
        }
        if (n < 3 || (s[2] & 0xC0) != 0x80) {
            *len = 2;
            return UW_FFFD;
        }
        if (n < 4 || (s[3] & 0xC0) != 0x80) {
            *len = 3;
            return UW_FFFD;
        }
        b1 = s[1];
        b2 = s[2];
        b3 = s[3];
        *len = 4;
        return (b0 & 0x07u) << 18 | (b1 & 0x3Fu) << 12 | (b2 & 0x3Fu) << 6 | (b3 & 0x3Fu);
    }
    *len = 1;
    return UW_FFFD;
}

enum { UW_E_UTF8, UW_E_UTF16 };

static inline __attribute__((always_inline)) uint32_t uw_decode16_i(const uint16_t* s, size_t n, size_t* len)
{
    uint32_t c = s[0];
    *len = 1;
    if ((c & 0xF800u) != 0xD800u)
        return c;
    if (c < 0xDC00u && n >= 2 && (s[1] & 0xFC00u) == 0xDC00u) {
        *len = 2;
        return 0x10000u + ((c - 0xD800u) << 10) + (s[1] - 0xDC00u);
    }
    return UW_FFFD;
}

static inline __attribute__((always_inline)) uint32_t uw_unit_e(const void* s, size_t i, const int enc)
{
    return enc == UW_E_UTF8 ? ((const uint8_t*)s)[i] : ((const uint16_t*)s)[i];
}

static inline __attribute__((always_inline)) uint32_t uw_decode_e(const void* s, size_t i, size_t n, size_t* len, const int enc)
{
    return enc == UW_E_UTF8 ? uw_decode_i((const uint8_t*)s + i, n - i, len) : uw_decode16_i((const uint16_t*)s + i, n - i, len);
}

static inline __attribute__((always_inline)) size_t uw_next_e(const uw_opts* o, const void* s, size_t n, size_t pos, uint32_t* width, uw_carry* k, const int enc)
{
    size_t i = pos, len;
    uint32_t c, p, prev, bw, bp, q, cur, d;
    uint32_t ri, ep, ic, zwj, zep, fe0f, fe0e, emod, rip, after, w;
    uint32_t b;
    size_t pl = o->poll ? pos + UW_POLL_BYTES : (size_t)-1;

    if (k && k->have && k->d >= 0x80) {
        c = k->d;
        p = k->q;
        len = k->len;
        k->have = 0;
    } else {
        if (k)
            k->have = 0;
        b = uw_unit_e(s, pos, enc);
        if (b < 0x80 && (pos + 1 == n || uw_unit_e(s, pos + 1, enc) < 0x80)) {
            if (b >= 0x20 && b < 0x7F) {
                *width = 1;
                return pos + 1;
            }
            if (b == '\t')
                *width = UW_W_TAB;
            else if (b == '\n')
                *width = UW_W_NL;
            else if (b == '\r' && pos + 1 < n && uw_unit_e(s, pos + 1, enc) == '\n') {
                *width = UW_W_NL;
                return pos + 2;
            } else
                *width = 0;
            return pos + 1;
        }
        c = uw_decode_e(s, i, n, &len, enc);
        p = uw_prop_raw(c);
    }
    i += len;
    if (!(p & UW_SIMPLE_MASK)) {
        uint32_t sw = UW_P_WIDTH(p);
        if (i >= n) {
            *width = sw == 3 ? o->ambiguous : sw;
            return i;
        }
        d = uw_decode_e(s, i, n, &len, enc);
        q = uw_prop_raw(d);
        if (!((UW_JOIN_OTHER >> UW_P_GCB(q)) & 1u)) {
            if (k) {
                k->have = 1;
                k->d = d;
                k->q = q;
                k->len = len;
            }
            *width = sw == 3 ? o->ambiguous : sw;
            return i;
        }
    }
    prev = UW_P_GCB(p);
    if (prev >= UW_G_CR && prev <= UW_G_CONTROL) {
        bw = UW_P_WIDTH(p);
        *width = c == '\t' ? UW_W_TAB : c == '\n' ? UW_W_NL : bw == 3 ? o->ambiguous : bw;
        return i;
    }
    bw = UW_P_WIDTH(p);
    bp = p;
    ri = prev == UW_G_RI;
    ep = UW_P_EXTPICT(p);
    ic = UW_P_INCB(p) == UW_INCB_LINKER;
    zwj = zep = fe0f = fe0e = emod = rip = 0;
    while (i < n) {
        if (i >= pl) {
            pl = i + UW_POLL_BYTES;
            if (o->poll(o->ud))
                return pos;
        }
        d = uw_decode_e(s, i, n, &len, enc);
        q = uw_prop_raw(d);
        cur = UW_P_GCB(q);
        if (!((uw_join[prev] >> cur) & 1u)) {
            if (!(ic && UW_P_INCB(q) == UW_INCB_CONSONANT) && !(ep == 2 && UW_P_EXTPICT(q)) && !(prev == UW_G_RI && cur == UW_G_RI && (ri & 1u))) {
                if (k) {
                    k->have = 1;
                    k->d = d;
                    k->q = q;
                    k->len = len;
                }
                break;
            }
        }
        after = bw != 0;
        fe0f |= after & (d == 0xFE0Fu);
        fe0e |= after & (d == 0xFE0Eu);
        emod |= after & UW_P_EMOJI_MOD(q);
        zwj |= after & (cur == UW_G_ZWJ);
        zep |= zwj & UW_P_EMOJI_PRES(q);
        rip |= after & (cur == UW_G_RI);
        if (!bw && UW_P_WIDTH(q)) {
            bw = UW_P_WIDTH(q);
            bp = q;
        }
        ri = cur == UW_G_RI ? ri + 1 : 0;
        {
            uint32_t ik = UW_P_INCB(q);
            ic = ik == UW_INCB_LINKER ? 1u : ik == UW_INCB_EXTEND ? ic : 0u;
        }
        ep = UW_P_EXTPICT(q) ? 1u : cur == UW_G_EXTEND && ep == 1 ? 1u : cur == UW_G_ZWJ && ep == 1 ? 2u : 0u;
        prev = cur;
        i += len;
    }
    w = bw == 3 ? o->ambiguous : bw;
    if (w == 1) {
        if ((fe0f && UW_P_EMOJI(bp)) || (emod && UW_P_EMOJI_MOD_BASE(bp)) || (zep && UW_P_EXTPICT(bp)) || (rip && UW_P_GCB(bp) == UW_G_RI))
            w = 2;
    } else if (w == 2 && fe0e && UW_P_EMOJI_PRES(bp))
        w = 1;
    *width = w;
    return i;
}

static inline __attribute__((always_inline)) size_t uw_next_i(const uw_opts* o, const uint8_t* s, size_t n, size_t pos, uint32_t* width, uw_carry* k)
{
    return uw_next_e(o, s, n, pos, width, k, UW_E_UTF8);
}

#endif
