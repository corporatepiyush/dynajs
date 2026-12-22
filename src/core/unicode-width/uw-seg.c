#include "uw-int.h"

#include <string.h>

uw_opts uw_opts_default(void)
{
    uw_opts o;
    memset(&o, 0, sizeof o);
    o.ambiguous = 1;
    o.tab = 8;
    return o;
}

uint32_t uw_prop(uint32_t cp)
{
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu))
        cp = UW_FFFD;
    return uw_prop_raw(cp);
}

uint32_t uw_decode(const uint8_t* s, size_t n, size_t* len)
{
    return uw_decode_i(s, n, len);
}

uint32_t uw_cp_width(uint32_t cp, uint32_t ambiguous)
{
    uint32_t w = UW_P_WIDTH(uw_prop(cp));
    return w == 3 ? ambiguous : w;
}

size_t uw_next(const uw_opts* o, const uint8_t* s, size_t n, size_t pos, uint32_t* width)
{
    return uw_next_i(o, s, n, pos, width, NULL);
}

size_t uw_next16(const uw_opts* o, const uint16_t* s, size_t n, size_t pos, uint32_t* width)
{
    return uw_next_e(o, s, n, pos, width, NULL, UW_E_UTF16);
}

size_t uw_next_latin1(const uint8_t* s, size_t n, size_t pos, uint32_t ambiguous, uint32_t* width)
{
    uint32_t c = s[pos], w;
    if (c >= 0x20 && c < 0x7F) {
        *width = 1;
        return pos + 1;
    }
    if (c == '\r' && pos + 1 < n && s[pos + 1] == '\n') {
        *width = UW_W_NL;
        return pos + 2;
    }
    w = UW_P_WIDTH(uw_prop_raw(c));
    *width = c == '\t' ? UW_W_TAB : c == '\n' ? UW_W_NL : w == 3 ? ambiguous : w;
    return pos + 1;
}
