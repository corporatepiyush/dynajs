#include "test-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TEST)

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

JSClassID dyn_test_spy_class_id;
JSClassID dyn_test_clock_class_id;

typedef enum {
    SPY_MODE_UNDEF = 0,
    SPY_MODE_THROUGH,
    SPY_MODE_RETVAL,
    SPY_MODE_RETVALS,
    SPY_MODE_FAKE,
    SPY_MODE_THROW,
} spy_mode_t;

typedef struct {
    JSValue calls;
    JSValue target_obj;
    JSAtom target_prop;
    int has_orig;
    int was_own;
    JSValue orig_fn;
    spy_mode_t mode;
    JSValue ret_val;
    JSValue ret_vals;
    uint32_t ret_idx;
    JSValue fake_fn;
    JSValue throw_val;
} dyn_spy_t;

static void spy_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_spy_t* sp = (dyn_spy_t*)JS_GetOpaque(val, dyn_test_spy_class_id);
    if (!sp)
        return;
    JS_FreeValueRT(rt, sp->calls);
    JS_FreeValueRT(rt, sp->target_obj);
    if (sp->has_orig)
        JS_FreeAtomRT(rt, sp->target_prop);
    JS_FreeValueRT(rt, sp->orig_fn);
    JS_FreeValueRT(rt, sp->ret_val);
    JS_FreeValueRT(rt, sp->ret_vals);
    JS_FreeValueRT(rt, sp->fake_fn);
    JS_FreeValueRT(rt, sp->throw_val);
    free(sp);
}

static void spy_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_spy_t* sp = (dyn_spy_t*)JS_GetOpaque(val, dyn_test_spy_class_id);
    if (!sp)
        return;
    JS_MarkValue(rt, sp->calls, mark_func);
    JS_MarkValue(rt, sp->target_obj, mark_func);
    JS_MarkValue(rt, sp->orig_fn, mark_func);
    JS_MarkValue(rt, sp->ret_val, mark_func);
    JS_MarkValue(rt, sp->ret_vals, mark_func);
    JS_MarkValue(rt, sp->fake_fn, mark_func);
    JS_MarkValue(rt, sp->throw_val, mark_func);
}

static JSValue spy_call_trap(JSContext* ctx, JSValueConst func_obj, JSValueConst this_val,
    int argc, JSValueConst* argv, int flags)
{
    dyn_spy_t* sp = (dyn_spy_t*)JS_GetOpaque(func_obj, dyn_test_spy_class_id);
    JSValue rec, args_arr, ret = JS_UNDEFINED;
    int threw = 0;
    JSValue err_val = JS_UNDEFINED;
    int i;
    int64_t n = 0;
    (void)flags;
    if (!sp)
        return JS_ThrowTypeError(ctx, "invalid spy");

    args_arr = JS_NewArray(ctx);
    if (JS_IsException(args_arr))
        return JS_EXCEPTION;
    for (i = 0; i < argc; i++) {
        if (JS_SetPropertyUint32(ctx, args_arr, (uint32_t)i, JS_DupValue(ctx, argv[i])) < 0) {
            JS_FreeValue(ctx, args_arr);
            return JS_EXCEPTION;
        }
    }

    switch (sp->mode) {
    case SPY_MODE_UNDEF:
        ret = JS_UNDEFINED;
        break;
    case SPY_MODE_THROUGH:
        if (JS_IsFunction(ctx, sp->orig_fn)) {
            ret = JS_Call(ctx, sp->orig_fn, this_val, argc, argv);
            if (JS_IsException(ret)) {
                if (JS_HasUncatchableException(ctx)) {
                    JS_FreeValue(ctx, args_arr);
                    return JS_EXCEPTION;
                }
                threw = 1;
                err_val = JS_GetException(ctx);
            }
        }
        break;
    case SPY_MODE_RETVAL:
        ret = JS_DupValue(ctx, sp->ret_val);
        break;
    case SPY_MODE_RETVALS: {
        int64_t rlen = 0;
        if (JS_IsArray(ctx, sp->ret_vals) && dyn_test_array_len(ctx, sp->ret_vals, &rlen) == 0 && rlen > 0) {
            uint32_t idx = sp->ret_idx < (uint32_t)rlen ? sp->ret_idx++ : (uint32_t)(rlen - 1);
            ret = JS_GetPropertyUint32(ctx, sp->ret_vals, idx);
        }
        break;
    }
    case SPY_MODE_FAKE:
        if (JS_IsFunction(ctx, sp->fake_fn)) {
            ret = JS_Call(ctx, sp->fake_fn, this_val, argc, argv);
            if (JS_IsException(ret)) {
                if (JS_HasUncatchableException(ctx)) {
                    JS_FreeValue(ctx, args_arr);
                    return JS_EXCEPTION;
                }
                threw = 1;
                err_val = JS_GetException(ctx);
            }
        }
        break;
    case SPY_MODE_THROW:
        threw = 1;
        if (JS_IsError(ctx, sp->throw_val)) {
            err_val = JS_DupValue(ctx, sp->throw_val);
        } else {
            const char* s = JS_ToCString(ctx, sp->throw_val);
            if (!s) {
                if (dyn_test_clear_exc(ctx) < 0) {
                    JS_FreeValue(ctx, args_arr);
                    return JS_EXCEPTION;
                }
            }
            err_val = JS_NewError(ctx);
            if (!JS_IsException(err_val))
                JS_SetPropertyStr(ctx, err_val, "message", JS_NewString(ctx, s ? s : "spy error"));
            if (s)
                JS_FreeCString(ctx, s);
        }
        break;
    }

    rec = JS_NewObject(ctx);
    if (!JS_IsException(rec)) {
        JS_SetPropertyStr(ctx, rec, "args", args_arr);
        JS_SetPropertyStr(ctx, rec, "thisArg", JS_DupValue(ctx, this_val));
        JS_SetPropertyStr(ctx, rec, "threw", JS_NewBool(ctx, threw));
        JS_SetPropertyStr(ctx, rec, "returnValue", threw ? JS_UNDEFINED : JS_DupValue(ctx, ret));
        JS_SetPropertyStr(ctx, rec, "error", threw ? JS_DupValue(ctx, err_val) : JS_UNDEFINED);
        if (dyn_test_array_len(ctx, sp->calls, &n) == 0)
            JS_SetPropertyUint32(ctx, sp->calls, (uint32_t)n, rec);
        else
            JS_FreeValue(ctx, rec);
    } else {
        JS_FreeValue(ctx, args_arr);
    }

    if (threw)
        return JS_Throw(ctx, err_val);
    return ret;
}

static const JSClassDef spy_class = {
    "TestSpy",
    .finalizer = spy_finalizer,
    .gc_mark = spy_gc_mark,
    .call = spy_call_trap,
};

int dyn_test_spy_info(JSContext* ctx, JSValueConst v, JSValue* out_calls)
{
    dyn_spy_t* sp = (dyn_spy_t*)JS_GetOpaque(v, dyn_test_spy_class_id);
    if (!sp)
        return 0;
    if (out_calls)
        *out_calls = JS_DupValue(ctx, sp->calls);
    return 1;
}

static dyn_spy_t* spy_of(JSContext* ctx, JSValueConst v)
{
    return (dyn_spy_t*)JS_GetOpaque2(ctx, v, dyn_test_spy_class_id);
}

static JSValue spy_calls_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    return sp ? JS_DupValue(ctx, sp->calls) : JS_EXCEPTION;
}

static JSValue spy_call_count_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    int64_t n = 0;
    if (!sp)
        return JS_EXCEPTION;
    (void)dyn_test_array_len(ctx, sp->calls, &n);
    return JS_NewInt64(ctx, n);
}

static JSValue spy_called_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    int64_t n = 0;
    if (!sp)
        return JS_EXCEPTION;
    (void)dyn_test_array_len(ctx, sp->calls, &n);
    return JS_NewBool(ctx, n > 0);
}

static JSValue spy_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    JSValue arr;
    (void)argc;
    (void)argv;
    if (!sp)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    JS_FreeValue(ctx, sp->calls);
    sp->calls = arr;
    sp->ret_idx = 0;
    return JS_DupValue(ctx, this_val);
}

static JSValue spy_restore(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!sp)
        return JS_EXCEPTION;
    if (sp->has_orig && JS_IsObject(sp->target_obj)) {
        if (sp->was_own)
            JS_SetProperty(ctx, sp->target_obj, sp->target_prop, JS_DupValue(ctx, sp->orig_fn));
        else
            JS_DeleteProperty(ctx, sp->target_obj, sp->target_prop, 0);
        JS_FreeValue(ctx, sp->target_obj);
        sp->target_obj = JS_UNDEFINED;
    }
    return JS_UNDEFINED;
}

static JSValue spy_called_with(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    int64_t n = 0, i;
    int matches = 0;
    JSValue want_arr;
    int k;
    if (!sp)
        return JS_EXCEPTION;
    if (dyn_test_array_len(ctx, sp->calls, &n) < 0)
        return JS_NewBool(ctx, 0);
    want_arr = JS_NewArray(ctx);
    if (JS_IsException(want_arr))
        return JS_EXCEPTION;
    for (k = 0; k < argc; k++)
        JS_SetPropertyUint32(ctx, want_arr, (uint32_t)k, JS_DupValue(ctx, argv[k]));
    for (i = 0; i < n; i++) {
        JSValue rec = JS_GetPropertyUint32(ctx, sp->calls, (uint32_t)i);
        JSValue ra = JS_GetPropertyStr(ctx, rec, "args");
        if (dyn_test_deep_eq(ctx, ra, want_arr, NULL, 0, NULL, 0))
            matches++;
        JS_FreeValue(ctx, ra);
        JS_FreeValue(ctx, rec);
    }
    JS_FreeValue(ctx, want_arr);
    return JS_NewBool(ctx, magic ? (matches == 1 && n == 1) : (matches > 0));
}

static JSValue spy_return_value(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    if (!sp)
        return JS_EXCEPTION;
    JS_FreeValue(ctx, sp->ret_val);
    sp->ret_val = argc >= 1 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    sp->mode = SPY_MODE_RETVAL;
    return JS_DupValue(ctx, this_val);
}

static JSValue spy_return_values(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    JSValue arr;
    int i;
    if (!sp)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (i = 0; i < argc; i++)
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_DupValue(ctx, argv[i]));
    JS_FreeValue(ctx, sp->ret_vals);
    sp->ret_vals = arr;
    sp->ret_idx = 0;
    sp->mode = SPY_MODE_RETVALS;
    return JS_DupValue(ctx, this_val);
}

static JSValue spy_call_fake(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    if (!sp)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "callFake: expected function");
    JS_FreeValue(ctx, sp->fake_fn);
    sp->fake_fn = JS_DupValue(ctx, argv[0]);
    sp->mode = SPY_MODE_FAKE;
    return JS_DupValue(ctx, this_val);
}

static JSValue spy_call_through(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!sp)
        return JS_EXCEPTION;
    sp->mode = SPY_MODE_THROUGH;
    return JS_DupValue(ctx, this_val);
}

static JSValue spy_throw_error(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_spy_t* sp = spy_of(ctx, this_val);
    if (!sp)
        return JS_EXCEPTION;
    JS_FreeValue(ctx, sp->throw_val);
    sp->throw_val = argc >= 1 ? JS_DupValue(ctx, argv[0]) : JS_NewString(ctx, "spy error");
    sp->mode = SPY_MODE_THROW;
    return JS_DupValue(ctx, this_val);
}

static JSValue spy_and_get(JSContext* ctx, JSValueConst this_val)
{
    return JS_DupValue(ctx, this_val);
}

static const JSCFunctionListEntry spy_proto[] = {
    JS_CGETSET_DEF("calls", spy_calls_get, NULL),
    JS_CGETSET_DEF("callCount", spy_call_count_get, NULL),
    JS_CGETSET_DEF("called", spy_called_get, NULL),
    JS_CGETSET_DEF("and", spy_and_get, NULL),
    JS_CFUNC_DEF("reset", 0, spy_reset),
    JS_CFUNC_DEF("restore", 0, spy_restore),
    JS_CFUNC_MAGIC_DEF("calledWith", 0, spy_called_with, 0),
    JS_CFUNC_MAGIC_DEF("calledOnceWith", 0, spy_called_with, 1),
    JS_CFUNC_DEF("returnValue", 1, spy_return_value),
    JS_CFUNC_DEF("returnValues", 1, spy_return_values),
    JS_CFUNC_DEF("callFake", 1, spy_call_fake),
    JS_CFUNC_DEF("callThrough", 0, spy_call_through),
    JS_CFUNC_DEF("throwError", 1, spy_throw_error),
};

static JSValue make_spy(JSContext* ctx, JSValueConst impl_fn, JSValueConst target_obj, JSAtom prop, int has_orig)
{
    dyn_spy_t* sp = (dyn_spy_t*)calloc(1, sizeof(*sp));
    JSValue obj;
    if (!sp)
        return JS_ThrowOutOfMemory(ctx);
    sp->calls = JS_NewArray(ctx);
    if (JS_IsException(sp->calls)) {
        free(sp);
        return JS_EXCEPTION;
    }
    sp->target_obj = JS_DupValue(ctx, target_obj);
    sp->target_prop = has_orig ? JS_DupAtom(ctx, prop) : JS_ATOM_NULL;
    sp->has_orig = has_orig;
    sp->orig_fn = JS_DupValue(ctx, impl_fn);
    sp->ret_val = JS_UNDEFINED;
    sp->ret_vals = JS_UNDEFINED;
    sp->fake_fn = JS_UNDEFINED;
    sp->throw_val = JS_UNDEFINED;
    sp->mode = JS_IsFunction(ctx, impl_fn) ? SPY_MODE_THROUGH : SPY_MODE_UNDEF;
    obj = JS_NewObjectClass(ctx, (int)dyn_test_spy_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, sp->calls);
        JS_FreeValue(ctx, sp->target_obj);
        if (sp->has_orig)
            JS_FreeAtom(ctx, sp->target_prop);
        JS_FreeValue(ctx, sp->orig_fn);
        free(sp);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, sp);
    return obj;
}

static JSValue js_spy_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValueConst impl = (argc >= 1 && JS_IsFunction(ctx, argv[0])) ? argv[0] : JS_UNDEFINED;
    (void)this_val;
    return make_spy(ctx, impl, JS_UNDEFINED, JS_ATOM_NULL, 0);
}

static JSValue js_spyon_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSAtom prop;
    JSPropertyDescriptor desc;
    int was_own;
    JSValue orig, sp;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]) || !JS_IsString(argv[1]))
        return JS_ThrowTypeError(ctx, "spyOn: expected (obj, methodName)");
    prop = JS_ValueToAtom(ctx, argv[1]);
    if (prop == JS_ATOM_NULL)
        return JS_EXCEPTION;
    was_own = JS_GetOwnProperty(ctx, &desc, argv[0], prop) > 0;
    if (was_own) {
        JS_FreeValue(ctx, desc.value);
        JS_FreeValue(ctx, desc.getter);
        JS_FreeValue(ctx, desc.setter);
    }
    orig = JS_GetProperty(ctx, argv[0], prop);
    if (JS_IsException(orig) || !JS_IsFunction(ctx, orig)) {
        JS_FreeAtom(ctx, prop);
        JS_FreeValue(ctx, orig);
        return JS_ThrowTypeError(ctx, "spyOn: target property is not a function");
    }
    sp = make_spy(ctx, orig, argv[0], prop, 1);
    JS_FreeValue(ctx, orig);
    if (JS_IsException(sp)) {
        JS_FreeAtom(ctx, prop);
        return JS_EXCEPTION;
    }
    {
        dyn_spy_t* spd = spy_of(ctx, sp);
        if (spd)
            spd->was_own = was_own;
    }
    if (JS_SetProperty(ctx, argv[0], prop, JS_DupValue(ctx, sp)) < 0) {
        JS_FreeAtom(ctx, prop);
        JS_FreeValue(ctx, sp);
        return JS_EXCEPTION;
    }
    JS_FreeAtom(ctx, prop);
    return sp;
}

typedef struct {
    int32_t id;
    double fire_at;
    double interval;
    int active;
    JSValue fn;
    JSValue* args;
    int argc;
} clock_timer_t;

typedef struct {
    double now_ms;
    int32_t next_id;
    int installed;
    clock_timer_t* timers;
    size_t n_timers;
    size_t cap_timers;
    JSValue orig_set_to;
    JSValue orig_clr_to;
    JSValue orig_set_iv;
    JSValue orig_clr_iv;
    JSValue orig_date_now;
} dyn_clock_t;

static void clock_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_clock_t* ck = (dyn_clock_t*)JS_GetOpaque(val, dyn_test_clock_class_id);
    size_t i;
    if (!ck)
        return;
    for (i = 0; i < ck->n_timers; i++) {
        int k;
        JS_FreeValueRT(rt, ck->timers[i].fn);
        for (k = 0; k < ck->timers[i].argc; k++)
            JS_FreeValueRT(rt, ck->timers[i].args[k]);
        free(ck->timers[i].args);
    }
    free(ck->timers);
    JS_FreeValueRT(rt, ck->orig_set_to);
    JS_FreeValueRT(rt, ck->orig_clr_to);
    JS_FreeValueRT(rt, ck->orig_set_iv);
    JS_FreeValueRT(rt, ck->orig_clr_iv);
    JS_FreeValueRT(rt, ck->orig_date_now);
    free(ck);
}

static void clock_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_clock_t* ck = (dyn_clock_t*)JS_GetOpaque(val, dyn_test_clock_class_id);
    size_t i;
    if (!ck)
        return;
    for (i = 0; i < ck->n_timers; i++) {
        int k;
        JS_MarkValue(rt, ck->timers[i].fn, mark_func);
        for (k = 0; k < ck->timers[i].argc; k++)
            JS_MarkValue(rt, ck->timers[i].args[k], mark_func);
    }
    JS_MarkValue(rt, ck->orig_set_to, mark_func);
    JS_MarkValue(rt, ck->orig_clr_to, mark_func);
    JS_MarkValue(rt, ck->orig_set_iv, mark_func);
    JS_MarkValue(rt, ck->orig_clr_iv, mark_func);
    JS_MarkValue(rt, ck->orig_date_now, mark_func);
}

static const JSClassDef clock_class = {
    "TestClock",
    .finalizer = clock_finalizer,
    .gc_mark = clock_gc_mark,
};

static dyn_clock_t* clock_of(JSContext* ctx, JSValueConst v)
{
    return (dyn_clock_t*)JS_GetOpaque2(ctx, v, dyn_test_clock_class_id);
}

static JSValue clock_schedule_cb(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    int magic, JSValue* func_data)
{
    dyn_clock_t* ck = clock_of(ctx, func_data[0]);
    double delay = 0.0;
    clock_timer_t* tm;
    (void)this_val;
    if (!ck)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "fake clock: expected callback function");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToFloat64(ctx, &delay, argv[1]) < 0)
            return JS_EXCEPTION;
    }
    if (!isfinite(delay) || delay < 0.0)
        delay = 0.0;
    if (ck->n_timers == ck->cap_timers) {
        size_t nc = ck->cap_timers ? ck->cap_timers * 2u : 16u;
        clock_timer_t* nt = (clock_timer_t*)realloc(ck->timers, nc * sizeof(*nt));
        if (!nt)
            return JS_ThrowOutOfMemory(ctx);
        ck->timers = nt;
        ck->cap_timers = nc;
    }
    tm = &ck->timers[ck->n_timers++];
    tm->id = ++ck->next_id;
    tm->fire_at = ck->now_ms + delay;
    tm->interval = magic ? (delay > 0.0 ? delay : 1.0) : 0.0;
    tm->active = 1;
    tm->fn = JS_DupValue(ctx, argv[0]);
    tm->args = NULL;
    tm->argc = 0;
    if (argc > 2) {
        int k;
        tm->args = (JSValue*)malloc((size_t)(argc - 2) * sizeof(JSValue));
        if (tm->args) {
            tm->argc = argc - 2;
            for (k = 0; k < tm->argc; k++)
                tm->args[k] = JS_DupValue(ctx, argv[k + 2]);
        }
    }
    return JS_NewInt32(ctx, tm->id);
}

static JSValue clock_clear_cb(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    int magic, JSValue* func_data)
{
    dyn_clock_t* ck = clock_of(ctx, func_data[0]);
    int32_t id = 0;
    size_t i;
    (void)this_val;
    (void)magic;
    if (!ck || argc < 1)
        return JS_UNDEFINED;
    if (JS_ToInt32(ctx, &id, argv[0]) < 0) {
        if (dyn_test_clear_exc(ctx) < 0)
            return JS_EXCEPTION;
        return JS_UNDEFINED;
    }
    for (i = 0; i < ck->n_timers; i++) {
        if (ck->timers[i].active && ck->timers[i].id == id) {
            int k;
            ck->timers[i].active = 0;
            JS_FreeValue(ctx, ck->timers[i].fn);
            ck->timers[i].fn = JS_UNDEFINED;
            for (k = 0; k < ck->timers[i].argc; k++)
                JS_FreeValue(ctx, ck->timers[i].args[k]);
            free(ck->timers[i].args);
            ck->timers[i].args = NULL;
            ck->timers[i].argc = 0;
            break;
        }
    }
    return JS_UNDEFINED;
}

static JSValue clock_now_cb(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    int magic, JSValue* func_data)
{
    dyn_clock_t* ck = clock_of(ctx, func_data[0]);
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    return ck ? JS_NewFloat64(ctx, ck->now_ms) : JS_EXCEPTION;
}

static JSValue clock_install(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_clock_t* ck = clock_of(ctx, this_val);
    JSValue g, date_c;
    JSValue data[1];
    (void)argc;
    (void)argv;
    if (!ck)
        return JS_EXCEPTION;
    if (ck->installed)
        return JS_DupValue(ctx, this_val);
    g = JS_GetGlobalObject(ctx);
    date_c = JS_GetPropertyStr(ctx, g, "Date");
    ck->orig_set_to = JS_GetPropertyStr(ctx, g, "setTimeout");
    ck->orig_clr_to = JS_GetPropertyStr(ctx, g, "clearTimeout");
    ck->orig_set_iv = JS_GetPropertyStr(ctx, g, "setInterval");
    ck->orig_clr_iv = JS_GetPropertyStr(ctx, g, "clearInterval");
    ck->orig_date_now = JS_GetPropertyStr(ctx, date_c, "now");
    data[0] = (JSValue)this_val;
    JS_SetPropertyStr(ctx, g, "setTimeout", JS_NewCFunctionData(ctx, clock_schedule_cb, 2, 0, 1, data));
    JS_SetPropertyStr(ctx, g, "clearTimeout", JS_NewCFunctionData(ctx, clock_clear_cb, 1, 0, 1, data));
    JS_SetPropertyStr(ctx, g, "setInterval", JS_NewCFunctionData(ctx, clock_schedule_cb, 2, 1, 1, data));
    JS_SetPropertyStr(ctx, g, "clearInterval", JS_NewCFunctionData(ctx, clock_clear_cb, 1, 0, 1, data));
    if (JS_IsObject(date_c))
        JS_SetPropertyStr(ctx, date_c, "now", JS_NewCFunctionData(ctx, clock_now_cb, 0, 0, 1, data));
    JS_FreeValue(ctx, date_c);
    JS_FreeValue(ctx, g);
    ck->installed = 1;
    return JS_DupValue(ctx, this_val);
}

static JSValue clock_uninstall(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_clock_t* ck = clock_of(ctx, this_val);
    JSValue g, date_c;
    size_t i;
    (void)argc;
    (void)argv;
    if (!ck || !ck->installed)
        return JS_UNDEFINED;
    g = JS_GetGlobalObject(ctx);
    date_c = JS_GetPropertyStr(ctx, g, "Date");
    JS_SetPropertyStr(ctx, g, "setTimeout", ck->orig_set_to);
    JS_SetPropertyStr(ctx, g, "clearTimeout", ck->orig_clr_to);
    JS_SetPropertyStr(ctx, g, "setInterval", ck->orig_set_iv);
    JS_SetPropertyStr(ctx, g, "clearInterval", ck->orig_clr_iv);
    if (JS_IsObject(date_c))
        JS_SetPropertyStr(ctx, date_c, "now", ck->orig_date_now);
    else
        JS_FreeValue(ctx, ck->orig_date_now);
    ck->orig_set_to = JS_UNDEFINED;
    ck->orig_clr_to = JS_UNDEFINED;
    ck->orig_set_iv = JS_UNDEFINED;
    ck->orig_clr_iv = JS_UNDEFINED;
    ck->orig_date_now = JS_UNDEFINED;
    for (i = 0; i < ck->n_timers; i++) {
        JS_FreeValue(ctx, ck->timers[i].fn);
        ck->timers[i].fn = JS_UNDEFINED;
        ck->timers[i].active = 0;
    }
    ck->n_timers = 0;
    ck->installed = 0;
    JS_FreeValue(ctx, date_c);
    JS_FreeValue(ctx, g);
    return JS_UNDEFINED;
}

static int clock_fire_one(JSContext* ctx, dyn_clock_t* ck, size_t best)
{
    JSValue fn = ck->timers[best].fn;
    JSValue* targs = ck->timers[best].args;
    int targc = ck->timers[best].argc;
    int keep = (ck->timers[best].interval > 0.0);
    int k;
    JSValue* call_args = NULL;
    if (targc > 0) {
        call_args = (JSValue*)malloc((size_t)targc * sizeof(JSValue));
        if (!call_args) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (k = 0; k < targc; k++)
            call_args[k] = JS_DupValue(ctx, targs[k]);
    }
    if (keep) {
        ck->timers[best].fire_at += ck->timers[best].interval;
        fn = JS_DupValue(ctx, fn);
    } else {
        ck->timers[best].active = 0;
        ck->timers[best].fn = JS_UNDEFINED;
        for (k = 0; k < ck->timers[best].argc; k++)
            JS_FreeValue(ctx, ck->timers[best].args[k]);
        free(ck->timers[best].args);
        ck->timers[best].args = NULL;
        ck->timers[best].argc = 0;
    }
    {
        JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, targc, (JSValueConst*)call_args);
        JS_FreeValue(ctx, fn);
        for (k = 0; k < targc; k++)
            JS_FreeValue(ctx, call_args[k]);
        free(call_args);
        if (JS_IsException(r))
            return -1;
        JS_FreeValue(ctx, r);
    }
    {
        JSContext* jctx = NULL;
        int jrc;
        while ((jrc = JS_ExecutePendingJob(JS_GetRuntime(ctx), &jctx)) > 0) {}
        if (jrc < 0)
            return -1;
    }
    return 0;
}

static JSValue clock_tick(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_clock_t* ck = clock_of(ctx, this_val);
    double ms = 0.0, target;
    int fired = 0;
    if (!ck)
        return JS_EXCEPTION;
    if (argc >= 1 && JS_ToFloat64(ctx, &ms, argv[0]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(ms) || ms < 0.0)
        return JS_ThrowRangeError(ctx, "clock.tick: ms must be a finite number >= 0");
    target = ck->now_ms + ms;
    for (; fired < 100000; ) {
        size_t i, best = (size_t)-1;
        for (i = 0; i < ck->n_timers; i++) {
            if (!ck->timers[i].active || ck->timers[i].fire_at > target)
                continue;
            if (best == (size_t)-1 || ck->timers[i].fire_at < ck->timers[best].fire_at)
                best = i;
        }
        if (best == (size_t)-1)
            break;
        ck->now_ms = ck->timers[best].fire_at;
        if (clock_fire_one(ctx, ck, best) < 0)
            return JS_EXCEPTION;
        fired++;
    }
    if (target > ck->now_ms)
        ck->now_ms = target;
    return JS_NewInt32(ctx, fired);
}

static JSValue clock_now(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_clock_t* ck = clock_of(ctx, this_val);
    (void)argc;
    (void)argv;
    return ck ? JS_NewFloat64(ctx, ck->now_ms) : JS_EXCEPTION;
}

static JSValue clock_set_time(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_clock_t* ck = clock_of(ctx, this_val);
    double ms = 0.0;
    if (!ck)
        return JS_EXCEPTION;
    if (argc >= 1 && JS_ToFloat64(ctx, &ms, argv[0]) < 0)
        return JS_EXCEPTION;
    ck->now_ms = ms;
    return JS_UNDEFINED;
}

static JSValue clock_pending_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_clock_t* ck = clock_of(ctx, this_val);
    size_t i;
    int32_t cnt = 0;
    if (!ck)
        return JS_EXCEPTION;
    for (i = 0; i < ck->n_timers; i++) {
        if (ck->timers[i].active)
            cnt++;
    }
    return JS_NewInt32(ctx, cnt);
}

static const JSCFunctionListEntry clock_proto[] = {
    JS_CFUNC_DEF("install", 0, clock_install),
    JS_CFUNC_DEF("uninstall", 0, clock_uninstall),
    JS_CFUNC_DEF("tick", 1, clock_tick),
    JS_CFUNC_DEF("now", 0, clock_now),
    JS_CFUNC_DEF("setTime", 1, clock_set_time),
    JS_CGETSET_DEF("pendingCount", clock_pending_get, NULL),
};

static JSValue js_create_clock(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_clock_t* ck = (dyn_clock_t*)calloc(1, sizeof(*ck));
    JSValue obj;
    (void)this_val;
    if (!ck)
        return JS_ThrowOutOfMemory(ctx);
    ck->orig_set_to = JS_UNDEFINED;
    ck->orig_clr_to = JS_UNDEFINED;
    ck->orig_set_iv = JS_UNDEFINED;
    ck->orig_clr_iv = JS_UNDEFINED;
    ck->orig_date_now = JS_UNDEFINED;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToFloat64(ctx, &ck->now_ms, argv[0]) < 0) {
            free(ck);
            return JS_EXCEPTION;
        }
    }
    obj = JS_NewObjectClass(ctx, (int)dyn_test_clock_class_id);
    if (JS_IsException(obj)) {
        free(ck);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, ck);
    return obj;
}

int dyn_test_init_spy(JSContext* ctx, JSValue* out_spy_fn, JSValue* out_spyon_fn, JSValue* out_clock_fn)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue sp, cp, f_spy, f_spyon, f_clk;
    if (!dyn_test_spy_class_id) {
        if (!JS_NewClassID(&dyn_test_spy_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_test_spy_class_id)) {
        if (JS_NewClass(rt, dyn_test_spy_class_id, &spy_class) < 0)
            return -1;
    }
    if (!dyn_test_clock_class_id) {
        if (!JS_NewClassID(&dyn_test_clock_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_test_clock_class_id)) {
        if (JS_NewClass(rt, dyn_test_clock_class_id, &clock_class) < 0)
            return -1;
    }
    sp = JS_NewObject(ctx);
    if (JS_IsException(sp) || JS_SetPropertyFunctionList(ctx, sp, spy_proto, countof(spy_proto)) < 0) {
        JS_FreeValue(ctx, sp);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_test_spy_class_id, sp);

    cp = JS_NewObject(ctx);
    if (JS_IsException(cp) || JS_SetPropertyFunctionList(ctx, cp, clock_proto, countof(clock_proto)) < 0) {
        JS_FreeValue(ctx, cp);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_test_clock_class_id, cp);

    f_spy = JS_NewCFunction(ctx, js_spy_fn, "spy", 1);
    f_spyon = JS_NewCFunction(ctx, js_spyon_fn, "spyOn", 2);
    f_clk = JS_NewCFunction(ctx, js_create_clock, "createClock", 1);
    if (JS_IsException(f_spy) || JS_IsException(f_spyon) || JS_IsException(f_clk)) {
        JS_FreeValue(ctx, f_spy);
        JS_FreeValue(ctx, f_spyon);
        JS_FreeValue(ctx, f_clk);
        return -1;
    }
    *out_spy_fn = f_spy;
    *out_spyon_fn = f_spyon;
    *out_clock_fn = f_clk;
    return 0;
}

#endif
