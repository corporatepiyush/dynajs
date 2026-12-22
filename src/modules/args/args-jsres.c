#include "args-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ARGS)

static JSValue one_value(JSContext* ctx, uint32_t type, const args_val* v)
{
    switch (type) {
    case ARGS_T_INT:
    case ARGS_T_COUNT:
        return JS_NewInt64(ctx, v->i);
    case ARGS_T_FLOAT:
        return JS_NewFloat64(ctx, v->d);
    case ARGS_T_BOOL:
        return JS_NewBool(ctx, v->i != 0);
    default:
        return JS_NewStringLenWtf8(ctx, v->s ? v->s : "", v->n);
    }
}

static JSValue many_values(JSContext* ctx, uint32_t type, uint32_t n, const args_val* v)
{
    JSValue arr = JS_NewArray(ctx);
    uint32_t i;
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < n; i++) {
        JSValue e = one_value(ctx, type, &v[i]);
        if (JS_IsException(e) || JS_DefinePropertyValueUint32(ctx, arr, i, e, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static const char* src_name(uint32_t s)
{
    return s == ARGS_SRC_CLI ? "cli" : s == ARGS_SRC_ENV ? "env" : s == ARGS_SRC_CONFIG ? "config" : "default";
}

JSValue ajs_path_array(JSContext* ctx, const args_cmd* leaf)
{
    const args_cmd* chain[ARGS_MAX_DEPTH + 2];
    const args_cmd* c;
    uint32_t n = 0, i;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (c = leaf; c && args_cmd_parent(c); c = args_cmd_parent(c))
        chain[n++] = c;
    for (i = 0; i < n; i++)
        if (JS_DefinePropertyValueUint32(ctx, arr, i, JS_NewString(ctx, args_cmd_name(chain[n - 1u - i])), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    return arr;
}

static int put(JSContext* ctx, JSValueConst obj, const char* key, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, obj, key, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

JSValue ajs_result_object(JSContext* ctx, const args_result* r)
{
    JSValue res = JS_NewObject(ctx), opts = JS_UNDEFINED, pos = JS_UNDEFINED, srcs = JS_UNDEFINED, unk = JS_UNDEFINED;
    uint32_t act = args_res_action(r), i, n, source, cnt;
    const args_val* v;
    const args_str* us;
    const args_cmd* leaf = args_res_cmd(r, args_res_depth(r) - 1u);
    if (JS_IsException(res))
        return res;
    opts = JS_NewObject(ctx);
    pos = JS_NewObject(ctx);
    srcs = JS_NewObject(ctx);
    unk = JS_NewArray(ctx);
    if (JS_IsException(opts) || JS_IsException(pos) || JS_IsException(srcs) || JS_IsException(unk))
        goto fail;
    if (act == ARGS_ACT_RUN) {
        n = args_res_nopts(r);
        for (i = 0; i < n; i++) {
            const args_opt* o = args_res_opt(r, i, &source, &cnt, &v);
            uint32_t t = args_opt_type(o);
            JSValue val = t == ARGS_T_LIST ? many_values(ctx, args_opt_item_type(o), cnt, v) : one_value(ctx, t, v);
            if (put(ctx, opts, args_opt_name(o), val))
                goto fail;
        }
        for (i = 0; i < n; i++) {
            const args_opt* o = args_res_opt(r, i, &source, &cnt, &v);
            if (put(ctx, srcs, args_opt_name(o), JS_NewString(ctx, src_name(source))))
                goto fail;
        }
        n = args_res_npos(r);
        for (i = 0; i < n; i++) {
            const args_pos* p = args_res_pos(r, i, &source, &cnt, &v);
            JSValue val = (args_pos_flags(p) & ARGS_F_VARIADIC) ? many_values(ctx, args_pos_type(p), cnt, v) : one_value(ctx, args_pos_type(p), v);
            if (put(ctx, pos, args_pos_name(p), val))
                goto fail;
        }
        us = args_res_unknown(r, &n);
        for (i = 0; i < n; i++)
            if (JS_DefinePropertyValueUint32(ctx, unk, i, JS_NewStringLenWtf8(ctx, us[i].s, us[i].n), JS_PROP_C_W_E) < 0)
                goto fail;
    }
    if (put(ctx, res, "action", JS_NewString(ctx, act == ARGS_ACT_RUN ? "run" : act == ARGS_ACT_HELP ? "help" : "version"))
        || put(ctx, res, "command", act == ARGS_ACT_VERSION ? JS_NewArray(ctx) : ajs_path_array(ctx, leaf)) || put(ctx, res, "options", JS_DupValue(ctx, opts))
        || put(ctx, res, "positionals", JS_DupValue(ctx, pos)) || put(ctx, res, "unknown", JS_DupValue(ctx, unk)) || put(ctx, res, "dashdash", JS_NewInt64(ctx, args_res_dashdash(r)))
        || put(ctx, res, "sources", JS_DupValue(ctx, srcs)))
        goto fail;
    JS_FreeValue(ctx, opts);
    JS_FreeValue(ctx, pos);
    JS_FreeValue(ctx, srcs);
    JS_FreeValue(ctx, unk);
    return res;
fail:
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, opts);
    JS_FreeValue(ctx, pos);
    JS_FreeValue(ctx, srcs);
    JS_FreeValue(ctx, unk);
    return JS_EXCEPTION;
}

JSValue ajs_usage_error(JSContext* ctx, const args_result* r)
{
    JSValue err = JS_NewError(ctx), proto, sug;
    uint32_t i, n = args_res_nsuggest(r);
    if (JS_IsException(err))
        return err;
    proto = JS_GetClassProto(ctx, ajs_err_class_id);
    if (JS_IsObject(proto) && JS_SetPrototype(ctx, err, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, proto);
    sug = JS_NewArray(ctx);
    if (JS_IsException(sug)) {
        JS_FreeValue(ctx, err);
        return sug;
    }
    for (i = 0; i < n; i++)
        if (JS_DefinePropertyValueUint32(ctx, sug, i, JS_NewString(ctx, args_res_suggest(r, i)), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, sug);
            JS_FreeValue(ctx, err);
            return JS_EXCEPTION;
        }
    if (put(ctx, err, "message", JS_NewStringLenWtf8(ctx, args_res_message(r), strlen(args_res_message(r)))) || put(ctx, err, "code", JS_NewString(ctx, args_res_error_name(args_res_code(r))))
        || put(ctx, err, "exitCode", JS_NewInt32(ctx, ARGS_EXIT_USAGE)) || put(ctx, err, "command", ajs_path_array(ctx, args_res_cmd(r, args_res_depth(r) - 1u)))
        || put(ctx, err, "subject", JS_NewString(ctx, args_res_subject(r))) || put(ctx, err, "suggestions", JS_DupValue(ctx, sug))) {
        JS_FreeValue(ctx, sug);
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, sug);
    return err;
}

#endif
