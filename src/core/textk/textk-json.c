#include "textk-json.h"

#define TKJ_DEPTH 64u
#define TKJ_CHUNK ((size_t)1 << 16)

static int tkj_new(tkj_t* j, uint32_t* out, uint8_t kind, size_t max_nodes)
{
    if (j->nn >= max_nodes || j->nn >= TK_NONE - 1)
        return DYN_TK_E_LIMIT;
    if (j->nn == j->cap) {
        size_t nc = j->cap ? (size_t)j->cap * 2 : 256;
        tkj_node_t* np = dyn_tk_realloc(j->nodes, nc * sizeof *np);
        if (!np)
            return DYN_TK_E_NOMEM;
        j->nodes = np;
        j->cap = (uint32_t)nc;
    }
    j->nodes[j->nn].kind = kind;
    j->nodes[j->nn].esc = 0;
    j->nodes[j->nn].a = TK_NONE;
    j->nodes[j->nn].b = 0;
    j->nodes[j->nn].next = TK_NONE;
    *out = j->nn++;
    return 0;
}

void tkj_free(tkj_t* j)
{
    size_t i;
    for (i = 0; i < j->nblocks; i++)
        dyn_tk_free(j->blocks[i]);
    dyn_tk_free(j->blocks);
    dyn_tk_free(j->nodes);
    memset(j, 0, sizeof *j);
}

static int tkj_skip_ws(const uint8_t* s, size_t n, size_t* i)
{
    while (*i < n && (s[*i] == ' ' || s[*i] == '\t' || s[*i] == '\n' || s[*i] == '\r'))
        (*i)++;
    return *i < n;
}

static int tkj_hex4(const uint8_t* s, size_t n, size_t i, uint32_t* v)
{
    uint32_t r = 0;
    size_t k;
    if (i + 4 > n)
        return 0;
    for (k = 0; k < 4; k++) {
        uint8_t c = s[i + k];
        r <<= 4;
        if (c >= '0' && c <= '9')
            r |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            r |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            r |= (uint32_t)(c - 'A' + 10);
        else
            return 0;
    }
    *v = r;
    return 1;
}

static int tkj_scan_str(const tkj_t* j, size_t* ip, uint32_t* a, uint32_t* b, uint8_t* esc, size_t* eoff)
{
    const uint8_t* s = j->src;
    size_t n = j->n, i = *ip + 1, st = i;
    uint8_t has = 0;
    for (;;) {
        uint8_t c;
        if (i >= n) {
            *eoff = i;
            return DYN_TK_E_FORMAT;
        }
        c = s[i];
        if (c == '"')
            break;
        if (c < 0x20u) {
            *eoff = i;
            return DYN_TK_E_FORMAT;
        }
        if (c == '\\') {
            uint32_t u;
            has = 1;
            if (i + 1 >= n) {
                *eoff = i;
                return DYN_TK_E_FORMAT;
            }
            c = s[i + 1];
            if (c == 'u') {
                if (!tkj_hex4(s, n, i + 2, &u)) {
                    *eoff = i;
                    return DYN_TK_E_FORMAT;
                }
                if (u >= 0xD800u && u < 0xDC00u) {
                    uint32_t lo;
                    if (!(i + 11 <= n && s[i + 6] == '\\' && s[i + 7] == 'u' && tkj_hex4(s, n, i + 8, &lo) && lo >= 0xDC00u && lo < 0xE000u)) {
                        *eoff = i;
                        return DYN_TK_E_FORMAT;
                    }
                    i += 12;
                    continue;
                }
                if (u >= 0xDC00u && u < 0xE000u) {
                    *eoff = i;
                    return DYN_TK_E_FORMAT;
                }
                i += 6;
                continue;
            }
            if (c == '"' || c == '\\' || c == '/' || c == 'b' || c == 'f' || c == 'n' || c == 'r' || c == 't') {
                i += 2;
                continue;
            }
            *eoff = i;
            return DYN_TK_E_FORMAT;
        }
        i++;
    }
    if (i - st > 0xFFFFFFF0u)
        return DYN_TK_E_LIMIT;
    *a = (uint32_t)st;
    *b = (uint32_t)(i - st);
    *esc = has;
    *ip = i + 1;
    return 0;
}

static int tkj_scan_num(const uint8_t* s, size_t n, size_t* ip, size_t* eoff)
{
    size_t i = *ip;
    if (i < n && s[i] == '-')
        i++;
    if (i >= n)
        goto bad;
    if (s[i] == '0') {
        i++;
    } else if (s[i] >= '1' && s[i] <= '9') {
        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
    } else {
        goto bad;
    }
    if (i < n && s[i] == '.') {
        size_t d = ++i;
        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
        if (i == d)
            goto bad;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        size_t d;
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-'))
            i++;
        d = i;
        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
        if (i == d)
            goto bad;
    }
    *ip = i;
    return 0;
bad:
    *eoff = i;
    return DYN_TK_E_FORMAT;
}

typedef struct {
    tkj_t* j;
    size_t i;
    size_t max_nodes;
    size_t err;
    int lazy;
    int in_model;
} tkj_p_t;

static int tkj_skip(const tkj_t* j, size_t* ip, unsigned depth, uint32_t* cnt, size_t* eoff)
{
    const uint8_t* s = j->src;
    size_t n = j->n, i = *ip;
    uint8_t c;
    uint32_t a, b, k = 0;
    uint8_t esc;
    int rc;
    if (i >= n) {
        *eoff = i;
        return DYN_TK_E_FORMAT;
    }
    c = s[i];
    if (c == '{' || c == '[') {
        int obj = c == '{';
        uint8_t close = obj ? '}' : ']';
        if (depth >= TKJ_DEPTH) {
            *eoff = i;
            return DYN_TK_E_LIMIT;
        }
        i++;
        if (!tkj_skip_ws(s, n, &i)) {
            *eoff = i;
            return DYN_TK_E_FORMAT;
        }
        if (s[i] == close) {
            *ip = i + 1;
            if (cnt)
                *cnt = 0;
            return 0;
        }
        for (;;) {
            if (!tkj_skip_ws(s, n, &i)) {
                *eoff = i;
                return DYN_TK_E_FORMAT;
            }
            if (obj) {
                if (s[i] != '"') {
                    *eoff = i;
                    return DYN_TK_E_FORMAT;
                }
                if ((rc = tkj_scan_str(j, &i, &a, &b, &esc, eoff)) != 0)
                    return rc;
                if (!tkj_skip_ws(s, n, &i) || s[i] != ':') {
                    *eoff = i;
                    return DYN_TK_E_FORMAT;
                }
                i++;
                if (!tkj_skip_ws(s, n, &i)) {
                    *eoff = i;
                    return DYN_TK_E_FORMAT;
                }
            }
            if ((rc = tkj_skip(j, &i, depth + 1, NULL, eoff)) != 0)
                return rc;
            k++;
            if (!tkj_skip_ws(s, n, &i)) {
                *eoff = i;
                return DYN_TK_E_FORMAT;
            }
            if (s[i] == ',') {
                i++;
                continue;
            }
            if (s[i] == close) {
                *ip = i + 1;
                if (cnt)
                    *cnt = k;
                return 0;
            }
            *eoff = i;
            return DYN_TK_E_FORMAT;
        }
    }
    if (c == '"') {
        rc = tkj_scan_str(j, &i, &a, &b, &esc, eoff);
    } else if (c == 't' && i + 4 <= n && memcmp(s + i, "true", 4) == 0) {
        i += 4;
        rc = 0;
    } else if (c == 'f' && i + 5 <= n && memcmp(s + i, "false", 5) == 0) {
        i += 5;
        rc = 0;
    } else if (c == 'n' && i + 4 <= n && memcmp(s + i, "null", 4) == 0) {
        i += 4;
        rc = 0;
    } else {
        rc = tkj_scan_num(s, n, &i, eoff);
    }
    if (rc)
        return rc;
    *ip = i;
    if (cnt)
        *cnt = 0;
    return 0;
}

static int tkj_value(tkj_p_t* p, unsigned depth, uint32_t* out);

static int tkj_string_node(tkj_p_t* p, uint32_t* out)
{
    uint32_t a = 0, b = 0, nd;
    uint8_t esc = 0;
    int rc = tkj_scan_str(p->j, &p->i, &a, &b, &esc, &p->err);
    if (rc)
        return rc;
    rc = tkj_new(p->j, &nd, TKJ_STR, p->max_nodes);
    if (rc)
        return rc;
    p->j->nodes[nd].a = a;
    p->j->nodes[nd].b = b;
    p->j->nodes[nd].esc = esc;
    *out = nd;
    return 0;
}

static int tkj_container(tkj_p_t* p, unsigned depth, int is_obj, uint32_t* out)
{
    tkj_t* j = p->j;
    const uint8_t* s = j->src;
    uint32_t self, last = TK_NONE;
    int rc;
    char close = is_obj ? '}' : ']';
    if (depth >= TKJ_DEPTH) {
        p->err = p->i;
        return DYN_TK_E_LIMIT;
    }
    if ((rc = tkj_new(j, &self, is_obj ? TKJ_OBJ : TKJ_ARR, p->max_nodes)) != 0)
        return rc;
    *out = self;
    p->i++;
    if (!tkj_skip_ws(s, j->n, &p->i)) {
        p->err = p->i;
        return DYN_TK_E_FORMAT;
    }
    if (s[p->i] == close) {
        p->i++;
        return 0;
    }
    for (;;) {
        uint32_t k, v;
        if (!tkj_skip_ws(s, j->n, &p->i)) {
            p->err = p->i;
            return DYN_TK_E_FORMAT;
        }
        if (is_obj) {
            if (s[p->i] != '"') {
                p->err = p->i;
                return DYN_TK_E_FORMAT;
            }
            if ((rc = tkj_string_node(p, &k)) != 0)
                return rc;
            if (last == TK_NONE)
                j->nodes[self].a = k;
            else
                j->nodes[last].next = k;
            last = k;
            if (!tkj_skip_ws(s, j->n, &p->i) || s[p->i] != ':') {
                p->err = p->i;
                return DYN_TK_E_FORMAT;
            }
            p->i++;
            if (!tkj_skip_ws(s, j->n, &p->i)) {
                p->err = p->i;
                return DYN_TK_E_FORMAT;
            }
        }
        if (is_obj && p->lazy && depth == 0 && tkj_str_eq(j, k, "model"))
            p->in_model = 1;
        if (is_obj && p->in_model && depth == 1 && (tkj_str_eq(j, k, "vocab") || tkj_str_eq(j, k, "merges")) && (s[p->i] == '{' || s[p->i] == '[')) {
            size_t st = p->i;
            uint32_t cnt = 0;
            int obj = s[st] == '{';
            if ((rc = tkj_skip(j, &p->i, depth + 1, &cnt, &p->err)) != 0)
                return rc;
            if ((rc = tkj_new(j, &v, obj ? TKJ_LOBJ : TKJ_LARR, p->max_nodes)) != 0)
                return rc;
            j->nodes[v].a = (uint32_t)st;
            j->nodes[v].b = cnt;
        } else if ((rc = tkj_value(p, depth + 1, &v)) != 0) {
            return rc;
        }
        if (depth == 0)
            p->in_model = 0;
        if (last == TK_NONE)
            j->nodes[self].a = v;
        else
            j->nodes[last].next = v;
        last = v;
        j->nodes[self].b++;
        if (!tkj_skip_ws(s, j->n, &p->i)) {
            p->err = p->i;
            return DYN_TK_E_FORMAT;
        }
        if (s[p->i] == ',') {
            p->i++;
            continue;
        }
        if (s[p->i] == close) {
            p->i++;
            return 0;
        }
        p->err = p->i;
        return DYN_TK_E_FORMAT;
    }
}

static int tkj_value(tkj_p_t* p, unsigned depth, uint32_t* out)
{
    tkj_t* j = p->j;
    const uint8_t* s = j->src;
    size_t n = j->n, i = p->i, st = i;
    uint8_t c = s[i];
    uint32_t nd;
    int rc;
    if (c == '{' || c == '[')
        return tkj_container(p, depth, c == '{', out);
    if (c == '"')
        return tkj_string_node(p, out);
    if (c == 't' && i + 4 <= n && memcmp(s + i, "true", 4) == 0) {
        p->i += 4;
        if ((rc = tkj_new(j, &nd, TKJ_TRUE, p->max_nodes)) != 0)
            return rc;
        *out = nd;
        return 0;
    }
    if (c == 'f' && i + 5 <= n && memcmp(s + i, "false", 5) == 0) {
        p->i += 5;
        if ((rc = tkj_new(j, &nd, TKJ_FALSE, p->max_nodes)) != 0)
            return rc;
        *out = nd;
        return 0;
    }
    if (c == 'n' && i + 4 <= n && memcmp(s + i, "null", 4) == 0) {
        p->i += 4;
        if ((rc = tkj_new(j, &nd, TKJ_NULL, p->max_nodes)) != 0)
            return rc;
        *out = nd;
        return 0;
    }
    if ((rc = tkj_scan_num(s, n, &i, &p->err)) != 0)
        return rc;
    if ((rc = tkj_new(j, &nd, TKJ_NUM, p->max_nodes)) != 0)
        return rc;
    j->nodes[nd].a = (uint32_t)st;
    j->nodes[nd].b = (uint32_t)(i - st);
    p->i = i;
    *out = nd;
    return 0;
}

static int tkj_parse_do(tkj_t* j, const uint8_t* s, size_t n, size_t max_nodes, size_t* err_off, int lazy)
{
    tkj_p_t p;
    uint32_t root;
    int rc;
    memset(j, 0, sizeof *j);
    j->src = s;
    j->n = n;
    if (n > 0xFFFFFFF0u)
        return DYN_TK_E_LIMIT;
    p.j = j;
    p.i = 0;
    p.max_nodes = max_nodes;
    p.err = 0;
    p.lazy = lazy;
    p.in_model = 0;
    j->lazy = lazy;
    if (!tkj_skip_ws(s, n, &p.i)) {
        p.err = p.i;
        rc = DYN_TK_E_FORMAT;
        goto fail;
    }
    if ((rc = tkj_value(&p, 0, &root)) != 0)
        goto fail;
    if (tkj_skip_ws(s, n, &p.i)) {
        p.err = p.i;
        rc = DYN_TK_E_FORMAT;
        goto fail;
    }
    return 0;
fail:
    if (err_off)
        *err_off = p.err;
    tkj_free(j);
    return rc;
}

int tkj_parse(tkj_t* j, const uint8_t* s, size_t n, size_t max_nodes, size_t* err_off)
{
    return tkj_parse_do(j, s, n, max_nodes, err_off, 0);
}

int tkj_parse_lazy(tkj_t* j, const uint8_t* s, size_t n, size_t max_nodes, size_t* err_off)
{
    return tkj_parse_do(j, s, n, max_nodes, err_off, 1);
}

static uint8_t* tkj_block(tkj_t* j, size_t n)
{
    uint8_t* p;
    if (j->nblocks == j->cblocks) {
        size_t nc = j->cblocks ? j->cblocks * 2 : 16;
        uint8_t** nb = dyn_tk_realloc(j->blocks, nc * sizeof *nb);
        if (!nb) {
            j->oom = 1;
            return NULL;
        }
        j->blocks = nb;
        j->cblocks = nc;
    }
    p = dyn_tk_malloc(n);
    if (!p) {
        j->oom = 1;
        return NULL;
    }
    j->blocks[j->nblocks++] = p;
    return p;
}

static void* tkj_arena(tkj_t* j, size_t n)
{
    uint8_t* p;
    if (n > TKJ_CHUNK / 4)
        return tkj_block(j, n);
    if (!j->cur || TKJ_CHUNK - j->used < n) {
        p = tkj_block(j, TKJ_CHUNK);
        if (!p)
            return NULL;
        j->cur = p;
        j->used = 0;
    }
    p = j->cur + j->used;
    j->used += n;
    return p;
}

static size_t tkj_decode(const uint8_t* s, const uint8_t* e, uint8_t* out)
{
    uint8_t* o = out;
    while (s < e) {
        uint32_t u = 0;
        if (*s != '\\') {
            *o++ = *s++;
            continue;
        }
        s++;
        switch (*s) {
        case 'b': *o++ = 8; s++; break;
        case 'f': *o++ = 12; s++; break;
        case 'n': *o++ = 10; s++; break;
        case 'r': *o++ = 13; s++; break;
        case 't': *o++ = 9; s++; break;
        case 'u':
            tkj_hex4(s, (size_t)(e - s) + 1, 1, &u);
            s += 5;
            if (u >= 0xD800u && u < 0xDC00u) {
                uint32_t lo = 0;
                tkj_hex4(s, (size_t)(e - s) + 1, 2, &lo);
                u = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
                s += 6;
            }
            if (u < 0x80u) {
                *o++ = (uint8_t)u;
            } else if (u < 0x800u) {
                *o++ = (uint8_t)(0xC0u | (u >> 6));
                *o++ = (uint8_t)(0x80u | (u & 0x3Fu));
            } else if (u < 0x10000u) {
                *o++ = (uint8_t)(0xE0u | (u >> 12));
                *o++ = (uint8_t)(0x80u | ((u >> 6) & 0x3Fu));
                *o++ = (uint8_t)(0x80u | (u & 0x3Fu));
            } else {
                *o++ = (uint8_t)(0xF0u | (u >> 18));
                *o++ = (uint8_t)(0x80u | ((u >> 12) & 0x3Fu));
                *o++ = (uint8_t)(0x80u | ((u >> 6) & 0x3Fu));
                *o++ = (uint8_t)(0x80u | (u & 0x3Fu));
            }
            break;
        default:
            *o++ = *s++;
            break;
        }
    }
    return (size_t)(o - out);
}

int tkj_str(tkj_t* j, uint32_t v, const uint8_t** pp, size_t* np)
{
    const tkj_node_t* nd;
    if (v == TK_NONE)
        return DYN_TK_E_FORMAT;
    nd = &j->nodes[v];
    const uint8_t *s = j->src + nd->a, *e = s + nd->b;
    uint8_t* out;
    if (!nd->esc) {
        *pp = s;
        *np = nd->b;
        return 0;
    }
    out = tkj_arena(j, nd->b + 1);
    if (!out)
        return DYN_TK_E_NOMEM;
    *np = tkj_decode(s, e, out);
    *pp = out;
    return 0;
}

int tkj_str_eq(const tkj_t* j, uint32_t v, const char* lit)
{
    const tkj_node_t* nd;
    size_t n = strlen(lit);
    if (v == TK_NONE)
        return 0;
    nd = &j->nodes[v];
    if (nd->kind != TKJ_STR)
        return 0;
    if (!nd->esc)
        return nd->b == n && memcmp(j->src + nd->a, lit, n) == 0;
    uint8_t plain[384];
    return nd->b <= sizeof plain && tkj_decode(j->src + nd->a, j->src + nd->a + nd->b, plain) == n && memcmp(plain, lit, n) == 0;
}

uint32_t tkj_get(const tkj_t* j, uint32_t obj, const char* key)
{
    uint32_t k, hit = TK_NONE;
    if (obj == TK_NONE || j->nodes[obj].kind != TKJ_OBJ)
        return TK_NONE;
    for (k = j->nodes[obj].a; k != TK_NONE; k = j->nodes[j->nodes[k].next].next)
        if (tkj_str_eq(j, k, key))
            hit = j->nodes[k].next;
    return hit;
}

static int tkj_span_num(const uint8_t* s, uint32_t n, double* out)
{
    char buf[64];
    char* end;
    if (n >= sizeof buf) {
        char* big = dyn_tk_malloc((size_t)n + 1);
        if (!big)
            return 0;
        memcpy(big, s, n);
        big[n] = 0;
        *out = strtod(big, &end);
        dyn_tk_free(big);
        return 1;
    }
    memcpy(buf, s, n);
    buf[n] = 0;
    *out = strtod(buf, &end);
    return 1;
}

static int tkj_span_int(const uint8_t* s, uint32_t n, int64_t* out)
{
    uint32_t k = 0;
    uint64_t r = 0;
    int neg = 0;
    if (n == 0)
        return 0;
    if (s[0] == '-') {
        neg = 1;
        k = 1;
    }
    if (k >= n)
        return 0;
    for (; k < n; k++) {
        if (s[k] < '0' || s[k] > '9')
            return 0;
        if (r > (UINT64_MAX - 9) / 10 || r * 10 + (uint64_t)(s[k] - '0') > (uint64_t)INT64_MAX)
            return 0;
        r = r * 10 + (uint64_t)(s[k] - '0');
    }
    *out = neg ? -(int64_t)r : (int64_t)r;
    return 1;
}

int tkj_num(const tkj_t* j, uint32_t v, double* out)
{
    if (v == TK_NONE || j->nodes[v].kind != TKJ_NUM)
        return 0;
    return tkj_span_num(j->src + j->nodes[v].a, j->nodes[v].b, out);
}

int tkj_int(const tkj_t* j, uint32_t v, int64_t* out)
{
    if (v == TK_NONE || j->nodes[v].kind != TKJ_NUM)
        return 0;
    return tkj_span_int(j->src + j->nodes[v].a, j->nodes[v].b, out);
}

int tkj_cur_open(tkj_cur_t* c, const tkj_t* j, uint32_t lazy)
{
    memset(c, 0, sizeof *c);
    c->j = j;
    if (lazy == TK_NONE || (j->nodes[lazy].kind != TKJ_LARR && j->nodes[lazy].kind != TKJ_LOBJ))
        return DYN_TK_E_FORMAT;
    c->i = j->nodes[lazy].a;
    return tkj_cur_enter(c);
}

void tkj_cur_close(tkj_cur_t* c)
{
    dyn_tk_free(c->buf);
    c->buf = NULL;
    c->cap = 0;
}

int tkj_cur_enter(tkj_cur_t* c)
{
    const tkj_t* j = c->j;
    if (c->depth >= sizeof c->first || !tkj_skip_ws(j->src, j->n, &c->i) || (j->src[c->i] != '[' && j->src[c->i] != '{'))
        return DYN_TK_E_FORMAT;
    c->i++;
    c->first[c->depth++] = 1;
    return 0;
}

int tkj_cur_more(tkj_cur_t* c)
{
    const tkj_t* j = c->j;
    if (c->depth == 0 || !tkj_skip_ws(j->src, j->n, &c->i))
        return -1;
    if (j->src[c->i] == ']' || j->src[c->i] == '}') {
        c->i++;
        c->depth--;
        return 0;
    }
    if (c->first[c->depth - 1]) {
        c->first[c->depth - 1] = 0;
        return 1;
    }
    if (j->src[c->i] != ',')
        return -1;
    c->i++;
    return tkj_skip_ws(j->src, j->n, &c->i) ? 1 : -1;
}

int tkj_cur_str(tkj_cur_t* c, const uint8_t** p, size_t* np)
{
    const tkj_t* j = c->j;
    uint32_t a, b;
    uint8_t esc;
    size_t eo = 0;
    int rc;
    if (!tkj_skip_ws(j->src, j->n, &c->i) || j->src[c->i] != '"')
        return DYN_TK_E_FORMAT;
    if ((rc = tkj_scan_str(j, &c->i, &a, &b, &esc, &eo)) != 0)
        return rc;
    if (!esc) {
        *p = j->src + a;
        *np = b;
        return 0;
    }
    if ((size_t)b + 1 > c->cap) {
        size_t nc = (size_t)b + 1 > c->cap * 2 ? (size_t)b + 1 : c->cap * 2;
        uint8_t* nb = dyn_tk_realloc(c->buf, nc);
        if (!nb)
            return DYN_TK_E_NOMEM;
        c->buf = nb;
        c->cap = nc;
    }
    *np = tkj_decode(j->src + a, j->src + a + b, c->buf);
    *p = c->buf;
    return 0;
}

int tkj_cur_key(tkj_cur_t* c, const uint8_t** p, size_t* np)
{
    const tkj_t* j = c->j;
    int rc = tkj_cur_str(c, p, np);
    if (rc)
        return rc;
    if (!tkj_skip_ws(j->src, j->n, &c->i) || j->src[c->i] != ':')
        return DYN_TK_E_FORMAT;
    c->i++;
    return tkj_skip_ws(j->src, j->n, &c->i) ? 0 : DYN_TK_E_FORMAT;
}

int tkj_cur_num(tkj_cur_t* c, int* is_int, int64_t* iv, double* dv)
{
    const tkj_t* j = c->j;
    size_t st, eo = 0;
    int rc;
    if (!tkj_skip_ws(j->src, j->n, &c->i))
        return DYN_TK_E_FORMAT;
    st = c->i;
    if ((rc = tkj_scan_num(j->src, j->n, &c->i, &eo)) != 0)
        return rc;
    *is_int = tkj_span_int(j->src + st, (uint32_t)(c->i - st), iv);
    if (!*is_int || dv) {
        double d = 0;
        if (!tkj_span_num(j->src + st, (uint32_t)(c->i - st), &d))
            return DYN_TK_E_NOMEM;
        if (dv)
            *dv = d;
    }
    return 0;
}
