#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

typedef struct {
    char* id;
    size_t len;
    uint32_t idx;
} tm_ly_id_build_t;

typedef struct {
    ly_node_t* nd;
    JSValue* val;
    tm_ly_id_build_t* ids;
    size_t n, cap, nids, id_cap;
    int allow_id;
} tm_tree_t;

static const char* const DIR_NAMES[] = { "row", "column" };
static const char* const JUSTIFY_NAMES[] = { "start", "end", "center", "between", "around", "evenly" };
static const char* const ALIGN_NAMES[] = { "start", "end", "center" };
static const char* const BORDER_NAMES[] = { "top", "right", "bottom", "left" };

static int name_arg(JSContext* ctx, JSValueConst v, const char* what, const char* const* names, int n, int* out)
{
    const char* s;
    size_t len;
    int k;
    if (tm_text(ctx, v, "layout.solve", what, &s, &len))
        return -1;
    for (k = 0; k < n; k++)
        if (strlen(names[k]) == len && !memcmp(names[k], s, len)) {
            *out = k;
            JS_FreeCString(ctx, s);
            return 0;
        }
    JS_FreeCString(ctx, s);
    JS_ThrowTypeError(ctx, "dyna:term layout.solve: unknown %s", what);
    return -1;
}

int tm_layout_size_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* what, ly_size_t* z)
{
    static const char* const keys[] = { "fixed", "percent", "ratio", "fill", "min", "max" };
    JSValue p[6];
    int k, kinds = 0, rc = 0, kind = LY_FILL, a = 1, b = 0, mn = 0, mx = LY_NO_MAX;
    memset(z, 0, sizeof *z);
    z->kind = LY_FILL;
    z->a = 1;
    z->max = LY_NO_MAX;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_IsNumber(v)) {
        if (tm_int(ctx, v, fn, what, 0, LY_SIZE_MAX, &a))
            return -1;
        z->kind = LY_FIXED;
        z->a = a;
        return 0;
    }
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s is a number or { fixed | percent | ratio | fill, min?, max? }", fn, what);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, 6))
        return -1;
    for (k = 0; k < 6; k++)
        if (tm_prop(ctx, v, keys[k], &p[k])) {
            while (k--)
                JS_FreeValue(ctx, p[k]);
            return -1;
        }
    for (k = 0; k < 4; k++)
        if (!JS_IsUndefined(p[k]))
            kinds++;
    if (kinds != 1) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s needs exactly one of fixed, percent, ratio, fill", fn, what);
        rc = -1;
    }
    for (k = 0; k < 4 && !rc; k++) {
        if (JS_IsUndefined(p[k]))
            continue;
        if (k == 0) {
            kind = LY_FIXED;
            rc = tm_int(ctx, p[k], fn, "fixed size", 0, LY_SIZE_MAX, &a);
        } else if (k == 1) {
            kind = LY_PERCENT;
            rc = tm_int(ctx, p[k], fn, "percent", 0, 100, &a);
        } else if (k == 3) {
            kind = LY_FILL;
            rc = tm_int(ctx, p[k], fn, "fill weight", 0, LY_WEIGHT_MAX, &a);
        } else {
            JSValue e0, e1, len;
            int isarr = JS_IsArray(ctx, p[k]), ln = 0;
            kind = LY_RATIO;
            if (isarr < 0) {
                rc = -1;
                break;
            }
            if (!isarr) {
                JS_ThrowTypeError(ctx, "dyna:term %s: ratio is [numerator, denominator]", fn);
                rc = -1;
                break;
            }
            if (tm_prop(ctx, p[k], "length", &len)) {
                rc = -1;
                break;
            }
            rc = tm_int(ctx, len, fn, "ratio length", 2, 2, &ln);
            JS_FreeValue(ctx, len);
            if (rc)
                break;
            e0 = JS_GetPropertyUint32(ctx, p[k], 0);
            e1 = JS_GetPropertyUint32(ctx, p[k], 1);
            if (JS_IsException(e0) || JS_IsException(e1))
                rc = -1;
            else {
                rc = tm_int(ctx, e0, fn, "ratio numerator", 0, LY_SIZE_MAX, &a) || tm_int(ctx, e1, fn, "ratio denominator", 1, LY_SIZE_MAX, &b);
                if (!rc && a > b) {
                    JS_ThrowRangeError(ctx, "dyna:term %s: ratio numerator exceeds the denominator", fn);
                    rc = -1;
                }
            }
            JS_FreeValue(ctx, e0);
            JS_FreeValue(ctx, e1);
        }
    }
    if (!rc && !JS_IsUndefined(p[4]))
        rc = tm_int(ctx, p[4], fn, "min", 0, LY_SIZE_MAX, &mn);
    if (!rc && !JS_IsUndefined(p[5])) {
        rc = tm_int(ctx, p[5], fn, "max", 0, LY_SIZE_MAX, &mx);
        if (!rc && mx < mn) {
            JS_ThrowRangeError(ctx, "dyna:term %s: max is below min", fn);
            rc = -1;
        }
    }
    for (k = 0; k < 6; k++)
        JS_FreeValue(ctx, p[k]);
    if (rc)
        return -1;
    z->kind = (uint8_t)kind;
    z->a = a;
    z->b = b;
    z->min = mn;
    z->max = mx;
    return 0;
}

static int size_arg(JSContext* ctx, JSValueConst v, const char* what, ly_size_t* z)
{
    return tm_layout_size_arg(ctx, v, "layout.solve", what, z);
}

static int tree_push(JSContext* ctx, tm_tree_t* t, JSValue v, int32_t parent)
{
    if (t->n >= LY_NODES_MAX) {
        JS_FreeValue(ctx, v);
        JS_ThrowRangeError(ctx, "dyna:term layout.solve: more than %zu nodes", (size_t)LY_NODES_MAX);
        return -1;
    }
    if (t->n == t->cap) {
        size_t nc = t->cap ? t->cap * 2 : 64;
        ly_node_t* nn = (ly_node_t*)dyn_nat_realloc(t->nd, nc * sizeof *nn);
        JSValue* nv;
        if (nn)
            t->nd = nn;
        nv = nn ? (JSValue*)dyn_nat_realloc(t->val, nc * sizeof *nv) : NULL;
        if (!nn || !nv) {
            JS_FreeValue(ctx, v);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        t->val = nv;
        t->cap = nc;
    }
    memset(&t->nd[t->n], 0, sizeof t->nd[t->n]);
    t->nd[t->n].parent = parent;
    t->val[t->n] = v;
    t->n++;
    return 0;
}

static int tree_push_id(JSContext* ctx, tm_tree_t* t, const char* s, size_t n, uint32_t idx)
{
    size_t j;
    if (n == 0 || n > 4096) {
        JS_ThrowRangeError(ctx, "dyna:term Layout: id must be 1..4096 bytes");
        return -1;
    }
    for (j = 0; j < t->nids; j++) {
        if (t->ids[j].len == n && !memcmp(t->ids[j].id, s, n)) {
            JS_ThrowRangeError(ctx, "dyna:term Layout: duplicate node id");
            return -1;
        }
    }
    if (t->nids == t->id_cap) {
        size_t nc = t->id_cap ? t->id_cap * 2 : 16;
        tm_ly_id_build_t* ni = (tm_ly_id_build_t*)dyn_nat_realloc(t->ids, nc * sizeof *ni);
        if (!ni) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        t->ids = ni;
        t->id_cap = nc;
    }
    {
        char* cp = (char*)dyn_nat_malloc(n + 1);
        if (!cp) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(cp, s, n);
        cp[n] = '\0';
        t->ids[t->nids].id = cp;
        t->ids[t->nids].len = n;
        t->ids[t->nids].idx = idx;
        t->nids++;
    }
    return 0;
}

static int node_props(JSContext* ctx, tm_tree_t* t, size_t i)
{
    static const char* const keys[] = { "width", "height", "direction", "justify", "align", "alignSelf", "border", "padding", "gap", "children", "id" };
    int nkeys = t->allow_id ? 11 : 10;
    JSValue p[11];
    ly_node_t* nd = &t->nd[i];
    ly_size_t wz, hz;
    int k, rc = 0, x, row = 1;
    p[10] = JS_UNDEFINED;
    if (!JS_IsObject(t->val[i]) || JS_IsFunction(ctx, t->val[i])) {
        JS_ThrowTypeError(ctx, "dyna:term layout.solve: a node is an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, t->val[i], keys, nkeys))
        return -1;
    for (k = 0; k < nkeys; k++)
        if (tm_prop(ctx, t->val[i], keys[k], &p[k])) {
            while (k--)
                JS_FreeValue(ctx, p[k]);
            return -1;
        }
    nd->align_self = LY_INHERIT;
    rc = size_arg(ctx, p[0], "width", &wz) || size_arg(ctx, p[1], "height", &hz);
    if (!rc && t->allow_id && !JS_IsUndefined(p[10])) {
        const char* ids = NULL;
        size_t idn = 0;
        rc = tm_text(ctx, p[10], "Layout", "id", &ids, &idn);
        if (!rc) {
            rc = tree_push_id(ctx, t, ids, idn, (uint32_t)i);
            JS_FreeCString(ctx, ids);
        }
    }
    if (!rc && !JS_IsUndefined(p[2])) {
        rc = name_arg(ctx, p[2], "direction", DIR_NAMES, 2, &x);
        nd->dir = (uint8_t)x;
    }
    if (!rc && !JS_IsUndefined(p[3])) {
        rc = name_arg(ctx, p[3], "justify", JUSTIFY_NAMES, 6, &x);
        nd->justify = (uint8_t)x;
    }
    if (!rc && !JS_IsUndefined(p[4])) {
        rc = name_arg(ctx, p[4], "align", ALIGN_NAMES, 3, &x);
        nd->align = (uint8_t)x;
    }
    if (!rc && !JS_IsUndefined(p[5])) {
        rc = name_arg(ctx, p[5], "alignSelf", ALIGN_NAMES, 3, &x);
        nd->align_self = (uint8_t)x;
    }
    if (!rc && !JS_IsUndefined(p[6])) {
        if (JS_IsBool(p[6])) {
            rc = tm_bool(ctx, p[6], "layout.solve", "border", &x);
            nd->border = x ? 15 : 0;
        } else {
            int isarr = JS_IsArray(ctx, p[6]), ln = 0;
            JSValue len;
            if (isarr < 0)
                rc = -1;
            else if (!isarr) {
                JS_ThrowTypeError(ctx, "dyna:term layout.solve: border is a boolean or an array of top, right, bottom, left");
                rc = -1;
            } else if (tm_prop(ctx, p[6], "length", &len))
                rc = -1;
            else {
                rc = tm_int(ctx, len, "layout.solve", "border length", 0, 4, &ln);
                JS_FreeValue(ctx, len);
                for (x = 0; x < ln && !rc; x++) {
                    JSValue e = JS_GetPropertyUint32(ctx, p[6], (uint32_t)x);
                    int which;
                    if (JS_IsException(e))
                        rc = -1;
                    else {
                        rc = name_arg(ctx, e, "border side", BORDER_NAMES, 4, &which);
                        JS_FreeValue(ctx, e);
                        if (!rc)
                            nd->border |= (uint8_t)(1u << which);
                    }
                }
            }
        }
    }
    if (!rc && !JS_IsUndefined(p[7])) {
        if (JS_IsNumber(p[7])) {
            rc = tm_int(ctx, p[7], "layout.solve", "padding", 0, LY_SIZE_MAX, &x);
            for (k = 0; k < 4; k++)
                nd->pad[k] = x;
        } else {
            int isarr = JS_IsArray(ctx, p[7]), ln = 0;
            JSValue len;
            if (isarr < 0)
                rc = -1;
            else if (!isarr) {
                JS_ThrowTypeError(ctx, "dyna:term layout.solve: padding is a number or [top, right, bottom, left]");
                rc = -1;
            } else if (tm_prop(ctx, p[7], "length", &len))
                rc = -1;
            else {
                rc = tm_int(ctx, len, "layout.solve", "padding length", 4, 4, &ln);
                JS_FreeValue(ctx, len);
                for (k = 0; k < 4 && !rc; k++) {
                    JSValue e = JS_GetPropertyUint32(ctx, p[7], (uint32_t)k);
                    if (JS_IsException(e))
                        rc = -1;
                    else {
                        rc = tm_int(ctx, e, "layout.solve", "padding", 0, LY_SIZE_MAX, &x);
                        JS_FreeValue(ctx, e);
                        nd->pad[k] = x;
                    }
                }
            }
        }
    }
    if (!rc && !JS_IsUndefined(p[8])) {
        rc = tm_int(ctx, p[8], "layout.solve", "gap", 0, LY_SIZE_MAX, &x);
        nd->gap = x;
    }
    if (!rc && i > 0) {
        row = t->nd[nd->parent].dir == LY_ROW;
        nd->main = row ? wz : hz;
        nd->cross = row ? hz : wz;
    }
    if (!rc && !JS_IsUndefined(p[9]) && !JS_IsNull(p[9])) {
        int isarr = JS_IsArray(ctx, p[9]);
        JSValue len;
        uint32_t ln = 0, c;
        if (isarr < 0)
            rc = -1;
        else if (!isarr) {
            JS_ThrowTypeError(ctx, "dyna:term layout.solve: children is an array");
            rc = -1;
        } else if (tm_prop(ctx, p[9], "length", &len))
            rc = -1;
        else {
            rc = tm_int(ctx, len, "layout.solve", "children length", 0, (int)LY_NODES_MAX, &x);
            JS_FreeValue(ctx, len);
            ln = (uint32_t)x;
        }
        for (c = 0; c < ln && !rc; c++) {
            JSValue e = JS_GetPropertyUint32(ctx, p[9], c);
            if (JS_IsException(e))
                rc = -1;
            else
                rc = tree_push(ctx, t, e, (int32_t)i);
        }
    }
    for (k = 0; k < nkeys; k++)
        JS_FreeValue(ctx, p[k]);
    if (!rc && i == 0) {
        t->nd[0].main = wz;
        t->nd[0].cross = hz;
    }
    return rc ? -1 : 0;
}

static int area_arg(JSContext* ctx, JSValueConst v, ly_rect_t* a)
{
    static const char* const keys[] = { "x", "y", "width", "height" };
    JSValue p[4];
    int k, rc = 0, out[4] = { 0, 0, 0, 0 };
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term layout.solve: area is { x?, y?, width, height }");
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, 4))
        return -1;
    for (k = 0; k < 4; k++)
        if (tm_prop(ctx, v, keys[k], &p[k])) {
            while (k--)
                JS_FreeValue(ctx, p[k]);
            return -1;
        }
    for (k = 0; k < 4 && !rc; k++) {
        if (k < 2 && JS_IsUndefined(p[k]))
            continue;
        rc = tm_int(ctx, p[k], "layout.solve", keys[k], k < 2 ? -LY_SIZE_MAX : 0, LY_SIZE_MAX, &out[k]);
    }
    for (k = 0; k < 4; k++)
        JS_FreeValue(ctx, p[k]);
    if (rc)
        return -1;
    a->x = out[0];
    a->y = out[1];
    a->w = out[2];
    a->h = out[3];
    return 0;
}

static int ly_poll(void* ud)
{
    return JS_CheckInterrupt((JSContext*)ud) != 0;
}

static JSValue box_obj(JSContext* ctx, JSShapeCache* sc, const JSAtom* at, const ly_rect_t* r, int n, JSValue inner, JSValue children)
{
    JSAtom k[6];
    JSValue v[6];
    int i;
    v[0] = JS_NewInt32(ctx, r->x);
    v[1] = JS_NewInt32(ctx, r->y);
    v[2] = JS_NewInt32(ctx, r->w);
    v[3] = JS_NewInt32(ctx, r->h);
    v[4] = inner;
    v[5] = children;
    for (i = 0; i < n; i++)
        k[i] = JS_DupAtom(ctx, at[i]);
    return JS_NewObjectFromProps(ctx, sc, n, k, v);
}

static JSValue build_result(JSContext* ctx, const tm_tree_t* t, const ly_box_t* out)
{
    static const char* const NAMES[6] = { "x", "y", "width", "height", "inner", "children" };
    JSValue* res = (JSValue*)dyn_nat_calloc(t->n, sizeof *res);
    uint32_t* cnt = (uint32_t*)dyn_nat_calloc(t->n, 2 * sizeof *cnt);
    uint32_t* first = cnt ? cnt + t->n : NULL;
    JSShapeCache outer = { 0 }, inner = { 0 };
    JSAtom at[6] = { 0 };
    size_t i;
    int k;
    JSValue ret = JS_EXCEPTION;
    if (!res || !cnt) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    for (i = 0; i < t->n; i++)
        res[i] = JS_UNDEFINED;
    for (k = 0; k < 6; k++) {
        at[k] = JS_NewAtom(ctx, NAMES[k]);
        if (at[k] == JS_ATOM_NULL)
            goto done;
    }
    for (i = 1; i < t->n; i++)
        if (!cnt[t->nd[i].parent]++)
            first[t->nd[i].parent] = (uint32_t)i;
    for (i = t->n; i-- > 0;) {
        JSValue in, ch;
        uint32_t j;
        if (!(i & 1023) && JS_CheckInterrupt(ctx))
            goto done;
        in = box_obj(ctx, &inner, at, &out[i].inner, 4, JS_UNDEFINED, JS_UNDEFINED);
        if (JS_IsException(in))
            goto done;
        ch = JS_NewArrayFrom(ctx, (int)cnt[i], cnt[i] ? res + first[i] : NULL);
        for (j = 0; j < cnt[i]; j++)
            res[first[i] + j] = JS_UNDEFINED;
        if (JS_IsException(ch)) {
            JS_FreeValue(ctx, in);
            goto done;
        }
        res[i] = box_obj(ctx, &outer, at, &out[i].box, 6, in, ch);
        if (JS_IsException(res[i])) {
            res[i] = JS_UNDEFINED;
            goto done;
        }
    }
    ret = res[0];
    res[0] = JS_UNDEFINED;
done:
    for (i = 0; res && cnt && i < t->n; i++)
        JS_FreeValue(ctx, res[i]);
    for (k = 0; k < 6; k++)
        JS_FreeAtom(ctx, at[k]);
    JS_FreeShapeCache(JS_GetRuntime(ctx), &outer);
    JS_FreeShapeCache(JS_GetRuntime(ctx), &inner);
    dyn_nat_free(res);
    dyn_nat_free(cnt);
    return ret;
}

static JSValue layout_solve(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_tree_t t;
    ly_rect_t area;
    ly_box_t* out = NULL;
    void* scratch = NULL;
    size_t i, sc;
    int rc = 0;
    JSValue ret = JS_EXCEPTION;
    (void)this_val;
    memset(&t, 0, sizeof t);
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term layout.solve: a root node and an area are required");
    if (area_arg(ctx, argv[1], &area))
        return JS_EXCEPTION;
    if (tree_push(ctx, &t, JS_DupValue(ctx, argv[0]), -1))
        goto done;
    for (i = 0; i < t.n && !rc; i++)
        rc = !(i & 1023) && JS_CheckInterrupt(ctx) ? -1 : node_props(ctx, &t, i);
    if (rc)
        goto done;
    sc = ly_scratch_size(t.n);
    scratch = dyn_nat_malloc(sc ? sc : 1);
    out = (ly_box_t*)dyn_nat_malloc(t.n * sizeof *out);
    if (!scratch || !out) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    rc = ly_solve_poll(t.nd, t.n, area, out, scratch, sc, ly_poll, ctx);
    if (rc == LY_E_INTR)
        goto done;
    if (rc) {
        JS_ThrowRangeError(ctx, "dyna:term layout.solve: node or area out of range (%d)", rc);
        goto done;
    }
    ret = build_result(ctx, &t, out);
done:
    for (i = 0; i < t.n; i++)
        JS_FreeValue(ctx, t.val[i]);
    dyn_nat_free(t.nd);
    dyn_nat_free(t.val);
    dyn_nat_free(scratch);
    dyn_nat_free(out);
    return ret;
}

static const JSCFunctionListEntry tm_layout_funcs[] = {
    JS_CFUNC_DEF("solve", 2, layout_solve),
    JS_PROP_INT32_DEF("maxNodes", (int32_t)LY_NODES_MAX, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("maxSize", LY_SIZE_MAX, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("maxWeight", LY_WEIGHT_MAX, JS_PROP_ENUMERABLE),
};

int tm_layout_register(JSContext* ctx, JSValueConst target)
{
    return JS_SetPropertyFunctionList(ctx, target, tm_layout_funcs, (int)countof(tm_layout_funcs)) < 0 ? -1 : 0;
}

typedef struct {
    char* id;
    size_t len;
    uint32_t idx;
    JSValue rect_obj;
    JSValue inner_obj;
} tm_ly_entry_t;

// Compiled layout tree; owns nodes, boxes, scratch and cached rect JS objects freed in finalizer.
typedef struct {
    ly_node_t* nodes;
    ly_box_t* boxes;
    void* scratch;
    size_t count, scratch_sz;
    tm_ly_entry_t* entries;
    size_t nentries;
    JSAtom atoms[4];
    int last_w, last_h, solved;
} tm_layout_t;

static JSClassID tm_layout_class_id;

static void tm_layout_fin(JSRuntime* rt, JSValue val)
{
    tm_layout_t* l = (tm_layout_t*)JS_GetOpaque(val, tm_layout_class_id);
    size_t i;
    int k;
    if (!l)
        return;
    for (i = 0; i < l->nentries; i++) {
        dyn_nat_free(l->entries[i].id);
        JS_FreeValueRT(rt, l->entries[i].rect_obj);
        JS_FreeValueRT(rt, l->entries[i].inner_obj);
    }
    for (k = 0; k < 4; k++)
        if (l->atoms[k] != JS_ATOM_NULL)
            JS_FreeAtomRT(rt, l->atoms[k]);
    dyn_nat_free(l->entries);
    dyn_nat_free(l->nodes);
    dyn_nat_free(l->boxes);
    dyn_nat_free(l->scratch);
    dyn_nat_free(l);
}

static void tm_layout_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    tm_layout_t* l = (tm_layout_t*)JS_GetOpaque(val, tm_layout_class_id);
    size_t i;
    if (!l)
        return;
    for (i = 0; i < l->nentries; i++) {
        JS_MarkValue(rt, l->entries[i].rect_obj, mark_func);
        JS_MarkValue(rt, l->entries[i].inner_obj, mark_func);
    }
}

static const JSClassDef tm_layout_class = {
    "Layout",
    .finalizer = tm_layout_fin,
    .gc_mark = tm_layout_mark,
};

static int ly_update_rect_obj(JSContext* ctx, JSValueConst obj, const JSAtom at[4], const ly_rect_t* r)
{
    if (JS_SetProperty(ctx, obj, at[0], JS_NewInt32(ctx, r->x)) < 0 ||
        JS_SetProperty(ctx, obj, at[1], JS_NewInt32(ctx, r->y)) < 0 ||
        JS_SetProperty(ctx, obj, at[2], JS_NewInt32(ctx, r->w)) < 0 ||
        JS_SetProperty(ctx, obj, at[3], JS_NewInt32(ctx, r->h)) < 0)
        return -1;
    return 0;
}

static JSValue ly_make_rect_obj(JSContext* ctx, const JSAtom at[4], const ly_rect_t* r)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValue(ctx, o, at[0], JS_NewInt32(ctx, r->x), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValue(ctx, o, at[1], JS_NewInt32(ctx, r->y), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValue(ctx, o, at[2], JS_NewInt32(ctx, r->w), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValue(ctx, o, at[3], JS_NewInt32(ctx, r->h), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue layout_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const ANAMES[4] = { "x", "y", "width", "height" };
    tm_tree_t t;
    tm_layout_t* l = NULL;
    JSValue obj = JS_EXCEPTION;
    size_t i;
    int k, rc = 0;
    memset(&t, 0, sizeof t);
    t.allow_id = 1;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term Layout: a root node is required");
    if (tree_push(ctx, &t, JS_DupValue(ctx, argv[0]), -1))
        goto fail;
    for (i = 0; i < t.n && !rc; i++)
        rc = !(i & 1023) && JS_CheckInterrupt(ctx) ? -1 : node_props(ctx, &t, i);
    if (rc)
        goto fail;
    l = (tm_layout_t*)dyn_nat_calloc(1, sizeof *l);
    if (!l) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    l->last_w = -1;
    l->last_h = -1;
    l->count = t.n;
    l->scratch_sz = ly_scratch_size(t.n);
    l->boxes = (ly_box_t*)dyn_nat_calloc(t.n, sizeof *l->boxes);
    l->scratch = dyn_nat_malloc(l->scratch_sz ? l->scratch_sz : 1);
    if (t.nids)
        l->entries = (tm_ly_entry_t*)dyn_nat_calloc(t.nids, sizeof *l->entries);
    if (!l->boxes || !l->scratch || (t.nids && !l->entries)) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    for (k = 0; k < 4; k++) {
        l->atoms[k] = JS_NewAtom(ctx, ANAMES[k]);
        if (l->atoms[k] == JS_ATOM_NULL)
            goto fail;
    }
    l->nodes = t.nd;
    t.nd = NULL;
    l->nentries = t.nids;
    for (i = 0; i < t.nids; i++) {
        l->entries[i].id = t.ids[i].id;
        t.ids[i].id = NULL;
        l->entries[i].len = t.ids[i].len;
        l->entries[i].idx = t.ids[i].idx;
        l->entries[i].rect_obj = JS_UNDEFINED;
        l->entries[i].inner_obj = JS_UNDEFINED;
    }
    if (JS_IsUndefined(new_target)) {
        obj = JS_NewObjectClass(ctx, (int)tm_layout_class_id);
    } else {
        JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto))
            goto fail;
        obj = JS_NewObjectProtoClass(ctx, proto, tm_layout_class_id);
        JS_FreeValue(ctx, proto);
    }
    if (JS_IsException(obj))
        goto fail;
    JS_SetOpaque(obj, l);
    l = NULL;
fail:
    for (i = 0; i < t.n; i++)
        JS_FreeValue(ctx, t.val[i]);
    for (i = 0; i < t.nids; i++)
        dyn_nat_free(t.ids[i].id);
    dyn_nat_free(t.ids);
    dyn_nat_free(t.nd);
    dyn_nat_free(t.val);
    if (l) {
        JSRuntime* rt = JS_GetRuntime(ctx);
        for (i = 0; i < l->nentries; i++)
            dyn_nat_free(l->entries[i].id);
        for (k = 0; k < 4; k++)
            if (l->atoms[k] != JS_ATOM_NULL)
                JS_FreeAtomRT(rt, l->atoms[k]);
        dyn_nat_free(l->entries);
        dyn_nat_free(l->nodes);
        dyn_nat_free(l->boxes);
        dyn_nat_free(l->scratch);
        dyn_nat_free(l);
    }
    return obj;
}

static JSValue layout_update(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_layout_t* l = (tm_layout_t*)JS_GetOpaque2(ctx, this_val, tm_layout_class_id);
    int w, h, rc;
    ly_rect_t area;
    size_t i;
    if (!l)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Layout.update: width and height are required");
    if (tm_int(ctx, argv[0], "Layout.update", "width", 0, LY_SIZE_MAX, &w) || tm_int(ctx, argv[1], "Layout.update", "height", 0, LY_SIZE_MAX, &h))
        return JS_EXCEPTION;
    if (l->solved && l->last_w == w && l->last_h == h)
        return JS_FALSE;
    area.x = 0;
    area.y = 0;
    area.w = w;
    area.h = h;
    rc = ly_solve_poll(l->nodes, l->count, area, l->boxes, l->scratch, l->scratch_sz, ly_poll, ctx);
    if (rc == LY_E_INTR)
        return JS_EXCEPTION;
    if (rc)
        return JS_ThrowRangeError(ctx, "dyna:term Layout.update: size out of range (%d)", rc);
    l->last_w = w;
    l->last_h = h;
    l->solved = 1;
    for (i = 0; i < l->nentries; i++) {
        tm_ly_entry_t* e = &l->entries[i];
        if (!JS_IsUndefined(e->rect_obj) && ly_update_rect_obj(ctx, e->rect_obj, l->atoms, &l->boxes[e->idx].box) < 0)
            return JS_EXCEPTION;
        if (!JS_IsUndefined(e->inner_obj) && ly_update_rect_obj(ctx, e->inner_obj, l->atoms, &l->boxes[e->idx].inner) < 0)
            return JS_EXCEPTION;
    }
    return JS_TRUE;
}

static JSValue layout_get_rect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    tm_layout_t* l = (tm_layout_t*)JS_GetOpaque2(ctx, this_val, tm_layout_class_id);
    const char* fn = magic ? "Layout.inner" : "Layout.rect";
    const char* s = NULL;
    size_t n = 0, i;
    if (!l)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term %s: id is required", fn);
    if (tm_text(ctx, argv[0], fn, "id", &s, &n))
        return JS_EXCEPTION;
    for (i = 0; i < l->nentries; i++) {
        if (l->entries[i].len == n && !memcmp(l->entries[i].id, s, n)) {
            tm_ly_entry_t* e = &l->entries[i];
            JSValue* slot = magic ? &e->inner_obj : &e->rect_obj;
            const ly_rect_t* r = magic ? &l->boxes[e->idx].inner : &l->boxes[e->idx].box;
            JS_FreeCString(ctx, s);
            if (JS_IsUndefined(*slot)) {
                *slot = ly_make_rect_obj(ctx, l->atoms, r);
                if (JS_IsException(*slot)) {
                    *slot = JS_UNDEFINED;
                    return JS_EXCEPTION;
                }
            }
            return JS_DupValue(ctx, *slot);
        }
    }
    JS_FreeCString(ctx, s);
    return JS_ThrowRangeError(ctx, "dyna:term %s: unknown node id", fn);
}

static const JSCFunctionListEntry tm_layout_proto[] = {
    JS_CFUNC_DEF("update", 2, layout_update),
    JS_CFUNC_MAGIC_DEF("rect", 1, layout_get_rect, 0),
    JS_CFUNC_MAGIC_DEF("inner", 1, layout_get_rect, 1),
};

int tm_layout_declare(JSContext* ctx, JSModuleDef* m)
{
    (void)ctx;
    return JS_AddModuleExport(ctx, m, "Layout");
}

int tm_layout_export(JSContext* ctx, JSModuleDef* m)
{
    JSValue holder = JS_NewObject(ctx);
    JSValue ctor;
    if (JS_IsException(holder))
        return -1;
    if (dyn_register_target_class(ctx, holder, &tm_layout_class_id, &tm_layout_class, tm_layout_proto, (int)countof(tm_layout_proto), layout_ctor, 1, "Layout", 0) < 0) {
        JS_FreeValue(ctx, holder);
        return -1;
    }
    ctor = JS_GetPropertyStr(ctx, holder, "Layout");
    JS_FreeValue(ctx, holder);
    if (JS_IsException(ctor))
        return -1;
    return JS_SetModuleExport(ctx, m, "Layout", ctor);
}

#endif
