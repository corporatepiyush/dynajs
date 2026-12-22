#include "nn-internal.h"
#include "dyna-arg.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#include <assert.h>

static int check_opt_f32_seq(JSContext* ctx, JSValueConst v, const char* fn, const char* key, int* has, DynTaView* out)
{
    *has = 0;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (dyn_ta_view(ctx, v, DYN_TA_F32 | DYN_TA_NO_SAB, fn, key, out) < 0)
        return -1;
    *has = 1;
    return 0;
}

static JSValue nn_op_gru_step(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc != 9)
        return JS_ThrowTypeError(ctx, "gruStep: expected (hOut, x, hPrev, wIh, wHh, bIh, bHh, inputDim, hiddenDim)");
    int64_t id_i = 0, hd_i = 0;
    if (dyn_arg_int(ctx, argv[7], "gruStep", "inputDim", 1, INT32_MAX, &id_i) < 0
        || dyn_arg_int(ctx, argv[8], "gruStep", "hiddenDim", 1, INT32_MAX, &hd_i) < 0)
        return JS_EXCEPTION;
    size_t id = (size_t)id_i, hd = (size_t)hd_i, g3 = 0, wih_n = 0, whh_n = 0;
    if (DYN_CKD_MUL(&g3, hd, 3u) || DYN_CKD_MUL(&wih_n, g3, id) || DYN_CKD_MUL(&whh_n, g3, hd))
        return JS_ThrowRangeError(ctx, "gruStep: dimensions overflow");

    DynTaView ho, x, hp, wih, whh, bih = { 0 }, bhh = { 0 };
    int has_bih = 0, has_bhh = 0;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "gruStep", "hOut", &ho) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "gruStep", "x", &x) < 0
        || dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_NO_SAB, "gruStep", "hPrev", &hp) < 0
        || dyn_ta_view(ctx, argv[3], DYN_TA_F32 | DYN_TA_NO_SAB, "gruStep", "wIh", &wih) < 0
        || dyn_ta_view(ctx, argv[4], DYN_TA_F32 | DYN_TA_NO_SAB, "gruStep", "wHh", &whh) < 0
        || check_opt_f32_seq(ctx, argv[5], "gruStep", "bIh", &has_bih, &bih) < 0
        || check_opt_f32_seq(ctx, argv[6], "gruStep", "bHh", &has_bhh, &bhh) < 0)
        return JS_EXCEPTION;
    if (ho.n != hd || x.n != id || hp.n != hd || wih.n != wih_n || whh.n != whh_n
        || (has_bih && bih.n != g3) || (has_bhh && bhh.n != g3))
        return JS_ThrowRangeError(ctx, "gruStep: buffer length mismatch");
    if ((dyn_ta_overlap(&ho, &hp) && ho.base != hp.base)
        || dyn_ta_overlap(&ho, &x) || dyn_ta_overlap(&ho, &wih) || dyn_ta_overlap(&ho, &whh)
        || (has_bih && dyn_ta_overlap(&ho, &bih)) || (has_bhh && dyn_ta_overlap(&ho, &bhh)))
        return JS_ThrowRangeError(ctx, "gruStep: illegal buffer overlap");

    const tk_kern_t* kern = tk_kern_best();
    const tk_ops_t* ops = tk_ops_best();
    assert(kern && ops);
    int rc = tk_gru_step(kern, ops, (float*)ho.ptr, (const float*)x.ptr, (const float*)hp.ptr,
        (const float*)wih.ptr, (const float*)whh.ptr,
        has_bih ? (const float*)bih.ptr : NULL, has_bhh ? (const float*)bhh.ptr : NULL, id, hd);
    if (rc != TK_OK)
        return rc == TK_ENOMEM ? JS_ThrowOutOfMemory(ctx) : JS_ThrowRangeError(ctx, "gruStep: invalid arguments");
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_lstm_step(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc != 11)
        return JS_ThrowTypeError(ctx, "lstmStep: expected (hOut, cOut, x, hPrev, cPrev, wIh, wHh, bIh, bHh, inputDim, hiddenDim)");
    int64_t id_i = 0, hd_i = 0;
    if (dyn_arg_int(ctx, argv[9], "lstmStep", "inputDim", 1, INT32_MAX, &id_i) < 0
        || dyn_arg_int(ctx, argv[10], "lstmStep", "hiddenDim", 1, INT32_MAX, &hd_i) < 0)
        return JS_EXCEPTION;
    size_t id = (size_t)id_i, hd = (size_t)hd_i, g4 = 0, wih_n = 0, whh_n = 0;
    if (DYN_CKD_MUL(&g4, hd, 4u) || DYN_CKD_MUL(&wih_n, g4, id) || DYN_CKD_MUL(&whh_n, g4, hd))
        return JS_ThrowRangeError(ctx, "lstmStep: dimensions overflow");

    DynTaView ho, co, x, hp, cp, wih, whh, bih = { 0 }, bhh = { 0 };
    int has_bih = 0, has_bhh = 0;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "lstmStep", "hOut", &ho) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_WRITE, "lstmStep", "cOut", &co) < 0
        || dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_NO_SAB, "lstmStep", "x", &x) < 0
        || dyn_ta_view(ctx, argv[3], DYN_TA_F32 | DYN_TA_NO_SAB, "lstmStep", "hPrev", &hp) < 0
        || dyn_ta_view(ctx, argv[4], DYN_TA_F32 | DYN_TA_NO_SAB, "lstmStep", "cPrev", &cp) < 0
        || dyn_ta_view(ctx, argv[5], DYN_TA_F32 | DYN_TA_NO_SAB, "lstmStep", "wIh", &wih) < 0
        || dyn_ta_view(ctx, argv[6], DYN_TA_F32 | DYN_TA_NO_SAB, "lstmStep", "wHh", &whh) < 0
        || check_opt_f32_seq(ctx, argv[7], "lstmStep", "bIh", &has_bih, &bih) < 0
        || check_opt_f32_seq(ctx, argv[8], "lstmStep", "bHh", &has_bhh, &bhh) < 0)
        return JS_EXCEPTION;
    if (ho.n != hd || co.n != hd || x.n != id || hp.n != hd || cp.n != hd || wih.n != wih_n || whh.n != whh_n
        || (has_bih && bih.n != g4) || (has_bhh && bhh.n != g4))
        return JS_ThrowRangeError(ctx, "lstmStep: buffer length mismatch");
    if (dyn_ta_overlap(&ho, &co)
        || (dyn_ta_overlap(&ho, &hp) && ho.base != hp.base)
        || (dyn_ta_overlap(&co, &cp) && co.base != cp.base)
        || dyn_ta_overlap(&ho, &cp) || dyn_ta_overlap(&co, &hp)
        || dyn_ta_overlap(&ho, &x) || dyn_ta_overlap(&co, &x)
        || dyn_ta_overlap(&ho, &wih) || dyn_ta_overlap(&co, &wih)
        || dyn_ta_overlap(&ho, &whh) || dyn_ta_overlap(&co, &whh)
        || (has_bih && (dyn_ta_overlap(&ho, &bih) || dyn_ta_overlap(&co, &bih)))
        || (has_bhh && (dyn_ta_overlap(&ho, &bhh) || dyn_ta_overlap(&co, &bhh))))
        return JS_ThrowRangeError(ctx, "lstmStep: illegal buffer overlap");

    const tk_kern_t* kern = tk_kern_best();
    const tk_ops_t* ops = tk_ops_best();
    assert(kern && ops);
    int rc = tk_lstm_step(kern, ops, (float*)ho.ptr, (float*)co.ptr,
        (const float*)x.ptr, (const float*)hp.ptr, (const float*)cp.ptr,
        (const float*)wih.ptr, (const float*)whh.ptr,
        has_bih ? (const float*)bih.ptr : NULL, has_bhh ? (const float*)bhh.ptr : NULL, id, hd);
    if (rc != TK_OK)
        return rc == TK_ENOMEM ? JS_ThrowOutOfMemory(ctx) : JS_ThrowRangeError(ctx, "lstmStep: invalid arguments");
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_ctc_greedy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "blank" };
    (void)this_val;
    if (argc < 3 || argc > 4)
        return JS_ThrowTypeError(ctx, "ctcGreedyDecode: expected (probs, steps, vocab[, opts])");
    int64_t steps_i = 0, vocab_i = 0, blank_i = 0;
    if (dyn_arg_int(ctx, argv[1], "ctcGreedyDecode", "steps", 0, INT32_MAX, &steps_i) < 0
        || dyn_arg_int(ctx, argv[2], "ctcGreedyDecode", "vocab", 1, INT32_MAX, &vocab_i) < 0)
        return JS_EXCEPTION;
    if (argc == 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        if (dyn_opts_bag(ctx, argc, argv, 3, keys, (int)countof(keys), "ctcGreedyDecode") < 0)
            return JS_EXCEPTION;
        JSValue bv = JS_GetPropertyStr(ctx, argv[3], "blank");
        if (JS_IsException(bv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(bv)) {
            int rc = dyn_arg_int(ctx, bv, "ctcGreedyDecode", "blank", 0, vocab_i - 1, &blank_i);
            JS_FreeValue(ctx, bv);
            if (rc < 0)
                return JS_EXCEPTION;
        }
    }
    size_t steps = (size_t)steps_i, vocab = (size_t)vocab_i, total = 0;
    if (DYN_CKD_MUL(&total, steps, vocab))
        return JS_ThrowRangeError(ctx, "ctcGreedyDecode: steps * vocab overflows");
    DynTaView probs;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "ctcGreedyDecode", "probs", &probs) < 0)
        return JS_EXCEPTION;
    if (probs.n != total)
        return JS_ThrowRangeError(ctx, "ctcGreedyDecode: probs length must equal steps * vocab");
    uint32_t stk[256];
    uint32_t* tmp = stk;
    size_t cap = 256u, out_len = 0;
    JSValue arr = JS_EXCEPTION;
    int rc = tk_ctc_greedy((const float*)probs.ptr, steps, vocab, (uint32_t)blank_i, tmp, cap, &out_len);
    while (rc == TK_ERANGE && cap < steps) {
        size_t ncap = (cap > steps / 2u) ? steps : cap * 2u;
        size_t nbytes = 0;
        if (DYN_CKD_MUL(&nbytes, ncap, sizeof(uint32_t))) {
            arr = JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        uint32_t* next = (uint32_t*)malloc(nbytes);
        if (!next) {
            arr = JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        if (tmp != stk)
            free(tmp);
        tmp = next;
        cap = ncap;
        rc = tk_ctc_greedy((const float*)probs.ptr, steps, vocab, (uint32_t)blank_i, tmp, cap, &out_len);
    }
    if (rc != TK_OK) {
        arr = JS_ThrowRangeError(ctx, "ctcGreedyDecode: invalid arguments");
        goto done;
    }
    {
        uint8_t* raw = NULL;
        arr = nn_new_typed(ctx, JS_TYPED_ARRAY_UINT32, out_len, &raw);
        if (!JS_IsException(arr) && out_len > 0)
            memcpy(raw, tmp, out_len * sizeof(uint32_t));
    }
done:
    if (tmp != stk)
        free(tmp);
    return arr;
}

static const JSCFunctionListEntry nn_seq_funcs[] = {
    JS_CFUNC_DEF("gruStep", 9, nn_op_gru_step),
    JS_CFUNC_DEF("lstmStep", 11, nn_op_lstm_step),
    JS_CFUNC_DEF("ctcGreedyDecode", 3, nn_op_ctc_greedy),
};

int nn_seq_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, nn_seq_funcs, (int)countof(nn_seq_funcs));
}

int nn_seq_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, nn_seq_funcs, (int)countof(nn_seq_funcs));
}

#endif
