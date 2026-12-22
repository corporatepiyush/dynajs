#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-linear.h"

MDS_DEFINE_VAL_STORE_OPS(mds_hp_ops, lin, mds_heap_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_mmh_ops, lin, mds_mmh_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_ixh_ops, lin, mds_ixh_compact(s));
static int mds_hp_val_open(void* st) { return mds_heap_validate_open((lin_store_t*)st); }
static int mds_mmh_val_open(void* st) { return mds_mmh_validate_open((lin_store_t*)st); }
static int mds_ixh_val_open(void* st) { return mds_ixh_validate_open((lin_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_hp_cid;
static JSClassID mds_mmh_cid;
static JSClassID mds_ixh_cid;

static int mds_hp_parse_count(JSContext* ctx, int argc, JSValueConst* argv, uint64_t avail, uint64_t* out, const char* who)
{
    if (argc < 1 || JS_IsUndefined(argv[0])) {
        *out = avail;
        return 0;
    }
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, argv[0]) < 0)
        return -1;
    if (isnan(d)) {
        *out = 0u;
        return 0;
    }
    if (d < 0.0) {
        JS_ThrowRangeError(ctx, "%s: count must be >= 0", who);
        return -1;
    }
    double fl = floor(d);
    *out = (fl >= (double)avail) ? avail : (uint64_t)fl;
    return 0;
}

// =========================================================================
// Heap (partitioned natural binary heap with async pushMany / topN / toSortedArray)
// =========================================================================

static JSValue mds_hp_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Heap: expected a single options object");
    uint64_t cap = 0u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "Heap: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Heap") < 0)
            return JS_EXCEPTION;
        JSValue cv = mds_js_get_own_prop(ctx, argv[0], "capacity");
        if (JS_IsException(cv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(cv)) {
            double d = 0.0;
            if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &d, cv) < 0
                || !isfinite(d) || d < 0.0 || d != floor(d) || d > 16777216.0) {
                JS_FreeValue(ctx, cv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "Heap: invalid capacity");
            }
            cap = (uint64_t)d;
        }
        JS_FreeValue(ctx, cv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    lin_store_t* st = NULL;
    int rc = mds_hp_ops_create_st(MDS_KIND_HEAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Heap");
    rc = mds_heap_init(st, cap);
    if (rc != MDS_OK) {
        (void)lin_store_close(st);
        return mds_js_throw(ctx, rc, "Heap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)lin_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_hp_ops;
    obj->kind = MDS_KIND_HEAP;
    return dyn_res_wrap(ctx, new_target, mds_hp_cid, obj, mds_js_common_dispose);
}

static JSValue mds_hp_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_HEAP, mds_hp_cid, &mds_hp_ops, mds_hp_ops_open_st, mds_hp_val_open, "Heap.open");
}

static inline void mds_hp_js_release_dval(lin_store_t* st, uint32_t* bp, lin_dval_t dv)
{
    if (!lin_dval_is_ref(dv))
        return;
    lin_dval_release(st, dv);
    if (bp && *bp != MDS_INVALID_ID) {
        const lin_part_entry_t* pe = lin_store_part_entry_const(st, *bp);
        if (!pe || (pe->flags & LIN_PART_FREE) != 0u) {
            *bp = MDS_INVALID_ID;
            lin_store_mark_meta_dirty(st);
        }
    }
}

static JSValue mds_hp_push_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 1, "Heap.push");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Heap.push: value required");
    lin_dval_t dv = lin_dval_undef();
    if (mds_hp_ops_js_to_dval(ctx, o->st, mds_heap_blob_part_ptr(o->st), argv[0], &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_heap_push(o->st, dv);
    if (rc != MDS_OK) {
        mds_hp_js_release_dval(o->st, mds_heap_blob_part_ptr(o->st), dv);
        return mds_js_throw(ctx, rc, "Heap.push");
    }
    return JS_NewFloat64(ctx, (double)((const mds_heap_smeta_t*)lin_store_smeta_const(o->st))->len);
}

typedef struct {
    lin_store_t* st;
    lin_dval_t* vals;
    size_t n;
    uint64_t new_len;
    int done;
    int pad0;
} mds_hp_pm_t;

static void mds_hp_pm_release_vals(lin_store_t* st, lin_dval_t* vals, size_t n)
{
    if (!st || !vals)
        return;
    uint32_t* bp = mds_heap_blob_part_ptr(st);
    for (size_t i = 0; i < n; i++)
        mds_hp_js_release_dval(st, bp, vals[i]);
}

static void mds_hp_pm_work(mds_async_job_t* job)
{
    mds_hp_pm_t* u = (mds_hp_pm_t*)job->udata;
    job->err = mds_heap_push_many(job->obj->st, u->vals, u->n);
    if (job->err == MDS_OK)
        u->new_len = ((const mds_heap_smeta_t*)lin_store_smeta_const(job->obj->st))->len;
    else
        mds_hp_pm_release_vals(job->obj->st, u->vals, u->n);
    u->done = 1;
}

static JSValue mds_hp_pm_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_hp_pm_t* u = (mds_hp_pm_t*)job->udata;
    return JS_NewFloat64(ctx, (double)u->new_len);
}

static void mds_hp_pm_free(mds_async_job_t* job)
{
    mds_hp_pm_t* u = (mds_hp_pm_t*)job->udata;
    if (u) {
        if (!u->done && u->st && u->vals)
            mds_hp_pm_release_vals(u->st, u->vals, u->n);
        free(u->vals);
        free(u);
    }
}

static JSValue mds_hp_push_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 1, "Heap.pushMany");
    if (!o)
        return JS_EXCEPTION;
    if (lin_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "Heap.pushMany");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Heap.pushMany: source required");
    size_t n = 0u;
    mds_hp_pm_t* u = (mds_hp_pm_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->st = o->st;
    if (JS_GetBufferKind(argv[0]) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0.0, blen = 0.0;
        int vtype = 0;
        int vi = JS_GetViewInfo(ctx, argv[0], &ab, &off, &blen, &vtype);
        if (vi <= 0) {
            free(u);
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "Heap.pushMany: invalid TypedArray");
        }
        size_t total = 0u;
        uint8_t* ptr = JS_GetArrayBuffer(ctx, &total, ab);
        int is_sab = JS_IsSharedArrayBuffer(ab);
        JS_FreeValue(ctx, ab);
        if (is_sab || !ptr || off + blen > (double)total) {
            free(u);
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "Heap.pushMany: invalid TypedArray");
        }
        size_t esz = 0u;
        switch (vtype) {
        case JS_TYPED_ARRAY_FLOAT64:
            esz = sizeof(double);
            break;
        case JS_TYPED_ARRAY_FLOAT32:
            esz = sizeof(float);
            break;
        case JS_TYPED_ARRAY_INT32:
            esz = sizeof(int32_t);
            break;
        case JS_TYPED_ARRAY_UINT32:
            esz = sizeof(uint32_t);
            break;
        default:
            free(u);
            return JS_ThrowTypeError(ctx, "Heap.pushMany: unsupported TypedArray");
        }
        n = (size_t)blen / esz;
        lin_dval_t* dst = (lin_dval_t*)malloc((n ? n : 1u) * sizeof(lin_dval_t));
        if (!dst) {
            free(u);
            return JS_ThrowOutOfMemory(ctx);
        }
        u->vals = dst;
        if (n > 0u && ptr) {
            const uint8_t* src = ptr + (size_t)off;
            switch (vtype) {
            case JS_TYPED_ARRAY_FLOAT64: {
                for (size_t i = 0; i < n; i++) {
                    double dv = 0.0;
                    memcpy(&dv, src + i * sizeof(double), sizeof(double));
                    dst[i] = lin_dval_f64(dv);
                }
                break;
            }
            case JS_TYPED_ARRAY_FLOAT32: {
                for (size_t i = 0; i < n; i++) {
                    float fv = 0.0f;
                    memcpy(&fv, src + i * sizeof(float), sizeof(float));
                    dst[i] = lin_dval_f64((double)fv);
                }
                break;
            }
            case JS_TYPED_ARRAY_INT32: {
                for (size_t i = 0; i < n; i++) {
                    int32_t iv = 0;
                    memcpy(&iv, src + i * sizeof(int32_t), sizeof(int32_t));
                    dst[i] = lin_dval_f64((double)iv);
                }
                break;
            }
            default: {
                for (size_t i = 0; i < n; i++) {
                    uint32_t uv = 0u;
                    memcpy(&uv, src + i * sizeof(uint32_t), sizeof(uint32_t));
                    dst[i] = lin_dval_f64((double)uv);
                }
                break;
            }
            }
        }
        u->n = n;
    } else if (JS_IsArray(ctx, argv[0])) {
        JSValue lv = JS_GetPropertyStr(ctx, argv[0], "length");
        int64_t len = 0;
        int lrc = JS_ToInt64(ctx, &len, lv);
        JS_FreeValue(ctx, lv);
        if (lrc < 0 || len < 0) {
            free(u);
            return JS_EXCEPTION;
        }
        n = (size_t)len;
        if (n > SIZE_MAX / sizeof(lin_dval_t) || n > SIZE_MAX / sizeof(JSValue)) {
            free(u);
            return JS_ThrowOutOfMemory(ctx);
        }
        // Snapshot all JS elements first so mutating getters cannot clear/close store mid-encoding
        u->vals = (lin_dval_t*)calloc(n ? n : 1u, sizeof(lin_dval_t));
        if (!u->vals) {
            free(u);
            return JS_ThrowOutOfMemory(ctx);
        }
        if (n > 0u) {
            JSValue* raw = (JSValue*)calloc(n, sizeof(JSValue));
            if (!raw) {
                free(u->vals);
                free(u);
                return JS_ThrowOutOfMemory(ctx);
            }
            for (size_t i = 0; i < n; i++) {
                raw[i] = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
                if (JS_IsException(raw[i])) {
                    for (size_t j = 0; j < i; j++)
                        JS_FreeValue(ctx, raw[j]);
                    free(raw);
                    free(u->vals);
                    free(u);
                    return JS_EXCEPTION;
                }
            }
            if (!o->st) {
                for (size_t i = 0; i < n; i++)
                    JS_FreeValue(ctx, raw[i]);
                free(raw);
                free(u->vals);
                free(u);
                return mds_js_throw(ctx, MDS_ERR_CLOSED, "Heap.pushMany");
            }
            uint32_t* bp = mds_heap_blob_part_ptr(o->st);
            for (size_t i = 0; i < n; i++) {
                if (mds_hp_ops_js_to_dval(ctx, o->st, bp, raw[i], &u->vals[i]) < 0) {
                    for (size_t k = i; k < n; k++)
                        JS_FreeValue(ctx, raw[k]);
                    free(raw);
                    mds_hp_pm_release_vals(o->st, u->vals, i);
                    free(u->vals);
                    free(u);
                    return JS_EXCEPTION;
                }
                JS_FreeValue(ctx, raw[i]);
            }
            free(raw);
        }
        u->n = n;
    } else {
        free(u);
        return JS_ThrowTypeError(ctx, "Heap.pushMany: array or TypedArray required");
    }
    return mds_js_submit_job(ctx, tv, mds_hp_cid, 1, mds_hp_pm_work, mds_hp_pm_finish,
        mds_hp_pm_free, u, "Heap.pushMany");
}

static JSValue mds_hp_pop_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 1, "Heap.pop");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = mds_heap_pop(o->st, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Heap.pop");
    if (!ok)
        return JS_UNDEFINED;
    JSValue v = mds_hp_ops_dval_to_js(ctx, o->st, dv);
    mds_hp_js_release_dval(o->st, mds_heap_blob_part_ptr(o->st), dv);
    return v;
}

static JSValue mds_hp_pop_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 1, "Heap.popMany");
    if (!o)
        return JS_EXCEPTION;
    uint64_t avail = ((const mds_heap_smeta_t*)lin_store_smeta_const(o->st))->len;
    uint64_t cnt = 0u;
    if (mds_hp_parse_count(ctx, argc, argv, avail, &cnt, "Heap.popMany") < 0)
        return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (uint64_t i = 0; i < cnt; i++) {
        lin_dval_t dv = lin_dval_undef();
        int ok = 0;
        int rc = mds_heap_pop(o->st, &dv, &ok);
        if (rc != MDS_OK) {
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, "Heap.popMany");
        }
        if (!ok)
            break;
        JSValue v = mds_hp_ops_dval_to_js(ctx, o->st, dv);
        mds_hp_js_release_dval(o->st, mds_heap_blob_part_ptr(o->st), dv);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue mds_hp_peek_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 0, "Heap.peek");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = mds_heap_peek(o->st, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Heap.peek");
    return ok ? mds_hp_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_hp_push_pop_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 1, "Heap.pushPop");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Heap.pushPop: value required");
    lin_dval_t dv = lin_dval_undef(), out = lin_dval_undef();
    if (mds_hp_ops_js_to_dval(ctx, o->st, mds_heap_blob_part_ptr(o->st), argv[0], &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_heap_push_pop(o->st, dv, &out);
    if (rc != MDS_OK) {
        mds_hp_js_release_dval(o->st, mds_heap_blob_part_ptr(o->st), dv);
        return mds_js_throw(ctx, rc, "Heap.pushPop");
    }
    JSValue v = mds_hp_ops_dval_to_js(ctx, o->st, out);
    mds_hp_js_release_dval(o->st, mds_heap_blob_part_ptr(o->st), out);
    return v;
}

static JSValue mds_hp_replace_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 1, "Heap.replace");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Heap.replace: value required");
    lin_dval_t dv = lin_dval_undef(), out = lin_dval_undef();
    int had = 0;
    if (mds_hp_ops_js_to_dval(ctx, o->st, mds_heap_blob_part_ptr(o->st), argv[0], &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_heap_replace(o->st, dv, &out, &had);
    if (rc != MDS_OK) {
        mds_hp_js_release_dval(o->st, mds_heap_blob_part_ptr(o->st), dv);
        return mds_js_throw(ctx, rc, "Heap.replace");
    }
    if (!had)
        return JS_UNDEFINED;
    JSValue v = mds_hp_ops_dval_to_js(ctx, o->st, out);
    mds_hp_js_release_dval(o->st, mds_heap_blob_part_ptr(o->st), out);
    return v;
}

typedef struct {
    size_t k;
    lin_dval_t* out;
    size_t n;
    int reverse;
    int pad0;
} mds_hp_top_t;

static void mds_hp_top_work(mds_async_job_t* job)
{
    mds_hp_top_t* u = (mds_hp_top_t*)job->udata;
    job->err = mds_heap_top_n(job->obj->st, u->k, u->reverse, &u->out, &u->n);
}

static JSValue mds_hp_top_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_hp_top_t* u = (mds_hp_top_t*)job->udata;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (size_t i = 0; i < u->n; i++) {
        JSValue v = mds_hp_ops_dval_to_js(ctx, job->obj->st, u->out[i]);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static void mds_hp_top_free(mds_async_job_t* job)
{
    mds_hp_top_t* u = (mds_hp_top_t*)job->udata;
    if (u) {
        free(u->out);
        free(u);
    }
}

static JSValue mds_hp_top_n_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Heap.topN: k required");
    double dk = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &dk, argv[0]) < 0
        || isnan(dk) || dk < 0.0 || (isfinite(dk) && dk != floor(dk)))
        return JS_ThrowRangeError(ctx, "Heap.topN: k must be >= 0");
    mds_hp_top_t* u = (mds_hp_top_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->k = (!isfinite(dk) || dk > 9007199254740991.0) ? SIZE_MAX : (size_t)dk;
    u->reverse = 0;
    return mds_js_submit_job(ctx, tv, mds_hp_cid, 0, mds_hp_top_work, mds_hp_top_finish,
        mds_hp_top_free, u, "Heap.topN");
}

static JSValue mds_hp_sorted_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    mds_hp_top_t* u = (mds_hp_top_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->k = SIZE_MAX;
    u->reverse = (argc >= 1 && JS_ToBool(ctx, argv[0]) > 0) ? 1 : 0;
    return mds_js_submit_job(ctx, tv, mds_hp_cid, 0, mds_hp_top_work, mds_hp_top_finish,
        mds_hp_top_free, u, "Heap.toSortedArray");
}

static JSValue mds_hp_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 1, "Heap.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_heap_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "Heap.clear");
}

static JSValue mds_hp_len_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_hp_cid, 0, "Heap");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)((const mds_heap_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_hp_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_hp_cid, "Heap.persist");
}
static JSValue mds_hp_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_hp_cid, "Heap.verify");
}
static JSValue mds_hp_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_hp_cid, "Heap.evictCold");
}
static JSValue mds_hp_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_hp_cid, "Heap.compact");
}
static JSValue mds_hp_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_hp_cid, "Heap.stats");
}

static const JSCFunctionListEntry mds_hp_proto[] = {
    JS_CFUNC_DEF("push", 1, mds_hp_push_fn),
    JS_CFUNC_DEF("pushMany", 1, mds_hp_push_many_fn),
    JS_CFUNC_DEF("pop", 0, mds_hp_pop_fn),
    JS_CFUNC_DEF("popMany", 1, mds_hp_pop_many_fn),
    JS_CFUNC_DEF("peek", 0, mds_hp_peek_fn),
    JS_CFUNC_DEF("pushPop", 1, mds_hp_push_pop_fn),
    JS_CFUNC_DEF("replace", 1, mds_hp_replace_fn),
    JS_CFUNC_DEF("topN", 1, mds_hp_top_n_fn),
    JS_CFUNC_DEF("toSortedArray", 1, mds_hp_sorted_fn),
    JS_CFUNC_DEF("clear", 0, mds_hp_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_hp_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_hp_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_hp_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_hp_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_hp_stats_fn),
    JS_CGETSET_DEF("size", mds_hp_len_get, NULL),
    JS_CGETSET_DEF("length", mds_hp_len_get, NULL),
};

static const JSCFunctionListEntry mds_hp_static[] = {
    JS_CFUNC_DEF("open", 1, mds_hp_open_fn),
};

// =========================================================================
// MinMaxHeap
// =========================================================================

static JSValue mds_mmh_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "MinMaxHeap: expected a single options object");
    uint64_t cap = 0u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "MinMaxHeap: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "MinMaxHeap") < 0)
            return JS_EXCEPTION;
        JSValue cv = mds_js_get_own_prop(ctx, argv[0], "capacity");
        if (JS_IsException(cv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(cv)) {
            double d = 0.0;
            if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &d, cv) < 0
                || !isfinite(d) || d < 0.0 || d != floor(d) || d > 16777216.0) {
                JS_FreeValue(ctx, cv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "MinMaxHeap: invalid capacity");
            }
            cap = (uint64_t)d;
        }
        JS_FreeValue(ctx, cv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    lin_store_t* st = NULL;
    int rc = mds_hp_ops_create_st(MDS_KIND_MINMAXHEAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "MinMaxHeap");
    rc = mds_mmh_init(st, cap);
    if (rc != MDS_OK) {
        (void)lin_store_close(st);
        return mds_js_throw(ctx, rc, "MinMaxHeap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)lin_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_mmh_ops;
    obj->kind = MDS_KIND_MINMAXHEAP;
    return dyn_res_wrap(ctx, new_target, mds_mmh_cid, obj, mds_js_common_dispose);
}

static JSValue mds_mmh_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_MINMAXHEAP, mds_mmh_cid, &mds_mmh_ops, mds_mmh_ops_open_st, mds_mmh_val_open, "MinMaxHeap.open");
}

static JSValue mds_mmh_push_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmh_cid, 1, "MinMaxHeap.push");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MinMaxHeap.push: priority required");
    double pr = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &pr, argv[0]) < 0 || isnan(pr))
        return JS_ThrowRangeError(ctx, "MinMaxHeap.push: priority must be a non-NaN number");
    JSValueConst vv = (argc >= 2 && !JS_IsUndefined(argv[1])) ? argv[1] : argv[0];
    lin_dval_t dv = lin_dval_undef();
    if (mds_hp_ops_js_to_dval(ctx, o->st, mds_mmh_blob_part_ptr(o->st), vv, &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_mmh_push(o->st, pr, dv);
    if (rc != MDS_OK) {
        mds_hp_js_release_dval(o->st, mds_mmh_blob_part_ptr(o->st), dv);
        return mds_js_throw(ctx, rc, "MinMaxHeap.push");
    }
    return JS_DupValue(ctx, tv);
}

typedef struct {
    lin_store_t* st;
    double* prios;
    lin_dval_t* vals;
    size_t n;
    uint64_t new_len;
    int done;
    int pad0;
} mds_mmh_pm_t;

static void mds_mmh_pm_work(mds_async_job_t* job)
{
    mds_mmh_pm_t* u = (mds_mmh_pm_t*)job->udata;
    job->err = mds_mmh_push_many(job->obj->st, u->prios, u->vals, u->n);
    if (job->err == MDS_OK)
        u->new_len = ((const mds_heap_smeta_t*)lin_store_smeta_const(job->obj->st))->len;
    else
        mds_hp_pm_release_vals(job->obj->st, u->vals, u->n);
    u->done = 1;
}

static JSValue mds_mmh_pm_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_mmh_pm_t* u = (mds_mmh_pm_t*)job->udata;
    return JS_NewFloat64(ctx, (double)u->new_len);
}

static void mds_mmh_pm_free(mds_async_job_t* job)
{
    mds_mmh_pm_t* u = (mds_mmh_pm_t*)job->udata;
    if (u) {
        if (!u->done && u->st && u->vals)
            mds_hp_pm_release_vals(u->st, u->vals, u->n);
        free(u->prios);
        free(u->vals);
        free(u);
    }
}

static JSValue mds_mmh_push_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmh_cid, 1, "MinMaxHeap.pushMany");
    if (!o)
        return JS_EXCEPTION;
    if (lin_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "MinMaxHeap.pushMany");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MinMaxHeap.pushMany: priorities required");
    double* prios = NULL;
    size_t n = 0u;
    if (mds_js_extract_f64_array(ctx, argv[0], &prios, &n, "MinMaxHeap.pushMany") < 0)
        return JS_EXCEPTION;
    for (size_t i = 0; i < n; i++) {
        if (__builtin_expect(isnan(prios[i]), 0)) {
            free(prios);
            return JS_ThrowRangeError(ctx, "MinMaxHeap.pushMany: priority must not be NaN");
        }
    }
    lin_dval_t* vals = n ? (lin_dval_t*)malloc(n * sizeof(lin_dval_t)) : NULL;
    if (n && !vals) {
        free(prios);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (!JS_IsArray(ctx, argv[1])) {
            free(prios);
            free(vals);
            return JS_ThrowTypeError(ctx, "MinMaxHeap.pushMany: values must be an array");
        }
        JSValue lvv = JS_GetPropertyStr(ctx, argv[1], "length");
        int64_t vn = 0;
        int lrc = JS_ToInt64(ctx, &vn, lvv);
        JS_FreeValue(ctx, lvv);
        if (lrc < 0 || vn < 0 || (size_t)vn != n) {
            free(prios);
            free(vals);
            return JS_ThrowRangeError(ctx, "MinMaxHeap.pushMany: priorities and values length mismatch");
        }
        if (n > 0u) {
            if (n > SIZE_MAX / sizeof(JSValue)) {
                free(prios);
                free(vals);
                return JS_ThrowOutOfMemory(ctx);
            }
            JSValue* raw = (JSValue*)calloc(n, sizeof(JSValue));
            if (!raw) {
                free(prios);
                free(vals);
                return JS_ThrowOutOfMemory(ctx);
            }
            JSValue* fast = NULL;
            uint32_t fast_n = 0u;
            int has_fast = JS_GetFastArray(ctx, argv[1], &fast, &fast_n);
            for (size_t i = 0; i < n; i++) {
                if (has_fast && i < (size_t)fast_n
                    && (JS_IsNumber(fast[i]) || JS_IsString(fast[i]) || JS_IsBool(fast[i])
                        || JS_IsNull(fast[i]) || JS_IsUndefined(fast[i]))) {
                    raw[i] = JS_DupValue(ctx, fast[i]);
                } else {
                    raw[i] = JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
                    if (__builtin_expect(JS_IsException(raw[i]), 0)) {
                        for (size_t j = 0; j < i; j++)
                            JS_FreeValue(ctx, raw[j]);
                        free(raw);
                        free(prios);
                        free(vals);
                        return JS_EXCEPTION;
                    }
                    has_fast = JS_GetFastArray(ctx, argv[1], &fast, &fast_n);
                }
            }
            if (!o->st) {
                for (size_t i = 0; i < n; i++)
                    JS_FreeValue(ctx, raw[i]);
                free(raw);
                free(prios);
                free(vals);
                return mds_js_throw(ctx, MDS_ERR_CLOSED, "MinMaxHeap.pushMany");
            }
            uint32_t* bp = mds_mmh_blob_part_ptr(o->st);
            for (size_t i = 0; i < n; i++) {
                int ok = mds_hp_ops_js_to_dval(ctx, o->st, bp, raw[i], &vals[i]);
                JS_FreeValue(ctx, raw[i]);
                if (__builtin_expect(ok < 0, 0)) {
                    for (size_t k = i + 1u; k < n; k++)
                        JS_FreeValue(ctx, raw[k]);
                    free(raw);
                    mds_hp_pm_release_vals(o->st, vals, i);
                    free(prios);
                    free(vals);
                    return JS_EXCEPTION;
                }
            }
            free(raw);
        }
    } else {
        for (size_t i = 0; i < n; i++)
            vals[i] = lin_dval_f64(prios[i]);
    }
    mds_mmh_pm_t* u = (mds_mmh_pm_t*)calloc(1, sizeof(*u));
    if (!u) {
        mds_hp_pm_release_vals(o->st, vals, n);
        free(prios);
        free(vals);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->st = o->st;
    u->prios = prios;
    u->vals = vals;
    u->n = n;
    return mds_js_submit_job(ctx, tv, mds_mmh_cid, 1, mds_mmh_pm_work, mds_mmh_pm_finish,
        mds_mmh_pm_free, u, "MinMaxHeap.pushMany");
}

static JSValue mds_mmh_pop_impl(JSContext* ctx, JSValueConst tv, int is_max, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmh_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = is_max ? mds_mmh_pop_max(o->st, NULL, &dv, &ok) : mds_mmh_pop_min(o->st, NULL, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (!ok)
        return JS_UNDEFINED;
    JSValue v = mds_hp_ops_dval_to_js(ctx, o->st, dv);
    mds_hp_js_release_dval(o->st, mds_mmh_blob_part_ptr(o->st), dv);
    return v;
}

static JSValue mds_mmh_pop_min_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_mmh_pop_impl(ctx, tv, 0, "MinMaxHeap.popMin");
}

static JSValue mds_mmh_pop_max_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_mmh_pop_impl(ctx, tv, 1, "MinMaxHeap.popMax");
}

static JSValue mds_mmh_pop_many_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int is_max, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmh_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    uint64_t avail = ((const mds_heap_smeta_t*)lin_store_smeta_const(o->st))->len;
    uint64_t cnt = 0u;
    if (mds_hp_parse_count(ctx, argc, argv, avail, &cnt, who) < 0)
        return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (uint64_t i = 0; i < cnt; i++) {
        lin_dval_t dv = lin_dval_undef();
        int ok = 0;
        int rc = is_max ? mds_mmh_pop_max(o->st, NULL, &dv, &ok) : mds_mmh_pop_min(o->st, NULL, &dv, &ok);
        if (rc != MDS_OK) {
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, who);
        }
        if (!ok)
            break;
        JSValue v = mds_hp_ops_dval_to_js(ctx, o->st, dv);
        mds_hp_js_release_dval(o->st, mds_mmh_blob_part_ptr(o->st), dv);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue mds_mmh_pop_min_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_mmh_pop_many_impl(ctx, tv, argc, argv, 0, "MinMaxHeap.popMinMany");
}

static JSValue mds_mmh_pop_max_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_mmh_pop_many_impl(ctx, tv, argc, argv, 1, "MinMaxHeap.popMaxMany");
}

static JSValue mds_mmh_peek_impl(JSContext* ctx, JSValueConst tv, int is_max, int want_prio, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmh_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    double pr = 0.0;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = is_max ? mds_mmh_peek_max(o->st, &pr, &dv, &ok) : mds_mmh_peek_min(o->st, &pr, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (!ok)
        return JS_UNDEFINED;
    return want_prio ? JS_NewFloat64(ctx, pr) : mds_hp_ops_dval_to_js(ctx, o->st, dv);
}

static JSValue mds_mmh_peek_min_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_mmh_peek_impl(ctx, tv, 0, 0, "MinMaxHeap.peekMin");
}
static JSValue mds_mmh_peek_max_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_mmh_peek_impl(ctx, tv, 1, 0, "MinMaxHeap.peekMax");
}
static JSValue mds_mmh_peek_min_p_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_mmh_peek_impl(ctx, tv, 0, 1, "MinMaxHeap.peekMinPriority");
}
static JSValue mds_mmh_peek_max_p_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_mmh_peek_impl(ctx, tv, 1, 1, "MinMaxHeap.peekMaxPriority");
}

typedef struct {
    mds_mmh_entry_t* items;
    size_t n;
    int reverse;
    int pad0;
} mds_mmh_sort_t;

static void mds_mmh_sort_work(mds_async_job_t* job)
{
    mds_mmh_sort_t* u = (mds_mmh_sort_t*)job->udata;
    job->err = mds_mmh_sorted(job->obj->st, u->reverse, &u->items, &u->n);
}

static JSValue mds_mmh_sort_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_mmh_sort_t* u = (mds_mmh_sort_t*)job->udata;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (size_t i = 0; i < u->n; i++) {
        JSValue v = mds_hp_ops_dval_to_js(ctx, job->obj->st, u->items[i].val);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static void mds_mmh_sort_free(mds_async_job_t* job)
{
    mds_mmh_sort_t* u = (mds_mmh_sort_t*)job->udata;
    if (u) {
        free(u->items);
        free(u);
    }
}

static JSValue mds_mmh_sorted_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    mds_mmh_sort_t* u = (mds_mmh_sort_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->reverse = (argc >= 1 && JS_ToBool(ctx, argv[0]) > 0) ? 1 : 0;
    return mds_js_submit_job(ctx, tv, mds_mmh_cid, 0, mds_mmh_sort_work, mds_mmh_sort_finish,
        mds_mmh_sort_free, u, "MinMaxHeap.toSortedArray");
}

static JSValue mds_mmh_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_mmh_cid, 1, "MinMaxHeap.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_mmh_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "MinMaxHeap.clear");
}

static JSValue mds_mmh_size_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmh_cid, 0, "MinMaxHeap");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)((const mds_heap_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_mmh_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_mmh_cid, "MinMaxHeap.persist");
}
static JSValue mds_mmh_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_mmh_cid, "MinMaxHeap.verify");
}
static JSValue mds_mmh_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_mmh_cid, "MinMaxHeap.evictCold");
}
static JSValue mds_mmh_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_mmh_cid, "MinMaxHeap.compact");
}
static JSValue mds_mmh_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_mmh_cid, "MinMaxHeap.stats");
}

static const JSCFunctionListEntry mds_mmh_proto[] = {
    JS_CFUNC_DEF("push", 2, mds_mmh_push_fn),
    JS_CFUNC_DEF("pushMany", 2, mds_mmh_push_many_fn),
    JS_CFUNC_DEF("popMin", 0, mds_mmh_pop_min_fn),
    JS_CFUNC_DEF("popMax", 0, mds_mmh_pop_max_fn),
    JS_CFUNC_DEF("popMinMany", 1, mds_mmh_pop_min_many_fn),
    JS_CFUNC_DEF("popMaxMany", 1, mds_mmh_pop_max_many_fn),
    JS_CFUNC_DEF("peekMin", 0, mds_mmh_peek_min_fn),
    JS_CFUNC_DEF("peekMax", 0, mds_mmh_peek_max_fn),
    JS_CFUNC_DEF("peekMinPriority", 0, mds_mmh_peek_min_p_fn),
    JS_CFUNC_DEF("peekMaxPriority", 0, mds_mmh_peek_max_p_fn),
    JS_CFUNC_DEF("toSortedArray", 1, mds_mmh_sorted_fn),
    JS_CFUNC_DEF("clear", 0, mds_mmh_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_mmh_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_mmh_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_mmh_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_mmh_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_mmh_stats_fn),
    JS_CGETSET_DEF("size", mds_mmh_size_get, NULL),
};

static const JSCFunctionListEntry mds_mmh_static[] = {
    JS_CFUNC_DEF("open", 1, mds_mmh_open_fn),
};

// =========================================================================
// IndexedHeap
// =========================================================================

static JSValue mds_ixh_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "IndexedHeap: expected a single options object");
    int is_max = 0;
    uint32_t cap = 0u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "IndexedHeap: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "IndexedHeap") < 0)
            return JS_EXCEPTION;
        JSValue mv = mds_js_get_own_prop(ctx, argv[0], "max");
        if (JS_IsException(mv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(mv) && JS_ToBool(ctx, mv) > 0)
            is_max = 1;
        JS_FreeValue(ctx, mv);
        JSValue cv = mds_js_get_own_prop(ctx, argv[0], "capacity");
        if (JS_IsException(cv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(cv)) {
            double d = 0.0;
            if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &d, cv) < 0 || !isfinite(d) || d < 0.0
                || d != floor(d) || d > 16777216.0) {
                JS_FreeValue(ctx, cv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "IndexedHeap: invalid capacity");
            }
            cap = (uint32_t)d;
        }
        JS_FreeValue(ctx, cv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    lin_store_t* st = NULL;
    int rc = mds_hp_ops_create_st(MDS_KIND_INDEXEDHEAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IndexedHeap");
    rc = mds_ixh_init(st, is_max, cap);
    if (rc != MDS_OK) {
        (void)lin_store_close(st);
        return mds_js_throw(ctx, rc, "IndexedHeap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)lin_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_ixh_ops;
    obj->kind = MDS_KIND_INDEXEDHEAP;
    return dyn_res_wrap(ctx, new_target, mds_ixh_cid, obj, mds_js_common_dispose);
}

static JSValue mds_ixh_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_INDEXEDHEAP, mds_ixh_cid, &mds_ixh_ops, mds_ixh_ops_open_st, mds_ixh_val_open, "IndexedHeap.open");
}

static int mds_ixh_parse_u32(JSContext* ctx, JSValueConst v, uint32_t* out, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)
        || d < 0.0 || d > 4294967295.0) {
        JS_ThrowRangeError(ctx, "%s: id must be a uint32", who);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static JSValue mds_ixh_push_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 1, "IndexedHeap.push");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "IndexedHeap.push: id and priority required");
    uint32_t id = 0u;
    if (mds_ixh_parse_u32(ctx, argv[0], &id, "IndexedHeap.push") < 0)
        return JS_EXCEPTION;
    double pr = 0.0;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &pr, argv[1]) < 0 || isnan(pr))
        return JS_ThrowRangeError(ctx, "IndexedHeap.push: priority must be a non-NaN number");
    int rc = mds_ixh_push(o->st, id, pr);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "IndexedHeap.push");
}

typedef struct {
    uint32_t* ids;
    double* prios;
    size_t n;
    int mode;
    uint32_t changed;
} mds_ixh_batch_t;

static void mds_ixh_batch_work(mds_async_job_t* job)
{
    mds_ixh_batch_t* u = (mds_ixh_batch_t*)job->udata;
    if (u->mode == 0)
        job->err = mds_ixh_push_many(job->obj->st, u->ids, u->prios, u->n);
    else if (u->mode == 1)
        job->err = mds_ixh_update_many(job->obj->st, u->ids, u->prios, u->n, &u->changed);
    else if (u->mode == 2)
        job->err = mds_ixh_decrease_many(job->obj->st, u->ids, u->prios, u->n, &u->changed);
    else
        job->err = mds_ixh_del_many(job->obj->st, u->ids, u->n, &u->changed);
}

static JSValue mds_ixh_batch_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_ixh_batch_t* u = (mds_ixh_batch_t*)job->udata;
    if (u->mode == 0)
        return JS_UNDEFINED;
    return JS_NewUint32(ctx, u->changed);
}

static void mds_ixh_batch_free(mds_async_job_t* job)
{
    mds_ixh_batch_t* u = (mds_ixh_batch_t*)job->udata;
    if (u) {
        free(u->ids);
        free(u->prios);
        free(u);
    }
}

static JSValue mds_ixh_batch_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int mode, const char* who)
{
    int need_p = (mode != 3);
    if (argc < (need_p ? 2 : 1))
        return JS_ThrowTypeError(ctx, "%s: missing arguments", who);
    mds_ixh_batch_t* u = (mds_ixh_batch_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->mode = mode;
    if (mds_js_extract_u32_array(ctx, argv[0], &u->ids, &u->n, 0x100000000ull, who) < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    if (need_p) {
        size_t pn = 0u;
        if (mds_js_extract_f64_array(ctx, argv[1], &u->prios, &pn, who) < 0) {
            free(u->ids);
            free(u);
            return JS_EXCEPTION;
        }
        if (pn != u->n) {
            free(u->ids);
            free(u->prios);
            free(u);
            return JS_ThrowRangeError(ctx, "%s: ids and priorities length mismatch", who);
        }
        for (size_t i = 0; i < pn; i++) {
            if (isnan(u->prios[i])) {
                free(u->ids);
                free(u->prios);
                free(u);
                if (mode == 0)
                    return JS_ThrowRangeError(ctx, "%s: NaN priority", who);
                return JS_ThrowTypeError(ctx, "%s: NaN priority", who);
            }
        }
    }
    return mds_js_submit_job(ctx, tv, mds_ixh_cid, 1, mds_ixh_batch_work, mds_ixh_batch_finish,
        mds_ixh_batch_free, u, who);
}

static JSValue mds_ixh_push_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_ixh_batch_impl(ctx, tv, argc, argv, 0, "IndexedHeap.pushMany");
}
static JSValue mds_ixh_upd_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_ixh_batch_impl(ctx, tv, argc, argv, 1, "IndexedHeap.updateMany");
}
static JSValue mds_ixh_dec_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_ixh_batch_impl(ctx, tv, argc, argv, 2, "IndexedHeap.decreaseKeyMany");
}
static JSValue mds_ixh_del_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_ixh_batch_impl(ctx, tv, argc, argv, 3, "IndexedHeap.deleteMany");
}

static JSValue mds_ixh_prio_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 0, "IndexedHeap.priority");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "IndexedHeap.priority: id required");
    uint32_t id = 0u;
    if (mds_ixh_parse_u32(ctx, argv[0], &id, "IndexedHeap.priority") < 0)
        return JS_EXCEPTION;
    double pr = 0.0;
    int found = 0;
    int rc = mds_ixh_priority(o->st, id, &pr, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IndexedHeap.priority");
    return found ? JS_NewFloat64(ctx, pr) : JS_UNDEFINED;
}

static JSValue mds_ixh_has_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 0, "IndexedHeap.has");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "IndexedHeap.has: id required");
    uint32_t id = 0u;
    if (mds_ixh_parse_u32(ctx, argv[0], &id, "IndexedHeap.has") < 0)
        return JS_EXCEPTION;
    int found = 0;
    double pr = 0.0;
    int rc = mds_ixh_priority(o->st, id, &pr, &found);
    return rc == MDS_OK ? JS_NewBool(ctx, found) : mds_js_throw(ctx, rc, "IndexedHeap.has");
}

typedef struct {
    uint32_t* ids;
    size_t n;
    double* prios;
    uint8_t* has;
    int is_has;
    int pad0;
} mds_ixh_qm_t;

static void mds_ixh_qm_work(mds_async_job_t* job)
{
    mds_ixh_qm_t* u = (mds_ixh_qm_t*)job->udata;
    if (u->is_has)
        job->err = mds_ixh_has_many(job->obj->st, u->ids, u->n, u->has);
    else
        job->err = mds_ixh_priority_many(job->obj->st, u->ids, u->n, u->prios);
}

static JSValue mds_ixh_qm_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_ixh_qm_t* u = (mds_ixh_qm_t*)job->udata;
    if (u->is_has) {
        uint8_t* p = u->has;
        u->has = NULL;
        return mds_js_take_ta(ctx, p, u->n, "Uint8Array");
    }
    double* p = u->prios;
    u->prios = NULL;
    return mds_js_take_ta(ctx, p, u->n * sizeof(double), "Float64Array");
}

static void mds_ixh_qm_free(mds_async_job_t* job)
{
    mds_ixh_qm_t* u = (mds_ixh_qm_t*)job->udata;
    if (u) {
        free(u->ids);
        free(u->prios);
        free(u->has);
        free(u);
    }
}

static JSValue mds_ixh_qm_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int is_has, const char* who)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: ids required", who);
    mds_ixh_qm_t* u = (mds_ixh_qm_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->is_has = is_has;
    if (mds_js_extract_u32_array(ctx, argv[0], &u->ids, &u->n, 0x100000000ull, who) < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    if (is_has)
        u->has = u->n ? (uint8_t*)malloc(u->n) : NULL;
    else
        u->prios = u->n ? (double*)malloc(u->n * sizeof(double)) : NULL;
    if (u->n && !u->has && !u->prios) {
        free(u->ids);
        free(u);
        return JS_ThrowOutOfMemory(ctx);
    }
    return mds_js_submit_job(ctx, tv, mds_ixh_cid, 0, mds_ixh_qm_work, mds_ixh_qm_finish, mds_ixh_qm_free, u, who);
}

static JSValue mds_ixh_prio_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_ixh_qm_impl(ctx, tv, argc, argv, 0, "IndexedHeap.priorityMany");
}
static JSValue mds_ixh_has_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_ixh_qm_impl(ctx, tv, argc, argv, 1, "IndexedHeap.hasMany");
}

static JSValue mds_ixh_del_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 1, "IndexedHeap.delete");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "IndexedHeap.delete: id required");
    uint32_t id = 0u;
    if (mds_ixh_parse_u32(ctx, argv[0], &id, "IndexedHeap.delete") < 0)
        return JS_EXCEPTION;
    int ex = 0;
    int rc = mds_ixh_del(o->st, id, &ex);
    return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "IndexedHeap.delete");
}

static JSValue mds_ixh_pop_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 1, "IndexedHeap.pop");
    if (!o)
        return JS_EXCEPTION;
    uint32_t id = 0u;
    int ok = 0;
    int rc = mds_ixh_pop(o->st, &id, NULL, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IndexedHeap.pop");
    return ok ? JS_NewUint32(ctx, id) : JS_UNDEFINED;
}

static JSValue mds_ixh_pop_entry_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 1, "IndexedHeap.popEntry");
    if (!o)
        return JS_EXCEPTION;
    uint32_t id = 0u;
    double pr = 0.0;
    int ok = 0;
    int rc = mds_ixh_pop(o->st, &id, &pr, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IndexedHeap.popEntry");
    if (!ok)
        return JS_UNDEFINED;
    JSValue pair = JS_NewArray(ctx);
    if (JS_IsException(pair))
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueUint32(ctx, pair, 0, JS_NewUint32(ctx, id), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewFloat64(ctx, pr), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, pair);
        return JS_EXCEPTION;
    }
    return pair;
}

static JSValue mds_ixh_peek_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 0, "IndexedHeap.peek");
    if (!o)
        return JS_EXCEPTION;
    uint32_t id = 0u;
    int ok = 0;
    int rc = mds_ixh_peek(o->st, &id, NULL, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IndexedHeap.peek");
    return ok ? JS_NewUint32(ctx, id) : JS_UNDEFINED;
}

static JSValue mds_ixh_peek_p_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 0, "IndexedHeap.peekPriority");
    if (!o)
        return JS_EXCEPTION;
    double pr = 0.0;
    int ok = 0;
    int rc = mds_ixh_peek(o->st, NULL, &pr, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IndexedHeap.peekPriority");
    return ok ? JS_NewFloat64(ctx, pr) : JS_UNDEFINED;
}

static JSValue mds_ixh_pop_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 1, "IndexedHeap.popMany");
    if (!o)
        return JS_EXCEPTION;
    uint64_t avail = ((const mds_ixh_smeta_t*)lin_store_smeta_const(o->st))->size;
    uint64_t cnt = 0u;
    if (mds_hp_parse_count(ctx, argc, argv, avail, &cnt, "IndexedHeap.popMany") < 0)
        return JS_EXCEPTION;
    uint32_t* ids = NULL;
    size_t got = 0u;
    int rc = mds_ixh_pop_many(o->st, (size_t)cnt, &ids, NULL, &got);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IndexedHeap.popMany");
    return mds_js_take_ta(ctx, ids, got * sizeof(uint32_t), "Uint32Array");
}

static JSValue mds_ixh_pop_until_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 1, "IndexedHeap.popUntil");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "IndexedHeap.popUntil: limit required");
    double lim = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &lim, argv[0]) < 0)
        return JS_ThrowTypeError(ctx, "IndexedHeap.popUntil: limit must be a number");
    size_t max_n = SIZE_MAX;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        double dm = 0.0;
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &dm, argv[1]) < 0
            || isnan(dm) || dm < 0.0 || (isfinite(dm) && dm != floor(dm)))
            return JS_ThrowRangeError(ctx, "IndexedHeap.popUntil: max must be >= 0");
        max_n = (!isfinite(dm) || dm > 9007199254740991.0) ? SIZE_MAX : (size_t)dm;
    }
    uint32_t* ids = NULL;
    size_t got = 0u;
    int rc = mds_ixh_pop_until(o->st, lim, max_n, &ids, &got);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IndexedHeap.popUntil");
    return mds_js_take_ta(ctx, ids, got * sizeof(uint32_t), "Uint32Array");
}

typedef struct {
    size_t k;
    uint32_t* ids;
    size_t cnt;
} mds_ixh_top_t;

static void mds_ixh_top_work(mds_async_job_t* job)
{
    mds_ixh_top_t* u = (mds_ixh_top_t*)job->udata;
    job->err = mds_ixh_top_n(job->obj->st, u->k, &u->ids, &u->cnt);
}

static JSValue mds_ixh_top_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_ixh_top_t* u = (mds_ixh_top_t*)job->udata;
    uint32_t* p = u->ids;
    u->ids = NULL;
    return mds_js_take_ta(ctx, p, u->cnt * sizeof(uint32_t), "Uint32Array");
}

static void mds_ixh_top_free(mds_async_job_t* job)
{
    mds_ixh_top_t* u = (mds_ixh_top_t*)job->udata;
    if (u) {
        free(u->ids);
        free(u);
    }
}

static JSValue mds_ixh_top_n_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "IndexedHeap.topN: k required");
    double dk = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &dk, argv[0]) < 0
        || isnan(dk) || dk < 0.0 || (isfinite(dk) && dk != floor(dk)))
        return JS_ThrowRangeError(ctx, "IndexedHeap.topN: k must be >= 0");
    mds_ixh_top_t* u = (mds_ixh_top_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->k = (!isfinite(dk) || dk > 9007199254740991.0) ? SIZE_MAX : (size_t)dk;
    return mds_js_submit_job(ctx, tv, mds_ixh_cid, 0, mds_ixh_top_work, mds_ixh_top_finish,
        mds_ixh_top_free, u, "IndexedHeap.topN");
}

static JSValue mds_ixh_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 1, "IndexedHeap.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_ixh_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "IndexedHeap.clear");
}

static JSValue mds_ixh_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ixh_cid, 0, "IndexedHeap");
    if (!o)
        return JS_EXCEPTION;
    const mds_ixh_smeta_t* sm = (const mds_ixh_smeta_t*)lin_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewUint32(ctx, sm->size);
    return JS_NewBool(ctx, sm->is_max != 0u);
}

static JSValue mds_ixh_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_ixh_cid, "IndexedHeap.persist");
}
static JSValue mds_ixh_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_ixh_cid, "IndexedHeap.verify");
}
static JSValue mds_ixh_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_ixh_cid, "IndexedHeap.evictCold");
}
static JSValue mds_ixh_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_ixh_cid, "IndexedHeap.compact");
}
static JSValue mds_ixh_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_ixh_cid, "IndexedHeap.stats");
}

static const JSCFunctionListEntry mds_ixh_proto[] = {
    JS_CFUNC_DEF("push", 2, mds_ixh_push_fn),
    JS_CFUNC_DEF("pushMany", 2, mds_ixh_push_many_fn),
    JS_CFUNC_DEF("updateMany", 2, mds_ixh_upd_many_fn),
    JS_CFUNC_DEF("decreaseKeyMany", 2, mds_ixh_dec_many_fn),
    JS_CFUNC_DEF("priority", 1, mds_ixh_prio_fn),
    JS_CFUNC_DEF("priorityMany", 1, mds_ixh_prio_many_fn),
    JS_CFUNC_DEF("has", 1, mds_ixh_has_fn),
    JS_CFUNC_DEF("hasMany", 1, mds_ixh_has_many_fn),
    JS_CFUNC_DEF("delete", 1, mds_ixh_del_fn),
    JS_CFUNC_DEF("deleteMany", 1, mds_ixh_del_many_fn),
    JS_CFUNC_DEF("pop", 0, mds_ixh_pop_fn),
    JS_CFUNC_DEF("popEntry", 0, mds_ixh_pop_entry_fn),
    JS_CFUNC_DEF("popMany", 1, mds_ixh_pop_many_fn),
    JS_CFUNC_DEF("popUntil", 2, mds_ixh_pop_until_fn),
    JS_CFUNC_DEF("topN", 1, mds_ixh_top_n_fn),
    JS_CFUNC_DEF("peek", 0, mds_ixh_peek_fn),
    JS_CFUNC_DEF("peekPriority", 0, mds_ixh_peek_p_fn),
    JS_CFUNC_DEF("clear", 0, mds_ixh_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_ixh_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_ixh_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_ixh_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_ixh_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_ixh_stats_fn),
    JS_CGETSET_MAGIC_DEF("size", mds_ixh_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("isMax", mds_ixh_prop, NULL, 1),
};

static const JSCFunctionListEntry mds_ixh_static[] = {
    JS_CFUNC_DEF("open", 1, mds_ixh_open_fn),
};

static JSClassDef mds_hp_cls = { "Heap", .finalizer = dyn_res_finalizer };
static JSClassDef mds_mmh_cls = { "MinMaxHeap", .finalizer = dyn_res_finalizer };
static JSClassDef mds_ixh_cls = { "IndexedHeap", .finalizer = dyn_res_finalizer };

int mds_heap_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_hp_cid, &mds_hp_cls,
            mds_hp_proto, countof(mds_hp_proto), mds_hp_static, countof(mds_hp_static),
            mds_hp_ctor, "Heap") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_mmh_cid, &mds_mmh_cls,
            mds_mmh_proto, countof(mds_mmh_proto), mds_mmh_static, countof(mds_mmh_static),
            mds_mmh_ctor, "MinMaxHeap") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_ixh_cid, &mds_ixh_cls,
            mds_ixh_proto, countof(mds_ixh_proto), mds_ixh_static, countof(mds_ixh_static),
            mds_ixh_ctor, "IndexedHeap") < 0)
        return -1;
    return 0;
}

#endif
