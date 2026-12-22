#include "libc-internal.h"

JSValue js_os_now(JSContext* ctx, JSValue this_val,
    int argc, JSValue* argv)
{
    return JS_NewFloat64(ctx, js_px_now_ms());
}

JSValue js_os_setTimeout(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    int64_t delay;
    JSValueConst func;
    JSOSTimer* th;

    if (!ts)
        return JS_ThrowTypeError(ctx, "setTimeout: timers are not available in this context");
    func = argv[0];
    if (!JS_IsFunction(ctx, func))
        return JS_ThrowTypeError(ctx, "setTimeout: not a function");
    if (likely(argc >= 2 && JS_VALUE_GET_TAG(argv[1]) == JS_TAG_INT)) {
        int32_t iv = JS_VALUE_GET_INT(argv[1]);
        delay = iv > 0 ? iv : 0;
    } else if (argc < 2 || JS_IsUndefined(argv[1])) {
        delay = 0;
    } else {
        double d;
        if (JS_ToFloat64(ctx, &d, argv[1]))
            return JS_EXCEPTION;
        if (isnan(d) || d < 0)
            d = 0;
        if (d > 2147483647.0)
            d = 2147483647.0;
        delay = (int64_t)d;
    }
    th = timer_alloc(ctx, ts);
    if (!th)
        return JS_EXCEPTION;
    for (;;) {
        th->timer_id = ts->next_timer_id;
        ts->next_timer_id++;
        if (unlikely(ts->next_timer_id == INT32_MAX)) {
            ts->next_timer_id = 1;
            ts->timer_id_wrapped = 1;
        }
        if (likely(!ts->timer_id_wrapped) || !find_timer_by_id(ts, th->timer_id))
            break;
    }
    th->repeat = (uint8_t)(magic != 0);
    if (magic && delay == 0)
        delay = 1;
    {
        int64_t now = js_time_us();
        ts->clock_us = now;
        th->timeout = now + delay * 1000;
    }
    th->func = JS_DupValue(ctx, func);
    if (argc > 2) {
        int i;
        th->argc = argc - 2;
        th->args = js_mallocz(ctx, sizeof(JSValue) * (size_t)th->argc);
        if (!th->args) {
            free_timer_body_ts(rt, ts, th);
            return JS_EXCEPTION;
        }
        for (i = 0; i < th->argc; i++)
            th->args[i] = JS_DupValue(ctx, argv[i + 2]);
    }
    if (timer_insert(rt, ts, th, delay) < 0) {
        free_timer_body_ts(rt, ts, th);
        return JS_ThrowOutOfMemory(ctx);
    }
    return JS_NewInt32(ctx, th->timer_id);
}

void js_os_timer_set_weak(JSContext* ctx, int timer_id, int weak)
{
    JSThreadState* ts = JS_GetRuntimeOpaque(JS_GetRuntime(ctx));
    JSOSTimer* th = find_timer_by_id(ts, timer_id);
    if (th && th->weak != !!weak) {
        th->weak = !!weak;
        ts->n_weak_timers += weak ? 1 : -1;
    }
}

JSValue js_os_clearTimeout(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    JSOSTimer* th;
    int timer_id;

    if (likely(argc >= 1 && JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT)) {
        timer_id = JS_VALUE_GET_INT(argv[0]);
    } else if (JS_ToInt32(ctx, &timer_id, argv[0])) {
        return JS_EXCEPTION;
    }
    th = find_timer_by_id(ts, timer_id);
    if (!th)
        return JS_UNDEFINED;
    free_timer_ts(rt, ts, th);
    return JS_UNDEFINED;
}

JSValue js_os_sleepAsync(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    int64_t delay;
    JSOSTimer* th;
    JSValue promise;

    if (!ts)
        return JS_ThrowTypeError(ctx, "sleep: timers are not available in this context");
    if (likely(argc >= 1 && JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT)) {
        int32_t iv = JS_VALUE_GET_INT(argv[0]);
        delay = iv > 0 ? iv : 0;
    } else if (argc < 1 || JS_IsUndefined(argv[0])) {
        delay = 0;
    } else {
        double d;
        if (JS_ToFloat64(ctx, &d, argv[0]))
            return JS_EXCEPTION;
        if (isnan(d) || d < 0)
            d = 0;
        if (d > 2147483647.0)
            d = 2147483647.0;
        delay = (int64_t)d;
    }
    promise = JS_NewPromisePending(ctx);
    if (JS_IsException(promise))
        return JS_EXCEPTION;

    th = timer_alloc(ctx, ts);
    if (!th) {
        JS_FreeValue(ctx, promise);
        return JS_EXCEPTION;
    }
    th->timer_id = -1;
    th->is_promise = 1;
    {
        int64_t now = js_time_us();
        ts->clock_us = now;
        th->timeout = now + delay * 1000;
    }
    th->func = JS_DupValue(ctx, promise);
    if (timer_insert(rt, ts, th, delay) < 0) {
        free_timer_body_ts(rt, ts, th);
        JS_FreeValue(ctx, promise);
        return JS_ThrowOutOfMemory(ctx);
    }
    return promise;
}

void call_handler(JSContext* ctx, JSValueConst func)
{
    JSValue ret, func1;
    func1 = JS_DupValue(ctx, func);
    ret = JS_Call(ctx, func1, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(ctx, func1);
    if (JS_IsException(ret)) {
        js_std_dump_error(ctx);
        exit(1);
    }
    JS_FreeValue(ctx, ret);
}

void call_timer_owned(JSContext* ctx, JSValueConst func, int argc,
    JSValueConst* args)
{
    JSValue ret = JS_Call(ctx, func, JS_UNDEFINED, argc, args);
    if (unlikely(JS_IsException(ret))) {
        JSThreadState* ts = JS_GetRuntimeOpaque(JS_GetRuntime(ctx));
        js_std_dump_error(ctx);
        // A Worker thread reports the error to its parent and keeps running; only the main thread ends the process.
        if (!(ts && ts->wctl))
            exit(1);
        return;
    }
    JS_FreeValue(ctx, ret);
}

void call_timer(JSContext* ctx, JSValueConst func, int argc,
    JSValueConst* args)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue ret, func1;
    JSValue save_buf[8];
    JSValue* save = NULL;
    int i;

    func1 = JS_DupValue(ctx, func);
    if (argc > 0) {
        save = argc <= 8 ? save_buf : js_malloc_rt(rt, sizeof(JSValue) * (size_t)argc);
        if (save) {
            for (i = 0; i < argc; i++)
                save[i] = JS_DupValue(ctx, args[i]);
        } else {
            argc = 0;
        }
    }
    ret = JS_Call(ctx, func1, JS_UNDEFINED, argc, (JSValueConst*)save);
    JS_FreeValue(ctx, func1);
    if (save) {
        for (i = 0; i < argc; i++)
            JS_FreeValue(ctx, save[i]);
        if (save != save_buf)
            js_free_rt(rt, save);
    }
    if (unlikely(JS_IsException(ret))) {
        JSThreadState* ts = JS_GetRuntimeOpaque(rt);

        js_std_dump_error(ctx);
        // A Worker thread reports the error to its parent and keeps running; only the main thread ends the process.
        if (!(ts && ts->wctl))
            exit(1);
        return;
    }
    JS_FreeValue(ctx, ret);
}

int js_std_deadline_remaining_ms(void)
{
    int64_t left;
    if (js_std_exec_deadline_ms == 0)
        return -1;
    left = (int64_t)js_std_exec_deadline_ms - get_time_ms();
    if (left < 0)
        return 0;
    return left > INT32_MAX ? INT32_MAX : (int)left;
}
