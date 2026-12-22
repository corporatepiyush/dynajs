#include "audio-internal.h"
#include "dyna-arg.h"
#include "cutils.h"
#include "core/dyn-audiok.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_AUDIO)

#include <float.h>
#include <limits.h>
#include <math.h>

static JSValue ad_spectral_desc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "rolloff" };
    static const char* const names[6] = { "centroid", "bandwidth", "rolloff", "flatness", "flux", "crest" };
    (void)this_val;
    if (argc < 4 || argc > 5)
        return JS_ThrowTypeError(ctx, "spectralDescriptors: expected (mag, frames, nFft, sampleRate[, opts])");
    int64_t frames_i = 0, n_fft_i = 0;
    double sr = 0.0, rolloff = 0.85;
    if (dyn_arg_int(ctx, argv[1], "spectralDescriptors", "frames", 0, INT32_MAX, &frames_i) < 0
        || dyn_arg_int(ctx, argv[2], "spectralDescriptors", "nFft", 2, AUDIOK_MAX_FFT, &n_fft_i) < 0
        || dyn_arg_num(ctx, argv[3], "spectralDescriptors", "sampleRate", &sr) < 0)
        return JS_EXCEPTION;
    if (!isfinite(sr) || !(sr > 0.0) || sr > (double)FLT_MAX || !(sr / (double)n_fft_i > 0.0))
        return JS_ThrowRangeError(ctx, "spectralDescriptors: sampleRate must be in (0, FLT_MAX] with sampleRate / nFft > 0");
    if (argc == 5 && !JS_IsUndefined(argv[4]) && !JS_IsNull(argv[4])) {
        if (dyn_opts_bag(ctx, argc, argv, 4, keys, (int)countof(keys), "spectralDescriptors") < 0
            || audio_opt_f64(ctx, argv[4], "rolloff", "spectralDescriptors", 0.85, &rolloff) < 0)
            return JS_EXCEPTION;
    }
    if (!isfinite(rolloff) || !(rolloff > 0.0) || !(rolloff < 1.0))
        return JS_ThrowRangeError(ctx, "spectralDescriptors: rolloff must be finite and in (0, 1)");

    DynTaView mag;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "spectralDescriptors", "mag", &mag) < 0)
        return JS_EXCEPTION;
    size_t nf = (size_t)frames_i;
    size_t n_bins = (size_t)((uint32_t)n_fft_i / 2u) + 1u;
    size_t need = 0;
    if (DYN_CKD_MUL(&need, nf, n_bins))
        return JS_ThrowRangeError(ctx, "spectralDescriptors: input size overflows");
    if (mag.n != need)
        return JS_ThrowRangeError(ctx, "spectralDescriptors: mag length must equal frames * (nFft / 2 + 1)");

    JSValue arrs[6];
    float* ptrs[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
    for (int i = 0; i < 6; i++) {
        arrs[i] = audio_new_f32_arr(ctx, nf, &ptrs[i]);
        if (JS_IsException(arrs[i])) {
            for (int j = 0; j < i; j++)
                JS_FreeValue(ctx, arrs[j]);
            return JS_EXCEPTION;
        }
    }
    audiok_spectral_desc_out_t out = { ptrs[0], ptrs[1], ptrs[2], ptrs[3], ptrs[4], ptrs[5] };
    AudioStop st = { ctx, 0u, 0 };
    int rc = audiok_spectral_desc((const float*)mag.ptr, nf, (uint32_t)n_fft_i, sr, rolloff, &out, audio_stop_cb, &st);
    if (rc != AUDIOK_OK) {
        for (int i = 0; i < 6; i++)
            JS_FreeValue(ctx, arrs[i]);
        return audio_throw_akf_err(ctx, "spectralDescriptors", rc, &st);
    }
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        for (int i = 0; i < 6; i++)
            JS_FreeValue(ctx, arrs[i]);
        return JS_EXCEPTION;
    }
    for (int i = 0; i < 6; i++) {
        if (JS_DefinePropertyValueStr(ctx, res, names[i], arrs[i], JS_PROP_C_W_E) < 0) {
            for (int j = i + 1; j < 6; j++)
                JS_FreeValue(ctx, arrs[j]);
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
    }
    return res;
}

static JSValue ad_zcr(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "frameLen", "hop", "center" };
    (void)this_val;
    if (argc < 1 || argc > 2)
        return JS_ThrowTypeError(ctx, "zeroCrossingRate: expected (signal[, opts])");
    uint32_t frame_len = 512u, hop = 128u;
    int center = 1;
    if (argc == 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (dyn_opts_bag(ctx, argc, argv, 1, keys, (int)countof(keys), "zeroCrossingRate") < 0
            || audio_opt_u32(ctx, argv[1], "frameLen", "zeroCrossingRate", 2u, AUDIOK_MAX_FFT, 512u, &frame_len) < 0
            || audio_opt_u32(ctx, argv[1], "hop", "zeroCrossingRate", 1u, AUDIOK_MAX_FFT, frame_len / 4u ? frame_len / 4u : 1u, &hop) < 0
            || dyn_opt_bool(ctx, argv[1], "center", "zeroCrossingRate", &center) < 0)
            return JS_EXCEPTION;
    }
    DynTaView x;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "zeroCrossingRate", "signal", &x) < 0)
        return JS_EXCEPTION;
    size_t nf = audiok_stft_frames(x.n, frame_len, hop, center);
    float* p = NULL;
    JSValue arr = audio_new_f32_arr(ctx, nf, &p);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    AudioStop st = { ctx, 0u, 0 };
    size_t got = 0;
    int rc = audiok_zcr((const float*)x.ptr, x.n, frame_len, hop, center, p, &got, audio_stop_cb, &st);
    if (rc != AUDIOK_OK || got != nf) {
        JS_FreeValue(ctx, arr);
        return audio_throw_akf_err(ctx, "zeroCrossingRate", rc, &st);
    }
    return arr;
}

static JSValue ad_yin(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "frameLen", "hop", "fMin", "fMax", "threshold", "center" };
    (void)this_val;
    if (argc < 2 || argc > 3)
        return JS_ThrowTypeError(ctx, "yinPitch: expected (signal, sampleRate[, opts])");
    double sr = 0.0;
    if (dyn_arg_num(ctx, argv[1], "yinPitch", "sampleRate", &sr) < 0)
        return JS_EXCEPTION;
    if (!isfinite(sr) || !(sr > 0.0) || sr > (double)FLT_MAX)
        return JS_ThrowRangeError(ctx, "yinPitch: sampleRate must be in (0, FLT_MAX]");
    double def_fmax = sr * 0.25 < 2000.0 ? sr * 0.25 : 2000.0;
    audiok_yin_opts_t o = { sr, 1024u, 256u, 50.0, def_fmax, 0.15, 1 };
    if (argc == 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        if (dyn_opts_bag(ctx, argc, argv, 2, keys, (int)countof(keys), "yinPitch") < 0
            || audio_opt_u32(ctx, argv[2], "frameLen", "yinPitch", 16u, AUDIOK_MAX_FFT, 1024u, &o.frame_len) < 0
            || audio_opt_u32(ctx, argv[2], "hop", "yinPitch", 1u, AUDIOK_MAX_FFT, o.frame_len / 4u ? o.frame_len / 4u : 1u, &o.hop) < 0
            || audio_opt_f64(ctx, argv[2], "fMin", "yinPitch", 50.0, &o.f_min) < 0
            || audio_opt_f64(ctx, argv[2], "fMax", "yinPitch", def_fmax, &o.f_max) < 0
            || audio_opt_f64(ctx, argv[2], "threshold", "yinPitch", 0.15, &o.threshold) < 0
            || dyn_opt_bool(ctx, argv[2], "center", "yinPitch", &o.center) < 0)
            return JS_EXCEPTION;
    }
    if (!isfinite(o.f_min) || !isfinite(o.f_max) || !(o.f_min > 0.0) || !(o.f_max > o.f_min) || o.f_max > sr * 0.5)
        return JS_ThrowRangeError(ctx, "yinPitch: require 0 < fMin < fMax <= sampleRate / 2");
    if (!isfinite(o.threshold) || !(o.threshold > 0.0) || !(o.threshold < 1.0))
        return JS_ThrowRangeError(ctx, "yinPitch: threshold must be finite and in (0, 1)");
    double raw_min = floor(sr / o.f_max), raw_max = ceil(sr / o.f_min);
    size_t half = (size_t)(o.frame_len / 2u);
    size_t tau_min = raw_min < 2.0 ? 2u : (raw_min > (double)half ? half : (size_t)raw_min);
    size_t tau_max = raw_max > (double)half ? half : (raw_max < 2.0 ? 2u : (size_t)raw_max);
    if (tau_min >= tau_max)
        return JS_ThrowRangeError(ctx, "yinPitch: frameLen is too short for the requested fMin/fMax range");

    DynTaView x;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "yinPitch", "signal", &x) < 0)
        return JS_EXCEPTION;
    size_t nf = audiok_stft_frames(x.n, o.frame_len, o.hop, o.center);
    float *f0_p = NULL, *ap_p = NULL;
    JSValue f0_arr = audio_new_f32_arr(ctx, nf, &f0_p);
    if (JS_IsException(f0_arr))
        return JS_EXCEPTION;
    JSValue ap_arr = audio_new_f32_arr(ctx, nf, &ap_p);
    if (JS_IsException(ap_arr)) {
        JS_FreeValue(ctx, f0_arr);
        return JS_EXCEPTION;
    }
    AudioStop st = { ctx, 0u, 0 };
    size_t got = 0;
    int rc = audiok_yin_pitch((const float*)x.ptr, x.n, &o, f0_p, ap_p, &got, audio_stop_cb, &st);
    if (rc != AUDIOK_OK || got != nf) {
        JS_FreeValue(ctx, f0_arr);
        JS_FreeValue(ctx, ap_arr);
        return audio_throw_akf_err(ctx, "yinPitch", rc, &st);
    }
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, f0_arr);
        JS_FreeValue(ctx, ap_arr);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "f0", f0_arr, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, ap_arr);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "aperiodicity", ap_arr, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "frames", JS_NewFloat64(ctx, (double)got), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static JSValue ad_lpc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc != 2)
        return JS_ThrowTypeError(ctx, "lpc: expected (signal, order)");
    int64_t order_i = 0;
    if (dyn_arg_int(ctx, argv[1], "lpc", "order", 1, AUDIOK_MAX_LPC_ORDER, &order_i) < 0)
        return JS_EXCEPTION;
    DynTaView x;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "lpc", "signal", &x) < 0)
        return JS_EXCEPTION;
    uint32_t order = (uint32_t)order_i;
    if (x.n <= (size_t)order)
        return JS_ThrowRangeError(ctx, "lpc: signal length must be > order");
    float *a_p = NULL, *k_p = NULL;
    JSValue a_arr = audio_new_f32_arr(ctx, (size_t)order + 1u, &a_p);
    if (JS_IsException(a_arr))
        return JS_EXCEPTION;
    JSValue k_arr = audio_new_f32_arr(ctx, (size_t)order, &k_p);
    if (JS_IsException(k_arr)) {
        JS_FreeValue(ctx, a_arr);
        return JS_EXCEPTION;
    }
    AudioStop st = { ctx, 0u, 0 };
    double err = 0.0;
    int rc = audiok_lpc((const float*)x.ptr, x.n, order, a_p, k_p, &err, audio_stop_cb, &st);
    if (rc != AUDIOK_OK) {
        JS_FreeValue(ctx, a_arr);
        JS_FreeValue(ctx, k_arr);
        if (st.hit)
            return JS_EXCEPTION;
        return JS_ThrowRangeError(ctx, "lpc: signal must contain only finite values");
    }
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, a_arr);
        JS_FreeValue(ctx, k_arr);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "coeffs", a_arr, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, k_arr);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "reflection", k_arr, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "error", JS_NewFloat64(ctx, err), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static const JSCFunctionListEntry audio_desc_funcs[] = {
    JS_CFUNC_DEF("spectralDescriptors", 4, ad_spectral_desc),
    JS_CFUNC_DEF("zeroCrossingRate", 1, ad_zcr),
    JS_CFUNC_DEF("yinPitch", 2, ad_yin),
    JS_CFUNC_DEF("lpc", 2, ad_lpc),
};

int audio_desc_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, audio_desc_funcs, (int)countof(audio_desc_funcs));
}

int audio_desc_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, audio_desc_funcs, (int)countof(audio_desc_funcs));
}

#endif
