#include "audio-internal.h"
#include "dyna-arg.h"
#include "cutils.h"
#include "core/dyn-audiok.h"
#include "core/dyn-sigk.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_AUDIO)

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

int audio_stop_cb(void* arg)
{
    AudioStop* st = (AudioStop*)arg;
    if ((st->tick++ & 15u) != 0u)
        return 0;
    if (JS_CheckInterrupt(st->ctx)) {
        st->hit = 1;
        return 1;
    }
    return 0;
}

static int parse_win(JSContext* ctx, JSValueConst opts, const char* fn, int* out_win, double* out_beta)
{
    *out_win = DYN_SG_WIN_HANN;
    *out_beta = 14.0;
    JSValue wv = JS_GetPropertyStr(ctx, opts, "window");
    if (JS_IsException(wv))
        return -1;
    if (!JS_IsUndefined(wv)) {
        if (!JS_IsString(wv)) {
            JS_FreeValue(ctx, wv);
            JS_ThrowTypeError(ctx, "%s: window must be a string", fn);
            return -1;
        }
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, wv);
        JS_FreeValue(ctx, wv);
        if (!s)
            return -1;
        if ((slen == 6 && memcmp(s, "boxcar", 6) == 0) || (slen == 4 && memcmp(s, "rect", 4) == 0)) *out_win = DYN_SG_WIN_BOXCAR;
        else if (slen == 4 && memcmp(s, "hann", 4) == 0) *out_win = DYN_SG_WIN_HANN;
        else if (slen == 7 && memcmp(s, "hamming", 7) == 0) *out_win = DYN_SG_WIN_HAMMING;
        else if (slen == 8 && memcmp(s, "blackman", 8) == 0) *out_win = DYN_SG_WIN_BLACKMAN;
        else if (slen == 8 && memcmp(s, "bartlett", 8) == 0) *out_win = DYN_SG_WIN_BARTLETT;
        else if (slen == 6 && memcmp(s, "kaiser", 6) == 0) *out_win = DYN_SG_WIN_KAISER;
        else {
            JS_FreeCString(ctx, s);
            JS_ThrowRangeError(ctx, "%s: unknown window", fn);
            return -1;
        }
        JS_FreeCString(ctx, s);
    }
    JSValue bv = JS_GetPropertyStr(ctx, opts, "beta");
    if (JS_IsException(bv))
        return -1;
    if (!JS_IsUndefined(bv)) {
        double b = 0.0;
        int rc = dyn_arg_num(ctx, bv, fn, "beta", &b);
        JS_FreeValue(ctx, bv);
        if (rc < 0)
            return -1;
        if (b < 0.0 || b > 700.0) {
            JS_ThrowRangeError(ctx, "%s: beta must be in [0, 700]", fn);
            return -1;
        }
        *out_beta = b;
    }
    return 0;
}

int audio_opt_u32(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, uint32_t lo, uint32_t hi, uint32_t def, uint32_t* out)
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
    *out = (uint32_t)val;
    return 0;
}

int audio_opt_f64(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, double def, double* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    double val = 0.0;
    int rc = dyn_arg_num(ctx, v, fn, key, &val);
    JS_FreeValue(ctx, v);
    if (rc < 0)
        return -1;
    *out = val;
    return 0;
}

static int validate_mel_args(JSContext* ctx, const char* fn, double sr, double f_min, double f_max)
{
    if (!isfinite(sr) || sr <= 0.0) {
        JS_ThrowRangeError(ctx, "%s: sampleRate must be > 0", fn);
        return -1;
    }
    double nyq = sr * 0.5;
    if (!isfinite(f_min) || !isfinite(f_max) || f_min < 0.0 || f_max <= f_min || f_max > nyq * (1.0 + 1e-12)) {
        JS_ThrowRangeError(ctx, "%s: require 0 <= fMin < fMax <= sampleRate / 2", fn);
        return -1;
    }
    return 0;
}

JSValue audio_new_f32_arr(JSContext* ctx, size_t n, float** ptr_out)
{
    if (n > (size_t)INT32_MAX / sizeof(float))
        return JS_ThrowRangeError(ctx, "dyna:audio: output buffer too large");
    JSValue len = JS_NewFloat64(ctx, (double)n);
    JSValue arr = JS_NewTypedArray(ctx, 1, &len, JS_TYPED_ARRAY_FLOAT32);
    JS_FreeValue(ctx, len);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    if (n > 0u) {
        size_t off = 0, bytes = 0, bpe = 0, ab_sz = 0;
        JSValue buf = JS_GetTypedArrayBuffer(ctx, arr, &off, &bytes, &bpe);
        if (JS_IsException(buf)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        uint8_t* p = JS_GetArrayBuffer(ctx, &ab_sz, buf);
        JS_FreeValue(ctx, buf);
        if (!p || off > ab_sz || bytes > ab_sz - off) {
            JS_FreeValue(ctx, arr);
            return JS_ThrowInternalError(ctx, "dyna:audio: typed array alloc failed");
        }
        *ptr_out = (float*)(void*)(p + off);
    } else {
        *ptr_out = NULL;
    }
    return arr;
}

JSValue audio_throw_akf_err(JSContext* ctx, const char* fn, int rc, const AudioStop* st)
{
    if (st && st->hit)
        return JS_EXCEPTION;
    if (rc == AUDIOK_ERR_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    return JS_ThrowRangeError(ctx, "%s: invalid arguments or limit exceeded", fn);
}

static JSValue af_stft(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "nFft", "hop", "window", "beta", "center" };
    (void)this_val;
    if (argc < 1 || argc > 2)
        return JS_ThrowTypeError(ctx, "stft: expected (signal[, opts])");
    audiok_stft_opts_t o = { 512u, 128u, DYN_SG_WIN_HANN, 14.0, 1 };
    if (argc == 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (dyn_opts_bag(ctx, argc, argv, 1, keys, (int)countof(keys), "stft") < 0
            || audio_opt_u32(ctx, argv[1], "nFft", "stft", 2u, AUDIOK_MAX_FFT, 512u, &o.n_fft) < 0
            || audio_opt_u32(ctx, argv[1], "hop", "stft", 1u, AUDIOK_MAX_FFT, o.n_fft / 4u ? o.n_fft / 4u : 1u, &o.hop) < 0
            || parse_win(ctx, argv[1], "stft", &o.window, &o.beta) < 0
            || dyn_opt_bool(ctx, argv[1], "center", "stft", &o.center) < 0)
            return JS_EXCEPTION;
    }
    DynTaView x;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "stft", "signal", &x) < 0)
        return JS_EXCEPTION;
    size_t n_frames = audiok_stft_frames(x.n, o.n_fft, o.hop, o.center);
    size_t n_bins = (size_t)(o.n_fft / 2u) + 1u;
    size_t total = 0;
    if (DYN_CKD_MUL(&total, n_frames, n_bins))
        return JS_ThrowRangeError(ctx, "stft: output size overflows");
    float *re_p = NULL, *im_p = NULL;
    JSValue re_arr = audio_new_f32_arr(ctx, total, &re_p);
    if (JS_IsException(re_arr))
        return JS_EXCEPTION;
    JSValue im_arr = audio_new_f32_arr(ctx, total, &im_p);
    if (JS_IsException(im_arr)) {
        JS_FreeValue(ctx, re_arr);
        return JS_EXCEPTION;
    }
    AudioStop st = { ctx, 0u, 0 };
    size_t got = 0;
    int rc = audiok_stft((const float*)x.ptr, x.n, &o, re_p, im_p, &got, audio_stop_cb, &st);
    if (rc != AUDIOK_OK) {
        JS_FreeValue(ctx, re_arr);
        JS_FreeValue(ctx, im_arr);
        return audio_throw_akf_err(ctx, "stft", rc, &st);
    }
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, re_arr);
        JS_FreeValue(ctx, im_arr);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "re", re_arr, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, im_arr);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "im", im_arr, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "frames", JS_NewFloat64(ctx, (double)got), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "bins", JS_NewFloat64(ctx, (double)n_bins), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static JSValue af_istft(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "nFft", "hop", "window", "beta", "center", "length" };
    (void)this_val;
    if (argc < 3 || argc > 4)
        return JS_ThrowTypeError(ctx, "istft: expected (re, im, frames[, opts])");
    int64_t frames_i = 0;
    if (dyn_arg_int(ctx, argv[2], "istft", "frames", 0, INT32_MAX, &frames_i) < 0)
        return JS_EXCEPTION;
    audiok_stft_opts_t o = { 512u, 128u, DYN_SG_WIN_HANN, 14.0, 1 };
    uint32_t length = 0u, has_len = 0u;
    if (argc == 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        if (dyn_opts_bag(ctx, argc, argv, 3, keys, (int)countof(keys), "istft") < 0
            || audio_opt_u32(ctx, argv[3], "nFft", "istft", 2u, AUDIOK_MAX_FFT, 512u, &o.n_fft) < 0
            || audio_opt_u32(ctx, argv[3], "hop", "istft", 1u, AUDIOK_MAX_FFT, o.n_fft / 4u ? o.n_fft / 4u : 1u, &o.hop) < 0
            || parse_win(ctx, argv[3], "istft", &o.window, &o.beta) < 0
            || dyn_opt_bool(ctx, argv[3], "center", "istft", &o.center) < 0)
            return JS_EXCEPTION;
        JSValue lv = JS_GetPropertyStr(ctx, argv[3], "length");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(lv)) {
            int64_t l = 0;
            int lrc = dyn_arg_int(ctx, lv, "istft", "length", 0, INT32_MAX, &l);
            JS_FreeValue(ctx, lv);
            if (lrc < 0)
                return JS_EXCEPTION;
            length = (uint32_t)l;
            has_len = 1u;
        }
    }
    DynTaView re, im;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "istft", "re", &re) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "istft", "im", &im) < 0)
        return JS_EXCEPTION;
    size_t n_frames = (size_t)frames_i;
    size_t n_bins = (size_t)(o.n_fft / 2u) + 1u;
    size_t need = 0;
    if (DYN_CKD_MUL(&need, n_frames, n_bins))
        return JS_ThrowRangeError(ctx, "istft: input size overflows");
    if (re.n != need || im.n != need)
        return JS_ThrowRangeError(ctx, "istft: re/im length must equal frames * (nFft / 2 + 1)");
    size_t out_len = 0;
    if (has_len) {
        out_len = (size_t)length;
    } else if (n_frames > 0u) {
        size_t full = 0;
        if (DYN_CKD_MUL(&full, n_frames - 1u, (size_t)o.hop) || DYN_CKD_ADD(&full, full, (size_t)o.n_fft))
            return JS_ThrowRangeError(ctx, "istft: output length overflows");
        size_t trim = o.center ? ((size_t)(o.n_fft / 2u) * 2u) : 0u;
        out_len = full > trim ? full - trim : 0u;
    }
    float* out_p = NULL;
    JSValue out_arr = audio_new_f32_arr(ctx, out_len, &out_p);
    if (JS_IsException(out_arr))
        return JS_EXCEPTION;
    AudioStop st = { ctx, 0u, 0 };
    int rc = audiok_istft((const float*)re.ptr, (const float*)im.ptr, n_frames, &o, out_p, out_len, audio_stop_cb, &st);
    if (rc != AUDIOK_OK) {
        JS_FreeValue(ctx, out_arr);
        return audio_throw_akf_err(ctx, "istft", rc, &st);
    }
    return out_arr;
}

static JSValue af_mel_fb(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "fMin", "fMax", "slaneyNorm" };
    (void)this_val;
    if (argc < 3 || argc > 4)
        return JS_ThrowTypeError(ctx, "melFilterbank: expected (sampleRate, nFft, nMels[, opts])");
    double sr = 0.0;
    int64_t n_fft_i = 0, n_mels_i = 0;
    if (dyn_arg_num(ctx, argv[0], "melFilterbank", "sampleRate", &sr) < 0
        || dyn_arg_int(ctx, argv[1], "melFilterbank", "nFft", 2, AUDIOK_MAX_FFT, &n_fft_i) < 0
        || dyn_arg_int(ctx, argv[2], "melFilterbank", "nMels", 1, AUDIOK_MAX_MELS, &n_mels_i) < 0)
        return JS_EXCEPTION;
    double f_min = 0.0, f_max = sr * 0.5;
    int slaney = 0;
    if (argc == 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        if (dyn_opts_bag(ctx, argc, argv, 3, keys, (int)countof(keys), "melFilterbank") < 0
            || audio_opt_f64(ctx, argv[3], "fMin", "melFilterbank", 0.0, &f_min) < 0
            || audio_opt_f64(ctx, argv[3], "fMax", "melFilterbank", sr * 0.5, &f_max) < 0
            || dyn_opt_bool(ctx, argv[3], "slaneyNorm", "melFilterbank", &slaney) < 0)
            return JS_EXCEPTION;
    }
    if (validate_mel_args(ctx, "melFilterbank", sr, f_min, f_max) < 0)
        return JS_EXCEPTION;
    size_t n_bins = (size_t)((uint32_t)n_fft_i / 2u) + 1u;
    size_t total = (size_t)n_mels_i * n_bins;
    float* p = NULL;
    JSValue arr = audio_new_f32_arr(ctx, total, &p);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    int rc = audiok_mel_filterbank(sr, (uint32_t)n_fft_i, (uint32_t)n_mels_i, f_min, f_max, slaney, p);
    if (rc != AUDIOK_OK) {
        JS_FreeValue(ctx, arr);
        return audio_throw_akf_err(ctx, "melFilterbank", rc, NULL);
    }
    return arr;
}

static JSValue af_mel_spec(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = {
        "nFft", "hop", "nMels", "fMin", "fMax", "power", "window", "beta", "center", "log", "slaneyNorm"
    };
    (void)this_val;
    if (argc < 2 || argc > 3)
        return JS_ThrowTypeError(ctx, "melSpectrogram: expected (signal, sampleRate[, opts])");
    double sr = 0.0;
    if (dyn_arg_num(ctx, argv[1], "melSpectrogram", "sampleRate", &sr) < 0)
        return JS_EXCEPTION;
    audiok_mel_opts_t o = { sr, 512u, 128u, 80u, 0.0, sr * 0.5, 2.0, DYN_SG_WIN_HANN, 14.0, 1, 1, 0 };
    if (argc == 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        if (dyn_opts_bag(ctx, argc, argv, 2, keys, (int)countof(keys), "melSpectrogram") < 0
            || audio_opt_u32(ctx, argv[2], "nFft", "melSpectrogram", 2u, AUDIOK_MAX_FFT, 512u, &o.n_fft) < 0
            || audio_opt_u32(ctx, argv[2], "hop", "melSpectrogram", 1u, AUDIOK_MAX_FFT, o.n_fft / 4u ? o.n_fft / 4u : 1u, &o.hop) < 0
            || audio_opt_u32(ctx, argv[2], "nMels", "melSpectrogram", 1u, AUDIOK_MAX_MELS, 80u, &o.n_mels) < 0
            || audio_opt_f64(ctx, argv[2], "fMin", "melSpectrogram", 0.0, &o.f_min) < 0
            || audio_opt_f64(ctx, argv[2], "fMax", "melSpectrogram", sr * 0.5, &o.f_max) < 0
            || audio_opt_f64(ctx, argv[2], "power", "melSpectrogram", 2.0, &o.power) < 0
            || parse_win(ctx, argv[2], "melSpectrogram", &o.window, &o.beta) < 0
            || dyn_opt_bool(ctx, argv[2], "center", "melSpectrogram", &o.center) < 0
            || dyn_opt_bool(ctx, argv[2], "log", "melSpectrogram", &o.log_mel) < 0
            || dyn_opt_bool(ctx, argv[2], "slaneyNorm", "melSpectrogram", &o.slaney_norm) < 0)
            return JS_EXCEPTION;
    }
    if (validate_mel_args(ctx, "melSpectrogram", sr, o.f_min, o.f_max) < 0)
        return JS_EXCEPTION;
    if (!isfinite(o.power) || o.power <= 0.0)
        return JS_ThrowRangeError(ctx, "melSpectrogram: power must be > 0");
    DynTaView x;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "melSpectrogram", "signal", &x) < 0)
        return JS_EXCEPTION;
    size_t n_frames = audiok_stft_frames(x.n, o.n_fft, o.hop, o.center);
    size_t total = 0;
    if (DYN_CKD_MUL(&total, n_frames, (size_t)o.n_mels))
        return JS_ThrowRangeError(ctx, "melSpectrogram: output size overflows");
    float* p = NULL;
    JSValue data = audio_new_f32_arr(ctx, total, &p);
    if (JS_IsException(data))
        return JS_EXCEPTION;
    AudioStop st = { ctx, 0u, 0 };
    size_t got = 0;
    int rc = audiok_mel_spectrogram((const float*)x.ptr, x.n, &o, p, &got, audio_stop_cb, &st);
    if (rc != AUDIOK_OK) {
        JS_FreeValue(ctx, data);
        return audio_throw_akf_err(ctx, "melSpectrogram", rc, &st);
    }
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, data);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "data", data, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "frames", JS_NewFloat64(ctx, (double)got), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "nMels", JS_NewFloat64(ctx, (double)o.n_mels), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static JSValue af_mfcc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "mfcc: expected (logMel, frames, nMels, nMfcc)");
    int64_t frames_i = 0, n_mels_i = 0, n_mfcc_i = 0;
    if (dyn_arg_int(ctx, argv[1], "mfcc", "frames", 0, INT32_MAX, &frames_i) < 0
        || dyn_arg_int(ctx, argv[2], "mfcc", "nMels", 1, AUDIOK_MAX_MELS, &n_mels_i) < 0
        || dyn_arg_int(ctx, argv[3], "mfcc", "nMfcc", 1, n_mels_i, &n_mfcc_i) < 0)
        return JS_EXCEPTION;
    DynTaView m;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "mfcc", "logMel", &m) < 0)
        return JS_EXCEPTION;
    size_t n_frames = (size_t)frames_i;
    size_t in_n = 0, out_n = 0;
    if (DYN_CKD_MUL(&in_n, n_frames, (size_t)n_mels_i) || DYN_CKD_MUL(&out_n, n_frames, (size_t)n_mfcc_i))
        return JS_ThrowRangeError(ctx, "mfcc: size overflows");
    if (m.n != in_n)
        return JS_ThrowRangeError(ctx, "mfcc: logMel length must equal frames * nMels");
    float* p = NULL;
    JSValue arr = audio_new_f32_arr(ctx, out_n, &p);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    AudioStop st = { ctx, 0u, 0 };
    int rc = audiok_mfcc((const float*)m.ptr, n_frames, (uint32_t)n_mels_i, (uint32_t)n_mfcc_i, p, audio_stop_cb, &st);
    if (rc != AUDIOK_OK) {
        JS_FreeValue(ctx, arr);
        return audio_throw_akf_err(ctx, "mfcc", rc, &st);
    }
    return arr;
}

static const JSCFunctionListEntry audio_feat_funcs[] = {
    JS_CFUNC_DEF("stft", 1, af_stft),
    JS_CFUNC_DEF("istft", 3, af_istft),
    JS_CFUNC_DEF("melFilterbank", 3, af_mel_fb),
    JS_CFUNC_DEF("melSpectrogram", 2, af_mel_spec),
    JS_CFUNC_DEF("mfcc", 4, af_mfcc),
};

int audio_feat_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, audio_feat_funcs, (int)countof(audio_feat_funcs));
}

int audio_feat_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, audio_feat_funcs, (int)countof(audio_feat_funcs));
}

#endif
