#include <math.h>
#include "core/dyn-fmt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vec-internal.h"
#include "dyna-nat.h"
#include "core/dyn-veck.h"
#include "core/dyn-persist.h"
#include "core/vec/veck-persist.h"
#include "core/vec/veck-ivf.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_VEC)

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define VEC_OFFLOAD_MIN ((uint64_t)1 << 18)
#define VEC_POLL_WORK ((uint64_t)1 << 22)

typedef struct vec_job vec_job;

typedef struct {
    dyn_vec_t v;
    uint32_t starts, size;
    int trained;
    vec_job *head, *tail;
    dyn_persist_r* map;
} vec_w;

static JSClassID vec_class_id;

static const char* const vec_metric_names[] = { "l2", "cosine", "ip" };
static const char* const vec_kind_names[] = { "flat", "hnsw", "ivfpq" };
static const char* const vec_quant_names[] = { "f32", "sq8", "binary" };

static void vec_dispose(void* p)
{
    vec_w* w = (vec_w*)p;
    dyn_vec_free(&w->v);
    if (w->map)
        dyn_persist_release(w->map);
    free(w);
}

static const JSClassDef vec_class = {
    "VectorIndex",
    .finalizer = dyn_res_finalizer,
};

DYN_MUST_USE static int vec_pending(const vec_w* w)
{
    return w->head != NULL;
}

static int vec_trained(const dyn_vec_t* v)
{
    return v->kind != DYN_VEC_IVFPQ || dyn_vec_ivf_trained(v);
}

static vec_w* vec_sync_get(JSContext* ctx, JSValueConst this_val, const char* fn)
{
    vec_w* w = (vec_w*)dyn_res_native(ctx, this_val, vec_class_id);
    if (!w)
        return NULL;
    if (vec_pending(w)) {
        JS_ThrowTypeError(ctx, "VectorIndex.%s: an add, train or search on this index has not settled; await it first", fn);
        return NULL;
    }
    return w;
}

static JSValue vec_throw(JSContext* ctx, int rc, const char* fn)
{
    switch (rc) {
    case DYN_VEC_EDUP:
        return JS_ThrowRangeError(ctx, "VectorIndex.%s: id is already in the index", fn);
    case DYN_VEC_ENONFINITE:
        return JS_ThrowRangeError(ctx, "VectorIndex.%s: vector holds NaN or Infinity", fn);
    case DYN_VEC_EZERO:
        return JS_ThrowRangeError(ctx, "VectorIndex.%s: zero vector has no cosine direction", fn);
    case DYN_VEC_EFULL:
        return JS_ThrowRangeError(ctx, "VectorIndex.%s: index is full", fn);
    case DYN_VEC_ERANGE:
        return JS_ThrowRangeError(ctx, "VectorIndex.%s: index \"ivfpq\" takes components in [-1e16, 1e16]", fn);
    case DYN_VEC_EFEW:
        return JS_ThrowRangeError(ctx, "VectorIndex.%s: needs at least max(nlist, 256) vectors", fn);
    case DYN_VEC_EUNTRAINED:
        return JS_ThrowTypeError(ctx, "VectorIndex.%s: index \"ivfpq\" is not trained; call train() first", fn);
    case DYN_VEC_ETRAINED:
        return JS_ThrowTypeError(ctx, "VectorIndex.%s: the index is already trained", fn);
    case DYN_VEC_EINTR:
        return JS_ThrowInternalError(ctx, "VectorIndex.%s: interrupted", fn);
    case DYN_VEC_EARG:
        return JS_ThrowInternalError(ctx, "VectorIndex.%s: invalid argument", fn);
    default:
        return JS_ThrowOutOfMemory(ctx);
    }
}

DYN_MUST_USE static int vec_int(JSContext* ctx, JSValueConst val, const char* fn, const char* name,
    double lo, double hi, double* out)
{
    double d;
    if (!JS_IsNumber(val)) {
        JS_ThrowTypeError(ctx, "%s%s must be a number", fn, name);
        return -1;
    }
    JS_ToFloat64(ctx, &d, val);
    if (!(d >= lo && d <= hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s%s must be an integer in [%.0f, %.0f]", fn, name, lo, hi);
        return -1;
    }
    *out = d;
    return 0;
}

DYN_MUST_USE static int vec_opt_int(JSContext* ctx, JSValueConst opts, const char* fn, const char* name,
    double lo, double hi, double* out, int* present)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, name);
    int r;
    if (JS_IsException(v))
        return -1;
    *present = !JS_IsUndefined(v);
    if (!*present)
        return 0;
    r = vec_int(ctx, v, fn, name, lo, hi, out);
    JS_FreeValue(ctx, v);
    return r;
}

DYN_MUST_USE static int vec_opt_enum(JSContext* ctx, JSValueConst opts, const char* name,
    const char* const* names, const char* list, uint32_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, name);
    const char* s;
    size_t len;
    int i;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "VectorIndex: %s must be a string", name);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &len, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    for (i = 0; i < 3; i++)
        if (len == strlen(names[i]) && memcmp(s, names[i], len) == 0)
            break;
    JS_FreeCString(ctx, s);
    if (i == 3) {
        JS_ThrowRangeError(ctx, "VectorIndex: %s must be one of %s", name, list);
        return -1;
    }
    *out = (uint32_t)i;
    return 0;
}

static const char* const vec_ctor_keys[] = { "dims", "metric", "index", "quantization", "m",
    "efConstruction", "dyna" };
static const char* const vec_meta_keys[] = { "efSearch", "exactFallback", "heuristic", "seed", "rerank", "rerankFactor",
    "nlist", "nprobe", "pqM" };

enum { VEC_ANY_EF = 1,
    VEC_ANY_SEED = 2,
    VEC_ANY_RERANK = 4,
    VEC_ANY_FACTOR = 8,
    VEC_ANY_FALLBACK = 16,
    VEC_ANY_HEURISTIC = 32,
    VEC_ANY_IVF = 64 };

DYN_MUST_USE static int vec_meta_ivf(JSContext* ctx, JSValueConst mv, dyn_vec_params_t* p, int* any)
{
    double d;
    int has;
    if (vec_opt_int(ctx, mv, "VectorIndex: dyna.", "nlist", 1, DYN_VPQ_MAX_NLIST, &d, &has))
        return -1;
    if (has) {
        p->nlist = (uint32_t)d;
        *any |= VEC_ANY_IVF;
    }
    if (vec_opt_int(ctx, mv, "VectorIndex: dyna.", "nprobe", 1, DYN_VPQ_MAX_NLIST, &d, &has))
        return -1;
    if (has) {
        p->nprobe = (uint32_t)d;
        *any |= VEC_ANY_IVF;
    }
    if (vec_opt_int(ctx, mv, "VectorIndex: dyna.", "pqM", 1, p->dim, &d, &has))
        return -1;
    if (has) {
        p->pq_m = (uint32_t)d;
        *any |= VEC_ANY_IVF;
    }
    return 0;
}

DYN_MUST_USE static int vec_meta(JSContext* ctx, JSValueConst o, dyn_vec_params_t* p, int* any)
{
    JSValue mv = JS_GetPropertyStr(ctx, o, "dyna");
    double d;
    int has, r = -1;
    if (JS_IsException(mv))
        return -1;
    if (JS_IsUndefined(mv))
        return 0;
    if (!JS_IsObject(mv) || JS_IsFunction(ctx, mv)) {
        JS_FreeValue(ctx, mv);
        JS_ThrowTypeError(ctx, "VectorIndex: dyna must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, mv, vec_meta_keys, countof(vec_meta_keys)))
        goto done;
    if (vec_opt_int(ctx, mv, "VectorIndex: dyna.", "efSearch", 1, DYN_VEC_MAX_EF, &d, &has))
        goto done;
    if (has) {
        p->efs = (uint32_t)d;
        *any |= VEC_ANY_EF;
    }
    if (vec_opt_int(ctx, mv, "VectorIndex: dyna.", "seed", 0, 9007199254740991.0, &d, &has))
        goto done;
    if (has) {
        p->seed = (uint64_t)d;
        *any |= VEC_ANY_SEED;
    }
    if (vec_opt_int(ctx, mv, "VectorIndex: dyna.", "rerankFactor", 1, DYN_VEC_MAX_POOL, &d, &has))
        goto done;
    if (has) {
        p->pool = (uint32_t)d;
        *any |= VEC_ANY_FACTOR;
    }
    if (vec_meta_ivf(ctx, mv, p, any))
        goto done;
    p->rerank = -1;
    if (dyn_opt_bool(ctx, mv, "rerank", "VectorIndex: dyna", &p->rerank))
        goto done;
    if (p->rerank != -1)
        *any |= VEC_ANY_RERANK;
    else
        p->rerank = 1;
    p->exact_fallback = -1;
    p->heuristic = -1;
    if (dyn_opt_bool(ctx, mv, "exactFallback", "VectorIndex: dyna", &p->exact_fallback)
        || dyn_opt_bool(ctx, mv, "heuristic", "VectorIndex: dyna", &p->heuristic))
        goto done;
    if (p->exact_fallback != -1)
        *any |= VEC_ANY_FALLBACK;
    if (p->heuristic != -1)
        *any |= VEC_ANY_HEURISTIC;
    if (p->exact_fallback == -1)
        p->exact_fallback = 1;
    if (p->heuristic == -1)
        p->heuristic = 1;
    r = 0;
done:
    JS_FreeValue(ctx, mv);
    return r;
}

DYN_MUST_USE static int vec_check_kind(JSContext* ctx, const dyn_vec_params_t* p, uint32_t quant, int graph, int any)
{
    if (p->kind == DYN_VEC_IVFPQ) {
        if (graph || (any & VEC_ANY_HEURISTIC))
            JS_ThrowTypeError(ctx, "VectorIndex: m, efConstruction and dyna.heuristic do not apply to index \"ivfpq\"");
        else if (quant != DYN_VEC_F32)
            JS_ThrowTypeError(ctx, "VectorIndex: index \"ivfpq\" takes no quantization \"sq8\" or \"binary\"");
        else if ((any & VEC_ANY_FACTOR) && !p->rerank)
            JS_ThrowTypeError(ctx, "VectorIndex: dyna.rerankFactor needs dyna.rerank true");
        else
            return 0;
        return -1;
    }
    if (any & VEC_ANY_IVF)
        JS_ThrowTypeError(ctx, "VectorIndex: dyna.nlist, dyna.nprobe and dyna.pqM apply only to index \"ivfpq\"");
    else if ((any & VEC_ANY_RERANK) && quant == DYN_VEC_F32)
        JS_ThrowTypeError(ctx, "VectorIndex: dyna.rerank applies only to quantization \"sq8\" or \"binary\"");
    else if ((any & VEC_ANY_FACTOR) && (quant == DYN_VEC_F32 || !p->rerank))
        JS_ThrowTypeError(ctx, "VectorIndex: dyna.rerankFactor applies only to quantization \"sq8\" or \"binary\" with dyna.rerank true");
    else if (p->kind == DYN_VEC_FLAT
        && (graph || (any & (VEC_ANY_SEED | VEC_ANY_FALLBACK | VEC_ANY_HEURISTIC))
            || ((any & VEC_ANY_EF) && quant == DYN_VEC_F32)))
        JS_ThrowTypeError(ctx, "VectorIndex: m, efConstruction and the dyna options apply only to index \"hnsw\" (a quantized flat index takes dyna.efSearch, dyna.rerank and dyna.rerankFactor)");
    else
        return 0;
    return -1;
}

static JSValue vec_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    dyn_vec_params_t p;
    double d;
    int has_m = 0, has_efc = 0, any_meta = 0;
    uint32_t quant = 0;
    vec_w* w;
    JSValue r, dv;
    memset(&p, 0, sizeof(p));
    p.metric = DYN_VEC_L2;
    p.kind = DYN_VEC_HNSW;
    p.M = 16;
    p.efc = 200;
    p.efs = 128;
    p.heuristic = 1;
    p.exact_fallback = 1;
    p.rerank = 1;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o))
        return JS_ThrowTypeError(ctx, "VectorIndex: options must be an object with dims");
    if (dyn_opts_strict(ctx, o, vec_ctor_keys, countof(vec_ctor_keys)))
        return JS_EXCEPTION;
    dv = JS_GetPropertyStr(ctx, o, "dims");
    if (JS_IsException(dv))
        return JS_EXCEPTION;
    if (JS_IsUndefined(dv))
        return JS_ThrowTypeError(ctx, "VectorIndex: dims is required");
    if (vec_int(ctx, dv, "VectorIndex: ", "dims", 1, DYN_VEC_MAX_DIM, &d)) {
        JS_FreeValue(ctx, dv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, dv);
    p.dim = (uint32_t)d;
    if (vec_opt_enum(ctx, o, "metric", vec_metric_names, "\"l2\", \"cosine\", \"ip\"", &p.metric)
        || vec_opt_enum(ctx, o, "index", vec_kind_names, "\"hnsw\", \"flat\", \"ivfpq\"", &p.kind)
        || vec_opt_enum(ctx, o, "quantization", vec_quant_names, "\"f32\", \"sq8\", \"binary\"", &quant))
        return JS_EXCEPTION;
    p.quant = quant;
    if (vec_opt_int(ctx, o, "VectorIndex: ", "m", DYN_VEC_MIN_M, DYN_VEC_MAX_M, &d, &has_m))
        return JS_EXCEPTION;
    if (has_m)
        p.M = (uint32_t)d;
    if (vec_opt_int(ctx, o, "VectorIndex: ", "efConstruction", 1, DYN_VEC_MAX_EF, &d, &has_efc))
        return JS_EXCEPTION;
    if (has_efc)
        p.efc = (uint32_t)d;
    if (vec_meta(ctx, o, &p, &any_meta))
        return JS_EXCEPTION;
    if (vec_check_kind(ctx, &p, quant, has_m || has_efc, any_meta))
        return JS_EXCEPTION;
    w = (vec_w*)calloc(1, sizeof(*w));
    if (!w)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_vec_init(&w->v, &p)) {
        vec_dispose(w);
        return JS_ThrowOutOfMemory(ctx);
    }
    w->trained = vec_trained(&w->v);
    r = dyn_res_wrap(ctx, new_target, vec_class_id, w, vec_dispose);
    return r;
}

DYN_MUST_USE static int vec_view(JSContext* ctx, JSValueConst v, const char* fn, const char* what,
    int* type, void** p, size_t* bytes)
{
    JSValue buf;
    double off, bl;
    int vt, r;
    size_t size;
    uint8_t* base;
    r = JS_GetViewInfo(ctx, v, &buf, &off, &bl, &vt);
    if (r < 0)
        return -1;
    if (r == 0 || (vt != JS_TYPED_ARRAY_FLOAT32 && vt != JS_TYPED_ARRAY_UINT32 && vt != JS_TYPED_ARRAY_BIG_UINT64)) {
        if (r > 0)
            JS_FreeValue(ctx, buf);
        *type = -1;
        return 0;
    }
    base = JS_GetArrayBuffer(ctx, &size, buf);
    JS_FreeValue(ctx, buf);
    if (!base) {
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_ThrowTypeError(ctx, "VectorIndex.%s: %s is detached", fn, what);
        return -1;
    }
    buf = JS_GetTypedArrayBuffer(ctx, v, NULL, NULL, NULL);
    if (JS_IsException(buf)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        JS_ThrowTypeError(ctx, "VectorIndex.%s: %s is out of bounds of its buffer", fn, what);
        return -1;
    }
    JS_FreeValue(ctx, buf);
    *type = vt;
    *p = base + (size_t)off;
    *bytes = (size_t)bl;
    return 0;
}

DYN_MUST_USE static int vec_f32_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* what,
    const float** p, size_t* n)
{
    int t;
    void* q;
    size_t b;
    if (vec_view(ctx, v, fn, what, &t, &q, &b))
        return -1;
    if (t != JS_TYPED_ARRAY_FLOAT32) {
        JS_ThrowTypeError(ctx, "VectorIndex.%s: %s must be a Float32Array", fn, what);
        return -1;
    }
    *p = (const float*)q;
    *n = b / 4;
    return 0;
}

DYN_MUST_USE static int vec_ids_arg(JSContext* ctx, JSValueConst v, const char* fn, uint64_t** out, size_t* n)
{
    int t;
    void* q;
    size_t b, i, c;
    uint64_t* ids;
    if (vec_view(ctx, v, fn, "ids", &t, &q, &b))
        return -1;
    if (t != JS_TYPED_ARRAY_UINT32 && t != JS_TYPED_ARRAY_BIG_UINT64) {
        JS_ThrowTypeError(ctx, "VectorIndex.%s: ids must be a BigUint64Array or Uint32Array", fn);
        return -1;
    }
    c = t == JS_TYPED_ARRAY_UINT32 ? b / 4 : b / 8;
    if (c > DYN_VEC_MAX_SIZE) {
        JS_ThrowRangeError(ctx, "VectorIndex.%s: too many ids", fn);
        return -1;
    }
    ids = (uint64_t*)malloc((c ? c : 1) * sizeof(uint64_t));
    if (!ids) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (t == JS_TYPED_ARRAY_UINT32)
        for (i = 0; i < c; i++)
            ids[i] = ((const uint32_t*)q)[i];
    else if (c)
        memcpy(ids, q, c * sizeof(uint64_t));
    *out = ids;
    *n = c;
    return 0;
}

DYN_MUST_USE static int vec_id_value(JSContext* ctx, JSValueConst v, const char* fn, uint64_t* out)
{
    if (JS_IsNumber(v)) {
        double d;
        JS_ToFloat64(ctx, &d, v);
        if (!(d >= 0 && d <= 9007199254740991.0) || d != floor(d))
            return 0;
        *out = (uint64_t)d;
        return 1;
    }
    if (JS_IsBigInt(ctx, v)) {
        int64_t s;
        JSValue back;
        int same;
        if (JS_ToBigInt64(ctx, &s, v))
            return -1;
        back = JS_NewBigUint64(ctx, (uint64_t)s);
        if (JS_IsException(back))
            return -1;
        same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!same || (uint64_t)s == DYN_VEC_NOID)
            return 0;
        *out = (uint64_t)s;
        return 1;
    }
    JS_ThrowTypeError(ctx, "VectorIndex.%s: id must be a number or a bigint", fn);
    return -1;
}

static JSValue vec_has(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    vec_w* w = vec_sync_get(ctx, this_val, "has");
    uint64_t id;
    int r;
    if (!w)
        return JS_EXCEPTION;
    r = vec_id_value(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "has", &id);
    if (r < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, r > 0 && dyn_vec_find(&w->v, id) != DYN_VEC_NONE);
}

static JSValue vec_remove(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    vec_w* w = vec_sync_get(ctx, this_val, "remove");
    uint64_t* ids;
    size_t n, i;
    uint32_t c = 0;
    if (!w)
        return JS_EXCEPTION;
    if (vec_ids_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "remove", &ids, &n))
        return JS_EXCEPTION;
    for (i = 0; i < n; i++)
        c += (uint32_t)dyn_vec_remove(&w->v, ids[i]);
    free(ids);
    w->size = w->v.live;
    return JS_NewUint32(ctx, c);
}

typedef struct {
    int kind, owned, held;
    dyn_roar_t roar;
    dyn_bitset_t bits;
    uint64_t* ids;
    dyn_vec_filter_t f;
    JSValue hold;
} vec_filter_own;

DYN_MUST_USE static int vec_filter_arg(JSContext* ctx, JSValueConst fv, const char* fn, int copy,
    vec_filter_own* fo)
{
    (void)copy;
    if (JS_IsUndefined(fv))
        return 0;
    if (JS_IsObject(fv)) {
        int t;
        void* q;
        size_t b;
        if (vec_view(ctx, fv, fn, "filter", &t, &q, &b))
            return -1;
        if (t == JS_TYPED_ARRAY_BIG_UINT64) {
            size_t c = b / 8;
            fo->ids = (uint64_t*)malloc((c ? c : 1) * sizeof(uint64_t));
            if (!fo->ids) {
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            if (c)
                memcpy(fo->ids, q, c * sizeof(uint64_t));
            if (!dyn_vec_ids_sorted(fo->ids, c)) {
                JS_ThrowRangeError(ctx, "VectorIndex.%s: a BigUint64Array filter must be sorted ascending with no duplicates", fn);
                return -1;
            }
            fo->kind = 3;
            fo->f.ids = fo->ids;
            fo->f.nids = c;
            return 0;
        }
    }
#ifdef CONFIG_NATIVE_MODULE_MMAPDS
    if (JS_IsObject(fv)) {
        uint64_t* ids = NULL;
        size_t n = 0;
        int mr = mds_roar_extract_u64_ids(ctx, fv, &ids, &n);
        if (mr < 0)
            return -1;
        if (mr == 0) {
            mr = mds_bitset_extract_u64_ids(ctx, fv, &ids, &n);
            if (mr < 0)
                return -1;
        }
        if (mr > 0) {
            fo->ids = ids;
            fo->kind = 3;
            fo->f.ids = fo->ids;
            fo->f.nids = n;
            return 0;
        }
    }
#endif
    JS_ThrowTypeError(ctx, "VectorIndex.%s: filter must be a sorted BigUint64Array, or a RoaringBitmap or BitSet from dyna:mmapds", fn);
    return -1;
}

static void vec_filter_release(JSContext* ctx, vec_filter_own* fo)
{
    if (fo->held)
        JS_FreeValue(ctx, fo->hold);
    if (fo->owned && fo->kind == 1)
        dyn_roar_clear(&fo->roar);
    free(fo->bits.words);
    free(fo->ids);
    memset(fo, 0, sizeof(*fo));
}

enum { VEC_JOB_ADD,
    VEC_JOB_SEARCH,
    VEC_JOB_BATCH,
    VEC_JOB_TRAIN,
    VEC_JOB_SAVE };

typedef struct {
    JSContext* ctx;
    int hit;
} vec_stop_t;

struct vec_job {
    JSValue self, wake;
    DynResource* r;
    vec_w* w;
    vec_job* next;
    uint64_t* ids;
    float* vecs;
    vec_filter_own fo;
    dyn_vec_hit_t* hits;
    uint32_t* cnt;
    float* sample;
    JSValue pathv;
    char* path;
    dyn_persist_save_opt so;
    dyn_persist_err pe;
    vec_stop_t stop;
    int op, rc, borrow;
    uint32_t seen, nb, k, ef, nprobe, ns, nlist;
    int fsync, prc;
};

DYN_MUST_USE static int vec_def(JSContext* ctx, JSValueConst o, const char* key, JSValue v, int flags)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, key, v, flags) < 0 ? -1 : 0;
}

static JSValue vec_persist_throw(JSContext* ctx, const char* op, const char* path,
    const dyn_persist_err* e)
{
    JSValue err = JS_NewError(ctx);
    char msg[512];
    if (JS_IsException(err))
        return err;
    snprintf(msg, sizeof msg, "VectorIndex.%s(\"%.200s\"): %s: %s", op, path,
        dyn_persist_strerror(e->code), e->msg);
    if (vec_def(ctx, err, "message", JS_NewString(ctx, msg), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) ||
        vec_def(ctx, err, "code", JS_NewString(ctx, dyn_persist_code_name(e->code)), JS_PROP_C_W_E) ||
        (e->sys_errno && vec_def(ctx, err, "errno", JS_NewInt32(ctx, e->sys_errno), JS_PROP_C_W_E))) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, err);
}

static const char* const vec_save_keys[] = { "fsync", "incremental" };
static const char* const vec_load_keys[] = { "mmap", "verify" };

DYN_MUST_USE static int vec_persist_bools(JSContext* ctx, JSValueConst opts, const char* fn,
    const char* a, int* va, const char* b, int* vb)
{
    if (JS_IsUndefined(opts) || JS_IsNull(opts))
        return 0;
    if (!JS_IsObject(opts) || JS_IsFunction(ctx, opts)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    return dyn_opt_bool(ctx, opts, a, fn, va) || dyn_opt_bool(ctx, opts, b, fn, vb) ? -1 : 0;
}

DYN_MUST_USE static int vec_save_run(dyn_vec_t* v, const char* path, int do_fsync, dyn_persist_save_opt* o, dyn_persist_err* e, int* prc)
{
    dyn_vec_pack_t pk;
    dyn_persist_save_opt so;
    if (dyn_vec_pack(v, &pk)) {
        dyn_vec_pack_free(&pk);
        return DYN_VEC_ENOMEM;
    }
    memset(&so, 0, sizeof so);
    so.fsync = do_fsync;
    *prc = dyn_persist_save(&pk.w, path, &so, e);
    dyn_vec_pack_free(&pk);
    *o = so;
    return DYN_VEC_OK;
}

static JSValue vec_save_result(JSContext* ctx, JSValueConst path, const dyn_persist_save_opt* o)
{
    JSValue out = JS_NewObject(ctx);
    if (JS_IsException(out))
        return out;
    if (vec_def(ctx, out, "path", JS_DupValue(ctx, path), JS_PROP_C_W_E) ||
        vec_def(ctx, out, "bytes", JS_NewInt64(ctx, (int64_t)o->file_size), JS_PROP_C_W_E) ||
        vec_def(ctx, out, "written", JS_NewInt64(ctx, (int64_t)o->bytes_written), JS_PROP_C_W_E) ||
        vec_def(ctx, out, "incremental", JS_FALSE, JS_PROP_C_W_E)) {
        JS_FreeValue(ctx, out);
        return JS_EXCEPTION;
    }
    return out;
}

typedef struct {
    char* path;
    int use_mmap;
    int verify;
    dyn_persist_r* r;
    dyn_persist_err e;
    const char* why;
    int open_rc;
    int unpack_rc;
    vec_w* w;
} vec_load_job;

static int vec_load_run(vec_load_job* l)
{
    l->open_rc = dyn_persist_open(l->path, l->use_mmap ? DYN_PERSIST_MODE_MMAP : DYN_PERSIST_MODE_COPY, l->verify,
        DYN_VEC_PERSIST_TYPE, &l->r, &l->e);
    if (l->open_rc)
        return 0;
    l->w = (vec_w*)calloc(1, sizeof(*l->w));
    if (!l->w) {
        l->unpack_rc = DYN_VEC_ENOMEM;
        return 0;
    }
    l->unpack_rc = dyn_vec_unpack(&l->w->v, l->r, l->use_mmap, &l->why);
    return 0;
}

static void vec_load_release(vec_load_job* l)
{
    if (l->w) {
        if (!l->unpack_rc)
            dyn_vec_free(&l->w->v);
        free(l->w);
    }
    if (l->r)
        dyn_persist_release(l->r);
    free(l->path);
}

static JSValue vec_load_finish(JSContext* ctx, vec_load_job* l, const char* op)
{
    vec_w* w;
    if (l->open_rc) {
        if (l->open_rc == DYN_PERSIST_E_TYPE)
            snprintf(l->e.msg, sizeof l->e.msg, "the file holds another dyna persist type, not a VectorIndex");
        return vec_persist_throw(ctx, op, l->path, &l->e);
    }
    if (l->unpack_rc) {
        if (!l->why)
            return JS_ThrowOutOfMemory(ctx);
        l->e.code = DYN_PERSIST_E_CORRUPT;
        l->e.sys_errno = 0;
        snprintf(l->e.msg, sizeof l->e.msg, "%s", l->why);
        return vec_persist_throw(ctx, op, l->path, &l->e);
    }
    w = l->w;
    l->w = NULL;
    w->size = w->v.live;
    w->trained = vec_trained(&w->v);
    if (dyn_vec_borrows(&w->v)) {
        w->map = l->r;
        l->r = NULL;
    }
    return dyn_res_wrap(ctx, JS_UNDEFINED, vec_class_id, w, vec_dispose);
}

static int vec_poll(void* ud)
{
    vec_stop_t* s = (vec_stop_t*)ud;
    if (!s->hit) {
        int st = dyn_fiber_cancel_state();
        s->hit = st > 0 || (st < 0 && JS_CheckInterrupt(s->ctx) != 0);
    }
    return s->hit;
}

static void vec_job_free(JSContext* ctx, vec_job* j)
{
    JS_FreeValue(ctx, j->self);
    JS_FreeValue(ctx, j->pathv);
    free(j->path);
    free(j->ids);
    free(j->vecs);
    free(j->hits);
    free(j->cnt);
    vec_filter_release(ctx, &j->fo);
    free(j->sample);
    free(j);
}

static const char* vec_job_name(const vec_job* j)
{
    static const char* const names[] = { "add", "search", "searchBatch", "train", "saveOffload" };
    return names[j->op];
}

static uint64_t vec_ivf_work(const vec_job* j)
{
    const dyn_vec_t* v = &j->w->v;
    uint32_t nlist, pq_m, nprobe;
    uint64_t per, table, probes, rows;
    if (!dyn_vec_ivf_trained(v))
        return 0;
    dyn_vec_ivf_shape(v, &nlist, &pq_m, &nprobe);
    table = (uint64_t)v->dim * 256u;
    per = (uint64_t)v->dim * nlist;
    if (j->op == VEC_JOB_ADD) {
        per += table;
    } else {
        if (j->nprobe)
            nprobe = j->nprobe;
        probes = j->fo.held || j->fo.kind || nprobe > nlist ? nlist : nprobe;
        per += (v->metric == DYN_VEC_L2 ? probes : 1) * table + (uint64_t)v->live * probes / nlist * pq_m;
        if (v->keep) {
            rows = (j->ef > (uint64_t)j->k * 4 ? j->ef : (uint64_t)j->k * 4) * v->pool;
            per += (rows < v->live ? rows : v->live) * v->dim * 4;
        }
    }
    return j->nb && per > UINT64_MAX / j->nb ? UINT64_MAX : j->nb * per;
}

static uint64_t vec_job_work(const vec_job* j)
{
    const dyn_vec_t* v = &j->w->v;
    uint64_t per;
    if (j->op == VEC_JOB_TRAIN || j->op == VEC_JOB_SAVE)
        return VEC_OFFLOAD_MIN;
    if (v->kind == DYN_VEC_IVFPQ)
        return vec_ivf_work(j);
    if (j->op == VEC_JOB_ADD)
        per = v->kind == DYN_VEC_HNSW ? v->efc : 1;
    else
        per = v->kind == DYN_VEC_HNSW ? j->ef : (uint64_t)v->live + 1;
    return (uint64_t)j->nb * v->dim * per;
}

static uint32_t vec_poll_stride(const vec_job* j)
{
    uint64_t per = vec_job_work(j) / (j->nb ? j->nb : 1);
    return per >= VEC_POLL_WORK ? 1 : (uint32_t)(VEC_POLL_WORK / (per ? per : 1));
}

DYN_MUST_USE static int vec_job_run(vec_job* j)
{
    dyn_vec_t* v = &j->w->v;
    uint32_t i, dim = v->dim, stride;
    int rc;
    if (j->op == VEC_JOB_SAVE)
        return vec_save_run(v, j->path, j->fsync, &j->so, &j->pe, &j->prc);
    if (j->op == VEC_JOB_TRAIN) {
        dyn_vpq_train_t t;
        memset(&t, 0, sizeof t);
        t.nlist = j->nlist;
        t.poll = vec_poll;
        t.ud = &j->stop;
        return dyn_vec_ivf_train(v, &t, j->sample, j->ns);
    }
    if (j->op == VEC_JOB_ADD && v->kind == DYN_VEC_IVFPQ)
        return dyn_vec_ivf_add(v, j->ids, j->vecs, j->nb, 0, vec_poll, &j->stop);
    if (j->op == VEC_JOB_ADD) {
        rc = dyn_vec_reserve(v, j->nb);
        if (rc)
            return rc;
        rc = dyn_vec_train(v, j->vecs, j->nb);
        if (rc)
            return rc;
        stride = vec_poll_stride(j);
        for (i = 0; i < j->nb; i++) {
            if (i && i % stride == 0 && vec_poll(&j->stop))
                return DYN_VEC_EINTR;
            rc = dyn_vec_add(v, j->ids[i], j->vecs + (size_t)i * dim);
            if (rc)
                return rc;
        }
        return DYN_VEC_OK;
    }
    stride = vec_poll_stride(j);
    for (i = 0; i < j->nb; i++) {
        if (i && i % stride == 0 && vec_poll(&j->stop))
            return DYN_VEC_EINTR;
        const float* q = j->vecs + (size_t)i * dim;
        const dyn_vec_filter_t* f = j->fo.kind ? &j->fo.f : NULL;
        dyn_vec_hit_t* out = j->hits + (size_t)i * j->k;
        rc = v->kind == DYN_VEC_IVFPQ ? dyn_vec_ivf_search(v, q, j->k, j->ef, j->nprobe, f, out, &j->cnt[i])
                                      : dyn_vec_search(v, q, j->k, j->ef, f, out, &j->cnt[i]);
        if (rc)
            return rc;
    }
    return DYN_VEC_OK;
}

static void vec_enqueue(vec_w* w, vec_job* j)
{
    if (w->tail)
        w->tail->next = j;
    else
        w->head = j;
    w->tail = j;
}

DYN_MUST_USE static int vec_wait_turn(JSContext* ctx, vec_w* w, vec_job* j)
{
    while (w->head != j) {
        JSValue fns[2], p, r;
        p = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(p))
            return -1;
        JS_FreeValue(ctx, fns[1]);
        j->wake = fns[0];
        r = dyn_fiber_await(ctx, p);
        JS_FreeValue(ctx, j->wake);
        j->wake = JS_UNDEFINED;
        if (JS_IsException(r))
            return -1;
        JS_FreeValue(ctx, r);
    }
    return 0;
}

static JSValue vec_wake_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)argc;
    return JS_Call(ctx, argv[0], JS_UNDEFINED, 0, NULL);
}

DYN_MUST_USE static int vec_leave(JSContext* ctx, vec_w* w, vec_job* j)
{
    JSValue wake, r, e = JS_UNDEFINED;
    vec_job *prev = NULL, *at;
    int had;
    for (at = w->head; at != j; at = at->next)
        prev = at;
    if (prev)
        prev->next = j->next;
    else
        w->head = j->next;
    if (w->tail == j)
        w->tail = prev;
    if (prev)
        return 0;
    w->size = w->v.live;
    w->trained = vec_trained(&w->v);
    if (!w->head || JS_IsUndefined(w->head->wake))
        return 0;
    wake = w->head->wake;
    w->head->wake = JS_UNDEFINED;
    had = JS_HasException(ctx);
    if (had && JS_HasUncatchableException(ctx)) {
        if (JS_EnqueueJob(ctx, vec_wake_job, 1, (JSValueConst*)&wake))
            JS_SetUncatchableException(ctx, 1);
        JS_FreeValue(ctx, wake);
        return 0;
    }
    if (had)
        e = JS_GetException(ctx);
    r = JS_Call(ctx, wake, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(ctx, wake);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, e);
        return -1;
    }
    JS_FreeValue(ctx, r);
    if (had)
        JS_Throw(ctx, e);
    return 0;
}

DYN_MUST_USE static int vec_u64_cmp(const void* a, const void* b)
{
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return x < y ? -1 : x > y;
}

DYN_MUST_USE static int vec_add_present(JSContext* ctx, vec_job* j)
{
    uint32_t i;
    for (i = 0; i < j->nb; i++)
        if (dyn_vec_find(&j->w->v, j->ids[i]) != DYN_VEC_NONE) {
            JS_ThrowRangeError(ctx, "VectorIndex.add: id %llu is already in the index", (unsigned long long)j->ids[i]);
            return -1;
        }
    if ((uint64_t)j->w->v.n + j->nb > DYN_VEC_MAX_SIZE) {
        vec_throw(ctx, DYN_VEC_EFULL, "add");
        return -1;
    }
    return 0;
}

static JSValue vec_new_ta(JSContext* ctx, JSTypedArrayEnum type, uint32_t n, void** p)
{
    JSValue len = JS_NewInt64(ctx, n), ta, ab;
    size_t off, bl, size;
    uint8_t* base;
    ta = JS_NewTypedArray(ctx, 1, (JSValueConst*)&len, type);
    if (JS_IsException(ta))
        return ta;
    ab = JS_GetTypedArrayBuffer(ctx, ta, &off, &bl, NULL);
    if (JS_IsException(ab)) {
        JS_FreeValue(ctx, ta);
        return ab;
    }
    base = JS_GetArrayBuffer(ctx, &size, ab);
    JS_FreeValue(ctx, ab);
    if (!base && n) {
        JS_FreeValue(ctx, ta);
        return JS_EXCEPTION;
    }
    *p = base ? base + off : NULL;
    return ta;
}

static JSValue vec_job_result(JSContext* ctx, vec_job* j)
{
    uint32_t rows = j->op == VEC_JOB_SEARCH ? j->cnt[0] : j->nb * j->k, i;
    void *pi, *pd, *pc = NULL;
    JSValue o, ids, ds, cs = JS_UNDEFINED;
    ids = vec_new_ta(ctx, JS_TYPED_ARRAY_BIG_UINT64, rows, &pi);
    if (JS_IsException(ids))
        return ids;
    ds = vec_new_ta(ctx, JS_TYPED_ARRAY_FLOAT32, rows, &pd);
    if (JS_IsException(ds)) {
        JS_FreeValue(ctx, ids);
        return ds;
    }
    if (j->op == VEC_JOB_BATCH) {
        cs = vec_new_ta(ctx, JS_TYPED_ARRAY_UINT32, j->nb, &pc);
        if (JS_IsException(cs)) {
            JS_FreeValue(ctx, ids);
            JS_FreeValue(ctx, ds);
            return cs;
        }
    }
    for (i = 0; i < rows; i++) {
        uint32_t q = j->op == VEC_JOB_SEARCH ? 0 : i / j->k, t = j->op == VEC_JOB_SEARCH ? i : i % j->k;
        int live = t < j->cnt[q];
        ((uint64_t*)pi)[i] = live ? j->hits[i].s : DYN_VEC_NOID;
        ((float*)pd)[i] = live ? (float)j->hits[i].d : (float)INFINITY;
    }
    if (pc)
        memcpy(pc, j->cnt, (size_t)j->nb * sizeof(uint32_t));
    o = JS_NewObject(ctx);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, ids);
        JS_FreeValue(ctx, ds);
        JS_FreeValue(ctx, cs);
        return o;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "ids", ids, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, ds);
        JS_FreeValue(ctx, cs);
    } else if (JS_DefinePropertyValueStr(ctx, o, "distances", ds, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, cs);
    } else if (JS_IsUndefined(cs) || JS_DefinePropertyValueStr(ctx, o, "counts", cs, JS_PROP_C_W_E) >= 0) {
        return o;
    }
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static JSValue vec_job_entry(JSContext* ctx, void* arg)
{
    vec_job* j = (vec_job*)arg;
    vec_w* w = j->w;
    JSValue r = JS_EXCEPTION;
    if (vec_wait_turn(ctx, w, j) || (j->op == VEC_JOB_ADD && vec_add_present(ctx, j))) {
        if (vec_leave(ctx, w, j))
            r = JS_EXCEPTION;
    } else {
        int off = !j->borrow && vec_job_work(j) >= VEC_OFFLOAD_MIN && dyn_fiber_any();
        j->stop.ctx = ctx;
        j->rc = DYN_OFFLOAD_CPU_IF(off, vec_job_run(j));
        if (vec_leave(ctx, w, j) || JS_HasException(ctx))
            r = JS_EXCEPTION;
        else if (j->rc)
            r = vec_throw(ctx, j->rc, vec_job_name(j));
        else if (j->op == VEC_JOB_SAVE)
            r = j->prc ? vec_persist_throw(ctx, "saveOffload", j->path, &j->pe) : vec_save_result(ctx, j->pathv, &j->so);
        else if (j->op == VEC_JOB_ADD || j->op == VEC_JOB_TRAIN)
            r = JS_UNDEFINED;
        else
            r = vec_job_result(ctx, j);
    }
    j->r->async_users--;
    vec_job_free(ctx, j);
    return r;
}

static JSValue vec_rejected(JSContext* ctx)
{
    JSValue e, funcs[2], p, r;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    e = JS_GetException(ctx);
    p = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, e);
        return p;
    }
    r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&e);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, e);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return p;
}

DYN_MUST_USE static int vec_prepare_add(JSContext* ctx, vec_job* j, int argc, JSValueConst* argv)
{
    const float* x;
    size_t n, nv, i;
    uint64_t* s;
    if (vec_ids_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "add", &j->ids, &n))
        return -1;
    j->nb = (uint32_t)n;
    if (vec_f32_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "add", "vectors", &x, &nv))
        return -1;
    if (nv != (size_t)j->nb * j->w->v.dim) {
        JS_ThrowRangeError(ctx, "VectorIndex.add: vectors has length %zu, expected ids.length * dims = %zu", nv, (size_t)j->nb * j->w->v.dim);
        return -1;
    }
    j->vecs = (float*)malloc((nv ? nv : 1) * sizeof(float));
    s = (uint64_t*)malloc((n ? n : 1) * sizeof(uint64_t));
    if (!j->vecs || !s) {
        free(s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(j->vecs, x, nv * sizeof(float));
    for (i = 0; i < n; i++) {
        uint64_t id = j->ids[i];
        if (id == DYN_VEC_NOID) {
            free(s);
            JS_ThrowRangeError(ctx, "VectorIndex.add: id 18446744073709551615 is reserved");
            return -1;
        }
        s[i] = id;
    }
    if (n >= 256u) {
        uint64_t* tmp = (uint64_t*)malloc(n * sizeof(uint64_t));
        if (tmp) {
            uint64_t* src = s;
            uint64_t* dst = tmp;
            unsigned shift;
            for (shift = 0u; shift < 64u; shift += 8u) {
                size_t cnt[256] = { 0 };
                size_t off = 0u;
                unsigned b0 = (unsigned)((src[0] >> shift) & 0xffu);
                for (i = 0; i < n; i++)
                    cnt[(unsigned)((src[i] >> shift) & 0xffu)]++;
                if (cnt[b0] == n)
                    continue;
                for (unsigned b = 0u; b < 256u; b++) {
                    size_t c = cnt[b];
                    cnt[b] = off;
                    off += c;
                }
                for (i = 0; i < n; i++) {
                    unsigned b = (unsigned)((src[i] >> shift) & 0xffu);
                    dst[cnt[b]++] = src[i];
                }
                {
                    uint64_t* sw = src;
                    src = dst;
                    dst = sw;
                }
            }
            for (i = 1; i < n; i++) {
                if (src[i] == src[i - 1]) {
                    JS_ThrowRangeError(ctx, "VectorIndex.add: id %llu appears twice in the batch", (unsigned long long)src[i]);
                    free(tmp);
                    free(s);
                    return -1;
                }
            }
            free(tmp);
            free(s);
            s = NULL;
        }
    }
    if (s) {
        qsort(s, n, sizeof(uint64_t), vec_u64_cmp);
        for (i = 1; i < n; i++) {
            if (s[i] == s[i - 1]) {
                JS_ThrowRangeError(ctx, "VectorIndex.add: id %llu appears twice in the batch", (unsigned long long)s[i]);
                free(s);
                return -1;
            }
        }
        free(s);
    }
    for (i = 0; i < j->nb; i++) {
        int rc = dyn_vec_check(&j->w->v, j->vecs + i * j->w->v.dim);
        if (rc) {
            vec_throw(ctx, rc, "add");
            return -1;
        }
    }
    return 0;
}

DYN_MUST_USE static int vec_prepare_train(JSContext* ctx, vec_job* j, int argc, JSValueConst* argv)
{
    const float* x;
    size_t nv;
    uint32_t dim = j->w->v.dim;
    int rc;
    if (j->w->v.kind != DYN_VEC_IVFPQ) {
        JS_ThrowTypeError(ctx, "VectorIndex.train: applies only to index \"ivfpq\"");
        return -1;
    }
    if (j->w->trained) {
        vec_throw(ctx, DYN_VEC_ETRAINED, "train");
        return -1;
    }
    if (vec_f32_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "train", "vectors", &x, &nv))
        return -1;
    if (nv % dim != 0) {
        JS_ThrowRangeError(ctx, "VectorIndex.train: vectors has length %zu, not a multiple of dims %u", nv, dim);
        return -1;
    }
    if (nv / dim > DYN_VEC_MAX_SIZE) {
        JS_ThrowRangeError(ctx, "VectorIndex.train: vectors has %zu rows, the limit is %u", nv / dim, DYN_VEC_MAX_SIZE);
        return -1;
    }
    rc = dyn_vec_ivf_sample(&j->w->v, x, (uint32_t)(nv / dim), &j->sample, &j->ns, &j->nlist);
    if (rc) {
        vec_throw(ctx, rc, "train");
        return -1;
    }
    return 0;
}

static const char* const vec_search_keys[] = { "efSearch", "filter", "nprobe" };

DYN_MUST_USE static int vec_prepare_search(JSContext* ctx, vec_job* j, int argc, JSValueConst* argv)
{
    const char* fn = vec_job_name(j);
    const float* q;
    size_t nv, i;
    double d;
    int has;
    char fq[48];
    vec_w* w = j->w;
    snprintf(fq, sizeof(fq), "VectorIndex.%s: ", fn);
    if (vec_int(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, fq, "k", 1, DYN_VEC_MAX_K, &d))
        return -1;
    j->k = (uint32_t)d;
    j->ef = w->v.efs;
    if (dyn_opts_bag(ctx, argc, argv, 2, vec_search_keys, countof(vec_search_keys), "VectorIndex"))
        return -1;
    if (argc > 2 && JS_IsObject(argv[2])) {
        JSValue fv;
        if (vec_opt_int(ctx, argv[2], fq, "efSearch", 1, DYN_VEC_MAX_EF, &d, &has))
            return -1;
        if (has)
            j->ef = (uint32_t)d;
        if (vec_opt_int(ctx, argv[2], fq, "nprobe", 1, DYN_VPQ_MAX_NLIST, &d, &has))
            return -1;
        if (has) {
            if (w->v.kind != DYN_VEC_IVFPQ) {
                JS_ThrowTypeError(ctx, "%snprobe applies only to index \"ivfpq\"", fq);
                return -1;
            }
            j->nprobe = (uint32_t)d;
        }
        fv = JS_GetPropertyStr(ctx, argv[2], "filter");
        if (JS_IsException(fv))
            return -1;
        j->fo.hold = fv;
        j->fo.held = 1;
    }
    if (vec_f32_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, fn, j->op == VEC_JOB_SEARCH ? "query" : "queries", &q, &nv))
        return -1;
    if (j->op == VEC_JOB_SEARCH ? nv != w->v.dim : nv % w->v.dim != 0) {
        if (j->op == VEC_JOB_SEARCH)
            JS_ThrowRangeError(ctx, "VectorIndex.search: query has length %zu, the index dims is %u", nv, w->v.dim);
        else
            JS_ThrowRangeError(ctx, "VectorIndex.searchBatch: queries has length %zu, not a multiple of dims %u", nv, w->v.dim);
        return -1;
    }
    if (nv / w->v.dim > DYN_VEC_MAX_SIZE || (uint64_t)(nv / w->v.dim) * j->k > 0x7FFFFFFFu) {
        JS_ThrowRangeError(ctx, "VectorIndex.%s: queries * k is too large", fn);
        return -1;
    }
    j->nb = (uint32_t)(nv / w->v.dim);
    j->vecs = (float*)malloc((nv ? nv : 1) * sizeof(float));
    j->hits = (dyn_vec_hit_t*)malloc(dyn_sat_mul(dyn_sat_mla(j->nb, j->k, 1), sizeof(dyn_vec_hit_t)));
    j->cnt = (uint32_t*)calloc((size_t)j->nb + 1, sizeof(uint32_t));
    if (!j->vecs || !j->hits || !j->cnt) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(j->vecs, q, nv * sizeof(float));
    for (i = 0; i < j->nb; i++) {
        int rc = dyn_vec_check(&w->v, j->vecs + i * w->v.dim);
        if (rc) {
            vec_throw(ctx, rc, fn);
            return -1;
        }
    }
    j->borrow = !vec_pending(w) && j->seen == w->starts && vec_job_work(j) < VEC_OFFLOAD_MIN;
    if (j->fo.held) {
        JSValue fv = j->fo.hold;
        if (vec_filter_arg(ctx, fv, fn, !j->borrow, &j->fo))
            return -1;
        if (!j->borrow) {
            j->fo.held = 0;
            JS_FreeValue(ctx, fv);
        }
    }
    return 0;
}

DYN_MUST_USE static int vec_prepare_save(JSContext* ctx, vec_job* j, int argc, JSValueConst* argv)
{
    const char* path;
    int incremental = 0;
    path = dyn_path_borrow(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "VectorIndex.saveOffload(path, opts?): path", NULL);
    if (!path)
        return -1;
    j->path = strdup(path);
    if (!j->path) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    j->pathv = JS_DupValue(ctx, argv[0]);
    j->fsync = 1;
    if (dyn_opts_bag(ctx, argc, argv, 1, vec_save_keys, countof(vec_save_keys), "VectorIndex.saveOffload"))
        return -1;
    return vec_persist_bools(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "VectorIndex.saveOffload", "fsync", &j->fsync, "incremental", &incremental);
}

static JSValue vec_start(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int op)
{
    DynResource* r = dyn_res_get(ctx, this_val, vec_class_id);
    vec_job* j;
    JSValue p;
    int bad;
    if (!r)
        return vec_rejected(ctx);
    j = (vec_job*)calloc(1, sizeof(*j));
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return vec_rejected(ctx);
    }
    j->op = op;
    j->r = r;
    j->w = (vec_w*)r->native;
    j->self = JS_UNDEFINED;
    j->wake = JS_UNDEFINED;
    j->pathv = JS_UNDEFINED;
    j->seen = j->w->starts;
    r->async_users++;
    bad = op == VEC_JOB_SAVE ? vec_prepare_save(ctx, j, argc, argv)
        : op == VEC_JOB_ADD ? vec_prepare_add(ctx, j, argc, argv)
        : op == VEC_JOB_TRAIN ? vec_prepare_train(ctx, j, argc, argv)
                              : vec_prepare_search(ctx, j, argc, argv);
    if (bad) {
        r->async_users--;
        vec_job_free(ctx, j);
        return vec_rejected(ctx);
    }
    if (j->seen != j->w->starts) {
        if (j->borrow) {
            JSValue fv = JS_DupValue(ctx, j->fo.hold);
            vec_filter_release(ctx, &j->fo);
            j->borrow = 0;
            bad = vec_filter_arg(ctx, fv, vec_job_name(j), 1, &j->fo);
            JS_FreeValue(ctx, fv);
            if (bad) {
                r->async_users--;
                vec_job_free(ctx, j);
                return vec_rejected(ctx);
            }
        }
    }
    j->self = JS_DupValue(ctx, this_val);
    j->w->starts++;
    vec_enqueue(j->w, j);
    p = dyn_fiber_start(ctx, vec_job_entry, j);
    if (JS_IsException(p)) {
        r->async_users--;
        if (vec_leave(ctx, j->w, j))
            p = JS_EXCEPTION;
        vec_job_free(ctx, j);
    }
    return p;
}

static JSValue vec_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return vec_start(ctx, this_val, argc, argv, VEC_JOB_ADD);
}

static JSValue vec_search(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return vec_start(ctx, this_val, argc, argv, VEC_JOB_SEARCH);
}

static JSValue vec_search_batch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return vec_start(ctx, this_val, argc, argv, VEC_JOB_BATCH);
}

static JSValue vec_train(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return vec_start(ctx, this_val, argc, argv, VEC_JOB_TRAIN);
}

static JSValue vec_save_offload(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return vec_start(ctx, this_val, argc, argv, VEC_JOB_SAVE);
}

static JSValue vec_get_trained(JSContext* ctx, JSValueConst this_val)
{
    vec_w* w = (vec_w*)dyn_res_native(ctx, this_val, vec_class_id);
    return w ? JS_NewBool(ctx, w->trained) : JS_EXCEPTION;
}

static JSValue vec_get_size(JSContext* ctx, JSValueConst this_val)
{
    vec_w* w = (vec_w*)dyn_res_native(ctx, this_val, vec_class_id);
    return w ? JS_NewUint32(ctx, w->size) : JS_EXCEPTION;
}

static JSValue vec_get_dims(JSContext* ctx, JSValueConst this_val)
{
    vec_w* w = (vec_w*)dyn_res_native(ctx, this_val, vec_class_id);
    return w ? JS_NewUint32(ctx, w->v.dim) : JS_EXCEPTION;
}

static JSValue vec_get_metric(JSContext* ctx, JSValueConst this_val)
{
    vec_w* w = (vec_w*)dyn_res_native(ctx, this_val, vec_class_id);
    return w ? JS_NewString(ctx, vec_metric_names[w->v.metric]) : JS_EXCEPTION;
}

static JSValue vec_get_index(JSContext* ctx, JSValueConst this_val)
{
    vec_w* w = (vec_w*)dyn_res_native(ctx, this_val, vec_class_id);
    return w ? JS_NewString(ctx, vec_kind_names[w->v.kind]) : JS_EXCEPTION;
}

static JSValue vec_save(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    vec_w* w = vec_sync_get(ctx, this_val, "save");
    dyn_persist_save_opt o;
    dyn_persist_err e;
    const char* path;
    int do_fsync = 1, incremental = 0, prc = 0;
    if (!w)
        return JS_EXCEPTION;
    path = dyn_path_borrow(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "VectorIndex.save(path, opts?): path", NULL);
    if (!path)
        return JS_EXCEPTION;
    if (dyn_opts_bag(ctx, argc, argv, 1, vec_save_keys, countof(vec_save_keys), "VectorIndex.save"))
        return JS_EXCEPTION;
    if (vec_persist_bools(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "VectorIndex.save", "fsync", &do_fsync,
            "incremental", &incremental))
        return JS_EXCEPTION;
    w = vec_sync_get(ctx, this_val, "save");
    if (!w)
        return JS_EXCEPTION;
    if (vec_save_run(&w->v, path, do_fsync, &o, &e, &prc))
        return JS_ThrowOutOfMemory(ctx);
    if (prc)
        return vec_persist_throw(ctx, "save", path, &e);
    return vec_save_result(ctx, argv[0], &o);
}

DYN_MUST_USE static int vec_load_prepare(JSContext* ctx, vec_load_job* l, int argc, JSValueConst* argv, const char* op)
{
    char who[64], what[80];
    const char* path;
    snprintf(who, sizeof who, "VectorIndex.%s", op);
    dyn_fmt_clip(what, sizeof what, "%s(path, opts?): path", who);
    l->verify = 1;
    path = dyn_path_borrow(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, what, NULL);
    if (!path)
        return -1;
    l->path = strdup(path);
    if (!l->path) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (dyn_opts_bag(ctx, argc, argv, 1, vec_load_keys, countof(vec_load_keys), who))
        return -1;
    return vec_persist_bools(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who, "mmap", &l->use_mmap, "verify", &l->verify);
}

static JSValue vec_load(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    vec_load_job l;
    JSValue res = JS_EXCEPTION;
    (void)this_val;
    memset(&l, 0, sizeof l);
    if (!vec_load_prepare(ctx, &l, argc, argv, "load")) {
        (void)vec_load_run(&l);
        res = vec_load_finish(ctx, &l, "load");
    }
    vec_load_release(&l);
    return res;
}

static JSValue vec_load_entry(JSContext* ctx, void* arg)
{
    vec_load_job* l = (vec_load_job*)arg;
    JSValue res;
    (void)DYN_OFFLOAD_CPU(vec_load_run(l));
    res = vec_load_finish(ctx, l, "loadOffload");
    vec_load_release(l);
    free(l);
    return res;
}

static JSValue vec_load_offload(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    vec_load_job* l = (vec_load_job*)calloc(1, sizeof *l);
    JSValue p;
    (void)this_val;
    if (!l) {
        JS_ThrowOutOfMemory(ctx);
        return vec_rejected(ctx);
    }
    if (vec_load_prepare(ctx, l, argc, argv, "loadOffload")) {
        vec_load_release(l);
        free(l);
        return vec_rejected(ctx);
    }
    p = dyn_fiber_start(ctx, vec_load_entry, l);
    if (JS_IsException(p)) {
        vec_load_release(l);
        free(l);
    }
    return p;
}

static JSValue vec_get_quant(JSContext* ctx, JSValueConst this_val)
{
    vec_w* w = (vec_w*)dyn_res_native(ctx, this_val, vec_class_id);
    return w ? JS_NewString(ctx, vec_quant_names[w->v.quant]) : JS_EXCEPTION;
}

static const JSCFunctionListEntry vec_proto[] = {
    JS_CFUNC_DEF("add", 2, vec_add),
    JS_CFUNC_DEF("train", 1, vec_train),
    JS_CFUNC_DEF("search", 3, vec_search),
    JS_CFUNC_DEF("searchBatch", 3, vec_search_batch),
    JS_CFUNC_DEF("remove", 1, vec_remove),
    JS_CFUNC_DEF("has", 1, vec_has),
    JS_CFUNC_DEF("save", 1, vec_save),
    JS_CFUNC_DEF("saveOffload", 1, vec_save_offload),
    JS_CGETSET_DEF("size", vec_get_size, NULL),
    JS_CGETSET_DEF("dims", vec_get_dims, NULL),
    JS_CGETSET_DEF("metric", vec_get_metric, NULL),
    JS_CGETSET_DEF("index", vec_get_index, NULL),
    JS_CGETSET_DEF("quantization", vec_get_quant, NULL),
    JS_CGETSET_DEF("trained", vec_get_trained, NULL),
};

DYN_MUST_USE static int vec_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto, ctor;
    int rc;
    if (dyn_register_class(ctx, m, &vec_class_id, &vec_class, vec_proto,
            countof(vec_proto), vec_ctor, "VectorIndex")
        < 0)
        return -1;
    proto = JS_GetClassProto(ctx, vec_class_id);
    ctor = JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    if (!JS_IsFunction(ctx, ctor)) {
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    rc = JS_DefinePropertyValueStr(ctx, ctor, "load", JS_NewCFunction(ctx, vec_load, "load", 1),
        JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    if (rc >= 0)
        rc = JS_DefinePropertyValueStr(ctx, ctor, "loadOffload", JS_NewCFunction(ctx, vec_load_offload, "loadOffload", 1),
            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, ctor);
    if (rc < 0)
        return -1;
    if (vec_rerank_init(ctx, m) < 0)
        return -1;
    return vec_muvera_init(ctx, m);
}

int js_nat_init_vec(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:vec", vec_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "VectorIndex") < 0)
        return -1;
    if (vec_rerank_exports(ctx, m) < 0)
        return -1;
    return vec_muvera_exports(ctx, m);
}

#endif
