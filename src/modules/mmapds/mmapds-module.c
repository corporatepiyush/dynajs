#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

static int mds_js_opts_strict_for(JSContext* ctx, JSValueConst opt_val, const char* who, int* out_allow_ro)
{
    size_t wlen = who ? strlen(who) : 0u;
    int is_open = (wlen > 5u && strcmp(who + wlen - 5u, ".open") == 0);
    *out_allow_ro = is_open;
    if (is_open) {
        static const char* const open_keys[] = {
            "path", "readOnly", "preload", "partitionSize", "metaPartitionSize", "maxResidentBytes",
        };
        return dyn_opts_strict(ctx, opt_val, open_keys, (int)countof(open_keys));
    }

    static const struct {
        const char* who;
        const char* extra[6];
    } class_extra[] = {
        { "BloomFilter", { "bits", "hashes", "seed", NULL, NULL, NULL } },
        { "CountMinSketch", { "width", "depth", "seed", NULL, NULL, NULL } },
        { "HyperLogLog", { "precision", "seed", NULL, NULL, NULL, NULL } },
        { "CuckooFilter", { "capacity", "seed", NULL, NULL, NULL, NULL } },
        { "BitSet", { "size", NULL, NULL, NULL, NULL, NULL } },
        { "Fenwick", { "size", "values", NULL, NULL, NULL, NULL } },
        { "Fenwick.from", { "values", NULL, NULL, NULL, NULL, NULL } },
        { "SegTree", { "size", "values", "op", NULL, NULL, NULL } },
        { "SegTree.from", { "values", "op", NULL, NULL, NULL, NULL } },
        { "UnionFind", { "size", NULL, NULL, NULL, NULL, NULL } },
        { "CSRGraph", { "nodes", "edges", "directed", NULL, NULL, NULL } },
        { "Heap", { "capacity", NULL, NULL, NULL, NULL, NULL } },
        { "MinMaxHeap", { "capacity", NULL, NULL, NULL, NULL, NULL } },
        { "IndexedHeap", { "max", "capacity", NULL, NULL, NULL, NULL } },
        { "Deque", { "capacity", NULL, NULL, NULL, NULL, NULL } },
        { "RingBuffer", { "capacity", NULL, NULL, NULL, NULL, NULL } },
        { "ConsistentHash", { "replicas", "seed", NULL, NULL, NULL, NULL } },
        { "TopK", { "k", NULL, NULL, NULL, NULL, NULL } },
        { "SuffixArray", { "text", "cache", NULL, NULL, NULL, NULL } },
        { "RBTree", { "keys", NULL, NULL, NULL, NULL, NULL } },
        { "WBTree", { "keys", NULL, NULL, NULL, NULL, NULL } },
        { "SkipList", { "keys", NULL, NULL, NULL, NULL, NULL } },
        { "PatriciaTrie", { "keys", NULL, NULL, NULL, NULL, NULL } },
        { "RStarTree", { "dims", NULL, NULL, NULL, NULL, NULL } },
        { "TDigest", { "compression", NULL, NULL, NULL, NULL, NULL } },
        { "InvertedIndex", { "k1", "b", "stopWords", NULL, NULL, NULL } },
        { "Graph", { "directed", "weighted", NULL, NULL, NULL, NULL } },
        { "LRU", { "capacity", "ttlMs", "maxSize", "allowStale", "updateAgeOnGet", NULL } },
        { "KDTree", { "dims", "points", NULL, NULL, NULL, NULL } },
        { "BKDTree", { "values", "type", "dims", "leafSize", "docIds", NULL } },
        { "SyntaxTree", { "columns", "kinds", "roles", NULL, NULL, NULL } },
        { "SyntaxTree.fromParents", { "columns", "kinds", "roles", NULL, NULL, NULL } },
    };

    const char* keys[12];
    int n = 0;
    keys[n++] = "path";
    keys[n++] = "preload";
    keys[n++] = "partitionSize";
    keys[n++] = "metaPartitionSize";
    keys[n++] = "maxResidentBytes";
    if (who) {
        for (size_t i = 0u; i < countof(class_extra); i++) {
            if (strcmp(who, class_extra[i].who) == 0) {
                for (int j = 0; j < 6 && class_extra[i].extra[j]; j++)
                    keys[n++] = class_extra[i].extra[j];
                break;
            }
        }
    }
    return dyn_opts_strict(ctx, opt_val, keys, n);
}

int mds_js_is_plain_opts(JSContext* ctx, JSValueConst v)
{
    if (!JS_IsObject(v) || JS_IsNull(v) || JS_IsArray(ctx, v) || JS_IsFunction(ctx, v))
        return 0;
    return mds_is_plain_object(ctx, v);
}

JSValue mds_js_get_own_prop(JSContext* ctx, JSValueConst obj, const char* name)
{
    JSAtom atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL)
        return JS_EXCEPTION;
    int own = JS_GetOwnProperty(ctx, NULL, obj, atom);
    if (own <= 0) {
        JS_FreeAtom(ctx, atom);
        return own < 0 ? JS_EXCEPTION : JS_UNDEFINED;
    }
    JSValue v = JS_GetProperty(ctx, obj, atom);
    JS_FreeAtom(ctx, atom);
    return v;
}

int mds_js_parse_opts(JSContext* ctx, JSValueConst opt_val, const char* preset_path, mds_opts_t* out,
    const char** out_path_hold, JSValue* out_path_val, const char* who)
{
    memset(out, 0, sizeof(*out));
    out->path = preset_path;
    *out_path_hold = NULL;
    *out_path_val = JS_UNDEFINED;
    if (JS_IsUndefined(opt_val) || JS_IsNull(opt_val))
        return 0;
    int plain = mds_js_is_plain_opts(ctx, opt_val);
    if (plain < 0)
        return -1;
    if (!plain) {
        JS_ThrowTypeError(ctx, "%s: options must be a plain object", who);
        return -1;
    }
    int allow_ro = 0;
    if (mds_js_opts_strict_for(ctx, opt_val, who, &allow_ro) < 0)
        return -1;

    if (!preset_path) {
        JSValue pv = mds_js_get_own_prop(ctx, opt_val, "path");
        if (JS_IsException(pv))
            return -1;
        if (!JS_IsUndefined(pv) && !JS_IsNull(pv)) {
            size_t plen = 0;
            const char* ps = dyn_path_borrow(ctx, pv, who, &plen);
            if (!ps) {
                JS_FreeValue(ctx, pv);
                return -1;
            }
            if (plen == 0) {
                JS_FreeValue(ctx, pv);
                JS_ThrowTypeError(ctx, "%s: path must not be empty", who);
                return -1;
            }
            out->path = ps;
            *out_path_hold = ps;
            *out_path_val = pv;
        } else {
            JS_FreeValue(ctx, pv);
        }
    } else {
        JSValue pv = mds_js_get_own_prop(ctx, opt_val, "path");
        if (JS_IsException(pv))
            return -1;
        if (!JS_IsUndefined(pv)) {
            JS_FreeValue(ctx, pv);
            JS_ThrowTypeError(ctx, "%s: options.path is not allowed when path is passed separately", who);
            return -1;
        }
        JS_FreeValue(ctx, pv);
    }

    if (allow_ro) {
        JSValue rov = mds_js_get_own_prop(ctx, opt_val, "readOnly");
        if (JS_IsException(rov))
            goto fail;
        if (!JS_IsUndefined(rov)) {
            if (!JS_IsBool(rov)) {
                JS_FreeValue(ctx, rov);
                JS_ThrowTypeError(ctx, "%s: readOnly must be a boolean", who);
                goto fail;
            }
            out->read_only = (uint8_t)JS_ToBool(ctx, rov);
        }
        JS_FreeValue(ctx, rov);
    }

    JSValue plv = mds_js_get_own_prop(ctx, opt_val, "preload");
    if (JS_IsException(plv))
        goto fail;
    if (!JS_IsUndefined(plv)) {
        if (!JS_IsBool(plv)) {
            JS_FreeValue(ctx, plv);
            JS_ThrowTypeError(ctx, "%s: preload must be a boolean", who);
            goto fail;
        }
        out->preload = (uint8_t)JS_ToBool(ctx, plv);
    }
    JS_FreeValue(ctx, plv);

    JSValue psv = mds_js_get_own_prop(ctx, opt_val, "partitionSize");
    if (JS_IsException(psv))
        goto fail;
    if (!JS_IsUndefined(psv)) {
        double d = 0.0;
        if (!JS_IsNumber(psv) || JS_ToFloat64(ctx, &d, psv) < 0 || !isfinite(d) || d != floor(d)
            || d < (double)MDS_MIN_PART_SIZE || d > (double)MDS_MAX_PART_SIZE
            || !mds_is_pow2_u32((uint32_t)d)) {
            JS_FreeValue(ctx, psv);
            JS_ThrowRangeError(ctx, "%s: partitionSize must be a power of 2 in [65536, 67108864]", who);
            goto fail;
        }
        out->partition_size = (uint32_t)d;
    }
    JS_FreeValue(ctx, psv);

    JSValue mpsv = mds_js_get_own_prop(ctx, opt_val, "metaPartitionSize");
    if (JS_IsException(mpsv))
        goto fail;
    if (!JS_IsUndefined(mpsv)) {
        double d = 0.0;
        if (!JS_IsNumber(mpsv) || JS_ToFloat64(ctx, &d, mpsv) < 0 || !isfinite(d) || d != floor(d)
            || d < (double)MDS_MIN_META_PART_SIZE || d > (double)MDS_MAX_META_PART_SIZE
            || !mds_is_pow2_u32((uint32_t)d)) {
            JS_FreeValue(ctx, mpsv);
            JS_ThrowRangeError(ctx, "%s: metaPartitionSize must be a power of 2 in [16384, 16777216]", who);
            goto fail;
        }
        out->meta_partition_size = (uint32_t)d;
    }
    JS_FreeValue(ctx, mpsv);

    JSValue mrv = mds_js_get_own_prop(ctx, opt_val, "maxResidentBytes");
    if (JS_IsException(mrv))
        goto fail;
    if (!JS_IsUndefined(mrv)) {
        double d = 0.0;
        if (!JS_IsNumber(mrv) || JS_ToFloat64(ctx, &d, mrv) < 0 || !isfinite(d) || d != floor(d)
            || d < (double)MDS_MIN_PART_SIZE || d > 9007199254740991.0) {
            JS_FreeValue(ctx, mrv);
            JS_ThrowRangeError(ctx, "%s: maxResidentBytes must be an integer >= 65536", who);
            goto fail;
        }
        out->max_resident_bytes = (uint64_t)d;
    }
    JS_FreeValue(ctx, mrv);

    if (out->read_only && !out->path) {
        JS_ThrowTypeError(ctx, "%s: readOnly requires path", who);
        goto fail;
    }
    return 0;

fail:
    mds_js_release_opts(ctx, *out_path_hold, *out_path_val);
    *out_path_hold = NULL;
    *out_path_val = JS_UNDEFINED;
    return -1;
}

void mds_js_release_opts(JSContext* ctx, const char* path_hold, JSValue path_val)
{
    (void)path_hold;
    if (!JS_IsUndefined(path_val))
        JS_FreeValue(ctx, path_val);
}

JSValue mds_js_throw(JSContext* ctx, int err, const char* who)
{
    switch (err) {
    case MDS_ERR_OOM:
        return JS_ThrowOutOfMemory(ctx);
    case MDS_ERR_RDONLY:
        return JS_ThrowTypeError(ctx, "%s: structure is read-only", who);
    case MDS_ERR_TYPE:
        return JS_ThrowTypeError(ctx,
            "%s: value must be structured data (primitives, bigint, string, Uint8Array, Date, RegExp, plain Array/Object without cycles)",
            who);
    case MDS_ERR_INVALID:
        return JS_ThrowTypeError(ctx, "%s: invalid argument or options", who);
    case MDS_ERR_BUSY:
        return JS_ThrowTypeError(ctx, "%s: concurrent async operation in progress", who);
    case MDS_ERR_CLOSED:
        return JS_ThrowTypeError(ctx, "%s: structure is closed", who);
    case MDS_ERR_LOCKED:
        return JS_ThrowInternalError(ctx, "%s: path is locked by another writer", who);
    case MDS_ERR_DIRTY:
        return JS_ThrowInternalError(ctx, "%s: store has unclean DIRTY flag (unclean shutdown)", who);
    case MDS_ERR_CORRUPT:
        return JS_ThrowInternalError(ctx, "%s: checksum or format corruption detected", who);
    case MDS_ERR_NOTFOUND:
        return JS_ThrowInternalError(ctx, "%s: store path not found", who);
    case MDS_ERR_FULL:
        return JS_ThrowRangeError(ctx, "%s: capacity limit exceeded", who);
    default:
        return JS_ThrowInternalError(ctx, "%s: I/O error", who);
    }
}


JSValue mds_js_common_stats(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who)
{
    MDS_GET_OBJ(obj, ctx, this_val, class_id, 0, who);
    if (!obj)
        return JS_EXCEPTION;
    mds_stats_t s;
    obj->ops->stats(obj->st, &s);
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    JS_DefinePropertyValueStr(ctx, o, "partitionSize", JS_NewInt64(ctx, (int64_t)s.partition_size), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "metaPartitionSize", JS_NewInt64(ctx, (int64_t)s.meta_partition_size), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "maxResidentBytes", JS_NewInt64(ctx, (int64_t)s.max_resident_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "partCount", JS_NewInt64(ctx, (int64_t)s.part_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "metaPartCount", JS_NewInt64(ctx, (int64_t)s.meta_part_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "liveParts", JS_NewInt64(ctx, (int64_t)s.live_parts), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "dirtyParts", JS_NewInt64(ctx, (int64_t)s.dirty_parts), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "slabCount", JS_NewInt64(ctx, (int64_t)s.slab_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "mappedSlabs", JS_NewInt64(ctx, (int64_t)s.mapped_slabs), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "mappedBytes", JS_NewInt64(ctx, (int64_t)s.mapped_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "residentBytes", JS_NewInt64(ctx, (int64_t)s.resident_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "diskBytes", JS_NewInt64(ctx, (int64_t)s.disk_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "bgHints", JS_NewInt64(ctx, (int64_t)s.bg_hints), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "persistCount", JS_NewInt64(ctx, (int64_t)s.persist_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "isDisk", s.is_disk ? JS_TRUE : JS_FALSE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "readOnly", s.read_only ? JS_TRUE : JS_FALSE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "usingMmap", s.using_mmap ? JS_TRUE : JS_FALSE, JS_PROP_C_W_E);
    return o;
}

void mds_js_common_dispose(void* native)
{
    mds_js_obj_t* obj = (mds_js_obj_t*)native;
    if (!obj)
        return;
    if (obj->st && obj->ops) {
        (void)obj->ops->close_fn(obj->st);
        obj->st = NULL;
    }
    if (obj->locks_init) {
        pthread_rwlock_destroy(&obj->io_rwlock);
        obj->locks_init = 0u;
    }
    free(obj);
}

static uint64_t mds_js_random_seed(void)
{
    uint64_t s = 0u;
#if defined(__APPLE__)
    arc4random_buf(&s, sizeof(s));
#else
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, &s, sizeof(s));
        close(fd);
        if (n == (ssize_t)sizeof(s))
            return s;
    }
    s = (uint64_t)(uintptr_t)&s ^ 0x9E3779B97F4A7C15ull;
#endif
    return s;
}

int mds_js_parse_seed(JSContext* ctx, JSValueConst opt_val, uint64_t* out_seed, const char* who)
{
    *out_seed = mds_js_random_seed();
    if (JS_IsUndefined(opt_val) || JS_IsNull(opt_val))
        return 0;
    if (!JS_IsObject(opt_val))
        return 0;
    JSValue sv = mds_js_get_own_prop(ctx, opt_val, "seed");
    if (JS_IsException(sv))
        return -1;
    if (JS_IsUndefined(sv)) {
        JS_FreeValue(ctx, sv);
        return 0;
    }
    if (JS_IsBigInt(ctx, sv)) {
        int64_t iv = 0;
        if (JS_ToBigInt64(ctx, &iv, sv) < 0) {
            JS_FreeValue(ctx, sv);
            JS_ThrowRangeError(ctx, "%s: seed bigint out of uint64 range", who);
            return -1;
        }
        uint64_t u = (uint64_t)iv;
        JSValue back = JS_NewBigUint64(ctx, u);
        int eq = !JS_IsException(back) && JS_StrictEq(ctx, back, sv);
        JS_FreeValue(ctx, back);
        JS_FreeValue(ctx, sv);
        if (!eq) {
            JS_ThrowRangeError(ctx, "%s: seed bigint must be in [0, 2^64-1]", who);
            return -1;
        }
        *out_seed = u;
        return 0;
    }
    if (JS_IsNumber(sv)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, sv) < 0 || !isfinite(d) || d != floor(d) || d < 0.0 || d > 9007199254740991.0) {
            JS_FreeValue(ctx, sv);
            JS_ThrowRangeError(ctx, "%s: seed must be an integer in [0, 2^53-1]", who);
            return -1;
        }
        JS_FreeValue(ctx, sv);
        *out_seed = (uint64_t)d;
        return 0;
    }
    JS_FreeValue(ctx, sv);
    JS_ThrowTypeError(ctx, "%s: seed must be a number or bigint", who);
    return -1;
}


JSValue mds_js_open_common(JSContext* ctx, int argc, JSValueConst* argv, mds_kind_t kind, JSClassID cid,
    const mds_store_ops_t* ops, mds_open_store_fn open_fn, mds_validate_store_fn validate_fn, const char* who)
{
    if (argc != 1 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]) || JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "%s: options object with path is required", who);
    static const char* const open_keys[] = {
        "path", "readOnly", "preload", "partitionSize", "metaPartitionSize", "maxResidentBytes",
    };
    if (dyn_opts_strict(ctx, argv[0], open_keys, (int)countof(open_keys)) < 0)
        return JS_EXCEPTION;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, who) < 0)
        return JS_EXCEPTION;
    if (!opts.path || !opts.path[0]) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowTypeError(ctx, "%s: options.path is required", who);
    }
    void* st = NULL;
    int rc = open_fn(kind, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    rc = validate_fn ? validate_fn(st) : MDS_OK;
    if (rc != MDS_OK) {
        (void)ops->close_fn(st);
        return mds_js_throw(ctx, rc, who);
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)ops->close_fn(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = ops;
    obj->kind = kind;
    return dyn_res_wrap(ctx, JS_UNDEFINED, cid, obj, mds_js_common_dispose);
}


static int mds_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (JS_SetModuleExport(ctx, m, "MIN_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_MIN_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "MAX_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_MAX_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "DEFAULT_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_DEFAULT_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "MIN_META_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_MIN_META_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "MAX_META_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_MAX_META_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "DEFAULT_META_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_DEFAULT_META_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "SLAB_SIZE", JS_NewInt32(ctx, (int32_t)MDS_SLAB_BYTES)) < 0)
        return -1;
    if (mds_btree_register(ctx, m) < 0)
        return -1;
    if (mds_sketch_register(ctx, m) < 0)
        return -1;
    if (mds_bitset_register(ctx, m) < 0)
        return -1;
    if (mds_flat_register(ctx, m) < 0)
        return -1;
    if (mds_csr_register(ctx, m) < 0)
        return -1;
    if (mds_spatial_register(ctx, m) < 0)
        return -1;
    if (mds_suffix_register(ctx, m) < 0)
        return -1;
    if (mds_rstar_register(ctx, m) < 0)
        return -1;
    if (mds_roaring_register(ctx, m) < 0)
        return -1;
    if (mds_trie_register(ctx, m) < 0)
        return -1;
    if (mds_xarray_register(ctx, m) < 0)
        return -1;
    if (mds_invidx_register(ctx, m) < 0)
        return -1;
    if (mds_graph_register(ctx, m) < 0)
        return -1;
    if (mds_hashds_register(ctx, m) < 0)
        return -1;
    if (mds_ring_topk_register(ctx, m) < 0)
        return -1;
    if (mds_linear_register(ctx, m) < 0)
        return -1;
    if (mds_heap_register(ctx, m) < 0)
        return -1;
    if (mds_ordered_register(ctx, m) < 0)
        return -1;
    if (mds_ranges_zset_register(ctx, m) < 0)
        return -1;
    if (mds_ast_register(ctx, m) < 0)
        return -1;
    return 0;
}

int js_nat_init_mmapds(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:mmapds", mds_init_module);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "MIN_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "MAX_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "DEFAULT_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "MIN_META_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "MAX_META_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "DEFAULT_META_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "SLAB_SIZE");
    JS_AddModuleExport(ctx, m, "BTree");
    JS_AddModuleExport(ctx, m, "BloomFilter");
    JS_AddModuleExport(ctx, m, "CountMinSketch");
    JS_AddModuleExport(ctx, m, "HyperLogLog");
    JS_AddModuleExport(ctx, m, "CuckooFilter");
    JS_AddModuleExport(ctx, m, "BitSet");
    JS_AddModuleExport(ctx, m, "Fenwick");
    JS_AddModuleExport(ctx, m, "SegTree");
    JS_AddModuleExport(ctx, m, "UnionFind");
    JS_AddModuleExport(ctx, m, "CSRGraph");
    JS_AddModuleExport(ctx, m, "KDTree");
    JS_AddModuleExport(ctx, m, "BKDTree");
    JS_AddModuleExport(ctx, m, "SuffixArray");
    JS_AddModuleExport(ctx, m, "RStarTree");
    JS_AddModuleExport(ctx, m, "RangeSet");
    JS_AddModuleExport(ctx, m, "TDigest");
    JS_AddModuleExport(ctx, m, "RoaringBitmap");
    JS_AddModuleExport(ctx, m, "Interner");
    JS_AddModuleExport(ctx, m, "Trie");
    JS_AddModuleExport(ctx, m, "PatriciaTrie");
    JS_AddModuleExport(ctx, m, "XArray");
    JS_AddModuleExport(ctx, m, "InvertedIndex");
    JS_AddModuleExport(ctx, m, "Graph");
    JS_AddModuleExport(ctx, m, "LRU");
    JS_AddModuleExport(ctx, m, "Multiset");
    JS_AddModuleExport(ctx, m, "Multimap");
    JS_AddModuleExport(ctx, m, "BiMap");
    JS_AddModuleExport(ctx, m, "Table");
    JS_AddModuleExport(ctx, m, "ConsistentHash");
    JS_AddModuleExport(ctx, m, "TopK");
    JS_AddModuleExport(ctx, m, "Deque");
    JS_AddModuleExport(ctx, m, "RingBuffer");
    JS_AddModuleExport(ctx, m, "List");
    JS_AddModuleExport(ctx, m, "Heap");
    JS_AddModuleExport(ctx, m, "MinMaxHeap");
    JS_AddModuleExport(ctx, m, "IndexedHeap");
    JS_AddModuleExport(ctx, m, "SortedSet");
    JS_AddModuleExport(ctx, m, "SortedMap");
    JS_AddModuleExport(ctx, m, "RBTree");
    JS_AddModuleExport(ctx, m, "WBTree");
    JS_AddModuleExport(ctx, m, "SkipList");
    JS_AddModuleExport(ctx, m, "OrderedMap");
    JS_AddModuleExport(ctx, m, "RangeMap");
    JS_AddModuleExport(ctx, m, "IntervalTree");
    JS_AddModuleExport(ctx, m, "ZSet");
    JS_AddModuleExport(ctx, m, "SyntaxTree");
    return 0;
}

#endif
