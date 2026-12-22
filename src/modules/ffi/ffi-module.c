#include "dyna-nat.h"
#include "dyna-arg.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FFI)

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "core/dyn-hash.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

// Set by the --ffi-allow-unsafe command-line flag; the unsafe namespace and Library.open(null) throw while it is 0.
int dyn_ffi_allow_unsafe;

#define FFI_MAX_BYTES ((size_t)1 << 30)
#define FFI_MAX_STR ((size_t)64 << 20)
#define FFI_MAX_INT_ARGS 6
#define FFI_MAX_FP_ARGS 8
#define FFI_MAX_FIELDS 4096

typedef enum {
    FT_VOID, FT_BOOL, FT_I8, FT_U8, FT_I16, FT_U16, FT_I32, FT_U32, FT_I64, FT_U64, FT_F32, FT_F64,
    FT_USIZE, FT_ISIZE, FT_PTR, FT_MUTPTR, FT_CSTRING, FT_AGG
} FType;

// Reads the next option only while no exception is pending, so a getter's throw or interrupt runs no more JS.
static JSValue ffi_get_next(JSContext* ctx, JSValueConst obj, const char* key)
{
    JSValue v;

    if (JS_HasException(ctx))
        return JS_UNDEFINED;
    v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsException(v))
        return JS_EXCEPTION;
    return v;
}

static const char* const ft_name[] = { "void", "bool", "i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64",
    "usize", "isize", "ptr", "mutptr", "cstring" };
static const uint8_t ft_sz[] = { 0, 1, 1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 8, 8, 8, 8, 8 };

typedef struct FLayout FLayout;
typedef struct {
    FType t;
    FLayout* lay;
} FTy;
typedef struct {
    char* name;
    FTy ty;
    size_t offset, size, align, length;
} FField;
struct FLayout {
    int refs, is_union;
    size_t size, align, nfields;
    FField* fields;
};

static JSClassID ffi_ptr_class, ffi_buf_class, ffi_optr_class, ffi_arena_class, ffi_struct_class, ffi_union_class, ffi_lib_class, ffi_cb_class;

static int ffi_is_int_class(FType t)
{
    return t != FT_F32 && t != FT_F64 && t != FT_VOID && t != FT_AGG;
}

static size_t ty_size(FTy ty)
{
    return ty.t == FT_AGG ? ty.lay->size : ft_sz[ty.t];
}

static size_t ty_align(FTy ty)
{
    return ty.t == FT_AGG ? ty.lay->align : ft_sz[ty.t];
}

static void fl_ref(FLayout* l)
{
    l->refs++;
}

static void fl_unref(FLayout* l);

static void fl_dispose(void* native)
{
    fl_unref(native);
}

static void fl_unref(FLayout* l)
{
    size_t i;
    if (!l || --l->refs > 0)
        return;
    for (i = 0; i < l->nfields; i++) {
        free(l->fields[i].name);
        if (l->fields[i].ty.t == FT_AGG)
            fl_unref(l->fields[i].ty.lay);
    }
    free(l->fields);
    free(l);
}

// ---- value conversion ----

static int ffi_int(JSContext* ctx, JSValueConst v, int64_t lo, int64_t hi, int64_t* out, const char* what)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a number", what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d == floor(d)) || d < (double)lo || d > (double)hi) {
        JS_ThrowRangeError(ctx, "dyna:ffi: %s must be an integer between %lld and %lld", what, (long long)lo, (long long)hi);
        return -1;
    }
    *out = (int64_t)d;
    return 0;
}

// A 64-bit integer from a bigint (checked to fit exactly) or a safe-integer number.
static int ffi_big(JSContext* ctx, JSValueConst v, int is_signed, uint64_t* out, const char* what)
{
    if (JS_IsBigInt(ctx, v)) {
        int64_t raw;
        JSValue back;
        int same;
        if (JS_ToBigInt64(ctx, &raw, v))
            return -1;
        back = is_signed ? JS_NewBigInt64(ctx, raw) : JS_NewBigUint64(ctx, (uint64_t)raw);
        if (JS_IsException(back))
            return -1;
        same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!same) {
            JS_ThrowRangeError(ctx, "dyna:ffi: %s does not fit in 64 bits", what);
            return -1;
        }
        *out = (uint64_t)raw;
        return 0;
    }
    {
        int64_t n;
        if (ffi_int(ctx, v, is_signed ? -9007199254740991LL : 0, 9007199254740991LL, &n, what))
            return -1;
        *out = (uint64_t)n;
        return 0;
    }
}

// Defines a string property; a failed string allocation is an error, never a stored exception tag.
static int def_cstr(JSContext* ctx, JSValueConst o, const char* key, const char* s, int flags)
{
    JSValue v = JS_NewString(ctx, s);
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, key, v, flags) < 0 ? -1 : 0;
}

// A plain Error with a formatted message.
static JSValue ffi_throw_error(JSContext* ctx, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

static JSValue ffi_throw_error(JSContext* ctx, const char* fmt, ...)
{
    char buf[512];
    va_list ap;
    JSValue e;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    e = JS_NewError(ctx);
    if (JS_IsException(e))
        return e;
    if (def_cstr(ctx, e, "message", buf, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, e);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, e);
}

static JSValue ffi_throw_closed(JSContext* ctx, const char* what)
{
    return JS_ThrowTypeError(ctx, "dyna:ffi: %s is closed", what);
}

static void ffi_wipe(void* p, size_t n)
{
    volatile uint8_t* v = p;
    while (n--)
        *v++ = 0;
}

// ---- shared lifetime tag ----

typedef struct {
    int refs, poisoned, wipe, is_arena, in_flight, ab_deferred;
    uint32_t gen;
    uint8_t* mem;
    size_t len, tracked;
    uint8_t** chunks;
    size_t *chunk_len, *chunk_used;
    size_t nchunks, cur, used_total, cap_total, max_bytes, initial;
} FOwner;

static FOwner* fo_new(void)
{
    FOwner* o = calloc(1, sizeof *o);
    if (o)
        o->refs = 1;
    return o;
}

static void fo_ref(FOwner* o)
{
    o->refs++;
}

static void fo_wipe_mem(FOwner* o)
{
    size_t i;
    if (!o->wipe)
        return;
    if (o->mem)
        ffi_wipe(o->mem, o->len);
    for (i = 0; i < o->nchunks; i++)
        ffi_wipe(o->chunks[i], o->chunk_len[i]);
}

static void fo_unref(FOwner* o)
{
    size_t i;
    if (!o || --o->refs > 0)
        return;
    fo_wipe_mem(o);
    if (o->mem) {
        free(o->mem);
        dyn_nat_untrack(o->tracked);
    }
    for (i = 0; i < o->nchunks; i++) {
        free(o->chunks[i]);
        dyn_nat_untrack(o->chunk_len[i]);
    }
    free(o->chunks);
    free(o->chunk_len);
    free(o->chunk_used);
    free(o);
}

// One tracked, aligned block; align is a power of two.
static void* ffi_block(JSContext* ctx, size_t n, size_t align, int zero)
{
    void* p = NULL;
    if (n > FFI_MAX_BYTES) {
        JS_ThrowRangeError(ctx, "dyna:ffi: allocation is larger than 1 GiB");
        return NULL;
    }
    if (dyn_nat_track(n ? n : 1) < 0) {
        JS_ThrowRangeError(ctx, "dyna:ffi: the native memory limit is reached");
        return NULL;
    }
    if (align < sizeof(void*))
        align = sizeof(void*);
    if (posix_memalign(&p, align, n ? n : 1) != 0 || !p) {
        dyn_nat_untrack(n ? n : 1);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    if (zero)
        memset(p, 0, n ? n : 1);
    return p;
}

// ---- Pointer ----

typedef struct {
    uintptr_t addr;
    size_t len;
    int bounded;
    FOwner* owner;
    uint32_t gen;
} FPtr;

static int fptr_poisoned(const FPtr* p)
{
    return p->owner && (p->owner->poisoned || p->owner->gen != p->gen);
}

static void ffi_ptr_finalizer(JSRuntime* rt, JSValue val)
{
    FPtr* p = JS_GetOpaque(val, ffi_ptr_class);
    (void)rt;
    if (p) {
        fo_unref(p->owner);
        free(p);
    }
}

static const JSClassDef ffi_ptr_def = { "Pointer", .finalizer = ffi_ptr_finalizer };

static JSValue ffi_ptr_make(JSContext* ctx, uintptr_t addr, size_t len, int bounded, FOwner* owner)
{
    JSValue proto = JS_GetClassProto(ctx, ffi_ptr_class), o;
    FPtr* p;
    if (JS_IsException(proto))
        return proto;
    o = JS_NewObjectProtoClass(ctx, proto, ffi_ptr_class);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(o))
        return o;
    p = calloc(1, sizeof *p);
    if (!p) {
        JS_FreeValue(ctx, o);
        return JS_ThrowOutOfMemory(ctx);
    }
    p->addr = addr;
    p->len = len;
    p->bounded = bounded;
    p->owner = owner;
    if (owner) {
        fo_ref(owner);
        p->gen = owner->gen;
    }
    JS_SetOpaque(o, p);
    return o;
}

static FPtr* ffi_ptr_of(JSContext* ctx, JSValueConst v)
{
    return JS_GetOpaque2(ctx, v, ffi_ptr_class);
}

// Checks that [off, off + n) is inside the pointer's known span and returns its address; NULL and an exception if not.
static uint8_t* ffi_ptr_span(JSContext* ctx, const FPtr* p, size_t off, size_t n)
{
    if (p->addr == 0) {
        JS_ThrowTypeError(ctx, "dyna:ffi: the pointer is NULL");
        return NULL;
    }
    if (fptr_poisoned(p)) {
        JS_ThrowTypeError(ctx, "dyna:ffi: the pointer's owner is closed");
        return NULL;
    }
    if (p->bounded && (off > p->len || n > p->len - off)) {
        JS_ThrowRangeError(ctx, "dyna:ffi: access is past the end of the pointer's %zu bytes", p->len);
        return NULL;
    }
    return (uint8_t*)(p->addr + off);
}

static int ffi_off_arg(JSContext* ctx, JSValueConst v, size_t* out)
{
    int64_t n = 0;
    if (!JS_IsUndefined(v) && ffi_int(ctx, v, 0, (int64_t)FFI_MAX_BYTES * 4, &n, "byteOffset"))
        return -1;
    *out = (size_t)n;
    return 0;
}

// ---- memory views: where a pointer, buffer or byte source points ----

typedef struct {
    uint8_t* base;
    size_t avail;
    FOwner* owner;
} FMem;

// Resolves a Pointer, OwnedBuffer, OwnedPointer or (when view_ok) a byte source to `need` bytes at `off`.
static int ffi_mem(JSContext* ctx, JSValueConst v, int writable, int view_ok, size_t off, size_t need, const char* what, FMem* m);

typedef struct {
    FOwner* owner;
    JSRuntime* rt;
    JSValue ab, view;
} FBuf;

typedef struct {
    FPtr* target;
    JSRuntime* rt;
    JSValue ptr_obj;
    JSValue dtor;
    FOwner* owner;
    int released;
} FOwnedPtr;

static int ffi_mem(JSContext* ctx, JSValueConst v, int writable, int view_ok, size_t off, size_t need, const char* what, FMem* m)
{
    FPtr* p;
    m->owner = NULL;
    if ((p = JS_GetOpaque(v, ffi_ptr_class)) != NULL) {
        uint8_t* a = ffi_ptr_span(ctx, p, off, need);
        if (!a)
            return -1;
        m->base = a;
        m->avail = p->bounded ? p->len - off : SIZE_MAX;
        m->owner = p->owner;
        return 0;
    }
    if (JS_GetOpaque(v, ffi_buf_class) != NULL) {
        FBuf* b = dyn_res_native(ctx, v, ffi_buf_class);
        if (!b)
            return -1;
        if (off > b->owner->len || need > b->owner->len - off) {
            JS_ThrowRangeError(ctx, "dyna:ffi: %s is past the end of the buffer's %zu bytes", what, b->owner->len);
            return -1;
        }
        m->base = b->owner->mem + off;
        m->avail = b->owner->len - off;
        m->owner = b->owner;
        return 0;
    }
    if (JS_GetOpaque(v, ffi_optr_class) != NULL) {
        FOwnedPtr* op = dyn_res_native(ctx, v, ffi_optr_class);
        uint8_t* a;
        if (!op)
            return -1;
        a = ffi_ptr_span(ctx, op->target, off, need);
        if (!a)
            return -1;
        m->base = a;
        m->avail = op->target->bounded ? op->target->len - off : SIZE_MAX;
        return 0;
    }
    if (view_ok) {
        uint8_t* data;
        size_t len;
        if (writable) {
            if (dyn_arg_bytes_w(ctx, v, "dyna:ffi", what, &data, &len))
                return -1;
        } else {
            const uint8_t* raw = dyn_arg_raw(ctx, v, "dyna:ffi", what, &len);
            data = (uint8_t*)(uintptr_t)raw;
            if (!data) {
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a Pointer, an OwnedBuffer or a byte source", what);
                return -1;
            }
        }
        if (off > len || need > len - off) {
            JS_ThrowRangeError(ctx, "dyna:ffi: %s is past the end of the %zu byte source", what, len);
            return -1;
        }
        m->base = data + off;
        m->avail = len - off;
        return 0;
    }
    JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a Pointer, an OwnedBuffer or an OwnedPointer", what);
    return -1;
}

#include "ffi-mem.inc.c"
#include "ffi-layout.inc.c"
#include "ffi-call.inc.c"

static const JSCFunctionListEntry ffi_unsafe_funcs[] = {
    JS_CFUNC_DEF("pointerFromAddress", 1, ffi_unsafe_from_address),
    JS_CFUNC_DEF("pointerOf", 1, ffi_unsafe_pointer_of),
    JS_CFUNC_DEF("bindFunction", 2, ffi_unsafe_bind),
};

// An internal class: registered in each runtime but never exported.
static int ffi_register_internal(JSContext* ctx, JSClassID* id, const JSClassDef* def)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (!*id)
        JS_NewClassID(id);
    return JS_IsRegisteredClass(rt, *id) ? 0 : JS_NewClass(rt, *id, def);
}

static int ffi_set_fn(JSContext* ctx, JSModuleDef* m, const char* name, JSCFunction* fn, int len)
{
    return JS_SetModuleExport(ctx, m, name, JS_NewCFunction(ctx, fn, name, len));
}

static int ffi_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto, ctor, nul, ns;
    int bad;
    if (ffi_register_internal(ctx, &ffi_bound_class, &ffi_bound_def) < 0)
        return -1;
    if (dyn_register_plain_class(ctx, m, &ffi_ptr_class, &ffi_ptr_def, ffi_ptr_proto, countof(ffi_ptr_proto), ffi_ptr_ctor, "Pointer") < 0)
        return -1;
    proto = JS_GetClassProto(ctx, ffi_ptr_class);
    ctor = JS_IsException(proto) ? proto : JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    nul = JS_IsException(ctor) ? ctor : ffi_ptr_make(ctx, 0, 0, 0, NULL);
    bad = JS_IsException(ctor) || JS_IsException(nul) || JS_DefinePropertyValueStr(ctx, ctor, "NULL", nul, JS_PROP_ENUMERABLE) < 0;
    JS_FreeValue(ctx, ctor);
    if (bad)
        return -1;
    if (dyn_register_class(ctx, m, &ffi_buf_class, &ffi_buf_def, ffi_buf_proto, countof(ffi_buf_proto), ffi_buf_ctor, "OwnedBuffer") < 0
        || dyn_register_class(ctx, m, &ffi_optr_class, &ffi_optr_def, ffi_optr_proto, countof(ffi_optr_proto), ffi_optr_ctor, "OwnedPointer") < 0
        || dyn_register_class(ctx, m, &ffi_arena_class, &ffi_arena_def, ffi_arena_proto, countof(ffi_arena_proto), ffi_arena_ctor, "FFIArena") < 0
        || dyn_register_plain_class(ctx, m, &ffi_struct_class, &ffi_struct_def, ffi_struct_proto, countof(ffi_struct_proto), ffi_struct_ctor, "StructLayout") < 0
        || dyn_register_plain_class(ctx, m, &ffi_union_class, &ffi_union_def, ffi_union_proto, countof(ffi_union_proto), ffi_union_ctor, "UnionLayout") < 0
        || dyn_register_class(ctx, m, &ffi_cb_class, &ffi_cb_def, ffi_cb_proto, countof(ffi_cb_proto), ffi_cb_ctor, "Callback") < 0
        || dyn_register_class_static(ctx, m, &ffi_lib_class, &ffi_lib_def, ffi_lib_proto, countof(ffi_lib_proto), ffi_lib_static, countof(ffi_lib_static),
               ffi_lib_ctor, "Library")
            < 0)
        return -1;
    if (ffi_set_fn(ctx, m, "alloc", ffi_fn_alloc, 1) < 0 || ffi_set_fn(ctx, m, "cstring", ffi_fn_cstring, 1) < 0 || ffi_set_fn(ctx, m, "sizeof", ffi_fn_sizeof, 1) < 0
        || ffi_set_fn(ctx, m, "alignof", ffi_fn_alignof, 1) < 0 || ffi_set_fn(ctx, m, "copy", ffi_fn_copy, 3) < 0
        || ffi_set_fn(ctx, m, "lastErrno", ffi_fn_last_errno, 0) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "SUFFIX", JS_NewString(ctx,
#ifdef __APPLE__
            ".dylib"
#else
            ".so"
#endif
            ))
        < 0)
        return -1;
    ns = JS_NewObject(ctx);
    if (JS_IsException(ns) || JS_SetPropertyFunctionList(ctx, ns, ffi_unsafe_funcs, countof(ffi_unsafe_funcs)) < 0) {
        JS_FreeValue(ctx, ns);
        return -1;
    }
    return JS_SetModuleExport(ctx, m, "unsafe", ns);
}

int js_nat_init_ffi(JSContext* ctx)
{
    static const char* const names[] = { "Pointer", "OwnedBuffer", "OwnedPointer", "FFIArena", "StructLayout", "UnionLayout", "Callback", "Library", "alloc",
        "cstring", "sizeof", "alignof", "copy", "lastErrno", "SUFFIX", "unsafe" };
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:ffi", ffi_init_module);
    size_t i;
    if (!m)
        return -1;
    for (i = 0; i < countof(names); i++) {
        if (JS_AddModuleExport(ctx, m, names[i]) < 0)
            return -1;
    }
    return 0;
}

#endif
