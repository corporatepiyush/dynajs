#include "uw-int.h"

#include <string.h>

static size_t uw_ascii_run(const uint8_t* s, size_t i, size_t lim)
{
    while (i + 8 <= lim) {
        uint64_t w;
        memcpy(&w, s + i, 8);
        if (((w - UINT64_C(0x2020202020202020)) | (w + UINT64_C(0x0101010101010101)) | w) & UINT64_C(0x8080808080808080))
            break;
        i += 8;
    }
    while (i < lim && s[i] >= 0x20 && s[i] < 0x7F)
        i++;
    return i;
}

static size_t uw_ascii_run16(const uint16_t* s, size_t i, size_t lim)
{
    while (i < lim && (uint16_t)(s[i] - 0x20) < 0x5F)
        i++;
    return i;
}

static inline uint64_t uw_tab_adv(const uw_opts* o, uint64_t col)
{
    return o->tab ? o->tab - col % o->tab : 0;
}

static inline uint64_t uw_cols(const uw_opts* o, uint32_t w, uint64_t col)
{
    return w == UW_W_TAB ? uw_tab_adv(o, col) : w == UW_W_NL ? 0 : w;
}

static inline int uw_tick(const uw_opts* o, size_t pos, size_t* polled)
{
    if (o->poll && pos - *polled >= UW_POLL_BYTES) {
        *polled = pos;
        return o->poll(o->ud) ? -1 : 0;
    }
    return 0;
}

static inline __attribute__((always_inline)) int uw_width_e(const uw_opts* o, const void* s, size_t n, uint64_t* columns, const int enc)
{
    uint64_t col = 0, best = 0;
    size_t pos = 0;
    uw_carry k = { 0 };
    k.have = 0;
    while (pos < n) {
        size_t lim = n - pos > UW_POLL_BYTES ? pos + UW_POLL_BYTES : n;
        if (pos && o->poll && o->poll(o->ud))
            return -1;
        while (pos < lim) {
            uint32_t w;
            size_t e;
            if (uw_unit_e(s, pos, enc) >= 0x20 && uw_unit_e(s, pos, enc) < 0x7F) {
                size_t j = enc == UW_E_UTF8 ? uw_ascii_run(s, pos, lim) : uw_ascii_run16(s, pos, lim);
                if (j > pos) {
                    if (j < n && uw_unit_e(s, j, enc) >= 0x80)
                        j--;
                    col += j - pos;
                    pos = j;
                    k.have = 0;
                    if (pos >= lim)
                        break;
                }
            }
            e = uw_next_e(o, s, n, pos, &w, &k, enc);
            if (e == pos)
                return -1;
            if (w == UW_W_NL) {
                if (o->multiline) {
                    if (col > best)
                        best = col;
                    col = 0;
                }
            } else
                col += uw_cols(o, w, col);
            pos = e;
        }
    }
    *columns = o->multiline && best > col ? best : col;
    return 0;
}

int uw_width(const uw_opts* o, const uint8_t* s, size_t n, uint64_t* columns)
{
    return uw_width_e(o, s, n, columns, UW_E_UTF8);
}

int uw_width16(const uw_opts* o, const uint16_t* s, size_t n, uint64_t* columns)
{
    return uw_width_e(o, s, n, columns, UW_E_UTF16);
}

uint64_t uw_width_latin1(const uint8_t* s, size_t n, uint32_t ambiguous)
{
    uint64_t col = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        uint32_t c = s[i];
        if (c < 0x80) {
            col += c >= 0x20 && c != 0x7F;
        } else {
            uint32_t w = UW_P_WIDTH(uw_prop_raw(c));
            col += w == 3 ? ambiguous : w;
        }
    }
    return col;
}

int uw_count(const uw_opts* o, const uint8_t* s, size_t n, uint64_t* clusters)
{
    uint64_t cnt = 0;
    size_t pos = 0;
    uw_carry k = { 0 };
    k.have = 0;
    while (pos < n) {
        size_t lim = n - pos > UW_POLL_BYTES ? pos + UW_POLL_BYTES : n;
        if (pos && o->poll && o->poll(o->ud))
            return -1;
        while (pos < lim) {
            uint32_t w;
            size_t e;
            if (s[pos] >= 0x20 && s[pos] < 0x7F) {
                size_t j = uw_ascii_run(s, pos, lim);
                if (j > pos) {
                    if (j < n && s[j] >= 0x80)
                        j--;
                    cnt += j - pos;
                    pos = j;
                    k.have = 0;
                    if (pos >= lim)
                        break;
                }
            }
            e = uw_next_i(o, s, n, pos, &w, &k);
            if (e == pos)
                return -1;
            UW_KEEP(w);
            pos = e;
            cnt++;
        }
    }
    *clusters = cnt;
    return 0;
}

int uw_slice(const uw_opts* o, const uint8_t* s, size_t n, uint64_t c0, uint64_t c1, size_t* b0, size_t* b1)
{
    uint64_t col = 0;
    size_t pos = 0, polled = 0;
    int have = 0;
    *b0 = *b1 = 0;
    while (pos < n && col < c1) {
        uint32_t w;
        uint64_t cw;
        size_t e;
        if (uw_tick(o, pos, &polled))
            return -1;
        e = uw_next(o, s, n, pos, &w);
        if (e == pos)
            return -1;
        cw = uw_cols(o, w, col);
        if (cw && col + cw > c1)
            break;
        if (col >= c0) {
            if (!have) {
                *b0 = pos;
                have = 1;
            }
            *b1 = e;
        }
        col += cw;
        pos = e;
    }
    return 0;
}

static int uw_is_ws(const uw_opts* o, const uint8_t* s, size_t n, size_t pos)
{
    uint32_t c, w;
    size_t len = 1;
    if (s[pos] < 0x80) {
        if (s[pos] != ' ' && s[pos] != '\t')
            return 0;
        if (pos + 1 >= n || s[pos + 1] < 0x80)
            return 1;
    } else {
        c = uw_decode(s + pos, n - pos, &len);
        if (c != 0x1680 && !(c >= 0x2000 && c <= 0x200A && c != 0x2007) && c != 0x205F && c != 0x3000)
            return 0;
    }
    return uw_next(o, s, n, pos, &w) == pos + len;
}

int uw_wrap(const uw_opts* o, const uint8_t* s, size_t n, uint64_t cols, unsigned flags, uw_emit_fn emit, void* ud)
{
    size_t pos = 0, ls = 0, le = 0, polled = 0;
    uint64_t ce = 0;
    int hasc = 0, trim = (flags & UW_WRAP_TRIM) != 0, hard = (flags & UW_WRAP_HARD) != 0;
    if (cols < 1)
        cols = 1;
    for (;;) {
        size_t wstart, e;
        uint64_t wsw = 0, ww = 0, lead, need;
        uint32_t w;
        while (pos < n && uw_is_ws(o, s, n, pos)) {
            if (uw_tick(o, pos, &polled))
                return -1;
            e = uw_next(o, s, n, pos, &w);
            if (e == pos)
                return -1;
            wsw += uw_cols(o, w, ce + wsw);
            pos = e;
        }
        if (pos >= n)
            return emit(ud, ls, (trim ? le : n) - ls) ? -1 : 0;
        e = uw_next(o, s, n, pos, &w);
        if (e == pos)
            return -1;
        if (w == UW_W_NL) {
            if (emit(ud, ls, (trim ? le : pos) - ls))
                return -1;
            pos = ls = le = e;
            ce = 0;
            hasc = 0;
            continue;
        }
        wstart = pos;
        while (pos < n && !uw_is_ws(o, s, n, pos)) {
            if (uw_tick(o, pos, &polled))
                return -1;
            e = uw_next(o, s, n, pos, &w);
            if (e == pos)
                return -1;
            if (w == UW_W_NL)
                break;
            ww += w;
            pos = e;
        }
        lead = wsw;
        if (!hasc && trim) {
            ls = le = wstart;
            lead = 0;
        }
        need = ce + lead + ww;
        if (need > cols && hasc) {
            if (emit(ud, ls, le - ls))
                return -1;
            ls = le = wstart;
            ce = 0;
            hasc = 0;
            lead = 0;
            need = ww;
        } else if (need > cols && lead) {
            ls = le = wstart;
            lead = 0;
            need = ww;
        }
        if (need > cols && hard) {
            size_t ps = wstart, q = wstart;
            uint64_t pw = 0;
            while (q < pos) {
                if (uw_tick(o, q, &polled))
                    return -1;
                e = uw_next(o, s, n, q, &w);
                if (e == q)
                    return -1;
                if (w && pw && pw + w > cols) {
                    if (emit(ud, ps, q - ps))
                        return -1;
                    ps = q;
                    pw = 0;
                }
                pw += w;
                q = e;
            }
            ls = ps;
            ce = pw;
        } else
            ce = need;
        le = pos;
        hasc = 1;
    }
}
