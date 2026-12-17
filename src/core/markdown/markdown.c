#include "markdown.h"

#include <pthread.h>
#include <stdatomic.h>

#include "libunicode.h"

#define MD_REF_LABEL_MAX 999
#define MD_PAREN_MAX 32
#define MD_SIMD_MIN 64
#define MD_NONE UINT32_MAX

enum { B_DOC,
    B_QUOTE,
    B_LIST,
    B_ITEM,
    B_PARA,
    B_HEAD,
    B_HR,
    B_FENCE,
    B_CODE,
    B_HTML,
    B_TABLE };

enum { E_OPEN,
    E_CLOSE,
    E_LINE };

#define F_ORDERED 1
#define F_LOOSE 2

typedef struct {
    uint32_t a, len;
    uint8_t op, type, aux, flags;
} md_ev_t;

typedef struct {
    uint32_t ev, nchild, pad;
    uint8_t type, ch, ordered;
} md_cont_t;

typedef struct {
    size_t pos, end, nns;
    uint32_t col, nns_col;
    int indent, blank, partial, have_nns;
} md_ln_t;

typedef struct {
    uint32_t key, klen, url, ulen, title, tlen;
} md_ref_t;

enum { N_TEXT,
    N_LIT,
    N_CODE,
    N_RAW,
    N_SOFT,
    N_HARD,
    N_DELIM,
    N_LINK,
    N_LINK_END,
    N_IMG,
    N_IMG_END,
    N_AUTO,
    N_EMAIL,
    N_XAUTO };
enum { AL_URL,
    AL_WWW,
    AL_EMAIL };

typedef struct {
    uint32_t off, len, x;
    uint8_t type;
} md_node_t;

typedef struct {
    uint32_t node, prev, next, num, orig;
    uint8_t ch, open, close;
} md_delim_t;

typedef struct {
    uint32_t open_head, close_head, close_tail;
} md_tags_t;

typedef struct {
    uint32_t next;
    uint8_t kind;
} md_tag_t;

typedef struct {
    uint32_t url, ulen, title, tlen;
} md_link_t;

typedef struct {
    uint32_t node, delim, text;
    uint8_t image, nested;
} md_bracket_t;

typedef struct {
    uint32_t pos, len, next;
} md_tick_t;

#define MD_VEC(T)      \
    struct {           \
        T* p;          \
        size_t n, cap; \
    }

typedef struct {
    const char* s;
    size_t n;
    hb_t out;
    int allow_html, heading_ids, raw_urls, autolinks, oom;

    MD_VEC(md_ev_t) ev;
    md_cont_t cont[MD_NEST_MAX + 2];
    int depth, leaf, quotes;
    size_t leaf_ev;
    int blank_lo, blank_hi;
    uint32_t fence_len, fence_indent;
    char fence_ch;
    int html_type;

    hb_t refarena;
    MD_VEC(md_ref_t) refs;
    uint32_t* ref_tab;
    uint32_t ref_cap;
    uint64_t ref_budget;
    size_t fill;

    hb_t text, lit, cell, label;
    MD_VEC(md_node_t) node;
    MD_VEC(md_delim_t) delim;
    MD_VEC(md_tags_t) tags;
    MD_VEC(md_tag_t) tag;
    MD_VEC(md_link_t) link;
    MD_VEC(md_bracket_t) br;
    MD_VEC(md_tick_t) tick;
    uint32_t* tick_head;
    size_t tick_head_cap;
    uint32_t delim_top;
    size_t link_floor, tick_at;
    uint64_t html_work;
    size_t no_end[5];

    hb_t slugs;
    uint32_t* slug_tab;
    uint32_t slug_cap, slug_n;
} md_t;

static int md_grow(md_t* m, void** p, size_t* cap, size_t need, size_t elem)
{
    size_t nc = *cap ? *cap : 16;
    void* np;
    while (nc < need)
        nc += nc / 2 + 16;
    if (nc > SIZE_MAX / elem || !(np = realloc(*p, nc * elem))) {
        m->oom = 1;
        return 0;
    }
    *p = np;
    *cap = nc;
    return 1;
}

#define MD_PUSH(m, v, val)                                                                                 \
    ((v).n < (v).cap || md_grow((m), (void**)&(v).p, &(v).cap, (v).n + 1, sizeof *(v).p) ? ((v).p[(v).n++] = (val), 1) \
                                                                                         : 0)

static int md_space(char c) { return c == ' ' || c == '\t'; }

static int md_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

static int md_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static int md_digit(char c) { return c >= '0' && c <= '9'; }

static int md_punct(unsigned char c)
{
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@')
        || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

static CharRange md_cr_punct, md_cr_symbol;
static atomic_int md_cr_ready;
static pthread_mutex_t md_cr_lock = PTHREAD_MUTEX_INITIALIZER;

static void* md_cr_realloc(void* opaque, void* p, size_t n)
{
    (void)opaque;
    if (!n) {
        free(p);
        return NULL;
    }
    return realloc(p, n);
}

static int md_cr_init(void)
{
    int ok;
    if (atomic_load_explicit(&md_cr_ready, memory_order_acquire))
        return 1;
    pthread_mutex_lock(&md_cr_lock);
    ok = atomic_load_explicit(&md_cr_ready, memory_order_relaxed);
    if (!ok) {
        cr_init(&md_cr_punct, NULL, md_cr_realloc);
        cr_init(&md_cr_symbol, NULL, md_cr_realloc);
        ok = !unicode_general_category(&md_cr_punct, "P") && !unicode_general_category(&md_cr_symbol, "S");
        if (ok) {
            atomic_store_explicit(&md_cr_ready, 1, memory_order_release);
        } else {
            cr_free(&md_cr_punct);
            cr_free(&md_cr_symbol);
        }
    }
    pthread_mutex_unlock(&md_cr_lock);
    return ok;
}

static int md_cr_has(const CharRange* cr, uint32_t c)
{
    int lo = 0, hi = cr->len;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (cr->points[mid] <= c)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo & 1;
}

static int md_cp_class(int* oom, uint32_t c)
{
    if (c < 128)
        return md_ws((char)c) && c != '\v' ? 1 : md_punct((unsigned char)c) ? 2
                                                                            : 0;
    if (c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000)
        return 1;
    if (!md_cr_init()) {
        *oom = 1;
        return 0;
    }
    return md_cr_has(&md_cr_punct, c) || md_cr_has(&md_cr_symbol, c) ? 2 : 0;
}

static uint32_t md_utf8_at(const char* s, size_t n, size_t i, size_t* len)
{
    const uint8_t* p = (const uint8_t*)s + i;
    uint32_t c = p[0];
    size_t k, need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    *len = 1;
    if (need == 1 || need > n - i)
        return c;
    c &= 0xFFu >> (need + 1);
    for (k = 1; k < need; k++) {
        if ((p[k] & 0xC0) != 0x80)
            return p[0];
        c = c << 6 | (p[k] & 0x3F);
    }
    *len = need;
    return c;
}

static int md_hex(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static void md_put_cp(hb_t* b, uint32_t cp)
{
    uint8_t t[4];
    hb_write(b, t, (size_t)dyn_utf8_encode(cp, t));
}

static int md_entity(const char* s, size_t n, size_t* i, hb_t* out)
{
    size_t j = *i + 1, k, start;
    uint32_t cp = 0;
    if (j < n && s[j] == '#') {
        int hex = j + 1 < n && (s[j + 1] == 'x' || s[j + 1] == 'X');
        size_t max;
        j += hex ? 2 : 1;
        start = j;
        max = hex ? 6 : 7;
        while (j < n && j - start < max && (hex ? md_hex(s[j]) >= 0 : md_digit(s[j])))
            cp = cp * (hex ? 16u : 10u) + (uint32_t)md_hex(s[j++]);
        if (j == start || j >= n || s[j] != ';')
            return 0;
        if (!cp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            cp = 0xFFFD;
        md_put_cp(out, cp);
        *i = j + 1;
        return 1;
    }
    for (k = j; k < n && k - j < 32 && (md_alpha(s[k]) || md_digit(s[k])); k++)
        ;
    if (k == j || k >= n || s[k] != ';')
        return 0;
    for (start = j; start < k && !(s[start] >= 'A' && s[start] <= 'Z'); start++)
        ;
    if (start < k) {
        static const struct {
            const char* s;
            size_t n;
        } U[] = { { "AMP", 3 }, { "LT", 2 }, { "GT", 2 }, { "QUOT", 4 }, { "COPY", 4 }, { "REG", 3 } };
        size_t u;
        for (u = 0; u < countof(U) && !(U[u].n == k - j && !memcmp(U[u].s, s + j, k - j)); u++)
            ;
        if (u == countof(U))
            return 0;
    }
    return ht_entity(s, k + 1, i, out);
}

static void md_unescape(const char* s, size_t n, hb_t* out)
{
    size_t i = 0, run = 0;
    while (i < n) {
        if (s[i] == '\\' && i + 1 < n && md_punct((unsigned char)s[i + 1])) {
            hb_write(out, s + run, i - run);
            run = i + 1;
            i += 2;
            continue;
        }
        if (s[i] == '&') {
            size_t j = i;
            hb_write(out, s + run, i - run);
            run = i;
            if (md_entity(s, n, &j, out)) {
                run = i = j;
                continue;
            }
        }
        i++;
    }
    hb_write(out, s + run, n - run);
}

static int md_url_ok(const char* s, size_t n)
{
    size_t i = 0, k = 0;
    char scheme[16];
    int first = 1, colon = 0, backslash = 0;

    while (i < n && (unsigned char)s[i] <= 0x20)
        i++;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c == '%' && i + 2 < n
            && md_hex(s[i + 1]) >= 0 && md_hex(s[i + 2]) >= 0) {
            c = (unsigned char)(md_hex(s[i + 1]) * 16 + md_hex(s[i + 2]));
            i += 3;
        } else {
            i++;
        }
        if (c == ':') {
            colon = 1;
            break;
        }
        if (c == '/' || c == '?' || c == '#')
            return 1;
        if (c == '\\') {
            backslash = 1;
            continue;
        }
        if (c <= 0x20)
            continue;
        if (!(md_alpha((char)c) || (!first && (md_digit((char)c) || c == '+' || c == '-' || c == '.'))))
            return 1;
        first = 0;
        if (k + 1 < sizeof scheme)
            scheme[k++] = (char)ht_lower(c);
    }
    if (colon && backslash)
        return 0;
    if (!colon || first)
        return 1;
    scheme[k] = 0;
    return strcmp(scheme, "http") == 0 || strcmp(scheme, "https") == 0
        || strcmp(scheme, "mailto") == 0 || strcmp(scheme, "ftp") == 0;
}

static void md_href_encode(md_t* m, const char* s, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t i, run = 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char e[3];
        if (md_alpha((char)c) || md_digit((char)c) || (c && c != '&' && strchr("-_.+!*'(),%#@?=;:/$~", c)))
            continue;
        hb_write(&m->out, s + run, i - run);
        run = i + 1;
        if (c == '&') {
            hb_puts(&m->out, "&amp;");
            continue;
        }
        e[0] = '%';
        e[1] = hex[c >> 4];
        e[2] = hex[c & 15];
        hb_write(&m->out, e, 3);
    }
    hb_write(&m->out, s + run, n - run);
}

static void md_href(md_t* m, const char* s, size_t n)
{
    if (m->raw_urls)
        ht_escape(&m->out, s, n, 1);
    else if (md_url_ok(s, n))
        md_href_encode(m, s, n);
}

static void md_find(const md_t* m, md_ln_t* l)
{
    if (!l->have_nns || l->pos > l->nns) {
        size_t i = l->pos;
        uint32_t c = l->col;
        while (i < l->end && md_space(m->s[i])) {
            c += m->s[i] == '\t' ? 4 - c % 4 : 1;
            i++;
        }
        l->nns = i;
        l->nns_col = c;
        l->have_nns = 1;
    }
    l->indent = (int)(l->nns_col - l->col);
    l->blank = l->nns >= l->end;
}

static void md_advance(const md_t* m, md_ln_t* l, uint32_t cols)
{
    while (cols && l->pos < l->end) {
        if (m->s[l->pos] == '\t') {
            uint32_t w = 4 - l->col % 4;
            if (w > cols) {
                l->col += cols;
                l->partial = 1;
                return;
            }
            l->col += w;
            cols -= w;
        } else {
            l->col++;
            cols--;
        }
        l->pos++;
        l->partial = 0;
    }
}

static void md_to_nns(md_ln_t* l)
{
    l->pos = l->nns;
    l->col = l->nns_col;
    l->partial = 0;
}

static void md_event(md_t* m, int op, int type, size_t a, size_t len, unsigned aux, unsigned flags)
{
    md_ev_t e;
    e.op = (uint8_t)op;
    e.type = (uint8_t)type;
    e.a = (uint32_t)a;
    e.len = (uint32_t)len;
    e.aux = (uint8_t)aux;
    e.flags = (uint8_t)flags;
    MD_PUSH(m, m->ev, e);
}

static void md_line_event(md_t* m, const md_ln_t* l)
{
    size_t off = l->pos;
    unsigned pre = 0;
    if (l->partial) {
        pre = 4 - l->col % 4;
        off++;
    }
    md_event(m, E_LINE, 0, off, l->end - off, pre, 0);
}

static int md_blank_span(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!md_space(s[i]))
            return 0;
    return 1;
}

static const char* md_collect(md_t* m, size_t open, size_t* len)
{
    size_t k, n;
    const char* p;
    m->text.n = 0;
    for (k = open + 2; k < m->ev.n && m->ev.p[k].op == E_LINE; k++) {
        const md_ev_t* prev = &m->ev.p[k - 1];
        if (m->ev.p[k].a != prev->a + prev->len + 1 || m->s[prev->a + prev->len] != '\n')
            break;
    }
    if (k < m->ev.n && m->ev.p[k].op == E_LINE) {
        for (k = open + 1; k < m->ev.n && m->ev.p[k].op == E_LINE; k++) {
            if (k > open + 1)
                hb_put(&m->text, '\n');
            hb_write(&m->text, m->s + m->ev.p[k].a, m->ev.p[k].len);
        }
        p = m->text.p ? (const char*)m->text.p : "";
        n = m->text.n;
    } else {
        p = m->s + m->ev.p[open + 1].a;
        n = (size_t)(m->ev.p[k - 1].a + m->ev.p[k - 1].len - m->ev.p[open + 1].a);
    }
    while (n && md_space(p[n - 1]))
        n--;
    *len = n;
    return p;
}

static uint32_t md_hash(const uint8_t* p, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static void md_fold(hb_t* out, uint32_t c)
{
    uint32_t low[LRE_CC_RES_LEN_MAX], up[LRE_CC_RES_LEN_MAX], res[LRE_CC_RES_LEN_MAX];
    int i, k, nl = lre_case_conv(low, c, 1);
    for (i = 0; i < nl; i++) {
        int nu = lre_case_conv(up, low[i], 0);
        for (k = 0; k < nu; k++) {
            int j, nr = lre_case_conv(res, up[k], 1);
            for (j = 0; j < nr; j++)
                md_put_cp(out, res[j]);
        }
    }
}

static void md_label(const char* s, size_t n, hb_t* out)
{
    size_t i = 0;
    int space = 0;
    size_t start = out->n;
    while (i < n) {
        size_t len;
        uint32_t c;
        if (md_ws(s[i])) {
            space = out->n > start;
            i++;
            continue;
        }
        if (space)
            hb_put(out, ' ');
        space = 0;
        c = md_utf8_at(s, n, i, &len);
        if (c < 128) {
            hb_put(out, (uint8_t)ht_lower((unsigned char)c));
        } else if (len == 1) {
            hb_put(out, (uint8_t)c);
        } else {
            md_fold(out, c);
        }
        i += len;
    }
}

static uint32_t md_ref_slot(const md_t* m, const uint8_t* key, size_t klen)
{
    uint32_t mask = m->ref_cap - 1, i;
    for (i = md_hash(key, klen) & mask; m->ref_tab[i]; i = (i + 1) & mask) {
        const md_ref_t* r = &m->refs.p[m->ref_tab[i] - 1];
        if (r->klen == klen && !memcmp(m->refarena.p + r->key, key, klen))
            break;
    }
    return i;
}

static void md_ref_add(md_t* m, md_ref_t r)
{
    uint32_t slot;
    if (m->refarena.oom || m->oom)
        return;
    if ((m->refs.n + 1) * 2 > m->ref_cap) {
        uint32_t nc = m->ref_cap ? m->ref_cap + m->ref_cap : 32, j, k;
        uint32_t* nt = (uint32_t*)calloc(nc, sizeof *nt);
        if (!nt) {
            m->oom = 1;
            return;
        }
        for (j = 0; j < m->ref_cap; j++) {
            uint32_t v = m->ref_tab[j];
            if (!v)
                continue;
            for (k = md_hash(m->refarena.p + m->refs.p[v - 1].key, m->refs.p[v - 1].klen) & (nc - 1); nt[k]; k = (k + 1) & (nc - 1))
                ;
            nt[k] = v;
        }
        free(m->ref_tab);
        m->ref_tab = nt;
        m->ref_cap = nc;
    }
    slot = md_ref_slot(m, m->refarena.p + r.key, r.klen);
    if (!m->ref_tab[slot] && MD_PUSH(m, m->refs, r))
        m->ref_tab[slot] = (uint32_t)m->refs.n;
}

static size_t md_skip_ws(const char* s, size_t n, size_t i)
{
    int nl = 0;
    while (i < n && (md_space(s[i]) || (s[i] == '\n' && !nl))) {
        if (s[i] == '\n')
            nl = 1;
        i++;
    }
    return i;
}

static size_t md_scan_label(const char* s, size_t n, size_t i)
{
    size_t j, end = n - i > MD_REF_LABEL_MAX + 2 ? i + MD_REF_LABEL_MAX + 2 : n;
    if (i >= n || s[i] != '[')
        return 0;
    for (j = i + 1; j < end; j++) {
        if (s[j] == '\\' && j + 1 < n) {
            j++;
            continue;
        }
        if (s[j] == '[')
            return 0;
        if (s[j] == ']')
            return j + 1;
    }
    return 0;
}

static int md_scan_dest(const char* s, size_t n, size_t* i, size_t* ds, size_t* de)
{
    size_t j = *i;
    if (j < n && s[j] == '<') {
        for (j++; j < n && s[j] != '>'; j++) {
            if (s[j] == '\n' || s[j] == '<')
                return 0;
            if (s[j] == '\\' && j + 1 < n && md_punct((unsigned char)s[j + 1]))
                j++;
        }
        if (j >= n)
            return 0;
        *ds = *i + 1;
        *de = j;
        *i = j + 1;
        return 1;
    }
    {
        int par = 0;
        while (j < n) {
            unsigned char c = (unsigned char)s[j];
            if (c == '\\' && j + 1 < n && md_punct((unsigned char)s[j + 1])) {
                j += 2;
                continue;
            }
            if (c <= 0x20 || c == 0x7F)
                break;
            if (c == '(') {
                if (++par > MD_PAREN_MAX)
                    return 0;
            } else if (c == ')') {
                if (!par)
                    break;
                par--;
            }
            j++;
        }
        if (par)
            return 0;
    }
    *ds = *i;
    *de = j;
    *i = j;
    return 1;
}

static int md_scan_title(const char* s, size_t n, size_t* i, size_t* ts, size_t* te)
{
    size_t j = *i;
    char q, end;
    if (j >= n || (s[j] != '"' && s[j] != '\'' && s[j] != '('))
        return 0;
    q = s[j];
    end = q == '(' ? ')' : q;
    for (j++; j < n && s[j] != end; j++) {
        if (s[j] == '\\' && j + 1 < n) {
            j++;
            continue;
        }
        if (q == '(' && s[j] == '(')
            return 0;
    }
    if (j >= n)
        return 0;
    *ts = *i + 1;
    *te = j;
    *i = j + 1;
    return 1;
}

static size_t md_line_end(const char* s, size_t n, size_t i)
{
    while (i < n && md_space(s[i]))
        i++;
    return i >= n ? n : s[i] == '\n' ? i + 1
                                     : 0;
}

static size_t md_one_ref(md_t* m, const char* s, size_t n)
{
    size_t lab, i, ds, de, ts = 0, te = 0, end, after;
    md_ref_t r;
    int titled = 0;
    lab = md_scan_label(s, n, 0);
    if (!lab || lab >= n || s[lab] != ':' || lab - 2 > MD_REF_LABEL_MAX || md_blank_span(s + 1, lab - 2))
        return 0;
    i = md_skip_ws(s, n, lab + 1);
    if (i >= n || !md_scan_dest(s, n, &i, &ds, &de) || (de == ds && s[i - 1] != '>'))
        return 0;
    end = md_line_end(s, n, i);
    after = md_skip_ws(s, n, i);
    if (after > i && md_scan_title(s, n, &after, &ts, &te)) {
        size_t e2 = md_line_end(s, n, after);
        if (e2) {
            end = e2;
            titled = 1;
        }
    }
    if (!end)
        return 0;
    r.key = (uint32_t)m->refarena.n;
    md_label(s + 1, lab - 2, &m->refarena);
    r.klen = (uint32_t)(m->refarena.n - r.key);
    if (!r.klen)
        return 0;
    r.url = (uint32_t)m->refarena.n;
    md_unescape(s + ds, de - ds, &m->refarena);
    r.ulen = (uint32_t)(m->refarena.n - r.url);
    r.title = (uint32_t)m->refarena.n;
    if (titled)
        md_unescape(s + ts, te - ts, &m->refarena);
    r.tlen = (uint32_t)(m->refarena.n - r.title);
    md_ref_add(m, r);
    return end;
}

static void md_strip_refs(md_t* m)
{
    size_t open = m->leaf_ev, at = 0, used, lines = 0, k, n;
    const char* p;
    if (open + 1 >= m->ev.n || !m->ev.p[open + 1].len || m->s[m->ev.p[open + 1].a] != '[')
        return;
    p = md_collect(m, open, &n);
    while (at < n && p[at] == '[' && (used = md_one_ref(m, p + at, n - at)) != 0) {
        for (k = at; k < at + used; k++)
            lines += p[k] == '\n';
        at += used;
    }
    if (!at)
        return;
    if (at >= n)
        lines = m->ev.n - open - 1;
    memmove(m->ev.p + open + 1, m->ev.p + open + 1 + lines, (m->ev.n - open - 1 - lines) * sizeof *m->ev.p);
    m->ev.n -= lines;
}

static void md_close_leaf(md_t* m)
{
    int t = m->leaf;
    if (t == B_DOC)
        return;
    m->leaf = B_DOC;
    if (m->oom)
        return;
    if (t == B_PARA) {
        md_strip_refs(m);
        if (m->ev.n == m->leaf_ev + 1) {
            m->ev.n--;
            return;
        }
    }
    if (t == B_CODE)
        while (m->ev.n > m->leaf_ev + 1 && md_blank_span(m->s + m->ev.p[m->ev.n - 1].a, m->ev.p[m->ev.n - 1].len))
            m->ev.n--;
    md_event(m, E_CLOSE, t, 0, 0, 0, 0);
}

static void md_close_to(md_t* m, int depth)
{
    md_close_leaf(m);
    while (m->depth > depth) {
        md_event(m, E_CLOSE, m->cont[m->depth].type, 0, 0, 0, 0);
        m->quotes -= m->cont[m->depth].type == B_QUOTE;
        m->depth--;
    }
    if (m->blank_hi > m->depth + 1)
        m->blank_hi = m->depth + 1;
}

static void md_child(md_t* m)
{
    int i = m->depth;
    md_cont_t* c = &m->cont[i];
    if (c->nchild && i >= m->blank_lo && i < m->blank_hi && !m->oom) {
        if (c->type == B_ITEM)
            m->ev.p[m->cont[i - 1].ev].flags |= F_LOOSE;
        else if (c->type == B_LIST)
            m->ev.p[c->ev].flags |= F_LOOSE;
    }
    c->nchild++;
    if (m->blank_lo < i + 1)
        m->blank_lo = i + 1;
}

static void md_prepare(md_t* m, int matched)
{
    md_close_to(m, matched);
    if (m->cont[m->depth].type == B_LIST)
        md_close_to(m, m->depth - 1);
    md_child(m);
}

static void md_push(md_t* m, int type, size_t a, unsigned flags)
{
    md_cont_t* c = &m->cont[++m->depth];
    memset(c, 0, sizeof *c);
    c->type = (uint8_t)type;
    c->ev = (uint32_t)m->ev.n;
    md_event(m, E_OPEN, type, a, 0, 0, flags);
}

static void md_open_leaf(md_t* m, int type, size_t a, size_t len, unsigned aux)
{
    m->leaf = type;
    m->leaf_ev = m->ev.n;
    md_event(m, E_OPEN, type, a, len, aux, 0);
}

static const char* const MD_BLOCK_TAGS[] = { "address", "article", "aside", "base", "basefont", "blockquote",
    "body", "caption", "center", "col", "colgroup", "dd", "details", "dialog", "dir", "div", "dl", "dt",
    "fieldset", "figcaption", "figure", "footer", "form", "frame", "frameset", "h1", "h2", "h3", "h4", "h5",
    "h6", "head", "header", "hr", "html", "iframe", "legend", "li", "link", "main", "menu", "menuitem",
    "nav", "noframes", "ol", "optgroup", "option", "p", "param", "search", "section", "summary", "table",
    "tbody", "td", "tfoot", "th", "thead", "title", "tr", "track", "ul" };

static const char* const MD_RAW_TAGS[] = { "pre", "script", "style", "textarea" };

static int md_tag_in(const char* s, size_t n, const char* const* list, size_t count)
{
    size_t k;
    for (k = 0; k < count; k++)
        if (ht_ieq(s, n, list[k]))
            return 1;
    return 0;
}

static int md_name_char(char c) { return md_alpha(c) || md_digit(c) || c == '-'; }

typedef struct {
    size_t from[2], at[2];
} md_quote_t;

static size_t md_next_quote(md_quote_t* qc, const char* s, size_t n, size_t j)
{
    int q = s[j] == '"';
    if (j + 1 < qc->from[q] || qc->at[q] <= j) {
        const char* f = (const char*)memchr(s + j + 1, s[j], n - j - 1);
        qc->from[q] = j + 1;
        qc->at[q] = f ? (size_t)(f - s) : n;
    }
    return qc->at[q];
}

static void md_quote_reset(md_quote_t* qc)
{
    qc->from[0] = qc->from[1] = SIZE_MAX;
    qc->at[0] = qc->at[1] = 0;
}

static size_t md_html_tag(md_t* m, const char* s, size_t n, size_t i, md_quote_t* quote)
{
    size_t j = i + 1, end = 0;
    int closing = 0;
    if (j < n && s[j] == '/') {
        closing = 1;
        j++;
    }
    if (j >= n || !md_alpha(s[j]))
        return 0;
    while (j < n && md_name_char(s[j]))
        j++;
    for (;;) {
        size_t w = j;
        while (j < n && md_ws(s[j]))
            j++;
        if (j >= n || closing || j == w || !(md_alpha(s[j]) || s[j] == '_' || s[j] == ':'))
            break;
        while (j < n && (md_alpha(s[j]) || md_digit(s[j]) || s[j] == '_' || s[j] == '.' || s[j] == ':' || s[j] == '-'))
            j++;
        w = j;
        while (j < n && md_ws(s[j]))
            j++;
        if (j >= n || s[j] != '=') {
            j = w;
            continue;
        }
        for (j++; j < n && md_ws(s[j]); j++)
            ;
        if (j >= n)
            break;
        if (s[j] == '"' || s[j] == '\'') {
            size_t at = md_next_quote(quote, s, n, j);
            if (at >= n)
                goto out;
            j = at + 1;
        } else {
            w = j;
            while (j < n && !md_ws(s[j]) && !memchr("\"'=<>`", s[j], 6))
                j++;
            if (j == w)
                goto out;
        }
    }
    if (!closing && j < n && s[j] == '/')
        j++;
    if (j < n && s[j] == '>')
        end = j + 1;
out:
    m->html_work += j - i;
    return end;
}

static size_t md_find_str(const char* s, size_t n, size_t i, const char* t)
{
    size_t k = strlen(t);
    while (i + k <= n) {
        const char* f = (const char*)memchr(s + i, t[0], n - i - k + 1);
        if (!f)
            break;
        i = (size_t)(f - s);
        if (!memcmp(f, t, k))
            return i + k;
        i++;
    }
    return 0;
}

static size_t md_until(md_t* m, const char* s, size_t n, size_t i, int slot, const char* end)
{
    size_t r;
    if (i >= m->no_end[slot])
        return 0;
    r = md_find_str(s, n, i, end);
    if (!r)
        m->no_end[slot] = i;
    return r;
}

static size_t md_raw_html(md_t* m, const char* s, size_t n, size_t i, md_quote_t* quote)
{
    size_t k = n - i;
    if (k < 2 || m->html_work > (uint64_t)m->n * 8 + 4096)
        return 0;
    if (s[i + 1] == '!') {
        if (k >= 4 && !memcmp(s + i, "<!--", 4)) {
            if (k >= 5 && s[i + 4] == '>')
                return i + 5;
            if (k >= 6 && !memcmp(s + i + 4, "->", 2))
                return i + 6;
            return md_until(m, s, n, i + 4, 0, "-->");
        }
        if (k >= 9 && !memcmp(s + i, "<![CDATA[", 9))
            return md_until(m, s, n, i + 9, 1, "]]>");
        if (k >= 3 && md_alpha(s[i + 2]))
            return md_until(m, s, n, i + 3, 2, ">");
        return 0;
    }
    if (s[i + 1] == '?')
        return md_until(m, s, n, i + 2, 3, "?>");
    return md_html_tag(m, s, n, i, quote);
}

static int md_ci_has(const char* s, size_t n, const char* t)
{
    size_t k = strlen(t), i;
    for (i = 0; i + k <= n; i++)
        if (ht_ieq(s + i, k, t))
            return 1;
    return 0;
}

static int md_html_ends(int type, const char* s, size_t n)
{
    switch (type) {
    case 1:
        return md_ci_has(s, n, "</script>") || md_ci_has(s, n, "</pre>") || md_ci_has(s, n, "</textarea>")
            || md_ci_has(s, n, "</style>");
    case 2:
        return md_find_str(s, n, 0, "-->") != 0;
    case 3:
        return md_find_str(s, n, 0, "?>") != 0;
    case 4:
        return md_find_str(s, n, 0, ">") != 0;
    case 5:
        return md_find_str(s, n, 0, "]]>") != 0;
    default:
        return 0;
    }
}

static int md_html_start(md_t* m, const char* s, size_t n, int para)
{
    size_t j = 1, k;
    int closing;
    md_quote_t quote;
    md_quote_reset(&quote);
    if (n < 2 || s[0] != '<')
        return 0;
    if (n >= 4 && !memcmp(s, "<!--", 4))
        return 2;
    if (s[1] == '?')
        return 3;
    if (n >= 9 && !memcmp(s, "<![CDATA[", 9))
        return 5;
    if (s[1] == '!')
        return n >= 3 && md_alpha(s[2]) ? 4 : 0;
    closing = s[1] == '/';
    j += (size_t)closing;
    if (j >= n || !md_alpha(s[j]))
        return 0;
    for (k = j; k < n && md_name_char(s[k]); k++)
        ;
    if (!closing && md_tag_in(s + j, k - j, MD_RAW_TAGS, countof(MD_RAW_TAGS))
        && (k == n || md_space(s[k]) || s[k] == '>'))
        return 1;
    if (md_tag_in(s + j, k - j, MD_BLOCK_TAGS, countof(MD_BLOCK_TAGS))
        && (k == n || md_space(s[k]) || s[k] == '>' || (s[k] == '/' && k + 1 < n && s[k + 1] == '>')))
        return 6;
    if (para || md_tag_in(s + j, k - j, MD_RAW_TAGS, countof(MD_RAW_TAGS)))
        return 0;
    k = md_html_tag(m, s, n, 0, &quote);
    return k && md_blank_span(s + k, n - k) ? 7 : 0;
}

static size_t md_cells(const char* s, size_t n, size_t* at, size_t* cs, size_t* ce)
{
    size_t i = *at, a, b;
    if (i >= n)
        return 0;
    a = i;
    while (i < n && s[i] != '|')
        i += s[i] == '\\' && i + 1 < n ? 2 : 1;
    b = i;
    *at = i < n ? i + 1 : n;
    while (a < b && md_space(s[a]))
        a++;
    while (b > a && md_space(s[b - 1]))
        b--;
    *cs = a;
    *ce = b;
    return 1;
}

static void md_row_trim(const char** s, size_t* n)
{
    while (*n && md_space((*s)[0])) {
        (*s)++;
        (*n)--;
    }
    while (*n && md_space((*s)[*n - 1]))
        (*n)--;
    if (*n && (*s)[0] == '|') {
        (*s)++;
        (*n)--;
    }
}

static size_t md_count_cells(const char* s, size_t n)
{
    size_t at = 0, cs, ce, c = 0;
    md_row_trim(&s, &n);
    while (md_cells(s, n, &at, &cs, &ce))
        c++;
    return c;
}

static size_t md_delim_row(const char* s, size_t n)
{
    size_t at = 0, cs, ce, c = 0;
    md_row_trim(&s, &n);
    while (md_cells(s, n, &at, &cs, &ce)) {
        if (cs < ce && s[cs] == ':')
            cs++;
        if (cs < ce && s[ce - 1] == ':')
            ce--;
        if (cs >= ce)
            return 0;
        while (cs < ce && s[cs] == '-')
            cs++;
        if (cs != ce)
            return 0;
        c++;
    }
    return c;
}

static int md_try_table(md_t* m, md_ln_t* l)
{
    md_ev_t head;
    size_t cols;
    const char* row = m->s + l->nns;
    size_t rn = l->end - l->nns;
    if (m->ev.n <= m->leaf_ev + 1)
        return 0;
    head = m->ev.p[m->ev.n - 1];
    cols = md_delim_row(row, rn);
    if (!cols || (!memchr(row, '|', rn) && !memchr(m->s + head.a, '|', head.len))
        || cols != md_count_cells(m->s + head.a, head.len))
        return 0;
    if (m->ev.n == m->leaf_ev + 2) {
        m->ev.p[m->leaf_ev].type = B_TABLE;
        m->leaf = B_TABLE;
    } else {
        m->ev.n--;
        md_close_leaf(m);
        md_child(m);
        md_open_leaf(m, B_TABLE, 0, 0, 0);
        MD_PUSH(m, m->ev, head);
    }
    md_to_nns(l);
    md_line_event(m, l);
    return 1;
}

static size_t md_thematic(const char* s, size_t i, size_t end)
{
    char c = s[i];
    int count = 0;
    if (c != '-' && c != '*' && c != '_')
        return i + 1;
    for (; i < end; i++) {
        if (md_space(s[i]))
            continue;
        if (s[i] != c)
            return i;
        count++;
    }
    return count >= 3 ? 0 : end;
}

static size_t md_marker(const char* s, size_t i, size_t end, int* ordered, char* ch, uint32_t* start)
{
    size_t j = i;
    *start = 0;
    if (s[j] == '-' || s[j] == '+' || s[j] == '*') {
        *ordered = 0;
        *ch = s[j];
        j++;
    } else {
        while (j < end && j - i < 9 && md_digit(s[j]))
            *start = *start * 10 + (uint32_t)(s[j++] - '0');
        if (j == i || j >= end || (s[j] != '.' && s[j] != ')'))
            return 0;
        *ordered = 1;
        *ch = s[j];
        j++;
    }
    if (j < end && !md_space(s[j]))
        return 0;
    return j - i;
}

static void md_line(md_t* m, size_t ls, size_t le)
{
    const char* s = m->s;
    md_ln_t l;
    int i, matched = 0, all, quote_floor = 0, started = 0;
    size_t hr_kill = 0;

    memset(&l, 0, sizeof l);
    l.pos = ls;
    l.end = le;
    i = 1;
    if (ls == le && !m->quotes && m->depth) {
        const md_cont_t* top = &m->cont[m->depth];
        i = top->type == B_ITEM && !top->nchild ? m->depth : m->depth + 1;
        matched = i - 1;
    }
    for (; i <= m->depth; i++) {
        md_cont_t* c = &m->cont[i];
        if (c->type == B_LIST)
            continue;
        md_find(m, &l);
        if (c->type == B_QUOTE) {
            if (l.indent > 3 || l.blank || s[l.nns] != '>')
                break;
            md_to_nns(&l);
            md_advance(m, &l, 1);
            if (l.pos < l.end && md_space(s[l.pos]))
                md_advance(m, &l, 1);
            quote_floor = i;
        } else if (l.blank) {
            if (!c->nchild)
                break;
            md_to_nns(&l);
        } else if (l.indent >= (int)c->pad) {
            md_advance(m, &l, c->pad);
        } else {
            break;
        }
        matched = i;
    }
    if (i > m->depth)
        matched = m->depth;
    else if (m->cont[i - 1].type == B_LIST)
        matched = i - 1;
    all = matched == m->depth;

    if (all && (m->leaf == B_FENCE || m->leaf == B_CODE || m->leaf == B_HTML)) {
        md_find(m, &l);
        if (m->leaf == B_FENCE) {
            if (l.indent <= 3 && !l.blank && s[l.nns] == m->fence_ch) {
                size_t j = l.nns;
                while (j < le && s[j] == m->fence_ch)
                    j++;
                if (j - l.nns >= m->fence_len && md_blank_span(s + j, le - j)) {
                    md_close_leaf(m);
                    return;
                }
            }
            md_advance(m, &l, l.indent < (int)m->fence_indent ? (uint32_t)l.indent : m->fence_indent);
            md_line_event(m, &l);
            return;
        }
        if (m->leaf == B_CODE) {
            if (l.indent >= 4) {
                md_advance(m, &l, 4);
                md_line_event(m, &l);
                if (!l.blank)
                    m->blank_hi = m->blank_lo;
                return;
            }
            if (l.blank) {
                md_to_nns(&l);
                md_line_event(m, &l);
                m->blank_lo = quote_floor;
                m->blank_hi = m->depth + 1;
                return;
            }
            md_close_leaf(m);
        } else {
            if (m->html_type >= 6 && l.blank) {
                md_close_leaf(m);
            } else {
                md_line_event(m, &l);
                if (md_html_ends(m->html_type, s + l.pos, le - l.pos))
                    md_close_leaf(m);
                return;
            }
        }
    } else if (!all && m->leaf != B_DOC && m->leaf != B_PARA) {
        md_close_to(m, matched);
    }

    for (;;) {
        int para = m->leaf == B_PARA, own = para && matched == m->depth && !started;
        char c, ch;
        int ordered;
        uint32_t start;
        size_t w, p;

        md_find(m, &l);
        if (l.indent >= 4) {
            if (!para && !l.blank) {
                md_prepare(m, matched);
                md_advance(m, &l, 4);
                md_open_leaf(m, B_CODE, 0, 0, 0);
                md_line_event(m, &l);
                return;
            }
            break;
        }
        if (l.blank)
            break;
        p = l.nns;
        c = s[p];
        if (c == '>' && m->depth < MD_NEST_MAX) {
            md_prepare(m, matched);
            md_push(m, B_QUOTE, 0, 0);
            m->quotes++;
            md_to_nns(&l);
            md_advance(m, &l, 1);
            if (l.pos < l.end && md_space(s[l.pos]))
                md_advance(m, &l, 1);
            matched = quote_floor = m->depth;
            started = 1;
            continue;
        }
        if (c == '#') {
            size_t h = p, a, b;
            while (h < le && s[h] == '#' && h - p < 7)
                h++;
            if (h - p <= 6 && (h == le || md_space(s[h]))) {
                for (a = h; a < le && md_space(s[a]); a++)
                    ;
                for (b = le; b > a && md_space(s[b - 1]); b--)
                    ;
                w = b;
                while (w > a && s[w - 1] == '#')
                    w--;
                if (w == a || md_space(s[w - 1]))
                    for (b = w; b > a && md_space(s[b - 1]); b--)
                        ;
                md_prepare(m, matched);
                md_event(m, E_OPEN, B_HEAD, 0, 0, (unsigned)(h - p), 0);
                md_event(m, E_LINE, 0, a, b - a, 0, 0);
                md_event(m, E_CLOSE, B_HEAD, 0, 0, 0, 0);
                return;
            }
        }
        if (c == '`' || c == '~') {
            size_t j = p;
            while (j < le && s[j] == c)
                j++;
            if (j - p >= 3 && (c == '~' || !memchr(s + j, '`', le - j))) {
                size_t a = j, b = le;
                while (a < b && md_space(s[a]))
                    a++;
                while (b > a && md_space(s[b - 1]))
                    b--;
                md_prepare(m, matched);
                m->fence_ch = c;
                m->fence_len = (uint32_t)(j - p);
                m->fence_indent = (uint32_t)l.indent;
                md_open_leaf(m, B_FENCE, a, b - a, 0);
                return;
            }
        }
        if (c == '<' && m->allow_html) {
            int t = md_html_start(m, s + p, le - p, para);
            if (t) {
                md_prepare(m, matched);
                m->html_type = t;
                md_open_leaf(m, B_HTML, 0, 0, 0);
                md_line_event(m, &l);
                if (md_html_ends(t, s + p, le - p))
                    md_close_leaf(m);
                return;
            }
        }
        if (own && (c == '=' || c == '-')) {
            size_t j = p;
            while (j < le && s[j] == c)
                j++;
            if (md_blank_span(s + j, le - j)) {
                md_strip_refs(m);
                if (m->ev.n > m->leaf_ev + 1 && !m->oom) {
                    m->ev.p[m->leaf_ev].type = B_HEAD;
                    m->ev.p[m->leaf_ev].aux = c == '=' ? 1 : 2;
                    m->leaf = B_HEAD;
                    md_close_leaf(m);
                    return;
                }
                md_close_leaf(m);
                continue;
            }
        }
        if (own && (c == '|' || c == '-' || c == ':') && md_try_table(m, &l))
            return;
        if (p >= hr_kill) {
            hr_kill = md_thematic(s, p, le);
            if (!hr_kill) {
                md_prepare(m, matched);
                md_event(m, E_OPEN, B_HR, 0, 0, 0, 0);
                md_event(m, E_CLOSE, B_HR, 0, 0, 0, 0);
                return;
            }
        }
        if (m->depth + 1 < MD_NEST_MAX && (w = md_marker(s, p, le, &ordered, &ch, &start)) != 0
            && !(own && (md_blank_span(s + p + w, le - p - w) || (ordered && start != 1)))) {
            uint32_t offset = (uint32_t)l.indent, spaces, pad;
            md_cont_t* top;
            md_close_to(m, matched);
            top = &m->cont[m->depth];
            if (top->type == B_LIST && (top->ordered != ordered || top->ch != (uint8_t)ch))
                md_close_to(m, m->depth - 1);
            if (m->cont[m->depth].type != B_LIST) {
                md_child(m);
                md_push(m, B_LIST, start, ordered ? F_ORDERED : 0);
                m->cont[m->depth].ordered = (uint8_t)ordered;
                m->cont[m->depth].ch = (uint8_t)ch;
            }
            md_child(m);
            md_push(m, B_ITEM, 0, 0);
            md_to_nns(&l);
            md_advance(m, &l, (uint32_t)w);
            md_find(m, &l);
            spaces = (uint32_t)l.indent;
            if (l.blank || spaces >= 5 || !spaces) {
                pad = (uint32_t)w + 1;
                md_advance(m, &l, 1);
            } else {
                pad = (uint32_t)w + spaces;
                md_advance(m, &l, spaces);
            }
            m->cont[m->depth].pad = offset + pad;
            matched = m->depth;
            started = 1;
            continue;
        }
        break;
    }

    md_find(m, &l);
    if (l.blank) {
        if (matched < m->depth)
            md_close_to(m, matched);
        if (m->leaf == B_PARA || m->leaf == B_TABLE)
            md_close_leaf(m);
        if (!started) {
            m->blank_lo = quote_floor;
            m->blank_hi = m->depth + 1;
        }
        return;
    }
    md_to_nns(&l);
    if (m->leaf == B_PARA) {
        md_line_event(m, &l);
        return;
    }
    if (m->leaf == B_TABLE && matched == m->depth && !started) {
        md_line_event(m, &l);
        return;
    }
    md_prepare(m, matched);
    md_open_leaf(m, B_PARA, 0, 0, 0);
    md_line_event(m, &l);
}

static void md_blocks(md_t* m)
{
    const char* s = m->s;
    size_t n = m->n, i = 0, lf = 0, cr = 0;
    int have_lf = 0, have_cr = 0;
    while (i < n && !m->oom) {
        size_t end, next;
        if (!have_lf || lf < i) {
            const char* f = (const char*)memchr(s + i, '\n', n - i);
            lf = f ? (size_t)(f - s) : n;
            have_lf = 1;
        }
        if (!have_cr || cr < i) {
            const char* f = (const char*)memchr(s + i, '\r', n - i);
            cr = f ? (size_t)(f - s) : n;
            have_cr = 1;
        }
        end = lf < cr ? lf : cr;
        next = end < n ? end + 1 : n;
        if (end == cr && next < n && s[end] == '\r' && s[next] == '\n')
            next++;
        md_line(m, i, end);
        i = next;
    }
    md_close_to(m, 0);
}

static uint32_t md_node(md_t* m, int type, size_t off, size_t len, uint32_t x)
{
    md_node_t nd;
    nd.type = (uint8_t)type;
    nd.off = (uint32_t)off;
    nd.len = (uint32_t)len;
    nd.x = x;
    return MD_PUSH(m, m->node, nd) ? (uint32_t)(m->node.n - 1) : MD_NONE;
}

static void md_ticks(md_t* m, const char* s, size_t n)
{
    size_t i = 0, max = 0, k;
    m->tick.n = 0;
    m->tick_at = 0;
    while (i < n) {
        const char* f = (const char*)memchr(s + i, '`', n - i);
        md_tick_t t;
        size_t j;
        if (!f)
            break;
        i = (size_t)(f - s);
        for (j = i; j < n && s[j] == '`'; j++)
            ;
        t.pos = (uint32_t)i;
        t.len = (uint32_t)(j - i);
        t.next = MD_NONE;
        if (!MD_PUSH(m, m->tick, t))
            return;
        if (j - i > max)
            max = j - i;
        i = j;
    }
    if (!m->tick.n)
        return;
    if (max + 1 > m->tick_head_cap
        && !md_grow(m, (void**)&m->tick_head, &m->tick_head_cap, max + 1, sizeof *m->tick_head))
        return;
    for (k = 0; k <= max; k++)
        m->tick_head[k] = MD_NONE;
    for (k = m->tick.n; k-- > 0;) {
        m->tick.p[k].next = m->tick_head[m->tick.p[k].len];
        m->tick_head[m->tick.p[k].len] = (uint32_t)k;
    }
    m->tick_at = max;
}

static size_t md_closer(md_t* m, size_t run, size_t from)
{
    uint32_t h;
    if (!m->tick.n || run > m->tick_at || m->oom)
        return MD_NONE;
    h = m->tick_head[run];
    while (h != MD_NONE && m->tick.p[h].pos < from)
        h = m->tick.p[h].next;
    m->tick_head[run] = h;
    return h == MD_NONE ? MD_NONE : m->tick.p[h].pos;
}

static void md_add_delim(md_t* m, uint32_t node, char ch, size_t num, int open, int close)
{
    md_delim_t d;
    uint32_t idx = (uint32_t)m->delim.n;
    d.node = node;
    d.prev = m->delim_top;
    d.next = MD_NONE;
    d.num = d.orig = (uint32_t)num;
    d.ch = (uint8_t)ch;
    d.open = (uint8_t)open;
    d.close = (uint8_t)close;
    if (!MD_PUSH(m, m->delim, d))
        return;
    if (m->delim_top != MD_NONE)
        m->delim.p[m->delim_top].next = idx;
    m->delim_top = idx;
}

static void md_drop_delim(md_t* m, uint32_t k)
{
    md_delim_t* d = &m->delim.p[k];
    if (d->prev != MD_NONE)
        m->delim.p[d->prev].next = d->next;
    if (d->next != MD_NONE)
        m->delim.p[d->next].prev = d->prev;
    else
        m->delim_top = d->prev;
}

static void md_add_tag(md_t* m, uint32_t node, int kind, int closing)
{
    md_tag_t t;
    md_tags_t* g;
    uint32_t idx;
    t.kind = (uint8_t)kind;
    t.next = MD_NONE;
    if (m->node.p[node].x == MD_NONE) {
        md_tags_t none = { MD_NONE, MD_NONE, MD_NONE };
        if (!MD_PUSH(m, m->tags, none))
            return;
        m->node.p[node].x = (uint32_t)(m->tags.n - 1);
    }
    if (!MD_PUSH(m, m->tag, t))
        return;
    idx = (uint32_t)(m->tag.n - 1);
    g = &m->tags.p[m->node.p[node].x];
    if (!closing) {
        m->tag.p[idx].next = g->open_head;
        g->open_head = idx;
    } else if (g->close_tail == MD_NONE) {
        g->close_head = g->close_tail = idx;
    } else {
        m->tag.p[g->close_tail].next = idx;
        g->close_tail = idx;
    }
}

static void md_emphasis(md_t* m, uint32_t bottom)
{
    uint32_t floor_[3][2][3], closer = MD_NONE, k, a, b, c;
    if (m->oom)
        return;
    for (a = 0; a < 3; a++)
        for (b = 0; b < 2; b++)
            for (c = 0; c < 3; c++)
                floor_[a][b][c] = bottom;
    for (k = m->delim_top; k != MD_NONE && (bottom == MD_NONE || k > bottom); k = m->delim.p[k].prev)
        closer = k;
    while (closer != MD_NONE) {
        md_delim_t* cl = &m->delim.p[closer];
        uint32_t* low;
        uint32_t opener;
        int found = 0;
        if (!cl->close) {
            closer = cl->next;
            continue;
        }
        low = &floor_[cl->ch == '*' ? 0 : cl->ch == '_' ? 1
                                                        : 2][cl->open][cl->orig % 3];
        for (opener = cl->prev; opener != MD_NONE && (*low == MD_NONE || opener > *low); opener = m->delim.p[opener].prev) {
            const md_delim_t* op = &m->delim.p[opener];
            if (!op->open || op->ch != cl->ch)
                continue;
            if (cl->ch == '~' ? op->orig != cl->orig
                              : (cl->open || op->close) && cl->orig % 3 && (op->orig + cl->orig) % 3 == 0)
                continue;
            found = 1;
            break;
        }
        if (found) {
            md_delim_t* op = &m->delim.p[opener];
            unsigned use = cl->ch == '~' ? cl->num : cl->num >= 2 && op->num >= 2 ? 2
                                                                                  : 1;
            int kind = cl->ch == '~' ? 2 : use == 2 ? 1
                                                    : 0;
            op->num -= use;
            cl->num -= use;
            md_add_tag(m, op->node, kind, 0);
            md_add_tag(m, cl->node, kind, 1);
            if (m->oom)
                return;
            while (cl->prev != opener && cl->prev != MD_NONE)
                md_drop_delim(m, cl->prev);
            m->node.p[op->node].len = op->num;
            m->node.p[cl->node].len = cl->num;
            if (!op->num)
                md_drop_delim(m, opener);
            if (!cl->num) {
                uint32_t next = cl->next;
                md_drop_delim(m, closer);
                closer = next;
            }
        } else {
            uint32_t next = cl->next;
            *low = cl->prev;
            if (!cl->open)
                md_drop_delim(m, closer);
            closer = next;
        }
    }
    while (m->delim_top != MD_NONE && (bottom == MD_NONE || m->delim_top > bottom))
        md_drop_delim(m, m->delim_top);
}

static size_t md_autolink(const char* s, size_t n, size_t i, int* email)
{
    size_t j = i + 1, k;
    if (j >= n)
        return 0;
    if (md_alpha(s[j])) {
        for (k = j; k < n && k - j < 33 && (md_alpha(s[k]) || md_digit(s[k]) || s[k] == '+' || s[k] == '.' || s[k] == '-'); k++)
            ;
        if (k - j >= 2 && k - j <= 32 && k < n && s[k] == ':') {
            for (k++; k < n && (unsigned char)s[k] > 0x20 && s[k] != '<' && s[k] != '>' && s[k] != 0x7F; k++)
                ;
            if (k < n && s[k] == '>') {
                *email = 0;
                return k + 1;
            }
        }
    }
    for (k = j; k < n && (md_alpha(s[k]) || md_digit(s[k]) || (s[k] && strchr(".!#$%&'*+/=?^_`{|}~-", s[k]))); k++)
        ;
    if (k == j || k >= n || s[k] != '@')
        return 0;
    do {
        size_t lab = ++k;
        while (k < n && (md_alpha(s[k]) || md_digit(s[k]) || s[k] == '-'))
            k++;
        if (k == lab || k - lab > 63 || s[lab] == '-' || s[k - 1] == '-')
            return 0;
    } while (k < n && s[k] == '.');
    if (k >= n || s[k] != '>')
        return 0;
    *email = 1;
    return k + 1;
}

#define MD_DOMAIN_MAX 253

static int md_alnum(char c) { return md_alpha(c) || md_digit(c); }

static int md_al_left(const char* s, size_t i)
{
    return !i || md_ws(s[i - 1]) || s[i - 1] == '*' || s[i - 1] == '_' || s[i - 1] == '~' || s[i - 1] == '(';
}

static size_t md_al_domain(const char* s, size_t n, size_t i)
{
    size_t k = i, end, lab, dots = 0;
    int under = 0, under_prev = 0;
    while (k < n && k - i <= MD_DOMAIN_MAX && (md_alnum(s[k]) || s[k] == '-' || s[k] == '_' || s[k] == '.'))
        k++;
    if (k - i > MD_DOMAIN_MAX)
        return 0;
    while (k > i && (s[k - 1] == '.' || s[k - 1] == '_'))
        k--;
    end = k;
    for (k = lab = i; k <= end; k++) {
        if (k < end && s[k] != '.') {
            under |= s[k] == '_';
            continue;
        }
        if (k == lab)
            return 0;
        if (k < end) {
            dots++;
            under_prev = under;
            under = 0;
            lab = k + 1;
        }
    }
    return dots && !under && !under_prev ? end : 0;
}

static size_t md_al_end(const char* s, size_t n, size_t start, size_t dom, int bracket)
{
    size_t e = dom, j, open = 0, close = 0;
    while (e < n && !md_ws(s[e]) && s[e] != '<' && !(bracket && s[e] == ']'))
        e++;
    for (j = start; j < e; j++) {
        open += s[j] == '(';
        close += s[j] == ')';
    }
    while (e > dom) {
        char c = s[e - 1];
        if (c && strchr("?!.,:*_~", c)) {
            e--;
        } else if (c == ')' && close > open) {
            e--;
            close--;
        } else if (c == ';') {
            for (j = e - 1; j > dom && md_alnum(s[j - 1]); j--)
                ;
            if (j == e - 1 || j <= dom || s[j - 1] != '&')
                break;
            e = j - 1;
        } else {
            break;
        }
    }
    return e;
}

static size_t md_al_email(const char* s, size_t n, size_t from, size_t at, size_t* start)
{
    size_t b = at, k = at + 1, dots = 0;
    while (b > from && at - b <= MD_DOMAIN_MAX && (md_alnum(s[b - 1]) || s[b - 1] == '.' || s[b - 1] == '+' || s[b - 1] == '-' || s[b - 1] == '_'))
        b--;
    if (b == at || at - b > MD_DOMAIN_MAX)
        return 0;
    for (; k < n && k - at <= MD_DOMAIN_MAX; k++) {
        if (md_alnum(s[k]) || s[k] == '-' || s[k] == '_')
            continue;
        if (s[k] != '.' || k + 1 >= n || !(md_alnum(s[k + 1]) || s[k + 1] == '-' || s[k + 1] == '_'))
            break;
        dots++;
    }
    if (k - at > MD_DOMAIN_MAX || !dots || s[k - 1] == '-' || s[k - 1] == '_')
        return 0;
    if (b >= from + 7 && !memcmp(s + b - 7, "mailto:", 7) && md_al_left(s, b - 7))
        b -= 7;
    *start = b;
    return k;
}

static const uint8_t MD_AL_SET[] = { '.', ':', '@' };

static void md_al_find(const char* s, size_t n, size_t from, size_t* start, size_t* dom, int* kind)
{
    size_t i, e, b;
    for (i = from; i < n; i++) {
        if (n - i >= MD_SIMD_MIN) {
            size_t t = simd.find_first_of((const uint8_t*)s + i, n - i, MD_AL_SET, sizeof MD_AL_SET);
            if (t == (size_t)-1)
                break;
            i += t;
        }
        if (s[i] == '.' && i - from >= 3 && !memcmp(s + i - 3, "www.", 4) && n - i > 1 && md_al_left(s, i - 3)) {
            b = i - 3;
            e = md_al_domain(s, n, b);
            *kind = AL_WWW;
        } else if (s[i] == ':' && n - i > 3 && s[i + 1] == '/' && s[i + 2] == '/' && i - from >= 4) {
            b = i - from >= 5 && !memcmp(s + i - 5, "https", 5) ? i - 5 : i - 4;
            if (memcmp(s + b, "http", 4) || !md_al_left(s, b))
                continue;
            e = md_al_domain(s, n, i + 3);
            *kind = AL_URL;
        } else if (s[i] == '@') {
            e = md_al_email(s, n, from, i, start);
            if (e) {
                *dom = e;
                *kind = AL_EMAIL;
                return;
            }
            continue;
        } else {
            continue;
        }
        if (e) {
            *start = b;
            *dom = e;
            return;
        }
    }
    *start = *dom = n;
}

static const uint8_t MD_INL[256] = {
    ['\n'] = 1,
    ['`'] = 1,
    ['*'] = 1,
    ['_'] = 1,
    ['['] = 1,
    [']'] = 1,
    ['!'] = 1,
    ['\\'] = 1,
    ['<'] = 1,
    ['&'] = 1,
    ['~'] = 1,
};

static const uint8_t MD_INL_SET[] = { '\n', '`', '*', '_', '[', ']', '!', '\\', '<', '&', '~' };

static void md_break(md_t* m, const char* s, size_t pos)
{
    size_t k = pos;
    while (k && md_space(s[k - 1]))
        k--;
    if (m->node.n && !m->oom) {
        md_node_t* p = &m->node.p[m->node.n - 1];
        if (p->type == N_TEXT && (size_t)p->off + p->len == pos)
            p->len -= (uint32_t)(pos - k < p->len ? pos - k : p->len);
    }
    md_node(m, pos >= 2 && s[pos - 1] == ' ' && s[pos - 2] == ' ' ? N_HARD : N_SOFT, 0, 0, 0);
}

static int md_ref_find(md_t* m, const char* s, size_t n, md_link_t* out)
{
    uint32_t v;
    const md_ref_t* r;
    if (!n || n > MD_REF_LABEL_MAX || !m->refs.n)
        return 0;
    m->label.n = 0;
    md_label(s, n, &m->label);
    if (m->label.oom || !m->label.n)
        return 0;
    v = m->ref_tab[md_ref_slot(m, m->label.p, m->label.n)];
    if (!v)
        return 0;
    r = &m->refs.p[v - 1];
    if ((uint64_t)r->ulen + r->tlen > m->ref_budget)
        return 0;
    m->ref_budget -= (uint64_t)r->ulen + r->tlen;
    out->url = (uint32_t)m->lit.n;
    hb_write(&m->lit, m->refarena.p + r->url, r->ulen);
    out->ulen = r->ulen;
    out->title = (uint32_t)m->lit.n;
    hb_write(&m->lit, m->refarena.p + r->title, r->tlen);
    out->tlen = r->tlen;
    return 1;
}

static int md_inline_dest(md_t* m, const char* s, size_t n, size_t* i, md_link_t* out)
{
    size_t j = *i, ds, de, ts = 0, te = 0, k;
    if (j >= n || s[j] != '(')
        return 0;
    for (j++; j < n && md_ws(s[j]); j++)
        ;
    if (!md_scan_dest(s, n, &j, &ds, &de))
        return 0;
    for (k = j; k < n && md_ws(s[k]); k++)
        ;
    if (k > j && md_scan_title(s, n, &k, &ts, &te)) {
        for (; k < n && md_ws(s[k]); k++)
            ;
    }
    if (k >= n || s[k] != ')')
        return 0;
    out->url = (uint32_t)m->lit.n;
    md_unescape(s + ds, de - ds, &m->lit);
    out->ulen = (uint32_t)(m->lit.n - out->url);
    out->title = (uint32_t)m->lit.n;
    md_unescape(s + ts, te - ts, &m->lit);
    out->tlen = (uint32_t)(m->lit.n - out->title);
    *i = k + 1;
    return 1;
}

static void md_close_bracket(md_t* m, const char* s, size_t n, size_t* i)
{
    size_t close = *i, j = close + 1;
    md_bracket_t b;
    md_link_t ln;
    int ok = 0;
    if (!m->br.n) {
        md_node(m, N_TEXT, close, 1, 0);
        *i = j;
        return;
    }
    b = m->br.p[--m->br.n];
    if (b.image || m->br.n >= m->link_floor) {
        ok = md_inline_dest(m, s, n, &j, &ln);
        if (!ok) {
            size_t e = md_scan_label(s, n, j);
            if (e && e - j > 2) {
                ok = md_ref_find(m, s + j + 1, e - j - 2, &ln);
                if (ok)
                    j = e;
            } else if (!b.nested) {
                ok = md_ref_find(m, s + b.text, close - b.text, &ln);
                if (ok && e)
                    j = e;
            }
        }
    }
    if (m->br.n < m->link_floor)
        m->link_floor = m->br.n;
    if (!ok || !MD_PUSH(m, m->link, ln) || m->oom) {
        md_node(m, N_TEXT, close, 1, 0);
        *i = close + 1;
        return;
    }
    md_emphasis(m, b.delim);
    m->node.p[b.node].type = b.image ? N_IMG : N_LINK;
    m->node.p[b.node].x = (uint32_t)(m->link.n - 1);
    md_node(m, b.image ? N_IMG_END : N_LINK_END, 0, 0, (uint32_t)(m->link.n - 1));
    if (!b.image)
        m->link_floor = m->br.n;
    *i = j;
}

static void md_inlines(md_t* m, const char* s, size_t n)
{
    size_t i = 0, run, al = n, al_dom = n;
    int al_kind = AL_URL;
    md_quote_t quote;
    md_quote_reset(&quote);

    m->node.n = m->delim.n = m->tags.n = m->tag.n = m->link.n = m->br.n = 0;
    m->lit.n = 0;
    m->delim_top = MD_NONE;
    m->link_floor = 0;
    for (i = 0; i < countof(m->no_end); i++)
        m->no_end[i] = SIZE_MAX;
    md_ticks(m, s, n);
    if (m->autolinks)
        md_al_find(s, n, 0, &al, &al_dom, &al_kind);
    i = 0;
    while (i < n && !m->oom) {
        char c;
        if (i > al)
            md_al_find(s, n, i, &al, &al_dom, &al_kind);
        if (i == al && i < n) {
            size_t e = al_kind == AL_EMAIL ? al_dom : md_al_end(s, n, al, al_dom, m->br.n != 0);
            md_node(m, N_XAUTO, i, e - i, (uint32_t)al_kind);
            i = e;
            continue;
        }
        run = i;
        for (;;) {
            if (al - i >= MD_SIMD_MIN) {
                size_t t = simd.find_first_of((const uint8_t*)s + i, al - i, MD_INL_SET, sizeof MD_INL_SET);
                i = (t == (size_t)-1) ? al : i + t;
            } else {
                while (i < al && !MD_INL[(unsigned char)s[i]])
                    i++;
            }
            if (i >= al || s[i] != '\n' || (i && md_space(s[i - 1])))
                break;
            i++;
        }
        if (i > run)
            md_node(m, N_TEXT, run, i - run, 0);
        if (i >= al)
            continue;
        c = s[i];
        if (c == '\n') {
            md_break(m, s, i);
            i++;
        } else if (c == '\\') {
            if (i + 1 < n && s[i + 1] == '\n') {
                md_node(m, N_HARD, 0, 0, 0);
                i += 2;
            } else if (i + 1 < n && md_punct((unsigned char)s[i + 1])) {
                md_node(m, N_TEXT, i + 1, 1, 0);
                i += 2;
            } else {
                md_node(m, N_TEXT, i, 1, 0);
                i++;
            }
        } else if (c == '`') {
            size_t k = i, end;
            while (k < n && s[k] == '`')
                k++;
            end = md_closer(m, k - i, k);
            if (end == MD_NONE) {
                md_node(m, N_TEXT, i, k - i, 0);
                i = k;
            } else {
                size_t a = k, b = end;
                if (b - a >= 2 && (s[a] == ' ' || s[a] == '\n') && (s[b - 1] == ' ' || s[b - 1] == '\n')) {
                    size_t q = a;
                    while (q < b && (s[q] == ' ' || s[q] == '\n'))
                        q++;
                    if (q < b) {
                        a++;
                        b--;
                    }
                }
                md_node(m, N_CODE, a, b - a, 0);
                i = end + (k - i);
            }
        } else if (c == '*' || c == '_' || c == '~') {
            size_t k = i, len;
            uint32_t before = '\n', after = '\n';
            int cb, ca, left, right, open, close;
            uint32_t node;
            while (k < n && s[k] == c)
                k++;
            if (i) {
                size_t p = i - 1;
                while (p && i - p < 4 && ((unsigned char)s[p] & 0xC0) == 0x80)
                    p--;
                before = md_utf8_at(s, n, p, &len);
            }
            if (k < n)
                after = md_utf8_at(s, n, k, &len);
            cb = md_cp_class(&m->oom, before);
            ca = md_cp_class(&m->oom, after);
            left = ca != 1 && (ca != 2 || cb);
            right = cb != 1 && (cb != 2 || ca);
            open = c == '_' ? left && (!right || cb == 2) : left;
            close = c == '_' ? right && (!left || ca == 2) : right;
            node = md_node(m, N_DELIM, i, k - i, MD_NONE);
            if (node != MD_NONE) {
                if ((open || close) && !(c == '~' && k - i > 2))
                    md_add_delim(m, node, c, k - i, open, close);
                else
                    m->node.p[node].type = N_TEXT;
            }
            i = k;
        } else if (c == '[' || (c == '!' && i + 1 < n && s[i + 1] == '[')) {
            md_bracket_t b;
            size_t w = c == '!' ? 2 : 1;
            b.image = c == '!';
            b.nested = 0;
            b.delim = m->delim_top;
            b.text = (uint32_t)(i + w);
            b.node = md_node(m, N_TEXT, i, w, 0);
            if (m->br.n)
                m->br.p[m->br.n - 1].nested = 1;
            if (b.node != MD_NONE)
                MD_PUSH(m, m->br, b);
            i += w;
        } else if (c == ']') {
            md_close_bracket(m, s, n, &i);
        } else if (c == '<') {
            int email = 0;
            size_t e = md_autolink(s, n, i, &email);
            if (e) {
                md_node(m, email ? N_EMAIL : N_AUTO, i + 1, e - i - 2, 0);
                i = e;
            } else if (m->allow_html && (e = md_raw_html(m, s, n, i, &quote)) != 0) {
                md_node(m, N_RAW, i, e - i, 0);
                i = e;
            } else {
                md_node(m, N_TEXT, i, 1, 0);
                i++;
            }
        } else if (c == '&') {
            size_t j = i, at = m->lit.n;
            if (md_entity(s, n, &j, &m->lit)) {
                md_node(m, N_LIT, at, m->lit.n - at, 0);
                i = j;
            } else {
                md_node(m, N_TEXT, i, 1, 0);
                i++;
            }
        } else {
            md_node(m, N_TEXT, i, 1, 0);
            i++;
        }
    }
    md_emphasis(m, MD_NONE);
}

static void md_tag_list(md_t* m, uint32_t t, int closing)
{
    static const char* const O[] = { "<em>", "<strong>", "<del>" };
    static const char* const C[] = { "</em>", "</strong>", "</del>" };
    for (; t != MD_NONE; t = m->tag.p[t].next)
        hb_puts(&m->out, closing ? C[m->tag.p[t].kind] : O[m->tag.p[t].kind]);
}

static void md_title(md_t* m, const md_link_t* l)
{
    if (!l->tlen)
        return;
    hb_puts(&m->out, "\" title=\"");
    ht_escape(&m->out, (const char*)m->lit.p + l->title, l->tlen, 1);
}

static void md_code_text(md_t* m, const char* s, size_t n, int attr)
{
    size_t i = 0, run = 0;
    for (i = 0; i < n; i++)
        if (s[i] == '\n') {
            ht_escape(&m->out, s + run, i - run, attr);
            hb_put(&m->out, ' ');
            run = i + 1;
        }
    ht_escape(&m->out, s + run, n - run, attr);
}

static void md_emit_inlines(md_t* m, const char* s)
{
    size_t k, alt = 0, linked = 0;
    if (m->oom || m->lit.oom) {
        m->oom = 1;
        return;
    }
    for (k = 0; k < m->node.n; k++) {
        const md_node_t* d = &m->node.p[k];
        int attr = alt > 0;
        switch (d->type) {
        case N_TEXT:
            ht_escape(&m->out, s + d->off, d->len, attr);
            break;
        case N_LIT:
            ht_escape(&m->out, (const char*)m->lit.p + d->off, d->len, attr);
            break;
        case N_CODE:
            if (!alt)
                hb_puts(&m->out, "<code>");
            md_code_text(m, s + d->off, d->len, attr);
            if (!alt)
                hb_puts(&m->out, "</code>");
            break;
        case N_RAW:
            if (alt)
                ht_escape(&m->out, s + d->off, d->len, 1);
            else
                hb_write(&m->out, s + d->off, d->len);
            break;
        case N_SOFT:
            hb_put(&m->out, '\n');
            break;
        case N_HARD:
            hb_puts(&m->out, alt ? "\n" : "<br>\n");
            break;
        case N_DELIM: {
            static const md_tags_t none = { MD_NONE, MD_NONE, MD_NONE };
            const md_tags_t* g = d->x == MD_NONE ? &none : &m->tags.p[d->x];
            if (!alt)
                md_tag_list(m, g->close_head, 1);
            ht_escape(&m->out, s + d->off, d->len, attr);
            if (!alt)
                md_tag_list(m, g->open_head, 0);
            break;
        }
        case N_XAUTO: {
            int live = !alt && !linked;
            if (live) {
                const char* scheme = d->x == AL_WWW ? "http://" : d->x == AL_EMAIL && (d->len < 7 || memcmp(s + d->off, "mailto:", 7)) ? "mailto:"
                                                                                                                              : "";
                hb_puts(&m->out, "<a href=\"");
                hb_puts(&m->out, scheme);
                md_href_encode(m, s + d->off, d->len);
                hb_puts(&m->out, "\">");
            }
            ht_escape(&m->out, s + d->off, d->len, attr);
            if (live)
                hb_puts(&m->out, "</a>");
            break;
        }
        case N_LINK:
            linked++;
            if (!alt) {
                const md_link_t* l = &m->link.p[d->x];
                hb_puts(&m->out, "<a href=\"");
                md_href(m, (const char*)m->lit.p + l->url, l->ulen);
                md_title(m, l);
                hb_puts(&m->out, "\">");
            }
            break;
        case N_LINK_END:
            linked--;
            if (!alt)
                hb_puts(&m->out, "</a>");
            break;
        case N_IMG:
            if (!alt) {
                const md_link_t* l = &m->link.p[d->x];
                hb_puts(&m->out, "<img src=\"");
                md_href(m, (const char*)m->lit.p + l->url, l->ulen);
                hb_puts(&m->out, "\" alt=\"");
            }
            alt++;
            break;
        case N_IMG_END:
            if (alt && !--alt) {
                md_title(m, &m->link.p[d->x]);
                hb_puts(&m->out, "\">");
            }
            break;
        default:
            if (!alt) {
                hb_puts(&m->out, "<a href=\"");
                if (d->type == N_EMAIL)
                    hb_puts(&m->out, "mailto:");
                md_href(m, s + d->off, d->len);
                hb_puts(&m->out, "\">");
            }
            ht_escape(&m->out, s + d->off, d->len, attr);
            if (!alt)
                hb_puts(&m->out, "</a>");
            break;
        }
    }
}

static void md_inline_span(md_t* m, const char* s, size_t n)
{
    md_inlines(m, s, n);
    md_emit_inlines(m, s);
}

static uint32_t md_slug_find(md_t* m, const uint8_t* p, size_t n)
{
    uint32_t mask, i, off, len;
    if (!m->slug_cap)
        return 0;
    mask = m->slug_cap - 1;
    for (i = md_hash(p, n) & mask; (off = m->slug_tab[i]) != 0; i = (i + 1) & mask) {
        memcpy(&len, m->slugs.p + off - 1, 4);
        if (len == n && !memcmp(m->slugs.p + off - 1 + 8, p, n))
            return off;
    }
    return 0;
}

static uint32_t md_slug_add(md_t* m, const uint8_t* p, size_t n)
{
    uint32_t off, len = (uint32_t)n, zero = 0, mask, i;
    if ((size_t)(m->slug_n + 1) * 2 > m->slug_cap) {
        uint32_t nc, j;
        uint32_t* nt;
        if (m->slug_cap > UINT32_MAX / 2) {
            m->oom = 1;
            return 0;
        }
        nc = m->slug_cap ? m->slug_cap * 2 : 64;
        nt = (uint32_t*)calloc(nc, sizeof *nt);
        if (!nt) {
            m->oom = 1;
            return 0;
        }
        for (j = 0; j < m->slug_cap; j++) {
            uint32_t o = m->slug_tab[j], l, k;
            if (!o)
                continue;
            memcpy(&l, m->slugs.p + o - 1, 4);
            for (k = md_hash(m->slugs.p + o - 1 + 8, l) & (nc - 1); nt[k]; k = (k + 1) & (nc - 1))
                ;
            nt[k] = o;
        }
        free(m->slug_tab);
        m->slug_tab = nt;
        m->slug_cap = nc;
    }
    off = (uint32_t)m->slugs.n + 1;
    hb_write(&m->slugs, &len, 4);
    hb_write(&m->slugs, &zero, 4);
    hb_write(&m->slugs, p, n);
    if (m->slugs.oom) {
        m->oom = 1;
        return 0;
    }
    mask = m->slug_cap - 1;
    for (i = md_hash(p, n) & mask; m->slug_tab[i]; i = (i + 1) & mask)
        ;
    m->slug_tab[i] = off;
    m->slug_n++;
    return off;
}

static void md_slug_of(hb_t* sl, const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        if (c == '<') {
            while (i < n && p[i] != '>')
                i++;
            i++;
        } else if (c == '&') {
            size_t k = i + 1;
            while (k < n && k - i < 32 && p[k] != ';' && p[k] != '&')
                k++;
            i = (k < n && p[k] == ';') ? k + 1 : i + 1;
        } else {
            if (c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-' || c == '_')
                hb_put(sl, c);
            else if (c >= 'A' && c <= 'Z')
                hb_put(sl, (uint8_t)(c + 32));
            else if (c == ' ')
                hb_put(sl, '-');
            i++;
        }
    }
}

static void md_heading_id(md_t* m, const hb_t* in)
{
    hb_t sl, cand;
    uint32_t base, cnt;
    char num[16];

    hb_init(&sl);
    md_slug_of(&sl, in->p, in->n);
    if (sl.oom || !sl.n) {
        m->oom |= sl.oom;
        hb_free(&sl);
        return;
    }
    hb_init(&cand);
    hb_write(&cand, sl.p, sl.n);
    base = md_slug_find(m, sl.p, sl.n);
    while (!cand.oom && md_slug_find(m, cand.p, cand.n)) {
        memcpy(&cnt, m->slugs.p + base - 1 + 4, 4);
        cnt++;
        memcpy(m->slugs.p + base - 1 + 4, &cnt, 4);
        cand.n = 0;
        hb_write(&cand, sl.p, sl.n);
        snprintf(num, sizeof num, "-%u", (unsigned)cnt);
        hb_puts(&cand, num);
    }
    if (cand.oom)
        m->oom = 1;
    else if (md_slug_add(m, cand.p, cand.n)) {
        hb_puts(&m->out, " id=\"");
        hb_write(&m->out, cand.p, cand.n);
        hb_put(&m->out, '"');
    }
    hb_free(&sl);
    hb_free(&cand);
}

static void md_heading(md_t* m, unsigned lvl, const char* s, size_t n)
{
    char tag[4] = { 'h', (char)('0' + lvl), 0, 0 };
    hb_t saved, in;

    hb_put(&m->out, '<');
    hb_puts(&m->out, tag);
    if (!m->heading_ids) {
        hb_put(&m->out, '>');
        md_inline_span(m, s, n);
    } else {
        saved = m->out;
        hb_init(&m->out);
        md_inline_span(m, s, n);
        in = m->out;
        m->out = saved;
        if (in.oom)
            m->oom = 1;
        md_heading_id(m, &in);
        hb_put(&m->out, '>');
        hb_write(&m->out, in.p, in.n);
        hb_free(&in);
    }
    hb_puts(&m->out, "</");
    hb_puts(&m->out, tag);
    hb_puts(&m->out, ">\n");
}

static void md_row(md_t* m, const char* s, size_t n, const char* cell, const uint8_t* align, size_t cols,
    size_t* fill)
{
    size_t at = 0, cs, ce, k;
    md_row_trim(&s, &n);
    hb_puts(&m->out, "<tr>");
    for (k = 0; k < cols; k++) {
        size_t i, run, have = md_cells(s, n, &at, &cs, &ce);
        if (!have) {
            if (!*fill)
                break;
            (*fill)--;
            cs = ce = 0;
        }
        hb_put(&m->out, '<');
        hb_puts(&m->out, cell);
        if (align[k])
            hb_puts(&m->out, align[k] == 1 ? " align=\"left\"" : align[k] == 2 ? " align=\"center\""
                                                                               : " align=\"right\"");
        hb_put(&m->out, '>');
        m->cell.n = 0;
        for (i = run = cs; i < ce; i++)
            if (s[i] == '\\' && i + 1 < ce) {
                if (s[i + 1] == '|') {
                    hb_write(&m->cell, s + run, i - run);
                    run = i + 1;
                }
                i++;
            }
        hb_write(&m->cell, s + run, ce - run);
        if (m->cell.oom)
            m->oom = 1;
        else if (m->cell.n)
            md_inline_span(m, (const char*)m->cell.p, m->cell.n);
        hb_puts(&m->out, "</");
        hb_puts(&m->out, cell);
        hb_put(&m->out, '>');
    }
    hb_puts(&m->out, "</tr>");
}

static size_t md_table(md_t* m, size_t k, size_t end, size_t* fill)
{
    const char* d = m->s + m->ev.p[k + 1].a;
    size_t dn = m->ev.p[k + 1].len, at = 0, cs, ce, cols = md_delim_row(d, dn), c = 0, r;
    uint8_t* align = (uint8_t*)calloc(cols ? cols : 1, 1);
    if (!align) {
        m->oom = 1;
        return end;
    }
    md_row_trim(&d, &dn);
    while (c < cols && md_cells(d, dn, &at, &cs, &ce)) {
        int l = d[cs] == ':', rt = d[ce - 1] == ':';
        align[c++] = (uint8_t)(l && rt ? 2 : rt ? 3
                                       : l     ? 1
                                               : 0);
    }
    hb_puts(&m->out, "<table>\n<thead>");
    md_row(m, m->s + m->ev.p[k].a, m->ev.p[k].len, "th", align, cols, fill);
    hb_puts(&m->out, "</thead>\n<tbody>");
    for (r = k + 2; r < end && !m->oom && !m->out.oom; r++)
        md_row(m, m->s + m->ev.p[r].a, m->ev.p[r].len, "td", align, cols, fill);
    hb_puts(&m->out, "</tbody>\n</table>\n");
    free(align);
    return end;
}

static void md_cr(md_t* m)
{
    if (m->out.n && m->out.p[m->out.n - 1] != '\n')
        hb_put(&m->out, '\n');
}

static size_t md_leaf(md_t* m, size_t k, int tight)
{
    const md_ev_t e = m->ev.p[k];
    size_t end = k + 1, j, n;
    const char* text;
    while (end < m->ev.n && m->ev.p[end].op == E_LINE)
        end++;
    switch (e.type) {
    case B_PARA:
        text = md_collect(m, k, &n);
        if (!tight) {
            md_cr(m);
            hb_puts(&m->out, "<p>");
        }
        if (!m->raw_urls && k && m->ev.p[k - 1].op == E_OPEN && m->ev.p[k - 1].type == B_ITEM && n > 3 && text[0] == '['
            && text[2] == ']' && md_ws(text[3]) && (md_ws(text[1]) || text[1] == 'x' || text[1] == 'X')) {
            hb_puts(&m->out, md_ws(text[1]) ? "<input disabled=\"\" type=\"checkbox\">" : "<input checked=\"\" disabled=\"\" type=\"checkbox\">");
            text += 3;
            n -= 3;
        }
        md_inline_span(m, text, n);
        if (!tight)
            hb_puts(&m->out, "</p>\n");
        break;
    case B_HEAD:
        md_cr(m);
        text = md_collect(m, k, &n);
        md_heading(m, e.aux, text, n);
        break;
    case B_TABLE:
        md_cr(m);
        md_table(m, k + 1, end, &m->fill);
        break;
    case B_HR:
        md_cr(m);
        hb_puts(&m->out, "<hr>\n");
        break;
    default:
        md_cr(m);
        if (e.type != B_HTML) {
            hb_puts(&m->out, "<pre><code");
            if (e.type == B_FENCE && e.len) {
                size_t w;
                m->cell.n = 0;
                md_unescape(m->s + e.a, e.len, &m->cell);
                for (w = 0; w < m->cell.n && !md_space((char)m->cell.p[w]); w++)
                    ;
                if (w) {
                    hb_puts(&m->out, " class=\"language-");
                    ht_escape(&m->out, (const char*)m->cell.p, w, 1);
                    hb_put(&m->out, '"');
                }
            }
            hb_put(&m->out, '>');
        }
        for (j = k + 1; j < end; j++) {
            const md_ev_t* ln = &m->ev.p[j];
            hb_write(&m->out, "   ", ln->aux);
            if (e.type == B_HTML)
                hb_write(&m->out, m->s + ln->a, ln->len);
            else
                ht_escape(&m->out, m->s + ln->a, ln->len, 0);
            hb_put(&m->out, '\n');
        }
        if (e.type != B_HTML)
            hb_puts(&m->out, "</code></pre>\n");
        break;
    }
    return end;
}

static void md_emit(md_t* m)
{
    uint8_t tight[MD_NEST_MAX + 2], kind[MD_NEST_MAX + 2], ord[MD_NEST_MAX + 2];
    size_t k;
    int d = 0;
    tight[0] = 0;
    kind[0] = B_DOC;
    ord[0] = 0;
    for (k = 0; k < m->ev.n && !m->oom && !m->out.oom && !m->text.oom; k++) {
        const md_ev_t* e = &m->ev.p[k];
        if (e->op == E_OPEN && (e->type == B_QUOTE || e->type == B_LIST || e->type == B_ITEM)) {
            md_cr(m);
            if (e->type == B_QUOTE) {
                hb_puts(&m->out, "<blockquote>\n");
            } else if (e->type == B_ITEM) {
                hb_puts(&m->out, "<li>");
            } else if (!(e->flags & F_ORDERED)) {
                hb_puts(&m->out, "<ul>\n");
            } else if (e->a == 1) {
                hb_puts(&m->out, "<ol>\n");
            } else {
                char b[32];
                snprintf(b, sizeof b, "<ol start=\"%u\">\n", (unsigned)e->a);
                hb_puts(&m->out, b);
            }
            d++;
            kind[d] = e->type;
            ord[d] = e->flags & F_ORDERED;
            tight[d] = e->type == B_LIST ? !(e->flags & F_LOOSE) : e->type == B_ITEM ? tight[d - 1]
                                                                                     : 0;
        } else if (e->op == E_CLOSE && (e->type == B_QUOTE || e->type == B_LIST || e->type == B_ITEM)) {
            if (e->type == B_QUOTE) {
                md_cr(m);
                hb_puts(&m->out, "</blockquote>\n");
            } else if (e->type == B_ITEM) {
                hb_puts(&m->out, "</li>\n");
            } else {
                md_cr(m);
                hb_puts(&m->out, ord[d] ? "</ol>\n" : "</ul>\n");
            }
            if (d)
                d--;
        } else if (e->op == E_OPEN) {
            k = md_leaf(m, k, kind[d] == B_ITEM && tight[d]) - 1;
        }
    }
}

static int md_render(const char* s, size_t n, int allow_html, int heading_ids,
    int raw_urls, int autolinks, hb_t* out)
{
    md_t* m = (md_t*)calloc(1, sizeof *m);
    char* clean = NULL;
    int rc;
    hb_init(out);
    if (!m)
        return -1;
    if (n && memchr(s, 0, n)) {
        size_t i, k = 0;
        clean = n <= SIZE_MAX / 3 ? (char*)malloc(n * 3) : NULL;
        if (!clean) {
            free(m);
            return -1;
        }
        for (i = 0; i < n; i++) {
            if (s[i]) {
                clean[k++] = s[i];
            } else {
                memcpy(clean + k, "\xEF\xBF\xBD", 3);
                k += 3;
            }
        }
        s = clean;
        n = k;
    }
    m->s = s;
    m->n = n;
    m->allow_html = allow_html;
    m->heading_ids = heading_ids;
    m->raw_urls = raw_urls;
    m->autolinks = autolinks;
    m->ref_budget = n > 100000 ? n : 100000;
    m->fill = n + 4096;
    hb_init(&m->out);
    if (n > 4096) {
        size_t est = n + (n >> 2);
        if (est > MD_MAX_INPUT)
            est = MD_MAX_INPUT;
        hb_reserve(&m->out, est);
    }
    md_blocks(m);
    if (!m->oom && !m->refarena.oom)
        md_emit(m);
    rc = m->oom || m->out.oom || m->text.oom || m->lit.oom || m->cell.oom || m->label.oom || m->refarena.oom
            || m->slugs.oom
        ? -1
        : 0;
    *out = m->out;
    free(m->ev.p);
    free(m->refs.p);
    free(m->ref_tab);
    hb_free(&m->refarena);
    hb_free(&m->text);
    hb_free(&m->lit);
    hb_free(&m->cell);
    hb_free(&m->label);
    free(m->node.p);
    free(m->delim.p);
    free(m->tags.p);
    free(m->tag.p);
    free(m->link.p);
    free(m->br.p);
    free(m->tick.p);
    free(m->tick_head);
    hb_free(&m->slugs);
    free(m->slug_tab);
    free(m);
    free(clean);
    return rc;
}

int dyn_md_render_html(const char* s, size_t n, int allow_html, int heading_ids,
    hb_t* out)
{
    return md_render(s, n, allow_html, heading_ids, 0, 0, out);
}

int dyn_md_render_html_autolinks(const char* s, size_t n, int allow_html, int heading_ids,
    hb_t* out)
{
    return md_render(s, n, allow_html, heading_ids, 0, 1, out);
}

int dyn_md_render_html_raw_urls(const char* s, size_t n, hb_t* out)
{
    return md_render(s, n, 0, 0, 1, 0, out);
}
