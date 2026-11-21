#include "dyna-nat.h"
#include "dyna-libc.h"
#include "dyna-io.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_POSIX) && !defined(_WIN32)

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define PX_FLAG(x) JS_PROP_INT32_DEF(#x, x, JS_PROP_CONFIGURABLE)
#define PX_SAFE_MAX 9007199254740991.0
#define PX_SLEEP_MAX 2147483647.0

static const struct {
    int e;
    const char* name;
} posix_errnos[] = {
#ifdef E2BIG
    { E2BIG, "E2BIG" },
#endif
#ifdef EACCES
    { EACCES, "EACCES" },
#endif
#ifdef EADDRINUSE
    { EADDRINUSE, "EADDRINUSE" },
#endif
#ifdef EADDRNOTAVAIL
    { EADDRNOTAVAIL, "EADDRNOTAVAIL" },
#endif
#ifdef EAFNOSUPPORT
    { EAFNOSUPPORT, "EAFNOSUPPORT" },
#endif
#ifdef EAGAIN
    { EAGAIN, "EAGAIN" },
#endif
#ifdef EALREADY
    { EALREADY, "EALREADY" },
#endif
#ifdef EBADF
    { EBADF, "EBADF" },
#endif
#ifdef EBADMSG
    { EBADMSG, "EBADMSG" },
#endif
#ifdef EBUSY
    { EBUSY, "EBUSY" },
#endif
#ifdef ECANCELED
    { ECANCELED, "ECANCELED" },
#endif
#ifdef ECHILD
    { ECHILD, "ECHILD" },
#endif
#ifdef ECONNABORTED
    { ECONNABORTED, "ECONNABORTED" },
#endif
#ifdef ECONNREFUSED
    { ECONNREFUSED, "ECONNREFUSED" },
#endif
#ifdef ECONNRESET
    { ECONNRESET, "ECONNRESET" },
#endif
#ifdef EDEADLK
    { EDEADLK, "EDEADLK" },
#endif
#ifdef EDESTADDRREQ
    { EDESTADDRREQ, "EDESTADDRREQ" },
#endif
#ifdef EDOM
    { EDOM, "EDOM" },
#endif
#ifdef EDQUOT
    { EDQUOT, "EDQUOT" },
#endif
#ifdef EEXIST
    { EEXIST, "EEXIST" },
#endif
#ifdef EFAULT
    { EFAULT, "EFAULT" },
#endif
#ifdef EFBIG
    { EFBIG, "EFBIG" },
#endif
#ifdef EHOSTUNREACH
    { EHOSTUNREACH, "EHOSTUNREACH" },
#endif
#ifdef EIDRM
    { EIDRM, "EIDRM" },
#endif
#ifdef EILSEQ
    { EILSEQ, "EILSEQ" },
#endif
#ifdef EINPROGRESS
    { EINPROGRESS, "EINPROGRESS" },
#endif
#ifdef EINTR
    { EINTR, "EINTR" },
#endif
#ifdef EINVAL
    { EINVAL, "EINVAL" },
#endif
#ifdef EIO
    { EIO, "EIO" },
#endif
#ifdef EISCONN
    { EISCONN, "EISCONN" },
#endif
#ifdef EISDIR
    { EISDIR, "EISDIR" },
#endif
#ifdef ELOOP
    { ELOOP, "ELOOP" },
#endif
#ifdef EMFILE
    { EMFILE, "EMFILE" },
#endif
#ifdef EMLINK
    { EMLINK, "EMLINK" },
#endif
#ifdef EMSGSIZE
    { EMSGSIZE, "EMSGSIZE" },
#endif
#ifdef EMULTIHOP
    { EMULTIHOP, "EMULTIHOP" },
#endif
#ifdef ENAMETOOLONG
    { ENAMETOOLONG, "ENAMETOOLONG" },
#endif
#ifdef ENETDOWN
    { ENETDOWN, "ENETDOWN" },
#endif
#ifdef ENETRESET
    { ENETRESET, "ENETRESET" },
#endif
#ifdef ENETUNREACH
    { ENETUNREACH, "ENETUNREACH" },
#endif
#ifdef ENFILE
    { ENFILE, "ENFILE" },
#endif
#ifdef ENOBUFS
    { ENOBUFS, "ENOBUFS" },
#endif
#ifdef ENODATA
    { ENODATA, "ENODATA" },
#endif
#ifdef ENODEV
    { ENODEV, "ENODEV" },
#endif
#ifdef ENOENT
    { ENOENT, "ENOENT" },
#endif
#ifdef ENOEXEC
    { ENOEXEC, "ENOEXEC" },
#endif
#ifdef ENOLCK
    { ENOLCK, "ENOLCK" },
#endif
#ifdef ENOLINK
    { ENOLINK, "ENOLINK" },
#endif
#ifdef ENOMEM
    { ENOMEM, "ENOMEM" },
#endif
#ifdef ENOMSG
    { ENOMSG, "ENOMSG" },
#endif
#ifdef ENOPROTOOPT
    { ENOPROTOOPT, "ENOPROTOOPT" },
#endif
#ifdef ENOSPC
    { ENOSPC, "ENOSPC" },
#endif
#ifdef ENOSR
    { ENOSR, "ENOSR" },
#endif
#ifdef ENOSTR
    { ENOSTR, "ENOSTR" },
#endif
#ifdef ENOSYS
    { ENOSYS, "ENOSYS" },
#endif
#ifdef ENOTBLK
    { ENOTBLK, "ENOTBLK" },
#endif
#ifdef ENOTCONN
    { ENOTCONN, "ENOTCONN" },
#endif
#ifdef ENOTDIR
    { ENOTDIR, "ENOTDIR" },
#endif
#ifdef ENOTEMPTY
    { ENOTEMPTY, "ENOTEMPTY" },
#endif
#ifdef ENOTRECOVERABLE
    { ENOTRECOVERABLE, "ENOTRECOVERABLE" },
#endif
#ifdef ENOTSOCK
    { ENOTSOCK, "ENOTSOCK" },
#endif
#ifdef ENOTSUP
    { ENOTSUP, "ENOTSUP" },
#endif
#ifdef ENOTTY
    { ENOTTY, "ENOTTY" },
#endif
#ifdef ENXIO
    { ENXIO, "ENXIO" },
#endif
#ifdef EOPNOTSUPP
    { EOPNOTSUPP, "EOPNOTSUPP" },
#endif
#ifdef EOVERFLOW
    { EOVERFLOW, "EOVERFLOW" },
#endif
#ifdef EOWNERDEAD
    { EOWNERDEAD, "EOWNERDEAD" },
#endif
#ifdef EPERM
    { EPERM, "EPERM" },
#endif
#ifdef EPIPE
    { EPIPE, "EPIPE" },
#endif
#ifdef EPROTO
    { EPROTO, "EPROTO" },
#endif
#ifdef EPROTONOSUPPORT
    { EPROTONOSUPPORT, "EPROTONOSUPPORT" },
#endif
#ifdef EPROTOTYPE
    { EPROTOTYPE, "EPROTOTYPE" },
#endif
#ifdef ERANGE
    { ERANGE, "ERANGE" },
#endif
#ifdef EROFS
    { EROFS, "EROFS" },
#endif
#ifdef ESHUTDOWN
    { ESHUTDOWN, "ESHUTDOWN" },
#endif
#ifdef ESOCKTNOSUPPORT
    { ESOCKTNOSUPPORT, "ESOCKTNOSUPPORT" },
#endif
#ifdef ESPIPE
    { ESPIPE, "ESPIPE" },
#endif
#ifdef ESRCH
    { ESRCH, "ESRCH" },
#endif
#ifdef ESTALE
    { ESTALE, "ESTALE" },
#endif
#ifdef ETIME
    { ETIME, "ETIME" },
#endif
#ifdef ETIMEDOUT
    { ETIMEDOUT, "ETIMEDOUT" },
#endif
#ifdef ETOOMANYREFS
    { ETOOMANYREFS, "ETOOMANYREFS" },
#endif
#ifdef ETXTBSY
    { ETXTBSY, "ETXTBSY" },
#endif
#ifdef EUSERS
    { EUSERS, "EUSERS" },
#endif
#ifdef EWOULDBLOCK
    { EWOULDBLOCK, "EWOULDBLOCK" },
#endif
#ifdef EXDEV
    { EXDEV, "EXDEV" },
#endif
};

static JSClassID posix_holder_id;
static const JSClassDef posix_holder_class = { "PosixErrorHolder" };

static const char* posix_errno_name(int e, char* buf, size_t cap)
{
    size_t i;
    for (i = 0; i < countof(posix_errnos); i++)
        if (posix_errnos[i].e == e)
            return posix_errnos[i].name;
    snprintf(buf, cap, "ERRNO_%d", e);
    return buf;
}

static void posix_strerror(int e, char* buf, size_t cap)
{
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
    const char* s = strerror_r(e, buf, cap);
    if (s != buf)
        snprintf(buf, cap, "%s", s);
#else
    if (strerror_r(e, buf, cap) != 0)
        snprintf(buf, cap, "Unknown error: %d", e);
#endif
}

static JSValue posix_holder(JSContext* ctx)
{
    JS_NewClassID(&posix_holder_id);
    if (!JS_IsRegisteredClass(JS_GetRuntime(ctx), posix_holder_id))
        return JS_UNDEFINED;
    return JS_GetClassProto(ctx, posix_holder_id);
}

static int posix_fill_error(JSContext* ctx, JSValueConst err, int e, const char* syscall,
    const char* path)
{
    char msg[PATH_MAX * 4 + 256], what[256], nbuf[32];
    const char* code = posix_errno_name(e, nbuf, sizeof nbuf);

    posix_strerror(e, what, sizeof what);
    if (path) {
        char epath[PATH_MAX * 4 + 16];
        dyn_esc_ctrl(epath, sizeof epath, path);
        snprintf(msg, sizeof msg, "posix.%s(\"%s\"): %s [%s]", syscall, epath, what, code);
    } else {
        snprintf(msg, sizeof msg, "posix.%s: %s [%s]", syscall, what, code);
    }
    if (JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg),
            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
            < 0
        || JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, code), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, err, "errno", JS_NewInt32(ctx, e), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, err, "syscall", JS_NewString(ctx, syscall), JS_PROP_C_W_E) < 0)
        return -1;
    if (path && JS_DefinePropertyValueStr(ctx, err, "path", JS_NewString(ctx, path), JS_PROP_C_W_E) < 0)
        return -1;
    return 0;
}

static JSValue posix_new_error(JSContext* ctx, JSValueConst proto, int e, const char* syscall,
    const char* path)
{
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err))
        return err;
    if ((JS_IsObject(proto) && JS_SetPrototype(ctx, err, proto) < 0)
        || posix_fill_error(ctx, err, e, syscall, path) < 0) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return err;
}

static JSValue posix_throw(JSContext* ctx, int e, const char* syscall, const char* path)
{
    JSValue holder = posix_holder(ctx), proto = JS_UNDEFINED, err;
    if (JS_IsObject(holder))
        proto = JS_GetPropertyStr(ctx, holder, "proto");
    JS_FreeValue(ctx, holder);
    if (JS_IsException(proto))
        return JS_EXCEPTION;
    err = posix_new_error(ctx, proto, e, syscall, path);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(err))
        return JS_EXCEPTION;
    return JS_Throw(ctx, err);
}

static int posix_num(JSContext* ctx, JSValueConst v, double lo, double hi, const char* who,
    const char* what, double* out)
{
    double d;
    if (JS_IsBigInt(ctx, v)) {
        JS_ThrowTypeError(ctx, "posix.%s: %s must be a number, not a bigint", who, what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (isnan(d) || d != floor(d) || d < lo || d > hi) {
        JS_ThrowRangeError(ctx, "posix.%s: %s must be an integer in %.0f..%.0f", who, what, lo, hi);
        return -1;
    }
    *out = d;
    return 0;
}

static int posix_int(JSContext* ctx, JSValueConst v, int lo, int hi, const char* who,
    const char* what, int* out)
{
    double d;
    if (posix_num(ctx, v, lo, hi, who, what, &d) < 0)
        return -1;
    *out = (int)d;
    return 0;
}

static int posix_fd(JSContext* ctx, JSValueConst v, const char* who, int* out)
{
    return posix_int(ctx, v, 0, INT_MAX, who, "fd", out);
}

static int posix_bigint64(JSContext* ctx, JSValueConst v, int64_t lo, const char* who,
    const char* what, int64_t* out)
{
    const char* s = JS_ToCString(ctx, v);
    char* end;
    long long r;
    if (!s)
        return -1;
    errno = 0;
    r = strtoll(s, &end, 10);
    if (errno || *end || end == s || r < lo) {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "posix.%s: %s is out of range for a 64-bit offset", who, what);
        return -1;
    }
    JS_FreeCString(ctx, s);
    *out = (int64_t)r;
    return 0;
}

static int posix_position(JSContext* ctx, JSValueConst v, const char* who, int64_t* out)
{
    double d;
    *out = -1;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (JS_IsBigInt(ctx, v))
        return posix_bigint64(ctx, v, 0, who, "position", out);
    if (posix_num(ctx, v, 0, PX_SAFE_MAX, who, "position", &d) < 0)
        return -1;
    *out = (int64_t)d;
    return 0;
}

static const char* posix_path(JSContext* ctx, JSValueConst v, const char* who)
{
    size_t len;
    const char* s;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_ThrowTypeError(ctx, "posix.%s: path must be a string", who);
        return NULL;
    }
    s = JS_ToCStringLen(ctx, &len, v);
    if (!s)
        return NULL;
    if (strlen(s) != len) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "posix.%s: path contains a NUL byte", who);
        return NULL;
    }
    return s;
}

static uint8_t* posix_bytes(JSContext* ctx, JSValueConst v, int writable, const char* who,
    size_t* plen)
{
    size_t off = 0, len = 0, bpe = 0, ab = 0;
    uint8_t* base;
    int kind = JS_GetBufferKind(v);

    if (kind == JS_BUFFER_KIND_VIEW) {
        JSValue buf = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        if (JS_IsException(buf))
            return NULL;
        if (writable && JS_CheckWritableBuffer(ctx, buf) < 0) {
            JS_FreeValue(ctx, buf);
            return NULL;
        }
        base = JS_GetArrayBuffer(ctx, &ab, buf);
        JS_FreeValue(ctx, buf);
        if (!base)
            goto detached;
        if (off > ab || len > ab - off) {
            JS_ThrowTypeError(ctx, "posix.%s: buffer view is out of bounds", who);
            return NULL;
        }
        *plen = len;
        return base + off;
    }
    if (kind == JS_BUFFER_KIND_BUFFER) {
        if (writable && JS_CheckWritableBuffer(ctx, v) < 0)
            return NULL;
        base = JS_GetArrayBuffer(ctx, &ab, v);
        if (!base)
            goto detached;
        *plen = ab;
        return base;
    }
    JS_ThrowTypeError(ctx, "posix.%s: buffer must be an ArrayBuffer or ArrayBufferView%s", who,
        writable ? "" : " or a string");
    return NULL;
detached:
    if (!JS_HasException(ctx))
        JS_ThrowTypeError(ctx, "posix.%s: buffer is detached", who);
    return NULL;
}

static JSValue posix_open(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* path;
    int flags = O_RDONLY, mode = 0666, fd;
    (void)this_val;

    path = posix_path(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "open");
    if (!path)
        return JS_EXCEPTION;
    if ((argc > 1 && !JS_IsUndefined(argv[1]) && posix_int(ctx, argv[1], 0, INT_MAX, "open", "flags", &flags) < 0)
        || (argc > 2 && !JS_IsUndefined(argv[2]) && posix_int(ctx, argv[2], 0, 07777, "open", "mode", &mode) < 0)) {
        JS_FreeCString(ctx, path);
        return JS_EXCEPTION;
    }
    fd = js_px_open(path, flags, mode);
    if (fd < 0) {
        posix_throw(ctx, -fd, "open", path);
        JS_FreeCString(ctx, path);
        return JS_EXCEPTION;
    }
    JS_FreeCString(ctx, path);
    return JS_NewInt32(ctx, fd);
}

static JSValue posix_read_write(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, int is_write)
{
    const char* who = is_write ? "write" : "read";
    int fd;
    double offd = 0, lend = -1;
    int64_t pos = -1, r;
    size_t size = 0, off, len;
    uint8_t* base;
    const char* str = NULL;
    JSValueConst data = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;

    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, who, &fd) < 0)
        return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && posix_num(ctx, argv[2], 0, PX_SAFE_MAX, who, "offset", &offd) < 0)
        return JS_EXCEPTION;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && posix_num(ctx, argv[3], 0, PX_SAFE_MAX, who, "length", &lend) < 0)
        return JS_EXCEPTION;
    if (posix_position(ctx, argc > 4 ? argv[4] : JS_UNDEFINED, who, &pos) < 0)
        return JS_EXCEPTION;
    if (is_write && JS_IsString(data)) {
        str = JS_ToCStringLen(ctx, &size, data);
        if (!str)
            return JS_EXCEPTION;
        base = (uint8_t*)DYN_UNCONST(str);
    } else {
        base = posix_bytes(ctx, data, !is_write, who, &size);
        if (!base)
            return JS_EXCEPTION;
    }
    off = (size_t)offd;
    if (offd > (double)size) {
        JS_FreeCString(ctx, str);
        return JS_ThrowRangeError(ctx, "posix.%s: offset %.0f is past the end of the %zu-byte buffer", who, offd, size);
    }
    if (lend < 0) {
        len = size - off;
    } else if (lend > (double)(size - off)) {
        JS_FreeCString(ctx, str);
        return JS_ThrowRangeError(ctx, "posix.%s: length %.0f exceeds the %zu bytes after offset", who, lend, size - off);
    } else {
        len = (size_t)lend;
    }
    r = js_px_rw(fd, is_write, base + off, len, pos);
    JS_FreeCString(ctx, str);
    if (r < 0)
        return posix_throw(ctx, (int)-r, who, NULL);
    return JS_NewInt64(ctx, r);
}

static JSValue posix_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, r;
    (void)this_val;
    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "close", &fd) < 0)
        return JS_EXCEPTION;
    r = js_px_close(ctx, fd);
    if (r < 0)
        return posix_throw(ctx, -r, "close", NULL);
    return JS_UNDEFINED;
}

static JSValue posix_seek(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, whence = SEEK_SET, big;
    int64_t off, r;
    double d;
    JSValueConst ov = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;

    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "seek", &fd) < 0)
        return JS_EXCEPTION;
    big = JS_IsBigInt(ctx, ov);
    if (big) {
        if (posix_bigint64(ctx, ov, INT64_MIN, "seek", "offset", &off) < 0)
            return JS_EXCEPTION;
    } else {
        if (posix_num(ctx, ov, -PX_SAFE_MAX, PX_SAFE_MAX, "seek", "offset", &d) < 0)
            return JS_EXCEPTION;
        off = (int64_t)d;
    }
    if (argc > 2 && !JS_IsUndefined(argv[2]) && posix_int(ctx, argv[2], 0, INT_MAX, "seek", "whence", &whence) < 0)
        return JS_EXCEPTION;
    r = js_px_seek(fd, off, whence);
    if (r < 0)
        return posix_throw(ctx, (int)-r, "seek", NULL);
    return big ? JS_NewBigInt64(ctx, r) : JS_NewInt64(ctx, r);
}

static JSValue posix_dup(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, r;
    (void)this_val;
    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "dup", &fd) < 0)
        return JS_EXCEPTION;
    r = js_px_dup(fd);
    if (r < 0)
        return posix_throw(ctx, -r, "dup", NULL);
    return JS_NewInt32(ctx, r);
}

static JSValue posix_dup2(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, fd2, r;
    (void)this_val;
    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "dup2", &fd) < 0
        || posix_fd(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "dup2", &fd2) < 0)
        return JS_EXCEPTION;
    r = js_px_dup2(ctx, fd, fd2);
    if (r < 0)
        return posix_throw(ctx, -r, "dup2", NULL);
    return JS_NewInt32(ctx, r);
}

static JSValue posix_int_pair(JSContext* ctx, int a, int b)
{
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    if (JS_DefinePropertyValueUint32(ctx, arr, 0, JS_NewInt32(ctx, a), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueUint32(ctx, arr, 1, JS_NewInt32(ctx, b), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, arr);
        return JS_EXCEPTION;
    }
    return arr;
}

static JSValue posix_pipe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fds[2], r;
    JSValue arr;
    (void)this_val;
    (void)argc;
    (void)argv;
    r = js_px_pipe(fds);
    if (r < 0)
        return posix_throw(ctx, -r, "pipe", NULL);
    arr = posix_int_pair(ctx, fds[0], fds[1]);
    if (JS_IsException(arr)) {
        close(fds[0]);
        close(fds[1]);
    }
    return arr;
}

static JSValue posix_isatty(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd;
    (void)this_val;
    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "isatty", &fd) < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, js_px_isatty(fd) > 0);
}

static JSValue posix_winsize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, cols = 0, rows = 0, r;
    (void)this_val;
    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "ttyGetWinSize", &fd) < 0)
        return JS_EXCEPTION;
    r = js_px_winsize(fd, &cols, &rows);
    if (r < 0)
        return posix_throw(ctx, -r, "ttyGetWinSize", NULL);
    return posix_int_pair(ctx, cols, rows);
}

static JSValue posix_tty_raw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, raw = 1, r;
    (void)this_val;
    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "ttySetRaw", &fd) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]))
        raw = JS_ToBool(ctx, argv[1]);
    r = js_px_tty_raw(fd, raw);
    if (r < 0)
        return posix_throw(ctx, -r, "ttySetRaw", NULL);
    return JS_UNDEFINED;
}

static JSValue posix_kill(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int pid, sig = SIGTERM, r;
    (void)this_val;
    if (posix_int(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, -INT_MAX, INT_MAX, "kill", "pid", &pid) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && posix_int(ctx, argv[1], 0, NSIG - 1, "kill", "signal", &sig) < 0)
        return JS_EXCEPTION;
    r = js_px_kill(pid, sig);
    if (r == JS_PX_KILL_ALL)
        return JS_ThrowRangeError(ctx, "posix.kill: pid %d addresses every process; name a pid or -pgid", pid);
    if (r == JS_PX_KILL_SIG)
        return JS_ThrowRangeError(ctx, "posix.kill: signal %d out of range", sig);
    if (r < 0)
        return posix_throw(ctx, -r, "kill", NULL);
    return JS_UNDEFINED;
}

static JSValue posix_signal(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int sig, mode, r;
    JSValueConst h = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    if (posix_int(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, 1, NSIG - 1, "signal", "signal", &sig) < 0)
        return JS_EXCEPTION;
    if (JS_IsNull(h)) {
        mode = JS_PX_SIG_DEFAULT;
    } else if (JS_IsFunction(ctx, h)) {
        mode = JS_PX_SIG_HANDLER;
    } else if (JS_IsString(h)) {
        const char* s = JS_ToCString(ctx, h);
        int ign;
        if (!s)
            return JS_EXCEPTION;
        ign = strcmp(s, "ignore") == 0;
        JS_FreeCString(ctx, s);
        if (!ign)
            return JS_ThrowTypeError(ctx, "posix.signal: handler must be a function, null or \"ignore\"");
        mode = JS_PX_SIG_IGNORE;
    } else {
        return JS_ThrowTypeError(ctx, "posix.signal: handler must be a function, null or \"ignore\"");
    }
    r = js_px_set_signal(ctx, (uint32_t)sig, mode, h, "posix.signal");
    if (r < 0)
        return JS_EXCEPTION;
    if (r > 0)
        return posix_throw(ctx, r, "signal", NULL);
    return JS_UNDEFINED;
}

static JSValue posix_waitpid(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int pid, flags = 0, status = 0, r;
    JSValue o;
    (void)this_val;
    if (posix_int(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, 1, INT_MAX, "waitpid", "pid", &pid) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && posix_int(ctx, argv[1], 0, INT_MAX, "waitpid", "flags", &flags) < 0)
        return JS_EXCEPTION;
    r = js_px_waitpid(pid, &status, flags);
    if (r < 0)
        return posix_throw(ctx, -r, "waitpid", NULL);
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, "pid", JS_NewInt32(ctx, r), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "status", JS_NewInt32(ctx, status), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "code", r > 0 && WIFEXITED(status) ? JS_NewInt32(ctx, WEXITSTATUS(status)) : JS_NULL, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "signal", r > 0 && WIFSIGNALED(status) ? JS_NewInt32(ctx, WTERMSIG(status)) : JS_NULL, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue posix_sleep(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double d;
    int r;
    (void)this_val;
    if (JS_IsBigInt(ctx, argc > 0 ? argv[0] : JS_UNDEFINED))
        return JS_ThrowTypeError(ctx, "posix.sleep: ms must be a number, not a bigint");
    if (JS_ToFloat64(ctx, &d, argc > 0 ? argv[0] : JS_UNDEFINED))
        return JS_EXCEPTION;
    if (isnan(d) || d < 0 || d > PX_SLEEP_MAX)
        return JS_ThrowRangeError(ctx, "posix.sleep: ms must be in 0..%.0f", PX_SLEEP_MAX);
    r = js_px_sleep(ctx, d, 1);
    if (r < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, r == 0);
}

static JSValue posix_now(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewFloat64(ctx, js_px_now_ms());
}

static JSValue posix_strerror_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int e;
    char buf[256];
    (void)this_val;
    if (posix_int(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, 0, INT_MAX, "strerror", "errno", &e) < 0)
        return JS_EXCEPTION;
    posix_strerror(e, buf, sizeof buf);
    return JS_NewString(ctx, buf);
}

static JSValue posix_set_handler(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, int is_write)
{
    int fd;
    JSValueConst fn = argc > 1 ? argv[1] : JS_UNDEFINED;
    const char* who = is_write ? "posix.setWriteHandler" : "posix.setReadHandler";
    (void)this_val;
    if (posix_fd(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, is_write ? "setWriteHandler" : "setReadHandler", &fd) < 0)
        return JS_EXCEPTION;
    if (!JS_IsNull(fn) && !JS_IsFunction(ctx, fn))
        return JS_ThrowTypeError(ctx, "%s: handler must be a function or null", who);
    if (js_px_set_fd_handler(ctx, fd, is_write, fn, who) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue posix_error_ctor(JSContext* ctx, JSValueConst new_target, int argc,
    JSValueConst* argv)
{
    int e = 0;
    const char *syscall = NULL, *path = NULL;
    JSValue proto, err = JS_EXCEPTION;

    if (posix_int(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, 0, INT_MAX, "PosixError", "errno", &e) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        syscall = JS_ToCString(ctx, argv[1]);
        if (!syscall)
            return JS_EXCEPTION;
    }
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        path = posix_path(ctx, argv[2], "PosixError");
        if (!path)
            goto done;
    }
    proto = JS_IsUndefined(new_target) ? JS_UNDEFINED : JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto))
        goto done;
    err = posix_new_error(ctx, proto, e, syscall ? syscall : "call", path);
    JS_FreeValue(ctx, proto);
done:
    JS_FreeCString(ctx, syscall);
    JS_FreeCString(ctx, path);
    return err;
}

static const JSCFunctionListEntry posix_funcs[] = {
    JS_CFUNC_DEF("open", 3, posix_open),
    JS_CFUNC_MAGIC_DEF("read", 5, posix_read_write, 0),
    JS_CFUNC_MAGIC_DEF("write", 5, posix_read_write, 1),
    JS_CFUNC_DEF("close", 1, posix_close),
    JS_CFUNC_DEF("seek", 3, posix_seek),
    JS_CFUNC_DEF("dup", 1, posix_dup),
    JS_CFUNC_DEF("dup2", 2, posix_dup2),
    JS_CFUNC_DEF("pipe", 0, posix_pipe),
    JS_CFUNC_DEF("isatty", 1, posix_isatty),
    JS_CFUNC_DEF("ttyGetWinSize", 1, posix_winsize),
    JS_CFUNC_DEF("ttySetRaw", 2, posix_tty_raw),
    JS_CFUNC_DEF("kill", 2, posix_kill),
    JS_CFUNC_DEF("signal", 2, posix_signal),
    JS_CFUNC_DEF("waitpid", 2, posix_waitpid),
    JS_CFUNC_DEF("sleep", 1, posix_sleep),
    JS_CFUNC_DEF("now", 0, posix_now),
    JS_CFUNC_DEF("strerror", 1, posix_strerror_js),
    JS_CFUNC_MAGIC_DEF("setReadHandler", 2, posix_set_handler, 0),
    JS_CFUNC_MAGIC_DEF("setWriteHandler", 2, posix_set_handler, 1),
    PX_FLAG(O_RDONLY),
    PX_FLAG(O_WRONLY),
    PX_FLAG(O_RDWR),
    PX_FLAG(O_APPEND),
    PX_FLAG(O_CREAT),
    PX_FLAG(O_EXCL),
    PX_FLAG(O_TRUNC),
    PX_FLAG(O_NONBLOCK),
    PX_FLAG(O_NOFOLLOW),
    PX_FLAG(O_DIRECTORY),
    PX_FLAG(O_SYNC),
    PX_FLAG(O_NOCTTY),
    PX_FLAG(O_CLOEXEC),
    PX_FLAG(SEEK_SET),
    PX_FLAG(SEEK_CUR),
    PX_FLAG(SEEK_END),
    PX_FLAG(WNOHANG),
    PX_FLAG(WUNTRACED),
    PX_FLAG(S_IFMT),
    PX_FLAG(S_IFIFO),
    PX_FLAG(S_IFCHR),
    PX_FLAG(S_IFDIR),
    PX_FLAG(S_IFBLK),
    PX_FLAG(S_IFREG),
    PX_FLAG(S_IFLNK),
    PX_FLAG(S_IFSOCK),
    PX_FLAG(S_ISUID),
    PX_FLAG(S_ISGID),
    PX_FLAG(S_ISVTX),
    PX_FLAG(SIGHUP),
    PX_FLAG(SIGINT),
    PX_FLAG(SIGQUIT),
    PX_FLAG(SIGILL),
    PX_FLAG(SIGTRAP),
    PX_FLAG(SIGABRT),
    PX_FLAG(SIGBUS),
    PX_FLAG(SIGFPE),
    PX_FLAG(SIGKILL),
    PX_FLAG(SIGUSR1),
    PX_FLAG(SIGSEGV),
    PX_FLAG(SIGUSR2),
    PX_FLAG(SIGPIPE),
    PX_FLAG(SIGALRM),
    PX_FLAG(SIGTERM),
    PX_FLAG(SIGCHLD),
    PX_FLAG(SIGCONT),
    PX_FLAG(SIGSTOP),
    PX_FLAG(SIGTSTP),
    PX_FLAG(SIGTTIN),
    PX_FLAG(SIGTTOU),
    PX_FLAG(SIGURG),
    PX_FLAG(SIGXCPU),
    PX_FLAG(SIGXFSZ),
    PX_FLAG(SIGVTALRM),
    PX_FLAG(SIGPROF),
    PX_FLAG(SIGWINCH),
    PX_FLAG(SIGIO),
    PX_FLAG(SIGSYS),
};

static int posix_register_error(JSContext* ctx, JSModuleDef* m)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue base, errproto, proto, ctor, holder;

    JS_NewClassID(&posix_holder_id);
    if (!JS_IsRegisteredClass(rt, posix_holder_id) && JS_NewClass(rt, posix_holder_id, &posix_holder_class) < 0)
        return -1;
    holder = JS_GetClassProto(ctx, posix_holder_id);
    if (JS_IsObject(holder)) {
        ctor = JS_GetPropertyStr(ctx, holder, "ctor");
        JS_FreeValue(ctx, holder);
        if (JS_IsException(ctor))
            return -1;
        return JS_SetModuleExport(ctx, m, "PosixError", ctor);
    }
    JS_FreeValue(ctx, holder);
    base = JS_NewError(ctx);
    if (JS_IsException(base))
        return -1;
    errproto = JS_GetPrototype(ctx, base);
    JS_FreeValue(ctx, base);
    if (JS_IsException(errproto))
        return -1;
    proto = JS_NewObjectProto(ctx, errproto);
    JS_FreeValue(ctx, errproto);
    if (JS_IsException(proto))
        return -1;
    if (JS_DefinePropertyValueStr(ctx, proto, "name", JS_NewString(ctx, "PosixError"), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, posix_error_ctor, "PosixError", 3, JS_CFUNC_constructor_or_func, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    holder = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(holder)
        || JS_SetPropertyStr(ctx, holder, "ctor", JS_DupValue(ctx, ctor)) < 0
        || JS_SetPropertyStr(ctx, holder, "proto", JS_DupValue(ctx, proto)) < 0) {
        JS_FreeValue(ctx, holder);
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_FreeValue(ctx, proto);
    JS_SetClassProto(ctx, posix_holder_id, holder);
    return JS_SetModuleExport(ctx, m, "PosixError", ctor);
}

static int posix_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (posix_register_error(ctx, m) < 0)
        return -1;
    return JS_SetModuleExportList(ctx, m, posix_funcs, (int)countof(posix_funcs));
}

int js_nat_init_posix(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:posix", posix_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "PosixError") < 0)
        return -1;
    return JS_AddModuleExportList(ctx, m, posix_funcs, (int)countof(posix_funcs));
}

#endif
