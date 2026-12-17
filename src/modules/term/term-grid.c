#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

static JSClassID tm_grid_class_id, tm_screen_class_id, tm_model_class_id, tm_style_class_id;

static void tm_style_fin(JSRuntime* rt, JSValue val)
{
    ansi_style_t* s = (ansi_style_t*)JS_GetOpaque(val, tm_style_class_id);
    if (s)
        js_free_rt(rt, s);
}

static JSValue tm_style_wrap(JSContext* ctx, JSValueConst new_target, const ansi_style_t* st)
{
    JSValue obj;
    if (JS_IsUndefined(new_target)) {
        obj = JS_NewObjectClass(ctx, (int)tm_style_class_id);
    } else {
        JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto))
            return JS_EXCEPTION;
        obj = JS_NewObjectProtoClass(ctx, proto, tm_style_class_id);
        JS_FreeValue(ctx, proto);
    }
    if (JS_IsException(obj))
        return obj;
    ansi_style_t* copy = (ansi_style_t*)js_malloc(ctx, sizeof(*copy));
    if (!copy) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    *copy = *st;
    JS_SetOpaque(obj, copy);
    return obj;
}

static JSValue style_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    ansi_style_t st;
    if (tm_style_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "grid.Style", &st))
        return JS_EXCEPTION;
    return tm_style_wrap(ctx, new_target, &st);
}

static JSValue style_with(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ansi_style_t* base = (ansi_style_t*)JS_GetOpaque2(ctx, this_val, tm_style_class_id);
    if (!base)
        return JS_EXCEPTION;
    ansi_style_t over;
    if (tm_style_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "grid.Style.with", &over))
        return JS_EXCEPTION;
    ansi_style_t merged = *base;
    if (over.fg.kind) merged.fg = over.fg;
    if (over.bg.kind) merged.bg = over.bg;
    if (over.ul.kind) merged.ul = over.ul;
    merged.attrs |= (over.attrs & ~ANSI_UL_MASK);
    if (over.attrs & ANSI_UL_MASK)
        merged.attrs = (merged.attrs & ~ANSI_UL_MASK) | (over.attrs & ANSI_UL_MASK);
    return tm_style_wrap(ctx, JS_UNDEFINED, &merged);
}

static const JSCFunctionListEntry tm_style_proto[] = {
    JS_CFUNC_DEF("with", 1, style_with),
};

static const JSClassDef tm_style_class = { "Style", .finalizer = tm_style_fin };

int tm_style_is(JSValueConst v)
{
    return JS_IsObject(v) && JS_GetOpaque(v, tm_style_class_id) != NULL;
}

int tm_paint_arg(JSContext* ctx, JSValueConst v, const char* fn, ansi_style_t* out)
{
    memset(out, 0, sizeof *out);
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (JS_IsObject(v)) {
        ansi_style_t* compiled = (ansi_style_t*)JS_GetOpaque(v, tm_style_class_id);
        if (compiled) {
            *out = *compiled;
            return 0;
        }
    }
    JS_ThrowTypeError(ctx, "dyna:term %s: style must be a Style or null", fn);
    return -1;
}

int tm_grid_style_arg(JSContext* ctx, JSValueConst v, const char* fn, ansi_style_t* out)
{
    if (JS_IsObject(v)) {
        ansi_style_t* compiled = (ansi_style_t*)JS_GetOpaque(v, tm_style_class_id);
        if (compiled) {
            *out = *compiled;
            return 0;
        }
    }
    return tm_style_arg(ctx, v, fn, out);
}

typedef struct {
    cg_screen_t* s;
    char* buf;
    size_t cap;
} tm_screen_t;

typedef struct {
    const char *uri, *id;
    size_t un, idn;
    int has;
} tm_link_t;

static void* tm_galloc(void* p, size_t n)
{
    if (!n) {
        dyn_nat_free(p);
        return NULL;
    }
    return dyn_nat_realloc(p, n);
}

static JSValue grid_err(JSContext* ctx, const char* fn, int code)
{
    switch (code) {
    case CG_E_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case CG_E_RANGE:
        return JS_ThrowRangeError(ctx, "dyna:term %s: argument out of range", fn);
    case CG_E_LINKS:
        return JS_ThrowRangeError(ctx, "dyna:term %s: more than %d distinct links", fn, CG_LINKS_MAX);
    case CG_E_SIZE:
        return JS_ThrowRangeError(ctx, "dyna:term %s: output too large", fn);
    default:
        return JS_ThrowTypeError(ctx, "dyna:term %s: invalid text, link or style", fn);
    }
}

static int bag_vals(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* const* keys, int n, const char* fn, JSValue* vals)
{
    int k;
    for (k = 0; k < n; k++)
        vals[k] = JS_UNDEFINED;
    if (argc <= idx || JS_IsUndefined(argv[idx]) || JS_IsNull(argv[idx]))
        return 0;
    if (dyn_opts_bag(ctx, argc, argv, idx, keys, n, fn))
        return -1;
    for (k = 0; k < n; k++)
        if (tm_prop(ctx, argv[idx], keys[k], &vals[k])) {
            while (k--) {
                JS_FreeValue(ctx, vals[k]);
                vals[k] = JS_UNDEFINED;
            }
            return -1;
        }
    return 0;
}

static void vals_free(JSContext* ctx, JSValue* v, int n)
{
    int k;
    for (k = 0; k < n; k++)
        JS_FreeValue(ctx, v[k]);
}

static int rect_arg(JSContext* ctx, JSValueConst v, const char* fn, cg_rect_t* r)
{
    static const char* const keys[] = { "x", "y", "width", "height" };
    JSValue p[4];
    int k, rc = 0, out[4];
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: a rectangle is { x, y, width, height }", fn);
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
    for (k = 0; k < 4 && !rc; k++)
        rc = tm_int(ctx, p[k], fn, keys[k], k < 2 ? -CG_POS_MAX : 0, CG_POS_MAX, &out[k]);
    vals_free(ctx, p, 4);
    if (rc)
        return -1;
    r->x = out[0];
    r->y = out[1];
    r->w = out[2];
    r->h = out[3];
    return 0;
}

static int link_arg(JSContext* ctx, JSValueConst v, const char* fn, tm_link_t* l)
{
    static const char* const keys[] = { "uri", "id" };
    memset(l, 0, sizeof *l);
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (JS_IsString(v)) {
        if (tm_text(ctx, v, fn, "link", &l->uri, &l->un))
            return -1;
        l->has = 1;
        return 0;
    }
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: a link is a URI string or { uri, id? }", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, 2))
        return -1;
    {
        JSValue p[2];
        int rc = 0;
        if (tm_prop(ctx, v, "uri", &p[0]))
            return -1;
        if (tm_prop(ctx, v, "id", &p[1])) {
            JS_FreeValue(ctx, p[0]);
            return -1;
        }
        rc = tm_text(ctx, p[0], fn, "link uri", &l->uri, &l->un);
        if (!rc && !JS_IsUndefined(p[1]))
            rc = tm_text(ctx, p[1], fn, "link id", &l->id, &l->idn);
        vals_free(ctx, p, 2);
        if (rc) {
            JS_FreeCString(ctx, l->uri);
            JS_FreeCString(ctx, l->id);
            memset(l, 0, sizeof *l);
            return -1;
        }
    }
    l->has = 1;
    return 0;
}

static void link_free(JSContext* ctx, tm_link_t* l)
{
    JS_FreeCString(ctx, l->uri);
    JS_FreeCString(ctx, l->id);
    memset(l, 0, sizeof *l);
}

static int link_intern(cg_grid_t* g, const tm_link_t* l, unsigned* id)
{
    int r;
    *id = 0;
    if (!l->has)
        return 0;
    r = cg_link(g, (const uint8_t*)l->uri, l->un, (const uint8_t*)l->id, l->idn, NULL);
    if (r < 0)
        return r;
    *id = (unsigned)r;
    return 0;
}

static int cfg_arg(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* fn, int legacy_key, cg_cfg_t* cfg, unsigned* flags)
{
    static const char* const keys[] = { "ambiguousWide", "legacy" };
    JSValue p[2];
    int rc = 0, b;
    memset(cfg, 0, sizeof *cfg);
    cfg->ambiguous = 1;
    cfg->alloc = tm_galloc;
    *flags = 0;
    if (bag_vals(ctx, argc, argv, idx, keys, legacy_key ? 2 : 1, fn, p))
        return -1;
    if (!JS_IsUndefined(p[0])) {
        rc = tm_bool(ctx, p[0], fn, "ambiguousWide", &b);
        if (!rc && b)
            cfg->ambiguous = 2;
    }
    if (!rc && legacy_key && !JS_IsUndefined(p[1])) {
        rc = tm_bool(ctx, p[1], fn, "legacy", &b);
        if (!rc && b)
            *flags |= CG_VT_LEGACY;
    }
    vals_free(ctx, p, legacy_key ? 2 : 1);
    return rc ? -1 : 0;
}

static void grid_dispose(void* native)
{
    cg_grid_free((cg_grid_t*)native);
}

static void screen_dispose(void* native)
{
    tm_screen_t* t = (tm_screen_t*)native;
    cg_screen_free(t->s);
    dyn_nat_free(t->buf);
    dyn_nat_free(t);
}

static void model_dispose(void* native)
{
    cg_vt_free((cg_vt_t*)native);
}

static cg_grid_t* grid_of(JSContext* ctx, JSValueConst v)
{
    return (cg_grid_t*)dyn_res_native(ctx, v, tm_grid_class_id);
}

static JSValue grid_wrap(JSContext* ctx, JSValueConst new_target, cg_grid_t* g)
{
    JSValue o = dyn_res_wrap(ctx, new_target, tm_grid_class_id, g, grid_dispose);
    return o;
}

static JSValue grid_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    cg_cfg_t cfg;
    unsigned fl;
    cg_grid_t* g = NULL;
    int w, h, r;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid: width and height are required");
    if (tm_int(ctx, argv[0], "grid.Grid", "width", 0, CG_SIDE_MAX, &w) || tm_int(ctx, argv[1], "grid.Grid", "height", 0, CG_SIDE_MAX, &h) || cfg_arg(ctx, argc, argv, 2, "grid.Grid", 0, &cfg, &fl))
        return JS_EXCEPTION;
    r = cg_grid_new(&g, &cfg, w, h);
    if (r)
        return grid_err(ctx, "grid.Grid", r);
    return grid_wrap(ctx, new_target, g);
}

static JSValue color_val(JSContext* ctx, ansi_color_t c)
{
    char b[8];
    static const char hx[] = "0123456789abcdef";
    if (c.kind == 1)
        return JS_NewInt32(ctx, c.a);
    b[0] = '#';
    b[1] = hx[c.a >> 4];
    b[2] = hx[c.a & 15];
    b[3] = hx[c.b >> 4];
    b[4] = hx[c.b & 15];
    b[5] = hx[c.c >> 4];
    b[6] = hx[c.c & 15];
    return JS_NewStringLen(ctx, b, 7);
}

static int def_prop(JSContext* ctx, JSValueConst o, const char* k, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, k, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue style_obj(JSContext* ctx, const ansi_style_t* st)
{
    static const char* const names[] = { "bold", "dim", "italic", "blink", "inverse", "hidden", "strikethrough", "overline" };
    static const char* const ul[] = { "none", "single", "double", "curly", "dotted", "dashed", "single", "single" };
    JSValue o = JS_NewObject(ctx);
    unsigned k;
    int r = 0;
    if (JS_IsException(o))
        return o;
    if (st->fg.kind)
        r |= def_prop(ctx, o, "fg", color_val(ctx, st->fg));
    if (st->bg.kind)
        r |= def_prop(ctx, o, "bg", color_val(ctx, st->bg));
    if (st->ul.kind)
        r |= def_prop(ctx, o, "underlineColor", color_val(ctx, st->ul));
    for (k = 0; k < 8; k++)
        if (st->attrs & (1u << k))
            r |= def_prop(ctx, o, names[k], JS_TRUE);
    if ((st->attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT)
        r |= def_prop(ctx, o, "underline", JS_NewString(ctx, ul[(st->attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT]));
    if (r) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue grid_put(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "clip", "link" };
    const char* s = NULL;
    size_t n = 0;
    int x, y, next = 0, rc = -1, hasclip = 0;
    cg_rect_t clip;
    ansi_style_t st;
    tm_link_t lk;
    JSValue o[2];
    unsigned lid = 0;
    cg_grid_t* g;
    JSValue ret = JS_EXCEPTION;
    memset(&lk, 0, sizeof lk);
    o[0] = o[1] = JS_UNDEFINED;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.put: x, y and text are required");
    if (tm_int(ctx, argv[0], "grid.Grid.put", "x", -CG_POS_MAX, CG_POS_MAX, &x) || tm_int(ctx, argv[1], "grid.Grid.put", "y", -CG_POS_MAX, CG_POS_MAX, &y) || tm_text(ctx, argv[2], "grid.Grid.put", "text", &s, &n))
        return JS_EXCEPTION;
    if (tm_grid_style_arg(ctx, argc > 3 ? argv[3] : JS_UNDEFINED, "grid.Grid.put", &st) || bag_vals(ctx, argc, argv, 4, keys, 2, "grid.Grid.put", o))
        goto done;
    if (!JS_IsUndefined(o[0])) {
        if (rect_arg(ctx, o[0], "grid.Grid.put", &clip))
            goto done;
        hasclip = 1;
    }
    if (link_arg(ctx, o[1], "grid.Grid.put", &lk))
        goto done;
    g = grid_of(ctx, this_val);
    if (!g)
        goto done;
    rc = link_intern(g, &lk, &lid);
    if (!rc)
        rc = cg_put(g, x, y, (const uint8_t*)s, n, &st, lid, hasclip ? &clip : NULL, &next);
    if (rc)
        grid_err(ctx, "grid.Grid.put", rc);
    else
        ret = JS_NewInt32(ctx, next);
done:
    vals_free(ctx, o, 2);
    link_free(ctx, &lk);
    JS_FreeCString(ctx, s);
    return ret;
}

static JSValue grid_fill(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s = NULL;
    size_t n = 0;
    cg_rect_t r;
    ansi_style_t st;
    tm_link_t lk;
    unsigned lid = 0;
    cg_grid_t* g;
    int rc;
    JSValue ret = JS_EXCEPTION;
    memset(&lk, 0, sizeof lk);
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.fill: a rectangle is required");
    if (rect_arg(ctx, argv[0], "grid.Grid.fill", &r))
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && tm_text(ctx, argv[1], "grid.Grid.fill", "text", &s, &n))
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && n == 0) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.fill: text has no printable cluster");
    }
    if (tm_grid_style_arg(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, "grid.Grid.fill", &st) || link_arg(ctx, argc > 3 ? argv[3] : JS_UNDEFINED, "grid.Grid.fill", &lk))
        goto done;
    g = grid_of(ctx, this_val);
    if (!g)
        goto done;
    rc = link_intern(g, &lk, &lid);
    if (!rc)
        rc = cg_fill(g, r, (const uint8_t*)s, n, &st, lid);
    if (rc)
        grid_err(ctx, "grid.Grid.fill", rc);
    else
        ret = JS_UNDEFINED;
done:
    link_free(ctx, &lk);
    JS_FreeCString(ctx, s);
    return ret;
}

static JSValue grid_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ansi_style_t st;
    cg_grid_t* g;
    int rc;
    if (tm_grid_style_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "grid.Grid.clear", &st))
        return JS_EXCEPTION;
    g = grid_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    rc = cg_clear(g, &st);
    return rc ? grid_err(ctx, "grid.Grid.clear", rc) : JS_UNDEFINED;
}

static JSValue grid_resize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int w, h, rc;
    cg_grid_t* g;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.resize: width and height are required");
    if (tm_int(ctx, argv[0], "grid.Grid.resize", "width", 0, CG_SIDE_MAX, &w) || tm_int(ctx, argv[1], "grid.Grid.resize", "height", 0, CG_SIDE_MAX, &h))
        return JS_EXCEPTION;
    g = grid_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    rc = cg_grid_resize(g, w, h);
    return rc ? grid_err(ctx, "grid.Grid.resize", rc) : JS_UNDEFINED;
}

static JSValue grid_cell(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int x, y, rc;
    cg_grid_t* g;
    cg_view_t v;
    JSValue o, st, link = JS_NULL;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.cell: x and y are required");
    if (tm_int(ctx, argv[0], "grid.Grid.cell", "x", -CG_POS_MAX, CG_POS_MAX, &x) || tm_int(ctx, argv[1], "grid.Grid.cell", "y", -CG_POS_MAX, CG_POS_MAX, &y))
        return JS_EXCEPTION;
    g = grid_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    rc = cg_get(g, x, y, &v);
    if (rc)
        return JS_ThrowRangeError(ctx, "dyna:term grid.Grid.cell: (%d, %d) is outside the %dx%d grid", x, y, cg_width(g), cg_height(g));
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    st = style_obj(ctx, &v.style);
    if (JS_IsException(st)) {
        JS_FreeValue(ctx, o);
        return st;
    }
    if (v.link) {
        const char *uri, *id;
        size_t un, idn;
        if (cg_link_get(g, v.link, &uri, &un, &id, &idn) == 0) {
            link = JS_NewObject(ctx);
            if (JS_IsException(link) || def_prop(ctx, link, "uri", JS_NewStringLen(ctx, uri, un)) || (idn && def_prop(ctx, link, "id", JS_NewStringLen(ctx, id, idn)))) {
                JS_FreeValue(ctx, link);
                JS_FreeValue(ctx, st);
                JS_FreeValue(ctx, o);
                return JS_EXCEPTION;
            }
        }
    }
    if (def_prop(ctx, o, "text", dyn_utf8_lossy_string(ctx, v.text, v.len)) || def_prop(ctx, o, "width", JS_NewInt32(ctx, v.width))) {
        JS_FreeValue(ctx, st);
        JS_FreeValue(ctx, link);
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    if (def_prop(ctx, o, "style", st)) {
        JS_FreeValue(ctx, link);
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    if (def_prop(ctx, o, "link", link)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue grid_row_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int y;
    cg_grid_t* g;
    ptrdiff_t n;
    char* buf;
    JSValue r;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.rowText: y is required");
    if (tm_int(ctx, argv[0], "grid.Grid.rowText", "y", -CG_POS_MAX, CG_POS_MAX, &y))
        return JS_EXCEPTION;
    g = grid_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    n = cg_row_text(g, y, NULL, 0);
    if (n < 0)
        return JS_ThrowRangeError(ctx, "dyna:term grid.Grid.rowText: row %d is outside the grid", y);
    buf = (char*)dyn_nat_malloc((size_t)n + 1);
    if (!buf)
        return JS_ThrowOutOfMemory(ctx);
    (void)cg_row_text(g, y, buf, (size_t)n + 1);
    r = dyn_utf8_lossy_string(ctx, (const uint8_t*)buf, (size_t)n);
    dyn_nat_free(buf);
    return r;
}

static JSValue grid_copy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_grid_t *g, *c = NULL;
    int rc;
    (void)argc;
    (void)argv;
    g = grid_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    rc = cg_grid_copy(&c, g);
    if (rc)
        return grid_err(ctx, "grid.Grid.copy", rc);
    return grid_wrap(ctx, JS_UNDEFINED, c);
}

static JSValue grid_equals(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ansi_profile_t pr;
    cg_grid_t *a, *b;
    int hasp = argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]);
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.equals: another grid is required");
    if (hasp && tm_profile_arg(ctx, argv[1], "grid.Grid.equals", &pr))
        return JS_EXCEPTION;
    a = grid_of(ctx, this_val);
    if (!a)
        return JS_EXCEPTION;
    b = grid_of(ctx, argv[0]);
    if (!b)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, cg_equal(a, b, hasp ? &pr : NULL) != 0);
}

typedef struct {
    JSValue grid;
    int x, y, z, opaque, hassrc;
    cg_rect_t src;
} tm_layer_t;

static JSValue grid_composite(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "grid", "x", "y", "z", "src", "opaque" };
    tm_layer_t* L = NULL;
    cg_layer_t* cl = NULL;
    JSValue len, ret = JS_EXCEPTION;
    uint32_t n = 0, i, built = 0;
    int isarr, nn, rc = 0;
    cg_grid_t* dst;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.composite: an array of layers is required");
    isarr = JS_IsArray(ctx, argv[0]);
    if (isarr < 0)
        return JS_EXCEPTION;
    if (!isarr)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Grid.composite: layers must be an array");
    if (tm_prop(ctx, argv[0], "length", &len))
        return JS_EXCEPTION;
    rc = tm_int(ctx, len, "grid.Grid.composite", "layer count", 0, 4096, &nn);
    JS_FreeValue(ctx, len);
    if (rc)
        return JS_EXCEPTION;
    n = (uint32_t)nn;
    L = (tm_layer_t*)dyn_nat_calloc(n ? n : 1, sizeof *L);
    cl = (cg_layer_t*)dyn_nat_calloc(n ? n : 1, sizeof *cl);
    if (!L || !cl) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    for (i = 0; i < n; i++)
        L[i].grid = JS_UNDEFINED;
    for (i = 0; i < n && !rc; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, argv[0], i), p[6];
        int k;
        if (JS_IsException(e)) {
            rc = -1;
            break;
        }
        built = i + 1;
        if (!JS_IsObject(e) || JS_IsFunction(ctx, e)) {
            JS_FreeValue(ctx, e);
            JS_ThrowTypeError(ctx, "dyna:term grid.Grid.composite: a layer is { grid, x, y, z?, src?, opaque? }");
            rc = -1;
            break;
        }
        if (dyn_opts_strict(ctx, e, keys, 6)) {
            JS_FreeValue(ctx, e);
            rc = -1;
            break;
        }
        for (k = 0; k < 6; k++)
            if (tm_prop(ctx, e, keys[k], &p[k])) {
                while (k--)
                    JS_FreeValue(ctx, p[k]);
                rc = -1;
                break;
            }
        JS_FreeValue(ctx, e);
        if (rc)
            break;
        L[i].grid = JS_DupValue(ctx, p[0]);
        rc = tm_int(ctx, p[1], "grid.Grid.composite", "layer x", -CG_POS_MAX, CG_POS_MAX, &L[i].x) || tm_int(ctx, p[2], "grid.Grid.composite", "layer y", -CG_POS_MAX, CG_POS_MAX, &L[i].y);
        if (!rc && !JS_IsUndefined(p[3]))
            rc = tm_int(ctx, p[3], "grid.Grid.composite", "layer z", -CG_POS_MAX, CG_POS_MAX, &L[i].z);
        if (!rc && !JS_IsUndefined(p[4])) {
            rc = rect_arg(ctx, p[4], "grid.Grid.composite", &L[i].src);
            L[i].hassrc = !rc;
        }
        if (!rc && !JS_IsUndefined(p[5]))
            rc = tm_bool(ctx, p[5], "grid.Grid.composite", "opaque", &L[i].opaque);
        vals_free(ctx, p, 6);
    }
    if (rc)
        goto done;
    dst = grid_of(ctx, this_val);
    if (!dst)
        goto done;
    for (i = 0; i < n; i++) {
        cg_grid_t* lg = grid_of(ctx, L[i].grid);
        if (!lg)
            goto done;
        if (lg == dst) {
            JS_ThrowTypeError(ctx, "dyna:term grid.Grid.composite: a layer cannot be the destination grid");
            goto done;
        }
        cl[i].grid = lg;
        cl[i].x = L[i].x;
        cl[i].y = L[i].y;
        cl[i].z = L[i].z;
        cl[i].opaque = L[i].opaque;
        if (L[i].hassrc)
            cl[i].src = L[i].src;
    }
    rc = cg_composite(dst, cl, n);
    if (rc)
        grid_err(ctx, "grid.Grid.composite", rc);
    else
        ret = JS_UNDEFINED;
done:
    for (i = 0; L && i < built; i++)
        JS_FreeValue(ctx, L[i].grid);
    dyn_nat_free(L);
    dyn_nat_free(cl);
    return ret;
}

static JSValue grid_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    cg_grid_t* g = grid_of(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, magic ? cg_height(g) : cg_width(g));
}

static const JSCFunctionListEntry tm_grid_proto[] = {
    JS_CFUNC_DEF("put", 3, grid_put),
    JS_CFUNC_DEF("fill", 1, grid_fill),
    JS_CFUNC_DEF("clear", 0, grid_clear),
    JS_CFUNC_DEF("resize", 2, grid_resize),
    JS_CFUNC_DEF("cell", 2, grid_cell),
    JS_CFUNC_DEF("rowText", 1, grid_row_text),
    JS_CFUNC_DEF("copy", 0, grid_copy),
    JS_CFUNC_DEF("equals", 1, grid_equals),
    JS_CFUNC_DEF("composite", 1, grid_composite),
    JS_CGETSET_MAGIC_DEF("width", grid_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("height", grid_get, NULL, 1),
};

static int render_opts(JSContext* ctx, int argc, JSValueConst* argv, int idx, cg_render_opts_t* o, int* cur_explicit)
{
    static const char* const keys[] = { "sync", "graphemes", "repeat", "erase", "keepPen", "c0", "profile", "cursor" };
    static const unsigned bits[] = { CG_R_SYNC, CG_R_GRAPHEMES, CG_R_REPEAT, CG_R_ERASE, CG_R_KEEP_PEN, CG_R_CTRL };
    JSValue p[8];
    int k, rc = 0, b;
    memset(o, 0, sizeof *o);
    o->flags = CG_R_REPEAT | CG_R_ERASE;
    o->profile.depth = ANSI_DEPTH_TRUE;
    o->profile.caps = ANSI_CAP_MODERN;
    o->cursor = CG_CUR_KEEP;
    if (cur_explicit)
        *cur_explicit = 0;
    if (bag_vals(ctx, argc, argv, idx, keys, 8, "grid.Screen.render", p))
        return -1;
    for (k = 0; k < 6 && !rc; k++)
        if (!JS_IsUndefined(p[k])) {
            rc = tm_bool(ctx, p[k], "grid.Screen.render", keys[k], &b);
            if (!rc)
                o->flags = b ? (o->flags | bits[k]) : (o->flags & ~bits[k]);
        }
    if (!rc && !JS_IsUndefined(p[6]))
        rc = tm_profile_arg(ctx, p[6], "grid.Screen.render", &o->profile);
    if (!rc && !JS_IsUndefined(p[7])) {
        if (cur_explicit)
            *cur_explicit = 1;
        if (JS_IsString(p[7])) {
            const char* s;
            size_t n;
            rc = tm_text(ctx, p[7], "grid.Screen.render", "cursor", &s, &n);
            if (!rc) {
                if (n == 4 && !memcmp(s, "hide", 4))
                    o->cursor = CG_CUR_HIDE;
                else if (n == 4 && !memcmp(s, "keep", 4))
                    o->cursor = CG_CUR_KEEP;
                else {
                    JS_ThrowTypeError(ctx, "dyna:term grid.Screen.render: cursor is \"keep\", \"hide\" or { x, y }");
                    rc = -1;
                }
                JS_FreeCString(ctx, s);
            }
        } else if (JS_IsObject(p[7]) && !JS_IsFunction(ctx, p[7])) {
            static const char* const ck[] = { "x", "y" };
            JSValue q[2];
            if (dyn_opts_strict(ctx, p[7], ck, 2))
                rc = -1;
            else if (tm_prop(ctx, p[7], "x", &q[0]))
                rc = -1;
            else if (tm_prop(ctx, p[7], "y", &q[1])) {
                JS_FreeValue(ctx, q[0]);
                rc = -1;
            } else {
                rc = tm_int(ctx, q[0], "grid.Screen.render", "cursor x", 0, CG_POS_MAX, &o->cx) || tm_int(ctx, q[1], "grid.Screen.render", "cursor y", 0, CG_POS_MAX, &o->cy);
                vals_free(ctx, q, 2);
                o->cursor = CG_CUR_SHOW;
            }
        } else {
            JS_ThrowTypeError(ctx, "dyna:term grid.Screen.render: cursor is \"keep\", \"hide\" or { x, y }");
            rc = -1;
        }
    }
    vals_free(ctx, p, 8);
    return rc ? -1 : 0;
}

static tm_screen_t* screen_of(JSContext* ctx, JSValueConst v)
{
    return (tm_screen_t*)dyn_res_native(ctx, v, tm_screen_class_id);
}

static JSValue screen_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    cg_cfg_t cfg;
    unsigned fl;
    tm_screen_t* t;
    int w, h, r;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Screen: width and height are required");
    if (tm_int(ctx, argv[0], "grid.Screen", "width", 0, CG_SIDE_MAX, &w) || tm_int(ctx, argv[1], "grid.Screen", "height", 0, CG_SIDE_MAX, &h) || cfg_arg(ctx, argc, argv, 2, "grid.Screen", 0, &cfg, &fl))
        return JS_EXCEPTION;
    t = (tm_screen_t*)dyn_nat_calloc(1, sizeof *t);
    if (!t)
        return JS_ThrowOutOfMemory(ctx);
    r = cg_screen_new(&t->s, &cfg, w, h);
    if (r) {
        dyn_nat_free(t);
        return grid_err(ctx, "grid.Screen", r);
    }
    return dyn_res_wrap(ctx, new_target, tm_screen_class_id, t, screen_dispose);
}

static cg_grid_t* grid_or_surface(JSContext* ctx, JSValueConst v, int* has_cur, int* cx, int* cy)
{
    *has_cur = 0;
    *cx = 0;
    *cy = 0;
    if (tm_surface_is(v))
        return tm_surface_grid(ctx, v, has_cur, cx, cy);
    return grid_of(ctx, v);
}

static JSValue screen_render(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_render_opts_t o;
    tm_screen_t* t;
    cg_grid_t* g;
    ptrdiff_t n;
    int cur_exp = 0, has_cur = 0, cx = 0, cy = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Screen.render: a grid or surface is required");
    if (render_opts(ctx, argc, argv, 1, &o, &cur_exp))
        return JS_EXCEPTION;
    t = screen_of(ctx, this_val);
    if (!t)
        return JS_EXCEPTION;
    g = grid_or_surface(ctx, argv[0], &has_cur, &cx, &cy);
    if (!g)
        return JS_EXCEPTION;
    if (!cur_exp && has_cur) {
        o.cursor = CG_CUR_SHOW;
        o.cx = cx;
        o.cy = cy;
    }
    if (cg_width(g) != cg_width(cg_screen_front(t->s)) || cg_height(g) != cg_height(cg_screen_front(t->s)))
        return JS_ThrowRangeError(ctx, "dyna:term grid.Screen.render: the grid is %dx%d but the screen is %dx%d", cg_width(g), cg_height(g), cg_width(cg_screen_front(t->s)), cg_height(cg_screen_front(t->s)));
    n = cg_render(t->s, g, &o, t->buf, t->cap);
    if (n > 0 && (size_t)n > t->cap) {
        char* nb = (char*)dyn_nat_realloc(t->buf, (size_t)n);
        if (!nb)
            return JS_ThrowOutOfMemory(ctx);
        t->buf = nb;
        t->cap = (size_t)n;
        n = cg_render(t->s, g, &o, t->buf, t->cap);
    }
    if (n < 0)
        return grid_err(ctx, "grid.Screen.render", (int)n);
    {
        JSValue r = dyn_utf8_lossy_string(ctx, (const uint8_t*)t->buf, (size_t)n);
        if (t->cap > ((size_t)4 << 20)) {
            dyn_nat_free(t->buf);
            t->buf = NULL;
            t->cap = 0;
        }
        return r;
    }
}

static JSValue screen_resize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int w, h, rc;
    tm_screen_t* t;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Screen.resize: width and height are required");
    if (tm_int(ctx, argv[0], "grid.Screen.resize", "width", 0, CG_SIDE_MAX, &w) || tm_int(ctx, argv[1], "grid.Screen.resize", "height", 0, CG_SIDE_MAX, &h))
        return JS_EXCEPTION;
    t = screen_of(ctx, this_val);
    if (!t)
        return JS_EXCEPTION;
    rc = cg_screen_resize(t->s, w, h);
    return rc ? grid_err(ctx, "grid.Screen.resize", rc) : JS_UNDEFINED;
}

static JSValue screen_invalidate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_screen_t* t = screen_of(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!t)
        return JS_EXCEPTION;
    cg_screen_invalidate(t->s);
    return JS_UNDEFINED;
}

static JSValue screen_front(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_screen_t* t = screen_of(ctx, this_val);
    cg_grid_t* c = NULL;
    int rc;
    (void)argc;
    (void)argv;
    if (!t)
        return JS_EXCEPTION;
    rc = cg_grid_copy(&c, cg_screen_front(t->s));
    if (rc)
        return grid_err(ctx, "grid.Screen.front", rc);
    return grid_wrap(ctx, JS_UNDEFINED, c);
}

static JSValue screen_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    tm_screen_t* t = screen_of(ctx, this_val);
    if (!t)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, magic ? cg_height(cg_screen_front(t->s)) : cg_width(cg_screen_front(t->s)));
}

static JSValue screen_render_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_render_opts_t o;
    cg_grid_t* g;
    tm_screen_t* t;
    int cur_exp = 0, has_cur = 0, cx = 0, cy = 0;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term grid.Screen.renderInto: surface/grid and out Uint8Array are required");
    if (render_opts(ctx, argc, argv, 2, &o, &cur_exp))
        return JS_EXCEPTION;
    g = grid_or_surface(ctx, argv[0], &has_cur, &cx, &cy);
    if (!g)
        return JS_EXCEPTION;
    t = screen_of(ctx, this_val);
    if (!t)
        return JS_EXCEPTION;
    if (!cur_exp && has_cur) {
        o.cursor = CG_CUR_SHOW;
        o.cx = cx;
        o.cy = cy;
    }
    if (cg_width(g) != cg_width(cg_screen_front(t->s)) || cg_height(g) != cg_height(cg_screen_front(t->s)))
        return JS_ThrowRangeError(ctx, "dyna:term grid.Screen.renderInto: the grid is %dx%d but the screen is %dx%d", cg_width(g), cg_height(g), cg_width(cg_screen_front(t->s)), cg_height(cg_screen_front(t->s)));
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vtype = -1;
    if (JS_GetBufferKind(argv[1]) != JS_BUFFER_KIND_VIEW || JS_GetViewInfo(ctx, argv[1], &ab, &doff, &dlen, &vtype) < 0 || vtype != JS_TYPED_ARRAY_UINT8) {
        JS_FreeValue(ctx, ab);
        return JS_ThrowTypeError(ctx, "dyna:term Screen.renderInto: out must be a Uint8Array");
    }
    size_t boff = (size_t)doff, blen = (size_t)dlen, alen = 0u;
    uint8_t* raw = JS_GetArrayBuffer(ctx, &alen, ab);
    if (!raw || JS_IsArrayBufferDetached(ab) || boff + blen > alen) {
        JS_FreeValue(ctx, ab);
        return JS_ThrowTypeError(ctx, "dyna:term Screen.renderInto: out must be a non-detached Uint8Array");
    }
    ptrdiff_t n = cg_render(t->s, g, &o, (char*)(raw + boff), blen);
    JS_FreeValue(ctx, ab);
    if (n < 0)
        return grid_err(ctx, "grid.Screen.renderInto", (int)n);
    return JS_NewInt64(ctx, (int64_t)n);
}

static JSValue screen_present(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_render_opts_t o;
    tm_screen_t* t;
    cg_grid_t* g;
    ptrdiff_t n;
    int cur_exp = 0, has_cur = 0, cx = 0, cy = 0;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Screen.present: surface/grid and tty are required");
    if (render_opts(ctx, argc, argv, 2, &o, &cur_exp))
        return JS_EXCEPTION;
    t = screen_of(ctx, this_val);
    if (!t)
        return JS_EXCEPTION;
    g = grid_or_surface(ctx, argv[0], &has_cur, &cx, &cy);
    if (!g)
        return JS_EXCEPTION;
    if (!cur_exp && has_cur) {
        o.cursor = CG_CUR_SHOW;
        o.cx = cx;
        o.cy = cy;
    }
    if (cg_width(g) != cg_width(cg_screen_front(t->s)) || cg_height(g) != cg_height(cg_screen_front(t->s)))
        return JS_ThrowRangeError(ctx, "dyna:term Screen.present: the grid is %dx%d but the screen is %dx%d", cg_width(g), cg_height(g), cg_width(cg_screen_front(t->s)), cg_height(cg_screen_front(t->s)));
    n = cg_render(t->s, g, &o, t->buf, t->cap);
    if (n > 0 && (size_t)n > t->cap) {
        char* nb = (char*)dyn_nat_realloc(t->buf, (size_t)n);
        if (!nb)
            return JS_ThrowOutOfMemory(ctx);
        t->buf = nb;
        t->cap = (size_t)n;
        n = cg_render(t->s, g, &o, t->buf, t->cap);
    }
    if (n < 0)
        return grid_err(ctx, "Screen.present", (int)n);
    if (n == 0)
        return JS_NULL;
    {
        JSValue p = tm_tty_write_bytes(ctx, argv[1], (const uint8_t*)t->buf, (size_t)n);
        if (t->cap > ((size_t)4 << 20)) {
            dyn_nat_free(t->buf);
            t->buf = NULL;
            t->cap = 0;
        }
        return p;
    }
}

static const JSCFunctionListEntry tm_screen_proto[] = {
    JS_CFUNC_DEF("render", 1, screen_render),
    JS_CFUNC_DEF("renderInto", 2, screen_render_into),
    JS_CFUNC_DEF("present", 2, screen_present),
    JS_CFUNC_DEF("resize", 2, screen_resize),
    JS_CFUNC_DEF("invalidate", 0, screen_invalidate),
    JS_CFUNC_DEF("front", 0, screen_front),
    JS_CGETSET_MAGIC_DEF("width", screen_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("height", screen_get, NULL, 1),
};

static cg_vt_t* model_of(JSContext* ctx, JSValueConst v)
{
    return (cg_vt_t*)dyn_res_native(ctx, v, tm_model_class_id);
}

static JSValue model_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    cg_cfg_t cfg;
    unsigned fl;
    cg_vt_t* v = NULL;
    int w, h, r;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term grid.VtModel: width and height are required");
    if (tm_int(ctx, argv[0], "grid.VtModel", "width", 0, CG_SIDE_MAX, &w) || tm_int(ctx, argv[1], "grid.VtModel", "height", 0, CG_SIDE_MAX, &h) || cfg_arg(ctx, argc, argv, 2, "grid.VtModel", 1, &cfg, &fl))
        return JS_EXCEPTION;
    r = cg_vt_new(&v, &cfg, w, h, fl);
    if (r)
        return grid_err(ctx, "grid.VtModel", r);
    return dyn_res_wrap(ctx, new_target, tm_model_class_id, v, model_dispose);
}

static int model_poll(void* ud)
{
    return JS_CheckInterrupt((JSContext*)ud) != 0;
}

static JSValue model_feed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_view_t w;
    cg_vt_t* v;
    int rc;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term grid.VtModel.feed: data is required");
    if (tm_view(ctx, argv[0], "grid.VtModel.feed", TM_FEED_MAX, &w))
        return JS_EXCEPTION;
    v = model_of(ctx, this_val);
    if (!v) {
        tm_view_end(ctx, &w);
        return JS_EXCEPTION;
    }
    cg_vt_set_poll(v, model_poll, ctx);
    rc = cg_vt_feed(v, w.p, w.n);
    cg_vt_set_poll(v, NULL, NULL);
    tm_view_end(ctx, &w);
    if (rc == CG_E_INTR)
        return JS_EXCEPTION;
    return rc ? grid_err(ctx, "grid.VtModel.feed", rc) : JS_UNDEFINED;
}

static JSValue model_grid(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_vt_t* v = model_of(ctx, this_val);
    cg_grid_t* c = NULL;
    int rc;
    (void)argc;
    (void)argv;
    if (!v)
        return JS_EXCEPTION;
    rc = cg_grid_copy(&c, cg_vt_grid(v));
    if (rc)
        return grid_err(ctx, "grid.VtModel.grid", rc);
    return grid_wrap(ctx, JS_UNDEFINED, c);
}

static JSValue model_cursor(JSContext* ctx, JSValueConst this_val)
{
    cg_vt_t* v = model_of(ctx, this_val);
    int x, y, vis;
    JSValue o;
    if (!v)
        return JS_EXCEPTION;
    cg_vt_cursor(v, &x, &y, &vis);
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (def_prop(ctx, o, "x", JS_NewInt32(ctx, x)) || def_prop(ctx, o, "y", JS_NewInt32(ctx, y)) || def_prop(ctx, o, "visible", JS_NewBool(ctx, vis != 0))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static const JSCFunctionListEntry tm_model_proto[] = {
    JS_CFUNC_DEF("feed", 1, model_feed),
    JS_CFUNC_DEF("grid", 0, model_grid),
    JS_CGETSET_DEF("cursor", model_cursor, NULL),
};

static int class_register(JSContext* ctx, JSValueConst target, JSClassID* id, const JSClassDef* def, const JSCFunctionListEntry* funcs, int nfuncs, JSCFunction* ctor_fn, const char* name, int nargs)
{
    return dyn_register_target_class(ctx, target, id, def, funcs, nfuncs, ctor_fn, nargs, name, 1);
}

static const JSClassDef tm_grid_class = { "Grid", .finalizer = dyn_res_finalizer };
static const JSClassDef tm_screen_class = { "Screen", .finalizer = dyn_res_finalizer };
static const JSClassDef tm_model_class = { "VtModel", .finalizer = dyn_res_finalizer };

static const JSCFunctionListEntry tm_grid_consts[] = {
    JS_PROP_INT32_DEF("maxSide", CG_SIDE_MAX, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("maxCells", (int32_t)CG_CELLS_MAX, JS_PROP_ENUMERABLE),
};

int tm_grid_register(JSContext* ctx, JSValueConst target)
{
    if (JS_SetPropertyFunctionList(ctx, target, tm_grid_consts, (int)countof(tm_grid_consts)) < 0)
        return -1;
    if (class_register(ctx, target, &tm_grid_class_id, &tm_grid_class, tm_grid_proto, (int)countof(tm_grid_proto), grid_ctor, "Grid", 2) < 0)
        return -1;
    if (class_register(ctx, target, &tm_screen_class_id, &tm_screen_class, tm_screen_proto, (int)countof(tm_screen_proto), screen_ctor, "Screen", 2) < 0)
        return -1;
    if (dyn_register_target_class(ctx, target, &tm_style_class_id, &tm_style_class, tm_style_proto, (int)countof(tm_style_proto), style_ctor, 0, "Style", 0) < 0)
        return -1;
    return class_register(ctx, target, &tm_model_class_id, &tm_model_class, tm_model_proto, (int)countof(tm_model_proto), model_ctor, "VtModel", 2);
}

int tm_grid_exports(JSContext* ctx, JSModuleDef* m)
{
    if (JS_AddModuleExport(ctx, m, "grid") < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "layout") < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "Style") < 0)
        return -1;
    return JS_AddModuleExport(ctx, m, "Screen");
}

int tm_grid_init(JSContext* ctx, JSModuleDef* m)
{
    JSValue grid = JS_NewObject(ctx), lay = JS_NewObject(ctx);
    JSValue style_ctor_v = JS_UNDEFINED, screen_ctor_v = JS_UNDEFINED;
    if (JS_IsException(grid) || JS_IsException(lay) || tm_grid_register(ctx, grid) < 0 || tm_layout_register(ctx, lay) < 0)
        goto fail;
    style_ctor_v = JS_GetPropertyStr(ctx, grid, "Style");
    screen_ctor_v = JS_GetPropertyStr(ctx, grid, "Screen");
    if (JS_IsException(style_ctor_v) || JS_IsException(screen_ctor_v))
        goto fail;
    if (JS_SetModuleExport(ctx, m, "grid", grid) < 0) {
        grid = JS_UNDEFINED;
        goto fail;
    }
    grid = JS_UNDEFINED;
    if (JS_SetModuleExport(ctx, m, "layout", lay) < 0) {
        lay = JS_UNDEFINED;
        goto fail;
    }
    lay = JS_UNDEFINED;
    if (JS_SetModuleExport(ctx, m, "Style", style_ctor_v) < 0) {
        style_ctor_v = JS_UNDEFINED;
        goto fail;
    }
    style_ctor_v = JS_UNDEFINED;
    if (JS_SetModuleExport(ctx, m, "Screen", screen_ctor_v) < 0) {
        screen_ctor_v = JS_UNDEFINED;
        goto fail;
    }
    return 0;
fail:
    JS_FreeValue(ctx, style_ctor_v);
    JS_FreeValue(ctx, screen_ctor_v);
    JS_FreeValue(ctx, grid);
    JS_FreeValue(ctx, lay);
    return -1;
}

#endif
