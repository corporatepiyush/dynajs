#include "vec-internal.h"
#include "dyna-arg.h"
#include "cutils.h"
#include "core/vec/veck-rerank.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_VEC)

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

int vec_stop_cb(void* arg)
{
    return JS_CheckInterrupt((JSContext*)arg) != 0;
}

JSValue vec_new_ta_buf(JSContext* ctx, JSTypedArrayEnum kind, size_t n, size_t bpe, void** ptr_out)
{
    if (bpe > 0 && n > (size_t)INT32_MAX / bpe)
        return JS_ThrowRangeError(ctx, "dyna:vec: output buffer too large");
    JSValue len = JS_NewFloat64(ctx, (double)n);
    JSValue arr = JS_NewTypedArray(ctx, 1, &len, kind);
    JS_FreeValue(ctx, len);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    if (n > 0u) {
        size_t off = 0, bytes = 0, el = 0, ab_sz = 0;
        JSValue buf = JS_GetTypedArrayBuffer(ctx, arr, &off, &bytes, &el);
        if (JS_IsException(buf)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        uint8_t* p = JS_GetArrayBuffer(ctx, &ab_sz, buf);
        JS_FreeValue(ctx, buf);
        if (!p || off > ab_sz || bytes > ab_sz - off) {
            JS_FreeValue(ctx, arr);
            return JS_ThrowInternalError(ctx, "dyna:vec: typed array alloc failed");
        }
        *ptr_out = p + off;
    } else {
        *ptr_out = NULL;
    }
    return arr;
}

static JSValue vec_maxsim_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc != 5)
        return JS_ThrowTypeError(ctx, "maxSim: expected (q, d, nq, nd, dim)");
    int64_t nq_i = 0, nd_i = 0, dim_i = 0;
    if (dyn_arg_int(ctx, argv[2], "maxSim", "nq", 0, INT32_MAX, &nq_i) < 0
        || dyn_arg_int(ctx, argv[3], "maxSim", "nd", 0, INT32_MAX, &nd_i) < 0
        || dyn_arg_int(ctx, argv[4], "maxSim", "dim", 0, DYN_VEC_MAX_DIM, &dim_i) < 0)
        return JS_EXCEPTION;
    size_t nq = (size_t)nq_i, nd = (size_t)nd_i, dim = (size_t)dim_i;
    size_t qn = 0, dn = 0;
    if (DYN_CKD_MUL(&qn, nq, dim) || DYN_CKD_MUL(&dn, nd, dim))
        return JS_ThrowRangeError(ctx, "maxSim: dimensions overflow");
    DynTaView q, d;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "maxSim", "q", &q) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "maxSim", "d", &d) < 0)
        return JS_EXCEPTION;
    if (q.n != qn || d.n != dn)
        return JS_ThrowRangeError(ctx, "maxSim: buffer length mismatch");
    double score = 0.0;
    int rc = dyn_vec_maxsim((const float*)q.ptr, nq, (const float*)d.ptr, nd, dim, &score, vec_stop_cb, ctx);
    if (rc == DYN_VEC_EINTR)
        return JS_EXCEPTION;
    if (rc != DYN_VEC_OK)
        return JS_ThrowRangeError(ctx, "maxSim: invalid arguments");
    return JS_NewFloat64(ctx, score);
}

static JSValue vec_maxsim_batch_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc != 5)
        return JS_ThrowTypeError(ctx, "maxSimBatch: expected (q, docs, docLens, nq, dim)");
    int64_t nq_i = 0, dim_i = 0;
    if (dyn_arg_int(ctx, argv[3], "maxSimBatch", "nq", 0, INT32_MAX, &nq_i) < 0
        || dyn_arg_int(ctx, argv[4], "maxSimBatch", "dim", 0, DYN_VEC_MAX_DIM, &dim_i) < 0)
        return JS_EXCEPTION;
    size_t nq = (size_t)nq_i, dim = (size_t)dim_i, qn = 0;
    if (DYN_CKD_MUL(&qn, nq, dim))
        return JS_ThrowRangeError(ctx, "maxSimBatch: dimensions overflow");
    DynTaView q, docs, dlens;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "maxSimBatch", "q", &q) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "maxSimBatch", "docs", &docs) < 0
        || dyn_ta_view(ctx, argv[2], DYN_TA_U32 | DYN_TA_NO_SAB, "maxSimBatch", "docLens", &dlens) < 0)
        return JS_EXCEPTION;
    if (q.n != qn)
        return JS_ThrowRangeError(ctx, "maxSimBatch: q length must equal nq * dim");
    size_t total_docs = 0;
    const uint32_t* lp = (const uint32_t*)dlens.ptr;
    for (size_t i = 0; i < dlens.n; i++) {
        if ((i & 4095u) == 0u && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        size_t dv = 0;
        if (DYN_CKD_MUL(&dv, (size_t)lp[i], dim) || DYN_CKD_ADD(&total_docs, total_docs, dv))
            return JS_ThrowRangeError(ctx, "maxSimBatch: docLens overflow");
    }
    if (docs.n != total_docs)
        return JS_ThrowRangeError(ctx, "maxSimBatch: docs length must match sum(docLens) * dim");
    void* out_p = NULL;
    JSValue out = vec_new_ta_buf(ctx, JS_TYPED_ARRAY_FLOAT32, dlens.n, sizeof(float), &out_p);
    if (JS_IsException(out))
        return JS_EXCEPTION;
    int rc = dyn_vec_maxsim_batch((const float*)q.ptr, nq, (const float*)docs.ptr, lp, dlens.n, dim,
        (float*)out_p, vec_stop_cb, ctx);
    if (rc != DYN_VEC_OK) {
        JS_FreeValue(ctx, out);
        return rc == DYN_VEC_EINTR ? JS_EXCEPTION : JS_ThrowRangeError(ctx, "maxSimBatch: invalid arguments");
    }
    return out;
}

static int bigint_to_u64_exact(JSContext* ctx, JSValueConst e, const char* fn, uint64_t* out)
{
    int64_t s = 0;
    if (JS_ToBigInt64(ctx, &s, e) < 0)
        return -1;
    JSValue back = JS_NewBigUint64(ctx, (uint64_t)s);
    if (JS_IsException(back))
        return -1;
    int same = JS_StrictEq(ctx, back, e);
    JS_FreeValue(ctx, back);
    if (!same) {
        JS_ThrowRangeError(ctx, "%s: bigint id must be in [0, 2^64 - 1]", fn);
        return -1;
    }
    *out = (uint64_t)s;
    return 0;
}

static int read_id_list(JSContext* ctx, JSValueConst v, const char* fn, uint64_t** out_ids, size_t* out_n)
{
    *out_ids = NULL;
    *out_n = 0;
    if (JS_IsArray(ctx, v)) {
        JSValue lv = JS_GetPropertyStr(ctx, v, "length");
        if (JS_IsException(lv))
            return -1;
        uint32_t len = 0;
        if (JS_ToUint32(ctx, &len, lv) < 0) {
            JS_FreeValue(ctx, lv);
            return -1;
        }
        JS_FreeValue(ctx, lv);
        if (len == 0u)
            return 0;
        size_t bytes = 0;
        if (len > DYN_VEC_MAX_SIZE || DYN_CKD_MUL(&bytes, (size_t)len, sizeof(uint64_t))) {
            JS_ThrowRangeError(ctx, "%s: list too long", fn);
            return -1;
        }
        uint64_t* ids = (uint64_t*)malloc(bytes);
        if (!ids) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (uint32_t i = 0; i < len; i++) {
            if ((i & 1023u) == 0u && JS_CheckInterrupt(ctx)) {
                free(ids);
                return -1;
            }
            JSValue e = JS_GetPropertyUint32(ctx, v, i);
            if (JS_IsException(e)) {
                free(ids);
                return -1;
            }
            if (JS_IsBigInt(ctx, e)) {
                int rc = bigint_to_u64_exact(ctx, e, fn, &ids[i]);
                JS_FreeValue(ctx, e);
                if (rc < 0) {
                    free(ids);
                    return -1;
                }
            } else if (JS_IsNumber(e)) {
                double d = 0.0;
                if (JS_ToFloat64(ctx, &d, e) < 0 || !isfinite(d) || d != floor(d) || d < 0.0 || d > 9007199254740991.0) {
                    JS_FreeValue(ctx, e);
                    free(ids);
                    JS_ThrowRangeError(ctx, "%s: list id must be a non-negative integer", fn);
                    return -1;
                }
                JS_FreeValue(ctx, e);
                ids[i] = (uint64_t)d;
            } else {
                JS_FreeValue(ctx, e);
                free(ids);
                JS_ThrowTypeError(ctx, "%s: list id must be a number or bigint", fn);
                return -1;
            }
        }
        *out_ids = ids;
        *out_n = (size_t)len;
        return 0;
    }
    JSValue info_buf = JS_UNDEFINED;
    double off_d = 0.0, len_d = 0.0;
    int vtype = -1;
    int vr = JS_GetViewInfo(ctx, v, &info_buf, &off_d, &len_d, &vtype);
    if (vr > 0)
        JS_FreeValue(ctx, info_buf);
    if (vr < 0)
        return -1;
    if (vr > 0 && vtype == JS_TYPED_ARRAY_UINT32) {
        DynTaView tv;
        if (dyn_ta_view(ctx, v, DYN_TA_U32 | DYN_TA_NO_SAB, fn, "list", &tv) < 0)
            return -1;
        if (tv.n == 0u)
            return 0;
        size_t bytes = 0;
        if (DYN_CKD_MUL(&bytes, tv.n, sizeof(uint64_t))) {
            JS_ThrowRangeError(ctx, "%s: list too long", fn);
            return -1;
        }
        uint64_t* ids = (uint64_t*)malloc(bytes);
        if (!ids) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        const uint32_t* p = (const uint32_t*)tv.ptr;
        for (size_t i = 0; i < tv.n; i++)
            ids[i] = (uint64_t)p[i];
        *out_ids = ids;
        *out_n = tv.n;
        return 0;
    }
    if (vr > 0 && vtype == JS_TYPED_ARRAY_BIG_UINT64) {
        size_t off = 0, bytes = 0, bpe = 0, ab_sz = 0;
        JSValue buf = JS_GetTypedArrayBuffer(ctx, v, &off, &bytes, &bpe);
        if (JS_IsException(buf))
            return -1;
        if (JS_IsSharedArrayBuffer(buf)) {
            JS_FreeValue(ctx, buf);
            JS_ThrowTypeError(ctx, "%s: list must not be a SharedArrayBuffer view", fn);
            return -1;
        }
        uint8_t* base = JS_GetArrayBuffer(ctx, &ab_sz, buf);
        JS_FreeValue(ctx, buf);
        if (!base || off > ab_sz || bytes > ab_sz - off) {
            JS_ThrowTypeError(ctx, "%s: list buffer is detached or out of bounds", fn);
            return -1;
        }
        size_t n = bytes / 8u;
        if (n == 0u)
            return 0;
        uint64_t* ids = (uint64_t*)malloc(n * sizeof(uint64_t));
        if (!ids) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(ids, base + off, n * sizeof(uint64_t));
        *out_ids = ids;
        *out_n = n;
        return 0;
    }
    JS_ThrowTypeError(ctx, "%s: each list must be an Array, Uint32Array, or BigUint64Array", fn);
    return -1;
}

static JSValue vec_rrf_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "k", "limit", "weights" };
    (void)this_val;
    if (argc < 1 || argc > 2)
        return JS_ThrowTypeError(ctx, "rrf: expected (lists[, opts])");
    if (!JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "rrf: lists must be an array");
    double k = 60.0;
    size_t limit = 0u;
    JSValue weights_v = JS_UNDEFINED;
    if (argc == 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (dyn_opts_bag(ctx, argc, argv, 1, keys, (int)countof(keys), "rrf") < 0)
            return JS_EXCEPTION;
        JSValue kv = JS_GetPropertyStr(ctx, argv[1], "k");
        if (JS_IsException(kv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(kv)) {
            int rc = dyn_arg_num(ctx, kv, "rrf", "k", &k);
            JS_FreeValue(ctx, kv);
            if (rc < 0)
                return JS_EXCEPTION;
            if (k <= 0.0)
                return JS_ThrowRangeError(ctx, "rrf: k must be > 0");
        }
        JSValue lv = JS_GetPropertyStr(ctx, argv[1], "limit");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(lv)) {
            int64_t lim = 0;
            int rc = dyn_arg_int(ctx, lv, "rrf", "limit", 0, INT32_MAX, &lim);
            JS_FreeValue(ctx, lv);
            if (rc < 0)
                return JS_EXCEPTION;
            limit = (size_t)lim;
        }
        weights_v = JS_GetPropertyStr(ctx, argv[1], "weights");
        if (JS_IsException(weights_v))
            return JS_EXCEPTION;
    }
    JSValue len_v = JS_GetPropertyStr(ctx, argv[0], "length");
    if (JS_IsException(len_v)) {
        JS_FreeValue(ctx, weights_v);
        return JS_EXCEPTION;
    }
    uint32_t n_lists = 0;
    if (JS_ToUint32(ctx, &n_lists, len_v) < 0) {
        JS_FreeValue(ctx, len_v);
        JS_FreeValue(ctx, weights_v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, len_v);
    if (n_lists > 65536u) {
        JS_FreeValue(ctx, weights_v);
        return JS_ThrowRangeError(ctx, "rrf: too many lists");
    }

    double* weights = NULL;
    JSValue ret = JS_EXCEPTION;
    uint64_t** lists = NULL;
    size_t* lens = NULL;
    uint32_t built = 0;
    dyn_vec_rrf_hit_t* hits = NULL;
    size_t out_len = 0;

    if (!JS_IsUndefined(weights_v) && !JS_IsNull(weights_v)) {
        if (!JS_IsArray(ctx, weights_v)) {
            JS_ThrowTypeError(ctx, "rrf: weights must be an array of numbers");
            goto done;
        }
        JSValue wl_v = JS_GetPropertyStr(ctx, weights_v, "length");
        uint32_t wl = 0;
        if (JS_IsException(wl_v) || JS_ToUint32(ctx, &wl, wl_v) < 0) {
            JS_FreeValue(ctx, wl_v);
            goto done;
        }
        JS_FreeValue(ctx, wl_v);
        if (wl != n_lists) {
            JS_ThrowRangeError(ctx, "rrf: weights length must match lists length");
            goto done;
        }
        if (n_lists > 0u) {
            weights = (double*)malloc((size_t)n_lists * sizeof(double));
            if (!weights) { JS_ThrowOutOfMemory(ctx); goto done; }
            for (uint32_t i = 0; i < n_lists; i++) {
                JSValue e = JS_GetPropertyUint32(ctx, weights_v, i);
                if (JS_IsException(e))
                    goto done;
                int rc = dyn_arg_num(ctx, e, "rrf", "weights[i]", &weights[i]);
                JS_FreeValue(ctx, e);
                if (rc < 0)
                    goto done;
                if (weights[i] < 0.0) {
                    JS_ThrowRangeError(ctx, "rrf: weights must be >= 0");
                    goto done;
                }
            }
        }
    }
    if (n_lists > 0u) {
        lists = (uint64_t**)calloc(n_lists, sizeof(uint64_t*));
        lens = (size_t*)calloc(n_lists, sizeof(size_t));
        if (!lists || !lens) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        for (uint32_t i = 0; i < n_lists; i++) {
            JSValue lv = JS_GetPropertyUint32(ctx, argv[0], i);
            if (JS_IsException(lv))
                goto done;
            int rc = read_id_list(ctx, lv, "rrf", &lists[i], &lens[i]);
            JS_FreeValue(ctx, lv);
            if (rc < 0)
                goto done;
            built = i + 1u;
        }
    }
    int rc = dyn_vec_rrf((const uint64_t* const*)lists, lens, (size_t)n_lists, weights, k, limit,
        &hits, &out_len, vec_stop_cb, ctx);
    if (rc != DYN_VEC_OK) {
        if (rc != DYN_VEC_EINTR)
            rc == DYN_VEC_ENOMEM ? JS_ThrowOutOfMemory(ctx) : JS_ThrowRangeError(ctx, "rrf: invalid arguments");
        goto done;
    }
    {
        void *idp = NULL, *scp = NULL;
        JSValue ids_arr = vec_new_ta_buf(ctx, JS_TYPED_ARRAY_BIG_UINT64, out_len, sizeof(uint64_t), &idp);
        if (JS_IsException(ids_arr))
            goto done;
        JSValue sc_arr = vec_new_ta_buf(ctx, JS_TYPED_ARRAY_FLOAT64, out_len, sizeof(double), &scp);
        if (JS_IsException(sc_arr)) {
            JS_FreeValue(ctx, ids_arr);
            goto done;
        }
        uint64_t* id_out = (uint64_t*)idp;
        double* sc_out = (double*)scp;
        if (out_len > 0u && (!id_out || !sc_out)) {
            JS_FreeValue(ctx, ids_arr);
            JS_FreeValue(ctx, sc_arr);
            JS_ThrowInternalError(ctx, "dyna:vec: null output buffer");
            goto done;
        }
        for (size_t i = 0; i < out_len; i++) {
            id_out[i] = hits[i].id;
            sc_out[i] = hits[i].score;
        }
        JSValue res = JS_NewObject(ctx);
        if (JS_IsException(res)) {
            JS_FreeValue(ctx, ids_arr);
            JS_FreeValue(ctx, sc_arr);
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, res, "ids", ids_arr, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, sc_arr);
            JS_FreeValue(ctx, res);
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, res, "scores", sc_arr, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, res);
            goto done;
        }
        ret = res;
    }
done:
    free(hits);
    if (lists) {
        for (uint32_t i = 0; i < built; i++)
            free(lists[i]);
    }
    free(lists);
    free(lens);
    free(weights);
    JS_FreeValue(ctx, weights_v);
    return ret;
}

static const JSCFunctionListEntry vec_rerank_funcs[] = {
    JS_CFUNC_DEF("maxSim", 5, vec_maxsim_js),
    JS_CFUNC_DEF("maxSimBatch", 5, vec_maxsim_batch_js),
    JS_CFUNC_DEF("rrf", 1, vec_rrf_js),
};

int vec_rerank_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, vec_rerank_funcs, (int)countof(vec_rerank_funcs));
}

int vec_rerank_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, vec_rerank_funcs, (int)countof(vec_rerank_funcs));
}

#endif
