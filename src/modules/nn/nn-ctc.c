#include "nn-internal.h"
#include "dyna-arg.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

static int nn_ctc_stop(void* arg)
{
    return JS_CheckInterrupt((JSContext*)arg) != 0;
}

static JSValue nn_op_ctc_beam(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "blank", "beamWidth" };
    (void)this_val;
    if (argc < 3 || argc > 4)
        return JS_ThrowTypeError(ctx, "ctcBeamDecode: expected (logProbs, steps, vocab[, opts])");
    int64_t steps_i = 0, vocab_i = 0, blank_i = 0, beam_i = 4;
    if (dyn_arg_int(ctx, argv[1], "ctcBeamDecode", "steps", 0, INT32_MAX, &steps_i) < 0
        || dyn_arg_int(ctx, argv[2], "ctcBeamDecode", "vocab", 0, INT32_MAX, &vocab_i) < 0)
        return JS_EXCEPTION;
    if (argc == 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        if (dyn_opts_bag(ctx, argc, argv, 3, keys, (int)countof(keys), "ctcBeamDecode") < 0)
            return JS_EXCEPTION;
        JSValue bv = JS_GetPropertyStr(ctx, argv[3], "blank");
        if (JS_IsException(bv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(bv)) {
            int rc = dyn_arg_int(ctx, bv, "ctcBeamDecode", "blank", 0, INT32_MAX, &blank_i);
            JS_FreeValue(ctx, bv);
            if (rc < 0)
                return JS_EXCEPTION;
        }
        JSValue bw = JS_GetPropertyStr(ctx, argv[3], "beamWidth");
        if (JS_IsException(bw))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(bw)) {
            int rc = dyn_arg_int(ctx, bw, "ctcBeamDecode", "beamWidth", 1, 64, &beam_i);
            JS_FreeValue(ctx, bw);
            if (rc < 0)
                return JS_EXCEPTION;
        }
    }
    DynTaView lp;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "ctcBeamDecode", "logProbs", &lp) < 0)
        return JS_EXCEPTION;
    size_t steps = (size_t)steps_i, vocab = (size_t)vocab_i, need = 0;
    if (DYN_CKD_MUL(&need, steps, vocab))
        return JS_ThrowRangeError(ctx, "ctcBeamDecode: dimensions overflow");
    if (lp.n != need)
        return JS_ThrowRangeError(ctx, "ctcBeamDecode: logProbs length mismatch");
    if (steps > 0u && vocab > 0u && (size_t)blank_i >= vocab)
        return JS_ThrowRangeError(ctx, "ctcBeamDecode: blank out of range");

    uint32_t* ids = NULL;
    size_t out_len = 0u, ids_bytes = 0u;
    double score = 0.0;
    if (steps > 0u && vocab > 0u) {
        if (DYN_CKD_MUL(&ids_bytes, steps, sizeof(uint32_t)))
            return JS_ThrowRangeError(ctx, "ctcBeamDecode: dimensions overflow");
        ids = (uint32_t*)malloc(ids_bytes);
        if (!ids)
            return JS_ThrowOutOfMemory(ctx);
    }
    int rc = tk_ctc_beam((const float*)lp.ptr, steps, vocab, (uint32_t)blank_i, (size_t)beam_i,
        ids, steps, &out_len, &score, nn_ctc_stop, ctx);
    if (rc == TK_ECANCEL) {
        free(ids);
        return JS_EXCEPTION;
    }
    if (rc != TK_OK) {
        free(ids);
        return rc == TK_ENOMEM ? JS_ThrowOutOfMemory(ctx) : JS_ThrowRangeError(ctx, "ctcBeamDecode: invalid arguments");
    }

    uint8_t* raw = NULL;
    JSValue arr = nn_new_typed(ctx, JS_TYPED_ARRAY_UINT32, out_len, &raw);
    if (JS_IsException(arr)) {
        free(ids);
        return JS_EXCEPTION;
    }
    if (out_len > 0u && ids)
        memcpy(raw, ids, out_len * sizeof(uint32_t));
    free(ids);

    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, arr);
        return JS_EXCEPTION;
    }
    if (JS_SetPropertyStr(ctx, obj, "ids", arr) < 0
        || JS_SetPropertyStr(ctx, obj, "score", JS_NewFloat64(ctx, score)) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static const JSCFunctionListEntry nn_ctc_funcs[] = {
    JS_CFUNC_DEF("ctcBeamDecode", 3, nn_op_ctc_beam),
};

int nn_ctc_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, nn_ctc_funcs, (int)countof(nn_ctc_funcs));
}

int nn_ctc_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, nn_ctc_funcs, (int)countof(nn_ctc_funcs));
}

#endif
