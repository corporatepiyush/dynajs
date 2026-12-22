#include "fts-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTS)

#include "core/dyn-fstk.h"
#include "cutils.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FTS_SAFE_INT 9007199254740991ull
#define FTS_LIMIT_MAX (1u << 24)
#define FTS_ENTRIES_MAX (1u << 28)
#define FTS_STEPS 4096u
#define FTS_INLINE_BYTES 16384u
#define FTS_INLINE_ENTRIES 512u
#define FTS_DUPLICATE (-100)

static JSClassID fts_dict_class_id;

typedef struct {
    /* owned: freed by fts_dict_dispose; f is a view into it */
    uint8_t* image;
    size_t len, tracked;
    fstk_t f;
} fts_dict;

typedef struct {
    /* off while the arena can still move, p once it is final */
    union {
        size_t off;
        const uint8_t* p;
    } at;
    uint64_t value;
    uint32_t len;
} fts_ent;

typedef struct {
    uint8_t* arena;
    size_t used, cap;
    fts_ent* ent;
    size_t n, ent_cap;
    /* owned by the job until it is wrapped into the resource object */
    fts_dict* d;
    size_t dup;
    int rc;
} fts_job;

static void fts_dict_dispose(void* native)
{
    fts_dict* d = native;
    if (d) {
        if (d->tracked)
            dyn_nat_untrack(d->tracked);
        free(d->image);
    }
    free(d);
}

static const JSClassDef fts_dict_class = {
    "TermDictionary",
    .finalizer = dyn_res_finalizer,
};

static void fts_job_free(fts_job* j)
{
    if (!j)
        return;
    dyn_nat_free(j->arena);
    dyn_nat_free(j->ent);
    fts_dict_dispose(j->d);
    free(j);
}

static fts_job* fts_job_new(JSContext* ctx)
{
    fts_job* j = calloc(1, sizeof *j);
    if (j)
        j->d = calloc(1, sizeof *j->d);
    if (!j || !j->d) {
        fts_job_free(j);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return j;
}

static JSValue fts_rejected(JSContext* ctx)
{
    JSValue funcs[2], p, e, r;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    e = JS_GetException(ctx);
    p = JS_NewPromiseCapability(ctx, funcs);
    if (!JS_IsException(p)) {
        r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&e);
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, p);
            p = JS_EXCEPTION;
        }
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
    }
    JS_FreeValue(ctx, e);
    return p;
}

static JSValue fts_throw(JSContext* ctx, int rc, const char* who)
{
    if (rc == FSTK_E_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == FSTK_E_LIMIT)
        return JS_ThrowRangeError(ctx, "TermDictionary.%s: the dictionary image would exceed its limit", who);
    if (rc == FSTK_E_UTF8)
        return JS_ThrowTypeError(ctx, "TermDictionary.%s: the query must be a well-formed string", who);
    return JS_ThrowSyntaxError(ctx, "TermDictionary.%s: not a valid term dictionary image", who);
}

/* The returned bytes are released with JS_FreeCString. */
static const char* fts_string(JSContext* ctx, JSValueConst v, const char* who, size_t* n)
{
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "TermDictionary.%s: a string is required", who);
        return NULL;
    }
    return JS_ToCStringLen(ctx, n, v);
}

static int fts_value(JSContext* ctx, JSValueConst v, uint64_t* out)
{
    if (JS_IsNumber(v)) {
        double d;
        if (JS_ToFloat64(ctx, &d, v))
            return -1;
        if (!(d >= 0 && d <= (double)FTS_SAFE_INT) || d != floor(d))
            goto range;
        *out = (uint64_t)d;
        return 0;
    }
    if (JS_IsBigInt(ctx, v)) {
        int64_t s;
        JSValue back;
        int same;
        if (JS_ToBigInt64(ctx, &s, v))
            return -1;
        back = JS_NewBigUint64(ctx, (uint64_t)s);
        if (JS_IsException(back))
            return -1;
        same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!same)
            goto range;
        *out = (uint64_t)s;
        return 0;
    }
    JS_ThrowTypeError(ctx, "TermDictionary.build: a value must be a number or a bigint");
    return -1;
range:
    JS_ThrowRangeError(ctx, "TermDictionary.build: a value must be a safe non-negative integer or a bigint below 2^64");
    return -1;
}

static int fts_push(JSContext* ctx, fts_job* j, const char* term, size_t len, uint64_t value)
{
    fts_ent* e;
    if (j->n == j->ent_cap) {
        size_t cap = j->ent_cap ? j->ent_cap * 2 : 16;
        e = dyn_nat_realloc(j->ent, cap * sizeof *e);
        if (!e)
            goto oom;
        j->ent = e;
        j->ent_cap = cap;
    }
    if (len > j->cap - j->used) {
        size_t cap = j->cap ? j->cap * 2 : 256;
        uint8_t* a;
        if (cap < j->used + len)
            cap = j->used + len;
        a = dyn_nat_realloc(j->arena, cap);
        if (!a)
            goto oom;
        j->arena = a;
        j->cap = cap;
    }
    if (len)
        memcpy(j->arena + j->used, term, len);
    e = &j->ent[j->n++];
    e->at.off = j->used;
    e->len = (uint32_t)len;
    e->value = value;
    j->used += len;
    return 0;
oom:
    JS_ThrowOutOfMemory(ctx);
    return -1;
}

static int fts_take_entry(JSContext* ctx, fts_job* j, JSValueConst entry)
{
    JSValue term, value = JS_UNDEFINED;
    const char* s = NULL;
    uint64_t v = 0;
    size_t n = 0;
    int rc = -1, pair = JS_IsArray(ctx, entry);
    if (pair <= 0) {
        if (!pair)
            JS_ThrowTypeError(ctx, "TermDictionary.build: every entry must be a [term, value] array");
        return -1;
    }
    term = JS_GetPropertyUint32(ctx, entry, 0);
    if (JS_IsException(term))
        return -1;
    value = JS_GetPropertyUint32(ctx, entry, 1);
    if (JS_IsException(value))
        goto done;
    s = fts_string(ctx, term, "build", &n);
    if (!s)
        goto done;
    if (dyn_wtf8_has_surrogate(s, n)) {
        JS_ThrowTypeError(ctx, "TermDictionary.build: a term must be a well-formed string");
        goto done;
    }
    if (n > FSTK_MAX_TERM) {
        JS_ThrowRangeError(ctx, "TermDictionary.build: a term is limited to 65535 UTF-8 bytes");
        goto done;
    }
    if (fts_value(ctx, value, &v))
        goto done;
    rc = fts_push(ctx, j, s, n, v);
done:
    if (s)
        JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, value);
    JS_FreeValue(ctx, term);
    return rc;
}

static int fts_snapshot(JSContext* ctx, fts_job* j, JSValueConst entries)
{
    int64_t n, i;
    int array = JS_IsArray(ctx, entries);
    if (array <= 0) {
        if (!array)
            JS_ThrowTypeError(ctx, "TermDictionary.build: entries must be an array");
        return -1;
    }
    if (dyn_js_len(ctx, entries, &n))
        return -1;
    if (n > FTS_ENTRIES_MAX) {
        JS_ThrowRangeError(ctx, "TermDictionary.build: too many entries");
        return -1;
    }
    if (n > 0) {
        size_t cap = n < 4096 ? (size_t)n : 4096;
        j->ent = dyn_nat_malloc(cap * sizeof *j->ent);
        if (!j->ent) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        j->ent_cap = cap;
    }
    for (i = 0; i < n; i++) {
        JSValue entry = JS_GetPropertyUint32(ctx, entries, (uint32_t)i);
        int rc;
        if (JS_IsException(entry))
            return -1;
        rc = fts_take_entry(ctx, j, entry);
        JS_FreeValue(ctx, entry);
        if (rc || ((i & 255) == 255 && JS_CheckInterrupt(ctx)))
            return -1;
    }
    return 0;
}

static int fts_ent_cmp(const void* a, const void* b)
{
    const fts_ent *x = a, *y = b;
    size_t m = x->len < y->len ? x->len : y->len;
    int c = m ? memcmp(x->at.p, y->at.p, m) : 0;
    return c ? c : (x->len > y->len) - (x->len < y->len);
}

static int fts_build_work(fts_job* j)
{
    fstk_builder_t* b;
    size_t i;
    int sorted = 1;
    for (i = 0; i < j->n; i++)
        j->ent[i].at.p = j->arena ? j->arena + j->ent[i].at.off : (const uint8_t*)"";
    for (i = 1; i < j->n && sorted; i++)
        sorted = fts_ent_cmp(&j->ent[i - 1], &j->ent[i]) <= 0;
    if (!sorted)
        qsort(j->ent, j->n, sizeof *j->ent, fts_ent_cmp);
    for (i = 1; i < j->n; i++)
        if (!fts_ent_cmp(&j->ent[i - 1], &j->ent[i])) {
            j->dup = i;
            return FTS_DUPLICATE;
        }
    b = fstk_builder_new(NULL);
    j->rc = b ? FSTK_OK : FSTK_E_NOMEM;
    for (i = 0; i < j->n && !j->rc; i++)
        j->rc = fstk_builder_add(b, j->ent[i].at.p, j->ent[i].len, j->ent[i].value);
    dyn_nat_free(j->ent);
    dyn_nat_free(j->arena);
    j->ent = NULL;
    j->arena = NULL;
    if (!j->rc)
        j->rc = fstk_builder_finish(b, &j->d->image, &j->d->len);
    fstk_builder_free(b);
    if (!j->rc && j->d->len) {
        if (dyn_nat_track(j->d->len))
            j->rc = FSTK_E_NOMEM;
        else
            j->d->tracked = j->d->len;
    }
    if (!j->rc)
        j->rc = fstk_attach(&j->d->f, j->d->image, j->d->len);
    return j->rc;
}

static JSValue fts_job_result(JSContext* ctx, fts_job* j, const char* who)
{
    JSValue r;
    if (j->rc == FTS_DUPLICATE) {
        r = JS_ThrowTypeError(ctx, "TermDictionary.build: duplicate term (%zu of %zu in byte order)", j->dup + 1, j->n);
    } else if (j->rc) {
        r = fts_throw(ctx, j->rc, who);
    } else {
        r = dyn_res_wrap(ctx, JS_UNDEFINED, fts_dict_class_id, j->d, fts_dict_dispose);
        j->d = NULL;
    }
    fts_job_free(j);
    return r;
}

static JSValue fts_build_entry(JSContext* ctx, void* arg)
{
    fts_job* j = arg;
    j->rc = DYN_OFFLOAD_CPU_IF(j->n > FTS_INLINE_ENTRIES || j->used > FTS_INLINE_BYTES, fts_build_work(j));
    return fts_job_result(ctx, j, "build");
}

static JSValue fts_open_entry(JSContext* ctx, void* arg)
{
    fts_job* j = arg;
    j->rc = DYN_OFFLOAD_CPU_IF(j->d->len > FTS_INLINE_BYTES, fstk_open_utf8(&j->d->f, j->d->image, j->d->len));
    return fts_job_result(ctx, j, "open");
}

static JSValue fts_start(JSContext* ctx, DynFiberEntry* entry, fts_job* j)
{
    JSValue p = dyn_fiber_start(ctx, entry, j);
    if (JS_IsException(p))
        fts_job_free(j);
    return p;
}

static JSValue fts_build(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    fts_job* j = fts_job_new(ctx);
    (void)this_val;
    (void)argc;
    if (!j)
        return fts_rejected(ctx);
    if (fts_snapshot(ctx, j, argv[0])) {
        fts_job_free(j);
        return fts_rejected(ctx);
    }
    return fts_start(ctx, fts_build_entry, j);
}

static int fts_is_bytes(JSContext* ctx, JSValueConst v)
{
    JSValue ab = JS_UNDEFINED;
    double off, len;
    int type = -1;
    if (JS_GetBufferKind(v) != JS_BUFFER_KIND_VIEW)
        return JS_GetBufferKind(v) == JS_BUFFER_KIND_BUFFER;
    if (JS_GetViewInfo(ctx, v, &ab, &off, &len, &type) < 0)
        return -1;
    JS_FreeValue(ctx, ab);
    return type == JS_TYPED_ARRAY_UINT8;
}

/* The copy is what gets validated, so a SharedArrayBuffer writer cannot change it afterwards. */
static int fts_copy_bytes(JSContext* ctx, fts_dict* d, JSValueConst v)
{
    size_t off = 0, len = 0, total = 0, bpe = 1;
    int ok = fts_is_bytes(ctx, v);
    JSValue ab = JS_UNDEFINED;
    const uint8_t* base;
    if (ok <= 0) {
        if (!ok)
            JS_ThrowTypeError(ctx, "TermDictionary.open: bytes must be a Uint8Array or an ArrayBuffer");
        return -1;
    }
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW) {
        ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        if (JS_IsException(ab))
            return -1;
        base = JS_GetArrayBuffer(ctx, &total, ab);
        JS_FreeValue(ctx, ab);
    } else {
        base = JS_GetArrayBuffer(ctx, &total, v);
        len = total;
    }
    if (!base) {
        if (JS_HasException(ctx))
            return -1;
        total = 0;
    }
    if (off > total || len > total - off) {
        JS_ThrowRangeError(ctx, "TermDictionary.open: the view is out of bounds");
        return -1;
    }
    if (len > FSTK_MAX_IMAGE) {
        JS_ThrowRangeError(ctx, "TermDictionary.open: the image is too large");
        return -1;
    }
    if (len && dyn_nat_track(len)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    d->image = malloc(len ? len : 1);
    if (!d->image) {
        if (len)
            dyn_nat_untrack(len);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    d->tracked = len;
    if (base && len)
        memcpy(d->image, base + off, len);
    d->len = len;
    return 0;
}

static JSValue fts_open(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    fts_job* j = fts_job_new(ctx);
    (void)this_val;
    (void)argc;
    if (!j)
        return fts_rejected(ctx);
    if (fts_copy_bytes(ctx, j->d, argv[0])) {
        fts_job_free(j);
        return fts_rejected(ctx);
    }
    return fts_start(ctx, fts_open_entry, j);
}

static fts_dict* fts_this(JSContext* ctx, JSValueConst this_val)
{
    return dyn_res_native(ctx, this_val, fts_dict_class_id);
}

static JSValue fts_new_value(JSContext* ctx, uint64_t v)
{
    return v <= FTS_SAFE_INT ? JS_NewInt64(ctx, (int64_t)v) : JS_NewBigUint64(ctx, v);
}

static JSValue fts_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int has)
{
    const fts_dict* d;
    const char* s;
    uint64_t v = 0;
    size_t n;
    int rc;
    (void)argc;
    d = fts_this(ctx, this_val);
    if (!d)
        return JS_EXCEPTION;
    s = fts_string(ctx, argv[0], has ? "has" : "get", &n);
    if (!s)
        return JS_EXCEPTION;
    rc = fstk_get(&d->f, (const uint8_t*)s, n, &v);
    JS_FreeCString(ctx, s);
    if (rc < 0)
        return fts_throw(ctx, rc, has ? "has" : "get");
    if (has)
        return JS_NewBool(ctx, rc);
    return rc ? fts_new_value(ctx, v) : JS_UNDEFINED;
}

static int fts_known_keys(JSContext* ctx, JSValueConst opts, const char* const* keys, const char* who)
{
    JSPropertyEnum* tab;
    uint32_t n, i;
    int rc = 0;
    if (JS_IsUndefined(opts))
        return 0;
    if (!JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "TermDictionary.%s: options must be an object", who);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, opts, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY))
        return -1;
    for (i = 0; i < n && !rc; i++) {
        JSValue av = JS_AtomToValue(ctx, tab[i].atom);
        const char* k;
        size_t klen = 0;
        const char* const* want = keys;
        if (JS_IsException(av)) {
            rc = -1;
            break;
        }
        if (JS_IsSymbol(av)) {
            JS_FreeValue(ctx, av);
            JS_ThrowTypeError(ctx, "TermDictionary.%s: unknown symbol option", who);
            rc = -1;
            break;
        }
        k = JS_ToCStringLen(ctx, &klen, av);
        JS_FreeValue(ctx, av);
        if (!k) {
            rc = -1;
            break;
        }
        for (; *want; want++) {
            size_t wl = strlen(*want);
            if (wl == klen && memcmp(*want, k, klen) == 0)
                break;
        }
        if (!*want) {
            JS_ThrowTypeError(ctx, "TermDictionary.%s: unknown option \"%.40s\"", who, k);
            rc = -1;
        }
        JS_FreeCString(ctx, k);
    }
    JS_FreePropertyEnum(ctx, tab, n);
    return rc;
}

static int fts_opt_int(JSContext* ctx, JSValueConst opts, const char* name, uint32_t max, uint32_t* out)
{
    JSValue v;
    double d;
    int rc = 0;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "TermDictionary: %s must be a number", name);
        rc = -1;
    } else if (JS_ToFloat64(ctx, &d, v)) {
        rc = -1;
    } else if (!(d >= 0 && d <= max) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "TermDictionary: %s must be an integer in 0..%u", name, max);
        rc = -1;
    } else {
        *out = (uint32_t)d;
    }
    JS_FreeValue(ctx, v);
    return rc;
}

static int fts_opt_bool(JSContext* ctx, JSValueConst opts, const char* name, int* out)
{
    JSValue v;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "TermDictionary: %s must be a boolean", name);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    return 0;
}

static JSValue fts_hit(JSContext* ctx, const fstk_hit_t* h, int fuzzy)
{
    JSValue v[3];
    v[0] = JS_NewStringLen(ctx, (const char*)h->term, h->len);
    if (JS_IsException(v[0]))
        return v[0];
    v[1] = fts_new_value(ctx, h->value);
    if (JS_IsException(v[1])) {
        JS_FreeValue(ctx, v[0]);
        return v[1];
    }
    v[2] = JS_NewInt32(ctx, (int32_t)h->distance);
    return JS_NewArrayFrom(ctx, fuzzy ? 3 : 2, v);
}

typedef struct {
    JSValue hit;
    unsigned distance;
} fts_item;

typedef struct {
    /* owned: hit values and the array are released by fts_results */
    fts_item* item;
    uint32_t n, cap;
    uint32_t per[FSTK_MAX_EDITS + 1];
} fts_found;

static int fts_keep(JSContext* ctx, fts_found* found, const fstk_hit_t* h, int fuzzy)
{
    fts_item* item;
    if (found->n == found->cap) {
        uint32_t cap = found->cap ? found->cap * 2 : 16;
        item = realloc(found->item, (size_t)cap * sizeof *item);
        if (!item) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        found->item = item;
        found->cap = cap;
    }
    item = &found->item[found->n];
    item->hit = fts_hit(ctx, h, fuzzy);
    if (JS_IsException(item->hit))
        return -1;
    item->distance = h->distance;
    found->per[h->distance <= FSTK_MAX_EDITS ? h->distance : FSTK_MAX_EDITS]++;
    found->n++;
    return 0;
}

static int fts_collect(JSContext* ctx, fstk_iter_t* it, uint32_t limit, int fuzzy, fts_found* found, const char* who)
{
    fstk_hit_t h;
    uint32_t seen = 0;
    while (found->per[0] < limit) {
        int rc = fstk_iter_next(it, FTS_STEPS, &h);
        if (rc == FSTK_DONE)
            break;
        if (rc == FSTK_MORE) {
            if (JS_CheckInterrupt(ctx))
                return -1;
            continue;
        }
        if (rc < 0) {
            fts_throw(ctx, rc, who);
            return -1;
        }
        if ((++seen & 255) == 0 && JS_CheckInterrupt(ctx))
            return -1;
        if (found->per[h.distance <= FSTK_MAX_EDITS ? h.distance : FSTK_MAX_EDITS] < limit && fts_keep(ctx, found, &h, fuzzy))
            return -1;
    }
    return 0;
}

/* Frees the iterator. */
static JSValue fts_results(JSContext* ctx, fstk_iter_t* it, uint32_t limit, int fuzzy, const char* who)
{
    fts_found found = { 0 };
    JSValue out = JS_EXCEPTION;
    uint32_t total = 0, i;
    unsigned k;
    if (!fts_collect(ctx, it, limit, fuzzy, &found, who))
        out = JS_NewArray(ctx);
    for (k = 0; k <= FSTK_MAX_EDITS && !JS_IsException(out); k++)
        for (i = 0; i < found.n && total < limit; i++) {
            if (found.item[i].distance != k)
                continue;
            if (JS_DefinePropertyValueUint32(ctx, out, total++, JS_DupValue(ctx, found.item[i].hit), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, out);
                out = JS_EXCEPTION;
                break;
            }
        }
    for (i = 0; i < found.n; i++)
        JS_FreeValue(ctx, found.item[i].hit);
    free(found.item);
    fstk_iter_free(it);
    return out;
}

static JSValue fts_prefix(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "limit", NULL };
    JSValueConst opts = argv[1];
    uint32_t limit = 10;
    const fts_dict* d;
    fstk_iter_t* it = NULL;
    const char* s;
    size_t n;
    int rc;
    (void)argc;
    if (fts_known_keys(ctx, opts, keys, "prefix") || fts_opt_int(ctx, opts, "limit", FTS_LIMIT_MAX, &limit))
        return JS_EXCEPTION;
    s = fts_string(ctx, argv[0], "prefix", &n);
    if (!s)
        return JS_EXCEPTION;
    d = fts_this(ctx, this_val);
    if (!d) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    if (n > FSTK_MAX_TERM) {
        JS_FreeCString(ctx, s);
        return JS_NewArray(ctx);
    }
    rc = fstk_prefix(&d->f, (const uint8_t*)s, n, &it);
    JS_FreeCString(ctx, s);
    if (rc)
        return fts_throw(ctx, rc, "prefix");
    return fts_results(ctx, it, limit, 0, "prefix");
}

static JSValue fts_fuzzy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "limit", "maxEdits", "transpositions", NULL };
    JSValueConst opts = argv[1];
    uint32_t limit = 10, edits = FSTK_MAX_EDITS;
    int trans = 1, rc;
    const fts_dict* d;
    fstk_iter_t* it = NULL;
    const char* s;
    size_t n;
    (void)argc;
    if (fts_known_keys(ctx, opts, keys, "fuzzy") || fts_opt_int(ctx, opts, "limit", FTS_LIMIT_MAX, &limit)
        || fts_opt_int(ctx, opts, "maxEdits", FSTK_MAX_EDITS, &edits) || fts_opt_bool(ctx, opts, "transpositions", &trans))
        return JS_EXCEPTION;
    s = fts_string(ctx, argv[0], "fuzzy", &n);
    if (!s)
        return JS_EXCEPTION;
    d = fts_this(ctx, this_val);
    if (!d) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    if (dyn_wtf8_has_surrogate(s, n)) {
        JS_FreeCString(ctx, s);
        return fts_throw(ctx, FSTK_E_UTF8, "fuzzy");
    }
    if (n > FSTK_MAX_TERM || n > 4 * ((size_t)d->f.max_len + edits)) {
        JS_FreeCString(ctx, s);
        return JS_NewArray(ctx);
    }
    rc = fstk_fuzzy(&d->f, (const uint8_t*)s, n, edits, trans, &it);
    JS_FreeCString(ctx, s);
    if (rc)
        return fts_throw(ctx, rc, "fuzzy");
    return fts_results(ctx, it, limit, 1, "fuzzy");
}

static JSValue fts_size(JSContext* ctx, JSValueConst this_val)
{
    const fts_dict* d = fts_this(ctx, this_val);
    return d ? JS_NewInt64(ctx, (int64_t)d->f.n_terms) : JS_EXCEPTION;
}

static JSValue fts_serialize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const fts_dict* d = fts_this(ctx, this_val);
    (void)argc;
    (void)argv;
    return d ? dyn_nat_u8_copy(ctx, d->image, d->len) : JS_EXCEPTION;
}

static JSValue fts_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "TermDictionary: use TermDictionary.build() or TermDictionary.open()");
}

static const JSCFunctionListEntry fts_dict_proto[] = {
    JS_CFUNC_MAGIC_DEF("get", 1, fts_get, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, fts_get, 1),
    JS_CFUNC_DEF("prefix", 2, fts_prefix),
    JS_CFUNC_DEF("fuzzy", 2, fts_fuzzy),
    JS_CFUNC_DEF("serialize", 0, fts_serialize),
    JS_CGETSET_DEF("size", fts_size, NULL),
};

static const JSCFunctionListEntry fts_dict_static[] = {
    JS_CFUNC_DEF("build", 1, fts_build),
    JS_CFUNC_DEF("open", 1, fts_open),
};

static int fts_register(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto, ctor;
    int rc;
    if (dyn_register_class(ctx, m, &fts_dict_class_id, &fts_dict_class, fts_dict_proto, countof(fts_dict_proto),
            fts_ctor, "TermDictionary"))
        return -1;
    proto = JS_GetClassProto(ctx, fts_dict_class_id);
    ctor = JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    if (JS_IsException(ctor))
        return -1;
    rc = JS_SetPropertyFunctionList(ctx, ctor, fts_dict_static, countof(fts_dict_static));
    JS_FreeValue(ctx, ctor);
    if (rc)
        return rc;
    return fts_register_index(ctx, m);
}

int js_nat_init_fts(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:fts", fts_register);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "TermDictionary"))
        return -1;
    return JS_AddModuleExport(ctx, m, "Index");
}

#endif
