#include "dyna-nat.h"
#include "dyna-arg.h"
#include "dyna-class.h"
#include "vm-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_VM)

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <sys/resource.h>
#include "core/dyn-hash.h"
#include "core/dyn-pqk.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

size_t js_def_malloc_usable_size__ext(const void* ptr);

// One interpreter poll stands for this many VM events; maxOps counts polls, so it is deterministic and coarse.
#define VM_TICK 10000
#define VM_MIB ((size_t)1 << 20)
#define VM_CONSOLE_MAX (16 * VM_MIB)
#define VM_IMAGE_MAGIC "DYVM"
#define VM_IMAGE_VERSION 1
#define VM_IMAGE_HEAD 14
#define VM_SIG_CONTEXT "dyna:vm bytecode v1"
#define VM_FLAG_MODULE 1
#define VM_FLAG_SIGNED 2

static JSClassID vm_error_class_id, vm_realm_class_id, vm_script_class_id;

static const char* const vm_codes[] = {
    "VM_TIMEOUT", "VM_OP_LIMIT", "VM_MEMORY_LIMIT", "VM_STACK_OVERFLOW", "VM_BRIDGE_LIMIT", "VM_HOST_CALL_LIMIT",
    "VM_SYNTAX", "VM_GUEST_ERROR", "VM_MODULE_DENIED", "VM_CLOSED", "VM_BYTECODE_INVALID", "VM_BYTECODE_SIGNATURE",
    "VM_SANDBOX_UNSUPPORTED", "VM_SANDBOX_FAILED",
};

// Defines a string property; a failed string allocation is an error, never a stored exception tag.
static int def_cstr(JSContext* ctx, JSValueConst o, const char* key, const char* s, int flags)
{
    JSValue v = JS_NewString(ctx, s);
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, key, v, flags) < 0 ? -1 : 0;
}

JSValue vm_throw(JSContext* ctx, const char* code, const char* msg)
{
    JSValue err = JS_NewError(ctx), proto;
    if (JS_IsException(err))
        return err;
    proto = JS_GetClassProto(ctx, vm_error_class_id);
    if (JS_IsException(proto) || !JS_IsObject(proto) || JS_SetPrototype(ctx, err, proto) < 0
        || def_cstr(ctx, err, "message", msg, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0
        || def_cstr(ctx, err, "code", code, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, proto);
    return JS_Throw(ctx, err);
}

static JSValue vm_error_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    const char* code = NULL;
    const char* msg = NULL;
    JSValue err = JS_EXCEPTION, proto;
    size_t i;
    if (argc < 1 || dyn_arg_str(ctx, argv[0], "VMError", "code", &code, NULL))
        return argc < 1 ? JS_ThrowTypeError(ctx, "VMError: code must be a string") : JS_EXCEPTION;
    for (i = 0; i < countof(vm_codes) && strcmp(code, vm_codes[i]) != 0; i++) { }
    if (i == countof(vm_codes)) {
        JS_FreeCString(ctx, code);
        return JS_ThrowRangeError(ctx, "VMError: unknown code");
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && dyn_arg_str(ctx, argv[1], "VMError", "message", &msg, NULL)) {
        JS_FreeCString(ctx, code);
        return JS_EXCEPTION;
    }
    err = JS_NewError(ctx);
    proto = JS_IsObject(new_target) ? JS_GetPropertyStr(ctx, new_target, "prototype") : JS_UNDEFINED;
    if (JS_IsException(err) || JS_IsException(proto) || (JS_IsObject(proto) && JS_SetPrototype(ctx, err, proto) < 0)
        || def_cstr(ctx, err, "message", msg ? msg : "", JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0
        || def_cstr(ctx, err, "code", code, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, err);
        err = JS_EXCEPTION;
    }
    JS_FreeValue(ctx, proto);
    JS_FreeCString(ctx, code);
    if (msg)
        JS_FreeCString(ctx, msg);
    return err;
}

// Guest allocator: counts every byte and refuses the request that would pass the cap, so the guest sees a plain OOM.
typedef struct {
    size_t used, peak, limit;
    int oom;
} VmMem;

static void vm_mem_add(VmMem* m, size_t n)
{
    m->used += n;
    if (m->used > m->peak)
        m->peak = m->used;
}

static void* vm_malloc(JSMallocState* s, size_t n)
{
    VmMem* m = s->opaque;
    void* p;
    size_t u;
    if (n == 0)
        n = 1;
    if (m->limit && (n > m->limit || m->used > m->limit - n)) {
        m->oom = 1;
        return NULL;
    }
    p = malloc(n);
    if (!p)
        return NULL;
    u = js_def_malloc_usable_size__ext(p);
    vm_mem_add(m, u);
    s->malloc_count++;
    s->malloc_size += u;
    return p;
}

static void vm_free(JSMallocState* s, void* p)
{
    VmMem* m = s->opaque;
    size_t u;
    if (!p)
        return;
    u = js_def_malloc_usable_size__ext(p);
    m->used -= u;
    s->malloc_count--;
    s->malloc_size -= u;
    free(p);
}

static void* vm_realloc(JSMallocState* s, void* p, size_t n)
{
    VmMem* m = s->opaque;
    size_t old, nu;
    void* q;
    if (!p)
        return n ? vm_malloc(s, n) : NULL;
    if (n == 0) {
        vm_free(s, p);
        return NULL;
    }
    old = js_def_malloc_usable_size__ext(p);
    if (m->limit && n > old && (n > m->limit || m->used - old > m->limit - n)) {
        m->oom = 1;
        return NULL;
    }
    q = realloc(p, n);
    if (!q)
        return NULL;
    nu = js_def_malloc_usable_size__ext(q);
    m->used -= old;
    vm_mem_add(m, nu);
    s->malloc_size += nu;
    s->malloc_size -= old;
    return q;
}

typedef struct {
    JSRuntime* rt;
    JSContext* ctx;
    JSRuntime* host_rt;
    JSContext* host;
    VmMem mem;
    size_t base, limit_cfg, stack_cfg, max_bridge;
    uint64_t cfg_ops, max_ops, ops;
    int64_t timeout_ms, deadline_ns;
    _Atomic int stop;
    int busy, mod_mode, shared_mem, denied, compile_fail;
    uint32_t so_base;
    double clock_ms;
    int console_mode;
    JSValue on_console;
    // Exposed host functions: fns[i] is called by the guest global names[i]; both die with the realm.
    JSValue* fns;
    char** names;
    size_t nfn;
    uint64_t cfg_host_calls, max_host_calls, host_calls;
    // Module policy: a copied name->source map or a host resolver function; imports are denied otherwise.
    JSValue mod_fn;
    char **mod_names, **mod_srcs;
    size_t* mod_lens;
    size_t nmod;
    char* referrer;
} VmRealm;

enum { VM_STOP_NONE, VM_STOP_TIMEOUT, VM_STOP_OPS, VM_STOP_HOSTCALLS, VM_STOP_HOST, VM_STOP_ABORT };
enum { VM_MOD_NONE, VM_MOD_MAP, VM_MOD_FN };
#define VM_MAX_EXPOSED 4096
enum { VM_CON_STDIO, VM_CON_SILENT, VM_CON_FN };

static int64_t vm_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int vm_interrupt(JSRuntime* rt, void* opaque)
{
    VmRealm* r = opaque;
    (void)rt;
    if (r->stop)
        return 1;
    r->ops++;
    if (r->max_ops && r->ops > r->max_ops) {
        r->stop = VM_STOP_OPS;
        return 1;
    }
    if (r->deadline_ns && vm_now_ns() > r->deadline_ns) {
        r->stop = VM_STOP_TIMEOUT;
        return 1;
    }
    return 0;
}

static void vm_arm(VmRealm* r, int64_t timeout_ms, uint64_t max_ops)
{
    r->stop = VM_STOP_NONE;
    r->ops = 0;
    r->max_ops = max_ops;
    r->deadline_ns = timeout_ms > 0 ? vm_now_ns() + timeout_ms * 1000000 : 0;
    r->mem.oom = 0;
    r->host_calls = 0;
    r->denied = 0;
    r->compile_fail = 0;
    r->so_base = JS_GetStackOverflows(JS_GetRuntime(r->ctx));
    r->max_host_calls = r->cfg_host_calls;
}

static JSValue vm_console(JSContext* gctx, JSValueConst this_val, int argc, JSValueConst* argv, int level)
{
    static const char* const names[] = { "log", "info", "debug", "warn", "error" };
    VmRealm* r = JS_GetRuntimeOpaque(JS_GetRuntime(gctx));
    size_t cap = 256, len = 0;
    char* buf;
    int i;
    (void)this_val;
    if (r->console_mode == VM_CON_SILENT || r->stop)
        return JS_UNDEFINED;
    buf = malloc(cap);
    if (!buf)
        return JS_ThrowOutOfMemory(gctx);
    for (i = 0; i < argc; i++) {
        size_t n;
        const char* s = JS_ToCStringLen(gctx, &n, argv[i]);
        char* nb;
        if (!s) {
            free(buf);
            return JS_EXCEPTION;
        }
        if (n > VM_CONSOLE_MAX || len > VM_CONSOLE_MAX - n) {
            JS_FreeCString(gctx, s);
            free(buf);
            return JS_ThrowRangeError(gctx, "console output is larger than 16 MiB");
        }
        if (len + n + 2 > cap) {
            cap = (len + n + 2) * 2;
            nb = realloc(buf, cap);
            if (!nb) {
                JS_FreeCString(gctx, s);
                free(buf);
                return JS_ThrowOutOfMemory(gctx);
            }
            buf = nb;
        }
        if (i)
            buf[len++] = ' ';
        memcpy(buf + len, s, n);
        len += n;
        JS_FreeCString(gctx, s);
    }
    if (r->console_mode == VM_CON_STDIO) {
        FILE* f = level >= 3 ? stderr : stdout;
        fwrite(buf, 1, len, f);
        fputc('\n', f);
    } else {
        JSContext* host = r->host;
        JSValue args[2], res;
        args[0] = JS_NewString(host, names[level]);
        args[1] = JS_NewStringLen(host, buf, len);
        res = JS_Call(host, r->on_console, JS_UNDEFINED, 2, (JSValueConst*)args);
        JS_FreeValue(host, args[0]);
        JS_FreeValue(host, args[1]);
        if (JS_IsException(res) && JS_HasUncatchableException(host))
            r->stop = VM_STOP_HOST;
        else if (JS_IsException(res))
            dyn_exc_drop(host);
        else
            JS_FreeValue(host, res);
    }
    free(buf);
    return JS_UNDEFINED;
}

static void vm_realm_dispose(void* native)
{
    VmRealm* r = native;
    if (!r)
        return;
    if (r->console_mode == VM_CON_FN)
        JS_FreeValueRT(r->host_rt, r->on_console);
    for (size_t i = 0; i < r->nfn; i++) {
        JS_FreeValueRT(r->host_rt, r->fns[i]);
        free(r->names[i]);
    }
    free(r->fns);
    free(r->names);
    for (size_t i = 0; i < r->nmod; i++) {
        free(r->mod_names[i]);
        free(r->mod_srcs[i]);
    }
    free(r->mod_names);
    free(r->mod_srcs);
    free(r->mod_lens);
    free(r->referrer);
    if (r->mod_mode == VM_MOD_FN)
        JS_FreeValueRT(r->host_rt, r->mod_fn);
    JS_FreeContext(r->ctx);
    JS_FreeRuntime(r->rt);
    free(r);
}

static void vm_realm_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    VmRealm* r = dyn_res_peek(val, vm_realm_class_id);
    if (r && r->console_mode == VM_CON_FN)
        JS_MarkValue(rt, r->on_console, mark_func);
    if (r)
        for (size_t i = 0; i < r->nfn; i++)
            JS_MarkValue(rt, r->fns[i], mark_func);
    if (r && r->mod_mode == VM_MOD_FN)
        JS_MarkValue(rt, r->mod_fn, mark_func);
}

// Structured clone through the serialized form: no object ever crosses; the byte count is bounded by maxBridgeBytes.
static JSValue vm_clone(JSContext* from, JSContext* to, JSContext* host, JSValueConst v, size_t max)
{
    size_t n;
    uint8_t* buf = JS_WriteObject(from, &n, v, JS_WRITE_OBJ_REFERENCE);
    JSValue out;
    if (!buf)
        return JS_EXCEPTION;
    if (n > max) {
        js_free(from, buf);
        return vm_throw(host, "VM_BRIDGE_LIMIT", "value is larger than maxBridgeBytes");
    }
    out = JS_ReadObject(to, buf, n, JS_READ_OBJ_REFERENCE);
    js_free(from, buf);
    return out;
}

// Reads the next option only while no exception is pending, so a getter's throw or interrupt runs no more JS.
static JSValue vm_get_next(JSContext* ctx, JSValueConst obj, const char* key)
{
    JSValue v;

    if (JS_HasException(ctx))
        return JS_UNDEFINED;
    v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsException(v))
        return JS_EXCEPTION;
    return v;
}

static int vm_opt_num(JSContext* ctx, JSValueConst opts, const char* key, double lo, double hi, int zero_ok, double def, double* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    double d;
    *out = def;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        return 0;
    }
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "dyna:vm: %s must be a number", key);
        return -1;
    }
    JS_ToFloat64(ctx, &d, v);
    JS_FreeValue(ctx, v);
    if (d != floor(d) || (!(d >= lo && d <= hi) && !(zero_ok && d == 0))) {
        JS_ThrowRangeError(ctx, "dyna:vm: %s must be between %.0f and %.0f", key, lo, hi);
        return -1;
    }
    *out = d;
    return 0;
}

static const char* const vm_realm_keys[] = {
    "memoryLimitBytes", "maxStackBytes", "timeoutMs", "maxOps", "maxBridgeBytes", "globals", "onConsole",
    "nativeMemoryLimitBytes", "maxRegExpStackBytes", "maxHostCalls", "sharedMemory", "clockResolutionMs", "prototypes", "modules",
};
static const char* const vm_future_keys[] = {
    "maxRegExpStackBytes",
};

// Options that need no per-realm state beyond a flag, parsed before the realm exists so a bad value costs nothing.
typedef struct {
    int shared;
    double clock_ms;
    JSValue modules;
} VmExtra;

static int vm_opt_extra(JSContext* ctx, JSValueConst opts, VmExtra* x)
{
    JSValue v;
    double native;
    x->shared = 0;
    x->clock_ms = 1;
    x->modules = JS_UNDEFINED;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, "sharedMemory");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "Realm: sharedMemory must be a boolean");
        return -1;
    }
    x->shared = JS_IsBool(v) && JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, opts, "prototypes");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !(JS_IsBool(v) && !JS_ToBool(ctx, v))) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "Realm: prototypes can only be false; a realm never has the DynaJS prototype extensions");
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (vm_opt_num(ctx, opts, "nativeMemoryLimitBytes", 0, 4294967296.0, 1, 16.0 * VM_MIB, &native))
        return -1;
    v = JS_GetPropertyStr(ctx, opts, "clockResolutionMs");
    if (JS_IsException(v))
        return -1;
    if (JS_IsString(v)) {
        const char* c = JS_ToCString(ctx, v);
        int ok = c && strcmp(c, "frozen") == 0;
        if (c)
            JS_FreeCString(ctx, c);
        JS_FreeValue(ctx, v);
        if (!ok) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "Realm: clockResolutionMs must be a number or \"frozen\"");
            return -1;
        }
        x->clock_ms = -1;
    } else {
        JS_FreeValue(ctx, v);
        if (vm_opt_num(ctx, opts, "clockResolutionMs", 1, 86400000, 0, 1, &x->clock_ms))
            return -1;
    }
    x->modules = JS_GetPropertyStr(ctx, opts, "modules");
    return JS_IsException(x->modules) ? -1 : 0;
}

static int vm_install_globals(VmRealm* r, JSContext* host, JSValueConst globals)
{
    JSValue copy, g;
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0, i;
    int rc = 0;
    copy = vm_clone(host, r->ctx, host, globals, r->max_bridge);
    if (JS_IsException(copy))
        return -1;
    g = JS_GetGlobalObject(r->ctx);
    if (JS_GetOwnPropertyNames(r->ctx, &tab, &n, copy, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        rc = -1;
        n = 0;
    }
    for (i = 0; i < n; i++) {
        JSValue v = JS_GetProperty(r->ctx, copy, tab[i].atom);
        if (JS_IsException(v) || JS_DefinePropertyValue(r->ctx, g, tab[i].atom, v, JS_PROP_C_W_E) < 0) {
            rc = -1;
            break;
        }
    }
    if (tab)
        JS_FreePropertyEnum(r->ctx, tab, n);
    JS_FreeValue(r->ctx, g);
    JS_FreeValue(r->ctx, copy);
    return rc;
}

static int vm_delete_global(JSContext* ctx, JSValueConst g, const char* name)
{
    JSAtom a = JS_NewAtom(ctx, name);
    int rc;
    if (a == JS_ATOM_NULL)
        return -1;
    rc = JS_DeleteProperty(ctx, g, a, 0);
    JS_FreeAtom(ctx, a);
    return rc;
}

// Guest Date.now() and new Date() are rounded down to a multiple of the resolution, or fixed at the epoch.
// Primordials are captured inside the closure so guest mutations to Math/Reflect/Date.prototype cannot leak raw Date.
static int vm_clock_setup(VmRealm* r)
{
    char code[1024];
    const char* q = r->clock_ms < 0 ? "()=>0" : "t=>fl(t/R)*R";
    JSValue v;
    snprintf(code, sizeof code,
        "(()=>{const D=Date,R=%.0f,fl=Math.floor,dn=D.now,rc=Reflect.construct,rg=Reflect.get,"
        "ra=Reflect.apply,ts=D.prototype.toString,q=%s,now=()=>q(ra(dn,D,[])),"
        "P=new Proxy(D,{construct(t,a,n){return a.length?rc(t,a,n):rc(t,[now()],n)},"
        "apply(){return ra(ts,new D(now()),[])},get(t,k,c){return k==='now'?now:rg(t,k,c)}});"
        "Object.defineProperty(D,'now',{value:now,writable:true,enumerable:false,configurable:true});"
        "Object.defineProperty(D.prototype,'constructor',{value:P,writable:true,configurable:true});"
        "Object.defineProperty(globalThis,'Date',{value:P,writable:true,configurable:true})})()",
        r->clock_ms < 0 ? 1.0 : r->clock_ms, q);
    v = JS_Eval(r->ctx, code, strlen(code), "<vm-clock>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v))
        return -1;
    JS_FreeValue(r->ctx, v);
    return 0;
}

static int vm_guest_setup(VmRealm* r)
{
    static const char* const lv[] = { "log", "info", "debug", "warn", "error" };
    JSValue g = JS_GetGlobalObject(r->ctx), con = JS_NewObject(r->ctx);
    int i, rc = 0;
    if (JS_IsException(con)) {
        JS_FreeValue(r->ctx, g);
        return -1;
    }
    for (i = 0; i < 5 && !rc; i++)
        rc = JS_DefinePropertyValueStr(r->ctx, con, lv[i], JS_NewCFunctionMagic(r->ctx, vm_console, lv[i], 1, JS_CFUNC_generic_magic, i), JS_PROP_C_W_E) < 0;
    if (!rc)
        rc = JS_DefinePropertyValueStr(r->ctx, g, "console", con, JS_PROP_C_W_E) < 0;
    else
        JS_FreeValue(r->ctx, con);
    if (!rc && !r->shared_mem)
        rc = vm_delete_global(r->ctx, g, "SharedArrayBuffer") < 0 || vm_delete_global(r->ctx, g, "Atomics") < 0;
    JS_FreeValue(r->ctx, g);
    if (!rc && r->clock_ms != 1 && r->clock_ms != 0)
        rc = vm_clock_setup(r) < 0;
    return rc ? -1 : 0;
}

static JSValue vm_guest_failure(JSContext* host, VmRealm* r);

static int vm_modules_install(JSContext* ctx, VmRealm* r, JSValueConst mods);

static JSValue vm_realm_make(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv, VmExtra* ex)
{
    VmRealm* r;
    JSMallocFunctions mf = { vm_malloc, vm_free, vm_realloc, js_def_malloc_usable_size__ext };
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    double mem = 64 * VM_MIB, stack = VM_MIB, tmo = 5000, ops = 0, bridge = 16 * VM_MIB, hcalls = 10000;
    JSValue globals = JS_UNDEFINED, onc = JS_UNDEFINED;
    size_t i;
    if (!JS_IsUndefined(opts)) {
        if (!JS_IsObject(opts))
            return JS_ThrowTypeError(ctx, "Realm: options must be an object");
        if (dyn_opts_strict(ctx, opts, vm_realm_keys, countof(vm_realm_keys)))
            return JS_EXCEPTION;
        for (i = 0; i < countof(vm_future_keys); i++) {
            JSValue v = JS_GetPropertyStr(ctx, opts, vm_future_keys[i]);
            int set = !JS_IsUndefined(v);
            JS_FreeValue(ctx, v);
            if (JS_IsException(v))
                return JS_EXCEPTION;
            if (set)
                return JS_ThrowTypeError(ctx, "dyna:vm: option %s is not implemented yet", vm_future_keys[i]);
        }
        if (vm_opt_num(ctx, opts, "memoryLimitBytes", 262144, 4294967296.0, 1, mem, &mem) || vm_opt_num(ctx, opts, "maxStackBytes", 65536, 64 * VM_MIB, 0, stack, &stack)
            || vm_opt_num(ctx, opts, "timeoutMs", 1, 86400000, 1, tmo, &tmo) || vm_opt_num(ctx, opts, "maxOps", 0, 9007199254740991.0, 1, ops, &ops)
            || vm_opt_num(ctx, opts, "maxBridgeBytes", 1024, 256 * VM_MIB, 0, bridge, &bridge)
            || vm_opt_num(ctx, opts, "maxHostCalls", 0, 9007199254740991.0, 1, hcalls, &hcalls) || vm_opt_extra(ctx, opts, ex))
            return JS_EXCEPTION;
        globals = JS_GetPropertyStr(ctx, opts, "globals");
        onc = vm_get_next(ctx, opts, "onConsole");
        if (JS_IsException(globals) || JS_IsException(onc) || (!JS_IsUndefined(globals) && !JS_IsObject(globals))
            || (!JS_IsUndefined(onc) && !JS_IsNull(onc) && !JS_IsFunction(ctx, onc))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "Realm: globals must be an object and onConsole a function or null");
            JS_FreeValue(ctx, globals);
            JS_FreeValue(ctx, onc);
            return JS_EXCEPTION;
        }
    }
    r = calloc(1, sizeof *r);
    if (!r) {
        JS_FreeValue(ctx, globals);
        JS_FreeValue(ctx, onc);
        return JS_ThrowOutOfMemory(ctx);
    }
    r->host_rt = JS_GetRuntime(ctx);
    r->on_console = JS_UNDEFINED;
    r->limit_cfg = (size_t)mem;
    r->stack_cfg = (size_t)stack;
    r->max_bridge = (size_t)bridge;
    r->timeout_ms = (int64_t)tmo;
    r->cfg_ops = (uint64_t)ops;
    r->cfg_host_calls = (uint64_t)hcalls;
    r->shared_mem = ex->shared;
    r->clock_ms = ex->clock_ms;
    r->rt = JS_NewRuntime2(&mf, &r->mem);
    if (!r->rt) {
        free(r);
        JS_FreeValue(ctx, globals);
        JS_FreeValue(ctx, onc);
        return JS_ThrowOutOfMemory(ctx);
    }
    JS_SetRuntimeOpaque(r->rt, r);
    JS_SetMaxStackSize(r->rt, r->stack_cfg);
    JS_SetInterruptHandler(r->rt, vm_interrupt, r);
    r->ctx = JS_NewContextRaw(r->rt);
    if (!r->ctx || JS_AddIntrinsicBaseObjects(r->ctx) || JS_AddIntrinsicDate(r->ctx) || JS_AddIntrinsicEval(r->ctx)
        || JS_AddIntrinsicStringNormalize(r->ctx) || JS_AddIntrinsicRegExp(r->ctx) || JS_AddIntrinsicJSON(r->ctx)
        || JS_AddIntrinsicProxy(r->ctx) || JS_AddIntrinsicMapSet(r->ctx) || JS_AddIntrinsicTypedArrays(r->ctx)
        || JS_AddIntrinsicPromise(r->ctx) || JS_AddIntrinsicWeakRef(r->ctx) || JS_AddIntrinsicDisposableStack(r->ctx)) {
        if (r->ctx)
            JS_FreeContext(r->ctx);
        JS_FreeRuntime(r->rt);
        free(r);
        JS_FreeValue(ctx, globals);
        JS_FreeValue(ctx, onc);
        return JS_ThrowOutOfMemory(ctx);
    }
    JS_AddIntrinsicRegExpCompiler(r->ctx);
    JS_SetContextOpaque(r->ctx, r);
    r->host = ctx;
    if (JS_IsFunction(ctx, onc)) {
        r->on_console = JS_DupValue(ctx, onc);
        r->console_mode = VM_CON_FN;
    } else if (JS_IsNull(onc))
        r->console_mode = VM_CON_SILENT;
    JS_FreeValue(ctx, onc);
    if (vm_guest_setup(r) < 0) {
        vm_throw(ctx, "VM_GUEST_ERROR", "cannot set up the realm");
        JS_FreeValue(ctx, globals);
        vm_realm_dispose(r);
        return JS_EXCEPTION;
    }
    if (vm_modules_install(ctx, r, ex->modules) < 0) {
        JS_FreeValue(ctx, globals);
        vm_realm_dispose(r);
        return JS_EXCEPTION;
    }
    r->base = r->mem.used;
    r->mem.limit = r->limit_cfg ? r->base + r->limit_cfg : 0;
    vm_arm(r, r->timeout_ms, r->cfg_ops);
    if (!JS_IsUndefined(globals) && vm_install_globals(r, ctx, globals) < 0) {
        if (JS_HasException(r->ctx))
            (void)vm_guest_failure(ctx, r);
        else if (!JS_HasException(ctx))
            vm_throw(ctx, "VM_GUEST_ERROR", "cannot install the globals");
        JS_FreeValue(ctx, globals);
        vm_realm_dispose(r);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, globals);
    return dyn_res_wrap(ctx, new_target, vm_realm_class_id, r, vm_realm_dispose);
}

static JSValue vm_realm_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    VmExtra ex = { 0, 1, JS_UNDEFINED };
    JSValue v = vm_realm_make(ctx, new_target, argc, argv, &ex);
    JS_FreeValue(ctx, ex.modules);
    return v;
}

// The guest exception as a VMError on the host: limits first, then the guest error's own name and message.
// Why a guest run failed as a VMError code and message; needs no host context, so a worker thread can compute it.
enum { VM_FAIL_CODE, VM_FAIL_HOST_PENDING, VM_FAIL_ABORTED, VM_FAIL_PENDING, VM_FAIL_TYPE };
typedef struct {
    const char* code;
    char msg[512];
    int kind;
} VmFail;

static void vm_fail_drop_guest_exc(VmRealm* r)
{
    if (JS_HasUncatchableException(r->ctx))
        JS_FreeValue(r->ctx, JS_GetException(r->ctx));
}

static void vm_fail_describe(VmRealm* r, VmFail* f)
{
    JSValue exc, name, text;
    const char *ns = NULL, *ts = NULL;
    int stack_ovf = 0, syntax = 0, denied = 0, was_denied = 0, was_syntax = 0, was_so = 0, stop = r->stop;
    f->kind = VM_FAIL_CODE;
    f->msg[0] = 0;
    f->code = "VM_GUEST_ERROR";
    if (stop == VM_STOP_HOST || stop == VM_STOP_ABORT) {
        vm_fail_drop_guest_exc(r);
        f->kind = stop == VM_STOP_HOST ? VM_FAIL_HOST_PENDING : VM_FAIL_ABORTED;
        return;
    }
    if (stop == VM_STOP_TIMEOUT || stop == VM_STOP_OPS || stop == VM_STOP_HOSTCALLS) {
        vm_fail_drop_guest_exc(r);
        f->code = stop == VM_STOP_TIMEOUT ? "VM_TIMEOUT" : stop == VM_STOP_OPS ? "VM_OP_LIMIT" : "VM_HOST_CALL_LIMIT";
        snprintf(f->msg, sizeof f->msg, "%s",
            stop == VM_STOP_TIMEOUT ? "the wall-clock deadline passed"
            : stop == VM_STOP_OPS   ? "the operation budget is spent"
                                    : "the guest made more host calls than maxHostCalls");
        return;
    }
    if (JS_HasUncatchableException(r->ctx)) {
        vm_fail_drop_guest_exc(r);
        snprintf(f->msg, sizeof f->msg, "the guest was interrupted");
        return;
    }
    exc = JS_GetException(r->ctx);
    if (r->mem.oom) {
        JS_FreeValue(r->ctx, exc);
        f->code = "VM_MEMORY_LIMIT";
        snprintf(f->msg, sizeof f->msg, "the heap limit was reached");
        return;
    }
    was_denied = r->denied;
    was_syntax = r->compile_fail;
    was_so = JS_GetStackOverflows(JS_GetRuntime(r->ctx)) != r->so_base;
    vm_arm(r, 50, 100);
    name = JS_IsObject(exc) ? JS_GetPropertyStr(r->ctx, exc, "name") : JS_UNDEFINED;
    text = JS_IsObject(exc) ? JS_GetPropertyStr(r->ctx, exc, "message") : JS_UNDEFINED;
    if (!JS_IsException(name) && JS_IsString(name))
        ns = JS_ToCString(r->ctx, name);
    if (!JS_IsException(text) && JS_IsString(text))
        ts = JS_ToCString(r->ctx, text);
    if (JS_HasException(r->ctx))
        JS_FreeValue(r->ctx, JS_GetException(r->ctx));
    stack_ovf = was_so && ns && strcmp(ns, "RangeError") == 0;
    denied = was_denied;
    syntax = was_syntax && ns && strcmp(ns, "SyntaxError") == 0;
    snprintf(f->msg, sizeof f->msg, "%.64s: %.400s", ns ? ns : "Error", ts ? ts : (JS_IsObject(exc) ? "" : "non-error value thrown"));
    if (ns)
        JS_FreeCString(r->ctx, ns);
    if (ts)
        JS_FreeCString(r->ctx, ts);
    JS_FreeValue(r->ctx, name);
    JS_FreeValue(r->ctx, text);
    JS_FreeValue(r->ctx, exc);
    f->code = stack_ovf ? "VM_STACK_OVERFLOW" : denied ? "VM_MODULE_DENIED" : syntax ? "VM_SYNTAX" : "VM_GUEST_ERROR";
}

// Throws the failure on the host; a host exception already pending (an interrupt) is left as it is.
static JSValue vm_fail_throw(JSContext* host, const VmFail* f)
{
    if (f->kind == VM_FAIL_HOST_PENDING)
        return JS_EXCEPTION;
    if (f->kind == VM_FAIL_ABORTED)
        return vm_throw(host, "VM_CLOSED", "the evaluation was aborted");
    if (f->kind == VM_FAIL_PENDING)
        return JS_ThrowTypeError(host, "dyna:vm: the result is a pending promise");
    if (f->kind == VM_FAIL_TYPE)
        return JS_ThrowTypeError(host, "%s", f->msg);
    return vm_throw(host, f->code, f->msg);
}

static JSValue vm_guest_failure(JSContext* host, VmRealm* r)
{
    VmFail f;
    vm_fail_describe(r, &f);
    return vm_fail_throw(host, &f);
}

// The whole image is kept: header, payload and (when signed) the signature, so toBytecode() round-trips byte for byte.
typedef struct {
    uint8_t* img;
    size_t n, plen;
    char* filename;
    int flags;
} VmScript;

static void vm_script_dispose(void* native)
{
    VmScript* s = native;
    if (!s)
        return;
    free(s->img);
    free(s->filename);
    free(s);
}

static void vm_put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t vm_get32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void vm_wipe(void* p, size_t n)
{
    volatile uint8_t* v = p;
    while (n--)
        *v++ = 0;
}

// Image: "DYVM", version, flags, u32 payload length, u32 CRC32C of the payload, payload, then the ML-DSA-65 signature.
static VmScript* vm_script_build(const uint8_t* payload, size_t plen, int flags, const char* filename, const uint8_t* seed)
{
    VmScript* s = calloc(1, sizeof *s);
    size_t total = VM_IMAGE_HEAD + plen + ((flags & VM_FLAG_SIGNED) ? DYN_DSA_SIG : 0);
    if (!s)
        return NULL;
    s->img = malloc(total);
    s->filename = strdup(filename);
    if (!s->img || !s->filename) {
        vm_script_dispose(s);
        return NULL;
    }
    memcpy(s->img, VM_IMAGE_MAGIC, 4);
    s->img[4] = VM_IMAGE_VERSION;
    s->img[5] = (uint8_t)flags;
    vm_put32(s->img + 6, (uint32_t)plen);
    vm_put32(s->img + 10, dyn_crc32c(payload, plen));
    memcpy(s->img + VM_IMAGE_HEAD, payload, plen);
    if (seed && DYN_OFFLOAD_CPU(dyn_dsa_sign(seed, VM_SIG_CONTEXT, s->img, VM_IMAGE_HEAD + plen, s->img + VM_IMAGE_HEAD + plen)) < 0) {
        vm_script_dispose(s);
        return NULL;
    }
    s->n = total;
    s->plen = plen;
    s->flags = flags;
    return s;
}

static JSValue vm_script_wrap(JSContext* ctx, VmScript* s)
{
    return dyn_res_wrap(ctx, JS_UNDEFINED, vm_script_class_id, s, vm_script_dispose);
}

static JSValue vm_script_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "Script: use Script.compile() or Script.fromBytecode()");
}

// A syntax error is a VM_SYNTAX with the engine's message; an uncatchable interrupt stays pending.
static JSValue vm_compile_failure(JSContext* ctx)
{
    JSValue exc, m;
    const char* ms;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    exc = JS_GetException(ctx);
    m = JS_IsObject(exc) ? JS_GetPropertyStr(ctx, exc, "message") : JS_UNDEFINED;
    if (JS_IsException(m)) {
        ms = NULL;
        if (JS_HasUncatchableException(ctx)) {
            JS_FreeValue(ctx, exc);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, JS_GetException(ctx));
    } else
        ms = JS_IsString(m) ? JS_ToCString(ctx, m) : NULL;
    JS_FreeValue(ctx, m);
    JS_FreeValue(ctx, exc);
    vm_throw(ctx, "VM_SYNTAX", ms ? ms : "syntax error");
    if (ms)
        JS_FreeCString(ctx, ms);
    return JS_EXCEPTION;
}

static JSValue vm_script_compile(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "filename", "signKey", "module" };
    const char *src = NULL, *fname = NULL, *owned = NULL;
    int module = 0, has_key = 0;
    size_t srclen, bclen = 0, keylen = 0;
    uint8_t seed_buf[DYN_DSA_SEED];
    JSValue fn, fv, kv, ret = JS_EXCEPTION;
    uint8_t* bc;
    VmScript* s;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Script.compile: source must be a string");
    if (dyn_arg_str(ctx, argv[0], "Script.compile", "source", &src, &srclen))
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], keys, countof(keys))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "Script.compile: options must be an object");
            goto done;
        }
        fv = JS_GetPropertyStr(ctx, argv[1], "filename");
        if (JS_IsException(fv))
            goto done;
        if (!JS_IsUndefined(fv) && dyn_arg_str(ctx, fv, "Script.compile", "filename", &fname, NULL)) {
            JS_FreeValue(ctx, fv);
            goto done;
        }
        JS_FreeValue(ctx, fv);
        fv = JS_GetPropertyStr(ctx, argv[1], "module");
        if (JS_IsException(fv))
            goto done;
        if (!JS_IsUndefined(fv) && !JS_IsBool(fv)) {
            JS_FreeValue(ctx, fv);
            JS_ThrowTypeError(ctx, "Script.compile: module must be a boolean");
            goto done;
        }
        module = JS_IsBool(fv) && JS_ToBool(ctx, fv);
        JS_FreeValue(ctx, fv);
        kv = JS_GetPropertyStr(ctx, argv[1], "signKey");
        if (JS_IsException(kv))
            goto done;
        if (!JS_IsUndefined(kv)) {
            const uint8_t* key = NULL;
            int rc = dyn_arg_bytes(ctx, kv, DYN_ARG_BYTEVIEW, "Script.compile", "signKey", &key, &keylen, &owned);
            if (rc == 0 && keylen != DYN_DSA_SEED) {
                JS_ThrowRangeError(ctx, "Script.compile: signKey must be the 32-byte ML-DSA-65 seed");
                rc = -1;
            }
            if (rc == 0) {
                memcpy(seed_buf, key, DYN_DSA_SEED);
                has_key = 1;
            }
            JS_FreeValue(ctx, kv);
            if (rc)
                goto done;
        }
    }
    fn = JS_Eval(ctx, src, srclen, fname ? fname : "<script>", JS_EVAL_FLAG_COMPILE_ONLY | (module ? JS_EVAL_TYPE_MODULE : 0));
    if (JS_IsException(fn)) {
        ret = vm_compile_failure(ctx);
        goto done;
    }
    bc = JS_WriteObject(ctx, &bclen, fn, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, fn);
    if (!bc)
        goto done;
    s = vm_script_build(bc, bclen, (has_key ? VM_FLAG_SIGNED : 0) | (module ? VM_FLAG_MODULE : 0), fname ? fname : "<script>", has_key ? seed_buf : NULL);
    js_free(ctx, bc);
    if (!s) {
        JS_ThrowInternalError(ctx, "Script.compile: cannot build the image (ML-DSA-65 needs OpenSSL 3.5 or newer)");
        goto done;
    }
    ret = vm_script_wrap(ctx, s);
done:
    if (has_key)
        vm_wipe(seed_buf, sizeof seed_buf);
    if (fname)
        JS_FreeCString(ctx, fname);
    JS_FreeCString(ctx, src);
    return ret;
}

static JSValue vm_script_to_bytecode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    VmScript* s = dyn_res_native(ctx, this_val, vm_script_class_id);
    (void)argc;
    (void)argv;
    return s ? dyn_nat_u8_copy(ctx, s->img, s->n) : JS_EXCEPTION;
}

// Checks run in the order header, length, CRC32C, signature; QuickJS never sees the payload before the last passes.
static JSValue vm_script_from_bytecode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "trusted", "verifyKey" };
    const uint8_t *bytes, *key = NULL;
    size_t n, keylen = 0, plen;
    const char* owned = NULL;
    JSValue tv, kv;
    int trusted, signed_img;
    VmScript* s;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "Script.fromBytecode: pass { trusted: true } or { verifyKey }");
    if (dyn_opts_strict(ctx, argv[1], keys, countof(keys)))
        return JS_EXCEPTION;
    tv = JS_GetPropertyStr(ctx, argv[1], "trusted");
    kv = vm_get_next(ctx, argv[1], "verifyKey");
    if (JS_IsException(tv) || JS_IsException(kv)) {
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, kv);
        return JS_EXCEPTION;
    }
    trusted = JS_IsBool(tv) && JS_ToBool(ctx, tv);
    if ((!JS_IsUndefined(tv) && !trusted) || (trusted && !JS_IsUndefined(kv)) || (!trusted && JS_IsUndefined(kv))) {
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, kv);
        return JS_ThrowTypeError(ctx, "Script.fromBytecode: pass exactly one of { trusted: true } or { verifyKey }");
    }
    JS_FreeValue(ctx, tv);
    if (!trusted) {
        int rc = dyn_arg_bytes(ctx, kv, DYN_ARG_BYTEVIEW, "Script.fromBytecode", "verifyKey", &key, &keylen, &owned);
        if (rc == 0 && keylen != DYN_DSA_PUB) {
            JS_ThrowRangeError(ctx, "Script.fromBytecode: verifyKey must be the 1952-byte ML-DSA-65 public key");
            rc = -1;
        }
        if (rc) {
            JS_FreeValue(ctx, kv);
            return JS_EXCEPTION;
        }
        /* key points into kv; kv stays alive until the verification below is done */
    }
    if (argc < 1 || dyn_arg_bytes(ctx, argv[0], DYN_ARG_BYTEVIEW, "Script.fromBytecode", "bytes", &bytes, &n, &owned)) {
        JS_FreeValue(ctx, kv);
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "Script.fromBytecode: bytes are required");
    }
    if (n < VM_IMAGE_HEAD || memcmp(bytes, VM_IMAGE_MAGIC, 4) != 0 || bytes[4] != VM_IMAGE_VERSION || (bytes[5] & ~(VM_FLAG_MODULE | VM_FLAG_SIGNED))) {
        JS_FreeValue(ctx, kv);
        return vm_throw(ctx, "VM_BYTECODE_INVALID", "not a dyna:vm bytecode image");
    }
    plen = vm_get32(bytes + 6);
    signed_img = (bytes[5] & VM_FLAG_SIGNED) != 0;
    if (plen > n - VM_IMAGE_HEAD || n != VM_IMAGE_HEAD + plen + (signed_img ? DYN_DSA_SIG : 0)) {
        JS_FreeValue(ctx, kv);
        return vm_throw(ctx, "VM_BYTECODE_INVALID", "the image length does not match its header");
    }
    if (dyn_crc32c(bytes + VM_IMAGE_HEAD, plen) != vm_get32(bytes + 10)) {
        JS_FreeValue(ctx, kv);
        return vm_throw(ctx, "VM_BYTECODE_INVALID", "the image checksum does not match");
    }
    if (!trusted && !signed_img) {
        JS_FreeValue(ctx, kv);
        return vm_throw(ctx, "VM_BYTECODE_SIGNATURE", "the image is not signed");
    }
    s = calloc(1, sizeof *s);
    if (!s || !(s->img = malloc(n)) || !(s->filename = strdup("<bytecode>"))) {
        if (s)
            vm_script_dispose(s);
        JS_FreeValue(ctx, kv);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(s->img, bytes, n);
    if (!trusted) {
        uint8_t pub_copy[DYN_DSA_PUB];
        int vrc;
        memcpy(pub_copy, key, DYN_DSA_PUB);
        JS_FreeValue(ctx, kv);
        vrc = DYN_OFFLOAD_CPU(dyn_dsa_verify(pub_copy, VM_SIG_CONTEXT, s->img, VM_IMAGE_HEAD + plen, s->img + VM_IMAGE_HEAD + plen));
        if (vrc < 0) {
            vm_script_dispose(s);
            return vm_throw(ctx, "VM_BYTECODE_SIGNATURE", "the signature does not verify");
        }
    } else
        JS_FreeValue(ctx, kv);
    s->n = n;
    s->plen = plen;
    s->flags = s->img[5];
    return vm_script_wrap(ctx, s);
}

// Import policy of a realm: the loader runs inside guest execution, so a host resolver is called inline.
static char* vm_mod_normalize(JSContext* g, const char* base, const char* name, void* opaque)
{
    VmRealm* r = opaque;
    size_t n = strlen(name);
    char* out = js_malloc(g, n + 1);
    if (!out)
        return NULL;
    memcpy(out, name, n + 1);
    free(r->referrer);
    r->referrer = base ? strdup(base) : NULL;
    return out;
}

static JSModuleDef* vm_mod_denied(JSContext* g, const char* name)
{
    VmRealm* r = JS_GetContextOpaque(g);
    if (r)
        r->denied = 1;
    JS_ThrowReferenceError(g, "import of '%.200s' is not allowed", name);
    return NULL;
}

static JSModuleDef* vm_mod_compile(JSContext* g, const char* name, const char* src, size_t n)
{
    JSValue f = JS_Eval(g, src, n, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    JSModuleDef* m;
    if (JS_IsException(f))
        return NULL;
    m = JS_VALUE_GET_PTR(f);
    JS_FreeValue(g, f);
    return m;
}

// The resolver's answer: module source text, a module Script, or anything else (denied).
static JSModuleDef* vm_mod_from_resolver(JSContext* g, VmRealm* r, const char* name)
{
    JSContext* host = r->host;
    JSValue args[2], res;
    JSModuleDef* m = NULL;
    size_t n;
    VmScript* sc;
    args[0] = JS_NewString(host, name);
    args[1] = r->referrer ? JS_NewString(host, r->referrer) : JS_NULL;
    res = JS_Call(host, r->mod_fn, JS_UNDEFINED, 2, (JSValueConst*)args);
    JS_FreeValue(host, args[0]);
    JS_FreeValue(host, args[1]);
    if (JS_IsException(res)) {
        if (JS_HasUncatchableException(host))
            r->stop = VM_STOP_HOST;
        else
            dyn_exc_drop(host);
        return NULL;
    }
    if (JS_IsString(res)) {
        const char* src = JS_ToCStringLen(host, &n, res);
        if (src && n <= r->max_bridge)
            m = vm_mod_compile(g, name, src, n);
        if (src)
            JS_FreeCString(host, src);
    } else if ((sc = dyn_res_peek(res, vm_script_class_id)) != NULL && (sc->flags & VM_FLAG_MODULE)) {
        JSValue fv = JS_ReadObject(g, sc->img + VM_IMAGE_HEAD, sc->plen, JS_READ_OBJ_BYTECODE);
        if (!JS_IsException(fv) && JS_VALUE_GET_TAG(fv) == JS_TAG_MODULE)
            m = JS_VALUE_GET_PTR(fv);
        if (!JS_IsException(fv))
            JS_FreeValue(g, fv);
    }
    JS_FreeValue(host, res);
    return m;
}

static JSModuleDef* vm_mod_loader(JSContext* g, const char* name, void* opaque, JSValueConst attrs)
{
    VmRealm* r = opaque;
    JSModuleDef* m = NULL;
    size_t i;
    (void)attrs;
    if (r->stop)
        return NULL;
    if (r->mod_mode == VM_MOD_MAP) {
        for (i = 0; i < r->nmod; i++) {
            if (strcmp(r->mod_names[i], name) == 0)
                return vm_mod_compile(g, name, r->mod_srcs[i], r->mod_lens[i]);
        }
    } else if (r->mod_mode == VM_MOD_FN && r->host) {
        m = vm_mod_from_resolver(g, r, name);
        if (m)
            return m;
    }
    if (JS_HasException(g) || r->stop)
        return NULL;
    return vm_mod_denied(g, name);
}

#define VM_MAX_MODULES 1024

// Copies a module map (own enumerable string-keyed string values) so later host changes cannot reach a running guest.
static int vm_modules_copy(JSContext* ctx, VmRealm* r, JSValueConst mods)
{
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0, i;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, mods, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    if (n > VM_MAX_MODULES) {
        JS_FreePropertyEnum(ctx, tab, n);
        JS_ThrowRangeError(ctx, "Realm: modules holds at most %d entries", VM_MAX_MODULES);
        return -1;
    }
    r->mod_names = calloc(n ? n : 1, sizeof *r->mod_names);
    r->mod_srcs = calloc(n ? n : 1, sizeof *r->mod_srcs);
    r->mod_lens = calloc(n ? n : 1, sizeof *r->mod_lens);
    if (!r->mod_names || !r->mod_srcs || !r->mod_lens) {
        JS_FreePropertyEnum(ctx, tab, n);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n; i++) {
        JSValue v = JS_GetProperty(ctx, mods, tab[i].atom);
        const char *key = NULL, *src = NULL;
        size_t kl, sl = 0;
        int ok = 0;
        if (JS_IsException(v))
            break;
        if (!JS_IsString(v))
            JS_ThrowTypeError(ctx, "Realm: every modules entry must be source text");
        else if (!(key = JS_AtomToCStringLen(ctx, &kl, tab[i].atom)) || !(src = JS_ToCStringLen(ctx, &sl, v)))
            ;
        else if (sl > r->max_bridge || kl > 1024 || strlen(key) != kl)
            JS_ThrowRangeError(ctx, "Realm: a modules entry is too large or has a NUL in its name");
        else if (!(r->mod_names[i] = strdup(key)) || !(r->mod_srcs[i] = malloc(sl + 1)))
            JS_ThrowOutOfMemory(ctx);
        else {
            memcpy(r->mod_srcs[i], src, sl + 1);
            r->mod_lens[i] = sl;
            r->nmod = i + 1;
            ok = 1;
        }
        if (key)
            JS_FreeCString(ctx, key);
        if (src)
            JS_FreeCString(ctx, src);
        JS_FreeValue(ctx, v);
        if (!ok)
            break;
    }
    JS_FreePropertyEnum(ctx, tab, n);
    return i == n ? 0 : -1;
}

static int vm_modules_install(JSContext* ctx, VmRealm* r, JSValueConst mods)
{
    r->mod_mode = VM_MOD_NONE;
    r->mod_fn = JS_UNDEFINED;
    if (JS_IsFunction(ctx, mods)) {
        r->mod_fn = JS_DupValue(ctx, mods);
        r->mod_mode = VM_MOD_FN;
    } else if (JS_IsArray(ctx, mods)) {
        JSValue len = JS_GetPropertyStr(ctx, mods, "length");
        int32_t n = 0;
        if (JS_IsException(len) || JS_ToInt32(ctx, &n, len)) {
            JS_FreeValue(ctx, len);
            return -1;
        }
        JS_FreeValue(ctx, len);
        if (n != 0) {
            JS_ThrowTypeError(ctx, "Realm: built-in dyna:* modules cannot be loaded into a realm; pass a source map or a resolver");
            return -1;
        }
    } else if (JS_IsObject(mods)) {
        r->mod_mode = VM_MOD_MAP;
        if (vm_modules_copy(ctx, r, mods) < 0)
            return -1;
    } else if (!JS_IsUndefined(mods)) {
        JS_ThrowTypeError(ctx, "Realm: modules must be an array, an object or a function");
        return -1;
    }
    JS_SetModuleLoaderFunc2(r->rt, vm_mod_normalize, vm_mod_loader, NULL, r);
    return 0;
}

static VmRealm* vm_realm_get(JSContext* ctx, JSValueConst this_val)
{
    DynResource* res = dyn_res_get(ctx, this_val, vm_realm_class_id);
    return res ? res->native : NULL;
}

static int vm_stack_headroom(VmRealm* r)
{
    uintptr_t top, limit, sp = (uintptr_t)__builtin_frame_address(0);
    size_t avail, want;
    JS_GetStackBounds(r->host_rt, &top, &limit);
    avail = sp > limit ? (size_t)(sp - limit) : 0;
    if (avail < 2 * 65536)
        return -1;
    want = r->stack_cfg < avail / 2 ? r->stack_cfg : avail / 2;
    JS_UpdateStackTop(r->rt);
    JS_SetMaxStackSize(r->rt, want);
    return 0;
}

// Runs pending guest jobs, settles a promise result and clones the value out; consumes v.
static JSValue vm_settle(JSContext* ctx, VmRealm* r, JSValue v)
{
    JSContext* g = r->ctx;
    JSValue out;
    if (!JS_IsException(v)) {
        for (;;) {
            JSContext* c;
            int k = JS_ExecutePendingJob(r->rt, &c);
            if (k < 0) {
                JS_FreeValue(g, v);
                v = JS_EXCEPTION;
                break;
            }
            if (k == 0)
                break;
        }
    }
    if (!JS_IsException(v) && (int)JS_PromiseState(g, v) >= 0) {
        JSPromiseStateEnum st = JS_PromiseState(g, v);
        JSValue pr = JS_PromiseResult(g, v);
        JS_FreeValue(g, v);
        if (st == JS_PROMISE_FULFILLED)
            v = pr;
        else if (st == JS_PROMISE_REJECTED) {
            JS_Throw(g, pr);
            v = JS_EXCEPTION;
        } else {
            JS_FreeValue(g, pr);
            return JS_ThrowTypeError(ctx, "dyna:vm: the result is a pending promise");
        }
    }
    if (!JS_IsException(v) && r->stop) {
        JS_FreeValue(g, v);
        v = JS_EXCEPTION;
    }
    if (JS_IsException(v)) {
        (void)vm_guest_failure(ctx, r);
        return JS_EXCEPTION;
    }
    out = vm_clone(g, ctx, ctx, v, r->max_bridge);
    JS_FreeValue(g, v);
    if (JS_IsException(out) && JS_HasException(g))
        (void)vm_guest_failure(ctx, r);
    return out;
}

// Starts a guest run: holds the resource so close() throws meanwhile, refuses re-entry, and sizes the guest stack.
static VmRealm* vm_enter(JSContext* ctx, JSValueConst this_val, const char* what)
{
    DynResource* res = dyn_res_get(ctx, this_val, vm_realm_class_id);
    VmRealm* r = res ? res->native : NULL;
    if (!r)
        return NULL;
    dyn_res_hold(ctx, res);
    if (r->busy) {
        JS_ThrowTypeError(ctx, "%s: the realm is already running", what);
        return NULL;
    }
    if (vm_stack_headroom(r) < 0) {
        vm_throw(ctx, "VM_STACK_OVERFLOW", "not enough host stack is left to run the guest");
        return NULL;
    }
    r->host = ctx;
    return r;
}

static JSValue vm_realm_eval(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    static const char* const keys[] = { "filename", "timeoutMs", "maxOps" };
    const char *src = NULL, *fname = NULL;
    size_t srclen = 0;
    double tmo, ops;
    JSValue v, fv, out = JS_EXCEPTION;
    VmScript* sc = NULL;
    JSContext* g;
    VmRealm* r = vm_enter(ctx, this_val, "Realm.eval");
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Realm.eval: code must be a string or a Script");
    if (JS_IsObject(argv[0]) && !(sc = dyn_res_native(ctx, argv[0], vm_script_class_id)))
        return JS_EXCEPTION;
    if (!sc && dyn_arg_str(ctx, argv[0], "Realm.eval", "code", &src, &srclen))
        return JS_EXCEPTION;
    tmo = (double)r->timeout_ms;
    ops = (double)r->cfg_ops;
    if (!JS_IsUndefined(opts)) {
        JSValue fv2;
        if (!JS_IsObject(opts) || dyn_opts_strict(ctx, opts, keys, countof(keys))
            || vm_opt_num(ctx, opts, "timeoutMs", 1, 86400000, 1, tmo, &tmo) || vm_opt_num(ctx, opts, "maxOps", 0, 9007199254740991.0, 1, ops, &ops)) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "Realm.eval: options must be an object");
            goto done;
        }
        fv2 = JS_GetPropertyStr(ctx, opts, "filename");
        if (JS_IsException(fv2))
            goto done;
        if (!JS_IsUndefined(fv2) && dyn_arg_str(ctx, fv2, "Realm.eval", "filename", &fname, NULL)) {
            JS_FreeValue(ctx, fv2);
            goto done;
        }
        JS_FreeValue(ctx, fv2);
    }
    g = r->ctx;
    r->busy = 1;
    vm_arm(r, (int64_t)tmo, (uint64_t)ops);
    if (sc) {
        fv = JS_ReadObject(g, sc->img + VM_IMAGE_HEAD, sc->plen, JS_READ_OBJ_BYTECODE);
        v = JS_IsException(fv) ? fv : JS_EvalFunction(g, fv);
    } else {
        fv = JS_Eval(g, src, srclen, fname ? fname : "<vm>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        r->compile_fail = JS_IsException(fv);
        v = JS_IsException(fv) ? fv : JS_EvalFunction(g, fv);
    }
    out = vm_settle(ctx, r, v);
    r->busy = 0;
done:
    if (fname)
        JS_FreeCString(ctx, fname);
    if (src)
        JS_FreeCString(ctx, src);
    return out;
}

// A host exception for the guest: it sees an Error with the message text and nothing else of the host's value.
static JSValue vm_throw_host_error(VmRealm* r, JSContext* g)
{
    JSContext* host = r->host;
    char msg[512];
    JSValue exc, name, text, e;
    const char *ns = NULL, *ts = NULL;
    if (JS_HasUncatchableException(host)) {
        r->stop = VM_STOP_HOST;
        return JS_ThrowInternalError(g, "the host function was interrupted");
    }
    exc = JS_GetException(host);
    name = JS_IsObject(exc) ? JS_GetPropertyStr(host, exc, "name") : JS_UNDEFINED;
    text = JS_IsObject(exc) ? JS_GetPropertyStr(host, exc, "message") : JS_UNDEFINED;
    if (!JS_IsException(name) && JS_IsString(name))
        ns = JS_ToCString(host, name);
    if (!JS_IsException(text) && JS_IsString(text))
        ts = JS_ToCString(host, text);
    if (JS_HasUncatchableException(host))
        r->stop = VM_STOP_HOST;
    else if (JS_HasException(host))
        JS_FreeValue(host, JS_GetException(host));
    snprintf(msg, sizeof msg, "%.64s: %.400s", ns ? ns : "Error", ts ? ts : "");
    if (ns)
        JS_FreeCString(host, ns);
    if (ts)
        JS_FreeCString(host, ts);
    JS_FreeValue(host, name);
    JS_FreeValue(host, text);
    JS_FreeValue(host, exc);
    e = JS_NewError(g);
    if (JS_IsException(e))
        return e;
    if (def_cstr(g, e, "message", msg, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(g, e);
        return JS_EXCEPTION;
    }
    return JS_Throw(g, e);
}

// Packs the arguments into one array and clones it to the other side; the result is an array there, or an exception.
static JSValue vm_clone_args(VmRealm* r, JSContext* from, JSContext* to, int argc, JSValueConst* argv)
{
    JSValue arr = JS_NewArray(from), out;
    int i;
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < argc; i++) {
        if (JS_SetPropertyUint32(from, arr, (uint32_t)i, JS_DupValue(from, argv[i])) < 0) {
            JS_FreeValue(from, arr);
            return JS_EXCEPTION;
        }
    }
    out = vm_clone(from, to, r->host, arr, r->max_bridge);
    JS_FreeValue(from, arr);
    return out;
}

// Calls a guest global (host side), or a host function (guest side), with the elements of a cloned args array.
static JSValue vm_call_with(JSContext* cx, JSValueConst fn, JSValueConst args, int argc)
{
    JSValue* av = calloc(argc ? (size_t)argc : 1, sizeof *av);
    JSValue res;
    int i;
    if (!av)
        return JS_ThrowOutOfMemory(cx);
    for (i = 0; i < argc; i++) {
        av[i] = JS_GetPropertyUint32(cx, args, (uint32_t)i);
        if (JS_IsException(av[i])) {
            while (i--)
                JS_FreeValue(cx, av[i]);
            free(av);
            return JS_EXCEPTION;
        }
    }
    res = JS_Call(cx, fn, JS_UNDEFINED, argc, (JSValueConst*)av);
    for (i = 0; i < argc; i++)
        JS_FreeValue(cx, av[i]);
    free(av);
    return res;
}

// A guest global bound to host function number `magic`: clones the arguments out, calls it, clones the result back in.
static JSValue vm_host_call(JSContext* g, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    VmRealm* r = JS_GetContextOpaque(g);
    JSContext* host = r->host;
    JSValue cloned, res, out;
    (void)this_val;
    (void)data;
    if (r->stop)
        return JS_ThrowInternalError(g, "the realm is stopping");
    if (r->max_host_calls && ++r->host_calls > r->max_host_calls) {
        r->stop = VM_STOP_HOSTCALLS;
        return JS_ThrowInternalError(g, "maxHostCalls exceeded");
    }
    cloned = vm_clone_args(r, g, host, argc, argv);
    if (JS_IsException(cloned))
        return JS_HasException(host) ? vm_throw_host_error(r, g) : JS_EXCEPTION;
    res = vm_call_with(host, r->fns[magic], cloned, argc);
    JS_FreeValue(host, cloned);
    if (JS_IsException(res))
        return vm_throw_host_error(r, g);
    out = vm_clone(host, g, host, res, r->max_bridge);
    JS_FreeValue(host, res);
    if (JS_IsException(out) && JS_HasException(host))
        return vm_throw_host_error(r, g);
    return out;
}

// Room for one more element: the array doubles when it is full (capacity 8, then 16, 32 ...).
static int vm_grow(void** p, size_t n, size_t esz)
{
    void* np;
    size_t cap;
    if (n != 0 && (n < 8 || (n & (n - 1))))
        return 0;
    cap = n ? n * 2 : 8;
    if (n > SIZE_MAX / 2 || esz == 0 || cap > SIZE_MAX / esz)
        return -1;
    np = realloc(*p, cap * esz);
    if (!np)
        return -1;
    *p = np;
    return 0;
}

static JSValue vm_realm_expose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    VmRealm* r = vm_enter(ctx, this_val, "Realm.expose");
    const char* name = NULL;
    size_t nlen = 0, i;
    JSValue g, f, rv = JS_EXCEPTION;
    if (!r)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "Realm.expose: fn must be a function");
    if (dyn_arg_str(ctx, argv[0], "Realm.expose", "name", &name, &nlen))
        return JS_EXCEPTION;
    if (nlen == 0 || nlen > 256 || strlen(name) != nlen) {
        JS_ThrowRangeError(ctx, "Realm.expose: name must be 1..256 bytes without NUL");
        goto out;
    }
    int is_new = 0;
    for (i = 0; i < r->nfn && strcmp(r->names[i], name) != 0; i++) { }
    if (i == r->nfn) {
        if (i >= VM_MAX_EXPOSED) {
            JS_ThrowRangeError(ctx, "Realm.expose: at most %d functions can be exposed", VM_MAX_EXPOSED);
            goto out;
        }
        if (vm_grow((void**)&r->fns, i, sizeof *r->fns) || vm_grow((void**)&r->names, i, sizeof *r->names) || !(r->names[i] = strdup(name))) {
            JS_ThrowOutOfMemory(ctx);
            goto out;
        }
        r->fns[i] = JS_UNDEFINED;
        is_new = 1;
    }
    r->mem.oom = 0;
    f = JS_NewCFunctionData(r->ctx, vm_host_call, 0, (int)i, 0, NULL);
    g = JS_GetGlobalObject(r->ctx);
    int def_ok = !JS_IsException(f) && !JS_IsException(g)
        && def_cstr(r->ctx, f, "name", name, JS_PROP_CONFIGURABLE) >= 0;
    if (!def_ok)
        JS_FreeValue(r->ctx, f);
    else if (JS_DefinePropertyValueStr(r->ctx, g, name, f, JS_PROP_C_W_E | JS_PROP_THROW) < 0)
        def_ok = 0;
    JS_FreeValue(r->ctx, g);
    if (!def_ok) {
        if (is_new) {
            free(r->names[i]);
            r->names[i] = NULL;
        }
        if (JS_HasUncatchableException(r->ctx))
            JS_FreeValue(r->ctx, JS_GetException(r->ctx));
        else if (JS_HasException(r->ctx))
            dyn_exc_drop(r->ctx);
        vm_throw(ctx, r->mem.oom ? "VM_MEMORY_LIMIT" : "VM_GUEST_ERROR",
            r->mem.oom ? "the heap limit was reached" : "cannot define exposed function on guest global");
        goto out;
    }
    if (is_new)
        r->nfn = i + 1;
    JS_FreeValue(ctx, r->fns[i]);
    r->fns[i] = JS_DupValue(ctx, argv[1]);
    rv = JS_UNDEFINED;
out:
    JS_FreeCString(ctx, name);
    return rv;
}

// Looks up a guest global function and runs it with the host's arguments under the realm's default limits.
static JSValue vm_run_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, const char* what)
{
    VmRealm* r = vm_enter(ctx, this_val, what);
    const char* name = NULL;
    JSValue gl, fn, cloned, v, out = JS_EXCEPTION;
    JSContext* g;
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1 || dyn_arg_str(ctx, argv[0], what, "fnName", &name, NULL))
        return argc < 1 ? JS_ThrowTypeError(ctx, "%s: fnName must be a string", what) : JS_EXCEPTION;
    g = r->ctx;
    r->busy = 1;
    vm_arm(r, r->timeout_ms, r->cfg_ops);
    gl = JS_GetGlobalObject(g);
    fn = JS_IsException(gl) ? gl : JS_GetPropertyStr(g, gl, name);
    JS_FreeValue(g, gl);
    if (JS_IsException(fn)) {
        (void)vm_guest_failure(ctx, r);
        goto done;
    }
    if (!JS_IsFunction(g, fn)) {
        JS_FreeValue(g, fn);
        JS_ThrowTypeError(ctx, "%s: %s is not a function in the realm", what, name);
        goto done;
    }
    cloned = vm_clone_args(r, ctx, g, argc - 1, argv + 1);
    if (JS_IsException(cloned)) {
        JS_FreeValue(g, fn);
        if (JS_HasException(g))
            (void)vm_guest_failure(ctx, r);
        goto done;
    }
    v = vm_call_with(g, fn, cloned, argc - 1);
    JS_FreeValue(g, cloned);
    JS_FreeValue(g, fn);
    out = vm_settle(ctx, r, v);
done:
    r->busy = 0;
    JS_FreeCString(ctx, name);
    return out;
}

static JSValue vm_realm_call_sync(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return vm_run_call(ctx, this_val, argc, argv, "Realm.callSync");
}

static JSValue vm_realm_memory(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    VmRealm* r = vm_realm_get(ctx, this_val);
    JSValue o;
    (void)argc;
    (void)argv;
    if (!r)
        return JS_EXCEPTION;
    if (r->busy)
        return JS_ThrowTypeError(ctx, "Realm.memoryUsage: the realm is running");
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, "usedBytes", JS_NewFloat64(ctx, (double)(r->mem.used > r->base ? r->mem.used - r->base : 0)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "peakBytes", JS_NewFloat64(ctx, (double)(r->mem.peak > r->base ? r->mem.peak - r->base : 0)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "limitBytes", JS_NewFloat64(ctx, (double)r->limit_cfg), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue vm_realm_gc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    VmRealm* r = vm_realm_get(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!r)
        return JS_EXCEPTION;
    if (r->busy)
        return JS_ThrowTypeError(ctx, "Realm.gc: the realm is running");
    JS_RunGC(r->rt);
    return JS_UNDEFINED;
}

// A fresh ML-DSA-65 key pair: the 32-byte seed signs (signKey), the 1952-byte public key verifies (verifyKey).
static JSValue vm_script_keypair(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t seed[DYN_DSA_SEED], pub[DYN_DSA_PUB];
    JSValue o, a, b;
    (void)this_val;
    (void)argc;
    (void)argv;
    if (DYN_OFFLOAD_CPU(dyn_dsa_keypair(seed, pub)) < 0) {
        vm_wipe(seed, sizeof seed);
        return JS_ThrowInternalError(ctx, "Script.generateKeyPair: ML-DSA-65 needs OpenSSL 3.5 or newer");
    }
    o = JS_NewObject(ctx);
    a = dyn_nat_u8_copy(ctx, seed, sizeof seed);
    b = dyn_nat_u8_copy(ctx, pub, sizeof pub);
    vm_wipe(seed, sizeof seed);
    if (JS_IsException(o) || JS_IsException(a) || JS_IsException(b)) {
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, a);
        JS_FreeValue(ctx, b);
        return JS_EXCEPTION;
    }
    // a failed define has already freed the value it was given
    if (JS_DefinePropertyValueStr(ctx, o, "seed", a, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, b);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "publicKey", b, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue vm_script_filename(JSContext* ctx, JSValueConst this_val)
{
    VmScript* s = dyn_res_native(ctx, this_val, vm_script_class_id);
    return s ? JS_NewString(ctx, s->filename) : JS_EXCEPTION;
}

static JSValue vm_script_is_module(JSContext* ctx, JSValueConst this_val)
{
    VmScript* s = dyn_res_native(ctx, this_val, vm_script_class_id);
    return s ? JS_NewBool(ctx, (s->flags & VM_FLAG_MODULE) != 0) : JS_EXCEPTION;
}

static JSValue vm_script_signed(JSContext* ctx, JSValueConst this_val)
{
    VmScript* s = dyn_res_native(ctx, this_val, vm_script_class_id);
    return s ? JS_NewBool(ctx, (s->flags & VM_FLAG_SIGNED) != 0) : JS_EXCEPTION;
}

static const struct {
    const char* name;
    int res;
} vm_rlimits[] = {
    { "nofile", RLIMIT_NOFILE }, { "as", RLIMIT_AS }, { "cpu", RLIMIT_CPU },
    { "fsize", RLIMIT_FSIZE }, { "nproc", RLIMIT_NPROC }, { "core", RLIMIT_CORE },
};

static int vm_rlimit_value(JSContext* ctx, JSValueConst v, const char* what, rlim_t* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "sandbox.setRlimit: %s must be a number", what);
        return -1;
    }
    JS_ToFloat64(ctx, &d, v);
    if (isinf(d) && d > 0) {
        *out = RLIM_INFINITY;
        return 0;
    }
    if (!(d >= 0 && d <= 9007199254740991.0) || d != (double)(uint64_t)d) {
        JS_ThrowRangeError(ctx, "sandbox.setRlimit: %s must be a non-negative integer or Infinity", what);
        return -1;
    }
    *out = (rlim_t)(uint64_t)d;
    return 0;
}

static JSValue vm_sandbox_set_rlimit(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* name;
    struct rlimit rl;
    rlim_t soft, hard;
    size_t i;
    (void)this_val;
    if (argc < 2 || !(name = dyn_arg_cstr_nonul(ctx, argv[0], "sandbox.setRlimit", "resource")))
        return argc < 2 ? JS_ThrowTypeError(ctx, "sandbox.setRlimit(resource, soft, hard?)") : JS_EXCEPTION;
    for (i = 0; i < countof(vm_rlimits) && strcmp(name, vm_rlimits[i].name) != 0; i++) { }
    JS_FreeCString(ctx, name);
    if (i == countof(vm_rlimits))
        return JS_ThrowRangeError(ctx, "sandbox.setRlimit: unknown resource");
    if (vm_rlimit_value(ctx, argv[1], "soft", &soft))
        return JS_EXCEPTION;
    hard = soft;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && vm_rlimit_value(ctx, argv[2], "hard", &hard))
        return JS_EXCEPTION;
    if (soft > hard && hard != RLIM_INFINITY)
        return JS_ThrowRangeError(ctx, "sandbox.setRlimit: soft must not exceed hard");
    rl.rlim_cur = soft;
    rl.rlim_max = hard;
    if (setrlimit(vm_rlimits[i].res, &rl) != 0)
        return vm_throw(ctx, "VM_GUEST_ERROR", "setrlimit failed");
    return JS_UNDEFINED;
}

#include "vm-async.inc.c"

static const JSClassDef vm_pool_class = { "RealmPool", .finalizer = dyn_res_finalizer, .gc_mark = vm_pool_gc_mark };

static const JSClassDef vm_realm_class = { "Realm", .finalizer = dyn_res_finalizer, .gc_mark = vm_realm_gc_mark };
static const JSClassDef vm_script_class = { "Script", .finalizer = dyn_res_finalizer };

static const JSCFunctionListEntry vm_realm_proto[] = {
    JS_CFUNC_DEF("eval", 1, vm_realm_eval),
    JS_CFUNC_MAGIC_DEF("evalAsync", 1, vm_realm_async, VMA_EVAL),
    JS_CFUNC_MAGIC_DEF("evalModule", 1, vm_realm_async, VMA_MODULE),
    JS_CFUNC_MAGIC_DEF("evalWithStats", 1, vm_realm_async, VMA_STATS),
    JS_CFUNC_DEF("expose", 2, vm_realm_expose),
    JS_CFUNC_MAGIC_DEF("call", 1, vm_realm_async, VMA_CALL),
    JS_CFUNC_DEF("callSync", 1, vm_realm_call_sync),
    JS_CFUNC_DEF("memoryUsage", 0, vm_realm_memory),
    JS_CFUNC_DEF("gc", 0, vm_realm_gc),
};

static const JSCFunctionListEntry vm_pool_proto[] = {
    JS_CFUNC_MAGIC_DEF("run", 1, vm_pool_run, 0),
    JS_CFUNC_MAGIC_DEF("runWithStats", 1, vm_pool_run, 1),
    JS_CGETSET_DEF("stats", vm_pool_stats, NULL),
};

static const JSCFunctionListEntry vm_script_proto[] = {
    JS_CFUNC_DEF("toBytecode", 0, vm_script_to_bytecode),
    JS_CGETSET_DEF("filename", vm_script_filename, NULL),
    JS_CGETSET_DEF("signed", vm_script_signed, NULL),
    JS_CGETSET_DEF("isModule", vm_script_is_module, NULL),
};

static const JSCFunctionListEntry vm_script_static[] = {
    JS_CFUNC_DEF("compile", 1, vm_script_compile),
    JS_CFUNC_DEF("fromBytecode", 2, vm_script_from_bytecode),
    JS_CFUNC_DEF("generateKeyPair", 0, vm_script_keypair),
};

static const JSCFunctionListEntry vm_sandbox_funcs[] = {
    JS_CFUNC_DEF("supported", 0, vm_sandbox_supported),
    JS_CFUNC_DEF("setRlimit", 2, vm_sandbox_set_rlimit),
    JS_CFUNC_DEF("restrict", 1, vm_sandbox_restrict),
};

static int vm_register_error(JSContext* ctx, JSModuleDef* m)
{
    JSClassDef def = { "VMError" };
    JSValue global, errctor, errproto, proto, ctor;
    if (dyn_class_ensure(ctx, &vm_error_class_id, &def) < 0)
        return -1;
    global = JS_GetGlobalObject(ctx);
    errctor = JS_GetPropertyStr(ctx, global, "Error");
    JS_FreeValue(ctx, global);
    if (JS_IsException(errctor))
        return -1;
    errproto = JS_GetPropertyStr(ctx, errctor, "prototype");
    JS_FreeValue(ctx, errctor);
    if (JS_IsException(errproto) || !JS_IsObject(errproto)) {
        JS_FreeValue(ctx, errproto);
        return -1;
    }
    proto = JS_NewObjectProto(ctx, errproto);
    JS_FreeValue(ctx, errproto);
    if (JS_IsException(proto))
        return -1;
    if (def_cstr(ctx, proto, "name", "VMError", JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, (JSCFunction*)vm_error_ctor, "VMError", 2, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor) || JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, vm_error_class_id, proto);
    return JS_SetModuleExport(ctx, m, "VMError", ctor);
}

static int vm_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSValue sb;
    if (vm_register_error(ctx, m) < 0)
        return -1;
    if (dyn_register_class(ctx, m, &vm_realm_class_id, &vm_realm_class, vm_realm_proto, countof(vm_realm_proto), vm_realm_ctor, "Realm") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &vm_script_class_id, &vm_script_class, vm_script_proto, countof(vm_script_proto),
            vm_script_static, countof(vm_script_static), vm_script_ctor, "Script")
        < 0)
        return -1;
    if (dyn_register_class(ctx, m, &vm_pool_class_id, &vm_pool_class, vm_pool_proto, countof(vm_pool_proto), vm_pool_ctor, "RealmPool") < 0)
        return -1;
    {
        JSValue proto = JS_GetClassProto(ctx, vm_pool_class_id);
        int bad = JS_IsException(proto) || JS_DefinePropertyValueStr(ctx, proto, "close", JS_NewCFunction(ctx, vm_pool_close, "close", 0), JS_PROP_C_W_E) < 0;
        JS_FreeValue(ctx, proto);
        if (bad)
            return -1;
    }
    sb = JS_NewObject(ctx);
    if (JS_IsException(sb) || JS_SetPropertyFunctionList(ctx, sb, vm_sandbox_funcs, countof(vm_sandbox_funcs)) < 0) {
        JS_FreeValue(ctx, sb);
        return -1;
    }
    return JS_SetModuleExport(ctx, m, "sandbox", sb);
}

int js_nat_init_vm(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:vm", vm_init_module);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "VMError");
    JS_AddModuleExport(ctx, m, "Realm");
    JS_AddModuleExport(ctx, m, "Script");
    JS_AddModuleExport(ctx, m, "RealmPool");
    JS_AddModuleExport(ctx, m, "sandbox");
    return 0;
}

#endif
