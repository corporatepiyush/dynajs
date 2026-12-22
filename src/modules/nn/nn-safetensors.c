#include <errno.h>
#include "../../core/dyn-errstr.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "nn-internal.h"

#define NN_LOAD_OFFLOAD_BYTES (256 * 1024)

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

typedef struct {
    tk_st_file_t* f;
} nn_stf_t;

typedef struct {
    char* path;
    int copy, rc, err, big;
    tk_st_file_t* f;
} nn_load_t;

static JSClassID nn_stf_class_id;

static void nn_stf_dispose(void* p)
{
    nn_stf_t* s = (nn_stf_t*)p;
    tk_st_file_release(s->f);
    free(s);
}

static const JSClassDef nn_stf_class = {
    "SafeTensors",
    .finalizer = dyn_res_finalizer,
};

tk_st_file_t* nn_st_file_of(JSContext* ctx, JSValueConst v, DynResource** res)
{
    DynResource* r = dyn_res_get(ctx, v, nn_stf_class_id);
    if (!r)
        return NULL;
    if (res)
        *res = r;
    return ((nn_stf_t*)r->native)->f;
}

static int nn_st_tensor_dtype(int sd)
{
    switch (sd) {
    case TK_ST_F32:
        return TK_F32;
    case TK_ST_F16:
        return TK_F16;
    case TK_ST_BF16:
        return TK_BF16;
    case TK_ST_I8:
        return TK_I8;
    default:
        return 0;
    }
}

static void nn_load_free(nn_load_t* j)
{
    if (!j)
        return;
    free(j->path);
    tk_st_file_release(j->f);
    free(j);
}

static JSValue nn_load_entry(JSContext* ctx, void* arg)
{
    nn_load_t* j = (nn_load_t*)arg;
    JSValue r;
    nn_stf_t* s;
    int off = j->big && dyn_fiber_any();
    j->rc = DYN_OFFLOAD_IF_(off, 2, tk_st_file_open(j->path, j->copy, &j->f, &j->err));
    if (j->rc == TK_OK) {
        s = (nn_stf_t*)calloc(1, sizeof *s);
        if (!s) {
            r = JS_ThrowOutOfMemory(ctx);
        } else {
            s->f = j->f;
            j->f = NULL;
            r = dyn_res_wrap(ctx, JS_UNDEFINED, nn_stf_class_id, s, nn_stf_dispose);
        }
    } else if (j->rc == TK_ENOMEM) {
        r = JS_ThrowOutOfMemory(ctx);
    } else if (j->rc == TK_EINVAL) {
        r = JS_ThrowInternalError(ctx, "nn.loadSafetensors: cannot read '%s': %s", j->path, j->err ? dyn_errstr(j->err) : "not a regular file");
    } else {
        r = JS_ThrowSyntaxError(ctx, "nn.loadSafetensors: invalid safetensors file '%s': %s", j->path, tk_st_strerror(j->rc));
    }
    nn_load_free(j);
    return r;
}

static const char* const nn_load_keys[] = { "copy" };

static JSValue nn_load(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    nn_load_t* j;
    const char* s;
    size_t len;
    int copy = 0;
    JSValue p;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0])) {
        JS_ThrowTypeError(ctx, "nn.loadSafetensors(path, opts?): path must be a string");
        return nn_rejected(ctx);
    }
    if (dyn_opts_bag(ctx, argc, argv, 1, nn_load_keys, (int)countof(nn_load_keys), "nn.loadSafetensors")
        || (argc > 1 && JS_IsObject(argv[1]) && dyn_opt_bool(ctx, argv[1], "copy", "nn.loadSafetensors", &copy)))
        return nn_rejected(ctx);
    s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return nn_rejected(ctx);
    if (len == 0 || memchr(s, 0, len)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "nn.loadSafetensors: path must be a non-empty string without NUL bytes");
        return nn_rejected(ctx);
    }
    j = (nn_load_t*)calloc(1, sizeof *j);
    if (!j) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return nn_rejected(ctx);
    }
    j->path = (char*)malloc(len + 1);
    if (!j->path) {
        JS_FreeCString(ctx, s);
        free(j);
        JS_ThrowOutOfMemory(ctx);
        return nn_rejected(ctx);
    }
    memcpy(j->path, s, len + 1);
    JS_FreeCString(ctx, s);
    j->copy = copy;
    {
        struct stat sb;
        j->big = stat(j->path, &sb) == 0 && sb.st_size >= NN_LOAD_OFFLOAD_BYTES;
    }
    p = dyn_fiber_start(ctx, nn_load_entry, j);
    if (JS_IsException(p)) {
        nn_load_free(j);
        return nn_rejected(ctx);
    }
    return p;
}

static nn_stf_t* nn_stf_this(JSContext* ctx, JSValueConst v)
{
    return (nn_stf_t*)dyn_res_native(ctx, v, nn_stf_class_id);
}

static JSValue nn_stf_names(JSContext* ctx, JSValueConst this_val)
{
    nn_stf_t* s = nn_stf_this(ctx, this_val);
    const tk_st_t* st;
    JSValue a;
    size_t i;
    if (!s)
        return JS_EXCEPTION;
    st = tk_st_file_st(s->f);
    a = JS_NewArray(ctx);
    if (JS_IsException(a))
        return a;
    for (i = 0; i < tk_st_count(st); i++) {
        const tk_st_tensor_t* t = tk_st_at(st, i);
        JSValue name = JS_NewStringLen(ctx, t->name, t->name_len);
        if (JS_IsException(name) || JS_DefinePropertyValueUint32(ctx, a, (uint32_t)i, name, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, a);
            return JS_EXCEPTION;
        }
    }
    return a;
}

static JSValue nn_stf_metadata(JSContext* ctx, JSValueConst this_val)
{
    nn_stf_t* s = nn_stf_this(ctx, this_val);
    const tk_st_t* st;
    JSValue o;
    size_t i;
    if (!s)
        return JS_EXCEPTION;
    st = tk_st_file_st(s->f);
    o = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(o))
        return o;
    for (i = 0; i < tk_st_meta_count(st); i++) {
        const char *k, *v;
        size_t kl, vl;
        JSValue vv;
        JSAtom at;
        (void)tk_st_meta_at(st, i, &k, &kl, &v, &vl);
        vv = JS_NewStringLen(ctx, v, vl);
        if (JS_IsException(vv)) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        {
            JSValue kv = JS_NewStringLen(ctx, k, kl);
            at = JS_IsException(kv) ? JS_ATOM_NULL : JS_ValueToAtom(ctx, kv);
            JS_FreeValue(ctx, kv);
        }
        if (at == JS_ATOM_NULL) {
            JS_FreeValue(ctx, vv);
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValue(ctx, o, at, vv, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(ctx, at);
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        JS_FreeAtom(ctx, at);
    }
    return o;
}

static JSValue nn_stf_bytes(JSContext* ctx, JSValueConst this_val)
{
    nn_stf_t* s = nn_stf_this(ctx, this_val);
    size_t n = 0;
    if (!s)
        return JS_EXCEPTION;
    (void)tk_st_file_bytes(s->f, &n);
    return JS_NewFloat64(ctx, (double)n);
}

static const tk_st_tensor_t* nn_stf_lookup(JSContext* ctx, nn_stf_t* s, JSValueConst v, const char* fn, int need)
{
    const char* name;
    size_t len;
    const tk_st_tensor_t* t;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "SafeTensors.%s: name must be a string", fn);
        return NULL;
    }
    name = JS_ToCStringLen(ctx, &len, v);
    if (!name)
        return NULL;
    t = tk_st_find(tk_st_file_st(s->f), name, len);
    if (!t && need)
        JS_ThrowRangeError(ctx, "SafeTensors.%s: no tensor named '%s'", fn, name);
    JS_FreeCString(ctx, name);
    return t;
}

static JSValue nn_stf_shape_array(JSContext* ctx, const tk_st_tensor_t* t)
{
    JSValue a = JS_NewArray(ctx);
    int i;
    if (JS_IsException(a))
        return a;
    for (i = 0; i < t->ndim; i++)
        if (JS_DefinePropertyValueUint32(ctx, a, (uint32_t)i, JS_NewFloat64(ctx, (double)t->shape[i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, a);
            return JS_EXCEPTION;
        }
    return a;
}

static JSValue nn_stf_has(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    nn_stf_t* s = nn_stf_this(ctx, this_val);
    const tk_st_tensor_t* t;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SafeTensors.has: name is required");
    t = nn_stf_lookup(ctx, s, argv[0], "has", 0);
    if (!t && JS_HasException(ctx))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, t != NULL);
}

static JSValue nn_stf_info(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    nn_stf_t* s = nn_stf_this(ctx, this_val);
    const tk_st_tensor_t* t;
    JSValue o, v;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SafeTensors.info: name is required");
    t = nn_stf_lookup(ctx, s, argv[0], "info", 0);
    if (!t)
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    // each value is handed to o before the next is made, so a failure leaves nothing unowned
    v = JS_NewString(ctx, tk_st_dtype_name(t->dtype));
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, o, "dtype", v, JS_PROP_C_W_E) < 0)
        goto fail;
    v = nn_stf_shape_array(ctx, t);
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, o, "shape", v, JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, o, "byteLength", JS_NewFloat64(ctx, (double)(t->end - t->begin)), JS_PROP_C_W_E) < 0)
        goto fail;
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static JSValue nn_stf_tensor(JSContext* ctx, nn_stf_t* s, const tk_st_tensor_t* t, const char* fn)
{
    int dt = nn_st_tensor_dtype(t->dtype), i;
    size_t shape[TK_MAXDIM];
    if (!dt)
        return JS_ThrowTypeError(ctx, "SafeTensors.%s: dtype %s has no Tensor representation (f32, f16, bf16 and i8 do); read it with info() only", fn, tk_st_dtype_name(t->dtype));
    for (i = 0; i < t->ndim; i++) {
        if (t->shape[i] > (uint64_t)SIZE_MAX / 2)
            return JS_ThrowRangeError(ctx, "SafeTensors.%s: a dimension is too large", fn);
        shape[i] = (size_t)t->shape[i];
    }
    return nn_alias(ctx, dt, t->ndim, shape, tk_st_data(tk_st_file_st(s->f), t), (size_t)(t->end - t->begin), s->f);
}

static JSValue nn_stf_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    nn_stf_t* s = nn_stf_this(ctx, this_val);
    const tk_st_tensor_t* t;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SafeTensors.get: name is required");
    t = nn_stf_lookup(ctx, s, argv[0], "get", 1);
    if (!t)
        return JS_EXCEPTION;
    return nn_stf_tensor(ctx, s, t, "get");
}

static JSValue nn_stf_all(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    nn_stf_t* s = nn_stf_this(ctx, this_val);
    const tk_st_t* st;
    JSValue o;
    size_t i;
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    st = tk_st_file_st(s->f);
    o = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(o))
        return o;
    for (i = 0; i < tk_st_count(st); i++) {
        const tk_st_tensor_t* t = tk_st_at(st, i);
        JSValue tv, kv;
        JSAtom at;
        if (!nn_st_tensor_dtype(t->dtype))
            continue;
        tv = nn_stf_tensor(ctx, s, t, "tensors");
        if (JS_IsException(tv)) {
            JS_FreeValue(ctx, o);
            return tv;
        }
        kv = JS_NewStringLen(ctx, t->name, t->name_len);
        at = JS_IsException(kv) ? JS_ATOM_NULL : JS_ValueToAtom(ctx, kv);
        JS_FreeValue(ctx, kv);
        if (at == JS_ATOM_NULL) {
            JS_FreeValue(ctx, tv);
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValue(ctx, o, at, tv, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(ctx, at);
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        JS_FreeAtom(ctx, at);
    }
    return o;
}

static JSValue nn_stf_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "SafeTensors cannot be constructed: use nn.loadSafetensors(path)");
}

static const JSCFunctionListEntry nn_stf_proto[] = {
    JS_CFUNC_DEF("has", 1, nn_stf_has),
    JS_CFUNC_DEF("info", 1, nn_stf_info),
    JS_CFUNC_DEF("get", 1, nn_stf_get),
    JS_CFUNC_DEF("tensors", 0, nn_stf_all),
    JS_CGETSET_DEF("names", nn_stf_names, NULL),
    JS_CGETSET_DEF("metadata", nn_stf_metadata, NULL),
    JS_CGETSET_DEF("byteLength", nn_stf_bytes, NULL),
};

int nn_st_init(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class(ctx, m, &nn_stf_class_id, &nn_stf_class, nn_stf_proto, (int)countof(nn_stf_proto), nn_stf_ctor, "SafeTensors") < 0)
        return -1;
    return JS_SetModuleExport(ctx, m, "loadSafetensors", JS_NewCFunction(ctx, nn_load, "loadSafetensors", 1));
}

int nn_st_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExport(ctx, m, "SafeTensors") < 0 || JS_AddModuleExport(ctx, m, "loadSafetensors") < 0 ? -1 : 0;
}

#endif
