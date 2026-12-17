#include "le-int.h"

int le_poll(le_t* e, size_t* acc, size_t add)
{
    *acc += add;
    if (*acc < LE_POLL_BYTES)
        return 0;
    *acc = 0;
    return e->c.poll && e->c.poll(e->c.poll_ud) ? 1 : 0;
}

int le_cp_at(const uint8_t* s, size_t n, uint32_t* cp, size_t* len)
{
    *cp = uw_decode(s, n, len);
    return 0;
}

size_t le_next_len(const le_t* e, const uint8_t* s, size_t n)
{
    uint32_t w;
    if (s[0] >= 0x20 && s[0] < 0x7f && (n == 1 || s[1] < 0x80))
        return 1;
    return uw_next(&e->uo, s, n, 0, &w);
}

uint32_t le_cluster_width(const le_t* e, const uint8_t* s, size_t n)
{
    uint32_t w;
    if (s[0] >= 0x20 && s[0] < 0x7f && (n == 1 || s[1] < 0x80))
        return 1;
    (void)uw_next(&e->uo, s, n, 0, &w);
    return w;
}

static size_t cp_start(const uint8_t* s, size_t q)
{
    size_t r = q - 1;
    while (r > 0 && q - r < 4 && (s[r] & 0xC0) == 0x80)
        r--;
    return r;
}

static int break_certain(uint32_t px, uint32_t py)
{
    uint32_t gx = UW_P_GCB(px), gy = UW_P_GCB(py);
    if (gx == UW_G_CONTROL || gx == UW_G_CR || gx == UW_G_LF)
        return !(gx == UW_G_CR && gy == UW_G_LF);
    if (gy == UW_G_CONTROL || gy == UW_G_CR || gy == UW_G_LF)
        return 1;
    if (gy == UW_G_EXTEND || gy == UW_G_ZWJ || gy == UW_G_SPACING || gx == UW_G_PREPEND)
        return 0;
    if (gx == UW_G_L && (gy == UW_G_L || gy == UW_G_V || gy == UW_G_LV || gy == UW_G_LVT))
        return 0;
    if ((gx == UW_G_LV || gx == UW_G_V) && (gy == UW_G_V || gy == UW_G_T))
        return 0;
    if ((gx == UW_G_LVT || gx == UW_G_T) && gy == UW_G_T)
        return 0;
    if (UW_P_EXTPICT(py) && gx == UW_G_ZWJ)
        return 0;
    if (gy == UW_G_RI && gx == UW_G_RI)
        return 0;
    if (UW_P_INCB(py) == UW_INCB_CONSONANT && (UW_P_INCB(px) == UW_INCB_LINKER || UW_P_INCB(px) == UW_INCB_EXTEND))
        return 0;
    return 1;
}

size_t le_prev_start(const le_t* e, const uint8_t* s, size_t p)
{
    size_t r, r2, l, c;
    uint32_t cp, px, py, w;
    if (s[p - 1] >= 0x20 && s[p - 1] < 0x7f && (p == 1 || s[p - 2] < 0x80))
        return p - 1;
    r = cp_start(s, p);
    cp = uw_decode(s + r, p - r, &l);
    py = uw_prop(cp);
    for (;;) {
        if (r == 0)
            break;
        r2 = cp_start(s, r);
        cp = uw_decode(s + r2, r - r2, &l);
        px = uw_prop(cp);
        if (break_certain(px, py))
            break;
        r = r2;
        py = px;
    }
    c = r;
    for (;;) {
        size_t en = uw_next(&e->uo, s, p, c, &w);
        if (en >= p || en <= c)
            return c;
        c = en;
    }
}

void le_fix_junction(le_t* e)
{
    size_t rn, c, l, end;
    uint32_t w;
    if (!e->gap)
        return;
    c = le_prev_start(e, e->b, e->gap);
    for (;;) {
        rn = e->cap - e->gend;
        if (!rn)
            return;
        (void)uw_decode(e->b + e->gend, rn, &l);
        memcpy(e->b + e->gap, e->b + e->gend, l);
        end = uw_next(&e->uo, e->b, e->gap + l, c, &w);
        if (end <= e->gap)
            return;
        e->gap += l;
        e->gend += l;
    }
}

int le_move_cursor(le_t* e, size_t pos)
{
    size_t len = le_len(e);
    const uint8_t* s;
    size_t a;
    if (pos > len)
        pos = len;
    if (pos < len) {
        s = le_at(e, pos, &a);
        while (pos < len && (*s & 0xC0) == 0x80) {
            pos++;
            s = le_at(e, pos, &a);
        }
    }
    le_gap_to(e, pos);
    le_fix_junction(e);
    return 0;
}

int le_set_cursor(le_t* e, size_t pos)
{
    if (e->busy)
        return LE_E_ARG;
    le_begin(e);
    return le_move_cursor(e, pos);
}

int le_is_space(const uint8_t* s, size_t n)
{
    uint32_t cp;
    size_t l;
    cp = uw_decode(s, n, &l);
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

int le_class(const le_t* e, const uint8_t* s, size_t n, int mode)
{
    uint32_t cp, p;
    size_t l;
    (void)e;
    if (le_is_space(s, n))
        return 0;
    if (mode == 1)
        return 2;
    cp = uw_decode(s, n, &l);
    if (cp < 0x80) {
        if ((cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z'))
            return 2;
        return cp == '_' && mode == 2 ? 2 : 1;
    }
    if ((cp >= 0xA1 && cp <= 0xBF && cp != 0xAA && cp != 0xB5 && cp != 0xBA) || cp == 0xD7 || cp == 0xF7)
        return 1;
    if ((cp >= 0x2000 && cp <= 0x206F) || (cp >= 0x20A0 && cp <= 0x20CF) || (cp >= 0x2190 && cp <= 0x2BFF))
        return 1;
    if ((cp >= 0x3001 && cp <= 0x3003) || (cp >= 0x3008 && cp <= 0x3020) || cp == 0x3030 || (cp >= 0x303D && cp <= 0x303F) || cp == 0x30FB)
        return 1;
    if ((cp >= 0xFE10 && cp <= 0xFE1F) || (cp >= 0xFE30 && cp <= 0xFE6F))
        return 1;
    if ((cp >= 0xFF01 && cp <= 0xFF0F) || (cp >= 0xFF1A && cp <= 0xFF20) || (cp >= 0xFF3B && cp <= 0xFF40) || (cp >= 0xFF5B && cp <= 0xFF65))
        return 1;
    p = uw_prop(cp);
    if (UW_P_EXTPICT(p) || (cp >= 0x1F300 && cp <= 0x1FAFF))
        return 1;
    return 2;
}

size_t le_fwd_char(const le_t* e, size_t p)
{
    size_t a;
    const uint8_t* s;
    if (p >= le_len(e))
        return p;
    s = le_at(e, p, &a);
    return p + le_next_len(e, s, a);
}

size_t le_left_start(const le_t* e, size_t p)
{
    return p ? le_prev_start(e, e->b, p) : 0;
}

static int cls_at(const le_t* e, size_t i, size_t* clen, int mode)
{
    size_t a;
    const uint8_t* s = le_at(e, i, &a);
    *clen = le_next_len(e, s, a);
    return le_class(e, s, a, mode);
}

size_t le_fwd_word(const le_t* e, size_t p, int mode, int endpos)
{
    size_t len = le_len(e), i = p, l, last = p;
    int c;
    if (mode == 0) {
        while (i < len && cls_at(e, i, &l, 0) != 2)
            i += l;
        while (i < len && cls_at(e, i, &l, 0) == 2)
            i += l;
        return i;
    }
    if (endpos) {
        last = p;
        if (i < len) {
            (void)cls_at(e, i, &l, mode);
            last = i;
            i += l;
        }
        while (i < len && cls_at(e, i, &l, mode) == 0) {
            last = i;
            i += l;
        }
        if (i >= len)
            return last;
        c = cls_at(e, i, &l, mode);
        while (i < len && cls_at(e, i, &l, mode) == c) {
            last = i;
            i += l;
        }
        return last;
    }
    if (i >= len)
        return i;
    c = cls_at(e, i, &l, mode);
    if (c != 0)
        while (i < len && cls_at(e, i, &l, mode) == c)
            i += l;
    while (i < len && cls_at(e, i, &l, mode) == 0)
        i += l;
    return i;
}

size_t le_back_word(const le_t* e, size_t p, int mode)
{
    size_t i = p, st, l;
    int c;
    if (mode == 0) {
        while (i > 0) {
            st = le_prev_start(e, e->b, i);
            if (cls_at(e, st, &l, 0) == 2)
                break;
            i = st;
        }
        while (i > 0) {
            st = le_prev_start(e, e->b, i);
            if (cls_at(e, st, &l, 0) != 2)
                break;
            i = st;
        }
        return i;
    }
    while (i > 0) {
        st = le_prev_start(e, e->b, i);
        if (cls_at(e, st, &l, mode) != 0)
            break;
        i = st;
    }
    if (!i)
        return 0;
    st = le_prev_start(e, e->b, i);
    c = cls_at(e, st, &l, mode);
    while (i > 0) {
        st = le_prev_start(e, e->b, i);
        if (cls_at(e, st, &l, mode) != c)
            break;
        i = st;
    }
    return i;
}

size_t le_line_start(const le_t* e, size_t p)
{
    if (!e->nl)
        return 0;
    while (p > 0 && e->b[p - 1] != '\n')
        p--;
    return p;
}

size_t le_line_end(const le_t* e, size_t p)
{
    size_t len = le_len(e);
    if (!e->nl)
        return len;
    while (p < len) {
        size_t a;
        const uint8_t* s = le_at(e, p, &a);
        const uint8_t* q = (const uint8_t*)memchr(s, '\n', a);
        if (q)
            return p + (size_t)(q - s);
        p += a;
    }
    return len;
}

size_t le_count_lf(const uint8_t* s, size_t n)
{
    size_t c = 0;
    const uint8_t* q;
    while (n && (q = (const uint8_t*)memchr(s, '\n', n))) {
        c++;
        n -= (size_t)(q - s) + 1;
        s = q + 1;
    }
    return c;
}

int le_busy(const le_t* e)
{
    return e->busy != 0;
}
