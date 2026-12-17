#include "canvas-int.h"
#include "cutils.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

JSClassID g_dommatrix_ro_cid = 0;
JSClassID g_dommatrix_cid = 0;
JSClassID g_dompoint_ro_cid = 0;
JSClassID g_dompoint_cid = 0;
JSClassID g_domrect_ro_cid = 0;
JSClassID g_domrect_cid = 0;
JSClassID g_domquad_cid = 0;

static int get_opt_f64(JSContext* ctx, JSValueConst obj, const char* name, double def, double* out)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, name);
    if (JS_IsException(v)) return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    int rc = JS_ToFloat64(ctx, out, v);
    JS_FreeValue(ctx, v);
    return rc;
}

static canvask_mat_t* get_mat_ptr(JSValueConst v)
{
    canvask_mat_t* m = (canvask_mat_t*)JS_GetOpaque(v, g_dommatrix_cid);
    if (!m) m = (canvask_mat_t*)JS_GetOpaque(v, g_dommatrix_ro_cid);
    return m;
}

int canvas_extract_mat(JSContext* ctx, JSValueConst val, canvask_mat_t* out)
{
    canvask_mat_identity(out);
    if (JS_IsUndefined(val) || JS_IsNull(val)) return 0;
    canvask_mat_t* mp = get_mat_ptr(val);
    if (mp) { *out = *mp; return 0; }
    if (JS_IsString(val)) {
        const char* s = JS_ToCString(ctx, val);
        if (!s) return -1;
        int rc = canvask_mat_parse_css(s, out);
        JS_FreeCString(ctx, s);
        if (rc != CANVASK_OK) {
            JS_ThrowSyntaxError(ctx, "DOMMatrix: invalid transform string");
            return -1;
        }
        return 0;
    }
    if (JS_IsArray(ctx, val)) {
        JSValue lv = JS_GetPropertyStr(ctx, val, "length");
        if (JS_IsException(lv)) return -1;
        int64_t len = 0;
        int lrc = JS_ToInt64(ctx, &len, lv);
        JS_FreeValue(ctx, lv);
        if (lrc < 0) return -1;
        if (len != 6 && len != 16) {
            JS_ThrowTypeError(ctx, "DOMMatrix: sequence must have 6 or 16 numbers");
            return -1;
        }
        double a[16];
        for (int64_t i = 0; i < len; i++) {
            JSValue el = JS_GetPropertyUint32(ctx, val, (uint32_t)i);
            if (JS_IsException(el)) return -1;
            int rc = JS_ToFloat64(ctx, &a[i], el);
            JS_FreeValue(ctx, el);
            if (rc < 0) return -1;
        }
        if (len == 6) canvask_mat_from_2d(out, a[0], a[1], a[2], a[3], a[4], a[5]);
        else { memcpy(out->m, a, sizeof(a)); out->is_2d = 0; }
        return 0;
    }
    if (JS_IsObject(val)) {
        double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
        if (get_opt_f64(ctx, val, "a", 1.0, &a) < 0) return -1;
        if (get_opt_f64(ctx, val, "b", 0.0, &b) < 0) return -1;
        if (get_opt_f64(ctx, val, "c", 0.0, &c) < 0) return -1;
        if (get_opt_f64(ctx, val, "d", 1.0, &d) < 0) return -1;
        if (get_opt_f64(ctx, val, "e", 0.0, &e) < 0) return -1;
        if (get_opt_f64(ctx, val, "f", 0.0, &f) < 0) return -1;
        double m11 = a, m12 = b, m21 = c, m22 = d, m41 = e, m42 = f;
        if (get_opt_f64(ctx, val, "m11", a, &m11) < 0) return -1;
        if (get_opt_f64(ctx, val, "m12", b, &m12) < 0) return -1;
        if (get_opt_f64(ctx, val, "m21", c, &m21) < 0) return -1;
        if (get_opt_f64(ctx, val, "m22", d, &m22) < 0) return -1;
        if (get_opt_f64(ctx, val, "m41", e, &m41) < 0) return -1;
        if (get_opt_f64(ctx, val, "m42", f, &m42) < 0) return -1;
        canvask_mat_from_2d(out, m11, m12, m21, m22, m41, m42);
        return 0;
    }
    JS_ThrowTypeError(ctx, "DOMMatrix: invalid init value");
    return -1;
}

static void mat_finalizer(JSRuntime* rt, JSValue val)
{
    canvask_mat_t* m = (canvask_mat_t*)JS_GetOpaque(val, g_dommatrix_cid);
    if (!m) m = (canvask_mat_t*)JS_GetOpaque(val, g_dommatrix_ro_cid);
    if (m) js_free_rt(rt, m);
}

static JSClassDef dommatrix_ro_cls = { "DOMMatrixReadOnly", .finalizer = mat_finalizer };
static JSClassDef dommatrix_cls = { "DOMMatrix", .finalizer = mat_finalizer };

JSValue canvas_new_dommatrix(JSContext* ctx, const canvask_mat_t* m, int readonly)
{
    JSClassID cid = readonly ? g_dommatrix_ro_cid : g_dommatrix_cid;
    JSValue obj = JS_NewObjectClass(ctx, (int)cid);
    if (JS_IsException(obj)) return obj;
    canvask_mat_t* p = (canvask_mat_t*)js_malloc(ctx, sizeof(*p));
    if (!p) { JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    *p = *m;
    JS_SetOpaque(obj, p);
    return obj;
}

static JSValue dommatrix_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv, int magic)
{
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "DOMMatrix requires 'new'");
    canvask_mat_t m;
    if (argc > 0) {
        if (canvas_extract_mat(ctx, argv[0], &m) < 0) return JS_EXCEPTION;
    } else {
        canvask_mat_identity(&m);
    }
    JSClassID cid = magic ? g_dommatrix_cid : g_dommatrix_ro_cid;
    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) return JS_EXCEPTION;
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, cid);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;
    canvask_mat_t* p = (canvask_mat_t*)js_malloc(ctx, sizeof(*p));
    if (!p) { JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    *p = m;
    JS_SetOpaque(obj, p);
    return obj;
}

static JSValue dommatrix_ro_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return dommatrix_ctor(ctx, new_target, argc, argv, 0);
}

static JSValue dommatrix_mut_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return dommatrix_ctor(ctx, new_target, argc, argv, 1);
}

static JSValue mat_get_elem(JSContext* ctx, JSValueConst this_val, int magic)
{
    canvask_mat_t* m = get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    if (magic == 16) return JS_NewBool(ctx, m->is_2d);
    if (magic == 17) return JS_NewBool(ctx, canvask_mat_is_identity(m));
    return JS_NewFloat64(ctx, m->m[magic]);
}

static JSValue mat_set_elem(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    canvask_mat_t* m = (canvask_mat_t*)JS_GetOpaque(this_val, g_dommatrix_cid);
    if (!m) return JS_ThrowTypeError(ctx, "DOMMatrix is read-only");
    double v = 0.0;
    if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
    m->m[magic] = v;
    if (magic != 0 && magic != 1 && magic != 4 && magic != 5 && magic != 12 && magic != 13)
        m->is_2d = 0;
    return JS_UNDEFINED;
}

static JSValue mat_translate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int mut)
{
    canvask_mat_t* m = mut ? (canvask_mat_t*)JS_GetOpaque(this_val, g_dommatrix_cid) : get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    double tx = 0, ty = 0, tz = 0;
    if (argc > 0 && JS_ToFloat64(ctx, &tx, argv[0]) < 0) return JS_EXCEPTION;
    if (argc > 1 && JS_ToFloat64(ctx, &ty, argv[1]) < 0) return JS_EXCEPTION;
    if (argc > 2 && JS_ToFloat64(ctx, &tz, argv[2]) < 0) return JS_EXCEPTION;
    if (mut) { canvask_mat_translate(m, tx, ty, tz); return JS_DupValue(ctx, this_val); }
    canvask_mat_t r = *m;
    canvask_mat_translate(&r, tx, ty, tz);
    return canvas_new_dommatrix(ctx, &r, 0);
}

static JSValue mat_scale(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int mut)
{
    canvask_mat_t* m = mut ? (canvask_mat_t*)JS_GetOpaque(this_val, g_dommatrix_cid) : get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    double sx = 1, sy = 1, sz = 1, ox = 0, oy = 0, oz = 0;
    if (argc > 0 && JS_ToFloat64(ctx, &sx, argv[0]) < 0) return JS_EXCEPTION;
    sy = sx;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &sy, argv[1]) < 0) return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &sz, argv[2]) < 0) return JS_EXCEPTION;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && JS_ToFloat64(ctx, &ox, argv[3]) < 0) return JS_EXCEPTION;
    if (argc > 4 && !JS_IsUndefined(argv[4]) && JS_ToFloat64(ctx, &oy, argv[4]) < 0) return JS_EXCEPTION;
    if (argc > 5 && !JS_IsUndefined(argv[5]) && JS_ToFloat64(ctx, &oz, argv[5]) < 0) return JS_EXCEPTION;
    if (mut) { canvask_mat_scale(m, sx, sy, sz, ox, oy, oz); return JS_DupValue(ctx, this_val); }
    canvask_mat_t r = *m;
    canvask_mat_scale(&r, sx, sy, sz, ox, oy, oz);
    return canvas_new_dommatrix(ctx, &r, 0);
}

static JSValue mat_rotate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int mut)
{
    canvask_mat_t* m = mut ? (canvask_mat_t*)JS_GetOpaque(this_val, g_dommatrix_cid) : get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    double rx = 0, ry = 0, rz = 0;
    if (argc == 1) {
        if (JS_ToFloat64(ctx, &rz, argv[0]) < 0) return JS_EXCEPTION;
    } else if (argc >= 2) {
        if (JS_ToFloat64(ctx, &rx, argv[0]) < 0) return JS_EXCEPTION;
        if (JS_ToFloat64(ctx, &ry, argv[1]) < 0) return JS_EXCEPTION;
        if (argc > 2 && JS_ToFloat64(ctx, &rz, argv[2]) < 0) return JS_EXCEPTION;
    }
    if (mut) { canvask_mat_rotate(m, rx, ry, rz); return JS_DupValue(ctx, this_val); }
    canvask_mat_t r = *m;
    canvask_mat_rotate(&r, rx, ry, rz);
    return canvas_new_dommatrix(ctx, &r, 0);
}

static JSValue mat_multiply(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int mut)
{
    canvask_mat_t* m = mut ? (canvask_mat_t*)JS_GetOpaque(this_val, g_dommatrix_cid) : get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    canvask_mat_t other;
    if (argc > 0) { if (canvas_extract_mat(ctx, argv[0], &other) < 0) return JS_EXCEPTION; }
    else canvask_mat_identity(&other);
    if (mut) { canvask_mat_mul(m, &other, m); return JS_DupValue(ctx, this_val); }
    canvask_mat_t r;
    canvask_mat_mul(m, &other, &r);
    return canvas_new_dommatrix(ctx, &r, 0);
}

static JSValue mat_invert(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int mut)
{
    (void)argc; (void)argv;
    canvask_mat_t* m = mut ? (canvask_mat_t*)JS_GetOpaque(this_val, g_dommatrix_cid) : get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    if (mut) { canvask_mat_invert(m, m); return JS_DupValue(ctx, this_val); }
    canvask_mat_t r;
    canvask_mat_invert(m, &r);
    return canvas_new_dommatrix(ctx, &r, 0);
}

static JSValue mat_skew(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    int mut = (magic & 2) != 0, is_y = (magic & 1) != 0;
    canvask_mat_t* m = mut ? (canvask_mat_t*)JS_GetOpaque(this_val, g_dommatrix_cid) : get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    double deg = 0;
    if (argc > 0 && JS_ToFloat64(ctx, &deg, argv[0]) < 0) return JS_EXCEPTION;
    canvask_mat_t r = *m;
    if (is_y) canvask_mat_skew_y(&r, deg); else canvask_mat_skew_x(&r, deg);
    if (mut) { *m = r; return JS_DupValue(ctx, this_val); }
    return canvas_new_dommatrix(ctx, &r, 0);
}

static JSValue mat_flip(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int is_y)
{
    (void)argc; (void)argv;
    canvask_mat_t* m = get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    canvask_mat_t r = *m;
    if (is_y) canvask_mat_flip_y(&r); else canvask_mat_flip_x(&r);
    return canvas_new_dommatrix(ctx, &r, 0);
}

static JSValue mat_to_typed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int is_f64)
{
    (void)argc; (void)argv;
    canvask_mat_t* m = get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, is_f64 ? "Float64Array" : "Float32Array");
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor)) return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) { JS_FreeValue(ctx, ctor); return JS_EXCEPTION; }
    for (uint32_t i = 0; i < 16u; i++)
        JS_SetPropertyUint32(ctx, arr, i, JS_NewFloat64(ctx, m->m[i]));
    JSValue res = JS_CallConstructor(ctx, ctor, 1, &arr);
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, ctor);
    return res;
}

static JSValue mat_to_string(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    canvask_mat_t* m = get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    char buf[512];
    canvask_mat_to_string(m, buf, sizeof(buf));
    return JS_NewString(ctx, buf);
}

static JSValue make_dompoint(JSContext* ctx, canvask_pt_t pt, int readonly);

static JSValue mat_transform_point(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    canvask_mat_t* m = get_mat_ptr(this_val);
    if (!m) return JS_ThrowTypeError(ctx, "not a DOMMatrix");
    canvask_pt_t pt = { 0, 0, 0, 1 };
    if (argc > 0 && JS_IsObject(argv[0])) {
        if (get_opt_f64(ctx, argv[0], "x", 0.0, &pt.x) < 0) return JS_EXCEPTION;
        if (get_opt_f64(ctx, argv[0], "y", 0.0, &pt.y) < 0) return JS_EXCEPTION;
        if (get_opt_f64(ctx, argv[0], "z", 0.0, &pt.z) < 0) return JS_EXCEPTION;
        if (get_opt_f64(ctx, argv[0], "w", 1.0, &pt.w) < 0) return JS_EXCEPTION;
    }
    return make_dompoint(ctx, canvask_mat_transform_pt(m, pt), 0);
}

static JSValue mat_from_matrix(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    canvask_mat_t m;
    if (argc > 0) { if (canvas_extract_mat(ctx, argv[0], &m) < 0) return JS_EXCEPTION; }
    else canvask_mat_identity(&m);
    return canvas_new_dommatrix(ctx, &m, 0);
}

static const JSCFunctionListEntry dommatrix_ro_proto[] = {
    JS_CGETSET_MAGIC_DEF("a", mat_get_elem, NULL, 0),
    JS_CGETSET_MAGIC_DEF("b", mat_get_elem, NULL, 1),
    JS_CGETSET_MAGIC_DEF("c", mat_get_elem, NULL, 4),
    JS_CGETSET_MAGIC_DEF("d", mat_get_elem, NULL, 5),
    JS_CGETSET_MAGIC_DEF("e", mat_get_elem, NULL, 12),
    JS_CGETSET_MAGIC_DEF("f", mat_get_elem, NULL, 13),
    JS_CGETSET_MAGIC_DEF("m11", mat_get_elem, NULL, 0),
    JS_CGETSET_MAGIC_DEF("m12", mat_get_elem, NULL, 1),
    JS_CGETSET_MAGIC_DEF("m13", mat_get_elem, NULL, 2),
    JS_CGETSET_MAGIC_DEF("m14", mat_get_elem, NULL, 3),
    JS_CGETSET_MAGIC_DEF("m21", mat_get_elem, NULL, 4),
    JS_CGETSET_MAGIC_DEF("m22", mat_get_elem, NULL, 5),
    JS_CGETSET_MAGIC_DEF("m23", mat_get_elem, NULL, 6),
    JS_CGETSET_MAGIC_DEF("m24", mat_get_elem, NULL, 7),
    JS_CGETSET_MAGIC_DEF("m31", mat_get_elem, NULL, 8),
    JS_CGETSET_MAGIC_DEF("m32", mat_get_elem, NULL, 9),
    JS_CGETSET_MAGIC_DEF("m33", mat_get_elem, NULL, 10),
    JS_CGETSET_MAGIC_DEF("m34", mat_get_elem, NULL, 11),
    JS_CGETSET_MAGIC_DEF("m41", mat_get_elem, NULL, 12),
    JS_CGETSET_MAGIC_DEF("m42", mat_get_elem, NULL, 13),
    JS_CGETSET_MAGIC_DEF("m43", mat_get_elem, NULL, 14),
    JS_CGETSET_MAGIC_DEF("m44", mat_get_elem, NULL, 15),
    JS_CGETSET_MAGIC_DEF("is2D", mat_get_elem, NULL, 16),
    JS_CGETSET_MAGIC_DEF("isIdentity", mat_get_elem, NULL, 17),
    JS_CFUNC_MAGIC_DEF("translate", 0, mat_translate, 0),
    JS_CFUNC_MAGIC_DEF("scale", 0, mat_scale, 0),
    JS_CFUNC_MAGIC_DEF("rotate", 0, mat_rotate, 0),
    JS_CFUNC_MAGIC_DEF("multiply", 0, mat_multiply, 0),
    JS_CFUNC_MAGIC_DEF("inverse", 0, mat_invert, 0),
    JS_CFUNC_MAGIC_DEF("skewX", 0, mat_skew, 0),
    JS_CFUNC_MAGIC_DEF("skewY", 0, mat_skew, 1),
    JS_CFUNC_MAGIC_DEF("flipX", 0, mat_flip, 0),
    JS_CFUNC_MAGIC_DEF("flipY", 0, mat_flip, 1),
    JS_CFUNC_MAGIC_DEF("toFloat32Array", 0, mat_to_typed, 0),
    JS_CFUNC_MAGIC_DEF("toFloat64Array", 0, mat_to_typed, 1),
    JS_CFUNC_DEF("transformPoint", 0, mat_transform_point),
    JS_CFUNC_DEF("toString", 0, mat_to_string),
};

static const JSCFunctionListEntry dommatrix_proto[] = {
    JS_CGETSET_MAGIC_DEF("a", mat_get_elem, mat_set_elem, 0),
    JS_CGETSET_MAGIC_DEF("b", mat_get_elem, mat_set_elem, 1),
    JS_CGETSET_MAGIC_DEF("c", mat_get_elem, mat_set_elem, 4),
    JS_CGETSET_MAGIC_DEF("d", mat_get_elem, mat_set_elem, 5),
    JS_CGETSET_MAGIC_DEF("e", mat_get_elem, mat_set_elem, 12),
    JS_CGETSET_MAGIC_DEF("f", mat_get_elem, mat_set_elem, 13),
    JS_CGETSET_MAGIC_DEF("m11", mat_get_elem, mat_set_elem, 0),
    JS_CGETSET_MAGIC_DEF("m12", mat_get_elem, mat_set_elem, 1),
    JS_CGETSET_MAGIC_DEF("m13", mat_get_elem, mat_set_elem, 2),
    JS_CGETSET_MAGIC_DEF("m14", mat_get_elem, mat_set_elem, 3),
    JS_CGETSET_MAGIC_DEF("m21", mat_get_elem, mat_set_elem, 4),
    JS_CGETSET_MAGIC_DEF("m22", mat_get_elem, mat_set_elem, 5),
    JS_CGETSET_MAGIC_DEF("m23", mat_get_elem, mat_set_elem, 6),
    JS_CGETSET_MAGIC_DEF("m24", mat_get_elem, mat_set_elem, 7),
    JS_CGETSET_MAGIC_DEF("m31", mat_get_elem, mat_set_elem, 8),
    JS_CGETSET_MAGIC_DEF("m32", mat_get_elem, mat_set_elem, 9),
    JS_CGETSET_MAGIC_DEF("m33", mat_get_elem, mat_set_elem, 10),
    JS_CGETSET_MAGIC_DEF("m34", mat_get_elem, mat_set_elem, 11),
    JS_CGETSET_MAGIC_DEF("m41", mat_get_elem, mat_set_elem, 12),
    JS_CGETSET_MAGIC_DEF("m42", mat_get_elem, mat_set_elem, 13),
    JS_CGETSET_MAGIC_DEF("m43", mat_get_elem, mat_set_elem, 14),
    JS_CGETSET_MAGIC_DEF("m44", mat_get_elem, mat_set_elem, 15),
    JS_CFUNC_MAGIC_DEF("translateSelf", 0, mat_translate, 1),
    JS_CFUNC_MAGIC_DEF("scaleSelf", 0, mat_scale, 1),
    JS_CFUNC_MAGIC_DEF("rotateSelf", 0, mat_rotate, 1),
    JS_CFUNC_MAGIC_DEF("multiplySelf", 0, mat_multiply, 1),
    JS_CFUNC_MAGIC_DEF("invertSelf", 0, mat_invert, 1),
    JS_CFUNC_MAGIC_DEF("skewXSelf", 0, mat_skew, 2),
    JS_CFUNC_MAGIC_DEF("skewYSelf", 0, mat_skew, 3),
};

static void pt_finalizer(JSRuntime* rt, JSValue val)
{
    canvask_pt_t* p = (canvask_pt_t*)JS_GetOpaque(val, g_dompoint_cid);
    if (!p) p = (canvask_pt_t*)JS_GetOpaque(val, g_dompoint_ro_cid);
    if (p) js_free_rt(rt, p);
}

static JSClassDef dompoint_ro_cls = { "DOMPointReadOnly", .finalizer = pt_finalizer };
static JSClassDef dompoint_cls = { "DOMPoint", .finalizer = pt_finalizer };

static JSValue make_dompoint(JSContext* ctx, canvask_pt_t pt, int readonly)
{
    JSClassID cid = readonly ? g_dompoint_ro_cid : g_dompoint_cid;
    JSValue obj = JS_NewObjectClass(ctx, (int)cid);
    if (JS_IsException(obj)) return obj;
    canvask_pt_t* p = (canvask_pt_t*)js_malloc(ctx, sizeof(*p));
    if (!p) { JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    *p = pt;
    JS_SetOpaque(obj, p);
    return obj;
}

static JSValue dompoint_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv, int magic)
{
    if (JS_IsUndefined(new_target)) return JS_ThrowTypeError(ctx, "DOMPoint requires 'new'");
    canvask_pt_t pt = { 0, 0, 0, 1 };
    if (argc > 0 && !JS_IsUndefined(argv[0]) && JS_ToFloat64(ctx, &pt.x, argv[0]) < 0) return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &pt.y, argv[1]) < 0) return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &pt.z, argv[2]) < 0) return JS_EXCEPTION;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && JS_ToFloat64(ctx, &pt.w, argv[3]) < 0) return JS_EXCEPTION;
    return make_dompoint(ctx, pt, !magic);
}

static JSValue dompoint_ro_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return dompoint_ctor(ctx, new_target, argc, argv, 0);
}

static JSValue dompoint_mut_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return dompoint_ctor(ctx, new_target, argc, argv, 1);
}

static JSValue pt_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    canvask_pt_t* p = (canvask_pt_t*)JS_GetOpaque(this_val, g_dompoint_cid);
    if (!p) p = (canvask_pt_t*)JS_GetOpaque(this_val, g_dompoint_ro_cid);
    if (!p) return JS_ThrowTypeError(ctx, "not a DOMPoint");
    double v = (magic == 0) ? p->x : (magic == 1) ? p->y : (magic == 2) ? p->z : p->w;
    return JS_NewFloat64(ctx, v);
}

static JSValue pt_set(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    canvask_pt_t* p = (canvask_pt_t*)JS_GetOpaque(this_val, g_dompoint_cid);
    if (!p) return JS_ThrowTypeError(ctx, "DOMPoint is read-only");
    double v = 0;
    if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
    if (magic == 0) p->x = v; else if (magic == 1) p->y = v; else if (magic == 2) p->z = v; else p->w = v;
    return JS_UNDEFINED;
}

static JSValue pt_matrix_transform(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    canvask_pt_t* p = (canvask_pt_t*)JS_GetOpaque(this_val, g_dompoint_cid);
    if (!p) p = (canvask_pt_t*)JS_GetOpaque(this_val, g_dompoint_ro_cid);
    if (!p) return JS_ThrowTypeError(ctx, "not a DOMPoint");
    canvask_mat_t m;
    if (argc > 0) { if (canvas_extract_mat(ctx, argv[0], &m) < 0) return JS_EXCEPTION; }
    else canvask_mat_identity(&m);
    return make_dompoint(ctx, canvask_mat_transform_pt(&m, *p), 0);
}

static const JSCFunctionListEntry dompoint_ro_proto[] = {
    JS_CGETSET_MAGIC_DEF("x", pt_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("y", pt_get, NULL, 1),
    JS_CGETSET_MAGIC_DEF("z", pt_get, NULL, 2),
    JS_CGETSET_MAGIC_DEF("w", pt_get, NULL, 3),
    JS_CFUNC_DEF("matrixTransform", 0, pt_matrix_transform),
};

static const JSCFunctionListEntry dompoint_proto[] = {
    JS_CGETSET_MAGIC_DEF("x", pt_get, pt_set, 0),
    JS_CGETSET_MAGIC_DEF("y", pt_get, pt_set, 1),
    JS_CGETSET_MAGIC_DEF("z", pt_get, pt_set, 2),
    JS_CGETSET_MAGIC_DEF("w", pt_get, pt_set, 3),
};

static void rect_finalizer(JSRuntime* rt, JSValue val)
{
    canvask_rect_t* r = (canvask_rect_t*)JS_GetOpaque(val, g_domrect_cid);
    if (!r) r = (canvask_rect_t*)JS_GetOpaque(val, g_domrect_ro_cid);
    if (r) js_free_rt(rt, r);
}

static JSClassDef domrect_ro_cls = { "DOMRectReadOnly", .finalizer = rect_finalizer };
static JSClassDef domrect_cls = { "DOMRect", .finalizer = rect_finalizer };

static JSValue make_domrect(JSContext* ctx, canvask_rect_t rc, int readonly)
{
    JSClassID cid = readonly ? g_domrect_ro_cid : g_domrect_cid;
    JSValue obj = JS_NewObjectClass(ctx, (int)cid);
    if (JS_IsException(obj)) return obj;
    canvask_rect_t* p = (canvask_rect_t*)js_malloc(ctx, sizeof(*p));
    if (!p) { JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    *p = rc;
    JS_SetOpaque(obj, p);
    return obj;
}

static JSValue domrect_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv, int magic)
{
    if (JS_IsUndefined(new_target)) return JS_ThrowTypeError(ctx, "DOMRect requires 'new'");
    canvask_rect_t r = { 0, 0, 0, 0 };
    if (argc > 0 && !JS_IsUndefined(argv[0]) && JS_ToFloat64(ctx, &r.x, argv[0]) < 0) return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &r.y, argv[1]) < 0) return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &r.width, argv[2]) < 0) return JS_EXCEPTION;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && JS_ToFloat64(ctx, &r.height, argv[3]) < 0) return JS_EXCEPTION;
    return make_domrect(ctx, r, !magic);
}

static JSValue domrect_ro_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return domrect_ctor(ctx, new_target, argc, argv, 0);
}

static JSValue domrect_mut_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return domrect_ctor(ctx, new_target, argc, argv, 1);
}

static JSValue rect_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    canvask_rect_t* r = (canvask_rect_t*)JS_GetOpaque(this_val, g_domrect_cid);
    if (!r) r = (canvask_rect_t*)JS_GetOpaque(this_val, g_domrect_ro_cid);
    if (!r) return JS_ThrowTypeError(ctx, "not a DOMRect");
    double v = 0;
    if (magic == 0) v = r->x;
    else if (magic == 1) v = r->y;
    else if (magic == 2) v = r->width;
    else if (magic == 3) v = r->height;
    else if (magic == 4) v = r->height < 0 ? (r->y + r->height) : r->y;
    else if (magic == 5) v = r->width < 0 ? r->x : (r->x + r->width);
    else if (magic == 6) v = r->height < 0 ? r->y : (r->y + r->height);
    else v = r->width < 0 ? (r->x + r->width) : r->x;
    return JS_NewFloat64(ctx, v);
}

static JSValue rect_set(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    canvask_rect_t* r = (canvask_rect_t*)JS_GetOpaque(this_val, g_domrect_cid);
    if (!r) return JS_ThrowTypeError(ctx, "DOMRect is read-only");
    double v = 0;
    if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
    if (magic == 0) r->x = v; else if (magic == 1) r->y = v; else if (magic == 2) r->width = v; else r->height = v;
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry domrect_ro_proto[] = {
    JS_CGETSET_MAGIC_DEF("x", rect_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("y", rect_get, NULL, 1),
    JS_CGETSET_MAGIC_DEF("width", rect_get, NULL, 2),
    JS_CGETSET_MAGIC_DEF("height", rect_get, NULL, 3),
    JS_CGETSET_MAGIC_DEF("top", rect_get, NULL, 4),
    JS_CGETSET_MAGIC_DEF("right", rect_get, NULL, 5),
    JS_CGETSET_MAGIC_DEF("bottom", rect_get, NULL, 6),
    JS_CGETSET_MAGIC_DEF("left", rect_get, NULL, 7),
};

static const JSCFunctionListEntry domrect_proto[] = {
    JS_CGETSET_MAGIC_DEF("x", rect_get, rect_set, 0),
    JS_CGETSET_MAGIC_DEF("y", rect_get, rect_set, 1),
    JS_CGETSET_MAGIC_DEF("width", rect_get, rect_set, 2),
    JS_CGETSET_MAGIC_DEF("height", rect_get, rect_set, 3),
};

static void quad_finalizer(JSRuntime* rt, JSValue val)
{
    canvask_quad_t* q = (canvask_quad_t*)JS_GetOpaque(val, g_domquad_cid);
    if (q) js_free_rt(rt, q);
}

static JSClassDef domquad_cls = { "DOMQuad", .finalizer = quad_finalizer };

static int read_pt_init(JSContext* ctx, JSValueConst v, canvask_pt_t* out)
{
    *out = (canvask_pt_t){ 0, 0, 0, 1 };
    if (JS_IsUndefined(v) || JS_IsNull(v)) return 0;
    if (!JS_IsObject(v)) return 0;
    if (get_opt_f64(ctx, v, "x", 0.0, &out->x) < 0) return -1;
    if (get_opt_f64(ctx, v, "y", 0.0, &out->y) < 0) return -1;
    if (get_opt_f64(ctx, v, "z", 0.0, &out->z) < 0) return -1;
    if (get_opt_f64(ctx, v, "w", 1.0, &out->w) < 0) return -1;
    return 0;
}

static JSValue domquad_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target)) return JS_ThrowTypeError(ctx, "DOMQuad requires 'new'");
    canvask_quad_t q;
    memset(&q, 0, sizeof(q));
    q.p1.w = q.p2.w = q.p3.w = q.p4.w = 1.0;
    if (argc > 0 && read_pt_init(ctx, argv[0], &q.p1) < 0) return JS_EXCEPTION;
    if (argc > 1 && read_pt_init(ctx, argv[1], &q.p2) < 0) return JS_EXCEPTION;
    if (argc > 2 && read_pt_init(ctx, argv[2], &q.p3) < 0) return JS_EXCEPTION;
    if (argc > 3 && read_pt_init(ctx, argv[3], &q.p4) < 0) return JS_EXCEPTION;
    JSValue obj = JS_NewObjectClass(ctx, (int)g_domquad_cid);
    if (JS_IsException(obj)) return obj;
    canvask_quad_t* qp = (canvask_quad_t*)js_malloc(ctx, sizeof(*qp));
    if (!qp) { JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    *qp = q;
    JS_SetOpaque(obj, qp);
    JS_SetPropertyStr(ctx, obj, "p1", make_dompoint(ctx, q.p1, 0));
    JS_SetPropertyStr(ctx, obj, "p2", make_dompoint(ctx, q.p2, 0));
    JS_SetPropertyStr(ctx, obj, "p3", make_dompoint(ctx, q.p3, 0));
    JS_SetPropertyStr(ctx, obj, "p4", make_dompoint(ctx, q.p4, 0));
    return obj;
}

static JSValue quad_get_bounds(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    canvask_quad_t* q = (canvask_quad_t*)JS_GetOpaque(this_val, g_domquad_cid);
    if (!q) return JS_ThrowTypeError(ctx, "not a DOMQuad");
    double xs[4] = { q->p1.x, q->p2.x, q->p3.x, q->p4.x };
    double ys[4] = { q->p1.y, q->p2.y, q->p3.y, q->p4.y };
    double mnx = xs[0], mxx = xs[0], mny = ys[0], mxy = ys[0];
    for (int i = 1; i < 4; i++) {
        if (xs[i] < mnx) mnx = xs[i];
        if (xs[i] > mxx) mxx = xs[i];
        if (ys[i] < mny) mny = ys[i];
        if (ys[i] > mxy) mxy = ys[i];
    }
    return make_domrect(ctx, (canvask_rect_t){ mnx, mny, mxx - mnx, mxy - mny }, 0);
}

static const JSCFunctionListEntry domquad_proto[] = {
    JS_CFUNC_DEF("getBounds", 0, quad_get_bounds),
};

int canvas_install_geom_globals(JSContext* ctx, JSValueConst global)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JS_NewClassID(&g_dommatrix_ro_cid);
    JS_NewClassID(&g_dommatrix_cid);
    JS_NewClassID(&g_dompoint_ro_cid);
    JS_NewClassID(&g_dompoint_cid);
    JS_NewClassID(&g_domrect_ro_cid);
    JS_NewClassID(&g_domrect_cid);
    JS_NewClassID(&g_domquad_cid);

    if (!JS_IsRegisteredClass(rt, g_dommatrix_ro_cid)) JS_NewClass(rt, g_dommatrix_ro_cid, &dommatrix_ro_cls);
    if (!JS_IsRegisteredClass(rt, g_dommatrix_cid)) JS_NewClass(rt, g_dommatrix_cid, &dommatrix_cls);
    if (!JS_IsRegisteredClass(rt, g_dompoint_ro_cid)) JS_NewClass(rt, g_dompoint_ro_cid, &dompoint_ro_cls);
    if (!JS_IsRegisteredClass(rt, g_dompoint_cid)) JS_NewClass(rt, g_dompoint_cid, &dompoint_cls);
    if (!JS_IsRegisteredClass(rt, g_domrect_ro_cid)) JS_NewClass(rt, g_domrect_ro_cid, &domrect_ro_cls);
    if (!JS_IsRegisteredClass(rt, g_domrect_cid)) JS_NewClass(rt, g_domrect_cid, &domrect_cls);
    if (!JS_IsRegisteredClass(rt, g_domquad_cid)) JS_NewClass(rt, g_domquad_cid, &domquad_cls);

    JSValue m_ro_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, m_ro_proto, dommatrix_ro_proto, countof(dommatrix_ro_proto));
    JS_SetClassProto(ctx, g_dommatrix_ro_cid, m_ro_proto);
    JSValue m_ro_ctor = JS_NewCFunction2(ctx, dommatrix_ro_ctor, "DOMMatrixReadOnly", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, m_ro_ctor, m_ro_proto);
    JS_SetPropertyStr(ctx, m_ro_ctor, "fromMatrix", JS_NewCFunction(ctx, mat_from_matrix, "fromMatrix", 0));
    JS_SetPropertyStr(ctx, global, "DOMMatrixReadOnly", m_ro_ctor);

    JSValue m_proto = JS_NewObjectProto(ctx, m_ro_proto);
    JS_SetPropertyFunctionList(ctx, m_proto, dommatrix_proto, countof(dommatrix_proto));
    JS_SetClassProto(ctx, g_dommatrix_cid, m_proto);
    JSValue m_ctor = JS_NewCFunction2(ctx, dommatrix_mut_ctor, "DOMMatrix", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, m_ctor, m_proto);
    JS_SetPropertyStr(ctx, m_ctor, "fromMatrix", JS_NewCFunction(ctx, mat_from_matrix, "fromMatrix", 0));
    JS_SetPropertyStr(ctx, global, "DOMMatrix", m_ctor);

    JSValue p_ro_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, p_ro_proto, dompoint_ro_proto, countof(dompoint_ro_proto));
    JS_SetClassProto(ctx, g_dompoint_ro_cid, p_ro_proto);
    JSValue p_ro_ctor = JS_NewCFunction2(ctx, dompoint_ro_ctor, "DOMPointReadOnly", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, p_ro_ctor, p_ro_proto);
    JS_SetPropertyStr(ctx, global, "DOMPointReadOnly", p_ro_ctor);

    JSValue p_proto = JS_NewObjectProto(ctx, p_ro_proto);
    JS_SetPropertyFunctionList(ctx, p_proto, dompoint_proto, countof(dompoint_proto));
    JS_SetClassProto(ctx, g_dompoint_cid, p_proto);
    JSValue p_ctor = JS_NewCFunction2(ctx, dompoint_mut_ctor, "DOMPoint", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, p_ctor, p_proto);
    JS_SetPropertyStr(ctx, global, "DOMPoint", p_ctor);

    JSValue r_ro_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, r_ro_proto, domrect_ro_proto, countof(domrect_ro_proto));
    JS_SetClassProto(ctx, g_domrect_ro_cid, r_ro_proto);
    JSValue r_ro_ctor = JS_NewCFunction2(ctx, domrect_ro_ctor, "DOMRectReadOnly", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, r_ro_ctor, r_ro_proto);
    JS_SetPropertyStr(ctx, global, "DOMRectReadOnly", r_ro_ctor);

    JSValue r_proto = JS_NewObjectProto(ctx, r_ro_proto);
    JS_SetPropertyFunctionList(ctx, r_proto, domrect_proto, countof(domrect_proto));
    JS_SetClassProto(ctx, g_domrect_cid, r_proto);
    JSValue r_ctor = JS_NewCFunction2(ctx, domrect_mut_ctor, "DOMRect", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, r_ctor, r_proto);
    JS_SetPropertyStr(ctx, global, "DOMRect", r_ctor);

    JSValue q_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, q_proto, domquad_proto, countof(domquad_proto));
    JS_SetClassProto(ctx, g_domquad_cid, q_proto);
    JSValue q_ctor = JS_NewCFunction2(ctx, domquad_ctor, "DOMQuad", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, q_ctor, q_proto);
    JS_SetPropertyStr(ctx, global, "DOMQuad", q_ctor);

    return 0;
}
