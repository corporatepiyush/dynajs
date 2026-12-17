#include "nlp-internal.h"
#include "core/dyn-par.h"
#include "core/sketchk/sketchk.h"

#include <math.h>
#include <stdatomic.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NLP)

#define NLP_SK_HASHES 128u
#define NLP_SK_MIN_HASHES 16u
#define NLP_SK_SHINGLE 2u
#define NLP_SK_ROWS ((int64_t)1 << 24)
#define NLP_SK_SLOTS ((uint64_t)1 << 28)
#define NLP_SK_BLOCK ((size_t)16 << 10)
#define NLP_SK_PAR_MIN ((size_t)8 << 10)
#define NLP_SK_ROW_UNITS 64u

enum { NLP_SK_SIM, NLP_SK_MIN };

JSClassID nlp_sk_u64_id;
static JSClassID nlp_sk_i32_id;

static const char* const nlp_sk_text_keys[] = { "feature", "size", "seed", "numHashes" };
static const char* const nlp_sk_hash_keys[] = { "seed", "numHashes" };

typedef struct {
    dyn_sk_featopt_t f;
    unsigned k;
} NlpSkOpt;

int nlp_sk_int(JSContext* ctx, JSValueConst v, const char* who, const char* name, unsigned lo, unsigned hi, unsigned* out)
{
    double d;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_ToFloat64(ctx, &d, v) < 0)
        return -1;
    if (!(d >= lo && d <= hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: %s must be an integer in [%u, %u]", who, name, lo, hi);
        return -1;
    }
    *out = (unsigned)d;
    return 0;
}

int nlp_sk_seed(JSContext* ctx, JSValueConst v, const char* who, uint64_t* out)
{
    double d;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_IsBigInt(ctx, v)) {
        int64_t x;
        if (JS_ToBigInt64(ctx, &x, v) < 0)
            return -1;
        *out = (uint64_t)x;
        return 0;
    }
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s: seed must be a number or a bigint", who);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0)
        return -1;
    if (!(d >= 0 && d <= 9007199254740991.0) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: a number seed must be an integer in [0, 2^53)", who);
        return -1;
    }
    *out = (uint64_t)d;
    return 0;
}

static int nlp_sk_feature(JSContext* ctx, JSValueConst v, const char* who, int* unit)
{
    const char* s;
    size_t n;
    int word, chars;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: feature must be \"word\" or \"char\"", who);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return -1;
    word = n == 4 && memcmp(s, "word", 4) == 0;
    chars = n == 4 && memcmp(s, "char", 4) == 0;
    JS_FreeCString(ctx, s);
    if (!word && !chars) {
        JS_ThrowRangeError(ctx, "%s: feature must be \"word\" or \"char\"", who);
        return -1;
    }
    *unit = chars ? DYN_SK_CHAR : DYN_SK_WORD;
    return 0;
}

static int nlp_sk_opts(JSContext* ctx, JSValueConst o, const char* who, int kind, int hashes, NlpSkOpt* r)
{
    const char* const* keys = hashes ? nlp_sk_hash_keys : nlp_sk_text_keys;
    int nkeys = hashes ? 2 : kind == NLP_SK_MIN ? 4 : 3, i, rc = -1;
    JSValue v[4] = { JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED };
    memset(r, 0, sizeof *r);
    r->f.unit = DYN_SK_WORD;
    r->f.size = NLP_SK_SHINGLE;
    r->k = NLP_SK_HASHES;
    if (JS_IsUndefined(o))
        return 0;
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    if (dyn_opts_strict(ctx, o, keys, nkeys))
        return -1;
    for (i = 0; i < nkeys && i < 4; i++) {
        v[i] = JS_GetPropertyStr(ctx, o, keys[i]);
        if (JS_IsException(v[i]))
            goto out;
    }
    if (hashes) {
        if (nlp_sk_seed(ctx, v[0], who, &r->f.seed) < 0 || nlp_sk_int(ctx, v[1], who, "numHashes", NLP_SK_MIN_HASHES, DYN_SK_MAX_HASHES, &r->k) < 0)
            goto out;
    } else if (nlp_sk_feature(ctx, v[0], who, &r->f.unit) < 0 || nlp_sk_int(ctx, v[1], who, "size", 1, DYN_SK_MAX_SHINGLE, &r->f.size) < 0 ||
        nlp_sk_seed(ctx, v[2], who, &r->f.seed) < 0 || nlp_sk_int(ctx, v[3], who, "numHashes", NLP_SK_MIN_HASHES, DYN_SK_MAX_HASHES, &r->k) < 0) {
        goto out;
    }
    rc = 0;
out:
    for (i = 0; i < nkeys; i++)
        JS_FreeValue(ctx, v[i]);
    return rc;
}

typedef struct {
    const uint8_t* held;
    size_t off, n;
    int bytes;
} NlpSkRow;

typedef struct {
    JSContext* ctx;
    NlpSkRow* rows;
    uint8_t* buf;
    size_t nrows, used, cap, total;
    uint64_t* sim;
    uint32_t* sig;
    NlpSkOpt o;
    int kind, defer_utf8;
    const char* who;
    _Atomic size_t next;
    _Atomic int stop, nomem;
    int stopped;
    size_t bad, bad_byte;
} NlpSkJob;

typedef struct {
    NlpSkJob* j;
    unsigned worker;
    dyn_sk_simhash_t sh;
    dyn_sk_minhash_t mh;
    void* work;
} NlpSkRun;

static int nlp_sk_poll(NlpSkJob* j, unsigned worker)
{
    if (worker == 0 && !j->stopped) {
        int st = dyn_fiber_cancel_state();
        if (st > 0 || (st < 0 && JS_CheckInterrupt(j->ctx) != 0)) {
            j->stopped = 1;
            atomic_store(&j->stop, 1);
        }
    }
    return atomic_load_explicit(&j->stop, memory_order_relaxed);
}

static int nlp_sk_feed(void* ctx, const uint64_t* h, size_t n)
{
    NlpSkRun* r = (NlpSkRun*)ctx;
    if (r->j->kind == NLP_SK_MIN)
        dyn_sk_minhash_add(&r->mh, h, n);
    else
        dyn_sk_simhash_add(&r->sh, h, n);
    return nlp_sk_poll(r->j, r->worker);
}

static int nlp_sk_run_init(NlpSkRun* r, NlpSkJob* j, unsigned worker)
{
    r->j = j;
    r->worker = worker;
    r->work = NULL;
    if (j->kind == NLP_SK_MIN) {
        r->work = malloc(dyn_sk_minhash_bytes(j->o.k));
        if (!r->work)
            return -1;
    }
    return 0;
}

static void nlp_sk_row(NlpSkRun* r, const uint8_t* p, size_t n, size_t i)
{
    NlpSkJob* j = r->j;
    int rc;
    if (j->kind == NLP_SK_MIN)
        (void)dyn_sk_minhash_init(&r->mh, j->o.k, j->o.f.seed, r->work);
    else
        dyn_sk_simhash_init(&r->sh, NULL);
    rc = dyn_sk_features(p, n, &j->o.f, nlp_sk_feed, r);
    if (rc != DYN_SK_OK) {
        if (rc != DYN_SK_STOP)
            atomic_store(&j->nomem, 1);
        atomic_store(&j->stop, 1);
        return;
    }
    if (j->kind == NLP_SK_MIN)
        dyn_sk_minhash_get(&r->mh, j->sig + i * j->o.k);
    else
        j->sim[i] = dyn_sk_simhash_value(&r->sh);
}

static void nlp_sk_worker(void* arg, unsigned worker, unsigned nworkers, dyn_par_t* par)
{
    NlpSkJob* j = (NlpSkJob*)arg;
    NlpSkRun r;
    size_t i;
    (void)nworkers;
    (void)par;
    if (nlp_sk_run_init(&r, j, worker) < 0) {
        atomic_store(&j->nomem, 1);
        atomic_store(&j->stop, 1);
        return;
    }
    while (!nlp_sk_poll(j, worker) && (i = atomic_fetch_add(&j->next, 1)) < j->nrows) {
        const NlpSkRow* w = &j->rows[i];
        nlp_sk_row(&r, w->held ? w->held : w->n ? j->buf + w->off : (const uint8_t*)"", w->n, i);
    }
    free(r.work);
}

static int nlp_sk_utf8(NlpSkJob* j)
{
    size_t i, since = 0;
    for (i = 0; i < j->nrows; i++) {
        const NlpSkRow* w = &j->rows[i];
        if (!w->bytes || !w->n)
            continue;
        if (!dyn_tk_utf8_valid(j->buf + w->off, w->n, &j->bad_byte)) {
            j->bad = i;
            return -1;
        }
        since += w->n + 1;
        if (since >= NLP_SK_BLOCK * 16) {
            since = 0;
            if (nlp_sk_poll(j, 0))
                return 0;
        }
    }
    return 0;
}

static int nlp_sk_work(NlpSkJob* j)
{
    size_t units = j->total + j->nrows * (j->kind == NLP_SK_MIN ? j->o.k : NLP_SK_ROW_UNITS);
    unsigned workers = dyn_par_plan(units, NLP_SK_PAR_MIN, 0);
    if (j->defer_utf8 && nlp_sk_utf8(j) < 0)
        return 0;
    if (workers > j->nrows)
        workers = j->nrows ? (unsigned)j->nrows : 1;
    (void)dyn_par_run(workers, nlp_sk_worker, j);
    return 0;
}

static void nlp_sk_free(NlpSkJob* j)
{
    size_t i;
    if (!j)
        return;
    for (i = 0; j->rows && i < j->nrows; i++)
        if (j->rows[i].held)
            JS_FreeCString(j->ctx, (const char*)j->rows[i].held);
    free(j->rows);
    free(j->buf);
    free(j->sim);
    free(j->sig);
    free(j);
}

static uint8_t* nlp_sk_room(NlpSkJob* j, size_t n)
{
    if (n > j->cap - j->used) {
        size_t cap = j->cap ? j->cap : 4096;
        uint8_t* p;
        while (n > cap - j->used) {
            if (cap > SIZE_MAX / 2)
                return NULL;
            cap *= 2;
        }
        p = (uint8_t*)realloc(j->buf, cap);
        if (!p)
            return NULL;
        j->buf = p;
        j->cap = cap;
    }
    return j->buf + j->used;
}

static int nlp_sk_take(JSContext* ctx, NlpSkJob* j, JSValueConst v, NlpSkRow* w)
{
    NlpText t;
    uint8_t high = 0;
    size_t k;
    if (nlp_text_get(ctx, v, &t, j->who, !j->defer_utf8) < 0)
        return -1;
    w->n = t.n;
    w->bytes = !t.is_string;
    j->total += t.n;
    for (k = 0; t.is_string && k < t.n; k++)
        high |= t.p[k];
    if (t.is_string && !(high & 0x80u)) {
        w->held = t.p;
        return 0;
    }
    w->off = j->used;
    if (t.n) {
        uint8_t* d = nlp_sk_room(j, t.n);
        if (!d) {
            nlp_text_free(ctx, &t);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(d, t.p, t.n);
        j->used += t.n;
    }
    nlp_text_free(ctx, &t);
    return 0;
}

static NlpSkJob* nlp_sk_collect(JSContext* ctx, int argc, JSValueConst* argv, const char* who, int kind, int defer_utf8)
{
    NlpSkOpt o;
    NlpSkJob* j;
    JSValueConst list = argc > 0 ? argv[0] : JS_UNDEFINED;
    int64_t len;
    JSValue* fast = NULL;
    uint32_t nfast = 0;
    size_t i;
    if (nlp_sk_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who, kind, 0, &o) < 0)
        return NULL;
    if (!JS_IsObject(list)) {
        JS_ThrowTypeError(ctx, "%s: texts must be an array of strings or Uint8Arrays", who);
        return NULL;
    }
    if (dyn_js_len(ctx, list, &len) < 0)
        return NULL;
    if (len < 0 || len > NLP_SK_ROWS || (kind == NLP_SK_MIN && (uint64_t)len * o.k > NLP_SK_SLOTS)) {
        JS_ThrowRangeError(ctx, "%s: at most 2^24 texts and 2^28 signature slots per call", who);
        return NULL;
    }
    j = (NlpSkJob*)calloc(1, sizeof *j);
    if (j)
        j->rows = (NlpSkRow*)calloc((size_t)len + 1, sizeof *j->rows);
    if (!j || !j->rows) {
        free(j);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    j->ctx = ctx;
    j->who = who;
    j->kind = kind;
    j->o = o;
    j->defer_utf8 = defer_utf8;
    j->bad = SIZE_MAX;
    for (i = 0; i < (size_t)len; i++) {
        JSValue el;
        int rc;
        if (i % 256 == 0) {
            if (JS_CheckInterrupt(ctx))
                goto fail;
            if (!JS_GetFastArray(ctx, list, &fast, &nfast) || (int64_t)nfast != len)
                fast = NULL;
        }
        el = nlp_elem(ctx, list, fast, nfast, (uint32_t)i);
        if (JS_IsException(el))
            goto fail;
        rc = nlp_sk_take(ctx, j, el, &j->rows[i]);
        JS_FreeValue(ctx, el);
        if (rc < 0)
            goto fail;
        j->nrows = i + 1;
    }
    if (kind == NLP_SK_MIN)
        j->sig = (uint32_t*)calloc(j->nrows ? j->nrows : 1, o.k * sizeof *j->sig);
    else
        j->sim = (uint64_t*)calloc(j->nrows ? j->nrows : 1, sizeof *j->sim);
    if (!j->sig && !j->sim) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    return j;
fail:
    nlp_sk_free(j);
    return NULL;
}

static JSValue nlp_sk_stopped(JSContext* ctx, const char* who)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    return JS_ThrowInternalError(ctx, "%s: interrupted", who);
}

static JSValue nlp_sk_finish(JSContext* ctx, NlpSkJob* j)
{
    JSValue res;
    if (j->stopped)
        return nlp_sk_stopped(ctx, j->who);
    if (atomic_load(&j->nomem))
        return JS_ThrowOutOfMemory(ctx);
    if (j->bad != SIZE_MAX)
        return JS_ThrowRangeError(ctx, "%s: input %zu is not valid UTF-8 (bad byte at offset %zu)", j->who, j->bad, j->bad_byte);
    if (j->kind == NLP_SK_MIN) {
        res = nlp_typed(ctx, j->sig, j->nrows * j->o.k * sizeof *j->sig, JS_TYPED_ARRAY_UINT32);
        j->sig = NULL;
    } else {
        res = nlp_typed(ctx, j->sim, j->nrows * sizeof *j->sim, JS_TYPED_ARRAY_BIG_UINT64);
        j->sim = NULL;
    }
    return res;
}

static JSValue nlp_sk_batch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    NlpSkJob* j = nlp_sk_collect(ctx, argc, argv, magic == NLP_SK_MIN ? "MinHashBatch" : "SimHashBatch", magic, 0);
    JSValue res;
    (void)this_val;
    if (!j)
        return JS_EXCEPTION;
    (void)nlp_sk_work(j);
    res = nlp_sk_finish(ctx, j);
    nlp_sk_free(j);
    return res;
}

static JSValue nlp_sk_entry(JSContext* ctx, void* arg)
{
    NlpSkJob* j = (NlpSkJob*)arg;
    JSValue res;
    (void)DYN_OFFLOAD_CPU(nlp_sk_work(j));
    res = nlp_sk_finish(ctx, j);
    nlp_sk_free(j);
    return res;
}

static JSValue nlp_sk_offload(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    NlpSkJob* j = nlp_sk_collect(ctx, argc, argv, magic == NLP_SK_MIN ? "MinHashBatchOffload" : "SimHashBatchOffload", magic, 1);
    JSValue p;
    (void)this_val;
    if (!j)
        return nlp_reject(ctx);
    p = dyn_fiber_start(ctx, nlp_sk_entry, j);
    if (JS_IsException(p)) {
        nlp_sk_free(j);
        return nlp_reject(ctx);
    }
    return p;
}

static JSValue nlp_sk_one(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == NLP_SK_MIN ? "MinHash" : "SimHash";
    NlpSkJob j;
    NlpSkRun r;
    NlpText t;
    uint32_t* sig = NULL;
    uint64_t sim = 0;
    (void)this_val;
    memset(&j, 0, sizeof j);
    if (nlp_sk_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who, magic, 0, &j.o) < 0)
        return JS_EXCEPTION;
    if (nlp_text_get(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &t, who, 1) < 0)
        return JS_EXCEPTION;
    j.ctx = ctx;
    j.kind = magic;
    j.sim = &sim;
    if (magic == NLP_SK_MIN)
        j.sig = sig = (uint32_t*)calloc(j.o.k, sizeof *sig);
    if ((magic == NLP_SK_MIN && !sig) || nlp_sk_run_init(&r, &j, 0) < 0) {
        free(sig);
        nlp_text_free(ctx, &t);
        return JS_ThrowOutOfMemory(ctx);
    }
    nlp_sk_row(&r, t.p, t.n, 0);
    free(r.work);
    nlp_text_free(ctx, &t);
    if (j.stopped || atomic_load(&j.nomem)) {
        free(sig);
        return j.stopped ? nlp_sk_stopped(ctx, who) : JS_ThrowOutOfMemory(ctx);
    }
    if (magic == NLP_SK_MIN)
        return nlp_typed(ctx, sig, j.o.k * sizeof *sig, JS_TYPED_ARRAY_UINT32);
    return JS_NewBigUint64(ctx, sim);
}

int nlp_sk_view(JSContext* ctx, JSValueConst v, JSClassID id, const char* who, const char* what, const void** p, size_t* n, JSValue* hold)
{
    static const uint64_t zero;
    size_t off = 0, blen = 0, bpe = 1, abn = 0;
    JSValue ab;
    uint8_t* base;
    if (!JS_IsObject(v) || JS_GetClassID(v) != id) {
        JS_ThrowTypeError(ctx, "%s: expected %s", who, what);
        return -1;
    }
    ab = JS_GetArrayBufferView(ctx, v, &off, &blen, &bpe);
    if (JS_IsException(ab))
        return -1;
    base = JS_GetArrayBuffer(ctx, &abn, ab);
    if (!base && JS_HasException(ctx)) {
        JS_FreeValue(ctx, ab);
        return -1;
    }
    if ((!base && blen) || off + blen > abn || !bpe) {
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "%s: the typed array is detached or out of range", who);
        return -1;
    }
    *p = blen ? (const void*)(base + off) : (const void*)&zero;
    *n = blen / bpe;
    *hold = ab;
    return 0;
}

static JSValue nlp_sk_minhash_hashes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "MinHashOfHashes";
    NlpSkJob j;
    dyn_sk_minhash_t mh;
    const void* p;
    const uint64_t* h;
    size_t n, i;
    JSValue hold = JS_UNDEFINED;
    void* work;
    uint32_t* sig;
    (void)this_val;
    memset(&j, 0, sizeof j);
    if (nlp_sk_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who, NLP_SK_MIN, 1, &j.o) < 0)
        return JS_EXCEPTION;
    if (nlp_sk_view(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, nlp_sk_u64_id, who, "a BigUint64Array of hashes", &p, &n, &hold) < 0)
        return JS_EXCEPTION;
    h = (const uint64_t*)p;
    j.ctx = ctx;
    work = malloc(dyn_sk_minhash_bytes(j.o.k));
    sig = (uint32_t*)malloc(j.o.k * sizeof *sig);
    if (!work || !sig) {
        free(work);
        free(sig);
        JS_FreeValue(ctx, hold);
        return JS_ThrowOutOfMemory(ctx);
    }
    (void)dyn_sk_minhash_init(&mh, j.o.k, j.o.f.seed, work);
    for (i = 0; i < n && !nlp_sk_poll(&j, 0); i += NLP_SK_BLOCK)
        dyn_sk_minhash_add(&mh, h + i, n - i < NLP_SK_BLOCK ? n - i : NLP_SK_BLOCK);
    JS_FreeValue(ctx, hold);
    if (j.stopped) {
        free(work);
        free(sig);
        return nlp_sk_stopped(ctx, who);
    }
    dyn_sk_minhash_get(&mh, sig);
    free(work);
    return nlp_typed(ctx, sig, j.o.k * sizeof *sig, JS_TYPED_ARRAY_UINT32);
}

static JSValue nlp_sk_simhash_hashes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "SimHashOfHashes";
    NlpSkJob j;
    dyn_sk_simhash_t sh;
    dyn_sk_wsimhash_t ws;
    const void *p, *q = NULL;
    const uint64_t* h;
    const int32_t* w;
    size_t n, nw = 0, i;
    JSValue hold = JS_UNDEFINED, whold = JS_UNDEFINED, res;
    (void)this_val;
    memset(&j, 0, sizeof j);
    j.ctx = ctx;
    if (nlp_sk_view(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, nlp_sk_u64_id, who, "a BigUint64Array of hashes", &p, &n, &hold) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (nlp_sk_view(ctx, argv[1], nlp_sk_i32_id, who, "an Int32Array of weights", &q, &nw, &whold) < 0) {
            JS_FreeValue(ctx, hold);
            return JS_EXCEPTION;
        }
        if (nw != n) {
            JS_FreeValue(ctx, hold);
            JS_FreeValue(ctx, whold);
            return JS_ThrowRangeError(ctx, "%s: %zu weights for %zu hashes", who, nw, n);
        }
    }
    h = (const uint64_t*)p;
    w = (const int32_t*)q;
    dyn_sk_simhash_init(&sh, NULL);
    dyn_sk_wsimhash_init(&ws);
    for (i = 0; i < n && !nlp_sk_poll(&j, 0); i += NLP_SK_BLOCK) {
        size_t m = n - i < NLP_SK_BLOCK ? n - i : NLP_SK_BLOCK;
        if (w)
            dyn_sk_wsimhash_add(&ws, h + i, w + i, m);
        else
            dyn_sk_simhash_add(&sh, h + i, m);
    }
    res = j.stopped ? nlp_sk_stopped(ctx, who) : JS_NewBigUint64(ctx, w ? dyn_sk_wsimhash_value(&ws) : dyn_sk_simhash_value(&sh));
    JS_FreeValue(ctx, hold);
    JS_FreeValue(ctx, whold);
    return res;
}

static JSValue nlp_sk_jaccard(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char who[] = "MinHashJaccard";
    const uint32_t *a, *b;
    const void *p, *q;
    size_t na, nb;
    JSValue ha = JS_UNDEFINED, hb = JS_UNDEFINED, res;
    (void)this_val;
    if (nlp_sk_view(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, dyn_nlp_u32_class_id, who, "a Uint32Array signature", &p, &na, &ha) < 0)
        return JS_EXCEPTION;
    if (nlp_sk_view(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, dyn_nlp_u32_class_id, who, "a Uint32Array signature", &q, &nb, &hb) < 0) {
        JS_FreeValue(ctx, ha);
        return JS_EXCEPTION;
    }
    a = (const uint32_t*)p;
    b = (const uint32_t*)q;
    if (na != nb)
        res = JS_ThrowRangeError(ctx, "%s: signatures of %zu and %zu slots", who, na, nb);
    else
        res = JS_NewFloat64(ctx, dyn_sk_minhash_jaccard(a, b, na));
    JS_FreeValue(ctx, ha);
    JS_FreeValue(ctx, hb);
    return res;
}

static const JSCFunctionListEntry nlp_sk_funcs[] = {
    JS_CFUNC_MAGIC_DEF("MinHash", 1, nlp_sk_one, NLP_SK_MIN),
    JS_CFUNC_MAGIC_DEF("MinHashBatch", 1, nlp_sk_batch, NLP_SK_MIN),
    JS_CFUNC_MAGIC_DEF("MinHashBatchOffload", 1, nlp_sk_offload, NLP_SK_MIN),
    JS_CFUNC_DEF("MinHashOfHashes", 1, nlp_sk_minhash_hashes),
    JS_CFUNC_DEF("MinHashJaccard", 2, nlp_sk_jaccard),
    JS_CFUNC_MAGIC_DEF("SimHash", 1, nlp_sk_one, NLP_SK_SIM),
    JS_CFUNC_MAGIC_DEF("SimHashBatch", 1, nlp_sk_batch, NLP_SK_SIM),
    JS_CFUNC_MAGIC_DEF("SimHashBatchOffload", 1, nlp_sk_offload, NLP_SK_SIM),
    JS_CFUNC_DEF("SimHashOfHashes", 1, nlp_sk_simhash_hashes),
};

int nlp_sketch_declare(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, nlp_sk_funcs, (int)countof(nlp_sk_funcs));
}

static JSClassID nlp_sk_class_of(JSContext* ctx, JSTypedArrayEnum type)
{
    JSValue zero = JS_NewInt32(ctx, 0), ta;
    JSValueConst args[1];
    JSClassID id;
    args[0] = zero;
    ta = JS_NewTypedArray(ctx, 1, args, type);
    JS_FreeValue(ctx, zero);
    if (JS_IsException(ta))
        return 0;
    id = JS_GetClassID(ta);
    JS_FreeValue(ctx, ta);
    return id;
}

int nlp_sketch_export(JSContext* ctx, JSModuleDef* m)
{
    nlp_sk_u64_id = nlp_sk_class_of(ctx, JS_TYPED_ARRAY_BIG_UINT64);
    nlp_sk_i32_id = nlp_sk_class_of(ctx, JS_TYPED_ARRAY_INT32);
    if (!nlp_sk_u64_id || !nlp_sk_i32_id)
        return -1;
    return JS_SetModuleExportList(ctx, m, nlp_sk_funcs, (int)countof(nlp_sk_funcs));
}

#endif
