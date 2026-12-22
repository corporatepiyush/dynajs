#ifndef NLP_INTERNAL_H
#define NLP_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-textk.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NLP)

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define NLP_MAX_TEXT ((size_t)1 << 30)
#define NLP_MAX_VOCAB_FILE ((size_t)64 << 20)
#define NLP_CACHE_SLOTS 16384u
#define NLP_STOP_BYTES ((size_t)64 << 10)

#define NLP_MAX_JSON ((size_t)128 << 20)

typedef struct {
    _Atomic int refs;
    dyn_tk_hf_t* h;
} NlpHf;

typedef struct {
    dyn_tk_vocab_t* v;
    dyn_tk_enc_t* enc;
    NlpHf* hf;
} NlpTok;

typedef struct {
    int add_special;
    uint32_t max_len;
    int trunc_left;
    uint32_t pad_to;
    int pad_left;
    int pad_left_set;
    int pad_longest;
    int trunc_left_set;
    int no_trunc;
    int no_pad;
    int want_offsets;
    JSValue pair;
} NlpHfOpts;

typedef struct {
    const uint8_t* p;
    size_t n;
    int is_string;
    const char* cstr;
    JSValue hold;
} NlpText;

typedef struct {
    JSContext* ctx;
    size_t since;
    int stopped;
} NlpStop;

int nlp_stop(NlpStop* s, size_t bytes);
JSValue nlp_stop_throw(JSContext* ctx, const char* who);

extern JSClassID dyn_nlp_class_id;
extern JSClassID dyn_nlp_u32_class_id;

int nlp_sketch_declare(JSContext* ctx, JSModuleDef* m);
int nlp_sketch_export(JSContext* ctx, JSModuleDef* m);
int nlp_lsh_declare(JSContext* ctx, JSModuleDef* m);
int nlp_lsh_export(JSContext* ctx, JSModuleDef* m);
extern JSClassID nlp_sk_u64_id;
int nlp_sk_int(JSContext* ctx, JSValueConst v, const char* who, const char* name, unsigned lo, unsigned hi, unsigned* out);
int nlp_sk_seed(JSContext* ctx, JSValueConst v, const char* who, uint64_t* out);
int nlp_sk_view(JSContext* ctx, JSValueConst v, JSClassID id, const char* who, const char* what, const void** p, size_t* n, JSValue* hold);
NlpTok* nlp_tok_of(JSContext* ctx, JSValueConst v);
int nlp_text_get(JSContext* ctx, JSValueConst v, NlpText* t, const char* who, int check);
void nlp_text_free(JSContext* ctx, NlpText* t);
int nlp_modes(JSContext* ctx, const NlpTok* tok, JSValueConst opts, const char* who, uint8_t** mode);
JSValue nlp_throw_encode(JSContext* ctx, const dyn_tk_vocab_t* v, int rc, size_t hit_idx, size_t hit_off, size_t bad, const char* who);
JSValue nlp_u32_array(JSContext* ctx, uint32_t* ids, size_t n);
JSValue nlp_reject(JSContext* ctx);
JSValue nlp_result(JSContext* ctx, dyn_tk_out_t* out);
int nlp_async_register(JSContext* ctx, JSValueConst proto);

NlpHf* nlp_hf_ref(NlpHf* h);
void nlp_hf_unref(NlpHf* h);
JSValue nlp_hf_wrap(JSContext* ctx, dyn_tk_hf_t* h);
JSValue nlp_hf_from_json(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
JSValue nlp_hf_encode(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv, int magic);
JSValue nlp_hf_encode_into(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv);
JSValue nlp_hf_encode_batch(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv);
JSValue nlp_hf_decode(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv, int magic);
JSValue nlp_hf_offload(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv, int magic);
const char* nlp_hf_model(const NlpHf* h);
int nlp_hf_opts(JSContext* ctx, JSValueConst o, const char* who, int mode, NlpHfOpts* r);
void nlp_hf_apply(const NlpHfOpts* so, dyn_tk_hfopt_t* o);
JSValue nlp_hf_rc(JSContext* ctx, const char* who, int rc);
void nlp_hf_off16_pair(const NlpText* a, const NlpText* b, const uint8_t* seq, uint32_t* off, size_t cnt);
JSValue nlp_hf_encode_batch_full(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv);
JSValue nlp_hf_encode_batch_full_offload(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv);
JSValue nlp_hf_special(JSContext* ctx, NlpTok* tok);
JSValue nlp_normalize_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
int nlp_ids(JSContext* ctx, JSValueConst v, uint32_t** ids, size_t* n, uint32_t** own, JSValue* hold, const char* who, double maxid);
int nlp_source(JSContext* ctx, JSValueConst v, const char* who, const uint8_t** p, size_t* n, uint8_t** own, JSValue* hold, size_t limit);
JSValue nlp_elem(JSContext* ctx, JSValueConst arr, JSValue* fast, uint32_t nfast, uint32_t i);
void nlp_tok_free(void* p);
int nlp_u32_view(JSContext* ctx, JSValueConst v, uint32_t** p, size_t* n, JSValue* hold, const char* who);
JSValue nlp_typed(JSContext* ctx, void* p, size_t bytes, JSTypedArrayEnum type);

#endif
#endif
