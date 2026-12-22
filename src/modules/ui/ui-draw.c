#include "ui-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_UI)

JSValue uib_pixels(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uib* u = uib_get(ctx, this_val);
    size_t bytes;
    (void)argc;
    (void)argv;
    if (!u)
        return JS_EXCEPTION;
    if (u->busy)
        return JS_ThrowTypeError(ctx, "dyna:ui: pixels() reads a finished frame; call it after frame() returns");
    if (!u->frames)
        return JS_ThrowTypeError(ctx, "dyna:ui: pixels() before the first frame()");
    bytes = (size_t)u->w * (size_t)u->h * 4;
    if (!u->px || !u->raster_ok) {
        if (!u->px) {
            u->px = dyn_nat_malloc(bytes);
            if (!u->px)
                return JS_ThrowOutOfMemory(ctx);
        }
        dyn_ui_raster(u->ui, u->px, u->w, u->h, (size_t)u->w * 4, u->clear);
        u->raster_ok = 1;
    }
    return dyn_nat_u8_copy(ctx, u->px, bytes);
}

JSValue uib_pixels_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uib* u;
    uint8_t* dst = NULL;
    size_t n = 0, bytes;
    if (uib_bytes_rw(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "pixelsInto", &dst, &n))
        return JS_EXCEPTION;
    u = uib_get(ctx, this_val);
    if (!u)
        return JS_EXCEPTION;
    if (u->busy)
        return JS_ThrowTypeError(ctx, "dyna:ui: pixelsInto() reads a finished frame; call it after frame() returns");
    if (!u->frames)
        return JS_ThrowTypeError(ctx, "dyna:ui: pixelsInto() before the first frame()");
    bytes = (size_t)u->w * (size_t)u->h * 4;
    if (n != bytes)
        return JS_ThrowRangeError(ctx, "dyna:ui: pixelsInto() takes a Uint8Array of pixelWidth * pixelHeight * 4 = %zu bytes, not %zu", bytes, n);
    if (u->px && u->raster_ok)
        memcpy(dst, u->px, bytes);
    else
        dyn_ui_raster(u->ui, dst, u->w, u->h, (size_t)u->w * 4, u->clear);
    return JS_DupValue(ctx, argv[0]);
}

JSValue uib_geometry(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uib* u = uib_get(ctx, this_val);
    const dyn_ui_gvertex* v;
    const uint32_t* idx;
    const dyn_ui_batch* b;
    size_t nv, ni, nb, i, nf_bytes, ni_bytes;
    JSValue o, arr, fv, iv;
    int bad;
    (void)argc;
    (void)argv;
    if (!u)
        return JS_EXCEPTION;
    if (u->busy || !u->frames)
        return JS_ThrowTypeError(ctx, "dyna:ui: geometry() reads a finished frame");
    if (dyn_ui_tessellate(u->ui, &v, &nv, &idx, &ni, &b, &nb))
        return JS_ThrowOutOfMemory(ctx);
    nf_bytes = dyn_sat_mul(nv, 8 * sizeof(float));
    ni_bytes = dyn_sat_mul(ni, sizeof(uint32_t));
    if (nf_bytes == (size_t)-1 || ni_bytes == (size_t)-1 || nv > (size_t)INT32_MAX / 8)
        return JS_ThrowOutOfMemory(ctx);
    {
        const float inv255 = 1.0f / 255.0f;
        JSValueConst len_v = JS_NewInt64(ctx, (int64_t)nv * 8);
        size_t off = 0, len = 0, bpe = 0, blen = 0;
        JSValue ab;
        float* f;
        fv = JS_NewTypedArray(ctx, 1, &len_v, JS_TYPED_ARRAY_FLOAT32);
        if (JS_IsException(fv))
            return fv;
        if (nv > 0) {
            ab = JS_GetTypedArrayBuffer(ctx, fv, &off, &len, &bpe);
            if (JS_IsException(ab)) {
                JS_FreeValue(ctx, fv);
                return ab;
            }
            f = (float*)(void*)(JS_GetArrayBuffer(ctx, &blen, ab) + off);
            JS_FreeValue(ctx, ab);
            for (i = 0; i < nv; i++) {
                const dyn_ui_gvertex* vi = &v[i];
                uint32_t c = vi->color;
                float* d = f + i * 8;
                d[0] = vi->x;
                d[1] = vi->y;
                d[2] = (float)(c >> 24) * inv255;
                d[3] = (float)((c >> 16) & 0xFFu) * inv255;
                d[4] = (float)((c >> 8) & 0xFFu) * inv255;
                d[5] = (float)(c & 0xFFu) * inv255;
                d[6] = vi->u;
                d[7] = vi->v;
            }
        }
        len_v = JS_NewInt64(ctx, (int64_t)ni);
        iv = JS_NewTypedArray(ctx, 1, &len_v, JS_TYPED_ARRAY_UINT32);
        if (JS_IsException(iv)) {
            JS_FreeValue(ctx, fv);
            return iv;
        }
        if (ni > 0) {
            ab = JS_GetTypedArrayBuffer(ctx, iv, &off, &len, &bpe);
            if (JS_IsException(ab)) {
                JS_FreeValue(ctx, fv);
                JS_FreeValue(ctx, iv);
                return ab;
            }
            memcpy(JS_GetArrayBuffer(ctx, &blen, ab) + off, idx, ni_bytes);
            JS_FreeValue(ctx, ab);
        }
    }
    o = JS_NewObject(ctx);
    arr = JS_NewArray(ctx);
    bad = JS_IsException(o) || JS_IsException(arr);
    if (bad) {
        JS_FreeValue(ctx, fv);
        JS_FreeValue(ctx, iv);
    } else if (JS_DefinePropertyValueStr(ctx, o, "vertices", fv, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, iv);
        bad = 1;
    } else {
        bad = JS_DefinePropertyValueStr(ctx, o, "indices", iv, JS_PROP_C_W_E) < 0;
    }
    if (bad) {
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, arr);
        return JS_EXCEPTION;
    }
    for (i = 0; i < nb; i++) {
        const dyn_ui_batch* bi = &b[i];
        dyn_ui_rect r = bi->clip;
        JSValue bv[4], bo;
        bv[0] = bi->texture == DYN_UI_TEX_ATLAS ? JS_AtomToString(ctx, u->atom_atlas) : JS_NewUint32(ctx, bi->texture);
        bv[1] = JS_NewUint32(ctx, bi->first);
        bv[2] = JS_NewUint32(ctx, bi->count);
        bv[3] = uib_rect_px(ctx, u, &r);
        if (JS_IsException(bv[0]) || JS_IsException(bv[3])) {
            JS_FreeValue(ctx, bv[0]);
            JS_FreeValue(ctx, bv[3]);
            JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        bo = uib_fill(ctx, u->batch_tpl, 4, bv);
        if (JS_IsException(bo) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, bo, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, o, "batches", arr, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

#endif
