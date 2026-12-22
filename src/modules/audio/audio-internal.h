#ifndef DYN_AUDIO_INTERNAL_H
#define DYN_AUDIO_INTERNAL_H

#include "dyna-nat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_AUDIO)

typedef struct {
    JSContext* ctx;
    uint32_t tick;
    int hit;
} AudioStop;

int audio_stop_cb(void* arg);
int audio_opt_u32(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, uint32_t lo, uint32_t hi, uint32_t def, uint32_t* out);
int audio_opt_f64(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, double def, double* out);
JSValue audio_new_f32_arr(JSContext* ctx, size_t n, float** ptr_out);
JSValue audio_throw_akf_err(JSContext* ctx, const char* fn, int rc, const AudioStop* st);

int audio_feat_init(JSContext* ctx, JSModuleDef* m);
int audio_feat_exports(JSContext* ctx, JSModuleDef* m);
int audio_desc_init(JSContext* ctx, JSModuleDef* m);
int audio_desc_exports(JSContext* ctx, JSModuleDef* m);

#endif
#endif
