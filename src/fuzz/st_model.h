#ifndef DYN_ST_MODEL_H
#define DYN_ST_MODEL_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct mj_val {
    int kind;
    char* s;
    size_t sl;
    uint64_t num;
    struct mj_val** v;
    char** k;
    size_t* kl;
    size_t n, cap;
} mj_t;

enum { MJ_OBJ = 1, MJ_ARR, MJ_STR, MJ_NUM };

typedef struct {
    const uint8_t *p, *e;
    int depth;
} mj_p_t;

static void mj_free(mj_t* x)
{
    size_t i;
    if (!x)
        return;
    for (i = 0; i < x->n; i++) {
        mj_free(x->v[i]);
        if (x->k)
            free(x->k[i]);
    }
    free(x->v);
    free(x->k);
    free(x->kl);
    free(x->s);
    free(x);
}

static int mj_ws(mj_p_t* p)
{
    while (p->p < p->e && (*p->p == ' ' || *p->p == '\t' || *p->p == '\n' || *p->p == '\r'))
        p->p++;
    return p->p < p->e;
}

static int mj_u8_ok(const uint8_t* s, const uint8_t* e, size_t* n)
{
    uint32_t c = s[0], cp;
    size_t k;
    if (c < 0x80) {
        *n = 1;
        return 1;
    }
    k = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    if (c < 0xC2 || c > 0xF4 || (size_t)(e - s) < k)
        return 0;
    cp = c & (0xFFu >> (k + 1));
    {
        size_t i;
        for (i = 1; i < k; i++) {
            if ((s[i] & 0xC0) != 0x80)
                return 0;
            cp = cp << 6 | (s[i] & 0x3F);
        }
    }
    if ((k == 3 && cp < 0x800) || (k == 4 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000))
        return 0;
    *n = k;
    return 1;
}

static int mj_hex(const uint8_t* s, uint32_t* v)
{
    int i;
    *v = 0;
    for (i = 0; i < 4; i++) {
        int c = s[i], d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            return 0;
        *v = *v * 16 + (uint32_t)d;
    }
    return 1;
}

static int mj_str(mj_p_t* p, char** out, size_t* outl)
{
    size_t cap = (size_t)(p->e - p->p) + 8, n = 0;
    char* b = (char*)malloc(cap);
    if (!b)
        return 0;
    if (p->p >= p->e || *p->p != '"')
        goto bad;
    p->p++;
    for (;;) {
        uint32_t cp;
        if (p->p >= p->e)
            goto bad;
        if (*p->p == '"') {
            p->p++;
            break;
        }
        if (*p->p < 0x20)
            goto bad;
        if (*p->p != '\\') {
            size_t k;
            if (!mj_u8_ok(p->p, p->e, &k))
                goto bad;
            memcpy(b + n, p->p, k);
            n += k;
            p->p += k;
            continue;
        }
        p->p++;
        if (p->p >= p->e)
            goto bad;
        switch (*p->p) {
        case '"': cp = '"'; break;
        case '\\': cp = '\\'; break;
        case '/': cp = '/'; break;
        case 'b': cp = 8; break;
        case 'f': cp = 12; break;
        case 'n': cp = 10; break;
        case 'r': cp = 13; break;
        case 't': cp = 9; break;
        case 'u': {
            uint32_t lo;
            if (p->e - p->p < 5 || !mj_hex(p->p + 1, &cp))
                goto bad;
            p->p += 4;
            if (cp >= 0xD800 && cp < 0xDC00) {
                if (p->e - p->p < 7 || p->p[1] != '\\' || p->p[2] != 'u' || !mj_hex(p->p + 3, &lo) || lo < 0xDC00 || lo > 0xDFFF)
                    goto bad;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                p->p += 6;
            } else if (cp >= 0xDC00 && cp < 0xE000) {
                goto bad;
            }
            break;
        }
        default:
            goto bad;
        }
        p->p++;
        if (cp == 0)
            goto bad;
        if (cp < 0x80)
            b[n++] = (char)cp;
        else if (cp < 0x800) {
            b[n++] = (char)(0xC0 | cp >> 6);
            b[n++] = (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            b[n++] = (char)(0xE0 | cp >> 12);
            b[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            b[n++] = (char)(0x80 | (cp & 0x3F));
        } else {
            b[n++] = (char)(0xF0 | cp >> 18);
            b[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            b[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            b[n++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    *out = b;
    *outl = n;
    return 1;
bad:
    free(b);
    return 0;
}

static mj_t* mj_val(mj_p_t* p);

static int mj_push(mj_t* o, mj_t* v, char* k, size_t kl)
{
    if (o->n == o->cap) {
        size_t nc = o->cap ? o->cap * 2 : 4;
        o->v = (mj_t**)realloc(o->v, nc * sizeof *o->v);
        o->k = (char**)realloc(o->k, nc * sizeof *o->k);
        o->kl = (size_t*)realloc(o->kl, nc * sizeof *o->kl);
        if (!o->v || !o->k || !o->kl)
            abort();
        o->cap = nc;
    }
    o->v[o->n] = v;
    o->k[o->n] = k;
    o->kl[o->n] = kl;
    o->n++;
    return 1;
}

static mj_t* mj_val(mj_p_t* p)
{
    mj_t* x = (mj_t*)calloc(1, sizeof *x);
    if (!x)
        abort();
    if (!mj_ws(p) || p->depth > 8)
        goto bad;
    if (*p->p == '"') {
        x->kind = MJ_STR;
        if (!mj_str(p, &x->s, &x->sl))
            goto bad;
        return x;
    }
    if (*p->p >= '0' && *p->p <= '9') {
        uint64_t v = 0;
        int lead = *p->p == '0';
        size_t nd = 0;
        x->kind = MJ_NUM;
        while (p->p < p->e && *p->p >= '0' && *p->p <= '9') {
            uint64_t d = (uint64_t)(*p->p - '0');
            if (v > (UINT64_MAX >> 1) / 10 || v * 10 + d > (UINT64_MAX >> 1))
                goto bad;
            v = v * 10 + d;
            p->p++;
            nd++;
        }
        if ((lead && nd > 1) || (p->p < p->e && (*p->p == '.' || *p->p == 'e' || *p->p == 'E')))
            goto bad;
        x->num = v;
        return x;
    }
    if (*p->p == '[' || *p->p == '{') {
        int obj = *p->p == '{';
        x->kind = obj ? MJ_OBJ : MJ_ARR;
        p->p++;
        p->depth++;
        if (!mj_ws(p))
            goto bad;
        if (*p->p == (obj ? '}' : ']')) {
            p->p++;
            p->depth--;
            return x;
        }
        for (;;) {
            char* k = NULL;
            size_t kl = 0;
            mj_t* v;
            if (obj) {
                if (!mj_ws(p) || !mj_str(p, &k, &kl))
                    goto bad;
                if (!mj_ws(p) || *p->p != ':')
                    goto bad_k;
                p->p++;
            }
            v = mj_val(p);
            if (!v)
                goto bad_k;
            mj_push(x, v, k, kl);
            if (!mj_ws(p))
                goto bad;
            if (*p->p == ',') {
                p->p++;
                continue;
            }
            if (*p->p == (obj ? '}' : ']')) {
                p->p++;
                p->depth--;
                return x;
            }
            goto bad;
        bad_k:
            free(k);
            goto bad;
        }
    }
bad:
    mj_free(x);
    return NULL;
}

typedef struct {
    char* name;
    size_t nl;
    int dtype, ndim;
    uint64_t shape[16], b, e;
} stm_tensor_t;

typedef struct {
    int ok;
    stm_tensor_t* t;
    size_t n, nmeta;
    uint64_t data_len;
} stm_t;

static const struct {
    const char* n;
    int c;
    size_t z;
} stm_dt[] = { { "BOOL", 1, 1 }, { "U8", 2, 1 }, { "I8", 3, 1 }, { "F8_E5M2", 4, 1 }, { "F8_E4M3", 5, 1 }, { "I16", 6, 2 }, { "U16", 7, 2 }, { "F16", 8, 2 }, { "BF16", 9, 2 }, { "I32", 10, 4 }, { "U32", 11, 4 }, { "F32", 12, 4 }, { "F64", 13, 8 }, { "I64", 14, 8 }, { "U64", 15, 8 } };

static void stm_free(stm_t* m)
{
    size_t i;
    for (i = 0; i < m->n; i++)
        free(m->t[i].name);
    free(m->t);
    memset(m, 0, sizeof *m);
}

static int stm_cmp(const void* a, const void* b)
{
    const stm_tensor_t *x = (const stm_tensor_t*)a, *y = (const stm_tensor_t*)b;
    if (x->b != y->b)
        return x->b < y->b ? -1 : 1;
    if (x->e != y->e)
        return x->e < y->e ? -1 : 1;
    return 0;
}

static void stm_parse(const uint8_t* buf, size_t len, stm_t* m)
{
    uint64_t hl = 0, cur = 0;
    size_t i, j;
    mj_p_t p;
    mj_t* root;
    memset(m, 0, sizeof *m);
    if (len < 8)
        return;
    for (i = 0; i < 8; i++)
        hl |= (uint64_t)buf[i] << (8 * i);
    if (hl == 0 || hl > 100000000u || hl > len - 8 || buf[8] != '{')
        return;
    p.p = buf + 8;
    p.e = buf + 8 + hl;
    p.depth = 0;
    root = mj_val(&p);
    if (!root || root->kind != MJ_OBJ)
        goto done_bad;
    while (p.p < p.e && *p.p == ' ')
        p.p++;
    if (p.p != p.e)
        goto done_bad;
    m->t = (stm_tensor_t*)calloc(root->n + 1, sizeof *m->t);
    if (!m->t)
        abort();
    for (i = 0; i < root->n; i++) {
        mj_t* o = root->v[i];
        stm_tensor_t* t = &m->t[m->n];
        int seen = 0;
        if (root->kl[i] == 12 && !memcmp(root->k[i], "__metadata__", 12)) {
            if (m->nmeta)
                goto done_bad;
            if (o->kind != MJ_OBJ)
                goto done_bad;
            for (j = 0; j < o->n; j++)
                if (o->v[j]->kind != MJ_STR)
                    goto done_bad;
            m->nmeta = o->n + 1;
            continue;
        }
        if (root->kl[i] > 4096 || o->kind != MJ_OBJ)
            goto done_bad;
        for (j = 0; j < o->n; j++) {
            mj_t* v = o->v[j];
            if (o->kl[j] == 5 && !memcmp(o->k[j], "dtype", 5) && !(seen & 1)) {
                size_t q;
                seen |= 1;
                if (v->kind != MJ_STR)
                    goto done_bad;
                for (q = 0; q < sizeof stm_dt / sizeof stm_dt[0]; q++)
                    if (strlen(stm_dt[q].n) == v->sl && !memcmp(stm_dt[q].n, v->s, v->sl))
                        t->dtype = stm_dt[q].c;
                if (!t->dtype)
                    goto done_bad;
            } else if (o->kl[j] == 5 && !memcmp(o->k[j], "shape", 5) && !(seen & 2)) {
                size_t q;
                seen |= 2;
                if (v->kind != MJ_ARR || v->n > 8)
                    goto done_bad;
                for (q = 0; q < v->n; q++) {
                    if (v->v[q]->kind != MJ_NUM)
                        goto done_bad;
                    t->shape[t->ndim++] = v->v[q]->num;
                }
            } else if (o->kl[j] == 12 && !memcmp(o->k[j], "data_offsets", 12) && !(seen & 4)) {
                seen |= 4;
                if (v->kind != MJ_ARR || v->n != 2 || v->v[0]->kind != MJ_NUM || v->v[1]->kind != MJ_NUM)
                    goto done_bad;
                t->b = v->v[0]->num;
                t->e = v->v[1]->num;
            } else {
                goto done_bad;
            }
        }
        if (seen != 7)
            goto done_bad;
        t->name = (char*)malloc(root->kl[i] + 1);
        memcpy(t->name, root->k[i], root->kl[i]);
        t->nl = root->kl[i];
        m->n++;
        {
            unsigned __int128 prod = 1;
            size_t q, es = 0;
            for (q = 0; q < sizeof stm_dt / sizeof stm_dt[0]; q++)
                if (stm_dt[q].c == t->dtype)
                    es = stm_dt[q].z;
            for (q = 0; q < (size_t)t->ndim; q++) {
                prod *= t->shape[q];
                if (prod > UINT64_MAX)
                    goto done_bad;
            }
            prod *= es;
            if (prod > UINT64_MAX || t->e < t->b || (uint64_t)prod != t->e - t->b)
                goto done_bad;
        }
    }
    for (i = 0; i < m->n; i++)
        for (j = i + 1; j < m->n; j++)
            if (m->t[i].nl == m->t[j].nl && !memcmp(m->t[i].name, m->t[j].name, m->t[i].nl))
                goto done_bad;
    qsort(m->t, m->n, sizeof *m->t, stm_cmp);
    for (i = 0; i < m->n; i++) {
        if (m->t[i].b != cur)
            goto done_bad;
        cur = m->t[i].e;
    }
    m->data_len = (uint64_t)len - 8 - hl;
    if (cur != m->data_len)
        goto done_bad;
    m->ok = 1;
    mj_free(root);
    return;
done_bad:
    mj_free(root);
    stm_free(m);
}

typedef struct {
    unsigned (*u)(void* ctx, unsigned n);
    void* ctx;
} stg_rng_t;

typedef struct {
    uint8_t* p;
    size_t n, cap;
} stg_buf_t;

static void stg_put(stg_buf_t* b, const void* d, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 64;
        b->p = (uint8_t*)realloc(b->p, b->cap);
        if (!b->p)
            abort();
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}

static void stg_str(stg_buf_t* b, const char* s, size_t n, stg_rng_t* g)
{
    size_t i = 0;
    stg_put(b, "\"", 1);
    while (i < n) {
        uint8_t c = (uint8_t)s[i];
        char t[16];
        if (c == '"' || c == '\\') {
            t[0] = '\\';
            t[1] = (char)c;
            stg_put(b, t, 2);
            i++;
        } else if (c < 0x20) {
            snprintf(t, sizeof t, "\\u%04x", c);
            stg_put(b, t, 6);
            i++;
        } else if (c >= 0x80) {
            size_t k = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            uint32_t cp = c & (0xFFu >> (k + 1));
            size_t q;
            for (q = 1; q < k; q++)
                cp = cp << 6 | ((uint8_t)s[i + q] & 0x3F);
            if (g->u(g->ctx, 2)) {
                if (cp >= 0x10000) {
                    uint32_t v = cp - 0x10000;
                    snprintf(t, sizeof t, "\\u%04x\\u%04X", 0xD800 + (v >> 10), 0xDC00 + (v & 0x3FF));
                    stg_put(b, t, 12);
                } else {
                    snprintf(t, sizeof t, "\\u%04X", cp);
                    stg_put(b, t, 6);
                }
            } else {
                stg_put(b, s + i, k);
            }
            i += k;
        } else {
            stg_put(b, s + i, 1);
            i++;
        }
    }
    stg_put(b, "\"", 1);
}

static uint8_t* stg_build(stg_rng_t* g, size_t* len, stm_t* truth)
{
    static const char* pieces[] = { "a", "w", "embeddings.word_embeddings.weight", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80", "\"q\"", "back\\slash", "\x01\x1F", "x y", "", "layer.0.bias" };
    size_t nt = g->u(g->ctx, 12) == 0 ? 20 : g->u(g->ctx, 7), i, j, pos = 0;
    stg_buf_t h = { 0, 0, 0 }, o = { 0, 0, 0 };
    size_t* order = (size_t*)malloc((nt + 1) * sizeof *order);
    if (!order)
        abort();
    uint64_t hl;
    uint8_t lenb[8];
    memset(truth, 0, sizeof *truth);
    truth->t = (stm_tensor_t*)calloc(nt + 1, sizeof *truth->t);
    for (i = 0; i < nt; i++)
        order[i] = i;
    for (i = nt; i > 1; i--) {
        j = g->u(g->ctx, (unsigned)i);
        size_t tmp = order[i - 1];
        order[i - 1] = order[j];
        order[j] = tmp;
    }
    for (i = 0; i < nt; i++) {
        stm_tensor_t* t = &truth->t[i];
        char nm[128];
        size_t nl = 0, q, es = 0;
        unsigned __int128 prod = 1;
        const char* pc = pieces[g->u(g->ctx, 12)];
        nl = (size_t)snprintf(nm, sizeof nm, "%s%zu", pc, i);
        t->name = (char*)malloc(nl + 1);
        memcpy(t->name, nm, nl);
        t->nl = nl;
        t->dtype = 1 + (int)g->u(g->ctx, 15);
        for (q = 0; q < sizeof stm_dt / sizeof stm_dt[0]; q++)
            if (stm_dt[q].c == t->dtype)
                es = stm_dt[q].z;
        t->ndim = (int)g->u(g->ctx, 5);
        for (q = 0; q < (size_t)t->ndim; q++) {
            t->shape[q] = g->u(g->ctx, 6) == 0 ? 0 : 1 + g->u(g->ctx, 5);
            prod *= t->shape[q];
        }
        prod *= es;
        t->b = 0;
        t->e = (uint64_t)prod;
    }
    for (i = 0; i < nt; i++) {
        stm_tensor_t* t = &truth->t[order[i]];
        uint64_t sz = t->e;
        t->b = pos;
        t->e = pos + sz;
        pos += (size_t)sz;
    }
    stg_put(&h, "{", 1);
    if (g->u(g->ctx, 3) == 0) {
        size_t nk = g->u(g->ctx, 3);
        stg_put(&h, "\"__metadata__\":{", 16);
        for (i = 0; i < nk; i++) {
            char k[16];
            int kn = snprintf(k, sizeof k, "k%zu", i);
            if (i)
                stg_put(&h, ",", 1);
            stg_str(&h, k, (size_t)kn, g);
            stg_put(&h, ":", 1);
            {
                const char* pv = pieces[g->u(g->ctx, 12)];
                stg_str(&h, pv, strlen(pv), g);
            }
        }
        stg_put(&h, "}", 1);
        truth->nmeta = nk + 1;
        if (nt)
            stg_put(&h, ",", 1);
    }
    for (i = 0; i < nt; i++) {
        stm_tensor_t* t = &truth->t[i];
        char tmp[200];
        size_t q;
        int n;
        if (i)
            stg_put(&h, ",", 1);
        stg_str(&h, t->name, t->nl, g);
        n = snprintf(tmp, sizeof tmp, ":{\"dtype\":\"%s\",\"shape\":[", stm_dt[t->dtype - 1].n);
        stg_put(&h, tmp, (size_t)n);
        for (q = 0; q < (size_t)t->ndim; q++) {
            n = snprintf(tmp, sizeof tmp, "%s%llu", q ? "," : "", (unsigned long long)t->shape[q]);
            stg_put(&h, tmp, (size_t)n);
        }
        n = snprintf(tmp, sizeof tmp, "],\"data_offsets\":[%llu,%llu]}", (unsigned long long)t->b, (unsigned long long)t->e);
        stg_put(&h, tmp, (size_t)n);
    }
    stg_put(&h, "}", 1);
    {
        size_t pad = (8 - (h.n % 8)) % 8 + 8 * g->u(g->ctx, 3);
        for (i = 0; i < pad; i++)
            stg_put(&h, " ", 1);
    }
    hl = h.n;
    for (i = 0; i < 8; i++)
        lenb[i] = (uint8_t)(hl >> (8 * i));
    stg_put(&o, lenb, 8);
    stg_put(&o, h.p, h.n);
    for (i = 0; i < pos; i++) {
        uint8_t v = (uint8_t)g->u(g->ctx, 256);
        stg_put(&o, &v, 1);
    }
    free(h.p);
    free(order);
    truth->ok = 1;
    truth->n = nt;
    truth->data_len = pos;
    *len = o.n;
    return o.p;
}

#endif
