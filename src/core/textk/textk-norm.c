#include "textk-int.h"

#define NF_CCC_SHIFT 21
#define NF_CP_MASK 0x1FFFFFu
#define NF_INSERT_MAX 32u

typedef struct {
    uint8_t* p;
    size_t n;
    size_t cap;
} nf_ob_t;

typedef struct {
    uint32_t v;
    uint32_t cons;
} nf_ent_t;

typedef struct {
    uint32_t rs;
    uint32_t re;
} nf_src_t;

typedef struct {
    int compose;
    int compat;
    int err;
    int nostart;
    int want;
    nf_ob_t ob;
    uint32_t* ost;
    uint32_t* oen;
    nf_ent_t* seg;
    size_t segn;
    size_t segcap;
    nf_ent_t* tmp;
    size_t tmpcap;
    nf_src_t* src;
    size_t srcn;
    size_t srccap;
    nf_src_t last;
} nf_t;

static int nf_ob_reserve(nf_t* f, size_t add)
{
    size_t need = f->ob.n + add, nc;
    uint8_t* np;
    if (f->err)
        return 0;
    if (need <= f->ob.cap)
        return 1;
    nc = f->ob.cap + f->ob.cap / 2 + 64;
    if (nc < need)
        nc = need;
    np = dyn_tk_realloc(f->ob.p, nc);
    if (!np) {
        f->err = 1;
        return 0;
    }
    f->ob.p = np;
    if (f->want) {
        uint32_t* a = dyn_tk_realloc(f->ost, nc * sizeof *a);
        uint32_t* e;
        if (!a) {
            f->err = 1;
            return 0;
        }
        f->ost = a;
        e = dyn_tk_realloc(f->oen, nc * sizeof *e);
        if (!e) {
            f->err = 1;
            return 0;
        }
        f->oen = e;
    }
    f->ob.cap = nc;
    return 1;
}

static size_t nf_put(uint8_t* o, uint32_t cp)
{
    if (cp < 0x80u) {
        o[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800u) {
        o[0] = (uint8_t)(0xC0u | (cp >> 6));
        o[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        o[0] = (uint8_t)(0xE0u | (cp >> 12));
        o[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        o[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    o[0] = (uint8_t)(0xF0u | (cp >> 18));
    o[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
    o[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
    o[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
    return 4;
}

static uint32_t nf_get(const uint8_t* s, size_t n, size_t* i)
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
        if (c >= 0x800u) {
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

static uint32_t nf_compose(uint32_t a, uint32_t b)
{
    size_t lo, hi;
    uint64_t key;
    if (a - 0x1100u < 19u && b - 0x1161u < 21u)
        return TK_SBASE + ((a - 0x1100u) * 21u + (b - 0x1161u)) * 28u;
    if (a - TK_SBASE < TK_SCOUNT && (a - TK_SBASE) % 28u == 0 && b - 0x11A7u < 28u && b != 0x11A7u)
        return a + (b - 0x11A7u);
    if (((tk_ninfo(b) >> 10) & 3u) != 1u)
        return 0;
    key = (uint64_t)a * 0x200000ull + b;
    lo = 0;
    hi = sizeof textk_comp_key / sizeof textk_comp_key[0];
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (textk_comp_key[mid] < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < sizeof textk_comp_key / sizeof textk_comp_key[0] && textk_comp_key[lo] == key)
        return textk_comp_val[lo];
    return 0;
}

static int nf_seg_reserve(nf_t* f, size_t need)
{
    nf_ent_t* np;
    size_t nc;
    if (need <= f->segcap)
        return 1;
    nc = f->segcap ? f->segcap * 2 : 16;
    while (nc < need)
        nc *= 2;
    np = dyn_tk_realloc(f->seg, nc * sizeof *np);
    if (!np) {
        f->err = 1;
        return 0;
    }
    f->seg = np;
    f->segcap = nc;
    return 1;
}

static void nf_sort(nf_t* f, nf_ent_t* a, size_t n)
{
    size_t i, j;
    if (n < 2)
        return;
    if (n <= NF_INSERT_MAX) {
        for (i = 1; i < n; i++) {
            nf_ent_t v = a[i];
            uint32_t c = v.v >> NF_CCC_SHIFT;
            for (j = i; j > 0 && (a[j - 1].v >> NF_CCC_SHIFT) > c; j--)
                a[j] = a[j - 1];
            a[j] = v;
        }
        return;
    }
    {
        size_t cnt[256], pos = 0;
        nf_ent_t* t;
        if (f->tmpcap < n) {
            nf_ent_t* np = dyn_tk_realloc(f->tmp, n * sizeof *np);
            if (!np) {
                f->err = 1;
                return;
            }
            f->tmp = np;
            f->tmpcap = n;
        }
        t = f->tmp;
        memset(cnt, 0, sizeof cnt);
        for (i = 0; i < n; i++)
            cnt[a[i].v >> NF_CCC_SHIFT]++;
        for (i = 0; i < 256; i++) {
            size_t c = cnt[i];
            cnt[i] = pos;
            pos += c;
        }
        for (i = 0; i < n; i++)
            t[cnt[a[i].v >> NF_CCC_SHIFT]++] = a[i];
        memcpy(a, t, n * sizeof *a);
    }
}

static void nf_run(nf_t* f)
{
    size_t i, w;
    uint32_t starter, last;
    if (f->segn < 2 && !f->nostart)
        return;
    if (f->nostart) {
        nf_sort(f, f->seg, f->segn);
        return;
    }
    nf_sort(f, f->seg + 1, f->segn - 1);
    if (!f->compose)
        return;
    starter = f->seg[0].v;
    last = 0;
    w = 1;
    for (i = 1; i < f->segn; i++) {
        nf_ent_t ch = f->seg[i];
        uint32_t cc = ch.v >> NF_CCC_SHIFT, comp = nf_compose(starter & NF_CP_MASK, ch.v & NF_CP_MASK);
        if (comp && (last < cc || last == 0)) {
            starter = comp;
            f->seg[0].v = comp;
            f->seg[0].cons += ch.cons;
        } else {
            f->seg[w++] = ch;
            last = cc;
        }
    }
    f->segn = w;
}

static void nf_flush(nf_t* f)
{
    size_t i, ci = 0;
    if (!f->segn) {
        f->srcn = 0;
        return;
    }
    if (!nf_ob_reserve(f, f->segn * 4)) {
        f->segn = 0;
        return;
    }
    for (i = 0; i < f->segn; i++) {
        size_t l = nf_put(f->ob.p + f->ob.n, f->seg[i].v & NF_CP_MASK), k;
        if (f->want) {
            nf_src_t al = f->last;
            uint32_t c = f->seg[i].cons;
            if (c && ci < f->srcn) {
                al = f->src[ci];
                ci += c;
                f->last = f->src[ci - 1 < f->srcn ? ci - 1 : f->srcn - 1];
            }
            for (k = 0; k < l; k++) {
                f->ost[f->ob.n + k] = al.rs;
                f->oen[f->ob.n + k] = al.re;
            }
        }
        f->ob.n += l;
    }
    f->srcn = 0;
    f->segn = 0;
}

static void nf_src_add(nf_t* f, uint32_t rs, uint32_t re)
{
    if (!f->want || f->err)
        return;
    if (f->srcn == f->srccap) {
        size_t nc = f->srccap ? f->srccap * 2 : 16;
        nf_src_t* np = dyn_tk_realloc(f->src, nc * sizeof *np);
        if (!np) {
            f->err = 1;
            return;
        }
        f->src = np;
        f->srccap = nc;
    }
    f->src[f->srcn].rs = rs;
    f->src[f->srcn].re = re;
    f->srcn++;
}

static void nf_push(nf_t* f, uint32_t cp, uint32_t cons, uint32_t rs, uint32_t re)
{
    uint32_t cc = tk_ninfo(cp) & 0xFFu;
    if (f->err)
        return;
    if (cc == 0) {
        if (f->segn) {
            nf_run(f);
            if (f->compose && f->segn == 1 && !f->nostart) {
                uint32_t comp = nf_compose(f->seg[0].v & NF_CP_MASK, cp);
                if (comp) {
                    f->seg[0].v = comp;
                    f->seg[0].cons += cons;
                    if (cons)
                        nf_src_add(f, rs, re);
                    return;
                }
            }
            nf_flush(f);
        }
        f->nostart = 0;
    } else if (!f->segn) {
        f->nostart = 1;
    }
    if (!nf_seg_reserve(f, f->segn + 1))
        return;
    f->seg[f->segn].v = cp | (cc << NF_CCC_SHIFT);
    f->seg[f->segn].cons = cons;
    if (cons)
        nf_src_add(f, rs, re);
    f->segn++;
}

size_t tk_decompose(uint32_t cp, int compat, uint32_t* out)
{
    uint16_t info = tk_ninfo(cp);
    if (cp - TK_SBASE < TK_SCOUNT) {
        uint32_t s = cp - TK_SBASE, t = 0x11A7u + s % 28u;
        out[0] = 0x1100u + s / 588u;
        out[1] = 0x1161u + (s % 588u) / 28u;
        if (t == 0x11A7u)
            return 2;
        out[2] = t;
        return 3;
    }
    if (info & (compat ? TK_NI_NFKD : TK_NI_NFD)) {
        unsigned r = tk_dec_rec(cp);
        if (r) {
            const uint16_t* u;
            size_t len, i, k = 0;
            r--;
            u = textk_dec_pool + (compat ? textk_dec_koff[r] : textk_dec_coff[r]);
            len = compat ? textk_dec_klen[r] : textk_dec_clen[r];
            for (i = 0; i < len; i++) {
                uint32_t c = u[i];
                if (c >= 0xD800u && c < 0xDC00u && i + 1 < len) {
                    c = 0x10000u + ((c - 0xD800u) << 10) + (u[i + 1] - 0xDC00u);
                    i++;
                }
                out[k++] = c;
            }
            return k;
        }
    }
    out[0] = cp;
    return 1;
}

static void nf_feed(nf_t* f, uint32_t cp, uint32_t rs, uint32_t re)
{
    uint32_t d[32];
    size_t n = tk_decompose(cp, f->compat, d), i;
    for (i = 0; i < n; i++)
        nf_push(f, d[i], i == 0, rs, re);
}

static size_t nf_qc_scan(int form, const uint8_t* s, size_t n)
{
    size_t i = 0;
    uint16_t bad = form == DYN_TK_NFC ? (uint16_t)(3u << 10) : form == DYN_TK_NFKC ? (uint16_t)(3u << 12) : form == DYN_TK_NFD ? TK_NI_NFD : TK_NI_NFKD;
    unsigned last = 0;
    while (i < n) {
        size_t at = i;
        uint32_t cp;
        uint16_t info;
        unsigned cc;
        if (s[i] < 0x80u) {
            while (i + 8 <= n && (tk_load64(s + i) & 0x8080808080808080ull) == 0)
                i += 8;
            while (i < n && s[i] < 0x80u)
                i++;
            last = 0;
            if (i >= n)
                return n;
            continue;
        }
        cp = nf_get(s, n, &i);
        info = tk_ninfo(cp);
        cc = info & 0xFFu;
        if ((info & bad) || (cc && last > cc))
            return at;
        last = cc;
    }
    return n;
}

static size_t nf_back(int form, const uint8_t* s, size_t n, size_t p)
{
    uint16_t mask = form == DYN_TK_NFC ? (uint16_t)(3u << 10) : form == DYN_TK_NFKC ? (uint16_t)(3u << 12) : form == DYN_TK_NFD ? TK_NI_NFD : TK_NI_NFKD;
    size_t q = p;
    for (;;) {
        size_t e = q;
        uint16_t info = tk_ninfo(nf_get(s, n, &e));
        if ((info & 0xFFu) == 0 && !(info & mask))
            return q;
        if (q == 0)
            return 0;
        q--;
        while (q > 0 && (s[q] & 0xC0u) == 0x80u)
            q--;
    }
}

int dyn_tk_normalize_aligned(int form, const uint8_t* s, size_t n, uint8_t** out, size_t* outn, uint32_t** ost, uint32_t** oen)
{
    nf_t f;
    size_t p, q, i;
    if (form < DYN_TK_NFC || form > DYN_TK_NFKD)
        return DYN_TK_E_ARG;
    p = nf_qc_scan(form, s, n);
    if (p >= n) {
        *out = NULL;
        *outn = n;
        if (ost) {
            *ost = NULL;
            *oen = NULL;
        }
        return 1;
    }
    q = nf_back(form, s, n, p);
    memset(&f, 0, sizeof f);
    f.compose = form == DYN_TK_NFC || form == DYN_TK_NFKC;
    f.compat = form == DYN_TK_NFKC || form == DYN_TK_NFKD;
    f.want = ost != NULL;
    f.ob.cap = n + n / 4 + 64;
    f.ob.p = dyn_tk_malloc(f.ob.cap);
    if (f.want) {
        f.ost = dyn_tk_malloc(f.ob.cap * sizeof *f.ost);
        f.oen = dyn_tk_malloc(f.ob.cap * sizeof *f.oen);
    }
    if (!f.ob.p || (f.want && (!f.ost || !f.oen))) {
        dyn_tk_free(f.ob.p);
        dyn_tk_free(f.ost);
        dyn_tk_free(f.oen);
        return DYN_TK_E_NOMEM;
    }
    memcpy(f.ob.p, s, q);
    if (f.want) {
        size_t at = 0;
        while (at < q) {
            size_t st = at, k;
            nf_get(s, q, &at);
            for (k = st; k < at; k++) {
                f.ost[k] = (uint32_t)st;
                f.oen[k] = (uint32_t)at;
            }
            f.last.rs = (uint32_t)st;
            f.last.re = (uint32_t)at;
        }
    }
    f.ob.n = q;
    i = q;
    while (i < n && !f.err) {
        if (s[i] < 0x80u) {
            size_t j = i + 1;
            while (j < n && s[j] < 0x80u)
                j++;
            if (j - i >= 2) {
                nf_run(&f);
                nf_flush(&f);
                f.nostart = 0;
                if (!nf_ob_reserve(&f, j - 1 - i))
                    break;
                memcpy(f.ob.p + f.ob.n, s + i, j - 1 - i);
                if (f.want) {
                    size_t k;
                    for (k = i; k < j - 1; k++) {
                        f.ost[f.ob.n + (k - i)] = (uint32_t)k;
                        f.oen[f.ob.n + (k - i)] = (uint32_t)k + 1;
                    }
                    f.last.rs = (uint32_t)(j - 2);
                    f.last.re = (uint32_t)(j - 1);
                }
                f.ob.n += j - 1 - i;
                i = j - 1;
            }
        }
        {
            size_t at = i;
            uint32_t c = nf_get(s, n, &i);
            nf_feed(&f, c, (uint32_t)at, (uint32_t)i);
        }
    }
    nf_run(&f);
    nf_flush(&f);
    dyn_tk_free(f.seg);
    dyn_tk_free(f.tmp);
    dyn_tk_free(f.src);
    if (f.err) {
        dyn_tk_free(f.ob.p);
        dyn_tk_free(f.ost);
        dyn_tk_free(f.oen);
        return DYN_TK_E_NOMEM;
    }
    if (f.ob.n == n && memcmp(f.ob.p, s, n) == 0) {
        dyn_tk_free(f.ob.p);
        dyn_tk_free(f.ost);
        dyn_tk_free(f.oen);
        *out = NULL;
        *outn = n;
        if (ost) {
            *ost = NULL;
            *oen = NULL;
        }
        return 1;
    }
    *out = f.ob.p;
    *outn = f.ob.n;
    if (ost) {
        *ost = f.ost;
        *oen = f.oen;
    }
    return 0;
}

int dyn_tk_normalize(int form, const uint8_t* s, size_t n, uint8_t** out, size_t* outn)
{
    return dyn_tk_normalize_aligned(form, s, n, out, outn, NULL, NULL);
}

int dyn_tk_is_normalized(int form, const uint8_t* s, size_t n)
{
    uint8_t* o = NULL;
    size_t on;
    int rc;
    if (nf_qc_scan(form, s, n) >= n)
        return 1;
    rc = dyn_tk_normalize(form, s, n, &o, &on);
    dyn_tk_free(o);
    return rc == 1;
}

void dyn_tk_free_buf(void* p)
{
    dyn_tk_free(p);
}

unsigned dyn_tk_ccc(uint32_t cp)
{
    return tk_ninfo(cp) & 0xFFu;
}

uint32_t dyn_tk_lower(uint32_t cp)
{
    size_t lo = 0, hi = sizeof textk_lc_cp / sizeof textk_lc_cp[0];
    if (!(tk_ninfo(cp) & TK_NI_LOWER))
        return cp;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (textk_lc_cp[mid] < cp)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < sizeof textk_lc_cp / sizeof textk_lc_cp[0] && textk_lc_cp[lo] == cp ? textk_lc_to[lo] : cp;
}
