#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

typedef struct {
    uint8_t kind, final, priv, ninter, nparams, term, what;
    uint8_t inter[VTP_INTER_MAX];
    uint32_t colon, poff, doff, dlen;
} tm_ev_t;

typedef struct {
    tm_ev_t* ev;
    size_t n, cap;
    int32_t* par;
    size_t np, pcap;
    uint8_t* ar;
    size_t an, acap;
    int oom;
} tm_buf_t;

static JSClassID tm_parser_class_id;

static void* tm_alloc(void* ptr, size_t n)
{
    if (!n) {
        dyn_nat_free(ptr);
        return NULL;
    }
    return dyn_nat_realloc(ptr, n);
}

static int grow(void** p, size_t* cap, size_t need, size_t esz)
{
    size_t nc = *cap ? *cap : 64;
    void* np;
    if (need <= *cap)
        return 0;
    while (nc < need)
        nc *= 2;
    np = dyn_nat_realloc(*p, nc * esz);
    if (!np)
        return -1;
    *p = np;
    *cap = nc;
    return 0;
}

static void buf_reset(tm_buf_t* b)
{
    b->n = b->np = b->an = 0;
    b->oom = 0;
    if (b->acap > ((size_t)4 << 20)) {
        dyn_nat_free(b->ar);
        b->ar = NULL;
        b->acap = 0;
    }
    if (b->cap > ((size_t)1 << 17)) {
        dyn_nat_free(b->ev);
        b->ev = NULL;
        b->cap = 0;
    }
    if (b->pcap > ((size_t)1 << 20)) {
        dyn_nat_free(b->par);
        b->par = NULL;
        b->pcap = 0;
    }
}

static void buf_free(tm_buf_t* b)
{
    dyn_nat_free(b->ev);
    dyn_nat_free(b->par);
    dyn_nat_free(b->ar);
    memset(b, 0, sizeof *b);
}

static void collect(void* ud, const vtp_event_t* e)
{
    tm_buf_t* b = (tm_buf_t*)ud;
    tm_ev_t* t;
    if (b->oom)
        return;
    if ((e->kind == VTP_TEXT || e->kind == VTP_DCS_DATA) && b->n && b->ev[b->n - 1].kind == (uint8_t)e->kind) {
        if (grow((void**)&b->ar, &b->acap, b->an + e->len, 1)) {
            b->oom = 1;
            return;
        }
        memcpy(b->ar + b->an, e->data, e->len);
        b->an += e->len;
        b->ev[b->n - 1].dlen += (uint32_t)e->len;
        return;
    }
    if (grow((void**)&b->ev, &b->cap, b->n + 1, sizeof(tm_ev_t))) {
        b->oom = 1;
        return;
    }
    t = &b->ev[b->n];
    memset(t, 0, sizeof *t);
    t->kind = (uint8_t)e->kind;
    t->final = e->final;
    t->term = e->term;
    t->what = e->what;
    if (e->kind == VTP_CSI || e->kind == VTP_DCS_START || e->kind == VTP_ESC) {
        t->priv = e->priv;
        t->ninter = e->ninter;
        memcpy(t->inter, e->inter, e->ninter);
        if (e->kind != VTP_ESC) {
            t->nparams = e->nparams;
            t->colon = e->colon;
            t->poff = (uint32_t)b->np;
            if (e->nparams > 0) {
                if (grow((void**)&b->par, &b->pcap, b->np + e->nparams, sizeof(int32_t))) {
                    b->oom = 1;
                    return;
                }
                memcpy(b->par + b->np, e->params, (size_t)e->nparams * sizeof(int32_t));
                b->np += e->nparams;
            }
        }
    }
    if (e->data && e->len) {
        if (grow((void**)&b->ar, &b->acap, b->an + e->len, 1)) {
            b->oom = 1;
            return;
        }
        t->doff = (uint32_t)b->an;
        t->dlen = (uint32_t)e->len;
        memcpy(b->ar + b->an, e->data, e->len);
        b->an += e->len;
    } else if (e->kind == VTP_TEXT || e->kind == VTP_DCS_DATA) {
        t->doff = (uint32_t)b->an;
    }
    b->n++;
}

enum {
    A_TYPE,
    A_TEXT,
    A_CODE,
    A_INTER,
    A_FINAL,
    A_PRIV,
    A_PARAMS,
    A_DATA,
    A_TERM,
    A_IN,
    A_EXEC,
    A_ESC,
    A_CSI,
    A_DCS_START,
    A_OSC,
    A_APC,
    A_PM,
    A_SOS,
    A_DCS_DATA,
    A_DCS_END,
    A_OVERFLOW,
    A_BEL,
    A_ST,
    A_C1,
    A_CANCEL,
    A_LIMIT,
    A_DCS,
    A_COUNT
};

static const char* const ATOM_NAME[A_COUNT] = { "type", "text", "code", "intermediates", "final", "private", "params", "data", "term", "in", "exec", "esc", "csi", "dcs-start", "osc", "apc", "pm", "sos", "dcs-data", "dcs-end", "overflow", "bel", "st", "c1", "cancel", "limit", "dcs" };

#define TM_AT_SHAPES 12
#define TM_AT_PROPS 8

typedef struct {
    JSRuntime* rt;
    JSAtom a[A_COUNT];
    JSShapeCache sh[TM_AT_SHAPES];
    JSAtom pa[TM_AT_PROPS];
    JSValue pv[TM_AT_PROPS];
    int pn;
} tm_at_t;

typedef struct {
    vtp_t* p;
    tm_buf_t b;
    tm_at_t at;
} tm_parser_t;

static JSAtom at_get(JSContext* ctx, tm_at_t* at, int id)
{
    if (!at->a[id])
        at->a[id] = JS_NewAtom(ctx, ATOM_NAME[id]);
    return at->a[id];
}

static void at_free(JSRuntime* rt, tm_at_t* at)
{
    int i;
    for (i = 0; i < A_COUNT; i++)
        if (at->a[i])
            JS_FreeAtomRT(rt, at->a[i]);
    for (i = 0; i < TM_AT_SHAPES; i++)
        JS_FreeShapeCache(rt, &at->sh[i]);
}

static void at_drop(JSContext* ctx, tm_at_t* at)
{
    while (at->pn) {
        at->pn--;
        JS_FreeAtom(ctx, at->pa[at->pn]);
        JS_FreeValue(ctx, at->pv[at->pn]);
    }
}

static int put(JSContext* ctx, tm_at_t* at, int key, JSValue v)
{
    JSAtom k;
    if (JS_IsException(v))
        return -1;
    k = at_get(ctx, at, key);
    if (!k || at->pn >= TM_AT_PROPS) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    at->pa[at->pn] = JS_DupAtom(ctx, k);
    at->pv[at->pn++] = v;
    return 0;
}

static int put_name(JSContext* ctx, tm_at_t* at, int key, int name)
{
    JSAtom k = at_get(ctx, at, name);
    if (!k)
        return -1;
    return put(ctx, at, key, JS_AtomToValue(ctx, k));
}

static int put_ascii(JSContext* ctx, tm_at_t* at, int key, const uint8_t* p, size_t n)
{
    return put(ctx, at, key, JS_NewStringLen(ctx, (const char*)p, n));
}

static int put_params(JSContext* ctx, tm_at_t* at, const tm_buf_t* b, const tm_ev_t* t)
{
    JSValue outer = JS_NewArray(ctx), grp = JS_UNDEFINED;
    uint32_t i, ng = 0, gn = 0;
    if (JS_IsException(outer))
        return -1;
    for (i = 0; i < t->nparams; i++) {
        if (i == 0 || !((t->colon >> i) & 1)) {
            if (!JS_IsUndefined(grp) && JS_DefinePropertyValueUint32(ctx, outer, ng++, grp, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, outer);
                return -1;
            }
            grp = JS_NewArray(ctx);
            gn = 0;
            if (JS_IsException(grp)) {
                JS_FreeValue(ctx, outer);
                return -1;
            }
        }
        if (JS_DefinePropertyValueUint32(ctx, grp, gn++, JS_NewInt32(ctx, b->par[t->poff + i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, grp);
            JS_FreeValue(ctx, outer);
            return -1;
        }
    }
    if (!JS_IsUndefined(grp) && JS_DefinePropertyValueUint32(ctx, outer, ng++, grp, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, outer);
        return -1;
    }
    return put(ctx, at, A_PARAMS, outer);
}

static int termname(int t)
{
    switch (t) {
    case VTP_TERM_BEL:
        return A_BEL;
    case VTP_TERM_ST:
        return A_ST;
    case VTP_TERM_C1:
        return A_C1;
    case VTP_TERM_ABORT:
        return A_CANCEL;
    default:
        return A_LIMIT;
    }
}

static int whatname(int w)
{
    switch (w) {
    case VTP_CSI:
        return A_CSI;
    case VTP_ESC:
        return A_ESC;
    case VTP_OSC:
        return A_OSC;
    case VTP_DCS_START:
    case VTP_DCS_DATA:
        return A_DCS;
    case VTP_APC:
        return A_APC;
    case VTP_PM:
        return A_PM;
    default:
        return A_SOS;
    }
}

static JSValue event_obj(JSContext* ctx, tm_at_t* at, const tm_buf_t* b, const tm_ev_t* t)
{
    const uint8_t* d = b->ar ? b->ar + t->doff : (const uint8_t*)"";
    int r = 0;
    at->pn = 0;
    switch (t->kind) {
    case VTP_TEXT:
        r = put_name(ctx, at, A_TYPE, A_TEXT) || put(ctx, at, A_TEXT, dyn_utf8_lossy_string(ctx, d, t->dlen));
        break;
    case VTP_EXEC:
        r = put_name(ctx, at, A_TYPE, A_EXEC) || put(ctx, at, A_CODE, JS_NewInt32(ctx, t->final));
        break;
    case VTP_ESC:
        r = put_name(ctx, at, A_TYPE, A_ESC) || put_ascii(ctx, at, A_INTER, t->inter, t->ninter) || put_ascii(ctx, at, A_FINAL, &t->final, 1);
        break;
    case VTP_CSI:
    case VTP_DCS_START:
        r = put_name(ctx, at, A_TYPE, t->kind == VTP_CSI ? A_CSI : A_DCS_START) || put_ascii(ctx, at, A_PRIV, &t->priv, t->priv ? 1 : 0) || put_params(ctx, at, b, t) || put_ascii(ctx, at, A_INTER, t->inter, t->ninter) || put_ascii(ctx, at, A_FINAL, &t->final, 1);
        break;
    case VTP_OSC: {
        size_t rest;
        int32_t code = vtp_osc_split(d, t->dlen, &rest);
        r = put_name(ctx, at, A_TYPE, A_OSC) || put(ctx, at, A_CODE, JS_NewInt32(ctx, code)) || put(ctx, at, A_DATA, dyn_utf8_lossy_string(ctx, d + rest, t->dlen - rest)) || put_name(ctx, at, A_TERM, termname(t->term));
        break;
    }
    case VTP_APC:
    case VTP_PM:
    case VTP_SOS:
        r = put_name(ctx, at, A_TYPE, t->kind == VTP_APC ? A_APC : t->kind == VTP_PM ? A_PM : A_SOS) || put(ctx, at, A_DATA, dyn_utf8_lossy_string(ctx, d, t->dlen)) || put_name(ctx, at, A_TERM, termname(t->term));
        break;
    case VTP_DCS_DATA:
        r = put_name(ctx, at, A_TYPE, A_DCS_DATA) || put(ctx, at, A_DATA, dyn_utf8_lossy_string(ctx, d, t->dlen));
        break;
    case VTP_DCS_END:
        r = put_name(ctx, at, A_TYPE, A_DCS_END) || put_name(ctx, at, A_TERM, termname(t->term));
        break;
    default:
        r = put_name(ctx, at, A_TYPE, A_OVERFLOW) || put_name(ctx, at, A_IN, whatname(t->what));
        break;
    }
    if (r) {
        at_drop(ctx, at);
        return JS_EXCEPTION;
    }
    r = at->pn;
    at->pn = 0;
    return JS_NewObjectFromProps(ctx, &at->sh[((unsigned)t->kind * 2u + (unsigned)(r > 3)) % TM_AT_SHAPES], r, at->pa, at->pv);
}

static JSValue build(JSContext* ctx, tm_at_t* at, const tm_buf_t* b)
{
    JSValue arr = JS_NewArray(ctx);
    size_t i;
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < b->n; i++) {
        JSValue o = event_obj(ctx, at, b, &b->ev[i]);
        if (JS_IsException(o) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, o, JS_PROP_C_W_E) < 0) {
            
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    
    return arr;
}

int tm_view(JSContext* ctx, JSValueConst v, const char* fn, size_t max, tm_view_t* w)
{
    const uint8_t* src = NULL;
    size_t len = 0;
    const char* owned = NULL;
    JSValue hold = JS_UNDEFINED;
    int kind_is_shared = 0;
    memset(w, 0, sizeof *w);
    w->hold = JS_UNDEFINED;
    if (JS_IsString(v)) {
        owned = JS_ToCStringLenUTF8(ctx, &len, v);
        if (!owned)
            return -1;
        src = (const uint8_t*)owned;
    } else {
        size_t off, vl, bpe, ab;
        uint8_t* base;
        int kind = JS_GetBufferKind(v);
        if (kind == JS_BUFFER_KIND_VIEW) {
            JSValue buf = JS_GetArrayBufferView(ctx, v, &off, &vl, &bpe);
            if (JS_IsException(buf))
                return -1;
            if (bpe != 1) {
                JS_FreeValue(ctx, buf);
                JS_ThrowTypeError(ctx, "dyna:term %s: data must be a string or a byte view", fn);
                return -1;
            }
            base = JS_GetArrayBuffer(ctx, &ab, buf);
            if (!base && JS_HasException(ctx)) {
                JS_FreeValue(ctx, buf);
                return -1;
            }
            if (off > ab || vl > ab - off) {
                JS_FreeValue(ctx, buf);
                JS_ThrowTypeError(ctx, "dyna:term %s: invalid byte view", fn);
                return -1;
            }
            hold = buf;
            kind_is_shared = JS_IsSharedArrayBuffer(buf);
            src = base ? base + off : (const uint8_t*)"";
            len = vl;
        } else if (kind == JS_BUFFER_KIND_BUFFER && !JS_IsSharedArrayBuffer(v)) {
            base = JS_GetArrayBuffer(ctx, &ab, v);
            if (!base && JS_HasException(ctx))
                return -1;
            src = base ? base : (const uint8_t*)"";
            len = ab;
        } else {
            JS_ThrowTypeError(ctx, "dyna:term %s: data must be a string or a byte view", fn);
            return -1;
        }
    }
    if (len > max) {
        JS_FreeCString(ctx, owned);
        JS_FreeValue(ctx, hold);
        JS_ThrowRangeError(ctx, "dyna:term %s: data is longer than %zu bytes", fn, max);
        return -1;
    }
    if (kind_is_shared) {
        w->copy = (uint8_t*)js_malloc(ctx, len ? len : 1);
        if (!w->copy) {
            JS_FreeValue(ctx, hold);
            return -1;
        }
        memcpy(w->copy, src, len);
        src = w->copy;
    }
    w->p = src;
    w->n = len;
    w->str = owned;
    w->hold = hold;
    return 0;
}

void tm_view_end(JSContext* ctx, tm_view_t* w)
{
    JS_FreeCString(ctx, w->str);
    JS_FreeValue(ctx, w->hold);
    js_free(ctx, w->copy);
}

int tm_bytes(JSContext* ctx, JSValueConst v, const char* fn, size_t max, uint8_t** out, size_t* n)
{
    tm_view_t w;
    *out = NULL;
    *n = 0;
    if (tm_view(ctx, v, fn, max, &w))
        return -1;
    *out = (uint8_t*)js_malloc(ctx, w.n ? w.n : 1);
    if (*out) {
        memcpy(*out, w.p, w.n);
        *n = w.n;
    }
    tm_view_end(ctx, &w);
    return *out ? 0 : -1;
}

static int cfg_arg(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* fn, vtp_cfg_t* cfg)
{
    static const char* const keys[] = { "maxOsc", "maxApc", "maxDcs", "c1" };
    int k;
    memset(cfg, 0, sizeof *cfg);
    cfg->alloc = tm_alloc;
    if (argc <= idx || JS_IsUndefined(argv[idx]) || JS_IsNull(argv[idx]))
        return 0;
    if (dyn_opts_bag(ctx, argc, argv, idx, keys, 4, fn))
        return -1;
    for (k = 0; k < 4; k++) {
        JSValue v;
        int r = 0, x;
        if (tm_prop(ctx, argv[idx], keys[k], &v))
            return -1;
        if (!JS_IsUndefined(v)) {
            if (k == 3) {
                r = tm_bool(ctx, v, fn, "c1", &x);
                if (!r && x)
                    cfg->flags |= VTP_C1;
            } else {
                r = tm_int(ctx, v, fn, keys[k], (int)VTP_LIMIT_MIN, (int)VTP_LIMIT_MAX, &x);
                if (!r)
                    (k == 0 ? &cfg->max_osc : k == 1 ? &cfg->max_apc : &cfg->max_dcs)[0] = (uint32_t)x;
            }
        }
        JS_FreeValue(ctx, v);
        if (r)
            return -1;
    }
    return 0;
}

static int run_feed(JSContext* ctx, vtp_t* p, tm_buf_t* b, tm_at_t* at, JSValueConst data, int has, int finish, JSValue* out, const char* fn)
{
    tm_view_t w = { 0 };
    int rc = 0;
    w.hold = JS_UNDEFINED;
    if (has && tm_view(ctx, data, fn, TM_FEED_MAX, &w))
        return -1;
    buf_reset(b);
    if (has)
        rc = vtp_feed(p, w.p, w.n, collect, b);
    if (finish)
        vtp_finish(p, collect, b);
    tm_view_end(ctx, &w);
    if (b->oom || rc < 0) {
        buf_reset(b);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    *out = build(ctx, at, b);
    buf_reset(b);
    return JS_IsException(*out) ? -1 : 0;
}

static void parser_dispose(void* native)
{
    tm_parser_t* np = (tm_parser_t*)native;
    vtp_free(np->p);
    buf_free(&np->b);
    at_free(np->at.rt, &np->at);
    dyn_nat_free(np);
}

static void parser_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    tm_parser_t* np = (tm_parser_t*)dyn_res_peek(val, tm_parser_class_id);
    int i;
    if (np)
        for (i = 0; i < TM_AT_SHAPES; i++)
            JS_MarkShapeCache(rt, &np->at.sh[i], mark_func);
}

static const JSClassDef tm_parser_class = {
    "Parser",
    .finalizer = dyn_res_finalizer,
    .gc_mark = parser_mark,
};

static JSValue parser_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    vtp_cfg_t cfg;
    tm_parser_t* np;
    if (cfg_arg(ctx, argc, argv, 0, "vtparse.Parser", &cfg))
        return JS_EXCEPTION;
    np = (tm_parser_t*)dyn_nat_calloc(1, sizeof *np);
    if (!np)
        return JS_ThrowOutOfMemory(ctx);
    np->at.rt = JS_GetRuntime(ctx);
    np->p = vtp_new(&cfg);
    if (!np->p) {
        dyn_nat_free(np);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_res_wrap(ctx, new_target, tm_parser_class_id, np, parser_dispose);
}

static JSValue parser_op(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    tm_parser_t* np = (tm_parser_t*)dyn_res_native(ctx, this_val, tm_parser_class_id);
    JSValue out = JS_UNDEFINED;
    if (!np)
        return JS_EXCEPTION;
    if (magic == 2) {
        vtp_reset(np->p);
        return JS_UNDEFINED;
    }
    if (magic == 0 && argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term vtparse.Parser.feed: data is required");
    if (run_feed(ctx, np->p, &np->b, &np->at, magic == 0 ? argv[0] : JS_UNDEFINED, magic == 0, magic == 1, &out, magic == 0 ? "vtparse.Parser.feed" : "vtparse.Parser.end"))
        return JS_EXCEPTION;
    return out;
}

static JSValue vtp_parse(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    vtp_cfg_t cfg;
    vtp_t* p;
    tm_buf_t b;
    tm_at_t at;
    JSValue out = JS_UNDEFINED, res = JS_EXCEPTION;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term vtparse.parse: data is required");
    if (cfg_arg(ctx, argc, argv, 1, "vtparse.parse", &cfg))
        return JS_EXCEPTION;
    p = vtp_new(&cfg);
    if (!p)
        return JS_ThrowOutOfMemory(ctx);
    memset(&b, 0, sizeof b);
    memset(&at, 0, sizeof at);
    if (!run_feed(ctx, p, &b, &at, argv[0], 1, 1, &out, "vtparse.parse"))
        res = out;
    at_free(JS_GetRuntime(ctx), &at);
    vtp_free(p);
    buf_free(&b);
    return res;
}

static const JSCFunctionListEntry tm_parser_proto[] = {
    JS_CFUNC_MAGIC_DEF("feed", 1, parser_op, 0),
    JS_CFUNC_MAGIC_DEF("end", 0, parser_op, 1),
    JS_CFUNC_MAGIC_DEF("reset", 0, parser_op, 2),
};

const JSCFunctionListEntry tm_vtp_funcs[] = {
    JS_CFUNC_DEF("parse", 2, vtp_parse),
    JS_PROP_INT32_DEF("maxFeedBytes", (int32_t)TM_FEED_MAX, JS_PROP_ENUMERABLE),
};

const int tm_vtp_nfuncs = (int)countof(tm_vtp_funcs);

int tm_vtp_register(JSContext* ctx, JSValueConst target)
{
    return dyn_register_target_class(ctx, target, &tm_parser_class_id, &tm_parser_class, tm_parser_proto,
        (int)countof(tm_parser_proto), parser_ctor, 0, "Parser", 1);
}

#endif
