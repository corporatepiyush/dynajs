#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

int tm_int(JSContext* ctx, JSValueConst v, const char* fn, const char* what, int lo, int hi, int* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s must be a number", fn, what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= (double)lo && d <= (double)hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "dyna:term %s: %s must be an integer %d..%d", fn, what, lo, hi);
        return -1;
    }
    *out = (int)d;
    return 0;
}

int tm_bool(JSContext* ctx, JSValueConst v, const char* fn, const char* what, int* out)
{
    if (!JS_IsBool(v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s must be a boolean", fn, what);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    return *out < 0 ? -1 : 0;
}

int tm_text(JSContext* ctx, JSValueConst v, const char* fn, const char* what, const char** p, size_t* n)
{
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s must be a string", fn, what);
        return -1;
    }
    *p = JS_ToCStringLenUTF8(ctx, n, v);
    if (!*p)
        return -1;
    if (*n > TM_TEXT_MAX) {
        JS_FreeCString(ctx, *p);
        *p = NULL;
        JS_ThrowRangeError(ctx, "dyna:term %s: %s is longer than %zu bytes", fn, what, TM_TEXT_MAX);
        return -1;
    }
    return 0;
}

int tm_prop(JSContext* ctx, JSValueConst obj, const char* key, JSValue* out)
{
    *out = JS_GetPropertyStr(ctx, obj, key);
    return JS_IsException(*out) ? -1 : 0;
}

JSValue tm_throw_code(JSContext* ctx, const char* fn, ptrdiff_t code)
{
    switch (code) {
    case ANSI_E_RANGE:
        return JS_ThrowRangeError(ctx, "dyna:term %s: argument out of range", fn);
    case ANSI_E_BIG:
        return JS_ThrowRangeError(ctx, "dyna:term %s: input too large", fn);
    case ANSI_E_SCHEME:
        return JS_ThrowTypeError(ctx, "dyna:term %s: URI scheme not allowed", fn);
    default:
        return JS_ThrowTypeError(ctx, "dyna:term %s: invalid text (control bytes, bad UTF-8, length or character set)", fn);
    }
}

DYN_MUST_USE static int dyn_term_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSValue ansi = JS_NewObject(ctx), vtp = JS_NewObject(ctx);
    if (JS_IsException(ansi) || JS_IsException(vtp))
        goto fail;
    if (JS_SetPropertyFunctionList(ctx, ansi, tm_ansi_funcs, tm_ansi_nfuncs) < 0 || JS_SetPropertyFunctionList(ctx, vtp, tm_vtp_funcs, tm_vtp_nfuncs) < 0 || tm_vtp_register(ctx, vtp) < 0)
        goto fail;
    if (JS_SetModuleExport(ctx, m, "ansi", ansi) < 0) {
        ansi = JS_UNDEFINED;
        goto fail;
    }
    ansi = JS_UNDEFINED;
    if (JS_SetModuleExport(ctx, m, "vtparse", vtp) < 0) {
        vtp = JS_UNDEFINED;
        goto fail;
    }
    vtp = JS_UNDEFINED;
    {
        JSValue le = JS_NewObject(ctx);
        if (JS_IsException(le))
            goto fail;
        if (JS_SetPropertyFunctionList(ctx, le, tm_le_funcs, tm_le_nfuncs) < 0 || tm_le_register(ctx, le) < 0) {
            JS_FreeValue(ctx, le);
            goto fail;
        }
        if (JS_SetModuleExport(ctx, m, "lineedit", le) < 0)
            goto fail;
    }
    if (tm_image_init(ctx, m) < 0)
        return -1;
    if (tm_grid_init(ctx, m) < 0)
        return -1;
    if (tm_layout_export(ctx, m) < 0)
        return -1;
    if (tm_tui_export(ctx, m) < 0)
        return -1;
    if (tm_keys_export(ctx, m) < 0 || tm_tty_export(ctx, m) < 0 || tm_prompt_export(ctx, m) < 0)
        return -1;
    if (tm_format_export(ctx, m) < 0)
        return -1;
    return 0;
fail:
    JS_FreeValue(ctx, ansi);
    JS_FreeValue(ctx, vtp);
    return -1;
}

int js_nat_init_term(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:term", dyn_term_init_module);
    if (!m)
        return -1;
    if (tm_image_exports(ctx, m) < 0)
        return -1;
    if (tm_grid_exports(ctx, m) < 0)
        return -1;
    if (tm_layout_declare(ctx, m) < 0)
        return -1;
    if (tm_tui_declare(ctx, m) < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "ansi") < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "vtparse") < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "lineedit") < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "format") < 0)
        return -1;
    if (tm_keys_declare(ctx, m) < 0)
        return -1;
    if (tm_tty_declare(ctx, m) < 0)
        return -1;
    return tm_prompt_declare(ctx, m);
}

#endif
