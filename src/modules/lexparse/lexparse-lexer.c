#include "lexparse-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_LEXPARSE)

#include <stdlib.h>
#include <string.h>

#define LX_MAX_RULES 4096u
#define LX_MAX_NAME 255u
#define LX_MAX_PATTERN 4096u
#define LX_MAX_DEPTH 64u
#define LX_MAX_REPEAT 1000u
#define LX_MAX_NFA (1u << 20)
#define LX_DEF_STATES 65535u
#define LX_MAX_STATES (1u << 20)
#define LX_MAX_CELLS (1u << 26)
#define LX_WORK_CAP ((uint64_t)1 << 31)
#define LX_NONE UINT32_MAX
#define LX_ERROR 0xffffu
#define LX_ACC_NONE 0xffffu
#define LX_WIDE_STATES 2048u

typedef struct {
    uint8_t bits[32];
} lx_set;

enum { LX_SET, LX_SPLIT, LX_EPS, LX_MATCH };

typedef struct {
    uint8_t type;
    uint32_t out1, out2, arg;
} lx_nstate;

typedef struct {
    lx_nstate* st;
    size_t n, cap;
    lx_set* sets;
    size_t nsets, capsets;
    uint32_t* ht;
    size_t htcap;
} lx_nfa;

typedef struct {
    uint32_t start, end;
} lx_frag;

typedef struct {
    const uint8_t* p;
    size_t n, i;
    lx_nfa* nfa;
    unsigned depth;
    int icase;
    const char* err;
} lx_parse;

struct dlp_lexer {
    uint8_t cls[256];
    uint32_t ncls, nstates, first_acc, start;
    uint16_t* tab16;
    uint32_t* tab32;
    uint16_t* tabw;
    uint16_t* acc;
    uint8_t* skip;
    uint32_t nrules;
    char* names;
    uint32_t* name_off;
};

typedef struct dlp_lexer lx_t;

static JSClassID lx_class_id;

static void lx_nfa_free(lx_nfa* a)
{
    free(a->st);
    free(a->sets);
    free(a->ht);
    memset(a, 0, sizeof(*a));
}

static void lx_free(void* p)
{
    lx_t* L = (lx_t*)p;

    if (!L)
        return;
    free(L->tab16);
    free(L->tab32);
    free(L->tabw);
    free(L->acc);
    free(L->skip);
    free(L->names);
    free(L->name_off);
    free(L);
}

DYN_FINALIZER(lx)

static const JSClassDef lx_cdef = { "Lexer", .finalizer = lx_finalizer };

static uint32_t lx_new_state(lx_nfa* a, uint8_t type, uint32_t o1, uint32_t o2, uint32_t arg)
{
    lx_nstate* s;

    if (a->n >= LX_MAX_NFA)
        return LX_NONE;
    if (a->n == a->cap) {
        size_t nc = a->cap ? a->cap * 2 : 256;
        lx_nstate* g = (lx_nstate*)realloc(a->st, nc * sizeof(*g));

        if (!g)
            return LX_NONE;
        a->st = g;
        a->cap = nc;
    }
    s = &a->st[a->n];
    s->type = type;
    s->out1 = o1;
    s->out2 = o2;
    s->arg = arg;
    return (uint32_t)a->n++;
}

static uint32_t lx_set_hash(const lx_set* s)
{
    uint32_t h = 2166136261u;
    size_t i;

    for (i = 0; i < 32; i++)
        h = (h ^ s->bits[i]) * 16777619u;
    return h;
}

static uint32_t lx_intern_set(lx_nfa* a, const lx_set* s)
{
    size_t m;
    uint32_t h = lx_set_hash(s);

    if (a->nsets * 2 >= a->htcap) {
        size_t nc = a->htcap ? a->htcap * 2 : 256, i;
        uint32_t* nh = (uint32_t*)malloc(nc * sizeof(uint32_t));

        if (!nh)
            return LX_NONE;
        for (i = 0; i < nc; i++)
            nh[i] = LX_NONE;
        for (i = 0; i < a->nsets; i++) {
            size_t k = lx_set_hash(&a->sets[i]) & (nc - 1);

            while (nh[k] != LX_NONE)
                k = (k + 1) & (nc - 1);
            nh[k] = (uint32_t)i;
        }
        free(a->ht);
        a->ht = nh;
        a->htcap = nc;
    }
    m = a->htcap - 1;
    for (size_t k = h & m;; k = (k + 1) & m) {
        if (a->ht[k] == LX_NONE) {
            if (a->nsets == a->capsets) {
                size_t nc = a->capsets ? a->capsets * 2 : 64;
                lx_set* g = (lx_set*)realloc(a->sets, nc * sizeof(*g));

                if (!g)
                    return LX_NONE;
                a->sets = g;
                a->capsets = nc;
            }
            a->sets[a->nsets] = *s;
            a->ht[k] = (uint32_t)a->nsets;
            return (uint32_t)a->nsets++;
        }
        if (memcmp(&a->sets[a->ht[k]], s, sizeof(*s)) == 0)
            return a->ht[k];
    }
}

static void lx_set_add(lx_set* s, unsigned c)
{
    s->bits[c >> 3] = (uint8_t)(s->bits[c >> 3] | (1u << (c & 7)));
}

static int lx_set_has(const lx_set* s, unsigned c)
{
    return (s->bits[c >> 3] >> (c & 7)) & 1;
}

static void lx_set_range(lx_set* s, unsigned lo, unsigned hi)
{
    unsigned c;

    for (c = lo; c <= hi; c++)
        lx_set_add(s, c);
}

static void lx_set_fold(lx_set* s)
{
    unsigned c;

    for (c = 'a'; c <= 'z'; c++) {
        if (lx_set_has(s, c) || lx_set_has(s, c - 32)) {
            lx_set_add(s, c);
            lx_set_add(s, c - 32);
        }
    }
}

static int lx_fail(lx_parse* ps, const char* msg)
{
    if (!ps->err)
        ps->err = msg;
    return -1;
}

static int lx_mk_set(lx_parse* ps, const lx_set* in, lx_frag* f)
{
    lx_set s = *in;
    uint32_t si, a, b;

    if (ps->icase)
        lx_set_fold(&s);
    si = lx_intern_set(ps->nfa, &s);
    if (si == LX_NONE)
        return lx_fail(ps, "out of memory");
    b = lx_new_state(ps->nfa, LX_EPS, LX_NONE, LX_NONE, 0);
    if (b == LX_NONE)
        return lx_fail(ps, "pattern too large");
    a = lx_new_state(ps->nfa, LX_SET, b, LX_NONE, si);
    if (a == LX_NONE)
        return lx_fail(ps, "pattern too large");
    f->start = a;
    f->end = b;
    return 0;
}

static int lx_mk_eps(lx_parse* ps, lx_frag* f)
{
    uint32_t a = lx_new_state(ps->nfa, LX_EPS, LX_NONE, LX_NONE, 0);

    if (a == LX_NONE)
        return lx_fail(ps, "pattern too large");
    f->start = f->end = a;
    return 0;
}

static int lx_concat(lx_parse* ps, lx_frag* a, const lx_frag* b)
{
    ps->nfa->st[a->end].out1 = b->start;
    a->end = b->end;
    return 0;
}

static int lx_alt(lx_parse* ps, lx_frag* a, const lx_frag* b)
{
    uint32_t sp = lx_new_state(ps->nfa, LX_SPLIT, a->start, b->start, 0);
    uint32_t e = lx_new_state(ps->nfa, LX_EPS, LX_NONE, LX_NONE, 0);

    if (sp == LX_NONE || e == LX_NONE)
        return lx_fail(ps, "pattern too large");
    ps->nfa->st[a->end].out1 = e;
    ps->nfa->st[b->end].out1 = e;
    a->start = sp;
    a->end = e;
    return 0;
}

static int lx_loop(lx_parse* ps, lx_frag* a, int op)
{
    uint32_t e = lx_new_state(ps->nfa, LX_EPS, LX_NONE, LX_NONE, 0);
    uint32_t sp;

    if (e == LX_NONE)
        return lx_fail(ps, "pattern too large");
    if (op == 1) {
        sp = lx_new_state(ps->nfa, LX_SPLIT, a->start, e, 0);
        if (sp == LX_NONE)
            return lx_fail(ps, "pattern too large");
        ps->nfa->st[a->end].out1 = sp;
        a->end = e;
        return 0;
    }
    sp = lx_new_state(ps->nfa, LX_SPLIT, a->start, e, 0);
    if (sp == LX_NONE)
        return lx_fail(ps, "pattern too large");
    ps->nfa->st[a->end].out1 = op == 0 ? sp : e;
    a->start = sp;
    a->end = e;
    return 0;
}

static int lx_clone(lx_parse* ps, uint32_t lo, uint32_t hi, const lx_frag* f, lx_frag* out)
{
    lx_nfa* a = ps->nfa;
    uint32_t i, base = (uint32_t)a->n, cnt = hi - lo;

    if (cnt > LX_MAX_NFA - a->n)
        return lx_fail(ps, "pattern too large");
    for (i = 0; i < cnt; i++) {
        lx_nstate s = a->st[lo + i];
        uint32_t id;

        if (s.out1 != LX_NONE && s.out1 >= lo && s.out1 < hi)
            s.out1 = s.out1 - lo + base;
        if (s.out2 != LX_NONE && s.out2 >= lo && s.out2 < hi)
            s.out2 = s.out2 - lo + base;
        id = lx_new_state(a, s.type, s.out1, s.out2, s.arg);
        if (id == LX_NONE)
            return lx_fail(ps, "pattern too large");
    }
    out->start = f->start - lo + base;
    out->end = f->end - lo + base;
    return 0;
}

static int lx_alt_expr(lx_parse* ps, lx_frag* f);

static int lx_peek(const lx_parse* ps)
{
    return ps->i < ps->n ? ps->p[ps->i] : -1;
}

static int lx_hex(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static void lx_class_escape(lx_set* s, int c)
{
    unsigned x;

    switch (c) {
    case 'd':
    case 'D':
        lx_set_range(s, '0', '9');
        break;
    case 'w':
    case 'W':
        lx_set_range(s, '0', '9');
        lx_set_range(s, 'a', 'z');
        lx_set_range(s, 'A', 'Z');
        lx_set_add(s, '_');
        break;
    default:
        for (x = 9; x <= 13; x++)
            lx_set_add(s, x);
        lx_set_add(s, ' ');
        break;
    }
    if (c == 'D' || c == 'W' || c == 'S')
        for (x = 0; x < 32; x++)
            s->bits[x] = (uint8_t)~s->bits[x];
}

static int lx_escape(lx_parse* ps, unsigned* byte, lx_set* cls)
{
    int c = lx_peek(ps), h1, h2;

    if (c < 0)
        return lx_fail(ps, "pattern ends with a backslash");
    ps->i++;
    switch (c) {
    case 'n': *byte = '\n'; return 1;
    case 'r': *byte = '\r'; return 1;
    case 't': *byte = '\t'; return 1;
    case 'f': *byte = '\f'; return 1;
    case 'v': *byte = '\v'; return 1;
    case '0': *byte = 0; return 1;
    case 'd': case 'D': case 'w': case 'W': case 's': case 'S':
        memset(cls, 0, sizeof(*cls));
        lx_class_escape(cls, c);
        return 2;
    case 'x':
        if (ps->i + 2 > ps->n)
            return lx_fail(ps, "\\x needs two hex digits");
        h1 = lx_hex(ps->p[ps->i]);
        h2 = lx_hex(ps->p[ps->i + 1]);
        if (h1 < 0 || h2 < 0)
            return lx_fail(ps, "\\x needs two hex digits");
        ps->i += 2;
        *byte = (unsigned)(h1 * 16 + h2);
        return 1;
    default:
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '1' && c <= '9') || c >= 0x80)
            return lx_fail(ps, "unknown escape");
        *byte = (unsigned)c;
        return 1;
    }
}

static int lx_class(lx_parse* ps, lx_frag* f)
{
    lx_set s, e;
    int neg = 0, any = 0, c;
    unsigned x;

    memset(&s, 0, sizeof(s));
    if (lx_peek(ps) == '^') {
        neg = 1;
        ps->i++;
    }
    for (;;) {
        unsigned lo, hi;
        int k;

        c = lx_peek(ps);
        if (c < 0)
            return lx_fail(ps, "unterminated character class");
        if (c == ']') {
            ps->i++;
            break;
        }
        ps->i++;
        if (c == '\\') {
            k = lx_escape(ps, &lo, &e);
            if (k < 0)
                return -1;
            if (k == 2) {
                for (x = 0; x < 32; x++)
                    s.bits[x] = (uint8_t)(s.bits[x] | e.bits[x]);
                any = 1;
                continue;
            }
        } else if (c >= 0x80) {
            return lx_fail(ps, "a class holds ASCII or \\xHH bytes only");
        } else {
            lo = (unsigned)c;
        }
        hi = lo;
        if (lx_peek(ps) == '-' && ps->i + 1 < ps->n && ps->p[ps->i + 1] != ']') {
            ps->i++;
            c = lx_peek(ps);
            ps->i++;
            if (c == '\\') {
                k = lx_escape(ps, &hi, &e);
                if (k < 0)
                    return -1;
                if (k == 2)
                    return lx_fail(ps, "a range ends in a class escape");
            } else if (c >= 0x80) {
                return lx_fail(ps, "a class holds ASCII or \\xHH bytes only");
            } else {
                hi = (unsigned)c;
            }
            if (hi < lo)
                return lx_fail(ps, "a class range runs backwards");
        }
        lx_set_range(&s, lo, hi);
        any = 1;
    }
    if (!any)
        return lx_fail(ps, "empty character class");
    if (ps->icase)
        lx_set_fold(&s);
    if (neg)
        for (x = 0; x < 32; x++)
            s.bits[x] = (uint8_t)~s.bits[x];
    {
        int saved = ps->icase, rc;

        ps->icase = 0;
        rc = lx_mk_set(ps, &s, f);
        ps->icase = saved;
        return rc;
    }
}

static int lx_atom(lx_parse* ps, lx_frag* f)
{
    int c = lx_peek(ps);
    lx_set s;
    unsigned b;
    int k;

    if (c < 0)
        return lx_fail(ps, "unexpected end of pattern");
    ps->i++;
    memset(&s, 0, sizeof(s));
    switch (c) {
    case '(':
        if (ps->depth >= LX_MAX_DEPTH)
            return lx_fail(ps, "groups nest too deep");
        if (ps->i + 1 < ps->n && ps->p[ps->i] == '?') {
            if (ps->p[ps->i + 1] != ':')
                return lx_fail(ps, "only (?:...) groups are supported");
            ps->i += 2;
        }
        ps->depth++;
        if (lx_alt_expr(ps, f) < 0)
            return -1;
        ps->depth--;
        if (lx_peek(ps) != ')')
            return lx_fail(ps, "unbalanced parenthesis");
        ps->i++;
        return 0;
    case '[':
        return lx_class(ps, f);
    case '.':
        lx_set_range(&s, 0, 255);
        s.bits['\n' >> 3] = (uint8_t)(s.bits['\n' >> 3] & ~(1u << ('\n' & 7)));
        {
            int saved = ps->icase, rc;

            ps->icase = 0;
            rc = lx_mk_set(ps, &s, f);
            ps->icase = saved;
            return rc;
        }
    case '\\':
        k = lx_escape(ps, &b, &s);
        if (k < 0)
            return -1;
        if (k == 2) {
            int saved = ps->icase, rc;

            ps->icase = 0;
            rc = lx_mk_set(ps, &s, f);
            ps->icase = saved;
            return rc;
        }
        lx_set_add(&s, b);
        return lx_mk_set(ps, &s, f);
    case '*':
    case '+':
    case '?':
    case '{':
    case '}':
    case ')':
    case '|':
    case ']':
        return lx_fail(ps, "misplaced operator");
    case '^':
    case '$':
        return lx_fail(ps, "anchors are not supported (a token starts where the last one ended)");
    default:
        break;
    }
    if (c >= 0x80) {
        size_t len = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1, j;
        lx_frag g = { LX_NONE, LX_NONE };

        if (len == 1 || ps->i - 1 + len > ps->n)
            return lx_fail(ps, "invalid UTF-8 in the pattern");
        for (j = 0; j < len; j++) {
            unsigned byte = ps->p[ps->i - 1 + j];

            if (j > 0 && (byte & 0xc0) != 0x80)
                return lx_fail(ps, "invalid UTF-8 in the pattern");
            memset(&s, 0, sizeof(s));
            lx_set_add(&s, byte);
            if (lx_mk_set(ps, &s, j == 0 ? f : &g) < 0)
                return -1;
            if (j > 0)
                lx_concat(ps, f, &g);
        }
        ps->i += len - 1;
        return 0;
    }
    lx_set_add(&s, (unsigned)c);
    return lx_mk_set(ps, &s, f);
}

static int lx_number(lx_parse* ps, uint32_t* out)
{
    uint32_t v = 0;
    size_t d = 0;

    while (ps->i < ps->n && ps->p[ps->i] >= '0' && ps->p[ps->i] <= '9') {
        v = v * 10 + (uint32_t)(ps->p[ps->i] - '0');
        ps->i++;
        if (++d > 5)
            return lx_fail(ps, "repeat count too large");
    }
    if (d == 0)
        return lx_fail(ps, "bad repeat count");
    *out = v;
    return 0;
}

static int lx_repeat(lx_parse* ps, lx_frag* f, uint32_t lo, uint32_t hi, uint32_t nlo, uint32_t nhi)
{
    lx_frag acc = { LX_NONE, LX_NONE }, cp = { LX_NONE, LX_NONE }, tail = { LX_NONE, LX_NONE };
    uint32_t i, k;

    if (nlo > LX_MAX_REPEAT || (nhi != LX_NONE && (nhi > LX_MAX_REPEAT || nhi < nlo)))
        return lx_fail(ps, "repeat count out of range");
    if (lx_mk_eps(ps, &acc) < 0)
        return -1;
    for (i = 0; i < nlo; i++) {
        if (lx_clone(ps, lo, hi, f, &cp) < 0)
            return -1;
        lx_concat(ps, &acc, &cp);
    }
    if (nhi == LX_NONE) {
        if (lx_clone(ps, lo, hi, f, &cp) < 0 || lx_loop(ps, &cp, 0) < 0)
            return -1;
        lx_concat(ps, &acc, &cp);
    } else {
        k = nhi - nlo;
        if (lx_mk_eps(ps, &tail) < 0)
            return -1;
        for (i = 0; i < k; i++) {
            if (lx_clone(ps, lo, hi, f, &cp) < 0)
                return -1;
            lx_concat(ps, &cp, &tail);
            if (lx_loop(ps, &cp, 2) < 0)
                return -1;
            tail = cp;
        }
        lx_concat(ps, &acc, &tail);
    }
    *f = acc;
    return 0;
}

static int lx_postfix(lx_parse* ps, lx_frag* f)
{
    uint32_t lo = (uint32_t)ps->nfa->n;
    int c;

    if (lx_atom(ps, f) < 0)
        return -1;
    c = lx_peek(ps);
    {
        if (c == '*' || c == '+' || c == '?') {
            ps->i++;
            if (lx_loop(ps, f, c == '*' ? 0 : c == '+' ? 1 : 2) < 0)
                return -1;
        } else if (c == '{') {
            uint32_t n1 = 0, n2;
            uint32_t hi = (uint32_t)ps->nfa->n;

            ps->i++;
            if (lx_number(ps, &n1) < 0)
                return -1;
            n2 = n1;
            if (lx_peek(ps) == ',') {
                ps->i++;
                if (lx_peek(ps) == '}')
                    n2 = LX_NONE;
                else if (lx_number(ps, &n2) < 0)
                    return -1;
            }
            if (lx_peek(ps) != '}')
                return lx_fail(ps, "unterminated repeat");
            ps->i++;
            if (lx_repeat(ps, f, lo, hi, n1, n2) < 0)
                return -1;
        } else {
            return 0;
        }
        c = lx_peek(ps);
        if (c == '*' || c == '+' || c == '?' || c == '{')
            return lx_fail(ps, "a repeat cannot be repeated again; group it with (?:...)");
        return 0;
    }
}

static int lx_concat_expr(lx_parse* ps, lx_frag* f)
{
    int first = 1;

    for (;;) {
        int c = lx_peek(ps);
        lx_frag g = { LX_NONE, LX_NONE };

        if (c < 0 || c == '|' || c == ')')
            break;
        if (lx_postfix(ps, first ? f : &g) < 0)
            return -1;
        if (!first)
            lx_concat(ps, f, &g);
        first = 0;
    }
    if (first)
        return lx_mk_eps(ps, f);
    return 0;
}

static int lx_alt_expr(lx_parse* ps, lx_frag* f)
{
    if (lx_concat_expr(ps, f) < 0)
        return -1;
    while (lx_peek(ps) == '|') {
        lx_frag g = { LX_NONE, LX_NONE };

        ps->i++;
        if (lx_concat_expr(ps, &g) < 0)
            return -1;
        if (lx_alt(ps, f, &g) < 0)
            return -1;
    }
    return 0;
}

typedef struct {
    uint32_t* pool;
    size_t pool_n, pool_cap;
    uint32_t* off;
    uint32_t* len;
    uint32_t n, cap;
    uint32_t* ht;
    size_t htcap;
    uint32_t* tab;
    size_t tab_cap;
    uint16_t* acc;
} lx_dfa;

static void lx_dfa_free(lx_dfa* d)
{
    free(d->pool);
    free(d->off);
    free(d->len);
    free(d->ht);
    free(d->tab);
    free(d->acc);
    memset(d, 0, sizeof(*d));
}

static int lx_cmp_u32(const void* a, const void* b)
{
    uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;

    return x < y ? -1 : x > y;
}

static uint32_t lx_hash_kernel(const uint32_t* k, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;

    for (i = 0; i < n; i++)
        h = (h ^ k[i]) * 16777619u;
    return h;
}

static int lx_closure(const lx_nfa* a, uint32_t t, uint32_t* vis, uint32_t stamp, uint32_t* stack, uint32_t** kern, size_t* kn, size_t* kcap)
{
    size_t sp = 0;

    if (t == LX_NONE)
        return 0;
    vis[t] = stamp;
    stack[sp++] = t;
    while (sp) {
        uint32_t s = stack[--sp];
        const lx_nstate* q;

        q = &a->st[s];
        if (q->type == LX_SET || q->type == LX_MATCH) {
            if (*kn == *kcap) {
                size_t nc = *kcap ? *kcap * 2 : 64;
                uint32_t* g = (uint32_t*)realloc(*kern, nc * sizeof(uint32_t));

                if (!g)
                    return -1;
                *kern = g;
                *kcap = nc;
            }
            (*kern)[(*kn)++] = s;
        } else {
            if (q->out1 != LX_NONE && vis[q->out1] != stamp) {
                vis[q->out1] = stamp;
                stack[sp++] = q->out1;
            }
            if (q->type == LX_SPLIT && q->out2 != LX_NONE && vis[q->out2] != stamp) {
                vis[q->out2] = stamp;
                stack[sp++] = q->out2;
            }
        }
    }
    return 0;
}

static uint32_t lx_state_for(lx_dfa* d, const lx_nfa* a, const uint32_t* kern, size_t kn, uint32_t maxstates, int* limit)
{
    uint32_t h = lx_hash_kernel(kern, kn);
    size_t m, k;
    uint32_t id, best = LX_ACC_NONE, i;

    if (d->n * 2 >= d->htcap) {
        size_t nc = d->htcap ? d->htcap * 2 : 1024, j;
        uint32_t* nh = (uint32_t*)malloc(nc * sizeof(uint32_t));

        if (!nh)
            return LX_NONE;
        for (j = 0; j < nc; j++)
            nh[j] = LX_NONE;
        for (j = 1; j <= d->n; j++) {
            size_t q = lx_hash_kernel(d->pool + d->off[j], d->len[j]) & (nc - 1);

            while (nh[q] != LX_NONE)
                q = (q + 1) & (nc - 1);
            nh[q] = (uint32_t)j;
        }
        free(d->ht);
        d->ht = nh;
        d->htcap = nc;
    }
    m = d->htcap - 1;
    for (k = h & m;; k = (k + 1) & m) {
        id = d->ht[k];
        if (id == LX_NONE)
            break;
        if (d->len[id] == kn && memcmp(d->pool + d->off[id], kern, kn * sizeof(uint32_t)) == 0)
            return id;
    }
    if (d->n >= maxstates) {
        *limit = 1;
        return LX_NONE;
    }
    if (d->n + 2 > d->cap) {
        uint32_t nc = d->cap ? d->cap * 2 : 1024;
        uint32_t* o = (uint32_t*)realloc(d->off, (size_t)nc * sizeof(uint32_t));
        uint32_t* l;
        uint16_t* ac;

        if (!o)
            return LX_NONE;
        d->off = o;
        l = (uint32_t*)realloc(d->len, (size_t)nc * sizeof(uint32_t));
        if (!l)
            return LX_NONE;
        d->len = l;
        ac = (uint16_t*)realloc(d->acc, (size_t)nc * sizeof(uint16_t));
        if (!ac)
            return LX_NONE;
        d->acc = ac;
        d->cap = nc;
    }
    if (d->pool_n + kn > d->pool_cap) {
        size_t nc = d->pool_cap ? d->pool_cap * 2 : 4096;
        uint32_t* g;

        while (nc < d->pool_n + kn)
            nc *= 2;
        g = (uint32_t*)realloc(d->pool, nc * sizeof(uint32_t));
        if (!g)
            return LX_NONE;
        d->pool = g;
        d->pool_cap = nc;
    }
    id = ++d->n;
    memcpy(d->pool + d->pool_n, kern, kn * sizeof(uint32_t));
    d->off[id] = (uint32_t)d->pool_n;
    d->len[id] = (uint32_t)kn;
    d->pool_n += kn;
    for (i = 0; i < kn; i++)
        if (a->st[kern[i]].type == LX_MATCH && a->st[kern[i]].arg < best)
            best = a->st[kern[i]].arg;
    d->acc[id] = (uint16_t)best;
    d->ht[k] = id;
    return id;
}

static void lx_classes(const lx_nfa* a, uint8_t* cls, uint32_t* ncls)
{
    uint32_t n = 1, i;
    size_t s;
    int b;

    memset(cls, 0, 256);
    for (s = 0; s < a->nsets; s++) {
        uint32_t map[512];
        uint32_t next = 0;
        uint8_t ncl[256];

        for (i = 0; i < 512; i++)
            map[i] = LX_NONE;
        for (b = 0; b < 256; b++) {
            uint32_t key = (uint32_t)cls[b] * 2 + (uint32_t)lx_set_has(&a->sets[s], (unsigned)b);

            if (map[key] == LX_NONE)
                map[key] = next++;
            ncl[b] = (uint8_t)map[key];
        }
        if (next != n) {
            memcpy(cls, ncl, 256);
            n = next;
        }
    }
    *ncls = n;
}

static int lx_build_dfa(const lx_nfa* a, uint32_t start, lx_t* L, uint32_t maxstates, lx_dfa* d)
{
    uint32_t* vis = (uint32_t*)calloc(a->n + 1, sizeof(uint32_t));
    uint32_t* stack = (uint32_t*)malloc((a->n + 4) * sizeof(uint32_t));
    uint32_t* kern = NULL;
    size_t kn = 0, kcap = 0;
    uint32_t stamp = 0, i, c, ncls, rep[256];
    uint64_t work = 0;
    int rc = 0, limit = 0, b;
    size_t cells;

    if (!vis || !stack) {
        free(vis);
        free(stack);
        return -1;
    }
    lx_classes(a, L->cls, &ncls);
    L->ncls = ncls;
    for (c = 0; c < ncls; c++)
        rep[c] = LX_NONE;
    for (b = 255; b >= 0; b--)
        rep[L->cls[b]] = (uint32_t)b;
    stamp++;
    rc = lx_closure(a, start, vis, stamp, stack, &kern, &kn, &kcap);
    if (rc < 0)
        goto done;
    qsort(kern, kn, sizeof(uint32_t), lx_cmp_u32);
    if (lx_state_for(d, a, kern, kn, maxstates, &limit) == LX_NONE) {
        rc = limit ? -2 : -1;
        goto done;
    }
    for (i = 1; i <= d->n; i++) {
        for (c = 0; c < ncls; c++) {
            size_t j, nk;
            uint32_t to = 0;

            cells = (size_t)(i + 1) * ncls;
            if (cells > LX_MAX_CELLS) {
                rc = -2;
                goto done;
            }
            if (cells > d->tab_cap) {
                size_t nc = d->tab_cap ? d->tab_cap * 2 : 4096;
                uint32_t* g;

                while (nc < cells)
                    nc *= 2;
                g = (uint32_t*)realloc(d->tab, nc * sizeof(uint32_t));
                if (!g) {
                    rc = -1;
                    goto done;
                }
                d->tab = g;
                d->tab_cap = nc;
            }
            stamp++;
            if (stamp == UINT32_MAX) {
                memset(vis, 0, (a->n + 1) * sizeof(uint32_t));
                stamp = 1;
            }
            kn = 0;
            nk = d->len[i];
            work += nk + 1;
            if (work > LX_WORK_CAP) {
                rc = -2;
                goto done;
            }
            for (j = 0; j < nk; j++) {
                const lx_nstate* q = &a->st[d->pool[d->off[i] + j]];

                if (q->type == LX_SET && lx_set_has(&a->sets[q->arg], rep[c])) {
                    rc = lx_closure(a, q->out1, vis, stamp, stack, &kern, &kn, &kcap);
                    if (rc < 0)
                        goto done;
                }
            }
            if (kn) {
                qsort(kern, kn, sizeof(uint32_t), lx_cmp_u32);
                to = lx_state_for(d, a, kern, kn, maxstates, &limit);
                if (to == LX_NONE) {
                    rc = limit ? -2 : -1;
                    goto done;
                }
            }
            d->tab[(size_t)i * ncls + c] = to;
        }
    }
    rc = 0;
done:
    free(vis);
    free(stack);
    free(kern);
    return rc;
}

typedef struct {
    char* name;
    char* pat;
    size_t name_len, pat_len;
    int skip, icase;
} lx_rule;

static void lx_rules_free(lx_rule* r, size_t n)
{
    size_t i;

    if (!r)
        return;
    for (i = 0; i < n; i++) {
        free(r[i].name);
        free(r[i].pat);
    }
    free(r);
}

static int lx_string_prop(JSContext* ctx, JSValueConst obj, const char* key, char** out, size_t* len, size_t max, const char* what)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    const char* s;
    size_t n;

    if (JS_IsException(v))
        return -1;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "Lexer: rule %s must be a string", what);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (n > max) {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "Lexer: rule %s is longer than %u bytes", what, (unsigned)max);
        return -1;
    }
    *out = (char*)malloc(n + 1);
    if (!*out) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(*out, s, n);
    (*out)[n] = 0;
    *len = n;
    JS_FreeCString(ctx, s);
    return 0;
}

static int lx_bool_prop(JSContext* ctx, JSValueConst obj, const char* key, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, key);

    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = 0;
        return 0;
    }
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "Lexer: rule %s must be a boolean", key);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    return 0;
}

static int lx_read_rules(JSContext* ctx, JSValueConst arr, lx_rule** out, size_t* nout)
{
    int64_t len;
    lx_rule* r;
    size_t i;

    if (!JS_IsArray(ctx, arr)) {
        JS_ThrowTypeError(ctx, "Lexer: rules must be an array");
        return -1;
    }
    if (dyn_js_len(ctx, arr, &len))
        return -1;
    if (len < 1 || len > (int64_t)LX_MAX_RULES) {
        JS_ThrowRangeError(ctx, "Lexer: the rule count must be in [1, %u]", LX_MAX_RULES);
        return -1;
    }
    r = (lx_rule*)calloc((size_t)len, sizeof(*r));
    if (!r) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < (size_t)len; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        size_t j;

        if (JS_IsException(e))
            goto fail;
        if (!JS_IsObject(e)) {
            JS_FreeValue(ctx, e);
            JS_ThrowTypeError(ctx, "Lexer: every rule must be an object");
            goto fail;
        }
        if (lx_string_prop(ctx, e, "name", &r[i].name, &r[i].name_len, LX_MAX_NAME, "name") < 0
            || lx_string_prop(ctx, e, "pattern", &r[i].pat, &r[i].pat_len, LX_MAX_PATTERN, "pattern") < 0
            || lx_bool_prop(ctx, e, "skip", &r[i].skip) < 0 || lx_bool_prop(ctx, e, "ignoreCase", &r[i].icase) < 0) {
            JS_FreeValue(ctx, e);
            goto fail;
        }
        JS_FreeValue(ctx, e);
        if (r[i].name_len == 0 || memchr(r[i].name, 0, r[i].name_len)) {
            JS_ThrowRangeError(ctx, "Lexer: a rule name must be 1 to %u bytes without NUL", LX_MAX_NAME);
            goto fail;
        }
        if (r[i].pat_len == 0 || memchr(r[i].pat, 0, r[i].pat_len)) {
            JS_ThrowRangeError(ctx, "Lexer: rule %s: the pattern must be non-empty without NUL", r[i].name);
            goto fail;
        }
        for (j = 0; j < i; j++)
            if (r[j].name_len == r[i].name_len && memcmp(r[j].name, r[i].name, r[i].name_len) == 0) {
                JS_ThrowRangeError(ctx, "Lexer: duplicate rule name %s", r[i].name);
                goto fail;
            }
    }
    *out = r;
    *nout = (size_t)len;
    return 0;
fail:
    lx_rules_free(r, (size_t)len);
    return -1;
}

static int lx_reaches_match(const lx_nfa* a, uint32_t start, uint32_t* vis, uint32_t stamp, uint32_t* stack)
{
    size_t sp = 0;

    vis[start] = stamp;
    stack[sp++] = start;
    while (sp) {
        uint32_t s = stack[--sp];
        const lx_nstate* q = &a->st[s];

        if (q->type == LX_MATCH)
            return 1;
        if (q->type == LX_SET)
            continue;
        if (q->out1 != LX_NONE && vis[q->out1] != stamp) {
            vis[q->out1] = stamp;
            stack[sp++] = q->out1;
        }
        if (q->type == LX_SPLIT && q->out2 != LX_NONE && vis[q->out2] != stamp) {
            vis[q->out2] = stamp;
            stack[sp++] = q->out2;
        }
    }
    return 0;
}

static uint32_t lx_build_nfa(lx_nfa* a, const lx_rule* r, size_t n, const char** msg, size_t* bad_rule, int* oom)
{
    uint32_t start = LX_NONE, i;
    uint32_t* vis = NULL;
    uint32_t* stack = NULL;
    uint32_t* firsts;
    size_t k;

    firsts = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (!firsts) {
        *oom = 1;
        return LX_NONE;
    }
    for (k = 0; k < n; k++) {
        lx_parse ps;
        lx_frag f = { LX_NONE, LX_NONE };
        uint32_t m;

        memset(&ps, 0, sizeof(ps));
        ps.p = (const uint8_t*)r[k].pat;
        ps.n = r[k].pat_len;
        ps.nfa = a;
        ps.icase = r[k].icase;
        if (lx_alt_expr(&ps, &f) < 0 || (ps.i < ps.n && !ps.err)) {
            *msg = ps.err ? ps.err : "unbalanced parenthesis";
            *bad_rule = k;
            if (ps.err && strcmp(ps.err, "out of memory") == 0)
                *oom = 1;
            free(firsts);
            return LX_NONE;
        }
        m = lx_new_state(a, LX_MATCH, LX_NONE, LX_NONE, (uint32_t)k);
        if (m == LX_NONE) {
            *msg = "the rules together are too large";
            *bad_rule = k;
            free(firsts);
            return LX_NONE;
        }
        a->st[f.end].out1 = m;
        firsts[k] = f.start;
    }
    vis = (uint32_t*)calloc(a->n + 1, sizeof(uint32_t));
    stack = (uint32_t*)malloc((a->n + 4) * sizeof(uint32_t));
    if (!vis || !stack) {
        *oom = 1;
        goto out;
    }
    for (k = 0; k < n; k++) {
        if (lx_reaches_match(a, firsts[k], vis, (uint32_t)k + 1, stack)) {
            *msg = "the pattern can match the empty string";
            *bad_rule = k;
            goto out;
        }
    }
    start = firsts[n - 1];
    for (i = (uint32_t)n - 1; i-- > 0;) {
        uint32_t sp = lx_new_state(a, LX_SPLIT, firsts[i], start, 0);

        if (sp == LX_NONE) {
            *msg = "the rules together are too large";
            *bad_rule = i;
            start = LX_NONE;
            goto out;
        }
        start = sp;
    }
out:
    free(vis);
    free(stack);
    free(firsts);
    return start;
}

static int lx_finish(lx_t* L, lx_dfa* d, lx_rule* r, size_t nr)
{
    uint32_t n = d->n, i, c, nacc = 0, next_plain, next_acc;
    uint32_t* perm = (uint32_t*)calloc((size_t)n + 2, sizeof(uint32_t));
    size_t total = 0, k;

    if (!perm || n == 0) {
        free(perm);
        return -1;
    }
    for (i = 1; i <= n; i++)
        if (d->acc[i] != LX_ACC_NONE)
            nacc++;
    next_plain = 1;
    next_acc = n - nacc + 1;
    perm[0] = 0;
    for (i = 1; i <= n; i++)
        perm[i] = d->acc[i] != LX_ACC_NONE ? next_acc++ : next_plain++;
    L->nstates = n + 1;
    L->first_acc = n - nacc + 1;
    L->start = perm[1];
    L->acc = (uint16_t*)malloc((size_t)L->nstates * sizeof(uint16_t));
    if (!L->acc) {
        free(perm);
        return -1;
    }
    L->acc[0] = LX_ACC_NONE;
    for (i = 1; i <= n; i++)
        L->acc[perm[i]] = d->acc[i];
    if (L->nstates <= 65535) {
        L->tab16 = (uint16_t*)calloc(dyn_sat_mul(L->nstates, L->ncls), sizeof(uint16_t));
        if (!L->tab16) {
            free(perm);
            return -1;
        }
        for (i = 1; i <= n; i++)
            for (c = 0; c < L->ncls; c++)
                L->tab16[(size_t)perm[i] * L->ncls + c] = (uint16_t)perm[d->tab[(size_t)i * L->ncls + c]];
    } else {
        L->tab32 = (uint32_t*)calloc(dyn_sat_mul(L->nstates, L->ncls), sizeof(uint32_t));
        if (!L->tab32) {
            free(perm);
            return -1;
        }
        for (i = 1; i <= n; i++)
            for (c = 0; c < L->ncls; c++)
                L->tab32[(size_t)perm[i] * L->ncls + c] = perm[d->tab[(size_t)i * L->ncls + c]];
    }
    free(perm);
    if (L->tab16 && L->nstates <= LX_WIDE_STATES) {
        size_t row;

        L->tabw = (uint16_t*)malloc((size_t)L->nstates * 256 * sizeof(uint16_t));
        if (!L->tabw)
            return -1;
        for (i = 0; i < L->nstates; i++)
            for (row = 0; row < 256; row++)
                L->tabw[(size_t)i * 256 + row] = L->tab16[(size_t)i * L->ncls + L->cls[row]];
        free(L->tab16);
        L->tab16 = NULL;
    }
    L->nrules = (uint32_t)nr;
    L->skip = (uint8_t*)calloc(nr, 1);
    L->name_off = (uint32_t*)malloc((nr + 1) * sizeof(uint32_t));
    if (!L->skip || !L->name_off)
        return -1;
    for (k = 0; k < nr; k++)
        total += r[k].name_len;
    L->names = (char*)malloc(total + 1);
    if (!L->names)
        return -1;
    total = 0;
    for (k = 0; k < nr; k++) {
        L->skip[k] = (uint8_t)(r[k].skip != 0);
        L->name_off[k] = (uint32_t)total;
        memcpy(L->names + total, r[k].name, r[k].name_len);
        total += r[k].name_len;
    }
    L->name_off[nr] = (uint32_t)total;
    return 0;
}

static JSValue lx_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const okeys[] = { "maxStates" };
    lx_rule* rules = NULL;
    size_t nr = 0, bad = 0;
    lx_nfa nfa;
    lx_dfa dfa;
    lx_t* L = NULL;
    uint32_t start, maxstates = LX_DEF_STATES;
    const char* msg = NULL;
    int oom = 0, rc;
    JSValue ret = JS_EXCEPTION;

    memset(&nfa, 0, sizeof(nfa));
    memset(&dfa, 0, sizeof(dfa));
    if (argc < 1 || argc > 2)
        return JS_ThrowTypeError(ctx, "Lexer: expected (rules[, options])");
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        JSValue v;
        double d;

        if (!JS_IsObject(argv[1]))
            return JS_ThrowTypeError(ctx, "Lexer: options must be an object");
        if (dyn_opts_strict(ctx, argv[1], okeys, 1) < 0)
            return JS_EXCEPTION;
        v = JS_GetPropertyStr(ctx, argv[1], "maxStates");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            if (JS_ToFloat64(ctx, &d, v)) {
                JS_FreeValue(ctx, v);
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, v);
            if (!(d >= 1 && d <= (double)LX_MAX_STATES) || d != (double)(uint32_t)d)
                return JS_ThrowRangeError(ctx, "Lexer: maxStates must be an integer in [1, %u]", LX_MAX_STATES);
            maxstates = (uint32_t)d;
        }
    }
    if (lx_read_rules(ctx, argv[0], &rules, &nr) < 0)
        return JS_EXCEPTION;
    start = lx_build_nfa(&nfa, rules, nr, &msg, &bad, &oom);
    if (start == LX_NONE) {
        if (oom)
            JS_ThrowOutOfMemory(ctx);
        else
            JS_ThrowRangeError(ctx, "Lexer: rule %s: %s", rules[bad].name, msg ? msg : "bad pattern");
        goto done;
    }
    L = (lx_t*)calloc(1, sizeof(*L));
    if (!L) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    rc = lx_build_dfa(&nfa, start, L, maxstates, &dfa);
    if (rc == -2) {
        JS_ThrowRangeError(ctx, "Lexer: the rules need more than %u states (or too large a table); raise maxStates or simplify them", maxstates);
        goto done;
    }
    if (rc < 0 || lx_finish(L, &dfa, rules, nr) < 0) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    ret = dyn_plain_wrap(ctx, new_target, lx_class_id, L, lx_free);
    if (!JS_IsException(ret))
        L = NULL;
done:
    lx_free(L);
    lx_dfa_free(&dfa);
    lx_nfa_free(&nfa);
    lx_rules_free(rules, nr);
    return ret;
}

typedef dlp_tokens lx_out;

static inline int lx_push(lx_out* o, uint16_t kind, size_t s, size_t e)
{
    if (__builtin_expect(o->n == o->cap, 0)) {
        size_t nc = o->cap ? o->cap * 2 : 1024;
        uint16_t* k = (uint16_t*)realloc(o->kind, nc * sizeof(uint16_t));
        uint32_t* a;
        uint32_t* b;

        if (!k)
            return -1;
        o->kind = k;
        a = (uint32_t*)realloc(o->start, nc * sizeof(uint32_t));
        if (!a)
            return -1;
        o->start = a;
        b = (uint32_t*)realloc(o->end, nc * sizeof(uint32_t));
        if (!b)
            return -1;
        o->end = b;
        o->cap = nc;
    }
    o->kind[o->n] = kind;
    o->start[o->n] = (uint32_t)s;
    o->end[o->n] = (uint32_t)e;
    o->n++;
    return 0;
}

#define LX_MATCH_FN(NAME, T, TAB) \
    static size_t NAME(const lx_t* L, const uint8_t* in, size_t i, size_t n, uint16_t* rule) \
    { \
        const T* tab = L->TAB; \
        const uint8_t* cls = L->cls; \
        const uint16_t* acc = L->acc; \
        const uint32_t ncls = L->ncls, fa = L->first_acc; \
        size_t j = i, last = 0; \
        uint32_t st = L->start; \
        while (j < n) { \
            st = tab[(size_t)st * ncls + cls[in[j]]]; \
            if (!st) \
                break; \
            j++; \
            if (st >= fa) { \
                last = j; \
                *rule = acc[st]; \
            } \
        } \
        return last; \
    }

static size_t lx_match_wide(const lx_t* L, const uint8_t* in, size_t i, size_t n, uint16_t* rule)
{
    const uint16_t* tab = L->tabw;
    const uint16_t* acc = L->acc;
    const uint32_t fa = L->first_acc;
    size_t j = i, last = 0;
    uint32_t st = L->start;

    while (j < n) {
        st = tab[((size_t)st << 8) | in[j]];
        if (!st)
            break;
        j++;
        if (st >= fa) {
            last = j;
            *rule = acc[st];
        }
    }
    return last;
}

LX_MATCH_FN(lx_match16, uint16_t, tab16)
LX_MATCH_FN(lx_match32, uint32_t, tab32)

static int lx_run(const lx_t* L, const uint8_t* in, size_t n, int strict, lx_out* o, size_t* bad)
{
    size_t i = 0, err_at = 0;
    int in_err = 0;

    while (i < n) {
        uint16_t rule = LX_ACC_NONE;
        size_t e = L->tabw ? lx_match_wide(L, in, i, n, &rule) : L->tab16 ? lx_match16(L, in, i, n, &rule) : lx_match32(L, in, i, n, &rule);

        if (!e) {
            if (strict) {
                *bad = i;
                return -2;
            }
            if (!in_err) {
                in_err = 1;
                err_at = i;
            }
            i++;
            continue;
        }
        if (in_err) {
            if (lx_push(o, LX_ERROR, err_at, i) < 0)
                return -1;
            o->errors++;
            in_err = 0;
        }
        if (!L->skip[rule] && lx_push(o, rule, i, e) < 0)
            return -1;
        i = e;
    }
    if (in_err) {
        if (lx_push(o, LX_ERROR, err_at, n) < 0)
            return -1;
        o->errors++;
    }
    return 0;
}

int dlp_annotate(JSContext* ctx, JSValueConst err, const char* key, JSValue val)
{
    return JS_SetPropertyStr(ctx, err, key, val) < 0 ? -1 : 0;
}

static lx_t* lx_this(JSContext* ctx, JSValueConst v)
{
    return (lx_t*)dyn_plain_get(ctx, v, lx_class_id);
}

static JSValue lx_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    lx_t* L = lx_this(ctx, this_val);
    uint32_t i;
    JSValue arr;

    if (!L)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewUint32(ctx, L->nstates);
    case 1:
        return JS_NewUint32(ctx, L->ncls);
    case 2:
        return JS_NewUint32(ctx, L->nrules);
    default:
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        for (i = 0; i < L->nrules; i++) {
            JSValue s = JS_NewStringLen(ctx, L->names + L->name_off[i], L->name_off[i + 1] - L->name_off[i]);

            if (JS_IsException(s) || JS_SetPropertyUint32(ctx, arr, i, s) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        return arr;
    }
}

int dlp_input_bytes(JSContext* ctx, JSValueConst v, const char* fn, const uint8_t** p, size_t* n, const char** cstr)
{
    JSValue buf;
    size_t off, len, ab;
    uint8_t* base;

    *cstr = NULL;
    if (JS_IsString(v)) {
        *cstr = JS_ToCStringLen(ctx, n, v);
        if (!*cstr)
            return -1;
        *p = (const uint8_t*)*cstr;
        return 0;
    }
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_BUFFER) {
        if (JS_IsSharedArrayBuffer(v)) {
            JS_ThrowTypeError(ctx, "%s: SharedArrayBuffer is not supported", fn);
            return -1;
        }
        base = JS_GetArrayBuffer(ctx, &ab, v);
        if (!base && ab == 0 && !JS_HasException(ctx) && JS_IsArrayBufferDetached(v)) {
            JS_ThrowTypeError(ctx, "%s: input is detached", fn);
            return -1;
        }
        if (base || (ab == 0 && !JS_HasException(ctx))) {
            static const uint8_t none[1] = { 0 };

            *p = base ? base : none;
            *n = ab;
            return 0;
        }
        if (JS_HasUncatchableException(ctx))
            return -1;
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW) {
        double doff = 0.0, dlen = 0.0;
        int vtype = 0;
        if (JS_GetViewInfo(ctx, v, &buf, &doff, &dlen, &vtype) > 0) {
            if (JS_IsSharedArrayBuffer(buf)) {
                JS_FreeValue(ctx, buf);
                JS_ThrowTypeError(ctx, "%s: SharedArrayBuffer is not supported", fn);
                return -1;
            }
            if (JS_IsArrayBufferDetached(buf)) {
                JS_FreeValue(ctx, buf);
                JS_ThrowTypeError(ctx, "%s: input is detached", fn);
                return -1;
            }
            base = JS_GetArrayBuffer(ctx, &ab, buf);
            JS_FreeValue(ctx, buf);
            off = (size_t)doff;
            len = (size_t)dlen;
            if ((!base && len > 0) || off > ab || len > ab - off) {
                JS_ThrowRangeError(ctx, "%s: input is out of bounds", fn);
                return -1;
            }
            static const uint8_t none[1] = { 0 };
            *p = (base && len > 0) ? (base + off) : none;
            *n = len;
            return 0;
        }
    }
    JS_ThrowTypeError(ctx, "%s: input must be a string, an ArrayBuffer or an ArrayBufferView", fn);
    return -1;
}

static void lx_ab_free(JSRuntime* rt, void* opaque, void* ptr)
{
    (void)rt;
    (void)opaque;
    free(ptr);
}

// On success the ArrayBuffer owns *data; on failure the caller still does.
static JSValue lx_column(JSContext* ctx, void** data, size_t count, size_t esz, JSTypedArrayEnum type)
{
    static const uint8_t empty[1] = { 0 };
    JSValue buf, args[3], out;
    void* p;

    if (count == 0)
        return dlp_typed_copy(ctx, empty, 0, esz, type);
    p = realloc(*data, dyn_sat_mul(count, esz));
    if (p)
        *data = p;
    buf = JS_NewArrayBuffer(ctx, (uint8_t*)*data, count * esz, lx_ab_free, NULL, 0);
    if (JS_IsException(buf))
        return buf;
    *data = NULL;
    args[0] = buf;
    args[1] = JS_NewInt32(ctx, 0);
    args[2] = JS_NewInt64(ctx, (int64_t)count);
    out = JS_NewTypedArray(ctx, 3, args, type);
    JS_FreeValue(ctx, buf);
    return out;
}

JSValue dlp_tokens_to_js(JSContext* ctx, dlp_tokens* o)
{
    JSValue res, k, s, e;

    k = lx_column(ctx, (void**)&o->kind, o->n, 2, JS_TYPED_ARRAY_UINT16);
    if (JS_IsException(k))
        return k;
    s = lx_column(ctx, (void**)&o->start, o->n, 4, JS_TYPED_ARRAY_UINT32);
    if (JS_IsException(s)) {
        JS_FreeValue(ctx, k);
        return s;
    }
    e = lx_column(ctx, (void**)&o->end, o->n, 4, JS_TYPED_ARRAY_UINT32);
    if (JS_IsException(e)) {
        JS_FreeValue(ctx, k);
        JS_FreeValue(ctx, s);
        return e;
    }
    res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, k);
        JS_FreeValue(ctx, s);
        JS_FreeValue(ctx, e);
        return res;
    }
    if (JS_SetPropertyStr(ctx, res, "count", JS_NewUint32(ctx, (uint32_t)o->n)) < 0) {
        JS_FreeValue(ctx, k);
        JS_FreeValue(ctx, s);
        JS_FreeValue(ctx, e);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_SetPropertyStr(ctx, res, "kinds", k) < 0) {
        JS_FreeValue(ctx, s);
        JS_FreeValue(ctx, e);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_SetPropertyStr(ctx, res, "starts", s) < 0) {
        JS_FreeValue(ctx, e);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_SetPropertyStr(ctx, res, "ends", e) < 0
        || JS_SetPropertyStr(ctx, res, "errors", JS_NewUint32(ctx, (uint32_t)o->errors)) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static JSValue lx_tokenize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const okeys[] = { "strict" };
    lx_t* L = lx_this(ctx, this_val);
    const uint8_t* in = NULL;
    size_t n = 0, bad = 0;
    const char* cstr = NULL;
    int strict = 0, rc;
    lx_out o;
    JSValue res = JS_EXCEPTION;

    if (!L)
        return JS_EXCEPTION;
    if (argc < 1 || argc > 2)
        return JS_ThrowTypeError(ctx, "Lexer.tokenize: expected (input[, options])");
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        JSValue v;

        if (!JS_IsObject(argv[1]))
            return JS_ThrowTypeError(ctx, "Lexer.tokenize: options must be an object");
        if (dyn_opts_strict(ctx, argv[1], okeys, 1) < 0)
            return JS_EXCEPTION;
        v = JS_GetPropertyStr(ctx, argv[1], "strict");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v) && !JS_IsBool(v)) {
            JS_FreeValue(ctx, v);
            return JS_ThrowTypeError(ctx, "Lexer.tokenize: strict must be a boolean");
        }
        strict = JS_ToBool(ctx, v);
        JS_FreeValue(ctx, v);
    }
    if (dlp_input_bytes(ctx, argv[0], "Lexer.tokenize", &in, &n, &cstr) < 0)
        return JS_EXCEPTION;
    if (n > 0xfffffffeu) {
        JS_FreeCString(ctx, cstr);
        return JS_ThrowRangeError(ctx, "Lexer.tokenize: input is longer than 2^32 - 2 bytes");
    }
    memset(&o, 0, sizeof(o));
    rc = lx_run(L, in, n, strict, &o, &bad);
    JS_FreeCString(ctx, cstr);
    if (rc == -2) {
        JSValue ex;

        JS_ThrowSyntaxError(ctx, "Lexer: no rule matches at byte %u", (unsigned)bad);
        ex = JS_GetException(ctx);
        if (dlp_annotate(ctx, ex, "offset", JS_NewUint32(ctx, (uint32_t)bad)) < 0) {
            JS_FreeValue(ctx, ex);
            goto done;
        }
        JS_Throw(ctx, ex);
        goto done;
    }
    if (rc < 0) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    res = dlp_tokens_to_js(ctx, &o);
done:
    free(o.kind);
    free(o.start);
    free(o.end);
    return res;
}

static const JSCFunctionListEntry lx_proto[] = {
    JS_CGETSET_MAGIC_DEF("stateCount", lx_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("classCount", lx_get, NULL, 1),
    JS_CGETSET_MAGIC_DEF("ruleCount", lx_get, NULL, 2),
    JS_CGETSET_MAGIC_DEF("names", lx_get, NULL, 3),
    JS_CFUNC_DEF("tokenize", 1, lx_tokenize),
};

int dlp_lexer_register(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto, ctor;

    if (dyn_register_plain_class(ctx, m, &lx_class_id, &lx_cdef, lx_proto, (int)countof(lx_proto), lx_ctor, "Lexer") < 0)
        return -1;
    proto = JS_GetClassProto(ctx, lx_class_id);
    if (!JS_IsObject(proto)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    if (JS_IsException(ctor))
        return -1;
    if (JS_DefinePropertyValueStr(ctx, ctor, "ERROR", JS_NewUint32(ctx, LX_ERROR), JS_PROP_ENUMERABLE) < 0) {
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_FreeValue(ctx, ctor);
    return 0;
}

dlp_lexer* dlp_lexer_get(JSContext* ctx, JSValueConst v)
{
    return lx_this(ctx, v);
}

uint32_t dlp_lexer_rules(const dlp_lexer* L)
{
    return L->nrules;
}

const char* dlp_lexer_name(const dlp_lexer* L, uint32_t i, size_t* len)
{
    *len = L->name_off[i + 1] - L->name_off[i];
    return L->names + L->name_off[i];
}

int dlp_lexer_run(const dlp_lexer* L, const uint8_t* in, size_t n, dlp_tokens* out)
{
    size_t bad = 0;

    return lx_run(L, in, n, 0, out, &bad) == 0 ? 0 : -1;
}

#endif
