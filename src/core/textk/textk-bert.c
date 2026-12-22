#include "textk-int.h"

typedef struct {
    uint32_t cp;
    uint32_t rs;
    uint32_t re;
    uint32_t cc;
} bn_mark_t;

typedef struct {
    const dyn_tk_bert_t* cfg;
    int want;
    int ident;
    int err;
    uint8_t* p;
    size_t n;
    size_t cap;
    uint32_t* ost;
    uint32_t* oen;
    bn_mark_t* pend;
    size_t pn;
    size_t pcap;
    size_t src_n;
} bn_t;

static int bn_reserve(bn_t* b, size_t add)
{
    size_t need = b->n + add, nc;
    if (b->err)
        return 0;
    if (need <= b->cap)
        return 1;
    nc = b->cap + b->cap / 2 + 64;
    if (nc < need)
        nc = need;
    {
        uint8_t* np = dyn_tk_realloc(b->p, nc);
        if (!np) {
            b->err = 1;
            return 0;
        }
        b->p = np;
    }
    if (b->want && !b->ident) {
        uint32_t* a = dyn_tk_realloc(b->ost, nc * sizeof *a);
        uint32_t* e;
        if (!a) {
            b->err = 1;
            return 0;
        }
        b->ost = a;
        e = dyn_tk_realloc(b->oen, nc * sizeof *e);
        if (!e) {
            b->err = 1;
            return 0;
        }
        b->oen = e;
    }
    b->cap = nc;
    return 1;
}

static int bn_diverge(bn_t* b)
{
    size_t i;
    b->ident = 0;
    if (!b->want)
        return 1;
    b->ost = dyn_tk_malloc((b->cap ? b->cap : 64) * sizeof *b->ost);
    b->oen = dyn_tk_malloc((b->cap ? b->cap : 64) * sizeof *b->oen);
    if (!b->ost || !b->oen) {
        b->err = 1;
        return 0;
    }
    for (i = 0; i < b->n; i++) {
        b->ost[i] = (uint32_t)i;
        b->oen[i] = (uint32_t)(i + 1);
    }
    return 1;
}

static void bn_put(bn_t* b, uint32_t cp, uint32_t rs, uint32_t re)
{
    uint8_t tmp[4];
    size_t l, i;
    if (cp < 0x80u) {
        tmp[0] = (uint8_t)cp;
        l = 1;
    } else if (cp < 0x800u) {
        tmp[0] = (uint8_t)(0xC0u | (cp >> 6));
        tmp[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        l = 2;
    } else if (cp < 0x10000u) {
        tmp[0] = (uint8_t)(0xE0u | (cp >> 12));
        tmp[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        l = 3;
    } else {
        tmp[0] = (uint8_t)(0xF0u | (cp >> 18));
        tmp[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        tmp[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
        l = 4;
    }
    if (b->ident && (rs != b->n || re != b->n + l)) {
        if (!bn_diverge(b))
            return;
    }
    if (!bn_reserve(b, l))
        return;
    memcpy(b->p + b->n, tmp, l);
    if (b->want && !b->ident)
        for (i = 0; i < l; i++) {
            b->ost[b->n + i] = rs;
            b->oen[b->n + i] = re;
        }
    b->n += l;
}

static int bn_mark_cmp(const void* x, const void* y)
{
    const bn_mark_t *a = x, *c = y;
    if (a->cc != c->cc)
        return a->cc < c->cc ? -1 : 1;
    return a->rs < c->rs ? -1 : a->rs > c->rs ? 1 : (a->cp < c->cp ? -1 : a->cp > c->cp);
}

static void bn_lower_put(bn_t* b, uint32_t cp, uint32_t rs, uint32_t re)
{
    if (b->cfg->lower) {
        if (cp == 0x130u) {
            bn_put(b, 'i', rs, re);
            bn_put(b, 0x307u, rs, re);
            return;
        }
        cp = dyn_tk_lower(cp);
    }
    bn_put(b, cp, rs, re);
}

static void bn_flush(bn_t* b)
{
    size_t i, j;
    if (!b->pn)
        return;
    if (b->pn <= 32) {
        for (i = 1; i < b->pn; i++) {
            bn_mark_t v = b->pend[i];
            for (j = i; j > 0 && b->pend[j - 1].cc > v.cc; j--)
                b->pend[j] = b->pend[j - 1];
            b->pend[j] = v;
        }
    } else {
        qsort(b->pend, b->pn, sizeof *b->pend, bn_mark_cmp);
    }
    for (i = 0; i < b->pn; i++)
        bn_lower_put(b, b->pend[i].cp, b->pend[i].rs, b->pend[i].re);
    b->pn = 0;
}

static void bn_stage(bn_t* b, uint32_t cp, uint32_t rs, uint32_t re)
{
    uint32_t d[32];
    size_t n, i;
    if (b->cfg->marks) {
        unsigned g = tk_cls(cp) & 31u;
        if (g >= DYN_TK_GC_MN && g <= DYN_TK_GC_ME)
            return;
    }
    if (!b->cfg->strip) {
        bn_lower_put(b, cp, rs, re);
        return;
    }
    n = tk_decompose(cp, 0, d);
    for (i = 0; i < n; i++) {
        uint32_t c = d[i], cc;
        if ((tk_cls(c) & 31u) == DYN_TK_GC_MN)
            continue;
        cc = tk_ninfo(c) & 0xFFu;
        if (cc) {
            if (b->pn == b->pcap) {
                size_t nc = b->pcap ? b->pcap * 2 : 16;
                bn_mark_t* np = dyn_tk_realloc(b->pend, nc * sizeof *np);
                if (!np) {
                    b->err = 1;
                    return;
                }
                b->pend = np;
                b->pcap = nc;
            }
            b->pend[b->pn].cp = c;
            b->pend[b->pn].rs = rs;
            b->pend[b->pn].re = re;
            b->pend[b->pn].cc = cc;
            b->pn++;
            continue;
        }
        bn_flush(b);
        bn_lower_put(b, c, rs, re);
    }
}

static int bn_is_chinese(uint32_t c)
{
    return (c >= 0x4E00u && c <= 0x9FFFu) || (c >= 0x3400u && c <= 0x4DBFu) || (c >= 0x20000u && c <= 0x2A6DFu) || (c >= 0x2A700u && c <= 0x2B73Fu) ||
        (c >= 0x2B740u && c <= 0x2B81Fu) || (c >= 0x2B920u && c <= 0x2CEAFu) || (c >= 0xF900u && c <= 0xFAFFu) || (c >= 0x2F800u && c <= 0x2FA1Fu);
}

static uint32_t bn_get(const uint8_t* s, size_t n, size_t* i)
{
    size_t k = *i;
    uint32_t b = s[k], c;
    if (b < 0x80u) {
        *i = k + 1;
        return b;
    }
    if (b >= 0xC2u && b < 0xE0u && k + 1 < n && (s[k + 1] & 0xC0u) == 0x80u) {
        *i = k + 2;
        return ((b & 0x1Fu) << 6) | (s[k + 1] & 0x3Fu);
    }
    if (b >= 0xE0u && b < 0xF0u && k + 2 < n && (s[k + 1] & 0xC0u) == 0x80u && (s[k + 2] & 0xC0u) == 0x80u) {
        c = ((b & 0x0Fu) << 12) | ((uint32_t)(s[k + 1] & 0x3Fu) << 6) | (s[k + 2] & 0x3Fu);
        if (c >= 0x800u && (c < 0xD800u || c > 0xDFFFu)) {
            *i = k + 3;
            return c;
        }
    }
    if (b >= 0xF0u && b < 0xF5u && k + 3 < n && (s[k + 1] & 0xC0u) == 0x80u && (s[k + 2] & 0xC0u) == 0x80u && (s[k + 3] & 0xC0u) == 0x80u) {
        c = ((b & 0x07u) << 18) | ((uint32_t)(s[k + 1] & 0x3Fu) << 12) | ((uint32_t)(s[k + 2] & 0x3Fu) << 6) | (s[k + 3] & 0x3Fu);
        if (c >= 0x10000u && c <= 0x10FFFFu) {
            *i = k + 4;
            return c;
        }
    }
    *i = k + 1;
    return 0xFFFDu;
}

static int bn_is_ws(uint32_t c)
{
    return c == '\t' || c == '\n' || c == '\r' || (tk_cls(c) & 0x80u) != 0;
}

static int bn_is_control(uint32_t c)
{
    unsigned g;
    if (c == '\t' || c == '\n' || c == '\r')
        return 0;
    g = tk_cls(c) & 31u;
    return g >= DYN_TK_GC_CC;
}

void dyn_tk_nstr_free(dyn_tk_nstr_t* o)
{
    dyn_tk_free(o->p);
    dyn_tk_free(o->ost);
    dyn_tk_free(o->oen);
    memset(o, 0, sizeof *o);
}

static void bn_ascii_table(const dyn_tk_bert_t* cfg, uint8_t* m)
{
    unsigned c;
    for (c = 0; c < 128; c++) {
        unsigned v = c;
        if (cfg->clean) {
            if (c == 0 || (c < 0x20u && c != '\t' && c != '\n' && c != '\r') || c == 0x7Fu)
                v = 0xFF;
            else if (c == '\t' || c == '\n' || c == '\r')
                v = ' ';
        }
        if (v != 0xFF && cfg->lower && c >= 'A' && c <= 'Z')
            v = c + 32;
        m[c] = (uint8_t)v;
    }
}

int dyn_tk_bert_normalize(const dyn_tk_bert_t* cfg, const uint8_t* s, size_t n, int want_align, dyn_tk_nstr_t* out)
{
    bn_t b;
    size_t i = 0;
    uint8_t amap[128];
    memset(&b, 0, sizeof b);
    bn_ascii_table(cfg, amap);
    b.cfg = cfg;
    b.want = want_align;
    b.ident = 1;
    b.src_n = n;
    b.cap = n + n / 8 + 16;
    b.p = dyn_tk_malloc(b.cap);
    if (!b.p)
        return DYN_TK_E_NOMEM;
    memset(out, 0, sizeof *out);
    while (i < n && !b.err) {
        size_t at = i;
        uint32_t c;
        if (s[i] < 0x80u) {
            uint8_t ch = amap[s[i++]];
            if (ch == 0xFF) {
                if (b.ident && !bn_diverge(&b))
                    break;
                continue;
            }
            if (b.pn)
                bn_flush(&b);
            if (b.n < b.cap && (b.ident ? b.n == at : 1)) {
                b.p[b.n] = ch;
                if (b.want && !b.ident) {
                    b.ost[b.n] = (uint32_t)at;
                    b.oen[b.n] = (uint32_t)i;
                }
                b.n++;
                continue;
            }
            bn_put(&b, ch, (uint32_t)at, (uint32_t)i);
            continue;
        }
        c = bn_get(s, n, &i);
        if (cfg->clean) {
            if (c == 0xFFFDu || bn_is_control(c)) {
                if (b.ident && !bn_diverge(&b))
                    break;
                continue;
            }
            if (bn_is_ws(c))
                c = ' ';
        }
        if (cfg->chinese && bn_is_chinese(c)) {
            bn_stage(&b, ' ', (uint32_t)at, (uint32_t)i);
            bn_stage(&b, c, (uint32_t)at, (uint32_t)i);
            bn_stage(&b, ' ', (uint32_t)at, (uint32_t)i);
        } else {
            bn_stage(&b, c, (uint32_t)at, (uint32_t)i);
        }
    }
    bn_flush(&b);
    dyn_tk_free(b.pend);
    if (b.err) {
        dyn_tk_free(b.p);
        dyn_tk_free(b.ost);
        dyn_tk_free(b.oen);
        return DYN_TK_E_NOMEM;
    }
    out->p = b.p;
    out->n = b.n;
    out->ost = b.ost;
    out->oen = b.oen;
    return 0;
}

static int bp_class(uint32_t c)
{
    unsigned g;
    if (c < 0x80u) {
        if (c == ' ' || (c >= 9 && c <= 13))
            return 1;
        return (c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126) ? 2 : 0;
    }
    if (bn_is_ws(c))
        return 1;
    g = tk_cls(c) & 31u;
    return g >= DYN_TK_GC_PC && g <= DYN_TK_GC_PO ? 2 : 0;
}

int dyn_tk_is_punct(uint32_t c)
{
    return bp_class(c) == 2;
}

uint32_t dyn_tk_utf8_next(const uint8_t* s, size_t n, size_t* i)
{
    return bn_get(s, n, i);
}

static const uint8_t bp_ascii[128] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 2, 2,
    2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 2,
    2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 0,
};

int dyn_tk_bert_next(const uint8_t* s, size_t n, size_t* pos, size_t* start, size_t* end)
{
    size_t i = *pos;
    while (i < n) {
        size_t k = i + 1;
        int cl;
        if (s[i] < 0x80u) {
            cl = bp_ascii[s[i]];
        } else {
            k = i;
            cl = bp_class(bn_get(s, n, &k));
        }
        if (cl == 1) {
            i = k;
            continue;
        }
        *start = i;
        if (cl == 2) {
            *end = k;
            *pos = k;
            return 1;
        }
        i = k;
        while (i < n) {
            if (s[i] < 0x80u) {
                if (bp_ascii[s[i]] != 0)
                    break;
                i++;
                continue;
            }
            k = i;
            if (bp_class(bn_get(s, n, &k)) != 0)
                break;
            i = k;
        }
        *end = i;
        *pos = i;
        return 1;
    }
    *pos = n;
    return 0;
}
