#include "vec-internal.h"
#include "dyna-arg.h"
#include "cutils.h"
#include "core/vec/veck-muvera.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_VEC)

#include <limits.h>

static int opt_u32_mv(JSContext* ctx, JSValueConst opts, const char* key, uint32_t lo, uint32_t hi, uint32_t def, uint32_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    int64_t val = 0;
    int rc = dyn_arg_int(ctx, v, "muveraEncode", key, (int64_t)lo, (int64_t)hi, &val);
    JS_FreeValue(ctx, v);
    if (rc < 0)
        return -1;
    *out = (uint32_t)val;
    return 0;
}

static JSValue v_muvera_encode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "reps", "kSim", "projDim", "seed", "isQuery", "fillEmpty" };
    (void)this_val;
    if (argc < 3 || argc > 4)
        return JS_ThrowTypeError(ctx, "muveraEncode: expected (vecs, nVecs, dim[, opts])");
    int64_t nv_i = 0, dim_i = 0, seed_i = 0;
    if (dyn_arg_int(ctx, argv[1], "muveraEncode", "nVecs", 0, INT32_MAX, &nv_i) < 0
        || dyn_arg_int(ctx, argv[2], "muveraEncode", "dim", 1, DYN_MUVERA_MAX_DIM, &dim_i) < 0)
        return JS_EXCEPTION;
    dyn_muvera_opts_t o = { (size_t)dim_i, 10u, 4u, 0u, 0u, 0, 0 };
    if (argc == 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        if (dyn_opts_bag(ctx, argc, argv, 3, keys, (int)countof(keys), "muveraEncode") < 0
            || opt_u32_mv(ctx, argv[3], "reps", 1u, DYN_MUVERA_MAX_REPS, 10u, &o.reps) < 0
            || opt_u32_mv(ctx, argv[3], "kSim", 0u, DYN_MUVERA_MAX_KSIM, 4u, &o.k_sim) < 0
            || opt_u32_mv(ctx, argv[3], "projDim", 0u, (uint32_t)dim_i, 0u, &o.proj_dim) < 0
            || dyn_opt_bool(ctx, argv[3], "isQuery", "muveraEncode", &o.is_query) < 0
            || dyn_opt_bool(ctx, argv[3], "fillEmpty", "muveraEncode", &o.fill_empty) < 0)
            return JS_EXCEPTION;
        JSValue sv = JS_GetPropertyStr(ctx, argv[3], "seed");
        if (JS_IsException(sv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(sv)) {
            int src = dyn_arg_int(ctx, sv, "muveraEncode", "seed", 0, DYN_ARG_SAFE_MAX, &seed_i);
            JS_FreeValue(ctx, sv);
            if (src < 0)
                return JS_EXCEPTION;
            o.seed = (uint64_t)seed_i;
        }
    }
    size_t out_dim = dyn_vec_muvera_out_dim(&o);
    if (out_dim == 0u)
        return JS_ThrowRangeError(ctx, "muveraEncode: output dimension exceeds 65536");

    DynTaView v;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "muveraEncode", "vecs", &v) < 0)
        return JS_EXCEPTION;
    size_t need = 0;
    if (DYN_CKD_MUL(&need, (size_t)nv_i, o.dim))
        return JS_ThrowRangeError(ctx, "muveraEncode: input dimensions overflow");
    if (v.n != need)
        return JS_ThrowRangeError(ctx, "muveraEncode: vecs length must equal nVecs * dim");

    void* out_p = NULL;
    JSValue out = vec_new_ta_buf(ctx, JS_TYPED_ARRAY_FLOAT32, out_dim, sizeof(float), &out_p);
    if (JS_IsException(out))
        return JS_EXCEPTION;
    int rc = dyn_vec_muvera_encode((const float*)v.ptr, (size_t)nv_i, &o, (float*)out_p, vec_stop_cb, ctx);
    if (rc == DYN_VEC_EINTR) {
        JS_FreeValue(ctx, out);
        return JS_EXCEPTION;
    }
    if (rc == DYN_VEC_ENOMEM) {
        JS_FreeValue(ctx, out);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (rc == DYN_VEC_ERANGE) {
        JS_FreeValue(ctx, out);
        return JS_ThrowRangeError(ctx, "muveraEncode: vecs contain non-finite value or output overflows float32");
    }
    if (rc != DYN_VEC_OK) {
        JS_FreeValue(ctx, out);
        return JS_ThrowInternalError(ctx, "muveraEncode: failed to encode vectors");
    }
    return out;
}

static const JSCFunctionListEntry vec_muvera_funcs[] = {
    JS_CFUNC_DEF("muveraEncode", 3, v_muvera_encode),
};

int vec_muvera_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, vec_muvera_funcs, (int)countof(vec_muvera_funcs));
}

int vec_muvera_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, vec_muvera_funcs, (int)countof(vec_muvera_funcs));
}

#endif
