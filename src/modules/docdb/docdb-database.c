#include <math.h>
#include "docdb-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_DOCDB)

static void db_dispose(void* p)
{
    DocDb* d = p;
    if (!d)
        return;
    docdb_streams_detach(d);
    dd_db_free(d->db);
    free(d);
}

char* docdb_dup_path_val(JSContext* ctx, JSValueConst v, const char* who)
{
    if (JS_IsString(v)) {
        const char* s = dyn_nat_cstring_nonul(ctx, v, who);
        if (!s)
            return NULL;
        if (s[0] == '\0') {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "%s: path must not be empty", who);
            return NULL;
        }
        char* out = strdup(s);
        JS_FreeCString(ctx, s);
        if (!out)
            JS_ThrowOutOfMemory(ctx);
        return out;
    }
    size_t plen = 0u;
    const char* p = dyn_path_borrow(ctx, v, who, &plen);
    if (!p)
        return NULL;
    if (plen == 0u) {
        JS_ThrowTypeError(ctx, "%s: path must not be empty", who);
        return NULL;
    }
    char* out = malloc(plen + 1u);
    if (!out) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    memcpy(out, p, plen);
    out[plen] = '\0';
    return out;
}

static int parse_db_opts(JSContext* ctx, JSValueConst opts, int mode, dd_db_opts_t* dopts, char** path_owned,
    uint32_t* ring_cap, const char* who)
{
    static const char* const ctor_keys[] = {
        "name", "changeStreamCapacity", "path", "partitionSize", "metaPartitionSize", "maxResidentBytes", "preload",
    };
    static const char* const open_keys[] = {
        "path", "changeStreamCapacity", "readOnly", "preload", "partitionSize", "metaPartitionSize", "maxResidentBytes",
    };
    static const char* const load_keys[] = {
        "path", "changeStreamCapacity", "preload", "partitionSize", "metaPartitionSize", "maxResidentBytes",
    };
    const int is_open = (mode == 1);
    const char* const* keys = (mode == 1) ? open_keys : (mode == 2 ? load_keys : ctor_keys);
    int nkeys = (mode == 1) ? (int)countof(open_keys) : (mode == 2 ? (int)countof(load_keys) : (int)countof(ctor_keys));
    uint64_t cap = 0;
    int ro = 0, preload = 0;
    JSValue pv, psv, mpsv, mrv;
    memset(dopts, 0, sizeof *dopts);
    *path_owned = NULL;
    *ring_cap = 0u;
    if (JS_IsUndefined(opts) || JS_IsNull(opts))
        return 0;
    if (!JS_IsObject(opts) || JS_IsArray(ctx, opts)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    if (dyn_opts_strict(ctx, opts, keys, nkeys) < 0)
        return -1;
    if (docdb_opt_u64(ctx, opts, "changeStreamCapacity", &cap) < 0)
        return -1;
    if (cap > (1u << 24)) {
        docdb_throw_code(ctx, DD_E_BADVALUE, "changeStreamCapacity must be at most %u", 1u << 24);
        return -1;
    }
    *ring_cap = (uint32_t)cap;
    if (is_open && docdb_opt_bool(ctx, opts, "readOnly", 0, &ro) < 0)
        return -1;
    if (docdb_opt_bool(ctx, opts, "preload", 0, &preload) < 0)
        return -1;
    dopts->read_only = (uint8_t)(ro != 0);
    dopts->preload = (uint8_t)(preload != 0);

    if (docdb_opt(ctx, opts, "path", &pv) < 0)
        return -1;
    if (!JS_IsUndefined(pv) && !JS_IsNull(pv)) {
        *path_owned = docdb_dup_path_val(ctx, pv, who);
        JS_FreeValue(ctx, pv);
        if (!*path_owned)
            return -1;
        dopts->path = *path_owned;
    } else {
        JS_FreeValue(ctx, pv);
    }

    if (docdb_opt(ctx, opts, "partitionSize", &psv) < 0)
        goto fail;
    if (!JS_IsUndefined(psv)) {
        double d = 0.0;
        if (!JS_IsNumber(psv) || JS_ToFloat64(ctx, &d, psv) < 0 || !isfinite(d) || d != floor(d)
            || d < (double)DDCAT_MIN_PART_SIZE || d > (double)DDCAT_MAX_PART_SIZE
            || !ddcat_is_pow2_u32((uint32_t)d)) {
            JS_FreeValue(ctx, psv);
            JS_ThrowRangeError(ctx, "%s: partitionSize must be a power of 2 in [65536, 67108864]", who);
            goto fail;
        }
        dopts->partition_size = (uint32_t)d;
    }
    JS_FreeValue(ctx, psv);

    if (docdb_opt(ctx, opts, "metaPartitionSize", &mpsv) < 0)
        goto fail;
    if (!JS_IsUndefined(mpsv)) {
        double d = 0.0;
        if (!JS_IsNumber(mpsv) || JS_ToFloat64(ctx, &d, mpsv) < 0 || !isfinite(d) || d != floor(d)
            || d < (double)DDCAT_MIN_META_PART_SIZE || d > (double)DDCAT_MAX_META_PART_SIZE
            || !ddcat_is_pow2_u32((uint32_t)d)) {
            JS_FreeValue(ctx, mpsv);
            JS_ThrowRangeError(ctx, "%s: metaPartitionSize must be a power of 2 in [16384, 16777216]", who);
            goto fail;
        }
        dopts->meta_partition_size = (uint32_t)d;
    }
    JS_FreeValue(ctx, mpsv);

    if (docdb_opt(ctx, opts, "maxResidentBytes", &mrv) < 0)
        goto fail;
    if (!JS_IsUndefined(mrv)) {
        double d = 0.0;
        if (!JS_IsNumber(mrv) || JS_ToFloat64(ctx, &d, mrv) < 0 || !isfinite(d) || d != floor(d)
            || d < (double)DDCAT_MIN_PART_SIZE || d > 9007199254740991.0) {
            JS_FreeValue(ctx, mrv);
            JS_ThrowRangeError(ctx, "%s: maxResidentBytes must be an integer >= 65536", who);
            goto fail;
        }
        dopts->max_resident_bytes = (uint64_t)d;
    }
    JS_FreeValue(ctx, mrv);
    return 0;
fail:
    free(*path_owned);
    *path_owned = NULL;
    return -1;
}

static int ring_cap_opt(JSContext* ctx, JSValueConst opts, uint32_t* out)
{
    static const char* const keys[] = { "changeStreamCapacity" };
    uint64_t v = 0;
    if (dyn_opts_strict(ctx, opts, keys, countof(keys)) < 0
        || docdb_opt_u64(ctx, opts, "changeStreamCapacity", &v) < 0)
        return -1;
    if (v == 0)
        return 0;
    if (v > (1u << 24)) {
        docdb_throw_code(ctx, DD_E_BADVALUE, "changeStreamCapacity must be at most %u", 1u << 24);
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static JSValue db_wrap_native(JSContext* ctx, JSValueConst new_target, dd_db* native, uint32_t cap)
{
    DocDb* d = calloc(1, sizeof *d);
    if (!d) {
        dd_db_free(native);
        return JS_ThrowOutOfMemory(ctx);
    }
    d->db = native;
    if (cap)
        d->db->ring_default = (int)cap;
    d->ctx = ctx;
    d->db->owner = d;
    d->db->on_drop = docdb_streams_on_drop;
    return dyn_res_wrap(ctx, new_target, docdb_db_class_id, d, db_dispose);
}

static JSValue db_new_obj(JSContext* ctx, JSValueConst new_target, const char* name, size_t n, JSValueConst opts)
{
    dd_db_opts_t dopts;
    char* path_owned = NULL;
    uint32_t cap = 0;
    char* nm;
    dd_err e = { 0 };
    dd_db* native;
    if (parse_db_opts(ctx, opts, 0, &dopts, &path_owned, &cap, "Database") < 0)
        return JS_EXCEPTION;
    nm = malloc(n + 1);
    if (!nm) {
        free(path_owned);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(nm, name, n);
    nm[n] = 0;
    native = dd_db_new_opts(nm, &dopts, &e);
    free(nm);
    free(path_owned);
    if (!native)
        return e.code ? docdb_throw(ctx, &e) : JS_ThrowOutOfMemory(ctx);
    return db_wrap_native(ctx, new_target, native, cap);
}

JSValue docdb_db_open_static(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dd_db_opts_t dopts;
    char* path_owned = NULL;
    uint32_t cap = 0;
    dd_err e = { 0 };
    dd_db* native;
    (void)this_val;
    if (argc != 1 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]) || JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "Database.open(options): options object with path is required");
    if (parse_db_opts(ctx, argv[0], 1, &dopts, &path_owned, &cap, "Database.open") < 0)
        return JS_EXCEPTION;
    if (!path_owned || !path_owned[0]) {
        free(path_owned);
        return JS_ThrowTypeError(ctx, "Database.open: options.path is required");
    }
    native = dd_db_open(path_owned, &dopts, &e);
    free(path_owned);
    if (!native)
        return e.code ? docdb_throw(ctx, &e) : JS_ThrowOutOfMemory(ctx);
    return db_wrap_native(ctx, JS_UNDEFINED, native, cap);
}

JSValue docdb_db_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    const char* name = "test";
    size_t n = 4;
    JSValue r;
    int own = 0;
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Database: expected a single options object");
    JSValueConst opts = argc == 1 ? argv[0] : JS_UNDEFINED;
    if (!JS_IsUndefined(opts) && !JS_IsNull(opts)) {
        if (!JS_IsObject(opts) || JS_IsArray(ctx, opts))
            return JS_ThrowTypeError(ctx, "Database: options must be an object");
        JSValue nv = docdb_get_own_prop(ctx, opts, "name");
        if (JS_IsException(nv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(nv)) {
            if (!JS_IsString(nv)) {
                JS_FreeValue(ctx, nv);
                return JS_ThrowTypeError(ctx, "Database: options.name must be a string");
            }
            name = JS_ToCStringLen(ctx, &n, nv);
            JS_FreeValue(ctx, nv);
            if (!name)
                return JS_EXCEPTION;
            own = 1;
            if (n == 0 || memchr(name, 0, n) || memchr(name, '.', n) || memchr(name, '/', n)) {
                JS_FreeCString(ctx, name);
                return docdb_throw_code(ctx, DD_E_BADVALUE, "invalid database name");
            }
        } else {
            JS_FreeValue(ctx, nv);
        }
    }
    r = db_new_obj(ctx, new_target, name, n, opts);
    if (own)
        JS_FreeCString(ctx, name);
    return r;
}

static char* path_arg_owned(JSContext* ctx, int argc, JSValueConst* argv, const char* who)
{
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "%s(path): path must be a Path or string", who);
        return NULL;
    }
    return docdb_dup_path_val(ctx, argv[0], who);
}

JSValue docdb_db_load_static(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dd_db_opts_t dopts;
    char* path = NULL;
    uint32_t cap = 0u;
    dd_err e = { 0 };
    dd_db* native;
    JSValue obj, p;
    DocDb* d;
    (void)this_val;
    if (argc != 1 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]) || JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "Database.load(options): options object with path is required");
    if (parse_db_opts(ctx, argv[0], 2, &dopts, &path, &cap, "Database.load") < 0)
        return JS_EXCEPTION;
    if (!path || !path[0]) {
        free(path);
        return JS_ThrowTypeError(ctx, "Database.load: options.path is required");
    }
    dopts.path = NULL;
    native = dd_db_new_opts("test", &dopts, &e);
    if (!native) {
        free(path);
        return e.code ? docdb_throw(ctx, &e) : JS_ThrowOutOfMemory(ctx);
    }
    obj = db_wrap_native(ctx, JS_UNDEFINED, native, cap);
    if (JS_IsException(obj)) {
        free(path);
        return obj;
    }
    d = docdb_db_get(ctx, obj);
    p = d ? docdb_load(ctx, obj, d, path, 3) : JS_EXCEPTION;
    free(path);
    JS_FreeValue(ctx, obj);
    return p;
}

static JSValue db_name(JSContext* ctx, JSValueConst this_val)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    if (!d)
        return JS_EXCEPTION;
    return JS_NewStringWtf8(ctx, d->db->name ? d->db->name : "");
}

static JSValue name_arg(JSContext* ctx, int argc, JSValueConst* argv, const char** s, size_t* n, const char* who)
{
    dd_err e = { 0 };
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "%s(name): name must be a string", who);
    *s = JS_ToCStringLen(ctx, n, argv[0]);
    if (!*s)
        return JS_EXCEPTION;
    if (dd_coll_name_ok(*s, *n, &e) < 0) {
        JS_FreeCString(ctx, *s);
        *s = NULL;
        return docdb_throw(ctx, &e);
    }
    return JS_UNDEFINED;
}

static JSValue db_collection(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    const char* s = NULL;
    size_t n = 0;
    JSValue r;
    if (!d)
        return JS_EXCEPTION;
    if (JS_IsException(name_arg(ctx, argc, argv, &s, &n, "collection")))
        return JS_EXCEPTION;
    r = docdb_coll_new(ctx, this_val, s, n);
    JS_FreeCString(ctx, s);
    return r;
}

static JSValue db_create_collection(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    const char* s = NULL;
    size_t n = 0;
    dd_coll* c;
    dd_err e = { 0 };
    uint32_t cap = 0;
    JSValue r;
    dyn_bson_w ob;
    if (!d)
        return JS_EXCEPTION;
    if (JS_IsException(name_arg(ctx, argc, argv, &s, &n, "createCollection")))
        return JS_EXCEPTION;
    if (dd_db_find(d->db, s, n)) {
        r = docdb_throw_code(ctx, DD_E_NSEXISTS, "Collection %s.%s already exists.", d->db->name ? d->db->name : "", s);
        JS_FreeCString(ctx, s);
        return r;
    }
    dyn_bson_w_init(&ob);
    if (ring_cap_opt(ctx, opts, &cap) < 0 || docdb_encode_opt_doc(ctx, opts, &ob, "options") < 0) {
        JS_FreeCString(ctx, s);
        dyn_bson_w_free(&ob);
        return JS_EXCEPTION;
    }
    if (dd_db_find(d->db, s, n)) {
        r = docdb_throw_code(ctx, DD_E_NSEXISTS, "Collection %s.%s already exists.", d->db->name ? d->db->name : "", s);
        JS_FreeCString(ctx, s);
        dyn_bson_w_free(&ob);
        return r;
    }
    c = dd_db_create(d->db, s, n, &e);
    if (!c) {
        JS_FreeCString(ctx, s);
        dyn_bson_w_free(&ob);
        return docdb_throw(ctx, &e);
    }
    d->gen++;
    if (cap)
        c->ring_cap = cap;
    if (ob.n > 5) {
        c->options = ob.p;
        c->options_n = ob.n;
        ob.p = NULL;
    }
    if (d->db->is_disk)
        (void)dd_db_sync_catalog(d->db, 0, 0);
    dyn_bson_w_free(&ob);
    r = docdb_coll_new(ctx, this_val, s, n);
    JS_FreeCString(ctx, s);
    return r;
}

static JSValue db_list_collections(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    JSValue arr;
    int i;
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    for (i = 0; i < d->db->ncoll && !JS_IsException(arr); i++)
        JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, JS_NewStringLenWtf8(ctx, d->db->coll[i]->name, d->db->coll[i]->name_n), JS_PROP_C_W_E);
    return arr;
}

static JSValue db_drop_collection(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    const char* s = NULL;
    size_t n = 0;
    int r;
    if (!d)
        return JS_EXCEPTION;
    if (d->db->read_only)
        return docdb_throw_code(ctx, DD_E_RDONLY, "dropCollection: database is read-only");
    if (JS_IsException(name_arg(ctx, argc, argv, &s, &n, "dropCollection")))
        return JS_EXCEPTION;
    r = dd_db_drop(d->db, s, n);
    JS_FreeCString(ctx, s);
    d->gen++;
    return JS_NewBool(ctx, r);
}

static JSValue db_persist(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    char* path;
    int do_fsync;
    JSValue r;
    if (!d)
        return JS_EXCEPTION;
    if (argc > 0 && (JS_IsString(argv[0]) || dyn_value_is_path(argv[0]))) {
        static const char* const keys[] = { "fsync" };
        if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, keys, countof(keys)) < 0
            || docdb_opt_bool(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "fsync", 1, &do_fsync) < 0)
            return JS_EXCEPTION;
        path = docdb_dup_path_val(ctx, argv[0], "persist");
        if (!path)
            return JS_EXCEPTION;
        r = docdb_persist(ctx, this_val, d, NULL, path, do_fsync);
        free(path);
        return r;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]))
        return JS_ThrowTypeError(ctx, "persist: unexpected second argument without snapshot path");
    if (argc == 0 || JS_IsUndefined(argv[0])
        || (JS_IsObject(argv[0]) && !JS_IsArray(ctx, argv[0]) && !JS_IsFunction(ctx, argv[0]))) {
        static const char* const pkeys[] = { "full" };
        int full = 0;
        JSValueConst opt = argc > 0 ? argv[0] : JS_UNDEFINED;
        if (dyn_opts_strict(ctx, opt, pkeys, countof(pkeys)) < 0
            || docdb_opt_bool(ctx, opt, "full", 0, &full) < 0)
            return JS_EXCEPTION;
        return docdb_maint_op(ctx, this_val, d, NULL, 0u, DOCDB_MAINT_PERSIST, full);
    }
    return JS_ThrowTypeError(ctx, "persist: expected optional { full } options or a snapshot Path/string");
}

static JSValue db_compact(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    return docdb_maint_op(ctx, this_val, d, NULL, 0u, DOCDB_MAINT_DB_COMPACT, 0);
}

static JSValue db_verify(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    return docdb_maint_op(ctx, this_val, d, NULL, 0u, DOCDB_MAINT_DB_VERIFY, 0);
}

static JSValue db_evict_cold(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    dd_db_evict_cold(d->db);
    return JS_UNDEFINED;
}

JSValue docdb_mmap_stats_obj(JSContext* ctx, const dd_mmap_stats_t* st)
{
    JSValue r = JS_NewObject(ctx);
    if (JS_IsException(r))
        return r;
    JS_DefinePropertyValueStr(ctx, r, "isDisk", JS_NewBool(ctx, st->is_disk), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "readOnly", JS_NewBool(ctx, st->read_only), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "partitionSize", JS_NewUint32(ctx, st->partition_size), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "metaPartitionSize", JS_NewUint32(ctx, st->meta_partition_size), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "maxResidentBytes", JS_NewFloat64(ctx, (double)st->max_resident_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "diskBytes", JS_NewFloat64(ctx, (double)st->disk_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "mappedBytes", JS_NewFloat64(ctx, (double)st->mapped_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "residentBytes", JS_NewFloat64(ctx, (double)st->resident_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "dirtyPages", JS_NewFloat64(ctx, (double)st->dirty_pages), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "partitionCount", JS_NewFloat64(ctx, (double)st->partition_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "slabCount", JS_NewFloat64(ctx, (double)st->slab_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "persistCount", JS_NewFloat64(ctx, (double)st->persist_count), JS_PROP_C_W_E);
    return r;
}

static JSValue db_mmap_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    dd_mmap_stats_t st;
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    dd_db_mmap_stats(d->db, &st);
    return docdb_mmap_stats_obj(ctx, &st);
}

static JSValue db_load(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    char* path;
    int merge;
    JSValue r;
    if (!d)
        return JS_EXCEPTION;
    if (d->db->read_only)
        return docdb_throw_code(ctx, DD_E_RDONLY, "load: database is read-only");
    static const char* const keys[] = { "merge" };
    if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, keys, countof(keys)) < 0
        || docdb_opt_bool(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "merge", 0, &merge) < 0)
        return JS_EXCEPTION;
    path = path_arg_owned(ctx, argc, argv, "load");
    if (!path)
        return JS_EXCEPTION;
    r = docdb_load(ctx, this_val, d, path, merge ? 0 : 1);
    free(path);
    return r;
}

static JSValue db_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = docdb_db_get(ctx, this_val);
    JSValue r;
    double docs = 0, bytes = 0, ixs = 0, keys = 0;
    int i, k;
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    for (i = 0; i < d->db->ncoll; i++) {
        dd_coll* c = d->db->coll[i];
        docs += c->count;
        bytes += (double)dd_docstore_live_bytes(c->store);
        ixs += c->nix;
        for (k = 0; k < c->nix; k++)
            keys += (double)c->ix[k]->entries;
    }
    r = JS_NewObject(ctx);
    if (JS_IsException(r))
        return r;
    JS_DefinePropertyValueStr(ctx, r, "collections", JS_NewInt32(ctx, d->db->ncoll), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "documents", JS_NewFloat64(ctx, docs), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "dataBytes", JS_NewFloat64(ctx, bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "indexes", JS_NewFloat64(ctx, ixs), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "indexEntries", JS_NewFloat64(ctx, keys), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "retiredBytes", JS_NewFloat64(ctx, (double)d->db->retired_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, r, "pinnedSnapshots", JS_NewInt32(ctx, d->db->npins), JS_PROP_C_W_E);
    return r;
}

const JSCFunctionListEntry docdb_db_funcs[] = {
    JS_CGETSET_DEF("name", db_name, NULL),
    JS_CFUNC_DEF("collection", 1, db_collection),
    JS_CFUNC_DEF("createCollection", 1, db_create_collection),
    JS_CFUNC_DEF("listCollections", 0, db_list_collections),
    JS_CFUNC_DEF("dropCollection", 1, db_drop_collection),
    JS_CFUNC_DEF("persist", 0, db_persist),
    JS_CFUNC_DEF("compact", 0, db_compact),
    JS_CFUNC_DEF("verify", 0, db_verify),
    JS_CFUNC_DEF("evictCold", 0, db_evict_cold),
    JS_CFUNC_DEF("mmapStats", 0, db_mmap_stats),
    JS_CFUNC_DEF("load", 1, db_load),
    JS_CFUNC_DEF("stats", 0, db_stats),
    JS_CFUNC_MAGIC_DEF("watch", 0, docdb_watch, 1),
};

const int docdb_db_nfuncs = (int)countof(docdb_db_funcs);

#endif
