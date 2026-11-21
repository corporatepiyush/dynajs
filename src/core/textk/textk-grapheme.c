#include "textk-int.h"

enum { G_OTHER = 0, G_CR, G_LF, G_CONTROL, G_EXTEND, G_ZWJ, G_RI, G_PREPEND, G_SPACING, G_L, G_V, G_T, G_LV, G_LVT };

#define G_EXTPICT 0x10u
#define G_INCB(v) (((v) >> 5) & 3u)
enum { INCB_NONE = 0, INCB_LINKER, INCB_CONSONANT, INCB_EXTEND };

static int g_break(unsigned prev, unsigned cur, unsigned curv, unsigned ic, unsigned ep, size_t ri)
{
    if (prev == G_CR && cur == G_LF)
        return 0;
    if (prev == G_CR || prev == G_LF || prev == G_CONTROL)
        return 1;
    if (cur == G_CR || cur == G_LF || cur == G_CONTROL)
        return 1;
    if (prev == G_L && (cur == G_L || cur == G_V || cur == G_LV || cur == G_LVT))
        return 0;
    if ((prev == G_LV || prev == G_V) && (cur == G_V || cur == G_T))
        return 0;
    if ((prev == G_LVT || prev == G_T) && cur == G_T)
        return 0;
    if (cur == G_EXTEND || cur == G_ZWJ || cur == G_SPACING || prev == G_PREPEND)
        return 0;
    if (ic == 2 && G_INCB(curv) == INCB_CONSONANT)
        return 0;
    if (ep == 2 && (curv & G_EXTPICT))
        return 0;
    if (prev == G_RI && cur == G_RI && (ri & 1u))
        return 0;
    return 1;
}

size_t dyn_tk_grapheme_end(const uint8_t* s, size_t n, size_t pos)
{
    size_t i = pos, ri;
    uint32_t c = dyn_tk_utf8_next(s, n, &i);
    uint8_t v = tk_gcbv(c);
    unsigned prev = v & 15u, ic = 0, ep = (v & G_EXTPICT) ? 1u : 0u;
    ri = prev == G_RI ? 1 : 0;
    if (G_INCB(v) == INCB_CONSONANT)
        ic = 1;
    while (i < n) {
        size_t j = i;
        uint32_t d = dyn_tk_utf8_next(s, n, &j);
        uint8_t dv = tk_gcbv(d);
        unsigned cur = dv & 15u, ik = G_INCB(dv);
        if (g_break(prev, cur, dv, ic, ep, ri))
            return i;
        if (ik == INCB_CONSONANT)
            ic = 1;
        else if (ik == INCB_LINKER)
            ic = ic ? 2u : 0u;
        else if (ik == INCB_EXTEND)
            ic = ic ? ic : 0u;
        else
            ic = 0;
        if (dv & G_EXTPICT)
            ep = 1;
        else if (cur == G_EXTEND && ep == 1)
            ep = 1;
        else if (cur == G_ZWJ && ep == 1)
            ep = 2;
        else
            ep = 0;
        ri = cur == G_RI ? ri + 1 : 0;
        prev = cur;
        i = j;
    }
    return n;
}
