// Library, calls through register-only C ABI casts, callbacks from a fixed trampoline pool, and the unsafe namespace.

#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__LP64__)
#define FFI_HAVE_ABI 1
#endif

#if defined(__clang__)
#define FFI_NO_SAN_FUNC __attribute__((no_sanitize("function")))
#else
#define FFI_NO_SAN_FUNC
#endif

typedef struct {
    FTy ret;
    FTy* args;
    int nargs, fixed, variadic, nonblocking, want_errno, n_int, n_fp;
} FSig;

// A bound C function or global: the signature and the resolved address.
typedef struct {
    FSig sig;
    uintptr_t addr;
} FBound;

typedef struct {
    void* handle;
    JSRuntime* rt;
    int is_process;
    FOwner* owner;
    JSValue symbols;
} FLib;

static JSClassID ffi_bound_class;
static _Thread_local int ffi_last_errno;

static void ffi_sig_free(FSig* s)
{
    if (s->ret.t == FT_AGG) {
        fl_unref(s->ret.lay);
        s->ret.lay = NULL;
        s->ret.t = FT_VOID;
    }
    free(s->args);
    s->args = NULL;
}

static void ffi_bound_fin(JSRuntime* rt, JSValue val)
{
    FBound* b = JS_GetOpaque(val, ffi_bound_class);
    (void)rt;
    if (b) {
        ffi_sig_free(&b->sig);
        free(b);
    }
}

static const JSClassDef ffi_bound_def = { "FFIBound", .finalizer = ffi_bound_fin };

static int ffi_gate_unsafe(JSContext* ctx)
{
    if (!dyn_ffi_allow_unsafe) {
        ffi_throw_error(ctx, "dyna:ffi: requires --ffi-allow-unsafe");
        return -1;
    }
    return 0;
}

static int ffi_gate_abi(JSContext* ctx)
{
#ifdef FFI_HAVE_ABI
    (void)ctx;
    return 0;
#else
    JS_ThrowTypeError(ctx, "dyna:ffi: this platform's calling convention is not supported");
    return -1;
#endif
}

// ---- signatures ----

static int ffi_sig_parse(JSContext* ctx, JSValueConst spec, FSig* sig)
{
    static const char* const keys[] = { "args", "returns", "nonblocking", "errno", "fixedArgs" };
    JSValue av, rv, nb, er, fx, lenv;
    int32_t n = 0, i;
    int rc = -1;
    memset(sig, 0, sizeof *sig);
    if (!JS_IsObject(spec) || dyn_opts_strict(ctx, spec, keys, countof(keys))) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:ffi: a function spec must be an object");
        return -1;
    }
    av = JS_GetPropertyStr(ctx, spec, "args");
    rv = ffi_get_next(ctx, spec, "returns");
    nb = ffi_get_next(ctx, spec, "nonblocking");
    er = ffi_get_next(ctx, spec, "errno");
    fx = ffi_get_next(ctx, spec, "fixedArgs");
    lenv = JS_UNDEFINED;
    if (JS_IsException(av) || JS_IsException(rv) || JS_IsException(nb) || JS_IsException(er) || JS_IsException(fx))
        goto out;
    if (!JS_IsArray(ctx, av)) {
        JS_ThrowTypeError(ctx, "dyna:ffi: args must be an array of types");
        goto out;
    }
    lenv = JS_GetPropertyStr(ctx, av, "length");
    if (JS_IsException(lenv) || JS_ToInt32(ctx, &n, lenv))
        goto out;
    if (n < 0 || n > FFI_MAX_INT_ARGS + FFI_MAX_FP_ARGS) {
        JS_ThrowRangeError(ctx, "dyna:ffi: at most %d arguments are supported", FFI_MAX_INT_ARGS + FFI_MAX_FP_ARGS);
        goto out;
    }
    sig->args = calloc(n ? (size_t)n : 1, sizeof *sig->args);
    if (!sig->args) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    sig->nargs = n;
    for (i = 0; i < n; i++) {
        JSValue t = JS_GetPropertyUint32(ctx, av, (uint32_t)i);
        int bad;
        if (JS_IsException(t))
            goto out;
        bad = ffi_ty_parse(ctx, t, &sig->args[i], 0, "argument type");
        JS_FreeValue(ctx, t);
        if (bad)
            goto out;
        if (sig->args[i].t == FT_AGG) {
            JS_ThrowTypeError(ctx, "dyna:ffi: a struct or union cannot be passed by value; pass a pointer to it");
            goto out;
        }
        if (ffi_is_int_class(sig->args[i].t))
            sig->n_int++;
        else
            sig->n_fp++;
    }
    if (sig->n_int > FFI_MAX_INT_ARGS || sig->n_fp > FFI_MAX_FP_ARGS) {
        JS_ThrowRangeError(ctx, "dyna:ffi: at most %d integer or pointer and %d floating-point arguments fit in registers", FFI_MAX_INT_ARGS, FFI_MAX_FP_ARGS);
        goto out;
    }
    if (ffi_ty_parse(ctx, rv, &sig->ret, 1, "returns"))
        goto out;
    if (sig->ret.t == FT_AGG) {
        sig->ret.t = FT_VOID;
        sig->ret.lay = NULL;
        JS_ThrowTypeError(ctx, "dyna:ffi: a struct or union cannot be returned by value; return a pointer");
        goto out;
    }
    if (!JS_IsUndefined(nb) && !JS_IsBool(nb)) {
        JS_ThrowTypeError(ctx, "dyna:ffi: nonblocking must be a boolean");
        goto out;
    }
    if (!JS_IsUndefined(er) && !JS_IsBool(er)) {
        JS_ThrowTypeError(ctx, "dyna:ffi: errno must be a boolean");
        goto out;
    }
    sig->nonblocking = JS_IsBool(nb) && JS_ToBool(ctx, nb);
    sig->want_errno = JS_IsBool(er) && JS_ToBool(ctx, er);
    sig->fixed = n;
    if (!JS_IsUndefined(fx)) {
        int64_t f;
        if (ffi_int(ctx, fx, 0, n, &f, "fixedArgs"))
            goto out;
#if defined(__APPLE__) && defined(__aarch64__)
        JS_ThrowTypeError(ctx, "dyna:ffi: variadic calls are not supported on this platform");
        goto out;
#endif
        sig->fixed = (int)f;
        sig->variadic = 1;
    }
    rc = 0;
out:
    JS_FreeValue(ctx, av);
    JS_FreeValue(ctx, rv);
    JS_FreeValue(ctx, nb);
    JS_FreeValue(ctx, er);
    JS_FreeValue(ctx, fx);
    JS_FreeValue(ctx, lenv);
    if (rc)
        ffi_sig_free(sig);
    return rc;
}

// ---- calls ----

typedef struct {
    uint64_t i[FFI_MAX_INT_ARGS];
    double d[FFI_MAX_FP_ARGS];
} FFrame;

#define FFI_MAX_TEMPS 16

typedef struct {
    const FSig* sig;
    uintptr_t addr;
    FFrame fr;
    uint64_t rint;
    double rdbl;
    float rflt;
    int err;
    FOwner* owners[FFI_MAX_TEMPS];
    char* temps[FFI_MAX_TEMPS];
    int nowners, ntemps;
} FCall;

typedef uint64_t (*FnI)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double, double, double, double, double, double, double, double);
typedef double (*FnD)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double, double, double, double, double, double, double, double);
typedef float (*FnF)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double, double, double, double, double, double, double, double);
typedef uint64_t (*FnIV)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, ...);
typedef double (*FnDV)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, ...);
typedef float (*FnFV)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, ...);

#define FFI_REGS(f) (f).i[0], (f).i[1], (f).i[2], (f).i[3], (f).i[4], (f).i[5], (f).d[0], (f).d[1], (f).d[2], (f).d[3], (f).d[4], (f).d[5], (f).d[6], (f).d[7]

// The one place a C function is called through a cast pointer type; the callee reads only the registers it names.
FFI_NO_SAN_FUNC static int ffi_do_call(FCall* c)
{
#ifdef FFI_HAVE_ABI
    const FSig* s = c->sig;
    FFrame* f = &c->fr;
    if (s->want_errno)
        errno = 0;
    if (s->variadic) {
        if (s->ret.t == FT_F64)
            c->rdbl = ((FnDV)c->addr)(FFI_REGS(*f));
        else if (s->ret.t == FT_F32)
            c->rflt = ((FnFV)c->addr)(FFI_REGS(*f));
        else
            c->rint = ((FnIV)c->addr)(FFI_REGS(*f));
    } else if (s->ret.t == FT_F64)
        c->rdbl = ((FnD)c->addr)(FFI_REGS(*f));
    else if (s->ret.t == FT_F32)
        c->rflt = ((FnF)c->addr)(FFI_REGS(*f));
    else
        c->rint = ((FnI)c->addr)(FFI_REGS(*f));
    c->err = errno;
#else
    (void)c;
#endif
    return 0;
}

static JSValue ffi_call_destructor(JSContext* ctx, uintptr_t fn, uintptr_t arg)
{
    FSig s;
    FCall c;
    (void)ctx;
    memset(&s, 0, sizeof s);
    memset(&c, 0, sizeof c);
    s.ret.t = FT_VOID;
    c.sig = &s;
    c.addr = fn;
    c.fr.i[0] = arg;
    if (fn)
        (void)ffi_do_call(&c);
    return JS_UNDEFINED;
}

static void ffi_call_release(FCall* c)
{
    int k;
    for (k = 0; k < c->ntemps; k++)
        free(c->temps[k]);
    for (k = 0; k < c->nowners; k++)
        fo_unref(c->owners[k]);
    c->ntemps = c->nowners = 0;
}

// One register image for an integer-class argument.
static int ffi_reg_int(JSContext* ctx, FType t, JSValueConst v, uint64_t* out, const char* what)
{
    int64_t n;
    uint64_t u;
    switch ((int)t) {
    case FT_BOOL:
        if (!JS_IsBool(v)) {
            JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a boolean", what);
            return -1;
        }
        *out = (uint64_t)JS_ToBool(ctx, v);
        return 0;
    case FT_I8:
    case FT_I16:
    case FT_I32:
        if (ffi_int(ctx, v, t == FT_I8 ? -128 : t == FT_I16 ? -32768 : INT32_MIN, t == FT_I8 ? 127 : t == FT_I16 ? 32767 : INT32_MAX, &n, what))
            return -1;
        *out = (uint64_t)n;
        return 0;
    case FT_U8:
    case FT_U16:
    case FT_U32:
        if (ffi_int(ctx, v, 0, t == FT_U8 ? 255 : t == FT_U16 ? 65535 : UINT32_MAX, &n, what))
            return -1;
        *out = (uint64_t)n;
        return 0;
    default:
        if (ffi_big(ctx, v, t == FT_I64 || t == FT_ISIZE, &u, what))
            return -1;
        *out = u;
        return 0;
    }
}

// A cstring argument: a JS string or byte source is copied with a NUL appended; a pointer is passed as it is.
static int ffi_cstring_arg(JSContext* ctx, JSValueConst v, int view_ok, FCall* c, uint64_t* out, const char* what)
{
    const char* s;
    size_t n;
    char* copy;
    uintptr_t a;
    FOwner* o;
    if (JS_IsString(v)) {
        if (c->ntemps >= FFI_MAX_TEMPS) {
            JS_ThrowRangeError(ctx, "dyna:ffi: too many string arguments");
            return -1;
        }
        s = JS_ToCStringLen(ctx, &n, v);
        if (!s)
            return -1;
        if (memchr(s, 0, n)) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "dyna:ffi: %s contains a NUL", what);
            return -1;
        }
        copy = malloc(n + 1);
        if (!copy) {
            JS_FreeCString(ctx, s);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(copy, s, n + 1);
        JS_FreeCString(ctx, s);
        c->temps[c->ntemps++] = copy;
        *out = (uint64_t)(uintptr_t)copy;
        return 0;
    }
    if (!JS_IsObject(v) || JS_GetOpaque(v, ffi_ptr_class) || JS_GetOpaque(v, ffi_buf_class) || JS_GetOpaque(v, ffi_optr_class)) {
        if (ffi_ptr_arg(ctx, v, 0, view_ok, &a, &o, what))
            return -1;
        if (o && c->nowners < FFI_MAX_TEMPS) {
            fo_ref(o);
            c->owners[c->nowners++] = o;
        }
        *out = (uint64_t)a;
        return 0;
    }
    if (!view_ok) {
        JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a string, a Pointer or an OwnedBuffer in a nonblocking call", what);
        return -1;
    }
    {
        const uint8_t* raw = dyn_arg_raw(ctx, v, "dyna:ffi", what, &n);
        if (!raw || c->ntemps >= FFI_MAX_TEMPS) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a string, a Pointer or a byte source", what);
            return -1;
        }
        copy = malloc(n + 1);
        if (!copy) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(copy, raw, n);
        copy[n] = 0;
        c->temps[c->ntemps++] = copy;
        *out = (uint64_t)(uintptr_t)copy;
        return 0;
    }
}

static int ffi_marshal(JSContext* ctx, const FSig* sig, int argc, JSValueConst* argv, int view_ok, FCall* c)
{
    int k, ni = 0, nd = 0;
    if (argc != sig->nargs) {
        JS_ThrowTypeError(ctx, "dyna:ffi: the function takes %d arguments, got %d", sig->nargs, argc);
        return -1;
    }
    for (k = 0; k < sig->nargs; k++) {
        FType t = sig->args[k].t;
        char what[24];
        snprintf(what, sizeof what, "argument %d", k);
        if (t == FT_F32 || t == FT_F64) {
            double d;
            if (!JS_IsNumber(argv[k])) {
                JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a number", what);
                return -1;
            }
            if (JS_ToFloat64(ctx, &d, argv[k]))
                return -1;
            if (t == FT_F32 && !(sig->variadic && k >= sig->fixed)) {
                union {
                    double d;
                    uint64_t u;
                } w = { 0 };
                float fl = (float)d;
                memcpy(&w.u, &fl, 4);
                c->fr.d[nd++] = w.d;
            } else
                c->fr.d[nd++] = d;
        } else if (t == FT_PTR || t == FT_MUTPTR) {
            uintptr_t a;
            FOwner* o;
            if (ffi_ptr_arg(ctx, argv[k], t == FT_MUTPTR, view_ok, &a, &o, what))
                return -1;
            if (o) {
                if (c->nowners >= FFI_MAX_TEMPS) {
                    JS_ThrowRangeError(ctx, "dyna:ffi: too many owned pointer arguments");
                    return -1;
                }
                fo_ref(o);
                c->owners[c->nowners++] = o;
            }
            c->fr.i[ni++] = (uint64_t)a;
        } else if (t == FT_CSTRING) {
            if (ffi_cstring_arg(ctx, argv[k], view_ok, c, &c->fr.i[ni], what))
                return -1;
            ni++;
        } else {
            if (ffi_reg_int(ctx, t, argv[k], &c->fr.i[ni], what))
                return -1;
            ni++;
        }
    }
    return 0;
}

static JSValue ffi_ret_value(JSContext* ctx, FTy t, const FCall* c)
{
    uint64_t r = c->rint;
    switch ((int)t.t) {
    case FT_VOID:
        return JS_UNDEFINED;
    case FT_BOOL:
        return JS_NewBool(ctx, (r & 0xff) != 0);
    case FT_I8:
        return JS_NewInt32(ctx, (int8_t)r);
    case FT_U8:
        return JS_NewInt32(ctx, (uint8_t)r);
    case FT_I16:
        return JS_NewInt32(ctx, (int16_t)r);
    case FT_U16:
        return JS_NewInt32(ctx, (uint16_t)r);
    case FT_I32:
        return JS_NewInt32(ctx, (int32_t)r);
    case FT_U32:
        return JS_NewUint32(ctx, (uint32_t)r);
    case FT_I64:
    case FT_ISIZE:
        return JS_NewBigInt64(ctx, (int64_t)r);
    case FT_U64:
    case FT_USIZE:
        return JS_NewBigUint64(ctx, r);
    case FT_F32:
        return JS_NewFloat64(ctx, (double)c->rflt);
    case FT_F64:
        return JS_NewFloat64(ctx, c->rdbl);
    case FT_CSTRING:
        return ffi_cstring_value(ctx, (const char*)(uintptr_t)r);
    default:
        return ffi_ptr_make(ctx, (uintptr_t)r, 0, 0, NULL);
    }
}

typedef struct {
    FCall c;
    FSig* sig;
    JSValue holder, lib;
    DynResource* res;
} FJob;

static void ffi_owners_finish(FCall* c)
{
    int i;
    for (i = 0; i < c->nowners; i++) {
        FOwner* o = c->owners[i];
        o->in_flight--;
        if (o->in_flight == 0 && o->poisoned)
            fo_wipe_mem(o);
    }
}

static JSValue ffi_job_entry(JSContext* ctx, void* arg)
{
    FJob* j = arg;
    JSValue v;
    JS_SwapStackFrame(JS_GetRuntime(ctx), NULL);
    (void)DYN_OFFLOAD_IO(ffi_do_call(&j->c));
    if (j->c.sig->want_errno)
        ffi_last_errno = j->c.err;
    v = JS_HasUncatchableException(ctx) ? JS_EXCEPTION : ffi_ret_value(ctx, j->c.sig->ret, &j->c);
    ffi_owners_finish(&j->c);
    ffi_call_release(&j->c);
    if (j->res)
        j->res->async_users--;
    JS_FreeValue(ctx, j->holder);
    JS_FreeValue(ctx, j->lib);
    free(j);
    return v;
}

// The bound function: data[0] holds the FBound, data[1] the Library object (or undefined).
static JSValue ffi_bound_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    FBound* b = JS_GetOpaque(data[0], ffi_bound_class);
    DynResource* res = JS_IsObject(data[1]) ? JS_GetOpaque(data[1], ffi_lib_class) : NULL;
    FCall c;
    JSValue v;
    (void)this_val;
    (void)magic;
    if (!b)
        return JS_ThrowTypeError(ctx, "dyna:ffi: not a bound function");
    if (JS_IsObject(data[1]) && (!res || res->closed))
        return ffi_throw_closed(ctx, "the library");
    memset(&c, 0, sizeof c);
    c.sig = &b->sig;
    c.addr = b->addr;
    if (ffi_marshal(ctx, &b->sig, argc, argv, !b->sig.nonblocking, &c)) {
        ffi_call_release(&c);
        return JS_EXCEPTION;
    }
    if (b->sig.nonblocking) {
        FJob* j = malloc(sizeof *j);
        int oi;
        if (!j) {
            ffi_call_release(&c);
            return JS_ThrowOutOfMemory(ctx);
        }
        j->c = c;
        j->c.sig = &b->sig;
        j->holder = JS_DupValue(ctx, data[0]);
        j->lib = JS_DupValue(ctx, data[1]);
        j->res = res;
        for (oi = 0; oi < j->c.nowners; oi++)
            j->c.owners[oi]->in_flight++;
        if (res)
            res->async_users++;
        v = dyn_fiber_start(ctx, ffi_job_entry, j);
        if (JS_IsException(v)) {
            ffi_owners_finish(&j->c);
            ffi_call_release(&j->c);
            if (res)
                res->async_users--;
            JS_FreeValue(ctx, j->holder);
            JS_FreeValue(ctx, j->lib);
            free(j);
        }
        return v;
    }
    (void)ffi_do_call(&c);
    if (b->sig.want_errno)
        ffi_last_errno = c.err;
    if (JS_HasUncatchableException(ctx)) {
        ffi_call_release(&c);
        return JS_EXCEPTION;
    }
    v = ffi_ret_value(ctx, b->sig.ret, &c);
    ffi_call_release(&c);
    return v;
}

static JSValue ffi_fn_last_errno(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewInt32(ctx, ffi_last_errno);
}

// A holder object owning one FBound (signature + address).
static JSValue ffi_bound_new(JSContext* ctx, FSig* sig, uintptr_t addr)
{
    JSValue proto = JS_GetClassProto(ctx, ffi_bound_class), o;
    FBound* b;
    if (JS_IsException(proto))
        return proto;
    o = JS_NewObjectProtoClass(ctx, proto, ffi_bound_class);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(o))
        return o;
    b = calloc(1, sizeof *b);
    if (!b) {
        JS_FreeValue(ctx, o);
        return JS_ThrowOutOfMemory(ctx);
    }
    b->sig = *sig;
    memset(sig, 0, sizeof *sig);
    b->addr = addr;
    JS_SetOpaque(o, b);
    return o;
}

static JSValue ffi_bound_fn(JSContext* ctx, FSig* sig, uintptr_t addr, JSValueConst lib, const char* name)
{
    JSValue holder = ffi_bound_new(ctx, sig, addr), data[2], f;
    int nargs;
    if (JS_IsException(holder))
        return holder;
    nargs = ((FBound*)JS_GetOpaque(holder, ffi_bound_class))->sig.nargs;
    data[0] = holder;
    data[1] = lib;
    f = JS_NewCFunctionData(ctx, ffi_bound_call, nargs, 0, 2, (JSValueConst*)data);
    JS_FreeValue(ctx, holder);
    if (!JS_IsException(f) && def_cstr(ctx, f, "name", name, JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, f);
        return JS_EXCEPTION;
    }
    return f;
}

// ---- Library ----

static void ffi_lib_dispose(void* native)
{
    FLib* l = native;
    if (!l)
        return;
    if (l->handle && !l->is_process)
        dlclose(l->handle);
    if (l->owner)
        l->owner->poisoned = 1;
    fo_unref(l->owner);
    JS_FreeValueRT(l->rt, l->symbols);
    free(l);
}

static JSValue ffi_lib_closing(JSContext* ctx, void* native)
{
    FLib* l = native;
    if (l->owner)
        l->owner->poisoned = 1;
    JS_FreeValue(ctx, l->symbols);
    l->symbols = JS_UNDEFINED;
    return JS_UNDEFINED;
}

static void ffi_lib_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    FLib* l = dyn_res_peek(val, ffi_lib_class);
    if (l)
        JS_MarkValue(rt, l->symbols, mark_func);
}

static const JSClassDef ffi_lib_def = { "Library", .finalizer = dyn_res_finalizer, .gc_mark = ffi_lib_gc_mark };

static JSValue ffi_lib_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "dyna:ffi: a Library comes from Library.open()");
}

// The file's SHA-256 against the pinned lowercase hex; the file is read whole (at most 512 MiB).
static int ffi_verify_sha256(JSContext* ctx, const char* path, const char* want)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t dig[32], *buf;
    char got[65];
    struct stat st;
    int fd, i;
    size_t n = 0;
    unsigned diff = 0;
    if (strlen(want) != 64) {
        JS_ThrowTypeError(ctx, "dyna:ffi: sha256 must be 64 lowercase hex digits");
        return -1;
    }
    for (i = 0; i < 64; i++) {
        if (!((want[i] >= '0' && want[i] <= '9') || (want[i] >= 'a' && want[i] <= 'f'))) {
            JS_ThrowTypeError(ctx, "dyna:ffi: sha256 must be 64 lowercase hex digits");
            return -1;
        }
    }
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > ((off_t)512 << 20)) {
        if (fd >= 0)
            close(fd);
        ffi_throw_error(ctx, "dyna:ffi: cannot read the library to verify its sha256");
        return -1;
    }
    buf = malloc((size_t)st.st_size + 1);
    if (!buf) {
        close(fd);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    while (n < (size_t)st.st_size) {
        ssize_t r = read(fd, buf + n, (size_t)st.st_size - n);
        if (r <= 0)
            break;
        n += (size_t)r;
    }
    close(fd);
    if (n != (size_t)st.st_size) {
        free(buf);
        ffi_throw_error(ctx, "dyna:ffi: cannot read the library to verify its sha256");
        return -1;
    }
    dyn_sha256(buf, n, dig);
    free(buf);
    for (i = 0; i < 32; i++) {
        got[2 * i] = hex[dig[i] >> 4];
        got[2 * i + 1] = hex[dig[i] & 15];
    }
    got[64] = 0;
    for (i = 0; i < 64; i++)
        diff |= (unsigned)(got[i] ^ want[i]);
    if (diff) {
        ffi_throw_error(ctx, "dyna:ffi: the library's sha256 does not match the pinned value");
        return -1;
    }
    return 0;
}

static int ffi_lib_bind(JSContext* ctx, JSValueConst lib_obj, FLib* l, JSValueConst symbols)
{
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0, i;
    JSValue out;
    if (!JS_IsObject(symbols)) {
        JS_ThrowTypeError(ctx, "Library.open: symbols must be an object");
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, symbols, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    if (n > 4096) {
        JS_FreePropertyEnum(ctx, tab, n);
        JS_ThrowRangeError(ctx, "Library.open: at most 4096 symbols");
        return -1;
    }
    out = JS_NewObject(ctx);
    for (i = 0; !JS_IsException(out) && i < n; i++) {
        const char* name = JS_AtomToCString(ctx, tab[i].atom);
        JSValue spec, f = JS_EXCEPTION;
        FSig sig;
        void* addr;
        int ok = 0;
        if (!name) {
            JS_FreeValue(ctx, out);
            JS_FreePropertyEnum(ctx, tab, n);
            return -1;
        }
        spec = JS_GetProperty(ctx, symbols, tab[i].atom);
        if (!JS_IsException(spec) && ffi_sig_parse(ctx, spec, &sig) == 0) {
            addr = dlsym(l->handle, name);
            if (!addr)
                JS_ThrowTypeError(ctx, "Library.open: symbol not found: %.128s", name);
            else if (!(JS_IsException(f = ffi_bound_fn(ctx, &sig, (uintptr_t)addr, lib_obj, name))))
                ok = JS_DefinePropertyValueStr(ctx, out, name, f, JS_PROP_ENUMERABLE) >= 0;
            ffi_sig_free(&sig);
        }
        JS_FreeCString(ctx, name);
        JS_FreeValue(ctx, spec);
        if (!ok) {
            JS_FreeValue(ctx, out);
            out = JS_EXCEPTION;
        }
    }
    JS_FreePropertyEnum(ctx, tab, n);
    if (JS_IsException(out))
        return -1;
    l->symbols = out;
    return 0;
}

static JSValue ffi_lib_open(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "allowSearchPath", "sha256", "lazy" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *path = NULL, *pin = NULL;
    int search = 0, lazy = 0;
    JSValue obj = JS_EXCEPTION, str = JS_UNDEFINED;
    FLib* l = NULL;
    void* h;
    (void)this_val;
    if (ffi_gate_abi(ctx) || argc < 2)
        return argc < 2 ? JS_ThrowTypeError(ctx, "Library.open: (path, symbols) are required") : JS_EXCEPTION;
    if (!JS_IsUndefined(opts)) {
        JSValue a, p, z;
        if (!JS_IsObject(opts) || dyn_opts_strict(ctx, opts, keys, countof(keys)))
            return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "Library.open: options must be an object");
        a = JS_GetPropertyStr(ctx, opts, "allowSearchPath");
        p = ffi_get_next(ctx, opts, "sha256");
        z = ffi_get_next(ctx, opts, "lazy");
        if (JS_IsException(a) || JS_IsException(p) || JS_IsException(z) || (!JS_IsUndefined(a) && !JS_IsBool(a)) || (!JS_IsUndefined(z) && !JS_IsBool(z))
            || (!JS_IsUndefined(p) && !JS_IsString(p))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "Library.open: allowSearchPath and lazy must be booleans and sha256 a string");
            JS_FreeValue(ctx, a);
            JS_FreeValue(ctx, p);
            JS_FreeValue(ctx, z);
            return JS_EXCEPTION;
        }
        search = JS_IsBool(a) && JS_ToBool(ctx, a);
        lazy = JS_IsBool(z) && JS_ToBool(ctx, z);
        {
            int has_pin = JS_IsString(p);
            if (has_pin)
                pin = JS_ToCString(ctx, p);
            JS_FreeValue(ctx, a);
            JS_FreeValue(ctx, p);
            JS_FreeValue(ctx, z);
            if (has_pin && !pin)
                return JS_EXCEPTION;
        }
    }
    if (JS_IsNull(argv[0])) {
        if (ffi_gate_unsafe(ctx))
            goto fail;
    } else {
        size_t n;
        str = JS_IsString(argv[0]) ? JS_DupValue(ctx, argv[0]) : (dyn_value_is_path(argv[0]) ? JS_ToString(ctx, argv[0]) : JS_UNDEFINED);
        if (JS_IsException(str))
            goto fail;
        if (!JS_IsString(str)) {
            JS_ThrowTypeError(ctx, "Library.open: path must be a string, a Path or null");
            goto fail;
        }
        path = JS_ToCStringLen(ctx, &n, str);
        if (!path)
            goto fail;
        if (n == 0 || strlen(path) != n) {
            JS_ThrowTypeError(ctx, "Library.open: path is empty or has a NUL");
            goto fail;
        }
        if (path[0] != '/' && !search) {
            JS_ThrowTypeError(ctx, "Library.open: path must be absolute unless allowSearchPath is true");
            goto fail;
        }
        if (pin && path[0] != '/') {
            JS_ThrowTypeError(ctx, "Library.open: sha256 needs an absolute path");
            goto fail;
        }
        if (pin && ffi_verify_sha256(ctx, path, pin))
            goto fail;
    }
    h = dlopen(path, (lazy ? RTLD_LAZY : RTLD_NOW) | RTLD_LOCAL);
    if (!h) {
        const char* e = dlerror();
        ffi_throw_error(ctx, "dyna:ffi: cannot open the library: %.400s", e ? e : "unknown error");
        goto fail;
    }
    l = calloc(1, sizeof *l);
    if (!l) {
        if (path)
            dlclose(h);
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    l->handle = h;
    l->rt = JS_GetRuntime(ctx);
    l->is_process = path == NULL;
    l->symbols = JS_UNDEFINED;
    l->owner = fo_new();
    if (!l->owner) {
        free(l);
        if (path)
            dlclose(h);
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    obj = dyn_res_wrap(ctx, JS_UNDEFINED, ffi_lib_class, l, ffi_lib_dispose);
    l = NULL;
    if (JS_IsException(obj))
        goto fail;
    {
        DynResource* res = JS_GetOpaque(obj, ffi_lib_class);
        res->closing = ffi_lib_closing;
        if (ffi_lib_bind(ctx, obj, res->native, argv[1])) {
            JS_FreeValue(ctx, obj);
            obj = JS_EXCEPTION;
        }
    }
fail:
    if (path)
        JS_FreeCString(ctx, path);
    if (pin)
        JS_FreeCString(ctx, pin);
    JS_FreeValue(ctx, str);
    return obj;
}

static JSValue ffi_lib_symbols(JSContext* ctx, JSValueConst this_val)
{
    FLib* l = dyn_res_native(ctx, this_val, ffi_lib_class);
    return l ? JS_DupValue(ctx, l->symbols) : JS_EXCEPTION;
}

static JSValue ffi_lib_symbol(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FLib* l = dyn_res_native(ctx, this_val, ffi_lib_class);
    const char* name;
    void* a;
    if (!l)
        return JS_EXCEPTION;
    name = dyn_arg_cstr_nonul(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "Library.symbol", "name");
    if (!name)
        return JS_EXCEPTION;
    a = dlsym(l->handle, name);
    JS_FreeCString(ctx, name);
    return a ? ffi_ptr_make(ctx, (uintptr_t)a, 0, 0, l->owner) : JS_NULL;
}

// global(name, type): data[0] holds an FBound whose ret is the value type, data[1] the Library.
static JSValue ffi_global_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    FBound* b = JS_GetOpaque(data[0], ffi_bound_class);
    DynResource* res = JS_GetOpaque(data[1], ffi_lib_class);
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (!b || !res || res->closed)
        return ffi_throw_closed(ctx, "the library");
    return ffi_get(ctx, b->sig.ret, (const uint8_t*)b->addr);
}

static JSValue ffi_global_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    FBound* b = JS_GetOpaque(data[0], ffi_bound_class);
    DynResource* res = JS_GetOpaque(data[1], ffi_lib_class);
    uint8_t tmp[16];
    size_t n;
    (void)this_val;
    (void)magic;
    if (!b || !res || res->closed)
        return ffi_throw_closed(ctx, "the library");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "global.set: value is required");
    n = ty_size(b->sig.ret);
    if (b->sig.ret.t == FT_AGG) {
        uint8_t* big = malloc(n ? n : 1);
        int rc;
        if (!big)
            return JS_ThrowOutOfMemory(ctx);
        rc = ffi_put(ctx, b->sig.ret, argv[0], big, "value");
        if (!rc)
            memcpy((void*)b->addr, big, n);
        free(big);
        return rc ? JS_EXCEPTION : JS_UNDEFINED;
    }
    if (ffi_put(ctx, b->sig.ret, argv[0], tmp, "value"))
        return JS_EXCEPTION;
    memcpy((void*)b->addr, tmp, n);
    return JS_UNDEFINED;
}

static JSValue ffi_lib_global(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FLib* l = dyn_res_native(ctx, this_val, ffi_lib_class);
    const char* name;
    FSig sig;
    void* a;
    JSValue holder, data[2], g, s, o;
    if (!l)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Library.global: (name, type) are required");
    memset(&sig, 0, sizeof sig);
    if (ffi_ty_parse(ctx, argv[1], &sig.ret, 0, "type"))
        return JS_EXCEPTION;
    if (sig.ret.t == FT_CSTRING) {
        sig.ret.t = FT_PTR;
    }
    name = dyn_arg_cstr_nonul(ctx, argv[0], "Library.global", "name");
    if (!name)
        return JS_EXCEPTION;
    a = dlsym(l->handle, name);
    JS_FreeCString(ctx, name);
    if (!a)
        return JS_ThrowTypeError(ctx, "Library.global: symbol not found");
    if (sig.ret.t == FT_AGG)
        fl_ref(sig.ret.lay);
    holder = ffi_bound_new(ctx, &sig, (uintptr_t)a);
    if (JS_IsException(holder)) {
        ffi_sig_free(&sig);
        return holder;
    }
    data[0] = holder;
    data[1] = this_val;
    g = JS_NewCFunctionData(ctx, ffi_global_get, 0, 0, 2, (JSValueConst*)data);
    s = JS_NewCFunctionData(ctx, ffi_global_set, 1, 0, 2, (JSValueConst*)data);
    JS_FreeValue(ctx, holder);
    o = JS_NewObject(ctx);
    if (JS_IsException(g) || JS_IsException(s) || JS_IsException(o)) {
        JS_FreeValue(ctx, g);
        JS_FreeValue(ctx, s);
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    // a failed define has already freed the value it was given
    if (JS_DefinePropertyValueStr(ctx, o, "get", g, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, s);
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "set", s, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static const JSCFunctionListEntry ffi_lib_proto[] = {
    JS_CGETSET_DEF("symbols", ffi_lib_symbols, NULL),
    JS_CFUNC_DEF("symbol", 1, ffi_lib_symbol),
    JS_CFUNC_DEF("global", 2, ffi_lib_global),
};

static const JSCFunctionListEntry ffi_lib_static[] = {
    JS_CFUNC_DEF("open", 2, ffi_lib_open),
};

// ---- callbacks ----

#define FFI_NCB 32

typedef struct {
    FSig sig;
    JSContext* ctx;
    JSRuntime* rt;
    JSValue fn, on_error;
    pthread_t thread;
    int fam, idx, active;
    FOwner* owner;
} FCb;

static FCb* ffi_cb_slots[3][FFI_NCB];
static pthread_mutex_t ffi_cb_mu = PTHREAD_MUTEX_INITIALIZER;

static void ffi_cb_zero(uint64_t* ri, double* rd, float* rf)
{
    *ri = 0;
    *rd = 0;
    *rf = 0;
}

static JSValue ffi_cb_arg(JSContext* ctx, FType t, uint64_t reg, double d)
{
    switch ((int)t) {
    case FT_BOOL:
        return JS_NewBool(ctx, (reg & 0xff) != 0);
    case FT_I8:
        return JS_NewInt32(ctx, (int8_t)reg);
    case FT_U8:
        return JS_NewInt32(ctx, (uint8_t)reg);
    case FT_I16:
        return JS_NewInt32(ctx, (int16_t)reg);
    case FT_U16:
        return JS_NewInt32(ctx, (uint16_t)reg);
    case FT_I32:
        return JS_NewInt32(ctx, (int32_t)reg);
    case FT_U32:
        return JS_NewUint32(ctx, (uint32_t)reg);
    case FT_I64:
    case FT_ISIZE:
        return JS_NewBigInt64(ctx, (int64_t)reg);
    case FT_U64:
    case FT_USIZE:
        return JS_NewBigUint64(ctx, reg);
    case FT_F64:
        return JS_NewFloat64(ctx, d);
    case FT_F32: {
        union {
            double d;
            uint64_t u;
        } w = { d };
        float f;
        uint32_t lo = (uint32_t)w.u;
        memcpy(&f, &lo, 4);
        return JS_NewFloat64(ctx, (double)f);
    }
    case FT_CSTRING:
        return ffi_cstring_value(ctx, (const char*)(uintptr_t)reg);
    default:
        return ffi_ptr_make(ctx, (uintptr_t)reg, 0, 0, NULL);
    }
}

// Runs a JS callback for a C caller on its own thread; another thread, a closed callback or an error gives zero.
static void ffi_cb_run(int fam, int idx, const uint64_t* ri_in, const double* rd_in, uint64_t* ri, double* rd, float* rf)
{
    FCb* cb;
    JSContext* ctx;
    JSValue av[FFI_MAX_INT_ARGS + FFI_MAX_FP_ARGS], res;
    int k, ni = 0, nd = 0, made = 0;
    ffi_cb_zero(ri, rd, rf);
    cb = ffi_cb_slots[fam][idx];
    if (!cb || !cb->active || !pthread_equal(pthread_self(), cb->thread))
        return;
    ctx = cb->ctx;
    if (JS_HasUncatchableException(ctx))
        return;
    for (k = 0; k < cb->sig.nargs; k++) {
        FType t = cb->sig.args[k].t;
        if (t == FT_F32 || t == FT_F64)
            av[k] = ffi_cb_arg(ctx, t, 0, rd_in[nd++]);
        else
            av[k] = ffi_cb_arg(ctx, t, ri_in[ni++], 0);
        made++;
        if (JS_IsException(av[k]))
            goto done;
    }
    res = JS_Call(ctx, cb->fn, JS_UNDEFINED, cb->sig.nargs, (JSValueConst*)av);
    if (JS_IsException(res)) {
        if (!JS_HasUncatchableException(ctx)) {
            JSValue exc = JS_GetException(ctx);
            if (JS_IsFunction(ctx, cb->on_error))
                JS_FreeValue(ctx, JS_Call(ctx, cb->on_error, JS_UNDEFINED, 1, (JSValueConst*)&exc));
            JS_FreeValue(ctx, exc);
            if (JS_HasException(ctx) && !JS_HasUncatchableException(ctx))
                dyn_exc_drop(ctx);
        }
        goto done;
    }
    {
        FType rt = cb->sig.ret.t;
        uint64_t u = 0;
        double d;
        if (rt == FT_VOID) {
        } else if (rt == FT_F64 || rt == FT_F32) {
            if (JS_IsNumber(res) && JS_ToFloat64(ctx, &d, res) == 0) {
                if (rt == FT_F64)
                    *rd = d;
                else
                    *rf = (float)d;
            }
        } else if (rt == FT_PTR || rt == FT_MUTPTR) {
            uintptr_t a;
            FOwner* o;
            if (ffi_ptr_arg(ctx, res, 1, 0, &a, &o, "return value") == 0)
                *ri = (uint64_t)a;
        } else if (rt != FT_CSTRING && ffi_reg_int(ctx, rt, res, &u, "return value") == 0)
            *ri = u;
        if (JS_HasException(ctx) && !JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
    }
    JS_FreeValue(ctx, res);
done:
    while (made--)
        JS_FreeValue(ctx, av[made]);
}

#define FFI_N(X) \
    X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) \
    X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31)

#define FFI_TR_ARGS uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, \
    double d0, double d1, double d2, double d3, double d4, double d5, double d6, double d7
#define FFI_TR_BODY(fam, n) \
    const uint64_t i[6] = { a0, a1, a2, a3, a4, a5 }; \
    const double d[8] = { d0, d1, d2, d3, d4, d5, d6, d7 }; \
    uint64_t ri; \
    double rd; \
    float rf; \
    ffi_cb_run(fam, n, i, d, &ri, &rd, &rf);

#define FFI_TR_I(n) static uint64_t ffi_tri_##n(FFI_TR_ARGS) { FFI_TR_BODY(0, n) return ri; }
#define FFI_TR_D(n) static double ffi_trd_##n(FFI_TR_ARGS) { FFI_TR_BODY(1, n) return rd; }
#define FFI_TR_F(n) static float ffi_trf_##n(FFI_TR_ARGS) { FFI_TR_BODY(2, n) return rf; }
FFI_N(FFI_TR_I)
FFI_N(FFI_TR_D)
FFI_N(FFI_TR_F)

#define FFI_P_I(n) (void*)ffi_tri_##n,
#define FFI_P_D(n) (void*)ffi_trd_##n,
#define FFI_P_F(n) (void*)ffi_trf_##n,
static void* const ffi_tr_tab[3][FFI_NCB] = { { FFI_N(FFI_P_I) }, { FFI_N(FFI_P_D) }, { FFI_N(FFI_P_F) } };

static void ffi_cb_dispose(void* native)
{
    FCb* cb = native;
    if (!cb)
        return;
    pthread_mutex_lock(&ffi_cb_mu);
    if (ffi_cb_slots[cb->fam][cb->idx] == cb)
        ffi_cb_slots[cb->fam][cb->idx] = NULL;
    cb->active = 0;
    pthread_mutex_unlock(&ffi_cb_mu);
    cb->owner->poisoned = 1;
    fo_unref(cb->owner);
    JS_FreeValueRT(cb->rt, cb->fn);
    JS_FreeValueRT(cb->rt, cb->on_error);
    ffi_sig_free(&cb->sig);
    free(cb);
}

static void ffi_cb_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    FCb* cb = dyn_res_peek(val, ffi_cb_class);
    if (cb) {
        JS_MarkValue(rt, cb->fn, mark_func);
        JS_MarkValue(rt, cb->on_error, mark_func);
    }
}

static const JSClassDef ffi_cb_def = { "Callback", .finalizer = dyn_res_finalizer, .gc_mark = ffi_cb_gc_mark };

static JSValue ffi_cb_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "args", "returns", "threadsafe", "onError" };
    JSValueConst spec = argc > 0 ? argv[0] : JS_UNDEFINED;
    FCb* cb;
    JSValue ts, oe, sub, args_spec, ret_spec;
    FSig sig;
    int fam, idx;
    if (ffi_gate_abi(ctx))
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsObject(spec) || !JS_IsFunction(ctx, argv[1]) || dyn_opts_strict(ctx, spec, keys, countof(keys)))
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "Callback: (spec, fn) are required and fn must be a function");
    ts = JS_GetPropertyStr(ctx, spec, "threadsafe");
    oe = ffi_get_next(ctx, spec, "onError");
    if (JS_IsException(ts) || JS_IsException(oe)) {
        JS_FreeValue(ctx, ts);
        JS_FreeValue(ctx, oe);
        return JS_EXCEPTION;
    }
    if (JS_IsBool(ts) && JS_ToBool(ctx, ts)) {
        JS_FreeValue(ctx, ts);
        JS_FreeValue(ctx, oe);
        return JS_ThrowTypeError(ctx, "Callback: threadsafe callbacks are not supported; a callback runs only on the thread that made it");
    }
    if (!JS_IsUndefined(oe) && !JS_IsFunction(ctx, oe)) {
        JS_FreeValue(ctx, ts);
        JS_FreeValue(ctx, oe);
        return JS_ThrowTypeError(ctx, "Callback: onError must be a function");
    }
    JS_FreeValue(ctx, ts);
    sub = JS_NewObject(ctx);
    args_spec = JS_GetPropertyStr(ctx, spec, "args");
    ret_spec = ffi_get_next(ctx, spec, "returns");
    if (JS_IsException(sub) || JS_IsException(args_spec) || JS_IsException(ret_spec)) {
        JS_FreeValue(ctx, sub);
        JS_FreeValue(ctx, args_spec);
        JS_FreeValue(ctx, ret_spec);
        JS_FreeValue(ctx, oe);
        return JS_EXCEPTION;
    }
    if (JS_SetPropertyStr(ctx, sub, "args", args_spec) < 0) {
        JS_FreeValue(ctx, sub);
        JS_FreeValue(ctx, ret_spec);
        JS_FreeValue(ctx, oe);
        return JS_EXCEPTION;
    }
    if (JS_SetPropertyStr(ctx, sub, "returns", ret_spec) < 0 || ffi_sig_parse(ctx, sub, &sig)) {
        JS_FreeValue(ctx, sub);
        JS_FreeValue(ctx, oe);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, sub);
    for (idx = 0; idx < sig.nargs; idx++) {
        if (sig.args[idx].t == FT_VOID) {
            JS_ThrowTypeError(ctx, "Callback: void is not an argument type");
            ffi_sig_free(&sig);
            JS_FreeValue(ctx, oe);
            return JS_EXCEPTION;
        }
    }
    fam = sig.ret.t == FT_F64 ? 1 : sig.ret.t == FT_F32 ? 2 : 0;
    cb = calloc(1, sizeof *cb);
    if (cb)
        cb->owner = fo_new();
    if (!cb || !cb->owner) {
        free(cb);
        ffi_sig_free(&sig);
        JS_FreeValue(ctx, oe);
        return JS_ThrowOutOfMemory(ctx);
    }
    cb->sig = sig;
    cb->ctx = ctx;
    cb->rt = JS_GetRuntime(ctx);
    cb->fn = JS_DupValue(ctx, argv[1]);
    cb->on_error = oe;
    cb->thread = pthread_self();
    cb->fam = fam;
    pthread_mutex_lock(&ffi_cb_mu);
    for (idx = 0; idx < FFI_NCB && ffi_cb_slots[fam][idx]; idx++) { }
    if (idx < FFI_NCB) {
        cb->idx = idx;
        cb->active = 1;
        ffi_cb_slots[fam][idx] = cb;
    }
    pthread_mutex_unlock(&ffi_cb_mu);
    if (idx == FFI_NCB) {
        JS_ThrowRangeError(ctx, "Callback: no free trampoline (at most %d per return kind)", FFI_NCB);
        cb->active = 0;
        cb->idx = 0;
        cb->fam = 0;
        fo_unref(cb->owner);
        JS_FreeValue(ctx, cb->fn);
        JS_FreeValue(ctx, cb->on_error);
        ffi_sig_free(&cb->sig);
        free(cb);
        return JS_EXCEPTION;
    }
    return dyn_res_wrap(ctx, new_target, ffi_cb_class, cb, ffi_cb_dispose);
}

static JSValue ffi_cb_pointer(JSContext* ctx, JSValueConst this_val)
{
    FCb* cb = dyn_res_native(ctx, this_val, ffi_cb_class);
    return cb ? ffi_ptr_make(ctx, (uintptr_t)ffi_tr_tab[cb->fam][cb->idx], 0, 0, cb->owner) : JS_EXCEPTION;
}

static const JSCFunctionListEntry ffi_cb_proto[] = {
    JS_CGETSET_DEF("pointer", ffi_cb_pointer, NULL),
};

// ---- unsafe ----

static JSValue ffi_unsafe_from_address(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint64_t a;
    (void)this_val;
    if (ffi_gate_unsafe(ctx))
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsBigInt(ctx, argv[0]) || ffi_big(ctx, argv[0], 0, &a, "address"))
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "pointerFromAddress: address must be a bigint");
    return ffi_ptr_make(ctx, (uintptr_t)a, 0, 0, NULL);
}

static JSValue ffi_unsafe_pointer_of(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FMem m;
    size_t off;
    (void)this_val;
    if (ffi_gate_unsafe(ctx))
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "pointerOf: buffer is required");
    if (ffi_off_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &off) || ffi_mem(ctx, argv[0], 0, 1, off, 0, "buffer", &m))
        return JS_EXCEPTION;
    return ffi_ptr_make(ctx, (uintptr_t)m.base, m.avail == SIZE_MAX ? 0 : m.avail, m.avail != SIZE_MAX, NULL);
}

static JSValue ffi_unsafe_bind(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FSig sig;
    FPtr* p;
    JSValue f;
    (void)this_val;
    if (ffi_gate_unsafe(ctx) || ffi_gate_abi(ctx))
        return JS_EXCEPTION;
    if (argc < 2 || !(p = ffi_ptr_of(ctx, argv[0])))
        return argc < 2 ? JS_ThrowTypeError(ctx, "bindFunction: (pointer, spec) are required") : JS_EXCEPTION;
    if (p->addr == 0 || fptr_poisoned(p))
        return JS_ThrowTypeError(ctx, "bindFunction: the pointer is NULL or its owner is closed");
    if (ffi_sig_parse(ctx, argv[1], &sig))
        return JS_EXCEPTION;
    f = ffi_bound_fn(ctx, &sig, p->addr, JS_UNDEFINED, "bound");
    ffi_sig_free(&sig);
    return f;
}
