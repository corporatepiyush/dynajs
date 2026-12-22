/*
 * ansi-model.h -- test helper shared by test_ansik_core.c and src/fuzz/fuzz_ansi.c: oracles that do not use the code under test.
 * pal_dist/brute: nearest xterm palette entry by squared RGB distance (16 colours, 6x6x6 cube, 24 greys), lowest index on a tie.
 * ref_san: ansi_sanitize on code points (WHATWG UTF-8 maximal subpart, C0/DEL/C1 policy, control pictures); returns 0 when
 * STRIP_SEQ meets an ESC, which only the vtparse text model can judge. scan_clean: plain byte scan of a sanitized buffer.
 */
#ifndef ANSI_MODEL_H
#define ANSI_MODEL_H

#include "dyn-ansi.h"

#include <stddef.h>
#include <stdint.h>

static __attribute__((unused)) unsigned pal_dist(int r, int g, int b, int i)
{
    static const uint8_t p16[16][3] = { { 0, 0, 0 }, { 205, 0, 0 }, { 0, 205, 0 }, { 205, 205, 0 }, { 0, 0, 238 }, { 205, 0, 205 }, { 0, 205, 205 }, { 229, 229, 229 },
        { 127, 127, 127 }, { 255, 0, 0 }, { 0, 255, 0 }, { 255, 255, 0 }, { 92, 92, 255 }, { 255, 0, 255 }, { 0, 255, 255 }, { 255, 255, 255 } };
    static const int lv[6] = { 0, 95, 135, 175, 215, 255 };
    int pr, pg, pb;
    if (i < 16) {
        pr = p16[i][0];
        pg = p16[i][1];
        pb = p16[i][2];
    } else if (i < 232) {
        pr = lv[(i - 16) / 36];
        pg = lv[((i - 16) / 6) % 6];
        pb = lv[(i - 16) % 6];
    } else
        pr = pg = pb = 8 + 10 * (i - 232);
    return (unsigned)((r - pr) * (r - pr) + (g - pg) * (g - pg) + (b - pb) * (b - pb));
}

static __attribute__((unused)) int brute(int r, int g, int b, int lo, int hi)
{
    int i, best = lo;
    unsigned bd = ~0u;
    for (i = lo; i < hi; i++) {
        unsigned d = pal_dist(r, g, b, i);
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

static __attribute__((unused)) int ref_san(const uint8_t* in, size_t n, unsigned fl, uint8_t* out, size_t* on)
{
    size_t i = 0, o = 0;
    while (i < n) {
        uint32_t cp = in[i];
        size_t len = 1;
        int bad = 0;
        if (cp >= 0x80) {
            int need = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : cp >= 0xc0 ? 1 : -1;
            uint32_t lo = 0x80, hi = 0xbf;
            size_t k;
            if (need < 0 || cp < 0xc2 || cp > 0xf4)
                bad = 1;
            else {
                cp &= (uint32_t)(0x7f >> (need + 1));
                if (in[i] == 0xe0)
                    lo = 0xa0;
                if (in[i] == 0xed)
                    hi = 0x9f;
                if (in[i] == 0xf0)
                    lo = 0x90;
                if (in[i] == 0xf4)
                    hi = 0x8f;
                for (k = 1; k <= (size_t)need; k++) {
                    if (i + k >= n || in[i + k] < lo || in[i + k] > hi) {
                        bad = 1;
                        break;
                    }
                    cp = (cp << 6) | (in[i + k] & 0x3f);
                    lo = 0x80;
                    hi = 0xbf;
                    len = k + 1;
                }
                if (bad)
                    len = k;
            }
        }
        i += len;
        if (bad)
            cp = 0xfffd;
        else if (cp == 0x1b && (fl & ANSI_SAN_STRIP_SEQ))
            return 0;
        if (cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp < 0xa0) || cp == 0x61c || cp == 0x200e || cp == 0x200f || (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069)) {
            if ((cp == '\n' && (fl & ANSI_SAN_KEEP_NL)) || (cp == '\t' && (fl & ANSI_SAN_KEEP_TAB)))
                out[o++] = (uint8_t)cp;
            else if (fl & ANSI_SAN_VISIBLE) {
                uint32_t pic = cp == 0x7f ? 0x2421 : cp < 0x20 ? 0x2400 + cp : 0xfffd;
                out[o++] = (uint8_t)(0xe0 | (pic >> 12));
                out[o++] = (uint8_t)(0x80 | ((pic >> 6) & 0x3f));
                out[o++] = (uint8_t)(0x80 | (pic & 0x3f));
            }
            continue;
        }
        if (cp < 0x80)
            out[o++] = (uint8_t)cp;
        else if (cp < 0x800) {
            out[o++] = (uint8_t)(0xc0 | (cp >> 6));
            out[o++] = (uint8_t)(0x80 | (cp & 0x3f));
        } else if (cp < 0x10000) {
            out[o++] = (uint8_t)(0xe0 | (cp >> 12));
            out[o++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
            out[o++] = (uint8_t)(0x80 | (cp & 0x3f));
        } else {
            out[o++] = (uint8_t)(0xf0 | (cp >> 18));
            out[o++] = (uint8_t)(0x80 | ((cp >> 12) & 0x3f));
            out[o++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
            out[o++] = (uint8_t)(0x80 | (cp & 0x3f));
        }
    }
    *on = o;
    return 1;
}

static __attribute__((unused)) int scan_clean(const uint8_t* p, size_t n, unsigned fl)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (p[i] < 0x20 && !((p[i] == '\n' && (fl & ANSI_SAN_KEEP_NL)) || (p[i] == '\t' && (fl & ANSI_SAN_KEEP_TAB))))
            return 0;
        if (p[i] == 0x7f || p[i] == 0x1b)
            return 0;
        if (p[i] == 0xc2 && i + 1 < n && p[i + 1] >= 0x80 && p[i + 1] < 0xa0)
            return 0;
        if (p[i] == 0xd8 && i + 1 < n && p[i + 1] == 0x9c)
            return 0;
        if (p[i] == 0xe2 && i + 2 < n && ((p[i + 1] == 0x80 && (p[i + 2] == 0x8e || p[i + 2] == 0x8f || (p[i + 2] >= 0xaa && p[i + 2] <= 0xae))) || (p[i + 1] == 0x81 && p[i + 2] >= 0xa6 && p[i + 2] <= 0xa9)))
            return 0;
    }
    return 1;
}

#endif
