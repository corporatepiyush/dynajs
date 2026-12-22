#include "textk-int.h"

#define TK_MU 0xFDu
#define TK_ML 0xFAu
#define TK_BIT(mask, gc) (((mask) >> (gc)) & 1u)

typedef struct {
    uint32_t cp;
    uint32_t len;
    uint8_t gc;
    uint8_t ws;
} tk_ch_t;

static inline tk_ch_t tk_at(const uint8_t* s, size_t i)
{
    tk_ch_t c;
    uint8_t b = s[i];
    uint8_t v;
    if (b < 0x80u) {
        c.cp = b;
        c.len = 1;
    } else if (b < 0xE0u) {
        c.cp = ((uint32_t)(b & 0x1Fu) << 6) | (s[i + 1] & 0x3Fu);
        c.len = 2;
    } else if (b < 0xF0u) {
        c.cp = ((uint32_t)(b & 0x0Fu) << 12) | ((uint32_t)(s[i + 1] & 0x3Fu) << 6) | (s[i + 2] & 0x3Fu);
        c.len = 3;
    } else {
        c.cp = ((uint32_t)(b & 0x07u) << 18) | ((uint32_t)(s[i + 1] & 0x3Fu) << 12) | ((uint32_t)(s[i + 2] & 0x3Fu) << 6) | (s[i + 3] & 0x3Fu);
        c.len = 4;
    }
    v = tk_cls(c.cp);
    c.gc = v & 31u;
    c.ws = (uint8_t)(v >> 7);
    return c;
}

static inline int tk_is_l(tk_ch_t c)
{
    return c.gc <= DYN_TK_GC_LO;
}

static inline int tk_is_n(tk_ch_t c)
{
    return c.gc >= DYN_TK_GC_ND && c.gc <= DYN_TK_GC_NO;
}

static inline int tk_is_crlf(tk_ch_t c)
{
    return c.cp == 10u || c.cp == 13u;
}

static size_t tk_contraction(const uint8_t* s, size_t n, size_t i)
{
    uint8_t c, lc, d;
    if (i + 1 >= n)
        return 0;
    c = s[i + 1];
    lc = (c >= 'A' && c <= 'Z') ? (uint8_t)(c + 32u) : c;
    if (lc == 's' || lc == 'd' || lc == 'm' || lc == 't')
        return 2;
    if (c == 0xC5u && i + 2 < n && s[i + 2] == 0xBFu)
        return 3;
    if (i + 2 >= n)
        return 0;
    d = s[i + 2];
    d = (d >= 'A' && d <= 'Z') ? (uint8_t)(d + 32u) : d;
    if ((lc == 'l' && d == 'l') || (lc == 'v' && d == 'e') || (lc == 'r' && d == 'e'))
        return 3;
    return 0;
}

static size_t tk_letters(const uint8_t* s, size_t n, size_t i)
{
    while (i < n) {
        tk_ch_t c = tk_at(s, i);
        if (!tk_is_l(c))
            break;
        i += c.len;
    }
    return i;
}

static size_t tk_digits3(const uint8_t* s, size_t n, size_t i)
{
    unsigned k;
    for (k = 0; k < 3 && i < n; k++) {
        tk_ch_t c = tk_at(s, i);
        if (!tk_is_n(c))
            break;
        i += c.len;
    }
    return i;
}

static size_t tk_punct(const uint8_t* s, size_t n, size_t pos, int slash)
{
    size_t i = pos, j;
    if (s[i] == ' ')
        i++;
    j = i;
    while (j < n) {
        tk_ch_t c = tk_at(s, j);
        if (c.ws || tk_is_l(c) || tk_is_n(c))
            break;
        j += c.len;
    }
    if (j == i)
        return 0;
    while (j < n && (s[j] == '\r' || s[j] == '\n' || (slash && s[j] == '/')))
        j++;
    return j;
}

typedef struct {
    size_t end;
    size_t crlf_end;
    size_t last_start;
    size_t count;
} tk_ws_t;

static tk_ws_t tk_ws_run(const uint8_t* s, size_t n, size_t pos)
{
    tk_ws_t r;
    size_t i = pos;
    r.crlf_end = 0;
    r.last_start = pos;
    r.count = 0;
    while (i < n) {
        tk_ch_t c = tk_at(s, i);
        if (!c.ws)
            break;
        r.last_start = i;
        i += c.len;
        r.count++;
        if (tk_is_crlf(c))
            r.crlf_end = i;
    }
    r.end = i;
    return r;
}

static size_t tk_split_cl100k(const uint8_t* s, size_t n, size_t pos)
{
    tk_ch_t c0 = tk_at(s, pos);
    size_t e;
    tk_ws_t w;
    if (c0.cp == '\'') {
        e = tk_contraction(s, n, pos);
        if (e)
            return pos + e;
    }
    if (tk_is_l(c0))
        return tk_letters(s, n, pos + c0.len);
    if (!tk_is_crlf(c0) && !tk_is_n(c0) && pos + c0.len < n) {
        tk_ch_t c1 = tk_at(s, pos + c0.len);
        if (tk_is_l(c1))
            return tk_letters(s, n, pos + c0.len + c1.len);
    }
    if (tk_is_n(c0))
        return tk_digits3(s, n, pos);
    e = tk_punct(s, n, pos, 0);
    if (e)
        return e;
    w = tk_ws_run(s, n, pos);
    if (w.end == n)
        return n;
    if (w.crlf_end)
        return w.crlf_end;
    if (w.count >= 2)
        return w.last_start;
    return pos + c0.len;
}

static size_t tk_word_suffix(const uint8_t* s, size_t n, size_t e)
{
    if (e < n && s[e] == '\'')
        return e + tk_contraction(s, n, e);
    return e;
}

static size_t tk_o_main(const uint8_t* s, size_t n, size_t q, int lower_first)
{
    size_t i = q, lw_end = 0, e;
    if (lower_first) {
        while (i < n) {
            tk_ch_t c = tk_at(s, i);
            if (!TK_BIT(TK_MU, c.gc))
                break;
            i += c.len;
            if (TK_BIT(TK_ML, c.gc))
                lw_end = i;
        }
        if (i < n && TK_BIT(TK_ML, tk_at(s, i).gc)) {
            e = i;
        } else if (lw_end) {
            return tk_word_suffix(s, n, lw_end);
        } else {
            return 0;
        }
        while (e < n) {
            tk_ch_t c = tk_at(s, e);
            if (!TK_BIT(TK_ML, c.gc))
                break;
            e += c.len;
        }
        return tk_word_suffix(s, n, e);
    }
    while (i < n) {
        tk_ch_t c = tk_at(s, i);
        if (!TK_BIT(TK_MU, c.gc))
            break;
        i += c.len;
    }
    if (i == q)
        return 0;
    while (i < n) {
        tk_ch_t c = tk_at(s, i);
        if (!TK_BIT(TK_ML, c.gc))
            break;
        i += c.len;
    }
    return tk_word_suffix(s, n, i);
}

static size_t tk_o_word(const uint8_t* s, size_t n, size_t pos, tk_ch_t c0, int lower_first)
{
    size_t r;
    if (!tk_is_crlf(c0) && !tk_is_l(c0) && !tk_is_n(c0) && pos + c0.len < n) {
        r = tk_o_main(s, n, pos + c0.len, lower_first);
        if (r)
            return r;
    }
    if (TK_BIT(TK_MU, c0.gc) || TK_BIT(TK_ML, c0.gc))
        return tk_o_main(s, n, pos, lower_first);
    return 0;
}

static size_t tk_split_o200k(const uint8_t* s, size_t n, size_t pos)
{
    tk_ch_t c0 = tk_at(s, pos);
    size_t e;
    tk_ws_t w;
    e = tk_o_word(s, n, pos, c0, 1);
    if (e)
        return e;
    e = tk_o_word(s, n, pos, c0, 0);
    if (e)
        return e;
    if (tk_is_n(c0))
        return tk_digits3(s, n, pos);
    e = tk_punct(s, n, pos, 1);
    if (e)
        return e;
    w = tk_ws_run(s, n, pos);
    if (w.crlf_end)
        return w.crlf_end;
    if (w.end == n)
        return n;
    if (w.count >= 2)
        return w.last_start;
    return w.end;
}

static size_t tk_gpt2_contraction(const uint8_t* s, size_t n, size_t i)
{
    uint8_t c, d;
    if (i + 1 >= n)
        return 0;
    c = s[i + 1];
    if (c == 's' || c == 't' || c == 'm' || c == 'd')
        return 2;
    if (i + 2 >= n)
        return 0;
    d = s[i + 2];
    if ((c == 'r' && d == 'e') || (c == 'v' && d == 'e') || (c == 'l' && d == 'l'))
        return 3;
    return 0;
}

static size_t tk_split_gpt2(const uint8_t* s, size_t n, size_t pos)
{
    tk_ch_t c0 = tk_at(s, pos), c1;
    size_t j, e;
    tk_ws_t w;
    if (c0.cp == '\'') {
        e = tk_gpt2_contraction(s, n, pos);
        if (e)
            return pos + e;
    }
    j = pos;
    if (s[j] == ' ')
        j++;
    if (j < n) {
        c1 = tk_at(s, j);
        if (tk_is_l(c1)) {
            while (j < n) {
                tk_ch_t c = tk_at(s, j);
                if (!tk_is_l(c))
                    break;
                j += c.len;
            }
            return j;
        }
        if (tk_is_n(c1)) {
            while (j < n) {
                tk_ch_t c = tk_at(s, j);
                if (!tk_is_n(c))
                    break;
                j += c.len;
            }
            return j;
        }
        if (!c1.ws) {
            while (j < n) {
                tk_ch_t c = tk_at(s, j);
                if (c.ws || tk_is_l(c) || tk_is_n(c))
                    break;
                j += c.len;
            }
            return j;
        }
    }
    w = tk_ws_run(s, n, pos);
    if (w.end == n)
        return n;
    if (w.count >= 2)
        return w.last_start;
    return w.end;
}

size_t dyn_tk_split_next(int pattern, const uint8_t* s, size_t n, size_t pos)
{
    if (pattern == DYN_TK_PAT_GPT2)
        return tk_split_gpt2(s, n, pos);
    if (pattern == DYN_TK_PAT_O200K)
        return tk_split_o200k(s, n, pos);
    return tk_split_cl100k(s, n, pos);
}
