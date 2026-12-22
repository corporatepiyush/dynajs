#include "nn-internal.h"
#include "dyna-arg.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#include <assert.h>
#include <float.h>
#include <math.h>

static int opt_size(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, size_t lo, size_t hi, size_t def, size_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    int64_t val = 0;
    int rc = dyn_arg_int(ctx, v, fn, key, (int64_t)lo, (int64_t)hi, &val);
    JS_FreeValue(ctx, v);
    if (rc < 0)
        return -1;
    *out = (size_t)val;
    return 0;
}

typedef struct {
    JSContext* ctx;
    uint32_t tick;
} ConvStop;

static int conv_stop_cb(void* arg)
{
    ConvStop* st = (ConvStop*)arg;
    if ((++st->tick & 63u) != 0u)
        return 0;
    return JS_CheckInterrupt(st->ctx) != 0;
}

static int req_opts_obj(JSContext* ctx, JSValueConst v, const char* fn)
{
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    return 0;
}

static int req_size(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, size_t lo, size_t hi, size_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    int64_t val = 0;
    int rc = dyn_arg_int(ctx, v, fn, key, (int64_t)lo, (int64_t)hi, &val);
    JS_FreeValue(ctx, v);
    if (rc < 0)
        return -1;
    *out = (size_t)val;
    return 0;
}

static int check_opt_f32(JSContext* ctx, JSValueConst v, const char* fn, const char* key, int* has, DynTaView* out)
{
    *has = 0;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (dyn_ta_view(ctx, v, DYN_TA_F32 | DYN_TA_NO_SAB, fn, key, out) < 0)
        return -1;
    *has = 1;
    return 0;
}

static JSValue throw_tk_err(JSContext* ctx, const char* fn, int rc)
{
    if (rc == TK_ENOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == TK_ECANCEL)
        return JS_EXCEPTION;
    return JS_ThrowRangeError(ctx, "%s: invalid dimensions or overflow", fn);
}

static JSValue nn_op_conv1d(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "cIn", "lenIn", "cOut", "k", "stride", "pad", "dilation", "groups" };
    (void)this_val;
    if (argc != 5)
        return JS_ThrowTypeError(ctx, "conv1d: expected (out, x, weight, bias, opts)");
    size_t c_in = 0, len_in = 0, c_out = 0, k = 0, stride = 1, pad = 0, dil = 1, groups = 1;
    if (req_opts_obj(ctx, argv[4], "conv1d") < 0
        || dyn_opts_bag(ctx, argc, argv, 4, keys, (int)countof(keys), "conv1d") < 0
        || req_size(ctx, argv[4], "cIn", "conv1d", 1, INT32_MAX, &c_in) < 0
        || req_size(ctx, argv[4], "lenIn", "conv1d", 1, INT32_MAX, &len_in) < 0
        || req_size(ctx, argv[4], "cOut", "conv1d", 1, INT32_MAX, &c_out) < 0
        || req_size(ctx, argv[4], "k", "conv1d", 1, INT32_MAX, &k) < 0
        || opt_size(ctx, argv[4], "stride", "conv1d", 1, INT32_MAX, 1, &stride) < 0
        || opt_size(ctx, argv[4], "pad", "conv1d", 0, INT32_MAX, 0, &pad) < 0
        || opt_size(ctx, argv[4], "dilation", "conv1d", 1, INT32_MAX, 1, &dil) < 0
        || opt_size(ctx, argv[4], "groups", "conv1d", 1, INT32_MAX, 1, &groups) < 0)
        return JS_EXCEPTION;
    if (c_in % groups != 0 || c_out % groups != 0)
        return JS_ThrowRangeError(ctx, "conv1d: cIn and cOut must be divisible by groups");
    size_t x_n = 0, w_n = 0, span = 0, eff = 0, p2 = 0, num = 0;
    if (DYN_CKD_MUL(&x_n, c_in, len_in)
        || DYN_CKD_MUL(&w_n, c_out, c_in / groups)
        || DYN_CKD_MUL(&w_n, w_n, k)
        || DYN_CKD_MUL(&span, k - 1u, dil) || DYN_CKD_ADD(&eff, span, 1u)
        || DYN_CKD_MUL(&p2, pad, 2u) || DYN_CKD_ADD(&num, len_in, p2) || num < eff)
        return JS_ThrowRangeError(ctx, "conv1d: dimensions overflow or kernel larger than padded input");
    size_t l_out = (num - eff) / stride + 1u;
    size_t o_n = 0;
    if (DYN_CKD_MUL(&o_n, c_out, l_out))
        return JS_ThrowRangeError(ctx, "conv1d: output size overflows");

    DynTaView o, x, w, b = { 0 };
    int has_b = 0;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "conv1d", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "conv1d", "x", &x) < 0
        || dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_NO_SAB, "conv1d", "weight", &w) < 0
        || check_opt_f32(ctx, argv[3], "conv1d", "bias", &has_b, &b) < 0)
        return JS_EXCEPTION;
    if (o.n != o_n || x.n != x_n || w.n != w_n || (has_b && b.n != c_out))
        return JS_ThrowRangeError(ctx, "conv1d: buffer length mismatch");
    if (dyn_ta_overlap(&o, &x) || dyn_ta_overlap(&o, &w) || (has_b && dyn_ta_overlap(&o, &b)))
        return JS_ThrowRangeError(ctx, "conv1d: out must not overlap inputs");

    const tk_kern_t* kern = tk_kern_best();
    assert(kern);
    ConvStop cs = { ctx, 0u };
    tk_conv1d_t p = { (const float*)x.ptr, (const float*)w.ptr, has_b ? (const float*)b.ptr : NULL,
        (float*)o.ptr, c_in, len_in, c_out, k, stride, pad, dil, groups, conv_stop_cb, &cs };
    size_t got = 0;
    int rc = tk_conv1d(kern, &p, &got);
    if (rc != TK_OK)
        return throw_tk_err(ctx, "conv1d", rc);
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_conv2d(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = {
        "cIn", "hIn", "wIn", "cOut", "kh", "kw", "sh", "sw", "ph", "pw", "dh", "dw", "groups"
    };
    (void)this_val;
    if (argc != 5)
        return JS_ThrowTypeError(ctx, "conv2d: expected (out, x, weight, bias, opts)");
    size_t c_in = 0, h_in = 0, w_in = 0, c_out = 0, kh = 0, kw = 0;
    size_t sh = 1, sw = 1, ph = 0, pw = 0, dh = 1, dw = 1, groups = 1;
    if (req_opts_obj(ctx, argv[4], "conv2d") < 0
        || dyn_opts_bag(ctx, argc, argv, 4, keys, (int)countof(keys), "conv2d") < 0
        || req_size(ctx, argv[4], "cIn", "conv2d", 1, INT32_MAX, &c_in) < 0
        || req_size(ctx, argv[4], "hIn", "conv2d", 1, INT32_MAX, &h_in) < 0
        || req_size(ctx, argv[4], "wIn", "conv2d", 1, INT32_MAX, &w_in) < 0
        || req_size(ctx, argv[4], "cOut", "conv2d", 1, INT32_MAX, &c_out) < 0
        || req_size(ctx, argv[4], "kh", "conv2d", 1, INT32_MAX, &kh) < 0
        || req_size(ctx, argv[4], "kw", "conv2d", 1, INT32_MAX, &kw) < 0
        || opt_size(ctx, argv[4], "sh", "conv2d", 1, INT32_MAX, 1, &sh) < 0
        || opt_size(ctx, argv[4], "sw", "conv2d", 1, INT32_MAX, 1, &sw) < 0
        || opt_size(ctx, argv[4], "ph", "conv2d", 0, INT32_MAX, 0, &ph) < 0
        || opt_size(ctx, argv[4], "pw", "conv2d", 0, INT32_MAX, 0, &pw) < 0
        || opt_size(ctx, argv[4], "dh", "conv2d", 1, INT32_MAX, 1, &dh) < 0
        || opt_size(ctx, argv[4], "dw", "conv2d", 1, INT32_MAX, 1, &dw) < 0
        || opt_size(ctx, argv[4], "groups", "conv2d", 1, INT32_MAX, 1, &groups) < 0)
        return JS_EXCEPTION;
    if (c_in % groups != 0 || c_out % groups != 0)
        return JS_ThrowRangeError(ctx, "conv2d: cIn and cOut must be divisible by groups");
    size_t x_n = 0, w_n = 0, h_span = 0, w_span = 0, h_eff = 0, w_eff = 0, h_num = 0, w_num = 0, hp2 = 0, wp2 = 0;
    if (DYN_CKD_MUL(&x_n, c_in, h_in) || DYN_CKD_MUL(&x_n, x_n, w_in)
        || DYN_CKD_MUL(&w_n, c_out, c_in / groups) || DYN_CKD_MUL(&w_n, w_n, kh) || DYN_CKD_MUL(&w_n, w_n, kw)
        || DYN_CKD_MUL(&h_span, kh - 1u, dh) || DYN_CKD_ADD(&h_eff, h_span, 1u)
        || DYN_CKD_MUL(&w_span, kw - 1u, dw) || DYN_CKD_ADD(&w_eff, w_span, 1u)
        || DYN_CKD_MUL(&hp2, ph, 2u) || DYN_CKD_ADD(&h_num, h_in, hp2) || h_num < h_eff
        || DYN_CKD_MUL(&wp2, pw, 2u) || DYN_CKD_ADD(&w_num, w_in, wp2) || w_num < w_eff)
        return JS_ThrowRangeError(ctx, "conv2d: dimensions overflow or kernel larger than padded input");
    size_t h_out = (h_num - h_eff) / sh + 1u;
    size_t w_out = (w_num - w_eff) / sw + 1u;
    size_t o_n = 0;
    if (DYN_CKD_MUL(&o_n, c_out, h_out) || DYN_CKD_MUL(&o_n, o_n, w_out))
        return JS_ThrowRangeError(ctx, "conv2d: output size overflows");

    DynTaView o, x, w, b = { 0 };
    int has_b = 0;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "conv2d", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "conv2d", "x", &x) < 0
        || dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_NO_SAB, "conv2d", "weight", &w) < 0
        || check_opt_f32(ctx, argv[3], "conv2d", "bias", &has_b, &b) < 0)
        return JS_EXCEPTION;
    if (o.n != o_n || x.n != x_n || w.n != w_n || (has_b && b.n != c_out))
        return JS_ThrowRangeError(ctx, "conv2d: buffer length mismatch");
    if (dyn_ta_overlap(&o, &x) || dyn_ta_overlap(&o, &w) || (has_b && dyn_ta_overlap(&o, &b)))
        return JS_ThrowRangeError(ctx, "conv2d: out must not overlap inputs");

    const tk_kern_t* kern = tk_kern_best();
    assert(kern);
    ConvStop cs = { ctx, 0u };
    tk_conv2d_t p = { (const float*)x.ptr, (const float*)w.ptr, has_b ? (const float*)b.ptr : NULL,
        (float*)o.ptr, c_in, h_in, w_in, c_out, kh, kw, sh, sw, ph, pw, dh, dw, groups, conv_stop_cb, &cs };
    size_t oh = 0, ow = 0;
    int rc = tk_conv2d(kern, &p, &oh, &ow);
    if (rc != TK_OK)
        return throw_tk_err(ctx, "conv2d", rc);
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_pool2d(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int is_max)
{
    static const char* const max_keys[] = { "c", "hIn", "wIn", "kh", "kw", "sh", "sw", "ph", "pw" };
    static const char* const avg_keys[] = { "c", "hIn", "wIn", "kh", "kw", "sh", "sw", "ph", "pw", "countIncludePad" };
    const char* fn = is_max ? "maxPool2d" : "avgPool2d";
    (void)this_val;
    if (argc != 3)
        return JS_ThrowTypeError(ctx, "%s: expected (out, x, opts)", fn);
    size_t c = 0, h_in = 0, w_in = 0, kh = 0, kw = 0, sh = 0, sw = 0, ph = 0, pw = 0;
    int cip = 0;
    if (req_opts_obj(ctx, argv[2], fn) < 0
        || dyn_opts_bag(ctx, argc, argv, 2, is_max ? max_keys : avg_keys, is_max ? (int)countof(max_keys) : (int)countof(avg_keys), fn) < 0
        || req_size(ctx, argv[2], "c", fn, 1, INT32_MAX, &c) < 0
        || req_size(ctx, argv[2], "hIn", fn, 1, INT32_MAX, &h_in) < 0
        || req_size(ctx, argv[2], "wIn", fn, 1, INT32_MAX, &w_in) < 0
        || req_size(ctx, argv[2], "kh", fn, 1, INT32_MAX, &kh) < 0
        || req_size(ctx, argv[2], "kw", fn, 1, INT32_MAX, &kw) < 0
        || opt_size(ctx, argv[2], "sh", fn, 1, INT32_MAX, kh, &sh) < 0
        || opt_size(ctx, argv[2], "sw", fn, 1, INT32_MAX, kw, &sw) < 0
        || opt_size(ctx, argv[2], "ph", fn, 0, INT32_MAX, 0, &ph) < 0
        || opt_size(ctx, argv[2], "pw", fn, 0, INT32_MAX, 0, &pw) < 0
        || (!is_max && dyn_opt_bool(ctx, argv[2], "countIncludePad", fn, &cip) < 0))
        return JS_EXCEPTION;
    size_t x_n = 0, hp2 = 0, wp2 = 0, h_num = 0, w_num = 0;
    if (DYN_CKD_MUL(&x_n, c, h_in) || DYN_CKD_MUL(&x_n, x_n, w_in)
        || DYN_CKD_MUL(&hp2, ph, 2u) || DYN_CKD_ADD(&h_num, h_in, hp2) || h_num < kh
        || DYN_CKD_MUL(&wp2, pw, 2u) || DYN_CKD_ADD(&w_num, w_in, wp2) || w_num < kw)
        return JS_ThrowRangeError(ctx, "%s: dimensions overflow or window larger than padded input", fn);
    size_t h_out = (h_num - kh) / sh + 1u;
    size_t w_out = (w_num - kw) / sw + 1u;
    size_t o_n = 0;
    if (DYN_CKD_MUL(&o_n, c, h_out) || DYN_CKD_MUL(&o_n, o_n, w_out))
        return JS_ThrowRangeError(ctx, "%s: output size overflows", fn);

    DynTaView o, x;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, fn, "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, fn, "x", &x) < 0)
        return JS_EXCEPTION;
    if (o.n != o_n || x.n != x_n)
        return JS_ThrowRangeError(ctx, "%s: buffer length mismatch", fn);
    if (dyn_ta_overlap(&o, &x))
        return JS_ThrowRangeError(ctx, "%s: out must not overlap x", fn);

    tk_pool2d_t p = { (const float*)x.ptr, (float*)o.ptr, c, h_in, w_in, kh, kw, sh, sw, ph, pw, is_max, cip };
    size_t oh = 0, ow = 0;
    int rc = tk_pool2d(&p, &oh, &ow);
    if (rc != TK_OK)
        return throw_tk_err(ctx, fn, rc);
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_max_pool2d(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return nn_op_pool2d(ctx, this_val, argc, argv, 1);
}

static JSValue nn_op_avg_pool2d(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return nn_op_pool2d(ctx, this_val, argc, argv, 0);
}

static JSValue nn_op_groupnorm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 8 || argc > 9)
        return JS_ThrowTypeError(ctx, "groupnorm: expected (out, x, gamma, beta, n, c, spatial, groups[, eps])");
    int64_t n_i = 0, c_i = 0, sp_i = 0, g_i = 0;
    float eps = 1e-5f;
    if (dyn_arg_int(ctx, argv[4], "groupnorm", "n", 0, INT32_MAX, &n_i) < 0
        || dyn_arg_int(ctx, argv[5], "groupnorm", "c", 1, INT32_MAX, &c_i) < 0
        || dyn_arg_int(ctx, argv[6], "groupnorm", "spatial", 0, INT32_MAX, &sp_i) < 0
        || dyn_arg_int(ctx, argv[7], "groupnorm", "groups", 1, INT32_MAX, &g_i) < 0)
        return JS_EXCEPTION;
    if (argc == 9 && !JS_IsUndefined(argv[8])) {
        double d = 0.0;
        if (dyn_arg_num(ctx, argv[8], "groupnorm", "eps", &d) < 0)
            return JS_EXCEPTION;
        float f = (float)d;
        if (!(f > 0.0f) || d > (double)FLT_MAX)
            return JS_ThrowRangeError(ctx, "groupnorm: eps must be in (0, FLT_MAX]");
        eps = f;
    }
    size_t n = (size_t)n_i, c = (size_t)c_i, spatial = (size_t)sp_i, groups = (size_t)g_i;
    if (c % groups != 0)
        return JS_ThrowRangeError(ctx, "groupnorm: c must be divisible by groups");
    size_t total = 0;
    if (DYN_CKD_MUL(&total, n, c) || DYN_CKD_MUL(&total, total, spatial))
        return JS_ThrowRangeError(ctx, "groupnorm: dimensions overflow");

    DynTaView o, x, g = { 0 }, b = { 0 };
    int has_g = 0, has_b = 0;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "groupnorm", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "groupnorm", "x", &x) < 0
        || check_opt_f32(ctx, argv[2], "groupnorm", "gamma", &has_g, &g) < 0
        || check_opt_f32(ctx, argv[3], "groupnorm", "beta", &has_b, &b) < 0)
        return JS_EXCEPTION;
    if (o.n != total || x.n != total || (has_g && g.n != c) || (has_b && b.n != c))
        return JS_ThrowRangeError(ctx, "groupnorm: buffer length mismatch");
    if ((dyn_ta_overlap(&o, &x) && o.base != x.base)
        || (has_g && dyn_ta_overlap(&o, &g)) || (has_b && dyn_ta_overlap(&o, &b)))
        return JS_ThrowRangeError(ctx, "groupnorm: illegal buffer overlap");
    if (n == 0 || spatial == 0)
        return JS_DupValue(ctx, argv[0]);
    int rc = tk_groupnorm((float*)o.ptr, (const float*)x.ptr,
        has_g ? (const float*)g.ptr : NULL, has_b ? (const float*)b.ptr : NULL,
        n, c, spatial, groups, eps);
    if (rc != TK_OK)
        return throw_tk_err(ctx, "groupnorm", rc);
    return JS_DupValue(ctx, argv[0]);
}

static const JSCFunctionListEntry nn_conv_funcs[] = {
    JS_CFUNC_DEF("conv1d", 5, nn_op_conv1d),
    JS_CFUNC_DEF("conv2d", 5, nn_op_conv2d),
    JS_CFUNC_DEF("maxPool2d", 3, nn_op_max_pool2d),
    JS_CFUNC_DEF("avgPool2d", 3, nn_op_avg_pool2d),
    JS_CFUNC_DEF("groupnorm", 8, nn_op_groupnorm),
};

int nn_conv_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, nn_conv_funcs, (int)countof(nn_conv_funcs));
}

int nn_conv_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, nn_conv_funcs, (int)countof(nn_conv_funcs));
}

#endif
