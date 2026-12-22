#include "tensork-int.h"
#include "tensork-nn.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define ST_MAX_FILE ((uint64_t)1 << 42)

typedef struct {
    size_t off, len;
} st_str_t;

typedef struct {
    tk_st_tensor_t t;
    st_str_t name;
} st_rec_t;

typedef struct {
    const char* p;
    size_t n;
    uint32_t i;
} st_nm_t;

typedef struct {
    st_str_t k, v;
} st_kv_t;

struct tk_st {
    const uint8_t* data;
    size_t data_len;
    tk_st_tensor_t* t;
    uint32_t* by_name;
    size_t n;
    char* pool;
    size_t pool_len, pool_cap;
    st_kv_t* meta;
    size_t nmeta;
};

typedef struct {
    const uint8_t *p, *end;
    char* pool;
    size_t pool_len, pool_cap;
    st_rec_t* recs;
    size_t nrec, caprec;
    st_kv_t* meta;
    size_t nmeta, capmeta;
    int has_meta;
} st_p_t;

static void* st_alloc(size_t n)
{
    size_t r = (n + 15u) & ~(size_t)15u;
    if (r < n || r == 0)
        r = 16;
    return tk_alloc_hook(16, r);
}

static void* st_grow(void* old, size_t oldn, size_t newn, size_t esz)
{
    size_t a, b;
    void* p;
    if (tk_mul_size(newn, esz, &a) || tk_mul_size(oldn, esz, &b))
        return NULL;
    p = st_alloc(a);
    if (!p)
        return NULL;
    if (old && b)
        memcpy(p, old, b);
    tk_free_hook(old);
    return p;
}

static const struct {
    const char* name;
    int code;
    size_t size;
} st_dtypes[] = {
    { "BOOL", TK_ST_BOOL, 1 }, { "U8", TK_ST_U8, 1 }, { "I8", TK_ST_I8, 1 }, { "F8_E5M2", TK_ST_F8_E5M2, 1 }, { "F8_E4M3", TK_ST_F8_E4M3, 1 },
    { "I16", TK_ST_I16, 2 }, { "U16", TK_ST_U16, 2 }, { "F16", TK_ST_F16, 2 }, { "BF16", TK_ST_BF16, 2 }, { "I32", TK_ST_I32, 4 },
    { "U32", TK_ST_U32, 4 }, { "F32", TK_ST_F32, 4 }, { "F64", TK_ST_F64, 8 }, { "I64", TK_ST_I64, 8 }, { "U64", TK_ST_U64, 8 }
};

size_t tk_st_dtype_size(int dtype)
{
    size_t i;
    for (i = 0; i < sizeof st_dtypes / sizeof st_dtypes[0]; i++)
        if (st_dtypes[i].code == dtype)
            return st_dtypes[i].size;
    return 0;
}

const char* tk_st_dtype_name(int dtype)
{
    size_t i;
    for (i = 0; i < sizeof st_dtypes / sizeof st_dtypes[0]; i++)
        if (st_dtypes[i].code == dtype)
            return st_dtypes[i].name;
    return "?";
}

const char* tk_st_strerror(int rc)
{
    switch (rc) {
    case TK_OK:
        return "ok";
    case TK_ENOMEM:
        return "out of memory";
    case TK_ST_E_SHORT:
        return "file shorter than its header";
    case TK_ST_E_HEADER_SIZE:
        return "header size is zero or above the 100 MB limit";
    case TK_ST_E_JSON:
        return "malformed JSON header";
    case TK_ST_E_KEY:
        return "unknown, missing or repeated key";
    case TK_ST_E_DTYPE:
        return "unknown dtype";
    case TK_ST_E_SHAPE:
        return "bad shape (more than 8 dimensions or size overflow)";
    case TK_ST_E_OFFSETS:
        return "data_offsets are inverted or do not match shape and dtype";
    case TK_ST_E_LAYOUT:
        return "tensors overlap, leave holes or do not cover the data";
    case TK_ST_E_DUPLICATE:
        return "duplicate tensor name";
    case TK_ST_E_NAME:
        return "invalid tensor name (not UTF-8, NUL, or too long)";
    case TK_ST_E_METADATA:
        return "__metadata__ must map strings to strings";
    case TK_ST_E_COUNT:
        return "too many tensors";
    case TK_ST_E_TRAILING:
        return "header has bytes after the JSON object that are not spaces";
    case TK_ST_E_SIZE:
        return "file is too large";
    default:
        return "safetensors error";
    }
}

static void st_ws(st_p_t* s)
{
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r'))
        s->p++;
}

static int st_expect(st_p_t* s, uint8_t c)
{
    st_ws(s);
    if (s->p >= s->end || *s->p != c)
        return TK_ST_E_JSON;
    s->p++;
    return TK_OK;
}

static int st_hex4(const uint8_t* p, uint32_t* out)
{
    uint32_t v = 0;
    int i;
    for (i = 0; i < 4; i++) {
        uint8_t c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9')
            v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            v |= (uint32_t)(c - 'A' + 10);
        else
            return -1;
    }
    *out = v;
    return 0;
}

static size_t st_put_utf8(char* d, uint32_t cp)
{
    if (cp < 0x80) {
        d[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        d[0] = (char)(0xC0 | (cp >> 6));
        d[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        d[0] = (char)(0xE0 | (cp >> 12));
        d[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        d[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    d[0] = (char)(0xF0 | (cp >> 18));
    d[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    d[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    d[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static int st_utf8_len(const uint8_t* p, const uint8_t* end, size_t* out)
{
    uint8_t c = p[0];
    size_t n;
    uint32_t cp;
    if (c < 0x80) {
        *out = 1;
        return 0;
    }
    if (c >= 0xC2 && c <= 0xDF) {
        n = 2;
        cp = c & 0x1Fu;
    } else if (c >= 0xE0 && c <= 0xEF) {
        n = 3;
        cp = c & 0x0Fu;
    } else if (c >= 0xF0 && c <= 0xF4) {
        n = 4;
        cp = c & 0x07u;
    } else {
        return -1;
    }
    if ((size_t)(end - p) < n)
        return -1;
    {
        size_t i;
        for (i = 1; i < n; i++) {
            if ((p[i] & 0xC0u) != 0x80u)
                return -1;
            cp = (cp << 6) | (p[i] & 0x3Fu);
        }
    }
    if ((n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return -1;
    *out = n;
    return 0;
}

static int st_string(st_p_t* s, st_str_t* out, int err)
{
    size_t start;
    st_ws(s);
    if (s->p >= s->end || *s->p != '"')
        return TK_ST_E_JSON;
    s->p++;
    start = s->pool_len;
    for (;;) {
        uint8_t c;
        if (s->p >= s->end)
            return TK_ST_E_JSON;
        c = *s->p;
        if (c == '"') {
            s->p++;
            break;
        }
        if (c < 0x20)
            return TK_ST_E_JSON;
        if (s->pool_len + 5 > s->pool_cap)
            return TK_ST_E_JSON;
        if (c == '\\') {
            uint32_t cp;
            s->p++;
            if (s->p >= s->end)
                return TK_ST_E_JSON;
            switch (*s->p) {
            case '"':
                cp = '"';
                break;
            case '\\':
                cp = '\\';
                break;
            case '/':
                cp = '/';
                break;
            case 'b':
                cp = 8;
                break;
            case 'f':
                cp = 12;
                break;
            case 'n':
                cp = 10;
                break;
            case 'r':
                cp = 13;
                break;
            case 't':
                cp = 9;
                break;
            case 'u':
                if (s->end - s->p < 5 || st_hex4(s->p + 1, &cp))
                    return TK_ST_E_JSON;
                s->p += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    uint32_t lo;
                    if (s->end - s->p < 7 || s->p[1] != '\\' || s->p[2] != 'u' || st_hex4(s->p + 3, &lo) || lo < 0xDC00 || lo > 0xDFFF)
                        return TK_ST_E_JSON;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    s->p += 6;
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return TK_ST_E_JSON;
                }
                break;
            default:
                return TK_ST_E_JSON;
            }
            s->p++;
            if (cp == 0)
                return err;
            s->pool_len += st_put_utf8(s->pool + s->pool_len, cp);
        } else {
            size_t n;
            if (st_utf8_len(s->p, s->end, &n))
                return err;
            memcpy(s->pool + s->pool_len, s->p, n);
            s->pool_len += n;
            s->p += n;
        }
    }
    out->off = start;
    out->len = s->pool_len - start;
    s->pool[s->pool_len++] = 0;
    return TK_OK;
}

static int st_uint(st_p_t* s, uint64_t* out)
{
    uint64_t v = 0;
    size_t nd = 0;
    st_ws(s);
    if (s->p >= s->end || *s->p < '0' || *s->p > '9')
        return TK_ST_E_JSON;
    if (*s->p == '0' && s->end - s->p > 1 && s->p[1] >= '0' && s->p[1] <= '9')
        return TK_ST_E_JSON;
    while (s->p < s->end && *s->p >= '0' && *s->p <= '9') {
        uint64_t d = (uint64_t)(*s->p - '0');
        if (v > (UINT64_MAX >> 1) / 10 || v * 10 > (UINT64_MAX >> 1) - d)
            return TK_ST_E_JSON;
        v = v * 10 + d;
        s->p++;
        nd++;
    }
    if (nd == 0)
        return TK_ST_E_JSON;
    if (s->p < s->end && (*s->p == '.' || *s->p == 'e' || *s->p == 'E'))
        return TK_ST_E_JSON;
    *out = v;
    return TK_OK;
}

static int st_streq(const st_p_t* s, st_str_t a, const char* lit)
{
    return a.len == strlen(lit) && memcmp(s->pool + a.off, lit, a.len) == 0;
}

static int st_meta(st_p_t* s)
{
    int rc = st_expect(s, '{');
    if (rc)
        return rc;
    st_ws(s);
    if (s->p < s->end && *s->p == '}') {
        s->p++;
        return TK_OK;
    }
    for (;;) {
        st_kv_t kv;
        rc = st_string(s, &kv.k, TK_ST_E_METADATA);
        if (rc)
            return rc;
        rc = st_expect(s, ':');
        if (rc)
            return rc;
        st_ws(s);
        if (s->p >= s->end || *s->p != '"')
            return TK_ST_E_METADATA;
        rc = st_string(s, &kv.v, TK_ST_E_METADATA);
        if (rc)
            return rc;
        if (s->nmeta == s->capmeta) {
            size_t nc = s->capmeta ? s->capmeta * 2 : 8;
            st_kv_t* nm = (st_kv_t*)st_grow(s->meta, s->nmeta, nc, sizeof *nm);
            if (!nm)
                return TK_ENOMEM;
            s->meta = nm;
            s->capmeta = nc;
        }
        s->meta[s->nmeta++] = kv;
        st_ws(s);
        if (s->p < s->end && *s->p == ',') {
            s->p++;
            continue;
        }
        return st_expect(s, '}');
    }
}

static int st_tensor(st_p_t* s, st_rec_t* r)
{
    int have = 0, rc;
    uint64_t a, b;
    rc = st_expect(s, '{');
    if (rc)
        return rc;
    memset(&r->t, 0, sizeof r->t);
    for (;;) {
        st_str_t key;
        rc = st_string(s, &key, TK_ST_E_KEY);
        if (rc)
            return rc;
        rc = st_expect(s, ':');
        if (rc)
            return rc;
        if (st_streq(s, key, "dtype")) {
            st_str_t d;
            size_t i;
            if (have & 1)
                return TK_ST_E_KEY;
            have |= 1;
            rc = st_string(s, &d, TK_ST_E_DTYPE);
            if (rc)
                return rc;
            r->t.dtype = 0;
            for (i = 0; i < sizeof st_dtypes / sizeof st_dtypes[0]; i++)
                if (st_streq(s, d, st_dtypes[i].name))
                    r->t.dtype = st_dtypes[i].code;
            if (!r->t.dtype)
                return TK_ST_E_DTYPE;
        } else if (st_streq(s, key, "shape")) {
            if (have & 2)
                return TK_ST_E_KEY;
            have |= 2;
            rc = st_expect(s, '[');
            if (rc)
                return rc;
            st_ws(s);
            if (s->p < s->end && *s->p == ']') {
                s->p++;
            } else {
                for (;;) {
                    if (r->t.ndim >= TK_MAXDIM)
                        return TK_ST_E_SHAPE;
                    rc = st_uint(s, &a);
                    if (rc)
                        return rc;
                    r->t.shape[r->t.ndim++] = a;
                    st_ws(s);
                    if (s->p < s->end && *s->p == ',') {
                        s->p++;
                        continue;
                    }
                    rc = st_expect(s, ']');
                    if (rc)
                        return rc;
                    break;
                }
            }
        } else if (st_streq(s, key, "data_offsets")) {
            if (have & 4)
                return TK_ST_E_KEY;
            have |= 4;
            rc = st_expect(s, '[');
            if (rc)
                return rc;
            rc = st_uint(s, &a);
            if (rc)
                return rc;
            rc = st_expect(s, ',');
            if (rc)
                return rc;
            rc = st_uint(s, &b);
            if (rc)
                return rc;
            rc = st_expect(s, ']');
            if (rc)
                return rc;
            r->t.begin = a;
            r->t.end = b;
        } else {
            return TK_ST_E_KEY;
        }
        st_ws(s);
        if (s->p < s->end && *s->p == ',') {
            s->p++;
            continue;
        }
        rc = st_expect(s, '}');
        if (rc)
            return rc;
        break;
    }
    return have == 7 ? TK_OK : TK_ST_E_KEY;
}

static int st_cmp_str(const char* ap, size_t an, const char* bp, size_t bn)
{
    size_t n = an < bn ? an : bn;
    int c = memcmp(ap, bp, n);
    if (c)
        return c;
    return an < bn ? -1 : an > bn;
}

static int st_qcmp_off(const void* x, const void* y)
{
    const st_rec_t *a = (const st_rec_t*)x, *b = (const st_rec_t*)y;
    if (a->t.begin != b->t.begin)
        return a->t.begin < b->t.begin ? -1 : 1;
    if (a->t.end != b->t.end)
        return a->t.end < b->t.end ? -1 : 1;
    return 0;
}

static int st_qcmp_nm(const void* x, const void* y)
{
    const st_nm_t *a = (const st_nm_t*)x, *b = (const st_nm_t*)y;
    return st_cmp_str(a->p, a->n, b->p, b->n);
}

void tk_st_free(tk_st_t* st)
{
    if (!st)
        return;
    tk_free_hook(st->t);
    tk_free_hook(st->by_name);
    tk_free_hook(st->pool);
    tk_free_hook(st->meta);
    tk_free_hook(st);
}

int tk_st_parse(const uint8_t* buf, size_t len, tk_st_t** out)
{
    st_p_t s;
    tk_st_t* st = NULL;
    st_nm_t* nm = NULL;
    uint64_t hlen = 0, cursor = 0, data_len;
    size_t i, hl;
    int rc;
    if (!out)
        return TK_EINVAL;
    *out = NULL;
    if (!buf && len)
        return TK_EINVAL;
    if (len < 8)
        return TK_ST_E_SHORT;
    for (i = 0; i < 8; i++)
        hlen |= (uint64_t)buf[i] << (8 * i);
    if (hlen == 0 || hlen > TK_ST_MAX_HEADER)
        return TK_ST_E_HEADER_SIZE;
    if (hlen > (uint64_t)len - 8)
        return TK_ST_E_SHORT;
    hl = (size_t)hlen;
    if (buf[8] != '{')
        return TK_ST_E_JSON;
    memset(&s, 0, sizeof s);
    s.p = buf + 8;
    s.end = buf + 8 + hl;
    s.pool_cap = hl + 16;
    s.pool = (char*)st_alloc(s.pool_cap);
    if (!s.pool)
        return TK_ENOMEM;
    rc = st_expect(&s, '{');
    st_ws(&s);
    if (!rc && s.p < s.end && *s.p == '}') {
        s.p++;
    } else {
        while (!rc) {
            st_str_t name;
            rc = st_string(&s, &name, TK_ST_E_NAME);
            if (rc)
                break;
            rc = st_expect(&s, ':');
            if (rc)
                break;
            if (st_streq(&s, name, "__metadata__")) {
                if (s.has_meta) {
                    rc = TK_ST_E_DUPLICATE;
                    break;
                }
                s.has_meta = 1;
                s.pool_len = name.off;
                rc = st_meta(&s);
            } else {
                st_rec_t rec;
                if (name.len > TK_ST_MAX_NAME) {
                    rc = TK_ST_E_NAME;
                    break;
                }
                if (s.nrec >= TK_ST_MAX_TENSORS) {
                    rc = TK_ST_E_COUNT;
                    break;
                }
                rc = st_tensor(&s, &rec);
                if (rc)
                    break;
                rec.name = name;
                if (s.nrec == s.caprec) {
                    size_t nc = s.caprec ? s.caprec * 2 : 16;
                    st_rec_t* nr = (st_rec_t*)st_grow(s.recs, s.nrec, nc, sizeof *nr);
                    if (!nr) {
                        rc = TK_ENOMEM;
                        break;
                    }
                    s.recs = nr;
                    s.caprec = nc;
                }
                s.recs[s.nrec++] = rec;
            }
            if (rc)
                break;
            st_ws(&s);
            if (s.p < s.end && *s.p == ',') {
                s.p++;
                continue;
            }
            rc = st_expect(&s, '}');
            break;
        }
    }
    if (!rc) {
        while (s.p < s.end && *s.p == ' ')
            s.p++;
        if (s.p != s.end)
            rc = TK_ST_E_TRAILING;
    }
    data_len = (uint64_t)len - 8 - hlen;
    for (i = 0; !rc && i < s.nrec; i++) {
        tk_st_tensor_t* t = &s.recs[i].t;
        uint64_t n = 1, nb;
        int d;
        for (d = 0; d < t->ndim; d++)
            if (__builtin_mul_overflow(n, t->shape[d], &n)) {
                rc = TK_ST_E_SHAPE;
                break;
            }
        if (rc)
            break;
        if (__builtin_mul_overflow(n, (uint64_t)tk_st_dtype_size(t->dtype), &nb)) {
            rc = TK_ST_E_SHAPE;
            break;
        }
        if (t->end < t->begin || t->end - t->begin != nb)
            rc = TK_ST_E_OFFSETS;
    }
    if (rc)
        goto fail;
    if (s.nrec > 1)
        qsort(s.recs, s.nrec, sizeof *s.recs, st_qcmp_off);
    for (i = 0; i < s.nrec; i++) {
        if (s.recs[i].t.begin != cursor) {
            rc = TK_ST_E_LAYOUT;
            goto fail;
        }
        cursor = s.recs[i].t.end;
    }
    if (cursor != data_len) {
        rc = TK_ST_E_LAYOUT;
        goto fail;
    }
    st = (tk_st_t*)st_alloc(sizeof *st);
    if (!st) {
        rc = TK_ENOMEM;
        goto fail;
    }
    memset(st, 0, sizeof *st);
    st->t = (tk_st_tensor_t*)st_alloc((s.nrec ? s.nrec : 1) * sizeof *st->t);
    st->by_name = (uint32_t*)st_alloc((s.nrec ? s.nrec : 1) * sizeof(uint32_t));
    if (!st->t || !st->by_name) {
        rc = TK_ENOMEM;
        goto fail;
    }
    nm = (st_nm_t*)st_alloc((s.nrec ? s.nrec : 1) * sizeof *nm);
    if (!nm) {
        rc = TK_ENOMEM;
        goto fail;
    }
    for (i = 0; i < s.nrec; i++) {
        nm[i].p = s.pool + s.recs[i].name.off;
        nm[i].n = s.recs[i].name.len;
        nm[i].i = (uint32_t)i;
    }
    if (s.nrec > 1)
        qsort(nm, s.nrec, sizeof *nm, st_qcmp_nm);
    for (i = 1; i < s.nrec; i++)
        if (st_cmp_str(nm[i - 1].p, nm[i - 1].n, nm[i].p, nm[i].n) == 0) {
            rc = TK_ST_E_DUPLICATE;
            goto fail;
        }
    for (i = 0; i < s.nrec; i++)
        st->by_name[i] = nm[i].i;
    tk_free_hook(nm);
    nm = NULL;
    st->data = buf + 8 + hl;
    st->data_len = (size_t)data_len;
    st->n = s.nrec;
    st->pool = s.pool;
    st->pool_len = s.pool_len;
    st->pool_cap = s.pool_cap;
    st->meta = s.meta;
    st->nmeta = s.nmeta;
    s.pool = NULL;
    s.meta = NULL;
    for (i = 0; i < s.nrec; i++) {
        st->t[i] = s.recs[i].t;
        st->t[i].name = st->pool + s.recs[i].name.off;
        st->t[i].name_len = s.recs[i].name.len;
    }
    tk_free_hook(s.recs);
    *out = st;
    return TK_OK;
fail:
    tk_free_hook(nm);
    tk_free_hook(s.pool);
    tk_free_hook(s.recs);
    tk_free_hook(s.meta);
    if (st) {
        tk_free_hook(st->t);
        tk_free_hook(st->by_name);
        tk_free_hook(st);
    }
    return rc;
}

size_t tk_st_count(const tk_st_t* st)
{
    return st ? st->n : 0;
}

const tk_st_tensor_t* tk_st_at(const tk_st_t* st, size_t i)
{
    return st && i < st->n ? &st->t[i] : NULL;
}

const tk_st_tensor_t* tk_st_find(const tk_st_t* st, const char* name, size_t name_len)
{
    size_t lo = 0, hi;
    if (!st || (!name && name_len))
        return NULL;
    hi = st->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const tk_st_tensor_t* t = &st->t[st->by_name[mid]];
        size_t n = t->name_len < name_len ? t->name_len : name_len;
        int c = memcmp(t->name, name, n);
        if (c == 0)
            c = t->name_len < name_len ? -1 : t->name_len > name_len;
        if (c == 0)
            return t;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

const uint8_t* tk_st_data(const tk_st_t* st, const tk_st_tensor_t* t)
{
    return st && t ? st->data + t->begin : NULL;
}

size_t tk_st_meta_count(const tk_st_t* st)
{
    return st ? st->nmeta : 0;
}

int tk_st_meta_at(const tk_st_t* st, size_t i, const char** key, size_t* klen, const char** val, size_t* vlen)
{
    if (!st || i >= st->nmeta)
        return TK_EINVAL;
    *key = st->pool + st->meta[i].k.off;
    *klen = st->meta[i].k.len;
    *val = st->pool + st->meta[i].v.off;
    *vlen = st->meta[i].v.len;
    return TK_OK;
}

// Shared by refs; tk_st_file_release at 0 frees st and unmaps or frees map; st indexes into map
struct tk_st_file {
    // refs: 1 from tk_st_file_open + 1 per tk_st_file_retain (nn tensors, async jobs)
    atomic_int refs;
    // map: mmap of the file when mapped, else a tk_alloc_hook copy; owned by f
    void* map;
    size_t len;
    int mapped;
    tk_st_t* st;
};

int tk_st_file_open(const char* path, int copy, tk_st_file_t** out, int* err)
{
    int fd, rc;
    struct stat sb;
    tk_st_file_t* f;
    if (err)
        *err = 0;
    if (!out || !path)
        return TK_EINVAL;
    *out = NULL;
    fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        if (err)
            *err = errno;
        return TK_EINVAL;
    }
    if (fstat(fd, &sb) != 0) {
        if (err)
            *err = errno;
        close(fd);
        return TK_EINVAL;
    }
    if (!S_ISREG(sb.st_mode)) {
        if (err)
            *err = S_ISDIR(sb.st_mode) ? EISDIR : EINVAL;
        close(fd);
        return TK_EINVAL;
    }
    if ((uint64_t)sb.st_size > ST_MAX_FILE || (uint64_t)sb.st_size > (uint64_t)SIZE_MAX / 2) {
        close(fd);
        return TK_ST_E_SIZE;
    }
    if (sb.st_size < 8) {
        close(fd);
        return TK_ST_E_SHORT;
    }
    f = (tk_st_file_t*)st_alloc(sizeof *f);
    if (!f) {
        close(fd);
        return TK_ENOMEM;
    }
    memset(f, 0, sizeof *f);
    atomic_init(&f->refs, 1);
    f->len = (size_t)sb.st_size;
    if (copy) {
        size_t done = 0;
        f->map = tk_alloc_hook(64, (f->len + 63u) & ~(size_t)63u);
        if (!f->map) {
            close(fd);
            tk_free_hook(f);
            return TK_ENOMEM;
        }
        while (done < f->len) {
            ssize_t r = pread(fd, (uint8_t*)f->map + done, f->len - done, (off_t)done);
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0) {
                if (err)
                    *err = r < 0 ? errno : EIO;
                close(fd);
                tk_free_hook(f->map);
                tk_free_hook(f);
                return TK_EINVAL;
            }
            done += (size_t)r;
        }
    } else {
        f->map = mmap(NULL, f->len, PROT_READ, MAP_PRIVATE, fd, 0);
        if (f->map == MAP_FAILED) {
            if (err)
                *err = errno;
            close(fd);
            tk_free_hook(f);
            return TK_ENOMEM;
        }
        f->mapped = 1;
    }
    close(fd);
    rc = tk_st_parse((const uint8_t*)f->map, f->len, &f->st);
    if (rc) {
        if (f->mapped)
            munmap(f->map, f->len);
        else
            tk_free_hook(f->map);
        tk_free_hook(f);
        return rc;
    }
    *out = f;
    return TK_OK;
}

tk_st_file_t* tk_st_file_retain(tk_st_file_t* f)
{
    if (f)
        atomic_fetch_add_explicit(&f->refs, 1, memory_order_relaxed);
    return f;
}

void tk_st_file_release(tk_st_file_t* f)
{
    if (!f)
        return;
    if (atomic_fetch_sub_explicit(&f->refs, 1, memory_order_acq_rel) != 1)
        return;
    tk_st_free(f->st);
    if (f->mapped)
        munmap(f->map, f->len);
    else
        tk_free_hook(f->map);
    tk_free_hook(f);
}

const tk_st_t* tk_st_file_st(const tk_st_file_t* f)
{
    return f ? f->st : NULL;
}

const uint8_t* tk_st_file_bytes(const tk_st_file_t* f, size_t* len)
{
    if (len)
        *len = f ? f->len : 0;
    return f ? (const uint8_t*)f->map : NULL;
}
