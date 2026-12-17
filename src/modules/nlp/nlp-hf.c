#include "nlp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NLP)

static const char* const nlp_hf_opt_keys[] = { "addSpecialTokens", "maxLength", "truncateSide", "padTo", "padSide", "padding", "pair", "truncation", "offsets" };
static const char* const nlp_hf_matrix_keys[] = { "addSpecialTokens", "maxLength", "truncateSide", "padTo", "padSide", "padding", "truncation", "offsets" };
static const char* const nlp_hf_from_keys[] = { "unused" };

NlpHf* nlp_hf_ref(NlpHf* h)
{
    atomic_fetch_add_explicit(&h->refs, 1, memory_order_relaxed);
    return h;
}

void nlp_hf_unref(NlpHf* h)
{
    if (!h)
        return;
    if (atomic_fetch_sub_explicit(&h->refs, 1, memory_order_acq_rel) == 1) {
        dyn_tk_hf_free(h->h);
        free(h);
    }
}

const char* nlp_hf_model(const NlpHf* h)
{
    int m = dyn_tk_hf_model(h->h);
    return m == 1 ? "wordpiece" : m == 2 ? "unigram" : "bpe";
}

JSValue nlp_typed(JSContext* ctx, void* p, size_t bytes, JSTypedArrayEnum type)
{
    static const uint8_t zero;
    JSValue ab, out;
    JSValueConst ta[3];
    if (bytes == 0) {
        free(p);
        ab = JS_NewArrayBufferCopy(ctx, &zero, 0);
    } else {
        ab = dyn_nat_ab_take(ctx, p, bytes);
    }
    if (JS_IsException(ab))
        return ab;
    ta[0] = ab;
    ta[1] = JS_UNDEFINED;
    ta[2] = JS_UNDEFINED;
    out = JS_NewTypedArray(ctx, 3, ta, type);
    JS_FreeValue(ctx, ab);
    return out;
}

static JSValue nlp_hf_throw(JSContext* ctx, const char* who, const dyn_tk_hferr_t* e)
{
    switch (e->code) {
    case DYN_TK_E_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case DYN_TK_E_UTF8:
        return JS_ThrowRangeError(ctx, "%s: tokenizer.json is not valid UTF-8 (bad byte at offset %zu)", who, e->offset);
    case DYN_TK_E_LIMIT:
        return JS_ThrowRangeError(ctx, "%s: %s (a parser or vocabulary limit was exceeded)", who, e->what);
    case DYN_TK_E_ID:
        return JS_ThrowRangeError(ctx, "%s: %s", who, e->what[0] ? e->what : "the unk token is not in the vocabulary");
    default:
        if (strncmp(e->what, "unsupported", 11) == 0)
            return JS_ThrowTypeError(ctx, "%s: %s", who, e->what);
        return JS_ThrowSyntaxError(ctx, "%s: %s (offset %zu)", who, e->what, e->offset);
    }
}

JSValue nlp_hf_wrap(JSContext* ctx, dyn_tk_hf_t* h)
{
    NlpTok* tok = (NlpTok*)calloc(1, sizeof *tok);
    NlpHf* w = (NlpHf*)calloc(1, sizeof *w);
    if (!tok || !w) {
        free(tok);
        free(w);
        dyn_tk_hf_free(h);
        return JS_ThrowOutOfMemory(ctx);
    }
    atomic_init(&w->refs, 1);
    w->h = h;
    tok->hf = w;
    return dyn_res_wrap(ctx, JS_UNDEFINED, dyn_nlp_class_id, tok, nlp_tok_free);
}

typedef struct {
    uint8_t* data;
    size_t n;
    char* path;
    dyn_tk_hf_t* h;
    dyn_tk_hferr_t err;
    int io;
} NlpLoad;

static void nlp_load_free(NlpLoad* l)
{
    if (!l)
        return;
    free(l->data);
    free(l->path);
    dyn_tk_hf_free(l->h);
    free(l);
}

static int nlp_load_work(NlpLoad* l)
{
    if (l->path) {
        FILE* f = fopen(l->path, "rb");
        size_t cap = 0, len = 0;
        uint8_t* b = NULL;
        if (!f) {
            l->io = 1;
            return 0;
        }
        for (;;) {
            size_t r, want;
            if (len == cap) {
                size_t c = cap ? cap * 2 : (size_t)1 << 20;
                uint8_t* nb;
                if (c > NLP_MAX_JSON + 1)
                    c = NLP_MAX_JSON + 1;
                if (len >= c) {
                    free(b);
                    fclose(f);
                    l->io = 2;
                    return 0;
                }
                nb = (uint8_t*)realloc(b, c);
                if (!nb) {
                    free(b);
                    fclose(f);
                    l->io = 3;
                    return 0;
                }
                b = nb;
                cap = c;
            }
            want = cap - len;
            r = fread(b + len, 1, want, f);
            len += r;
            if (r < want)
                break;
        }
        if (ferror(f))
            l->io = 4;
        fclose(f);
        if (l->io) {
            free(b);
            return 0;
        }
        l->data = b;
        l->n = len;
    }
    l->h = dyn_tk_hf_load(l->data, l->n, &l->err);
    return 0;
}

static JSValue nlp_load_finish(JSContext* ctx, NlpLoad* l, const char* who)
{
    JSValue res;
    if (l->io == 1)
        res = JS_ThrowInternalError(ctx, "%s: cannot open \"%s\"", who, l->path);
    else if (l->io == 2)
        res = JS_ThrowRangeError(ctx, "%s: the file is larger than %zu MiB", who, (size_t)(NLP_MAX_JSON >> 20));
    else if (l->io == 3)
        res = JS_ThrowOutOfMemory(ctx);
    else if (l->io)
        res = JS_ThrowInternalError(ctx, "%s: cannot read \"%s\"", who, l->path);
    else if (!l->h)
        res = nlp_hf_throw(ctx, who, &l->err);
    else {
        dyn_tk_hf_t* h = l->h;
        l->h = NULL;
        res = nlp_hf_wrap(ctx, h);
    }
    return res;
}

static JSValue nlp_load_entry(JSContext* ctx, void* arg)
{
    NlpLoad* l = (NlpLoad*)arg;
    JSValue res;
    (void)DYN_OFFLOAD_CPU(nlp_load_work(l));
    res = nlp_load_finish(ctx, l, "Tokenizer.fromJSONOffload");
    nlp_load_free(l);
    return res;
}

static JSValue nlp_hf_from_json_do(JSContext* ctx, JSValueConst opts, JSValueConst src, int magic, const char* who)
{
    const uint8_t* data = NULL;
    size_t dn = 0;
    uint8_t* own = NULL;
    JSValue hold = JS_UNDEFINED, res;
    NlpLoad* l;
    if (!JS_IsUndefined(opts) && !JS_IsObject(opts))
        return JS_ThrowTypeError(ctx, "%s: options must be an object", who);
    if (JS_IsObject(opts) && dyn_opts_strict(ctx, opts, nlp_hf_from_keys, 0))
        return JS_EXCEPTION;
    if (magic == 0) {
        NlpLoad ll;
        if (nlp_source(ctx, src, who, &data, &dn, &own, &hold, NLP_MAX_JSON) < 0)
            return JS_EXCEPTION;
        memset(&ll, 0, sizeof ll);
        ll.data = (uint8_t*)(uintptr_t)data;
        ll.n = dn;
        nlp_load_work(&ll);
        if (!ll.h)
            res = nlp_hf_throw(ctx, who, &ll.err);
        else
            res = nlp_hf_wrap(ctx, ll.h);
        JS_FreeValue(ctx, hold);
        free(own);
        return res;
    }
    l = (NlpLoad*)calloc(1, sizeof *l);
    if (!l)
        return JS_ThrowOutOfMemory(ctx);
    if (JS_IsString(src)) {
        size_t pl;
        const char* path = JS_ToCStringLenUTF8(ctx, &pl, src);
        if (!path) {
            free(l);
            return JS_EXCEPTION;
        }
        if (strlen(path) != pl || pl == 0) {
            JS_FreeCString(ctx, path);
            free(l);
            return JS_ThrowTypeError(ctx, "%s: the path must be a non-empty string without NUL bytes", who);
        }
        l->path = strdup(path);
        JS_FreeCString(ctx, path);
        if (!l->path) {
            free(l);
            return JS_ThrowOutOfMemory(ctx);
        }
    } else {
        if (nlp_source(ctx, src, who, &data, &dn, &own, &hold, NLP_MAX_JSON) < 0) {
            free(l);
            return JS_EXCEPTION;
        }
        l->data = (uint8_t*)malloc(dn ? dn : 1);
        if (!l->data) {
            nlp_load_free(l);
            JS_FreeValue(ctx, hold);
            free(own);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(l->data, data, dn);
        l->n = dn;
        JS_FreeValue(ctx, hold);
        free(own);
    }
    res = dyn_fiber_start(ctx, nlp_load_entry, l);
    if (JS_IsException(res))
        nlp_load_free(l);
    return res;
}

JSValue nlp_hf_from_json(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const who[] = { "Tokenizer.fromJSON", "Tokenizer.fromJSONOffload" };
    JSValue res;
    (void)this_val;
    res = nlp_hf_from_json_do(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, argc > 0 ? argv[0] : JS_UNDEFINED, magic, who[magic]);
    if (magic == 1 && JS_IsException(res))
        return nlp_reject(ctx);
    return res;
}

static int nlp_hf_side(JSContext* ctx, JSValue v, const char* who, const char* name, int* left)
{
    const char* s;
    size_t n;
    int ok = 0;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be \"left\" or \"right\"", who, name);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return -1;
    if (n == 4 && memcmp(s, "left", 4) == 0) {
        *left = 1;
        ok = 1;
    } else if (n == 5 && memcmp(s, "right", 5) == 0) {
        *left = 0;
        ok = 1;
    }
    JS_FreeCString(ctx, s);
    if (!ok) {
        JS_ThrowRangeError(ctx, "%s: %s must be \"left\" or \"right\"", who, name);
        return -1;
    }
    return 0;
}

static int nlp_hf_len(JSContext* ctx, JSValue v, const char* who, const char* name, uint32_t* out)
{
    int64_t x;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_ToInt64(ctx, &x, v) < 0)
        return -1;
    if (x < 1 || x > 0x1000000) {
        JS_ThrowRangeError(ctx, "%s: %s must be an integer in [1, 2^24]", who, name);
        return -1;
    }
    *out = (uint32_t)x;
    return 0;
}

static void nlp_hf_opts_free(JSContext* ctx, NlpHfOpts* r)
{
    JS_FreeValue(ctx, r->pair);
    r->pair = JS_UNDEFINED;
}

int nlp_hf_opts(JSContext* ctx, JSValueConst o, const char* who, int mode, NlpHfOpts* r)
{
    JSValue v[countof(nlp_hf_opt_keys)];
    int i, rc = -1, batch = mode & 1, matrix = mode & 4;
    const int nkeys = matrix ? 9 : 8;
    memset(r, 0, sizeof *r);
    r->pair = JS_UNDEFINED;
    r->add_special = 1;
    if (JS_IsUndefined(o))
        return 0;
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    if (dyn_opts_strict(ctx, o, matrix ? nlp_hf_matrix_keys : nlp_hf_opt_keys, 8))
        return -1;
    for (i = 0; i < (int)countof(v); i++)
        v[i] = JS_UNDEFINED;
    for (i = 0; i < nkeys; i++) {
        if (matrix && i == 6)
            continue;
        v[i] = JS_GetPropertyStr(ctx, o, nlp_hf_opt_keys[i]);
        if (JS_IsException(v[i]))
            goto out;
    }
    if (!JS_IsUndefined(v[0])) {
        int b = JS_ToBool(ctx, v[0]);
        if (b < 0)
            goto out;
        r->add_special = b;
    }
    if (nlp_hf_len(ctx, v[1], who, "maxLength", &r->max_len) < 0 || nlp_hf_side(ctx, v[2], who, "truncateSide", &r->trunc_left) < 0 ||
        nlp_hf_len(ctx, v[3], who, "padTo", &r->pad_to) < 0 || nlp_hf_side(ctx, v[4], who, "padSide", &r->pad_left) < 0)
        goto out;
    if (matrix && !JS_IsUndefined(v[5]) && !JS_IsString(v[5])) {
        JS_ThrowTypeError(ctx, "%s: padding must be \"longest\" (the matrix is always padded)", who);
        goto out;
    }
    if (JS_IsBool(v[5]) && !JS_VALUE_GET_BOOL(v[5])) {
        r->no_pad = 1;
    } else if (!JS_IsUndefined(v[5])) {
        const char* s;
        size_t n;
        if (!JS_IsString(v[5])) {
            JS_ThrowTypeError(ctx, "%s: padding must be \"longest\" or false", who);
            goto out;
        }
        if (!batch) {
            JS_ThrowTypeError(ctx, "%s: padding \"longest\" applies to encodeBatch only; use padTo for one text", who);
            goto out;
        }
        if (!(s = JS_ToCStringLen(ctx, &n, v[5])))
            goto out;
        if (n == 7 && memcmp(s, "longest", 7) == 0) {
            r->pad_longest = 1;
        } else {
            JS_FreeCString(ctx, s);
            JS_ThrowRangeError(ctx, "%s: padding must be \"longest\" or false", who);
            goto out;
        }
        JS_FreeCString(ctx, s);
    }
    if (JS_IsBool(v[7]) && !JS_VALUE_GET_BOOL(v[7])) {
        r->no_trunc = 1;
    } else if (!JS_IsUndefined(v[7])) {
        JS_ThrowTypeError(ctx, "%s: truncation must be false or absent", who);
        goto out;
    }
    if (r->no_trunc && r->max_len) {
        JS_ThrowTypeError(ctx, "%s: maxLength cannot be combined with truncation: false", who);
        goto out;
    }
    if (r->no_pad && r->pad_to) {
        JS_ThrowTypeError(ctx, "%s: padTo cannot be combined with padding: false", who);
        goto out;
    }
    r->trunc_left_set = !JS_IsUndefined(v[2]);
    r->pad_left_set = !JS_IsUndefined(v[4]);
    if (!JS_IsUndefined(v[6])) {
        if (mode & 2) {
            JS_ThrowTypeError(ctx, "%s: pair applies to encode, count, encodeFull and encodeInto only", who);
            goto out;
        }
        r->pair = JS_DupValue(ctx, v[6]);
    }
    if (!JS_IsUndefined(v[8])) {
        int b = JS_ToBool(ctx, v[8]);
        if (b < 0)
            goto out;
        r->want_offsets = b;
    }
    rc = 0;
out:
    for (i = 0; i < (int)countof(v); i++)
        JS_FreeValue(ctx, v[i]);
    return rc;
}

void nlp_hf_apply(const NlpHfOpts* so, dyn_tk_hfopt_t* o)
{
    o->add_special = so->add_special;
    o->max_len = so->max_len;
    o->trunc_left = so->trunc_left;
    o->trunc_side_set = so->trunc_left_set;
    o->pad_to = so->pad_to;
    o->pad_left = so->pad_left;
    o->pad_side_set = so->pad_left_set;
    o->no_trunc = so->no_trunc;
    o->no_pad = so->no_pad;
}

JSValue nlp_hf_rc(JSContext* ctx, const char* who, int rc)
{
    switch (rc) {
    case DYN_TK_E_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case DYN_TK_E_UNK:
        return JS_ThrowRangeError(ctx, "%s: a piece has no tokenization and the model has no unk token", who);
    case DYN_TK_E_ARG:
        return JS_ThrowTypeError(ctx, "%s: the tokenizer.json has no pair template (post_processor)", who);
    case DYN_TK_E_TRUNC:
        return JS_ThrowRangeError(ctx, "%s: truncation cannot remove enough tokens from the sequence its strategy allows", who);
    case DYN_TK_E_LIMIT:
        return JS_ThrowRangeError(ctx, "%s: the text is too long (offsets are 32-bit)", who);
    default:
        return JS_ThrowInternalError(ctx, "%s: encoder error %d", who, rc);
    }
}

typedef struct {
    const uint8_t* s;
    size_t n;
    size_t bpos;
    uint32_t u;
} NlpOffCur;

static uint32_t nlp_off_conv(NlpOffCur* c, uint32_t target)
{
    if (target < c->bpos) {
        c->bpos = 0;
        c->u = 0;
    }
    while (c->bpos < target && c->bpos < c->n) {
        uint8_t b = c->s[c->bpos];
        c->u += (uint32_t)((b & 0xC0u) != 0x80u) + (uint32_t)(b >= 0xF0u);
        c->bpos++;
    }
    return c->u;
}

void nlp_hf_off16_pair(const NlpText* a, const NlpText* b, const uint8_t* seq, uint32_t* off, size_t cnt)
{
    NlpOffCur ca, cb;
    size_t i;
    memset(&ca, 0, sizeof ca);
    memset(&cb, 0, sizeof cb);
    ca.s = a->p;
    ca.n = a->n;
    if (b) {
        cb.s = b->p;
        cb.n = b->n;
    }
    for (i = 0; i < cnt; i++) {
        NlpOffCur* c = seq[i] == 1 ? &cb : &ca;
        if (seq[i] == 2 || (seq[i] == 0 && !a->is_string) || (seq[i] == 1 && (!b || !b->is_string)))
            continue;
        off[2 * i] = nlp_off_conv(c, off[2 * i]);
        off[2 * i + 1] = nlp_off_conv(c, off[2 * i + 1]);
    }
}

static JSValue nlp_hf_set(JSContext* ctx, JSValue o, const char* k, JSValue v)
{
    if (JS_IsException(v) || JS_SetPropertyStr(ctx, o, k, v) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

JSValue nlp_hf_encode(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv, int magic)
{
    static const char* const who[] = { "Tokenizer.encode", "Tokenizer.count", "Tokenizer.encodeFull" };
    NlpHfOpts so;
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out;
    NlpText t, t2;
    NlpHf* hf;
    JSValue res;
    int rc, has_pair;
    if (nlp_hf_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who[magic], 0, &so) < 0)
        return JS_EXCEPTION;
    if (nlp_text_get(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &t, who[magic], 1) < 0) {
        nlp_hf_opts_free(ctx, &so);
        return JS_EXCEPTION;
    }
    has_pair = !JS_IsUndefined(so.pair);
    memset(&t2, 0, sizeof t2);
    if (has_pair && nlp_text_get(ctx, so.pair, &t2, who[magic], 1) < 0) {
        nlp_text_free(ctx, &t);
        nlp_hf_opts_free(ctx, &so);
        return JS_EXCEPTION;
    }
    hf = nlp_hf_ref(tok->hf);
    memset(&o, 0, sizeof o);
    nlp_hf_apply(&so, &o);
    if (magic == 1) {
        o.no_pad = !so.pad_to;
        o.no_trunc = !so.max_len;
    }
    o.want_off = magic == 2;
    o.want_masks = magic == 2;
    o.want_types = magic == 2;
    o.pair = has_pair;
    o.text2 = t2.p;
    o.n2 = t2.n;
    rc = dyn_tk_hf_encode(hf->h, t.p, t.n, &o, &out);
    if (rc) {
        res = nlp_hf_rc(ctx, who[magic], rc);
    } else if (magic == 1) {
        res = JS_NewInt64(ctx, (int64_t)out.n);
    } else if (magic == 0) {
        uint32_t* ids = out.ids;
        out.ids = NULL;
        res = nlp_u32_array(ctx, ids, out.n);
    } else {
        JSValue ids, offs, spec, att, typ;
        size_t n = out.n;
        if (t.is_string || (has_pair && t2.is_string))
            nlp_hf_off16_pair(&t, has_pair ? &t2 : NULL, out.seq, out.off, n);
        ids = nlp_typed(ctx, out.ids, n * 4, JS_TYPED_ARRAY_UINT32);
        out.ids = NULL;
        offs = nlp_typed(ctx, out.off, n * 8, JS_TYPED_ARRAY_UINT32);
        out.off = NULL;
        spec = nlp_typed(ctx, out.spec, n, JS_TYPED_ARRAY_UINT8);
        out.spec = NULL;
        att = nlp_typed(ctx, out.att, n, JS_TYPED_ARRAY_UINT8);
        out.att = NULL;
        typ = nlp_typed(ctx, out.typ, n, JS_TYPED_ARRAY_UINT8);
        out.typ = NULL;
        res = JS_NewObject(ctx);
        if (!JS_IsException(res))
            res = nlp_hf_set(ctx, res, "ids", ids);
        else
            JS_FreeValue(ctx, ids);
        if (!JS_IsException(res))
            res = nlp_hf_set(ctx, res, "offsets", offs);
        else
            JS_FreeValue(ctx, offs);
        if (!JS_IsException(res))
            res = nlp_hf_set(ctx, res, "specialMask", spec);
        else
            JS_FreeValue(ctx, spec);
        if (!JS_IsException(res))
            res = nlp_hf_set(ctx, res, "attentionMask", att);
        else
            JS_FreeValue(ctx, att);
        if (!JS_IsException(res))
            res = nlp_hf_set(ctx, res, "typeIds", typ);
        else
            JS_FreeValue(ctx, typ);
    }
    if (!rc)
        dyn_tk_hfout_free(&out);
    nlp_hf_unref(hf);
    if (has_pair)
        nlp_text_free(ctx, &t2);
    nlp_text_free(ctx, &t);
    nlp_hf_opts_free(ctx, &so);
    return res;
}

JSValue nlp_hf_encode_into(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv)
{
    static const char who[] = "Tokenizer.encodeInto";
    NlpHfOpts so;
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out;
    NlpText t, t2;
    int has_pair;
    uint32_t* dst = NULL;
    size_t cap = 0;
    JSValue hold = JS_UNDEFINED, res;
    NlpHf* hf;
    int rc;
    if (nlp_hf_opts(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, who, 0, &so) < 0)
        return JS_EXCEPTION;
    if (nlp_u32_view(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &dst, &cap, &hold, who) < 0) {
        nlp_hf_opts_free(ctx, &so);
        return JS_EXCEPTION;
    }
    if (nlp_text_get(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &t, who, 1) < 0) {
        JS_FreeValue(ctx, hold);
        nlp_hf_opts_free(ctx, &so);
        return JS_EXCEPTION;
    }
    has_pair = !JS_IsUndefined(so.pair);
    memset(&t2, 0, sizeof t2);
    if (has_pair && nlp_text_get(ctx, so.pair, &t2, who, 1) < 0) {
        nlp_text_free(ctx, &t);
        JS_FreeValue(ctx, hold);
        nlp_hf_opts_free(ctx, &so);
        return JS_EXCEPTION;
    }
    hf = nlp_hf_ref(tok->hf);
    memset(&o, 0, sizeof o);
    nlp_hf_apply(&so, &o);
    o.pair = has_pair;
    o.text2 = t2.p;
    o.n2 = t2.n;
    rc = dyn_tk_hf_encode(hf->h, t.p, t.n, &o, &out);
    if (rc) {
        res = nlp_hf_rc(ctx, who, rc);
    } else if (out.n > cap) {
        res = JS_ThrowRangeError(ctx, "%s: out holds %zu ids, the text needs %zu (nothing is written on failure)", who, cap, out.n);
    } else {
        size_t read = t.is_string ? dyn_tk_utf16_len(t.p, t.n) : t.n;
        if (has_pair)
            read += t2.is_string ? dyn_tk_utf16_len(t2.p, t2.n) : t2.n;
        if (out.n)
            memcpy(dst, out.ids, out.n * 4);
        res = JS_NewObject(ctx);
        if (!JS_IsException(res)) {
            if (JS_SetPropertyStr(ctx, res, "read", JS_NewInt64(ctx, (int64_t)read)) < 0 || JS_SetPropertyStr(ctx, res, "written", JS_NewInt64(ctx, (int64_t)out.n)) < 0) {
                JS_FreeValue(ctx, res);
                res = JS_EXCEPTION;
            }
        }
    }
    if (!rc)
        dyn_tk_hfout_free(&out);
    nlp_hf_unref(hf);
    if (has_pair)
        nlp_text_free(ctx, &t2);
    nlp_text_free(ctx, &t);
    JS_FreeValue(ctx, hold);
    nlp_hf_opts_free(ctx, &so);
    return res;
}

static uint32_t* nlp_hf_pad_row(const uint32_t* ids, size_t n, size_t longest, uint32_t pid, int left)
{
    uint32_t* g;
    size_t k, pad = longest - n, lead = left ? pad : 0;
    if (longest > SIZE_MAX / sizeof *g)
        return NULL;
    g = (uint32_t*)malloc(longest * sizeof *g);
    if (!g)
        return NULL;
    for (k = 0; k < lead; k++)
        g[k] = pid;
    if (n)
        memcpy(g + lead, ids, n * sizeof *g);
    for (k = lead + n; k < longest; k++)
        g[k] = pid;
    return g;
}

JSValue nlp_hf_encode_batch(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv)
{
    static const char who[] = "Tokenizer.encodeBatch";
    NlpHfOpts so;
    dyn_tk_hfopt_t o;
    JSValue* items = NULL;
    NlpText* texts = NULL;
    dyn_tk_hfout_t* outs = NULL;
    JSValue res = JS_EXCEPTION, arr;
    JSValue* fast = NULL;
    uint32_t nfast = 0, pid = 0;
    int64_t len, i, got = 0, conv = 0, done = 0;
    NlpHf* hf = NULL;
    int rc;
    size_t longest = 0;
    int pad_longest;
    NlpStop st = { ctx, 0, 0 };
    if (nlp_hf_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who, 3, &so) < 0)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsObject(argv[0])) {
        JS_ThrowTypeError(ctx, "%s: texts must be an array of strings or Uint8Arrays", who);
        return JS_EXCEPTION;
    }
    if (dyn_js_len(ctx, argv[0], &len) < 0)
        return JS_EXCEPTION;
    if (len < 0 || len > (1 << 24)) {
        JS_ThrowRangeError(ctx, "%s: at most 2^24 texts per call", who);
        return JS_EXCEPTION;
    }
    if (!JS_GetFastArray(ctx, argv[0], &fast, &nfast) || (int64_t)nfast != len)
        fast = NULL;
    items = (JSValue*)calloc((size_t)len + 1, sizeof *items);
    texts = (NlpText*)calloc((size_t)len + 1, sizeof *texts);
    outs = (dyn_tk_hfout_t*)calloc((size_t)len + 1, sizeof *outs);
    if (!items) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    if (!texts) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    if (!outs) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    for (i = 0; i < len; i++) {
        items[i] = nlp_elem(ctx, argv[0], fast, nfast, (uint32_t)i);
        got++;
        if (JS_IsException(items[i]))
            goto out;
    }
    for (i = 0; i < len; i++) {
        if (nlp_text_get(ctx, items[i], &texts[i], who, 1) < 0)
            goto out;
        conv++;
    }
    hf = nlp_hf_ref(tok->hf);
    pad_longest = !so.no_pad && (so.pad_longest || dyn_tk_hf_pad_len(hf->h) == DYN_TK_HF_PAD_LONGEST);
    if (pad_longest && !dyn_tk_hf_pad_id(hf->h, &pid)) {
        JS_ThrowTypeError(ctx, "%s: padding \"longest\" needs a padding section in the tokenizer.json (it names the pad id)", who);
        goto out;
    }
    memset(&o, 0, sizeof o);
    nlp_hf_apply(&so, &o);
    o.no_pad = so.no_pad || so.pad_longest;
    for (i = 0; i < len; i++) {
        if (nlp_stop(&st, texts[i].n)) {
            (void)nlp_stop_throw(ctx, who);
            goto out;
        }
        rc = dyn_tk_hf_encode(hf->h, texts[i].p, texts[i].n, &o, &outs[i]);
        if (rc) {
            (void)nlp_hf_rc(ctx, who, rc);
            goto out;
        }
        done++;
        if (outs[i].n > longest)
            longest = outs[i].n;
    }
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        goto out;
    for (i = 0; i < len; i++) {
        JSValue ta;
        uint32_t* ids = outs[i].ids;
        size_t n = outs[i].n;
        if (pad_longest && n < longest) {
            uint32_t* grown = nlp_hf_pad_row(ids, n, longest, pid, so.pad_left_set ? so.pad_left : dyn_tk_hf_pad_left(hf->h));
            if (!grown) {
                JS_ThrowOutOfMemory(ctx);
                JS_FreeValue(ctx, arr);
                goto out;
            }
            ids = grown;
            n = longest;
        } else {
            outs[i].ids = NULL;
        }
        ta = nlp_u32_array(ctx, ids, n);
        if (JS_IsException(ta) || JS_SetPropertyUint32(ctx, arr, (uint32_t)i, ta) < 0) {
            JS_FreeValue(ctx, arr);
            goto out;
        }
    }
    res = arr;
out:
    for (i = 0; i < done; i++)
        dyn_tk_hfout_free(&outs[i]);
    for (i = 0; i < conv; i++)
        nlp_text_free(ctx, &texts[i]);
    for (i = 0; i < got; i++)
        JS_FreeValue(ctx, items[i]);
    nlp_hf_unref(hf);
    free(items);
    free(texts);
    free(outs);
    return res;
}

JSValue nlp_hf_special(JSContext* ctx, NlpTok* tok)
{
    JSValue o = JS_NewObject(ctx);
    size_t i, n = dyn_tk_hf_nadded(tok->hf->h);
    if (JS_IsException(o))
        return o;
    for (i = 0; i < n; i++) {
        const uint8_t* p;
        size_t l;
        uint32_t id;
        JSValue k;
        JSAtom a;
        int r;
        (void)dyn_tk_hf_added(tok->hf->h, i, &p, &l, &id);
        k = JS_NewStringLenWtf8(ctx, (const char*)p, l);
        if (JS_IsException(k)) {
            JS_FreeValue(ctx, o);
            return k;
        }
        a = JS_ValueToAtom(ctx, k);
        JS_FreeValue(ctx, k);
        if (a == JS_ATOM_NULL) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        r = JS_DefinePropertyValue(ctx, o, a, JS_NewUint32(ctx, id), JS_PROP_C_W_E);
        JS_FreeAtom(ctx, a);
        if (r < 0) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
    }
    return o;
}

JSValue nlp_hf_decode(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv, int magic)
{
    static const char* const who[] = { "Tokenizer.decode", "Tokenizer.decodeBytes" };
    static const char* const keys[] = { "skipSpecialTokens" };
    uint32_t *ids = NULL, *own = NULL;
    size_t n = 0, outn = 0;
    JSValue hold, res;
    uint8_t* buf = NULL;
    int skip = 1, rc;
    NlpHf* hf;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        JSValue v;
        if (!JS_IsObject(argv[1])) {
            return JS_ThrowTypeError(ctx, "%s: options must be an object", who[magic]);
        }
        if (dyn_opts_strict(ctx, argv[1], keys, 1))
            return JS_EXCEPTION;
        v = JS_GetPropertyStr(ctx, argv[1], "skipSpecialTokens");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            skip = JS_ToBool(ctx, v);
            JS_FreeValue(ctx, v);
            if (skip < 0)
                return JS_EXCEPTION;
        }
    }
    if (nlp_ids(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &ids, &n, &own, &hold, who[magic], 4294967295.0) < 0)
        return JS_EXCEPTION;
    hf = nlp_hf_ref(tok->hf);
    rc = dyn_tk_hf_decode(hf->h, ids, n, skip, &buf, &outn);
    nlp_hf_unref(hf);
    if (rc == DYN_TK_E_ID) {
        res = JS_ThrowRangeError(ctx, "%s: an id is not in the vocabulary", who[magic]);
    } else if (rc == DYN_TK_E_LIMIT) {
        res = JS_ThrowRangeError(ctx, "%s: the decoded text would exceed 1 GiB", who[magic]);
    } else if (rc) {
        res = nlp_hf_rc(ctx, who[magic], rc);
    } else if (magic == 0) {
        res = JS_NewStringLenWtf8(ctx, (const char*)buf, outn);
        dyn_tk_free_buf(buf);
    } else {
        res = nlp_typed(ctx, buf, outn, JS_TYPED_ARRAY_UINT8);
    }
    JS_FreeValue(ctx, hold);
    free(own);
    return res;
}

typedef struct {
    uint8_t* data;
    size_t n;
    int validate;
    dyn_tk_hfout_t out;
    int rc;
    size_t bad;
} NlpHfItem;

typedef struct {
    NlpHf* hf;
    NlpHfItem* items;
    size_t nitems;
    dyn_tk_hfopt_t o;
    int batch;
    int pad_longest;
    uint32_t pid;
    int pad_left;
    const char* who;
    NlpStop stop;
} NlpHfJob;

static void nlp_hf_job_free(NlpHfJob* j)
{
    size_t i;
    if (!j)
        return;
    for (i = 0; j->items && i < j->nitems; i++) {
        free(j->items[i].data);
        dyn_tk_hfout_free(&j->items[i].out);
    }
    free(j->items);
    nlp_hf_unref(j->hf);
    free(j);
}

static int nlp_hf_job_work(NlpHfJob* j)
{
    size_t i;
    for (i = 0; i < j->nitems; i++) {
        NlpHfItem* it = &j->items[i];
        size_t bad = 0;
        if (nlp_stop(&j->stop, it->n))
            break;
        if (it->validate && !dyn_tk_utf8_valid(it->data, it->n, &bad)) {
            it->rc = DYN_TK_E_UTF8;
            it->bad = bad;
            continue;
        }
        it->rc = dyn_tk_hf_encode(j->hf->h, it->data, it->n, &j->o, &it->out);
    }
    return 0;
}

static JSValue nlp_hf_job_entry(JSContext* ctx, void* arg)
{
    NlpHfJob* j = (NlpHfJob*)arg;
    JSValue res = JS_UNDEFINED;
    size_t i, longest = 0;
    j->stop.ctx = ctx;
    (void)DYN_OFFLOAD_CPU(nlp_hf_job_work(j));
    if (j->stop.stopped) {
        res = nlp_stop_throw(ctx, j->who);
        nlp_hf_job_free(j);
        return res;
    }
    for (i = 0; i < j->nitems; i++) {
        NlpHfItem* it = &j->items[i];
        if (it->rc == DYN_TK_E_UTF8)
            res = JS_ThrowRangeError(ctx, "%s: input is not valid UTF-8 (bad byte at offset %zu)", j->who, it->bad);
        else if (it->rc != 0)
            res = nlp_hf_rc(ctx, j->who, it->rc);
        if (it->rc != 0) {
            nlp_hf_job_free(j);
            return res;
        }
        if (it->out.n > longest)
            longest = it->out.n;
    }
    if (!j->batch) {
        uint32_t* ids = j->items[0].out.ids;
        size_t n = j->items[0].out.n;
        j->items[0].out.ids = NULL;
        res = nlp_u32_array(ctx, ids, n);
    } else {
        res = JS_NewArray(ctx);
        for (i = 0; !JS_IsException(res) && i < j->nitems; i++) {
            uint32_t* ids = j->items[i].out.ids;
            size_t n = j->items[i].out.n;
            JSValue ta;
            if (j->pad_longest && n < longest) {
                uint32_t* grown = nlp_hf_pad_row(ids, n, longest, j->pid, j->pad_left);
                if (!grown) {
                    JS_FreeValue(ctx, res);
                    res = JS_ThrowOutOfMemory(ctx);
                    break;
                }
                ids = grown;
                n = longest;
            } else {
                j->items[i].out.ids = NULL;
            }
            ta = nlp_u32_array(ctx, ids, n);
            if (JS_IsException(ta) || JS_SetPropertyUint32(ctx, res, (uint32_t)i, ta) < 0) {
                JS_FreeValue(ctx, res);
                res = JS_EXCEPTION;
            }
        }
    }
    nlp_hf_job_free(j);
    return res;
}

JSValue nlp_hf_offload(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv, int magic)
{
    static const char* const who[] = { "Tokenizer.encodeOffload", "Tokenizer.encodeBatchOffload" };
    NlpHfOpts so;
    NlpHfJob* j = NULL;
    JSValue* vals = NULL;
    JSValue* fast = NULL;
    uint32_t nfast = 0;
    int64_t len = 1, i, got = 0;
    JSValue p;
    j = (NlpHfJob*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    j->who = who[magic];
    j->batch = magic;
    if (nlp_hf_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who[magic], magic | 2, &so) < 0)
        goto fail;
    if (magic == 1) {
        if (argc < 1 || !JS_IsObject(argv[0])) {
            JS_ThrowTypeError(ctx, "%s: texts must be an array of strings or Uint8Arrays", who[magic]);
            goto fail;
        }
        if (dyn_js_len(ctx, argv[0], &len) < 0)
            goto fail;
        if (len < 0 || len > (1 << 24)) {
            JS_ThrowRangeError(ctx, "%s: at most 2^24 texts per call", who[magic]);
            goto fail;
        }
        if (!JS_GetFastArray(ctx, argv[0], &fast, &nfast) || (int64_t)nfast != len)
            fast = NULL;
    }
    vals = (JSValue*)calloc((size_t)len + 1, sizeof *vals);
    j->items = (NlpHfItem*)calloc((size_t)len + 1, sizeof *j->items);
    if (!vals || !j->items) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (magic == 1) {
        for (i = 0; i < len; i++) {
            vals[i] = nlp_elem(ctx, argv[0], fast, nfast, (uint32_t)i);
            got++;
            if (JS_IsException(vals[i]))
                goto fail;
        }
    } else {
        vals[0] = JS_DupValue(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
        got = 1;
    }
    j->nitems = (size_t)len;
    for (i = 0; i < len; i++) {
        NlpText t;
        NlpHfItem* it = &j->items[i];
        if (nlp_text_get(ctx, vals[i], &t, who[magic], 0) < 0)
            goto fail;
        it->data = (uint8_t*)malloc(t.n ? t.n : 1);
        if (!it->data) {
            nlp_text_free(ctx, &t);
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        memcpy(it->data, t.p, t.n);
        it->n = t.n;
        it->validate = !t.is_string;
        nlp_text_free(ctx, &t);
    }
    for (i = 0; i < got; i++)
        JS_FreeValue(ctx, vals[i]);
    free(vals);
    vals = NULL;
    got = 0;
    j->hf = nlp_hf_ref(tok->hf);
    nlp_hf_apply(&so, &j->o);
    j->o.no_pad = so.no_pad || so.pad_longest;
    j->pad_left = so.pad_left_set ? so.pad_left : dyn_tk_hf_pad_left(j->hf->h);
    j->pad_longest = !so.no_pad && (so.pad_longest || dyn_tk_hf_pad_len(j->hf->h) == DYN_TK_HF_PAD_LONGEST);
    if (j->pad_longest && !dyn_tk_hf_pad_id(j->hf->h, &j->pid)) {
        JS_ThrowTypeError(ctx, "%s: padding \"longest\" needs a padding section in the tokenizer.json (it names the pad id)", who[magic]);
        goto fail;
    }
    p = dyn_fiber_start(ctx, nlp_hf_job_entry, j);
    if (JS_IsException(p))
        nlp_hf_job_free(j);
    return p;
fail:
    for (i = 0; i < got; i++)
        JS_FreeValue(ctx, vals[i]);
    free(vals);
    nlp_hf_job_free(j);
    return nlp_reject(ctx);
}

JSValue nlp_normalize_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "UnicodeNormalize";
    static const char* const names[] = { "NFC", "NFD", "NFKC", "NFKD" };
    const char* f;
    size_t fl, k;
    int form = -1, rc;
    NlpText t;
    uint8_t* out = NULL;
    size_t on = 0;
    JSValue res;
    (void)this_val;
    if (argc < 2 || !JS_IsString(argv[1]))
        return JS_ThrowTypeError(ctx, "%s: form must be \"NFC\", \"NFD\", \"NFKC\" or \"NFKD\"", who);
    f = JS_ToCStringLen(ctx, &fl, argv[1]);
    if (!f)
        return JS_EXCEPTION;
    for (k = 0; k < 4; k++)
        if (fl == strlen(names[k]) && memcmp(f, names[k], fl) == 0)
            form = (int)k;
    JS_FreeCString(ctx, f);
    if (form < 0)
        return JS_ThrowRangeError(ctx, "%s: form must be \"NFC\", \"NFD\", \"NFKC\" or \"NFKD\"", who);
    form = form == 1 ? DYN_TK_NFD : form == 2 ? DYN_TK_NFKC : form == 3 ? DYN_TK_NFKD : DYN_TK_NFC;
    if (JS_IsString(argv[0])) {
        size_t n;
        const char* s = JS_ToCStringLen(ctx, &n, argv[0]);
        if (!s)
            return JS_EXCEPTION;
        if (n > NLP_MAX_TEXT) {
            JS_FreeCString(ctx, s);
            return JS_ThrowRangeError(ctx, "%s: text longer than 1 GiB of UTF-8", who);
        }
        rc = dyn_tk_normalize(form, (const uint8_t*)s, n, &out, &on);
        if (rc < 0) {
            JS_FreeCString(ctx, s);
            return rc == DYN_TK_E_NOMEM ? JS_ThrowOutOfMemory(ctx) : JS_ThrowInternalError(ctx, "%s: error %d", who, rc);
        }
        res = rc == 1 ? JS_DupValue(ctx, argv[0]) : JS_NewStringLenWtf8(ctx, (const char*)out, on);
        dyn_tk_free_buf(out);
        JS_FreeCString(ctx, s);
        return res;
    }
    if (nlp_text_get(ctx, argv[0], &t, who, 1) < 0)
        return JS_EXCEPTION;
    rc = dyn_tk_normalize(form, t.p, t.n, &out, &on);
    if (rc < 0) {
        nlp_text_free(ctx, &t);
        return rc == DYN_TK_E_NOMEM ? JS_ThrowOutOfMemory(ctx) : JS_ThrowInternalError(ctx, "%s: error %d", who, rc);
    }
    if (rc == 1) {
        out = (uint8_t*)malloc(t.n ? t.n : 1);
        if (!out) {
            nlp_text_free(ctx, &t);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(out, t.p, t.n);
        on = t.n;
    }
    nlp_text_free(ctx, &t);
    return nlp_typed(ctx, out, on, JS_TYPED_ARRAY_UINT8);
}

#endif
