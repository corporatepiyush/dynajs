#include "mmapds-internal.h"
#include "core/dyn-netipk.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-spatial.h"

MDS_DEFINE_STORE_OPS_NOCOMPACT(mds_sp_ops, sp);
static int mds_kd_val_open(void* st) { return mds_kd_validate_open((sp_store_t*)st); }
static int mds_bkd_val_open(void* st) { return mds_bkd_validate_open((sp_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_kd_cid;
static JSClassID mds_bkd_cid;

// ============================================================================
// KDTree
// ============================================================================

static int mds_kd_parse_points(JSContext* ctx, JSValueConst val, uint32_t opt_dims,
    double** out_pts, uint32_t* out_n, uint32_t* out_dims)
{
    *out_pts = NULL;
    *out_n = 0u;
    *out_dims = 0u;

    // Flat Float64Array or Float32Array
    if (JS_GetBufferKind(val) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0, blen = 0;
        int type = 0;
        int vi = JS_GetViewInfo(ctx, val, &ab, &off, &blen, &type);
        if (vi < 0)
            return -1;
        if (vi > 0) {
            if ((type == JS_TYPED_ARRAY_FLOAT64 || type == JS_TYPED_ARRAY_FLOAT32) && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if (!p || off + blen > (double)total) {
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "KDTree: invalid typed array");
                    return -1;
                }
                if (opt_dims < 1u || opt_dims > MDS_KD_MAX_DIMS) {
                    JS_ThrowRangeError(ctx, "KDTree: dims required (1..64) for flat points");
                    return -1;
                }
                size_t bpe = (type == JS_TYPED_ARRAY_FLOAT64) ? 8u : 4u;
                size_t count = (size_t)blen / bpe;
                if (count % opt_dims != 0u) {
                    JS_ThrowRangeError(ctx, "KDTree: flat coordinate count must be a multiple of dims");
                    return -1;
                }
                uint32_t n = (uint32_t)(count / opt_dims);
                double* pts = (double*)malloc((count ? count : 1u) * sizeof(double));
                if (!pts) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                if (type == JS_TYPED_ARRAY_FLOAT64) {
                    if (count > 0u)
                        memcpy(pts, p + (size_t)off, count * sizeof(double));
                } else {
                    const uint8_t* fp = p + (size_t)off;
                    for (size_t i = 0; i < count; i++) {
                        float fv = 0.0f;
                        memcpy(&fv, fp + i * sizeof(float), sizeof(float));
                        pts[i] = (double)fv;
                    }
                }
                for (size_t i = 0; i < count; i++) {
                    if (!isfinite(pts[i])) {
                        free(pts);
                        JS_ThrowRangeError(ctx, "KDTree: coordinates must be finite");
                        return -1;
                    }
                }
                *out_pts = pts;
                *out_n = n;
                *out_dims = opt_dims;
                return 0;
            }
            JS_FreeValue(ctx, ab);
        }
    }

    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "KDTree: points must be an Array or TypedArray");
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t len = 0u;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (len == 0u) {
        *out_dims = (opt_dims >= 1u && opt_dims <= MDS_KD_MAX_DIMS) ? opt_dims : 1u;
        return 0;
    }

    JSValue first = JS_GetPropertyUint32(ctx, val, 0u);
    if (JS_IsException(first))
        return -1;
    int nested = JS_IsArray(ctx, first);
    if (nested) {
        JSValue dlv = JS_GetPropertyStr(ctx, first, "length");
        uint32_t d = 0u;
        if (JS_IsException(dlv) || JS_ToUint32(ctx, &d, dlv) < 0) {
            JS_FreeValue(ctx, dlv);
            JS_FreeValue(ctx, first);
            return -1;
        }
        JS_FreeValue(ctx, dlv);
        JS_FreeValue(ctx, first);
        if (d < 1u || d > MDS_KD_MAX_DIMS || (opt_dims != 0u && opt_dims != d)) {
            JS_ThrowRangeError(ctx, "KDTree: invalid dims");
            return -1;
        }
        if ((size_t)len > SIZE_MAX / ((size_t)d * sizeof(double))) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        double* pts = (double*)malloc((size_t)len * d * sizeof(double));
        if (!pts) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (uint32_t i = 0; i < len; i++) {
            JSValue row = JS_GetPropertyUint32(ctx, val, i);
            if (JS_IsException(row)) {
                free(pts);
                return -1;
            }
            if (!JS_IsArray(ctx, row)) {
                JS_FreeValue(ctx, row);
                free(pts);
                JS_ThrowTypeError(ctx, "KDTree: row must be an Array");
                return -1;
            }
            JSValue rlv = JS_GetPropertyStr(ctx, row, "length");
            uint32_t rl = 0u;
            if (JS_IsException(rlv) || JS_ToUint32(ctx, &rl, rlv) < 0 || rl != d) {
                JS_FreeValue(ctx, rlv);
                JS_FreeValue(ctx, row);
                free(pts);
                if (!JS_HasException(ctx))
                    JS_ThrowRangeError(ctx, "KDTree: inconsistent row length");
                return -1;
            }
            JS_FreeValue(ctx, rlv);
            for (uint32_t j = 0; j < d; j++) {
                JSValue cv = JS_GetPropertyUint32(ctx, row, j);
                if (JS_IsException(cv)) {
                    JS_FreeValue(ctx, row);
                    free(pts);
                    return -1;
                }
                double x = 0.0;
                if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &x, cv) < 0 || !isfinite(x)) {
                    JS_FreeValue(ctx, cv);
                    JS_FreeValue(ctx, row);
                    free(pts);
                    JS_ThrowRangeError(ctx, "KDTree: coordinates must be finite numbers");
                    return -1;
                }
                JS_FreeValue(ctx, cv);
                pts[(size_t)i * d + j] = x;
            }
            JS_FreeValue(ctx, row);
        }
        *out_pts = pts;
        *out_n = len;
        *out_dims = d;
        return 0;
    }

    JS_FreeValue(ctx, first);
    if (opt_dims < 1u || opt_dims > MDS_KD_MAX_DIMS || len % opt_dims != 0u) {
        JS_ThrowRangeError(ctx, "KDTree: flat points require dims (1..64) dividing length");
        return -1;
    }
    double* pts = NULL;
    size_t fn = 0;
    if (mds_js_extract_f64_array(ctx, val, &pts, &fn, "KDTree") < 0)
        return -1;
    if (fn % opt_dims != 0u) {
        free(pts);
        JS_ThrowRangeError(ctx, "KDTree: flat coordinate count must be a multiple of dims");
        return -1;
    }
    for (size_t i = 0; i < fn; i++) {
        if (!isfinite(pts[i])) {
            free(pts);
            JS_ThrowRangeError(ctx, "KDTree: coordinates must be finite");
            return -1;
        }
    }
    *out_pts = pts;
    *out_n = (uint32_t)(fn / opt_dims);
    *out_dims = opt_dims;
    return 0;
}

static JSValue mds_kd_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "KDTree: options object with points is required");
    int plain = mds_js_is_plain_opts(ctx, argv[0]);
    if (plain < 0)
        return JS_EXCEPTION;
    if (!plain)
        return JS_ThrowTypeError(ctx, "KDTree: options object with points is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "KDTree") < 0)
        return JS_EXCEPTION;
    uint32_t opt_dims = 0u;
    JSValue dv = mds_js_get_own_prop(ctx, argv[0], "dims");
    if (JS_IsException(dv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(dv)) {
        double dd = 0.0;
        if (!JS_IsNumber(dv) || JS_ToFloat64(ctx, &dd, dv) < 0 || !isfinite(dd) || dd != floor(dd)
            || dd < 1.0 || dd > (double)MDS_KD_MAX_DIMS) {
            JS_FreeValue(ctx, dv);
            mds_js_release_opts(ctx, ph, pv);
            return JS_ThrowRangeError(ctx, "KDTree: dims must be 1..64");
        }
        opt_dims = (uint32_t)dd;
    }
    JS_FreeValue(ctx, dv);

    JSValue ptv = mds_js_get_own_prop(ctx, argv[0], "points");
    if (JS_IsException(ptv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (JS_IsUndefined(ptv)) {
        JS_FreeValue(ctx, ptv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowTypeError(ctx, "KDTree: options.points is required");
    }
    double* pts = NULL;
    uint32_t n = 0u, dims = 0u;
    int prc = mds_kd_parse_points(ctx, ptv, opt_dims, &pts, &n, &dims);
    JS_FreeValue(ctx, ptv);
    if (prc < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }

    sp_store_t* st = NULL;
    int rc = mds_sp_ops_create_st(MDS_KIND_KDTREE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK) {
        free(pts);
        return mds_js_throw(ctx, rc, "KDTree");
    }
    rc = mds_kd_init(st, pts, n, dims);
    free(pts);
    if (rc != MDS_OK) {
        (void)sp_store_close(st);
        return mds_js_throw(ctx, rc, "KDTree");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)sp_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_sp_ops;
    obj->kind = MDS_KIND_KDTREE;
    return dyn_res_wrap(ctx, new_target, mds_kd_cid, obj, mds_js_common_dispose);
}

static JSValue mds_kd_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_KDTREE, mds_kd_cid, &mds_sp_ops, mds_sp_ops_open_st, mds_kd_val_open, "KDTree.open");
}

static int mds_kd_read_query_stack(JSContext* ctx, JSValueConst val, uint32_t dims, double* out, const char* who)
{
    if (JS_GetBufferKind(val) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0.0, blen = 0.0;
        int type = 0;
        int vi = JS_GetViewInfo(ctx, val, &ab, &off, &blen, &type);
        if (vi < 0)
            return -1;
        if (vi > 0) {
            if (type == JS_TYPED_ARRAY_FLOAT64 && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0u;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if (!p || off + blen > (double)total) {
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "%s: invalid Float64Array", who);
                    return -1;
                }
                if ((size_t)blen != (size_t)dims * sizeof(double)) {
                    JS_ThrowRangeError(ctx, "%s: query dimension mismatch", who);
                    return -1;
                }
                memcpy(out, p + (size_t)off, (size_t)dims * sizeof(double));
                for (uint32_t d = 0u; d < dims; d++) {
                    if (isnan(out[d])) {
                        JS_ThrowRangeError(ctx, "%s: query coordinates must not be NaN", who);
                        return -1;
                    }
                }
                return 0;
            }
            JS_FreeValue(ctx, ab);
        }
    }
    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "%s: expected Array or Float64Array", who);
        return -1;
    }
    JSValue* fast = NULL;
    uint32_t fast_n = 0u;
    if (JS_GetFastArray(ctx, val, &fast, &fast_n) && fast_n == dims) {
        int all_num = 1;
        for (uint32_t d = 0u; d < dims; d++) {
            if (!JS_IsNumber(fast[d])) {
                all_num = 0;
                break;
            }
            double x = 0.0;
            if (JS_ToFloat64(ctx, &x, fast[d]) < 0 || isnan(x)) {
                JS_ThrowRangeError(ctx, "%s: query coordinates must not be NaN", who);
                return -1;
            }
            out[d] = x;
        }
        if (all_num)
            return 0;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t n = 0u;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n != dims) {
        JS_ThrowRangeError(ctx, "%s: query dimension mismatch", who);
        return -1;
    }
    for (uint32_t d = 0u; d < dims; d++) {
        JSValue ev = JS_GetPropertyUint32(ctx, val, d);
        if (JS_IsException(ev))
            return -1;
        double x = 0.0;
        if (!JS_IsNumber(ev) || JS_ToFloat64(ctx, &x, ev) < 0) {
            JS_FreeValue(ctx, ev);
            JS_ThrowTypeError(ctx, "%s: elements must be numbers", who);
            return -1;
        }
        JS_FreeValue(ctx, ev);
        if (isnan(x)) {
            JS_ThrowRangeError(ctx, "%s: query coordinates must not be NaN", who);
            return -1;
        }
        out[d] = x;
    }
    return 0;
}

static JSValue mds_kd_nearest_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_kd_cid, 0, "KDTree.nearest");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "KDTree.nearest: query required");
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(o->st);
    double q[MDS_KD_MAX_DIMS];
    if (mds_kd_read_query_stack(ctx, argv[0], sm->dims, q, "KDTree.nearest") < 0)
        return JS_EXCEPTION;
    int32_t idx = -1;
    int rc = mds_kd_nearest(o->st, q, &idx);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "KDTree.nearest");
    return JS_NewInt32(ctx, idx);
}

static JSValue mds_kd_point_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_kd_cid, 0, "KDTree.point");
    if (!o)
        return JS_EXCEPTION;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(o->st);
    double di = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &di, argv[0]) < 0
        || !isfinite(di) || di != floor(di) || di < 0.0 || di >= (double)sm->n)
        return JS_UNDEFINED;
    double* buf = (double*)malloc((size_t)sm->dims * sizeof(double));
    if (!buf)
        return JS_ThrowOutOfMemory(ctx);
    int rc = mds_kd_point(o->st, (uint32_t)di, buf);
    if (rc != MDS_OK) {
        free(buf);
        return mds_js_throw(ctx, rc, "KDTree.point");
    }
    return mds_js_take_ta(ctx, buf, (size_t)sm->dims * sizeof(double), "Float64Array");
}

typedef struct {
    double* queries;
    uint32_t nq;
    uint32_t dims;
    uint32_t k;
    uint32_t out_k;
    int32_t* idx;
    double* dist;
} mds_kd_knn_ud_t;

static void mds_kd_knn_work(mds_async_job_t* j)
{
    mds_kd_knn_ud_t* u = (mds_kd_knn_ud_t*)j->udata;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(j->obj->st);
    uint32_t eff_k = u->k < sm->n ? u->k : sm->n;
    u->out_k = eff_k;
    if (eff_k > 0u && (size_t)u->nq > SIZE_MAX / ((size_t)eff_k * sizeof(double))) {
        j->err = MDS_ERR_OOM;
        return;
    }
    size_t total = (size_t)u->nq * eff_k;
    u->idx = (int32_t*)malloc((total ? total : 1u) * sizeof(int32_t));
    u->dist = (double*)malloc((total ? total : 1u) * sizeof(double));
    if (!u->idx || !u->dist) {
        j->err = MDS_ERR_OOM;
        return;
    }
    uint32_t ok = 0u;
    j->err = mds_kd_knn_many(j->obj->st, u->queries, u->nq, eff_k, u->idx, u->dist, &ok);
    u->out_k = ok;
}

static JSValue mds_kd_knn_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_kd_knn_ud_t* u = (mds_kd_knn_ud_t*)j->udata;
    size_t total = (size_t)u->nq * u->out_k;
    int32_t* idx = u->idx;
    double* dist = u->dist;
    u->idx = NULL;
    u->dist = NULL;
    JSValue ti = mds_js_take_ta(ctx, idx, total * sizeof(int32_t), "Int32Array");
    if (JS_IsException(ti)) {
        free(dist);
        return ti;
    }
    JSValue td = mds_js_take_ta(ctx, dist, total * sizeof(double), "Float64Array");
    if (JS_IsException(td)) {
        JS_FreeValue(ctx, ti);
        return td;
    }
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, ti);
        JS_FreeValue(ctx, td);
        return obj;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "indices", ti, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, td);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "distances", td, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static void mds_kd_knn_free(mds_async_job_t* j)
{
    mds_kd_knn_ud_t* u = (mds_kd_knn_ud_t*)j->udata;
    free(u->queries);
    free(u->idx);
    free(u->dist);
    free(u);
}

static JSValue mds_kd_knn_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "KDTree.knnMany" : "KDTree.knn";
    MDS_GET_OBJ(o, ctx, tv, mds_kd_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s: query and k required", who);
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(o->st);
    double dk = 0.0;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &dk, argv[1]) < 0 || !isfinite(dk)
        || dk != floor(dk) || dk < 0.0 || dk > (double)UINT32_MAX)
        return JS_ThrowRangeError(ctx, "%s: invalid k", who);
    double* q = NULL;
    size_t qn = 0;
    if (mds_js_extract_f64_array(ctx, argv[0], &q, &qn, who) < 0)
        return JS_EXCEPTION;
    if (magic ? (qn % sm->dims != 0u) : (qn != (size_t)sm->dims)) {
        free(q);
        return JS_ThrowRangeError(ctx, "%s: query dimension mismatch", who);
    }
    for (size_t i = 0; i < qn; i++) {
        if (isnan(q[i])) {
            free(q);
            return JS_ThrowRangeError(ctx, "%s: query coordinates must not be NaN", who);
        }
    }
    mds_kd_knn_ud_t* u = (mds_kd_knn_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(q);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->queries = q;
    u->nq = magic ? (uint32_t)(qn / sm->dims) : 1u;
    u->dims = sm->dims;
    u->k = (uint32_t)dk;
    return mds_js_submit_job(ctx, tv, mds_kd_cid, 0, mds_kd_knn_work, mds_kd_knn_finish, mds_kd_knn_free, u, who);
}

typedef struct {
    double* a;
    double* b;
    double r;
    int32_t* idx;
    double* dist;
    int is_box;
    uint32_t n;
} mds_kd_rb_ud_t;

static void mds_kd_rb_work(mds_async_job_t* j)
{
    mds_kd_rb_ud_t* u = (mds_kd_rb_ud_t*)j->udata;
    if (u->is_box)
        j->err = mds_kd_box(j->obj->st, u->a, u->b, &u->idx, &u->n);
    else
        j->err = mds_kd_radius(j->obj->st, u->a, u->r, &u->idx, &u->dist, &u->n);
}

static JSValue mds_kd_rb_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_kd_rb_ud_t* u = (mds_kd_rb_ud_t*)j->udata;
    int32_t* idx = u->idx;
    u->idx = NULL;
    JSValue ti = mds_js_take_ta(ctx, idx, (size_t)u->n * sizeof(int32_t), "Int32Array");
    if (u->is_box || JS_IsException(ti))
        return ti;
    double* dist = u->dist;
    u->dist = NULL;
    JSValue td = mds_js_take_ta(ctx, dist, (size_t)u->n * sizeof(double), "Float64Array");
    if (JS_IsException(td)) {
        JS_FreeValue(ctx, ti);
        return td;
    }
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, ti);
        JS_FreeValue(ctx, td);
        return obj;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "indices", ti, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, td);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "distances", td, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static void mds_kd_rb_free(mds_async_job_t* j)
{
    mds_kd_rb_ud_t* u = (mds_kd_rb_ud_t*)j->udata;
    free(u->a);
    free(u->b);
    free(u->idx);
    free(u->dist);
    free(u);
}

static JSValue mds_kd_radius_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_kd_cid, 0, "KDTree.radius");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "KDTree.radius: query and r required");
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(o->st);
    double r = 0.0;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &r, argv[1]) < 0 || isnan(r) || r < 0.0)
        return JS_ThrowRangeError(ctx, "KDTree.radius: radius must be >= 0");
    double* q = NULL;
    size_t qn = 0;
    if (mds_js_extract_f64_array(ctx, argv[0], &q, &qn, "KDTree.radius") < 0)
        return JS_EXCEPTION;
    if (qn != (size_t)sm->dims) {
        free(q);
        return JS_ThrowRangeError(ctx, "KDTree.radius: query dimension mismatch");
    }
    for (size_t i = 0; i < qn; i++) {
        if (isnan(q[i])) {
            free(q);
            return JS_ThrowRangeError(ctx, "KDTree.radius: query coordinates must not be NaN");
        }
    }
    mds_kd_rb_ud_t* u = (mds_kd_rb_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(q);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->a = q;
    u->r = r;
    return mds_js_submit_job(ctx, tv, mds_kd_cid, 0, mds_kd_rb_work, mds_kd_rb_finish,
        mds_kd_rb_free, u, "KDTree.radius");
}

static JSValue mds_kd_box_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_kd_cid, 0, "KDTree.box");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "KDTree.box: lo and hi required");
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(o->st);
    double* lo = NULL;
    double* hi = NULL;
    size_t nl = 0, nh = 0;
    if (mds_js_extract_f64_array(ctx, argv[0], &lo, &nl, "KDTree.box") < 0)
        return JS_EXCEPTION;
    if (mds_js_extract_f64_array(ctx, argv[1], &hi, &nh, "KDTree.box") < 0) {
        free(lo);
        return JS_EXCEPTION;
    }
    if (nl != (size_t)sm->dims || nh != (size_t)sm->dims) {
        free(lo);
        free(hi);
        return JS_ThrowRangeError(ctx, "KDTree.box: bound dimension mismatch");
    }
    for (size_t d = 0; d < nl; d++) {
        if (isnan(lo[d]) || isnan(hi[d])) {
            free(lo);
            free(hi);
            return JS_ThrowRangeError(ctx, "KDTree.box: bounds must not be NaN");
        }
    }
    mds_kd_rb_ud_t* u = (mds_kd_rb_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(lo);
        free(hi);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->is_box = 1;
    u->a = lo;
    u->b = hi;
    return mds_js_submit_job(ctx, tv, mds_kd_cid, 0, mds_kd_rb_work, mds_kd_rb_finish,
        mds_kd_rb_free, u, "KDTree.box");
}

static JSValue mds_kd_size(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_kd_cid, 0, "KDTree.size");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, ((const mds_kd_smeta_t*)sp_store_smeta_const(o->st))->n);
}

static JSValue mds_kd_dims(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_kd_cid, 0, "KDTree.dims");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, ((const mds_kd_smeta_t*)sp_store_smeta_const(o->st))->dims);
}

static JSValue mds_kd_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_kd_cid, "KDTree.persist");
}

static JSValue mds_kd_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_kd_cid, "KDTree.verify");
}

static JSValue mds_kd_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_kd_cid, "KDTree.evictCold");
}

static JSValue mds_kd_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_kd_cid, "KDTree.mmapStats");
}

static const JSCFunctionListEntry mds_kd_proto[] = {
    JS_CGETSET_DEF("size", mds_kd_size, NULL),
    JS_CGETSET_DEF("dims", mds_kd_dims, NULL),
    JS_CFUNC_DEF("nearest", 1, mds_kd_nearest_js),
    JS_CFUNC_DEF("point", 1, mds_kd_point_js),
    JS_CFUNC_MAGIC_DEF("knn", 2, mds_kd_knn_js, 0),
    JS_CFUNC_MAGIC_DEF("knnMany", 2, mds_kd_knn_js, 1),
    JS_CFUNC_DEF("radius", 2, mds_kd_radius_js),
    JS_CFUNC_DEF("box", 2, mds_kd_box_js),
    JS_CFUNC_DEF("persist", 1, mds_kd_persist),
    JS_CFUNC_DEF("verify", 0, mds_kd_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_kd_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_kd_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapKDTree", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_kd_static[] = {
    JS_CFUNC_DEF("open", 1, mds_kd_open),
};

// ============================================================================
// BKDTree
// ============================================================================

static const char* const mds_bkd_type_names[4] = { "f64", "i64", "ip", "latlon" };
static const uint32_t mds_bkd_bpd_tbl[4] = { 8u, 8u, 16u, 8u };

static int mds_bkd_parse_ip(JSContext* ctx, JSValueConst v, uint8_t* out, const char* what)
{
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "BKDTree: %s must be an IPv4 or IPv6 address string", what);
        return -1;
    }
    size_t n = 0;
    const char* s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return -1;
    NetAddr a;
    int bad = netipk_parse_addr(s, n, &a);
    JS_FreeCString(ctx, s);
    if (bad) {
        JS_ThrowRangeError(ctx, "BKDTree: %s is not a valid IP address", what);
        return -1;
    }
    if (a.is4) {
        memset(out, 0, 10);
        out[10] = out[11] = 0xFFu;
        memcpy(out + 12, a.b, 4);
    } else {
        memcpy(out, a.b, 16);
    }
    return 0;
}

static int mds_bkd_parse_i64(JSContext* ctx, JSValueConst v, int64_t* out, int bound, const char* what)
{
    if (JS_IsBigInt(ctx, v)) {
        if (JS_ToBigInt64(ctx, out, v) < 0)
            return -1;
        JSValue back = JS_NewBigInt64(ctx, *out);
        if (JS_IsException(back))
            return -1;
        int same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!same) {
            JS_ThrowRangeError(ctx, "BKDTree: %s outside int64 range", what);
            return -1;
        }
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return -1;
        if (bound && isinf(d)) {
            *out = d < 0.0 ? INT64_MIN : INT64_MAX;
            return 0;
        }
        if (d != floor(d) || !(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) {
            JS_ThrowRangeError(ctx, "BKDTree: %s outside int64 range", what);
            return -1;
        }
        *out = (int64_t)d;
        return 0;
    }
    JS_ThrowTypeError(ctx, "BKDTree: %s must be bigint or integer number", what);
    return -1;
}

static int mds_bkd_parse_scalar(JSContext* ctx, mds_bkd_type_t type, JSValueConst v, uint8_t* out, int bound, const char* what)
{
    if (type == MDS_BKD_I64) {
        int64_t x = 0;
        if (mds_bkd_parse_i64(ctx, v, &x, bound, what) < 0)
            return -1;
        mds_bkd_enc_i64(x, out);
        return 0;
    }
    if (type == MDS_BKD_IP)
        return mds_bkd_parse_ip(ctx, v, out, what);
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0) {
        JS_ThrowTypeError(ctx, "BKDTree: %s must be a number", what);
        return -1;
    }
    if (bound && isnan(d))
        return 1;
    mds_bkd_enc_f64(d, out);
    return 0;
}

static int mds_bkd_parse_bound(JSContext* ctx, mds_bkd_type_t type, uint32_t dims, uint32_t bpd,
    JSValueConst v, uint8_t* out, int* out_empty, const char* what)
{
    if (dims == 1u && !JS_IsArray(ctx, v)) {
        int rc = mds_bkd_parse_scalar(ctx, type, v, out, 1, what);
        if (rc > 0) {
            *out_empty = 1;
            return 0;
        }
        return rc;
    }
    if (!JS_IsArray(ctx, v)) {
        JS_ThrowTypeError(ctx, "BKDTree: %s must be an Array of length %u", what, dims);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, v, "length");
    uint32_t len = 0u;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0 || len != dims) {
        JS_FreeValue(ctx, lv);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "BKDTree: %s length must equal dims", what);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    JSValue* fast = NULL;
    uint32_t fast_n = 0u;
    int has_fast = JS_GetFastArray(ctx, v, &fast, &fast_n);
    for (uint32_t d = 0; d < dims; d++) {
        int rc = 0;
        if (has_fast && d < fast_n && (JS_IsNumber(fast[d]) || JS_IsBigInt(ctx, fast[d]) || JS_IsString(fast[d]))) {
            rc = mds_bkd_parse_scalar(ctx, type, fast[d], out + (size_t)d * bpd, 1, what);
        } else {
            JSValue ev = JS_GetPropertyUint32(ctx, v, d);
            if (JS_IsException(ev))
                return -1;
            rc = mds_bkd_parse_scalar(ctx, type, ev, out + (size_t)d * bpd, 1, what);
            JS_FreeValue(ctx, ev);
            has_fast = JS_GetFastArray(ctx, v, &fast, &fast_n);
        }
        if (rc < 0)
            return -1;
        if (rc > 0)
            *out_empty = 1;
    }
    return 0;
}

static int mds_bkd_parse_inputs(JSContext* ctx, JSValueConst val, JSValueConst opt_val,
    mds_bkd_type_t* out_type, uint32_t* out_dims, uint32_t* out_bpd, uint32_t* out_leaf,
    uint8_t** out_keys, uint32_t** out_docs, uint32_t* out_n)
{
    mds_bkd_type_t type = MDS_BKD_F64;
    uint32_t opt_dims = 0u;
    uint32_t leaf = 512u;
    JSValue doc_val = JS_UNDEFINED;

    if (!JS_IsUndefined(opt_val) && !JS_IsNull(opt_val)) {
        if (!JS_IsObject(opt_val)) {
            JS_ThrowTypeError(ctx, "BKDTree: options must be an object");
            return -1;
        }
        JSValue tv = mds_js_get_own_prop(ctx, opt_val, "type");
        if (JS_IsException(tv))
            return -1;
        if (!JS_IsUndefined(tv)) {
            const char* ts = dyn_arg_cstr_nonul(ctx, tv, "BKDTree", "type");
            JS_FreeValue(ctx, tv);
            if (!ts)
                return -1;
            if (strcmp(ts, "f64") == 0)
                type = MDS_BKD_F64;
            else if (strcmp(ts, "i64") == 0)
                type = MDS_BKD_I64;
            else if (strcmp(ts, "ip") == 0)
                type = MDS_BKD_IP;
            else if (strcmp(ts, "latlon") == 0)
                type = MDS_BKD_LATLON;
            else {
                JS_FreeCString(ctx, ts);
                JS_ThrowTypeError(ctx, "BKDTree: type must be f64, i64, ip, or latlon");
                return -1;
            }
            JS_FreeCString(ctx, ts);
        } else {
            JS_FreeValue(ctx, tv);
        }

        JSValue dv = mds_js_get_own_prop(ctx, opt_val, "dims");
        if (JS_IsException(dv))
            return -1;
        if (!JS_IsUndefined(dv)) {
            double dd = 0.0;
            if (!JS_IsNumber(dv) || JS_ToFloat64(ctx, &dd, dv) < 0 || !isfinite(dd)
                || dd != floor(dd) || dd < 1.0 || dd > (double)MDS_BKD_MAX_DIMS) {
                JS_FreeValue(ctx, dv);
                JS_ThrowRangeError(ctx, "BKDTree: dims must be 1..4");
                return -1;
            }
            opt_dims = (uint32_t)dd;
        }
        JS_FreeValue(ctx, dv);

        JSValue lfv = mds_js_get_own_prop(ctx, opt_val, "leafSize");
        if (JS_IsException(lfv))
            return -1;
        if (!JS_IsUndefined(lfv)) {
            double dl = 0.0;
            if (!JS_IsNumber(lfv) || JS_ToFloat64(ctx, &dl, lfv) < 0 || !isfinite(dl)
                || dl != floor(dl) || dl < 2.0 || dl > (double)MDS_BKD_MAX_LEAF) {
                JS_FreeValue(ctx, lfv);
                JS_ThrowRangeError(ctx, "BKDTree: leafSize must be 2..65536");
                return -1;
            }
            leaf = (uint32_t)dl;
        }
        JS_FreeValue(ctx, lfv);

        doc_val = mds_js_get_own_prop(ctx, opt_val, "docIds");
        if (JS_IsException(doc_val))
            return -1;
    }

    if (type == MDS_BKD_IP) {
        if (opt_dims != 0u && opt_dims != 1u) {
            JS_FreeValue(ctx, doc_val);
            JS_ThrowRangeError(ctx, "BKDTree: ip type requires dims = 1");
            return -1;
        }
        opt_dims = 1u;
    } else if (type == MDS_BKD_LATLON) {
        if (opt_dims != 0u && opt_dims != 2u) {
            JS_FreeValue(ctx, doc_val);
            JS_ThrowRangeError(ctx, "BKDTree: latlon type requires dims = 2");
            return -1;
        }
        opt_dims = 2u;
    }

    uint32_t bpd = mds_bkd_bpd_tbl[type];
    uint32_t dims = opt_dims ? opt_dims : 1u;
    uint32_t n = 0u;
    uint8_t* keys = NULL;

    // TypedArray fast paths
    if (JS_GetBufferKind(val) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0, blen = 0;
        int ta_type = 0;
        int vi = JS_GetViewInfo(ctx, val, &ab, &off, &blen, &ta_type);
        if (vi < 0) {
            JS_FreeValue(ctx, doc_val);
            return -1;
        }
        if (vi > 0) {
            if (!JS_IsSharedArrayBuffer(ab)
                && ((type == MDS_BKD_F64 || type == MDS_BKD_LATLON)
                    && (ta_type == JS_TYPED_ARRAY_FLOAT64 || ta_type == JS_TYPED_ARRAY_FLOAT32))) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                size_t bpe = (ta_type == JS_TYPED_ARRAY_FLOAT64) ? 8u : 4u;
                size_t cnt = (size_t)blen / bpe;
                if (!p || off + blen > (double)total) {
                    JS_FreeValue(ctx, doc_val);
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "BKDTree: invalid typed array");
                    return -1;
                }
                if (cnt % dims != 0u) {
                    JS_FreeValue(ctx, doc_val);
                    JS_ThrowRangeError(ctx, "BKDTree: invalid typed array length");
                    return -1;
                }
                n = (uint32_t)(cnt / dims);
                if (n && (size_t)n > SIZE_MAX / ((size_t)dims * (size_t)bpd)) {
                    JS_FreeValue(ctx, doc_val);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                size_t kbytes = n ? ((size_t)n * (size_t)dims * (size_t)bpd) : 1u;
                keys = (uint8_t*)malloc(kbytes);
                if (!keys) {
                    JS_FreeValue(ctx, doc_val);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                if (ta_type == JS_TYPED_ARRAY_FLOAT64) {
                    const uint8_t* dp = p + (size_t)off;
                    for (size_t i = 0; i < cnt; i++) {
                        double x = 0.0;
                        memcpy(&x, dp + i * sizeof(double), sizeof(double));
                        if (type == MDS_BKD_LATLON) {
                            int bad = ((i & 1u) == 0u) ? !(x >= -90.0 && x <= 90.0) : !(x >= -180.0 && x <= 180.0);
                            if (bad) {
                                free(keys);
                                JS_FreeValue(ctx, doc_val);
                                JS_ThrowRangeError(ctx, "BKDTree: latlon out of range");
                                return -1;
                            }
                        }
                        mds_bkd_enc_f64(x, keys + i * 8u);
                    }
                } else {
                    const uint8_t* fp = p + (size_t)off;
                    for (size_t i = 0; i < cnt; i++) {
                        float fv = 0.0f;
                        memcpy(&fv, fp + i * sizeof(float), sizeof(float));
                        double x = (double)fv;
                        if (type == MDS_BKD_LATLON) {
                            int bad = ((i & 1u) == 0u) ? !(x >= -90.0 && x <= 90.0) : !(x >= -180.0 && x <= 180.0);
                            if (bad) {
                                free(keys);
                                JS_FreeValue(ctx, doc_val);
                                JS_ThrowRangeError(ctx, "BKDTree: latlon out of range");
                                return -1;
                            }
                        }
                        mds_bkd_enc_f64(x, keys + i * 8u);
                    }
                }
                goto parse_docs;
            }
            if (!JS_IsSharedArrayBuffer(ab) && type == MDS_BKD_I64 && ta_type == JS_TYPED_ARRAY_BIG_INT64) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                size_t cnt = (size_t)blen / 8u;
                if (!p || off + blen > (double)total) {
                    JS_FreeValue(ctx, doc_val);
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "BKDTree: invalid BigInt64Array");
                    return -1;
                }
                if (cnt % dims != 0u) {
                    JS_FreeValue(ctx, doc_val);
                    JS_ThrowRangeError(ctx, "BKDTree: invalid BigInt64Array length");
                    return -1;
                }
                n = (uint32_t)(cnt / dims);
                if (n && (size_t)n > SIZE_MAX / ((size_t)dims * (size_t)bpd)) {
                    JS_FreeValue(ctx, doc_val);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                size_t kbytes = n ? ((size_t)n * (size_t)dims * (size_t)bpd) : 1u;
                keys = (uint8_t*)malloc(kbytes);
                if (!keys) {
                    JS_FreeValue(ctx, doc_val);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                const uint8_t* ip = p + (size_t)off;
                for (size_t i = 0; i < cnt; i++) {
                    int64_t iv = 0;
                    memcpy(&iv, ip + i * sizeof(int64_t), sizeof(int64_t));
                    mds_bkd_enc_i64(iv, keys + i * 8u);
                }
                goto parse_docs;
            }
            JS_FreeValue(ctx, ab);
        }
    }

    if (!JS_IsArray(ctx, val)) {
        JS_FreeValue(ctx, doc_val);
        JS_ThrowTypeError(ctx, "BKDTree: values must be an Array or TypedArray");
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t len = 0u;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0) {
        JS_FreeValue(ctx, lv);
        JS_FreeValue(ctx, doc_val);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (len > 0u) {
        JSValue first = JS_GetPropertyUint32(ctx, val, 0u);
        if (JS_IsException(first)) {
            JS_FreeValue(ctx, doc_val);
            return -1;
        }
        int nested = JS_IsArray(ctx, first);
        if (nested) {
            JSValue rlv = JS_GetPropertyStr(ctx, first, "length");
            uint32_t rd = 0u;
            if (JS_IsException(rlv) || JS_ToUint32(ctx, &rd, rlv) < 0) {
                JS_FreeValue(ctx, rlv);
                JS_FreeValue(ctx, first);
                JS_FreeValue(ctx, doc_val);
                return -1;
            }
            JS_FreeValue(ctx, rlv);
            JS_FreeValue(ctx, first);
            if (rd < 1u || rd > MDS_BKD_MAX_DIMS || (opt_dims != 0u && opt_dims != rd)) {
                JS_FreeValue(ctx, doc_val);
                JS_ThrowRangeError(ctx, "BKDTree: invalid row dimensions");
                return -1;
            }
            dims = rd;
            n = len;
            if ((size_t)n > SIZE_MAX / ((size_t)dims * (size_t)bpd)) {
                JS_FreeValue(ctx, doc_val);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            keys = (uint8_t*)malloc((size_t)n * dims * bpd);
            if (!keys) {
                JS_FreeValue(ctx, doc_val);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            for (uint32_t i = 0; i < n; i++) {
                JSValue row = JS_GetPropertyUint32(ctx, val, i);
                if (JS_IsException(row)) {
                    free(keys);
                    JS_FreeValue(ctx, doc_val);
                    return -1;
                }
                if (!JS_IsArray(ctx, row)) {
                    JS_FreeValue(ctx, row);
                    free(keys);
                    JS_FreeValue(ctx, doc_val);
                    JS_ThrowTypeError(ctx, "BKDTree: row must be an Array");
                    return -1;
                }
                JSValue row_lv = JS_GetPropertyStr(ctx, row, "length");
                uint32_t rlen = 0u;
                if (JS_IsException(row_lv) || JS_ToUint32(ctx, &rlen, row_lv) < 0) {
                    JS_FreeValue(ctx, row_lv);
                    JS_FreeValue(ctx, row);
                    free(keys);
                    JS_FreeValue(ctx, doc_val);
                    return -1;
                }
                JS_FreeValue(ctx, row_lv);
                if (rlen != dims) {
                    JS_FreeValue(ctx, row);
                    free(keys);
                    JS_FreeValue(ctx, doc_val);
                    JS_ThrowRangeError(ctx, "BKDTree: inconsistent row length");
                    return -1;
                }
                for (uint32_t d = 0; d < dims; d++) {
                    JSValue cv = JS_GetPropertyUint32(ctx, row, d);
                    if (JS_IsException(cv)) {
                        JS_FreeValue(ctx, row);
                        free(keys);
                        JS_FreeValue(ctx, doc_val);
                        return -1;
                    }
                    int rc = mds_bkd_parse_scalar(ctx, type, cv, keys + ((size_t)i * dims + d) * bpd, 0, "value");
                    JS_FreeValue(ctx, cv);
                    if (rc < 0) {
                        JS_FreeValue(ctx, row);
                        free(keys);
                        JS_FreeValue(ctx, doc_val);
                        return -1;
                    }
                }
                JS_FreeValue(ctx, row);
            }
        } else {
            JS_FreeValue(ctx, first);
            if (len % dims != 0u) {
                JS_FreeValue(ctx, doc_val);
                JS_ThrowRangeError(ctx, "BKDTree: flat length must be a multiple of dims");
                return -1;
            }
            n = len / dims;
            if ((size_t)n > SIZE_MAX / ((size_t)dims * (size_t)bpd)) {
                JS_FreeValue(ctx, doc_val);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            keys = (uint8_t*)malloc((size_t)n * dims * bpd);
            if (!keys) {
                JS_FreeValue(ctx, doc_val);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            for (uint32_t i = 0; i < len; i++) {
                JSValue ev = JS_GetPropertyUint32(ctx, val, i);
                if (JS_IsException(ev)) {
                    free(keys);
                    JS_FreeValue(ctx, doc_val);
                    return -1;
                }
                int rc = mds_bkd_parse_scalar(ctx, type, ev, keys + (size_t)i * bpd, 0, "value");
                JS_FreeValue(ctx, ev);
                if (rc < 0) {
                    free(keys);
                    JS_FreeValue(ctx, doc_val);
                    return -1;
                }
            }
        }
    }

parse_docs:
    if (type == MDS_BKD_LATLON) {
        for (uint32_t i = 0; i < n; i++) {
            double lat = mds_bkd_dec_f64(keys + (size_t)i * 16u);
            double lon = mds_bkd_dec_f64(keys + (size_t)i * 16u + 8u);
            if (!(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0)) {
                free(keys);
                JS_FreeValue(ctx, doc_val);
                JS_ThrowRangeError(ctx, "BKDTree: latlon must be in [-90,90] x [-180,180]");
                return -1;
            }
        }
    }

    uint32_t* docs = NULL;
    if (!JS_IsUndefined(doc_val)) {
        size_t dn = 0;
        if (mds_js_extract_u32_array(ctx, doc_val, &docs, &dn, (uint64_t)UINT32_MAX + 1ull, "BKDTree.docIds") < 0) {
            free(keys);
            JS_FreeValue(ctx, doc_val);
            return -1;
        }
        JS_FreeValue(ctx, doc_val);
        if (dn != (size_t)n) {
            free(keys);
            free(docs);
            JS_ThrowRangeError(ctx, "BKDTree: docIds length must match point count");
            return -1;
        }
    } else {
        docs = (uint32_t*)malloc((n ? (size_t)n : 1u) * sizeof(uint32_t));
        if (!docs) {
            free(keys);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (uint32_t i = 0; i < n; i++)
            docs[i] = i;
    }

    *out_type = type;
    *out_dims = dims;
    *out_bpd = bpd;
    *out_leaf = leaf;
    *out_keys = keys;
    *out_docs = docs;
    *out_n = n;
    return 0;
}

static JSValue mds_bkd_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "BKDTree: options object with values is required");
    int plain = mds_js_is_plain_opts(ctx, argv[0]);
    if (plain < 0)
        return JS_EXCEPTION;
    if (!plain)
        return JS_ThrowTypeError(ctx, "BKDTree: options object with values is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "BKDTree") < 0)
        return JS_EXCEPTION;

    JSValue vv = mds_js_get_own_prop(ctx, argv[0], "values");
    if (JS_IsException(vv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (JS_IsUndefined(vv)) {
        JS_FreeValue(ctx, vv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowTypeError(ctx, "BKDTree: options.values is required");
    }
    mds_bkd_type_t type = MDS_BKD_F64;
    uint32_t dims = 1u, bpd = 8u, leaf = 512u, n = 0u;
    uint8_t* keys = NULL;
    uint32_t* docs = NULL;
    int prc = mds_bkd_parse_inputs(ctx, vv, argv[0], &type, &dims, &bpd, &leaf, &keys, &docs, &n);
    JS_FreeValue(ctx, vv);
    if (prc < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }

    sp_store_t* st = NULL;
    int rc = mds_sp_ops_create_st(MDS_KIND_BKDTREE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK) {
        free(keys);
        free(docs);
        return mds_js_throw(ctx, rc, "BKDTree");
    }
    rc = mds_bkd_init(st, type, dims, bpd, leaf, keys, docs, n);
    free(keys);
    free(docs);
    if (rc != MDS_OK) {
        (void)sp_store_close(st);
        return mds_js_throw(ctx, rc, "BKDTree");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)sp_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_sp_ops;
    obj->kind = MDS_KIND_BKDTREE;
    return dyn_res_wrap(ctx, new_target, mds_bkd_cid, obj, mds_js_common_dispose);
}

static JSValue mds_bkd_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_BKDTREE, mds_bkd_cid, &mds_sp_ops, mds_sp_ops_open_st, mds_bkd_val_open, "BKDTree.open");
}

enum { MDS_BKD_Q_RANGE = 0, MDS_BKD_Q_COUNT = 1, MDS_BKD_Q_BOX = 2, MDS_BKD_Q_DIST = 3 };

typedef struct {
    double p0;
    double p1;
    double p2;
    double p3;
    uint32_t* docs;
    size_t n;
    uint64_t count;
    int mode;
    uint32_t pad0;
    uint8_t lo[MDS_BKD_MAX_KEY];
    uint8_t hi[MDS_BKD_MAX_KEY];
} mds_bkd_q_ud_t;

static void mds_bkd_q_work(mds_async_job_t* j)
{
    mds_bkd_q_ud_t* u = (mds_bkd_q_ud_t*)j->udata;
    if (u->mode == MDS_BKD_Q_RANGE)
        j->err = mds_bkd_range(j->obj->st, u->lo, u->hi, &u->docs, &u->n);
    else if (u->mode == MDS_BKD_Q_COUNT)
        j->err = mds_bkd_range_count(j->obj->st, u->lo, u->hi, &u->count);
    else if (u->mode == MDS_BKD_Q_BOX)
        j->err = mds_bkd_geo_box(j->obj->st, u->p0, u->p1, u->p2, u->p3, &u->docs, &u->n);
    else
        j->err = mds_bkd_geo_dist(j->obj->st, u->p0, u->p1, u->p2, &u->docs, &u->n);
}

static JSValue mds_bkd_q_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_bkd_q_ud_t* u = (mds_bkd_q_ud_t*)j->udata;
    if (u->mode == MDS_BKD_Q_COUNT)
        return JS_NewInt64(ctx, (int64_t)u->count);
    uint32_t* d = u->docs;
    u->docs = NULL;
    return mds_js_take_ta(ctx, d, u->n * sizeof(uint32_t), "Uint32Array");
}

static void mds_bkd_q_free(mds_async_job_t* j)
{
    mds_bkd_q_ud_t* u = (mds_bkd_q_ud_t*)j->udata;
    free(u->docs);
    free(u);
}

static JSValue mds_bkd_range_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "BKDTree.rangeCount" : "BKDTree.range";
    MDS_GET_OBJ(o, ctx, tv, mds_bkd_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s: lo and hi required", who);
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(o->st);
    mds_bkd_q_ud_t* u = (mds_bkd_q_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->mode = magic ? MDS_BKD_Q_COUNT : MDS_BKD_Q_RANGE;
    int empty = 0;
    if (mds_bkd_parse_bound(ctx, (mds_bkd_type_t)sm->type, sm->dims, sm->bpd, argv[0], u->lo, &empty, "lo") < 0
        || mds_bkd_parse_bound(ctx, (mds_bkd_type_t)sm->type, sm->dims, sm->bpd, argv[1], u->hi, &empty, "hi") < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    if (empty) {
        memset(u->lo, 0xFF, sm->bpd);
        memset(u->hi, 0x00, sm->bpd);
    }
    return mds_js_submit_job(ctx, tv, mds_bkd_cid, 0, mds_bkd_q_work, mds_bkd_q_finish, mds_bkd_q_free, u, who);
}

static JSValue mds_bkd_cidr_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bkd_cid, 0, "BKDTree.cidr");
    if (!o)
        return JS_EXCEPTION;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(o->st);
    if (sm->type != (uint32_t)MDS_BKD_IP)
        return JS_ThrowTypeError(ctx, "BKDTree.cidr: only valid on ip trees");
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "BKDTree.cidr: prefix string required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    NetAddr addr;
    int pfx_bits = 0;
    int bad = netipk_parse_prefix(s, len, &addr, &pfx_bits);
    JS_FreeCString(ctx, s);
    if (bad)
        return JS_ThrowRangeError(ctx, "BKDTree.cidr: malformed CIDR prefix");

    mds_bkd_q_ud_t* u = (mds_bkd_q_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->mode = MDS_BKD_Q_RANGE;
    uint32_t bits = 0;
    if (addr.is4) {
        memset(u->lo, 0, 10);
        u->lo[10] = u->lo[11] = 0xFFu;
        memcpy(u->lo + 12, addr.b, 4);
        bits = 96u + (uint32_t)pfx_bits;
    } else {
        memcpy(u->lo, addr.b, 16);
        bits = (uint32_t)pfx_bits;
    }
    memcpy(u->hi, u->lo, 16);
    for (uint32_t i = bits; i < 128u; i++) {
        uint8_t m = (uint8_t)(0x80u >> (i & 7u));
        u->lo[i >> 3] &= (uint8_t)~m;
        u->hi[i >> 3] |= m;
    }
    return mds_js_submit_job(ctx, tv, mds_bkd_cid, 0, mds_bkd_q_work, mds_bkd_q_finish,
        mds_bkd_q_free, u, "BKDTree.cidr");
}

static JSValue mds_bkd_box_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bkd_cid, 0, "BKDTree.box");
    if (!o)
        return JS_EXCEPTION;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(o->st);
    if (sm->type != (uint32_t)MDS_BKD_LATLON)
        return JS_ThrowTypeError(ctx, "BKDTree.box: only valid on latlon trees");
    double min_lat = 0.0, max_lat = 0.0, min_lon = 0.0, max_lon = 0.0;
    if (argc < 4 || !JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1]) || !JS_IsNumber(argv[2]) || !JS_IsNumber(argv[3])
        || JS_ToFloat64(ctx, &min_lat, argv[0]) < 0 || JS_ToFloat64(ctx, &max_lat, argv[1]) < 0
        || JS_ToFloat64(ctx, &min_lon, argv[2]) < 0 || JS_ToFloat64(ctx, &max_lon, argv[3]) < 0
        || !(min_lat >= -90.0 && min_lat <= 90.0 && max_lat >= -90.0 && max_lat <= 90.0
            && min_lon >= -180.0 && min_lon <= 180.0 && max_lon >= -180.0 && max_lon <= 180.0))
        return JS_ThrowRangeError(ctx, "BKDTree.box: invalid lat/lon bounds");
    mds_bkd_q_ud_t* u = (mds_bkd_q_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->mode = MDS_BKD_Q_BOX;
    u->p0 = min_lat;
    u->p1 = max_lat;
    u->p2 = min_lon;
    u->p3 = max_lon;
    return mds_js_submit_job(ctx, tv, mds_bkd_cid, 0, mds_bkd_q_work, mds_bkd_q_finish,
        mds_bkd_q_free, u, "BKDTree.box");
}

static JSValue mds_bkd_dist_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bkd_cid, 0, "BKDTree.distance");
    if (!o)
        return JS_EXCEPTION;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(o->st);
    if (sm->type != (uint32_t)MDS_BKD_LATLON)
        return JS_ThrowTypeError(ctx, "BKDTree.distance: only valid on latlon trees");
    double lat = 0.0, lon = 0.0, meters = 0.0;
    if (argc < 3 || !JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1]) || !JS_IsNumber(argv[2])
        || JS_ToFloat64(ctx, &lat, argv[0]) < 0 || JS_ToFloat64(ctx, &lon, argv[1]) < 0
        || JS_ToFloat64(ctx, &meters, argv[2]) < 0
        || !(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0 && isfinite(meters) && meters >= 0.0))
        return JS_ThrowRangeError(ctx, "BKDTree.distance: invalid lat/lon/meters");
    mds_bkd_q_ud_t* u = (mds_bkd_q_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->mode = MDS_BKD_Q_DIST;
    u->p0 = lat;
    u->p1 = lon;
    u->p2 = meters;
    return mds_js_submit_job(ctx, tv, mds_bkd_cid, 0, mds_bkd_q_work, mds_bkd_q_finish,
        mds_bkd_q_free, u, "BKDTree.distance");
}

static JSValue mds_bkd_getter(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bkd_cid, 0, "BKDTree");
    if (!o)
        return JS_EXCEPTION;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewUint32(ctx, sm->n);
    if (magic == 1)
        return JS_NewUint32(ctx, sm->dims);
    if (magic == 2)
        return JS_NewString(ctx, sm->type < 4u ? mds_bkd_type_names[sm->type] : "f64");
    return JS_NewUint32(ctx, sm->leaf_size);
}

static JSValue mds_bkd_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_bkd_cid, "BKDTree.persist");
}

static JSValue mds_bkd_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_bkd_cid, "BKDTree.verify");
}

static JSValue mds_bkd_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_bkd_cid, "BKDTree.evictCold");
}

static JSValue mds_bkd_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_bkd_cid, "BKDTree.mmapStats");
}

static const JSCFunctionListEntry mds_bkd_proto[] = {
    JS_CGETSET_MAGIC_DEF("size", mds_bkd_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("dims", mds_bkd_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("type", mds_bkd_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("leafSize", mds_bkd_getter, NULL, 3),
    JS_CFUNC_MAGIC_DEF("range", 2, mds_bkd_range_js, 0),
    JS_CFUNC_MAGIC_DEF("rangeCount", 2, mds_bkd_range_js, 1),
    JS_CFUNC_DEF("cidr", 1, mds_bkd_cidr_js),
    JS_CFUNC_DEF("box", 4, mds_bkd_box_js),
    JS_CFUNC_DEF("distance", 3, mds_bkd_dist_js),
    JS_CFUNC_DEF("persist", 1, mds_bkd_persist),
    JS_CFUNC_DEF("verify", 0, mds_bkd_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_bkd_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_bkd_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapBKDTree", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_bkd_static[] = {
    JS_CFUNC_DEF("open", 1, mds_bkd_open),
};

static JSClassDef mds_kd_class = { "KDTree", .finalizer = dyn_res_finalizer };
static JSClassDef mds_bkd_class = { "BKDTree", .finalizer = dyn_res_finalizer };

int mds_spatial_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_kd_cid, &mds_kd_class,
            mds_kd_proto, countof(mds_kd_proto), mds_kd_static, countof(mds_kd_static),
            mds_kd_ctor, "KDTree") < 0)
        return -1;
    return dyn_register_class_static(ctx, m, &mds_bkd_cid, &mds_bkd_class,
        mds_bkd_proto, countof(mds_bkd_proto), mds_bkd_static, countof(mds_bkd_static),
        mds_bkd_ctor, "BKDTree");
}

#endif
