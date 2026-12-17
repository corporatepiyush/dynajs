#include "nlp-internal.h"
#include "core/dyn-hash.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NLP)

#include <stdio.h>

JSClassID dyn_nlp_class_id;
JSClassID dyn_nlp_u32_class_id;

static const char* const nlp_opt_keys[] = { "allowedSpecial", "disallowedSpecial" };
static const char* const nlp_tok_keys[] = { "pattern", "special" };
static const char* const nlp_enc_keys[] = { "vocab" };

static const char* const nlp_pattern_names[DYN_TK_NPAT] = { "cl100k_base", "o200k_base" };

static const uint8_t nlp_sha256[DYN_TK_NPAT][32] = {
    { 0x22, 0x39, 0x21, 0xb7, 0x6e, 0xe9, 0x9b, 0xde, 0x99, 0x5b, 0x7f, 0xf7, 0x38, 0x51, 0x3e, 0xef, 0x10, 0x0f, 0xb5, 0x1d, 0x18, 0xc9, 0x35, 0x97, 0xa1, 0x13, 0xbc, 0xff, 0xe8, 0x65, 0xb2, 0xa7 },
    { 0x44, 0x6a, 0x95, 0x38, 0xcb, 0x6c, 0x34, 0x8e, 0x35, 0x16, 0x12, 0x0d, 0x7c, 0x08, 0xb0, 0x9f, 0x57, 0xc3, 0x64, 0x95, 0xe2, 0xac, 0xff, 0xfe, 0x59, 0xa5, 0xbf, 0x8b, 0x0c, 0xfb, 0x1a, 0x2d },
};

static const dyn_tk_special_t nlp_sp_cl100k[] = {
    { (const uint8_t*)"<|endoftext|>", 13, 100257 },
    { (const uint8_t*)"<|fim_prefix|>", 14, 100258 },
    { (const uint8_t*)"<|fim_middle|>", 14, 100259 },
    { (const uint8_t*)"<|fim_suffix|>", 14, 100260 },
    { (const uint8_t*)"<|endofprompt|>", 15, 100276 },
};

static const dyn_tk_special_t nlp_sp_o200k[] = {
    { (const uint8_t*)"<|endoftext|>", 13, 199999 },
    { (const uint8_t*)"<|endofprompt|>", 15, 200018 },
};

void nlp_tok_free(void* p)
{
    NlpTok* t = (NlpTok*)p;
    if (!t)
        return;
    dyn_tk_enc_free(t->enc);
    if (t->v)
        dyn_tk_vocab_unref(t->v);
    nlp_hf_unref(t->hf);
    free(t);
}

static const JSClassDef nlp_class = {
    "Tokenizer",
    .finalizer = dyn_res_finalizer,
};

NlpTok* nlp_tok_of(JSContext* ctx, JSValueConst v)
{
    DynResource* r = dyn_res_get(ctx, v, dyn_nlp_class_id);
    if (!r)
        return NULL;
    dyn_res_hold(ctx, r);
    return (NlpTok*)r->native;
}

static JSValue nlp_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "Tokenizer: use Tokenizer.fromTiktoken or Tokenizer.encoding");
}

static int nlp_bytes_view(JSContext* ctx, JSValueConst v, const uint8_t** p, size_t* n, JSValue* hold)
{
    static const uint8_t empty;
    size_t off = 0, blen = 0, bpe = 1, abn = 0;
    int kind = JS_GetBufferKind(v);
    JSValue ab;
    uint8_t* base;
    if (kind == JS_BUFFER_KIND_VIEW) {
        ab = JS_GetArrayBufferView(ctx, v, &off, &blen, &bpe);
        if (JS_IsException(ab))
            return -1;
    } else if (kind == JS_BUFFER_KIND_BUFFER) {
        ab = JS_DupValue(ctx, v);
    } else {
        return 0;
    }
    base = JS_GetArrayBuffer(ctx, &abn, ab);
    if (!base && JS_HasException(ctx)) {
        JS_FreeValue(ctx, ab);
        return -1;
    }
    if (kind == JS_BUFFER_KIND_BUFFER)
        blen = abn;
    if (bpe != 1 || off + blen > abn || (!base && blen)) {
        JS_FreeValue(ctx, ab);
        return 0;
    }
    if (blen && JS_IsSharedArrayBuffer(ab)) {
        JSValue copy = JS_NewArrayBufferCopy(ctx, base + off, blen);
        JS_FreeValue(ctx, ab);
        if (JS_IsException(copy))
            return -1;
        ab = copy;
        off = 0;
        base = JS_GetArrayBuffer(ctx, &abn, ab);
        if (!base) {
            JS_FreeValue(ctx, ab);
            return -1;
        }
    }
    *p = base ? base + off : &empty;
    *n = blen;
    *hold = ab;
    return 1;
}

int nlp_text_get(JSContext* ctx, JSValueConst v, NlpText* t, const char* who, int check)
{
    memset(t, 0, sizeof *t);
    t->hold = JS_UNDEFINED;
    if (JS_IsString(v)) {
        size_t n;
        const char* s = JS_ToCStringLenUTF8(ctx, &n, v);
        if (!s)
            return -1;
        if (n > NLP_MAX_TEXT) {
            JS_FreeCString(ctx, s);
            JS_ThrowRangeError(ctx, "%s: text longer than 1 GiB of UTF-8", who);
            return -1;
        }
        t->p = (const uint8_t*)s;
        t->n = n;
        t->is_string = 1;
        t->cstr = s;
        return 0;
    }
    if (JS_IsObject(v)) {
        size_t bad = 0;
        int r = nlp_bytes_view(ctx, v, &t->p, &t->n, &t->hold);
        if (r < 0)
            return -1;
        if (r > 0) {
            if (t->n > NLP_MAX_TEXT) {
                JS_ThrowRangeError(ctx, "%s: text longer than 1 GiB", who);
                nlp_text_free(ctx, t);
                return -1;
            }
            if (check && !dyn_tk_utf8_valid(t->p, t->n, &bad)) {
                JS_ThrowRangeError(ctx, "%s: input is not valid UTF-8 (bad byte at offset %zu)", who, bad);
                nlp_text_free(ctx, t);
                return -1;
            }
            return 0;
        }
    }
    JS_ThrowTypeError(ctx, "%s: text must be a string or a byte view (BytesInput)", who);
    return -1;
}

void nlp_text_free(JSContext* ctx, NlpText* t)
{
    if (t->cstr)
        JS_FreeCString(ctx, t->cstr);
    JS_FreeValue(ctx, t->hold);
    t->cstr = NULL;
    t->hold = JS_UNDEFINED;
}

JSValue nlp_elem(JSContext* ctx, JSValueConst arr, JSValue* fast, uint32_t nfast, uint32_t i)
{
    if (fast && i < nfast)
        return JS_DupValue(ctx, fast[i]);
    return JS_GetPropertyUint32(ctx, arr, i);
}

static int nlp_special_index(const dyn_tk_vocab_t* v, const char* s, size_t n)
{
    size_t i, nsp = dyn_tk_vocab_nspecial(v);
    for (i = 0; i < nsp; i++) {
        const uint8_t* p;
        size_t l;
        uint32_t id;
        if (dyn_tk_vocab_special(v, i, &p, &l, &id) == 0 && l == n && memcmp(p, s, n) == 0)
            return (int)i;
    }
    return -1;
}

static int nlp_sel(JSContext* ctx, const NlpTok* tok, JSValueConst v, const char* who, const char* name, int* all, uint8_t* flags)
{
    int64_t len, i;
    size_t nsp = dyn_tk_vocab_nspecial(tok->v);
    JSValue* fast = NULL;
    uint32_t nfast = 0;
    *all = 0;
    if (JS_IsString(v)) {
        size_t n;
        const char* s = JS_ToCStringLenUTF8(ctx, &n, v);
        int ok;
        if (!s)
            return -1;
        ok = n == 3 && memcmp(s, "all", 3) == 0;
        JS_FreeCString(ctx, s);
        if (!ok) {
            JS_ThrowTypeError(ctx, "%s: %s must be \"all\" or an array of special token strings", who, name);
            return -1;
        }
        *all = 1;
        return 0;
    }
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be \"all\" or an array of special token strings", who, name);
        return -1;
    }
    if (dyn_js_len(ctx, v, &len) < 0)
        return -1;
    if (len < 0 || (uint64_t)len > (uint64_t)nsp * 4 + 1024) {
        JS_ThrowRangeError(ctx, "%s: %s lists too many tokens", who, name);
        return -1;
    }
    if (!JS_GetFastArray(ctx, v, &fast, &nfast) || (int64_t)nfast != len)
        fast = NULL;
    for (i = 0; i < len; i++) {
        JSValue e = nlp_elem(ctx, v, fast, nfast, (uint32_t)i);
        const char* s;
        size_t n;
        int idx;
        if (JS_IsException(e))
            return -1;
        if (!JS_IsString(e)) {
            JS_FreeValue(ctx, e);
            JS_ThrowTypeError(ctx, "%s: %s must be \"all\" or an array of special token strings", who, name);
            return -1;
        }
        s = JS_ToCStringLenUTF8(ctx, &n, e);
        JS_FreeValue(ctx, e);
        if (!s)
            return -1;
        idx = nlp_special_index(tok->v, s, n);
        JS_FreeCString(ctx, s);
        if (idx < 0) {
            JS_ThrowRangeError(ctx, "%s: %s names a token that is not a special token of this tokenizer", who, name);
            return -1;
        }
        flags[idx] = 1;
    }
    return 0;
}

int nlp_modes(JSContext* ctx, const NlpTok* tok, JSValueConst opts, const char* who, uint8_t** mode)
{
    size_t nsp = dyn_tk_vocab_nspecial(tok->v), i;
    uint8_t *fa, *fd, *m;
    JSValue av = JS_UNDEFINED, dv = JS_UNDEFINED;
    int all_a = 0, all_d = 1, rc = -1;
    *mode = NULL;
    if (!JS_IsUndefined(opts) && !JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    if (JS_IsObject(opts)) {
        if (dyn_opts_strict(ctx, opts, nlp_opt_keys, (int)countof(nlp_opt_keys)))
            return -1;
        av = JS_GetPropertyStr(ctx, opts, "allowedSpecial");
        if (JS_IsException(av))
            return -1;
        dv = JS_GetPropertyStr(ctx, opts, "disallowedSpecial");
        if (JS_IsException(dv)) {
            JS_FreeValue(ctx, av);
            return -1;
        }
    }
    if (nsp == 0) {
        JS_FreeValue(ctx, av);
        JS_FreeValue(ctx, dv);
        return 0;
    }
    m = (uint8_t*)calloc(nsp, 3);
    if (!m) {
        JS_FreeValue(ctx, av);
        JS_FreeValue(ctx, dv);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    fa = m + nsp;
    fd = m + 2 * nsp;
    if (!JS_IsUndefined(av) && nlp_sel(ctx, tok, av, who, "allowedSpecial", &all_a, fa) < 0)
        goto out;
    if (!JS_IsUndefined(dv)) {
        if (nlp_sel(ctx, tok, dv, who, "disallowedSpecial", &all_d, fd) < 0)
            goto out;
    }
    for (i = 0; i < nsp; i++) {
        int allowed = all_a || fa[i];
        int denied = (!JS_IsUndefined(dv) && !all_d) ? fd[i] : (all_d ? !allowed : 0);
        m[i] = denied ? DYN_TK_MODE_DENY : allowed ? DYN_TK_MODE_ALLOW : DYN_TK_MODE_TEXT;
    }
    rc = 0;
out:
    JS_FreeValue(ctx, av);
    JS_FreeValue(ctx, dv);
    if (rc < 0) {
        free(m);
        return -1;
    }
    *mode = m;
    return 0;
}

JSValue nlp_throw_encode(JSContext* ctx, const dyn_tk_vocab_t* tv, int rc, size_t hit_idx, size_t hit_off, size_t bad, const char* who)
{
    if (rc == DYN_TK_E_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == DYN_TK_E_UTF8)
        return JS_ThrowRangeError(ctx, "%s: input is not valid UTF-8 (bad byte at offset %zu)", who, bad);
    if (rc == DYN_TK_E_SPECIAL) {
        const uint8_t* p = NULL;
        size_t l = 0;
        uint32_t id = 0;
        char name[64];
        size_t k;
        (void)dyn_tk_vocab_special(tv, hit_idx, &p, &l, &id);
        for (k = 0; k < l && k < sizeof name - 1; k++)
            name[k] = p[k] >= 0x20 && p[k] < 0x7F ? (char)p[k] : '?';
        name[k] = 0;
        return JS_ThrowRangeError(ctx, "%s: the text contains the disallowed special token \"%s\" at UTF-8 offset %zu (list it in allowedSpecial to encode it as a token, or give disallowedSpecial: [] to encode it as text)", who, name, hit_off);
    }
    return JS_ThrowInternalError(ctx, "%s: encoder error %d", who, rc);
}

JSValue nlp_u32_array(JSContext* ctx, uint32_t* ids, size_t n)
{
    static const uint32_t zero;
    JSValue ab, out;
    JSValueConst ta[3];
    if (n == 0) {
        free(ids);
        ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)&zero, 0);
    } else {
        ab = dyn_nat_ab_take(ctx, ids, n * sizeof(uint32_t));
    }
    if (JS_IsException(ab))
        return ab;
    ta[0] = ab;
    ta[1] = JS_UNDEFINED;
    ta[2] = JS_UNDEFINED;
    out = JS_NewTypedArray(ctx, 3, ta, JS_TYPED_ARRAY_UINT32);
    JS_FreeValue(ctx, ab);
    return out;
}

static dyn_tk_enc_t* nlp_enc(JSContext* ctx, NlpTok* tok)
{
    if (!tok->enc) {
        tok->enc = dyn_tk_enc_new(tok->v, NLP_CACHE_SLOTS);
        if (!tok->enc)
            JS_ThrowOutOfMemory(ctx);
    }
    return tok->enc;
}

static void nlp_shrink(dyn_tk_out_t* out)
{
    if (out->ids && out->cap > out->n + 64 && out->n) {
        uint32_t* q = (uint32_t*)realloc(out->ids, out->n * sizeof(uint32_t));
        if (q)
            out->ids = q;
    }
}

JSValue nlp_result(JSContext* ctx, dyn_tk_out_t* out)
{
    nlp_shrink(out);
    return nlp_u32_array(ctx, out->ids, out->n);
}

static JSValue nlp_encode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const who[] = { "Tokenizer.encode", "Tokenizer.count", "Tokenizer.encodeFull" };
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    uint8_t* mode = NULL;
    NlpText t;
    dyn_tk_out_t out;
    dyn_tk_enc_t* e;
    size_t rd = 0;
    int rc;
    if (!tok)
        return JS_EXCEPTION;
    if (tok->hf)
        return nlp_hf_encode(ctx, tok, argc, argv, magic);
    if (magic == 2)
        return JS_ThrowTypeError(ctx, "%s: only tokenizers made by Tokenizer.fromJSON have offsets", who[2]);
    if (nlp_modes(ctx, tok, argc > 1 ? argv[1] : JS_UNDEFINED, who[magic], &mode) < 0)
        return JS_EXCEPTION;
    if (nlp_text_get(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &t, who[magic], 1) < 0) {
        free(mode);
        return JS_EXCEPTION;
    }
    e = nlp_enc(ctx, tok);
    if (!e) {
        nlp_text_free(ctx, &t);
        free(mode);
        return JS_EXCEPTION;
    }
    memset(&out, 0, sizeof out);
    out.grow = magic == 0;
    rc = dyn_tk_encode(e, t.p, t.n, mode, &out, &rd);
    if (rc != 0) {
        JSValue ex = nlp_throw_encode(ctx, tok->v, rc, dyn_tk_enc_hit_index(e), dyn_tk_enc_hit_offset(e), 0, who[magic]);
        free(out.ids);
        nlp_text_free(ctx, &t);
        free(mode);
        return ex;
    }
    nlp_text_free(ctx, &t);
    free(mode);
    if (magic == 1)
        return JS_NewInt64(ctx, (int64_t)out.n);
    return nlp_result(ctx, &out);
}

int nlp_u32_view(JSContext* ctx, JSValueConst v, uint32_t** p, size_t* n, JSValue* hold, const char* who)
{
    size_t off = 0, blen = 0, bpe = 0, abn = 0;
    JSValue ab;
    uint8_t* base;
    if (!JS_IsObject(v) || JS_GetClassID(v) != dyn_nlp_u32_class_id) {
        JS_ThrowTypeError(ctx, "%s: expected a Uint32Array", who);
        return -1;
    }
    ab = JS_GetTypedArrayBuffer(ctx, v, &off, &blen, &bpe);
    if (JS_IsException(ab))
        return -1;
    base = JS_GetArrayBuffer(ctx, &abn, ab);
    if ((!base && blen) || off + blen > abn || bpe != 4) {
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "%s: the Uint32Array is detached or out of range", who);
        return -1;
    }
    if (JS_CheckWritableBuffer(ctx, ab) < 0) {
        JS_FreeValue(ctx, ab);
        return -1;
    }
    *p = (uint32_t*)(void*)(base ? base + off : NULL);
    *n = blen / 4;
    *hold = ab;
    return 0;
}

static JSValue nlp_encode_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "Tokenizer.encodeInto";
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    uint8_t* mode = NULL;
    NlpText t;
    uint32_t* dst = NULL;
    size_t cap = 0, rd = 0, read;
    JSValue hold = JS_UNDEFINED, res;
    dyn_tk_out_t out;
    dyn_tk_enc_t* e;
    uint8_t* copy = NULL;
    int rc;
    if (!tok)
        return JS_EXCEPTION;
    if (tok->hf)
        return nlp_hf_encode_into(ctx, tok, argc, argv);
    if (nlp_modes(ctx, tok, argc > 2 ? argv[2] : JS_UNDEFINED, who, &mode) < 0)
        return JS_EXCEPTION;
    if (nlp_u32_view(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &dst, &cap, &hold, who) < 0) {
        free(mode);
        return JS_EXCEPTION;
    }
    if (nlp_text_get(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &t, who, 1) < 0) {
        JS_FreeValue(ctx, hold);
        free(mode);
        return JS_EXCEPTION;
    }
    if (!dst) {
        static uint32_t none;
        dst = &none;
        cap = 0;
    }
    if (!t.is_string && t.n && (uintptr_t)dst < (uintptr_t)(t.p + t.n) && (uintptr_t)t.p < (uintptr_t)(dst + cap)) {
        copy = (uint8_t*)malloc(t.n);
        if (!copy) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        memcpy(copy, t.p, t.n);
        t.p = copy;
    }
    e = nlp_enc(ctx, tok);
    if (!e)
        goto fail;
    memset(&out, 0, sizeof out);
    out.ids = dst;
    out.cap = cap;
    rc = dyn_tk_encode(e, t.p, t.n, mode, &out, &rd);
    if (rc != 0) {
        (void)nlp_throw_encode(ctx, tok->v, rc, dyn_tk_enc_hit_index(e), dyn_tk_enc_hit_offset(e), 0, who);
        goto fail;
    }
    read = t.is_string ? dyn_tk_utf16_len(t.p, rd) : rd;
    res = JS_NewObject(ctx);
    if (!JS_IsException(res)) {
        if (JS_SetPropertyStr(ctx, res, "read", JS_NewInt64(ctx, (int64_t)read)) < 0 || JS_SetPropertyStr(ctx, res, "written", JS_NewInt64(ctx, (int64_t)out.n)) < 0) {
            JS_FreeValue(ctx, res);
            res = JS_EXCEPTION;
        }
    }
    free(copy);
    nlp_text_free(ctx, &t);
    JS_FreeValue(ctx, hold);
    free(mode);
    return res;
fail:
    free(copy);
    nlp_text_free(ctx, &t);
    JS_FreeValue(ctx, hold);
    free(mode);
    return JS_EXCEPTION;
}

static JSValue nlp_encode_batch_full(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    if (!tok)
        return JS_EXCEPTION;
    if (!tok->hf)
        return JS_ThrowTypeError(ctx, "Tokenizer.encodeBatchFull: only tokenizers made by Tokenizer.fromJSON have padding and masks");
    return nlp_hf_encode_batch_full(ctx, tok, argc, argv);
}

static JSValue nlp_encode_batch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "Tokenizer.encodeBatch";
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    uint8_t* mode = NULL;
    JSValue* items = NULL;
    NlpText* texts = NULL;
    JSValue res = JS_EXCEPTION, arr;
    JSValue* fast = NULL;
    uint32_t nfast = 0;
    int64_t len, i, got = 0, conv = 0;
    dyn_tk_enc_t* e;
    NlpStop st = { ctx, 0, 0 };
    if (!tok)
        return JS_EXCEPTION;
    if (tok->hf)
        return nlp_hf_encode_batch(ctx, tok, argc, argv);
    if (nlp_modes(ctx, tok, argc > 1 ? argv[1] : JS_UNDEFINED, who, &mode) < 0)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsObject(argv[0])) {
        JS_ThrowTypeError(ctx, "%s: texts must be an array of strings or Uint8Arrays", who);
        goto out;
    }
    if (dyn_js_len(ctx, argv[0], &len) < 0)
        goto out;
    if (len < 0 || len > (1 << 24)) {
        JS_ThrowRangeError(ctx, "%s: at most 2^24 texts per call", who);
        goto out;
    }
    if (!JS_GetFastArray(ctx, argv[0], &fast, &nfast) || (int64_t)nfast != len)
        fast = NULL;
    items = (JSValue*)calloc((size_t)len + 1, sizeof *items);
    texts = (NlpText*)calloc((size_t)len + 1, sizeof *texts);
    if (!items || !texts) {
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
    e = nlp_enc(ctx, tok);
    if (!e)
        goto out;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        goto out;
    for (i = 0; i < len; i++) {
        dyn_tk_out_t o;
        size_t rd;
        int rc;
        JSValue ta;
        if (nlp_stop(&st, texts[i].n)) {
            (void)nlp_stop_throw(ctx, who);
            JS_FreeValue(ctx, arr);
            goto out;
        }
        memset(&o, 0, sizeof o);
        o.grow = 1;
        rc = dyn_tk_encode(e, texts[i].p, texts[i].n, mode, &o, &rd);
        if (rc != 0) {
            (void)nlp_throw_encode(ctx, tok->v, rc, dyn_tk_enc_hit_index(e), dyn_tk_enc_hit_offset(e), 0, who);
            free(o.ids);
            JS_FreeValue(ctx, arr);
            goto out;
        }
        ta = nlp_result(ctx, &o);
        if (JS_IsException(ta) || JS_SetPropertyUint32(ctx, arr, (uint32_t)i, ta) < 0) {
            JS_FreeValue(ctx, arr);
            goto out;
        }
    }
    res = arr;
out:
    for (i = 0; i < conv; i++)
        nlp_text_free(ctx, &texts[i]);
    for (i = 0; i < got; i++)
        JS_FreeValue(ctx, items[i]);
    free(items);
    free(texts);
    free(mode);
    return res;
}

int nlp_stop(NlpStop* s, size_t bytes)
{
    if (!s->stopped) {
        s->since += bytes + 64;
        if (s->since >= NLP_STOP_BYTES) {
            int st = dyn_fiber_cancel_state();
            s->since = 0;
            s->stopped = st > 0 || (st < 0 && JS_CheckInterrupt(s->ctx) != 0);
        }
    }
    return s->stopped;
}

JSValue nlp_stop_throw(JSContext* ctx, const char* who)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    return JS_ThrowInternalError(ctx, "%s: interrupted", who);
}

int nlp_ids(JSContext* ctx, JSValueConst v, uint32_t** ids, size_t* n, uint32_t** own, JSValue* hold, const char* who, double maxid)
{
    *own = NULL;
    *hold = JS_UNDEFINED;
    if (JS_IsObject(v) && JS_GetClassID(v) == dyn_nlp_u32_class_id) {
        size_t off = 0, blen = 0, bpe = 0, abn = 0;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &off, &blen, &bpe);
        uint8_t* base;
        if (JS_IsException(ab))
            return -1;
        base = JS_GetArrayBuffer(ctx, &abn, ab);
        if ((!base && blen) || off + blen > abn) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "%s: the Uint32Array is detached or out of range", who);
            return -1;
        }
        *ids = (uint32_t*)(void*)(base ? base + off : NULL);
        *n = blen / 4;
        *hold = ab;
        if (blen && JS_IsSharedArrayBuffer(ab)) {
            *own = (uint32_t*)malloc(blen);
            if (!*own) {
                JS_FreeValue(ctx, ab);
                *hold = JS_UNDEFINED;
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            memcpy(*own, base + off, blen);
            *ids = *own;
        }
        return 0;
    }
    if (JS_IsObject(v)) {
        int64_t len, i;
        uint32_t* a;
        if (dyn_js_len(ctx, v, &len) < 0)
            return -1;
        if (len < 0 || len > (int64_t)1 << 28) {
            JS_ThrowRangeError(ctx, "%s: at most 2^28 ids per call", who);
            return -1;
        }
        a = (uint32_t*)malloc(((size_t)len + 1) * sizeof *a);
        if (!a) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (i = 0; i < len; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
            double d;
            if (JS_IsException(e)) {
                free(a);
                return -1;
            }
            if (!JS_IsNumber(e)) {
                JS_FreeValue(ctx, e);
                free(a);
                JS_ThrowTypeError(ctx, "%s: ids must be numbers", who);
                return -1;
            }
            JS_ToFloat64(ctx, &d, e);
            JS_FreeValue(ctx, e);
            if (!(d >= 0 && d <= maxid) || d != (double)(uint32_t)d) {
                free(a);
                JS_ThrowRangeError(ctx, "%s: id %lld is not an integer in [0, %s)", who, (long long)i, maxid > 17000000.0 ? "2^32" : "2^24");
                return -1;
            }
            a[i] = (uint32_t)d;
        }
        *ids = a;
        *own = a;
        *n = (size_t)len;
        return 0;
    }
    JS_ThrowTypeError(ctx, "%s: ids must be a Uint32Array or an array of integers", who);
    return -1;
}

static int nlp_u32_cmp(const void* a, const void* b)
{
    uint32_t x = *(const uint32_t*)a;
    uint32_t y = *(const uint32_t*)b;
    return (x > y) - (x < y);
}

static int nlp_is_special_small(uint32_t id, const uint32_t* sp, size_t nsp)
{
    for (size_t i = 0; i < nsp; i++) {
        if (sp[i] == id)
            return 1;
    }
    return 0;
}

static int nlp_is_special_bsearch(uint32_t id, const uint32_t* sp, size_t nsp)
{
    size_t lo = 0, hi = nsp;
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        if (sp[mid] == id)
            return 1;
        if (sp[mid] < id)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

static JSValue nlp_decode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const who[] = { "Tokenizer.decode", "Tokenizer.decodeBytes" };
    static const char* const keys[] = { "skipSpecialTokens" };
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    uint32_t *ids = NULL, *own = NULL, *filt = NULL;
    const uint32_t* use_ids = NULL;
    size_t n = 0, use_n = 0, total = 0, bad = 0;
    int skip = 0;
    JSValue hold, res;
    uint8_t* buf;
    if (!tok)
        return JS_EXCEPTION;
    if (tok->hf)
        return nlp_hf_decode(ctx, tok, argc, argv, magic);
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        JSValue v;
        if (!JS_IsObject(argv[1]))
            return JS_ThrowTypeError(ctx, "%s: options must be an object", who[magic]);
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
    if (nlp_ids(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &ids, &n, &own, &hold, who[magic], (double)DYN_TK_MAX_ID) < 0)
        return JS_EXCEPTION;
    if (dyn_tk_decode_size(tok->v, ids, n, &total, &bad) != 0) {
        res = JS_ThrowRangeError(ctx, "%s: id %u at index %zu is not in the vocabulary", who[magic], ids && bad < n ? ids[bad] : 0u, bad);
        goto out;
    }
    use_ids = ids;
    use_n = n;
    if (skip && n > 0) {
        size_t nsp = dyn_tk_vocab_nspecial(tok->v);
        if (nsp > 0) {
            uint32_t sp_stack[64];
            uint32_t* sp_heap = NULL;
            uint32_t* sp = sp_stack;
            uint32_t min_sp = UINT32_MAX, max_sp = 0;
            size_t fn = 0;
            if (nsp > countof(sp_stack)) {
                sp_heap = (uint32_t*)malloc(nsp * sizeof *sp_heap);
                if (!sp_heap) {
                    res = JS_ThrowOutOfMemory(ctx);
                    goto out;
                }
                sp = sp_heap;
            }
            for (size_t i = 0; i < nsp; i++) {
                const uint8_t* txt = NULL;
                size_t tlen = 0;
                uint32_t sid = 0;
                dyn_tk_vocab_special(tok->v, i, &txt, &tlen, &sid);
                sp[i] = sid;
                if (sid < min_sp)
                    min_sp = sid;
                if (sid > max_sp)
                    max_sp = sid;
            }
            if (nsp > 8)
                qsort(sp, nsp, sizeof *sp, nlp_u32_cmp);
            filt = (uint32_t*)malloc(n * sizeof *filt);
            if (!filt) {
                free(sp_heap);
                res = JS_ThrowOutOfMemory(ctx);
                goto out;
            }
            if (nsp <= 8) {
                for (size_t i = 0; i < n; i++) {
                    uint32_t id = ids[i];
                    if (id >= min_sp && id <= max_sp && nlp_is_special_small(id, sp, nsp))
                        continue;
                    filt[fn++] = id;
                }
            } else {
                for (size_t i = 0; i < n; i++) {
                    uint32_t id = ids[i];
                    if (id >= min_sp && id <= max_sp && nlp_is_special_bsearch(id, sp, nsp))
                        continue;
                    filt[fn++] = id;
                }
            }
            free(sp_heap);
            use_ids = filt;
            use_n = fn;
            dyn_tk_decode_size(tok->v, use_ids, use_n, &total, &bad);
        }
    }
    if (total > NLP_MAX_TEXT) {
        res = JS_ThrowRangeError(ctx, "%s: the decoded text would exceed 1 GiB", who[magic]);
        goto out;
    }
    buf = (uint8_t*)malloc(total ? total : 1);
    if (!buf) {
        res = JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    dyn_tk_decode_into(tok->v, use_ids, use_n, buf);
    if (magic == 0) {
        size_t clean = total;
        if (!dyn_tk_utf8_valid(buf, total, NULL)) {
            uint8_t* fixed = (uint8_t*)malloc(total + total + total + 1);
            if (!fixed) {
                free(buf);
                res = JS_ThrowOutOfMemory(ctx);
                goto out;
            }
            clean = dyn_tk_utf8_scrub(buf, total, fixed);
            free(buf);
            buf = fixed;
        }
        res = JS_NewStringLenWtf8(ctx, (const char*)buf, clean);
        free(buf);
    } else {
        JSValue ab;
        JSValueConst ta[3];
        if (total == 0) {
            free(buf);
            ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)"", 0);
        } else {
            ab = dyn_nat_ab_take(ctx, buf, total);
        }
        if (JS_IsException(ab)) {
            res = ab;
        } else {
            ta[0] = ab;
            ta[1] = JS_UNDEFINED;
            ta[2] = JS_UNDEFINED;
            res = JS_NewTypedArray(ctx, 3, ta, JS_TYPED_ARRAY_UINT8);
            JS_FreeValue(ctx, ab);
        }
    }
out:
    JS_FreeValue(ctx, hold);
    free(filt);
    free(own);
    return res;
}

static JSValue nlp_get_vocab_size(JSContext* ctx, JSValueConst this_val)
{
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    if (!tok)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, tok->hf ? dyn_tk_hf_vocab_size(tok->hf->h) : dyn_tk_vocab_size(tok->v));
}

static JSValue nlp_get_pattern(JSContext* ctx, JSValueConst this_val)
{
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    if (!tok)
        return JS_EXCEPTION;
    if (tok->hf)
        return JS_NULL;
    return JS_NewStringWtf8(ctx, nlp_pattern_names[dyn_tk_vocab_pattern(tok->v)]);
}

static JSValue nlp_get_model(JSContext* ctx, JSValueConst this_val)
{
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    if (!tok)
        return JS_EXCEPTION;
    return JS_NewStringWtf8(ctx, tok->hf ? nlp_hf_model(tok->hf) : "bpe");
}

static JSValue nlp_get_special(JSContext* ctx, JSValueConst this_val)
{
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    JSValue o;
    size_t i, nsp;
    if (!tok)
        return JS_EXCEPTION;
    if (tok->hf)
        return nlp_hf_special(ctx, tok);
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    nsp = dyn_tk_vocab_nspecial(tok->v);
    for (i = 0; i < nsp; i++) {
        const uint8_t* p;
        size_t l;
        uint32_t id;
        JSValue k;
        JSAtom a;
        int r;
        (void)dyn_tk_vocab_special(tok->v, i, &p, &l, &id);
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

static int nlp_read_pure(const char* path, uint8_t** out, size_t* n, size_t limit)
{
    FILE* f = fopen(path, "rb");
    uint8_t* b = NULL;
    size_t cap = 0, len = 0, r, want;
    if (!f)
        return 1;
    for (;;) {
        if (len == cap) {
            size_t c = cap ? cap * 2 : (size_t)1 << 20;
            uint8_t* nb;
            if (c > limit + 1)
                c = limit + 1;
            if (len >= c) {
                free(b);
                fclose(f);
                return 2;
            }
            nb = (uint8_t*)realloc(b, c);
            if (!nb) {
                free(b);
                fclose(f);
                return 3;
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
    if (ferror(f)) {
        free(b);
        fclose(f);
        return 4;
    }
    fclose(f);
    *out = b;
    *n = len;
    return 0;
}

static JSValue nlp_read_throw(JSContext* ctx, int io, const char* path, const char* who, size_t limit)
{
    if (io == 1)
        return JS_ThrowInternalError(ctx, "%s: cannot open the vocabulary file \"%s\"", who, path);
    if (io == 2)
        return JS_ThrowRangeError(ctx, "%s: the file is larger than %zu MiB", who, limit >> 20);
    if (io == 3)
        return JS_ThrowOutOfMemory(ctx);
    return JS_ThrowInternalError(ctx, "%s: cannot read the vocabulary file \"%s\"", who, path);
}

static JSValue nlp_throw_parse(JSContext* ctx, const dyn_tk_err_t* err, const char* who)
{
    switch (err->code) {
    case DYN_TK_E_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case DYN_TK_E_FORMAT:
        return JS_ThrowSyntaxError(ctx, "%s: malformed vocabulary at line %zu (want: base64 token, space, decimal rank)", who, err->line);
    case DYN_TK_E_LIMIT:
        return JS_ThrowRangeError(ctx, "%s: a vocabulary limit was exceeded (line %zu; ranks and ids < 2^24, id space at most 2n + 4096, tokens at most 65535 bytes, at most 4096 special tokens)", who, err->line);
    case DYN_TK_E_DUP:
        return JS_ThrowRangeError(ctx, "%s: duplicate token, rank or special id (entry %zu)", who, err->line);
    case DYN_TK_E_BYTES:
        return JS_ThrowRangeError(ctx, "%s: the vocabulary must hold all 256 single-byte tokens", who);
    default:
        return JS_ThrowRangeError(ctx, "%s: invalid special token (entry %zu)", who, err->line);
    }
}

static int nlp_pattern_from(JSContext* ctx, JSValueConst v, const char* who, int* pat)
{
    size_t n, i;
    const char* s;
    if (JS_IsUndefined(v)) {
        *pat = DYN_TK_PAT_CL100K;
        return 0;
    }
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: pattern must be \"cl100k_base\" or \"o200k_base\"", who);
        return -1;
    }
    s = JS_ToCStringLenUTF8(ctx, &n, v);
    if (!s)
        return -1;
    for (i = 0; i < DYN_TK_NPAT; i++) {
        if (strlen(nlp_pattern_names[i]) == n && memcmp(s, nlp_pattern_names[i], n) == 0) {
            JS_FreeCString(ctx, s);
            *pat = (int)i;
            return 0;
        }
    }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "%s: pattern must be \"cl100k_base\" or \"o200k_base\"", who);
    return -1;
}

typedef struct {
    dyn_tk_special_t* sp;
    uint8_t* blob;
    size_t* off;
    size_t blen;
    size_t bcap;
    size_t n;
} NlpSpecials;

static void nlp_specials_free(NlpSpecials* s)
{
    free(s->blob);
    free(s->off);
    free(s->sp);
    s->blob = NULL;
    s->off = NULL;
    s->sp = NULL;
    s->n = 0;
    s->blen = 0;
    s->bcap = 0;
}

static int nlp_arena_add(NlpSpecials* s, const char* text, size_t n)
{
    if (s->blen + n > s->bcap) {
        size_t c = dyn_sat_grow(s->bcap, s->blen + n, 256);
        uint8_t* nb;
        nb = (uint8_t*)realloc(s->blob, c);
        if (!nb)
            return -1;
        s->blob = nb;
        s->bcap = c;
    }
    memcpy(s->blob + s->blen, text, n);
    s->off[s->n] = s->blen;
    s->sp[s->n].len = n;
    s->blen += n;
    s->n++;
    return 0;
}

static int nlp_specials_from(JSContext* ctx, JSValueConst obj, const char* who, NlpSpecials* out)
{
    JSPropertyEnum* props = NULL;
    uint32_t np = 0, i;
    int rc = -1;
    if (JS_IsUndefined(obj))
        return 0;
    if (!JS_IsObject(obj) || JS_IsFunction(ctx, obj)) {
        JS_ThrowTypeError(ctx, "%s: special must be an object mapping token text to id", who);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &props, &np, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY))
        return -1;
    if (np > DYN_TK_MAX_SPECIALS) {
        JS_ThrowRangeError(ctx, "%s: at most %u special tokens", who, DYN_TK_MAX_SPECIALS);
        goto out;
    }
    out->sp = (dyn_tk_special_t*)calloc((size_t)np + 1, sizeof *out->sp);
    out->off = (size_t*)calloc((size_t)np + 1, sizeof *out->off);
    if (!out->sp || !out->off) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    for (i = 0; i < np; i++) {
        JSValue kv = JS_AtomToString(ctx, props[i].atom), v;
        const char* s;
        size_t n;
        double d;
        int added;
        if (JS_IsException(kv))
            goto out;
        s = JS_ToCStringLenUTF8(ctx, &n, kv);
        JS_FreeValue(ctx, kv);
        if (!s)
            goto out;
        added = nlp_arena_add(out, s, n);
        JS_FreeCString(ctx, s);
        if (added < 0) {
            JS_ThrowOutOfMemory(ctx);
            goto out;
        }
        v = JS_GetProperty(ctx, obj, props[i].atom);
        if (JS_IsException(v))
            goto out;
        if (!JS_IsNumber(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "%s: special token ids must be numbers", who);
            goto out;
        }
        JS_ToFloat64(ctx, &d, v);
        JS_FreeValue(ctx, v);
        if (!(d >= 0 && d <= (double)DYN_TK_MAX_ID) || d != (double)(uint32_t)d) {
            JS_ThrowRangeError(ctx, "%s: special token ids must be integers in [0, 2^24)", who);
            goto out;
        }
        out->sp[out->n - 1].id = (uint32_t)d;
    }
    for (i = 0; i < out->n; i++)
        out->sp[i].text = out->blob + out->off[i];
    rc = 0;
out:
    for (i = 0; i < np; i++)
        JS_FreeAtom(ctx, props[i].atom);
    js_free(ctx, props);
    if (rc < 0)
        nlp_specials_free(out);
    return rc;
}

int nlp_source(JSContext* ctx, JSValueConst v, const char* who, const uint8_t** p, size_t* n, uint8_t** own, JSValue* hold, size_t limit)
{
    *own = NULL;
    *hold = JS_UNDEFINED;
    if (JS_IsString(v)) {
        size_t pl;
        const char* path = JS_ToCStringLenUTF8(ctx, &pl, v);
        int rc;
        if (!path)
            return -1;
        if (strlen(path) != pl || pl == 0) {
            JS_FreeCString(ctx, path);
            JS_ThrowTypeError(ctx, "%s: the vocabulary path must be a non-empty string without NUL bytes", who);
            return -1;
        }
        rc = nlp_read_pure(path, own, n, limit);
        if (rc) {
            (void)nlp_read_throw(ctx, rc, path, who, limit);
            rc = -1;
        }
        JS_FreeCString(ctx, path);
        *p = *own;
        return rc;
    }
    if (JS_IsObject(v)) {
        int r = nlp_bytes_view(ctx, v, p, n, hold);
        if (r < 0)
            return -1;
        if (r > 0) {
            if (*n > limit) {
                JS_FreeValue(ctx, *hold);
                *hold = JS_UNDEFINED;
                JS_ThrowRangeError(ctx, "%s: the source is larger than %zu MiB", who, limit >> 20);
                return -1;
            }
            return 0;
        }
    }
    JS_ThrowTypeError(ctx, "%s: the vocabulary must be a file path or a byte view of .tiktoken text", who);
    return -1;
}

static const char* const nlp_factory_names[] = { "Tokenizer.fromTiktoken", "Tokenizer.encoding", "Tokenizer.fromTiktokenOffload", "Tokenizer.encodingOffload" };

typedef struct {
    int magic;
    int pat;
    NlpSpecials sp;
    char* path;
    const uint8_t* data;
    size_t n;
    uint8_t* own;
    int io;
    int sha_bad;
    dyn_tk_err_t err;
    dyn_tk_vocab_t* v;
} NlpTokLoad;

static void nlp_tok_load_release(NlpTokLoad* l)
{
    free(l->path);
    free(l->own);
    nlp_specials_free(&l->sp);
    if (l->v)
        dyn_tk_vocab_unref(l->v);
}

static int nlp_tok_load_source(JSContext* ctx, NlpTokLoad* l, JSValueConst src, const char* who, JSValue* hold)
{
    if (JS_IsString(src)) {
        size_t pl;
        const char* path = JS_ToCStringLenUTF8(ctx, &pl, src);
        if (!path)
            return -1;
        if (strlen(path) != pl || pl == 0) {
            JS_FreeCString(ctx, path);
            JS_ThrowTypeError(ctx, "%s: the vocabulary path must be a non-empty string without NUL bytes", who);
            return -1;
        }
        l->path = strdup(path);
        JS_FreeCString(ctx, path);
        if (!l->path) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        return 0;
    }
    if (JS_IsObject(src)) {
        const uint8_t* p = NULL;
        int r = nlp_bytes_view(ctx, src, &p, &l->n, hold);
        if (r < 0)
            return -1;
        if (r > 0) {
            if (l->n > NLP_MAX_VOCAB_FILE) {
                JS_ThrowRangeError(ctx, "%s: the source is larger than %zu MiB", who, NLP_MAX_VOCAB_FILE >> 20);
                return -1;
            }
            l->data = p;
            if (l->magic & 2) {
                l->own = (uint8_t*)malloc(l->n ? l->n : 1);
                if (!l->own) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                if (l->n)
                    memcpy(l->own, p, l->n);
                l->data = l->own;
            }
            return 0;
        }
    }
    JS_ThrowTypeError(ctx, "%s: the vocabulary must be a file path or a byte view of .tiktoken text", who);
    return -1;
}

static int nlp_tok_load_prepare(JSContext* ctx, NlpTokLoad* l, int argc, JSValueConst* argv, JSValue* hold)
{
    const char* who = nlp_factory_names[l->magic];
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue pv = JS_UNDEFINED, sv = JS_UNDEFINED, vv = JS_UNDEFINED;
    int rc = -1;
    if (!JS_IsUndefined(opts) && !JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    if (!(l->magic & 1)) {
        if (JS_IsObject(opts)) {
            if (dyn_opts_strict(ctx, opts, nlp_tok_keys, (int)countof(nlp_tok_keys)))
                return -1;
            pv = JS_GetPropertyStr(ctx, opts, "pattern");
            if (JS_IsException(pv))
                return -1;
            sv = JS_GetPropertyStr(ctx, opts, "special");
            if (JS_IsException(sv))
                goto out;
        }
        if (nlp_pattern_from(ctx, pv, who, &l->pat) < 0 || nlp_specials_from(ctx, sv, who, &l->sp) < 0)
            goto out;
        if (nlp_tok_load_source(ctx, l, argc > 0 ? argv[0] : JS_UNDEFINED, who, hold) < 0)
            goto out;
    } else {
        JSValueConst nv = argc > 0 ? argv[0] : JS_UNDEFINED;
        if (JS_IsObject(opts)) {
            if (dyn_opts_strict(ctx, opts, nlp_enc_keys, (int)countof(nlp_enc_keys)))
                return -1;
            vv = JS_GetPropertyStr(ctx, opts, "vocab");
            if (JS_IsException(vv))
                return -1;
        }
        if (JS_IsUndefined(vv)) {
            JS_ThrowTypeError(ctx, "%s: options.vocab (a .tiktoken file path or bytes) is required: the vocabulary is never embedded", who);
            goto out;
        }
        if (!JS_IsString(nv)) {
            JS_ThrowTypeError(ctx, "%s: the encoding name must be \"cl100k_base\" or \"o200k_base\"", who);
            goto out;
        }
        if (nlp_pattern_from(ctx, nv, who, &l->pat) < 0)
            goto out;
        if (nlp_tok_load_source(ctx, l, vv, who, hold) < 0)
            goto out;
    }
    rc = 0;
out:
    JS_FreeValue(ctx, pv);
    JS_FreeValue(ctx, sv);
    JS_FreeValue(ctx, vv);
    return rc;
}

static int nlp_tok_load_run(NlpTokLoad* l)
{
    const dyn_tk_special_t* sp = l->sp.sp;
    size_t nsp = l->sp.n;
    if (l->path) {
        l->io = nlp_read_pure(l->path, &l->own, &l->n, NLP_MAX_VOCAB_FILE);
        if (l->io)
            return 0;
        l->data = l->own;
    }
    if (l->magic & 1) {
        uint8_t dg[32];
        dyn_sha256(l->data, l->n, dg);
        if (memcmp(dg, nlp_sha256[l->pat], 32) != 0) {
            l->sha_bad = 1;
            return 0;
        }
        sp = l->pat == DYN_TK_PAT_O200K ? nlp_sp_o200k : nlp_sp_cl100k;
        nsp = l->pat == DYN_TK_PAT_O200K ? countof(nlp_sp_o200k) : countof(nlp_sp_cl100k);
    }
    l->v = dyn_tk_vocab_parse(l->data, l->n, l->pat, sp, nsp, &l->err);
    return 0;
}

static JSValue nlp_tok_load_finish(JSContext* ctx, NlpTokLoad* l)
{
    const char* who = nlp_factory_names[l->magic];
    NlpTok* tok;
    if (l->io)
        return nlp_read_throw(ctx, l->io, l->path, who, NLP_MAX_VOCAB_FILE);
    if (l->sha_bad)
        return JS_ThrowRangeError(ctx, "%s: the vocabulary is not the published %s file (sha256 differs; use fromTiktoken for a custom vocabulary)", who, nlp_pattern_names[l->pat]);
    if (!l->v)
        return nlp_throw_parse(ctx, &l->err, who);
    tok = (NlpTok*)calloc(1, sizeof *tok);
    if (!tok)
        return JS_ThrowOutOfMemory(ctx);
    tok->v = l->v;
    l->v = NULL;
    return dyn_res_wrap(ctx, JS_UNDEFINED, dyn_nlp_class_id, tok, nlp_tok_free);
}

static JSValue nlp_tok_load_entry(JSContext* ctx, void* arg)
{
    NlpTokLoad* l = (NlpTokLoad*)arg;
    JSValue res;
    (void)DYN_OFFLOAD_CPU(nlp_tok_load_run(l));
    res = nlp_tok_load_finish(ctx, l);
    nlp_tok_load_release(l);
    free(l);
    return res;
}

static JSValue nlp_factory(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    JSValue res = JS_EXCEPTION, hold = JS_UNDEFINED, p;
    NlpTokLoad* l = (NlpTokLoad*)calloc(1, sizeof *l);
    (void)this_val;
    if (!l) {
        JS_ThrowOutOfMemory(ctx);
        return magic & 2 ? nlp_reject(ctx) : JS_EXCEPTION;
    }
    l->magic = magic;
    l->pat = DYN_TK_PAT_CL100K;
    if (nlp_tok_load_prepare(ctx, l, argc, argv, &hold) == 0) {
        if (magic & 2) {
            JS_FreeValue(ctx, hold);
            p = dyn_fiber_start(ctx, nlp_tok_load_entry, l);
            if (JS_IsException(p)) {
                nlp_tok_load_release(l);
                free(l);
            }
            return p;
        }
        (void)nlp_tok_load_run(l);
        res = nlp_tok_load_finish(ctx, l);
    }
    JS_FreeValue(ctx, hold);
    nlp_tok_load_release(l);
    free(l);
    return magic & 2 ? nlp_reject(ctx) : res;
}

static const JSCFunctionListEntry nlp_proto[] = {
    JS_CFUNC_MAGIC_DEF("encode", 1, nlp_encode, 0),
    JS_CFUNC_MAGIC_DEF("count", 1, nlp_encode, 1),
    JS_CFUNC_MAGIC_DEF("encodeFull", 1, nlp_encode, 2),
    JS_CGETSET_DEF("model", nlp_get_model, NULL),
    JS_CFUNC_DEF("encodeInto", 2, nlp_encode_into),
    JS_CFUNC_DEF("encodeBatch", 1, nlp_encode_batch),
    JS_CFUNC_DEF("encodeBatchFull", 1, nlp_encode_batch_full),
    JS_CFUNC_MAGIC_DEF("decode", 1, nlp_decode, 0),
    JS_CFUNC_MAGIC_DEF("decodeBytes", 1, nlp_decode, 1),
    JS_CGETSET_DEF("vocabSize", nlp_get_vocab_size, NULL),
    JS_CGETSET_DEF("pattern", nlp_get_pattern, NULL),
    JS_CGETSET_DEF("specialTokens", nlp_get_special, NULL),
};

static const JSCFunctionListEntry nlp_statics[] = {
    JS_CFUNC_MAGIC_DEF("fromTiktoken", 1, nlp_factory, 0),
    JS_CFUNC_MAGIC_DEF("encoding", 2, nlp_factory, 1),
    JS_CFUNC_MAGIC_DEF("fromTiktokenOffload", 1, nlp_factory, 2),
    JS_CFUNC_MAGIC_DEF("encodingOffload", 2, nlp_factory, 3),
    JS_CFUNC_MAGIC_DEF("fromJSON", 1, nlp_hf_from_json, 0),
    JS_CFUNC_MAGIC_DEF("fromJSONOffload", 1, nlp_hf_from_json, 1),
};

static int nlp_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto, ctor, ta, zero;
    JSValueConst ta_args[1];
    if (dyn_register_class(ctx, m, &dyn_nlp_class_id, &nlp_class, nlp_proto, (int)countof(nlp_proto), nlp_ctor, "Tokenizer") < 0)
        return -1;
    zero = JS_NewInt32(ctx, 0);
    ta_args[0] = zero;
    ta = JS_NewTypedArray(ctx, 1, ta_args, JS_TYPED_ARRAY_UINT32);
    JS_FreeValue(ctx, zero);
    if (JS_IsException(ta))
        return -1;
    dyn_nlp_u32_class_id = JS_GetClassID(ta);
    JS_FreeValue(ctx, ta);
    proto = JS_GetClassProto(ctx, dyn_nlp_class_id);
    if (!JS_IsObject(proto))
        return -1;
    ctor = JS_GetPropertyStr(ctx, proto, "constructor");
    if (JS_IsException(ctor) || !JS_IsFunction(ctx, ctor)) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    if (JS_SetPropertyFunctionList(ctx, ctor, nlp_statics, (int)countof(nlp_statics)) < 0 || nlp_async_register(ctx, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_FreeValue(ctx, proto);
    JS_FreeValue(ctx, ctor);
    if (nlp_sketch_export(ctx, m) < 0 || nlp_lsh_export(ctx, m) < 0)
        return -1;
    return JS_SetModuleExport(ctx, m, "UnicodeNormalize", JS_NewCFunction(ctx, nlp_normalize_fn, "UnicodeNormalize", 2));
}

int js_nat_init_nlp(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:nlp", nlp_init_module);
    if (!m || JS_AddModuleExport(ctx, m, "Tokenizer") < 0 || JS_AddModuleExport(ctx, m, "UnicodeNormalize") < 0 || nlp_sketch_declare(ctx, m) < 0 || nlp_lsh_declare(ctx, m) < 0)
        return -1;
    return 0;
}

#endif
