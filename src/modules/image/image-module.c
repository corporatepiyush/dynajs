#include "dyna-nat.h"
#include "dyna-arg.h"
#include "dyna-class.h"
#include "cutils.h"
#include "core/dyn-imgk.h"
#include "image-view.h"
#include "image-kernels.h"
#include "core/dyn-harden.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAGE)

static JSClassID dyna_image_cid = 0;

typedef enum {
    IOP_NONE = 0,
    IOP_RESIZE = 1,
    IOP_EXTRACT = 2,
    IOP_ROTATE_ORTHO = 3,
    IOP_ROTATE_ANY = 4,
    IOP_AUTO_ORIENT = 5,
    IOP_FLIP = 6,
    IOP_FLOP = 7,
    IOP_AFFINE = 8,
    IOP_COLORSPACE = 9,
    IOP_BLUR = 10,
    IOP_SHARPEN = 11,
    IOP_MEDIAN = 12,
    IOP_COMPOSITE = 13
} ImgOpKind;

typedef struct DynaImage DynaImage;

#define IMG_MAX_COMPOSITE_DEPTH 32

typedef struct {
    ImgOpKind kind;
    union {
        imgk_resize_opts_t resize;
        struct { uint32_t left, top, width, height; } extract;
        int deg;
        struct { double angle; uint8_t bg[4]; imgk_filter_t filter; } rot_any;
        struct {
            double m[4];
            double tx, ty;
            uint8_t bg[4];
            imgk_filter_t filter;
            uint32_t out_w, out_h;
        } affine;
        imgk_colorspace_t cs;
        double sigma;
        struct { double sigma, flat, jagged; } sharpen;
        uint32_t radius;
        struct {
            uint8_t* encoded;
            size_t encoded_len;
            imgk_img_t raw;
            DynaImage* pipe;
            int has_raw;
            int32_t left, top;
            imgk_blend_t blend;
            double opacity;
            int tile;
        } comp;
    } u;
} ImgOp;

struct DynaImage {
    uint8_t* src_bytes;
    size_t src_len;
    imgk_img_t raw_src;
    ImgOp* ops;
    size_t nops;
    size_t capops;
    imgk_encode_opts_t out_opts;
    int has_raw_src;
    imgk_format_t out_fmt;
    int keep_meta;
    int force_strip;
};

static void dyna_image_free_data(DynaImage* im);

static void img_op_free(ImgOp* op)
{
    if (!op) return;
    if (op->kind == IOP_COMPOSITE) {
        free(op->u.comp.encoded);
        imgk_img_free(&op->u.comp.raw);
        dyna_image_free_data(op->u.comp.pipe);
        op->u.comp.pipe = NULL;
    }
}

static void dyna_image_free_data(DynaImage* im)
{
    if (!im) return;
    free(im->src_bytes);
    im->src_bytes = NULL;
    im->src_len = 0;
    imgk_img_free(&im->raw_src);
    im->has_raw_src = 0;
    for (size_t i = 0; i < im->nops; i++)
        img_op_free(&im->ops[i]);
    free(im->ops);
    im->ops = NULL;
    im->nops = im->capops = 0;
    free(im);
}

static void dyna_image_dispose(void* p)
{
    dyna_image_free_data((DynaImage*)p);
}

static JSClassDef dyna_image_class = {
    "Image",
    .finalizer = dyn_res_finalizer,
};

static DynaImage* require_image(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = dyn_res_get(ctx, this_val, dyna_image_cid);
    if (!r)
        return NULL;
    dyn_res_hold(ctx, r);
    return (DynaImage*)r->native;
}

static int read_bytes_view(JSContext* ctx, JSValueConst val, const char* who,
                           uint8_t** out_buf, size_t* out_len)
{
    const uint8_t* p;
    const char* owned;
    size_t n = 0;
    uint8_t* cp;
    if (dyn_arg_bytes(ctx, val, DYN_ARG_BYTEVIEW, who, "input", &p, &n, &owned))
        return -1;
    if (n == 0) {
        JS_ThrowRangeError(ctx, "%s: buffer must not be empty", who);
        return -1;
    }
    cp = (uint8_t*)malloc(n);
    if (!cp) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(cp, p, n);
    *out_buf = cp;
    *out_len = n;
    return 0;
}

static int parse_color(JSContext* ctx, JSValueConst v, uint8_t rgba[4])
{
    rgba[0] = 0; rgba[1] = 0; rgba[2] = 0; rgba[3] = 255;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_IsNumber(v)) {
        uint32_t c = 0;
        if (JS_ToUint32(ctx, &c, v) < 0) return -1;
        rgba[0] = (uint8_t)((c >> 24) & 0xFFu);
        rgba[1] = (uint8_t)((c >> 16) & 0xFFu);
        rgba[2] = (uint8_t)((c >> 8) & 0xFFu);
        rgba[3] = (uint8_t)(c & 0xFFu);
        return 0;
    }
    if (JS_IsString(v)) {
        const char* s = JS_ToCString(ctx, v);
        if (!s) return -1;
        const char* p = (*s == '#') ? (s + 1) : s;
        size_t len = strlen(p);
        uint32_t hex = 0;
        if (len != 6 && len != 8) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "dyna:image: color hex must be RRGGBB or RRGGBBAA");
            return -1;
        }
        for (size_t i = 0; i < len; i++) {
            int ch = tolower((unsigned char)p[i]);
            int d = (ch >= '0' && ch <= '9') ? (ch - '0') : ((ch >= 'a' && ch <= 'f') ? (ch - 'a' + 10) : -1);
            if (d < 0) {
                JS_FreeCString(ctx, s);
                JS_ThrowTypeError(ctx, "dyna:image: invalid hex color");
                return -1;
            }
            hex = (hex << 4) | (uint32_t)d;
        }
        JS_FreeCString(ctx, s);
        if (len == 6) {
            rgba[0] = (uint8_t)((hex >> 16) & 0xFFu);
            rgba[1] = (uint8_t)((hex >> 8) & 0xFFu);
            rgba[2] = (uint8_t)(hex & 0xFFu);
            rgba[3] = 255;
        } else {
            rgba[0] = (uint8_t)((hex >> 24) & 0xFFu);
            rgba[1] = (uint8_t)((hex >> 16) & 0xFFu);
            rgba[2] = (uint8_t)((hex >> 8) & 0xFFu);
            rgba[3] = (uint8_t)(hex & 0xFFu);
        }
        return 0;
    }
    if (JS_IsArray(ctx, v)) {
        JSValue lval = JS_GetPropertyStr(ctx, v, "length");
        uint32_t n = 0;
        if (JS_ToUint32(ctx, &n, lval) < 0) { JS_FreeValue(ctx, lval); return -1; }
        JS_FreeValue(ctx, lval);
        if (n != 3 && n != 4) {
            JS_ThrowTypeError(ctx, "dyna:image: background array must have 3 or 4 elements");
            return -1;
        }
        for (uint32_t i = 0; i < n; i++) {
            JSValue el = JS_GetPropertyUint32(ctx, v, i);
            int32_t x = 0;
            if (JS_ToInt32(ctx, &x, el) < 0) { JS_FreeValue(ctx, el); return -1; }
            JS_FreeValue(ctx, el);
            if (x < 0) x = 0;
            if (x > 255) x = 255;
            rgba[i] = (uint8_t)x;
        }
        return 0;
    }
    JS_ThrowTypeError(ctx, "dyna:image: background must be hex string, uint32, or [r,g,b,a?]");
    return -1;
}

static int parse_kernel(JSContext* ctx, JSValueConst v, imgk_filter_t* out)
{
    if (JS_IsUndefined(v)) return 0;
    const char* s = JS_ToCString(ctx, v);
    if (!s) return -1;
    int ok = 1;
    if (strcmp(s, "lanczos3") == 0) *out = IMGK_FILTER_LANCZOS3;
    else if (strcmp(s, "lanczos2") == 0) *out = IMGK_FILTER_LANCZOS2;
    else if (strcmp(s, "bicubic") == 0) *out = IMGK_FILTER_BICUBIC;
    else if (strcmp(s, "mitchell") == 0) *out = IMGK_FILTER_MITCHELL;
    else if (strcmp(s, "bilinear") == 0) *out = IMGK_FILTER_BILINEAR;
    else if (strcmp(s, "nearest") == 0) *out = IMGK_FILTER_NEAREST;
    else ok = 0;
    JS_FreeCString(ctx, s);
    if (!ok) {
        JS_ThrowTypeError(ctx, "dyna:image: invalid kernel (expected lanczos3|lanczos2|bicubic|mitchell|bilinear|nearest)");
        return -1;
    }
    return 0;
}

static int parse_fit(JSContext* ctx, JSValueConst v, imgk_fit_t* out)
{
    if (JS_IsUndefined(v)) return 0;
    const char* s = JS_ToCString(ctx, v);
    if (!s) return -1;
    int ok = 1;
    if (strcmp(s, "cover") == 0) *out = IMGK_FIT_COVER;
    else if (strcmp(s, "contain") == 0) *out = IMGK_FIT_CONTAIN;
    else if (strcmp(s, "fill") == 0) *out = IMGK_FIT_FILL;
    else if (strcmp(s, "inside") == 0) *out = IMGK_FIT_INSIDE;
    else if (strcmp(s, "outside") == 0) *out = IMGK_FIT_OUTSIDE;
    else ok = 0;
    JS_FreeCString(ctx, s);
    if (!ok) {
        JS_ThrowTypeError(ctx, "dyna:image: invalid fit (expected cover|contain|fill|inside|outside)");
        return -1;
    }
    return 0;
}

static int parse_blend(JSContext* ctx, JSValueConst v, imgk_blend_t* out)
{
    if (JS_IsUndefined(v)) return 0;
    const char* s = JS_ToCString(ctx, v);
    if (!s) return -1;
    int ok = 1;
    if (strcmp(s, "over") == 0) *out = IMGK_BLEND_OVER;
    else if (strcmp(s, "in") == 0) *out = IMGK_BLEND_IN;
    else if (strcmp(s, "out") == 0) *out = IMGK_BLEND_OUT;
    else if (strcmp(s, "atop") == 0) *out = IMGK_BLEND_ATOP;
    else if (strcmp(s, "xor") == 0) *out = IMGK_BLEND_XOR;
    else if (strcmp(s, "dest-over") == 0) *out = IMGK_BLEND_DEST_OVER;
    else if (strcmp(s, "multiply") == 0) *out = IMGK_BLEND_MULTIPLY;
    else if (strcmp(s, "screen") == 0) *out = IMGK_BLEND_SCREEN;
    else if (strcmp(s, "add") == 0) *out = IMGK_BLEND_ADD;
    else ok = 0;
    JS_FreeCString(ctx, s);
    if (!ok) {
        JS_ThrowTypeError(ctx, "dyna:image: invalid blend mode");
        return -1;
    }
    return 0;
}

static int parse_colorspace_js(JSContext* ctx, JSValueConst v, imgk_colorspace_t* out)
{
    if (JS_IsUndefined(v)) return 0;
    const char* s = JS_ToCString(ctx, v);
    if (!s) return -1;
    int ok = 1;
    if (strcmp(s, "srgb") == 0 || strcmp(s, "rgb") == 0) *out = IMGK_CS_SRGB;
    else if (strcmp(s, "linear-rgb") == 0 || strcmp(s, "linear") == 0) *out = IMGK_CS_LINEAR_RGB;
    else if (strcmp(s, "grayscale") == 0 || strcmp(s, "gray") == 0) *out = IMGK_CS_GRAYSCALE;
    else if (strcmp(s, "cmyk") == 0) *out = IMGK_CS_CMYK;
    else if (strcmp(s, "lab") == 0 || strcmp(s, "cielab") == 0) *out = IMGK_CS_CIELAB;
    else if (strcmp(s, "hsl") == 0) *out = IMGK_CS_HSL;
    else ok = 0;
    JS_FreeCString(ctx, s);
    if (!ok) {
        JS_ThrowTypeError(ctx, "dyna:image: invalid colorspace");
        return -1;
    }
    return 0;
}

static int parse_raw_desc(JSContext* ctx, JSValueConst desc, size_t data_len,
                          uint32_t* w_out, uint32_t* h_out, uint32_t* ch_out, imgk_colorspace_t* cs_out)
{
    static const char* const raw_keys[] = { "width", "height", "channels", "colorspace" };
    if (!JS_IsObject(desc)) {
        JS_ThrowTypeError(ctx, "dyna:image: raw options must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, desc, raw_keys, 4) < 0)
        return -1;
    JSValue vw = JS_GetPropertyStr(ctx, desc, "width");
    JSValue vh = JS_GetPropertyStr(ctx, desc, "height");
    JSValue vc = JS_GetPropertyStr(ctx, desc, "channels");
    JSValue vs = JS_GetPropertyStr(ctx, desc, "colorspace");
    int64_t w = 0, h = 0, c = 0;
    imgk_colorspace_t cs = IMGK_CS_SRGB;
    int rc = 0;
    if (JS_IsException(vw) || JS_IsException(vh) || JS_IsException(vc) || JS_IsException(vs))
        rc = -1;
    if (rc == 0 && (JS_ToInt64(ctx, &w, vw) < 0 || JS_ToInt64(ctx, &h, vh) < 0 || JS_ToInt64(ctx, &c, vc) < 0))
        rc = -1;
    if (rc == 0 && parse_colorspace_js(ctx, vs, &cs) < 0)
        rc = -1;
    JS_FreeValue(ctx, vw);
    JS_FreeValue(ctx, vh);
    JS_FreeValue(ctx, vc);
    JS_FreeValue(ctx, vs);
    if (rc < 0) return -1;
    if (w < 1 || w > (int64_t)IMGK_MAX_DIM || h < 1 || h > (int64_t)IMGK_MAX_DIM || c < 1 || c > 4) {
        JS_ThrowRangeError(ctx, "dyna:image: raw width/height/channels out of range");
        return -1;
    }
    if ((uint64_t)w * (uint64_t)h > IMGK_MAX_PIXELS) {
        JS_ThrowRangeError(ctx, "dyna:image: pixel limit exceeded");
        return -1;
    }
    if ((uint64_t)w * (uint64_t)h * (uint64_t)c > data_len) {
        JS_ThrowRangeError(ctx, "dyna:image: raw pixel buffer smaller than width*height*channels");
        return -1;
    }
    *w_out = (uint32_t)w;
    *h_out = (uint32_t)h;
    *ch_out = (uint32_t)c;
    *cs_out = cs;
    return 0;
}

static int push_op(DynaImage* im, const ImgOp* op)
{
    if (im->nops == im->capops) {
        if (im->capops > SIZE_MAX / 2u) return IMGK_ERR_NOMEM;
        size_t ncap = im->capops ? im->capops * 2u : 8u;
        if (ncap > SIZE_MAX / sizeof(ImgOp)) return IMGK_ERR_NOMEM;
        ImgOp* p = (ImgOp*)realloc(im->ops, ncap * sizeof(ImgOp));
        if (!p) return IMGK_ERR_NOMEM;
        im->ops = p;
        im->capops = ncap;
    }
    im->ops[im->nops++] = *op;
    return IMGK_OK;
}

static uint8_t* dup_img_pixels(const imgk_img_t* im)
{
    if (!im || !im->data || im->width > IMGK_MAX_DIM || im->height > IMGK_MAX_DIM || im->channels > 4u)
        return NULL;
    size_t npix = (size_t)im->width * (size_t)im->height;
    if (npix > IMGK_MAX_PIXELS)
        return NULL;
    uint8_t* p = (uint8_t*)calloc(npix, im->channels);
    if (p)
        memcpy(p, im->data, npix * im->channels);
    return p;
}

#define IMG_MAX_CLONE_NODES 256u

static DynaImage* clone_dyna_image_depth(const DynaImage* src, int depth, size_t* budget, int* limit_hit)
{
    if (depth > IMG_MAX_COMPOSITE_DEPTH || *budget == 0u) {
        if (limit_hit)
            *limit_hit = 1;
        return NULL;
    }
    (*budget)--;
    DynaImage* dst = (DynaImage*)calloc(1, sizeof(DynaImage));
    if (!dst) return NULL;
    dst->out_fmt = src->out_fmt;
    dst->out_opts = src->out_opts;
    dst->keep_meta = src->keep_meta;
    dst->force_strip = src->force_strip;
    if (src->has_raw_src && src->raw_src.data) {
        dst->raw_src = src->raw_src;
        dst->raw_src.data = dup_img_pixels(&src->raw_src);
        if (!dst->raw_src.data) { dyna_image_free_data(dst); return NULL; }
        dst->has_raw_src = 1;
    } else if (src->src_bytes && src->src_len > 0) {
        dst->src_bytes = (uint8_t*)malloc(src->src_len);
        if (!dst->src_bytes) { dyna_image_free_data(dst); return NULL; }
        memcpy(dst->src_bytes, src->src_bytes, src->src_len);
        dst->src_len = src->src_len;
    }
    if (src->nops > 0) {
        dst->ops = (ImgOp*)calloc(src->nops, sizeof(ImgOp));
        if (!dst->ops) { dyna_image_free_data(dst); return NULL; }
        dst->capops = src->nops;
        for (size_t i = 0; i < src->nops; i++) {
            dst->ops[i] = src->ops[i];
            if (src->ops[i].kind == IOP_COMPOSITE) {
                dst->ops[i].u.comp.encoded = NULL;
                dst->ops[i].u.comp.raw.data = NULL;
                dst->ops[i].u.comp.pipe = NULL;
                if (src->ops[i].u.comp.pipe) {
                    dst->ops[i].u.comp.pipe = clone_dyna_image_depth(src->ops[i].u.comp.pipe, depth + 1, budget, limit_hit);
                    if (!dst->ops[i].u.comp.pipe) { dyna_image_free_data(dst); return NULL; }
                } else if (src->ops[i].u.comp.has_raw && src->ops[i].u.comp.raw.data) {
                    dst->ops[i].u.comp.raw.data = dup_img_pixels(&src->ops[i].u.comp.raw);
                    if (!dst->ops[i].u.comp.raw.data) { dyna_image_free_data(dst); return NULL; }
                } else if (src->ops[i].u.comp.encoded && src->ops[i].u.comp.encoded_len > 0) {
                    dst->ops[i].u.comp.encoded = (uint8_t*)malloc(src->ops[i].u.comp.encoded_len);
                    if (!dst->ops[i].u.comp.encoded) { dyna_image_free_data(dst); return NULL; }
                    memcpy(dst->ops[i].u.comp.encoded, src->ops[i].u.comp.encoded, src->ops[i].u.comp.encoded_len);
                }
            }
            dst->nops++;
        }
    }
    return dst;
}

static DynaImage* clone_dyna_image(const DynaImage* src, int* limit_hit)
{
    size_t budget = IMG_MAX_CLONE_NODES;
    if (limit_hit)
        *limit_hit = 0;
    return clone_dyna_image_depth(src, 0, &budget, limit_hit);
}

static int img_execute_pipeline_depth(const DynaImage* im, imgk_img_t* out_img, imgk_meta_t* out_meta, int depth)
{
    if (depth > IMG_MAX_COMPOSITE_DEPTH)
        return IMGK_ERR_LIMIT;
    imgk_img_t cur = { 0 };
    imgk_meta_t meta = { 0 };
    int rc = IMGK_OK;
    if (im->has_raw_src && im->raw_src.data) {
        cur.data = dup_img_pixels(&im->raw_src);
        if (!cur.data) return IMGK_ERR_NOMEM;
        cur.width = im->raw_src.width;
        cur.height = im->raw_src.height;
        cur.channels = im->raw_src.channels;
        cur.colorspace = im->raw_src.colorspace;
        meta.format = IMGK_FMT_RAW;
        meta.width = cur.width;
        meta.height = cur.height;
        meta.channels = cur.channels;
        meta.depth = 8;
        meta.pages = 1;
        meta.orientation = 1;
        meta.has_alpha = (cur.channels == 4 || cur.channels == 2);
        meta.colorspace = cur.colorspace;
    } else if (im->src_bytes && im->src_len > 0) {
        rc = imgk_decode(im->src_bytes, im->src_len, &cur, &meta);
        if (rc != IMGK_OK) {
            imgk_img_free(&cur);
            imgk_meta_free(&meta);
            return rc;
        }
    } else {
        return IMGK_ERR_INVAL;
    }

    for (size_t i = 0; i < im->nops && rc == IMGK_OK; i++) {
        const ImgOp* op = &im->ops[i];
        imgk_img_t next = { 0 };
        switch (op->kind) {
        case IOP_NONE:
            rc = IMGK_ERR_INVAL;
            break;
        case IOP_RESIZE:
            rc = imgk_resize(&cur, &op->u.resize, &next);
            break;
        case IOP_EXTRACT:
            rc = imgk_crop(&cur, op->u.extract.left, op->u.extract.top,
                           op->u.extract.width, op->u.extract.height, &next);
            break;
        case IOP_ROTATE_ORTHO:
            rc = imgk_rotate_ortho(&cur, op->u.deg, &next);
            break;
        case IOP_ROTATE_ANY: {
            double rad = op->u.rot_any.angle * (3.14159265358979323846 / 180.0);
            double c = cos(rad), s = sin(rad);
            double m[4] = { c, -s, s, c };
            rc = imgk_affine(&cur, m, 0.0, 0.0, op->u.rot_any.bg, op->u.rot_any.filter, 0, 0, &next);
            break;
        }
        case IOP_AUTO_ORIENT:
            rc = imgk_auto_orient(&cur, meta.orientation, &next);
            meta.orientation = 1;
            break;
        case IOP_FLIP:
            rc = imgk_flip(&cur, 1, 0, &next);
            break;
        case IOP_FLOP:
            rc = imgk_flip(&cur, 0, 1, &next);
            break;
        case IOP_AFFINE:
            rc = imgk_affine(&cur, op->u.affine.m, op->u.affine.tx, op->u.affine.ty,
                             op->u.affine.bg, op->u.affine.filter,
                             op->u.affine.out_w, op->u.affine.out_h, &next);
            break;
        case IOP_COLORSPACE:
            rc = imgk_convert_colorspace(&cur, op->u.cs, &next);
            break;
        case IOP_BLUR:
            rc = imgk_blur(&cur, op->u.sigma, &next);
            break;
        case IOP_SHARPEN:
            rc = imgk_sharpen(&cur, op->u.sharpen.sigma, op->u.sharpen.flat, op->u.sharpen.jagged, &next);
            break;
        case IOP_MEDIAN:
            rc = imgk_median(&cur, op->u.radius, &next);
            break;
        case IOP_COMPOSITE: {
            imgk_img_t ov = { 0 };
            int owned_ov = 0;
            if (op->u.comp.pipe) {
                rc = img_execute_pipeline_depth(op->u.comp.pipe, &ov, NULL, depth + 1);
                owned_ov = 1;
            } else if (op->u.comp.has_raw) {
                ov = op->u.comp.raw;
            } else if (op->u.comp.encoded) {
                rc = imgk_decode(op->u.comp.encoded, op->u.comp.encoded_len, &ov, NULL);
                owned_ov = 1;
            } else {
                rc = IMGK_ERR_INVAL;
            }
            if (rc == IMGK_OK) {
                rc = imgk_composite(&cur, &ov, op->u.comp.left, op->u.comp.top,
                                    op->u.comp.blend, op->u.comp.opacity, op->u.comp.tile, &next);
            }
            if (owned_ov)
                imgk_img_free(&ov);
            break;
        }
        }
        if (rc == IMGK_OK) {
            imgk_img_free(&cur);
            cur = next;
        } else {
            imgk_img_free(&next);
        }
    }
    if (rc != IMGK_OK) {
        imgk_img_free(&cur);
        imgk_meta_free(&meta);
        return rc;
    }
    meta.width = cur.width;
    meta.height = cur.height;
    meta.channels = cur.channels;
    meta.has_alpha = (cur.channels == 4 || cur.channels == 2);
    meta.colorspace = cur.colorspace;
    if (im->force_strip) {
        free(meta.exif); meta.exif = NULL; meta.exif_len = 0;
        free(meta.icc); meta.icc = NULL; meta.icc_len = 0;
    }
    *out_img = cur;
    if (out_meta) *out_meta = meta;
    else imgk_meta_free(&meta);
    return IMGK_OK;
}

static int img_execute_pipeline(const DynaImage* im, imgk_img_t* out_img, imgk_meta_t* out_meta)
{
    return img_execute_pipeline_depth(im, out_img, out_meta, 0);
}

static JSValue throw_imgk_err(JSContext* ctx, int rc, const char* op)
{
    switch (rc) {
    case IMGK_ERR_NOMEM:       return JS_ThrowOutOfMemory(ctx);
    case IMGK_ERR_LIMIT:       return JS_ThrowRangeError(ctx, "dyna:image: %s: image dimension or pixel limit exceeded", op);
    case IMGK_ERR_INVAL:       return JS_ThrowRangeError(ctx, "dyna:image: %s: invalid dimensions or arguments", op);
    case IMGK_ERR_UNSUPPORTED: return JS_ThrowTypeError(ctx, "dyna:image: %s: unsupported image codec or feature", op);
    default:                   return JS_ThrowTypeError(ctx, "dyna:image: %s: corrupt or unrecognized image format", op);
    }
}

static JSValue u8_take(JSContext* ctx, uint8_t* p, size_t n)
{
    JSValue ab = dyn_nat_ab_take(ctx, p, n);
    if (JS_IsException(ab))
        return ab;
    JSValueConst args[3] = { ab, JS_UNDEFINED, JS_UNDEFINED };
    JSValue u8 = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return u8;
}

static JSValue meta_to_js(JSContext* ctx, const imgk_meta_t* m)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) return o;
    JS_DefinePropertyValueStr(ctx, o, "format", JS_NewString(ctx, imgk_format_name(m->format)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "width", JS_NewInt32(ctx, (int32_t)m->width), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "height", JS_NewInt32(ctx, (int32_t)m->height), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "channels", JS_NewInt32(ctx, (int32_t)m->channels), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "depth", JS_NewInt32(ctx, (int32_t)m->depth), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "pages", JS_NewInt32(ctx, (int32_t)(m->pages ? m->pages : 1u)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "orientation", JS_NewInt32(ctx, (int32_t)(m->orientation ? m->orientation : 1u)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "density", JS_NewFloat64(ctx, m->density), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "hasAlpha", JS_NewBool(ctx, m->has_alpha), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "isLossless", JS_NewBool(ctx, m->is_lossless), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "space", JS_NewString(ctx, imgk_colorspace_name(m->colorspace)), JS_PROP_C_W_E);
    if (m->exif && m->exif_len > 0) {
        uint8_t* cp = (uint8_t*)malloc(m->exif_len);
        if (cp) {
            memcpy(cp, m->exif, m->exif_len);
            JS_DefinePropertyValueStr(ctx, o, "exif", u8_take(ctx, cp, m->exif_len), JS_PROP_C_W_E);
        }
    }
    if (m->icc && m->icc_len > 0) {
        uint8_t* cp = (uint8_t*)malloc(m->icc_len);
        if (cp) {
            memcpy(cp, m->icc, m->icc_len);
            JS_DefinePropertyValueStr(ctx, o, "icc", u8_take(ctx, cp, m->icc_len), JS_PROP_C_W_E);
        }
    }
    if (m->make[0]) JS_DefinePropertyValueStr(ctx, o, "make", JS_NewString(ctx, m->make), JS_PROP_C_W_E);
    if (m->model[0]) JS_DefinePropertyValueStr(ctx, o, "model", JS_NewString(ctx, m->model), JS_PROP_C_W_E);
    if (m->software[0]) JS_DefinePropertyValueStr(ctx, o, "software", JS_NewString(ctx, m->software), JS_PROP_C_W_E);
    if (m->datetime[0]) JS_DefinePropertyValueStr(ctx, o, "datetime", JS_NewString(ctx, m->datetime), JS_PROP_C_W_E);
    return o;
}

static JSValue reject_pending_err(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    JSValue funcs[2];
    JSValue e = JS_GetException(ctx);
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, e);
        return promise;
    }
    JSValue r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&e);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, e);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

static JSValue wrap_image_ptr(JSContext* ctx, JSValueConst new_target, DynaImage* im)
{
    return dyn_res_wrap(ctx, new_target, dyna_image_cid, im, dyna_image_dispose);
}

static int parse_open_args(JSContext* ctx, int argc, JSValueConst* argv, DynaImage** out_im)
{
    static const char* const open_keys[] = { "raw" };
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "dyna:image: expected input Uint8Array");
        return -1;
    }
    uint8_t* bytes = NULL;
    size_t blen = 0;
    if (read_bytes_view(ctx, argv[0], "dyna:image", &bytes, &blen) < 0)
        return -1;
    DynaImage* im = (DynaImage*)calloc(1, sizeof(DynaImage));
    if (!im) {
        free(bytes);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    im->out_fmt = IMGK_FMT_PNG;
    im->out_opts.quality = 80;
    im->out_opts.compression_level = 6;

    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1])) {
            free(bytes);
            dyna_image_free_data(im);
            JS_ThrowTypeError(ctx, "dyna:image: options must be an object");
            return -1;
        }
        if (dyn_opts_strict(ctx, argv[1], open_keys, 1) < 0) {
            free(bytes);
            dyna_image_free_data(im);
            return -1;
        }
        JSValue rval = JS_GetPropertyStr(ctx, argv[1], "raw");
        if (JS_IsException(rval)) {
            free(bytes);
            dyna_image_free_data(im);
            return -1;
        }
        if (!JS_IsUndefined(rval)) {
            uint32_t w = 0, h = 0, c = 0;
            imgk_colorspace_t cs = IMGK_CS_SRGB;
            int rc = parse_raw_desc(ctx, rval, blen, &w, &h, &c, &cs);
            JS_FreeValue(ctx, rval);
            if (rc < 0) {
                free(bytes);
                dyna_image_free_data(im);
                return -1;
            }
            im->raw_src.data = bytes;
            im->raw_src.width = w;
            im->raw_src.height = h;
            im->raw_src.channels = c;
            im->raw_src.colorspace = cs;
            im->has_raw_src = 1;
            *out_im = im;
            return 0;
        }
        JS_FreeValue(ctx, rval);
    }
    im->src_bytes = bytes;
    im->src_len = blen;
    *out_im = im;
    return 0;
}

static JSValue image_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "Image must be constructed with new");
    DynaImage* im = NULL;
    if (parse_open_args(ctx, argc, argv, &im) < 0)
        return JS_EXCEPTION;
    return wrap_image_ptr(ctx, new_target, im);
}

static JSValue img_open_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    DynaImage* im = NULL;
    if (parse_open_args(ctx, argc, argv, &im) < 0)
        return JS_EXCEPTION;
    return wrap_image_ptr(ctx, JS_UNDEFINED, im);
}

static JSValue img_from_raw_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:image.fromRaw(data, opts): expected 2 arguments");
    uint8_t* bytes = NULL;
    size_t blen = 0;
    if (read_bytes_view(ctx, argv[0], "dyna:image.fromRaw", &bytes, &blen) < 0)
        return JS_EXCEPTION;
    uint32_t w = 0, h = 0, c = 0;
    imgk_colorspace_t cs = IMGK_CS_SRGB;
    if (parse_raw_desc(ctx, argv[1], blen, &w, &h, &c, &cs) < 0) {
        free(bytes);
        return JS_EXCEPTION;
    }
    DynaImage* im = (DynaImage*)calloc(1, sizeof(DynaImage));
    if (!im) { free(bytes); return JS_ThrowOutOfMemory(ctx); }
    im->out_fmt = IMGK_FMT_PNG;
    im->out_opts.quality = 80;
    im->out_opts.compression_level = 6;
    im->raw_src.data = bytes;
    im->raw_src.width = w;
    im->raw_src.height = h;
    im->raw_src.channels = c;
    im->raw_src.colorspace = cs;
    im->has_raw_src = 1;
    return wrap_image_ptr(ctx, JS_UNDEFINED, im);
}

static JSValue img_clone_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    int limit_hit = 0;
    DynaImage* cp = clone_dyna_image(im, &limit_hit);
    if (!cp)
        return limit_hit ? JS_ThrowRangeError(ctx, "dyna:image.clone: composite pipeline limit exceeded") : JS_ThrowOutOfMemory(ctx);
    return wrap_image_ptr(ctx, JS_UNDEFINED, cp);
}

static JSValue img_resize_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const resize_keys[] = { "width", "height", "fit", "kernel", "background", "position", "linearLight" };
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    ImgOp op = { 0 };
    op.kind = IOP_RESIZE;
    op.u.resize.fit = IMGK_FIT_COVER;
    op.u.resize.filter = IMGK_FILTER_LANCZOS3;
    op.u.resize.bg[0] = 0; op.u.resize.bg[1] = 0; op.u.resize.bg[2] = 0; op.u.resize.bg[3] = 255;
    op.u.resize.pos_x = 0.5;
    op.u.resize.pos_y = 0.5;

    JSValueConst opts_val = JS_UNDEFINED;
    if (argc >= 1 && JS_IsNumber(argv[0])) {
        int64_t w = 0;
        if (JS_ToInt64(ctx, &w, argv[0]) < 0) return JS_EXCEPTION;
        if (w < 1 || w > (int64_t)IMGK_MAX_DIM)
            return JS_ThrowRangeError(ctx, "dyna:image.resize: invalid width");
        op.u.resize.width = (uint32_t)w;
        if (argc >= 2 && JS_IsNumber(argv[1])) {
            int64_t h = 0;
            if (JS_ToInt64(ctx, &h, argv[1]) < 0) return JS_EXCEPTION;
            if (h < 1 || h > (int64_t)IMGK_MAX_DIM)
                return JS_ThrowRangeError(ctx, "dyna:image.resize: invalid height");
            op.u.resize.height = (uint32_t)h;
            if (argc >= 3) opts_val = argv[2];
        } else if (argc >= 2 && JS_IsObject(argv[1])) {
            opts_val = argv[1];
        }
    } else if (argc >= 1 && JS_IsObject(argv[0])) {
        opts_val = argv[0];
    } else {
        return JS_ThrowTypeError(ctx, "dyna:image.resize: expected width or options object");
    }

    if (!JS_IsUndefined(opts_val)) {
        if (!JS_IsObject(opts_val))
            return JS_ThrowTypeError(ctx, "dyna:image.resize: options must be an object");
        if (dyn_opts_strict(ctx, opts_val, resize_keys, 7) < 0)
            return JS_EXCEPTION;
        JSValue vw = JS_GetPropertyStr(ctx, opts_val, "width");
        if (!JS_IsUndefined(vw)) {
            int64_t w = 0;
            if (JS_ToInt64(ctx, &w, vw) < 0) { JS_FreeValue(ctx, vw); return JS_EXCEPTION; }
            if (w < 1 || w > (int64_t)IMGK_MAX_DIM) { JS_FreeValue(ctx, vw); return JS_ThrowRangeError(ctx, "dyna:image.resize: invalid width"); }
            op.u.resize.width = (uint32_t)w;
        }
        JS_FreeValue(ctx, vw);
        JSValue vh = JS_GetPropertyStr(ctx, opts_val, "height");
        if (!JS_IsUndefined(vh)) {
            int64_t h = 0;
            if (JS_ToInt64(ctx, &h, vh) < 0) { JS_FreeValue(ctx, vh); return JS_EXCEPTION; }
            if (h < 1 || h > (int64_t)IMGK_MAX_DIM) { JS_FreeValue(ctx, vh); return JS_ThrowRangeError(ctx, "dyna:image.resize: invalid height"); }
            op.u.resize.height = (uint32_t)h;
        }
        JS_FreeValue(ctx, vh);
        JSValue vf = JS_GetPropertyStr(ctx, opts_val, "fit");
        if (JS_IsException(vf)) return JS_EXCEPTION;
        int rc = parse_fit(ctx, vf, &op.u.resize.fit);
        JS_FreeValue(ctx, vf);
        if (rc < 0) return JS_EXCEPTION;
        JSValue vk = JS_GetPropertyStr(ctx, opts_val, "kernel");
        if (JS_IsException(vk)) return JS_EXCEPTION;
        rc = parse_kernel(ctx, vk, &op.u.resize.filter);
        JS_FreeValue(ctx, vk);
        if (rc < 0) return JS_EXCEPTION;
        JSValue vbg = JS_GetPropertyStr(ctx, opts_val, "background");
        if (JS_IsException(vbg)) return JS_EXCEPTION;
        rc = parse_color(ctx, vbg, op.u.resize.bg);
        JS_FreeValue(ctx, vbg);
        if (rc < 0) return JS_EXCEPTION;
        JSValue vpos = JS_GetPropertyStr(ctx, opts_val, "position");
        if (JS_IsException(vpos)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vpos)) {
            const char* p = JS_ToCString(ctx, vpos);
            JS_FreeValue(ctx, vpos);
            if (!p) return JS_EXCEPTION;
            if (strcmp(p, "top") == 0) op.u.resize.pos_y = 0.0;
            else if (strcmp(p, "bottom") == 0) op.u.resize.pos_y = 1.0;
            else if (strcmp(p, "left") == 0) op.u.resize.pos_x = 0.0;
            else if (strcmp(p, "right") == 0) op.u.resize.pos_x = 1.0;
            else if (strcmp(p, "center") != 0) {
                JS_FreeCString(ctx, p);
                return JS_ThrowTypeError(ctx, "dyna:image.resize: invalid position");
            }
            JS_FreeCString(ctx, p);
        } else {
            JS_FreeValue(ctx, vpos);
        }
        JSValue vll = JS_GetPropertyStr(ctx, opts_val, "linearLight");
        if (JS_IsException(vll)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vll)) {
            int b = JS_ToBool(ctx, vll);
            if (b < 0) { JS_FreeValue(ctx, vll); return JS_EXCEPTION; }
            op.u.resize.linear_light = b;
        }
        JS_FreeValue(ctx, vll);
    }
    if (op.u.resize.width == 0 && op.u.resize.height == 0)
        return JS_ThrowRangeError(ctx, "dyna:image.resize: width or height must be provided");
    if (push_op(im, &op) != IMGK_OK)
        return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_extract_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const ex_keys[] = { "left", "top", "width", "height" };
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:image.extract: expected region object");
    if (dyn_opts_strict(ctx, argv[0], ex_keys, 4) < 0)
        return JS_EXCEPTION;
    JSValue vl = JS_GetPropertyStr(ctx, argv[0], "left");
    JSValue vt = JS_GetPropertyStr(ctx, argv[0], "top");
    JSValue vw = JS_GetPropertyStr(ctx, argv[0], "width");
    JSValue vh = JS_GetPropertyStr(ctx, argv[0], "height");
    int64_t l = 0, t = 0, w = 0, h = 0;
    int bad = (JS_ToInt64(ctx, &l, vl) < 0 || JS_ToInt64(ctx, &t, vt) < 0
               || JS_ToInt64(ctx, &w, vw) < 0 || JS_ToInt64(ctx, &h, vh) < 0);
    JS_FreeValue(ctx, vl); JS_FreeValue(ctx, vt); JS_FreeValue(ctx, vw); JS_FreeValue(ctx, vh);
    if (bad) return JS_EXCEPTION;
    if (l < 0 || t < 0 || w < 1 || h < 1 || w > (int64_t)IMGK_MAX_DIM || h > (int64_t)IMGK_MAX_DIM)
        return JS_ThrowRangeError(ctx, "dyna:image.extract: invalid crop region");
    ImgOp op = { 0 };
    op.kind = IOP_EXTRACT;
    op.u.extract.left = (uint32_t)l;
    op.u.extract.top = (uint32_t)t;
    op.u.extract.width = (uint32_t)w;
    op.u.extract.height = (uint32_t)h;
    if (push_op(im, &op) != IMGK_OK) return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_rotate_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const rot_keys[] = { "background", "kernel" };
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    double angle = 0.0;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToFloat64(ctx, &angle, argv[0]) < 0) return JS_EXCEPTION;
        if (!isfinite(angle)) return JS_ThrowRangeError(ctx, "dyna:image.rotate: angle must be finite");
    }
    uint8_t bg[4] = { 0, 0, 0, 255 };
    imgk_filter_t filt = IMGK_FILTER_BILINEAR;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1])) return JS_ThrowTypeError(ctx, "dyna:image.rotate: options must be an object");
        if (dyn_opts_strict(ctx, argv[1], rot_keys, 2) < 0) return JS_EXCEPTION;
        JSValue vbg = JS_GetPropertyStr(ctx, argv[1], "background");
        if (JS_IsException(vbg)) return JS_EXCEPTION;
        int rc = parse_color(ctx, vbg, bg);
        JS_FreeValue(ctx, vbg);
        if (rc < 0) return JS_EXCEPTION;
        JSValue vk = JS_GetPropertyStr(ctx, argv[1], "kernel");
        if (JS_IsException(vk)) return JS_EXCEPTION;
        rc = parse_kernel(ctx, vk, &filt);
        JS_FreeValue(ctx, vk);
        if (rc < 0) return JS_EXCEPTION;
    }
    ImgOp op = { 0 };
    double rem = fmod(angle, 90.0);
    if (fabs(rem) < 1e-6 || fabs(fabs(rem) - 90.0) < 1e-6) {
        op.kind = IOP_ROTATE_ORTHO;
        op.u.deg = (int)llround(angle);
    } else {
        op.kind = IOP_ROTATE_ANY;
        op.u.rot_any.angle = angle;
        memcpy(op.u.rot_any.bg, bg, 4);
        op.u.rot_any.filter = filt;
    }
    if (push_op(im, &op) != IMGK_OK) return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_simple_op(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    (void)argc; (void)argv;
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    ImgOp op = { 0 };
    if (magic == 0) op.kind = IOP_AUTO_ORIENT;
    else if (magic == 1) op.kind = IOP_FLIP;
    else op.kind = IOP_FLOP;
    if (push_op(im, &op) != IMGK_OK) return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_affine_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const aff_keys[] = { "background", "kernel", "tx", "ty", "width", "height" };
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:image.affine: expected [a,b,c,d] matrix");
    ImgOp op = { 0 };
    op.kind = IOP_AFFINE;
    op.u.affine.filter = IMGK_FILTER_BILINEAR;
    for (uint32_t i = 0; i < 4; i++) {
        JSValue el = JS_GetPropertyUint32(ctx, argv[0], i);
        int rc = JS_ToFloat64(ctx, &op.u.affine.m[i], el);
        JS_FreeValue(ctx, el);
        if (rc < 0) return JS_EXCEPTION;
        if (!isfinite(op.u.affine.m[i])) return JS_ThrowRangeError(ctx, "dyna:image.affine: matrix values must be finite");
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1])) return JS_ThrowTypeError(ctx, "dyna:image.affine: options must be an object");
        if (dyn_opts_strict(ctx, argv[1], aff_keys, 6) < 0) return JS_EXCEPTION;
        JSValue vbg = JS_GetPropertyStr(ctx, argv[1], "background");
        if (JS_IsException(vbg)) return JS_EXCEPTION;
        int rc = parse_color(ctx, vbg, op.u.affine.bg);
        JS_FreeValue(ctx, vbg);
        if (rc < 0) return JS_EXCEPTION;
        JSValue vk = JS_GetPropertyStr(ctx, argv[1], "kernel");
        if (JS_IsException(vk)) return JS_EXCEPTION;
        rc = parse_kernel(ctx, vk, &op.u.affine.filter);
        JS_FreeValue(ctx, vk);
        if (rc < 0) return JS_EXCEPTION;
        JSValue vtx = JS_GetPropertyStr(ctx, argv[1], "tx");
        if (!JS_IsUndefined(vtx) && JS_ToFloat64(ctx, &op.u.affine.tx, vtx) < 0) { JS_FreeValue(ctx, vtx); return JS_EXCEPTION; }
        JS_FreeValue(ctx, vtx);
        JSValue vty = JS_GetPropertyStr(ctx, argv[1], "ty");
        if (!JS_IsUndefined(vty) && JS_ToFloat64(ctx, &op.u.affine.ty, vty) < 0) { JS_FreeValue(ctx, vty); return JS_EXCEPTION; }
        JS_FreeValue(ctx, vty);
        JSValue vw = JS_GetPropertyStr(ctx, argv[1], "width");
        if (!JS_IsUndefined(vw)) {
            int64_t w = 0;
            if (JS_ToInt64(ctx, &w, vw) < 0 || w < 1 || w > (int64_t)IMGK_MAX_DIM) {
                JS_FreeValue(ctx, vw); return JS_ThrowRangeError(ctx, "dyna:image.affine: invalid width");
            }
            op.u.affine.out_w = (uint32_t)w;
        }
        JS_FreeValue(ctx, vw);
        JSValue vh = JS_GetPropertyStr(ctx, argv[1], "height");
        if (!JS_IsUndefined(vh)) {
            int64_t h = 0;
            if (JS_ToInt64(ctx, &h, vh) < 0 || h < 1 || h > (int64_t)IMGK_MAX_DIM) {
                JS_FreeValue(ctx, vh); return JS_ThrowRangeError(ctx, "dyna:image.affine: invalid height");
            }
            op.u.affine.out_h = (uint32_t)h;
        }
        JS_FreeValue(ctx, vh);
    }
    if (push_op(im, &op) != IMGK_OK) return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_colorspace_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "dyna:image.toColorspace: expected space name");
    ImgOp op = { 0 };
    op.kind = IOP_COLORSPACE;
    if (parse_colorspace_js(ctx, argv[0], &op.u.cs) < 0) return JS_EXCEPTION;
    if (push_op(im, &op) != IMGK_OK) return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_blur_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    double sigma = 1.0;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToFloat64(ctx, &sigma, argv[0]) < 0) return JS_EXCEPTION;
    }
    if (!(sigma >= 0.0 && sigma <= 100.0))
        return JS_ThrowRangeError(ctx, "dyna:image.blur: sigma must be in [0, 100]");
    ImgOp op = { 0 };
    op.kind = IOP_BLUR;
    op.u.sigma = sigma;
    if (push_op(im, &op) != IMGK_OK) return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_sharpen_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const sh_keys[] = { "sigma", "flat", "jagged" };
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    ImgOp op = { 0 };
    op.kind = IOP_SHARPEN;
    op.u.sharpen.sigma = 1.0;
    op.u.sharpen.flat = 1.0;
    op.u.sharpen.jagged = 2.0;
    if (argc >= 1 && JS_IsNumber(argv[0])) {
        if (JS_ToFloat64(ctx, &op.u.sharpen.sigma, argv[0]) < 0) return JS_EXCEPTION;
    } else if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsObject(argv[0])) return JS_ThrowTypeError(ctx, "dyna:image.sharpen: options must be number or object");
        if (dyn_opts_strict(ctx, argv[0], sh_keys, 3) < 0) return JS_EXCEPTION;
        JSValue vs = JS_GetPropertyStr(ctx, argv[0], "sigma");
        if (!JS_IsUndefined(vs) && JS_ToFloat64(ctx, &op.u.sharpen.sigma, vs) < 0) { JS_FreeValue(ctx, vs); return JS_EXCEPTION; }
        JS_FreeValue(ctx, vs);
        JSValue vf = JS_GetPropertyStr(ctx, argv[0], "flat");
        if (!JS_IsUndefined(vf) && JS_ToFloat64(ctx, &op.u.sharpen.flat, vf) < 0) { JS_FreeValue(ctx, vf); return JS_EXCEPTION; }
        JS_FreeValue(ctx, vf);
        JSValue vj = JS_GetPropertyStr(ctx, argv[0], "jagged");
        if (!JS_IsUndefined(vj) && JS_ToFloat64(ctx, &op.u.sharpen.jagged, vj) < 0) { JS_FreeValue(ctx, vj); return JS_EXCEPTION; }
        JS_FreeValue(ctx, vj);
    }
    if (push_op(im, &op) != IMGK_OK) return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_median_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    int32_t size = 3;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToInt32(ctx, &size, argv[0]) < 0) return JS_EXCEPTION;
    }
    if (size < 1 || size > 65)
        return JS_ThrowRangeError(ctx, "dyna:image.median: size must be in [1, 65]");
    ImgOp op = { 0 };
    op.kind = IOP_MEDIAN;
    op.u.radius = (uint32_t)(size / 2);
    if (push_op(im, &op) != IMGK_OK) return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue img_composite_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const comp_keys[] = { "input", "left", "top", "blend", "opacity", "tile" };
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:image.composite: expected array of layers");
    JSValue lval = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t nlayers = 0;
    if (JS_ToUint32(ctx, &nlayers, lval) < 0) { JS_FreeValue(ctx, lval); return JS_EXCEPTION; }
    JS_FreeValue(ctx, lval);

    if (nlayers == 0)
        return JS_DupValue(ctx, this_val);
    ImgOp stack_op;
    ImgOp* heap_ops = NULL;
    ImgOp* tmp_ops = (nlayers == 1) ? &stack_op : NULL;
    uint32_t built = 0, cap = 0;
    for (uint32_t i = 0; i < nlayers; i++) {
        JSValue layer = JS_GetPropertyUint32(ctx, argv[0], i);
        if (JS_IsException(layer))
            goto fail;
        if (!JS_IsObject(layer) || dyn_opts_strict(ctx, layer, comp_keys, 6) < 0) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:image.composite: layer must be an object");
            JS_FreeValue(ctx, layer);
            goto fail;
        }
        ImgOp op = { 0 };
        op.kind = IOP_COMPOSITE;
        op.u.comp.opacity = 1.0;
        JSValue vin = JS_GetPropertyStr(ctx, layer, "input");
        if (JS_IsException(vin)) {
            JS_FreeValue(ctx, layer);
            goto fail;
        }
        DynResource* sr = (DynResource*)JS_GetOpaque(vin, dyna_image_cid);
        if (sr) {
            if (sr->closed || !sr->native) {
                JS_FreeValue(ctx, vin); JS_FreeValue(ctx, layer);
                JS_ThrowTypeError(ctx, "dyna:image.composite: layer input Image is closed");
                goto fail;
            }
            // Snapshot the overlay pipeline lazily so heavy overlay ops execute off-thread with the parent pipeline.
            int limit_hit = 0;
            DynaImage* cp = clone_dyna_image((DynaImage*)sr->native, &limit_hit);
            if (!cp) {
                JS_FreeValue(ctx, vin); JS_FreeValue(ctx, layer);
                if (limit_hit)
                    JS_ThrowRangeError(ctx, "dyna:image.composite: composite pipeline limit exceeded");
                else
                    JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            op.u.comp.pipe = cp;
        } else if (read_bytes_view(ctx, vin, "dyna:image.composite", &op.u.comp.encoded, &op.u.comp.encoded_len) < 0) {
            JS_FreeValue(ctx, vin); JS_FreeValue(ctx, layer);
            goto fail;
        }
        JS_FreeValue(ctx, vin);

        JSValue vl = JS_GetPropertyStr(ctx, layer, "left");
        if (!JS_IsUndefined(vl) && JS_ToInt32(ctx, &op.u.comp.left, vl) < 0) {
            JS_FreeValue(ctx, vl); JS_FreeValue(ctx, layer); img_op_free(&op); goto fail;
        }
        JS_FreeValue(ctx, vl);
        JSValue vt = JS_GetPropertyStr(ctx, layer, "top");
        if (!JS_IsUndefined(vt) && JS_ToInt32(ctx, &op.u.comp.top, vt) < 0) {
            JS_FreeValue(ctx, vt); JS_FreeValue(ctx, layer); img_op_free(&op); goto fail;
        }
        JS_FreeValue(ctx, vt);
        JSValue vb = JS_GetPropertyStr(ctx, layer, "blend");
        if (JS_IsException(vb)) { JS_FreeValue(ctx, layer); img_op_free(&op); goto fail; }
        int rc = parse_blend(ctx, vb, &op.u.comp.blend);
        JS_FreeValue(ctx, vb);
        if (rc < 0) { JS_FreeValue(ctx, layer); img_op_free(&op); goto fail; }
        JSValue vo = JS_GetPropertyStr(ctx, layer, "opacity");
        if (!JS_IsUndefined(vo) && JS_ToFloat64(ctx, &op.u.comp.opacity, vo) < 0) {
            JS_FreeValue(ctx, vo); JS_FreeValue(ctx, layer); img_op_free(&op); goto fail;
        }
        JS_FreeValue(ctx, vo);
        JSValue vtl = JS_GetPropertyStr(ctx, layer, "tile");
        if (JS_IsException(vtl)) { JS_FreeValue(ctx, layer); img_op_free(&op); goto fail; }
        if (!JS_IsUndefined(vtl)) {
            int b = JS_ToBool(ctx, vtl);
            if (b < 0) { JS_FreeValue(ctx, vtl); JS_FreeValue(ctx, layer); img_op_free(&op); goto fail; }
            op.u.comp.tile = b;
        }
        JS_FreeValue(ctx, vtl);
        JS_FreeValue(ctx, layer);
        if (nlayers == 1) {
            stack_op = op;
            built = 1;
        } else {
            if (built == cap) {
                uint32_t ncap = cap ? (cap > UINT32_MAX / 2u ? nlayers : cap * 2u) : 8u;
                if (ncap > nlayers) ncap = nlayers;
                ImgOp* p = (ImgOp*)realloc(heap_ops, (size_t)ncap * sizeof(ImgOp));
                if (!p) { img_op_free(&op); JS_ThrowOutOfMemory(ctx); goto fail; }
                heap_ops = p;
                tmp_ops = heap_ops;
                cap = ncap;
            }
            heap_ops[built++] = op;
        }
    }
    size_t base = im->nops;
    for (uint32_t i = 0; i < built; i++) {
        if (push_op(im, &tmp_ops[i]) != IMGK_OK) {
            im->nops = base;
            for (uint32_t j = 0; j < built; j++) img_op_free(&tmp_ops[j]);
            free(heap_ops);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    free(heap_ops);
    return JS_DupValue(ctx, this_val);
fail:
    for (uint32_t j = 0; j < built; j++) img_op_free(&tmp_ops[j]);
    free(heap_ops);
    return JS_EXCEPTION;
}

static int parse_format_opts(JSContext* ctx, JSValueConst v, imgk_encode_opts_t* eo)
{
    static const char* const fmt_keys[] = {
        "quality", "compressionLevel", "lossless", "nearLossless", "effort", "stripMetadata", "chromaSubsampling"
    };
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "dyna:image: format options must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, v, fmt_keys, 7) < 0)
        return -1;
    JSValue vq = JS_GetPropertyStr(ctx, v, "quality");
    if (!JS_IsUndefined(vq)) {
        int32_t q = 0;
        if (JS_ToInt32(ctx, &q, vq) < 0) { JS_FreeValue(ctx, vq); return -1; }
        if (q < 1 || q > 100) { JS_FreeValue(ctx, vq); JS_ThrowRangeError(ctx, "dyna:image: quality must be 1..100"); return -1; }
        eo->quality = q;
    }
    JS_FreeValue(ctx, vq);
    JSValue vc = JS_GetPropertyStr(ctx, v, "compressionLevel");
    if (!JS_IsUndefined(vc)) {
        int32_t cl = 0;
        if (JS_ToInt32(ctx, &cl, vc) < 0) { JS_FreeValue(ctx, vc); return -1; }
        if (cl < 0 || cl > 9) { JS_FreeValue(ctx, vc); JS_ThrowRangeError(ctx, "dyna:image: compressionLevel must be 0..9"); return -1; }
        eo->compression_level = cl;
    }
    JS_FreeValue(ctx, vc);
    JSValue vl = JS_GetPropertyStr(ctx, v, "lossless");
    if (JS_IsException(vl)) return -1;
    if (!JS_IsUndefined(vl)) {
        int b = JS_ToBool(ctx, vl);
        if (b < 0) { JS_FreeValue(ctx, vl); return -1; }
        eo->lossless = b;
    }
    JS_FreeValue(ctx, vl);
    JSValue vnl = JS_GetPropertyStr(ctx, v, "nearLossless");
    if (!JS_IsUndefined(vnl)) {
        int32_t nl = 0;
        if (JS_ToInt32(ctx, &nl, vnl) < 0) { JS_FreeValue(ctx, vnl); return -1; }
        eo->near_lossless = nl;
    }
    JS_FreeValue(ctx, vnl);
    JSValue ve = JS_GetPropertyStr(ctx, v, "effort");
    if (!JS_IsUndefined(ve)) {
        int32_t ef = 0;
        if (JS_ToInt32(ctx, &ef, ve) < 0) { JS_FreeValue(ctx, ve); return -1; }
        eo->effort = ef;
    }
    JS_FreeValue(ctx, ve);
    JSValue vst = JS_GetPropertyStr(ctx, v, "stripMetadata");
    if (JS_IsException(vst)) return -1;
    if (!JS_IsUndefined(vst)) {
        int b = JS_ToBool(ctx, vst);
        if (b < 0) { JS_FreeValue(ctx, vst); return -1; }
        eo->strip_metadata = b;
    }
    JS_FreeValue(ctx, vst);
    JSValue vcs = JS_GetPropertyStr(ctx, v, "chromaSubsampling");
    if (!JS_IsUndefined(vcs)) {
        const char* s = JS_ToCString(ctx, vcs);
        JS_FreeValue(ctx, vcs);
        if (!s) return -1;
        if (strcmp(s, "4:2:0") == 0) eo->subsampling_420 = 1;
        else if (strcmp(s, "4:4:4") == 0) eo->subsampling_420 = 0;
        else { JS_FreeCString(ctx, s); JS_ThrowTypeError(ctx, "dyna:image: chromaSubsampling must be 4:2:0 or 4:4:4"); return -1; }
        JS_FreeCString(ctx, s);
    } else {
        JS_FreeValue(ctx, vcs);
    }
    return 0;
}

static JSValue img_set_format_magic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    im->out_fmt = (imgk_format_t)magic;
    if (argc >= 1 && parse_format_opts(ctx, argv[0], &im->out_opts) < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static JSValue img_to_format(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "dyna:image.toFormat: expected format string");
    const char* s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_EXCEPTION;
    imgk_format_t f = imgk_format_from_name(s);
    JS_FreeCString(ctx, s);
    if (f == IMGK_FMT_UNKNOWN)
        return JS_ThrowTypeError(ctx, "dyna:image.toFormat: unsupported format");
    im->out_fmt = f;
    if (argc >= 2 && parse_format_opts(ctx, argv[1], &im->out_opts) < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static JSValue img_keep_meta(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    int keep = 1;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        int b = JS_ToBool(ctx, argv[0]);
        if (b < 0) return JS_EXCEPTION;
        keep = b;
    }
    im->keep_meta = keep;
    im->force_strip = !keep;
    return JS_DupValue(ctx, this_val);
}

static JSValue img_strip_meta_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return JS_EXCEPTION;
    im->force_strip = 1;
    im->keep_meta = 0;
    return JS_DupValue(ctx, this_val);
}

typedef enum {
    JOB_TO_BUFFER = 0,
    JOB_RAW = 1,
    JOB_META_PIPELINE = 2,
    JOB_PHASH = 3,
    JOB_DHASH = 4,
    JOB_META_BYTES = 5,
    JOB_STRIP_BYTES = 6,
    JOB_ENCODE_RAW = 7
} ImgJobKind;

typedef struct {
    DynaImage* pipe;
    uint8_t* raw_bytes;
    size_t raw_len;
    uint8_t* out_buf;
    size_t out_len;
    uint64_t hash;
    imgk_img_t direct_raw;
    imgk_img_t out_img;
    imgk_meta_t out_meta;
    imgk_encode_opts_t eopts;
    ImgJobKind kind;
    imgk_format_t fmt;
    int with_object;
    int rc;
} ImgJob;

static void img_job_free(ImgJob* j)
{
    if (!j) return;
    dyna_image_free_data(j->pipe);
    free(j->raw_bytes);
    imgk_img_free(&j->direct_raw);
    free(j->out_buf);
    imgk_img_free(&j->out_img);
    imgk_meta_free(&j->out_meta);
    free(j);
}

static int run_img_job(ImgJob* j)
{
    if (j->kind == JOB_META_BYTES) {
        return imgk_probe(j->raw_bytes, j->raw_len, &j->out_meta);
    }
    if (j->kind == JOB_STRIP_BYTES) {
        return imgk_strip_container_metadata(j->raw_bytes, j->raw_len, &j->out_buf, &j->out_len);
    }
    if (j->kind == JOB_ENCODE_RAW) {
        return imgk_encode(&j->direct_raw, j->fmt, &j->eopts, &j->out_buf, &j->out_len);
    }
    if (j->kind == JOB_META_PIPELINE && j->pipe->nops == 0 && j->pipe->src_bytes) {
        return imgk_probe(j->pipe->src_bytes, j->pipe->src_len, &j->out_meta);
    }
    imgk_img_t img = { 0 };
    imgk_meta_t meta = { 0 };
    int rc = img_execute_pipeline(j->pipe, &img, &meta);
    if (rc != IMGK_OK) {
        imgk_img_free(&img);
        imgk_meta_free(&meta);
        return rc;
    }
    if (j->kind == JOB_META_PIPELINE) {
        j->out_meta = meta;
        imgk_img_free(&img);
        return IMGK_OK;
    }
    if (j->kind == JOB_RAW) {
        j->out_img = img;
        imgk_meta_free(&meta);
        return IMGK_OK;
    }
    if (j->kind == JOB_PHASH) {
        rc = imgk_phash(&img, &j->hash);
        imgk_img_free(&img);
        imgk_meta_free(&meta);
        return rc;
    }
    if (j->kind == JOB_DHASH) {
        rc = imgk_dhash(&img, &j->hash);
        imgk_img_free(&img);
        imgk_meta_free(&meta);
        return rc;
    }
    imgk_encode_opts_t eo = j->pipe->out_opts;
    if (j->pipe->force_strip) {
        eo.strip_metadata = 1;
    } else if (j->pipe->keep_meta && !eo.strip_metadata) {
        eo.exif = meta.exif;
        eo.exif_len = meta.exif_len;
        eo.icc = meta.icc;
        eo.icc_len = meta.icc_len;
        eo.orientation = meta.orientation;
    }
    rc = imgk_encode(&img, j->pipe->out_fmt, &eo, &j->out_buf, &j->out_len);
    meta.format = j->pipe->out_fmt;
    meta.width = img.width;
    meta.height = img.height;
    meta.channels = img.channels;
    meta.colorspace = img.colorspace;
    j->out_meta = meta;
    imgk_img_free(&img);
    return rc;
}

static JSValue img_job_entry(JSContext* ctx, void* arg)
{
    ImgJob* j = (ImgJob*)arg;
    j->rc = DYN_OFFLOAD_CPU(run_img_job(j));
    JSValue res = JS_UNDEFINED;
    if (j->rc != IMGK_OK) {
        res = throw_imgk_err(ctx, j->rc, "process");
    } else if (j->kind == JOB_TO_BUFFER) {
        uint8_t* buf = j->out_buf;
        size_t len = j->out_len;
        j->out_buf = NULL;
        JSValue u8 = u8_take(ctx, buf, len);
        if (JS_IsException(u8) || !j->with_object) {
            res = u8;
        } else {
            JSValue obj = JS_NewObject(ctx);
            if (!JS_IsException(obj)) {
                JS_DefinePropertyValueStr(ctx, obj, "data", u8, JS_PROP_C_W_E);
                JS_DefinePropertyValueStr(ctx, obj, "info", meta_to_js(ctx, &j->out_meta), JS_PROP_C_W_E);
            } else {
                JS_FreeValue(ctx, u8);
            }
            res = obj;
        }
    } else if (j->kind == JOB_ENCODE_RAW || j->kind == JOB_STRIP_BYTES) {
        uint8_t* buf = j->out_buf;
        size_t len = j->out_len;
        j->out_buf = NULL;
        res = u8_take(ctx, buf, len);
    } else if (j->kind == JOB_RAW) {
        uint8_t* px = j->out_img.data;
        size_t bytes = (size_t)j->out_img.width * j->out_img.height * j->out_img.channels;
        uint32_t w = j->out_img.width, h = j->out_img.height, c = j->out_img.channels;
        imgk_colorspace_t cs = j->out_img.colorspace;
        j->out_img.data = NULL;
        JSValue obj = JS_NewObject(ctx);
        if (!JS_IsException(obj)) {
            JS_DefinePropertyValueStr(ctx, obj, "width", JS_NewInt32(ctx, (int32_t)w), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, obj, "height", JS_NewInt32(ctx, (int32_t)h), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, obj, "channels", JS_NewInt32(ctx, (int32_t)c), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, obj, "colorspace", JS_NewString(ctx, imgk_colorspace_name(cs)), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, obj, "data", u8_take(ctx, px, bytes), JS_PROP_C_W_E);
        } else {
            free(px);
        }
        res = obj;
    } else if (j->kind == JOB_META_PIPELINE || j->kind == JOB_META_BYTES) {
        res = meta_to_js(ctx, &j->out_meta);
    } else if (j->kind == JOB_PHASH || j->kind == JOB_DHASH) {
        char hex[17];
        for (int i = 0; i < 16; i++) {
            uint8_t nib = (uint8_t)((j->hash >> ((15 - i) * 4)) & 0xFu);
            hex[i] = (char)(nib < 10 ? ('0' + nib) : ('a' + nib - 10));
        }
        hex[16] = '\0';
        res = JS_NewStringLen(ctx, hex, 16);
    }
    img_job_free(j);
    return res;
}

static JSValue start_job_promise(JSContext* ctx, ImgJob* j)
{
    JSValue promise = dyn_fiber_start(ctx, img_job_entry, j);
    if (JS_IsException(promise)) {
        img_job_free(j);
        return reject_pending_err(ctx);
    }
    return promise;
}

static JSValue img_terminal_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const tb_keys[] = { "resolveWithObject" };
    DynaImage* im = require_image(ctx, this_val);
    if (!im) return reject_pending_err(ctx);
    int with_obj = 0;
    if (magic == JOB_TO_BUFFER && argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsObject(argv[0]) || dyn_opts_strict(ctx, argv[0], tb_keys, 1) < 0) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:image.toBuffer: options must be an object");
            return reject_pending_err(ctx);
        }
        JSValue vr = JS_GetPropertyStr(ctx, argv[0], "resolveWithObject");
        if (JS_IsException(vr)) return reject_pending_err(ctx);
        if (!JS_IsUndefined(vr)) {
            int b = JS_ToBool(ctx, vr);
            if (b < 0) { JS_FreeValue(ctx, vr); return reject_pending_err(ctx); }
            with_obj = b;
        }
        JS_FreeValue(ctx, vr);
    }
    int limit_hit = 0;
    DynaImage* cp = clone_dyna_image(im, &limit_hit);
    if (!cp) {
        if (limit_hit)
            JS_ThrowRangeError(ctx, "dyna:image: composite pipeline limit exceeded");
        else
            JS_ThrowOutOfMemory(ctx);
        return reject_pending_err(ctx);
    }
    ImgJob* j = (ImgJob*)calloc(1, sizeof(ImgJob));
    if (!j) {
        dyna_image_free_data(cp);
        JS_ThrowOutOfMemory(ctx);
        return reject_pending_err(ctx);
    }
    j->kind = (ImgJobKind)magic;
    j->pipe = cp;
    j->with_object = with_obj;
    return start_job_promise(ctx, j);
}

static JSValue top_bytes_async(JSContext* ctx, int argc, JSValueConst* argv, ImgJobKind kind)
{
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "dyna:image: expected Uint8Array input");
        return reject_pending_err(ctx);
    }
    uint8_t* bytes = NULL;
    size_t blen = 0;
    if (read_bytes_view(ctx, argv[0], "dyna:image", &bytes, &blen) < 0)
        return reject_pending_err(ctx);
    ImgJob* j = (ImgJob*)calloc(1, sizeof(ImgJob));
    if (!j) {
        free(bytes);
        JS_ThrowOutOfMemory(ctx);
        return reject_pending_err(ctx);
    }
    j->kind = kind;
    if (kind == JOB_RAW) {
        DynaImage* im = (DynaImage*)calloc(1, sizeof(DynaImage));
        if (!im) { free(bytes); free(j); JS_ThrowOutOfMemory(ctx); return reject_pending_err(ctx); }
        im->src_bytes = bytes;
        im->src_len = blen;
        j->pipe = im;
    } else {
        j->raw_bytes = bytes;
        j->raw_len = blen;
    }
    return start_job_promise(ctx, j);
}

static JSValue top_metadata(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return top_bytes_async(ctx, argc, argv, JOB_META_BYTES);
}

static JSValue top_decode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return top_bytes_async(ctx, argc, argv, JOB_RAW);
}

static JSValue top_strip_metadata(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return top_bytes_async(ctx, argc, argv, JOB_STRIP_BYTES);
}

static int parse_raw_input_obj(JSContext* ctx, JSValueConst obj, imgk_img_t* out)
{
    static const char* const raw_in_keys[] = { "data", "width", "height", "channels", "colorspace" };
    if (!JS_IsObject(obj) || dyn_opts_strict(ctx, obj, raw_in_keys, 5) < 0) {
        if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:image: expected RawPixels object");
        return -1;
    }
    JSValue vd = JS_GetPropertyStr(ctx, obj, "data");
    if (JS_IsException(vd)) return -1;
    uint8_t* bytes = NULL;
    size_t blen = 0;
    int rc = read_bytes_view(ctx, vd, "dyna:image", &bytes, &blen);
    JS_FreeValue(ctx, vd);
    if (rc < 0) return -1;

    JSValue vw = JS_GetPropertyStr(ctx, obj, "width");
    JSValue vh = JS_GetPropertyStr(ctx, obj, "height");
    JSValue vc = JS_GetPropertyStr(ctx, obj, "channels");
    JSValue vs = JS_GetPropertyStr(ctx, obj, "colorspace");
    int64_t w = 0, h = 0, c = 4;
    imgk_colorspace_t cs = IMGK_CS_SRGB;
    int bad = (JS_IsException(vw) || JS_IsException(vh) || JS_IsException(vc) || JS_IsException(vs));
    if (!bad) bad = (JS_ToInt64(ctx, &w, vw) < 0 || JS_ToInt64(ctx, &h, vh) < 0);
    if (!bad && !JS_IsUndefined(vc)) bad = (JS_ToInt64(ctx, &c, vc) < 0);
    if (!bad) bad = (parse_colorspace_js(ctx, vs, &cs) < 0);
    JS_FreeValue(ctx, vw); JS_FreeValue(ctx, vh); JS_FreeValue(ctx, vc); JS_FreeValue(ctx, vs);
    if (bad) { free(bytes); return -1; }
    if (w < 1 || w > (int64_t)IMGK_MAX_DIM || h < 1 || h > (int64_t)IMGK_MAX_DIM || c < 1 || c > 4) {
        free(bytes);
        JS_ThrowRangeError(ctx, "dyna:image: invalid width/height/channels");
        return -1;
    }
    if ((uint64_t)w * (uint64_t)h * (uint64_t)c > blen) {
        free(bytes);
        JS_ThrowRangeError(ctx, "dyna:image: raw pixel buffer too small");
        return -1;
    }
    out->data = bytes;
    out->width = (uint32_t)w;
    out->height = (uint32_t)h;
    out->channels = (uint32_t)c;
    out->colorspace = cs;
    return 0;
}

static JSValue top_encode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2) {
        JS_ThrowTypeError(ctx, "dyna:image.encode(raw, format, opts?): expected at least 2 arguments");
        return reject_pending_err(ctx);
    }
    imgk_img_t raw = { 0 };
    if (parse_raw_input_obj(ctx, argv[0], &raw) < 0)
        return reject_pending_err(ctx);
    const char* s = JS_ToCString(ctx, argv[1]);
    if (!s) { imgk_img_free(&raw); return reject_pending_err(ctx); }
    imgk_format_t fmt = imgk_format_from_name(s);
    JS_FreeCString(ctx, s);
    if (fmt == IMGK_FMT_UNKNOWN) {
        imgk_img_free(&raw);
        JS_ThrowTypeError(ctx, "dyna:image.encode: unsupported format");
        return reject_pending_err(ctx);
    }
    imgk_encode_opts_t eo = { 0 };
    eo.quality = 80;
    eo.compression_level = 6;
    if (argc >= 3 && parse_format_opts(ctx, argv[2], &eo) < 0) {
        imgk_img_free(&raw);
        return reject_pending_err(ctx);
    }
    ImgJob* j = (ImgJob*)calloc(1, sizeof(ImgJob));
    if (!j) { imgk_img_free(&raw); JS_ThrowOutOfMemory(ctx); return reject_pending_err(ctx); }
    j->kind = JOB_ENCODE_RAW;
    j->direct_raw = raw;
    j->fmt = fmt;
    j->eopts = eo;
    return start_job_promise(ctx, j);
}

static JSValue top_hash(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    (void)this_val;
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "dyna:image: expected Uint8Array or RawPixels");
        return reject_pending_err(ctx);
    }
    DynaImage* im = (DynaImage*)calloc(1, sizeof(DynaImage));
    if (!im) { JS_ThrowOutOfMemory(ctx); return reject_pending_err(ctx); }
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vt = -1;
    int vr = JS_GetViewInfo(ctx, argv[0], &ab, &doff, &dlen, &vt);
    if (vr < 0) { dyna_image_free_data(im); return reject_pending_err(ctx); }
    if (vr > 0) {
        JS_FreeValue(ctx, ab);
        if (read_bytes_view(ctx, argv[0], "dyna:image", &im->src_bytes, &im->src_len) < 0) {
            dyna_image_free_data(im);
            return reject_pending_err(ctx);
        }
    } else {
        if (parse_raw_input_obj(ctx, argv[0], &im->raw_src) < 0) {
            dyna_image_free_data(im);
            return reject_pending_err(ctx);
        }
        im->has_raw_src = 1;
    }
    ImgJob* j = (ImgJob*)calloc(1, sizeof(ImgJob));
    if (!j) { dyna_image_free_data(im); JS_ThrowOutOfMemory(ctx); return reject_pending_err(ctx); }
    j->kind = magic ? JOB_DHASH : JOB_PHASH;
    j->pipe = im;
    return start_job_promise(ctx, j);
}

static int read_hash_u64(JSContext* ctx, JSValueConst v, uint64_t* out)
{
    if (JS_IsString(v)) {
        const char* s = JS_ToCString(ctx, v);
        if (!s) return -1;
        size_t len = strlen(s);
        if (len != 16) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "dyna:image.hammingDistance: hex hash must be 16 chars");
            return -1;
        }
        uint64_t val = 0;
        for (size_t i = 0; i < 16; i++) {
            int ch = tolower((unsigned char)s[i]);
            int d = (ch >= '0' && ch <= '9') ? (ch - '0') : ((ch >= 'a' && ch <= 'f') ? (ch - 'a' + 10) : -1);
            if (d < 0) {
                JS_FreeCString(ctx, s);
                JS_ThrowTypeError(ctx, "dyna:image.hammingDistance: invalid hex char");
                return -1;
            }
            val = (val << 4) | (uint64_t)d;
        }
        JS_FreeCString(ctx, s);
        *out = val;
        return 0;
    }
    if (JS_IsBigInt(ctx, v)) {
        int64_t s = 0;
        if (JS_ToBigInt64(ctx, &s, v) < 0) return -1;
        *out = (uint64_t)s;
        return 0;
    }
    uint8_t* buf = NULL;
    size_t blen = 0;
    if (read_bytes_view(ctx, v, "dyna:image.hammingDistance", &buf, &blen) < 0)
        return -1;
    if (blen < 8) {
        free(buf);
        JS_ThrowRangeError(ctx, "dyna:image.hammingDistance: byte view must be at least 8 bytes");
        return -1;
    }
    uint64_t val = 0;
    for (int i = 0; i < 8; i++)
        val = (val << 8) | buf[i];
    free(buf);
    *out = val;
    return 0;
}

static JSValue top_hamming(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:image.hammingDistance(a, b): expected 2 arguments");
    uint64_t a = 0, b = 0;
    if (read_hash_u64(ctx, argv[0], &a) < 0) return JS_EXCEPTION;
    if (read_hash_u64(ctx, argv[1], &b) < 0) return JS_EXCEPTION;
    return JS_NewInt32(ctx, (int32_t)imgk_hamming(a, b));
}

static const JSCFunctionListEntry image_proto_funcs[] = {
    JS_CFUNC_DEF("clone", 0, img_clone_method),
    JS_CFUNC_DEF("resize", 3, img_resize_method),
    JS_CFUNC_DEF("extract", 1, img_extract_method),
    JS_CFUNC_DEF("rotate", 2, img_rotate_method),
    JS_CFUNC_MAGIC_DEF("autoOrient", 0, img_simple_op, 0),
    JS_CFUNC_MAGIC_DEF("flip", 0, img_simple_op, 1),
    JS_CFUNC_MAGIC_DEF("flop", 0, img_simple_op, 2),
    JS_CFUNC_DEF("affine", 2, img_affine_method),
    JS_CFUNC_DEF("toColorspace", 1, img_colorspace_method),
    JS_CFUNC_DEF("blur", 1, img_blur_method),
    JS_CFUNC_DEF("sharpen", 1, img_sharpen_method),
    JS_CFUNC_DEF("median", 1, img_median_method),
    JS_CFUNC_DEF("composite", 1, img_composite_method),
    JS_CFUNC_DEF("keepMetadata", 1, img_keep_meta),
    JS_CFUNC_DEF("stripMetadata", 0, img_strip_meta_method),
    JS_CFUNC_MAGIC_DEF("png", 1, img_set_format_magic, IMGK_FMT_PNG),
    JS_CFUNC_MAGIC_DEF("jpeg", 1, img_set_format_magic, IMGK_FMT_JPEG),
    JS_CFUNC_MAGIC_DEF("webp", 1, img_set_format_magic, IMGK_FMT_WEBP),
    JS_CFUNC_MAGIC_DEF("gif", 1, img_set_format_magic, IMGK_FMT_GIF),
    JS_CFUNC_MAGIC_DEF("bmp", 1, img_set_format_magic, IMGK_FMT_BMP),
    JS_CFUNC_MAGIC_DEF("tiff", 1, img_set_format_magic, IMGK_FMT_TIFF),
    JS_CFUNC_DEF("toFormat", 2, img_to_format),
    JS_CFUNC_MAGIC_DEF("toBuffer", 1, img_terminal_method, JOB_TO_BUFFER),
    JS_CFUNC_MAGIC_DEF("raw", 0, img_terminal_method, JOB_RAW),
    JS_CFUNC_MAGIC_DEF("metadata", 0, img_terminal_method, JOB_META_PIPELINE),
    JS_CFUNC_MAGIC_DEF("pHash", 0, img_terminal_method, JOB_PHASH),
    JS_CFUNC_MAGIC_DEF("dHash", 0, img_terminal_method, JOB_DHASH),
};

static const JSCFunctionListEntry image_static_funcs[] = {
    JS_CFUNC_DEF("fromRaw", 2, img_from_raw_fn),
};

static const JSCFunctionListEntry image_funcs[] = {
    JS_CFUNC_DEF("open", 2, img_open_fn),
    JS_CFUNC_DEF("fromRaw", 2, img_from_raw_fn),
    JS_CFUNC_DEF("metadata", 1, top_metadata),
    JS_CFUNC_DEF("decode", 1, top_decode),
    JS_CFUNC_DEF("encode", 3, top_encode),
    JS_CFUNC_MAGIC_DEF("pHash", 1, top_hash, 0),
    JS_CFUNC_MAGIC_DEF("dHash", 1, top_hash, 1),
    JS_CFUNC_DEF("hammingDistance", 2, top_hamming),
    JS_CFUNC_DEF("stripMetadata", 1, top_strip_metadata),
};

static int image_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (JS_SetModuleExportList(ctx, m, image_funcs, countof(image_funcs)) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, image_vision_funcs, image_vision_funcs_n) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, image_edges_funcs, image_edges_funcs_n) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, image_morph_funcs, image_morph_funcs_n) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, image_threshold_funcs, image_threshold_funcs_n) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, image_detect_funcs, image_detect_funcs_n) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, image_metrics_funcs, image_metrics_funcs_n) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, image_warp_funcs, image_warp_funcs_n) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, image_color_funcs, image_color_funcs_n) < 0)
        return -1;
    return dyn_register_class_static(ctx, m, &dyna_image_cid, &dyna_image_class,
        image_proto_funcs, (int)countof(image_proto_funcs),
        image_static_funcs, (int)countof(image_static_funcs),
        image_ctor, "Image");
}

int js_nat_init_image(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:image", image_init_module);
    if (!m) return -1;
    if (JS_AddModuleExportList(ctx, m, image_funcs, countof(image_funcs)) < 0) return -1;
    if (JS_AddModuleExportList(ctx, m, image_vision_funcs, image_vision_funcs_n) < 0) return -1;
    if (JS_AddModuleExportList(ctx, m, image_edges_funcs, image_edges_funcs_n) < 0) return -1;
    if (JS_AddModuleExportList(ctx, m, image_morph_funcs, image_morph_funcs_n) < 0) return -1;
    if (JS_AddModuleExportList(ctx, m, image_threshold_funcs, image_threshold_funcs_n) < 0) return -1;
    if (JS_AddModuleExportList(ctx, m, image_detect_funcs, image_detect_funcs_n) < 0) return -1;
    if (JS_AddModuleExportList(ctx, m, image_metrics_funcs, image_metrics_funcs_n) < 0) return -1;
    if (JS_AddModuleExportList(ctx, m, image_warp_funcs, image_warp_funcs_n) < 0) return -1;
    if (JS_AddModuleExportList(ctx, m, image_color_funcs, image_color_funcs_n) < 0) return -1;
    if (JS_AddModuleExport(ctx, m, "Image") < 0) return -1;
    return 0;
}

#endif
