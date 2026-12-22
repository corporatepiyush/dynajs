#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-csr.h"

MDS_DEFINE_STORE_OPS_NOCOMPACT(mds_csr_ops, csr);
static int mds_csr_ops_val_open(void* st) { return mds_csr_validate_open((csr_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_csr_cid;

static int mds_csr_parse_edges(JSContext* ctx, JSValueConst val, uint32_t nodes,
    mds_csr_edge_t** out_edges, size_t* out_n)
{
    *out_edges = NULL;
    *out_n = 0;
    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "CSRGraph: edges must be an Array");
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t n = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n == 0u)
        return 0;
    mds_csr_edge_t* edges = (mds_csr_edge_t*)malloc((size_t)n * sizeof(mds_csr_edge_t));
    if (!edges) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (uint32_t i = 0; i < n; i++) {
        JSValue ev = JS_GetPropertyUint32(ctx, val, i);
        if (JS_IsException(ev)) {
            free(edges);
            return -1;
        }
        if (!JS_IsArray(ctx, ev)) {
            JS_FreeValue(ctx, ev);
            free(edges);
            JS_ThrowTypeError(ctx, "CSRGraph: each edge must be [src, dst, weight?]");
            return -1;
        }
        JSValue s0 = JS_GetPropertyUint32(ctx, ev, 0);
        if (JS_IsException(s0)) {
            JS_FreeValue(ctx, ev);
            free(edges);
            return -1;
        }
        JSValue s1 = JS_GetPropertyUint32(ctx, ev, 1);
        if (JS_IsException(s1)) {
            JS_FreeValue(ctx, s0);
            JS_FreeValue(ctx, ev);
            free(edges);
            return -1;
        }
        JSValue s2 = JS_GetPropertyUint32(ctx, ev, 2);
        JS_FreeValue(ctx, ev);
        if (JS_IsException(s2)) {
            JS_FreeValue(ctx, s0);
            JS_FreeValue(ctx, s1);
            free(edges);
            return -1;
        }
        double ds = 0.0, dd = 0.0, dw = 1.0;
        if (!JS_IsNumber(s0) || !JS_IsNumber(s1) || JS_ToFloat64(ctx, &ds, s0) < 0 || JS_ToFloat64(ctx, &dd, s1) < 0
            || !isfinite(ds) || !isfinite(dd) || ds != floor(ds) || dd != floor(dd)
            || ds < 0.0 || dd < 0.0 || ds >= (double)nodes || dd >= (double)nodes) {
            JS_FreeValue(ctx, s0);
            JS_FreeValue(ctx, s1);
            JS_FreeValue(ctx, s2);
            free(edges);
            JS_ThrowRangeError(ctx, "CSRGraph: edge endpoint out of range");
            return -1;
        }
        if (!JS_IsUndefined(s2)) {
            if (!JS_IsNumber(s2) || JS_ToFloat64(ctx, &dw, s2) < 0 || isnan(dw) || (isinf(dw) && dw < 0.0)) {
                JS_FreeValue(ctx, s0);
                JS_FreeValue(ctx, s1);
                JS_FreeValue(ctx, s2);
                free(edges);
                JS_ThrowRangeError(ctx, "CSRGraph: invalid edge weight");
                return -1;
            }
        }
        JS_FreeValue(ctx, s0);
        JS_FreeValue(ctx, s1);
        JS_FreeValue(ctx, s2);
        edges[i].src = (uint32_t)ds;
        edges[i].dst = (uint32_t)dd;
        edges[i].w = dw;
    }
    *out_edges = edges;
    *out_n = n;
    return 0;
}

static int mds_csr_parse_directed(JSContext* ctx, JSValueConst opt_val, int* out_dir)
{
    *out_dir = 1;
    if (JS_IsUndefined(opt_val) || JS_IsNull(opt_val))
        return 0;
    if (!JS_IsObject(opt_val)) {
        JS_ThrowTypeError(ctx, "CSRGraph: options must be an object");
        return -1;
    }
    JSValue dv = mds_js_get_own_prop(ctx, opt_val, "directed");
    if (JS_IsException(dv))
        return -1;
    if (!JS_IsUndefined(dv)) {
        if (!JS_IsBool(dv)) {
            JS_FreeValue(ctx, dv);
            JS_ThrowTypeError(ctx, "CSRGraph: directed must be a boolean");
            return -1;
        }
        *out_dir = JS_ToBool(ctx, dv) ? 1 : 0;
    }
    JS_FreeValue(ctx, dv);
    return 0;
}

static JSValue mds_csr_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "CSRGraph: options object with nodes and edges is required");
    int plain = mds_js_is_plain_opts(ctx, argv[0]);
    if (plain < 0)
        return JS_EXCEPTION;
    if (!plain)
        return JS_ThrowTypeError(ctx, "CSRGraph: options object with nodes and edges is required");
    int directed = 1;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "CSRGraph") < 0)
        return JS_EXCEPTION;
    if (mds_csr_parse_directed(ctx, argv[0], &directed) < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    JSValue nv = mds_js_get_own_prop(ctx, argv[0], "nodes");
    if (JS_IsException(nv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    double dn = 0.0;
    if (!JS_IsNumber(nv) || JS_ToFloat64(ctx, &dn, nv) < 0 || !isfinite(dn) || dn != floor(dn)
        || dn < 0.0 || dn > (double)(1u << 26)) {
        JS_FreeValue(ctx, nv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "CSRGraph: nodes must be an integer 0..2^26");
    }
    JS_FreeValue(ctx, nv);
    uint32_t nodes = (uint32_t)dn;
    JSValue ev = mds_js_get_own_prop(ctx, argv[0], "edges");
    if (JS_IsException(ev)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (JS_IsUndefined(ev)) {
        JS_FreeValue(ctx, ev);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowTypeError(ctx, "CSRGraph: options.edges is required");
    }
    mds_csr_edge_t* edges = NULL;
    size_t nedges = 0;
    int erc = mds_csr_parse_edges(ctx, ev, nodes, &edges, &nedges);
    JS_FreeValue(ctx, ev);
    if (erc < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    csr_store_t* st = NULL;
    int rc = mds_csr_ops_create_st(MDS_KIND_CSRGRAPH, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK) {
        free(edges);
        return mds_js_throw(ctx, rc, "CSRGraph");
    }
    rc = mds_csr_init(st, nodes, edges, nedges, directed);
    free(edges);
    if (rc != MDS_OK) {
        (void)csr_store_close(st);
        return mds_js_throw(ctx, rc, "CSRGraph");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)csr_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_csr_ops;
    obj->kind = MDS_KIND_CSRGRAPH;
    return dyn_res_wrap(ctx, new_target, mds_csr_cid, obj, mds_js_common_dispose);
}

static JSValue mds_csr_open(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_CSRGRAPH, mds_csr_cid, &mds_csr_ops, mds_csr_ops_open_st, mds_csr_ops_val_open, "CSRGraph.open");
}

static JSValue mds_csr_nodes(JSContext* ctx, JSValueConst this_val)
{
    MDS_GET_OBJ(o, ctx, this_val, mds_csr_cid, 0, "CSRGraph.nodes");
    if (!o)
        return JS_EXCEPTION;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(o->st);
    return JS_NewUint32(ctx, sm->nodes);
}

static JSValue mds_csr_edge_count(JSContext* ctx, JSValueConst this_val)
{
    MDS_GET_OBJ(o, ctx, this_val, mds_csr_cid, 0, "CSRGraph.edgeCount");
    if (!o)
        return JS_EXCEPTION;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(o->st);
    return JS_NewInt64(ctx, (int64_t)sm->edges);
}

static JSValue mds_csr_degree_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, this_val, mds_csr_cid, 0, "CSRGraph.degree");
    if (!o)
        return JS_EXCEPTION;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(o->st);
    double dv = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &dv, argv[0]) < 0
        || !isfinite(dv) || dv != floor(dv) || dv < 0.0 || dv >= (double)sm->nodes)
        return JS_ThrowRangeError(ctx, "CSRGraph.degree: node out of range");
    uint32_t deg = 0;
    int rc = mds_csr_degree(o->st, (uint32_t)dv, &deg);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CSRGraph.degree");
    return JS_NewUint32(ctx, deg);
}

static JSValue mds_csr_nbrs_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "CSRGraph.weights" : "CSRGraph.neighbors";
    MDS_GET_OBJ(o, ctx, this_val, mds_csr_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(o->st);
    double dv = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &dv, argv[0]) < 0
        || !isfinite(dv) || dv != floor(dv) || dv < 0.0 || dv >= (double)sm->nodes)
        return JS_ThrowRangeError(ctx, "%s: node out of range", who);
    uint32_t* col = NULL;
    double* w = NULL;
    uint32_t cnt = 0;
    int rc = mds_csr_neighbors(o->st, (uint32_t)dv, magic ? NULL : &col, magic ? &w : NULL, &cnt);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (magic)
        return mds_js_take_ta(ctx, w, (size_t)cnt * sizeof(double), "Float64Array");
    return mds_js_take_ta(ctx, col, (size_t)cnt * sizeof(uint32_t), "Uint32Array");
}

typedef struct {
    uint32_t src;
    uint32_t nodes;
    int32_t* dist;
} mds_csr_bfs_ud_t;

static void mds_csr_bfs_work(mds_async_job_t* j)
{
    mds_csr_bfs_ud_t* u = (mds_csr_bfs_ud_t*)j->udata;
    u->dist = (int32_t*)malloc((u->nodes ? (size_t)u->nodes : 1u) * sizeof(int32_t));
    if (!u->dist) {
        j->err = MDS_ERR_OOM;
        return;
    }
    j->err = mds_csr_bfs(j->obj->st, u->src, u->dist);
}

static JSValue mds_csr_bfs_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_csr_bfs_ud_t* u = (mds_csr_bfs_ud_t*)j->udata;
    int32_t* d = u->dist;
    u->dist = NULL;
    return mds_js_take_ta(ctx, d, (size_t)u->nodes * sizeof(int32_t), "Int32Array");
}

static void mds_csr_bfs_free(mds_async_job_t* j)
{
    mds_csr_bfs_ud_t* u = (mds_csr_bfs_ud_t*)j->udata;
    free(u->dist);
    free(u);
}

static JSValue mds_csr_bfs_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, this_val, mds_csr_cid, 0, "CSRGraph.bfs");
    if (!o)
        return JS_EXCEPTION;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(o->st);
    double dv = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &dv, argv[0]) < 0
        || !isfinite(dv) || dv != floor(dv) || dv < 0.0 || dv >= (double)sm->nodes)
        return JS_ThrowRangeError(ctx, "CSRGraph.bfs: source node out of range");
    mds_csr_bfs_ud_t* u = (mds_csr_bfs_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->src = (uint32_t)dv;
    u->nodes = sm->nodes;
    return mds_js_submit_job(ctx, this_val, mds_csr_cid, 0, mds_csr_bfs_work, mds_csr_bfs_finish,
        mds_csr_bfs_free, u, "CSRGraph.bfs");
}

typedef struct {
    uint32_t src;
    uint32_t nodes;
    double* dist;
    int32_t* prev;
} mds_csr_dij_ud_t;

static void mds_csr_dij_work(mds_async_job_t* j)
{
    mds_csr_dij_ud_t* u = (mds_csr_dij_ud_t*)j->udata;
    u->dist = (double*)malloc((u->nodes ? (size_t)u->nodes : 1u) * sizeof(double));
    u->prev = (int32_t*)malloc((u->nodes ? (size_t)u->nodes : 1u) * sizeof(int32_t));
    if (!u->dist || !u->prev) {
        j->err = MDS_ERR_OOM;
        return;
    }
    j->err = mds_csr_dijkstra(j->obj->st, u->src, u->dist, u->prev);
}

static JSValue mds_csr_dij_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_csr_dij_ud_t* u = (mds_csr_dij_ud_t*)j->udata;
    double* d = u->dist;
    int32_t* p = u->prev;
    u->dist = NULL;
    u->prev = NULL;
    JSValue td = mds_js_take_ta(ctx, d, (size_t)u->nodes * sizeof(double), "Float64Array");
    if (JS_IsException(td)) {
        free(p);
        return td;
    }
    JSValue tp = mds_js_take_ta(ctx, p, (size_t)u->nodes * sizeof(int32_t), "Int32Array");
    if (JS_IsException(tp)) {
        JS_FreeValue(ctx, td);
        return tp;
    }
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, td);
        JS_FreeValue(ctx, tp);
        return obj;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "dist", td, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, tp);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "prev", tp, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static void mds_csr_dij_free(mds_async_job_t* j)
{
    mds_csr_dij_ud_t* u = (mds_csr_dij_ud_t*)j->udata;
    free(u->dist);
    free(u->prev);
    free(u);
}

static JSValue mds_csr_dij_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, this_val, mds_csr_cid, 0, "CSRGraph.dijkstra");
    if (!o)
        return JS_EXCEPTION;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(o->st);
    double dv = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &dv, argv[0]) < 0
        || !isfinite(dv) || dv != floor(dv) || dv < 0.0 || dv >= (double)sm->nodes)
        return JS_ThrowRangeError(ctx, "CSRGraph.dijkstra: source node out of range");
    mds_csr_dij_ud_t* u = (mds_csr_dij_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->src = (uint32_t)dv;
    u->nodes = sm->nodes;
    return mds_js_submit_job(ctx, this_val, mds_csr_cid, 0, mds_csr_dij_work, mds_csr_dij_finish,
        mds_csr_dij_free, u, "CSRGraph.dijkstra");
}

typedef struct {
    double damping;
    double tol;
    double* rank;
    uint32_t iters;
    uint32_t nodes;
} mds_csr_pr_ud_t;

static void mds_csr_pr_work(mds_async_job_t* j)
{
    mds_csr_pr_ud_t* u = (mds_csr_pr_ud_t*)j->udata;
    u->rank = (double*)malloc((u->nodes ? (size_t)u->nodes : 1u) * sizeof(double));
    if (!u->rank) {
        j->err = MDS_ERR_OOM;
        return;
    }
    j->err = mds_csr_pagerank(j->obj->st, u->damping, u->iters, u->tol, u->rank);
}

static JSValue mds_csr_pr_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_csr_pr_ud_t* u = (mds_csr_pr_ud_t*)j->udata;
    double* r = u->rank;
    u->rank = NULL;
    return mds_js_take_ta(ctx, r, (size_t)u->nodes * sizeof(double), "Float64Array");
}

static void mds_csr_pr_free(mds_async_job_t* j)
{
    mds_csr_pr_ud_t* u = (mds_csr_pr_ud_t*)j->udata;
    free(u->rank);
    free(u);
}

static JSValue mds_csr_pr_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, this_val, mds_csr_cid, 0, "CSRGraph.pagerank");
    if (!o)
        return JS_EXCEPTION;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(o->st);
    double damping = 0.85, tol = 1e-10;
    uint32_t iters = 100u;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        static const char* const prkeys[] = { "damping", "iterations", "tolerance" };
        int plain = mds_js_is_plain_opts(ctx, argv[0]);
        if (plain < 0)
            return JS_EXCEPTION;
        if (!plain)
            return JS_ThrowTypeError(ctx, "CSRGraph.pagerank: options must be a plain object");
        if (dyn_opts_strict(ctx, argv[0], prkeys, 3) < 0)
            return JS_EXCEPTION;
        JSValue v = mds_js_get_own_prop(ctx, argv[0], "damping");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &damping, v) < 0 || !(damping >= 0.0 && damping <= 1.0)) {
                JS_FreeValue(ctx, v);
                return JS_ThrowRangeError(ctx, "CSRGraph.pagerank: damping must be in [0, 1]");
            }
        }
        JS_FreeValue(ctx, v);
        v = mds_js_get_own_prop(ctx, argv[0], "iterations");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            double di = 0.0;
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &di, v) < 0 || !isfinite(di) || di != floor(di)
                || di < 0.0 || di > (double)UINT32_MAX) {
                JS_FreeValue(ctx, v);
                return JS_ThrowRangeError(ctx, "CSRGraph.pagerank: invalid iterations");
            }
            iters = (uint32_t)di;
        }
        JS_FreeValue(ctx, v);
        v = mds_js_get_own_prop(ctx, argv[0], "tolerance");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &tol, v) < 0 || !isfinite(tol) || tol < 0.0) {
                JS_FreeValue(ctx, v);
                return JS_ThrowRangeError(ctx, "CSRGraph.pagerank: invalid tolerance");
            }
        }
        JS_FreeValue(ctx, v);
    }
    mds_csr_pr_ud_t* u = (mds_csr_pr_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->damping = damping;
    u->iters = iters;
    u->tol = tol;
    u->nodes = sm->nodes;
    return mds_js_submit_job(ctx, this_val, mds_csr_cid, 0, mds_csr_pr_work, mds_csr_pr_finish,
        mds_csr_pr_free, u, "CSRGraph.pagerank");
}

typedef struct {
    uint32_t nodes;
    uint32_t count;
    uint32_t* labels;
} mds_csr_cc_ud_t;

static void mds_csr_cc_work(mds_async_job_t* j)
{
    mds_csr_cc_ud_t* u = (mds_csr_cc_ud_t*)j->udata;
    u->labels = (uint32_t*)malloc((u->nodes ? (size_t)u->nodes : 1u) * sizeof(uint32_t));
    if (!u->labels) {
        j->err = MDS_ERR_OOM;
        return;
    }
    j->err = mds_csr_components(j->obj->st, u->labels, &u->count);
}

static JSValue mds_csr_cc_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_csr_cc_ud_t* u = (mds_csr_cc_ud_t*)j->udata;
    uint32_t* l = u->labels;
    u->labels = NULL;
    JSValue tl = mds_js_take_ta(ctx, l, (size_t)u->nodes * sizeof(uint32_t), "Uint32Array");
    if (JS_IsException(tl))
        return tl;
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, tl);
        return obj;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "count", JS_NewUint32(ctx, u->count), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, tl);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "labels", tl, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static void mds_csr_cc_free(mds_async_job_t* j)
{
    mds_csr_cc_ud_t* u = (mds_csr_cc_ud_t*)j->udata;
    free(u->labels);
    free(u);
}

static JSValue mds_csr_cc_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, this_val, mds_csr_cid, 0, "CSRGraph.components");
    if (!o)
        return JS_EXCEPTION;
    const mds_csr_smeta_t* sm = (const mds_csr_smeta_t*)csr_store_smeta_const(o->st);
    mds_csr_cc_ud_t* u = (mds_csr_cc_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->nodes = sm->nodes;
    return mds_js_submit_job(ctx, this_val, mds_csr_cid, 0, mds_csr_cc_work, mds_csr_cc_finish,
        mds_csr_cc_free, u, "CSRGraph.components");
}

static JSValue mds_csr_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_csr_cid, "CSRGraph.persist");
}

static JSValue mds_csr_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_csr_cid, "CSRGraph.verify");
}

static JSValue mds_csr_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_csr_cid, "CSRGraph.evictCold");
}

static JSValue mds_csr_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_csr_cid, "CSRGraph.mmapStats");
}

static const JSCFunctionListEntry mds_csr_proto[] = {
    JS_CGETSET_DEF("nodes", mds_csr_nodes, NULL),
    JS_CGETSET_DEF("edgeCount", mds_csr_edge_count, NULL),
    JS_CFUNC_DEF("degree", 1, mds_csr_degree_js),
    JS_CFUNC_MAGIC_DEF("neighbors", 1, mds_csr_nbrs_js, 0),
    JS_CFUNC_MAGIC_DEF("weights", 1, mds_csr_nbrs_js, 1),
    JS_CFUNC_DEF("bfs", 1, mds_csr_bfs_js),
    JS_CFUNC_DEF("dijkstra", 1, mds_csr_dij_js),
    JS_CFUNC_DEF("pagerank", 1, mds_csr_pr_js),
    JS_CFUNC_DEF("components", 0, mds_csr_cc_js),
    JS_CFUNC_DEF("persist", 1, mds_csr_persist),
    JS_CFUNC_DEF("verify", 0, mds_csr_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_csr_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_csr_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapCSRGraph", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_csr_static[] = {
    JS_CFUNC_DEF("open", 1, mds_csr_open),
};

static JSClassDef mds_csr_class = { "CSRGraph", .finalizer = dyn_res_finalizer };

int mds_csr_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &mds_csr_cid, &mds_csr_class,
        mds_csr_proto, countof(mds_csr_proto), mds_csr_static, countof(mds_csr_static),
        mds_csr_ctor, "CSRGraph");
}

#endif
