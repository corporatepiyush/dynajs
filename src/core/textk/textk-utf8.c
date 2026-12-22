#include "textk-int.h"
#include "../simdk/simdk.h"

int dyn_tk_utf8_valid(const uint8_t* s, size_t n, size_t* bad)
{
    size_t r;
    simd_init();
    r = simd.validate_utf8(s, n);
    if (r >= n)
        return 1;
    if (bad)
        *bad = r;
    return 0;
}

size_t dyn_tk_utf16_len(const uint8_t* s, size_t n)
{
    size_t i, u = 0;
    for (i = 0; i < n; i++)
        u += (size_t)((s[i] & 0xC0u) != 0x80u) + (size_t)(s[i] >= 0xF0u);
    return u;
}

unsigned dyn_tk_gc(uint32_t cp)
{
    return tk_cls(cp) & 31u;
}

int dyn_tk_is_space(uint32_t cp)
{
    return (tk_cls(cp) & 0x80u) != 0;
}

size_t dyn_tk_utf8_scrub(const uint8_t* s, size_t n, uint8_t* out)
{
    size_t i = 0, o = 0;
    while (i < n) {
        uint8_t b = s[i], lo = 0x80, hi = 0xBF;
        unsigned need, k;
        size_t j;
        if (b < 0x80u) {
            out[o++] = b;
            i++;
            continue;
        }
        if (b >= 0xC2u && b <= 0xDFu) {
            need = 1;
        } else if (b >= 0xE0u && b <= 0xEFu) {
            need = 2;
            if (b == 0xE0u)
                lo = 0xA0u;
            if (b == 0xEDu)
                hi = 0x9Fu;
        } else if (b >= 0xF0u && b <= 0xF4u) {
            need = 3;
            if (b == 0xF0u)
                lo = 0x90u;
            if (b == 0xF4u)
                hi = 0x8Fu;
        } else {
            need = 0;
        }
        j = i + 1;
        for (k = 0; k < need && j < n && s[j] >= lo && s[j] <= hi; k++) {
            j++;
            lo = 0x80u;
            hi = 0xBFu;
        }
        if (need != 0 && k == need) {
            memcpy(out + o, s + i, j - i);
            o += j - i;
        } else {
            out[o++] = 0xEFu;
            out[o++] = 0xBFu;
            out[o++] = 0xBDu;
        }
        i = j;
    }
    return o;
}
