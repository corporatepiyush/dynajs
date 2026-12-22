#include "nlp-internal.h"
#include "core/sketchk/sketchk-lsh-file.h"

#include <math.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NLP)

#define NLP_LSH_HASHES 128u
#define NLP_LSH_MIN_HASHES 16u
#define NLP_LSH_THRESHOLD 0.8
#define NLP_LSH_ROWS ((size_t)1 << 24)
#define NLP_LSH_HITS ((size_t)1 << 28)
#define NLP_LSH_NOID (~(uint64_t)0)

static JSClassID nlp_lsh_class_id;
static const JSClassDef nlp_lsh_class = { "MinHashLSH", .finalizer = dyn_res_finalizer };
static const char* const nlp_lsh_save_keys[] = { "fsync" };
static const char* const nlp_lsh_load_keys[] = { "verify" };
static const char* const nlp_lsh_keys[] = { "numHashes", "threshold", "bands", "rows", "seed" };

typedef struct {
    dyn_lsh_t L;
} NlpLsh;

typedef struct {
    int over;
} NlpLshOut;

typedef struct {
    const uint32_t* p;
    size_t n;
    uint32_t* own;
    JSValue hold;
} NlpLshSig;

static void* nlp_lsh_out_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    NlpLshOut* o = (NlpLshOut*)ud;
    (void)old_n;
    if (!new_n) {
        free(p);
        return NULL;
    }
    if (new_n > NLP_LSH_HITS * sizeof(uint64_t)) {
        o->over = 1;
        return NULL;
    }
    return realloc(p, new_n);
}

static void nlp_lsh_dispose(void* p)
{
    NlpLsh* w = (NlpLsh*)p;
    dyn_lsh_free(&w->L);
    free(w);
}

static int nlp_lsh_params(JSContext* ctx, const JSValue* v, unsigned* k, unsigned* bands, unsigned* rows, uint64_t* seed)
{
    static const char who[] = "MinHashLSH";
    double t = NLP_LSH_THRESHOLD;
    int has_bands = !JS_IsUndefined(v[2]), has_rows = !JS_IsUndefined(v[3]);
    if (nlp_sk_int(ctx, v[0], who, "numHashes", NLP_LSH_MIN_HASHES, DYN_SK_MAX_HASHES, k) < 0)
        return -1;
    if (!JS_IsUndefined(v[1])) {
        if (JS_ToFloat64(ctx, &t, v[1]) < 0)
            return -1;
        if (!(t > 0 && t < 1)) {
            JS_ThrowRangeError(ctx, "%s: threshold must be between 0 and 1, exclusive", who);
            return -1;
        }
    }
    if (has_bands != has_rows || (has_bands && !JS_IsUndefined(v[1]))) {
        JS_ThrowTypeError(ctx, "%s: give threshold, or bands and rows together", who);
        return -1;
    }
    if (nlp_sk_int(ctx, v[2], who, "bands", 1, DYN_SK_MAX_HASHES, bands) < 0 || nlp_sk_int(ctx, v[3], who, "rows", 1, DYN_SK_MAX_HASHES, rows) < 0)
        return -1;
    if (nlp_sk_seed(ctx, v[4], who, seed) < 0)
        return -1;
    if (!has_bands)
        (void)dyn_lsh_params(*k, t, bands, rows);
    if (*rows > *k / *bands) {
        JS_ThrowRangeError(ctx, "%s: bands * rows must not exceed numHashes (%u)", who, *k);
        return -1;
    }
    return 0;
}

static JSValue nlp_lsh_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue v[countof(nlp_lsh_keys)];
    unsigned k = NLP_LSH_HASHES, bands = 1, rows = 1, i;
    uint64_t seed = 0;
    NlpLsh* w;
    int bad = 0;
    if (!JS_IsUndefined(o) && !JS_IsObject(o))
        return JS_ThrowTypeError(ctx, "MinHashLSH: options must be an object");
    if (JS_IsObject(o) && dyn_opts_strict(ctx, o, nlp_lsh_keys, (int)countof(nlp_lsh_keys)))
        return JS_EXCEPTION;
    for (i = 0; i < countof(nlp_lsh_keys); i++) {
        v[i] = bad || !JS_IsObject(o) ? JS_UNDEFINED : JS_GetPropertyStr(ctx, o, nlp_lsh_keys[i]);
        bad |= JS_IsException(v[i]);
    }
    bad = bad || nlp_lsh_params(ctx, v, &k, &bands, &rows, &seed) < 0;
    for (i = 0; i < countof(nlp_lsh_keys); i++)
        JS_FreeValue(ctx, v[i]);
    if (bad)
        return JS_EXCEPTION;
    w = (NlpLsh*)calloc(1, sizeof *w);
    if (!w)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_lsh_init(&w->L, k, bands, rows, seed, NULL) != DYN_SK_OK) {
        nlp_lsh_dispose(w);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_res_wrap(ctx, new_target, nlp_lsh_class_id, w, nlp_lsh_dispose);
}

static dyn_lsh_t* nlp_lsh_of(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = dyn_res_get(ctx, this_val, nlp_lsh_class_id);
    if (!r)
        return NULL;
    dyn_res_hold(ctx, r);
    return &((NlpLsh*)r->native)->L;
}

static int nlp_lsh_id(JSContext* ctx, JSValueConst v, const char* who, uint64_t* out)
{
    if (JS_IsNumber(v)) {
        double d;
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return -1;
        if (!(d >= 0 && d <= 9007199254740991.0) || d != floor(d))
            return 0;
        *out = (uint64_t)d;
        return 1;
    }
    if (JS_IsBigInt(ctx, v)) {
        int64_t s;
        JSValue back;
        int same;
        if (JS_ToBigInt64(ctx, &s, v) < 0)
            return -1;
        back = JS_NewBigUint64(ctx, (uint64_t)s);
        if (JS_IsException(back))
            return -1;
        same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!same || (uint64_t)s == NLP_LSH_NOID)
            return 0;
        *out = (uint64_t)s;
        return 1;
    }
    JS_ThrowTypeError(ctx, "%s: id must be a number or a bigint", who);
    return -1;
}

static void nlp_lsh_sig_free(JSContext* ctx, NlpLshSig* s)
{
    free(s->own);
    JS_FreeValue(ctx, s->hold);
}

static int nlp_lsh_sig(JSContext* ctx, JSValueConst v, const char* who, NlpLshSig* s)
{
    const void* p;
    memset(s, 0, sizeof *s);
    s->hold = JS_UNDEFINED;
    if (nlp_sk_view(ctx, v, dyn_nlp_u32_class_id, who, "a Uint32Array signature", &p, &s->n, &s->hold) < 0)
        return -1;
    s->p = (const uint32_t*)p;
    if (JS_IsSharedArrayBuffer(s->hold) && s->n) {
        s->own = (uint32_t*)malloc(s->n * sizeof *s->own);
        if (!s->own) {
            nlp_lsh_sig_free(ctx, s);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(s->own, s->p, s->n * sizeof *s->own);
        s->p = s->own;
    }
    return 0;
}

static int nlp_lsh_poll(void* ctx)
{
    NlpStop* s = (NlpStop*)ctx;
    return nlp_stop(s, NLP_STOP_BYTES);
}

static JSValue nlp_lsh_added(JSContext* ctx, int rc, const char* who)
{
    switch (rc) {
    case DYN_SK_OK:
        return JS_UNDEFINED;
    case DYN_LSH_E_EXISTS:
        return JS_ThrowRangeError(ctx, "%s: id is already in the index or given twice", who);
    case DYN_LSH_E_EMPTY:
        return JS_ThrowRangeError(ctx, "%s: an empty signature (all 0xFFFFFFFF) cannot be added", who);
    case DYN_LSH_E_FULL:
        return JS_ThrowRangeError(ctx, "%s: the index holds at most %u signatures", who, DYN_LSH_MAX_ITEMS);
    case DYN_SK_STOP:
        return nlp_stop_throw(ctx, who);
    default:
        return JS_ThrowOutOfMemory(ctx);
    }
}

static JSValue nlp_lsh_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "MinHashLSH.add";
    dyn_lsh_t* L = nlp_lsh_of(ctx, this_val);
    NlpStop stop = { ctx, 0, 0 };
    NlpLshSig s;
    uint64_t id = 0;
    JSValue res;
    int r;
    if (!L)
        return JS_EXCEPTION;
    r = nlp_lsh_id(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, who, &id);
    if (r < 0)
        return JS_EXCEPTION;
    if (!r)
        return JS_ThrowRangeError(ctx, "%s: id must be an integer in [0, 2^53), or a bigint in [0, 2^64 - 1)", who);
    if (nlp_lsh_sig(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who, &s) < 0)
        return JS_EXCEPTION;
    if (s.n != L->k)
        res = JS_ThrowRangeError(ctx, "%s: signature of %zu slots, the index takes %u", who, s.n, L->k);
    else
        res = nlp_lsh_added(ctx, dyn_lsh_add(L, &id, s.p, 1, nlp_lsh_poll, &stop), who);
    nlp_lsh_sig_free(ctx, &s);
    return res;
}

static int nlp_lsh_ids(JSContext* ctx, JSValueConst v, const char* who, uint64_t** out, size_t* n)
{
    int wide = JS_IsObject(v) && JS_GetClassID(v) == nlp_sk_u64_id;
    const void* p;
    JSValue hold = JS_UNDEFINED;
    uint64_t* ids = NULL;
    size_t i;
    if (nlp_sk_view(ctx, v, wide ? nlp_sk_u64_id : dyn_nlp_u32_class_id, who, "a BigUint64Array or Uint32Array of ids", &p, n, &hold) < 0)
        return -1;
    if (*n > DYN_LSH_MAX_ITEMS) {
        JS_ThrowRangeError(ctx, "%s: the index holds at most %u signatures", who, DYN_LSH_MAX_ITEMS);
        goto fail;
    }
    ids = (uint64_t*)malloc((*n ? *n : 1) * sizeof *ids);
    if (!ids) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    for (i = 0; i < *n; i++) {
        ids[i] = wide ? ((const uint64_t*)p)[i] : ((const uint32_t*)p)[i];
        if (ids[i] == NLP_LSH_NOID) {
            JS_ThrowRangeError(ctx, "%s: id 2^64 - 1 is reserved", who);
            goto fail;
        }
    }
    JS_FreeValue(ctx, hold);
    *out = ids;
    return 0;
fail:
    free(ids);
    JS_FreeValue(ctx, hold);
    return -1;
}

static JSValue nlp_lsh_add_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "MinHashLSH.addMany";
    dyn_lsh_t* L = nlp_lsh_of(ctx, this_val);
    NlpStop stop = { ctx, 0, 0 };
    NlpLshSig s;
    uint64_t* ids = NULL;
    size_t n = 0;
    JSValue res;
    if (!L)
        return JS_EXCEPTION;
    if (nlp_lsh_ids(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, who, &ids, &n) < 0)
        return JS_EXCEPTION;
    if (nlp_lsh_sig(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who, &s) < 0) {
        free(ids);
        return JS_EXCEPTION;
    }
    if (s.n % L->k || s.n / L->k != n)
        res = JS_ThrowRangeError(ctx, "%s: %zu ids need %zu signature slots, got %zu", who, n, n * L->k, s.n);
    else
        res = nlp_lsh_added(ctx, dyn_lsh_add(L, ids, s.p, n, nlp_lsh_poll, &stop), who);
    nlp_lsh_sig_free(ctx, &s);
    free(ids);
    return res;
}

static JSValue nlp_lsh_query_failed(JSContext* ctx, const NlpLshOut* o, const char* who)
{
    if (o->over)
        return JS_ThrowRangeError(ctx, "%s: more than %zu candidates", who, NLP_LSH_HITS);
    return JS_ThrowOutOfMemory(ctx);
}

static JSValue nlp_lsh_query(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "MinHashLSH.query";
    dyn_lsh_t* L = nlp_lsh_of(ctx, this_val);
    NlpLshOut o = { 0 };
    dyn_ds_mem mem = { nlp_lsh_out_realloc, &o };
    dyn_lsh_ids_t out = { NULL, 0, 0 };
    NlpLshSig s;
    int rc;
    if (!L)
        return JS_EXCEPTION;
    if (nlp_lsh_sig(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, who, &s) < 0)
        return JS_EXCEPTION;
    if (s.n != L->k) {
        nlp_lsh_sig_free(ctx, &s);
        return JS_ThrowRangeError(ctx, "%s: signature of %zu slots, the index takes %u", who, s.n, L->k);
    }
    rc = dyn_lsh_query(L, s.p, &out, &mem);
    nlp_lsh_sig_free(ctx, &s);
    if (rc != DYN_SK_OK) {
        free(out.v);
        return nlp_lsh_query_failed(ctx, &o, who);
    }
    return nlp_typed(ctx, out.v, out.n * sizeof *out.v, JS_TYPED_ARRAY_BIG_UINT64);
}

static JSValue nlp_lsh_pair(JSContext* ctx, uint32_t* off, size_t rows, dyn_lsh_ids_t* out)
{
    JSValue offsets, ids, res;
    offsets = nlp_typed(ctx, off, (rows + 1) * sizeof *off, JS_TYPED_ARRAY_UINT32);
    if (JS_IsException(offsets)) {
        free(out->v);
        return offsets;
    }
    ids = nlp_typed(ctx, out->v, out->n * sizeof *out->v, JS_TYPED_ARRAY_BIG_UINT64);
    if (JS_IsException(ids)) {
        JS_FreeValue(ctx, offsets);
        return ids;
    }
    res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, offsets);
        JS_FreeValue(ctx, ids);
        return res;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "offsets", offsets, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, ids);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "ids", ids, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static JSValue nlp_lsh_query_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "MinHashLSH.queryMany";
    dyn_lsh_t* L = nlp_lsh_of(ctx, this_val);
    NlpStop stop = { ctx, 0, 0 };
    NlpLshOut o = { 0 };
    dyn_ds_mem mem = { nlp_lsh_out_realloc, &o };
    dyn_lsh_ids_t out = { NULL, 0, 0 };
    NlpLshSig s;
    uint32_t* off;
    size_t rows, i;
    int rc = DYN_SK_OK;
    if (!L)
        return JS_EXCEPTION;
    if (nlp_lsh_sig(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, who, &s) < 0)
        return JS_EXCEPTION;
    rows = s.n / L->k;
    if (s.n % L->k || rows > NLP_LSH_ROWS) {
        nlp_lsh_sig_free(ctx, &s);
        return JS_ThrowRangeError(ctx, "%s: takes up to %zu signatures of %u slots", who, NLP_LSH_ROWS, L->k);
    }
    off = (uint32_t*)malloc((rows + 1) * sizeof *off);
    if (!off) {
        nlp_lsh_sig_free(ctx, &s);
        return JS_ThrowOutOfMemory(ctx);
    }
    off[0] = 0;
    for (i = 0; i < rows && rc == DYN_SK_OK; i++) {
        rc = dyn_lsh_query(L, s.p + i * L->k, &out, &mem);
        off[i + 1] = (uint32_t)out.n;
        if (rc == DYN_SK_OK && nlp_stop(&stop, (size_t)L->k * sizeof *s.p + (size_t)(off[i + 1] - off[i]) * sizeof *out.v))
            rc = DYN_SK_STOP;
    }
    nlp_lsh_sig_free(ctx, &s);
    if (rc != DYN_SK_OK) {
        free(off);
        free(out.v);
        return rc == DYN_SK_STOP ? nlp_stop_throw(ctx, who) : nlp_lsh_query_failed(ctx, &o, who);
    }
    return nlp_lsh_pair(ctx, off, rows, &out);
}

static JSValue nlp_lsh_has_remove(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_lsh_t* L = nlp_lsh_of(ctx, this_val);
    uint64_t id = 0;
    int r;
    if (!L)
        return JS_EXCEPTION;
    r = nlp_lsh_id(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, magic ? "MinHashLSH.remove" : "MinHashLSH.has", &id);
    if (r < 0)
        return JS_EXCEPTION;
    if (!r)
        return JS_FALSE;
    return JS_NewBool(ctx, magic ? dyn_lsh_remove(L, id) : dyn_lsh_has(L, id));
}

static JSValue nlp_lsh_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    dyn_lsh_t* L = nlp_lsh_of(ctx, this_val);
    if (!L)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, magic == 0 ? L->k : magic == 1 ? L->bands : magic == 2 ? L->rows : L->live);
}

typedef struct {
    dyn_lsh_pack_t pack;
    char* path;
    JSValue pathv;
    int fsync, rc;
    dyn_persist_save_opt so;
    dyn_persist_err e;
} NlpLshSave;

typedef struct {
    char* path;
    int verify, rc, open_rc;
    NlpLsh* w;
    const char* why;
    dyn_persist_err e;
} NlpLshLoad;

static JSValue nlp_lsh_file_error(JSContext* ctx, const char* who, const char* path, const dyn_persist_err* e)
{
    JSValue err = JS_NewError(ctx);
    char msg[512];
    if (JS_IsException(err))
        return err;
    snprintf(msg, sizeof msg, "%s(\"%.200s\"): %s: %s", who, path, dyn_persist_strerror(e->code), e->msg);
    if (JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0
        || JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, dyn_persist_code_name(e->code)), JS_PROP_C_W_E) < 0
        || (e->sys_errno && JS_DefinePropertyValueStr(ctx, err, "errno", JS_NewInt32(ctx, e->sys_errno), JS_PROP_C_W_E) < 0)) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, err);
}

static int nlp_lsh_path(JSContext* ctx, int argc, JSValueConst* argv, const char* who, const char* const* keys,
    const char* key, int* value, char** out)
{
    char what[80];
    const char* path;
    snprintf(what, sizeof what, "%s(path, opts?): path", who);
    path = dyn_path_borrow(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, what, NULL);
    if (!path)
        return -1;
    *out = strdup(path);
    if (!*out) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (dyn_opts_bag(ctx, argc, argv, 1, keys, 1, who) || (argc > 1 && JS_IsObject(argv[1]) && dyn_opt_bool(ctx, argv[1], key, who, value))) {
        free(*out);
        *out = NULL;
        return -1;
    }
    return 0;
}

static void nlp_lsh_save_free(JSContext* ctx, NlpLshSave* j)
{
    dyn_lsh_pack_free(&j->pack);
    free(j->path);
    JS_FreeValue(ctx, j->pathv);
    free(j);
}

static NlpLshSave* nlp_lsh_save_new(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, const char* who)
{
    NlpLshSave* j = (NlpLshSave*)calloc(1, sizeof *j);
    dyn_lsh_t* L;
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    j->pathv = JS_UNDEFINED;
    j->fsync = 1;
    dyn_persist_w_init(&j->pack.w);
    if (!nlp_lsh_of(ctx, this_val) || nlp_lsh_path(ctx, argc, argv, who, nlp_lsh_save_keys, "fsync", &j->fsync, &j->path))
        goto fail;
    L = nlp_lsh_of(ctx, this_val);
    if (!L)
        goto fail;
    j->pathv = JS_DupValue(ctx, argv[0]);
    dyn_lsh_pack_free(&j->pack);
    if (dyn_lsh_pack(L, &j->pack)) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    return j;
fail:
    nlp_lsh_save_free(ctx, j);
    return NULL;
}

static int nlp_lsh_save_run(NlpLshSave* j)
{
    memset(&j->so, 0, sizeof j->so);
    j->so.fsync = j->fsync;
    j->rc = dyn_persist_save(&j->pack.w, j->path, &j->so, &j->e);
    return 0;
}

static JSValue nlp_lsh_save_done(JSContext* ctx, NlpLshSave* j, const char* who)
{
    JSValue out;
    if (j->rc)
        return nlp_lsh_file_error(ctx, who, j->path, &j->e);
    out = JS_NewObject(ctx);
    if (JS_IsException(out))
        return out;
    if (JS_DefinePropertyValueStr(ctx, out, "path", JS_DupValue(ctx, j->pathv), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, out, "bytes", JS_NewInt64(ctx, (int64_t)j->so.file_size), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, out);
        return JS_EXCEPTION;
    }
    return out;
}

static JSValue nlp_lsh_save_entry(JSContext* ctx, void* arg)
{
    NlpLshSave* j = (NlpLshSave*)arg;
    JSValue res;
    (void)DYN_OFFLOAD_CPU(nlp_lsh_save_run(j));
    res = nlp_lsh_save_done(ctx, j, "MinHashLSH.saveOffload");
    nlp_lsh_save_free(ctx, j);
    return res;
}

static JSValue nlp_lsh_save(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int offload)
{
    const char* who = offload ? "MinHashLSH.saveOffload" : "MinHashLSH.save";
    NlpLshSave* j = nlp_lsh_save_new(ctx, this_val, argc, argv, who);
    JSValue res;
    if (!j)
        return offload ? nlp_reject(ctx) : JS_EXCEPTION;
    if (offload) {
        res = dyn_fiber_start(ctx, nlp_lsh_save_entry, j);
        if (JS_IsException(res))
            nlp_lsh_save_free(ctx, j);
        return res;
    }
    (void)nlp_lsh_save_run(j);
    res = nlp_lsh_save_done(ctx, j, who);
    nlp_lsh_save_free(ctx, j);
    return res;
}

static void nlp_lsh_load_free(NlpLshLoad* j)
{
    if (j->w)
        nlp_lsh_dispose(j->w);
    free(j->path);
    free(j);
}

static void nlp_lsh_load_run(NlpLshLoad* j, dyn_lsh_poll_fn poll, void* ctx)
{
    dyn_persist_r* r = NULL;
    j->open_rc = dyn_persist_open(j->path, DYN_PERSIST_MODE_COPY, j->verify, DYN_LSH_PERSIST_TYPE, &r, &j->e);
    if (j->open_rc)
        return;
    j->w = (NlpLsh*)calloc(1, sizeof *j->w);
    if (!j->w) {
        j->rc = DYN_SK_E_NOMEM;
        dyn_persist_release(r);
        return;
    }
    j->rc = dyn_lsh_unpack(&j->w->L, r, NULL, &j->why, poll, ctx);
    if (j->rc == DYN_SK_OK && j->w->L.k < NLP_LSH_MIN_HASHES) {
        j->why = "numHashes below the minimum";
        j->rc = DYN_SK_E_ARG;
    }
    dyn_persist_release(r);
}

static int nlp_lsh_load_job(NlpLshLoad* j)
{
    nlp_lsh_load_run(j, NULL, NULL);
    return 0;
}

static JSValue nlp_lsh_load_done(JSContext* ctx, NlpLshLoad* j, JSValueConst new_target, const char* who)
{
    NlpLsh* w;
    if (j->open_rc)
        return nlp_lsh_file_error(ctx, who, j->path, &j->e);
    if (j->rc == DYN_SK_STOP)
        return nlp_stop_throw(ctx, who);
    if (j->rc == DYN_SK_E_ARG) {
        j->e.code = DYN_PERSIST_E_CORRUPT;
        j->e.sys_errno = 0;
        snprintf(j->e.msg, sizeof j->e.msg, "%s", j->why);
        return nlp_lsh_file_error(ctx, who, j->path, &j->e);
    }
    if (j->rc != DYN_SK_OK)
        return JS_ThrowOutOfMemory(ctx);
    w = j->w;
    j->w = NULL;
    return dyn_res_wrap(ctx, new_target, nlp_lsh_class_id, w, nlp_lsh_dispose);
}

static JSValue nlp_lsh_load_entry(JSContext* ctx, void* arg)
{
    NlpLshLoad* j = (NlpLshLoad*)arg;
    JSValue res;
    (void)DYN_OFFLOAD_CPU(nlp_lsh_load_job(j));
    res = nlp_lsh_load_done(ctx, j, JS_UNDEFINED, "MinHashLSH.loadOffload");
    nlp_lsh_load_free(j);
    return res;
}

static JSValue nlp_lsh_load(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int offload)
{
    const char* who = offload ? "MinHashLSH.loadOffload" : "MinHashLSH.load";
    NlpLshLoad* j = (NlpLshLoad*)calloc(1, sizeof *j);
    NlpStop stop = { ctx, 0, 0 };
    JSValue res;
    (void)this_val;
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return offload ? nlp_reject(ctx) : JS_EXCEPTION;
    }
    j->verify = 1;
    if (nlp_lsh_path(ctx, argc, argv, who, nlp_lsh_load_keys, "verify", &j->verify, &j->path)) {
        nlp_lsh_load_free(j);
        return offload ? nlp_reject(ctx) : JS_EXCEPTION;
    }
    if (offload) {
        res = dyn_fiber_start(ctx, nlp_lsh_load_entry, j);
        if (JS_IsException(res))
            nlp_lsh_load_free(j);
        return res;
    }
    nlp_lsh_load_run(j, nlp_lsh_poll, &stop);
    res = nlp_lsh_load_done(ctx, j, JS_UNDEFINED, who);
    nlp_lsh_load_free(j);
    return res;
}

static const JSCFunctionListEntry nlp_lsh_proto[] = {
    JS_CFUNC_MAGIC_DEF("save", 1, nlp_lsh_save, 0),
    JS_CFUNC_MAGIC_DEF("saveOffload", 1, nlp_lsh_save, 1),
    JS_CFUNC_DEF("add", 2, nlp_lsh_add),
    JS_CFUNC_DEF("addMany", 2, nlp_lsh_add_many),
    JS_CFUNC_DEF("query", 1, nlp_lsh_query),
    JS_CFUNC_DEF("queryMany", 1, nlp_lsh_query_many),
    JS_CFUNC_MAGIC_DEF("has", 1, nlp_lsh_has_remove, 0),
    JS_CFUNC_MAGIC_DEF("remove", 1, nlp_lsh_has_remove, 1),
    JS_CGETSET_MAGIC_DEF("numHashes", nlp_lsh_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("bands", nlp_lsh_get, NULL, 1),
    JS_CGETSET_MAGIC_DEF("rows", nlp_lsh_get, NULL, 2),
    JS_CGETSET_MAGIC_DEF("size", nlp_lsh_get, NULL, 3),
};

int nlp_lsh_declare(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExport(ctx, m, "MinHashLSH");
}

int nlp_lsh_export(JSContext* ctx, JSModuleDef* m)
{
    static const char* const name[] = { "load", "loadOffload" };
    JSValue proto, ctor;
    int i, rc;
    if (dyn_register_class(ctx, m, &nlp_lsh_class_id, &nlp_lsh_class, nlp_lsh_proto, (int)countof(nlp_lsh_proto), nlp_lsh_ctor, "MinHashLSH") < 0)
        return -1;
    proto = JS_GetClassProto(ctx, nlp_lsh_class_id);
    ctor = JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    if (JS_IsException(ctor))
        return -1;
    rc = JS_IsFunction(ctx, ctor) ? 0 : -1;
    for (i = 0; i < 2 && rc >= 0; i++)
        rc = JS_DefinePropertyValueStr(ctx, ctor, name[i], JS_NewCFunctionMagic(ctx, nlp_lsh_load, name[i], 1, JS_CFUNC_generic_magic, i),
            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, ctor);
    return rc < 0 ? -1 : 0;
}

#endif
