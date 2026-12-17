#include "dyna-nat.h"
#include "cutils.h"
#include "core/dyn-pdfk.h"

#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_PDF)

static JSClassID g_pdf_doc_cid = 0;
static JSClassID g_pdf_page_cid = 0;
static JSClassID g_pdf_reader_cid = 0;

typedef struct {
    pdfk_writer_t* w;
    int closed;
} PdfDocObj;

typedef struct {
    JSValue doc_val;
    PdfDocObj* doc;
    uint32_t page_idx;
} PdfPageObj;

typedef struct {
    pdfk_reader_t* r;
    int closed;
} PdfReaderObj;

static int check_allowed_opts(JSContext* ctx, JSValueConst opts, const char* const* allowed, size_t n, const char* who)
{
    if (JS_IsUndefined(opts) || JS_IsNull(opts))
        return 0;
    if (!JS_IsObject(opts) || JS_IsArray(ctx, opts)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    JSPropertyEnum* props = NULL;
    uint32_t len = 0u;
    if (JS_GetOwnPropertyNames(ctx, &props, &len, opts, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    for (uint32_t i = 0u; i < len; i++) {
        const char* k = JS_AtomToCString(ctx, props[i].atom);
        if (!k) {
            for (uint32_t m = 0u; m < len; m++) JS_FreeAtom(ctx, props[m].atom);
            js_free(ctx, props);
            return -1;
        }
        int ok = 0;
        for (size_t j = 0u; j < n; j++) {
            if (strcmp(k, allowed[j]) == 0) {
                ok = 1;
                break;
            }
        }
        if (!ok) {
            JS_ThrowTypeError(ctx, "%s: unknown option \"%s\"", who, k);
            JS_FreeCString(ctx, k);
            for (uint32_t m = 0u; m < len; m++) JS_FreeAtom(ctx, props[m].atom);
            js_free(ctx, props);
            return -1;
        }
        JS_FreeCString(ctx, k);
    }
    for (uint32_t m = 0u; m < len; m++) JS_FreeAtom(ctx, props[m].atom);
    js_free(ctx, props);
    return 0;
}

static JSValue make_u8_copy(JSContext* ctx, const uint8_t* data, size_t len)
{
    JSValue ab = JS_NewArrayBufferCopy(ctx, data, len);
    if (JS_IsException(ab))
        return ab;
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, g, "Uint8Array");
    JS_FreeValue(ctx, g);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, ab);
        return ctor;
    }
    JSValue u8 = JS_CallConstructor(ctx, ctor, 1, &ab);
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, ab);
    return u8;
}

static int read_bytes_view(JSContext* ctx, JSValueConst v, const uint8_t** out_p, size_t* out_n, JSValue* hold_out)
{
    *hold_out = JS_UNDEFINED;
    size_t boff = 0u, blen = 0u, bpe = 0u;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &boff, &blen, &bpe);
    if (!JS_IsException(ab)) {
        size_t alen = 0u;
        uint8_t* raw = JS_GetArrayBuffer(ctx, &alen, ab);
        if (!raw || boff + blen > alen) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "invalid typed array buffer");
            return -1;
        }
        *out_p = raw + boff;
        *out_n = blen;
        *hold_out = ab;
        return 0;
    }
    JSValue exc = JS_GetException(ctx);
    JS_FreeValue(ctx, exc);
    size_t alen = 0u;
    uint8_t* raw = JS_GetArrayBuffer(ctx, &alen, v);
    if (raw) {
        *out_p = raw;
        *out_n = alen;
        return 0;
    }
    JS_ThrowTypeError(ctx, "expected Uint8Array or ArrayBuffer");
    return -1;
}

static int parse_rgb_opt(JSContext* ctx, JSValueConst obj, const char* key, int* present, pdfk_rgb_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(ctx, v);
        *present = 0;
        return 0;
    }
    if (JS_IsString(v)) {
        const char* s = JS_ToCString(ctx, v);
        JS_FreeValue(ctx, v);
        if (!s)
            return -1;
        if (s[0] == '#' && strlen(s) == 7u) {
            unsigned long rgb = strtoul(s + 1, NULL, 16);
            out->r = (double)((rgb >> 16) & 0xFFu) / 255.0;
            out->g = (double)((rgb >> 8) & 0xFFu) / 255.0;
            out->b = (double)(rgb & 0xFFu) / 255.0;
            JS_FreeCString(ctx, s);
            *present = 1;
            return 0;
        }
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "%s: expected #rrggbb or [r,g,b]", key);
        return -1;
    }
    if (JS_IsArray(ctx, v)) {
        double c[3] = { 0.0, 0.0, 0.0 };
        JSValue e0 = JS_GetPropertyUint32(ctx, v, 0u);
        JSValue e1 = JS_GetPropertyUint32(ctx, v, 1u);
        JSValue e2 = JS_GetPropertyUint32(ctx, v, 2u);
        int rc = JS_ToFloat64(ctx, &c[0], e0) | JS_ToFloat64(ctx, &c[1], e1) | JS_ToFloat64(ctx, &c[2], e2);
        JS_FreeValue(ctx, e0);
        JS_FreeValue(ctx, e1);
        JS_FreeValue(ctx, e2);
        JS_FreeValue(ctx, v);
        if (rc < 0)
            return -1;
        out->r = c[0];
        out->g = c[1];
        out->b = c[2];
        *present = 1;
        return 0;
    }
    JS_FreeValue(ctx, v);
    JS_ThrowTypeError(ctx, "%s: expected #rrggbb or [r,g,b]", key);
    return -1;
}

static int opt_f64(JSContext* ctx, JSValueConst obj, const char* key, double def, double* out)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        *out = def;
        return 0;
    }
    int rc = JS_ToFloat64(ctx, out, v);
    JS_FreeValue(ctx, v);
    return rc;
}

static PdfDocObj* get_doc(JSContext* ctx, JSValueConst v)
{
    PdfDocObj* d = (PdfDocObj*)JS_GetOpaque2(ctx, v, g_pdf_doc_cid);
    if (!d)
        return NULL;
    if (d->closed || !d->w) {
        JS_ThrowTypeError(ctx, "PDFDocument is closed");
        return NULL;
    }
    return d;
}

static PdfPageObj* get_page(JSContext* ctx, JSValueConst v)
{
    PdfPageObj* p = (PdfPageObj*)JS_GetOpaque2(ctx, v, g_pdf_page_cid);
    if (!p)
        return NULL;
    if (!p->doc || p->doc->closed || !p->doc->w) {
        JS_ThrowTypeError(ctx, "PDFDocument is closed");
        return NULL;
    }
    return p;
}

static PdfReaderObj* get_reader(JSContext* ctx, JSValueConst v)
{
    PdfReaderObj* r = (PdfReaderObj*)JS_GetOpaque2(ctx, v, g_pdf_reader_cid);
    if (!r)
        return NULL;
    if (r->closed || !r->r) {
        JS_ThrowTypeError(ctx, "PDFReader is closed");
        return NULL;
    }
    return r;
}

static void pdf_doc_fin(JSRuntime* rt, JSValue val)
{
    PdfDocObj* d = (PdfDocObj*)JS_GetOpaque(val, g_pdf_doc_cid);
    if (!d)
        return;
    if (d->w)
        pdfk_writer_free(d->w);
    js_free_rt(rt, d);
}

static void pdf_page_fin(JSRuntime* rt, JSValue val)
{
    PdfPageObj* p = (PdfPageObj*)JS_GetOpaque(val, g_pdf_page_cid);
    if (!p)
        return;
    JS_FreeValueRT(rt, p->doc_val);
    js_free_rt(rt, p);
}

static void pdf_page_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    PdfPageObj* p = (PdfPageObj*)JS_GetOpaque(val, g_pdf_page_cid);
    if (p)
        JS_MarkValue(rt, p->doc_val, mark_func);
}

static void pdf_reader_fin(JSRuntime* rt, JSValue val)
{
    PdfReaderObj* r = (PdfReaderObj*)JS_GetOpaque(val, g_pdf_reader_cid);
    if (!r)
        return;
    if (r->r)
        pdfk_reader_free(r->r);
    js_free_rt(rt, r);
}

static JSValue pdf_doc_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    int compress = 1;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        static const char* const allowed[] = { "compress", "title", "author", "subject", "keywords", "creator", "producer" };
        if (check_allowed_opts(ctx, argv[0], allowed, countof(allowed), "PDFDocument") < 0)
            return JS_EXCEPTION;
        JSValue cv = JS_GetPropertyStr(ctx, argv[0], "compress");
        if (JS_IsException(cv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(cv))
            compress = JS_ToBool(ctx, cv);
        JS_FreeValue(ctx, cv);
    }
    pdfk_writer_t* w = pdfk_writer_new(compress);
    if (!w)
        return JS_ThrowOutOfMemory(ctx);
    if (argc > 0 && JS_IsObject(argv[0])) {
        static const char* const mkeys[6] = { "title", "author", "subject", "keywords", "creator", "producer" };
        for (int i = 0; i < 6; i++) {
            JSValue mv = JS_GetPropertyStr(ctx, argv[0], mkeys[i]);
            if (JS_IsException(mv)) { pdfk_writer_free(w); return JS_EXCEPTION; }
            if (!JS_IsUndefined(mv) && !JS_IsNull(mv)) {
                const char* s = JS_ToCString(ctx, mv);
                JS_FreeValue(ctx, mv);
                if (!s) { pdfk_writer_free(w); return JS_EXCEPTION; }
                int rc = pdfk_writer_set_meta(w, mkeys[i], s);
                JS_FreeCString(ctx, s);
                if (rc != PDFK_OK) { pdfk_writer_free(w); return JS_ThrowOutOfMemory(ctx); }
            } else {
                JS_FreeValue(ctx, mv);
            }
        }
    }
    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) { pdfk_writer_free(w); return JS_EXCEPTION; }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, g_pdf_doc_cid);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) { pdfk_writer_free(w); return JS_EXCEPTION; }
    PdfDocObj* d = (PdfDocObj*)js_mallocz(ctx, sizeof(*d));
    if (!d) { pdfk_writer_free(w); JS_FreeValue(ctx, obj); return JS_ThrowOutOfMemory(ctx); }
    d->w = w;
    JS_SetOpaque(obj, d);
    return obj;
}

static JSValue pdf_doc_add_page(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfDocObj* d = get_doc(ctx, this_val);
    if (!d)
        return JS_EXCEPTION;
    double pw = 595.28, ph = 841.89;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (JS_IsString(argv[0])) {
            const char* sz = JS_ToCString(ctx, argv[0]);
            if (!sz) return JS_EXCEPTION;
            if (strcmp(sz, "A4") == 0) { pw = 595.28; ph = 841.89; }
            else if (strcmp(sz, "Letter") == 0) { pw = 612.0; ph = 792.0; }
            else if (strcmp(sz, "Legal") == 0) { pw = 612.0; ph = 1008.0; }
            else { JS_FreeCString(ctx, sz); return JS_ThrowTypeError(ctx, "addPage: unknown page size"); }
            JS_FreeCString(ctx, sz);
        } else if (JS_IsObject(argv[0])) {
            static const char* const allowed[] = { "width", "height" };
            if (check_allowed_opts(ctx, argv[0], allowed, countof(allowed), "addPage") < 0)
                return JS_EXCEPTION;
            if (opt_f64(ctx, argv[0], "width", 595.28, &pw) < 0 || opt_f64(ctx, argv[0], "height", 841.89, &ph) < 0)
                return JS_EXCEPTION;
        } else {
            return JS_ThrowTypeError(ctx, "addPage: expected size name or { width, height }");
        }
    }
    int idx = pdfk_writer_add_page(d->w, pw, ph);
    if (idx < 0)
        return JS_ThrowRangeError(ctx, "addPage failed");
    JSValue pg = JS_NewObjectClass(ctx, (int)g_pdf_page_cid);
    if (JS_IsException(pg))
        return pg;
    PdfPageObj* po = (PdfPageObj*)js_mallocz(ctx, sizeof(*po));
    if (!po) { JS_FreeValue(ctx, pg); return JS_ThrowOutOfMemory(ctx); }
    po->doc_val = JS_DupValue(ctx, this_val);
    po->doc = d;
    po->page_idx = (uint32_t)idx;
    JS_SetOpaque(pg, po);
    return pg;
}

static JSValue pdf_doc_embed_jpeg(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfDocObj* d = get_doc(ctx, this_val);
    if (!d) return JS_EXCEPTION;
    if (argc < 3) return JS_ThrowTypeError(ctx, "embedJPEG requires (bytes, width, height)");
    const uint8_t* p = NULL; size_t n = 0u; JSValue hold = JS_UNDEFINED;
    if (read_bytes_view(ctx, argv[0], &p, &n, &hold) < 0) return JS_EXCEPTION;
    uint32_t w = 0u, h = 0u;
    if (JS_ToUint32(ctx, &w, argv[1]) < 0 || JS_ToUint32(ctx, &h, argv[2]) < 0) {
        JS_FreeValue(ctx, hold);
        return JS_EXCEPTION;
    }
    int id = pdfk_writer_embed_jpeg(d->w, p, n, w, h);
    JS_FreeValue(ctx, hold);
    if (id < 0) return JS_ThrowRangeError(ctx, "embedJPEG failed");
    return JS_NewInt32(ctx, id);
}

static JSValue pdf_doc_embed_rgba(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfDocObj* d = get_doc(ctx, this_val);
    if (!d) return JS_EXCEPTION;
    if (argc < 3) return JS_ThrowTypeError(ctx, "embedRGBA requires (rgba, width, height)");
    const uint8_t* p = NULL; size_t n = 0u; JSValue hold = JS_UNDEFINED;
    if (read_bytes_view(ctx, argv[0], &p, &n, &hold) < 0) return JS_EXCEPTION;
    uint32_t w = 0u, h = 0u;
    if (JS_ToUint32(ctx, &w, argv[1]) < 0 || JS_ToUint32(ctx, &h, argv[2]) < 0) {
        JS_FreeValue(ctx, hold);
        return JS_EXCEPTION;
    }
    if ((size_t)w * (size_t)h * 4u > n) {
        JS_FreeValue(ctx, hold);
        return JS_ThrowRangeError(ctx, "embedRGBA: buffer too small");
    }
    int id = pdfk_writer_embed_rgba(d->w, p, w, h);
    JS_FreeValue(ctx, hold);
    if (id < 0) return JS_ThrowRangeError(ctx, "embedRGBA failed");
    return JS_NewInt32(ctx, id);
}

static JSValue pdf_doc_embed_font(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfDocObj* d = get_doc(ctx, this_val);
    if (!d) return JS_EXCEPTION;
    if (argc < 2) return JS_ThrowTypeError(ctx, "embedFont requires (name, ttfBytes)");
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_EXCEPTION;
    const uint8_t* p = NULL; size_t n = 0u; JSValue hold = JS_UNDEFINED;
    if (read_bytes_view(ctx, argv[1], &p, &n, &hold) < 0) { JS_FreeCString(ctx, name); return JS_EXCEPTION; }
    int id = pdfk_writer_embed_font(d->w, name, p, n);
    JS_FreeValue(ctx, hold);
    JS_FreeCString(ctx, name);
    if (id < 0) return JS_ThrowRangeError(ctx, "embedFont failed");
    return JS_NewInt32(ctx, id);
}

static JSValue pdf_doc_add_bookmark(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfDocObj* d = get_doc(ctx, this_val);
    if (!d) return JS_EXCEPTION;
    if (argc < 2) return JS_ThrowTypeError(ctx, "addBookmark requires (title, pageIndex, y?)");
    const char* title = JS_ToCString(ctx, argv[0]);
    if (!title) return JS_EXCEPTION;
    uint32_t pi = 0u;
    if (JS_ToUint32(ctx, &pi, argv[1]) < 0) { JS_FreeCString(ctx, title); return JS_EXCEPTION; }
    double y = 792.0;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (JS_ToFloat64(ctx, &y, argv[2]) < 0) { JS_FreeCString(ctx, title); return JS_EXCEPTION; }
    }
    int rc = pdfk_writer_add_bookmark(d->w, title, pi, y);
    JS_FreeCString(ctx, title);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "addBookmark failed");
    return JS_UNDEFINED;
}

static JSValue pdf_doc_save(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    PdfDocObj* d = get_doc(ctx, this_val);
    if (!d) return JS_EXCEPTION;
    uint8_t* buf = NULL;
    size_t len = 0u;
    int rc = pdfk_writer_save(d->w, &buf, &len);
    if (rc != PDFK_OK) return JS_ThrowOutOfMemory(ctx);
    JSValue u8 = make_u8_copy(ctx, buf, len);
    free(buf);
    return u8;
}

static JSValue pdf_doc_page_count(JSContext* ctx, JSValueConst this_val)
{
    PdfDocObj* d = get_doc(ctx, this_val);
    if (!d) return JS_EXCEPTION;
    return JS_NewUint32(ctx, pdfk_writer_page_count(d->w));
}

static JSValue pdf_doc_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    PdfDocObj* d = (PdfDocObj*)JS_GetOpaque2(ctx, this_val, g_pdf_doc_cid);
    if (!d) return JS_EXCEPTION;
    if (!d->closed && d->w) {
        pdfk_writer_free(d->w);
        d->w = NULL;
        d->closed = 1;
    }
    return JS_UNDEFINED;
}

static JSValue pdf_page_draw_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfPageObj* p = get_page(ctx, this_val);
    if (!p) return JS_EXCEPTION;
    if (argc < 3) return JS_ThrowTypeError(ctx, "drawText requires (text, x, y, opts?)");
    size_t tlen = 0u;
    const char* text = JS_ToCStringLen(ctx, &tlen, argv[0]);
    if (!text) return JS_EXCEPTION;
    double x = 0.0, y = 0.0;
    if (JS_ToFloat64(ctx, &x, argv[1]) < 0 || JS_ToFloat64(ctx, &y, argv[2]) < 0) {
        JS_FreeCString(ctx, text);
        return JS_EXCEPTION;
    }
    double fsize = 12.0, rot = 0.0;
    pdfk_rgb_t col = { 0.0, 0.0, 0.0 };
    const char* font = NULL;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        static const char* const allowed[] = { "font", "size", "color", "rotate" };
        if (check_allowed_opts(ctx, argv[3], allowed, countof(allowed), "drawText") < 0) {
            JS_FreeCString(ctx, text);
            return JS_EXCEPTION;
        }
        int has_col = 0;
        if (opt_f64(ctx, argv[3], "size", 12.0, &fsize) < 0
            || opt_f64(ctx, argv[3], "rotate", 0.0, &rot) < 0
            || parse_rgb_opt(ctx, argv[3], "color", &has_col, &col) < 0) {
            JS_FreeCString(ctx, text);
            return JS_EXCEPTION;
        }
        JSValue fv = JS_GetPropertyStr(ctx, argv[3], "font");
        if (JS_IsException(fv)) { JS_FreeCString(ctx, text); return JS_EXCEPTION; }
        if (!JS_IsUndefined(fv)) {
            font = JS_ToCString(ctx, fv);
            JS_FreeValue(ctx, fv);
            if (!font) { JS_FreeCString(ctx, text); return JS_EXCEPTION; }
        } else {
            JS_FreeValue(ctx, fv);
        }
    }
    int rc = pdfk_page_draw_text(p->doc->w, p->page_idx, text, tlen, x, y, font, fsize, col, rot);
    if (font) JS_FreeCString(ctx, font);
    JS_FreeCString(ctx, text);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "drawText failed");
    return JS_UNDEFINED;
}

static JSValue pdf_page_draw_line(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfPageObj* p = get_page(ctx, this_val);
    if (!p) return JS_EXCEPTION;
    if (argc < 4) return JS_ThrowTypeError(ctx, "drawLine requires (x1, y1, x2, y2, opts?)");
    double x1, y1, x2, y2;
    if (JS_ToFloat64(ctx, &x1, argv[0]) < 0 || JS_ToFloat64(ctx, &y1, argv[1]) < 0
        || JS_ToFloat64(ctx, &x2, argv[2]) < 0 || JS_ToFloat64(ctx, &y2, argv[3]) < 0)
        return JS_EXCEPTION;
    pdfk_rgb_t col = { 0.0, 0.0, 0.0 };
    double lw = 1.0;
    if (argc > 4 && !JS_IsUndefined(argv[4]) && !JS_IsNull(argv[4])) {
        static const char* const allowed[] = { "color", "width" };
        if (check_allowed_opts(ctx, argv[4], allowed, countof(allowed), "drawLine") < 0)
            return JS_EXCEPTION;
        int has_col = 0;
        if (opt_f64(ctx, argv[4], "width", 1.0, &lw) < 0 || parse_rgb_opt(ctx, argv[4], "color", &has_col, &col) < 0)
            return JS_EXCEPTION;
    }
    int rc = pdfk_page_draw_line(p->doc->w, p->page_idx, x1, y1, x2, y2, col, lw);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "drawLine failed");
    return JS_UNDEFINED;
}

static JSValue pdf_page_draw_rect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfPageObj* p = get_page(ctx, this_val);
    if (!p) return JS_EXCEPTION;
    if (argc < 4) return JS_ThrowTypeError(ctx, "drawRect requires (x, y, w, h, opts?)");
    double x, y, rw, rh;
    if (JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0
        || JS_ToFloat64(ctx, &rw, argv[2]) < 0 || JS_ToFloat64(ctx, &rh, argv[3]) < 0)
        return JS_EXCEPTION;
    int has_fill = 0, has_stroke = 1;
    pdfk_rgb_t fill = { 0, 0, 0 }, stroke = { 0, 0, 0 };
    double lw = 1.0;
    if (argc > 4 && !JS_IsUndefined(argv[4]) && !JS_IsNull(argv[4])) {
        static const char* const allowed[] = { "fill", "stroke", "lineWidth" };
        if (check_allowed_opts(ctx, argv[4], allowed, countof(allowed), "drawRect") < 0)
            return JS_EXCEPTION;
        if (parse_rgb_opt(ctx, argv[4], "fill", &has_fill, &fill) < 0
            || parse_rgb_opt(ctx, argv[4], "stroke", &has_stroke, &stroke) < 0
            || opt_f64(ctx, argv[4], "lineWidth", 1.0, &lw) < 0)
            return JS_EXCEPTION;
    }
    int rc = pdfk_page_draw_rect(p->doc->w, p->page_idx, x, y, rw, rh, has_fill, fill, has_stroke, stroke, lw);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "drawRect failed");
    return JS_UNDEFINED;
}

static JSValue pdf_page_draw_circle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfPageObj* p = get_page(ctx, this_val);
    if (!p) return JS_EXCEPTION;
    if (argc < 3) return JS_ThrowTypeError(ctx, "drawCircle requires (cx, cy, r, opts?)");
    double cx, cy, r;
    if (JS_ToFloat64(ctx, &cx, argv[0]) < 0 || JS_ToFloat64(ctx, &cy, argv[1]) < 0 || JS_ToFloat64(ctx, &r, argv[2]) < 0)
        return JS_EXCEPTION;
    int has_fill = 0, has_stroke = 1;
    pdfk_rgb_t fill = { 0, 0, 0 }, stroke = { 0, 0, 0 };
    double lw = 1.0;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        static const char* const allowed[] = { "fill", "stroke", "lineWidth" };
        if (check_allowed_opts(ctx, argv[3], allowed, countof(allowed), "drawCircle") < 0)
            return JS_EXCEPTION;
        if (parse_rgb_opt(ctx, argv[3], "fill", &has_fill, &fill) < 0
            || parse_rgb_opt(ctx, argv[3], "stroke", &has_stroke, &stroke) < 0
            || opt_f64(ctx, argv[3], "lineWidth", 1.0, &lw) < 0)
            return JS_EXCEPTION;
    }
    int rc = pdfk_page_draw_circle(p->doc->w, p->page_idx, cx, cy, r, has_fill, fill, has_stroke, stroke, lw);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "drawCircle failed");
    return JS_UNDEFINED;
}

static JSValue pdf_page_draw_image(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfPageObj* p = get_page(ctx, this_val);
    if (!p) return JS_EXCEPTION;
    if (argc < 5) return JS_ThrowTypeError(ctx, "drawImage requires (imgId, x, y, w, h)");
    int32_t img_id = 0;
    double x, y, rw, rh;
    if (JS_ToInt32(ctx, &img_id, argv[0]) < 0 || JS_ToFloat64(ctx, &x, argv[1]) < 0 || JS_ToFloat64(ctx, &y, argv[2]) < 0
        || JS_ToFloat64(ctx, &rw, argv[3]) < 0 || JS_ToFloat64(ctx, &rh, argv[4]) < 0)
        return JS_EXCEPTION;
    int rc = pdfk_page_draw_image(p->doc->w, p->page_idx, img_id, x, y, rw, rh);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "drawImage failed");
    return JS_UNDEFINED;
}

static JSValue pdf_page_add_link(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfPageObj* p = get_page(ctx, this_val);
    if (!p) return JS_EXCEPTION;
    if (argc < 5) return JS_ThrowTypeError(ctx, "addLink requires (x, y, w, h, url)");
    double x, y, rw, rh;
    if (JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0
        || JS_ToFloat64(ctx, &rw, argv[2]) < 0 || JS_ToFloat64(ctx, &rh, argv[3]) < 0)
        return JS_EXCEPTION;
    const char* url = JS_ToCString(ctx, argv[4]);
    if (!url) return JS_EXCEPTION;
    int rc = pdfk_page_add_link(p->doc->w, p->page_idx, x, y, rw, rh, url);
    JS_FreeCString(ctx, url);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "addLink failed");
    return JS_UNDEFINED;
}

static JSValue pdf_page_add_field(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfPageObj* p = get_page(ctx, this_val);
    if (!p) return JS_EXCEPTION;
    if (argc < 6) return JS_ThrowTypeError(ctx, "addFormField requires (name, type, x, y, w, h, opts?)");
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_EXCEPTION;
    const char* ftype = JS_ToCString(ctx, argv[1]);
    if (!ftype) { JS_FreeCString(ctx, name); return JS_EXCEPTION; }
    int is_cb = (strcmp(ftype, "checkbox") == 0);
    if (!is_cb && strcmp(ftype, "text") != 0) {
        JS_FreeCString(ctx, name); JS_FreeCString(ctx, ftype);
        return JS_ThrowTypeError(ctx, "addFormField: type must be 'text' or 'checkbox'");
    }
    JS_FreeCString(ctx, ftype);
    double x, y, rw, rh;
    if (JS_ToFloat64(ctx, &x, argv[2]) < 0 || JS_ToFloat64(ctx, &y, argv[3]) < 0
        || JS_ToFloat64(ctx, &rw, argv[4]) < 0 || JS_ToFloat64(ctx, &rh, argv[5]) < 0) {
        JS_FreeCString(ctx, name);
        return JS_EXCEPTION;
    }
    const char* val = NULL;
    int checked = 0;
    if (argc > 6 && !JS_IsUndefined(argv[6]) && !JS_IsNull(argv[6])) {
        static const char* const allowed[] = { "value", "checked" };
        if (check_allowed_opts(ctx, argv[6], allowed, countof(allowed), "addFormField") < 0) {
            JS_FreeCString(ctx, name);
            return JS_EXCEPTION;
        }
        JSValue vv = JS_GetPropertyStr(ctx, argv[6], "value");
        if (JS_IsException(vv)) { JS_FreeCString(ctx, name); return JS_EXCEPTION; }
        if (!JS_IsUndefined(vv)) { val = JS_ToCString(ctx, vv); JS_FreeValue(ctx, vv); if (!val) { JS_FreeCString(ctx, name); return JS_EXCEPTION; } }
        else JS_FreeValue(ctx, vv);
        JSValue cv = JS_GetPropertyStr(ctx, argv[6], "checked");
        if (JS_IsException(cv)) { if (val) JS_FreeCString(ctx, val); JS_FreeCString(ctx, name); return JS_EXCEPTION; }
        if (!JS_IsUndefined(cv)) checked = JS_ToBool(ctx, cv);
        JS_FreeValue(ctx, cv);
    }
    int rc = pdfk_page_add_field(p->doc->w, p->page_idx, name, is_cb, x, y, rw, rh, val, checked);
    if (val) JS_FreeCString(ctx, val);
    JS_FreeCString(ctx, name);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "addFormField failed");
    return JS_UNDEFINED;
}

static JSValue pdf_reader_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc < 1) return JS_ThrowTypeError(ctx, "PDFReader requires bytes");
    const uint8_t* p = NULL; size_t n = 0u; JSValue hold = JS_UNDEFINED;
    if (read_bytes_view(ctx, argv[0], &p, &n, &hold) < 0) return JS_EXCEPTION;
    pdfk_reader_t* r = pdfk_reader_open(p, n);
    JS_FreeValue(ctx, hold);
    if (!r) return JS_ThrowSyntaxError(ctx, "PDFReader: invalid PDF data");
    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) { pdfk_reader_free(r); return JS_EXCEPTION; }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, g_pdf_reader_cid);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) { pdfk_reader_free(r); return JS_EXCEPTION; }
    PdfReaderObj* ro = (PdfReaderObj*)js_mallocz(ctx, sizeof(*ro));
    if (!ro) { pdfk_reader_free(r); JS_FreeValue(ctx, obj); return JS_ThrowOutOfMemory(ctx); }
    ro->r = r;
    JS_SetOpaque(obj, ro);
    return obj;
}

static JSValue pdf_reader_page_count_js(JSContext* ctx, JSValueConst this_val)
{
    PdfReaderObj* r = get_reader(ctx, this_val);
    if (!r) return JS_EXCEPTION;
    return JS_NewUint32(ctx, pdfk_reader_page_count(r->r));
}

static JSValue pdf_reader_page_size_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfReaderObj* r = get_reader(ctx, this_val);
    if (!r) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "pageSize requires pageIndex");
    uint32_t pi = 0u;
    if (JS_ToUint32(ctx, &pi, argv[0]) < 0) return JS_EXCEPTION;
    double w = 0.0, h = 0.0;
    if (pdfk_reader_page_size(r->r, pi, &w, &h) != PDFK_OK)
        return JS_ThrowRangeError(ctx, "pageSize: pageIndex out of range");
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "width", JS_NewFloat64(ctx, w));
    JS_SetPropertyStr(ctx, o, "height", JS_NewFloat64(ctx, h));
    return o;
}

static JSValue pdf_reader_meta_js(JSContext* ctx, JSValueConst this_val)
{
    PdfReaderObj* r = get_reader(ctx, this_val);
    if (!r) return JS_EXCEPTION;
    const pdfk_meta_t* m = pdfk_reader_meta(r->r);
    JSValue o = JS_NewObject(ctx);
    if (m->title) JS_SetPropertyStr(ctx, o, "title", JS_NewString(ctx, m->title));
    if (m->author) JS_SetPropertyStr(ctx, o, "author", JS_NewString(ctx, m->author));
    if (m->subject) JS_SetPropertyStr(ctx, o, "subject", JS_NewString(ctx, m->subject));
    if (m->keywords) JS_SetPropertyStr(ctx, o, "keywords", JS_NewString(ctx, m->keywords));
    if (m->creator) JS_SetPropertyStr(ctx, o, "creator", JS_NewString(ctx, m->creator));
    if (m->producer) JS_SetPropertyStr(ctx, o, "producer", JS_NewString(ctx, m->producer));
    return o;
}

static JSValue pdf_reader_extract_text_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    PdfReaderObj* r = get_reader(ctx, this_val);
    if (!r) return JS_EXCEPTION;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        uint32_t pi = 0u;
        if (JS_ToUint32(ctx, &pi, argv[0]) < 0) return JS_EXCEPTION;
        char* str = NULL; size_t slen = 0u;
        if (pdfk_reader_extract_text(r->r, pi, &str, &slen) != PDFK_OK)
            return JS_ThrowRangeError(ctx, "extractText: pageIndex out of range");
        JSValue s = JS_NewStringLen(ctx, str, slen);
        free(str);
        return s;
    }
    uint32_t np = pdfk_reader_page_count(r->r);
    JSValue arr = JS_NewArray(ctx);
    for (uint32_t i = 0u; i < np; i++) {
        char* str = NULL; size_t slen = 0u;
        if (pdfk_reader_extract_text(r->r, i, &str, &slen) == PDFK_OK && str) {
            JS_SetPropertyUint32(ctx, arr, i, JS_NewStringLen(ctx, str, slen));
            free(str);
        } else {
            JS_SetPropertyUint32(ctx, arr, i, JS_NewString(ctx, ""));
        }
    }
    return arr;
}

static JSValue pdf_reader_bookmarks_js(JSContext* ctx, JSValueConst this_val)
{
    PdfReaderObj* r = get_reader(ctx, this_val);
    if (!r) return JS_EXCEPTION;
    size_t nb = pdfk_reader_bookmark_count(r->r);
    JSValue arr = JS_NewArray(ctx);
    for (size_t i = 0u; i < nb; i++) {
        const pdfk_bookmark_t* bm = pdfk_reader_bookmark(r->r, i);
        JSValue o = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, o, "title", JS_NewString(ctx, bm->title));
        JS_SetPropertyStr(ctx, o, "pageIndex", JS_NewUint32(ctx, bm->page_idx));
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, o);
    }
    return arr;
}

static JSValue pdf_reader_fields_js(JSContext* ctx, JSValueConst this_val)
{
    PdfReaderObj* r = get_reader(ctx, this_val);
    if (!r) return JS_EXCEPTION;
    size_t nf = pdfk_reader_field_count(r->r);
    JSValue arr = JS_NewArray(ctx);
    for (size_t i = 0u; i < nf; i++) {
        const pdfk_field_t* f = pdfk_reader_field(r->r, i);
        JSValue o = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, o, "name", JS_NewString(ctx, f->name));
        JS_SetPropertyStr(ctx, o, "type", JS_NewString(ctx, f->is_checkbox ? "checkbox" : "text"));
        JS_SetPropertyStr(ctx, o, "value", JS_NewString(ctx, f->value ? f->value : ""));
        JS_SetPropertyStr(ctx, o, "checked", JS_NewBool(ctx, f->checked));
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, o);
    }
    return arr;
}

static JSValue pdf_reader_close_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    PdfReaderObj* r = (PdfReaderObj*)JS_GetOpaque2(ctx, this_val, g_pdf_reader_cid);
    if (!r) return JS_EXCEPTION;
    if (!r->closed && r->r) {
        pdfk_reader_free(r->r);
        r->r = NULL;
        r->closed = 1;
    }
    return JS_UNDEFINED;
}

static JSValue pdf_merge_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "mergePDFs requires an array of Uint8Array PDFs");
    JSValue* fvals = NULL;
    uint32_t flen = 0u;
    if (!JS_GetFastArray(ctx, argv[0], &fvals, &flen) || flen == 0u || flen > 4096u)
        return JS_ThrowRangeError(ctx, "mergePDFs: expected dense array of 1..4096 documents");
    size_t nd = (size_t)flen;
    if (nd > SIZE_MAX / sizeof(JSValue))
        return JS_ThrowOutOfMemory(ctx);
    const uint8_t** ptrs = (const uint8_t**)calloc(nd, sizeof(uint8_t*));
    size_t* lens = (size_t*)calloc(nd, sizeof(size_t));
    JSValue* holds = (JSValue*)malloc(nd * sizeof(JSValue));
    if (!ptrs || !lens || !holds) { free(ptrs); free(lens); free(holds); return JS_ThrowOutOfMemory(ctx); }
    for (size_t i = 0u; i < nd; i++) holds[i] = JS_UNDEFINED;
    for (size_t i = 0u; i < nd; i++) {
        if (read_bytes_view(ctx, fvals[i], &ptrs[i], &lens[i], &holds[i]) < 0) {
            for (size_t k = 0u; k < nd; k++) JS_FreeValue(ctx, holds[k]);
            free(ptrs); free(lens); free(holds);
            return JS_EXCEPTION;
        }
    }
    uint8_t* out = NULL; size_t olen = 0u;
    int rc = pdfk_merge(ptrs, lens, nd, &out, &olen);
    for (size_t k = 0u; k < nd; k++) JS_FreeValue(ctx, holds[k]);
    free(ptrs); free(lens); free(holds);
    if (rc != PDFK_OK) return JS_ThrowSyntaxError(ctx, "mergePDFs failed");
    JSValue u8 = make_u8_copy(ctx, out, olen);
    free(out);
    return u8;
}

static JSValue pdf_extract_pages_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2 || !JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "extractPages requires (pdfBytes, pageIndices)");
    const uint8_t* p = NULL; size_t n = 0u; JSValue hold = JS_UNDEFINED;
    if (read_bytes_view(ctx, argv[0], &p, &n, &hold) < 0) return JS_EXCEPTION;
    JSValue* fvals = NULL;
    uint32_t flen = 0u;
    if (!JS_GetFastArray(ctx, argv[1], &fvals, &flen) || flen == 0u || flen > 65536u) {
        JS_FreeValue(ctx, hold);
        return JS_ThrowRangeError(ctx, "extractPages: invalid pageIndices");
    }
    size_t np = (size_t)flen;
    if (np > SIZE_MAX / sizeof(uint32_t)) { JS_FreeValue(ctx, hold); return JS_ThrowOutOfMemory(ctx); }
    uint32_t* idxs = (uint32_t*)malloc(np * sizeof(uint32_t));
    if (!idxs) { JS_FreeValue(ctx, hold); return JS_ThrowOutOfMemory(ctx); }
    for (size_t i = 0u; i < np; i++) {
        if (JS_ToUint32(ctx, &idxs[i], fvals[i]) < 0) { free(idxs); JS_FreeValue(ctx, hold); return JS_EXCEPTION; }
    }
    uint8_t* out = NULL; size_t olen = 0u;
    int rc = pdfk_extract_pages(p, n, idxs, np, &out, &olen);
    free(idxs);
    JS_FreeValue(ctx, hold);
    if (rc != PDFK_OK) return JS_ThrowRangeError(ctx, "extractPages failed");
    JSValue u8 = make_u8_copy(ctx, out, olen);
    free(out);
    return u8;
}

static const JSCFunctionListEntry pdf_doc_proto[] = {
    JS_CFUNC_DEF("addPage", 0, pdf_doc_add_page),
    JS_CFUNC_DEF("embedJPEG", 3, pdf_doc_embed_jpeg),
    JS_CFUNC_DEF("embedRGBA", 3, pdf_doc_embed_rgba),
    JS_CFUNC_DEF("embedFont", 2, pdf_doc_embed_font),
    JS_CFUNC_DEF("addBookmark", 2, pdf_doc_add_bookmark),
    JS_CFUNC_DEF("save", 0, pdf_doc_save),
    JS_CFUNC_DEF("close", 0, pdf_doc_close),
    JS_CGETSET_DEF("pageCount", pdf_doc_page_count, NULL),
};

static const JSCFunctionListEntry pdf_page_proto[] = {
    JS_CFUNC_DEF("drawText", 3, pdf_page_draw_text),
    JS_CFUNC_DEF("drawLine", 4, pdf_page_draw_line),
    JS_CFUNC_DEF("drawRect", 4, pdf_page_draw_rect),
    JS_CFUNC_DEF("drawCircle", 3, pdf_page_draw_circle),
    JS_CFUNC_DEF("drawImage", 5, pdf_page_draw_image),
    JS_CFUNC_DEF("addLink", 5, pdf_page_add_link),
    JS_CFUNC_DEF("addFormField", 6, pdf_page_add_field),
};

static const JSCFunctionListEntry pdf_reader_proto[] = {
    JS_CFUNC_DEF("pageSize", 1, pdf_reader_page_size_js),
    JS_CFUNC_DEF("extractText", 0, pdf_reader_extract_text_js),
    JS_CFUNC_DEF("close", 0, pdf_reader_close_js),
    JS_CGETSET_DEF("pageCount", pdf_reader_page_count_js, NULL),
    JS_CGETSET_DEF("metadata", pdf_reader_meta_js, NULL),
    JS_CGETSET_DEF("bookmarks", pdf_reader_bookmarks_js, NULL),
    JS_CGETSET_DEF("fields", pdf_reader_fields_js, NULL),
};

static int pdf_module_init(JSContext* ctx, JSModuleDef* m)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (!g_pdf_doc_cid) {
        JS_NewClassID(&g_pdf_doc_cid);
        static const JSClassDef cd = { "PDFDocument", .finalizer = pdf_doc_fin };
        JS_NewClass(rt, g_pdf_doc_cid, &cd);
    }
    if (!g_pdf_page_cid) {
        JS_NewClassID(&g_pdf_page_cid);
        static const JSClassDef cd = { "PDFPage", .finalizer = pdf_page_fin, .gc_mark = pdf_page_gc_mark };
        JS_NewClass(rt, g_pdf_page_cid, &cd);
    }
    if (!g_pdf_reader_cid) {
        JS_NewClassID(&g_pdf_reader_cid);
        static const JSClassDef cd = { "PDFReader", .finalizer = pdf_reader_fin };
        JS_NewClass(rt, g_pdf_reader_cid, &cd);
    }

    JSValue dp = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, dp, pdf_doc_proto, countof(pdf_doc_proto));
    JS_SetClassProto(ctx, g_pdf_doc_cid, dp);
    JSValue dctor = JS_NewCFunction2(ctx, pdf_doc_ctor, "PDFDocument", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, dctor, dp);
    JS_SetModuleExport(ctx, m, "PDFDocument", dctor);

    JSValue pp = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, pp, pdf_page_proto, countof(pdf_page_proto));
    JS_SetClassProto(ctx, g_pdf_page_cid, pp);

    JSValue rp = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, rp, pdf_reader_proto, countof(pdf_reader_proto));
    JS_SetClassProto(ctx, g_pdf_reader_cid, rp);
    JSValue rctor = JS_NewCFunction2(ctx, pdf_reader_ctor, "PDFReader", 1, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, rctor, rp);
    JS_SetModuleExport(ctx, m, "PDFReader", rctor);

    JS_SetModuleExport(ctx, m, "mergePDFs", JS_NewCFunction(ctx, pdf_merge_js, "mergePDFs", 1));
    JS_SetModuleExport(ctx, m, "extractPages", JS_NewCFunction(ctx, pdf_extract_pages_js, "extractPages", 2));
    return 0;
}

static JSModuleDef* js_init_module_pdf(JSContext* ctx, const char* name)
{
    JSModuleDef* m = JS_NewCModule(ctx, name, pdf_module_init);
    if (!m) return NULL;
    JS_AddModuleExport(ctx, m, "PDFDocument");
    JS_AddModuleExport(ctx, m, "PDFReader");
    JS_AddModuleExport(ctx, m, "mergePDFs");
    JS_AddModuleExport(ctx, m, "extractPages");
    return m;
}

int js_nat_init_pdf(JSContext* ctx)
{
    return js_init_module_pdf(ctx, "dyna:pdf") ? 0 : -1;
}

#else

int js_nat_init_pdf(JSContext* ctx)
{
    (void)ctx;
    return 0;
}

#endif
