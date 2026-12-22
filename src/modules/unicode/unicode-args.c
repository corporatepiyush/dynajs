#include "unicode-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_UNICODE)

void uwj_args_init(JSContext* ctx, uwj_args* a)
{
    (void)ctx;
    memset(a, 0, sizeof *a);
    a->o = uw_opts_default();
    a->ellipsis = JS_UNDEFINED;
    a->fill = JS_UNDEFINED;
}

void uwj_args_free(JSContext* ctx, uwj_args* a)
{
    JS_FreeValue(ctx, a->ellipsis);
    JS_FreeValue(ctx, a->fill);
    a->ellipsis = JS_UNDEFINED;
    a->fill = JS_UNDEFINED;
}

int uwj_poll(void* ud)
{
    return JS_CheckInterrupt((JSContext*)ud) != 0;
}

JSValue uwj_str(JSContext* ctx, const uint8_t* p, size_t n)
{
    return JS_NewStringLenWtf8(ctx, (const char*)p, n);
}

int uwj_columns(JSContext* ctx, JSValueConst v, const char* what, double max, int allow_inf, uint64_t* out)
{
    double d;
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (allow_inf && isinf(d) && d > 0) {
        *out = UINT64_MAX;
        return 0;
    }
    if (!(d >= 0) || d != floor(d) || d > max) {
        JS_ThrowRangeError(ctx, "dyna:unicode: %s must be an integer from 0 to %.0f", what, max);
        return -1;
    }
    *out = (uint64_t)d;
    return 0;
}

static int uwj_enum(JSContext* ctx, JSValueConst obj, const char* key, const char* const* names, int n, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    const char* s;
    int i;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "dyna:unicode: %s must be a string", key);
        return -1;
    }
    s = dyn_nat_cstring_nonul(ctx, v, "unicode option value");
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    for (i = 0; i < n; i++)
        if (!strcmp(s, names[i])) {
            JS_FreeCString(ctx, s);
            *out = i;
            return 0;
        }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "dyna:unicode: unknown %s", key);
    return -1;
}

static int uwj_flag(JSContext* ctx, JSValueConst obj, const char* key, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    int b;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    b = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (b < 0)
        return -1;
    *out = b;
    return 0;
}

static int uwj_string_opt(JSContext* ctx, JSValueConst obj, const char* key, JSValue* out)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "dyna:unicode: %s must be a string", key);
        return -1;
    }
    *out = v;
    return 0;
}

int uwj_parse_opts(JSContext* ctx, JSValueConst v, unsigned allow, uwj_args* a)
{
    static const char* const positions[] = { "end", "start", "middle" };
    static const char* const aligns[] = { "left", "right", "center" };
    static const struct {
        unsigned bit;
        const char* key;
    } known[] = { { UWJ_A_AMBIGUOUS, "ambiguous" }, { UWJ_A_TAB, "tabSize" }, { UWJ_A_MULTILINE, "multiline" }, { UWJ_A_POSITION, "position" }, { UWJ_A_ELLIPSIS, "ellipsis" },
        { UWJ_A_ALIGN, "align" }, { UWJ_A_FILL, "fill" }, { UWJ_A_HARD, "hard" }, { UWJ_A_TRIM, "trim" } };
    const char* keys[sizeof known / sizeof known[0]];
    int nkeys = 0;
    size_t ki;
    JSValue p;
    uint64_t u;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "dyna:unicode: options must be an object");
        return -1;
    }
    for (ki = 0; ki < sizeof known / sizeof known[0]; ki++)
        if (allow & known[ki].bit)
            keys[nkeys++] = known[ki].key;
    if (dyn_opts_strict(ctx, v, keys, nkeys))
        return -1;
    if (allow & UWJ_A_AMBIGUOUS) {
        p = JS_GetPropertyStr(ctx, v, "ambiguous");
        if (JS_IsException(p))
            return -1;
        if (!JS_IsUndefined(p)) {
            if (uwj_columns(ctx, p, "ambiguous", 2, 0, &u)) {
                JS_FreeValue(ctx, p);
                return -1;
            }
            JS_FreeValue(ctx, p);
            if (u < 1) {
                JS_ThrowRangeError(ctx, "dyna:unicode: ambiguous must be 1 or 2");
                return -1;
            }
            a->o.ambiguous = (uint32_t)u;
        }
    }
    if (allow & UWJ_A_TAB) {
        p = JS_GetPropertyStr(ctx, v, "tabSize");
        if (JS_IsException(p))
            return -1;
        if (!JS_IsUndefined(p)) {
            int rc = uwj_columns(ctx, p, "tabSize", UWJ_MAX_TAB, 0, &u);
            JS_FreeValue(ctx, p);
            if (rc)
                return -1;
            a->o.tab = (uint32_t)u;
        }
    }
    if ((allow & UWJ_A_MULTILINE) && uwj_flag(ctx, v, "multiline", &a->o.multiline))
        return -1;
    if ((allow & UWJ_A_HARD) && uwj_flag(ctx, v, "hard", &a->hard))
        return -1;
    if ((allow & UWJ_A_TRIM) && uwj_flag(ctx, v, "trim", &a->trim))
        return -1;
    if ((allow & UWJ_A_POSITION) && uwj_enum(ctx, v, "position", positions, 3, &a->position))
        return -1;
    if ((allow & UWJ_A_ALIGN) && uwj_enum(ctx, v, "align", aligns, 3, &a->align))
        return -1;
    if ((allow & UWJ_A_ELLIPSIS) && uwj_string_opt(ctx, v, "ellipsis", &a->ellipsis))
        return -1;
    if ((allow & UWJ_A_FILL) && uwj_string_opt(ctx, v, "fill", &a->fill))
        return -1;
    return 0;
}

static int uwj_bytes_of(JSContext* ctx, JSValueConst v, uwj_text* t)
{
    size_t off = 0, len = 0, bpe = 1, ab = 0;
    uint8_t* base;
    JSValue buf;
    int kind = JS_GetBufferKind(v), shared;
    if (kind == JS_BUFFER_KIND_VIEW) {
        buf = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        if (JS_IsException(buf))
            return -1;
        if (bpe != 1) {
            JS_FreeValue(ctx, buf);
            JS_ThrowTypeError(ctx, "dyna:unicode: text must be a string or a byte view");
            return -1;
        }
    } else {
        buf = JS_DupValue(ctx, v);
    }
    shared = JS_IsSharedArrayBuffer(buf);
    base = JS_GetArrayBuffer(ctx, &ab, buf);
    if (!base) {
        if (ab == 0 && !JS_IsArrayBufferDetached(buf) && !JS_HasUncatchableException(ctx)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            t->hold = buf;
            t->p = (const uint8_t*)"";
            t->n = 0;
            return 0;
        }
        JS_FreeValue(ctx, buf);
        return -1;
    }
    if (kind != JS_BUFFER_KIND_VIEW)
        len = ab;
    if (off > ab || len > ab - off) {
        JS_FreeValue(ctx, buf);
        JS_ThrowTypeError(ctx, "dyna:unicode: invalid byte view");
        return -1;
    }
    if (shared && len) {
        t->copy = js_malloc(ctx, len);
        if (!t->copy) {
            JS_FreeValue(ctx, buf);
            return -1;
        }
        memcpy(t->copy, base + off, len);
        t->p = t->copy;
    } else
        t->p = base + off;
    t->n = len;
    t->hold = buf;
    return 0;
}

int uwj_text_get(JSContext* ctx, JSValueConst v, int allow_bytes, uwj_text* t)
{
    memset(t, 0, sizeof *t);
    t->hold = JS_UNDEFINED;
    if (JS_IsString(v)) {
        t->cs = JS_ToCStringLenUTF8(ctx, &t->n, v);
        if (!t->cs)
            return -1;
        t->p = (const uint8_t*)t->cs;
        return 0;
    }
    if (allow_bytes && JS_GetBufferKind(v) != JS_BUFFER_KIND_NONE)
        return uwj_bytes_of(ctx, v, t);
    JS_ThrowTypeError(ctx, allow_bytes ? "dyna:unicode: text must be a string or a byte view" : "dyna:unicode: text must be a string");
    return -1;
}

void uwj_text_free(JSContext* ctx, uwj_text* t)
{
    if (t->cs)
        JS_FreeCString(ctx, t->cs);
    if (t->copy)
        js_free(ctx, t->copy);
    JS_FreeValue(ctx, t->hold);
    t->cs = NULL;
    t->copy = NULL;
    t->hold = JS_UNDEFINED;
}

#endif
