#include "dyna-nat.h"
#include "dyna-class.h"
#include "cutils.h"
#include "core/dyn-audiok.h"
#include "core/dyn-harden.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_AUDIO)

static JSClassID dyna_rs_cid = 0;
static JSClassID dyna_dev_cid = 0;

typedef struct {
    audiok_resampler_t* rs;
    uint32_t channels;
} JsResampler;

typedef struct {
    audiok_dev_t* dev;
    int wake_rd;
    int wake_wr;
    uint32_t channels;
} JsAudioDevice;

static void rs_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    JsResampler* r = (JsResampler*)JS_GetOpaque(val, dyna_rs_cid);
    if (r) {
        JS_SetOpaque(val, NULL);
        audiok_resampler_destroy(r->rs);
        free(r);
    }
}

static void dev_rt_wakeup(void* ud)
{
    JsAudioDevice* d = (JsAudioDevice*)ud;
    if (d && d->wake_wr >= 0) {
        uint8_t b = 1;
        ssize_t r = write(d->wake_wr, &b, 1);
        (void)r;
    }
}

static void dev_close_pipes(JsAudioDevice* d)
{
    if (d->wake_rd >= 0) { close(d->wake_rd); d->wake_rd = -1; }
    if (d->wake_wr >= 0) { close(d->wake_wr); d->wake_wr = -1; }
}

static void dev_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    JsAudioDevice* d = (JsAudioDevice*)JS_GetOpaque(val, dyna_dev_cid);
    if (d) {
        JS_SetOpaque(val, NULL);
        audiok_dev_close(d->dev);
        dev_close_pipes(d);
        free(d);
    }
}

static JSClassDef dyna_rs_class = { "Resampler", .finalizer = rs_finalizer };
static JSClassDef dyna_dev_class = { "AudioDevice", .finalizer = dev_finalizer };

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

static JSValue throw_ak_err(JSContext* ctx, int rc, const char* op)
{
    switch (rc) {
    case AUDIOK_ERR_NOMEM:       return JS_ThrowOutOfMemory(ctx);
    case AUDIOK_ERR_LIMIT:       return JS_ThrowRangeError(ctx, "dyna:audio: %s: limit exceeded", op);
    case AUDIOK_ERR_INVAL:       return JS_ThrowRangeError(ctx, "dyna:audio: %s: invalid argument", op);
    case AUDIOK_ERR_UNSUPPORTED: return JS_ThrowTypeError(ctx, "dyna:audio: %s: unsupported codec or format", op);
    case AUDIOK_ERR_DEVICE:      return JS_ThrowTypeError(ctx, "dyna:audio: %s: audio device error", op);
    default:                     return JS_ThrowTypeError(ctx, "dyna:audio: %s: corrupt or unrecognized audio stream", op);
    }
}

static JSValue u8_take(JSContext* ctx, uint8_t* p, size_t n)
{
    JSValue ab = dyn_nat_ab_take(ctx, p, n);
    if (JS_IsException(ab)) return ab;
    JSValueConst args[3] = { ab, JS_UNDEFINED, JS_UNDEFINED };
    JSValue u8 = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return u8;
}

static JSValue f32_take(JSContext* ctx, float* p, size_t nfloats)
{
    if (nfloats == 0) {
        free(p);
        JSValue arg = JS_NewInt64(ctx, 0);
        return JS_NewTypedArray(ctx, 1, &arg, JS_TYPED_ARRAY_FLOAT32);
    }
    JSValue ab = dyn_nat_ab_take(ctx, p, nfloats * sizeof(float));
    if (JS_IsException(ab)) return ab;
    JSValueConst args[3] = { ab, JS_UNDEFINED, JS_UNDEFINED };
    JSValue f32 = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_FLOAT32);
    JS_FreeValue(ctx, ab);
    return f32;
}

static int read_u8_view(JSContext* ctx, JSValueConst val, const char* who,
                        uint8_t** out_buf, size_t* out_len)
{
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vt = -1;
    int vr = JS_GetViewInfo(ctx, val, &ab, &doff, &dlen, &vt);
    if (vr < 0) return -1;
    if (vr == 0) {
        JS_ThrowTypeError(ctx, "%s: expected Uint8Array", who);
        return -1;
    }
    JS_FreeValue(ctx, ab);
    size_t boff = 0, blen = 0, bpe = 0, sz = 0;
    ab = JS_GetTypedArrayBuffer(ctx, val, &boff, &blen, &bpe);
    if (JS_IsException(ab)) {
        uint8_t* p = JS_GetArrayBuffer(ctx, &sz, val);
        if (!p || sz == 0) {
            if (!p) return -1;
            JS_ThrowRangeError(ctx, "%s: input must not be empty", who);
            return -1;
        }
        uint8_t* cp = (uint8_t*)malloc(sz);
        if (!cp) { JS_ThrowOutOfMemory(ctx); return -1; }
        memcpy(cp, p, sz);
        *out_buf = cp;
        *out_len = sz;
        return 0;
    }
    uint8_t* p = JS_GetArrayBuffer(ctx, &sz, ab);
    JS_FreeValue(ctx, ab);
    if (!p || boff + blen > sz || blen == 0) {
        JS_ThrowRangeError(ctx, "%s: detached or empty buffer", who);
        return -1;
    }
    uint8_t* cp = (uint8_t*)malloc(blen);
    if (!cp) { JS_ThrowOutOfMemory(ctx); return -1; }
    memcpy(cp, p + boff, blen);
    *out_buf = cp;
    *out_len = blen;
    return 0;
}

static int read_f32_view(JSContext* ctx, JSValueConst val, const char* who,
                         float** out_buf, size_t* out_len)
{
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vt = -1;
    int vr = JS_GetViewInfo(ctx, val, &ab, &doff, &dlen, &vt);
    if (vr < 0) return -1;
    if (vr == 0 || vt != JS_TYPED_ARRAY_FLOAT32) {
        if (vr > 0) JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "%s: expected Float32Array", who);
        return -1;
    }
    JS_FreeValue(ctx, ab);
    size_t boff = 0, blen = 0, bpe = 0, sz = 0;
    ab = JS_GetTypedArrayBuffer(ctx, val, &boff, &blen, &bpe);
    if (JS_IsException(ab)) return -1;
    uint8_t* p = JS_GetArrayBuffer(ctx, &sz, ab);
    JS_FreeValue(ctx, ab);
    if (!p || boff + blen > sz) {
        JS_ThrowRangeError(ctx, "%s: detached Float32Array", who);
        return -1;
    }
    size_t nf = blen / sizeof(float);
    float* cp = (float*)calloc(nf > 0 ? nf : 1u, sizeof(float));
    if (!cp) { JS_ThrowOutOfMemory(ctx); return -1; }
    if (nf > 0) memcpy(cp, p + boff, nf * sizeof(float));
    *out_buf = cp;
    *out_len = nf;
    return 0;
}

static int borrow_f32_view(JSContext* ctx, JSValueConst val, const char* who,
                           const float** out_ptr, size_t* out_len)
{
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vt = -1;
    int vr = JS_GetViewInfo(ctx, val, &ab, &doff, &dlen, &vt);
    if (vr < 0) return -1;
    if (vr == 0 || vt != JS_TYPED_ARRAY_FLOAT32) {
        if (vr > 0) JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "%s: expected Float32Array", who);
        return -1;
    }
    JS_FreeValue(ctx, ab);
    size_t boff = 0, blen = 0, bpe = 0, sz = 0;
    ab = JS_GetTypedArrayBuffer(ctx, val, &boff, &blen, &bpe);
    if (JS_IsException(ab)) return -1;
    uint8_t* p = JS_GetArrayBuffer(ctx, &sz, ab);
    JS_FreeValue(ctx, ab);
    if (!p || boff + blen > sz) {
        JS_ThrowRangeError(ctx, "%s: detached Float32Array", who);
        return -1;
    }
    *out_ptr = (const float*)(const void*)(p + boff);
    *out_len = blen / sizeof(float);
    return 0;
}

static int parse_resample_opts(JSContext* ctx, JSValueConst v, audiok_resample_opts_t* ro)
{
    static const char* const r_keys[] = { "tapsPerPhase", "numPhases", "cutoffScale", "stopbandDb" };
    memset(ro, 0, sizeof(*ro));
    if (JS_IsUndefined(v)) return 0;
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "dyna:audio: resample options must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, v, r_keys, 4) < 0) return -1;
    JSValue vt = JS_GetPropertyStr(ctx, v, "tapsPerPhase");
    if (JS_IsException(vt)) return -1;
    if (!JS_IsUndefined(vt)) {
        int32_t x = 0;
        if (JS_ToInt32(ctx, &x, vt) < 0) { JS_FreeValue(ctx, vt); return -1; }
        if (x < 4 || x > 128) { JS_FreeValue(ctx, vt); JS_ThrowRangeError(ctx, "dyna:audio: tapsPerPhase must be 4..128"); return -1; }
        ro->taps_per_phase = (uint32_t)x;
    }
    JS_FreeValue(ctx, vt);
    JSValue vp = JS_GetPropertyStr(ctx, v, "numPhases");
    if (JS_IsException(vp)) return -1;
    if (!JS_IsUndefined(vp)) {
        int32_t x = 0;
        if (JS_ToInt32(ctx, &x, vp) < 0) { JS_FreeValue(ctx, vp); return -1; }
        if (x < 16 || x > 1024) { JS_FreeValue(ctx, vp); JS_ThrowRangeError(ctx, "dyna:audio: numPhases must be 16..1024"); return -1; }
        ro->num_phases = (uint32_t)x;
    }
    JS_FreeValue(ctx, vp);
    JSValue vc = JS_GetPropertyStr(ctx, v, "cutoffScale");
    if (JS_IsException(vc)) return -1;
    if (!JS_IsUndefined(vc)) {
        double c = 0.0;
        if (JS_ToFloat64(ctx, &c, vc) < 0) { JS_FreeValue(ctx, vc); return -1; }
        if (!(c > 0.0 && c <= 1.0)) { JS_FreeValue(ctx, vc); JS_ThrowRangeError(ctx, "dyna:audio: cutoffScale must be in (0, 1]"); return -1; }
        ro->cutoff_scale = c;
    }
    JS_FreeValue(ctx, vc);
    JSValue vs = JS_GetPropertyStr(ctx, v, "stopbandDb");
    if (JS_IsException(vs)) return -1;
    if (!JS_IsUndefined(vs)) {
        double db = 0.0;
        if (JS_ToFloat64(ctx, &db, vs) < 0) { JS_FreeValue(ctx, vs); return -1; }
        if (!(db >= 40.0 && db <= 160.0)) { JS_FreeValue(ctx, vs); JS_ThrowRangeError(ctx, "dyna:audio: stopbandDb must be 40..160"); return -1; }
        ro->stopband_db = db;
    }
    JS_FreeValue(ctx, vs);
    return 0;
}

static int parse_pcm_obj(JSContext* ctx, JSValueConst obj, audiok_pcm_t* pcm)
{
    static const char* const pcm_keys[] = { "samples", "sampleRate", "channels", "frames" };
    if (!JS_IsObject(obj) || dyn_opts_strict(ctx, obj, pcm_keys, 4) < 0) {
        if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:audio: expected AudioBuffer object");
        return -1;
    }
    JSValue vs = JS_GetPropertyStr(ctx, obj, "samples");
    if (JS_IsException(vs)) return -1;
    float* samp = NULL;
    size_t nfloats = 0;
    int rc = read_f32_view(ctx, vs, "dyna:audio", &samp, &nfloats);
    JS_FreeValue(ctx, vs);
    if (rc < 0) return -1;

    JSValue vr = JS_GetPropertyStr(ctx, obj, "sampleRate");
    JSValue vc = JS_GetPropertyStr(ctx, obj, "channels");
    JSValue vf = JS_GetPropertyStr(ctx, obj, "frames");
    int64_t sr = 0, ch = 0, fr = -1;
    int bad = (JS_IsException(vr) || JS_IsException(vc) || JS_IsException(vf));
    if (!bad) bad = (JS_ToInt64(ctx, &sr, vr) < 0 || JS_ToInt64(ctx, &ch, vc) < 0);
    if (!bad && !JS_IsUndefined(vf)) {
        bad = (JS_ToInt64(ctx, &fr, vf) < 0);
        if (!bad && fr < 0) {
            JS_FreeValue(ctx, vr); JS_FreeValue(ctx, vc); JS_FreeValue(ctx, vf);
            free(samp);
            JS_ThrowRangeError(ctx, "dyna:audio: frames must be >= 0");
            return -1;
        }
    }
    JS_FreeValue(ctx, vr); JS_FreeValue(ctx, vc); JS_FreeValue(ctx, vf);
    if (bad) { free(samp); return -1; }
    if (sr < (int64_t)AUDIOK_MIN_RATE || sr > (int64_t)AUDIOK_MAX_RATE || ch < 1 || ch > (int64_t)AUDIOK_MAX_CHANNELS) {
        free(samp);
        JS_ThrowRangeError(ctx, "dyna:audio: sampleRate/channels out of range");
        return -1;
    }
    size_t frames = (fr >= 0) ? (size_t)fr : (nfloats / (size_t)ch);
    if (frames > nfloats / (size_t)ch) {
        free(samp);
        JS_ThrowRangeError(ctx, "dyna:audio: samples shorter than frames * channels");
        return -1;
    }
    pcm->samples = samp;
    pcm->sample_rate = (uint32_t)sr;
    pcm->channels = (uint32_t)ch;
    pcm->frames = frames;
    return 0;
}

static JSValue info_to_js(JSContext* ctx, const audiok_info_t* inf)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) return o;
    JS_DefinePropertyValueStr(ctx, o, "format", JS_NewString(ctx, audiok_format_name(inf->format)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "sampleRate", JS_NewInt32(ctx, (int32_t)inf->sample_rate), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "channels", JS_NewInt32(ctx, (int32_t)inf->channels), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "bitsPerSample", JS_NewInt32(ctx, (int32_t)inf->bits_per_sample), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "bitrateKbps", JS_NewInt32(ctx, (int32_t)inf->bitrate_kbps), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "frames", JS_NewInt64(ctx, (int64_t)inf->frames), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "durationSec", JS_NewFloat64(ctx, inf->duration_sec), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "isLossless", JS_NewBool(ctx, inf->is_lossless), JS_PROP_C_W_E);
    return o;
}

static JSValue pcm_to_js(JSContext* ctx, audiok_pcm_t* pcm)
{
    float* s = pcm->samples;
    size_t nfloats = pcm->frames * pcm->channels;
    uint32_t sr = pcm->sample_rate, ch = pcm->channels;
    size_t fr = pcm->frames;
    pcm->samples = NULL;
    JSValue f32 = f32_take(ctx, s, nfloats);
    if (JS_IsException(f32)) return f32;
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) { JS_FreeValue(ctx, f32); return o; }
    JS_DefinePropertyValueStr(ctx, o, "samples", f32, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "sampleRate", JS_NewInt32(ctx, (int32_t)sr), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "channels", JS_NewInt32(ctx, (int32_t)ch), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "frames", JS_NewInt64(ctx, (int64_t)fr), JS_PROP_C_W_E);
    return o;
}

static JSValue stats_to_js(JSContext* ctx, const audiok_dev_stats_t* st)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) return o;
    JS_DefinePropertyValueStr(ctx, o, "framesPlayed", JS_NewInt64(ctx, (int64_t)st->frames_played), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "framesCaptured", JS_NewInt64(ctx, (int64_t)st->frames_captured), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "xruns", JS_NewInt64(ctx, (int64_t)st->xruns), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "wakeups", JS_NewInt64(ctx, (int64_t)st->wakeups), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "availRead", JS_NewInt32(ctx, (int32_t)st->ring_avail_read), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "availWrite", JS_NewInt32(ctx, (int32_t)st->ring_avail_write), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "backend", JS_NewString(ctx, audiok_backend_name(st->active_backend)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "running", JS_NewBool(ctx, st->running), JS_PROP_C_W_E);
    return o;
}

typedef enum {
    AJOB_PROBE = 0,
    AJOB_DECODE = 1,
    AJOB_ENCODE = 2,
    AJOB_RESAMPLE = 3
} AkJobKind;

typedef struct {
    AkJobKind kind;
    uint8_t* in_bytes;
    size_t in_len;
    audiok_pcm_t in_pcm;
    audiok_format_t fmt;
    audiok_encode_opts_t eopts;
    audiok_resample_opts_t ropts;
    uint32_t out_rate;
    int rc;
    audiok_info_t info;
    audiok_pcm_t out_pcm;
    uint8_t* out_bytes;
    size_t out_len;
} AkJob;

static void ak_job_free(AkJob* j)
{
    if (!j) return;
    free(j->in_bytes);
    audiok_pcm_free(&j->in_pcm);
    audiok_pcm_free(&j->out_pcm);
    free(j->out_bytes);
    free(j);
}

static int run_ak_job(AkJob* j)
{
    if (j->kind == AJOB_PROBE)
        return audiok_probe(j->in_bytes, j->in_len, &j->info);
    if (j->kind == AJOB_DECODE)
        return audiok_decode(j->in_bytes, j->in_len, &j->out_pcm, &j->info);
    if (j->kind == AJOB_ENCODE)
        return audiok_encode(&j->in_pcm, j->fmt, &j->eopts, &j->out_bytes, &j->out_len);
    return audiok_resample_oneshot(&j->in_pcm, j->out_rate, &j->ropts, &j->out_pcm);
}

static JSValue ak_job_entry(JSContext* ctx, void* arg)
{
    AkJob* j = (AkJob*)arg;
    j->rc = DYN_OFFLOAD_CPU(run_ak_job(j));
    JSValue res = JS_UNDEFINED;
    if (j->rc != AUDIOK_OK) {
        res = throw_ak_err(ctx, j->rc, "process");
    } else if (j->kind == AJOB_PROBE) {
        res = info_to_js(ctx, &j->info);
    } else if (j->kind == AJOB_DECODE || j->kind == AJOB_RESAMPLE) {
        res = pcm_to_js(ctx, &j->out_pcm);
    } else {
        uint8_t* b = j->out_bytes;
        size_t l = j->out_len;
        j->out_bytes = NULL;
        res = u8_take(ctx, b, l);
    }
    ak_job_free(j);
    return res;
}

static JSValue start_ak_promise(JSContext* ctx, AkJob* j)
{
    JSValue p = dyn_fiber_start(ctx, ak_job_entry, j);
    if (JS_IsException(p)) {
        ak_job_free(j);
        return reject_pending_err(ctx);
    }
    return p;
}

static JSValue top_capabilities(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val; (void)argc; (void)argv;
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) return o;
    JS_DefinePropertyValueStr(ctx, o, "wav", JS_TRUE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "aiff", JS_TRUE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "flac", JS_TRUE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "mp3", JS_TRUE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "opus", JS_NewBool(ctx, audiok_has_opus()), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "coreaudio", JS_NewBool(ctx, audiok_has_hardware_backend(AUDIOK_BACKEND_COREAUDIO)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "alsa", JS_NewBool(ctx, audiok_has_hardware_backend(AUDIOK_BACKEND_ALSA)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "pulse", JS_NewBool(ctx, audiok_has_hardware_backend(AUDIOK_BACKEND_PULSE)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "oss", JS_NewBool(ctx, audiok_has_hardware_backend(AUDIOK_BACKEND_OSS)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "nullBackend", JS_TRUE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "loopbackBackend", JS_TRUE, JS_PROP_C_W_E);
    return o;
}

static JSValue top_bytes_op(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    (void)this_val;
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "dyna:audio: expected Uint8Array");
        return reject_pending_err(ctx);
    }
    uint8_t* bytes = NULL;
    size_t blen = 0;
    if (read_u8_view(ctx, argv[0], "dyna:audio", &bytes, &blen) < 0)
        return reject_pending_err(ctx);
    AkJob* j = (AkJob*)calloc(1, sizeof(AkJob));
    if (!j) { free(bytes); JS_ThrowOutOfMemory(ctx); return reject_pending_err(ctx); }
    j->kind = (AkJobKind)magic;
    j->in_bytes = bytes;
    j->in_len = blen;
    return start_ak_promise(ctx, j);
}

static JSValue top_encode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const enc_keys[] = { "bitrateKbps", "quality", "compressionLevel", "bitsPerSample", "vbr" };
    (void)this_val;
    if (argc < 2) {
        JS_ThrowTypeError(ctx, "dyna:audio.encode(pcm, format, opts?): expected 2 arguments");
        return reject_pending_err(ctx);
    }
    audiok_pcm_t pcm = { 0 };
    if (parse_pcm_obj(ctx, argv[0], &pcm) < 0)
        return reject_pending_err(ctx);
    const char* s = JS_ToCString(ctx, argv[1]);
    if (!s) { audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
    audiok_format_t fmt = audiok_format_from_name(s);
    JS_FreeCString(ctx, s);
    if (fmt == AUDIOK_FMT_UNKNOWN) {
        audiok_pcm_free(&pcm);
        JS_ThrowTypeError(ctx, "dyna:audio.encode: unsupported format");
        return reject_pending_err(ctx);
    }
    audiok_encode_opts_t eo = { 0 };
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsObject(argv[2]) || dyn_opts_strict(ctx, argv[2], enc_keys, 5) < 0) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:audio.encode: options must be an object");
            audiok_pcm_free(&pcm);
            return reject_pending_err(ctx);
        }
        JSValue vb = JS_GetPropertyStr(ctx, argv[2], "bitrateKbps");
        if (JS_IsException(vb)) { audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
        if (!JS_IsUndefined(vb)) {
            int32_t x = 0;
            if (JS_ToInt32(ctx, &x, vb) < 0) { JS_FreeValue(ctx, vb); audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
            eo.bitrate_kbps = x;
        }
        JS_FreeValue(ctx, vb);
        JSValue vq = JS_GetPropertyStr(ctx, argv[2], "quality");
        if (JS_IsException(vq)) { audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
        if (!JS_IsUndefined(vq)) {
            int32_t x = 0;
            if (JS_ToInt32(ctx, &x, vq) < 0) { JS_FreeValue(ctx, vq); audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
            eo.quality = x;
        }
        JS_FreeValue(ctx, vq);
        JSValue vc = JS_GetPropertyStr(ctx, argv[2], "compressionLevel");
        if (JS_IsException(vc)) { audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
        if (!JS_IsUndefined(vc)) {
            int32_t x = 0;
            if (JS_ToInt32(ctx, &x, vc) < 0) { JS_FreeValue(ctx, vc); audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
            eo.compression_level = x;
        }
        JS_FreeValue(ctx, vc);
        JSValue vbps = JS_GetPropertyStr(ctx, argv[2], "bitsPerSample");
        if (JS_IsException(vbps)) { audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
        if (!JS_IsUndefined(vbps)) {
            int32_t x = 0;
            if (JS_ToInt32(ctx, &x, vbps) < 0) { JS_FreeValue(ctx, vbps); audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
            eo.bits_per_sample = x;
        }
        JS_FreeValue(ctx, vbps);
        JSValue vv = JS_GetPropertyStr(ctx, argv[2], "vbr");
        if (JS_IsException(vv)) { audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
        if (!JS_IsUndefined(vv)) eo.vbr = JS_ToBool(ctx, vv);
        JS_FreeValue(ctx, vv);
    }
    AkJob* j = (AkJob*)calloc(1, sizeof(AkJob));
    if (!j) { audiok_pcm_free(&pcm); JS_ThrowOutOfMemory(ctx); return reject_pending_err(ctx); }
    j->kind = AJOB_ENCODE;
    j->in_pcm = pcm;
    j->fmt = fmt;
    j->eopts = eo;
    return start_ak_promise(ctx, j);
}

static JSValue top_resample(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2) {
        JS_ThrowTypeError(ctx, "dyna:audio.resample(pcm, outRate, opts?): expected 2 arguments");
        return reject_pending_err(ctx);
    }
    audiok_pcm_t pcm = { 0 };
    if (parse_pcm_obj(ctx, argv[0], &pcm) < 0)
        return reject_pending_err(ctx);
    int64_t r = 0;
    if (JS_ToInt64(ctx, &r, argv[1]) < 0) { audiok_pcm_free(&pcm); return reject_pending_err(ctx); }
    if (r < (int64_t)AUDIOK_MIN_RATE || r > (int64_t)AUDIOK_MAX_RATE) {
        audiok_pcm_free(&pcm);
        JS_ThrowRangeError(ctx, "dyna:audio.resample: outRate out of range");
        return reject_pending_err(ctx);
    }
    audiok_resample_opts_t ro = { 0 };
    if (argc >= 3 && parse_resample_opts(ctx, argv[2], &ro) < 0) {
        audiok_pcm_free(&pcm);
        return reject_pending_err(ctx);
    }
    AkJob* j = (AkJob*)calloc(1, sizeof(AkJob));
    if (!j) { audiok_pcm_free(&pcm); JS_ThrowOutOfMemory(ctx); return reject_pending_err(ctx); }
    j->kind = AJOB_RESAMPLE;
    j->in_pcm = pcm;
    j->ropts = ro;
    j->out_rate = (uint32_t)r;
    return start_ak_promise(ctx, j);
}

static JSValue make_resampler_obj(JSContext* ctx, int argc, JSValueConst* argv)
{
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "dyna:audio.Resampler(inRate, outRate, channels, opts?): expected 3 arguments");
    int64_t ir = 0, or = 0, ch = 0;
    if (JS_ToInt64(ctx, &ir, argv[0]) < 0 || JS_ToInt64(ctx, &or, argv[1]) < 0 || JS_ToInt64(ctx, &ch, argv[2]) < 0)
        return JS_EXCEPTION;
    audiok_resample_opts_t ro = { 0 };
    if (argc >= 4 && parse_resample_opts(ctx, argv[3], &ro) < 0)
        return JS_EXCEPTION;
    if (ir < (int64_t)AUDIOK_MIN_RATE || ir > (int64_t)AUDIOK_MAX_RATE
        || or < (int64_t)AUDIOK_MIN_RATE || or > (int64_t)AUDIOK_MAX_RATE
        || ch < 1 || ch > (int64_t)AUDIOK_MAX_CHANNELS)
        return JS_ThrowRangeError(ctx, "dyna:audio.Resampler: rate/channels out of range");
    audiok_resampler_t* rs = NULL;
    int rc = audiok_resampler_create((uint32_t)ir, (uint32_t)or, (uint32_t)ch, &ro, &rs);
    if (rc != AUDIOK_OK) return throw_ak_err(ctx, rc, "Resampler");
    JsResampler* jr = (JsResampler*)calloc(1, sizeof(JsResampler));
    if (!jr) { audiok_resampler_destroy(rs); return JS_ThrowOutOfMemory(ctx); }
    jr->rs = rs;
    jr->channels = (uint32_t)ch;
    if (dyn_class_ensure(ctx, &dyna_rs_cid, &dyna_rs_class) < 0) {
        audiok_resampler_destroy(rs); free(jr); return JS_EXCEPTION;
    }
    JSValue obj = JS_NewObjectClass(ctx, (int)dyna_rs_cid);
    if (JS_IsException(obj)) { audiok_resampler_destroy(rs); free(jr); return obj; }
    JS_SetOpaque(obj, jr);
    return obj;
}

static JSValue rs_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "Resampler must be constructed with new");
    return make_resampler_obj(ctx, argc, argv);
}

static JSValue top_create_resampler(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return make_resampler_obj(ctx, argc, argv);
}

static JsResampler* require_rs(JSContext* ctx, JSValueConst this_val)
{
    JsResampler* jr = (JsResampler*)JS_GetOpaque2(ctx, this_val, dyna_rs_cid);
    if (!jr && !JS_HasException(ctx))
        JS_ThrowTypeError(ctx, "dyna:audio: disposed or invalid Resampler");
    return jr;
}

static JSValue rs_max_out(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JsResampler* jr = require_rs(ctx, this_val);
    if (!jr) return JS_EXCEPTION;
    int64_t n = 0;
    if (argc < 1) return JS_ThrowTypeError(ctx, "dyna:audio.Resampler.maxOut: expected inFrames");
    if (JS_ToInt64(ctx, &n, argv[0]) < 0) return JS_EXCEPTION;
    if (n < 0) return JS_ThrowRangeError(ctx, "dyna:audio.Resampler.maxOut: inFrames >= 0");
    return JS_NewInt64(ctx, (int64_t)audiok_resampler_max_out(jr->rs, (size_t)n));
}

static JSValue rs_process(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JsResampler* jr = require_rs(ctx, this_val);
    if (!jr) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "dyna:audio.Resampler.process: expected Float32Array");
    const float* in = NULL;
    size_t nf = 0;
    if (borrow_f32_view(ctx, argv[0], "dyna:audio.Resampler.process", &in, &nf) < 0)
        return JS_EXCEPTION;
    size_t in_frames = nf / jr->channels;
    size_t out_cap = audiok_resampler_max_out(jr->rs, in_frames) + 16u;
    if (out_cap > SIZE_MAX / jr->channels / sizeof(float))
        return JS_ThrowOutOfMemory(ctx);
    float* out = (float*)calloc(out_cap * jr->channels, sizeof(float));
    if (!out) return JS_ThrowOutOfMemory(ctx);
    size_t out_frames = 0;
    int rc = audiok_resampler_process(jr->rs, in, in_frames, out, out_cap, &out_frames);
    if (rc != AUDIOK_OK) { free(out); return throw_ak_err(ctx, rc, "Resampler.process"); }
    return f32_take(ctx, out, out_frames * jr->channels);
}

static JSValue rs_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    JsResampler* jr = require_rs(ctx, this_val);
    if (!jr) return JS_EXCEPTION;
    audiok_resampler_reset(jr->rs);
    return JS_UNDEFINED;
}

static JSValue rs_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    JsResampler* jr = (JsResampler*)JS_GetOpaque(this_val, dyna_rs_cid);
    if (jr) {
        JS_SetOpaque(this_val, NULL);
        audiok_resampler_destroy(jr->rs);
        free(jr);
    }
    return JS_UNDEFINED;
}

static JSValue make_device_obj(JSContext* ctx, int argc, JSValueConst* argv)
{
    static const char* const dev_keys[] = {
        "backend", "direction", "sampleRate", "channels", "periodFrames", "bufferFrames", "deviceName"
    };
    audiok_dev_cfg_t cfg = { 0 };
    cfg.backend = AUDIOK_BACKEND_AUTO;
    cfg.direction = AUDIOK_DIR_PLAYBACK;
    cfg.sample_rate = 48000u;
    cfg.channels = 2u;
    cfg.period_frames = 256u;
    cfg.buffer_frames = 4096u;
    char* dev_name_owned = NULL;

    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsObject(argv[0]) || dyn_opts_strict(ctx, argv[0], dev_keys, 7) < 0) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:audio.AudioDevice: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue vb = JS_GetPropertyStr(ctx, argv[0], "backend");
        if (JS_IsException(vb)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vb)) {
            const char* s = JS_ToCString(ctx, vb);
            JS_FreeValue(ctx, vb);
            if (!s) return JS_EXCEPTION;
            if (strcmp(s, "auto") != 0 && strcmp(s, "null") != 0 && strcmp(s, "loopback") != 0
                && strcmp(s, "coreaudio") != 0 && strcmp(s, "alsa") != 0 && strcmp(s, "pulse") != 0
                && strcmp(s, "oss") != 0) {
                JS_FreeCString(ctx, s);
                return JS_ThrowTypeError(ctx, "dyna:audio.AudioDevice: invalid backend");
            }
            cfg.backend = audiok_backend_from_name(s);
            JS_FreeCString(ctx, s);
        } else {
            JS_FreeValue(ctx, vb);
        }
        JSValue vd = JS_GetPropertyStr(ctx, argv[0], "direction");
        if (JS_IsException(vd)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vd)) {
            const char* s = JS_ToCString(ctx, vd);
            JS_FreeValue(ctx, vd);
            if (!s) return JS_EXCEPTION;
            if (strcmp(s, "playback") == 0) cfg.direction = AUDIOK_DIR_PLAYBACK;
            else if (strcmp(s, "capture") == 0) cfg.direction = AUDIOK_DIR_CAPTURE;
            else if (strcmp(s, "duplex") == 0) cfg.direction = AUDIOK_DIR_DUPLEX;
            else { JS_FreeCString(ctx, s); return JS_ThrowTypeError(ctx, "dyna:audio.AudioDevice: invalid direction"); }
            JS_FreeCString(ctx, s);
        } else {
            JS_FreeValue(ctx, vd);
        }
        JSValue vsr = JS_GetPropertyStr(ctx, argv[0], "sampleRate");
        if (JS_IsException(vsr)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vsr)) {
            int64_t x = 0;
            if (JS_ToInt64(ctx, &x, vsr) < 0) { JS_FreeValue(ctx, vsr); return JS_EXCEPTION; }
            if (x < (int64_t)AUDIOK_MIN_RATE || x > (int64_t)AUDIOK_MAX_RATE) {
                JS_FreeValue(ctx, vsr); return JS_ThrowRangeError(ctx, "dyna:audio.AudioDevice: sampleRate out of range");
            }
            cfg.sample_rate = (uint32_t)x;
        }
        JS_FreeValue(ctx, vsr);
        JSValue vc = JS_GetPropertyStr(ctx, argv[0], "channels");
        if (JS_IsException(vc)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vc)) {
            int32_t x = 0;
            if (JS_ToInt32(ctx, &x, vc) < 0) { JS_FreeValue(ctx, vc); return JS_EXCEPTION; }
            if (x < 1 || x > (int32_t)AUDIOK_MAX_CHANNELS) {
                JS_FreeValue(ctx, vc); return JS_ThrowRangeError(ctx, "dyna:audio.AudioDevice: channels out of range");
            }
            cfg.channels = (uint32_t)x;
        }
        JS_FreeValue(ctx, vc);
        JSValue vp = JS_GetPropertyStr(ctx, argv[0], "periodFrames");
        if (JS_IsException(vp)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vp)) {
            int32_t x = 0;
            if (JS_ToInt32(ctx, &x, vp) < 0) { JS_FreeValue(ctx, vp); return JS_EXCEPTION; }
            if (x < 32 || x > 16384) { JS_FreeValue(ctx, vp); return JS_ThrowRangeError(ctx, "dyna:audio.AudioDevice: periodFrames out of range"); }
            cfg.period_frames = (uint32_t)x;
        }
        JS_FreeValue(ctx, vp);
        JSValue vbf = JS_GetPropertyStr(ctx, argv[0], "bufferFrames");
        if (JS_IsException(vbf)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vbf)) {
            int32_t x = 0;
            if (JS_ToInt32(ctx, &x, vbf) < 0) { JS_FreeValue(ctx, vbf); return JS_EXCEPTION; }
            if (x < 64 || x > (1 << 20)) { JS_FreeValue(ctx, vbf); return JS_ThrowRangeError(ctx, "dyna:audio.AudioDevice: bufferFrames out of range"); }
            cfg.buffer_frames = (uint32_t)x;
        }
        JS_FreeValue(ctx, vbf);
        JSValue vdn = JS_GetPropertyStr(ctx, argv[0], "deviceName");
        if (JS_IsException(vdn)) return JS_EXCEPTION;
        if (!JS_IsUndefined(vdn)) {
            const char* s = JS_ToCString(ctx, vdn);
            JS_FreeValue(ctx, vdn);
            if (!s) return JS_EXCEPTION;
            dev_name_owned = strdup(s);
            JS_FreeCString(ctx, s);
            if (!dev_name_owned) return JS_ThrowOutOfMemory(ctx);
            cfg.device_name = dev_name_owned;
        } else {
            JS_FreeValue(ctx, vdn);
        }
    }

    JsAudioDevice* jd = (JsAudioDevice*)calloc(1, sizeof(JsAudioDevice));
    if (!jd) { free(dev_name_owned); return JS_ThrowOutOfMemory(ctx); }
    jd->wake_rd = -1;
    jd->wake_wr = -1;
    jd->channels = cfg.channels;
    int pfd[2] = { -1, -1 };
    if (pipe(pfd) == 0) {
        fcntl(pfd[0], F_SETFL, O_NONBLOCK);
        fcntl(pfd[1], F_SETFL, O_NONBLOCK);
        jd->wake_rd = pfd[0];
        jd->wake_wr = pfd[1];
        cfg.wakeup_cb = dev_rt_wakeup;
        cfg.wakeup_ud = jd;
    }

    int rc = audiok_dev_open(&cfg, &jd->dev);
    free(dev_name_owned);
    if (rc != AUDIOK_OK) {
        dev_close_pipes(jd);
        free(jd);
        return throw_ak_err(ctx, rc, "openDevice");
    }
    if (dyn_class_ensure(ctx, &dyna_dev_cid, &dyna_dev_class) < 0) {
        audiok_dev_close(jd->dev);
        dev_close_pipes(jd);
        free(jd);
        return JS_EXCEPTION;
    }
    JSValue obj = JS_NewObjectClass(ctx, (int)dyna_dev_cid);
    if (JS_IsException(obj)) {
        audiok_dev_close(jd->dev);
        dev_close_pipes(jd);
        free(jd);
        return obj;
    }
    JS_SetOpaque(obj, jd);
    return obj;
}

static JSValue dev_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "AudioDevice must be constructed with new");
    return make_device_obj(ctx, argc, argv);
}

static JSValue top_open_device(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return make_device_obj(ctx, argc, argv);
}

static JsAudioDevice* require_dev(JSContext* ctx, JSValueConst this_val)
{
    JsAudioDevice* jd = (JsAudioDevice*)JS_GetOpaque2(ctx, this_val, dyna_dev_cid);
    if (!jd && !JS_HasException(ctx))
        JS_ThrowTypeError(ctx, "dyna:audio: closed or invalid AudioDevice");
    return jd;
}

static JSValue dev_start_stop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    (void)argc; (void)argv;
    JsAudioDevice* jd = require_dev(ctx, this_val);
    if (!jd) return JS_EXCEPTION;
    int rc = magic ? audiok_dev_start(jd->dev) : audiok_dev_stop(jd->dev);
    if (rc != AUDIOK_OK) return throw_ak_err(ctx, rc, magic ? "start" : "stop");
    return JS_UNDEFINED;
}

static JSValue dev_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    JsAudioDevice* jd = (JsAudioDevice*)JS_GetOpaque(this_val, dyna_dev_cid);
    if (jd) {
        JS_SetOpaque(this_val, NULL);
        audiok_dev_close(jd->dev);
        dev_close_pipes(jd);
        free(jd);
    }
    return JS_UNDEFINED;
}

static JSValue dev_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JsAudioDevice* jd = require_dev(ctx, this_val);
    if (!jd) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "dyna:audio.AudioDevice.write: expected Float32Array");
    const float* in = NULL;
    size_t nf = 0;
    if (borrow_f32_view(ctx, argv[0], "dyna:audio.AudioDevice.write", &in, &nf) < 0)
        return JS_EXCEPTION;
    uint32_t frames = (uint32_t)(nf / jd->channels);
    uint32_t written = audiok_dev_write_frames(jd->dev, in, frames);
    return JS_NewInt32(ctx, (int32_t)written);
}

static JSValue dev_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JsAudioDevice* jd = require_dev(ctx, this_val);
    if (!jd) return JS_EXCEPTION;
    int32_t max_frames = 256;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToInt32(ctx, &max_frames, argv[0]) < 0) return JS_EXCEPTION;
    }
    if (max_frames < 1 || max_frames > (1 << 20))
        return JS_ThrowRangeError(ctx, "dyna:audio.AudioDevice.read: maxFrames out of range");
    if ((size_t)max_frames > SIZE_MAX / jd->channels / sizeof(float))
        return JS_ThrowOutOfMemory(ctx);
    float* tmp = (float*)calloc((size_t)max_frames * jd->channels, sizeof(float));
    if (!tmp) return JS_ThrowOutOfMemory(ctx);
    uint32_t got = audiok_dev_read_frames(jd->dev, tmp, (uint32_t)max_frames);
    return f32_take(ctx, tmp, (size_t)got * jd->channels);
}

static JSValue dev_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    JsAudioDevice* jd = require_dev(ctx, this_val);
    if (!jd) return JS_EXCEPTION;
    audiok_dev_stats_t st;
    audiok_dev_stats(jd->dev, &st);
    return stats_to_js(ctx, &st);
}

typedef struct {
    int fd;
    int timeout_ms;
    audiok_dev_t* dev;
    audiok_dev_stats_t st;
    JSValue holder;
    JSContext* ctx;
} WaitPeriodJob;

static int wait_period_io(int fd, int timeout_ms)
{
    if (fd >= 0) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, timeout_ms) > 0) {
            uint8_t drain[64];
            while (read(fd, drain, sizeof(drain)) > 0) {}
        }
    }
    return 0;
}

static JSValue wait_period_entry(JSContext* ctx, void* arg)
{
    WaitPeriodJob* w = (WaitPeriodJob*)arg;
    (void)DYN_OFFLOAD_IO(wait_period_io(w->fd, w->timeout_ms));
    JsAudioDevice* jd = (JsAudioDevice*)JS_GetOpaque(w->holder, dyna_dev_cid);
    JSValue res = JS_UNDEFINED;
    if (jd) {
        audiok_dev_stats_t st;
        audiok_dev_stats(jd->dev, &st);
        res = stats_to_js(ctx, &st);
    } else {
        res = JS_ThrowTypeError(ctx, "dyna:audio.AudioDevice: device closed");
    }
    JS_FreeValue(ctx, w->holder);
    free(w);
    return res;
}

static JSValue dev_wait_period(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JsAudioDevice* jd = require_dev(ctx, this_val);
    if (!jd) return reject_pending_err(ctx);
    int32_t tmo = 250;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToInt32(ctx, &tmo, argv[0]) < 0) return reject_pending_err(ctx);
        if (tmo < 1 || tmo > 60000) {
            JS_ThrowRangeError(ctx, "dyna:audio.waitPeriod: timeoutMs must be 1..60000");
            return reject_pending_err(ctx);
        }
    }
    WaitPeriodJob* w = (WaitPeriodJob*)calloc(1, sizeof(WaitPeriodJob));
    if (!w) { JS_ThrowOutOfMemory(ctx); return reject_pending_err(ctx); }
    w->fd = jd->wake_rd;
    w->timeout_ms = tmo;
    w->dev = jd->dev;
    w->ctx = ctx;
    w->holder = JS_DupValue(ctx, this_val);
    JSValue p = dyn_fiber_start(ctx, wait_period_entry, w);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, w->holder);
        free(w);
        return reject_pending_err(ctx);
    }
    return p;
}

static const JSCFunctionListEntry rs_proto_funcs[] = {
    JS_CFUNC_DEF("maxOut", 1, rs_max_out),
    JS_CFUNC_DEF("process", 1, rs_process),
    JS_CFUNC_DEF("reset", 0, rs_reset),
    JS_CFUNC_DEF("dispose", 0, rs_dispose),
};

static const JSCFunctionListEntry dev_proto_funcs[] = {
    JS_CFUNC_MAGIC_DEF("start", 0, dev_start_stop, 1),
    JS_CFUNC_MAGIC_DEF("stop", 0, dev_start_stop, 0),
    JS_CFUNC_DEF("close", 0, dev_close),
    JS_CFUNC_DEF("dispose", 0, dev_close),
    JS_CFUNC_DEF("write", 1, dev_write),
    JS_CFUNC_DEF("read", 1, dev_read),
    JS_CFUNC_DEF("waitPeriod", 1, dev_wait_period),
    JS_CFUNC_DEF("stats", 0, dev_stats),
};

static const JSCFunctionListEntry audio_funcs[] = {
    JS_CFUNC_DEF("capabilities", 0, top_capabilities),
    JS_CFUNC_MAGIC_DEF("probe", 1, top_bytes_op, AJOB_PROBE),
    JS_CFUNC_MAGIC_DEF("decode", 1, top_bytes_op, AJOB_DECODE),
    JS_CFUNC_DEF("encode", 3, top_encode),
    JS_CFUNC_DEF("resample", 3, top_resample),
    JS_CFUNC_DEF("openDevice", 1, top_open_device),
    JS_CFUNC_DEF("createResampler", 4, top_create_resampler),
};

static int reg_ctor(JSContext* ctx, JSModuleDef* m, JSClassID* cid, JSClassDef* cdef,
                    const JSCFunctionListEntry* pf, size_t pf_n,
                    JSCFunction* cfn, const char* name, int nargs)
{
    if (dyn_class_ensure(ctx, cid, cdef) < 0) return -1;
    JSValue proto = JS_NewObject(ctx);
    if (JS_IsException(proto)) return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, pf, (int)pf_n) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JSValue ctor = JS_NewCFunction2(ctx, cfn, name, nargs, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor)) { JS_FreeValue(ctx, proto); return -1; }
    JS_SetConstructor(ctx, ctor, proto);
    JS_SetClassProto(ctx, *cid, proto);
    return JS_SetModuleExport(ctx, m, name, ctor);
}

static int audio_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (JS_SetModuleExportList(ctx, m, audio_funcs, countof(audio_funcs)) < 0)
        return -1;
    if (reg_ctor(ctx, m, &dyna_rs_cid, &dyna_rs_class, rs_proto_funcs, countof(rs_proto_funcs),
                 rs_ctor, "Resampler", 4) < 0)
        return -1;
    if (reg_ctor(ctx, m, &dyna_dev_cid, &dyna_dev_class, dev_proto_funcs, countof(dev_proto_funcs),
                 dev_ctor, "AudioDevice", 1) < 0)
        return -1;
    return 0;
}

int js_nat_init_audio(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:audio", audio_init_module);
    if (!m) return -1;
    if (JS_AddModuleExportList(ctx, m, audio_funcs, countof(audio_funcs)) < 0) return -1;
    if (JS_AddModuleExport(ctx, m, "Resampler") < 0) return -1;
    if (JS_AddModuleExport(ctx, m, "AudioDevice") < 0) return -1;
    return 0;
}

#endif
