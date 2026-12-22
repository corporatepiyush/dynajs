#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-graph.h"

MDS_DEFINE_STORE_OPS(mds_gr_ops, gr, mds_graph_compact(s));
static int mds_gr_ops_val_open(void* st) { return mds_graph_validate_open((gr_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_gr_cid;

static JSValue mds_gr_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Graph: expected a single options object");
    int directed = 1, weighted = 0;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        int plain = mds_js_is_plain_opts(ctx, argv[0]);
        if (plain < 0)
            return JS_EXCEPTION;
        if (!plain)
            return JS_ThrowTypeError(ctx, "Graph: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Graph") < 0)
            return JS_EXCEPTION;
        JSValue dv = mds_js_get_own_prop(ctx, argv[0], "directed");
        if (JS_IsException(dv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(dv)) {
            if (!JS_IsBool(dv)) {
                JS_FreeValue(ctx, dv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowTypeError(ctx, "Graph: directed must be a boolean");
            }
            directed = JS_ToBool(ctx, dv) ? 1 : 0;
        }
        JS_FreeValue(ctx, dv);
        JSValue wv = mds_js_get_own_prop(ctx, argv[0], "weighted");
        if (JS_IsException(wv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(wv)) {
            if (!JS_IsBool(wv)) {
                JS_FreeValue(ctx, wv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowTypeError(ctx, "Graph: weighted must be a boolean");
            }
            weighted = JS_ToBool(ctx, wv) ? 1 : 0;
        }
        JS_FreeValue(ctx, wv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    gr_store_t* st = NULL;
    int rc = mds_gr_ops_create_st(MDS_KIND_GRAPH, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Graph");
    rc = mds_graph_init(st, directed, weighted);
    if (rc != MDS_OK) {
        (void)gr_store_close(st);
        return mds_js_throw(ctx, rc, "Graph");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)gr_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_gr_ops;
    obj->kind = MDS_KIND_GRAPH;
    return dyn_res_wrap(ctx, new_target, mds_gr_cid, obj, mds_js_common_dispose);
}

static JSValue mds_gr_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_GRAPH, mds_gr_cid, &mds_gr_ops, mds_gr_ops_open_st, mds_gr_ops_val_open, "Graph.open");
}

static int mds_gr_node_arg(JSContext* ctx, JSValueConst v, uint32_t max_excl, uint32_t* out, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)
        || d < 0.0 || d >= (double)max_excl) {
        JS_ThrowRangeError(ctx, "%s: node id out of range", who);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static JSValue mds_gr_add_node_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_gr_cid, 1, "Graph.addNode");
    if (!o)
        return JS_EXCEPTION;
    uint32_t id = 0u;
    int rc = mds_graph_add_node(o->st, &id);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Graph.addNode");
    return JS_NewUint32(ctx, id);
}

static JSValue mds_gr_add_edge_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_gr_cid, 1, "Graph.addEdge");
    if (!o)
        return JS_EXCEPTION;
    uint32_t u = 0u, v = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Graph.addEdge: u and v required");
    if (mds_gr_node_arg(ctx, argv[0], DYN_GRAPH_MAX_NODES, &u, "Graph.addEdge") < 0
        || mds_gr_node_arg(ctx, argv[1], DYN_GRAPH_MAX_NODES, &v, "Graph.addEdge") < 0)
        return JS_EXCEPTION;
    double w = 1.0;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsNumber(argv[2]) || JS_ToFloat64(ctx, &w, argv[2]) < 0 || !isfinite(w))
            return JS_ThrowRangeError(ctx, "Graph.addEdge: weight must be finite");
    }
    uint8_t type = 0u;
    if (argc > 3 && !JS_IsUndefined(argv[3])) {
        double dt = 0.0;
        if (!JS_IsNumber(argv[3]) || JS_ToFloat64(ctx, &dt, argv[3]) < 0 || !isfinite(dt)
            || dt != floor(dt) || dt < 0.0 || dt >= (double)DYN_GRAPH_MAX_TYPES)
            return JS_ThrowRangeError(ctx, "Graph.addEdge: type must be 0..31");
        type = (uint8_t)dt;
    }
    int rc = mds_graph_add_edge(o->st, u, v, w, type);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Graph.addEdge");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_gr_has_edge_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_gr_cid, 0, "Graph.hasEdge");
    if (!o)
        return JS_EXCEPTION;
    double du = 0.0, dv = 0.0;
    if (argc < 2 || !JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1])
        || JS_ToFloat64(ctx, &du, argv[0]) < 0 || JS_ToFloat64(ctx, &dv, argv[1]) < 0
        || du < 0.0 || dv < 0.0 || du != floor(du) || dv != floor(dv)
        || du >= (double)DYN_GRAPH_MAX_NODES || dv >= (double)DYN_GRAPH_MAX_NODES)
        return JS_FALSE;
    int has = 0;
    int rc = mds_graph_has_edge(o->st, (uint32_t)du, (uint32_t)dv, &has);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Graph.hasEdge");
    return JS_NewBool(ctx, has);
}

static JSValue mds_gr_nbrs_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_gr_cid, 0, "Graph.neighbors");
    if (!o)
        return JS_EXCEPTION;
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)gr_store_smeta_const(o->st);
    uint32_t u = 0u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Graph.neighbors: node required");
    if (mds_gr_node_arg(ctx, argv[0], sm->node_count, &u, "Graph.neighbors") < 0)
        return JS_EXCEPTION;
    uint32_t* nbrs = NULL;
    uint32_t cnt = 0u;
    int rc = mds_graph_neighbors(o->st, u, &nbrs, &cnt);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Graph.neighbors");
    return mds_js_take_ta(ctx, nbrs, (size_t)cnt * sizeof(uint32_t), "Uint32Array");
}

static JSValue mds_gr_export_csr_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_gr_cid, 0, "Graph.exportCSR");
    if (!o)
        return JS_EXCEPTION;
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)gr_store_smeta_const(o->st);
    dyn_gk_csr_t csr;
    uint8_t* types = NULL;
    int rc = mds_graph_to_csr(o->st, DYN_GRAPH_ALL_TYPES, sm->weighted ? 1 : 0, &csr, &types);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Graph.exportCSR");

    JSValue toff = mds_js_copy_ta(ctx, csr.off, ((size_t)csr.n + 1u) * sizeof(int32_t), "Int32Array");
    if (JS_IsException(toff)) {
        dyn_gk_csr_free(&csr);
        free(types);
        return JS_EXCEPTION;
    }
    JSValue tedg = mds_js_copy_ta(ctx, csr.tgt, (size_t)csr.m * sizeof(int32_t), "Int32Array");
    if (JS_IsException(tedg)) {
        JS_FreeValue(ctx, toff);
        dyn_gk_csr_free(&csr);
        free(types);
        return JS_EXCEPTION;
    }
    JSValue tw = JS_UNDEFINED;
    if (sm->weighted && csr.w) {
        tw = mds_js_copy_ta(ctx, csr.w, (size_t)csr.m * sizeof(double), "Float64Array");
        if (JS_IsException(tw)) {
            JS_FreeValue(ctx, toff);
            JS_FreeValue(ctx, tedg);
            dyn_gk_csr_free(&csr);
            free(types);
            return JS_EXCEPTION;
        }
    }
    size_t m_cnt = (size_t)csr.m;
    dyn_gk_csr_free(&csr);
    JSValue tt = types ? mds_js_take_ta(ctx, types, m_cnt, "Uint8Array") : JS_UNDEFINED;
    if (JS_IsException(tt)) {
        JS_FreeValue(ctx, toff);
        JS_FreeValue(ctx, tedg);
        JS_FreeValue(ctx, tw);
        return JS_EXCEPTION;
    }
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, toff);
        JS_FreeValue(ctx, tedg);
        JS_FreeValue(ctx, tw);
        JS_FreeValue(ctx, tt);
        return obj;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "offsets", toff, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, tedg);
        JS_FreeValue(ctx, tw);
        JS_FreeValue(ctx, tt);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "edges", tedg, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, tw);
        JS_FreeValue(ctx, tt);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(tw) && JS_DefinePropertyValueStr(ctx, obj, "weights", tw, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, tt);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(tt) && JS_DefinePropertyValueStr(ctx, obj, "types", tt, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "directed", JS_NewBool(ctx, sm->directed != 0u), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

// Unified offloaded graphk analytics runner
enum {
    MDS_GA_BFS = 0,
    MDS_GA_DFS = 1,
    MDS_GA_DIJKSTRA = 2,
    MDS_GA_TOPO = 3,
    MDS_GA_SCC = 4,
    MDS_GA_WCC = 5,
    MDS_GA_PAGERANK = 6,
    MDS_GA_LOUVAIN = 7,
    MDS_GA_CORES = 8,
    MDS_GA_TRIANGLES = 9,
    MDS_GA_SHORTEST_PATH = 10,
    MDS_GA_MAXFLOW = 11,
    MDS_GA_BRIDGES = 12,
    MDS_GA_ARTICULATION = 13,
    MDS_GA_DOMINATORS = 14
};

typedef struct {
    double fparam0;
    double fparam1;
    uint64_t seed;
    int32_t* i32_a;
    int32_t* i32_b;
    double* f64_a;
    uint8_t* u8_a;
    double scalar0;
    double scalar1;
    int op;
    uint32_t src;
    uint32_t dst;
    uint32_t type_mask;
    uint32_t uparam0;
    uint32_t n;
    uint32_t out_n;
    uint32_t count0;
    uint32_t count1;
    int gk_err;
} mds_ga_ud_t;

static void mds_ga_work(mds_async_job_t* j)
{
    mds_ga_ud_t* u = (mds_ga_ud_t*)j->udata;
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)gr_store_smeta_const(j->obj->st);
    u->n = sm->node_count;
    int need_w = (u->op == MDS_GA_DIJKSTRA || u->op == MDS_GA_SHORTEST_PATH
        || u->op == MDS_GA_PAGERANK || u->op == MDS_GA_LOUVAIN || u->op == MDS_GA_MAXFLOW);
    dyn_gk_csr_t csr;
    int rc = mds_graph_to_csr(j->obj->st, u->type_mask, need_w && sm->weighted, &csr, NULL);
    if (rc != MDS_OK) {
        j->err = rc;
        return;
    }

    int grc = DYN_GK_OK;
    switch (u->op) {
    case MDS_GA_BFS:
    case MDS_GA_DFS: {
        u->i32_a = (int32_t*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(int32_t));
        if (!u->i32_a) {
            j->err = MDS_ERR_OOM;
            break;
        }
        int64_t rcnt = (u->op == MDS_GA_BFS) ? dyn_gk_bfs(&csr, u->src, u->i32_a) : dyn_gk_dfs(&csr, u->src, u->i32_a);
        if (rcnt < 0)
            grc = (int)rcnt;
        else
            u->out_n = (uint32_t)rcnt;
        break;
    }
    case MDS_GA_TOPO: {
        u->i32_a = (int32_t*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(int32_t));
        if (!u->i32_a) {
            j->err = MDS_ERR_OOM;
            break;
        }
        int64_t rcnt = dyn_gk_topo(&csr, u->i32_a);
        if (rcnt < 0)
            grc = (int)rcnt;
        else
            u->out_n = (uint32_t)rcnt;
        break;
    }
    case MDS_GA_DIJKSTRA: {
        size_t cnt = u->n ? (size_t)u->n : 1u;
        double* f64 = (double*)malloc(cnt * sizeof(double));
        if (!f64) {
            j->err = MDS_ERR_OOM;
            break;
        }
        int32_t* i32 = (int32_t*)malloc(cnt * sizeof(int32_t));
        if (!i32) {
            free(f64);
            j->err = MDS_ERR_OOM;
            break;
        }
        u->f64_a = f64;
        u->i32_a = i32;
        grc = dyn_gk_dijkstra(&csr, u->src, u->f64_a, u->i32_a);
        break;
    }
    case MDS_GA_SHORTEST_PATH: {
        double* dist = (double*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(double));
        int32_t* pred = (int32_t*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(int32_t));
        if (!dist || !pred) {
            free(dist);
            free(pred);
            j->err = MDS_ERR_OOM;
            break;
        }
        grc = dyn_gk_dijkstra(&csr, u->src, dist, pred);
        if (grc == DYN_GK_OK) {
            u->scalar0 = dist[u->dst];
            if (isfinite(dist[u->dst])) {
                int* path = NULL;
                uint32_t plen = 0u;
                grc = dyn_gk_pred_path(pred, u->n, u->dst, &path, &plen);
                if (grc == DYN_GK_OK) {
                    u->i32_a = path;
                    u->out_n = plen;
                }
            }
        }
        free(dist);
        free(pred);
        break;
    }
    case MDS_GA_SCC:
    case MDS_GA_WCC: {
        u->i32_a = (int32_t*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(int32_t));
        if (!u->i32_a) {
            j->err = MDS_ERR_OOM;
            break;
        }
        grc = (u->op == MDS_GA_SCC) ? dyn_gk_scc(&csr, u->i32_a, &u->count0)
                                    : dyn_gk_wcc(&csr, u->i32_a, &u->count0);
        break;
    }
    case MDS_GA_PAGERANK: {
        u->f64_a = (double*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(double));
        if (!u->f64_a) {
            j->err = MDS_ERR_OOM;
            break;
        }
        dyn_gk_pr_opts_t po = { u->fparam0, u->fparam1, u->uparam0, NULL, 0u };
        grc = dyn_gk_pagerank(&csr, &po, u->f64_a, NULL);
        if (grc == DYN_GK_E_NO_CONVERGE)
            grc = DYN_GK_OK;
        break;
    }
    case MDS_GA_LOUVAIN: {
        dyn_gk_csr_t sym;
        memset(&sym, 0, sizeof(sym));
        grc = dyn_gk_csr_sym(&csr, 1, csr.w != NULL, &sym);
        if (grc == DYN_GK_OK && !sym.w) {
            uint32_t m_sz = sym.m > 0u ? sym.m : 1u;
            sym.w = (double*)malloc((size_t)m_sz * sizeof(double));
            if (!sym.w) {
                dyn_gk_csr_free(&sym);
                j->err = MDS_ERR_OOM;
                break;
            }
            for (uint32_t ei = 0u; ei < sym.m; ei++)
                sym.w[ei] = 1.0;
        }
        if (grc == DYN_GK_OK) {
            u->i32_a = (int32_t*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(int32_t));
            if (!u->i32_a) {
                j->err = MDS_ERR_OOM;
            } else {
                dyn_gk_louvain_opts_t lo = { u->fparam0, u->fparam1, u->seed, 0u, 0.0 };
                grc = dyn_gk_louvain(&sym, &lo, u->i32_a, &u->count0, NULL);
                u->scalar0 = lo.q;
                u->count1 = lo.levels;
            }
            dyn_gk_csr_free(&sym);
        }
        break;
    }
    case MDS_GA_CORES:
    case MDS_GA_TRIANGLES:
    case MDS_GA_BRIDGES:
    case MDS_GA_ARTICULATION: {
        dyn_gk_csr_t sym;
        memset(&sym, 0, sizeof(sym));
        grc = dyn_gk_csr_sym(&csr, 0, 0, &sym);
        if (grc == DYN_GK_OK) {
            if (u->op == MDS_GA_CORES) {
                u->i32_a = (int32_t*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(int32_t));
                if (!u->i32_a)
                    j->err = MDS_ERR_OOM;
                else
                    grc = dyn_gk_core_numbers(&sym, u->i32_a);
            } else if (u->op == MDS_GA_TRIANGLES) {
                u->f64_a = (double*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(double));
                if (!u->f64_a)
                    j->err = MDS_ERR_OOM;
                else
                    grc = dyn_gk_triangles(&sym, u->f64_a, &u->scalar0, NULL);
            } else if (u->op == MDS_GA_BRIDGES) {
                uint32_t npairs = 0u;
                grc = dyn_gk_bridges(&sym, &u->i32_a, &npairs, NULL);
                if (grc == DYN_GK_OK && npairs > 0u) {
                    // Filter out pairs that have parallel edges in the original multigraph
                    uint32_t keep = 0u;
                    for (uint32_t i = 0u; i < npairs; i++) {
                        int32_t a = u->i32_a[i * 2u];
                        int32_t b = u->i32_a[i * 2u + 1u];
                        uint32_t mult = 0u;
                        for (uint32_t e = csr.off[a]; e < csr.off[a + 1]; e++) {
                            if (csr.tgt[e] == (uint32_t)b)
                                mult++;
                        }
                        if (sm->directed) {
                            for (uint32_t e = csr.off[b]; e < csr.off[b + 1]; e++) {
                                if (csr.tgt[e] == (uint32_t)a)
                                    mult++;
                            }
                        }
                        if (mult <= 1u) {
                            u->i32_a[keep * 2u] = a;
                            u->i32_a[keep * 2u + 1u] = b;
                            keep++;
                        }
                    }
                    npairs = keep;
                }
                u->out_n = npairs * 2u;
            } else {
                grc = dyn_gk_articulation_points(&sym, &u->i32_a, &u->out_n, NULL);
            }
            dyn_gk_csr_free(&sym);
        }
        break;
    }
    case MDS_GA_MAXFLOW: {
        if (csr.w) {
            for (uint32_t i = 0; i < csr.m; i++) {
                if (!isfinite(csr.w[i]) || csr.w[i] < 0.0) {
                    j->err = MDS_ERR_INVALID;
                    break;
                }
            }
            if (j->err != MDS_OK)
                break;
        }
        double* f64 = (double*)malloc((csr.m ? (size_t)csr.m : 1u) * sizeof(double));
        if (!f64) {
            j->err = MDS_ERR_OOM;
            break;
        }
        uint8_t* u8 = (uint8_t*)malloc(u->n ? (size_t)u->n : 1u);
        if (!u8) {
            free(f64);
            j->err = MDS_ERR_OOM;
            break;
        }
        u->f64_a = f64;
        u->u8_a = u8;
        u->out_n = csr.m;
        grc = dyn_gk_maxflow(&csr, u->src, u->dst, &u->scalar0, u->f64_a, u->u8_a, NULL);
        break;
    }
    case MDS_GA_DOMINATORS: {
        u->i32_a = (int32_t*)malloc((u->n ? (size_t)u->n : 1u) * sizeof(int32_t));
        if (!u->i32_a) {
            j->err = MDS_ERR_OOM;
            break;
        }
        grc = dyn_gk_dominators(&csr, u->src, u->i32_a, NULL);
        break;
    }
    default:
        break;
    }
    dyn_gk_csr_free(&csr);
    u->gk_err = grc;
    if (j->err == MDS_OK && grc != DYN_GK_OK)
        j->err = (grc == DYN_GK_E_OOM) ? MDS_ERR_OOM : MDS_ERR_INVALID;
}

static JSValue mds_ga_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_ga_ud_t* u = (mds_ga_ud_t*)j->udata;
    if (u->op == MDS_GA_BFS || u->op == MDS_GA_DFS || u->op == MDS_GA_TOPO) {
        int32_t* p = u->i32_a;
        u->i32_a = NULL;
        return mds_js_take_ta(ctx, p, (size_t)u->out_n * sizeof(int32_t), "Int32Array");
    }
    if (u->op == MDS_GA_DIJKSTRA) {
        double* d = u->f64_a;
        int32_t* p = u->i32_a;
        u->f64_a = NULL;
        u->i32_a = NULL;
        JSValue td = mds_js_take_ta(ctx, d, (size_t)u->n * sizeof(double), "Float64Array");
        if (JS_IsException(td)) {
            free(p);
            return td;
        }
        JSValue tp = mds_js_take_ta(ctx, p, (size_t)u->n * sizeof(int32_t), "Int32Array");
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
        if (JS_DefinePropertyValueStr(ctx, obj, "pred", tp, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        return obj;
    }
    if (u->op == MDS_GA_SHORTEST_PATH) {
        int32_t* p = u->i32_a;
        u->i32_a = NULL;
        JSValue path = mds_js_take_ta(ctx, p, (size_t)u->out_n * sizeof(int32_t), "Int32Array");
        if (JS_IsException(path))
            return path;
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, path);
            return obj;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "dist", JS_NewFloat64(ctx, u->scalar0), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, path);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "path", path, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        return obj;
    }
    if (u->op == MDS_GA_SCC || u->op == MDS_GA_WCC) {
        int32_t* l = u->i32_a;
        u->i32_a = NULL;
        JSValue tl = mds_js_take_ta(ctx, l, (size_t)u->n * sizeof(int32_t), "Int32Array");
        if (JS_IsException(tl))
            return tl;
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, tl);
            return obj;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "count", JS_NewUint32(ctx, u->count0), JS_PROP_C_W_E) < 0) {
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
    if (u->op == MDS_GA_PAGERANK) {
        double* x = u->f64_a;
        u->f64_a = NULL;
        return mds_js_take_ta(ctx, x, (size_t)u->n * sizeof(double), "Float64Array");
    }
    if (u->op == MDS_GA_LOUVAIN) {
        int32_t* c = u->i32_a;
        u->i32_a = NULL;
        JSValue tc = mds_js_take_ta(ctx, c, (size_t)u->n * sizeof(int32_t), "Int32Array");
        if (JS_IsException(tc))
            return tc;
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, tc);
            return obj;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "communities", tc, JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "count", JS_NewUint32(ctx, u->count0), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "modularity", JS_NewFloat64(ctx, u->scalar0), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "levels", JS_NewUint32(ctx, u->count1), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        return obj;
    }
    if (u->op == MDS_GA_CORES || u->op == MDS_GA_DOMINATORS) {
        int32_t* a = u->i32_a;
        u->i32_a = NULL;
        return mds_js_take_ta(ctx, a, (size_t)u->n * sizeof(int32_t), "Int32Array");
    }
    if (u->op == MDS_GA_BRIDGES || u->op == MDS_GA_ARTICULATION) {
        int32_t* a = u->i32_a;
        u->i32_a = NULL;
        return mds_js_take_ta(ctx, a, (size_t)u->out_n * sizeof(int32_t), "Int32Array");
    }
    if (u->op == MDS_GA_TRIANGLES) {
        double* pv = u->f64_a;
        u->f64_a = NULL;
        JSValue tpv = mds_js_take_ta(ctx, pv, (size_t)u->n * sizeof(double), "Float64Array");
        if (JS_IsException(tpv))
            return tpv;
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, tpv);
            return obj;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "total", JS_NewFloat64(ctx, u->scalar0), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, tpv);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "perVertex", tpv, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        return obj;
    }
    if (u->op == MDS_GA_MAXFLOW) {
        double* fl = u->f64_a;
        uint8_t* ss = u->u8_a;
        u->f64_a = NULL;
        u->u8_a = NULL;
        JSValue tfl = mds_js_take_ta(ctx, fl, (size_t)u->out_n * sizeof(double), "Float64Array");
        if (JS_IsException(tfl)) {
            free(ss);
            return tfl;
        }
        JSValue tss = mds_js_take_ta(ctx, ss, (size_t)u->n, "Uint8Array");
        if (JS_IsException(tss)) {
            JS_FreeValue(ctx, tfl);
            return tss;
        }
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, tfl);
            JS_FreeValue(ctx, tss);
            return obj;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "value", JS_NewFloat64(ctx, u->scalar0), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, tfl);
            JS_FreeValue(ctx, tss);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "flows", tfl, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, tss);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "sourceSide", tss, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        return obj;
    }
    return JS_UNDEFINED;
}

static void mds_ga_free(mds_async_job_t* j)
{
    mds_ga_ud_t* u = (mds_ga_ud_t*)j->udata;
    free(u->i32_a);
    free(u->i32_b);
    free(u->f64_a);
    free(u->u8_a);
    free(u);
}

static JSValue mds_gr_algo_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_gr_cid, 0, "Graph");
    if (!o)
        return JS_EXCEPTION;
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)gr_store_smeta_const(o->st);

    mds_ga_ud_t* u = (mds_ga_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->op = magic;
    u->type_mask = DYN_GRAPH_ALL_TYPES;
    u->fparam0 = 0.85;
    u->fparam1 = 1e-6;
    u->uparam0 = 100u;

    if (magic == MDS_GA_BFS || magic == MDS_GA_DFS || magic == MDS_GA_DIJKSTRA || magic == MDS_GA_DOMINATORS) {
        if (argc < 1) {
            free(u);
            return JS_ThrowTypeError(ctx, "Graph: source node required");
        }
        if (mds_gr_node_arg(ctx, argv[0], sm->node_count, &u->src, "Graph") < 0) {
            free(u);
            return JS_EXCEPTION;
        }
        if ((magic == MDS_GA_BFS || magic == MDS_GA_DFS) && argc > 1 && !JS_IsUndefined(argv[1])) {
            static const char* const tkeys[] = { "types" };
            int plain = mds_js_is_plain_opts(ctx, argv[1]);
            if (plain <= 0) {
                free(u);
                if (plain < 0)
                    return JS_EXCEPTION;
                return JS_ThrowTypeError(ctx, "Graph: options must be a plain object");
            }
            if (dyn_opts_strict(ctx, argv[1], tkeys, 1) < 0) {
                free(u);
                return JS_EXCEPTION;
            }
            JSValue mt = mds_js_get_own_prop(ctx, argv[1], "types");
            if (JS_IsException(mt)) {
                free(u);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(mt)) {
                double dm = 0.0;
                if (!JS_IsNumber(mt) || JS_ToFloat64(ctx, &dm, mt) < 0 || !isfinite(dm)
                    || dm != floor(dm) || dm < 0.0 || dm > (double)UINT32_MAX) {
                    JS_FreeValue(ctx, mt);
                    free(u);
                    return JS_ThrowRangeError(ctx, "Graph: types must be a uint32 bitmask");
                }
                u->type_mask = (uint32_t)dm;
            }
            JS_FreeValue(ctx, mt);
        }
    } else if (magic == MDS_GA_SHORTEST_PATH || magic == MDS_GA_MAXFLOW) {
        if (argc < 2) {
            free(u);
            return JS_ThrowTypeError(ctx, "Graph: source and target nodes required");
        }
        if (mds_gr_node_arg(ctx, argv[0], sm->node_count, &u->src, "Graph") < 0
            || mds_gr_node_arg(ctx, argv[1], sm->node_count, &u->dst, "Graph") < 0) {
            free(u);
            return JS_EXCEPTION;
        }
        if (magic == MDS_GA_SHORTEST_PATH && argc > 2 && !JS_IsUndefined(argv[2])) {
            static const char* const tkeys[] = { "types" };
            int plain = mds_js_is_plain_opts(ctx, argv[2]);
            if (plain <= 0) {
                free(u);
                if (plain < 0)
                    return JS_EXCEPTION;
                return JS_ThrowTypeError(ctx, "Graph.shortestPath: options must be a plain object");
            }
            if (dyn_opts_strict(ctx, argv[2], tkeys, 1) < 0) {
                free(u);
                return JS_EXCEPTION;
            }
            JSValue mt = mds_js_get_own_prop(ctx, argv[2], "types");
            if (JS_IsException(mt)) {
                free(u);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(mt)) {
                double dm = 0.0;
                if (!JS_IsNumber(mt) || JS_ToFloat64(ctx, &dm, mt) < 0 || !isfinite(dm)
                    || dm != floor(dm) || dm < 0.0 || dm > (double)UINT32_MAX) {
                    JS_FreeValue(ctx, mt);
                    free(u);
                    return JS_ThrowRangeError(ctx, "Graph.shortestPath: types must be a uint32 bitmask");
                }
                u->type_mask = (uint32_t)dm;
            }
            JS_FreeValue(ctx, mt);
        }
    } else if (magic == MDS_GA_PAGERANK && argc > 0 && !JS_IsUndefined(argv[0])) {
        static const char* const prkeys[] = { "damping", "tolerance", "maxIterations" };
        int plain = mds_js_is_plain_opts(ctx, argv[0]);
        if (plain <= 0) {
            free(u);
            if (plain < 0)
                return JS_EXCEPTION;
            return JS_ThrowTypeError(ctx, "Graph.pageRank: options must be a plain object");
        }
        if (dyn_opts_strict(ctx, argv[0], prkeys, 3) < 0) {
            free(u);
            return JS_EXCEPTION;
        }
        JSValue v = mds_js_get_own_prop(ctx, argv[0], "damping");
        if (JS_IsException(v)) {
            free(u);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(v)) {
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &u->fparam0, v) < 0
                || !isfinite(u->fparam0) || u->fparam0 <= 0.0 || u->fparam0 >= 1.0) {
                JS_FreeValue(ctx, v);
                free(u);
                return JS_ThrowRangeError(ctx, "Graph.pageRank: damping must be in (0, 1)");
            }
        }
        JS_FreeValue(ctx, v);
        v = mds_js_get_own_prop(ctx, argv[0], "tolerance");
        if (JS_IsException(v)) {
            free(u);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(v)) {
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &u->fparam1, v) < 0
                || !isfinite(u->fparam1) || u->fparam1 < 0.0) {
                JS_FreeValue(ctx, v);
                free(u);
                return JS_ThrowRangeError(ctx, "Graph.pageRank: tolerance must be finite >= 0");
            }
        }
        JS_FreeValue(ctx, v);
        v = mds_js_get_own_prop(ctx, argv[0], "maxIterations");
        if (JS_IsException(v)) {
            free(u);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(v)) {
            double di = 0.0;
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &di, v) < 0 || !isfinite(di)
                || di != floor(di) || di < 1.0 || di > (double)UINT32_MAX) {
                JS_FreeValue(ctx, v);
                free(u);
                return JS_ThrowRangeError(ctx, "Graph.pageRank: maxIterations must be an integer in [1, 2^32-1]");
            }
            u->uparam0 = (uint32_t)di;
        }
        JS_FreeValue(ctx, v);
    } else if (magic == MDS_GA_LOUVAIN) {
        u->fparam0 = 1.0;
        u->fparam1 = 1e-7;
        u->seed = 0u;
        if (argc > 0 && !JS_IsUndefined(argv[0])) {
            static const char* const lkeys[] = { "resolution", "threshold", "seed" };
            int plain = mds_js_is_plain_opts(ctx, argv[0]);
            if (plain <= 0) {
                free(u);
                if (plain < 0)
                    return JS_EXCEPTION;
                return JS_ThrowTypeError(ctx, "Graph.louvain: options must be a plain object");
            }
            if (dyn_opts_strict(ctx, argv[0], lkeys, 3) < 0) {
                free(u);
                return JS_EXCEPTION;
            }
            JSValue v = mds_js_get_own_prop(ctx, argv[0], "resolution");
            if (JS_IsException(v)) {
                free(u);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(v)) {
                if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &u->fparam0, v) < 0
                    || !isfinite(u->fparam0) || u->fparam0 <= 0.0) {
                    JS_FreeValue(ctx, v);
                    free(u);
                    return JS_ThrowRangeError(ctx, "Graph.louvain: resolution must be finite > 0");
                }
            }
            JS_FreeValue(ctx, v);
            v = mds_js_get_own_prop(ctx, argv[0], "threshold");
            if (JS_IsException(v)) {
                free(u);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(v)) {
                if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &u->fparam1, v) < 0
                    || !isfinite(u->fparam1) || u->fparam1 < 0.0) {
                    JS_FreeValue(ctx, v);
                    free(u);
                    return JS_ThrowRangeError(ctx, "Graph.louvain: threshold must be finite >= 0");
                }
            }
            JS_FreeValue(ctx, v);
            v = mds_js_get_own_prop(ctx, argv[0], "seed");
            if (JS_IsException(v)) {
                free(u);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(v)) {
                double ds = 0.0;
                if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &ds, v) < 0 || !isfinite(ds)
                    || ds != floor(ds) || ds < 0.0 || ds > (double)UINT32_MAX) {
                    JS_FreeValue(ctx, v);
                    free(u);
                    return JS_ThrowRangeError(ctx, "Graph.louvain: seed must be a uint32 integer");
                }
                u->seed = (uint64_t)(uint32_t)ds;
            }
            JS_FreeValue(ctx, v);
        }
    }

    return mds_js_submit_job(ctx, tv, mds_gr_cid, 0, mds_ga_work, mds_ga_finish, mds_ga_free, u, "Graph");
}

static JSValue mds_gr_getter(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_gr_cid, 0, "Graph");
    if (!o)
        return JS_EXCEPTION;
    const mds_graph_smeta_t* sm = (const mds_graph_smeta_t*)gr_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewUint32(ctx, sm->node_count);
    return JS_NewInt64(ctx, (int64_t)sm->edge_count);
}

static JSValue mds_gr_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_gr_cid, "Graph.persist");
}
static JSValue mds_gr_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_gr_cid, "Graph.verify");
}
static JSValue mds_gr_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_gr_cid, "Graph.evictCold");
}
static JSValue mds_gr_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_gr_cid, "Graph.compact");
}
static JSValue mds_gr_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_gr_cid, "Graph.mmapStats");
}

static const JSCFunctionListEntry mds_gr_proto[] = {
    JS_CGETSET_MAGIC_DEF("nodeCount", mds_gr_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("edgeCount", mds_gr_getter, NULL, 1),
    JS_CFUNC_DEF("addNode", 0, mds_gr_add_node_js),
    JS_CFUNC_DEF("addEdge", 4, mds_gr_add_edge_js),
    JS_CFUNC_DEF("hasEdge", 2, mds_gr_has_edge_js),
    JS_CFUNC_DEF("neighbors", 1, mds_gr_nbrs_js),
    JS_CFUNC_DEF("exportCSR", 0, mds_gr_export_csr_js),
    JS_CFUNC_MAGIC_DEF("bfs", 2, mds_gr_algo_js, MDS_GA_BFS),
    JS_CFUNC_MAGIC_DEF("dfs", 2, mds_gr_algo_js, MDS_GA_DFS),
    JS_CFUNC_MAGIC_DEF("shortestPathTree", 1, mds_gr_algo_js, MDS_GA_DIJKSTRA),
    JS_CFUNC_MAGIC_DEF("shortestPath", 3, mds_gr_algo_js, MDS_GA_SHORTEST_PATH),
    JS_CFUNC_MAGIC_DEF("topologicalSort", 0, mds_gr_algo_js, MDS_GA_TOPO),
    JS_CFUNC_MAGIC_DEF("stronglyConnectedComponents", 0, mds_gr_algo_js, MDS_GA_SCC),
    JS_CFUNC_MAGIC_DEF("weaklyConnectedComponents", 0, mds_gr_algo_js, MDS_GA_WCC),
    JS_CFUNC_MAGIC_DEF("pageRank", 1, mds_gr_algo_js, MDS_GA_PAGERANK),
    JS_CFUNC_MAGIC_DEF("louvain", 1, mds_gr_algo_js, MDS_GA_LOUVAIN),
    JS_CFUNC_MAGIC_DEF("coreNumbers", 0, mds_gr_algo_js, MDS_GA_CORES),
    JS_CFUNC_MAGIC_DEF("triangles", 0, mds_gr_algo_js, MDS_GA_TRIANGLES),
    JS_CFUNC_MAGIC_DEF("maxFlow", 2, mds_gr_algo_js, MDS_GA_MAXFLOW),
    JS_CFUNC_MAGIC_DEF("bridges", 0, mds_gr_algo_js, MDS_GA_BRIDGES),
    JS_CFUNC_MAGIC_DEF("articulationPoints", 0, mds_gr_algo_js, MDS_GA_ARTICULATION),
    JS_CFUNC_MAGIC_DEF("dominators", 1, mds_gr_algo_js, MDS_GA_DOMINATORS),
    JS_CFUNC_DEF("persist", 1, mds_gr_persist),
    JS_CFUNC_DEF("verify", 0, mds_gr_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_gr_evict),
    JS_CFUNC_DEF("compact", 0, mds_gr_compact),
    JS_CFUNC_DEF("mmapStats", 0, mds_gr_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapGraph", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_gr_static[] = { JS_CFUNC_DEF("open", 1, mds_gr_open) };
static JSClassDef mds_gr_class = { "Graph", .finalizer = dyn_res_finalizer };

int mds_graph_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &mds_gr_cid, &mds_gr_class,
        mds_gr_proto, countof(mds_gr_proto), mds_gr_static, countof(mds_gr_static),
        mds_gr_ctor, "Graph");
}

#endif
