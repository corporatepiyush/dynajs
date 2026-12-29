#include "ui-internal.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_UI)

#define UIB_MAX_SERIES 16
#define UIB_MAX_CHART_PTS 1000000
#define UIB_MAX_CANVAS_PTS 4096

JSClassID uib_surface_cid;

typedef struct {
    uib* u;
    float w, h;
} uib_surface;

static void uib_surface_finalizer(JSRuntime* rt, JSValue val)
{
    uib_surface* sf = JS_GetOpaque(val, uib_surface_cid);
    (void)rt;
    dyn_nat_free(sf);
}

static uib_surface* uib_surface_get(JSContext* ctx, JSValueConst this_val)
{
    uib_surface* sf = JS_GetOpaque2(ctx, this_val, uib_surface_cid);
    if (!sf)
        return NULL;
    if (!sf->u || !sf->u->busy) {
        JS_ThrowTypeError(ctx, "dyna:ui: DrawSurface is only valid inside the canvas() callback");
        return NULL;
    }
    return sf;
}

static JSValue uib_surface_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    uib_surface* sf = uib_surface_get(ctx, this_val);
    if (!sf)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, magic == 0 ? (double)sf->w : (double)sf->h);
}

static JSValue uib_surface_rect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    uib_surface* sf = uib_surface_get(ctx, this_val);
    double x, y, w, h, lw = 1, rad = 0;
    uint32_t col;
    if (!sf)
        return JS_EXCEPTION;
    if (argc < 5 || uib_num(ctx, argv[0], "x", -16777216, 16777216, &x) || uib_num(ctx, argv[1], "y", -16777216, 16777216, &y)
        || uib_num(ctx, argv[2], "width", 0, 16777216, &w) || uib_num(ctx, argv[3], "height", 0, 16777216, &h)
        || uib_color(ctx, argv[4], "color", &col))
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "dyna:ui: %s(x, y, width, height, color, ...)", magic ? "strokeRect" : "rect");
    if (magic == 0) {
        if (argc > 5 && !JS_IsUndefined(argv[5]) && uib_num(ctx, argv[5], "radius", 0, 16777216, &rad))
            return JS_EXCEPTION;
        dyn_ui_canvas_rect(sf->u->ui, uib_px(sf->u, x), uib_px(sf->u, y), uib_px(sf->u, w), uib_px(sf->u, h), col, uib_px(sf->u, rad));
    } else {
        if ((argc > 5 && !JS_IsUndefined(argv[5]) && uib_num(ctx, argv[5], "lineWidth", 0.1, 4096, &lw))
            || (argc > 6 && !JS_IsUndefined(argv[6]) && uib_num(ctx, argv[6], "radius", 0, 16777216, &rad)))
            return JS_EXCEPTION;
        dyn_ui_canvas_stroke_rect(sf->u->ui, uib_px(sf->u, x), uib_px(sf->u, y), uib_px(sf->u, w), uib_px(sf->u, h), col, uib_px(sf->u, lw), uib_px(sf->u, rad));
    }
    return JS_UNDEFINED;
}

static JSValue uib_surface_circle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    uib_surface* sf = uib_surface_get(ctx, this_val);
    double cx, cy, r, lw = 1;
    uint32_t col;
    if (!sf)
        return JS_EXCEPTION;
    if (argc < 4 || uib_num(ctx, argv[0], "cx", -16777216, 16777216, &cx) || uib_num(ctx, argv[1], "cy", -16777216, 16777216, &cy)
        || uib_num(ctx, argv[2], "radius", 0, 16777216, &r) || uib_color(ctx, argv[3], "color", &col))
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "dyna:ui: %s(cx, cy, radius, color%s)", magic ? "strokeCircle" : "circle", magic ? ", lineWidth?" : "");
    if (magic == 0) {
        dyn_ui_canvas_circle(sf->u->ui, uib_px(sf->u, cx), uib_px(sf->u, cy), uib_px(sf->u, r), col);
    } else {
        if (argc > 4 && !JS_IsUndefined(argv[4]) && uib_num(ctx, argv[4], "lineWidth", 0.1, 4096, &lw))
            return JS_EXCEPTION;
        dyn_ui_canvas_stroke_circle(sf->u->ui, uib_px(sf->u, cx), uib_px(sf->u, cy), uib_px(sf->u, r), col, uib_px(sf->u, lw));
    }
    return JS_UNDEFINED;
}

static JSValue uib_surface_arc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uib_surface* sf = uib_surface_get(ctx, this_val);
    double cx, cy, r, a0, a1, lw = 1.5;
    uint32_t col;
    if (!sf)
        return JS_EXCEPTION;
    if (argc < 6 || uib_num(ctx, argv[0], "cx", -16777216, 16777216, &cx) || uib_num(ctx, argv[1], "cy", -16777216, 16777216, &cy)
        || uib_num(ctx, argv[2], "radius", 0, 16777216, &r) || uib_num(ctx, argv[3], "startAngle", -1e6, 1e6, &a0)
        || uib_num(ctx, argv[4], "endAngle", -1e6, 1e6, &a1) || uib_color(ctx, argv[5], "color", &col)
        || (argc > 6 && !JS_IsUndefined(argv[6]) && uib_num(ctx, argv[6], "lineWidth", 0.1, 4096, &lw)))
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "dyna:ui: arc(cx, cy, radius, startAngle, endAngle, color, lineWidth?)");
    dyn_ui_canvas_arc(sf->u->ui, uib_px(sf->u, cx), uib_px(sf->u, cy), uib_px(sf->u, r), (float)a0, (float)a1, col, uib_px(sf->u, lw));
    return JS_UNDEFINED;
}

static JSValue uib_surface_line(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uib_surface* sf = uib_surface_get(ctx, this_val);
    double x0, y0, x1, y1, lw = 1;
    uint32_t col;
    if (!sf)
        return JS_EXCEPTION;
    if (argc < 5 || uib_num(ctx, argv[0], "x0", -16777216, 16777216, &x0) || uib_num(ctx, argv[1], "y0", -16777216, 16777216, &y0)
        || uib_num(ctx, argv[2], "x1", -16777216, 16777216, &x1) || uib_num(ctx, argv[3], "y1", -16777216, 16777216, &y1)
        || uib_color(ctx, argv[4], "color", &col)
        || (argc > 5 && !JS_IsUndefined(argv[5]) && uib_num(ctx, argv[5], "lineWidth", 0.1, 4096, &lw)))
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "dyna:ui: line(x0, y0, x1, y1, color, lineWidth?)");
    dyn_ui_canvas_line(sf->u->ui, uib_px(sf->u, x0), uib_px(sf->u, y0), uib_px(sf->u, x1), uib_px(sf->u, y1), col, uib_px(sf->u, lw));
    return JS_UNDEFINED;
}

static JSValue uib_surface_poly(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    uib_surface* sf = uib_surface_get(ctx, this_val);
    const char* who = magic ? "polygon" : "polyline";
    int min_pts = magic ? 3 : 2;
    int max_pts = magic ? 258 : UIB_MAX_CANVAS_PTS;
    int64_t n = 0, i;
    uint32_t col;
    double lw = 1;
    dyn_ui_vertex pts_s[64];
    dyn_ui_vertex* pts = pts_s;
    if (!sf)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsArray(ctx, argv[0]) || uib_length(ctx, argv[0], &n) || uib_color(ctx, argv[1], "color", &col))
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "dyna:ui: %s(points, color%s)", who, magic ? "" : ", lineWidth?");
    if (!magic && argc > 2 && !JS_IsUndefined(argv[2]) && uib_num(ctx, argv[2], "lineWidth", 0.1, 4096, &lw))
        return JS_EXCEPTION;
    if (n > max_pts)
        return JS_ThrowRangeError(ctx, "dyna:ui: %s accepts at most %d points", who, max_pts);
    if (n < min_pts)
        return JS_UNDEFINED;
    if (n > 64) {
        pts = dyn_nat_malloc((size_t)n * sizeof(*pts));
        if (!pts)
            return JS_ThrowOutOfMemory(ctx);
    }
    for (i = 0; i < n; i++) {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        JSValue pt = (JS_GetFastArray(ctx, argv[0], &fa, &fc) && (uint64_t)i < (uint64_t)fc) ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
        JSValue xv, yv;
        JSValue* pfa = NULL;
        uint32_t pfc = 0;
        double x = 0, y = 0;
        int64_t pn = 0;
        int bad;
        if (JS_IsException(pt)) {
            if (pts != pts_s)
                dyn_nat_free(pts);
            return JS_EXCEPTION;
        }
        if (JS_GetFastArray(ctx, pt, &pfa, &pfc) && pfc == 2) {
            bad = uib_num(ctx, pfa[0], "point x", -16777216, 16777216, &x)
                || uib_num(ctx, pfa[1], "point y", -16777216, 16777216, &y);
            JS_FreeValue(ctx, pt);
        } else {
            bad = !JS_IsArray(ctx, pt) || uib_length(ctx, pt, &pn) || pn != 2;
            if (bad) {
                JS_FreeValue(ctx, pt);
                if (pts != pts_s)
                    dyn_nat_free(pts);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "dyna:ui: %s points must be [x, y] pairs", who);
                return JS_EXCEPTION;
            }
            xv = JS_GetPropertyUint32(ctx, pt, 0);
            yv = JS_IsException(xv) ? JS_UNDEFINED : JS_GetPropertyUint32(ctx, pt, 1);
            JS_FreeValue(ctx, pt);
            bad = JS_IsException(xv) || JS_IsException(yv) || uib_num(ctx, xv, "point x", -16777216, 16777216, &x)
                || uib_num(ctx, yv, "point y", -16777216, 16777216, &y);
            JS_FreeValue(ctx, xv);
            JS_FreeValue(ctx, yv);
        }
        if (bad) {
            if (pts != pts_s)
                dyn_nat_free(pts);
            return JS_EXCEPTION;
        }
        if (!sf->u || !sf->u->busy) {
            if (pts != pts_s)
                dyn_nat_free(pts);
            return JS_ThrowTypeError(ctx, "dyna:ui: DrawSurface is only valid inside the canvas() callback");
        }
        pts[i].x = uib_px(sf->u, x);
        pts[i].y = uib_px(sf->u, y);
    }
    if (magic)
        dyn_ui_canvas_polygon(sf->u->ui, pts, (int)n, col);
    else
        dyn_ui_canvas_polyline(sf->u->ui, pts, (int)n, col, uib_px(sf->u, lw));
    if (pts != pts_s)
        dyn_nat_free(pts);
    return JS_UNDEFINED;
}

static JSValue uib_surface_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uib_surface* sf = uib_surface_get(ctx, this_val);
    double x, y, sz = 0;
    const char* s;
    size_t n;
    uint32_t col;
    if (!sf)
        return JS_EXCEPTION;
    if (argc < 4 || uib_num(ctx, argv[0], "x", -16777216, 16777216, &x) || uib_num(ctx, argv[1], "y", -16777216, 16777216, &y)
        || uib_color(ctx, argv[3], "color", &col)
        || (argc > 4 && !JS_IsUndefined(argv[4]) && uib_num(ctx, argv[4], "size", 4, 512, &sz))
        || uib_str(ctx, argv[2], "text", &s, &n))
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "dyna:ui: text(x, y, text, color, size?)");
    if (!sf->u || !sf->u->busy) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "dyna:ui: DrawSurface is only valid inside the canvas() callback");
    }
    dyn_ui_canvas_text(sf->u->ui, uib_px(sf->u, x), uib_px(sf->u, y), s, n, col, uib_px(sf->u, sz));
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry uib_surface_proto[] = {
    JS_CGETSET_MAGIC_DEF("width", uib_surface_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("height", uib_surface_getter, NULL, 1),
    JS_CFUNC_MAGIC_DEF("rect", 6, uib_surface_rect, 0),
    JS_CFUNC_MAGIC_DEF("strokeRect", 7, uib_surface_rect, 1),
    JS_CFUNC_MAGIC_DEF("circle", 4, uib_surface_circle, 0),
    JS_CFUNC_MAGIC_DEF("strokeCircle", 5, uib_surface_circle, 1),
    JS_CFUNC_DEF("arc", 7, uib_surface_arc),
    JS_CFUNC_DEF("line", 6, uib_surface_line),
    JS_CFUNC_MAGIC_DEF("polyline", 3, uib_surface_poly, 0),
    JS_CFUNC_MAGIC_DEF("polygon", 2, uib_surface_poly, 1),
    JS_CFUNC_DEF("text", 5, uib_surface_text),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "DrawSurface", JS_PROP_CONFIGURABLE),
};

int uib_init_surface_class(JSContext* ctx)
{
    static const JSClassDef def = { "DrawSurface", .finalizer = uib_surface_finalizer };
    JSValue proto;
    if (dyn_class_ensure(ctx, &uib_surface_cid, &def))
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    JS_SetPropertyFunctionList(ctx, proto, uib_surface_proto, countof(uib_surface_proto));
    JS_SetClassProto(ctx, uib_surface_cid, proto);
    return 0;
}

static int uib_read_f64_non_ta(JSContext* ctx, JSValueConst val, const char* who, int max_len, double** out_owned, int* out_count)
{
    int64_t count = 0, i;
    double* buf;
    *out_owned = NULL;
    *out_count = 0;
    if (!JS_IsObject(val) || uib_length(ctx, val, &count)) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:ui: %s must be an array or typed array of numbers", who);
        return -1;
    }
    if (count > max_len) {
        JS_ThrowRangeError(ctx, "dyna:ui: %s holds at most %d numbers", who, max_len);
        return -1;
    }
    if (count == 0)
        return 0;
    buf = dyn_nat_malloc((size_t)count * sizeof(double));
    if (!buf) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        if (JS_GetFastArray(ctx, val, &fa, &fc) && (int64_t)fc == count) {
            for (i = 0; i < count; i++) {
                if (uib_value(ctx, fa[i], who, &buf[i])) {
                    dyn_nat_free(buf);
                    return -1;
                }
            }
        } else {
            for (i = 0; i < count; i++) {
                JSValue e = JS_GetPropertyUint32(ctx, val, (uint32_t)i);
                int rc = JS_IsException(e) || uib_value(ctx, e, who, &buf[i]);
                JS_FreeValue(ctx, e);
                if (rc) {
                    dyn_nat_free(buf);
                    return -1;
                }
            }
        }
    }
    *out_owned = buf;
    *out_count = (int)count;
    return 0;
}

// Zero-copy Float64/Float32 TypedArray view with detached-buffer validation; never allocates on aligned f64.
// Cross-ref: used by uib_stat, uib_chart and uib_sparkline after JS property getters settle.
static int uib_read_f64_ta(JSContext* ctx, JSValueConst val, const char* who, int max_len, const double** out_ptr, double** out_owned, int* out_count)
{
    JSClassID cid = JS_GetClassID(val);
    size_t off, len, bpe, blen, cnt, i;
    JSValue ab;
    const uint8_t* base;
    *out_ptr = NULL;
    *out_owned = NULL;
    *out_count = 0;
    ab = JS_GetTypedArrayBuffer(ctx, val, &off, &len, &bpe);
    if (JS_IsException(ab))
        return -1;
    base = JS_GetArrayBuffer(ctx, &blen, ab);
    JS_FreeValue(ctx, ab);
    if (!base || off > blen || len > blen - off || bpe == 0) {
        JS_ThrowTypeError(ctx, "dyna:ui: %s: the typed array is detached or lies outside its buffer", who);
        return -1;
    }
    cnt = len / bpe;
    if (cnt > (size_t)max_len) {
        JS_ThrowRangeError(ctx, "dyna:ui: %s holds at most %d numbers", who, max_len);
        return -1;
    }
    *out_count = (int)cnt;
    if (cnt == 0)
        return 0;
    if (cid == atomic_load_explicit(&uib_f64_cid, memory_order_relaxed)) {
        if (((uintptr_t)(base + off) & (sizeof(double) - 1)) == 0) {
            *out_ptr = (const double*)(const void*)(base + off);
            return 0;
        }
        *out_owned = dyn_nat_malloc(cnt * sizeof(double));
        if (!*out_owned) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(*out_owned, base + off, cnt * sizeof(double));
        *out_ptr = *out_owned;
        return 0;
    }
    *out_owned = dyn_nat_malloc(cnt * sizeof(double));
    if (!*out_owned) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < cnt; i++) {
        float f;
        memcpy(&f, base + off + i * 4, 4);
        (*out_owned)[i] = (double)f;
    }
    *out_ptr = *out_owned;
    return 0;
}

JSValue uib_grid(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = {
        "columns", "gap", "rowGap", "colGap", "padding", "width", "height", "minWidth", "maxWidth",
        "minHeight", "maxHeight", "alignX", "alignY", "fill", "border", "borderWidth", "radius", "shadow", "id"
    };
    JSValueConst opts = argc > 1 ? argv[0] : JS_UNDEFINED;
    JSValueConst fn = argc > 1 ? argv[1] : argc > 0 ? argv[0]
                                                    : JS_UNDEFINED;
    uib* u;
    dyn_ui_layout l;
    dyn_ui_style s;
    const char* id = NULL;
    size_t idn = 0;
    double gap = -1, row_gap = -1, col_gap = -1, d;
    int cols = 2, auto_cols = 0, failed;
    double min_col_w = 0;
    JSValue v;
    memset(&l, 0, sizeof(l));
    memset(&s, 0, sizeof(s));
    l.dir = DYN_UI_ROW;
    l.w.kind = DYN_UI_GROW;
    l.w.value = 1;
    l.h.kind = DYN_UI_FIT;
    l.align_x = DYN_UI_START;
    l.align_y = DYN_UI_START;
    if (uib_fn(ctx, fn, "grid") || uib_check_opts(ctx, opts, "grid", keys, (int)countof(keys)))
        return JS_EXCEPTION;
    if (uib_get_opt(ctx, opts, "columns", &v))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(v)) {
        if (JS_IsNumber(v)) {
            int rc = uib_num(ctx, v, "grid columns", 1, 64, &d);
            JS_FreeValue(ctx, v);
            if (rc)
                return JS_EXCEPTION;
            if (d != floor(d))
                return JS_ThrowRangeError(ctx, "dyna:ui: grid columns must be an integer 1..64");
            cols = (int)d;
        } else if (JS_IsObject(v)) {
            static const char* const ckeys[] = { "minWidth" };
            int rc = uib_check_opts(ctx, v, "grid columns", ckeys, 1) || uib_opt_num(ctx, v, "minWidth", "grid columns minWidth", 8, 16384, &min_col_w);
            JS_FreeValue(ctx, v);
            if (rc)
                return JS_EXCEPTION;
            if (!(min_col_w > 0))
                return JS_ThrowTypeError(ctx, "dyna:ui: grid columns takes a number 1..64 or { minWidth: number }");
            auto_cols = 1;
        } else {
            JS_FreeValue(ctx, v);
            return JS_ThrowTypeError(ctx, "dyna:ui: grid columns takes a number 1..64 or { minWidth: number }");
        }
    }
    if (uib_opt_num(ctx, opts, "gap", "grid gap", 0, 1e6, &gap) || uib_opt_num(ctx, opts, "rowGap", "grid rowGap", 0, 1e6, &row_gap)
        || uib_opt_num(ctx, opts, "colGap", "grid colGap", 0, 1e6, &col_gap)
        || uib_opt_color(ctx, opts, "fill", "fill", &s.fill) || uib_opt_color(ctx, opts, "border", "border", &s.border))
        return JS_EXCEPTION;
    if (uib_get_opt(ctx, opts, "width", &v) || uib_size_val(ctx, v, "width", &l.w)) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    if (uib_get_opt(ctx, opts, "height", &v) || uib_size_val(ctx, v, "height", &l.h)) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    d = 0;
    if (uib_opt_num(ctx, opts, "minWidth", "minWidth", 0, 16777216, &d))
        return JS_EXCEPTION;
    l.w.min = (float)d;
    d = 0;
    if (uib_opt_num(ctx, opts, "maxWidth", "maxWidth", 0, 16777216, &d))
        return JS_EXCEPTION;
    l.w.max = (float)d;
    d = 0;
    if (uib_opt_num(ctx, opts, "minHeight", "minHeight", 0, 16777216, &d))
        return JS_EXCEPTION;
    l.h.min = (float)d;
    d = 0;
    if (uib_opt_num(ctx, opts, "maxHeight", "maxHeight", 0, 16777216, &d))
        return JS_EXCEPTION;
    l.h.max = (float)d;
    if (uib_get_opt(ctx, opts, "padding", &v) || uib_padding_val(ctx, v, &l)) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    if (uib_get_opt(ctx, opts, "alignX", &v) || uib_align_val(ctx, v, "alignX", &l.align_x)) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    if (uib_get_opt(ctx, opts, "alignY", &v) || uib_align_val(ctx, v, "alignY", &l.align_y)) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    d = 0;
    if (uib_opt_num(ctx, opts, "borderWidth", "borderWidth", 0, 1e4, &d))
        return JS_EXCEPTION;
    s.border_w = (float)d;
    if (s.border && !(s.border_w > 0))
        s.border_w = 1;
    d = 0;
    if (uib_opt_num(ctx, opts, "radius", "radius", 0, 1e6, &d))
        return JS_EXCEPTION;
    s.radius = (float)d;
    d = 0;
    if (uib_opt_num(ctx, opts, "shadow", "shadow", 0, 128, &d))
        return JS_EXCEPTION;
    s.shadow = (float)d;
    if (uib_opt_str(ctx, opts, "id", "id", &id, &idn))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "grid");
    if (!u) {
        if (id)
            JS_FreeCString(ctx, id);
        return JS_EXCEPTION;
    }
    {
        float def_gap = dyn_ui_resolved(u->ui)->spacing;
        float cg = col_gap >= 0 ? roundf(uib_px(u, col_gap)) : gap >= 0 ? roundf(uib_px(u, gap))
                                                                        : def_gap;
        float rg = row_gap >= 0 ? roundf(uib_px(u, row_gap)) : gap >= 0 ? roundf(uib_px(u, gap))
                                                                        : def_gap;
        dyn_ui_id key = id ? dyn_ui_id_of(u->ui, id, idn) : 0;
        if (id)
            JS_FreeCString(ctx, id);
        uib_scale_box(u, &l, &s);
        l.gap = cg;
        if (auto_cols) {
            dyn_ui_rect prev;
            float vw = (float)u->w - u->insets_px[0] - u->insets_px[2];
            float avail = vw;
            float mw = uib_px(u, min_col_w);
            if (l.w.kind == DYN_UI_FIXED && l.w.value > 0)
                avail = l.w.value;
            else if (key && dyn_ui_box(u->ui, key, &prev) && prev.w > 0 && prev.w <= vw)
                avail = prev.w;
            else if (l.w.kind == DYN_UI_PERCENT && l.w.value > 0)
                avail = vw * l.w.value;
            avail -= l.pad_l + l.pad_r;
            cols = (int)floorf((avail + cg) / (mw + cg));
            if (cols < 1)
                cols = 1;
            if (cols > 64)
                cols = 64;
        }
        l.interactive = key != 0;
        if (dyn_ui_open_grid(u->ui, key, &l, &s, cols, rg))
            return JS_ThrowRangeError(ctx, "dyna:ui: %s", dyn_ui_error_text(u->ui));
        if (key)
            dyn_ui_push_id(u->ui, key);
        failed = uib_run(ctx, fn, this_val);
        if (key)
            dyn_ui_pop_id(u->ui);
        dyn_ui_close(u->ui);
        if (key)
            dyn_ui_set_last(u->ui, key);
    }
    return failed ? JS_EXCEPTION : JS_UNDEFINED;
}

JSValue uib_alert(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "kind", "closable", "width" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *title = NULL, *msg = NULL, *ks = NULL;
    size_t tn = 0, mn = 0, kn = 0;
    int kind = DYN_UI_ALERT_INFO, closable = 0, r;
    dyn_ui_size w = { DYN_UI_GROW, 1, 0, 0 };
    JSValue wv = JS_UNDEFINED;
    uib* u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ui: alert(title, message, opts?)");
    if (uib_check_opts(ctx, opts, "alert", keys, 3) || uib_opt_bool(ctx, opts, "closable", &closable) || uib_opt_str(ctx, opts, "kind", "alert kind", &ks, &kn))
        return JS_EXCEPTION;
    if (ks) {
        int ok = 1;
        if (!strcmp(ks, "info"))
            kind = DYN_UI_ALERT_INFO;
        else if (!strcmp(ks, "success"))
            kind = DYN_UI_ALERT_SUCCESS;
        else if (!strcmp(ks, "warning"))
            kind = DYN_UI_ALERT_WARNING;
        else if (!strcmp(ks, "error"))
            kind = DYN_UI_ALERT_ERROR;
        else
            ok = 0;
        JS_FreeCString(ctx, ks);
        if (!ok)
            return JS_ThrowTypeError(ctx, "dyna:ui: alert kind is \"info\", \"success\", \"warning\" or \"error\"");
    }
    if (uib_get_opt(ctx, opts, "width", &wv) || uib_size_val(ctx, wv, "alert width", &w)) {
        JS_FreeValue(ctx, wv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, wv);
    if (uib_str(ctx, argv[0], "alert title", &title, &tn) || uib_str(ctx, argv[1], "alert message", &msg, &mn)) {
        if (title)
            JS_FreeCString(ctx, title);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "alert");
    if (!u) {
        JS_FreeCString(ctx, title);
        JS_FreeCString(ctx, msg);
        return JS_EXCEPTION;
    }
    uib_scale_size(u, &w);
    r = dyn_ui_w_alert(u->ui, title, tn, msg, mn, kind, closable, w);
    JS_FreeCString(ctx, title);
    JS_FreeCString(ctx, msg);
    return JS_NewBool(ctx, r);
}

JSValue uib_stat(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "delta", "trend", "sparkline", "color", "width", "shadow" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *label = NULL, *val = NULL, *delta = NULL, *ts = NULL;
    size_t ln = 0, vn = 0, dn = 0, tsn = 0;
    int trend = DYN_UI_TREND_FLAT, nspark = 0;
    uint32_t col = 0;
    double width = 0, shadow = 0;
    JSValue spv = JS_UNDEFINED;
    const double* spark_ptr = NULL;
    double* spark_owned = NULL;
    uib* u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ui: stat(label, value, opts?)");
    if (uib_check_opts(ctx, opts, "stat", keys, (int)countof(keys)) || uib_opt_str(ctx, opts, "delta", "stat delta", &delta, &dn)
        || uib_opt_str(ctx, opts, "trend", "stat trend", &ts, &tsn) || uib_opt_color(ctx, opts, "color", "stat color", &col)
        || uib_opt_num(ctx, opts, "width", "stat width", 0, 16384, &width) || uib_opt_num(ctx, opts, "shadow", "stat shadow", 0, 128, &shadow)
        || uib_get_opt(ctx, opts, "sparkline", &spv))
        goto fail;
    if (ts) {
        int ok = 1;
        if (!strcmp(ts, "up"))
            trend = DYN_UI_TREND_UP;
        else if (!strcmp(ts, "down"))
            trend = DYN_UI_TREND_DOWN;
        else if (!strcmp(ts, "flat"))
            trend = DYN_UI_TREND_FLAT;
        else
            ok = 0;
        JS_FreeCString(ctx, ts);
        ts = NULL;
        if (!ok) {
            JS_ThrowTypeError(ctx, "dyna:ui: stat trend is \"up\", \"down\" or \"flat\"");
            goto fail;
        }
    }
    if (!JS_IsUndefined(spv)) {
        JSClassID cid = JS_GetClassID(spv);
        JSClassID f64c = atomic_load_explicit(&uib_f64_cid, memory_order_relaxed);
        JSClassID f32c = atomic_load_explicit(&uib_f32_cid, memory_order_relaxed);
        if (cid != f64c && cid != f32c) {
            if (uib_read_f64_non_ta(ctx, spv, "stat sparkline", 65536, &spark_owned, &nspark))
                goto fail;
            spark_ptr = spark_owned;
        }
    }
    if (uib_str(ctx, argv[0], "stat label", &label, &ln) || uib_str(ctx, argv[1], "stat value", &val, &vn))
        goto fail;
    u = uib_in_frame(ctx, this_val, "stat");
    if (!u)
        goto fail;
    if (!JS_IsUndefined(spv) && !spark_owned) {
        JSClassID cid = JS_GetClassID(spv);
        JSClassID f64c = atomic_load_explicit(&uib_f64_cid, memory_order_relaxed);
        JSClassID f32c = atomic_load_explicit(&uib_f32_cid, memory_order_relaxed);
        if (cid == f64c || cid == f32c) {
            if (uib_read_f64_ta(ctx, spv, "stat sparkline", 65536, &spark_ptr, &spark_owned, &nspark))
                goto fail;
        }
    }
    dyn_ui_w_stat(u->ui, label, ln, val, vn, delta, dn, trend, spark_ptr, nspark, col, uib_px(u, width), uib_px(u, shadow));
    JS_FreeValue(ctx, spv);
    dyn_nat_free(spark_owned);
    JS_FreeCString(ctx, label);
    JS_FreeCString(ctx, val);
    if (delta)
        JS_FreeCString(ctx, delta);
    return JS_UNDEFINED;
fail:
    JS_FreeValue(ctx, spv);
    dyn_nat_free(spark_owned);
    if (label)
        JS_FreeCString(ctx, label);
    if (val)
        JS_FreeCString(ctx, val);
    if (delta)
        JS_FreeCString(ctx, delta);
    if (ts)
        JS_FreeCString(ctx, ts);
    return JS_EXCEPTION;
}

JSValue uib_chart(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "type", "min", "max", "height", "grid", "legend", "axes", "hover" };
    static const char* const skeys[] = { "name", "values", "color" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *label = NULL, *ts = NULL;
    size_t ln = 0, tsn = 0;
    int type = DYN_UI_CHART_LINE, grid = 1, legend = 1, axes = 1, hover = 1;
    double lo = 0, hi = 0, h = 160;
    int64_t ns = 0, i;
    dyn_ui_chart_series ser[UIB_MAX_SERIES];
    JSValue vals[UIB_MAX_SERIES];
    double* owned[UIB_MAX_SERIES];
    const char* names[UIB_MAX_SERIES];
    int nser = 0;
    uib* u;
    memset(ser, 0, sizeof(ser));
    memset(owned, 0, sizeof(owned));
    memset(names, 0, sizeof(names));
    for (i = 0; i < UIB_MAX_SERIES; i++)
        vals[i] = JS_UNDEFINED;
    if (argc < 2 || !JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:ui: chart(label, series, opts?) takes an array of { name, values, color? }");
    if (uib_check_opts(ctx, opts, "chart", keys, (int)countof(keys)) || uib_opt_str(ctx, opts, "type", "chart type", &ts, &tsn)
        || uib_opt_num(ctx, opts, "min", "chart min", -1e300, 1e300, &lo) || uib_opt_num(ctx, opts, "max", "chart max", -1e300, 1e300, &hi)
        || uib_opt_num(ctx, opts, "height", "chart height", 24, 4096, &h) || uib_opt_bool(ctx, opts, "grid", &grid)
        || uib_opt_bool(ctx, opts, "legend", &legend) || uib_opt_bool(ctx, opts, "axes", &axes) || uib_opt_bool(ctx, opts, "hover", &hover))
        goto fail;
    if (ts) {
        int ok = 1;
        if (!strcmp(ts, "line"))
            type = DYN_UI_CHART_LINE;
        else if (!strcmp(ts, "area"))
            type = DYN_UI_CHART_AREA;
        else if (!strcmp(ts, "bar"))
            type = DYN_UI_CHART_BAR;
        else if (!strcmp(ts, "scatter"))
            type = DYN_UI_CHART_SCATTER;
        else
            ok = 0;
        JS_FreeCString(ctx, ts);
        ts = NULL;
        if (!ok) {
            JS_ThrowTypeError(ctx, "dyna:ui: chart type is \"line\", \"area\", \"bar\" or \"scatter\"");
            goto fail;
        }
    }
    if (uib_length(ctx, argv[1], &ns))
        goto fail;
    if (ns < 1 || ns > UIB_MAX_SERIES) {
        JS_ThrowRangeError(ctx, "dyna:ui: chart takes 1..%d series", UIB_MAX_SERIES);
        goto fail;
    }
    nser = (int)ns;
    for (i = 0; i < nser; i++) {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        JSValue sObj = (JS_GetFastArray(ctx, argv[1], &fa, &fc) && (uint64_t)i < (uint64_t)fc) ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
        uint32_t col = 0;
        JSClassID cid;
        JSClassID f64c = atomic_load_explicit(&uib_f64_cid, memory_order_relaxed);
        JSClassID f32c = atomic_load_explicit(&uib_f32_cid, memory_order_relaxed);
        if (JS_IsException(sObj))
            goto fail;
        if (!JS_IsObject(sObj) || uib_check_opts(ctx, sObj, "chart series", skeys, 3)
            || uib_opt_color(ctx, sObj, "color", "series color", &col)
            || uib_get_opt(ctx, sObj, "values", &vals[i])) {
            JS_FreeValue(ctx, sObj);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:ui: each chart series is { name, values, color? }");
            goto fail;
        }
        {
            JSValue nv = JS_GetPropertyStr(ctx, sObj, "name");
            int bad = JS_IsException(nv) || uib_str(ctx, nv, "series name", &names[i], &ser[i].name_n);
            JS_FreeValue(ctx, nv);
            JS_FreeValue(ctx, sObj);
            if (bad)
                goto fail;
        }
        ser[i].name = names[i];
        ser[i].color = col;
        cid = JS_GetClassID(vals[i]);
        if (cid != f64c && cid != f32c) {
            if (uib_read_f64_non_ta(ctx, vals[i], "chart values", UIB_MAX_CHART_PTS, &owned[i], &ser[i].count))
                goto fail;
            ser[i].values = owned[i];
        }
    }
    if (uib_str(ctx, argv[0], "chart label", &label, &ln))
        goto fail;
    u = uib_in_frame(ctx, this_val, "chart");
    if (!u)
        goto fail;
    // Borrow TypedArray views only after all JS property reads finish so getters cannot detach buffers.
    for (i = 0; i < nser; i++) {
        JSClassID cid = JS_GetClassID(vals[i]);
        JSClassID f64c = atomic_load_explicit(&uib_f64_cid, memory_order_relaxed);
        JSClassID f32c = atomic_load_explicit(&uib_f32_cid, memory_order_relaxed);
        if (cid == f64c || cid == f32c) {
            if (uib_read_f64_ta(ctx, vals[i], "chart values", UIB_MAX_CHART_PTS, &ser[i].values, &owned[i], &ser[i].count))
                goto fail;
        }
    }
    {
        int flags = (grid ? DYN_UI_CHART_GRID : 0) | (legend ? DYN_UI_CHART_LEGEND : 0) | (axes ? DYN_UI_CHART_AXES : 0) | (hover ? DYN_UI_CHART_HOVER : 0);
        dyn_ui_w_chart(u->ui, label, ln, ser, nser, type, lo, hi, uib_px(u, h), flags);
    }
    for (i = 0; i < nser; i++) {
        JS_FreeValue(ctx, vals[i]);
        dyn_nat_free(owned[i]);
        if (names[i])
            JS_FreeCString(ctx, names[i]);
    }
    JS_FreeCString(ctx, label);
    return JS_UNDEFINED;
fail:
    for (i = 0; i < UIB_MAX_SERIES; i++) {
        JS_FreeValue(ctx, vals[i]);
        dyn_nat_free(owned[i]);
        if (names[i])
            JS_FreeCString(ctx, names[i]);
    }
    if (label)
        JS_FreeCString(ctx, label);
    if (ts)
        JS_FreeCString(ctx, ts);
    return JS_EXCEPTION;
}

JSValue uib_gauge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "unit", "size", "thickness", "color", "warning", "error", "decimals", "interactive" };
    JSValueConst opts = argc > 4 ? argv[4] : JS_UNDEFINED;
    const char *label = NULL, *unit = NULL;
    size_t ln = 0, un = 0;
    double v, lo, hi, sz = 0, th = 0, warn_at = (double)NAN, err_at = (double)NAN, r;
    uint32_t col = 0;
    int dec = 0, interactive = 0;
    uib* u;
    if (argc < 4)
        return JS_ThrowTypeError(ctx, "dyna:ui: gauge(label, value, min, max, opts?)");
    if (uib_value(ctx, argv[1], "gauge value", &v) || uib_num(ctx, argv[2], "gauge min", -1e300, 1e300, &lo)
        || uib_num(ctx, argv[3], "gauge max", -1e300, 1e300, &hi) || uib_check_opts(ctx, opts, "gauge", keys, (int)countof(keys))
        || uib_opt_str(ctx, opts, "unit", "gauge unit", &unit, &un) || uib_opt_num(ctx, opts, "size", "gauge size", 24, 2048, &sz)
        || uib_opt_num(ctx, opts, "thickness", "gauge thickness", 1, 256, &th) || uib_opt_color(ctx, opts, "color", "gauge color", &col)
        || uib_opt_num(ctx, opts, "warning", "gauge warning", -1e300, 1e300, &warn_at)
        || uib_opt_num(ctx, opts, "error", "gauge error", -1e300, 1e300, &err_at)
        || uib_decimals(ctx, opts, &dec) || uib_opt_bool(ctx, opts, "interactive", &interactive)) {
        if (unit)
            JS_FreeCString(ctx, unit);
        return JS_EXCEPTION;
    }
    if (!(lo < hi)) {
        if (unit)
            JS_FreeCString(ctx, unit);
        return JS_ThrowRangeError(ctx, "dyna:ui: gauge min must be below max");
    }
    if (uib_str(ctx, argv[0], "gauge label", &label, &ln)) {
        if (unit)
            JS_FreeCString(ctx, unit);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "gauge");
    if (!u) {
        JS_FreeCString(ctx, label);
        if (unit)
            JS_FreeCString(ctx, unit);
        return JS_EXCEPTION;
    }
    r = dyn_ui_w_gauge(u->ui, label, ln, v, lo, hi, unit, un, uib_px(u, sz), uib_px(u, th), col, warn_at, isfinite(warn_at),
        err_at, isfinite(err_at), dec, interactive);
    JS_FreeCString(ctx, label);
    if (unit)
        JS_FreeCString(ctx, unit);
    return r == v ? JS_DupValue(ctx, argv[1]) : JS_NewFloat64(ctx, r);
}

JSValue uib_color_picker(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "alpha", "swatches", "width" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char* label = NULL;
    size_t ln = 0;
    uint32_t rgba, r;
    int alpha = 0, nsw = 0;
    double width = 0;
    uint32_t swatches[32];
    JSValue swv = JS_UNDEFINED;
    uib* u;
    if (argc < 2 || uib_color(ctx, argv[1], "colorPicker value", &rgba) || uib_check_opts(ctx, opts, "colorPicker", keys, 3)
        || uib_opt_bool(ctx, opts, "alpha", &alpha) || uib_opt_num(ctx, opts, "width", "colorPicker width", 80, 2048, &width)
        || uib_get_opt(ctx, opts, "swatches", &swv))
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "dyna:ui: colorPicker(label, rgba, opts?)");
    if (!JS_IsUndefined(swv)) {
        int64_t n = 0, i;
        if (!JS_IsArray(ctx, swv) || uib_length(ctx, swv, &n) || n < 1 || n > 32) {
            JS_FreeValue(ctx, swv);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:ui: colorPicker swatches is an array of 1..32 colours");
            return JS_EXCEPTION;
        }
        {
            JSValue* fa = NULL;
            uint32_t fc = 0;
            if (JS_GetFastArray(ctx, swv, &fa, &fc) && (int64_t)fc == n) {
                for (i = 0; i < n; i++) {
                    if (uib_color(ctx, fa[i], "swatch colour", &swatches[i])) {
                        JS_FreeValue(ctx, swv);
                        return JS_EXCEPTION;
                    }
                }
            } else {
                for (i = 0; i < n; i++) {
                    JSValue e = JS_GetPropertyUint32(ctx, swv, (uint32_t)i);
                    int rc = JS_IsException(e) || uib_color(ctx, e, "swatch colour", &swatches[i]);
                    JS_FreeValue(ctx, e);
                    if (rc) {
                        JS_FreeValue(ctx, swv);
                        return JS_EXCEPTION;
                    }
                }
            }
        }
        nsw = (int)n;
        JS_FreeValue(ctx, swv);
    }
    if (uib_str(ctx, argv[0], "colorPicker label", &label, &ln))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "colorPicker");
    if (!u) {
        JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    r = dyn_ui_w_color_picker(u->ui, label, ln, rgba, alpha, nsw ? swatches : NULL, nsw, uib_px(u, width));
    JS_FreeCString(ctx, label);
    return r == rgba ? JS_DupValue(ctx, argv[1]) : JS_NewUint32(ctx, r);
}

JSValue uib_multi_select(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "placeholder", "search", "width", "error", "help" };
    JSValueConst opts = argc > 3 ? argv[3] : JS_UNDEFINED;
    const char *label = NULL, *ph = NULL, *err = NULL, *help = NULL;
    size_t ln = 0, pn = 0, en = 0, hn = 0;
    int search = 0, changed = 0, k;
    double width = 0;
    int64_t nsel = 0, i;
    uib_items_buf ib;
    uint8_t bits_s[64];
    uint8_t* bits = bits_s;
    uib* u;
    if (argc < 3 || !JS_IsArray(ctx, argv[2]))
        return JS_ThrowTypeError(ctx, "dyna:ui: multiSelect(label, items, selected, opts?)");
    if (uib_check_opts(ctx, opts, "multiSelect", keys, (int)countof(keys))
        || uib_opt_str(ctx, opts, "placeholder", "multiSelect placeholder", &ph, &pn)
        || uib_opt_bool(ctx, opts, "search", &search) || uib_opt_num(ctx, opts, "width", "multiSelect width", 0, 16384, &width)
        || uib_note_opts(ctx, opts, &err, &en, &help, &hn) || uib_length(ctx, argv[2], &nsel) || nsel > UIB_MAX_ITEMS) {
        if (ph)
            JS_FreeCString(ctx, ph);
        uib_note_free(ctx, err, help);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "dyna:ui: multiSelect selected exceeds %d items", UIB_MAX_ITEMS);
        return JS_EXCEPTION;
    }
    if (uib_str(ctx, argv[0], "multiSelect label", &label, &ln)) {
        if (ph)
            JS_FreeCString(ctx, ph);
        uib_note_free(ctx, err, help);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "multiSelect");
    if (!u || uib_items_get(ctx, u, argv[1], "multiSelect", &ib)) {
        JS_FreeCString(ctx, label);
        if (ph)
            JS_FreeCString(ctx, ph);
        uib_note_free(ctx, err, help);
        return JS_EXCEPTION;
    }
    if (ib.count > 64) {
        bits = dyn_nat_malloc((size_t)ib.count);
        if (!bits) {
            uib_items_free(&ib);
            JS_FreeCString(ctx, label);
            if (ph)
                JS_FreeCString(ctx, ph);
            uib_note_free(ctx, err, help);
            return JS_ThrowOutOfMemory(ctx);
        }
        memset(bits, 0, (size_t)ib.count);
    } else if (ib.count > 0) {
        memset(bits, 0, (size_t)ib.count);
    }
    {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        int fast_sel = JS_GetFastArray(ctx, argv[2], &fa, &fc) && (int64_t)fc == nsel;
        for (i = 0; i < nsel; i++) {
            JSValue e = fast_sel ? fa[i] : JS_GetPropertyUint32(ctx, argv[2], (uint32_t)i);
            double d = 0;
            int rc = (!fast_sel && JS_IsException(e)) || uib_num(ctx, e, "multiSelect index", 0, UIB_MAX_ITEMS, &d);
            if (!fast_sel)
                JS_FreeValue(ctx, e);
            if (rc || d != floor(d)) {
                if (bits != bits_s)
                    dyn_nat_free(bits);
                uib_items_free(&ib);
                JS_FreeCString(ctx, label);
                if (ph)
                    JS_FreeCString(ctx, ph);
                uib_note_free(ctx, err, help);
                if (!JS_HasException(ctx))
                    JS_ThrowRangeError(ctx, "dyna:ui: multiSelect selected indices must be integers");
                return JS_EXCEPTION;
            }
            if ((int)d < ib.count)
                bits[(int)d] = 1;
        }
    }
    uib_note_begin(u, en, hn);
    changed = dyn_ui_w_multi_select(u->ui, label, ln, ib.items, ib.lens, ib.count, bits, ph, pn, search, uib_px(u, width));
    uib_note_end(u, err, en, help, hn);
    JS_FreeCString(ctx, label);
    if (ph)
        JS_FreeCString(ctx, ph);
    uib_note_free(ctx, err, help);
    if (!changed) {
        if (bits != bits_s)
            dyn_nat_free(bits);
        uib_items_free(&ib);
        return JS_DupValue(ctx, argv[2]);
    }
    {
        JSValue out = JS_NewArray(ctx);
        uint32_t oi = 0;
        if (JS_IsException(out)) {
            if (bits != bits_s)
                dyn_nat_free(bits);
            uib_items_free(&ib);
            return JS_EXCEPTION;
        }
        for (k = 0; k < ib.count; k++) {
            if (!bits[k])
                continue;
            if (JS_DefinePropertyValueUint32(ctx, out, oi++, JS_NewInt32(ctx, k), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, out);
                if (bits != bits_s)
                    dyn_nat_free(bits);
                uib_items_free(&ib);
                return JS_EXCEPTION;
            }
        }
        if (bits != bits_s)
            dyn_nat_free(bits);
        uib_items_free(&ib);
        return out;
    }
}

JSValue uib_open_command_palette(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    uib* u;
    if (uib_str(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "openCommandPalette", &s, &n))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "openCommandPalette");
    if (u)
        dyn_ui_w_open_command_palette(u->ui, s, n);
    JS_FreeCString(ctx, s);
    return u ? JS_UNDEFINED : JS_EXCEPTION;
}

JSValue uib_command_palette(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "placeholder", "width", "maxVisible" };
    static const char* const ikeys[] = { "label", "subtitle", "shortcut", "category" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *label = NULL, *ph = NULL;
    size_t ln = 0, pn = 0;
    double width = 0, max_vis = 8;
    int64_t count = 0, i;
    dyn_ui_cmd_item items_s[64];
    dyn_ui_cmd_item* items = items_s;
    uib* u;
    int picked;
    if (argc < 2 || !JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:ui: commandPalette(label, items, opts?)");
    if (uib_check_opts(ctx, opts, "commandPalette", keys, 3) || uib_opt_str(ctx, opts, "placeholder", "commandPalette placeholder", &ph, &pn)
        || uib_opt_num(ctx, opts, "width", "commandPalette width", 120, 4096, &width)
        || uib_opt_num(ctx, opts, "maxVisible", "commandPalette maxVisible", 1, 100, &max_vis)
        || uib_length(ctx, argv[1], &count) || count > UIB_MAX_ITEMS) {
        if (ph)
            JS_FreeCString(ctx, ph);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "dyna:ui: commandPalette accepts at most %d items", UIB_MAX_ITEMS);
        return JS_EXCEPTION;
    }
    if (max_vis != floor(max_vis)) {
        if (ph)
            JS_FreeCString(ctx, ph);
        return JS_ThrowRangeError(ctx, "dyna:ui: commandPalette maxVisible is an integer");
    }
    if (uib_str(ctx, argv[0], "commandPalette label", &label, &ln)) {
        if (ph)
            JS_FreeCString(ctx, ph);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "commandPalette");
    if (!u) {
        JS_FreeCString(ctx, label);
        if (ph)
            JS_FreeCString(ctx, ph);
        return JS_EXCEPTION;
    }
    if (count > 64) {
        items = dyn_nat_malloc((size_t)count * sizeof(*items));
        if (!items) {
            JS_FreeCString(ctx, label);
            if (ph)
                JS_FreeCString(ctx, ph);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    for (i = 0; i < count; i++) {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        JSValue e = (JS_GetFastArray(ctx, argv[1], &fa, &fc) && (uint64_t)i < (uint64_t)fc) ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
        memset(&items[i], 0, sizeof(items[i]));
        if (JS_IsException(e))
            goto fail;
        if (JS_IsString(e)) {
            items[i].label = uib_keep(ctx, u, e, &items[i].label_n);
            JS_FreeValue(ctx, e);
            if (!items[i].label)
                goto fail;
        } else if (JS_IsObject(e)) {
            JSValue lv = JS_UNDEFINED, sv = JS_UNDEFINED, kv = JS_UNDEFINED, cv = JS_UNDEFINED;
            int bad = uib_check_opts(ctx, e, "commandPalette item", ikeys, 4) || uib_get_opt(ctx, e, "label", &lv)
                || uib_get_opt(ctx, e, "subtitle", &sv) || uib_get_opt(ctx, e, "shortcut", &kv) || uib_get_opt(ctx, e, "category", &cv);
            JS_FreeValue(ctx, e);
            if (!bad) {
                items[i].label = uib_keep(ctx, u, lv, &items[i].label_n);
                bad = !items[i].label;
            }
            if (!bad && !JS_IsUndefined(sv)) {
                items[i].sub = uib_keep(ctx, u, sv, &items[i].sub_n);
                bad = !items[i].sub;
            }
            if (!bad && !JS_IsUndefined(kv)) {
                items[i].shortcut = uib_keep(ctx, u, kv, &items[i].sc_n);
                bad = !items[i].shortcut;
            }
            if (!bad && !JS_IsUndefined(cv)) {
                items[i].cat = uib_keep(ctx, u, cv, &items[i].cat_n);
                bad = !items[i].cat;
            }
            JS_FreeValue(ctx, lv);
            JS_FreeValue(ctx, sv);
            JS_FreeValue(ctx, kv);
            JS_FreeValue(ctx, cv);
            if (bad)
                goto fail;
        } else {
            JS_FreeValue(ctx, e);
            JS_ThrowTypeError(ctx, "dyna:ui: commandPalette items are strings or { label, subtitle?, shortcut?, category? }");
            goto fail;
        }
    }
    picked = dyn_ui_w_command_palette(u->ui, label, ln, items, (int)count, ph, pn, uib_px(u, width), (int)max_vis);
    if (items != items_s)
        dyn_nat_free(items);
    JS_FreeCString(ctx, label);
    if (ph)
        JS_FreeCString(ctx, ph);
    return JS_NewInt32(ctx, picked);
fail:
    if (items != items_s)
        dyn_nat_free(items);
    JS_FreeCString(ctx, label);
    if (ph)
        JS_FreeCString(ctx, ph);
    return JS_EXCEPTION;
}

JSValue uib_open_popover(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    uib* u;
    if (uib_str(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "openPopover", &s, &n))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "openPopover");
    if (u)
        dyn_ui_w_open_popover(u->ui, s, n);
    JS_FreeCString(ctx, s);
    return u ? JS_UNDEFINED : JS_EXCEPTION;
}

JSValue uib_popover(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "placement", "width" };
    JSValueConst opts = argc > 2 ? argv[1] : JS_UNDEFINED;
    JSValueConst fn = argc > 2 ? argv[2] : argc > 1 ? argv[1]
                                                    : JS_UNDEFINED;
    const char *label = NULL, *ps = NULL;
    size_t ln = 0, pn = 0;
    int place = DYN_UI_PLACE_BOTTOM, depth = 0, open, failed = 0;
    double width = 0;
    uib* u;
    if (uib_fn(ctx, fn, "popover") || uib_check_opts(ctx, opts, "popover", keys, 2)
        || uib_opt_str(ctx, opts, "placement", "popover placement", &ps, &pn) || uib_opt_num(ctx, opts, "width", "popover width", 0, 4096, &width)) {
        if (ps)
            JS_FreeCString(ctx, ps);
        return JS_EXCEPTION;
    }
    if (ps) {
        int ok = 1;
        if (!strcmp(ps, "bottom"))
            place = DYN_UI_PLACE_BOTTOM;
        else if (!strcmp(ps, "top"))
            place = DYN_UI_PLACE_TOP;
        else if (!strcmp(ps, "left"))
            place = DYN_UI_PLACE_LEFT;
        else if (!strcmp(ps, "right"))
            place = DYN_UI_PLACE_RIGHT;
        else
            ok = 0;
        JS_FreeCString(ctx, ps);
        if (!ok)
            return JS_ThrowTypeError(ctx, "dyna:ui: popover placement is \"bottom\", \"top\", \"left\" or \"right\"");
    }
    if (uib_str(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "popover label", &label, &ln))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "popover");
    if (!u) {
        JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    open = dyn_ui_w_popover_begin(u->ui, label, ln, place, uib_px(u, width), &depth);
    JS_FreeCString(ctx, label);
    if (open) {
        failed = uib_run(ctx, fn, this_val);
        dyn_ui_w_popover_end(u->ui, depth);
    }
    return failed ? JS_EXCEPTION : JS_NewBool(ctx, open);
}

JSValue uib_code_view(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "rows", "lineNumbers", "highlightLine", "selectedLine", "follow" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *label = NULL, *text = NULL;
    size_t ln = 0, tn = 0;
    double rows = 12, hi = -1, sel = -1;
    int line_nums = 1, follow = 0, r;
    uib* u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ui: codeView(label, text, opts?)");
    if (uib_check_opts(ctx, opts, "codeView", keys, (int)countof(keys)) || uib_opt_num(ctx, opts, "rows", "codeView rows", 1, 1000, &rows)
        || uib_opt_bool(ctx, opts, "lineNumbers", &line_nums)
        || uib_opt_num(ctx, opts, "highlightLine", "codeView highlightLine", -1, 67108864, &hi)
        || uib_opt_num(ctx, opts, "selectedLine", "codeView selectedLine", -1, 67108864, &sel)
        || uib_opt_bool(ctx, opts, "follow", &follow))
        return JS_EXCEPTION;
    if (rows != floor(rows) || hi != floor(hi) || sel != floor(sel))
        return JS_ThrowRangeError(ctx, "dyna:ui: codeView rows, highlightLine and selectedLine are integers");
    if (uib_str(ctx, argv[0], "codeView label", &label, &ln) || uib_str(ctx, argv[1], "codeView text", &text, &tn)) {
        if (label)
            JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "codeView");
    if (!u) {
        JS_FreeCString(ctx, label);
        JS_FreeCString(ctx, text);
        return JS_EXCEPTION;
    }
    r = dyn_ui_w_code_view(u->ui, label, ln, text, tn, (int)rows, line_nums, (int)hi, (int)sel, follow);
    JS_FreeCString(ctx, label);
    JS_FreeCString(ctx, text);
    return JS_NewInt32(ctx, r);
}

JSValue uib_canvas(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "width", "height", "fill", "border", "borderWidth", "radius", "shadow" };
    JSValueConst opts = argc > 2 ? argv[1] : JS_UNDEFINED;
    JSValueConst fn = argc > 2 ? argv[2] : argc > 1 ? argv[1]
                                                    : JS_UNDEFINED;
    const char* label = NULL;
    size_t ln = 0;
    dyn_ui_layout l;
    dyn_ui_style s;
    dyn_ui_rect box;
    double d;
    JSValue v, obj, ret;
    uib_surface* sf;
    uib* u;
    memset(&l, 0, sizeof(l));
    memset(&s, 0, sizeof(s));
    l.w.kind = DYN_UI_GROW;
    l.w.value = 1;
    l.h.kind = DYN_UI_FIXED;
    l.h.value = 160;
    if (uib_fn(ctx, fn, "canvas") || uib_check_opts(ctx, opts, "canvas", keys, (int)countof(keys)))
        return JS_EXCEPTION;
    if (uib_get_opt(ctx, opts, "width", &v) || uib_size_val(ctx, v, "canvas width", &l.w)) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    if (uib_get_opt(ctx, opts, "height", &v) || uib_size_val(ctx, v, "canvas height", &l.h)) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    if (uib_opt_color(ctx, opts, "fill", "canvas fill", &s.fill) || uib_opt_color(ctx, opts, "border", "canvas border", &s.border))
        return JS_EXCEPTION;
    d = 0;
    if (uib_opt_num(ctx, opts, "borderWidth", "canvas borderWidth", 0, 1e4, &d))
        return JS_EXCEPTION;
    s.border_w = (float)d;
    if (s.border && !(s.border_w > 0))
        s.border_w = 1;
    d = 0;
    if (uib_opt_num(ctx, opts, "radius", "canvas radius", 0, 1e6, &d))
        return JS_EXCEPTION;
    s.radius = (float)d;
    d = 0;
    if (uib_opt_num(ctx, opts, "shadow", "canvas shadow", 0, 128, &d))
        return JS_EXCEPTION;
    s.shadow = (float)d;
    if (uib_str(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "canvas label", &label, &ln))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "canvas");
    if (!u) {
        JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    uib_scale_box(u, &l, &s);
    if (dyn_ui_w_canvas_begin(u->ui, label, ln, &l, &s, &box)) {
        JS_FreeCString(ctx, label);
        return JS_ThrowRangeError(ctx, "dyna:ui: %s", dyn_ui_error_text(u->ui));
    }
    JS_FreeCString(ctx, label);
    sf = dyn_nat_calloc(1, sizeof(*sf));
    if (!sf) {
        dyn_ui_w_canvas_end(u->ui);
        return JS_ThrowOutOfMemory(ctx);
    }
    sf->u = u;
    sf->w = box.w / u->scale;
    sf->h = box.h / u->scale;
    obj = JS_NewObjectClass(ctx, (int)uib_surface_cid);
    if (JS_IsException(obj)) {
        dyn_nat_free(sf);
        dyn_ui_w_canvas_end(u->ui);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, sf);
    ret = JS_Call(ctx, fn, JS_UNDEFINED, 1, &obj);
    sf->u = NULL;
    dyn_ui_w_canvas_end(u->ui);
    JS_FreeValue(ctx, obj);
    if (JS_IsException(ret))
        return JS_EXCEPTION;
    if (JS_IsObject(ret) && JS_PromiseState(ctx, ret) >= 0) {
        JS_FreeValue(ctx, ret);
        return JS_ThrowTypeError(ctx, "dyna:ui: a canvas callback is synchronous");
    }
    JS_FreeValue(ctx, ret);
    return JS_UNDEFINED;
}

JSValue uib_button(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "variant", "disabled", "loading", "icon", "width" };
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    const char *s = NULL, *vs = NULL;
    size_t n = 0, vn = 0;
    int variant = DYN_UI_BTN_DEFAULT, disabled = 0, loading = 0, r;
    uint32_t icon = 0;
    dyn_ui_size w = { DYN_UI_FIT, 0, 0, 0 };
    JSValue iv = JS_UNDEFINED, wv = JS_UNDEFINED;
    uib* u;
    if (argc < 2 || JS_IsUndefined(opts)) {
        if (uib_str(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "button", &s, &n))
            return JS_EXCEPTION;
        u = uib_in_frame(ctx, this_val, "button");
        r = u ? dyn_ui_w_button(u->ui, s, n) : 0;
        JS_FreeCString(ctx, s);
        return u ? JS_NewBool(ctx, r) : JS_EXCEPTION;
    }
    if (uib_check_opts(ctx, opts, "button", keys, 5) || uib_opt_str(ctx, opts, "variant", "button variant", &vs, &vn)
        || uib_opt_bool(ctx, opts, "disabled", &disabled) || uib_opt_bool(ctx, opts, "loading", &loading)
        || uib_get_opt(ctx, opts, "icon", &iv) || uib_get_opt(ctx, opts, "width", &wv)) {
        if (vs)
            JS_FreeCString(ctx, vs);
        JS_FreeValue(ctx, iv);
        JS_FreeValue(ctx, wv);
        return JS_EXCEPTION;
    }
    if (vs) {
        int ok = 1;
        if (!strcmp(vs, "default"))
            variant = DYN_UI_BTN_DEFAULT;
        else if (!strcmp(vs, "primary"))
            variant = DYN_UI_BTN_PRIMARY;
        else if (!strcmp(vs, "ghost"))
            variant = DYN_UI_BTN_GHOST;
        else if (!strcmp(vs, "danger"))
            variant = DYN_UI_BTN_DANGER;
        else
            ok = 0;
        JS_FreeCString(ctx, vs);
        if (!ok) {
            JS_FreeValue(ctx, iv);
            JS_FreeValue(ctx, wv);
            return JS_ThrowTypeError(ctx, "dyna:ui: button variant is \"default\", \"primary\", \"ghost\" or \"danger\"");
        }
    }
    if (uib_size_val(ctx, wv, "button width", &w)) {
        JS_FreeValue(ctx, iv);
        JS_FreeValue(ctx, wv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, wv);
    if (uib_str(ctx, argv[0], "button", &s, &n)) {
        JS_FreeValue(ctx, iv);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "button");
    if (!u || (!JS_IsUndefined(iv) && uib_handle(ctx, u, iv, &icon))) {
        JS_FreeValue(ctx, iv);
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, iv);
    uib_scale_size(u, &w);
    r = dyn_ui_w_button_ex(u->ui, s, n, variant, disabled, loading, icon, w);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, r);
}

// Most-specific responsive selector: combined size+orientation > compactHeight > sizeClass > orient > default.
// Use case: landscape phones (844x390) match compactHeight (<480pt) even though width class is expanded.
JSValue uib_responsive(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = {
        "compactPortrait", "compactLandscape", "mediumPortrait", "mediumLandscape", "expandedPortrait", "expandedLandscape",
        "compactHeight", "compact", "medium", "expanded", "portrait", "landscape", "default"
    };
    uib* u;
    JSValueConst map = argc > 0 ? argv[0] : JS_UNDEFINED;
    double lw, lh;
    int portrait, sc, compact_h, i;
    const char* order[6];
    int norder = 0;
    if (!JS_IsObject(map))
        return JS_ThrowTypeError(ctx, "dyna:ui: responsive({ compact?, medium?, expanded?, portrait?, landscape?, compactHeight?, default? })");
    if (uib_check_opts(ctx, map, "responsive", keys, (int)countof(keys)))
        return JS_EXCEPTION;
    // Fetch u after uib_check_opts so a Proxy ownKeys trap calling close() cannot trigger a UAF.
    u = uib_get(ctx, this_val);
    if (!u)
        return JS_EXCEPTION;
    lw = (double)u->w / (double)u->scale;
    lh = (double)u->h / (double)u->scale;
    portrait = u->h > u->w;
    sc = lw < 600 ? 0 : lw < 840 ? 1
                                 : 2;
    compact_h = lh < 480;
    order[norder++] = sc == 0 ? (portrait ? "compactPortrait" : "compactLandscape") : sc == 1 ? (portrait ? "mediumPortrait" : "mediumLandscape")
                                                                                              : (portrait ? "expandedPortrait" : "expandedLandscape");
    if (compact_h)
        order[norder++] = "compactHeight";
    order[norder++] = sc == 0 ? "compact" : sc == 1 ? "medium"
                                                    : "expanded";
    order[norder++] = portrait ? "portrait" : "landscape";
    order[norder++] = "default";
    for (i = 0; i < norder; i++) {
        JSValue v = JS_GetPropertyStr(ctx, map, order[i]);
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v))
            return v;
    }
    return JS_UNDEFINED;
}

JSValue uib_open_dialog(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    uib* u;
    if (uib_str(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "openDialog", &s, &n))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "openDialog");
    if (u)
        dyn_ui_w_open_dialog(u->ui, s, n);
    JS_FreeCString(ctx, s);
    return u ? JS_UNDEFINED : JS_EXCEPTION;
}

JSValue uib_dialog(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "title", "message", "kind", "confirmLabel", "cancelLabel", "destructive", "width" };
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValueConst fn = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *label = NULL, *title = NULL, *msg = NULL, *ks = NULL, *confirm_s = NULL, *cancel_s = NULL;
    size_t ln = 0, tn = 0, mn = 0, kn = 0, cn = 0, xn = 0;
    int kind = DYN_UI_ALERT_INFO, has_kind = 0, destructive = 0, depth = 0, open, res = 0, failed = 0, has_fn = 0;
    double width = 0;
    uib* u;
    if (argc < 2 || !JS_IsObject(opts))
        return JS_ThrowTypeError(ctx, "dyna:ui: dialog(label, { title?, message?, ... }, fn?)");
    if (!JS_IsUndefined(fn)) {
        if (uib_fn(ctx, fn, "dialog"))
            return JS_EXCEPTION;
        has_fn = 1;
    }
    if (uib_check_opts(ctx, opts, "dialog", keys, (int)countof(keys)) || uib_opt_str(ctx, opts, "title", "dialog title", &title, &tn)
        || uib_opt_str(ctx, opts, "message", "dialog message", &msg, &mn) || uib_opt_str(ctx, opts, "kind", "dialog kind", &ks, &kn)
        || uib_opt_str(ctx, opts, "confirmLabel", "dialog confirmLabel", &confirm_s, &cn)
        || uib_opt_str(ctx, opts, "cancelLabel", "dialog cancelLabel", &cancel_s, &xn)
        || uib_opt_bool(ctx, opts, "destructive", &destructive) || uib_opt_num(ctx, opts, "width", "dialog width", 160, 1200, &width))
        goto fail;
    if (ks) {
        int ok = 1;
        has_kind = 1;
        if (!strcmp(ks, "info"))
            kind = DYN_UI_ALERT_INFO;
        else if (!strcmp(ks, "success"))
            kind = DYN_UI_ALERT_SUCCESS;
        else if (!strcmp(ks, "warning"))
            kind = DYN_UI_ALERT_WARNING;
        else if (!strcmp(ks, "error"))
            kind = DYN_UI_ALERT_ERROR;
        else
            ok = 0;
        JS_FreeCString(ctx, ks);
        ks = NULL;
        if (!ok) {
            JS_ThrowTypeError(ctx, "dyna:ui: dialog kind is \"info\", \"success\", \"warning\" or \"error\"");
            goto fail;
        }
    }
    if (uib_str(ctx, argv[0], "dialog label", &label, &ln))
        goto fail;
    u = uib_in_frame(ctx, this_val, "dialog");
    if (!u)
        goto fail;
    {
        double lw = (double)u->w / (double)u->scale;
        int as_sheet = lw < 600 && u->h > u->w;
        int win_order = u->platform == UIB_PLAT_WINDOWS;
        const char* cf = confirm_s ? confirm_s : "Confirm";
        size_t cfn = confirm_s ? cn : 7;
        const char* cc = cancel_s ? cancel_s : "Cancel";
        size_t ccn = cancel_s ? xn : 6;
        open = dyn_ui_w_dialog_begin(u->ui, label, ln, title, tn, msg, mn, destructive && !has_kind ? DYN_UI_ALERT_ERROR : kind, uib_px(u, width), as_sheet, &depth);
        if (open) {
            if (has_fn)
                failed = uib_run(ctx, fn, this_val);
            if (failed)
                dyn_ui_w_overlay_end(u->ui, depth);
            else
                res = dyn_ui_w_dialog_end(u->ui, cf, cfn, cc, ccn, destructive, as_sheet, win_order, depth);
        }
    }
    JS_FreeCString(ctx, label);
    if (title)
        JS_FreeCString(ctx, title);
    if (msg)
        JS_FreeCString(ctx, msg);
    if (confirm_s)
        JS_FreeCString(ctx, confirm_s);
    if (cancel_s)
        JS_FreeCString(ctx, cancel_s);
    if (failed)
        return JS_EXCEPTION;
    return res == 1 ? JS_NewString(ctx, "confirm") : res == 2 ? JS_NewString(ctx, "cancel")
                                                              : JS_NULL;
fail:
    if (label)
        JS_FreeCString(ctx, label);
    if (title)
        JS_FreeCString(ctx, title);
    if (msg)
        JS_FreeCString(ctx, msg);
    if (ks)
        JS_FreeCString(ctx, ks);
    if (confirm_s)
        JS_FreeCString(ctx, confirm_s);
    if (cancel_s)
        JS_FreeCString(ctx, cancel_s);
    return JS_EXCEPTION;
}

JSValue uib_empty_state(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "action", "icon", "width" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *title = NULL, *msg = NULL, *action = NULL, *is = NULL;
    size_t tn = 0, mn = 0, an = 0, in = 0;
    int icon_kind = DYN_UI_ICON_INBOX, clicked;
    dyn_ui_size w = { DYN_UI_GROW, 1, 0, 0 };
    JSValue wv = JS_UNDEFINED;
    uib* u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ui: emptyState(title, message, opts?)");
    if (uib_check_opts(ctx, opts, "emptyState", keys, 3) || uib_opt_str(ctx, opts, "action", "emptyState action", &action, &an)
        || uib_opt_str(ctx, opts, "icon", "emptyState icon", &is, &in) || uib_get_opt(ctx, opts, "width", &wv)) {
        if (action)
            JS_FreeCString(ctx, action);
        if (is)
            JS_FreeCString(ctx, is);
        JS_FreeValue(ctx, wv);
        return JS_EXCEPTION;
    }
    if (is) {
        int ok = 1;
        if (!strcmp(is, "inbox"))
            icon_kind = DYN_UI_ICON_INBOX;
        else if (!strcmp(is, "search"))
            icon_kind = DYN_UI_ICON_SEARCH;
        else if (!strcmp(is, "error"))
            icon_kind = DYN_UI_ICON_ERROR;
        else if (!strcmp(is, "offline"))
            icon_kind = DYN_UI_ICON_OFFLINE;
        else if (!strcmp(is, "folder"))
            icon_kind = DYN_UI_ICON_FOLDER;
        else
            ok = 0;
        JS_FreeCString(ctx, is);
        if (!ok) {
            if (action)
                JS_FreeCString(ctx, action);
            JS_FreeValue(ctx, wv);
            return JS_ThrowTypeError(ctx, "dyna:ui: emptyState icon is \"inbox\", \"search\", \"error\", \"offline\" or \"folder\"");
        }
    }
    if (uib_size_val(ctx, wv, "emptyState width", &w)) {
        if (action)
            JS_FreeCString(ctx, action);
        JS_FreeValue(ctx, wv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, wv);
    if (uib_str(ctx, argv[0], "emptyState title", &title, &tn) || uib_str(ctx, argv[1], "emptyState message", &msg, &mn)) {
        if (title)
            JS_FreeCString(ctx, title);
        if (action)
            JS_FreeCString(ctx, action);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "emptyState");
    if (!u) {
        JS_FreeCString(ctx, title);
        JS_FreeCString(ctx, msg);
        if (action)
            JS_FreeCString(ctx, action);
        return JS_EXCEPTION;
    }
    uib_scale_size(u, &w);
    clicked = dyn_ui_w_empty_state(u->ui, title, tn, msg, mn, action, an, icon_kind, w);
    JS_FreeCString(ctx, title);
    JS_FreeCString(ctx, msg);
    if (action)
        JS_FreeCString(ctx, action);
    return JS_NewBool(ctx, clicked);
}

JSValue uib_timeline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "compact" };
    static const char* const ikeys[] = { "title", "subtitle", "time", "kind" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char* label = NULL;
    size_t ln = 0;
    int compact = 0;
    int64_t count = 0, i;
    dyn_ui_timeline_item items_s[32];
    dyn_ui_timeline_item* items = items_s;
    uib* u;
    if (argc < 2 || !JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:ui: timeline(label, events, opts?)");
    if (uib_check_opts(ctx, opts, "timeline", keys, 1) || uib_opt_bool(ctx, opts, "compact", &compact) || uib_length(ctx, argv[1], &count) || count > 256) {
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "dyna:ui: timeline holds at most 256 events");
        return JS_EXCEPTION;
    }
    if (uib_str(ctx, argv[0], "timeline label", &label, &ln))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "timeline");
    if (!u) {
        JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    if (count > 32) {
        items = dyn_nat_malloc((size_t)count * sizeof(*items));
        if (!items) {
            JS_FreeCString(ctx, label);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    for (i = 0; i < count; i++) {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        JSValue e = (JS_GetFastArray(ctx, argv[1], &fa, &fc) && (uint64_t)i < (uint64_t)fc) ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
        JSValue tv = JS_UNDEFINED, sv = JS_UNDEFINED, tmv = JS_UNDEFINED;
        const char* ks = NULL;
        size_t kn = 0;
        int bad;
        memset(&items[i], 0, sizeof(items[i]));
        if (JS_IsException(e))
            goto fail;
        bad = !JS_IsObject(e) || uib_check_opts(ctx, e, "timeline item", ikeys, 4) || uib_get_opt(ctx, e, "title", &tv)
            || uib_get_opt(ctx, e, "subtitle", &sv) || uib_get_opt(ctx, e, "time", &tmv) || uib_opt_str(ctx, e, "kind", "timeline kind", &ks, &kn);
        JS_FreeValue(ctx, e);
        if (!bad && ks) {
            if (!strcmp(ks, "info"))
                items[i].kind = DYN_UI_ALERT_INFO;
            else if (!strcmp(ks, "success"))
                items[i].kind = DYN_UI_ALERT_SUCCESS;
            else if (!strcmp(ks, "warning"))
                items[i].kind = DYN_UI_ALERT_WARNING;
            else if (!strcmp(ks, "error"))
                items[i].kind = DYN_UI_ALERT_ERROR;
            else {
                JS_ThrowTypeError(ctx, "dyna:ui: timeline kind is \"info\", \"success\", \"warning\" or \"error\"");
                bad = 1;
            }
        }
        if (ks)
            JS_FreeCString(ctx, ks);
        if (!bad) {
            items[i].title = uib_keep(ctx, u, tv, &items[i].title_n);
            bad = !items[i].title;
        }
        if (!bad && !JS_IsUndefined(sv)) {
            items[i].sub = uib_keep(ctx, u, sv, &items[i].sub_n);
            bad = !items[i].sub;
        }
        if (!bad && !JS_IsUndefined(tmv)) {
            items[i].time = uib_keep(ctx, u, tmv, &items[i].time_n);
            bad = !items[i].time;
        }
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, sv);
        JS_FreeValue(ctx, tmv);
        if (bad) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:ui: timeline items are { title, subtitle?, time?, kind? }");
            goto fail;
        }
    }
    dyn_ui_w_timeline(u->ui, label, ln, items, (int)count, compact);
    if (items != items_s)
        dyn_nat_free(items);
    JS_FreeCString(ctx, label);
    return JS_UNDEFINED;
fail:
    if (items != items_s)
        dyn_nat_free(items);
    JS_FreeCString(ctx, label);
    return JS_EXCEPTION;
}

JSValue uib_key_value(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "columns" };
    static const char* const ikeys[] = { "key", "value", "badge", "badgeColor" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char* label = NULL;
    size_t ln = 0;
    int cols = 0;
    int64_t count = 0, i;
    dyn_ui_kv_item items_s[32];
    dyn_ui_kv_item* items = items_s;
    JSValue cv = JS_UNDEFINED;
    uib* u;
    if (argc < 2 || !JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:ui: keyValue(label, entries, opts?)");
    if (uib_check_opts(ctx, opts, "keyValue", keys, 1) || uib_get_opt(ctx, opts, "columns", &cv) || uib_length(ctx, argv[1], &count) || count > 256) {
        JS_FreeValue(ctx, cv);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "dyna:ui: keyValue holds at most 256 entries");
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(cv)) {
        if (JS_IsNumber(cv)) {
            double d;
            int rc = uib_num(ctx, cv, "keyValue columns", 1, 8, &d);
            JS_FreeValue(ctx, cv);
            if (rc || d != floor(d)) {
                if (!JS_HasException(ctx))
                    JS_ThrowRangeError(ctx, "dyna:ui: keyValue columns is 1..8 or \"auto\"");
                return JS_EXCEPTION;
            }
            cols = (int)d;
        } else if (JS_IsString(cv)) {
            const char* cs = dyn_nat_cstring_nonul(ctx, cv, "dyna:ui keyValue columns");
            JS_FreeValue(ctx, cv);
            if (!cs)
                return JS_EXCEPTION;
            if (strcmp(cs, "auto")) {
                JS_FreeCString(ctx, cs);
                return JS_ThrowTypeError(ctx, "dyna:ui: keyValue columns is 1..8 or \"auto\"");
            }
            JS_FreeCString(ctx, cs);
        } else {
            JS_FreeValue(ctx, cv);
            return JS_ThrowTypeError(ctx, "dyna:ui: keyValue columns is 1..8 or \"auto\"");
        }
    }
    if (uib_str(ctx, argv[0], "keyValue label", &label, &ln))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "keyValue");
    if (!u) {
        JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    if (cols == 0) {
        dyn_ui_id key = dyn_ui_id_of(u->ui, label, ln);
        dyn_ui_rect prev;
        double lw = ((double)u->w - (double)u->insets_px[0] - (double)u->insets_px[2]) / (double)u->scale;
        double lh = (double)u->h / (double)u->scale;
        double avail = lw;
        if (dyn_ui_box(u->ui, key, &prev) && prev.w > 0 && prev.w <= (float)u->w)
            avail = (double)prev.w / (double)u->scale;
        if (avail < 340.0)
            cols = 1;
        else if (avail < 620.0 || lh < 480.0 || (count == 4 && avail < 720.0))
            cols = 2;
        else
            cols = 3;
    }
    if (count > 32) {
        items = dyn_nat_malloc((size_t)count * sizeof(*items));
        if (!items) {
            JS_FreeCString(ctx, label);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    for (i = 0; i < count; i++) {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        JSValue e = (JS_GetFastArray(ctx, argv[1], &fa, &fc) && (uint64_t)i < (uint64_t)fc) ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
        JSValue kv = JS_UNDEFINED, vv = JS_UNDEFINED, bv = JS_UNDEFINED;
        uint32_t bcol = 0;
        int bad;
        memset(&items[i], 0, sizeof(items[i]));
        if (JS_IsException(e))
            goto fail;
        bad = !JS_IsObject(e) || uib_check_opts(ctx, e, "keyValue item", ikeys, 4) || uib_get_opt(ctx, e, "key", &kv)
            || uib_get_opt(ctx, e, "value", &vv) || uib_get_opt(ctx, e, "badge", &bv) || uib_opt_color(ctx, e, "badgeColor", "badgeColor", &bcol);
        JS_FreeValue(ctx, e);
        if (!bad) {
            items[i].key = uib_keep(ctx, u, kv, &items[i].key_n);
            items[i].val = items[i].key ? uib_keep(ctx, u, vv, &items[i].val_n) : NULL;
            bad = !items[i].key || !items[i].val;
        }
        if (!bad && !JS_IsUndefined(bv)) {
            items[i].badge = uib_keep(ctx, u, bv, &items[i].badge_n);
            bad = !items[i].badge;
        }
        items[i].badge_color = bcol;
        JS_FreeValue(ctx, kv);
        JS_FreeValue(ctx, vv);
        JS_FreeValue(ctx, bv);
        if (bad) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:ui: keyValue entries are { key, value, badge?, badgeColor? }");
            goto fail;
        }
    }
    dyn_ui_w_key_value(u->ui, label, ln, items, (int)count, cols);
    if (items != items_s)
        dyn_nat_free(items);
    JS_FreeCString(ctx, label);
    return JS_UNDEFINED;
fail:
    if (items != items_s)
        dyn_nat_free(items);
    JS_FreeCString(ctx, label);
    return JS_EXCEPTION;
}

JSValue uib_progress_ring(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "size", "thickness", "color", "label" };
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    double f = 0, sz = 0, th = 0;
    uint32_t col = 0;
    const char* lab = NULL;
    size_t ln = 0;
    uib* u;
    if (argc < 1 || uib_value(ctx, argv[0], "progressRing fraction", &f) || uib_check_opts(ctx, opts, "progressRing", keys, 4)
        || uib_opt_num(ctx, opts, "size", "progressRing size", 12, 512, &sz) || uib_opt_num(ctx, opts, "thickness", "progressRing thickness", 1, 64, &th)
        || uib_opt_color(ctx, opts, "color", "progressRing color", &col) || uib_opt_str(ctx, opts, "label", "progressRing label", &lab, &ln)) {
        if (lab)
            JS_FreeCString(ctx, lab);
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "dyna:ui: progressRing(fraction, opts?)");
    }
    u = uib_in_frame(ctx, this_val, "progressRing");
    if (!u) {
        if (lab)
            JS_FreeCString(ctx, lab);
        return JS_EXCEPTION;
    }
    dyn_ui_w_progress_ring(u->ui, f, uib_px(u, sz), uib_px(u, th), col, lab, ln);
    if (lab)
        JS_FreeCString(ctx, lab);
    return JS_UNDEFINED;
}

JSValue uib_kbd(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    uib* u;
    if (uib_str(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "kbd", &s, &n))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "kbd");
    if (u)
        dyn_ui_w_kbd(u->ui, s, n, u->platform == UIB_PLAT_MACOS || u->platform == UIB_PLAT_IOS);
    JS_FreeCString(ctx, s);
    return u ? JS_UNDEFINED : JS_EXCEPTION;
}

JSValue uib_list_item(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "subtitle", "icon", "avatar", "trailing", "badge", "badgeColor", "chevron", "selected", "disabled", "width" };
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    const char *title = NULL, *sub = NULL, *av = NULL, *trail = NULL, *badge = NULL;
    size_t tn = 0, sn = 0, avn = 0, trn = 0, bn = 0;
    uint32_t icon = 0, bcol = 0;
    int chevron = 0, selected = 0, disabled = 0, r;
    dyn_ui_size w = { DYN_UI_GROW, 1, 0, 0 };
    JSValue iv = JS_UNDEFINED, wv = JS_UNDEFINED;
    uib* u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:ui: listItem(title, opts?)");
    if (uib_check_opts(ctx, opts, "listItem", keys, (int)countof(keys)) || uib_opt_str(ctx, opts, "subtitle", "listItem subtitle", &sub, &sn)
        || uib_opt_str(ctx, opts, "avatar", "listItem avatar", &av, &avn) || uib_opt_str(ctx, opts, "trailing", "listItem trailing", &trail, &trn)
        || uib_opt_str(ctx, opts, "badge", "listItem badge", &badge, &bn) || uib_opt_color(ctx, opts, "badgeColor", "listItem badgeColor", &bcol)
        || uib_opt_bool(ctx, opts, "chevron", &chevron) || uib_opt_bool(ctx, opts, "selected", &selected)
        || uib_opt_bool(ctx, opts, "disabled", &disabled) || uib_get_opt(ctx, opts, "icon", &iv) || uib_get_opt(ctx, opts, "width", &wv))
        goto fail;
    if (uib_size_val(ctx, wv, "listItem width", &w))
        goto fail;
    JS_FreeValue(ctx, wv);
    wv = JS_UNDEFINED;
    if (uib_str(ctx, argv[0], "listItem title", &title, &tn))
        goto fail;
    u = uib_in_frame(ctx, this_val, "listItem");
    if (!u || (!JS_IsUndefined(iv) && uib_handle(ctx, u, iv, &icon)))
        goto fail;
    JS_FreeValue(ctx, iv);
    uib_scale_size(u, &w);
    r = dyn_ui_w_list_item(u->ui, title, tn, sub, sn, icon, av, avn, trail, trn, badge, bn, bcol, chevron, selected, disabled, w);
    JS_FreeCString(ctx, title);
    if (sub)
        JS_FreeCString(ctx, sub);
    if (av)
        JS_FreeCString(ctx, av);
    if (trail)
        JS_FreeCString(ctx, trail);
    if (badge)
        JS_FreeCString(ctx, badge);
    return JS_NewBool(ctx, r);
fail:
    JS_FreeValue(ctx, iv);
    JS_FreeValue(ctx, wv);
    if (title)
        JS_FreeCString(ctx, title);
    if (sub)
        JS_FreeCString(ctx, sub);
    if (av)
        JS_FreeCString(ctx, av);
    if (trail)
        JS_FreeCString(ctx, trail);
    if (badge)
        JS_FreeCString(ctx, badge);
    return JS_EXCEPTION;
}

JSValue uib_status_dot(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "kind", "color", "pulse", "size" };
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    const char *label = NULL, *ks = NULL;
    size_t ln = 0, kn = 0;
    int kind = DYN_UI_STATUS_ONLINE, pulse = 0;
    uint32_t col = 0;
    double sz = 0;
    uib* u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:ui: statusDot(label, opts?)");
    if (uib_check_opts(ctx, opts, "statusDot", keys, 4) || uib_opt_str(ctx, opts, "kind", "statusDot kind", &ks, &kn)
        || uib_opt_color(ctx, opts, "color", "statusDot color", &col) || uib_opt_bool(ctx, opts, "pulse", &pulse)
        || uib_opt_num(ctx, opts, "size", "statusDot size", 4, 64, &sz)) {
        if (ks)
            JS_FreeCString(ctx, ks);
        return JS_EXCEPTION;
    }
    if (ks) {
        int ok = 1;
        if (!strcmp(ks, "online"))
            kind = DYN_UI_STATUS_ONLINE;
        else if (!strcmp(ks, "busy"))
            kind = DYN_UI_STATUS_BUSY;
        else if (!strcmp(ks, "away"))
            kind = DYN_UI_STATUS_AWAY;
        else if (!strcmp(ks, "offline"))
            kind = DYN_UI_STATUS_OFFLINE;
        else if (!strcmp(ks, "info"))
            kind = DYN_UI_STATUS_INFO;
        else if (!strcmp(ks, "warning"))
            kind = DYN_UI_STATUS_WARNING;
        else if (!strcmp(ks, "error"))
            kind = DYN_UI_STATUS_ERROR;
        else
            ok = 0;
        JS_FreeCString(ctx, ks);
        if (!ok)
            return JS_ThrowTypeError(ctx, "dyna:ui: statusDot kind is \"online\", \"busy\", \"away\", \"offline\", \"info\", \"warning\" or \"error\"");
    }
    if (uib_str(ctx, argv[0], "statusDot label", &label, &ln))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "statusDot");
    if (!u) {
        JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    dyn_ui_w_status_dot(u->ui, label, ln, kind, col, pulse, uib_px(u, sz));
    JS_FreeCString(ctx, label);
    return JS_UNDEFINED;
}

JSValue uib_avatar_group(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "max", "size" };
    static const char* const ikeys[] = { "name", "image" };
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    double max_v = 5, sz = 0;
    int64_t count = 0, i;
    dyn_ui_avatar_item items[64];
    uib* u;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:ui: avatarGroup(items, opts?)");
    if (uib_check_opts(ctx, opts, "avatarGroup", keys, 2) || uib_opt_num(ctx, opts, "max", "avatarGroup max", 1, 64, &max_v)
        || uib_opt_num(ctx, opts, "size", "avatarGroup size", 14, 128, &sz) || uib_length(ctx, argv[0], &count) || count > 64) {
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "dyna:ui: avatarGroup holds at most 64 items");
        return JS_EXCEPTION;
    }
    if (max_v != floor(max_v))
        return JS_ThrowRangeError(ctx, "dyna:ui: avatarGroup max is an integer");
    u = uib_in_frame(ctx, this_val, "avatarGroup");
    if (!u)
        return JS_EXCEPTION;
    for (i = 0; i < count; i++) {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        JSValue e = (JS_GetFastArray(ctx, argv[0], &fa, &fc) && (uint64_t)i < (uint64_t)fc) ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
        items[i].name = NULL;
        items[i].name_n = 0;
        items[i].image = 0;
        if (JS_IsException(e))
            return JS_EXCEPTION;
        if (JS_IsString(e)) {
            items[i].name = uib_keep(ctx, u, e, &items[i].name_n);
            JS_FreeValue(ctx, e);
            if (!items[i].name)
                return JS_EXCEPTION;
        } else if (JS_IsObject(e)) {
            JSValue nv = JS_UNDEFINED, iv = JS_UNDEFINED;
            int bad = uib_check_opts(ctx, e, "avatarGroup item", ikeys, 2) || uib_get_opt(ctx, e, "name", &nv) || uib_get_opt(ctx, e, "image", &iv);
            JS_FreeValue(ctx, e);
            if (!bad) {
                items[i].name = uib_keep(ctx, u, nv, &items[i].name_n);
                bad = !items[i].name;
            }
            if (!bad && !JS_IsUndefined(iv))
                bad = uib_handle(ctx, u, iv, &items[i].image);
            JS_FreeValue(ctx, nv);
            JS_FreeValue(ctx, iv);
            if (bad)
                return JS_EXCEPTION;
        } else {
            JS_FreeValue(ctx, e);
            return JS_ThrowTypeError(ctx, "dyna:ui: avatarGroup items are strings or { name, image? }");
        }
    }
    dyn_ui_w_avatar_group(u->ui, items, (int)count, (int)max_v, uib_px(u, sz));
    return JS_UNDEFINED;
}

JSValue uib_button_group(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "vertical", "width" };
    static const char* const ikeys[] = { "label", "icon", "active", "disabled" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char* label = NULL;
    size_t ln = 0;
    int vert = 0, clicked;
    dyn_ui_size w = { DYN_UI_FIT, 0, 0, 0 };
    JSValue wv = JS_UNDEFINED;
    int64_t count = 0, i;
    dyn_ui_btn_item items[32];
    uib* u;
    if (argc < 2 || !JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:ui: buttonGroup(label, items, opts?)");
    if (uib_check_opts(ctx, opts, "buttonGroup", keys, 2) || uib_opt_bool(ctx, opts, "vertical", &vert) || uib_get_opt(ctx, opts, "width", &wv)
        || uib_length(ctx, argv[1], &count) || count > 32) {
        JS_FreeValue(ctx, wv);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "dyna:ui: buttonGroup holds at most 32 buttons");
        return JS_EXCEPTION;
    }
    if (uib_size_val(ctx, wv, "buttonGroup width", &w)) {
        JS_FreeValue(ctx, wv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, wv);
    if (uib_str(ctx, argv[0], "buttonGroup label", &label, &ln))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "buttonGroup");
    if (!u) {
        JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    for (i = 0; i < count; i++) {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        JSValue e = (JS_GetFastArray(ctx, argv[1], &fa, &fc) && (uint64_t)i < (uint64_t)fc) ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
        memset(&items[i], 0, sizeof(items[i]));
        if (JS_IsException(e)) {
            JS_FreeCString(ctx, label);
            return JS_EXCEPTION;
        }
        if (JS_IsString(e)) {
            items[i].label = uib_keep(ctx, u, e, &items[i].label_n);
            JS_FreeValue(ctx, e);
            if (!items[i].label) {
                JS_FreeCString(ctx, label);
                return JS_EXCEPTION;
            }
        } else if (JS_IsObject(e)) {
            JSValue lv = JS_UNDEFINED, iv = JS_UNDEFINED;
            int bad = uib_check_opts(ctx, e, "buttonGroup item", ikeys, 4) || uib_get_opt(ctx, e, "label", &lv)
                || uib_get_opt(ctx, e, "icon", &iv) || uib_opt_bool(ctx, e, "active", &items[i].active)
                || uib_opt_bool(ctx, e, "disabled", &items[i].disabled);
            JS_FreeValue(ctx, e);
            if (!bad && !JS_IsUndefined(lv)) {
                items[i].label = uib_keep(ctx, u, lv, &items[i].label_n);
                bad = !items[i].label;
            }
            if (!bad && !JS_IsUndefined(iv))
                bad = uib_handle(ctx, u, iv, &items[i].icon);
            JS_FreeValue(ctx, lv);
            JS_FreeValue(ctx, iv);
            if (bad) {
                JS_FreeCString(ctx, label);
                return JS_EXCEPTION;
            }
        } else {
            JS_FreeValue(ctx, e);
            JS_FreeCString(ctx, label);
            return JS_ThrowTypeError(ctx, "dyna:ui: buttonGroup items are strings or { label?, icon?, active?, disabled? }");
        }
    }
    uib_scale_size(u, &w);
    clicked = dyn_ui_w_button_group(u->ui, label, ln, items, (int)count, vert, w);
    JS_FreeCString(ctx, label);
    return JS_NewInt32(ctx, clicked);
}

JSValue uib_pin_input(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "length", "mask", "numeric", "error", "help" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *label = NULL, *val = NULL, *err = NULL, *help = NULL, *out;
    size_t ln = 0, vn = 0, en = 0, hn = 0, on = 0;
    double len = 6;
    int mask = 0, numeric = 1, changed = 0;
    uib* u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ui: pinInput(label, value, opts?)");
    if (uib_check_opts(ctx, opts, "pinInput", keys, 5) || uib_opt_num(ctx, opts, "length", "pinInput length", 2, 12, &len)
        || uib_opt_bool(ctx, opts, "mask", &mask) || uib_opt_bool(ctx, opts, "numeric", &numeric)
        || uib_note_opts(ctx, opts, &err, &en, &help, &hn)) {
        uib_note_free(ctx, err, help);
        return JS_EXCEPTION;
    }
    if (len != floor(len)) {
        uib_note_free(ctx, err, help);
        return JS_ThrowRangeError(ctx, "dyna:ui: pinInput length is an integer 2..12");
    }
    if (uib_str(ctx, argv[0], "pinInput label", &label, &ln) || uib_str(ctx, argv[1], "pinInput value", &val, &vn)) {
        if (label)
            JS_FreeCString(ctx, label);
        uib_note_free(ctx, err, help);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "pinInput");
    if (!u) {
        JS_FreeCString(ctx, label);
        JS_FreeCString(ctx, val);
        uib_note_free(ctx, err, help);
        return JS_EXCEPTION;
    }
    uib_note_begin(u, en, hn);
    out = dyn_ui_w_pin_input(u->ui, label, ln, val, vn, (int)len, mask, numeric, &on, &changed);
    uib_note_end(u, err, en, help, hn);
    JS_FreeCString(ctx, label);
    uib_note_free(ctx, err, help);
    {
        JSValue ret = changed ? JS_NewStringLen(ctx, out, on) : JS_DupValue(ctx, argv[1]);
        JS_FreeCString(ctx, val);
        return ret;
    }
}

JSValue uib_segmented_bar(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "height", "legend", "total", "width" };
    static const char* const skeys[] = { "label", "value", "color" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char* label = NULL;
    size_t ln = 0;
    double h = 0, total = 0;
    int legend = 1;
    dyn_ui_size w = { DYN_UI_GROW, 1, 0, 0 };
    JSValue wv = JS_UNDEFINED;
    int64_t count = 0, i;
    dyn_ui_seg_item segs[16];
    uib* u;
    if (argc < 2 || !JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:ui: segmentedBar(label, segments, opts?)");
    if (uib_check_opts(ctx, opts, "segmentedBar", keys, 4) || uib_opt_num(ctx, opts, "height", "segmentedBar height", 4, 128, &h)
        || uib_opt_bool(ctx, opts, "legend", &legend) || uib_opt_num(ctx, opts, "total", "segmentedBar total", 0, 1e300, &total)
        || uib_get_opt(ctx, opts, "width", &wv) || uib_length(ctx, argv[1], &count) || count < 1 || count > 16) {
        JS_FreeValue(ctx, wv);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "dyna:ui: segmentedBar expects 1..16 segments");
        return JS_EXCEPTION;
    }
    if (uib_size_val(ctx, wv, "segmentedBar width", &w)) {
        JS_FreeValue(ctx, wv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, wv);
    if (uib_str(ctx, argv[0], "segmentedBar label", &label, &ln))
        return JS_EXCEPTION;
    u = uib_in_frame(ctx, this_val, "segmentedBar");
    if (!u) {
        JS_FreeCString(ctx, label);
        return JS_EXCEPTION;
    }
    for (i = 0; i < count; i++) {
        JSValue* fa = NULL;
        uint32_t fc = 0;
        JSValue e = (JS_GetFastArray(ctx, argv[1], &fa, &fc) && (uint64_t)i < (uint64_t)fc) ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
        JSValue lv = JS_UNDEFINED, vv = JS_UNDEFINED;
        int bad;
        memset(&segs[i], 0, sizeof(segs[i]));
        if (JS_IsException(e)) {
            JS_FreeCString(ctx, label);
            return JS_EXCEPTION;
        }
        bad = !JS_IsObject(e) || uib_check_opts(ctx, e, "segmentedBar segment", skeys, 3) || uib_get_opt(ctx, e, "label", &lv)
            || uib_get_opt(ctx, e, "value", &vv) || uib_opt_color(ctx, e, "color", "segment color", &segs[i].color);
        JS_FreeValue(ctx, e);
        if (!bad) {
            segs[i].label = uib_keep(ctx, u, lv, &segs[i].label_n);
            bad = !segs[i].label || uib_num(ctx, vv, "segment value", 0, 1e300, &segs[i].value);
        }
        JS_FreeValue(ctx, lv);
        JS_FreeValue(ctx, vv);
        if (bad) {
            JS_FreeCString(ctx, label);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:ui: segmentedBar segments are { label, value, color? }");
            return JS_EXCEPTION;
        }
    }
    uib_scale_size(u, &w);
    dyn_ui_w_segmented_bar(u->ui, label, ln, segs, (int)count, total, uib_px(u, h), legend, w);
    JS_FreeCString(ctx, label);
    return JS_UNDEFINED;
}

JSValue uib_copy_field(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "masked", "width", "buttonLabel", "copiedLabel" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char *label = NULL, *val = NULL, *btn = NULL, *copied = NULL;
    size_t ln = 0, vn = 0, bn = 0, cn = 0;
    int masked = 0, r;
    dyn_ui_size w = { DYN_UI_GROW, 1, 0, 0 };
    JSValue wv = JS_UNDEFINED;
    uib* u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ui: copyField(label, value, opts?)");
    if (uib_check_opts(ctx, opts, "copyField", keys, 4) || uib_opt_bool(ctx, opts, "masked", &masked)
        || uib_opt_str(ctx, opts, "buttonLabel", "copyField buttonLabel", &btn, &bn)
        || uib_opt_str(ctx, opts, "copiedLabel", "copyField copiedLabel", &copied, &cn)
        || uib_get_opt(ctx, opts, "width", &wv))
        goto fail;
    if (uib_size_val(ctx, wv, "copyField width", &w))
        goto fail;
    JS_FreeValue(ctx, wv);
    wv = JS_UNDEFINED;
    if (uib_str(ctx, argv[0], "copyField label", &label, &ln) || uib_str(ctx, argv[1], "copyField value", &val, &vn))
        goto fail;
    u = uib_in_frame(ctx, this_val, "copyField");
    if (!u)
        goto fail;
    uib_scale_size(u, &w);
    r = dyn_ui_w_copy_field(u->ui, label, ln, val, vn, masked, btn, bn, copied, cn, w);
    JS_FreeCString(ctx, label);
    JS_FreeCString(ctx, val);
    if (btn)
        JS_FreeCString(ctx, btn);
    if (copied)
        JS_FreeCString(ctx, copied);
    return JS_NewBool(ctx, r);
fail:
    JS_FreeValue(ctx, wv);
    if (label)
        JS_FreeCString(ctx, label);
    if (val)
        JS_FreeCString(ctx, val);
    if (btn)
        JS_FreeCString(ctx, btn);
    if (copied)
        JS_FreeCString(ctx, copied);
    return JS_EXCEPTION;
}

JSValue uib_sparkline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "width", "height", "color", "fill", "min", "max" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    const char* label = NULL;
    size_t ln = 0;
    double w = 0, h = 0, lo = 0, hi = 0;
    uint32_t col = 0;
    int fill = 1, count = 0;
    const double* vals = NULL;
    double* owned = NULL;
    JSClassID cid;
    uib* u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ui: sparkline(label, values, opts?)");
    if (uib_check_opts(ctx, opts, "sparkline", keys, 6) || uib_opt_num(ctx, opts, "width", "sparkline width", 16, 4096, &w)
        || uib_opt_num(ctx, opts, "height", "sparkline height", 8, 512, &h) || uib_opt_color(ctx, opts, "color", "sparkline color", &col)
        || uib_opt_bool(ctx, opts, "fill", &fill) || uib_opt_num(ctx, opts, "min", "sparkline min", -1e300, 1e300, &lo)
        || uib_opt_num(ctx, opts, "max", "sparkline max", -1e300, 1e300, &hi))
        return JS_EXCEPTION;
    cid = JS_GetClassID(argv[1]);
    if (cid != atomic_load_explicit(&uib_f64_cid, memory_order_relaxed) && cid != atomic_load_explicit(&uib_f32_cid, memory_order_relaxed)) {
        if (uib_read_f64_non_ta(ctx, argv[1], "sparkline values", UIB_MAX_CHART_PTS, &owned, &count))
            return JS_EXCEPTION;
        vals = owned;
    }
    if (uib_str(ctx, argv[0], "sparkline label", &label, &ln)) {
        dyn_nat_free(owned);
        return JS_EXCEPTION;
    }
    u = uib_in_frame(ctx, this_val, "sparkline");
    if (!u) {
        JS_FreeCString(ctx, label);
        dyn_nat_free(owned);
        return JS_EXCEPTION;
    }
    if (!owned && (cid == atomic_load_explicit(&uib_f64_cid, memory_order_relaxed) || cid == atomic_load_explicit(&uib_f32_cid, memory_order_relaxed))) {
        if (uib_read_f64_ta(ctx, argv[1], "sparkline values", UIB_MAX_CHART_PTS, &vals, &owned, &count)) {
            JS_FreeCString(ctx, label);
            return JS_EXCEPTION;
        }
    }
    dyn_ui_w_sparkline(u->ui, label, ln, vals, count, lo, hi, uib_px(u, w), uib_px(u, h), col, fill);
    dyn_nat_free(owned);
    JS_FreeCString(ctx, label);
    return JS_UNDEFINED;
}

#endif
