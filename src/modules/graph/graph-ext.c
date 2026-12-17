#include "graph-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_GRAPH)

static int gx_sync_stop(void* ud)
{
    return JS_CheckInterrupt((JSContext*)ud) != 0;
}

static JSValue gx_take_ta(JSContext* ctx, void* p, size_t bytes, JSTypedArrayEnum type)
{
    JSValueConst args[3];
    JSValue ab, out;
    if (!p) {
        p = malloc(1);
        if (!p)
            return JS_ThrowOutOfMemory(ctx);
        bytes = 0;
    }
    ab = dyn_nat_ab_take(ctx, p, bytes);
    if (JS_IsException(ab))
        return ab;
    args[0] = ab;
    args[1] = JS_UNDEFINED;
    args[2] = JS_UNDEFINED;
    out = JS_NewTypedArray(ctx, 3, args, type);
    JS_FreeValue(ctx, ab);
    return out;
}

static int gx_read_view(JSContext* ctx, JSValueConst v, int type, const char* op, const char* what, uint8_t** p, size_t* count, size_t esz)
{
    JSValue buf = JS_UNDEFINED;
    double off = 0, bl = 0;
    int vt = -1, r;
    size_t size = 0;
    uint8_t* base;
    r = JS_GetViewInfo(ctx, v, &buf, &off, &bl, &vt);
    if (r < 0)
        return -1;
    if (r == 0 || vt != type) {
        JS_FreeValue(ctx, buf);
        JS_ThrowTypeError(ctx, "%s: %s has the wrong TypedArray type", op, what);
        return -1;
    }
    if (JS_IsSharedArrayBuffer(buf)) {
        JS_FreeValue(ctx, buf);
        JS_ThrowTypeError(ctx, "%s: %s must not be backed by a SharedArrayBuffer", op, what);
        return -1;
    }
    base = JS_GetArrayBuffer(ctx, &size, buf);
    JS_FreeValue(ctx, buf);
    if (!base)
        return -1;
    if (off < 0 || bl < 0 || off > (double)size || bl > (double)size - off) {
        JS_ThrowRangeError(ctx, "%s: %s is out of bounds", op, what);
        return -1;
    }
    *p = base + (size_t)off;
    *count = (size_t)bl / esz;
    return 0;
}

static int gx_nodes_arg(JSContext* ctx, JSValueConst v, int allow_single, const char* op, const char* what, uint32_t** out, uint32_t* n)
{
    JSValue lv;
    double len;
    uint32_t *a, i;
    *out = NULL;
    *n = 0;
    if (allow_single && JS_IsNumber(v)) {
        uint32_t u;
        if (dyn_idx_arg(ctx, v, &u))
            return -1;
        a = (uint32_t*)malloc(sizeof(uint32_t));
        if (!a) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        a[0] = u;
        *out = a;
        *n = 1;
        return 0;
    }
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be an array-like of node ids", op, what);
        return -1;
    }
    lv = JS_GetPropertyStr(ctx, v, "length");
    if (JS_IsException(lv) || JS_ToFloat64(ctx, &len, lv)) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (!(len >= 0))
        len = 0;
    len = floor(len);
    if (len > (double)DYN_GRAPH_MAX_NODES) {
        JS_ThrowRangeError(ctx, "%s: %s exceeds maximum node count", op, what);
        return -1;
    }
    a = (uint32_t*)malloc(((size_t)len ? (size_t)len : 1) * sizeof(uint32_t));
    if (!a) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < (uint32_t)len; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, i);
        int rc;
        if (JS_IsException(e)) {
            free(a);
            return -1;
        }
        if (!JS_IsNumber(e)) {
            JS_FreeValue(ctx, e);
            free(a);
            JS_ThrowTypeError(ctx, "%s: %s[%u] must be a number", op, what, i);
            return -1;
        }
        rc = dyn_idx_arg(ctx, e, &a[i]);
        JS_FreeValue(ctx, e);
        if (rc) {
            free(a);
            return -1;
        }
    }
    *out = a;
    *n = (uint32_t)len;
    return 0;
}

static int gx_u32_opt(JSContext* ctx, JSValueConst v, const char* op, const char* key, uint32_t min_v, uint32_t* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a number", op, key);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= (double)min_v) || d > 4294967295.0 || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: %s must be an integer in [%u, 2^32-1]", op, key, min_v);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static int gx_bool_opt(JSContext* ctx, JSValueConst v, const char* op, const char* key, int* out)
{
    if (!JS_IsBool(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a boolean", op, key);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    return 0;
}

JSValue dyn_graph_transpose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t *g, *r;
    (void)argc;
    (void)argv;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    r = dyn_gk_transpose_graph(g);
    if (!r)
        return JS_ThrowOutOfMemory(ctx);
    return dyn_plain_wrap(ctx, JS_UNDEFINED, dyn_graph_class_id, r, dyn_gk_free);
}

JSValue dyn_graph_in_neighbors(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t* g;
    uint32_t u, v, i, k = 0, steps = 0;
    JSValue arr;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "inNeighbors: node id is required");
    if (dyn_idx_arg(ctx, argv[0], &u))
        return JS_EXCEPTION;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (u >= g->n)
        return JS_ThrowRangeError(ctx, "inNeighbors: node out of range");
    if (!g->directed)
        return dyn_graph_neighbors(ctx, this_val, argc, argv);
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (v = 0; v < g->n; v++) {
        const dyn_adj_t* a = &g->adj[v];
        if (!(steps++ & 4095u) && JS_CheckInterrupt(ctx)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        for (i = 0; i < a->n; i++) {
            if ((uint32_t)a->e[i].to == u) {
                if (JS_DefinePropertyValueUint32(ctx, arr, k++, JS_NewInt64(ctx, v), JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        }
    }
    return arr;
}

JSValue dyn_graph_in_neighbors_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t* g;
    uint32_t u, v, i, deg = 0, at = 0, steps = 0;
    uint8_t* ptr = NULL;
    size_t cap = 0;
    int32_t* out;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "inNeighborsInto: node id and Int32Array are required");
    if (dyn_idx_arg(ctx, argv[0], &u))
        return JS_EXCEPTION;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (u >= g->n)
        return JS_ThrowRangeError(ctx, "inNeighborsInto: node out of range");
    if (JS_CheckWritableBuffer(ctx, argv[1]) < 0
        || gx_read_view(ctx, argv[1], JS_TYPED_ARRAY_INT32, "inNeighborsInto", "out", &ptr, &cap, 4) < 0)
        return JS_EXCEPTION;
    out = (int32_t*)dyn_aligned(ptr, _Alignof(int32_t));
    if (!out)
        return JS_ThrowRangeError(ctx, "inNeighborsInto: out Int32Array is misaligned");
    if (!g->directed) {
        const dyn_adj_t* a = &g->adj[u];
        if ((size_t)a->n > cap)
            return JS_ThrowRangeError(ctx, "inNeighborsInto: out has %zu slots, node %u has %u in-neighbors", cap, u, a->n);
        for (i = 0; i < a->n; i++)
            out[i] = a->e[i].to;
        return JS_NewInt64(ctx, (int64_t)a->n);
    }
    for (v = 0; v < g->n; v++) {
        const dyn_adj_t* a = &g->adj[v];
        if (!(steps++ & 4095u) && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        for (i = 0; i < a->n; i++)
            deg += ((uint32_t)a->e[i].to == u);
    }
    if ((size_t)deg > cap)
        return JS_ThrowRangeError(ctx, "inNeighborsInto: out has %zu slots, node %u has %u in-neighbors", cap, u, deg);
    for (v = 0; v < g->n; v++) {
        const dyn_adj_t* a = &g->adj[v];
        if (!(steps++ & 4095u) && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        for (i = 0; i < a->n; i++)
            if ((uint32_t)a->e[i].to == u)
                out[at++] = (int32_t)v;
    }
    return JS_NewInt64(ctx, (int64_t)deg);
}

JSValue dyn_graph_degrees(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t* g;
    int32_t *ind, *outd;
    JSValue res, jin, jout;
    (void)argc;
    (void)argv;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    ind = (int32_t*)malloc((size_t)(g->n ? g->n : 1) * sizeof(int32_t));
    outd = (int32_t*)malloc((size_t)(g->n ? g->n : 1) * sizeof(int32_t));
    if (!ind || !outd) {
        free(ind);
        free(outd);
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_gk_degrees(g, ind, outd);
    jin = gx_take_ta(ctx, ind, (size_t)g->n * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
    if (JS_IsException(jin)) {
        free(outd);
        return jin;
    }
    jout = gx_take_ta(ctx, outd, (size_t)g->n * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
    if (JS_IsException(jout)) {
        JS_FreeValue(ctx, jin);
        return jout;
    }
    res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, jin);
        JS_FreeValue(ctx, jout);
        return res;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "in", jin, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, jout);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "out", jout, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

JSValue dyn_graph_subgraph(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "types", "relabel" };
    dyn_graph_t *g, *sub;
    uint32_t *nodes = NULL, nnodes = 0, mask = DYN_GRAPH_ALL_TYPES, i;
    int relabel = 0;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "subgraph: nodes array-like is required");
    if (gx_nodes_arg(ctx, argv[0], 0, "subgraph", "nodes", &nodes, &nnodes) < 0)
        return JS_EXCEPTION;
    for (i = 0; i < nnodes; i++) {
        if (nodes[i] >= g->n) {
            uint32_t bad = nodes[i];
            free(nodes);
            return JS_ThrowRangeError(ctx, "subgraph: node %u out of range (%u nodes)", bad, g->n);
        }
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue tv, rv;
        if (!JS_IsObject(argv[1])) {
            free(nodes);
            return JS_ThrowTypeError(ctx, "subgraph: options must be an object");
        }
        if (dyn_opts_strict(ctx, argv[1], keys, 2)) {
            free(nodes);
            return JS_EXCEPTION;
        }
        tv = JS_GetPropertyStr(ctx, argv[1], "types");
        if (JS_IsException(tv)) {
            free(nodes);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(tv) && dyn_graph_mask_arg(ctx, tv, "subgraph", &mask)) {
            JS_FreeValue(ctx, tv);
            free(nodes);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, tv);
        rv = JS_GetPropertyStr(ctx, argv[1], "relabel");
        if (JS_IsException(rv)) {
            free(nodes);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(rv) && gx_bool_opt(ctx, rv, "subgraph", "relabel", &relabel)) {
            JS_FreeValue(ctx, rv);
            free(nodes);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, rv);
    }
    sub = dyn_gk_subgraph(g, nodes, nnodes, mask, relabel);
    free(nodes);
    if (!sub)
        return JS_ThrowOutOfMemory(ctx);
    return dyn_plain_wrap(ctx, JS_UNDEFINED, dyn_graph_class_id, sub, dyn_gk_free);
}

JSValue dyn_graph_condensation(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t *g, *dag = NULL;
    int32_t *comp = NULL, *sizes = NULL;
    uint32_t nc = 0;
    int rc;
    JSValue res, jdag, jcomp, jsizes;
    (void)argc;
    (void)argv;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    comp = (int32_t*)malloc((size_t)(g->n ? g->n : 1) * sizeof(int32_t));
    if (!comp)
        return JS_ThrowOutOfMemory(ctx);
    rc = dyn_gk_condensation(g, &dag, comp, &sizes, &nc);
    if (rc == DYN_GK_E_TOO_LARGE) {
        free(comp);
        return JS_ThrowRangeError(ctx, "condensation: graph too large (more than 2^32-1 arcs)");
    }
    if (rc < 0) {
        free(comp);
        return JS_ThrowOutOfMemory(ctx);
    }
    jdag = dyn_plain_wrap(ctx, JS_UNDEFINED, dyn_graph_class_id, dag, dyn_gk_free);
    if (JS_IsException(jdag)) {
        free(comp);
        free(sizes);
        return jdag;
    }
    jcomp = gx_take_ta(ctx, comp, (size_t)g->n * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
    if (JS_IsException(jcomp)) {
        JS_FreeValue(ctx, jdag);
        free(sizes);
        return jcomp;
    }
    jsizes = gx_take_ta(ctx, sizes, (size_t)nc * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
    if (JS_IsException(jsizes)) {
        JS_FreeValue(ctx, jdag);
        JS_FreeValue(ctx, jcomp);
        return jsizes;
    }
    res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, jdag);
        JS_FreeValue(ctx, jcomp);
        JS_FreeValue(ctx, jsizes);
        return res;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "dag", jdag, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, jcomp);
        JS_FreeValue(ctx, jsizes);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "componentOf", jcomp, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, jsizes);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "sizes", jsizes, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

JSValue dyn_graph_dominators(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t* g;
    dyn_gk_csr_t c;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    uint32_t entry;
    int32_t* idom;
    int rc;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dominators: entry node is required");
    if (dyn_idx_arg(ctx, argv[0], &entry))
        return JS_EXCEPTION;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (entry >= g->n)
        return JS_ThrowRangeError(ctx, "dominators: entry node out of range");
    if (dyn_graph_csr_for(ctx, g, 0, 0, DYN_GRAPH_ALL_TYPES, &c, "dominators") < 0)
        return JS_EXCEPTION;
    idom = (int32_t*)malloc((size_t)(g->n ? g->n : 1) * sizeof(int32_t));
    if (!idom) {
        dyn_gk_csr_free(&c);
        return JS_ThrowOutOfMemory(ctx);
    }
    rc = dyn_gk_dominators(&c, entry, idom, &ctl);
    dyn_gk_csr_free(&c);
    if (rc == DYN_GK_E_CANCELLED) {
        free(idom);
        return JS_EXCEPTION;
    }
    if (rc < 0) {
        free(idom);
        return JS_ThrowOutOfMemory(ctx);
    }
    return gx_take_ta(ctx, idom, (size_t)g->n * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
}

static int gx_undir_csr_multi(JSContext* ctx, const dyn_graph_t* g, dyn_gk_csr_t* out, const char* op)
{
    uint32_t n = g->n, u, i, *cur;
    uint64_t total = 0;
    if (!g->directed)
        return dyn_graph_csr_for(ctx, g, 0, 0, DYN_GRAPH_ALL_TYPES, out, op);
    for (u = 0; u < n; u++) {
        const dyn_adj_t* a = &g->adj[u];
        for (i = 0; i < a->n; i++) {
            if ((uint32_t)a->e[i].to != u)
                total += 2;
        }
    }
    if (total > UINT32_MAX) {
        JS_ThrowRangeError(ctx, "%s: graph too large (more than 2^32-1 arcs)", op);
        return -1;
    }
    if (dyn_gk_csr_alloc(out, n, total, 0) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (n == 0)
        return 0;
    memset(out->off, 0, ((size_t)n + 1) * sizeof(uint32_t));
    for (u = 0; u < n; u++) {
        const dyn_adj_t* a = &g->adj[u];
        for (i = 0; i < a->n; i++) {
            uint32_t v = (uint32_t)a->e[i].to;
            if (v != u) {
                out->off[u + 1]++;
                out->off[v + 1]++;
            }
        }
    }
    for (u = 0; u < n; u++)
        out->off[u + 1] += out->off[u];
    cur = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    if (!cur) {
        dyn_gk_csr_free(out);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(cur, out->off, (size_t)n * sizeof(uint32_t));
    for (u = 0; u < n; u++) {
        const dyn_adj_t* a = &g->adj[u];
        for (i = 0; i < a->n; i++) {
            uint32_t v = (uint32_t)a->e[i].to;
            if (v != u) {
                out->tgt[cur[u]++] = v;
                out->tgt[cur[v]++] = u;
            }
        }
    }
    free(cur);
    return 0;
}

static int gx_undir_csr(JSContext* ctx, const dyn_graph_t* g, dyn_gk_csr_t* out, const char* op)
{
    dyn_gk_csr_t tmp;
    int rc;
    if (dyn_graph_csr_for(ctx, g, 0, 0, DYN_GRAPH_ALL_TYPES, &tmp, op) < 0)
        return -1;
    if (!g->directed) {
        *out = tmp;
        return 0;
    }
    rc = dyn_gk_csr_sym(&tmp, 0, 0, out);
    dyn_gk_csr_free(&tmp);
    if (rc == DYN_GK_E_TOO_LARGE) {
        JS_ThrowRangeError(ctx, "%s: graph too large (more than 2^32-1 arcs)", op);
        return -1;
    }
    if (rc < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

JSValue dyn_graph_bridges(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t* g;
    dyn_gk_csr_t s;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    int32_t* buf = NULL;
    uint32_t np = 0;
    int rc;
    (void)argc;
    (void)argv;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (gx_undir_csr_multi(ctx, g, &s, "bridges") < 0)
        return JS_EXCEPTION;
    rc = dyn_gk_bridges(&s, &buf, &np, &ctl);
    dyn_gk_csr_free(&s);
    if (rc == DYN_GK_E_CANCELLED)
        return JS_EXCEPTION;
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    return gx_take_ta(ctx, buf, (size_t)np * 2 * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
}

JSValue dyn_graph_articulation_points(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t* g;
    dyn_gk_csr_t s;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    int32_t* buf = NULL;
    uint32_t cnt = 0;
    int rc;
    (void)argc;
    (void)argv;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (gx_undir_csr(ctx, g, &s, "articulationPoints") < 0)
        return JS_EXCEPTION;
    rc = dyn_gk_articulation_points(&s, &buf, &cnt, &ctl);
    dyn_gk_csr_free(&s);
    if (rc == DYN_GK_E_CANCELLED)
        return JS_EXCEPTION;
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    return gx_take_ta(ctx, buf, (size_t)cnt * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
}

JSValue dyn_graph_find_cycle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t* g;
    dyn_gk_csr_t c;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    uint32_t mask = DYN_GRAPH_ALL_TYPES, len = 0;
    int has = 0, rc;
    int32_t* buf = NULL;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (argc >= 1 && dyn_graph_types_opt(ctx, argv[0], "findCycle", &mask, &has) < 0)
        return JS_EXCEPTION;
    if (dyn_graph_csr_for(ctx, g, 0, has, mask, &c, "findCycle") < 0)
        return JS_EXCEPTION;
    rc = dyn_gk_find_cycle(&c, g->directed, &buf, &len, &ctl);
    dyn_gk_csr_free(&c);
    if (rc == DYN_GK_E_CANCELLED)
        return JS_EXCEPTION;
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    return gx_take_ta(ctx, buf, (size_t)len * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
}

JSValue dyn_graph_simple_cycles(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "maxLen", "limit", "types" };
    dyn_graph_t* g;
    dyn_gk_csr_t c;
    dyn_gk_cycles_t cyc;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    uint32_t max_len = UINT32_MAX, limit = UINT32_MAX, mask = DYN_GRAPH_ALL_TYPES, i, j;
    int has = 0, rc;
    JSValue arr;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        JSValue mv, lv, tv;
        if (!JS_IsObject(argv[0]))
            return JS_ThrowTypeError(ctx, "simpleCycles: options must be an object");
        if (dyn_opts_strict(ctx, argv[0], keys, 3))
            return JS_EXCEPTION;
        mv = JS_GetPropertyStr(ctx, argv[0], "maxLen");
        if (JS_IsException(mv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(mv) && gx_u32_opt(ctx, mv, "simpleCycles", "maxLen", 1, &max_len) < 0) {
            JS_FreeValue(ctx, mv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, mv);
        lv = JS_GetPropertyStr(ctx, argv[0], "limit");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(lv) && gx_u32_opt(ctx, lv, "simpleCycles", "limit", 0, &limit) < 0) {
            JS_FreeValue(ctx, lv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, lv);
        tv = JS_GetPropertyStr(ctx, argv[0], "types");
        if (JS_IsException(tv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(tv)) {
            int trc = dyn_graph_mask_arg(ctx, tv, "simpleCycles", &mask);
            JS_FreeValue(ctx, tv);
            if (trc < 0)
                return JS_EXCEPTION;
            has = 1;
        }
    }
    if (dyn_graph_csr_for(ctx, g, 0, has, mask, &c, "simpleCycles") < 0)
        return JS_EXCEPTION;
    rc = dyn_gk_simple_cycles(&c, g->directed, max_len, limit, &cyc, &ctl);
    dyn_gk_csr_free(&c);
    if (rc == DYN_GK_E_CANCELLED)
        return JS_EXCEPTION;
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        dyn_gk_cycles_free(&cyc);
        return arr;
    }
    for (i = 0; i < cyc.count; i++) {
        uint32_t lo = cyc.off[i], hi = cyc.off[i + 1];
        JSValue row = JS_NewArray(ctx);
        if (JS_IsException(row)) {
            JS_FreeValue(ctx, arr);
            dyn_gk_cycles_free(&cyc);
            return JS_EXCEPTION;
        }
        for (j = lo; j < hi; j++) {
            if (JS_DefinePropertyValueUint32(ctx, row, j - lo, JS_NewInt64(ctx, cyc.data[j]), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, row);
                JS_FreeValue(ctx, arr);
                dyn_gk_cycles_free(&cyc);
                return JS_EXCEPTION;
            }
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, i, row, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            dyn_gk_cycles_free(&cyc);
            return JS_EXCEPTION;
        }
    }
    dyn_gk_cycles_free(&cyc);
    return arr;
}

JSValue dyn_graph_k_shortest_paths(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_graph_t* g;
    dyn_gk_csr_t c;
    dyn_gk_kpath_t* paths = NULL;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    uint32_t src, dst, k, npaths = 0, mask = DYN_GRAPH_ALL_TYPES, i, j;
    int has = 0, rc;
    JSValue arr;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "kShortestPaths: src, dst, and k are required");
    if (dyn_idx_arg(ctx, argv[0], &src) || dyn_idx_arg(ctx, argv[1], &dst)
        || gx_u32_opt(ctx, argv[2], "kShortestPaths", "k", 0, &k) < 0)
        return JS_EXCEPTION;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (src >= g->n || dst >= g->n)
        return JS_ThrowRangeError(ctx, "kShortestPaths: node out of range");
    if (argc >= 4 && dyn_graph_types_opt(ctx, argv[3], "kShortestPaths", &mask, &has) < 0)
        return JS_EXCEPTION;
    if (dyn_graph_csr_for(ctx, g, g->weighted, has, mask, &c, "kShortestPaths") < 0)
        return JS_EXCEPTION;
    rc = dyn_gk_k_shortest_paths(&c, src, dst, k, &paths, &npaths, &ctl);
    dyn_gk_csr_free(&c);
    if (rc == DYN_GK_E_CANCELLED)
        return JS_EXCEPTION;
    if (rc == DYN_GK_E_NEG_WEIGHT)
        return JS_ThrowRangeError(ctx, "kShortestPaths: negative edge weight");
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        dyn_gk_kpaths_free(paths, npaths);
        return arr;
    }
    for (i = 0; i < npaths; i++) {
        JSValue obj = JS_NewObject(ctx);
        JSValue pa = JS_NewArray(ctx);
        if (JS_IsException(obj) || JS_IsException(pa)) {
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, pa);
            JS_FreeValue(ctx, arr);
            dyn_gk_kpaths_free(paths, npaths);
            return JS_EXCEPTION;
        }
        for (j = 0; j < paths[i].len; j++) {
            if (JS_DefinePropertyValueUint32(ctx, pa, j, JS_NewInt64(ctx, paths[i].nodes[j]), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                JS_FreeValue(ctx, pa);
                JS_FreeValue(ctx, arr);
                dyn_gk_kpaths_free(paths, npaths);
                return JS_EXCEPTION;
            }
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "dist", JS_NewFloat64(ctx, paths[i].dist), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pa);
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, arr);
            dyn_gk_kpaths_free(paths, npaths);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "path", pa, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, arr);
            dyn_gk_kpaths_free(paths, npaths);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, i, obj, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            dyn_gk_kpaths_free(paths, npaths);
            return JS_EXCEPTION;
        }
    }
    dyn_gk_kpaths_free(paths, npaths);
    return arr;
}

JSValue dyn_graph_reachable(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "types", "maxHops", "reverse" };
    dyn_graph_t* g;
    dyn_gk_csr_t c, rev;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    uint32_t *srcs = NULL, nsrc = 0, mask = DYN_GRAPH_ALL_TYPES, max_hops = UINT32_MAX, cnt = 0, i;
    int has = 0, reverse = 0, rc;
    int32_t* buf = NULL;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "reachable: sources argument is required");
    if (gx_nodes_arg(ctx, argv[0], 1, "reachable", "sources", &srcs, &nsrc) < 0)
        return JS_EXCEPTION;
    for (i = 0; i < nsrc; i++) {
        if (srcs[i] >= g->n) {
            uint32_t bad = srcs[i];
            free(srcs);
            return JS_ThrowRangeError(ctx, "reachable: source node %u out of range (%u nodes)", bad, g->n);
        }
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue tv, hv, rv;
        if (!JS_IsObject(argv[1])) {
            free(srcs);
            return JS_ThrowTypeError(ctx, "reachable: options must be an object");
        }
        if (dyn_opts_strict(ctx, argv[1], keys, 3)) {
            free(srcs);
            return JS_EXCEPTION;
        }
        tv = JS_GetPropertyStr(ctx, argv[1], "types");
        if (JS_IsException(tv)) {
            free(srcs);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(tv)) {
            int trc = dyn_graph_mask_arg(ctx, tv, "reachable", &mask);
            JS_FreeValue(ctx, tv);
            if (trc < 0) {
                free(srcs);
                return JS_EXCEPTION;
            }
            has = 1;
        }
        hv = JS_GetPropertyStr(ctx, argv[1], "maxHops");
        if (JS_IsException(hv)) {
            free(srcs);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(hv) && gx_u32_opt(ctx, hv, "reachable", "maxHops", 0, &max_hops) < 0) {
            JS_FreeValue(ctx, hv);
            free(srcs);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, hv);
        rv = JS_GetPropertyStr(ctx, argv[1], "reverse");
        if (JS_IsException(rv)) {
            free(srcs);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(rv) && gx_bool_opt(ctx, rv, "reachable", "reverse", &reverse) < 0) {
            JS_FreeValue(ctx, rv);
            free(srcs);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, rv);
    }
    if (dyn_graph_csr_for(ctx, g, 0, has, mask, &c, "reachable") < 0) {
        free(srcs);
        return JS_EXCEPTION;
    }
    if (reverse && g->directed) {
        rc = dyn_gk_csr_transpose(&c, 0, &rev);
        dyn_gk_csr_free(&c);
        if (rc < 0) {
            free(srcs);
            return JS_ThrowOutOfMemory(ctx);
        }
        c = rev;
    }
    rc = dyn_gk_reachable(&c, srcs, nsrc, max_hops, &buf, &cnt, &ctl);
    dyn_gk_csr_free(&c);
    free(srcs);
    if (rc == DYN_GK_E_CANCELLED)
        return JS_EXCEPTION;
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    return gx_take_ta(ctx, buf, (size_t)cnt * sizeof(int32_t), JS_TYPED_ARRAY_INT32);
}

static int gx_enum_opt(JSContext* ctx, JSValueConst v, const char* op, const char* key, const char* const* vals, int nvals, int* out)
{
    const char* s;
    size_t len;
    int i;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a string", op, key);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &len, v);
    if (!s)
        return -1;
    for (i = 0; i < nvals; i++) {
        if (strlen(vals[i]) == len && memcmp(vals[i], s, len) == 0) {
            JS_FreeCString(ctx, s);
            *out = i;
            return 0;
        }
    }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "%s: invalid %s value", op, key);
    return -1;
}

JSValue dyn_graph_propagate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "op", "steps", "damping", "normalize", "types", "reverse" };
    static const char* const ops[] = { "sum", "mean", "min", "max" };
    static const char* const norms[] = { "none", "row", "sym" };
    dyn_graph_t* g;
    dyn_gk_csr_t c, pull;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    uint8_t* fptr = NULL;
    size_t flen = 0;
    int op = 0, norm = DYN_GK_NORM_NONE, has = 0, reverse = 0, rc;
    uint32_t steps = 0, mask = DYN_GRAPH_ALL_TYPES;
    double damping = 1.0;
    double* out = NULL;
    JSValue ov = JS_UNDEFINED, sv = JS_UNDEFINED, dv = JS_UNDEFINED, nv = JS_UNDEFINED, tv = JS_UNDEFINED, rv = JS_UNDEFINED;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "propagate: features and options are required");
    if (!JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "propagate: options must be an object");
    if (dyn_opts_strict(ctx, argv[1], keys, 6))
        return JS_EXCEPTION;
    ov = JS_GetPropertyStr(ctx, argv[1], "op");
    sv = JS_GetPropertyStr(ctx, argv[1], "steps");
    dv = JS_GetPropertyStr(ctx, argv[1], "damping");
    nv = JS_GetPropertyStr(ctx, argv[1], "normalize");
    tv = JS_GetPropertyStr(ctx, argv[1], "types");
    rv = JS_GetPropertyStr(ctx, argv[1], "reverse");
    if (JS_IsException(ov) || JS_IsException(sv) || JS_IsException(dv)
        || JS_IsException(nv) || JS_IsException(tv) || JS_IsException(rv))
        goto fail_vals;
    if (gx_enum_opt(ctx, ov, "propagate", "op", ops, 4, &op) < 0)
        goto fail_vals;
    if (gx_u32_opt(ctx, sv, "propagate", "steps", 0, &steps) < 0)
        goto fail_vals;
    if (!JS_IsUndefined(dv)) {
        if (!JS_IsNumber(dv) || JS_ToFloat64(ctx, &damping, dv)) {
            if (!JS_IsNumber(dv))
                JS_ThrowTypeError(ctx, "propagate: damping must be a number");
            goto fail_vals;
        }
        if (!(damping >= 0.0 && damping <= 1.0)) {
            JS_ThrowRangeError(ctx, "propagate: damping must be in [0, 1]");
            goto fail_vals;
        }
    }
    if (!JS_IsUndefined(nv) && gx_enum_opt(ctx, nv, "propagate", "normalize", norms, 3, &norm) < 0)
        goto fail_vals;
    if (!JS_IsUndefined(tv)) {
        if (dyn_graph_mask_arg(ctx, tv, "propagate", &mask) < 0)
            goto fail_vals;
        has = 1;
    }
    if (!JS_IsUndefined(rv) && gx_bool_opt(ctx, rv, "propagate", "reverse", &reverse) < 0)
        goto fail_vals;
    JS_FreeValue(ctx, ov);
    JS_FreeValue(ctx, sv);
    JS_FreeValue(ctx, dv);
    JS_FreeValue(ctx, nv);
    JS_FreeValue(ctx, tv);
    JS_FreeValue(ctx, rv);
    if (gx_read_view(ctx, argv[0], JS_TYPED_ARRAY_FLOAT64, "propagate", "features", &fptr, &flen, sizeof(double)) < 0)
        return JS_EXCEPTION;
    if (flen != (size_t)g->n)
        return JS_ThrowRangeError(ctx, "propagate: features length (%zu) must equal nodeCount (%u)", flen, g->n);
    if (g->n && !dyn_aligned(fptr, _Alignof(double)))
        return JS_ThrowRangeError(ctx, "propagate: features Float64Array is misaligned");
    out = (double*)malloc((size_t)(g->n ? g->n : 1) * sizeof(double));
    if (!out)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_graph_csr_for(ctx, g, g->weighted, has, mask, &c, "propagate") < 0) {
        free(out);
        return JS_EXCEPTION;
    }
    if (!reverse && g->directed) {
        rc = dyn_gk_csr_transpose(&c, g->weighted, &pull);
        dyn_gk_csr_free(&c);
        if (rc < 0) {
            free(out);
            return JS_ThrowOutOfMemory(ctx);
        }
        c = pull;
    }
    rc = dyn_gk_propagate(&c, g->weighted, (const double*)dyn_aligned(fptr, _Alignof(double)), op, steps, damping, norm, out, &ctl);
    dyn_gk_csr_free(&c);
    if (rc == DYN_GK_E_CANCELLED) {
        free(out);
        return JS_EXCEPTION;
    }
    if (rc < 0) {
        free(out);
        return JS_ThrowOutOfMemory(ctx);
    }
    return gx_take_ta(ctx, out, (size_t)g->n * sizeof(double), JS_TYPED_ARRAY_FLOAT64);
fail_vals:
    JS_FreeValue(ctx, ov);
    JS_FreeValue(ctx, sv);
    JS_FreeValue(ctx, dv);
    JS_FreeValue(ctx, nv);
    JS_FreeValue(ctx, tv);
    JS_FreeValue(ctx, rv);
    return JS_EXCEPTION;
}

JSValue dyn_graph_fixpoint(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "op", "reverse", "types", "maxRounds" };
    static const char* const ops[] = { "or", "and", "min", "max" };
    dyn_graph_t* g;
    dyn_gk_csr_t c, rev;
    dyn_gk_ctl_t ctl = { gx_sync_stop, ctx };
    uint8_t* bptr = NULL;
    size_t blen = 0;
    int op = 0, reverse = 0, has = 0, converged = 0, rc;
    uint32_t mask = DYN_GRAPH_ALL_TYPES, max_rounds = UINT32_MAX, rounds = 0;
    uint32_t* vals = NULL;
    JSValue ov = JS_UNDEFINED, rv = JS_UNDEFINED, tv = JS_UNDEFINED, mv = JS_UNDEFINED;
    JSValue res, jvals;
    g = graph_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "fixpoint: bits and options are required");
    if (!JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "fixpoint: options must be an object");
    if (dyn_opts_strict(ctx, argv[1], keys, 4))
        return JS_EXCEPTION;
    ov = JS_GetPropertyStr(ctx, argv[1], "op");
    rv = JS_GetPropertyStr(ctx, argv[1], "reverse");
    tv = JS_GetPropertyStr(ctx, argv[1], "types");
    mv = JS_GetPropertyStr(ctx, argv[1], "maxRounds");
    if (JS_IsException(ov) || JS_IsException(rv) || JS_IsException(tv) || JS_IsException(mv))
        goto fail_vals;
    if (gx_enum_opt(ctx, ov, "fixpoint", "op", ops, 4, &op) < 0)
        goto fail_vals;
    if (!JS_IsUndefined(rv) && gx_bool_opt(ctx, rv, "fixpoint", "reverse", &reverse) < 0)
        goto fail_vals;
    if (!JS_IsUndefined(tv)) {
        if (dyn_graph_mask_arg(ctx, tv, "fixpoint", &mask) < 0)
            goto fail_vals;
        has = 1;
    }
    if (!JS_IsUndefined(mv) && gx_u32_opt(ctx, mv, "fixpoint", "maxRounds", 0, &max_rounds) < 0)
        goto fail_vals;
    JS_FreeValue(ctx, ov);
    JS_FreeValue(ctx, rv);
    JS_FreeValue(ctx, tv);
    JS_FreeValue(ctx, mv);
    if (gx_read_view(ctx, argv[0], JS_TYPED_ARRAY_UINT32, "fixpoint", "bits", &bptr, &blen, sizeof(uint32_t)) < 0)
        return JS_EXCEPTION;
    if (blen != (size_t)g->n)
        return JS_ThrowRangeError(ctx, "fixpoint: bits length (%zu) must equal nodeCount (%u)", blen, g->n);
    vals = (uint32_t*)malloc((size_t)(g->n ? g->n : 1) * sizeof(uint32_t));
    if (!vals)
        return JS_ThrowOutOfMemory(ctx);
    if (g->n)
        memcpy(vals, bptr, (size_t)g->n * sizeof(uint32_t));
    if (dyn_graph_csr_for(ctx, g, 0, has, mask, &c, "fixpoint") < 0) {
        free(vals);
        return JS_EXCEPTION;
    }
    if (reverse && g->directed) {
        rc = dyn_gk_csr_transpose(&c, 0, &rev);
        dyn_gk_csr_free(&c);
        if (rc < 0) {
            free(vals);
            return JS_ThrowOutOfMemory(ctx);
        }
        c = rev;
    }
    rc = dyn_gk_fixpoint(&c, vals, op, max_rounds, &rounds, &converged, &ctl);
    dyn_gk_csr_free(&c);
    if (rc == DYN_GK_E_CANCELLED) {
        free(vals);
        return JS_EXCEPTION;
    }
    if (rc < 0) {
        free(vals);
        return JS_ThrowOutOfMemory(ctx);
    }
    jvals = gx_take_ta(ctx, vals, (size_t)g->n * sizeof(uint32_t), JS_TYPED_ARRAY_UINT32);
    if (JS_IsException(jvals))
        return jvals;
    res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, jvals);
        return res;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "values", jvals, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "rounds", JS_NewInt64(ctx, rounds), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "converged", JS_NewBool(ctx, converged), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
fail_vals:
    JS_FreeValue(ctx, ov);
    JS_FreeValue(ctx, rv);
    JS_FreeValue(ctx, tv);
    JS_FreeValue(ctx, mv);
    return JS_EXCEPTION;
}

#endif
