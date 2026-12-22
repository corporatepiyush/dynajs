#ifdef CONFIG_NATIVE_MODULE_CANVAS

#include "canvas-int.h"
#include "dyna-nat.h"
#include "cutils.h"
#include "core/dyn-canvask.h"
#include "core/dyn-imgk.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static JSClassID g_path2d_cid = 0;
static JSClassID g_imagedata_cid = 0;
static JSClassID g_grad_cid = 0;
static JSClassID g_pat_cid = 0;
static JSClassID g_tm_cid = 0;
static JSClassID g_bitmap_cid = 0;
static JSClassID g_fontface_cid = 0;
static JSClassID g_fontset_cid = 0;
static JSClassID g_ctx2d_cid = 0;
static JSClassID g_canvas_cid = 0;

static canvask_font_reg_t* g_shared_fonts = NULL;

static uint8_t* cv_alloc_rgba(uint32_t w, uint32_t h, int zero)
{
    if (w == 0u || h == 0u || w > CANVASK_MAX_DIM || h > CANVASK_MAX_DIM) return NULL;
    size_t npix = (size_t)w * h;
    if (npix > CANVASK_MAX_PIXELS || npix > SIZE_MAX / 4u) return NULL;
    size_t nb = npix * 4u;
    return zero ? (uint8_t*)calloc(1u, nb) : (uint8_t*)malloc(nb);
}

static canvask_font_reg_t* ensure_font_reg(void)
{
    if (!g_shared_fonts)
        g_shared_fonts = canvask_font_reg_new();
    return g_shared_fonts;
}

static int check_allowed_opts(JSContext* ctx, JSValueConst opts, const char* const* allowed, size_t nallowed, const char* fn)
{
    if (JS_IsUndefined(opts) || JS_IsNull(opts)) return 0;
    if (!JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    JSPropertyEnum* ptab = NULL;
    uint32_t plen = 0;
    if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, opts, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    for (uint32_t i = 0; i < plen; i++) {
        const char* k = JS_AtomToCString(ctx, ptab[i].atom);
        if (!k) { JS_FreePropertyEnum(ctx, ptab, plen); return -1; }
        int ok = 0;
        for (size_t j = 0; j < nallowed; j++) {
            if (strcmp(k, allowed[j]) == 0) { ok = 1; break; }
        }
        if (!ok) {
            JS_ThrowTypeError(ctx, "%s: unknown option '%s'", fn, k);
            JS_FreeCString(ctx, k);
            JS_FreePropertyEnum(ctx, ptab, plen);
            return -1;
        }
        JS_FreeCString(ctx, k);
    }
    JS_FreePropertyEnum(ctx, ptab, plen);
    return 0;
}

static JSValue make_u8_copy(JSContext* ctx, const uint8_t* data, size_t len)
{
    JSValue ab = JS_NewArrayBufferCopy(ctx, data, len);
    if (JS_IsException(ab)) return JS_EXCEPTION;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "Uint8Array");
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor)) { JS_FreeValue(ctx, ab); return JS_EXCEPTION; }
    JSValue res = JS_CallConstructor(ctx, ctor, 1, &ab);
    JS_FreeValue(ctx, ab);
    JS_FreeValue(ctx, ctor);
    return res;
}

static int get_arr_len(JSContext* ctx, JSValueConst arr, int64_t* out)
{
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    if (JS_IsException(lv)) return -1;
    int rc = JS_ToInt64(ctx, out, lv);
    JS_FreeValue(ctx, lv);
    return rc;
}

static JSValue resolve_promise(JSContext* ctx, JSValue val)
{
    JSValue funcs[2];
    JSValue prom = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(prom)) { JS_FreeValue(ctx, val); return JS_EXCEPTION; }
    JSValue r = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, &val);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    JS_FreeValue(ctx, val);
    if (JS_IsException(r)) { JS_FreeValue(ctx, prom); return JS_EXCEPTION; }
    JS_FreeValue(ctx, r);
    return prom;
}

static JSValue reject_promise(JSContext* ctx, JSValue err)
{
    JSValue funcs[2];
    JSValue prom = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(prom)) { JS_FreeValue(ctx, err); return JS_EXCEPTION; }
    JSValue r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, &err);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    JS_FreeValue(ctx, err);
    if (JS_IsException(r)) { JS_FreeValue(ctx, prom); return JS_EXCEPTION; }
    JS_FreeValue(ctx, r);
    return prom;
}

static JSValue make_dom_error(JSContext* ctx, const char* msg, const char* name)
{
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "DOMException");
    JS_FreeValue(ctx, global);
    if (!JS_IsException(ctor) && JS_IsFunction(ctx, ctor)) {
        JSValue args[2] = { JS_NewString(ctx, msg), JS_NewString(ctx, name) };
        if (JS_IsException(args[0]) || JS_IsException(args[1])) {
            JS_FreeValue(ctx, args[0]);
            JS_FreeValue(ctx, args[1]);
            JS_FreeValue(ctx, ctor);
            return JS_EXCEPTION;
        }
        JSValue err = JS_CallConstructor(ctx, ctor, 2, args);
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, args[1]);
        JS_FreeValue(ctx, ctor);
        if (!JS_IsException(err)) return err;
        if (JS_HasUncatchableException(ctx)) return JS_EXCEPTION;
        JS_FreeValue(ctx, JS_GetException(ctx));
    } else if (JS_IsException(ctor)) {
        if (JS_HasUncatchableException(ctx)) return JS_EXCEPTION;
        JS_FreeValue(ctx, JS_GetException(ctx));
    } else {
        JS_FreeValue(ctx, ctor);
    }
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err)) return JS_EXCEPTION;
    JSValue v_name = JS_NewString(ctx, name);
    if (JS_IsException(v_name) || JS_SetPropertyStr(ctx, err, "name", v_name) < 0) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    JSValue v_msg = JS_NewString(ctx, msg);
    if (JS_IsException(v_msg) || JS_SetPropertyStr(ctx, err, "message", v_msg) < 0) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return err;
}

static void path2d_fin(JSRuntime* rt, JSValue val)
{
    canvask_path_t* p = (canvask_path_t*)JS_GetOpaque(val, g_path2d_cid);
    if (p) { canvask_path_free(p); js_free_rt(rt, p); }
}

static JSClassDef path2d_cls = { "Path2D", .finalizer = path2d_fin };

static JSValue path2d_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target)) return JS_ThrowTypeError(ctx, "Path2D requires 'new'");
    JSValue obj = JS_NewObjectClass(ctx, (int)g_path2d_cid);
    if (JS_IsException(obj)) return obj;
    canvask_path_t* p = (canvask_path_t*)js_mallocz(ctx, sizeof(*p));
    if (!p) { JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    canvask_path_init(p);
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        canvask_path_t* other = (canvask_path_t*)JS_GetOpaque(argv[0], g_path2d_cid);
        if (other) {
            canvask_path_clone(other, p);
        } else if (JS_IsString(argv[0])) {
            const char* d = JS_ToCString(ctx, argv[0]);
            if (!d) { canvask_path_free(p); js_free(ctx, p); JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
            canvask_path_parse_svg(p, d);
            JS_FreeCString(ctx, d);
        }
    }
    JS_SetOpaque(obj, p);
    return obj;
}

static int parse_radii_arg(JSContext* ctx, JSValueConst arg, double out[4])
{
    out[0] = out[1] = out[2] = out[3] = 0.0;
    if (JS_IsUndefined(arg)) return 0;
    if (JS_IsNumber(arg)) {
        double r = 0;
        if (JS_ToFloat64(ctx, &r, arg) < 0) return -1;
        out[0] = out[1] = out[2] = out[3] = r;
        return 0;
    }
    if (JS_IsArray(ctx, arg)) {
        JSValue* fvals = NULL;
        uint32_t flen = 0u;
        int64_t len = 0;
        if (JS_GetFastArray(ctx, arg, &fvals, &flen)) {
            len = (int64_t)flen;
        } else if (get_arr_len(ctx, arg, &len) < 0) {
            return -1;
        }
        double v[4] = { 0, 0, 0, 0 };
        int64_t n = len > 4 ? 4 : len;
        for (int64_t i = 0; i < n; i++) {
            JSValue* cur_f = NULL;
            uint32_t cur_n = 0u;
            if (fvals && JS_GetFastArray(ctx, arg, &cur_f, &cur_n) && (uint64_t)i < cur_n && JS_IsNumber(cur_f[i])) {
                if (JS_ToFloat64(ctx, &v[i], cur_f[i]) < 0) return -1;
            } else {
                JSValue el = JS_GetPropertyUint32(ctx, arg, (uint32_t)i);
                if (JS_IsException(el)) return -1;
                int rc = JS_ToFloat64(ctx, &v[i], el);
                JS_FreeValue(ctx, el);
                if (rc < 0) return -1;
            }
        }
        if (len == 1) { out[0] = out[1] = out[2] = out[3] = v[0]; }
        else if (len == 2) { out[0] = out[2] = v[0]; out[1] = out[3] = v[1]; }
        else if (len == 3) { out[0] = v[0]; out[1] = out[3] = v[1]; out[2] = v[2]; }
        else if (len >= 4) { out[0] = v[0]; out[1] = v[1]; out[2] = v[2]; out[3] = v[3]; }
        return 0;
    }
    return 0;
}

static JSValue path_apply_method(JSContext* ctx, canvask_path_t* p, int magic, int argc, JSValueConst* argv)
{
    if (magic == 0) {
        double x = 0, y = 0;
        if (argc < 2 || JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0) return JS_EXCEPTION;
        canvask_path_move_to(p, x, y);
    } else if (magic == 1) {
        double x = 0, y = 0;
        if (argc < 2 || JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0) return JS_EXCEPTION;
        canvask_path_line_to(p, x, y);
    } else if (magic == 2) {
        double cpx = 0, cpy = 0, x = 0, y = 0;
        if (argc < 4 || JS_ToFloat64(ctx, &cpx, argv[0]) < 0 || JS_ToFloat64(ctx, &cpy, argv[1]) < 0
            || JS_ToFloat64(ctx, &x, argv[2]) < 0 || JS_ToFloat64(ctx, &y, argv[3]) < 0) return JS_EXCEPTION;
        canvask_path_quad_to(p, cpx, cpy, x, y);
    } else if (magic == 3) {
        double x1 = 0, y1 = 0, x2 = 0, y2 = 0, x = 0, y = 0;
        if (argc < 6 || JS_ToFloat64(ctx, &x1, argv[0]) < 0 || JS_ToFloat64(ctx, &y1, argv[1]) < 0
            || JS_ToFloat64(ctx, &x2, argv[2]) < 0 || JS_ToFloat64(ctx, &y2, argv[3]) < 0
            || JS_ToFloat64(ctx, &x, argv[4]) < 0 || JS_ToFloat64(ctx, &y, argv[5]) < 0) return JS_EXCEPTION;
        canvask_path_bezier_to(p, x1, y1, x2, y2, x, y);
    } else if (magic == 4) {
        canvask_path_close(p);
    } else if (magic == 5) {
        double x = 0, y = 0, w = 0, h = 0;
        if (argc < 4 || JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0
            || JS_ToFloat64(ctx, &w, argv[2]) < 0 || JS_ToFloat64(ctx, &h, argv[3]) < 0) return JS_EXCEPTION;
        canvask_path_rect(p, x, y, w, h);
    } else if (magic == 6) {
        double x = 0, y = 0, w = 0, h = 0, r[4] = { 0, 0, 0, 0 };
        if (argc < 4 || JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0
            || JS_ToFloat64(ctx, &w, argv[2]) < 0 || JS_ToFloat64(ctx, &h, argv[3]) < 0) return JS_EXCEPTION;
        if (argc > 4 && parse_radii_arg(ctx, argv[4], r) < 0) return JS_EXCEPTION;
        if (canvask_path_round_rect(p, x, y, w, h, r) == CANVASK_ERR_INVAL)
            return JS_ThrowRangeError(ctx, "roundRect: negative radius");
    } else if (magic == 7) {
        double cx = 0, cy = 0, r = 0, a0 = 0, a1 = 0;
        if (argc < 5 || JS_ToFloat64(ctx, &cx, argv[0]) < 0 || JS_ToFloat64(ctx, &cy, argv[1]) < 0
            || JS_ToFloat64(ctx, &r, argv[2]) < 0 || JS_ToFloat64(ctx, &a0, argv[3]) < 0
            || JS_ToFloat64(ctx, &a1, argv[4]) < 0) return JS_EXCEPTION;
        int ccw = (argc > 5) ? JS_ToBool(ctx, argv[5]) : 0;
        if (ccw < 0) return JS_EXCEPTION;
        if (canvask_path_arc(p, cx, cy, r, a0, a1, ccw) == CANVASK_ERR_INVAL)
            return JS_ThrowRangeError(ctx, "arc: negative radius");
    } else if (magic == 8) {
        double x1 = 0, y1 = 0, x2 = 0, y2 = 0, r = 0;
        if (argc < 5 || JS_ToFloat64(ctx, &x1, argv[0]) < 0 || JS_ToFloat64(ctx, &y1, argv[1]) < 0
            || JS_ToFloat64(ctx, &x2, argv[2]) < 0 || JS_ToFloat64(ctx, &y2, argv[3]) < 0
            || JS_ToFloat64(ctx, &r, argv[4]) < 0) return JS_EXCEPTION;
        if (canvask_path_arc_to(p, x1, y1, x2, y2, r) == CANVASK_ERR_INVAL)
            return JS_ThrowRangeError(ctx, "arcTo: negative radius");
    } else if (magic == 9) {
        double cx = 0, cy = 0, rx = 0, ry = 0, rot = 0, a0 = 0, a1 = 0;
        if (argc < 7 || JS_ToFloat64(ctx, &cx, argv[0]) < 0 || JS_ToFloat64(ctx, &cy, argv[1]) < 0
            || JS_ToFloat64(ctx, &rx, argv[2]) < 0 || JS_ToFloat64(ctx, &ry, argv[3]) < 0
            || JS_ToFloat64(ctx, &rot, argv[4]) < 0 || JS_ToFloat64(ctx, &a0, argv[5]) < 0
            || JS_ToFloat64(ctx, &a1, argv[6]) < 0) return JS_EXCEPTION;
        int ccw = (argc > 7) ? JS_ToBool(ctx, argv[7]) : 0;
        if (ccw < 0) return JS_EXCEPTION;
        if (canvask_path_ellipse(p, cx, cy, rx, ry, rot, a0, a1, ccw) == CANVASK_ERR_INVAL)
            return JS_ThrowRangeError(ctx, "ellipse: negative radius");
    }
    return JS_UNDEFINED;
}

static JSValue path2d_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    canvask_path_t* p = (canvask_path_t*)JS_GetOpaque2(ctx, this_val, g_path2d_cid);
    if (!p) return JS_EXCEPTION;
    return path_apply_method(ctx, p, magic, argc, argv);
}

static JSValue path2d_add_path(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    canvask_path_t* dst = (canvask_path_t*)JS_GetOpaque2(ctx, this_val, g_path2d_cid);
    if (!dst) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "addPath: path required");
    canvask_path_t* src = (canvask_path_t*)JS_GetOpaque2(ctx, argv[0], g_path2d_cid);
    if (!src) return JS_EXCEPTION;
    canvask_mat_t m;
    canvask_mat_t* mp = NULL;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (canvas_extract_mat(ctx, argv[1], &m) < 0) return JS_EXCEPTION;
        mp = &m;
    }
    canvask_path_add_path(dst, src, mp);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry path2d_proto[] = {
    JS_CFUNC_MAGIC_DEF("moveTo", 2, path2d_method, 0),
    JS_CFUNC_MAGIC_DEF("lineTo", 2, path2d_method, 1),
    JS_CFUNC_MAGIC_DEF("quadraticCurveTo", 4, path2d_method, 2),
    JS_CFUNC_MAGIC_DEF("bezierCurveTo", 6, path2d_method, 3),
    JS_CFUNC_MAGIC_DEF("closePath", 0, path2d_method, 4),
    JS_CFUNC_MAGIC_DEF("rect", 4, path2d_method, 5),
    JS_CFUNC_MAGIC_DEF("roundRect", 4, path2d_method, 6),
    JS_CFUNC_MAGIC_DEF("arc", 5, path2d_method, 7),
    JS_CFUNC_MAGIC_DEF("arcTo", 5, path2d_method, 8),
    JS_CFUNC_MAGIC_DEF("ellipse", 7, path2d_method, 9),
    JS_CFUNC_DEF("addPath", 1, path2d_add_path),
};

typedef struct {
    uint32_t width;
    uint32_t height;
} ImageDataObj;

static void imagedata_fin(JSRuntime* rt, JSValue val)
{
    ImageDataObj* d = (ImageDataObj*)JS_GetOpaque(val, g_imagedata_cid);
    if (d) js_free_rt(rt, d);
}

static JSClassDef imagedata_cls = { "ImageData", .finalizer = imagedata_fin };

static JSValue make_imagedata_obj(JSContext* ctx, uint32_t w, uint32_t h, const uint8_t* rgba_copy)
{
    if (w == 0 || h == 0 || w > CANVASK_MAX_DIM || h > CANVASK_MAX_DIM || (uint64_t)w * h > CANVASK_MAX_PIXELS)
        return JS_ThrowRangeError(ctx, "ImageData: invalid dimensions");
    size_t nbytes = (size_t)w * h * 4u;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "Uint8ClampedArray");
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor)) return JS_EXCEPTION;
    JSValue ab = JS_NewArrayBufferCopy(ctx, rgba_copy, nbytes);
    if (JS_IsException(ab)) { JS_FreeValue(ctx, ctor); return JS_EXCEPTION; }
    JSValue data = JS_CallConstructor(ctx, ctor, 1, &ab);
    JS_FreeValue(ctx, ab);
    JS_FreeValue(ctx, ctor);
    if (JS_IsException(data)) return JS_EXCEPTION;

    JSValue obj = JS_NewObjectClass(ctx, (int)g_imagedata_cid);
    if (JS_IsException(obj)) { JS_FreeValue(ctx, data); return JS_EXCEPTION; }
    ImageDataObj* d = (ImageDataObj*)js_mallocz(ctx, sizeof(*d));
    if (!d) { JS_FreeValue(ctx, data); JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    d->width = w;
    d->height = h;
    JS_SetOpaque(obj, d);
    JS_DefinePropertyValueStr(ctx, obj, "data", data, JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(ctx, obj, "width", JS_NewUint32(ctx, w), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(ctx, obj, "height", JS_NewUint32(ctx, h), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(ctx, obj, "colorSpace", JS_NewString(ctx, "srgb"), JS_PROP_ENUMERABLE);
    return obj;
}

static JSValue imagedata_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target)) return JS_ThrowTypeError(ctx, "ImageData requires 'new'");
    if (argc < 2) return JS_ThrowTypeError(ctx, "ImageData requires at least 2 arguments");
    size_t blen = 0;
    size_t boff = 0, bpe = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[0], &boff, &blen, &bpe);
    if (!JS_IsException(ab)) {
        uint32_t w = 0, h = 0;
        if (JS_ToUint32(ctx, &w, argv[1]) < 0 || w == 0u) {
            JS_FreeValue(ctx, ab);
            return JS_ThrowRangeError(ctx, "ImageData: invalid width");
        }
        if (blen % 4u != 0u || (blen / 4u) % w != 0u) {
            JS_FreeValue(ctx, ab);
            return JS_ThrowRangeError(ctx, "ImageData: data length mismatch");
        }
        h = (uint32_t)((blen / 4u) / w);
        if (argc > 2 && !JS_IsUndefined(argv[2])) {
            uint32_t gh = 0;
            if (JS_ToUint32(ctx, &gh, argv[2]) < 0 || gh != h) {
                JS_FreeValue(ctx, ab);
                return JS_ThrowRangeError(ctx, "ImageData: height mismatch");
            }
        }
        JS_FreeValue(ctx, ab);
        JSValue obj = JS_NewObjectClass(ctx, (int)g_imagedata_cid);
        if (JS_IsException(obj)) return JS_EXCEPTION;
        ImageDataObj* d = (ImageDataObj*)js_mallocz(ctx, sizeof(*d));
        if (!d) { JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
        d->width = w; d->height = h;
        JS_SetOpaque(obj, d);
        JS_DefinePropertyValueStr(ctx, obj, "data", JS_DupValue(ctx, argv[0]), JS_PROP_ENUMERABLE);
        JS_DefinePropertyValueStr(ctx, obj, "width", JS_NewUint32(ctx, w), JS_PROP_ENUMERABLE);
        JS_DefinePropertyValueStr(ctx, obj, "height", JS_NewUint32(ctx, h), JS_PROP_ENUMERABLE);
        JS_DefinePropertyValueStr(ctx, obj, "colorSpace", JS_NewString(ctx, "srgb"), JS_PROP_ENUMERABLE);
        return obj;
    }
    if (JS_HasUncatchableException(ctx)) return JS_EXCEPTION;
    JS_FreeValue(ctx, JS_GetException(ctx));

    uint32_t w = 0, h = 0;
    if (JS_ToUint32(ctx, &w, argv[0]) < 0 || JS_ToUint32(ctx, &h, argv[1]) < 0) return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > CANVASK_MAX_DIM || h > CANVASK_MAX_DIM || (uint64_t)w * h > CANVASK_MAX_PIXELS)
        return JS_ThrowRangeError(ctx, "ImageData: invalid dimensions");
    size_t nbytes = (size_t)w * h * 4u;
    uint8_t* zeros = (uint8_t*)calloc(1u, nbytes);
    if (!zeros) return JS_ThrowOutOfMemory(ctx);
    JSValue res = make_imagedata_obj(ctx, w, h, zeros);
    free(zeros);
    return res;
}

static void grad_fin(JSRuntime* rt, JSValue val)
{
    canvask_grad_t* g = (canvask_grad_t*)JS_GetOpaque(val, g_grad_cid);
    if (g) js_free_rt(rt, g);
}
static JSClassDef grad_cls = { "CanvasGradient", .finalizer = grad_fin };

static JSValue grad_add_stop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    canvask_grad_t* g = (canvask_grad_t*)JS_GetOpaque2(ctx, this_val, g_grad_cid);
    if (!g) return JS_EXCEPTION;
    if (argc < 2) return JS_ThrowTypeError(ctx, "addColorStop requires 2 arguments");
    double off = 0;
    if (JS_ToFloat64(ctx, &off, argv[0]) < 0) return JS_EXCEPTION;
    if (!isfinite(off) || off < 0.0 || off > 1.0)
        return JS_ThrowRangeError(ctx, "addColorStop: offset out of [0, 1]");
    const char* cs = JS_ToCString(ctx, argv[1]);
    if (!cs) return JS_EXCEPTION;
    canvask_rgba_t c;
    int rc = canvask_parse_color(cs, &c);
    JS_FreeCString(ctx, cs);
    if (rc != CANVASK_OK) return JS_ThrowSyntaxError(ctx, "addColorStop: invalid color");
    if (g->nstops >= CANVASK_MAX_STOPS) return JS_ThrowRangeError(ctx, "addColorStop: too many stops");
    size_t pos = g->nstops;
    while (pos > 0 && g->stops[pos - 1u].offset > off) {
        g->stops[pos] = g->stops[pos - 1u];
        pos--;
    }
    g->stops[pos].offset = off;
    g->stops[pos].color = c;
    g->nstops++;
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry grad_proto[] = {
    JS_CFUNC_DEF("addColorStop", 2, grad_add_stop),
};

static void pat_fin(JSRuntime* rt, JSValue val)
{
    canvask_pattern_t* p = (canvask_pattern_t*)JS_GetOpaque(val, g_pat_cid);
    if (p) { free(p->rgba); js_free_rt(rt, p); }
}
static JSClassDef pat_cls = { "CanvasPattern", .finalizer = pat_fin };

static JSValue pat_set_transform(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    canvask_pattern_t* p = (canvask_pattern_t*)JS_GetOpaque2(ctx, this_val, g_pat_cid);
    if (!p) return JS_EXCEPTION;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (canvas_extract_mat(ctx, argv[0], &p->transform) < 0) return JS_EXCEPTION;
    } else {
        canvask_mat_identity(&p->transform);
    }
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry pat_proto[] = {
    JS_CFUNC_DEF("setTransform", 0, pat_set_transform),
};

static JSClassDef tm_cls = { "TextMetrics" };

typedef struct {
    uint8_t* rgba;
    uint32_t width;
    uint32_t height;
    int closed;
} ImageBitmapObj;

static void bitmap_fin(JSRuntime* rt, JSValue val)
{
    ImageBitmapObj* b = (ImageBitmapObj*)JS_GetOpaque(val, g_bitmap_cid);
    if (b) { free(b->rgba); js_free_rt(rt, b); }
}
static JSClassDef bitmap_cls = { "ImageBitmap", .finalizer = bitmap_fin };

static JSValue make_bitmap(JSContext* ctx, uint32_t w, uint32_t h, uint8_t* premul_owned)
{
    JSValue obj = JS_NewObjectClass(ctx, (int)g_bitmap_cid);
    if (JS_IsException(obj)) { free(premul_owned); return JS_EXCEPTION; }
    ImageBitmapObj* b = (ImageBitmapObj*)js_mallocz(ctx, sizeof(*b));
    if (!b) { free(premul_owned); JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    b->rgba = premul_owned;
    b->width = w;
    b->height = h;
    JS_SetOpaque(obj, b);
    return obj;
}

static JSValue bitmap_get_dim(JSContext* ctx, JSValueConst this_val, int magic)
{
    ImageBitmapObj* b = (ImageBitmapObj*)JS_GetOpaque2(ctx, this_val, g_bitmap_cid);
    if (!b) return JS_EXCEPTION;
    if (b->closed) return JS_NewUint32(ctx, 0);
    return JS_NewUint32(ctx, magic ? b->height : b->width);
}

static JSValue bitmap_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    ImageBitmapObj* b = (ImageBitmapObj*)JS_GetOpaque2(ctx, this_val, g_bitmap_cid);
    if (!b) return JS_EXCEPTION;
    free(b->rgba);
    b->rgba = NULL;
    b->width = 0;
    b->height = 0;
    b->closed = 1;
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry bitmap_proto[] = {
    JS_CGETSET_MAGIC_DEF("width", bitmap_get_dim, NULL, 0),
    JS_CGETSET_MAGIC_DEF("height", bitmap_get_dim, NULL, 1),
    JS_CFUNC_DEF("close", 0, bitmap_close),
};

typedef struct {
    char family[64];
    char weight_str[32];
    char style_str[32];
    int weight;
    int italic;
    uint8_t* data;
    size_t len;
    int loaded;
} FontFaceObj;

static void fontface_fin(JSRuntime* rt, JSValue val)
{
    FontFaceObj* f = (FontFaceObj*)JS_GetOpaque(val, g_fontface_cid);
    if (f) { free(f->data); js_free_rt(rt, f); }
}
static JSClassDef fontface_cls = { "FontFace", .finalizer = fontface_fin };

static JSValue fontface_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target)) return JS_ThrowTypeError(ctx, "FontFace requires 'new'");
    if (argc < 2) return JS_ThrowTypeError(ctx, "FontFace requires family and source");
    const char* fam = JS_ToCString(ctx, argv[0]);
    if (!fam) return JS_EXCEPTION;
    FontFaceObj* f = (FontFaceObj*)js_mallocz(ctx, sizeof(*f));
    if (!f) { JS_FreeCString(ctx, fam); return JS_EXCEPTION; }
    snprintf(f->family, sizeof(f->family), "%s", fam);
    JS_FreeCString(ctx, fam);
    snprintf(f->weight_str, sizeof(f->weight_str), "normal");
    snprintf(f->style_str, sizeof(f->style_str), "normal");
    f->weight = 400;

    size_t len = 0;
    uint8_t* ab = JS_GetArrayBuffer(ctx, &len, argv[1]);
    if (!ab) {
        size_t boff = 0, blen = 0, bpe = 0;
        JSValue buf = JS_GetTypedArrayBuffer(ctx, argv[1], &boff, &blen, &bpe);
        if (!JS_IsException(buf)) {
            uint8_t* raw = JS_GetArrayBuffer(ctx, &len, buf);
            if (raw && blen > 0) {
                f->data = (uint8_t*)malloc(blen);
                if (f->data) { memcpy(f->data, raw + boff, blen); f->len = blen; }
            }
            JS_FreeValue(ctx, buf);
        } else {
            if (JS_HasUncatchableException(ctx)) { js_free(ctx, f); return JS_EXCEPTION; }
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
    } else if (len > 0) {
        f->data = (uint8_t*)malloc(len);
        if (f->data) { memcpy(f->data, ab, len); f->len = len; }
    }

    JSValue obj = JS_NewObjectClass(ctx, (int)g_fontface_cid);
    if (JS_IsException(obj)) { free(f->data); js_free(ctx, f); return JS_EXCEPTION; }
    JS_SetOpaque(obj, f);
    JS_SetPropertyStr(ctx, obj, "family", JS_NewString(ctx, f->family));
    JS_SetPropertyStr(ctx, obj, "weight", JS_NewString(ctx, f->weight_str));
    JS_SetPropertyStr(ctx, obj, "style", JS_NewString(ctx, f->style_str));
    JS_SetPropertyStr(ctx, obj, "status", JS_NewString(ctx, "unloaded"));
    return obj;
}

static JSValue fontface_load(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    FontFaceObj* f = (FontFaceObj*)JS_GetOpaque2(ctx, this_val, g_fontface_cid);
    if (!f) return JS_EXCEPTION;
    if (f->loaded)
        return resolve_promise(ctx, JS_DupValue(ctx, this_val));
    if (f->data && f->len > 16u
        && canvask_font_reg_add(ensure_font_reg(), f->family, f->data, f->len, f->weight, f->italic) == CANVASK_OK) {
        f->loaded = 1;
        JSValue st = JS_NewString(ctx, "loaded");
        if (JS_IsException(st) || JS_SetPropertyStr(ctx, this_val, "status", st) < 0)
            return JS_EXCEPTION;
        return resolve_promise(ctx, JS_DupValue(ctx, this_val));
    }
    JSValue st = JS_NewString(ctx, "error");
    if (JS_IsException(st) || JS_SetPropertyStr(ctx, this_val, "status", st) < 0)
        return JS_EXCEPTION;
    JSValue err = make_dom_error(ctx, "FontFace.load: invalid or unparseable font data", "NetworkError");
    if (JS_IsException(err)) return JS_EXCEPTION;
    return reject_promise(ctx, err);
}

static const JSCFunctionListEntry fontface_proto[] = {
    JS_CFUNC_DEF("load", 0, fontface_load),
};

static JSClassDef fontset_cls = { "FontFaceSet" };

static JSValue fontset_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    if (argc < 1) return JS_ThrowTypeError(ctx, "FontFaceSet.add requires FontFace");
    FontFaceObj* f = (FontFaceObj*)JS_GetOpaque2(ctx, argv[0], g_fontface_cid);
    if (!f) return JS_EXCEPTION;
    if (f->data && f->len > 16u && !f->loaded) {
        if (canvask_font_reg_add(ensure_font_reg(), f->family, f->data, f->len, f->weight, f->italic) == CANVASK_OK) {
            f->loaded = 1;
            JS_SetPropertyStr(ctx, argv[0], "status", JS_NewString(ctx, "loaded"));
        }
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue fontset_check(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1) return JS_NewBool(ctx, 0);
    const char* fs = JS_ToCString(ctx, argv[0]);
    if (!fs) return JS_EXCEPTION;
    canvask_font_desc_t fd;
    int rc = canvask_parse_font(fs, &fd);
    JS_FreeCString(ctx, fs);
    if (rc != CANVASK_OK) return JS_NewBool(ctx, 0);
    return JS_NewBool(ctx, canvask_font_reg_has(ensure_font_reg(), fd.family));
}

static JSValue fontset_load(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val; (void)argc; (void)argv;
    return resolve_promise(ctx, JS_NewArray(ctx));
}

static JSValue fontset_ready(JSContext* ctx, JSValueConst this_val)
{
    return resolve_promise(ctx, JS_DupValue(ctx, this_val));
}

static const JSCFunctionListEntry fontset_proto[] = {
    JS_CFUNC_DEF("add", 1, fontset_add),
    JS_CFUNC_DEF("check", 1, fontset_check),
    JS_CFUNC_DEF("load", 1, fontset_load),
    JS_CGETSET_DEF("ready", fontset_ready, NULL),
};

typedef struct CanvasObj CanvasObj;

typedef struct {
    JSValue fill_style_val;
    JSValue stroke_style_val;
    canvask_rgba_t fill_color;
    canvask_rgba_t stroke_color;
    char filter_str[256];
} Ctx2DJsState;

typedef struct {
    CanvasObj* owner;
    JSValue owner_val;
    JSValue fill_style_val;
    JSValue stroke_style_val;
    canvask_rgba_t fill_color;
    canvask_rgba_t stroke_color;
    char filter_str[256];
    // Owned by Ctx2DObj; each active slot holds dup'd fill_style_val/stroke_style_val freed on restore, reset, or fin.
    Ctx2DJsState* js_stack;
    size_t js_stack_len;
    size_t js_stack_cap;
} Ctx2DObj;

struct CanvasObj {
    canvask_surface_t surf;
    JSValue ctx2d_val;
    int has_ctx2d;
};

static void ctx2d_clear_js_stack_rt(JSRuntime* rt, Ctx2DObj* c)
{
    Ctx2DJsState* stack = c->js_stack;
    size_t n = c->js_stack_len;
    for (size_t i = 0; i < n; i++) {
        JS_FreeValueRT(rt, stack[i].fill_style_val);
        JS_FreeValueRT(rt, stack[i].stroke_style_val);
    }
    c->js_stack_len = 0;
}

static void ctx2d_reset_js_state(JSContext* ctx, Ctx2DObj* c)
{
    ctx2d_clear_js_stack_rt(JS_GetRuntime(ctx), c);
    c->fill_color = (canvask_rgba_t){ 0, 0, 0, 255 };
    c->stroke_color = (canvask_rgba_t){ 0, 0, 0, 255 };
    JS_FreeValue(ctx, c->fill_style_val);
    JS_FreeValue(ctx, c->stroke_style_val);
    c->fill_style_val = JS_UNDEFINED;
    c->stroke_style_val = JS_UNDEFINED;
    snprintf(c->filter_str, sizeof(c->filter_str), "none");
}

static void ctx2d_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mf)
{
    Ctx2DObj* c = (Ctx2DObj*)JS_GetOpaque(val, g_ctx2d_cid);
    if (!c) return;
    JS_MarkValue(rt, c->fill_style_val, mf);
    JS_MarkValue(rt, c->stroke_style_val, mf);
    Ctx2DJsState* stack = c->js_stack;
    size_t n = c->js_stack_len;
    for (size_t i = 0; i < n; i++) {
        JS_MarkValue(rt, stack[i].fill_style_val, mf);
        JS_MarkValue(rt, stack[i].stroke_style_val, mf);
    }
}

static void ctx2d_fin(JSRuntime* rt, JSValue val)
{
    Ctx2DObj* c = (Ctx2DObj*)JS_GetOpaque(val, g_ctx2d_cid);
    if (c) {
        ctx2d_clear_js_stack_rt(rt, c);
        free(c->js_stack);
        JS_FreeValueRT(rt, c->fill_style_val);
        JS_FreeValueRT(rt, c->stroke_style_val);
        js_free_rt(rt, c);
    }
}
static JSClassDef ctx2d_cls = { "OffscreenCanvasRenderingContext2D", .finalizer = ctx2d_fin, .gc_mark = ctx2d_gc_mark };

static void canvas_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mf)
{
    CanvasObj* co = (CanvasObj*)JS_GetOpaque(val, g_canvas_cid);
    if (co && co->has_ctx2d)
        JS_MarkValue(rt, co->ctx2d_val, mf);
}

static void canvas_fin(JSRuntime* rt, JSValue val)
{
    CanvasObj* co = (CanvasObj*)JS_GetOpaque(val, g_canvas_cid);
    if (co) {
        if (co->has_ctx2d) {
            Ctx2DObj* c = (Ctx2DObj*)JS_GetOpaque(co->ctx2d_val, g_ctx2d_cid);
            if (c) c->owner = NULL;
            JS_FreeValueRT(rt, co->ctx2d_val);
        }
        canvask_surface_free(&co->surf);
        js_free_rt(rt, co);
    }
}
static JSClassDef canvas_cls = { "OffscreenCanvas", .finalizer = canvas_fin, .gc_mark = canvas_gc_mark };

static Ctx2DObj* get_ctx2d(JSContext* ctx, JSValueConst this_val)
{
    Ctx2DObj* c = (Ctx2DObj*)JS_GetOpaque2(ctx, this_val, g_ctx2d_cid);
    if (!c) return NULL;
    if (!c->owner) {
        JS_ThrowTypeError(ctx, "OffscreenCanvasRenderingContext2D: canvas released");
        return NULL;
    }
    return c;
}

static void resolve_paint(Ctx2DObj* c, int is_stroke, canvask_paint_t* out)
{
    memset(out, 0, sizeof(*out));
    JSValueConst sv = is_stroke ? c->stroke_style_val : c->fill_style_val;
    canvask_grad_t* g = (canvask_grad_t*)JS_GetOpaque(sv, g_grad_cid);
    if (g) {
        out->kind = g->kind;
        out->grad = g;
        return;
    }
    canvask_pattern_t* pat = (canvask_pattern_t*)JS_GetOpaque(sv, g_pat_cid);
    if (pat) {
        out->kind = CANVASK_PAINT_PATTERN;
        out->pat = pat;
        return;
    }
    out->kind = CANVASK_PAINT_COLOR;
    out->color = is_stroke ? c->stroke_color : c->fill_color;
}

static JSValue ctx_save_restore_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    (void)argc; (void)argv;
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    if (magic == 0) {
        if (c->js_stack_len >= CANVASK_MAX_STACK) return JS_UNDEFINED;
        if (c->js_stack_len >= c->js_stack_cap) {
            size_t nc = (c->js_stack_cap < 8u) ? 16u : (c->js_stack_cap * 2u);
            if (nc > CANVASK_MAX_STACK) nc = CANVASK_MAX_STACK;
            Ctx2DJsState* ns = (Ctx2DJsState*)realloc(c->js_stack, nc * sizeof(Ctx2DJsState));
            if (!ns) return JS_ThrowOutOfMemory(ctx);
            c->js_stack = ns;
            c->js_stack_cap = nc;
        }
        int rc = canvask_surface_save(&c->owner->surf);
        if (rc == CANVASK_ERR_NOMEM) return JS_ThrowOutOfMemory(ctx);
        if (rc != CANVASK_OK) return JS_UNDEFINED;
        Ctx2DJsState* st = &c->js_stack[c->js_stack_len++];
        st->fill_style_val = JS_DupValue(ctx, c->fill_style_val);
        st->stroke_style_val = JS_DupValue(ctx, c->stroke_style_val);
        st->fill_color = c->fill_color;
        st->stroke_color = c->stroke_color;
        memcpy(st->filter_str, c->filter_str, sizeof(st->filter_str));
    } else if (magic == 1) {
        canvask_surface_restore(&c->owner->surf);
        if (c->js_stack_len > 0u) {
            Ctx2DJsState st = c->js_stack[--c->js_stack_len];
            JS_FreeValue(ctx, c->fill_style_val);
            JS_FreeValue(ctx, c->stroke_style_val);
            c->fill_style_val = st.fill_style_val;
            c->stroke_style_val = st.stroke_style_val;
            c->fill_color = st.fill_color;
            c->stroke_color = st.stroke_color;
            memcpy(c->filter_str, st.filter_str, sizeof(c->filter_str));
        }
    } else {
        canvask_surface_reset(&c->owner->surf);
        ctx2d_reset_js_state(ctx, c);
    }
    return JS_UNDEFINED;
}

static JSValue ctx_get_attrs(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "alpha", JS_NewBool(ctx, c->owner->surf.has_alpha));
    JS_SetPropertyStr(ctx, o, "colorSpace", JS_NewString(ctx, "srgb"));
    JS_SetPropertyStr(ctx, o, "desynchronized", JS_NewBool(ctx, 0));
    JS_SetPropertyStr(ctx, o, "willReadFrequently", JS_NewBool(ctx, 0));
    return o;
}

static JSValue ctx_transform_ops(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    canvask_mat_t* ctm = &c->owner->surf.state.ctm;
    if (magic == 0) {
        double sx = 1, sy = 1;
        if (argc < 2 || JS_ToFloat64(ctx, &sx, argv[0]) < 0 || JS_ToFloat64(ctx, &sy, argv[1]) < 0) return JS_EXCEPTION;
        if (isfinite(sx) && isfinite(sy)) canvask_mat_scale(ctm, sx, sy, 1.0, 0, 0, 0);
    } else if (magic == 1) {
        double rad = 0;
        if (argc < 1 || JS_ToFloat64(ctx, &rad, argv[0]) < 0) return JS_EXCEPTION;
        if (isfinite(rad)) canvask_mat_rotate_axis(ctm, 0, 0, 1, rad * (180.0 / 3.14159265358979323846));
    } else if (magic == 2) {
        double tx = 0, ty = 0;
        if (argc < 2 || JS_ToFloat64(ctx, &tx, argv[0]) < 0 || JS_ToFloat64(ctx, &ty, argv[1]) < 0) return JS_EXCEPTION;
        if (isfinite(tx) && isfinite(ty)) canvask_mat_translate(ctm, tx, ty, 0);
    } else if (magic == 3 || magic == 4) {
        canvask_mat_t m;
        if (magic == 4 && argc <= 1) {
            if (argc == 1 && !JS_IsUndefined(argv[0])) {
                if (canvas_extract_mat(ctx, argv[0], &m) < 0) return JS_EXCEPTION;
            } else {
                canvask_mat_identity(&m);
            }
            *ctm = m;
        } else {
            double a = 1, b = 0, cc = 0, d = 1, e = 0, f = 0;
            if (argc < 6 || JS_ToFloat64(ctx, &a, argv[0]) < 0 || JS_ToFloat64(ctx, &b, argv[1]) < 0
                || JS_ToFloat64(ctx, &cc, argv[2]) < 0 || JS_ToFloat64(ctx, &d, argv[3]) < 0
                || JS_ToFloat64(ctx, &e, argv[4]) < 0 || JS_ToFloat64(ctx, &f, argv[5]) < 0) return JS_EXCEPTION;
            if (!isfinite(a) || !isfinite(b) || !isfinite(cc) || !isfinite(d) || !isfinite(e) || !isfinite(f))
                return JS_UNDEFINED;
            canvask_mat_from_2d(&m, a, b, cc, d, e, f);
            if (magic == 3) canvask_mat_mul(ctm, &m, ctm);
            else *ctm = m;
        }
    } else if (magic == 5) {
        return canvas_new_dommatrix(ctx, ctm, 0);
    } else if (magic == 6) {
        canvask_mat_identity(ctm);
    }
    return JS_UNDEFINED;
}

static JSValue ctx_rect_ops(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    double x = 0, y = 0, w = 0, h = 0;
    if (argc < 4 || JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0
        || JS_ToFloat64(ctx, &w, argv[2]) < 0 || JS_ToFloat64(ctx, &h, argv[3]) < 0) return JS_EXCEPTION;
    if (magic == 0) {
        canvask_clear_rect(&c->owner->surf, x, y, w, h);
    } else if (magic == 1) {
        canvask_paint_t p;
        resolve_paint(c, 0, &p);
        canvask_fill_rect(&c->owner->surf, x, y, w, h, &p);
    } else {
        canvask_paint_t p;
        resolve_paint(c, 1, &p);
        canvask_stroke_rect(&c->owner->surf, x, y, w, h, &p);
    }
    return JS_UNDEFINED;
}

static JSValue ctx_begin_path(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    canvask_path_clear(&c->owner->surf.path);
    return JS_UNDEFINED;
}

static JSValue ctx_path_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    return path_apply_method(ctx, &c->owner->surf.path, magic, argc, argv);
}

static int parse_fill_rule(JSContext* ctx, JSValueConst v, canvask_fill_rule_t* out)
{
    *out = CANVASK_FILL_NONZERO;
    if (JS_IsUndefined(v)) return 0;
    const char* s = JS_ToCString(ctx, v);
    if (!s) return -1;
    int rc = 0;
    if (strcmp(s, "evenodd") == 0) *out = CANVASK_FILL_EVENODD;
    else if (strcmp(s, "nonzero") == 0) *out = CANVASK_FILL_NONZERO;
    else { JS_ThrowTypeError(ctx, "invalid fillRule '%s'", s); rc = -1; }
    JS_FreeCString(ctx, s);
    return rc;
}

static JSValue ctx_fill_stroke_clip(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    const canvask_path_t* path = &c->owner->surf.path;
    int rule_idx = 0;
    if (argc > 0) {
        canvask_path_t* p2 = (canvask_path_t*)JS_GetOpaque(argv[0], g_path2d_cid);
        if (p2) { path = p2; rule_idx = 1; }
    }
    if (magic == 1) {
        canvask_paint_t p;
        resolve_paint(c, 1, &p);
        canvask_stroke_path(&c->owner->surf, path, &p);
        return JS_UNDEFINED;
    }
    canvask_fill_rule_t rule = CANVASK_FILL_NONZERO;
    if (argc > rule_idx && parse_fill_rule(ctx, argv[rule_idx], &rule) < 0) return JS_EXCEPTION;
    if (magic == 0) {
        canvask_paint_t p;
        resolve_paint(c, 0, &p);
        canvask_fill_path(&c->owner->surf, path, &p, rule);
    } else {
        canvask_clip_path(&c->owner->surf, path, rule);
    }
    return JS_UNDEFINED;
}

static JSValue ctx_hit_test(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int is_stroke)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    const canvask_path_t* path = &c->owner->surf.path;
    int idx = 0;
    if (argc > 0) {
        canvask_path_t* p2 = (canvask_path_t*)JS_GetOpaque(argv[0], g_path2d_cid);
        if (p2) { path = p2; idx = 1; }
    }
    double x = 0, y = 0;
    if (argc < idx + 2 || JS_ToFloat64(ctx, &x, argv[idx]) < 0 || JS_ToFloat64(ctx, &y, argv[idx + 1]) < 0)
        return JS_EXCEPTION;
    if (is_stroke)
        return JS_NewBool(ctx, canvask_path_hit_stroke(path, &c->owner->surf.state, x, y));
    canvask_fill_rule_t rule = CANVASK_FILL_NONZERO;
    if (argc > idx + 2 && parse_fill_rule(ctx, argv[idx + 2], &rule) < 0) return JS_EXCEPTION;
    return JS_NewBool(ctx, canvask_path_hit_fill(path, &c->owner->surf.state.ctm, x, y, rule));
}

static JSValue ctx_create_grad(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    (void)this_val;
    canvask_grad_t* g = (canvask_grad_t*)js_mallocz(ctx, sizeof(*g));
    if (!g) return JS_EXCEPTION;
    if (magic == 0) {
        if (argc < 4 || JS_ToFloat64(ctx, &g->x0, argv[0]) < 0 || JS_ToFloat64(ctx, &g->y0, argv[1]) < 0
            || JS_ToFloat64(ctx, &g->x1, argv[2]) < 0 || JS_ToFloat64(ctx, &g->y1, argv[3]) < 0) {
            js_free(ctx, g); return JS_EXCEPTION;
        }
        g->kind = CANVASK_PAINT_LINEAR_GRAD;
    } else if (magic == 1) {
        if (argc < 6 || JS_ToFloat64(ctx, &g->x0, argv[0]) < 0 || JS_ToFloat64(ctx, &g->y0, argv[1]) < 0
            || JS_ToFloat64(ctx, &g->r0, argv[2]) < 0 || JS_ToFloat64(ctx, &g->x1, argv[3]) < 0
            || JS_ToFloat64(ctx, &g->y1, argv[4]) < 0 || JS_ToFloat64(ctx, &g->r1, argv[5]) < 0) {
            js_free(ctx, g); return JS_EXCEPTION;
        }
        if (g->r0 < 0.0 || g->r1 < 0.0) { js_free(ctx, g); return JS_ThrowRangeError(ctx, "radial gradient negative radius"); }
        g->kind = CANVASK_PAINT_RADIAL_GRAD;
    } else {
        if (argc < 3 || JS_ToFloat64(ctx, &g->start_angle, argv[0]) < 0
            || JS_ToFloat64(ctx, &g->x0, argv[1]) < 0 || JS_ToFloat64(ctx, &g->y0, argv[2]) < 0) {
            js_free(ctx, g); return JS_EXCEPTION;
        }
        g->kind = CANVASK_PAINT_CONIC_GRAD;
    }
    JSValue obj = JS_NewObjectClass(ctx, (int)g_grad_cid);
    if (JS_IsException(obj)) { js_free(ctx, g); return JS_EXCEPTION; }
    JS_SetOpaque(obj, g);
    return obj;
}

static int extract_premul_source(JSContext* ctx, JSValueConst src, const uint8_t** out_rgba,
                                 uint32_t* out_w, uint32_t* out_h, uint8_t** owned_tmp)
{
    *owned_tmp = NULL;
    CanvasObj* co = (CanvasObj*)JS_GetOpaque(src, g_canvas_cid);
    if (co) {
        *out_rgba = co->surf.rgba;
        *out_w = co->surf.width;
        *out_h = co->surf.height;
        return 0;
    }
    ImageBitmapObj* bm = (ImageBitmapObj*)JS_GetOpaque(src, g_bitmap_cid);
    if (bm && !bm->closed) {
        *out_rgba = bm->rgba;
        *out_w = bm->width;
        *out_h = bm->height;
        return 0;
    }
    ImageDataObj* id = (ImageDataObj*)JS_GetOpaque(src, g_imagedata_cid);
    if (id) {
        JSValue dv = JS_GetPropertyStr(ctx, src, "data");
        if (JS_IsException(dv)) return -1;
        size_t boff = 0, blen = 0, bpe = 0;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, dv, &boff, &blen, &bpe);
        JS_FreeValue(ctx, dv);
        if (JS_IsException(ab)) return -1;
        size_t alen = 0;
        uint8_t* raw = JS_GetArrayBuffer(ctx, &alen, ab);
        size_t npix = (size_t)id->width * id->height;
        if (!raw || blen < npix * 4u) { JS_FreeValue(ctx, ab); return -1; }
        uint8_t* tmp = (uint8_t*)malloc(npix * 4u);
        if (!tmp) { JS_FreeValue(ctx, ab); JS_ThrowOutOfMemory(ctx); return -1; }
        canvask_premul_rgba(raw + boff, tmp, npix);
        JS_FreeValue(ctx, ab);
        *out_rgba = tmp;
        *owned_tmp = tmp;
        *out_w = id->width;
        *out_h = id->height;
        return 0;
    }
    JS_ThrowTypeError(ctx, "invalid image source (expected OffscreenCanvas, ImageBitmap, or ImageData)");
    return -1;
}

static JSValue ctx_create_pattern(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "createPattern requires image source");
    canvask_repeat_t rep = CANVASK_REPEAT_BOTH;
    if (argc > 1 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1])) {
        const char* rs = JS_ToCString(ctx, argv[1]);
        if (!rs) return JS_EXCEPTION;
        if (rs[0] == '\0' || strcmp(rs, "repeat") == 0) rep = CANVASK_REPEAT_BOTH;
        else if (strcmp(rs, "repeat-x") == 0) rep = CANVASK_REPEAT_X;
        else if (strcmp(rs, "repeat-y") == 0) rep = CANVASK_REPEAT_Y;
        else if (strcmp(rs, "no-repeat") == 0) rep = CANVASK_REPEAT_NONE;
        else { JS_FreeCString(ctx, rs); return JS_ThrowSyntaxError(ctx, "createPattern: invalid repetition"); }
        JS_FreeCString(ctx, rs);
    }
    const uint8_t* src_px = NULL;
    uint8_t* owned = NULL;
    uint32_t sw = 0, sh = 0;
    if (extract_premul_source(ctx, argv[0], &src_px, &sw, &sh, &owned) < 0) return JS_EXCEPTION;
    if (sw == 0 || sh == 0 || !src_px) { free(owned); return JS_NULL; }
    canvask_pattern_t* pat = (canvask_pattern_t*)js_mallocz(ctx, sizeof(*pat));
    if (!pat) { free(owned); return JS_EXCEPTION; }
    pat->rgba = cv_alloc_rgba(sw, sh, 0);
    if (!pat->rgba) { free(owned); js_free(ctx, pat); return JS_ThrowOutOfMemory(ctx); }
    memcpy(pat->rgba, src_px, (size_t)sw * sh * 4u);
    free(owned);
    pat->width = sw;
    pat->height = sh;
    pat->repeat = rep;
    canvask_mat_identity(&pat->transform);
    JSValue obj = JS_NewObjectClass(ctx, (int)g_pat_cid);
    if (JS_IsException(obj)) { free(pat->rgba); js_free(ctx, pat); return JS_EXCEPTION; }
    JS_SetOpaque(obj, pat);
    return obj;
}

static JSValue ctx_draw_image(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    if (argc < 3) return JS_ThrowTypeError(ctx, "drawImage requires at least 3 arguments");
    const uint8_t* src_px = NULL;
    uint8_t* owned = NULL;
    uint32_t sw_i = 0, sh_i = 0;
    if (extract_premul_source(ctx, argv[0], &src_px, &sw_i, &sh_i, &owned) < 0) return JS_EXCEPTION;
    if (!src_px || sw_i == 0 || sh_i == 0) { free(owned); return JS_UNDEFINED; }
    double sx = 0, sy = 0, sw = (double)sw_i, sh = (double)sh_i, dx = 0, dy = 0, dw = sw, dh = sh;
    if (argc >= 9) {
        if (JS_ToFloat64(ctx, &sx, argv[1]) < 0 || JS_ToFloat64(ctx, &sy, argv[2]) < 0
            || JS_ToFloat64(ctx, &sw, argv[3]) < 0 || JS_ToFloat64(ctx, &sh, argv[4]) < 0
            || JS_ToFloat64(ctx, &dx, argv[5]) < 0 || JS_ToFloat64(ctx, &dy, argv[6]) < 0
            || JS_ToFloat64(ctx, &dw, argv[7]) < 0 || JS_ToFloat64(ctx, &dh, argv[8]) < 0) {
            free(owned); return JS_EXCEPTION;
        }
    } else if (argc >= 5) {
        if (JS_ToFloat64(ctx, &dx, argv[1]) < 0 || JS_ToFloat64(ctx, &dy, argv[2]) < 0
            || JS_ToFloat64(ctx, &dw, argv[3]) < 0 || JS_ToFloat64(ctx, &dh, argv[4]) < 0) {
            free(owned); return JS_EXCEPTION;
        }
    } else {
        if (JS_ToFloat64(ctx, &dx, argv[1]) < 0 || JS_ToFloat64(ctx, &dy, argv[2]) < 0) {
            free(owned); return JS_EXCEPTION;
        }
    }
    canvask_draw_image(&c->owner->surf, src_px, sw_i, sh_i, sx, sy, sw, sh, dx, dy, dw, dh);
    free(owned);
    return JS_UNDEFINED;
}

static JSValue ctx_create_imagedata(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc == 1) {
        ImageDataObj* id = (ImageDataObj*)JS_GetOpaque2(ctx, argv[0], g_imagedata_cid);
        if (!id) return JS_EXCEPTION;
        uint8_t* z = cv_alloc_rgba(id->width, id->height, 1);
        if (!z) return JS_ThrowOutOfMemory(ctx);
        JSValue r = make_imagedata_obj(ctx, id->width, id->height, z);
        free(z);
        return r;
    }
    if (argc < 2) return JS_ThrowTypeError(ctx, "createImageData requires width and height");
    int32_t wi = 0, hi = 0;
    if (JS_ToInt32(ctx, &wi, argv[0]) < 0 || JS_ToInt32(ctx, &hi, argv[1]) < 0) return JS_EXCEPTION;
    if (wi == INT32_MIN || hi == INT32_MIN) return JS_ThrowRangeError(ctx, "createImageData: invalid dimensions");
    uint32_t w = (uint32_t)(wi < 0 ? -wi : wi);
    uint32_t h = (uint32_t)(hi < 0 ? -hi : hi);
    if (w == 0 || h == 0 || w > CANVASK_MAX_DIM || h > CANVASK_MAX_DIM || (uint64_t)w * h > CANVASK_MAX_PIXELS)
        return JS_ThrowRangeError(ctx, "createImageData: invalid dimensions");
    uint8_t* z = cv_alloc_rgba(w, h, 1);
    if (!z) return JS_ThrowOutOfMemory(ctx);
    JSValue r = make_imagedata_obj(ctx, w, h, z);
    free(z);
    return r;
}

static JSValue ctx_get_imagedata(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    if (argc < 4) return JS_ThrowTypeError(ctx, "getImageData requires 4 arguments");
    int32_t sx = 0, sy = 0, sw_s = 0, sh_s = 0;
    if (JS_ToInt32(ctx, &sx, argv[0]) < 0 || JS_ToInt32(ctx, &sy, argv[1]) < 0
        || JS_ToInt32(ctx, &sw_s, argv[2]) < 0 || JS_ToInt32(ctx, &sh_s, argv[3]) < 0) return JS_EXCEPTION;
    if (sw_s == 0 || sh_s == 0) return JS_ThrowRangeError(ctx, "getImageData: zero dimension");
    if (sw_s < 0) { sx += sw_s; sw_s = -sw_s; }
    if (sh_s < 0) { sy += sh_s; sh_s = -sh_s; }
    uint32_t sw = (uint32_t)sw_s, sh = (uint32_t)sh_s;
    if (sw > CANVASK_MAX_DIM || sh > CANVASK_MAX_DIM || (uint64_t)sw * sh > CANVASK_MAX_PIXELS)
        return JS_ThrowRangeError(ctx, "getImageData: too large");
    uint8_t* out = (uint8_t*)malloc((size_t)sw * sh * 4u);
    if (!out) return JS_ThrowOutOfMemory(ctx);
    canvask_get_image_data(&c->owner->surf, sx, sy, sw, sh, out);
    JSValue r = make_imagedata_obj(ctx, sw, sh, out);
    free(out);
    return r;
}

static JSValue ctx_put_imagedata(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    if (argc < 3) return JS_ThrowTypeError(ctx, "putImageData requires imageData, dx, dy");
    ImageDataObj* id = (ImageDataObj*)JS_GetOpaque2(ctx, argv[0], g_imagedata_cid);
    if (!id) return JS_EXCEPTION;
    int32_t dx = 0, dy = 0;
    if (JS_ToInt32(ctx, &dx, argv[1]) < 0 || JS_ToInt32(ctx, &dy, argv[2]) < 0) return JS_EXCEPTION;
    int32_t dirt_x = 0, dirt_y = 0, dirt_w = (int32_t)id->width, dirt_h = (int32_t)id->height;
    if (argc >= 7) {
        if (JS_ToInt32(ctx, &dirt_x, argv[3]) < 0 || JS_ToInt32(ctx, &dirt_y, argv[4]) < 0
            || JS_ToInt32(ctx, &dirt_w, argv[5]) < 0 || JS_ToInt32(ctx, &dirt_h, argv[6]) < 0) return JS_EXCEPTION;
    }
    JSValue dv = JS_GetPropertyStr(ctx, argv[0], "data");
    if (JS_IsException(dv)) return JS_EXCEPTION;
    size_t boff = 0, blen = 0, bpe = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, dv, &boff, &blen, &bpe);
    JS_FreeValue(ctx, dv);
    if (JS_IsException(ab)) return JS_EXCEPTION;
    size_t alen = 0;
    uint8_t* raw = JS_GetArrayBuffer(ctx, &alen, ab);
    if (raw && blen >= (size_t)id->width * id->height * 4u)
        canvask_put_image_data(&c->owner->surf, raw + boff, id->width, id->height, dx, dy, dirt_x, dirt_y, dirt_w, dirt_h);
    JS_FreeValue(ctx, ab);
    return JS_UNDEFINED;
}

static JSValue ctx_text_ops(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    c->owner->surf.fonts = ensure_font_reg();
    if (magic == 2) {
        if (argc < 1) return JS_ThrowTypeError(ctx, "measureText requires text");
        size_t len = 0;
        const char* txt = JS_ToCStringLen(ctx, &len, argv[0]);
        if (!txt) return JS_EXCEPTION;
        canvask_text_metrics_t tm;
        canvask_measure_text(&c->owner->surf, txt, len, &tm);
        JS_FreeCString(ctx, txt);
        JSValue o = JS_NewObjectClass(ctx, (int)g_tm_cid);
        if (JS_IsException(o)) return JS_EXCEPTION;
        JS_SetPropertyStr(ctx, o, "width", JS_NewFloat64(ctx, tm.width));
        JS_SetPropertyStr(ctx, o, "actualBoundingBoxLeft", JS_NewFloat64(ctx, tm.actual_bb_left));
        JS_SetPropertyStr(ctx, o, "actualBoundingBoxRight", JS_NewFloat64(ctx, tm.actual_bb_right));
        JS_SetPropertyStr(ctx, o, "actualBoundingBoxAscent", JS_NewFloat64(ctx, tm.actual_bb_ascent));
        JS_SetPropertyStr(ctx, o, "actualBoundingBoxDescent", JS_NewFloat64(ctx, tm.actual_bb_descent));
        JS_SetPropertyStr(ctx, o, "fontBoundingBoxAscent", JS_NewFloat64(ctx, tm.font_bb_ascent));
        JS_SetPropertyStr(ctx, o, "fontBoundingBoxDescent", JS_NewFloat64(ctx, tm.font_bb_descent));
        JS_SetPropertyStr(ctx, o, "emHeightAscent", JS_NewFloat64(ctx, tm.em_height_ascent));
        JS_SetPropertyStr(ctx, o, "emHeightDescent", JS_NewFloat64(ctx, tm.em_height_descent));
        JS_SetPropertyStr(ctx, o, "alphabeticBaseline", JS_NewFloat64(ctx, tm.alphabetic_baseline));
        JS_SetPropertyStr(ctx, o, "hangingBaseline", JS_NewFloat64(ctx, tm.hanging_baseline));
        JS_SetPropertyStr(ctx, o, "ideographicBaseline", JS_NewFloat64(ctx, tm.ideographic_baseline));
        return o;
    }
    if (argc < 3) return JS_ThrowTypeError(ctx, "fillText/strokeText requires text, x, y");
    size_t len = 0;
    const char* txt = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!txt) return JS_EXCEPTION;
    double x = 0, y = 0, mw = -1.0;
    if (JS_ToFloat64(ctx, &x, argv[1]) < 0 || JS_ToFloat64(ctx, &y, argv[2]) < 0) {
        JS_FreeCString(ctx, txt); return JS_EXCEPTION;
    }
    if (argc > 3 && !JS_IsUndefined(argv[3])) {
        if (JS_ToFloat64(ctx, &mw, argv[3]) < 0) { JS_FreeCString(ctx, txt); return JS_EXCEPTION; }
    }
    canvask_paint_t p;
    resolve_paint(c, magic == 1, &p);
    if (magic == 0) canvask_fill_text(&c->owner->surf, txt, len, x, y, mw, &p);
    else canvask_stroke_text(&c->owner->surf, txt, len, x, y, mw, &p);
    JS_FreeCString(ctx, txt);
    return JS_UNDEFINED;
}

static JSValue ctx_set_dash(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    if (argc < 1 || !JS_IsArray(ctx, argv[0])) return JS_ThrowTypeError(ctx, "setLineDash requires an array");
    JSValue* fvals = NULL;
    uint32_t flen = 0u;
    int64_t len = 0;
    if (JS_GetFastArray(ctx, argv[0], &fvals, &flen)) {
        len = (int64_t)flen;
    } else if (get_arr_len(ctx, argv[0], &len) < 0) {
        return JS_EXCEPTION;
    }
    if (len < 0) len = 0;
    size_t n = (size_t)len;
    if (n > CANVASK_MAX_DASH / 2u) n = CANVASK_MAX_DASH / 2u;
    double tmp[CANVASK_MAX_DASH];
    for (size_t i = 0; i < n; i++) {
        double v = 0;
        JSValue* cur_f = NULL;
        uint32_t cur_n = 0u;
        if (fvals && JS_GetFastArray(ctx, argv[0], &cur_f, &cur_n) && i < cur_n && JS_IsNumber(cur_f[i])) {
            if (JS_ToFloat64(ctx, &v, cur_f[i]) < 0) return JS_EXCEPTION;
        } else {
            JSValue el = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
            if (JS_IsException(el)) return JS_EXCEPTION;
            int rc = JS_ToFloat64(ctx, &v, el);
            JS_FreeValue(ctx, el);
            if (rc < 0) return JS_EXCEPTION;
        }
        if (!isfinite(v) || v < 0.0) return JS_UNDEFINED;
        tmp[i] = v;
    }
    if ((n & 1u) != 0u) {
        for (size_t i = 0; i < n; i++) tmp[n + i] = tmp[i];
        n *= 2u;
    }
    memcpy(c->owner->surf.state.dash, tmp, n * sizeof(double));
    c->owner->surf.state.ndash = n;
    return JS_UNDEFINED;
}

static JSValue ctx_get_dash(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    size_t n = c->owner->surf.state.ndash;
    JSValue tmp[CANVASK_MAX_DASH];
    for (size_t i = 0; i < n; i++)
        tmp[i] = JS_NewFloat64(ctx, c->owner->surf.state.dash[i]);
    return JS_NewArrayFrom(ctx, (int)n, tmp);
}

static JSValue ctx_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    canvask_state_t* st = &c->owner->surf.state;
    char buf[256];
    switch (magic) {
    case 0: return JS_DupValue(ctx, c->owner_val);
    case 1: return JS_NewFloat64(ctx, st->global_alpha);
    case 2: return JS_NewString(ctx, canvask_comp_op_name(st->comp));
    case 3:
        if (!JS_IsUndefined(c->fill_style_val)) return JS_DupValue(ctx, c->fill_style_val);
        canvask_format_color(c->fill_color, buf, sizeof(buf));
        return JS_NewString(ctx, buf);
    case 4:
        if (!JS_IsUndefined(c->stroke_style_val)) return JS_DupValue(ctx, c->stroke_style_val);
        canvask_format_color(c->stroke_color, buf, sizeof(buf));
        return JS_NewString(ctx, buf);
    case 5: return JS_NewFloat64(ctx, st->line_width);
    case 6: return JS_NewString(ctx, st->line_cap == CANVASK_CAP_ROUND ? "round" : st->line_cap == CANVASK_CAP_SQUARE ? "square" : "butt");
    case 7: return JS_NewString(ctx, st->line_join == CANVASK_JOIN_ROUND ? "round" : st->line_join == CANVASK_JOIN_BEVEL ? "bevel" : "miter");
    case 8: return JS_NewFloat64(ctx, st->miter_limit);
    case 9: return JS_NewFloat64(ctx, st->dash_offset);
    case 10: return JS_NewFloat64(ctx, st->shadow_blur);
    case 11: return JS_NewFloat64(ctx, st->shadow_ox);
    case 12: return JS_NewFloat64(ctx, st->shadow_oy);
    case 13: canvask_format_color(st->shadow_color, buf, sizeof(buf)); return JS_NewString(ctx, buf);
    case 14: return JS_NewBool(ctx, st->smoothing);
    case 15: return JS_NewString(ctx, st->smooth_quality == CANVASK_SMOOTH_HIGH ? "high" : st->smooth_quality == CANVASK_SMOOTH_MEDIUM ? "medium" : "low");
    case 16: canvask_format_font(&st->font, buf, sizeof(buf)); return JS_NewString(ctx, buf);
    case 17: {
        static const char* const an[] = { "start", "end", "left", "right", "center" };
        return JS_NewString(ctx, an[st->text_align]);
    }
    case 18: {
        static const char* const bn[] = { "alphabetic", "top", "hanging", "middle", "ideographic", "bottom" };
        return JS_NewString(ctx, bn[st->text_baseline]);
    }
    case 19: return JS_NewString(ctx, st->direction == CANVASK_DIR_RTL ? "rtl" : st->direction == CANVASK_DIR_LTR ? "ltr" : "inherit");
    case 20: return JS_NewString(ctx, c->filter_str[0] ? c->filter_str : "none");
    case 21: snprintf(buf, sizeof(buf), "%.15gpx", st->letter_spacing); return JS_NewString(ctx, buf);
    case 22: snprintf(buf, sizeof(buf), "%.15gpx", st->word_spacing); return JS_NewString(ctx, buf);
    default: return JS_UNDEFINED;
    }
}

static JSValue ctx_set_prop(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    Ctx2DObj* c = get_ctx2d(ctx, this_val);
    if (!c) return JS_EXCEPTION;
    canvask_state_t* st = &c->owner->surf.state;
    if (magic == 1) {
        double v = 1.0; if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
        if (isfinite(v) && v >= 0.0 && v <= 1.0) st->global_alpha = v;
    } else if (magic == 2) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        canvask_comp_t op;
        if (canvask_parse_comp_op(s, &op) == CANVASK_OK) st->comp = op;
        JS_FreeCString(ctx, s);
    } else if (magic == 3 || magic == 4) {
        if (JS_GetOpaque(val, g_grad_cid) || JS_GetOpaque(val, g_pat_cid)) {
            if (magic == 3) { JS_FreeValue(ctx, c->fill_style_val); c->fill_style_val = JS_DupValue(ctx, val); }
            else { JS_FreeValue(ctx, c->stroke_style_val); c->stroke_style_val = JS_DupValue(ctx, val); }
        } else if (JS_IsString(val)) {
            const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
            canvask_rgba_t col;
            if (canvask_parse_color(s, &col) == CANVASK_OK) {
                if (magic == 3) { c->fill_color = col; JS_FreeValue(ctx, c->fill_style_val); c->fill_style_val = JS_UNDEFINED; }
                else { c->stroke_color = col; JS_FreeValue(ctx, c->stroke_style_val); c->stroke_style_val = JS_UNDEFINED; }
            }
            JS_FreeCString(ctx, s);
        }
    } else if (magic == 5) {
        double v = 1; if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
        if (isfinite(v) && v > 0.0) st->line_width = v;
    } else if (magic == 6) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        if (strcmp(s, "butt") == 0) st->line_cap = CANVASK_CAP_BUTT;
        else if (strcmp(s, "round") == 0) st->line_cap = CANVASK_CAP_ROUND;
        else if (strcmp(s, "square") == 0) st->line_cap = CANVASK_CAP_SQUARE;
        JS_FreeCString(ctx, s);
    } else if (magic == 7) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        if (strcmp(s, "miter") == 0) st->line_join = CANVASK_JOIN_MITER;
        else if (strcmp(s, "round") == 0) st->line_join = CANVASK_JOIN_ROUND;
        else if (strcmp(s, "bevel") == 0) st->line_join = CANVASK_JOIN_BEVEL;
        JS_FreeCString(ctx, s);
    } else if (magic == 8) {
        double v = 10; if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
        if (isfinite(v) && v > 0.0) st->miter_limit = v;
    } else if (magic == 9) {
        double v = 0; if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
        if (isfinite(v)) st->dash_offset = v;
    } else if (magic == 10) {
        double v = 0; if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
        if (isfinite(v) && v >= 0.0) st->shadow_blur = v;
    } else if (magic == 11) {
        double v = 0; if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
        if (isfinite(v)) st->shadow_ox = v;
    } else if (magic == 12) {
        double v = 0; if (JS_ToFloat64(ctx, &v, val) < 0) return JS_EXCEPTION;
        if (isfinite(v)) st->shadow_oy = v;
    } else if (magic == 13) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        canvask_rgba_t col;
        if (canvask_parse_color(s, &col) == CANVASK_OK) st->shadow_color = col;
        JS_FreeCString(ctx, s);
    } else if (magic == 14) {
        int b = JS_ToBool(ctx, val); if (b < 0) return JS_EXCEPTION;
        st->smoothing = b;
    } else if (magic == 15) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        if (strcmp(s, "low") == 0) st->smooth_quality = CANVASK_SMOOTH_LOW;
        else if (strcmp(s, "medium") == 0) st->smooth_quality = CANVASK_SMOOTH_MEDIUM;
        else if (strcmp(s, "high") == 0) st->smooth_quality = CANVASK_SMOOTH_HIGH;
        JS_FreeCString(ctx, s);
    } else if (magic == 16) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        canvask_font_desc_t fd;
        if (canvask_parse_font(s, &fd) == CANVASK_OK) st->font = fd;
        JS_FreeCString(ctx, s);
    } else if (magic == 17) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        if (strcmp(s, "start") == 0) st->text_align = CANVASK_ALIGN_START;
        else if (strcmp(s, "end") == 0) st->text_align = CANVASK_ALIGN_END;
        else if (strcmp(s, "left") == 0) st->text_align = CANVASK_ALIGN_LEFT;
        else if (strcmp(s, "right") == 0) st->text_align = CANVASK_ALIGN_RIGHT;
        else if (strcmp(s, "center") == 0) st->text_align = CANVASK_ALIGN_CENTER;
        JS_FreeCString(ctx, s);
    } else if (magic == 18) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        if (strcmp(s, "alphabetic") == 0) st->text_baseline = CANVASK_BASE_ALPHABETIC;
        else if (strcmp(s, "top") == 0) st->text_baseline = CANVASK_BASE_TOP;
        else if (strcmp(s, "hanging") == 0) st->text_baseline = CANVASK_BASE_HANGING;
        else if (strcmp(s, "middle") == 0) st->text_baseline = CANVASK_BASE_MIDDLE;
        else if (strcmp(s, "ideographic") == 0) st->text_baseline = CANVASK_BASE_IDEOGRAPHIC;
        else if (strcmp(s, "bottom") == 0) st->text_baseline = CANVASK_BASE_BOTTOM;
        JS_FreeCString(ctx, s);
    } else if (magic == 19) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        if (strcmp(s, "ltr") == 0) st->direction = CANVASK_DIR_LTR;
        else if (strcmp(s, "rtl") == 0) st->direction = CANVASK_DIR_RTL;
        else if (strcmp(s, "inherit") == 0) st->direction = CANVASK_DIR_INHERIT;
        JS_FreeCString(ctx, s);
    } else if (magic == 20) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        canvask_filter_chain_t flt;
        if (canvask_parse_filter(s, &flt) == CANVASK_OK) {
            st->filter = flt;
            snprintf(c->filter_str, sizeof(c->filter_str), "%s", s);
        }
        JS_FreeCString(ctx, s);
    } else if (magic == 21 || magic == 22) {
        const char* s = JS_ToCString(ctx, val); if (!s) return JS_EXCEPTION;
        char* end = NULL;
        double v = strtod(s, &end);
        if (end != s && isfinite(v)) {
            if (magic == 21) st->letter_spacing = v; else st->word_spacing = v;
        }
        JS_FreeCString(ctx, s);
    }
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry ctx2d_proto[] = {
    JS_CGETSET_MAGIC_DEF("canvas", ctx_get_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("globalAlpha", ctx_get_prop, ctx_set_prop, 1),
    JS_CGETSET_MAGIC_DEF("globalCompositeOperation", ctx_get_prop, ctx_set_prop, 2),
    JS_CGETSET_MAGIC_DEF("fillStyle", ctx_get_prop, ctx_set_prop, 3),
    JS_CGETSET_MAGIC_DEF("strokeStyle", ctx_get_prop, ctx_set_prop, 4),
    JS_CGETSET_MAGIC_DEF("lineWidth", ctx_get_prop, ctx_set_prop, 5),
    JS_CGETSET_MAGIC_DEF("lineCap", ctx_get_prop, ctx_set_prop, 6),
    JS_CGETSET_MAGIC_DEF("lineJoin", ctx_get_prop, ctx_set_prop, 7),
    JS_CGETSET_MAGIC_DEF("miterLimit", ctx_get_prop, ctx_set_prop, 8),
    JS_CGETSET_MAGIC_DEF("lineDashOffset", ctx_get_prop, ctx_set_prop, 9),
    JS_CGETSET_MAGIC_DEF("shadowBlur", ctx_get_prop, ctx_set_prop, 10),
    JS_CGETSET_MAGIC_DEF("shadowOffsetX", ctx_get_prop, ctx_set_prop, 11),
    JS_CGETSET_MAGIC_DEF("shadowOffsetY", ctx_get_prop, ctx_set_prop, 12),
    JS_CGETSET_MAGIC_DEF("shadowColor", ctx_get_prop, ctx_set_prop, 13),
    JS_CGETSET_MAGIC_DEF("imageSmoothingEnabled", ctx_get_prop, ctx_set_prop, 14),
    JS_CGETSET_MAGIC_DEF("imageSmoothingQuality", ctx_get_prop, ctx_set_prop, 15),
    JS_CGETSET_MAGIC_DEF("font", ctx_get_prop, ctx_set_prop, 16),
    JS_CGETSET_MAGIC_DEF("textAlign", ctx_get_prop, ctx_set_prop, 17),
    JS_CGETSET_MAGIC_DEF("textBaseline", ctx_get_prop, ctx_set_prop, 18),
    JS_CGETSET_MAGIC_DEF("direction", ctx_get_prop, ctx_set_prop, 19),
    JS_CGETSET_MAGIC_DEF("filter", ctx_get_prop, ctx_set_prop, 20),
    JS_CGETSET_MAGIC_DEF("letterSpacing", ctx_get_prop, ctx_set_prop, 21),
    JS_CGETSET_MAGIC_DEF("wordSpacing", ctx_get_prop, ctx_set_prop, 22),
    JS_CFUNC_MAGIC_DEF("save", 0, ctx_save_restore_reset, 0),
    JS_CFUNC_MAGIC_DEF("restore", 0, ctx_save_restore_reset, 1),
    JS_CFUNC_MAGIC_DEF("reset", 0, ctx_save_restore_reset, 2),
    JS_CFUNC_DEF("getContextAttributes", 0, ctx_get_attrs),
    JS_CFUNC_MAGIC_DEF("scale", 2, ctx_transform_ops, 0),
    JS_CFUNC_MAGIC_DEF("rotate", 1, ctx_transform_ops, 1),
    JS_CFUNC_MAGIC_DEF("translate", 2, ctx_transform_ops, 2),
    JS_CFUNC_MAGIC_DEF("transform", 6, ctx_transform_ops, 3),
    JS_CFUNC_MAGIC_DEF("setTransform", 1, ctx_transform_ops, 4),
    JS_CFUNC_MAGIC_DEF("getTransform", 0, ctx_transform_ops, 5),
    JS_CFUNC_MAGIC_DEF("resetTransform", 0, ctx_transform_ops, 6),
    JS_CFUNC_MAGIC_DEF("clearRect", 4, ctx_rect_ops, 0),
    JS_CFUNC_MAGIC_DEF("fillRect", 4, ctx_rect_ops, 1),
    JS_CFUNC_MAGIC_DEF("strokeRect", 4, ctx_rect_ops, 2),
    JS_CFUNC_DEF("beginPath", 0, ctx_begin_path),
    JS_CFUNC_MAGIC_DEF("moveTo", 2, ctx_path_method, 0),
    JS_CFUNC_MAGIC_DEF("lineTo", 2, ctx_path_method, 1),
    JS_CFUNC_MAGIC_DEF("quadraticCurveTo", 4, ctx_path_method, 2),
    JS_CFUNC_MAGIC_DEF("bezierCurveTo", 6, ctx_path_method, 3),
    JS_CFUNC_MAGIC_DEF("closePath", 0, ctx_path_method, 4),
    JS_CFUNC_MAGIC_DEF("rect", 4, ctx_path_method, 5),
    JS_CFUNC_MAGIC_DEF("roundRect", 4, ctx_path_method, 6),
    JS_CFUNC_MAGIC_DEF("arc", 5, ctx_path_method, 7),
    JS_CFUNC_MAGIC_DEF("arcTo", 5, ctx_path_method, 8),
    JS_CFUNC_MAGIC_DEF("ellipse", 7, ctx_path_method, 9),
    JS_CFUNC_MAGIC_DEF("fill", 0, ctx_fill_stroke_clip, 0),
    JS_CFUNC_MAGIC_DEF("stroke", 0, ctx_fill_stroke_clip, 1),
    JS_CFUNC_MAGIC_DEF("clip", 0, ctx_fill_stroke_clip, 2),
    JS_CFUNC_MAGIC_DEF("isPointInPath", 2, ctx_hit_test, 0),
    JS_CFUNC_MAGIC_DEF("isPointInStroke", 2, ctx_hit_test, 1),
    JS_CFUNC_MAGIC_DEF("createLinearGradient", 4, ctx_create_grad, 0),
    JS_CFUNC_MAGIC_DEF("createRadialGradient", 6, ctx_create_grad, 1),
    JS_CFUNC_MAGIC_DEF("createConicGradient", 3, ctx_create_grad, 2),
    JS_CFUNC_DEF("createPattern", 2, ctx_create_pattern),
    JS_CFUNC_DEF("drawImage", 3, ctx_draw_image),
    JS_CFUNC_DEF("createImageData", 2, ctx_create_imagedata),
    JS_CFUNC_DEF("getImageData", 4, ctx_get_imagedata),
    JS_CFUNC_DEF("putImageData", 3, ctx_put_imagedata),
    JS_CFUNC_MAGIC_DEF("fillText", 3, ctx_text_ops, 0),
    JS_CFUNC_MAGIC_DEF("strokeText", 3, ctx_text_ops, 1),
    JS_CFUNC_MAGIC_DEF("measureText", 1, ctx_text_ops, 2),
    JS_CFUNC_DEF("setLineDash", 1, ctx_set_dash),
    JS_CFUNC_DEF("getLineDash", 0, ctx_get_dash),
};

static int encode_surface_bytes(const canvask_surface_t* surf, const char* mime, double quality,
                                uint8_t** out_buf, size_t* out_len)
{
    if (!surf->rgba || surf->width == 0u || surf->height == 0u) return CANVASK_ERR_INVAL;
    uint8_t* unpre = cv_alloc_rgba(surf->width, surf->height, 0);
    if (!unpre) return CANVASK_ERR_NOMEM;
    canvask_unpremul_surface(surf, unpre);
    if (mime && strcmp(mime, "raw") == 0) {
        *out_buf = unpre;
        *out_len = (size_t)surf->width * surf->height * 4u;
        return CANVASK_OK;
    }
    imgk_img_t img = { unpre, surf->width, surf->height, 4, IMGK_CS_SRGB };
    imgk_format_t fmt = IMGK_FMT_PNG;
    if (mime && (strcmp(mime, "image/jpeg") == 0 || strcmp(mime, "image/jpg") == 0)) fmt = IMGK_FMT_JPEG;
    else if (mime && strcmp(mime, "image/webp") == 0) fmt = IMGK_FMT_WEBP;
    imgk_encode_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.quality = (quality > 0.0 && quality <= 1.0) ? (int)llround(quality * 100.0) : 92;
    int rc = imgk_encode(&img, fmt, &opts, out_buf, out_len);
    free(unpre);
    return (rc == IMGK_OK) ? CANVASK_OK : CANVASK_ERR_INVAL;
}

static JSValue canvas_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target)) return JS_ThrowTypeError(ctx, "OffscreenCanvas requires 'new'");
    if (argc < 2) return JS_ThrowTypeError(ctx, "OffscreenCanvas requires width and height");
    uint32_t w = 0, h = 0;
    if (JS_ToUint32(ctx, &w, argv[0]) < 0 || JS_ToUint32(ctx, &h, argv[1]) < 0) return JS_EXCEPTION;
    CanvasObj* co = (CanvasObj*)js_mallocz(ctx, sizeof(*co));
    if (!co) return JS_EXCEPTION;
    co->ctx2d_val = JS_UNDEFINED;
    int rc = canvask_surface_init(&co->surf, w, h, 1);
    if (rc != CANVASK_OK) {
        js_free(ctx, co);
        return JS_ThrowRangeError(ctx, "OffscreenCanvas: invalid or excessive dimensions");
    }
    JSValue obj = JS_NewObjectClass(ctx, (int)g_canvas_cid);
    if (JS_IsException(obj)) { canvask_surface_free(&co->surf); js_free(ctx, co); return JS_EXCEPTION; }
    JS_SetOpaque(obj, co);
    return obj;
}

static JSValue canvas_get_dim(JSContext* ctx, JSValueConst this_val, int magic)
{
    CanvasObj* co = (CanvasObj*)JS_GetOpaque2(ctx, this_val, g_canvas_cid);
    if (!co) return JS_EXCEPTION;
    return JS_NewUint32(ctx, magic ? co->surf.height : co->surf.width);
}

static JSValue canvas_set_dim(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    CanvasObj* co = (CanvasObj*)JS_GetOpaque2(ctx, this_val, g_canvas_cid);
    if (!co) return JS_EXCEPTION;
    uint32_t v = 0;
    if (JS_ToUint32(ctx, &v, val) < 0) return JS_EXCEPTION;
    uint32_t nw = magic ? co->surf.width : v;
    uint32_t nh = magic ? v : co->surf.height;
    if (canvask_surface_resize(&co->surf, nw, nh) != CANVASK_OK)
        return JS_ThrowRangeError(ctx, "OffscreenCanvas: resize limit exceeded");
    if (co->has_ctx2d) {
        Ctx2DObj* c = (Ctx2DObj*)JS_GetOpaque(co->ctx2d_val, g_ctx2d_cid);
        if (c) ctx2d_reset_js_state(ctx, c);
    }
    return JS_UNDEFINED;
}

static JSValue canvas_get_context(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CanvasObj* co = (CanvasObj*)JS_GetOpaque2(ctx, this_val, g_canvas_cid);
    if (!co) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "getContext requires contextId");
    const char* cid = JS_ToCString(ctx, argv[0]);
    if (!cid) return JS_EXCEPTION;
    int is_2d = (strcmp(cid, "2d") == 0);
    JS_FreeCString(ctx, cid);
    if (!is_2d) return JS_NULL;

    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        static const char* const allowed[] = { "alpha", "willReadFrequently", "colorSpace", "desynchronized" };
        if (check_allowed_opts(ctx, argv[1], allowed, 4, "getContext") < 0) return JS_EXCEPTION;
        if (!co->has_ctx2d) {
            JSValue av = JS_GetPropertyStr(ctx, argv[1], "alpha");
            if (JS_IsException(av)) return JS_EXCEPTION;
            if (!JS_IsUndefined(av)) {
                int a = JS_ToBool(ctx, av);
                JS_FreeValue(ctx, av);
                if (a < 0) return JS_EXCEPTION;
                co->surf.has_alpha = a ? 1 : 0;
                if (!co->surf.has_alpha && co->surf.rgba) {
                    size_t nb = (size_t)co->surf.width * co->surf.height * 4u;
                    for (size_t i = 3; i < nb; i += 4u) co->surf.rgba[i] = 255;
                }
            }
        }
    }

    if (co->has_ctx2d) return JS_DupValue(ctx, co->ctx2d_val);
    JSValue cobj = JS_NewObjectClass(ctx, (int)g_ctx2d_cid);
    if (JS_IsException(cobj)) return JS_EXCEPTION;
    Ctx2DObj* c = (Ctx2DObj*)js_mallocz(ctx, sizeof(*c));
    if (!c) { JS_FreeValue(ctx, cobj); return JS_EXCEPTION; }
    c->owner = co;
    c->owner_val = this_val;
    c->fill_style_val = JS_UNDEFINED;
    c->stroke_style_val = JS_UNDEFINED;
    c->fill_color = (canvask_rgba_t){ 0, 0, 0, 255 };
    c->stroke_color = (canvask_rgba_t){ 0, 0, 0, 255 };
    snprintf(c->filter_str, sizeof(c->filter_str), "none");
    JS_SetOpaque(cobj, c);
    co->ctx2d_val = JS_DupValue(ctx, cobj);
    co->has_ctx2d = 1;
    return cobj;
}

typedef struct {
    uint8_t* rgba;
    uint32_t width;
    uint32_t height;
    int has_alpha;
    char mime[32];
    double quality;
    uint8_t* enc;
    size_t enc_len;
} CanvasBlobJob;

static int canvas_blob_encode_work(CanvasBlobJob* j)
{
    canvask_surface_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.rgba = j->rgba;
    snap.width = j->width;
    snap.height = j->height;
    snap.has_alpha = j->has_alpha;
    return encode_surface_bytes(&snap, j->mime, j->quality, &j->enc, &j->enc_len);
}

static JSValue canvas_blob_job_entry(JSContext* ctx, void* arg)
{
    CanvasBlobJob* j = (CanvasBlobJob*)arg;
    int rc = DYN_OFFLOAD_CPU(canvas_blob_encode_work(j));
    free(j->rgba);
    j->rgba = NULL;
    if (JS_HasUncatchableException(ctx)) {
        free(j->enc);
        free(j);
        return JS_EXCEPTION;
    }
    if (rc != CANVASK_OK) {
        free(j->enc);
        free(j);
        return JS_ThrowRangeError(ctx, "convertToBlob: encoding failed");
    }
    JSValue u8 = make_u8_copy(ctx, j->enc, j->enc_len);
    free(j->enc);
    j->enc = NULL;
    if (JS_IsException(u8)) {
        free(j);
        return JS_EXCEPTION;
    }
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue blob_ctor = JS_GetPropertyStr(ctx, global, "Blob");
    JS_FreeValue(ctx, global);
    if (JS_IsException(blob_ctor)) {
        JS_FreeValue(ctx, u8);
        free(j);
        return JS_EXCEPTION;
    }
    JSValue parts = JS_NewArray(ctx);
    if (JS_IsException(parts)) {
        JS_FreeValue(ctx, u8);
        JS_FreeValue(ctx, blob_ctor);
        free(j);
        return JS_EXCEPTION;
    }
    if (JS_SetPropertyUint32(ctx, parts, 0, u8) < 0) {
        JS_FreeValue(ctx, parts);
        JS_FreeValue(ctx, blob_ctor);
        free(j);
        return JS_EXCEPTION;
    }
    JSValue bopts = JS_NewObject(ctx);
    if (JS_IsException(bopts)) {
        JS_FreeValue(ctx, parts);
        JS_FreeValue(ctx, blob_ctor);
        free(j);
        return JS_EXCEPTION;
    }
    JSValue mv = JS_NewString(ctx, j->mime);
    if (JS_IsException(mv) || JS_SetPropertyStr(ctx, bopts, "type", mv) < 0) {
        JS_FreeValue(ctx, parts);
        JS_FreeValue(ctx, bopts);
        JS_FreeValue(ctx, blob_ctor);
        free(j);
        return JS_EXCEPTION;
    }
    JSValue args[2] = { parts, bopts };
    JSValue blob = JS_CallConstructor(ctx, blob_ctor, 2, args);
    JS_FreeValue(ctx, parts);
    JS_FreeValue(ctx, bopts);
    JS_FreeValue(ctx, blob_ctor);
    free(j);
    return blob;
}

static JSValue canvas_convert_to_blob(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CanvasObj* co = (CanvasObj*)JS_GetOpaque2(ctx, this_val, g_canvas_cid);
    if (!co) return JS_EXCEPTION;
    char mime_buf[32] = "image/png";
    double quality = 0.92;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        static const char* const allowed[] = { "type", "quality" };
        if (check_allowed_opts(ctx, argv[0], allowed, 2, "convertToBlob") < 0) return JS_EXCEPTION;
        JSValue tv = JS_GetPropertyStr(ctx, argv[0], "type");
        if (JS_IsException(tv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(tv)) {
            const char* ts = JS_ToCString(ctx, tv);
            JS_FreeValue(ctx, tv);
            if (!ts) return JS_EXCEPTION;
            snprintf(mime_buf, sizeof(mime_buf), "%s", ts);
            JS_FreeCString(ctx, ts);
        }
        JSValue qv = JS_GetPropertyStr(ctx, argv[0], "quality");
        if (JS_IsException(qv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(qv)) {
            int rc = JS_ToFloat64(ctx, &quality, qv);
            JS_FreeValue(ctx, qv);
            if (rc < 0) return JS_EXCEPTION;
        }
    }
    if (!co->surf.rgba || co->surf.width == 0u || co->surf.height == 0u)
        return JS_ThrowRangeError(ctx, "convertToBlob: encoding failed");
    uint8_t* snap = cv_alloc_rgba(co->surf.width, co->surf.height, 0);
    if (!snap) return JS_ThrowOutOfMemory(ctx);
    memcpy(snap, co->surf.rgba, (size_t)co->surf.width * co->surf.height * 4u);
    CanvasBlobJob* j = (CanvasBlobJob*)calloc(1u, sizeof(*j));
    if (!j) {
        free(snap);
        return JS_ThrowOutOfMemory(ctx);
    }
    j->rgba = snap;
    j->width = co->surf.width;
    j->height = co->surf.height;
    j->has_alpha = co->surf.has_alpha;
    snprintf(j->mime, sizeof(j->mime), "%s", mime_buf);
    j->quality = quality;
    JSValue prom = dyn_fiber_start(ctx, canvas_blob_job_entry, j);
    if (JS_IsException(prom)) {
        free(j->rgba);
        free(j);
    }
    return prom;
}

static JSValue canvas_transfer_bitmap(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    CanvasObj* co = (CanvasObj*)JS_GetOpaque2(ctx, this_val, g_canvas_cid);
    if (!co) return JS_EXCEPTION;
    uint32_t w = co->surf.width, h = co->surf.height;
    if (w == 0 || h == 0 || !co->surf.rgba)
        return JS_ThrowRangeError(ctx, "transferToImageBitmap: zero-size canvas");
    uint8_t* px = cv_alloc_rgba(w, h, 0);
    if (!px) return JS_ThrowOutOfMemory(ctx);
    size_t nb = (size_t)w * h * 4u;
    memcpy(px, co->surf.rgba, nb);
    memset(co->surf.rgba, 0, nb);
    return make_bitmap(ctx, w, h, px);
}

static JSValue canvas_to_buffer(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CanvasObj* co = (CanvasObj*)JS_GetOpaque2(ctx, this_val, g_canvas_cid);
    if (!co) return JS_EXCEPTION;
    char mime_buf[32] = "image/png";
    double quality = 0.92;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        const char* ms = JS_ToCString(ctx, argv[0]);
        if (!ms) return JS_EXCEPTION;
        snprintf(mime_buf, sizeof(mime_buf), "%s", ms);
        JS_FreeCString(ctx, ms);
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        static const char* const allowed[] = { "quality" };
        if (check_allowed_opts(ctx, argv[1], allowed, 1, "toBuffer") < 0) return JS_EXCEPTION;
        JSValue qv = JS_GetPropertyStr(ctx, argv[1], "quality");
        if (JS_IsException(qv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(qv)) {
            int rc = JS_ToFloat64(ctx, &quality, qv);
            JS_FreeValue(ctx, qv);
            if (rc < 0) return JS_EXCEPTION;
        }
    }
    uint8_t* enc = NULL;
    size_t enc_len = 0;
    int off = dyn_fiber_can_offload();
    int erc;
    if (off && co->surf.rgba && co->surf.width > 0u && co->surf.height > 0u) {
        uint8_t* snap = cv_alloc_rgba(co->surf.width, co->surf.height, 0);
        if (!snap) return JS_ThrowOutOfMemory(ctx);
        memcpy(snap, co->surf.rgba, (size_t)co->surf.width * co->surf.height * 4u);
        canvask_surface_t s;
        memset(&s, 0, sizeof(s));
        s.rgba = snap;
        s.width = co->surf.width;
        s.height = co->surf.height;
        s.has_alpha = co->surf.has_alpha;
        erc = DYN_OFFLOAD_CPU_IF(1, encode_surface_bytes(&s, mime_buf, quality, &enc, &enc_len));
        free(snap);
    } else {
        erc = encode_surface_bytes(&co->surf, mime_buf, quality, &enc, &enc_len);
    }
    if (JS_HasUncatchableException(ctx)) {
        free(enc);
        return JS_EXCEPTION;
    }
    if (erc != CANVASK_OK) {
        free(enc);
        return JS_ThrowRangeError(ctx, "toBuffer: encoding failed");
    }
    JSValue u8 = make_u8_copy(ctx, enc, enc_len);
    free(enc);
    return u8;
}

static JSValue canvas_to_data_url(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CanvasObj* co = (CanvasObj*)JS_GetOpaque2(ctx, this_val, g_canvas_cid);
    if (!co) return JS_EXCEPTION;
    char mime_buf[32] = "image/png";
    double quality = 0.92;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        const char* ms = JS_ToCString(ctx, argv[0]);
        if (!ms) return JS_EXCEPTION;
        snprintf(mime_buf, sizeof(mime_buf), "%s", ms);
        JS_FreeCString(ctx, ms);
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (JS_ToFloat64(ctx, &quality, argv[1]) < 0) return JS_EXCEPTION;
    }
    uint8_t* enc = NULL;
    size_t enc_len = 0;
    int off = dyn_fiber_can_offload();
    int erc;
    if (off && co->surf.rgba && co->surf.width > 0u && co->surf.height > 0u) {
        uint8_t* snap = cv_alloc_rgba(co->surf.width, co->surf.height, 0);
        if (!snap) return JS_ThrowOutOfMemory(ctx);
        memcpy(snap, co->surf.rgba, (size_t)co->surf.width * co->surf.height * 4u);
        canvask_surface_t s;
        memset(&s, 0, sizeof(s));
        s.rgba = snap;
        s.width = co->surf.width;
        s.height = co->surf.height;
        s.has_alpha = co->surf.has_alpha;
        erc = DYN_OFFLOAD_CPU_IF(1, encode_surface_bytes(&s, mime_buf, quality, &enc, &enc_len));
        free(snap);
    } else {
        erc = encode_surface_bytes(&co->surf, mime_buf, quality, &enc, &enc_len);
    }
    if (JS_HasUncatchableException(ctx)) {
        free(enc);
        return JS_EXCEPTION;
    }
    if (erc != CANVASK_OK) {
        free(enc);
        return JS_ThrowRangeError(ctx, "toDataURL: encoding failed");
    }
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t out_len = ((enc_len + 2u) / 3u) * 4u;
    size_t pre_len = strlen("data:") + strlen(mime_buf) + strlen(";base64,");
    char* s = (char*)malloc(pre_len + out_len + 1u);
    if (!s) { free(enc); return JS_ThrowOutOfMemory(ctx); }
    int npre = snprintf(s, pre_len + 1u, "data:%s;base64,", mime_buf);
    char* d = s + npre;
    for (size_t i = 0; i < enc_len; i += 3u) {
        uint32_t v = ((uint32_t)enc[i] << 16)
            | ((i + 1u < enc_len ? (uint32_t)enc[i + 1u] : 0u) << 8)
            | (i + 2u < enc_len ? (uint32_t)enc[i + 2u] : 0u);
        *d++ = b64[(v >> 18) & 63u];
        *d++ = b64[(v >> 12) & 63u];
        *d++ = (i + 1u < enc_len) ? b64[(v >> 6) & 63u] : '=';
        *d++ = (i + 2u < enc_len) ? b64[v & 63u] : '=';
    }
    *d = '\0';
    free(enc);
    JSValue res = JS_NewString(ctx, s);
    free(s);
    return res;
}

static const JSCFunctionListEntry canvas_proto[] = {
    JS_CGETSET_MAGIC_DEF("width", canvas_get_dim, canvas_set_dim, 0),
    JS_CGETSET_MAGIC_DEF("height", canvas_get_dim, canvas_set_dim, 1),
    JS_CFUNC_DEF("getContext", 1, canvas_get_context),
    JS_CFUNC_DEF("convertToBlob", 0, canvas_convert_to_blob),
    JS_CFUNC_DEF("transferToImageBitmap", 0, canvas_transfer_bitmap),
    JS_CFUNC_DEF("toBuffer", 0, canvas_to_buffer),
    JS_CFUNC_DEF("toDataURL", 0, canvas_to_data_url),
};

typedef struct {
    int flip_y;
    int premul_none;
    int pixelated;
    int has_rw;
    int has_rh;
    uint32_t rw;
    uint32_t rh;
} CreateBitmapOpts;

static int parse_bitmap_opts(JSContext* ctx, JSValueConst opts, CreateBitmapOpts* out)
{
    memset(out, 0, sizeof(*out));
    if (JS_IsUndefined(opts) || JS_IsNull(opts)) return 0;
    static const char* const allowed[] = {
        "imageOrientation", "premultiplyAlpha", "colorSpaceConversion",
        "resizeWidth", "resizeHeight", "resizeQuality"
    };
    if (check_allowed_opts(ctx, opts, allowed, 6, "createImageBitmap") < 0) return -1;

    JSValue v = JS_GetPropertyStr(ctx, opts, "imageOrientation");
    if (JS_IsException(v)) return -1;
    if (!JS_IsUndefined(v)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        JS_FreeValue(ctx, v);
        if (!s) return -1;
        int has_nul = (memchr(s, '\0', slen) != NULL);
        if (!has_nul && strcmp(s, "flipY") == 0) out->flip_y = 1;
        else if (!has_nul && (strcmp(s, "from-image") == 0 || strcmp(s, "none") == 0)) out->flip_y = 0;
        else { JS_FreeCString(ctx, s); JS_ThrowTypeError(ctx, "createImageBitmap: invalid imageOrientation"); return -1; }
        JS_FreeCString(ctx, s);
    }

    v = JS_GetPropertyStr(ctx, opts, "premultiplyAlpha");
    if (JS_IsException(v)) return -1;
    if (!JS_IsUndefined(v)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        JS_FreeValue(ctx, v);
        if (!s) return -1;
        int has_nul = (memchr(s, '\0', slen) != NULL);
        if (!has_nul && strcmp(s, "none") == 0) out->premul_none = 1;
        else if (!has_nul && (strcmp(s, "premultiply") == 0 || strcmp(s, "default") == 0)) out->premul_none = 0;
        else { JS_FreeCString(ctx, s); JS_ThrowTypeError(ctx, "createImageBitmap: invalid premultiplyAlpha"); return -1; }
        JS_FreeCString(ctx, s);
    }

    v = JS_GetPropertyStr(ctx, opts, "colorSpaceConversion");
    if (JS_IsException(v)) return -1;
    if (!JS_IsUndefined(v)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        JS_FreeValue(ctx, v);
        if (!s) return -1;
        int has_nul = (memchr(s, '\0', slen) != NULL);
        if (has_nul || (strcmp(s, "none") != 0 && strcmp(s, "default") != 0)) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "createImageBitmap: invalid colorSpaceConversion");
            return -1;
        }
        JS_FreeCString(ctx, s);
    }

    v = JS_GetPropertyStr(ctx, opts, "resizeQuality");
    if (JS_IsException(v)) return -1;
    if (!JS_IsUndefined(v)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        JS_FreeValue(ctx, v);
        if (!s) return -1;
        int has_nul = (memchr(s, '\0', slen) != NULL);
        if (!has_nul && strcmp(s, "pixelated") == 0) out->pixelated = 1;
        else if (!has_nul && (strcmp(s, "low") == 0 || strcmp(s, "medium") == 0 || strcmp(s, "high") == 0)) out->pixelated = 0;
        else { JS_FreeCString(ctx, s); JS_ThrowTypeError(ctx, "createImageBitmap: invalid resizeQuality"); return -1; }
        JS_FreeCString(ctx, s);
    }

    v = JS_GetPropertyStr(ctx, opts, "resizeWidth");
    if (JS_IsException(v)) return -1;
    if (!JS_IsUndefined(v)) {
        double d = 0.0;
        int rc = JS_ToFloat64(ctx, &d, v);
        JS_FreeValue(ctx, v);
        if (rc < 0) return -1;
        if (!isfinite(d) || d < 1.0 || floor(d) != d || d > (double)CANVASK_MAX_DIM) {
            JS_ThrowRangeError(ctx, "createImageBitmap: resizeWidth must be a positive integer");
            return -1;
        }
        out->has_rw = 1;
        out->rw = (uint32_t)d;
    }

    v = JS_GetPropertyStr(ctx, opts, "resizeHeight");
    if (JS_IsException(v)) return -1;
    if (!JS_IsUndefined(v)) {
        double d = 0.0;
        int rc = JS_ToFloat64(ctx, &d, v);
        JS_FreeValue(ctx, v);
        if (rc < 0) return -1;
        if (!isfinite(d) || d < 1.0 || floor(d) != d || d > (double)CANVASK_MAX_DIM) {
            JS_ThrowRangeError(ctx, "createImageBitmap: resizeHeight must be a positive integer");
            return -1;
        }
        out->has_rh = 1;
        out->rh = (uint32_t)d;
    }
    return 0;
}

static void bitmap_flip_y(uint8_t* rgba, uint32_t w, uint32_t h)
{
    size_t stride = (size_t)w * 4u;
    uint8_t tmp[256];
    for (uint32_t y = 0; y < h / 2u; y++) {
        uint8_t* top = rgba + (size_t)y * stride;
        uint8_t* bot = rgba + (size_t)(h - 1u - y) * stride;
        size_t off = 0;
        while (off < stride) {
            size_t chunk = stride - off;
            if (chunk > sizeof(tmp)) chunk = sizeof(tmp);
            memcpy(tmp, top + off, chunk);
            memcpy(top + off, bot + off, chunk);
            memcpy(bot + off, tmp, chunk);
            off += chunk;
        }
    }
}

static void bitmap_unpremul_rgba(uint8_t* rgba, size_t npix)
{
    for (size_t i = 0; i < npix; i++) {
        uint8_t* p = rgba + i * 4u;
        uint32_t a = p[3];
        if (a == 0u) {
            p[0] = p[1] = p[2] = 0u;
        } else if (a < 255u) {
            uint32_t r = ((uint32_t)p[0] * 255u + a / 2u) / a;
            uint32_t g = ((uint32_t)p[1] * 255u + a / 2u) / a;
            uint32_t b = ((uint32_t)p[2] * 255u + a / 2u) / a;
            p[0] = (uint8_t)(r > 255u ? 255u : r);
            p[1] = (uint8_t)(g > 255u ? 255u : g);
            p[2] = (uint8_t)(b > 255u ? 255u : b);
        }
    }
}

static void bitmap_resize_nearest(const uint8_t* restrict src, uint32_t sw, uint32_t sh,
                                  uint8_t* restrict dst, uint32_t dw, uint32_t dh)
{
    for (uint32_t y = 0; y < dh; y++) {
        uint32_t sy = (uint32_t)(((uint64_t)y * sh) / dh);
        const uint8_t* srow = src + (size_t)sy * sw * 4u;
        uint8_t* drow = dst + (size_t)y * dw * 4u;
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t sx = (uint32_t)(((uint64_t)x * sw) / dw);
            memcpy(drow + (size_t)x * 4u, srow + (size_t)sx * 4u, 4u);
        }
    }
}

static void bitmap_resize_bilinear(const uint8_t* restrict src, uint32_t sw, uint32_t sh,
                                   uint8_t* restrict dst, uint32_t dw, uint32_t dh)
{
    double scale_x = (double)sw / (double)dw;
    double scale_y = (double)sh / (double)dh;
    for (uint32_t y = 0; y < dh; y++) {
        double fy = ((double)y + 0.5) * scale_y - 0.5;
        if (fy < 0.0) fy = 0.0;
        if (fy > (double)(sh - 1u)) fy = (double)(sh - 1u);
        uint32_t y0 = (uint32_t)fy;
        uint32_t y1 = (y0 + 1u < sh) ? y0 + 1u : y0;
        double wy = fy - (double)y0;
        double iwy = 1.0 - wy;
        const uint8_t* r0 = src + (size_t)y0 * sw * 4u;
        const uint8_t* r1 = src + (size_t)y1 * sw * 4u;
        uint8_t* drow = dst + (size_t)y * dw * 4u;
        for (uint32_t x = 0; x < dw; x++) {
            double fx = ((double)x + 0.5) * scale_x - 0.5;
            if (fx < 0.0) fx = 0.0;
            if (fx > (double)(sw - 1u)) fx = (double)(sw - 1u);
            uint32_t x0 = (uint32_t)fx;
            uint32_t x1 = (x0 + 1u < sw) ? x0 + 1u : x0;
            double wx = fx - (double)x0;
            double iwx = 1.0 - wx;
            const uint8_t* p00 = r0 + (size_t)x0 * 4u;
            const uint8_t* p10 = r0 + (size_t)x1 * 4u;
            const uint8_t* p01 = r1 + (size_t)x0 * 4u;
            const uint8_t* p11 = r1 + (size_t)x1 * 4u;
            uint8_t* dpx = drow + (size_t)x * 4u;
            for (int ch = 0; ch < 4; ch++) {
                double top = (double)p00[ch] * iwx + (double)p10[ch] * wx;
                double bot = (double)p01[ch] * iwx + (double)p11[ch] * wx;
                int iv = (int)(top * iwy + bot * wy + 0.5);
                dpx[ch] = (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
            }
        }
    }
}

enum {
    BM_ERR_OK = 0,
    BM_ERR_NOMEM = 1,
    BM_ERR_DECODE = 2,
    BM_ERR_ZERO = 3,
    BM_ERR_LIMIT = 4,
    BM_ERR_OPEN = 5,
    BM_ERR_SIZE = 6
};

typedef struct {
    char* path;
    uint8_t* enc;
    size_t enc_len;
    uint8_t* px;
    uint32_t sw;
    uint32_t sh;
    uint32_t dw;
    uint32_t dh;
    int need_unpremul;
    int from_load_image;
    CreateBitmapOpts opts;
} BitmapJob;

static void bitmap_job_free(BitmapJob* j)
{
    if (!j) return;
    free(j->path);
    free(j->enc);
    free(j->px);
    free(j);
}

static int bitmap_read_file_work(BitmapJob* j)
{
    FILE* f = fopen(j->path, "rb");
    if (!f) return BM_ERR_OPEN;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return BM_ERR_SIZE;
    }
    long sz = ftell(f);
    if (sz <= 0 || sz > 64L * 1024L * 1024L) {
        fclose(f);
        return BM_ERR_SIZE;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return BM_ERR_SIZE;
    }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return BM_ERR_NOMEM;
    }
    size_t got = fread(buf, 1u, (size_t)sz, f);
    fclose(f);
    if (got == 0u) {
        free(buf);
        return BM_ERR_DECODE;
    }
    j->enc = buf;
    j->enc_len = got;
    return BM_ERR_OK;
}

static int bitmap_process_work(BitmapJob* j)
{
    if (j->enc) {
        imgk_img_t dec = { 0 };
        int rc = imgk_decode(j->enc, j->enc_len, &dec, NULL);
        free(j->enc);
        j->enc = NULL;
        j->enc_len = 0u;
        if (rc != IMGK_OK) return BM_ERR_DECODE;
        uint8_t* pm = cv_alloc_rgba(dec.width, dec.height, 0);
        if (!pm) {
            imgk_img_free(&dec);
            return BM_ERR_NOMEM;
        }
        size_t npix = (size_t)dec.width * dec.height;
        if (j->opts.premul_none) memcpy(pm, dec.data, npix * 4u);
        else canvask_premul_rgba(dec.data, pm, npix);
        j->px = pm;
        j->sw = dec.width;
        j->sh = dec.height;
        imgk_img_free(&dec);
    } else if (j->need_unpremul) {
        size_t npix = (size_t)j->sw * j->sh;
        if (npix > 0u) bitmap_unpremul_rgba(j->px, npix);
    }

    uint32_t sw = j->sw, sh = j->sh;
    uint32_t dw = sw, dh = sh;
    const CreateBitmapOpts* o = &j->opts;
    if (o->has_rw || o->has_rh) {
        if (sw == 0u || sh == 0u) return BM_ERR_ZERO;
        if (o->has_rw && o->has_rh) {
            dw = o->rw;
            dh = o->rh;
        } else if (o->has_rw) {
            dw = o->rw;
            double h = round((double)sh * (double)o->rw / (double)sw);
            if (h < 1.0) h = 1.0;
            if (h > (double)CANVASK_MAX_DIM) return BM_ERR_LIMIT;
            dh = (uint32_t)h;
        } else {
            dh = o->rh;
            double w = round((double)sw * (double)o->rh / (double)sh);
            if (w < 1.0) w = 1.0;
            if (w > (double)CANVASK_MAX_DIM) return BM_ERR_LIMIT;
            dw = (uint32_t)w;
        }
        if ((uint64_t)dw * dh > CANVASK_MAX_PIXELS) return BM_ERR_LIMIT;
        if (dw != sw || dh != sh) {
            uint8_t* dst = cv_alloc_rgba(dw, dh, 0);
            if (!dst) return BM_ERR_NOMEM;
            if (o->pixelated) bitmap_resize_nearest(j->px, sw, sh, dst, dw, dh);
            else bitmap_resize_bilinear(j->px, sw, sh, dst, dw, dh);
            free(j->px);
            j->px = dst;
        }
    }
    if (o->flip_y && dw > 0u && dh > 1u)
        bitmap_flip_y(j->px, dw, dh);
    j->dw = dw;
    j->dh = dh;
    return BM_ERR_OK;
}

static JSValue bitmap_job_entry(JSContext* ctx, void* arg)
{
    BitmapJob* j = (BitmapJob*)arg;
    int rc = BM_ERR_OK;
    if (j->path)
        rc = DYN_OFFLOAD_IO(bitmap_read_file_work(j));
    if (rc == BM_ERR_OK)
        rc = DYN_OFFLOAD_CPU(bitmap_process_work(j));
    if (rc != BM_ERR_OK) {
        int is_load = j->from_load_image;
        bitmap_job_free(j);
        if (rc == BM_ERR_NOMEM) return JS_ThrowOutOfMemory(ctx);
        if (rc == BM_ERR_OPEN) return JS_ThrowTypeError(ctx, "loadImage: cannot open file");
        if (rc == BM_ERR_SIZE) return JS_ThrowRangeError(ctx, "loadImage: invalid file size");
        if (rc == BM_ERR_ZERO) return JS_ThrowRangeError(ctx, "createImageBitmap: cannot resize zero-size image");
        if (rc == BM_ERR_LIMIT) return JS_ThrowRangeError(ctx, "createImageBitmap: target dimensions exceed limit");
        return JS_ThrowTypeError(ctx, is_load
            ? "loadImage: unsupported or corrupt image"
            : "createImageBitmap: failed to decode image bytes");
    }
    uint8_t* px = j->px;
    uint32_t dw = j->dw, dh = j->dh;
    j->px = NULL;
    bitmap_job_free(j);
    return make_bitmap(ctx, dw, dh, px);
}

static JSValue start_bitmap_job(JSContext* ctx, BitmapJob* j)
{
    JSValue prom = dyn_fiber_start(ctx, bitmap_job_entry, j);
    if (JS_IsException(prom))
        bitmap_job_free(j);
    return prom;
}

static JSValue fn_create_image_bitmap(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "createImageBitmap requires source");
    CreateBitmapOpts opts;
    if (parse_bitmap_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &opts) < 0)
        return JS_EXCEPTION;

    size_t boff = 0, blen = 0, bpe = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[0], &boff, &blen, &bpe);
    if (!JS_IsException(ab)) {
        size_t alen = 0;
        uint8_t* raw = JS_GetArrayBuffer(ctx, &alen, ab);
        if (!raw || blen == 0u || imgk_detect(raw + boff, blen) == IMGK_FMT_UNKNOWN) {
            JS_FreeValue(ctx, ab);
            return JS_ThrowTypeError(ctx, "createImageBitmap: failed to decode image bytes");
        }
        uint8_t* enc_copy = (uint8_t*)malloc(blen);
        if (!enc_copy) {
            JS_FreeValue(ctx, ab);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(enc_copy, raw + boff, blen);
        JS_FreeValue(ctx, ab);
        BitmapJob* j = (BitmapJob*)calloc(1u, sizeof(*j));
        if (!j) {
            free(enc_copy);
            return JS_ThrowOutOfMemory(ctx);
        }
        j->enc = enc_copy;
        j->enc_len = blen;
        j->opts = opts;
        return start_bitmap_job(ctx, j);
    }
    if (JS_HasUncatchableException(ctx)) return JS_EXCEPTION;
    JS_FreeValue(ctx, JS_GetException(ctx));

    ImageDataObj* id = (ImageDataObj*)JS_GetOpaque(argv[0], g_imagedata_cid);
    if (id && opts.premul_none) {
        JSValue dv = JS_GetPropertyStr(ctx, argv[0], "data");
        if (JS_IsException(dv)) return JS_EXCEPTION;
        size_t dboff = 0, dblen = 0, dbpe = 0;
        JSValue dab = JS_GetTypedArrayBuffer(ctx, dv, &dboff, &dblen, &dbpe);
        JS_FreeValue(ctx, dv);
        if (JS_IsException(dab)) return JS_EXCEPTION;
        size_t dalen = 0;
        uint8_t* draw = JS_GetArrayBuffer(ctx, &dalen, dab);
        size_t npix = (size_t)id->width * id->height;
        size_t nb = npix * 4u;
        if (!draw || dblen < nb) { JS_FreeValue(ctx, dab); return JS_ThrowTypeError(ctx, "createImageBitmap: invalid ImageData buffer"); }
        uint8_t* copy = (uint8_t*)malloc(nb ? nb : 1u);
        if (!copy) { JS_FreeValue(ctx, dab); return JS_ThrowOutOfMemory(ctx); }
        if (nb) memcpy(copy, draw + dboff, nb);
        JS_FreeValue(ctx, dab);
        BitmapJob* j = (BitmapJob*)calloc(1u, sizeof(*j));
        if (!j) {
            free(copy);
            return JS_ThrowOutOfMemory(ctx);
        }
        j->px = copy;
        j->sw = id->width;
        j->sh = id->height;
        j->opts = opts;
        return start_bitmap_job(ctx, j);
    }

    const uint8_t* src_px = NULL;
    uint8_t* owned = NULL;
    uint32_t sw = 0, sh = 0;
    if (extract_premul_source(ctx, argv[0], &src_px, &sw, &sh, &owned) < 0) return JS_EXCEPTION;
    size_t npix = (size_t)sw * sh;
    size_t nb = npix * 4u;
    uint8_t* copy = owned ? owned : (uint8_t*)malloc(nb ? nb : 1u);
    if (!copy) return JS_ThrowOutOfMemory(ctx);
    if (!owned && nb) memcpy(copy, src_px, nb);
    BitmapJob* j = (BitmapJob*)calloc(1u, sizeof(*j));
    if (!j) {
        free(copy);
        return JS_ThrowOutOfMemory(ctx);
    }
    j->px = copy;
    j->sw = sw;
    j->sh = sh;
    j->need_unpremul = opts.premul_none && npix > 0u;
    j->opts = opts;
    return start_bitmap_job(ctx, j);
}

static JSValue fn_create_canvas(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "OffscreenCanvas");
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor)) return JS_EXCEPTION;
    JSValue res = JS_CallConstructor(ctx, ctor, argc > 2 ? 2 : argc, argv);
    JS_FreeValue(ctx, ctor);
    return res;
}

static JSValue fn_load_image(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "loadImage requires path or bytes");
    if (JS_IsString(argv[0])) {
        const char* path = JS_ToCString(ctx, argv[0]);
        if (!path) return JS_EXCEPTION;
        size_t plen = strlen(path);
        char* pcopy = (char*)malloc(plen + 1u);
        if (!pcopy) {
            JS_FreeCString(ctx, path);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(pcopy, path, plen + 1u);
        JS_FreeCString(ctx, path);
        BitmapJob* j = (BitmapJob*)calloc(1u, sizeof(*j));
        if (!j) {
            free(pcopy);
            return JS_ThrowOutOfMemory(ctx);
        }
        j->path = pcopy;
        j->from_load_image = 1;
        return start_bitmap_job(ctx, j);
    }
    return fn_create_image_bitmap(ctx, JS_UNDEFINED, 1, argv);
}

static JSValue fn_register_font(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2) return JS_ThrowTypeError(ctx, "registerFont requires path and { family }");
    static const char* const allowed[] = { "family", "weight", "style" };
    if (check_allowed_opts(ctx, argv[1], allowed, 3, "registerFont") < 0) return JS_EXCEPTION;
    const char* path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    JSValue fv = JS_GetPropertyStr(ctx, argv[1], "family");
    if (JS_IsException(fv)) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
    const char* fam = JS_ToCString(ctx, fv);
    JS_FreeValue(ctx, fv);
    if (!fam) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
    int rc = canvask_font_reg_add_file(ensure_font_reg(), fam, path, 400, 0);
    JS_FreeCString(ctx, fam);
    JS_FreeCString(ctx, path);
    if (rc != CANVASK_OK) return JS_ThrowTypeError(ctx, "registerFont: failed to load font file");
    return JS_UNDEFINED;
}

static const char* const CANVAS_EXPORTS[] = {
    "OffscreenCanvas", "OffscreenCanvasRenderingContext2D", "Path2D", "ImageData",
    "CanvasGradient", "CanvasPattern", "TextMetrics", "ImageBitmap", "createImageBitmap",
    "DOMMatrix", "DOMMatrixReadOnly", "DOMPoint", "DOMPointReadOnly",
    "DOMRect", "DOMRectReadOnly", "DOMQuad", "FontFace", "FontFaceSet", "fonts",
    "createCanvas", "loadImage", "registerFont"
};

static int canvas_module_init(JSContext* ctx, JSModuleDef* m)
{
    JSValue global = JS_GetGlobalObject(ctx);
    for (size_t i = 0; i < 19; i++) {
        JSValue v = JS_GetPropertyStr(ctx, global, CANVAS_EXPORTS[i]);
        if (JS_IsException(v)) { JS_FreeValue(ctx, global); return -1; }
        JS_SetModuleExport(ctx, m, CANVAS_EXPORTS[i], v);
    }
    JS_FreeValue(ctx, global);
    JS_SetModuleExport(ctx, m, "createCanvas", JS_NewCFunction(ctx, fn_create_canvas, "createCanvas", 2));
    JS_SetModuleExport(ctx, m, "loadImage", JS_NewCFunction(ctx, fn_load_image, "loadImage", 1));
    JS_SetModuleExport(ctx, m, "registerFont", JS_NewCFunction(ctx, fn_register_font, "registerFont", 2));
    return 0;
}

static JSValue illegal_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target; (void)argc; (void)argv;
    return JS_ThrowTypeError(ctx, "Illegal constructor");
}

int js_nat_init_canvas(JSContext* ctx)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue global = JS_GetGlobalObject(ctx);
    if (canvas_install_geom_globals(ctx, global) < 0) {
        JS_FreeValue(ctx, global);
        return -1;
    }

    JS_NewClassID(&g_path2d_cid);
    JS_NewClassID(&g_imagedata_cid);
    JS_NewClassID(&g_grad_cid);
    JS_NewClassID(&g_pat_cid);
    JS_NewClassID(&g_tm_cid);
    JS_NewClassID(&g_bitmap_cid);
    JS_NewClassID(&g_fontface_cid);
    JS_NewClassID(&g_fontset_cid);
    JS_NewClassID(&g_ctx2d_cid);
    JS_NewClassID(&g_canvas_cid);

    if (!JS_IsRegisteredClass(rt, g_path2d_cid)) JS_NewClass(rt, g_path2d_cid, &path2d_cls);
    if (!JS_IsRegisteredClass(rt, g_imagedata_cid)) JS_NewClass(rt, g_imagedata_cid, &imagedata_cls);
    if (!JS_IsRegisteredClass(rt, g_grad_cid)) JS_NewClass(rt, g_grad_cid, &grad_cls);
    if (!JS_IsRegisteredClass(rt, g_pat_cid)) JS_NewClass(rt, g_pat_cid, &pat_cls);
    if (!JS_IsRegisteredClass(rt, g_tm_cid)) JS_NewClass(rt, g_tm_cid, &tm_cls);
    if (!JS_IsRegisteredClass(rt, g_bitmap_cid)) JS_NewClass(rt, g_bitmap_cid, &bitmap_cls);
    if (!JS_IsRegisteredClass(rt, g_fontface_cid)) JS_NewClass(rt, g_fontface_cid, &fontface_cls);
    if (!JS_IsRegisteredClass(rt, g_fontset_cid)) JS_NewClass(rt, g_fontset_cid, &fontset_cls);
    if (!JS_IsRegisteredClass(rt, g_ctx2d_cid)) JS_NewClass(rt, g_ctx2d_cid, &ctx2d_cls);
    if (!JS_IsRegisteredClass(rt, g_canvas_cid)) JS_NewClass(rt, g_canvas_cid, &canvas_cls);

    JSValue p_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, p_proto, path2d_proto, countof(path2d_proto));
    JS_SetClassProto(ctx, g_path2d_cid, p_proto);
    JSValue p_ctor = JS_NewCFunction2(ctx, path2d_ctor, "Path2D", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, p_ctor, p_proto);
    JS_SetPropertyStr(ctx, global, "Path2D", p_ctor);

    JSValue id_proto = JS_NewObject(ctx);
    JS_SetClassProto(ctx, g_imagedata_cid, id_proto);
    JSValue id_ctor = JS_NewCFunction2(ctx, imagedata_ctor, "ImageData", 2, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, id_ctor, id_proto);
    JS_SetPropertyStr(ctx, global, "ImageData", id_ctor);

    JSValue gr_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, gr_proto, grad_proto, countof(grad_proto));
    JS_SetClassProto(ctx, g_grad_cid, gr_proto);
    JSValue gr_ctor = JS_NewCFunction2(ctx, illegal_ctor, "CanvasGradient", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, gr_ctor, gr_proto);
    JS_SetPropertyStr(ctx, global, "CanvasGradient", gr_ctor);

    JSValue pt_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, pt_proto, pat_proto, countof(pat_proto));
    JS_SetClassProto(ctx, g_pat_cid, pt_proto);
    JSValue pt_ctor = JS_NewCFunction2(ctx, illegal_ctor, "CanvasPattern", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, pt_ctor, pt_proto);
    JS_SetPropertyStr(ctx, global, "CanvasPattern", pt_ctor);

    JSValue tm_proto = JS_NewObject(ctx);
    JS_SetClassProto(ctx, g_tm_cid, tm_proto);
    JSValue tm_ctor = JS_NewCFunction2(ctx, illegal_ctor, "TextMetrics", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, tm_ctor, tm_proto);
    JS_SetPropertyStr(ctx, global, "TextMetrics", tm_ctor);

    JSValue bm_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, bm_proto, bitmap_proto, countof(bitmap_proto));
    JS_SetClassProto(ctx, g_bitmap_cid, bm_proto);
    JSValue bm_ctor = JS_NewCFunction2(ctx, illegal_ctor, "ImageBitmap", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, bm_ctor, bm_proto);
    JS_SetPropertyStr(ctx, global, "ImageBitmap", bm_ctor);
    JS_SetPropertyStr(ctx, global, "createImageBitmap", JS_NewCFunction(ctx, fn_create_image_bitmap, "createImageBitmap", 1));

    JSValue ff_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, ff_proto, fontface_proto, countof(fontface_proto));
    JS_SetClassProto(ctx, g_fontface_cid, ff_proto);
    JSValue ff_ctor = JS_NewCFunction2(ctx, fontface_ctor, "FontFace", 2, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, ff_ctor, ff_proto);
    JS_SetPropertyStr(ctx, global, "FontFace", ff_ctor);

    JSValue fs_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, fs_proto, fontset_proto, countof(fontset_proto));
    JS_SetClassProto(ctx, g_fontset_cid, fs_proto);
    JSValue fs_ctor = JS_NewCFunction2(ctx, illegal_ctor, "FontFaceSet", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, fs_ctor, fs_proto);
    JS_SetPropertyStr(ctx, global, "FontFaceSet", fs_ctor);
    JS_SetPropertyStr(ctx, global, "fonts", JS_NewObjectClass(ctx, (int)g_fontset_cid));

    JSValue c2_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, c2_proto, ctx2d_proto, countof(ctx2d_proto));
    JS_SetClassProto(ctx, g_ctx2d_cid, c2_proto);
    JSValue c2_ctor = JS_NewCFunction2(ctx, illegal_ctor, "OffscreenCanvasRenderingContext2D", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, c2_ctor, c2_proto);
    JS_SetPropertyStr(ctx, global, "OffscreenCanvasRenderingContext2D", c2_ctor);

    JSValue cv_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, cv_proto, canvas_proto, countof(canvas_proto));
    JS_SetClassProto(ctx, g_canvas_cid, cv_proto);
    JSValue cv_ctor = JS_NewCFunction2(ctx, canvas_ctor, "OffscreenCanvas", 2, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, cv_ctor, cv_proto);
    JS_SetPropertyStr(ctx, global, "OffscreenCanvas", cv_ctor);

    JS_FreeValue(ctx, global);

    JSModuleDef* m = JS_NewCModule(ctx, "dyna:canvas", canvas_module_init);
    if (!m) return -1;
    for (size_t i = 0; i < countof(CANVAS_EXPORTS); i++)
        JS_AddModuleExport(ctx, m, CANVAS_EXPORTS[i]);
    return 0;
}

#endif
