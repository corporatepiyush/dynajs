#include "textk-int.h"
#include "../unicode-width/unicode-width.h"

struct dyn_tk_pre {
    uint32_t* u;
    size_t nu;
    uint8_t* norm;
    size_t nn;
    uint8_t root_has[128];
};

static inline size_t pre_offset(uint32_t u)
{
    return ((size_t)u >> 10) << ((u & 0x200u) >> 6);
}

dyn_tk_pre_t* dyn_tk_pre_new(const uint8_t* blob, size_t n, int* err)
{
    dyn_tk_pre_t* p;
    uint32_t tsize;
    size_t units, i, bad;
    int rc = DYN_TK_E_FORMAT;
    if (n < 4)
        goto fail0;
    tsize = (uint32_t)blob[0] | ((uint32_t)blob[1] << 8) | ((uint32_t)blob[2] << 16) | ((uint32_t)blob[3] << 24);
    units = tsize / 4;
    if (units > (n - 4) / 4)
        goto fail0;
    if (!dyn_tk_utf8_valid(blob + 4 + units * 4, n - 4 - units * 4, &bad))
        goto fail0;
    p = dyn_tk_malloc(sizeof *p);
    if (!p) {
        rc = DYN_TK_E_NOMEM;
        goto fail0;
    }
    memset(p, 0, sizeof *p);
    p->nu = units;
    p->nn = n - 4 - units * 4;
    p->u = dyn_tk_malloc((units + 1) * 4);
    p->norm = dyn_tk_malloc(p->nn + 1);
    if (!p->u || !p->norm) {
        rc = DYN_TK_E_NOMEM;
        dyn_tk_pre_free(p);
        goto fail0;
    }
    for (i = 0; i < units; i++) {
        const uint8_t* q = blob + 4 + i * 4;
        p->u[i] = (uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24);
    }
    memcpy(p->norm, blob + 4 + units * 4, p->nn);
    if (units) {
        size_t base = pre_offset(p->u[0]);
        for (i = 0; i < 128; i++) {
            size_t node = base ^ i;
            p->root_has[i] = i != 0 && node < units && (p->u[node] & 0x800000FFu) == i;
        }
    }
    if (err)
        *err = 0;
    return p;
fail0:
    if (err)
        *err = rc;
    return NULL;
}

void dyn_tk_pre_free(dyn_tk_pre_t* p)
{
    if (!p)
        return;
    dyn_tk_free(p->u);
    dyn_tk_free(p->norm);
    dyn_tk_free(p);
}

int dyn_tk_pre_transform(const dyn_tk_pre_t* p, const uint8_t* s, size_t n, const uint8_t** r, size_t* rn)
{
    size_t node = 0, i, idx, e;
    uint32_t unit;
    if (p->nu == 0)
        return 0;
    unit = p->u[0];
    node ^= pre_offset(unit);
    for (i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c == 0)
            return 0;
        node ^= c;
        if (node >= p->nu)
            return 0;
        unit = p->u[node];
        if ((unit & 0x800000FFu) != c)
            return 0;
        node ^= pre_offset(unit);
        if ((unit >> 8) & 1u) {
            if (node >= p->nu)
                return 0;
            idx = p->u[node] & 0x7FFFFFFFu;
            if (idx > p->nn || (idx < p->nn && (p->norm[idx] & 0xC0u) == 0x80u))
                return 0;
            for (e = idx; e < p->nn && p->norm[e] != 0; e++)
                ;
            *r = p->norm + idx;
            *rn = e - idx;
            return 1;
        }
    }
    return 0;
}

typedef struct {
    uint32_t* cp;
    int32_t* ch;
    size_t n;
    size_t cap;
} pre_tr_t;

static int pre_push(pre_tr_t* t, uint32_t cp, int32_t ch)
{
    if (t->n == t->cap) {
        size_t nc = t->cap ? t->cap * 2 : 64;
        uint32_t* a = dyn_tk_realloc(t->cp, nc * 4);
        int32_t* b;
        if (!a)
            return DYN_TK_E_NOMEM;
        t->cp = a;
        b = dyn_tk_realloc(t->ch, nc * 4);
        if (!b)
            return DYN_TK_E_NOMEM;
        t->ch = b;
        t->cap = nc;
    }
    t->cp[t->n] = cp;
    t->ch[t->n] = ch;
    t->n++;
    return 0;
}

static size_t pre_chars(const uint8_t* s, size_t n)
{
    size_t i, c = 0;
    for (i = 0; i < n; i++)
        c += (s[i] & 0xC0u) != 0x80u;
    return c;
}

static int pre_replace(pre_tr_t* t, const uint8_t* old, size_t on, const uint8_t* neu, size_t nn)
{
    int64_t diff = (int64_t)pre_chars(neu, nn) - (int64_t)pre_chars(old, on);
    size_t i = 0, k, start;
    int rc;
    start = t->n;
    while (i < nn) {
        uint32_t c = dyn_tk_utf8_next(neu, nn, &i);
        if ((rc = pre_push(t, c, 0)) != 0)
            return rc;
    }
    if (diff > 0) {
        for (k = 0; k < (size_t)diff && k < t->n - start; k++)
            t->ch[t->n - 1 - k] = 1;
    } else if (diff < 0 && t->n > 0) {
        t->ch[t->n - 1] += (int32_t)diff;
    }
    return 0;
}

int dyn_tk_pre_normalize(const dyn_tk_pre_t* p, const uint8_t* s, size_t n, int want_align, dyn_tk_nstr_t* out)
{
    static const uw_opts graphemes = { 1, 0, 0, NULL, NULL };
    pre_tr_t t;
    size_t pos = 0;
    int modified = 0, rc = 0;
    memset(&t, 0, sizeof t);
    while (pos < n) {
        size_t e, i;
        uint32_t width;
        const uint8_t* r;
        size_t rn;
        if (s[pos] < 0x80u && (pos + 1 == n || (s[pos + 1] < 0x80u && !(s[pos] == '\r' && s[pos + 1] == '\n'))) && !p->root_has[s[pos]]) {
            if ((rc = pre_push(&t, s[pos], 0)) != 0)
                goto done;
            pos++;
            continue;
        }
        e = uw_next(&graphemes, s, n, pos, &width);
        if (e - pos < 6 && dyn_tk_pre_transform(p, s + pos, e - pos, &r, &rn)) {
            modified = 1;
            if ((rc = pre_replace(&t, s + pos, e - pos, r, rn)) != 0)
                goto done;
            pos = e;
            continue;
        }
        i = pos;
        while (i < e) {
            size_t at = i;
            uint32_t c = dyn_tk_utf8_next(s, e, &i);
            if (dyn_tk_pre_transform(p, s + at, i - at, &r, &rn)) {
                modified = 1;
                if ((rc = pre_replace(&t, s + at, i - at, r, rn)) != 0)
                    goto done;
            } else if ((rc = pre_push(&t, c, 0)) != 0) {
                goto done;
            }
        }
        pos = e;
    }
    if (!modified) {
        rc = 1;
        goto done;
    }
    rc = tk_nz_transform(s, n, t.cp, t.ch, t.n, want_align, out);
done:
    dyn_tk_free(t.cp);
    dyn_tk_free(t.ch);
    return rc;
}
