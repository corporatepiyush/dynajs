#include "libc-internal.h"
#include "libc-url.h"
#include "core/dyn-childreg.h"
#include "dyna-nat.h"

#define JS_STD_HARD_STOP_EXIT_CODE 113
#define JS_STD_HARD_STOP_GRACE_MIN_MS 250
#define JS_STD_HARD_STOP_GRACE_MAX_MS 2000
#define JS_STD_HARD_STOP_TEARDOWN_MS 10000

extern uint64_t js_std_exec_deadline_ms;

_Atomic int js_main_wake_wfd = -1;

_Atomic(int) js_live_worker_threads;

_Atomic uint64_t os_pending_signals;

_Atomic(JSOSPollFunc) os_poll_func;

void* js_std_dbuf_realloc(void* opaque, void* ptr, size_t size)
{
    return js_realloc_rt((JSRuntime*)opaque, ptr, size);
}

JSValue js_loadScript(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_iobuf_t src;
    const char* filename;
    JSValue ret;

    filename = JS_ToCString(ctx, argv[0]);
    if (!filename)
        return JS_EXCEPTION;
    if (dyn_io_read_buf(filename, &src, DYN_SLURP_NUL, DYN_MAX_INPUT) < 0) {
        JS_ThrowReferenceError(ctx, "loadScript: could not load '%s'", filename);
        JS_FreeCString(ctx, filename);
        return JS_EXCEPTION;
    }
    ret = JS_Eval(ctx, (char*)dyn_iobuf_rdata(&src), dyn_iobuf_rlen(&src),
        filename, JS_EVAL_TYPE_GLOBAL);
    dyn_iobuf_free(&src);
    JS_FreeCString(ctx, filename);
    return ret;
}

int get_bool_option(JSContext* ctx, BOOL* pbool,
    JSValueConst obj,
    const char* option)
{
    JSValue val;
    val = JS_GetPropertyStr(ctx, obj, option);
    if (JS_IsException(val))
        return -1;
    if (!JS_IsUndefined(val)) {
        *pbool = JS_ToBool(ctx, val);
    }
    JS_FreeValue(ctx, val);
    return 0;
}

int js_std_runtime_is_main(JSRuntime* rt)
{
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    return !ts || !ts->recv_pipe;
}

#ifdef USE_WORKER
JSClassID js_worker_class_id;

void* (*dyn_wmsg_alloc_fn)(size_t);

void (*dyn_wmsg_free_fn)(void*);

void dyn_wmsg_set_allocator(void* (*alloc_fn)(size_t), void (*free_fn)(void*))
{
    dyn_wmsg_alloc_fn = alloc_fn;
    dyn_wmsg_free_fn = free_fn;
}
#endif

static JSValue js_console_write(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    FILE* fp = (magic & 1) ? stderr : stdout;
    JSValue ret;
    ret = js_print_internal(ctx, argc, argv, fp);
    fflush(fp);
    return ret;
}

static JSValue js_console_assert(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    if (argc > 0 && JS_ToBool(ctx, argv[0]))
        return JS_UNDEFINED;
    dyn_stdio_sync();
    fputs("Assertion failed:", stderr);
    if (argc > 1)
        fputc(' ', stderr);
    return js_console_write(ctx, this_val, argc > 1 ? argc - 1 : 0,
        argv + 1, 1);
}

static const struct {
    const char* name;
    int magic;
} js_console_methods[] = {
    { "log", 0 },
    { "info", 0 },
    { "debug", 0 },
    { "trace", 1 },
    { "warn", 1 },
    { "error", 1 },
};

extern int JS_EnqueueMicrotask(JSContext* ctx, JSValueConst func);

static JSValue js_std_queueMicrotask(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "not a function");
    if (JS_EnqueueMicrotask(ctx, argv[0]))
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

uint64_t js_std_exec_deadline_ms = 0;
_Thread_local int js_std_deadline_held;

void js_std_deadline_hold(int on)
{
    js_std_deadline_held += on ? 1 : -1;
}

_Atomic int js_std_deadline_delivered;
static uint64_t js_std_hard_stop_grace;

static uint64_t js_std_hard_stop_grace_ms(uint64_t timeout_ms)
{
    uint64_t grace = timeout_ms / 4;
    if (grace < JS_STD_HARD_STOP_GRACE_MIN_MS)
        grace = JS_STD_HARD_STOP_GRACE_MIN_MS;
    if (grace > JS_STD_HARD_STOP_GRACE_MAX_MS)
        grace = JS_STD_HARD_STOP_GRACE_MAX_MS;
    return grace;
}

#if !defined(_WIN32)
static void* js_std_hard_stop_thread(void* opaque)
{
    static const char msg[] = "dyna: execution deadline exceeded and the script did not stop; terminating\n";
    static const char msg_exit[] = "dyna: the script was stopped at its deadline but did not finish exiting; terminating\n";
    uint64_t stop_at = (uint64_t)(uintptr_t)opaque;
    int teardown = 0;
    uint64_t drain_at = 0;
    dyn_thread_name("dyn-watchdog");
    for (;;) {
        int64_t left;
        if (teardown && !drain_at && atomic_load_explicit(&dyn_fiber_draining_cpu, memory_order_acquire)) {
            drain_at = (uint64_t)get_time_ms() + js_std_hard_stop_grace;
            if (drain_at < stop_at)
                stop_at = drain_at;
        }
        left = (int64_t)stop_at - get_time_ms();
        if (left <= 0) {
            if (!teardown && atomic_load_explicit(&js_std_deadline_delivered, memory_order_relaxed)) {
                teardown = 1;
                stop_at = (uint64_t)get_time_ms() + JS_STD_HARD_STOP_TEARDOWN_MS;
                continue;
            }
            break;
        }
        poll(NULL, 0, left > 50 ? 50 : (int)left);
    }
    dyn_stdio_sync_try();
    if (teardown) {
        if (write(2, msg_exit, sizeof(msg_exit) - 1) < 0) {
        }
    } else if (write(2, msg, sizeof(msg) - 1) < 0) {
    }
    dyn_childreg_kill_now();
    _exit(JS_STD_HARD_STOP_EXIT_CODE);
    return NULL;
}
#endif

void js_std_arm_exec_deadline(uint64_t timeout_ms)
{
    js_std_exec_deadline_ms = (uint64_t)get_time_ms() + timeout_ms;
#if !defined(_WIN32)
    {
        pthread_t tid;
        pthread_attr_t attr;
        uint64_t stop_at;
        js_std_hard_stop_grace = js_std_hard_stop_grace_ms(timeout_ms);
        stop_at = js_std_exec_deadline_ms + js_std_hard_stop_grace;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&tid, &attr, js_std_hard_stop_thread, (void*)(uintptr_t)stop_at) != 0) {
            fprintf(stderr, "dyna: cannot start the --timeout-ms watchdog thread\n");
            exit(2);
        }
        pthread_attr_destroy(&attr);
    }
#endif
}

int js_std_add_helpers(JSContext* ctx, int argc, char** argv)
{
    JSValue global_obj, console, args, performance;
    // a module global that could not be installed is reported there; the rest still installs
    int i, rc = -1, globals_rc = 0;

    global_obj = JS_GetGlobalObject(ctx);

    console = JS_NewObject(ctx);
    if (JS_IsException(console))
        goto done;
    for (i = 0; i < (int)countof(js_console_methods); i++) {
        if (JS_DefinePropertyValueStr(ctx, console, js_console_methods[i].name,
                JS_NewCFunctionMagic(ctx, js_console_write,
                    js_console_methods[i].name, 1,
                    JS_CFUNC_generic_magic,
                    js_console_methods[i].magic),
                JS_PROP_C_W_E)
            < 0) {
            JS_FreeValue(ctx, console);
            goto done;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, console, "assert",
            JS_NewCFunction(ctx, js_console_assert, "assert", 2), JS_PROP_C_W_E)
        < 0) {
        JS_FreeValue(ctx, console);
        goto done;
    }
    if (JS_DefinePropertyValueStr(ctx, global_obj, "console", console, JS_PROP_C_W_E) < 0)
        goto done;

    atomic_store_explicit(&os_poll_func, js_os_poll, memory_order_relaxed);
    if (JS_DefinePropertyValueStr(ctx, global_obj, "setTimeout",
            JS_NewCFunctionMagic(ctx, js_os_setTimeout, "setTimeout",
                2, JS_CFUNC_generic_magic, 0),
            JS_PROP_C_W_E)
        < 0)
        goto done;
    if (JS_DefinePropertyValueStr(ctx, global_obj, "setInterval",
            JS_NewCFunctionMagic(ctx, js_os_setTimeout, "setInterval",
                2, JS_CFUNC_generic_magic, 1),
            JS_PROP_C_W_E)
        < 0)
        goto done;
    if (JS_DefinePropertyValueStr(ctx, global_obj, "clearTimeout",
            JS_NewCFunction(ctx, js_os_clearTimeout, "clearTimeout", 1), JS_PROP_C_W_E)
        < 0)
        goto done;
    if (JS_DefinePropertyValueStr(ctx, global_obj, "clearInterval",
            JS_NewCFunction(ctx, js_os_clearTimeout, "clearInterval", 1), JS_PROP_C_W_E)
        < 0)
        goto done;
    if (JS_DefinePropertyValueStr(ctx, global_obj, "queueMicrotask",
            JS_NewCFunction(ctx, js_std_queueMicrotask, "queueMicrotask", 1), JS_PROP_C_W_E)
        < 0)
        goto done;
    if (JS_DefinePropertyValueStr(ctx, global_obj, "sleep",
            JS_NewCFunction(ctx, js_os_sleepAsync, "sleep", 1), JS_PROP_C_W_E)
        < 0)
        goto done;

    performance = JS_NewObject(ctx);
    if (JS_IsException(performance))
        goto done;
    if (JS_DefinePropertyValueStr(ctx, performance, "now",
            JS_NewCFunction(ctx, js_os_now, "now", 0), JS_PROP_C_W_E)
        < 0) {
        JS_FreeValue(ctx, performance);
        goto done;
    }
    if (JS_DefinePropertyValueStr(ctx, global_obj, "performance", performance, JS_PROP_C_W_E) < 0)
        goto done;

    if (argc >= 0) {
        args = JS_NewArray(ctx);
        if (JS_IsException(args))
            goto done;
        for (i = 0; i < argc; i++) {
            if (JS_DefinePropertyValueUint32(ctx, args, i, JS_NewString(ctx, argv[i]), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, args);
                goto done;
            }
        }
        if (JS_DefinePropertyValueStr(ctx, global_obj, "scriptArgs", args, JS_PROP_C_W_E) < 0)
            goto done;
    }

    if (JS_DefinePropertyValueStr(ctx, global_obj, "print",
            JS_NewCFunction(ctx, js_print, "print", 1), JS_PROP_C_W_E)
        < 0)
        goto done;
    if (JS_DefinePropertyValueStr(ctx, global_obj, "__loadScript",
            JS_NewCFunction(ctx, js_loadScript, "__loadScript", 1), JS_PROP_C_W_E)
        < 0)
        goto done;
#ifdef USE_WORKER
    {
        JSValue wk = js_worker_constructor(ctx);
        if (JS_IsException(wk)
            || JS_DefinePropertyValueStr(ctx, global_obj, "Worker", wk, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
            goto done;
    }
    if (js_worker_install_ports(ctx, global_obj) < 0)
        goto done;
#endif
    if (js_std_test_hooks_enabled && js_std_add_test_hooks(ctx, global_obj) < 0)
        goto done;

    if (js_textcodec_install(ctx, global_obj) < 0 || js_fetch_install(ctx, global_obj) < 0
        || dyn_sp_install(ctx, global_obj) < 0 || dyn_url_install(ctx, global_obj) < 0
        || js_blob_install_url(ctx, global_obj) < 0 || js_streams_install(ctx, global_obj) < 0)
        goto done;
    if (JS_DefinePropertyValueStr(ctx, global_obj, "atob",
            JS_NewCFunction(ctx, js_global_atob, "atob", 1), JS_PROP_C_W_E)
        < 0)
        goto done;
    if (JS_DefinePropertyValueStr(ctx, global_obj, "btoa",
            JS_NewCFunction(ctx, js_global_btoa, "btoa", 1), JS_PROP_C_W_E)
        < 0)
        goto done;

#if defined(CONFIG_NATIVE_MODULES)
#if defined(CONFIG_NATIVE_MODULE_VSERIALIZE)
    {
        static const char* const sc_pairs[] = {
            "structuredClone",
            "structuredClone",
        };
        globals_rc |= dyn_global_install_from_module(ctx, "dyna:serialize", "__dyna_sc_ns",
            sc_pairs, 1);
    }
#endif
#if defined(CONFIG_NATIVE_MODULE_HTTP)
    {
        static const char* const ws_pairs[] = {
            "WsClient",
            "WebSocket",
        };
        globals_rc |= dyn_global_install_from_module(ctx, "dyna:http", "__dyna_ws_ns",
            ws_pairs, 1);
    }
#endif
#if defined(CONFIG_NATIVE_MODULE_WEBRTC) && defined(CONFIG_TLS)
    js_webrtc_install_globals(ctx);
#endif
#endif

    rc = globals_rc < 0 || JS_HasException(ctx) ? -1 : 0;
done:
    JS_FreeValue(ctx, global_obj);
    return rc;
}

void js_std_dump_error(JSContext* ctx)
{
    JSValue exception_val;

    exception_val = JS_GetException(ctx);
    if (JS_IsNull(exception_val)) {
        fprintf(stderr, "InternalError: out of memory (fatal)\n");
        return;
    }
    if (js_worker_report_error(ctx, exception_val)) {
        JS_FreeValue(ctx, exception_val);
        return;
    }
    js_std_dump_error1(ctx, exception_val);
    JS_FreeValue(ctx, exception_val);
}
