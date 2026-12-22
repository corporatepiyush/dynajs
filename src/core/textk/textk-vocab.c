#include "textk-int.h"

#include <time.h>

typedef struct {
    uint32_t* off;
    uint32_t* rank;
    uint16_t* len;
    size_t n;
    size_t cap;
} tk_tmp_t;

static int tk_b64val(uint8_t c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

int tk_b64decode(const uint8_t* p, size_t n, uint8_t* out, size_t* outn)
{
    size_t i, o = 0;
    if (n == 0 || (n & 3u) != 0)
        return -1;
    for (i = 0; i < n; i += 4) {
        int a = tk_b64val(p[i]), b = tk_b64val(p[i + 1]), c, d;
        int last = i + 4 == n;
        if (a < 0 || b < 0)
            return -1;
        if (last && p[i + 2] == '=') {
            if (p[i + 3] != '=' || (b & 15) != 0)
                return -1;
            out[o++] = (uint8_t)((a << 2) | (b >> 4));
            break;
        }
        c = tk_b64val(p[i + 2]);
        if (c < 0)
            return -1;
        if (last && p[i + 3] == '=') {
            if ((c & 3) != 0)
                return -1;
            out[o++] = (uint8_t)((a << 2) | (b >> 4));
            out[o++] = (uint8_t)(((b & 15) << 4) | (c >> 2));
            break;
        }
        d = tk_b64val(p[i + 3]);
        if (d < 0)
            return -1;
        out[o++] = (uint8_t)((a << 2) | (b >> 4));
        out[o++] = (uint8_t)(((b & 15) << 4) | (c >> 2));
        out[o++] = (uint8_t)(((c & 3) << 6) | d);
    }
    *outn = o;
    return 0;
}

static void tk_tmp_free(tk_tmp_t* t)
{
    dyn_tk_free(t->off);
    dyn_tk_free(t->rank);
    dyn_tk_free(t->len);
}

static int tk_tmp_push(tk_tmp_t* t, uint32_t off, size_t len, uint32_t rank)
{
    if (t->n == t->cap) {
        size_t c = t->cap ? t->cap * 2 : 1024;
        uint32_t* a = dyn_tk_realloc(t->off, c * sizeof *a);
        uint32_t* b;
        uint16_t* l;
        if (!a)
            return -1;
        t->off = a;
        b = dyn_tk_realloc(t->rank, c * sizeof *b);
        if (!b)
            return -1;
        t->rank = b;
        l = dyn_tk_realloc(t->len, c * sizeof *l);
        if (!l)
            return -1;
        t->len = l;
        t->cap = c;
    }
    t->off[t->n] = off;
    t->len[t->n] = (uint16_t)len;
    t->rank[t->n] = rank;
    t->n++;
    return 0;
}

uint32_t tk_lookup(const struct dyn_tk_vocab* v, const uint8_t* p, size_t n)
{
    uint32_t i;
    if (n == 0 || n > v->maxlen)
        return TK_NONE;
    i = (uint32_t)tk_hash(v->seed, p, n) & v->mask;
    for (;;) {
        uint32_t id = v->slots[i];
        if (id == TK_NONE)
            return TK_NONE;
        if (v->len[id] == n && memcmp(v->blob + v->off[id], p, n) == 0)
            return id;
        i = (i + 1u) & v->mask;
    }
}

static void tk_vocab_free(struct dyn_tk_vocab* v)
{
    dyn_tk_free(v->blob);
    dyn_tk_free(v->off);
    dyn_tk_free(v->len);
    dyn_tk_free(v->slots);
    dyn_tk_free(v->sp_id);
    dyn_tk_free(v->sp_off);
    dyn_tk_free(v->sp_len);
    dyn_tk_free(v);
}

static int tk_fail(dyn_tk_err_t* err, int code, size_t line, size_t offset)
{
    if (err) {
        err->code = code;
        err->line = line;
        err->offset = offset;
    }
    return code;
}

static int tk_parse_lines(const uint8_t* data, size_t n, uint8_t** blob, size_t* bloblen, tk_tmp_t* t, dyn_tk_err_t* err)
{
    size_t i = 0, line = 0, cap = 0, bl = 0;
    uint8_t* b = NULL;
    while (i < n) {
        size_t ls = i, le, ts, te, rs, re, dl;
        uint64_t rank = 0;
        line++;
        while (i < n && data[i] != '\n')
            i++;
        le = i;
        if (i < n)
            i++;
        if (le > ls && data[le - 1] == '\r')
            le--;
        if (le == ls)
            continue;
        ts = ls;
        te = ts;
        while (te < le && data[te] != ' ' && data[te] != '\t')
            te++;
        rs = te;
        while (rs < le && (data[rs] == ' ' || data[rs] == '\t'))
            rs++;
        re = rs;
        while (re < le && data[re] >= '0' && data[re] <= '9') {
            rank = rank * 10 + (uint64_t)(data[re] - '0');
            if (rank > DYN_TK_MAX_ID) {
                dyn_tk_free(b);
                return tk_fail(err, DYN_TK_E_LIMIT, line, 0);
            }
            re++;
        }
        while (re < le && (data[re] == ' ' || data[re] == '\t'))
            re++;
        if (te == ts || rs == te || rs == le || re != le || (te - ts) > 2 * (DYN_TK_MAX_TOKEN_LEN + 3)) {
            dyn_tk_free(b);
            return tk_fail(err, DYN_TK_E_FORMAT, line, 0);
        }
        if (bl + (te - ts) > UINT32_MAX - 8) {
            dyn_tk_free(b);
            return tk_fail(err, DYN_TK_E_LIMIT, line, 0);
        }
        if (bl + (te - ts) > cap) {
            size_t c = cap ? cap * 2 : 65536;
            uint8_t* nb;
            while (c < bl + (te - ts))
                c *= 2;
            nb = dyn_tk_realloc(b, c);
            if (!nb) {
                dyn_tk_free(b);
                return tk_fail(err, DYN_TK_E_NOMEM, line, 0);
            }
            b = nb;
            cap = c;
        }
        if (tk_b64decode(data + ts, te - ts, b + bl, &dl) != 0 || dl == 0 || dl > DYN_TK_MAX_TOKEN_LEN) {
            dyn_tk_free(b);
            return tk_fail(err, DYN_TK_E_FORMAT, line, 0);
        }
        if (tk_tmp_push(t, (uint32_t)bl, dl, (uint32_t)rank) != 0) {
            dyn_tk_free(b);
            return tk_fail(err, DYN_TK_E_NOMEM, line, 0);
        }
        bl += dl;
    }
    *blob = b;
    *bloblen = bl;
    return 0;
}

static int tk_hash_build(struct dyn_tk_vocab* v, const tk_tmp_t* t, dyn_tk_err_t* err)
{
    uint32_t cap = 16, k;
    while ((size_t)cap < 2 * t->n)
        cap *= 2;
    v->slots = dyn_tk_malloc((size_t)cap * sizeof *v->slots);
    if (!v->slots)
        return tk_fail(err, DYN_TK_E_NOMEM, 0, 0);
    memset(v->slots, 0xFF, (size_t)cap * sizeof *v->slots);
    v->mask = cap - 1u;
    v->maxlen = 0;
    for (k = 0; k < t->n; k++)
        if (t->len[k] > v->maxlen)
            v->maxlen = t->len[k];
    for (k = 0; k < t->n; k++) {
        uint32_t id = t->rank[k];
        uint32_t i;
        if (tk_lookup(v, v->blob + t->off[k], t->len[k]) != TK_NONE)
            return tk_fail(err, DYN_TK_E_DUP, (size_t)k + 1, 0);
        i = (uint32_t)tk_hash(v->seed, v->blob + t->off[k], t->len[k]) & v->mask;
        while (v->slots[i] != TK_NONE)
            i = (i + 1u) & v->mask;
        v->slots[i] = id;
    }
    return 0;
}

static int tk_specials(struct dyn_tk_vocab* v, const dyn_tk_special_t* sp, size_t nsp, dyn_tk_err_t* err)
{
    size_t i, j, add = 0;
    uint8_t* nb;
    if (nsp == 0)
        return 0;
    for (i = 0; i < nsp; i++) {
        if (!sp[i].text || sp[i].len == 0 || sp[i].len > DYN_TK_MAX_TOKEN_LEN)
            return tk_fail(err, DYN_TK_E_ARG, i + 1, 0);
        if (sp[i].id > DYN_TK_MAX_ID)
            return tk_fail(err, DYN_TK_E_LIMIT, i + 1, 0);
        if (v->len[sp[i].id] != 0)
            return tk_fail(err, DYN_TK_E_DUP, i + 1, 0);
        for (j = 0; j < i; j++)
            if (sp[j].id == sp[i].id || (sp[j].len == sp[i].len && memcmp(sp[j].text, sp[i].text, sp[i].len) == 0))
                return tk_fail(err, DYN_TK_E_DUP, i + 1, 0);
        add += sp[i].len;
    }
    if (v->bloblen + add > UINT32_MAX - 8)
        return tk_fail(err, DYN_TK_E_LIMIT, 0, 0);
    nb = dyn_tk_realloc(v->blob, v->bloblen + add);
    if (!nb)
        return tk_fail(err, DYN_TK_E_NOMEM, 0, 0);
    v->blob = nb;
    v->sp_id = dyn_tk_malloc(nsp * sizeof *v->sp_id);
    v->sp_off = dyn_tk_malloc(nsp * sizeof *v->sp_off);
    v->sp_len = dyn_tk_malloc(nsp * sizeof *v->sp_len);
    if (!v->sp_id || !v->sp_off || !v->sp_len)
        return tk_fail(err, DYN_TK_E_NOMEM, 0, 0);
    for (i = 0; i < nsp; i++) {
        memcpy(v->blob + v->bloblen, sp[i].text, sp[i].len);
        v->sp_id[i] = sp[i].id;
        v->sp_off[i] = (uint32_t)v->bloblen;
        v->sp_len[i] = (uint16_t)sp[i].len;
        v->off[sp[i].id] = (uint32_t)v->bloblen;
        v->len[sp[i].id] = (uint16_t)sp[i].len;
        v->sp_fb[sp[i].text[0]] = 1;
        v->bloblen += sp[i].len;
        v->nsp++;
    }
    return 0;
}

dyn_tk_vocab_t* dyn_tk_vocab_parse(const uint8_t* data, size_t n, int pattern, const dyn_tk_special_t* sp, size_t nsp, dyn_tk_err_t* err)
{
    struct dyn_tk_vocab* v = NULL;
    tk_tmp_t t;
    uint32_t k, maxid = 0;
    uint8_t* blob = NULL;
    size_t bloblen = 0;
    int b;
    memset(&t, 0, sizeof t);
    if (err)
        memset(err, 0, sizeof *err);
    if ((pattern != DYN_TK_PAT_CL100K && pattern != DYN_TK_PAT_O200K) || (!data && n) || (nsp && !sp)) {
        tk_fail(err, DYN_TK_E_ARG, 0, 0);
        return NULL;
    }
    if (nsp > DYN_TK_MAX_SPECIALS) {
        tk_fail(err, DYN_TK_E_LIMIT, 0, 0);
        return NULL;
    }
    if (tk_parse_lines(data, n, &blob, &bloblen, &t, err) != 0) {
        tk_tmp_free(&t);
        return NULL;
    }
    if (t.n == 0) {
        tk_fail(err, DYN_TK_E_BYTES, 0, 0);
        goto fail;
    }
    v = dyn_tk_malloc(sizeof *v);
    if (!v) {
        tk_fail(err, DYN_TK_E_NOMEM, 0, 0);
        goto fail;
    }
    memset(v, 0, sizeof *v);
    atomic_init(&v->refs, 1);
    v->seed = ((uint64_t)(uintptr_t)v * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)time(NULL) << 20) ^ (uint64_t)clock();
    v->pattern = pattern;
    v->blob = blob;
    v->bloblen = bloblen;
    blob = NULL;
    v->nrank = (uint32_t)t.n;
    for (k = 0; k < t.n; k++)
        if (t.rank[k] > maxid)
            maxid = t.rank[k];
    for (k = 0; k < nsp; k++)
        if (sp[k].id > maxid && sp[k].id <= DYN_TK_MAX_ID)
            maxid = sp[k].id;
    v->size = maxid + 1u;
    if ((size_t)v->size > 2 * t.n + 4096u) {
        tk_fail(err, DYN_TK_E_LIMIT, 0, 0);
        goto fail;
    }
    v->off = dyn_tk_malloc((size_t)v->size * sizeof *v->off);
    v->len = dyn_tk_malloc((size_t)v->size * sizeof *v->len);
    if (!v->off || !v->len) {
        tk_fail(err, DYN_TK_E_NOMEM, 0, 0);
        goto fail;
    }
    memset(v->off, 0, (size_t)v->size * sizeof *v->off);
    memset(v->len, 0, (size_t)v->size * sizeof *v->len);
    for (k = 0; k < t.n; k++) {
        if (v->len[t.rank[k]] != 0) {
            tk_fail(err, DYN_TK_E_DUP, (size_t)k + 1, 0);
            goto fail;
        }
        v->off[t.rank[k]] = t.off[k];
        v->len[t.rank[k]] = t.len[k];
    }
    if (tk_hash_build(v, &t, err) != 0)
        goto fail;
    for (b = 0; b < 256; b++) {
        uint8_t byte = (uint8_t)b;
        v->byte_id[b] = tk_lookup(v, &byte, 1);
        if (v->byte_id[b] == TK_NONE) {
            tk_fail(err, DYN_TK_E_BYTES, 0, (size_t)b);
            goto fail;
        }
    }
    if (tk_specials(v, sp, nsp, err) != 0)
        goto fail;
    tk_tmp_free(&t);
    return v;
fail:
    tk_tmp_free(&t);
    dyn_tk_free(blob);
    if (v)
        tk_vocab_free(v);
    return NULL;
}

dyn_tk_vocab_t* dyn_tk_vocab_ref(dyn_tk_vocab_t* v)
{
    atomic_fetch_add_explicit(&v->refs, 1, memory_order_relaxed);
    return v;
}

void dyn_tk_vocab_unref(dyn_tk_vocab_t* v)
{
    if (v && atomic_fetch_sub_explicit(&v->refs, 1, memory_order_acq_rel) == 1)
        tk_vocab_free(v);
}

uint32_t dyn_tk_vocab_size(const dyn_tk_vocab_t* v)
{
    return v->size;
}

uint32_t dyn_tk_vocab_ranks(const dyn_tk_vocab_t* v)
{
    return v->nrank;
}

int dyn_tk_vocab_pattern(const dyn_tk_vocab_t* v)
{
    return v->pattern;
}

size_t dyn_tk_vocab_nspecial(const dyn_tk_vocab_t* v)
{
    return v->nsp;
}

int dyn_tk_vocab_special(const dyn_tk_vocab_t* v, size_t i, const uint8_t** text, size_t* len, uint32_t* id)
{
    if (i >= v->nsp)
        return DYN_TK_E_ARG;
    *text = v->blob + v->sp_off[i];
    *len = v->sp_len[i];
    *id = v->sp_id[i];
    return 0;
}

int dyn_tk_token_bytes(const dyn_tk_vocab_t* v, uint32_t id, const uint8_t** p, size_t* n)
{
    if (id >= v->size || v->len[id] == 0)
        return DYN_TK_E_ID;
    *p = v->blob + v->off[id];
    *n = v->len[id];
    return 0;
}

int dyn_tk_decode_size(const dyn_tk_vocab_t* v, const uint32_t* ids, size_t n, size_t* total, size_t* bad)
{
    size_t i, sum = 0;
    for (i = 0; i < n; i++) {
        uint32_t id = ids[i];
        if (id >= v->size || v->len[id] == 0) {
            if (bad)
                *bad = i;
            return DYN_TK_E_ID;
        }
        sum += v->len[id];
    }
    *total = sum;
    return 0;
}

void dyn_tk_decode_into(const dyn_tk_vocab_t* v, const uint32_t* ids, size_t n, uint8_t* out)
{
    size_t i;
    for (i = 0; i < n; i++) {
        size_t l = v->len[ids[i]];
        memcpy(out, v->blob + v->off[ids[i]], l);
        out += l;
    }
}
