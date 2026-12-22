#include "cutils.h"
#include "dyna-libc.h"
#include "core/dyn-stdio.h"
#include "dyna-io.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "repl_src.inc"

static JSValue repl_puts(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n;
    const char* s = JS_ToCStringLen(ctx, &n, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    dyn_stdio_sync();
    (void)fwrite(s, 1, n, stdout);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue repl_flush(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    fflush(stdout);
    return JS_UNDEFINED;
}

static void repl_write_out(void* opaque, const char* buf, size_t len)
{
    (void)fwrite(buf, 1, len, (FILE*)opaque);
}

static JSValue repl_print_object(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_stdio_sync();
    JS_PrintValue(ctx, repl_write_out, stdout, argv[0], NULL);
    return JS_UNDEFINED;
}

static JSValue repl_isatty(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd;
    if (JS_ToInt32(ctx, &fd, argv[0]))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, js_px_isatty(fd) > 0);
}

static JSValue repl_tty_raw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd;
    if (JS_ToInt32(ctx, &fd, argv[0]))
        return JS_EXCEPTION;
    js_px_tty_raw(fd, 1);
    return JS_UNDEFINED;
}

static JSValue repl_win_size(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, cols = 0, rows = 0;
    JSValue a;
    if (JS_ToInt32(ctx, &fd, argv[0]))
        return JS_EXCEPTION;
    if (js_px_winsize(fd, &cols, &rows) < 0)
        return JS_NULL;
    a = JS_NewArray(ctx);
    if (JS_IsException(a))
        return a;
    if (JS_DefinePropertyValueUint32(ctx, a, 0, JS_NewInt32(ctx, cols), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueUint32(ctx, a, 1, JS_NewInt32(ctx, rows), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, a);
        return JS_EXCEPTION;
    }
    return a;
}

static JSValue repl_on_sigint(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int mode = JS_IsNull(argv[0]) ? JS_PX_SIG_DEFAULT : JS_PX_SIG_HANDLER;
    if (js_px_set_signal(ctx, SIGINT, mode, argv[0], "repl") < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue repl_on_readable(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd;
    if (JS_ToInt32(ctx, &fd, argv[0]))
        return JS_EXCEPTION;
    if (js_px_set_fd_handler(ctx, fd, 0, argv[1], "repl") < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue repl_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd;
    size_t len;
    uint8_t* buf;
    if (JS_ToInt32(ctx, &fd, argv[0]))
        return JS_EXCEPTION;
    if (JS_CheckWritableBuffer(ctx, argv[1]) < 0)
        return JS_EXCEPTION;
    buf = JS_GetArrayBuffer(ctx, &len, argv[1]);
    if (!buf)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, js_px_rw(fd, 0, buf, len, -1));
}

static JSValue repl_exit(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int status;
    if (JS_ToInt32(ctx, &status, argv[0]))
        status = -1;
    js_px_exit(status);
    return JS_UNDEFINED;
}

static JSValue repl_getenv(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* v;
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    v = getenv(name);
    JS_FreeCString(ctx, name);
    return v ? JS_NewString(ctx, v) : JS_UNDEFINED;
}

static JSValue repl_read_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_iobuf_t src;
    JSValue ret;
    const char* path = JS_ToCString(ctx, argv[0]);
    if (!path)
        return JS_EXCEPTION;
    if (dyn_io_read_buf(path, &src, 0, DYN_MAX_INPUT) < 0) {
        JS_FreeCString(ctx, path);
        return JS_NULL;
    }
    JS_FreeCString(ctx, path);
    ret = JS_NewStringLen(ctx, (const char*)dyn_iobuf_rdata(&src), dyn_iobuf_rlen(&src));
    dyn_iobuf_free(&src);
    return ret;
}

static JSValue repl_write_private(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t n, off = 0;
    int fd, ok = 1;
    const char* path = JS_ToCString(ctx, argv[0]);
    const char* s;
    if (!path)
        return JS_EXCEPTION;
    s = JS_ToCStringLen(ctx, &n, argv[1]);
    if (!s) {
        JS_FreeCString(ctx, path);
        return JS_EXCEPTION;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    JS_FreeCString(ctx, path);
    if (fd < 0)
        ok = 0;
    while (ok && off < n) {
        ssize_t w = write(fd, s + off, n - off);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            ok = 0;
        else
            off += (size_t)w;
    }
    if (fd >= 0 && close(fd) < 0)
        ok = 0;
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, ok);
}

static JSValue repl_readdir(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DIR* d;
    struct dirent* e;
    JSValue a;
    uint32_t i = 0;
    const char* path = JS_ToCString(ctx, argv[0]);
    if (!path)
        return JS_EXCEPTION;
    d = opendir(path);
    JS_FreeCString(ctx, path);
    if (!d)
        return JS_NULL;
    a = JS_NewArray(ctx);
    if (JS_IsException(a)) {
        closedir(d);
        return a;
    }
    while ((e = readdir(d)) != NULL) {
        if (JS_DefinePropertyValueUint32(ctx, a, i++, JS_NewString(ctx, e->d_name), JS_PROP_C_W_E) < 0) {
            closedir(d);
            JS_FreeValue(ctx, a);
            return JS_EXCEPTION;
        }
    }
    closedir(d);
    return a;
}

static JSValue repl_is_dir(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    struct stat st;
    int r;
    const char* path = JS_ToCString(ctx, argv[0]);
    if (!path)
        return JS_EXCEPTION;
    r = stat(path, &st);
    JS_FreeCString(ctx, path);
    return JS_NewBool(ctx, r == 0 && S_ISDIR(st.st_mode));
}

static JSValue repl_now(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return JS_NewFloat64(ctx, js_px_now_ms());
}

static JSValue repl_gc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry repl_host_funcs[] = {
    JS_CFUNC_DEF("puts", 1, repl_puts),
    JS_CFUNC_DEF("flush", 0, repl_flush),
    JS_CFUNC_DEF("printObject", 1, repl_print_object),
    JS_CFUNC_DEF("isatty", 1, repl_isatty),
    JS_CFUNC_DEF("ttySetRaw", 1, repl_tty_raw),
    JS_CFUNC_DEF("ttyGetWinSize", 1, repl_win_size),
    JS_CFUNC_DEF("onSigint", 1, repl_on_sigint),
    JS_CFUNC_DEF("onReadable", 2, repl_on_readable),
    JS_CFUNC_DEF("read", 2, repl_read),
    JS_CFUNC_DEF("exit", 1, repl_exit),
    JS_CFUNC_DEF("getenv", 1, repl_getenv),
    JS_CFUNC_DEF("readText", 1, repl_read_text),
    JS_CFUNC_DEF("writePrivate", 2, repl_write_private),
    JS_CFUNC_DEF("readdir", 1, repl_readdir),
    JS_CFUNC_DEF("isDir", 1, repl_is_dir),
    JS_CFUNC_DEF("now", 0, repl_now),
    JS_CFUNC_DEF("gc", 0, repl_gc),
    JS_CFUNC_DEF("evalScript", 2, js_eval_script),
    JS_CFUNC_DEF("loadScript", 1, js_loadScript),
};

int dyna_repl_eval(JSContext* ctx)
{
    JSValue obj, val, host, g;
    host = JS_NewObject(ctx);
    if (JS_IsException(host))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, host, repl_host_funcs, countof(repl_host_funcs)) < 0) {
        JS_FreeValue(ctx, host);
        return -1;
    }
    g = JS_GetGlobalObject(ctx);
    if (JS_DefinePropertyValueStr(ctx, g, "__dyna_repl_host", host, JS_PROP_CONFIGURABLE | JS_PROP_THROW) < 0) {
        JS_FreeValue(ctx, g);
        return -1;
    }
    JS_FreeValue(ctx, g);
    obj = JS_Eval(ctx, dyna_repl_src, sizeof(dyna_repl_src) - 1, "<repl>",
        JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(obj))
        return -1;
    if (js_module_set_import_meta(ctx, obj, FALSE, TRUE) < 0) {
        JS_FreeValue(ctx, obj);
        return -1;
    }
    val = js_std_await(ctx, JS_EvalFunction(ctx, obj));
    if (JS_IsException(val))
        return -1;
    JS_FreeValue(ctx, val);
    return 0;
}
