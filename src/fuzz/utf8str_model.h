#ifndef UTF8STR_MODEL_H
#define UTF8STR_MODEL_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t lead_lo, lead_hi, follow;
    uint8_t lo[3], hi[3];
} u8m_row;

static const u8m_row U8M_ROWS[] = {
    { 0xC2, 0xDF, 1, { 0x80, 0, 0 }, { 0xBF, 0, 0 } },
    { 0xE0, 0xE0, 2, { 0xA0, 0x80, 0 }, { 0xBF, 0xBF, 0 } },
    { 0xE1, 0xEC, 2, { 0x80, 0x80, 0 }, { 0xBF, 0xBF, 0 } },
    { 0xED, 0xED, 2, { 0x80, 0x80, 0 }, { 0x9F, 0xBF, 0 } },
    { 0xEE, 0xEF, 2, { 0x80, 0x80, 0 }, { 0xBF, 0xBF, 0 } },
    { 0xF0, 0xF0, 3, { 0x90, 0x80, 0x80 }, { 0xBF, 0xBF, 0xBF } },
    { 0xF1, 0xF3, 3, { 0x80, 0x80, 0x80 }, { 0xBF, 0xBF, 0xBF } },
    { 0xF4, 0xF4, 3, { 0x80, 0x80, 0x80 }, { 0x8F, 0xBF, 0xBF } },
};

static size_t u8m_decode(const uint8_t* in, size_t n, int wtf8, uint16_t* out)
{
    size_t i = 0, m = 0;
    while (i < n) {
        uint8_t b = in[i];
        const u8m_row* row = NULL;
        size_t k, got = 0;
        uint32_t cp;
        if (b < 0x80) {
            out[m++] = b;
            i++;
            continue;
        }
        for (k = 0; k < sizeof U8M_ROWS / sizeof U8M_ROWS[0]; k++)
            if (b >= U8M_ROWS[k].lead_lo && b <= U8M_ROWS[k].lead_hi)
                row = &U8M_ROWS[k];
        if (!row) {
            out[m++] = 0xFFFD;
            i++;
            continue;
        }
        cp = b & (row->follow == 1 ? 0x1F : row->follow == 2 ? 0x0F : 0x07);
        while (got < row->follow && i + 1 + got < n) {
            uint8_t c = in[i + 1 + got], hi = row->hi[got];
            if (wtf8 && b == 0xED && got == 0)
                hi = 0xBF;
            if (c < row->lo[got] || c > hi)
                break;
            cp = (cp << 6) | (c & 0x3F);
            got++;
        }
        if (got < row->follow) {
            out[m++] = 0xFFFD;
            i += 1 + got;
            continue;
        }
        i += 1 + got;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out[m++] = (uint16_t)(0xD800 + (cp >> 10));
            out[m++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        } else
            out[m++] = (uint16_t)cp;
    }
    return m;
}

static size_t u8m_cesu(const uint16_t* u, size_t n, uint8_t* out)
{
    size_t i, o = 0;
    for (i = 0; i < n; i++) {
        uint16_t c = u[i];
        if (c < 0x80)
            out[o++] = (uint8_t)c;
        else if (c < 0x800) {
            out[o++] = (uint8_t)(0xC0 | (c >> 6));
            out[o++] = (uint8_t)(0x80 | (c & 0x3F));
        } else {
            out[o++] = (uint8_t)(0xE0 | (c >> 12));
            out[o++] = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
            out[o++] = (uint8_t)(0x80 | (c & 0x3F));
        }
    }
    return o;
}

#endif
