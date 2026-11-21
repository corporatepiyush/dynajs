#ifndef DYN_UTF8STEP_H
#define DYN_UTF8STEP_H

#include <stddef.h>
#include <stdint.h>

/* WHATWG UTF-8 step at p < end: one U+FFFD per maximal ill-formed subpart; *pp always advances.
   wtf8 != 0 also accepts ED A0..BF xx as a surrogate unit. */
static inline uint32_t dyn_utf8_next(const uint8_t* p, const uint8_t* end, int wtf8, const uint8_t** pp)
{
    size_t left = (size_t)(end - p);
    uint32_t c = p[0];
    uint8_t lo = 0x80, hi = 0xBF;

    if (c < 0x80) {
        *pp = p + 1;
        return c;
    }
    if (c >= 0xC2 && c <= 0xDF) {
        if (left < 2 || (p[1] & 0xC0) != 0x80)
            goto bad1;
        *pp = p + 2;
        return ((c & 0x1F) << 6) | (p[1] & 0x3F);
    }
    if (c >= 0xE0 && c <= 0xEF) {
        if (c == 0xE0)
            lo = 0xA0;
        else if (c == 0xED && !wtf8)
            hi = 0x9F;
        if (left < 2 || p[1] < lo || p[1] > hi)
            goto bad1;
        if (left < 3 || (p[2] & 0xC0) != 0x80) {
            *pp = p + 2;
            return 0xFFFD;
        }
        *pp = p + 3;
        return ((c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (c == 0xF0)
            lo = 0x90;
        else if (c == 0xF4)
            hi = 0x8F;
        if (left < 2 || p[1] < lo || p[1] > hi)
            goto bad1;
        if (left < 3 || (p[2] & 0xC0) != 0x80) {
            *pp = p + 2;
            return 0xFFFD;
        }
        if (left < 4 || (p[3] & 0xC0) != 0x80) {
            *pp = p + 3;
            return 0xFFFD;
        }
        *pp = p + 4;
        return ((c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
    }
bad1:
    *pp = p + 1;
    return 0xFFFD;
}

#endif
