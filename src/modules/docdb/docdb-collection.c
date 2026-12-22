#include "docdb-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_DOCDB)
#include <math.h>
#include "../../core/dyn-par.h"
#include "../../core/dyn-harden.h"

static int id_doc(const uint8_t* doc, dyn_bson_w* w)
{
    dyn_bson_val id;
    dyn_bson_w_doc_begin(w);
    if (dyn_bson_find(doc, "_id", 3, &id))
        dyn_bson_w_value(w, "_id", 3, id);
    dyn_bson_w_doc_end(w);
    return w->oom ? -1 : 0;
}

static void emit(dd_coll* c, int op, const uint8_t* doc, const uint8_t* full, const dd_upd_desc* desc, uint32_t docno)
{
    dyn_bson_w k;
    if (!c->ring_on && !c->db->watching) {
        dd_emit(c, op, NULL, NULL, NULL, docno, 0);
        return;
    }
    dyn_bson_w_init(&k);
    if (id_doc(doc, &k) == 0)
        dd_emit(c, op, k.p, full, desc, docno, docdb_now_ms());
    else
        dd_emit_lost(c);
    dyn_bson_w_free(&k);
    if (c->db->owner)
        docdb_streams_kick(c->db->owner);
}

int docdb_write_insert(JSContext* ctx, dd_coll* c, const uint8_t* doc, size_t n, dd_err* e)
{
    uint32_t docno;
    (void)ctx;
    if (dd_coll_check_doc(doc, n, 1, e) < 0 || dd_coll_insert(c, doc, n, &docno, e) < 0)
        return -1;
    emit(c, DD_EV_INSERT, doc, doc, NULL, docno);
    return (int)docno;
}

int docdb_write_replace(JSContext* ctx, dd_coll* c, uint32_t docno, const uint8_t* doc, size_t n, int op,
    const dd_upd_desc* desc, dd_err* e)
{
    (void)ctx;
    if (dd_coll_check_doc(doc, n, 1, e) < 0
        || (op == DD_EV_UPDATE ? dd_coll_update(c, docno, doc, n, e) : dd_coll_replace(c, docno, doc, n, e)) < 0)
        return -1;
    emit(c, op, doc, doc, desc, docno);
    return 0;
}

int docdb_write_delete(JSContext* ctx, dd_coll* c, uint32_t docno)
{
    dyn_bson_w k;
    dd_doc_rc_t drc;
    const uint8_t* doc;
    int rc;
    (void)ctx;
    dyn_bson_w_init(&k);
    dd_doc_rc_init(&drc, c->store, 0);
    doc = dd_doc_rc_get(&drc, docno, NULL);
    rc = doc ? id_doc(doc, &k) : 0;
    dd_doc_rc_release(&drc);
    if (rc < 0 || dd_coll_remove(c, docno) < 0) {
        dyn_bson_w_free(&k);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    dd_emit(c, DD_EV_DELETE, k.p, NULL, NULL, docno, docdb_now_ms());
    dyn_bson_w_free(&k);
    if (c->db->owner)
        docdb_streams_kick(c->db->owner);
    return 0;
}

static const char* const BULK_KEYS[] = { "ordered" };
static const char* const FIND_KEYS[] = { "projection", "sort", "skip", "limit" };
static const char* const COUNT_KEYS[] = { "skip", "limit" };
static const char* const UPDATE_ONE_KEYS[] = { "upsert", "sort" };
static const char* const UPSERT_KEYS[] = { "upsert" };
static const char* const FIND_UPDATE_KEYS[] = { "projection", "sort", "skip", "limit", "upsert", "returnDocument" };
static const char* const PERSIST_KEYS[] = { "fsync" };

static int arr_len(JSContext* ctx, JSValueConst a, int64_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, a, "length");
    int rc;
    if (JS_IsException(v))
        return -1;
    rc = JS_ToInt64(ctx, out, v);
    JS_FreeValue(ctx, v);
    return rc;
}

static JSValue result_obj(JSContext* ctx)
{
    JSValue r = JS_NewObject(ctx);
    if (!JS_IsException(r))
        JS_DefinePropertyValueStr(ctx, r, "acknowledged", JS_TRUE, JS_PROP_C_W_E);
    return r;
}

static void set_num(JSContext* ctx, JSValueConst o, const char* k, double v)
{
    JS_DefinePropertyValueStr(ctx, o, k, JS_NewFloat64(ctx, v), JS_PROP_C_W_E);
}

static JSValue id_value(JSContext* ctx, const uint8_t* doc)
{
    dyn_bson_val id;
    if (!dyn_bson_find(doc, "_id", 3, &id))
        return JS_UNDEFINED;
    return docdb_decode_val(ctx, id);
}

static JSValue coll_insert_one(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dd_coll* c = docdb_coll_get(ctx, this_val, NULL, 1);
    dyn_bson_w w;
    dd_err e = { 0 };
    JSValue r, id;
    if (!c)
        return JS_EXCEPTION;
    dyn_bson_w_init(&w);
    if (docdb_encode_insert(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &w) < 0 || !(c = docdb_coll_get(ctx, this_val, NULL, 1))) {
        dyn_bson_w_free(&w);
        return JS_EXCEPTION;
    }
    if (docdb_write_insert(ctx, c, w.p, w.n, &e) < 0) {
        dyn_bson_w_free(&w);
        return docdb_throw(ctx, &e);
    }
    id = id_value(ctx, w.p);
    dyn_bson_w_free(&w);
    if (JS_IsException(id))
        return id;
    r = result_obj(ctx);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, id);
        return r;
    }
    JS_DefinePropertyValueStr(ctx, r, "insertedId", id, JS_PROP_C_W_E);
    return r;
}

static JSValue write_error_entry(JSContext* ctx, uint32_t index, const dd_err* e)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    set_num(ctx, o, "index", index);
    set_num(ctx, o, "code", e->code);
    JS_DefinePropertyValueStr(ctx, o, "codeName", JS_NewStringWtf8(ctx, dd_code_name(e->code)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "errmsg", JS_NewStringWtf8(ctx, e->msg), JS_PROP_C_W_E);
    return o;
}

static JSValue throw_bulk(JSContext* ctx, JSValue errors, uint32_t nerr, const dd_err* first, JSValue result)
{
    JSValue ex;
    char msg[400];
    dd_err e = *first;
    snprintf(msg, sizeof msg, "%u write error(s); first: %s", nerr, first->msg);
    memcpy(e.msg, msg, sizeof e.msg);
    e.msg[sizeof e.msg - 1] = 0;
    docdb_throw(ctx, &e);
    if (JS_HasUncatchableException(ctx)) {
        JS_FreeValue(ctx, errors);
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }
    ex = JS_GetException(ctx);
    if (JS_IsObject(ex)) {
        JS_DefinePropertyValueStr(ctx, ex, "writeErrors", errors, JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, ex, "result", result, JS_PROP_C_W_E);
    } else {
        JS_FreeValue(ctx, errors);
        JS_FreeValue(ctx, result);
    }
    return JS_Throw(ctx, ex);
}

static JSValue coll_insert_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dd_coll* c = docdb_coll_get(ctx, this_val, NULL, 1);
    JSValueConst docs = argc > 0 ? argv[0] : JS_UNDEFINED;
    int ordered, isarr;
    int64_t len, i;
    uint32_t nerr = 0, nins = 0;
    dd_err first = { 0 };
    JSValue ids, errors, r;
    dyn_bson_w w;
    if (!c)
        return JS_EXCEPTION;
    isarr = JS_IsArray(ctx, docs);
    if (isarr <= 0)
        return isarr < 0 ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "insertMany(docs): docs must be an array");
    if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, BULK_KEYS, countof(BULK_KEYS)) < 0
        || docdb_opt_bool(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "ordered", 1, &ordered) < 0)
        return JS_EXCEPTION;
    if (arr_len(ctx, docs, &len))
        return JS_EXCEPTION;
    ids = JS_NewObject(ctx);
    errors = JS_NewArray(ctx);
    if (JS_IsException(ids) || JS_IsException(errors)) {
        JS_FreeValue(ctx, ids);
        JS_FreeValue(ctx, errors);
        return JS_EXCEPTION;
    }
    dyn_bson_w_init(&w);
    JSValue* fast = NULL;
    uint32_t fast_n = 0u;
    int has_fast = JS_GetFastArray(ctx, docs, &fast, &fast_n);
    for (i = 0; i < len; i++) {
        dd_err e = { 0 };
        JSValue d = JS_UNDEFINED;
        int rc;
        if (has_fast && (uint64_t)i < fast_n && !JS_IsUninitialized(fast[i])) {
            dyn_bson_w_reset(&w);
            rc = docdb_encode_insert(ctx, fast[i], &w);
            // Re-fetch fast pointer in case a getter mutated the input array during encode
            has_fast = JS_GetFastArray(ctx, docs, &fast, &fast_n);
        } else {
            d = JS_GetPropertyUint32(ctx, docs, (uint32_t)i);
            if (JS_IsException(d))
                goto fail;
            dyn_bson_w_reset(&w);
            rc = docdb_encode_insert(ctx, d, &w);
            JS_FreeValue(ctx, d);
            has_fast = JS_GetFastArray(ctx, docs, &fast, &fast_n);
        }
        if (rc < 0)
            goto fail;
        c = docdb_coll_get(ctx, this_val, NULL, 1);
        if (!c)
            goto fail;
        if (docdb_write_insert(ctx, c, w.p, w.n, &e) < 0) {
            JSValue ent;
            if (e.code == DD_E_OOM) {
                docdb_throw(ctx, &e);
                goto fail;
            }
            if (!nerr)
                first = e;
            ent = write_error_entry(ctx, (uint32_t)i, &e);
            if (JS_IsException(ent))
                goto fail;
            JS_SetPropertyUint32(ctx, errors, nerr++, ent);
            if (ordered)
                break;
            continue;
        }
        nins++;
        {
            JSValue id = id_value(ctx, w.p);
            if (JS_IsException(id))
                goto fail;
            JS_SetPropertyInt64(ctx, ids, i, id);
        }
    }
    dyn_bson_w_free(&w);
    r = result_obj(ctx);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, ids);
        JS_FreeValue(ctx, errors);
        return r;
    }
    set_num(ctx, r, "insertedCount", nins);
    JS_DefinePropertyValueStr(ctx, r, "insertedIds", ids, JS_PROP_C_W_E);
    if (nerr)
        return throw_bulk(ctx, errors, nerr, &first, r);
    JS_FreeValue(ctx, errors);
    return r;
fail:
    dyn_bson_w_free(&w);
    JS_FreeValue(ctx, ids);
    JS_FreeValue(ctx, errors);
    return JS_EXCEPTION;
}

static JSValue run_find(JSContext* ctx, JSValueConst this_val, JSValueConst filter, JSValueConst opts, int one)
{
    DocDb* d;
    dd_coll* c = docdb_coll_get(ctx, this_val, &d, -1);
    DocQuery q;
    dd_idvec ids = { NULL, 0, 0 };
    uint64_t ep;
    JSValue arr;
    if (!c) {
        if (JS_HasException(ctx))
            return JS_EXCEPTION;
        return one ? JS_NULL : JS_NewArray(ctx);
    }
    if (docdb_query_init(ctx, &q, filter, opts) < 0)
        return JS_EXCEPTION;
    if (!(c = docdb_coll_get(ctx, this_val, &d, -1))) {
        docdb_query_free(&q);
        if (JS_HasException(ctx))
            return JS_EXCEPTION;
        return one ? JS_NULL : JS_NewArray(ctx);
    }
    if (one)
        q.limit = 1;
    if (docdb_query_run(ctx, c, &q, &ids, NULL, NULL) < 0) {
        docdb_query_free(&q);
        return JS_EXCEPTION;
    }
    ep = dd_db_pin(d->db);
    if (!ep) {
        dd_idvec_free(&ids);
        docdb_query_free(&q);
        return JS_ThrowOutOfMemory(ctx);
    }
    arr = docdb_decode_view(ctx, dd_coll_view(c), ids.ids, ids.n, q.has_proj ? &q.proj : NULL);
    dd_db_unpin(d->db, ep);
    dd_idvec_free(&ids);
    docdb_query_free(&q);
    if (one && !JS_IsException(arr)) {
        JSValue v = JS_GetPropertyUint32(ctx, arr, 0);
        JS_FreeValue(ctx, arr);
        return JS_IsUndefined(v) ? JS_NULL : v;
    }
    return arr;
}

static JSValue coll_find(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, FIND_KEYS, countof(FIND_KEYS)) < 0)
        return JS_EXCEPTION;
    return run_find(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED, 0);
}

// Direct zero-alloc _id point lookup for findOne({ _id: scalar }) without options; returns 1 if handled
static int try_find_one_id_fast(JSContext* ctx, JSValueConst this_val, JSValueConst filter, JSValue* out_res)
{
    if (!JS_IsObject(filter) || JS_IsNull(filter) || JS_IsArray(ctx, filter) || JS_IsFunction(ctx, filter))
        return 0;
    // Reject Date, RegExp, TypedArray, or custom-prototype objects so error/operator paths use run_find
    JSValue proto = JS_GetPrototype(ctx, filter);
    if (JS_IsException(proto)) {
        *out_res = JS_EXCEPTION;
        return 1;
    }
    if (!JS_IsNull(proto)) {
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue obj_ctor = JS_GetPropertyStr(ctx, global, "Object");
        JS_FreeValue(ctx, global);
        if (JS_IsException(obj_ctor)) {
            JS_FreeValue(ctx, proto);
            *out_res = JS_EXCEPTION;
            return 1;
        }
        JSValue obj_proto = JS_GetPropertyStr(ctx, obj_ctor, "prototype");
        JS_FreeValue(ctx, obj_ctor);
        int same = !JS_IsException(obj_proto) && JS_SameValue(ctx, proto, obj_proto);
        JS_FreeValue(ctx, obj_proto);
        JS_FreeValue(ctx, proto);
        if (!same)
            return 0;
    } else {
        JS_FreeValue(ctx, proto);
    }

    JSPropertyEnum* tab = NULL;
    uint32_t plen = 0u;
    if (JS_GetOwnPropertyNames(ctx, &tab, &plen, filter, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        *out_res = JS_EXCEPTION;
        return 1;
    }
    if (plen != 1u) {
        JS_FreePropertyEnum(ctx, tab, plen);
        return 0;
    }
    JSAtom id_atom = JS_NewAtom(ctx, "_id");
    int is_id = (id_atom != JS_ATOM_NULL && tab[0].atom == id_atom);
    JS_FreePropertyEnum(ctx, tab, plen);
    if (!is_id) {
        JS_FreeAtom(ctx, id_atom);
        return 0;
    }
    JSValue idv = JS_GetProperty(ctx, filter, id_atom);
    JS_FreeAtom(ctx, id_atom);
    if (JS_IsException(idv)) {
        *out_res = JS_EXCEPTION;
        return 1;
    }

    uint8_t sbuf[68];
    dyn_bson_val bval = { 0 };
    int ok_scalar = 0;
    if (JS_IsNumber(idv)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, idv) == 0 && isfinite(d)) {
            memcpy(sbuf, &d, 8u);
            bval.type = DYN_BSON_DOUBLE;
            bval.val = sbuf;
            bval.vlen = 8u;
            ok_scalar = 1;
        }
    } else if (JS_IsString(idv)) {
        size_t slen = 0u;
        const char* s = JS_ToCStringLen(ctx, &slen, idv);
        if (s && slen <= 60u) {
            uint32_t raw = (uint32_t)(slen + 1u);
            memcpy(sbuf, &raw, 4u);
            if (slen)
                memcpy(sbuf + 4u, s, slen);
            sbuf[4u + slen] = 0u;
            bval.type = DYN_BSON_STRING;
            bval.val = sbuf;
            bval.vlen = raw + 4u;
            ok_scalar = 1;
        }
        if (s)
            JS_FreeCString(ctx, s);
    } else if (JS_IsBool(idv)) {
        sbuf[0] = (uint8_t)(JS_ToBool(ctx, idv) ? 1u : 0u);
        bval.type = DYN_BSON_BOOL;
        bval.val = sbuf;
        bval.vlen = 1u;
        ok_scalar = 1;
    }
    JS_FreeValue(ctx, idv);
    if (!ok_scalar)
        return 0;

    DocDb* d = NULL;
    dd_coll* c = docdb_coll_get(ctx, this_val, &d, -1);
    if (!c) {
        *out_res = JS_HasException(ctx) ? JS_EXCEPTION : JS_NULL;
        return 1;
    }
    uint32_t docno = 0u;
    int found = dd_coll_find_id(c, bval, &docno);
    if (found < 0) {
        *out_res = JS_ThrowOutOfMemory(ctx);
        return 1;
    }
    if (!found) {
        *out_res = JS_NULL;
        return 1;
    }
    // Pin db epoch + docstore partition while decoding directly into one JS object (no temp array)
    uint64_t ep = dd_db_pin(d->db);
    if (!ep) {
        *out_res = JS_ThrowOutOfMemory(ctx);
        return 1;
    }
    dd_doc_rc_t drc;
    dd_doc_rc_init(&drc, c->store, 0);
    uint32_t doc_len = 0u;
    const uint8_t* doc = dd_doc_rc_get(&drc, docno, &doc_len);
    JSValue res = doc ? docdb_decode(ctx, doc) : JS_NULL;
    dd_doc_rc_release(&drc);
    dd_db_unpin(d->db, ep);
    *out_res = res;
    return 1;
}

static JSValue coll_find_one(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    if (argc >= 1 && (argc == 1 || JS_IsUndefined(argv[1]))) {
        JSValue fast_res = JS_UNDEFINED;
        if (try_find_one_id_fast(ctx, this_val, argv[0], &fast_res))
            return fast_res;
    }
    if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, FIND_KEYS, countof(FIND_KEYS)) < 0)
        return JS_EXCEPTION;
    return run_find(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED, 1);
}

static JSValue coll_count(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dd_coll* c = docdb_coll_get(ctx, this_val, NULL, -1);
    DocQuery q;
    dd_idvec ids = { NULL, 0, 0 };
    uint32_t n;
    if (!c)
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_NewInt32(ctx, 0);
    if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, COUNT_KEYS, countof(COUNT_KEYS)) < 0)
        return JS_EXCEPTION;
    if (docdb_query_init(ctx, &q, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED) < 0)
        return JS_EXCEPTION;
    if (!(c = docdb_coll_get(ctx, this_val, NULL, -1))) {
        docdb_query_free(&q);
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_NewInt32(ctx, 0);
    }
    if (q.f.empty && !q.skip && !q.limit) {
        docdb_query_free(&q);
        return JS_NewUint32(ctx, c->count);
    }
    dd_sort_free(&q.sort);
    {
        dd_plan plan;
        dd_err e = { 0 };
        uint64_t k = 0;
        int rc = 0;
        if (dd_plan_make(c, &q.f, NULL, &plan, &e) < 0) {
            docdb_query_free(&q);
            return docdb_throw(ctx, &e);
        }
        if (!q.f.empty)
            rc = dd_plan_count(c, &plan, &q.f, &k);
        if (rc < 0) {
            dd_plan_free(&plan);
            docdb_query_free(&q);
            return JS_ThrowOutOfMemory(ctx);
        }
        if (rc > 0) {
            dd_plan_free(&plan);
            k = k > q.skip ? k - q.skip : 0;
            if (q.limit && k > q.limit)
                k = q.limit;
            docdb_query_free(&q);
            return JS_NewUint32(ctx, (uint32_t)k);
        }
        rc = docdb_query_exec(ctx, c, &q, &plan, &ids, NULL, NULL);
        if (rc < 0) {
            docdb_query_free(&q);
            dd_idvec_free(&ids);
            return JS_EXCEPTION;
        }
    }
    n = ids.n;
    dd_idvec_free(&ids);
    docdb_query_free(&q);
    return JS_NewUint32(ctx, n);
}

static JSValue coll_estimated(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dd_coll* c = docdb_coll_get(ctx, this_val, NULL, -1);
    (void)argc;
    (void)argv;
    if (!c)
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_NewInt32(ctx, 0);
    return JS_NewUint32(ctx, c->count);
}

typedef struct {
    uint64_t matched, modified, upserted;
    JSValue upserted_id;
    JSValue doc;
} upd_res;

enum { RET_NONE = 0,
    RET_BEFORE,
    RET_AFTER };

static int ensure_id(dyn_bson_w* in, dyn_bson_w* out)
{
    dyn_bson_val id;
    dyn_bson_iter it;
    dyn_bson_w_doc_begin(out);
    if (dyn_bson_find(in->p, "_id", 3, &id)) {
        dyn_bson_w_value(out, "_id", 3, id);
    } else {
        uint8_t oid[12];
        dyn_bson_oid_generate(oid);
        dyn_bson_w_oid(out, "_id", 3, oid);
    }
    dyn_bson_iter_init(&it, in->p, in->n);
    while (dyn_bson_iter_next(&it) > 0)
        if (!(it.klen == 3 && memcmp(it.key, "_id", 3) == 0))
            dyn_bson_w_value(out, it.key, it.klen, dyn_bson_iter_val(&it));
    dyn_bson_w_doc_end(out);
    return out->oom ? -1 : 0;
}

static JSValue decode_proj(JSContext* ctx, const uint8_t* doc, DocQuery* q)
{
    const uint8_t* one[1];
    JSValue arr, v;
    one[0] = doc;
    arr = docdb_decode_many(ctx, one, 1, q->has_proj ? &q->proj : NULL);
    if (JS_IsException(arr))
        return arr;
    v = JS_GetPropertyUint32(ctx, arr, 0);
    JS_FreeValue(ctx, arr);
    return v;
}

static JSValue decode_copy(JSContext* ctx, const uint8_t* doc, DocQuery* q)
{
    dyn_bson_w w;
    JSValue v;
    dyn_bson_w_init(&w);
    dyn_bson_w_bytes(&w, doc, dyn_bson_rd32(doc));
    v = w.oom ? JS_ThrowOutOfMemory(ctx) : decode_proj(ctx, w.p, q);
    dyn_bson_w_free(&w);
    return v;
}

static JSValue decode_before_write(JSContext* ctx, const DocDb* d, const dd_coll* c, const uint8_t* doc, DocQuery* q)
{
    uint64_t gen = d->gen, version = c->version;
    JSValue v = decode_copy(ctx, doc, q);
    if (JS_IsException(v) || (d->gen == gen && c->version == version))
        return v;
    JS_FreeValue(ctx, v);
    return docdb_throw_code(ctx, DD_E_BADVALUE, "the collection changed while the matched document was being decoded");
}

static int do_update(JSContext* ctx, JSValueConst this_val, JSValueConst filter, JSValueConst update, JSValueConst opts,
    int multi, int replace_only, int ret, upd_res* res)
{
    DocDb* d;
    dd_coll* tmp;
    dd_coll* c = docdb_coll_read(ctx, this_val, &d, &tmp);
    DocQuery q;
    dd_upd* u = NULL;
    dyn_bson_w ub, out, oldbuf;
    dd_idvec ids = { NULL, 0, 0 };
    dd_err e = { 0 };
    int upsert, rc = -1;
    uint32_t i;
    int64_t now = docdb_now_ms();
    res->matched = res->modified = res->upserted = 0;
    res->upserted_id = JS_UNDEFINED;
    res->doc = JS_NULL;
    if (!c)
        return -1;
    if (d->db->read_only) {
        dd_coll_free(tmp);
        docdb_throw_code(ctx, DD_E_RDONLY, "update: database is read-only");
        return -1;
    }
    if (docdb_opt_bool(ctx, opts, "upsert", 0, &upsert) < 0 || docdb_query_init(ctx, &q, filter, opts) < 0) {
        dd_coll_free(tmp);
        return -1;
    }
    dyn_bson_w_init(&ub);
    dyn_bson_w_init(&out);
    dyn_bson_w_init(&oldbuf);
    if (docdb_encode_doc(ctx, update, &ub, replace_only ? "replacement" : "update") < 0)
        goto done;
    dd_coll_free(tmp);
    if (!(c = docdb_coll_read(ctx, this_val, &d, &tmp)))
        goto done;
    if (dd_update_parse(&u, ub.p, NULL, &e) < 0) {
        docdb_throw(ctx, &e);
        goto done;
    }
    if (replace_only && !dd_update_is_replacement(u)) {
        docdb_throw_code(ctx, DD_E_BADVALUE, "Replacement document must not contain atomic operators");
        goto done;
    }
    if (!replace_only && dd_update_is_replacement(u) && ret == RET_NONE) {
        docdb_throw_code(ctx, DD_E_BADVALUE, "Update document requires atomic operators");
        goto done;
    }
    if (!multi)
        q.limit = 1;
    if (docdb_query_run(ctx, c, &q, &ids, NULL, NULL) < 0)
        goto done;
    for (i = 0; i < ids.n; i++) {
        uint32_t no = ids.ids[i];
        dd_doc_rc_t drc;
        uint32_t old_len = 0u;
        const uint8_t* old_p;
        int modified = 0;
        dd_match_ctx mc = { .pos = -1, .err = &e };
        dd_upd_desc desc;
        dd_doc_rc_init(&drc, c->store, 0);
        old_p = dd_doc_rc_get(&drc, no, &old_len);
        if (!old_p) {
            dd_doc_rc_release(&drc);
            continue;
        }
        dyn_bson_w_reset(&oldbuf);
        dyn_bson_w_bytes(&oldbuf, old_p, old_len);
        dd_doc_rc_release(&drc);
        if (oldbuf.oom) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        dd_filter_match(&q.f, oldbuf.p, &mc);
        res->matched++;
        dyn_bson_w_reset(&out);
        dd_desc_init(&desc);
        if (dd_update_apply(u, oldbuf.p, mc.pos, 0, now, &out, &desc, &e) < 0) {
            dd_desc_free(&desc);
            docdb_throw(ctx, &e);
            goto done;
        }
        if (ret == RET_BEFORE) {
            res->doc = decode_before_write(ctx, d, c, oldbuf.p, &q);
            if (JS_IsException(res->doc)) {
                dd_desc_free(&desc);
                goto done;
            }
        }
        if (out.n != old_len || memcmp(out.p, oldbuf.p, out.n) != 0) {
            if (docdb_write_replace(ctx, c, no, out.p, out.n, dd_update_is_replacement(u) ? DD_EV_REPLACE : DD_EV_UPDATE,
                    &desc, &e)
                < 0) {
                dd_desc_free(&desc);
                docdb_throw(ctx, &e);
                goto done;
            }
            res->modified++;
            modified = 1;
        }
        dd_desc_free(&desc);
        if (ret == RET_AFTER) {
            res->doc = decode_copy(ctx, modified ? out.p : oldbuf.p, &q);
            if (JS_IsException(res->doc))
                goto done;
        }
    }
    if (ids.n == 0 && upsert) {
        dyn_bson_w seed, fin;
        int r;
        dyn_bson_w_init(&seed);
        dyn_bson_w_init(&fin);
        r = dd_upsert_seed(q.fbuf.p, &seed, &e);
        if (r == 0) {
            dyn_bson_w_reset(&out);
            r = dd_update_apply(u, seed.p, -1, 1, now, &out, NULL, &e);
        }
        if (r == 0 && ensure_id(&out, &fin) < 0)
            r = dd_fail(&e, DD_E_OOM, "out of memory");
        if (r == 0 && dd_coll_check_doc(fin.p, fin.n, 1, &e) < 0)
            r = -1;
        if (r == 0 && tmp && !(c = docdb_coll_get(ctx, this_val, &d, 1))) {
            dyn_bson_w_free(&seed);
            dyn_bson_w_free(&fin);
            goto done;
        }
        if (r == 0 && docdb_write_insert(ctx, c, fin.p, fin.n, &e) < 0)
            r = -1;
        if (r < 0) {
            dyn_bson_w_free(&seed);
            dyn_bson_w_free(&fin);
            docdb_throw(ctx, &e);
            goto done;
        }
        res->upserted = 1;
        res->upserted_id = id_value(ctx, fin.p);
        if (ret == RET_AFTER)
            res->doc = decode_proj(ctx, fin.p, &q);
        dyn_bson_w_free(&seed);
        dyn_bson_w_free(&fin);
        if (JS_IsException(res->upserted_id) || JS_IsException(res->doc))
            goto done;
    }
    rc = 0;
done:
    if (rc < 0) {
        JS_FreeValue(ctx, res->upserted_id);
        JS_FreeValue(ctx, res->doc);
        res->upserted_id = JS_UNDEFINED;
        res->doc = JS_NULL;
    }
    dd_update_free(u);
    dyn_bson_w_free(&ub);
    dyn_bson_w_free(&out);
    dyn_bson_w_free(&oldbuf);
    dd_idvec_free(&ids);
    docdb_query_free(&q);
    dd_coll_free(tmp);
    return rc;
}

static JSValue update_result(JSContext* ctx, upd_res* res)
{
    JSValue r = result_obj(ctx);
    JS_FreeValue(ctx, res->doc);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, res->upserted_id);
        return r;
    }
    set_num(ctx, r, "matchedCount", (double)res->matched);
    set_num(ctx, r, "modifiedCount", (double)res->modified);
    set_num(ctx, r, "upsertedCount", (double)res->upserted);
    JS_DefinePropertyValueStr(ctx, r, "upsertedId", res->upserted ? res->upserted_id : JS_NULL, JS_PROP_C_W_E);
    return r;
}

static JSValue coll_update(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    upd_res res;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s(filter, update[, options]) needs a filter and an update",
            magic == 2 ? "replaceOne" : magic ? "updateMany"
                                              : "updateOne");
    if (dyn_opts_strict(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, magic ? UPSERT_KEYS : UPDATE_ONE_KEYS,
            magic ? countof(UPSERT_KEYS) : countof(UPDATE_ONE_KEYS))
        < 0)
        return JS_EXCEPTION;
    if (do_update(ctx, this_val, argv[0], argv[1], argc > 2 ? argv[2] : JS_UNDEFINED, magic == 1, magic == 2, RET_NONE, &res) < 0)
        return JS_EXCEPTION;
    return update_result(ctx, &res);
}

static int ret_mode(JSContext* ctx, JSValueConst opts, int* mode)
{
    JSValue v;
    const char* s;
    *mode = RET_BEFORE;
    if (docdb_opt(ctx, opts, "returnDocument", &v) < 0)
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    s = dyn_nat_cstring_nonul(ctx, v, "returnDocument");
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (strcmp(s, "after") == 0)
        *mode = RET_AFTER;
    else if (strcmp(s, "before") != 0) {
        JS_FreeCString(ctx, s);
        docdb_throw_code(ctx, DD_E_BADVALUE, "returnDocument must be 'before' or 'after'");
        return -1;
    }
    JS_FreeCString(ctx, s);
    return 0;
}

static JSValue coll_find_one_and(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    upd_res res;
    int mode;
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s(filter, %s[, options]) needs two arguments",
            magic ? "findOneAndReplace" : "findOneAndUpdate", magic ? "replacement" : "update");
    if (dyn_opts_strict(ctx, opts, FIND_UPDATE_KEYS, countof(FIND_UPDATE_KEYS)) < 0 || ret_mode(ctx, opts, &mode) < 0)
        return JS_EXCEPTION;
    if (do_update(ctx, this_val, argv[0], argv[1], opts, 0, magic, mode, &res) < 0)
        return JS_EXCEPTION;
    JS_FreeValue(ctx, res.upserted_id);
    return res.doc;
}

static int do_delete(JSContext* ctx, JSValueConst this_val, JSValueConst filter, JSValueConst opts, int multi,
    uint64_t* deleted, JSValue* doc)
{
    DocDb* d = NULL;
    dd_coll* c = docdb_coll_get(ctx, this_val, &d, -1);
    DocQuery q;
    dd_idvec ids = { NULL, 0, 0 };
    dyn_bson_w oldbuf;
    uint32_t i;
    int failed = 0;
    *deleted = 0;
    if (doc)
        *doc = JS_NULL;
    if (d && d->db->read_only) {
        docdb_throw_code(ctx, DD_E_RDONLY, "delete: database is read-only");
        return -1;
    }
    if (!c)
        return JS_HasException(ctx) ? -1 : 0;
    if (docdb_query_init(ctx, &q, filter, opts) < 0)
        return -1;
    if (!(c = docdb_coll_get(ctx, this_val, &d, -1))) {
        docdb_query_free(&q);
        return JS_HasException(ctx) ? -1 : 0;
    }
    if (!multi)
        q.limit = 1;
    if (docdb_query_run(ctx, c, &q, &ids, NULL, NULL) < 0) {
        docdb_query_free(&q);
        return -1;
    }
    dyn_bson_w_init(&oldbuf);
    for (i = 0; i < ids.n; i++) {
        dd_doc_rc_t drc;
        dd_slot_t slot;
        dd_doc_rc_init(&drc, c->store, 0);
        if (!dd_doc_rc_slot(&drc, ids.ids[i], &slot)) {
            dd_doc_rc_release(&drc);
            continue;
        }
        if (doc && i == 0) {
            uint32_t dlen = 0u;
            const uint8_t* dp = dd_doc_rc_get_slot(&drc, slot, &dlen);
            dyn_bson_w_reset(&oldbuf);
            if (dp)
                dyn_bson_w_bytes(&oldbuf, dp, dlen);
            dd_doc_rc_release(&drc);
            if (oldbuf.oom) {
                JS_ThrowOutOfMemory(ctx);
                *doc = JS_EXCEPTION;
                break;
            }
            *doc = decode_before_write(ctx, d, c, oldbuf.p, &q);
            if (JS_IsException(*doc))
                break;
        } else {
            dd_doc_rc_release(&drc);
        }
        if (docdb_write_delete(ctx, c, ids.ids[i]) < 0) {
            if (doc && i == 0 && !JS_IsException(*doc)) {
                JS_FreeValue(ctx, *doc);
                *doc = JS_EXCEPTION;
            }
            failed = 1;
            break;
        }
        (*deleted)++;
    }
    dyn_bson_w_free(&oldbuf);
    dd_idvec_free(&ids);
    docdb_query_free(&q);
    return failed || (doc && JS_IsException(*doc)) ? -1 : 0;
}

static JSValue coll_delete(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    uint64_t n;
    JSValue r;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s(filter) needs a filter ({} deletes every document)", magic ? "deleteMany" : "deleteOne");
    if (do_delete(ctx, this_val, argv[0], argc > 1 ? argv[1] : JS_UNDEFINED, magic, &n, NULL) < 0)
        return JS_EXCEPTION;
    r = result_obj(ctx);
    if (!JS_IsException(r))
        set_num(ctx, r, "deletedCount", (double)n);
    return r;
}

static JSValue coll_find_one_and_delete(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint64_t n;
    JSValue doc;
    if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, FIND_KEYS, countof(FIND_KEYS)) < 0)
        return JS_EXCEPTION;
    if (do_delete(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED, 0, &n, &doc) < 0)
        return JS_EXCEPTION;
    return doc;
}

static JSValue bulk_get(JSContext* ctx, JSValueConst o, const char* k)
{
    return docdb_get_own_prop(ctx, o, k);
}

static int bulk_body_check(JSContext* ctx, JSValueConst body, int kind)
{
    static const char* const insert[] = { "document" };
    static const char* const update[] = { "filter", "update", "upsert" };
    static const char* const replace[] = { "filter", "replacement", "upsert" };
    static const char* const del[] = { "filter" };
    if (kind == 0)
        return dyn_opts_strict(ctx, body, insert, countof(insert));
    if (kind <= 2)
        return dyn_opts_strict(ctx, body, update, countof(update));
    if (kind == 3)
        return dyn_opts_strict(ctx, body, replace, countof(replace));
    return dyn_opts_strict(ctx, body, del, countof(del));
}

static int bulk_extract_op(JSContext* ctx, JSValueConst op_in, int* out_kind, JSValue* out_body)
{
    static const char* const kinds[] = { "insertOne", "updateOne", "updateMany", "replaceOne", "deleteOne", "deleteMany" };
    // Hold an owned ref so getters on op cannot drop it by mutating the operations array
    JSValue op = JS_DupValue(ctx, op_in);
    JSValue body = JS_UNDEFINED;
    int kind = -1;
    for (size_t k = 0; k < countof(kinds) && kind < 0 && JS_IsObject(op); k++) {
        body = bulk_get(ctx, op, kinds[k]);
        if (JS_IsException(body)) {
            JS_FreeValue(ctx, op);
            return -1;
        }
        if (!JS_IsUndefined(body))
            kind = (int)k;
        else
            JS_FreeValue(ctx, body);
    }
    JS_FreeValue(ctx, op);
    *out_kind = kind;
    *out_body = body;
    return 0;
}

static JSValue coll_bulk_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValueConst ops = argc > 0 ? argv[0] : JS_UNDEFINED;
    int ordered, isarr;
    int64_t len, i;
    uint64_t ins = 0, matched = 0, modified = 0, deleted = 0, upserted = 0;
    uint32_t nerr = 0;
    dd_err first = { 0 };
    JSValue errors, ups, r;
    isarr = JS_IsArray(ctx, ops);
    if (isarr <= 0)
        return isarr < 0 ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "bulkWrite(operations): operations must be an array");
    if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, BULK_KEYS, countof(BULK_KEYS)) < 0
        || docdb_opt_bool(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "ordered", 1, &ordered) < 0)
        return JS_EXCEPTION;
    if (arr_len(ctx, ops, &len))
        return JS_EXCEPTION;
    errors = JS_NewArray(ctx);
    ups = JS_NewObject(ctx);
    if (JS_IsException(errors) || JS_IsException(ups))
        goto fail;
    for (i = 0; i < len; i++) {
        JSValue* fast = NULL;
        uint32_t fast_n = 0u;
        JSValue body = JS_UNDEFINED;
        int kind = -1, rc = 0;
        // Re-fetch fast array storage each step in case prior op getters mutated ops
        if (JS_GetFastArray(ctx, ops, &fast, &fast_n) && (uint64_t)i < fast_n && !JS_IsUninitialized(fast[i])) {
            if (bulk_extract_op(ctx, fast[i], &kind, &body) < 0)
                goto fail;
        } else {
            JSValue op = JS_GetPropertyUint32(ctx, ops, (uint32_t)i);
            if (JS_IsException(op))
                goto fail;
            int ex = bulk_extract_op(ctx, op, &kind, &body);
            JS_FreeValue(ctx, op);
            if (ex < 0)
                goto fail;
        }
        if (kind < 0) {
            JS_ThrowTypeError(ctx, "bulkWrite: operation %lld has no recognised kind", (long long)i);
            goto fail;
        }
        if (bulk_body_check(ctx, body, kind) < 0) {
            JS_FreeValue(ctx, body);
            goto fail;
        }
        if (kind == 0) {
            JSValue doc = bulk_get(ctx, body, "document");
            JSValue res = JS_IsException(doc) ? JS_EXCEPTION : coll_insert_one(ctx, this_val, 1, (JSValueConst*)&doc);
            JS_FreeValue(ctx, doc);
            if (JS_IsException(res))
                rc = -1;
            else
                ins++;
            JS_FreeValue(ctx, res);
        } else if (kind <= 3) {
            JSValue f = bulk_get(ctx, body, "filter");
            JSValue u = bulk_get(ctx, body, kind == 3 ? "replacement" : "update");
            upd_res res;
            rc = -1;
            if (!JS_IsException(f) && !JS_IsException(u)
                && do_update(ctx, this_val, f, u, body, kind == 2, kind == 3, RET_NONE, &res) == 0) {
                rc = 0;
                matched += res.matched;
                modified += res.modified;
                if (res.upserted) {
                    upserted++;
                    JS_SetPropertyInt64(ctx, ups, i, res.upserted_id);
                } else {
                    JS_FreeValue(ctx, res.upserted_id);
                }
                JS_FreeValue(ctx, res.doc);
            }
            JS_FreeValue(ctx, f);
            JS_FreeValue(ctx, u);
        } else {
            JSValue f = bulk_get(ctx, body, "filter");
            uint64_t n = 0;
            rc = JS_IsException(f) ? -1 : do_delete(ctx, this_val, f, JS_UNDEFINED, kind == 5, &n, NULL);
            deleted += n;
            JS_FreeValue(ctx, f);
        }
        JS_FreeValue(ctx, body);
        if (rc < 0) {
            if (JS_HasUncatchableException(ctx))
                goto fail;
            JSValue ex = JS_GetException(ctx), code, msg, ent;
            dd_err e = { DD_E_INTERNAL, { 0 } };
            int32_t ci = 0;
            code = JS_IsObject(ex) ? JS_GetPropertyStr(ctx, ex, "code") : JS_UNDEFINED;
            msg = JS_IsObject(ex) ? JS_GetPropertyStr(ctx, ex, "message") : JS_UNDEFINED;
            if (!JS_IsNumber(code)) {
                JS_FreeValue(ctx, code);
                JS_FreeValue(ctx, msg);
                JS_Throw(ctx, ex);
                goto fail;
            }
            JS_ToInt32(ctx, &ci, code);
            e.code = ci;
            {
                const char* s = JS_ToCString(ctx, msg);
                if (!s) {
                    JS_FreeValue(ctx, code);
                    JS_FreeValue(ctx, msg);
                    JS_FreeValue(ctx, ex);
                    goto fail;
                }
                snprintf(e.msg, sizeof e.msg, "%s", s);
                JS_FreeCString(ctx, s);
            }
            JS_FreeValue(ctx, code);
            JS_FreeValue(ctx, msg);
            JS_FreeValue(ctx, ex);
            if (!nerr)
                first = e;
            ent = write_error_entry(ctx, (uint32_t)i, &e);
            if (JS_IsException(ent))
                goto fail;
            JS_SetPropertyUint32(ctx, errors, nerr++, ent);
            if (ordered)
                break;
        }
    }
    r = result_obj(ctx);
    if (JS_IsException(r))
        goto fail;
    set_num(ctx, r, "insertedCount", (double)ins);
    set_num(ctx, r, "matchedCount", (double)matched);
    set_num(ctx, r, "modifiedCount", (double)modified);
    set_num(ctx, r, "deletedCount", (double)deleted);
    set_num(ctx, r, "upsertedCount", (double)upserted);
    JS_DefinePropertyValueStr(ctx, r, "upsertedIds", ups, JS_PROP_C_W_E);
    if (nerr)
        return throw_bulk(ctx, errors, nerr, &first, r);
    JS_FreeValue(ctx, errors);
    return r;
fail:
    JS_FreeValue(ctx, errors);
    JS_FreeValue(ctx, ups);
    return JS_EXCEPTION;
}

typedef struct {
    uint64_t hash;
    uint32_t koff;
    uint32_t klen;
    size_t voff;
    uint32_t vlen;
    uint8_t vtype;
} dd_dist_ent;

typedef struct {
    dd_kmap seen;
    dyn_ks_buf kbuf;
    dyn_bson_w vbuf;
    dd_dist_ent* ents;
    uint32_t n;
    uint32_t cap;
    int oom;
} dd_dist_chunk;

typedef struct {
    dd_view v;
    const uint32_t* ids;
    uint32_t n;
    const dd_path* p;
    dd_dist_chunk* ch;
} dd_dist_job;

static void par_distinct_worker(void* arg, unsigned wi, unsigned nw, dyn_par_t* par)
{
    dd_dist_job* j = arg;
    dd_dist_chunk lch;
    dd_view_rc_t vrc;
    uint32_t lo = (uint32_t)(((uint64_t)j->n * wi) / nw);
    uint32_t hi = (uint32_t)(((uint64_t)j->n * (wi + 1u)) / nw);
    uint32_t i;
    (void)par;
    memset(&lch, 0, sizeof lch);
    dd_kmap_init(&lch.seen);
    dyn_ks_init(&lch.kbuf);
    dyn_bson_w_init(&lch.vbuf);
    dd_view_rc_init(&vrc, j->v);
    for (i = lo; i < hi; i++) {
        uint32_t id = j->ids[i];
        const uint8_t* fidx = NULL;
        uint16_t boff = 0u;
        const uint8_t* doc;
        dyn_bson_val v;
        dyn_bson_iter it;
        int isarr, got;
        if (id >= j->v.ndocs || !(doc = dd_view_rc_get_fidx(&vrc, id, NULL, &fidx, &boff)))
            continue;
        got = j->p->n == 1
            ? dd_doc_find_field(doc, fidx, boff, j->p->part[0], j->p->plen[0], &v)
            : dd_path_get_exact(doc, j->p, &v);
        if (!got)
            continue;
        isarr = v.type == DYN_BSON_ARRAY;
        if (isarr)
            dyn_bson_iter_init(&it, v.val, v.vlen);
        for (;;) {
            dyn_bson_val x = v;
            size_t from;
            uint64_t h;
            int put;
            if (isarr) {
                if (dyn_bson_iter_next(&it) <= 0)
                    break;
                x = dyn_bson_iter_val(&it);
            }
            from = lch.kbuf.n;
            dyn_ks_value(&lch.kbuf, x, 0);
            if (lch.kbuf.oom || lch.kbuf.n - from > UINT32_MAX || lch.kbuf.n > UINT32_MAX) {
                lch.oom = 1;
                dd_view_rc_release(&vrc);
                j->ch[wi] = lch;
                return;
            }
            h = dd_hash_bytes(lch.kbuf.p + from, lch.kbuf.n - from);
            put = dd_kmap_put_h(&lch.seen, lch.kbuf.p + from, lch.kbuf.n - from, h, lch.n, NULL);
            if (put < 0) {
                lch.oom = 1;
                dd_view_rc_release(&vrc);
                j->ch[wi] = lch;
                return;
            }
            if (put == 0) {
                if (lch.n == lch.cap) {
                    uint32_t nc = lch.cap ? lch.cap * 2u : 64u;
                    size_t nbytes;
                    dd_dist_ent* ne;
                    if (nc < lch.cap || DYN_CKD_MUL(&nbytes, (size_t)nc, sizeof *ne)) {
                        lch.oom = 1;
                        dd_view_rc_release(&vrc);
                        j->ch[wi] = lch;
                        return;
                    }
                    ne = realloc(lch.ents, nbytes);
                    if (!ne) {
                        lch.oom = 1;
                        dd_view_rc_release(&vrc);
                        j->ch[wi] = lch;
                        return;
                    }
                    lch.ents = ne;
                    lch.cap = nc;
                }
                size_t voff = lch.vbuf.n;
                if (x.vlen)
                    dyn_bson_w_bytes(&lch.vbuf, x.val, x.vlen);
                if (lch.vbuf.oom) {
                    lch.oom = 1;
                    dd_view_rc_release(&vrc);
                    j->ch[wi] = lch;
                    return;
                }
                lch.ents[lch.n].hash = h;
                lch.ents[lch.n].koff = (uint32_t)from;
                lch.ents[lch.n].klen = (uint32_t)(lch.kbuf.n - from);
                lch.ents[lch.n].voff = voff;
                lch.ents[lch.n].vlen = x.vlen;
                lch.ents[lch.n].vtype = x.type;
                lch.n++;
            } else {
                lch.kbuf.n = from;
            }
            if (!isarr)
                break;
        }
    }
    dd_view_rc_release(&vrc);
    j->ch[wi] = lch;
}

static JSValue coll_distinct(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dd_coll* c = docdb_coll_get(ctx, this_val, NULL, -1);
    DocQuery q;
    dd_idvec ids = { NULL, 0, 0 };
    dd_path p;
    dd_err e = { 0 };
    const char* field;
    size_t fl;
    dd_kmap seen;
    dyn_bson_w vals;
    dyn_ks_buf kb;
    uint32_t i, nv = 0;
    int rc;
    JSValue arr;
    if (!c)
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_NewArray(ctx);
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "distinct(field[, filter]): field must be a string");
    field = dyn_nat_cstring_nonul_len(ctx, &fl, argv[0], "distinct(field)");
    if (!field)
        return JS_EXCEPTION;
    if (dd_path_parse(&p, field, fl, &e) < 0) {
        JS_FreeCString(ctx, field);
        return docdb_throw(ctx, &e);
    }
    JS_FreeCString(ctx, field);
    if (docdb_query_init(ctx, &q, argc > 1 ? argv[1] : JS_UNDEFINED, JS_UNDEFINED) < 0) {
        dd_path_free(&p);
        return JS_EXCEPTION;
    }
    if (!(c = docdb_coll_get(ctx, this_val, NULL, -1))) {
        dd_path_free(&p);
        docdb_query_free(&q);
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_NewArray(ctx);
    }
    rc = 1;
    if (q.f.empty) {
        int k;
        for (k = 0; k < c->nix && rc == 1; k++)
            if (c->ix[k]->nf >= 1 && c->ix[k]->f[0].path.tlen == p.tlen
                && memcmp(c->ix[k]->f[0].path.text, p.text, p.tlen) == 0)
                rc = dd_index_distinct_reps(c, c->ix[k], &ids);
    }
    if (rc < 0) {
        dd_idvec_free(&ids);
        dd_path_free(&p);
        docdb_query_free(&q);
        return JS_ThrowOutOfMemory(ctx);
    }
    ids.n = rc > 0 ? 0 : ids.n;
    if (rc > 0 && docdb_query_run(ctx, c, &q, &ids, NULL, NULL) < 0) {
        dd_idvec_free(&ids);
        dd_path_free(&p);
        docdb_query_free(&q);
        return JS_EXCEPTION;
    }
    dd_kmap_init(&seen);
    dyn_bson_w_init(&vals);
    dyn_bson_w_doc_begin(&vals);
    dyn_ks_init(&kb);
    if (!vals.oom && ids.n >= DD_EXEC_PAR_MIN) {
        unsigned nw = dyn_par_plan(ids.n, DD_EXEC_PAR_UNIT, 0);
        if (nw > 1u) {
            dd_dist_job job;
            job.v = dd_coll_view(c);
            job.ids = ids.ids;
            job.n = ids.n;
            job.p = &p;
            job.ch = calloc(nw, sizeof *job.ch);
            if (job.ch) {
                unsigned ran = dyn_par_run(nw, par_distinct_worker, &job), w;
                for (w = 0u; w < ran; w++) {
                    dd_dist_chunk* ch = &job.ch[w];
                    uint32_t j;
                    if (ch->oom)
                        vals.oom = 1;
                    for (j = 0u; j < ch->n && !vals.oom; j++) {
                        const dd_dist_ent* en = &ch->ents[j];
                        int put = dd_kmap_put_h(&seen, ch->kbuf.p + en->koff, en->klen, en->hash, nv, NULL);
                        if (put < 0) {
                            vals.oom = 1;
                        } else if (put == 0) {
                            dyn_bson_w_index_key(&vals, en->vtype, nv++);
                            if (en->vlen)
                                dyn_bson_w_bytes(&vals, ch->vbuf.p + en->voff, en->vlen);
                        }
                    }
                    dd_kmap_free(&ch->seen);
                    dyn_ks_free(&ch->kbuf);
                    dyn_bson_w_free(&ch->vbuf);
                    free(ch->ents);
                }
                free(job.ch);
                goto distinct_done;
            }
        }
    }
    {
        dd_doc_rc_t drc;
        dd_doc_rc_init(&drc, c->store, 0);
        for (i = 0; i < ids.n && !vals.oom; i++) {
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc = dd_doc_rc_get_with_fidx(&drc, ids.ids[i], NULL, &fidx, &boff);
            dyn_bson_val v;
            dyn_bson_iter it;
            int isarr, got;
            if (!doc)
                continue;
            got = p.n == 1
                ? dd_doc_find_field(doc, fidx, boff, p.part[0], p.plen[0], &v)
                : dd_path_get_exact(doc, &p, &v);
            if (!got)
                continue;
            isarr = v.type == DYN_BSON_ARRAY;
            if (isarr)
                dyn_bson_iter_init(&it, v.val, v.vlen);
            for (;;) {
                dyn_bson_val x = v;
                if (isarr) {
                    if (dyn_bson_iter_next(&it) <= 0)
                        break;
                    x = dyn_bson_iter_val(&it);
                }
                kb.n = 0;
                dyn_ks_value(&kb, x, 0);
                int put = kb.oom ? -1 : dd_kmap_put(&seen, kb.p, kb.n, nv, NULL);
                if (put < 0) {
                    vals.oom = 1;
                } else if (put == 0) {
                    dyn_bson_w_index_key(&vals, x.type, nv++);
                    dyn_bson_w_bytes(&vals, x.val, x.vlen);
                }
                if (!isarr)
                    break;
            }
        }
        dd_doc_rc_release(&drc);
    }
distinct_done:
    dyn_bson_w_doc_end(&vals);
    dyn_ks_free(&kb);
    dd_kmap_free(&seen);
    dd_idvec_free(&ids);
    dd_path_free(&p);
    docdb_query_free(&q);
    if (vals.oom) {
        dyn_bson_w_free(&vals);
        return JS_ThrowOutOfMemory(ctx);
    }
    {
        dyn_bson_val av = { DYN_BSON_ARRAY, vals.p, (uint32_t)vals.n };
        arr = docdb_decode_val(ctx, av);
    }
    dyn_bson_w_free(&vals);
    return arr;
}

static JSValue coll_drop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = NULL;
    dd_coll* c = docdb_coll_get(ctx, this_val, &d, -1);
    (void)argc;
    (void)argv;
    if (d && d->db->read_only)
        return docdb_throw_code(ctx, DD_E_RDONLY, "drop: database is read-only");
    if (!c || !d)
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_FALSE;
    dd_db_drop(d->db, c->name, c->name_n);
    d->gen++;
    return JS_TRUE;
}

static JSValue coll_compact(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocColl* dc = JS_GetOpaque2(ctx, this_val, docdb_coll_class_id);
    DocDb* d;
    (void)argc;
    (void)argv;
    if (!dc)
        return JS_EXCEPTION;
    d = docdb_db_get(ctx, dc->dbobj);
    if (!d)
        return JS_EXCEPTION;
    return docdb_maint_op(ctx, dc->dbobj, d, dc->name, dc->name_n, DOCDB_MAINT_COLL_COMPACT, 0);
}

static JSValue coll_verify(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocColl* dc = JS_GetOpaque2(ctx, this_val, docdb_coll_class_id);
    DocDb* d;
    (void)argc;
    (void)argv;
    if (!dc)
        return JS_EXCEPTION;
    d = docdb_db_get(ctx, dc->dbobj);
    if (!d)
        return JS_EXCEPTION;
    return docdb_maint_op(ctx, dc->dbobj, d, dc->name, dc->name_n, DOCDB_MAINT_COLL_VERIFY, 0);
}

static JSValue coll_mmap_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocDb* d = NULL;
    dd_coll* c = docdb_coll_get(ctx, this_val, &d, -1);
    dd_mmap_stats_t st;
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    memset(&st, 0, sizeof st);
    if (c) {
        dd_coll_mmap_stats(c, &st);
    } else {
        st.is_disk = d->db->is_disk;
        st.read_only = d->db->read_only;
        st.partition_size = d->db->store_opts.partition_size;
        st.meta_partition_size = d->db->store_opts.meta_partition_size
            ? d->db->store_opts.meta_partition_size
            : DDCAT_DEFAULT_META_PART_SIZE;
        st.max_resident_bytes = d->db->store_opts.max_resident_bytes;
    }
    return docdb_mmap_stats_obj(ctx, &st);
}

static JSValue coll_name(JSContext* ctx, JSValueConst this_val)
{
    DocColl* c = JS_GetOpaque2(ctx, this_val, docdb_coll_class_id);
    if (!c)
        return JS_EXCEPTION;
    return JS_NewStringLenWtf8(ctx, c->name, c->name_n);
}

static JSValue coll_persist(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DocColl* dc = JS_GetOpaque2(ctx, this_val, docdb_coll_class_id);
    DocDb* d;
    dd_coll* c;
    char* path;
    int do_fsync;
    JSValue r;
    if (!dc)
        return JS_EXCEPTION;
    c = docdb_coll_get(ctx, this_val, &d, 1);
    if (!c)
        return JS_EXCEPTION;
    if (argc < 1 || (!JS_IsString(argv[0]) && !dyn_value_is_path(argv[0])))
        return JS_ThrowTypeError(ctx, "persist(path): path must be a string or Path");
    if (dyn_opts_strict(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, PERSIST_KEYS, countof(PERSIST_KEYS)) < 0
        || docdb_opt_bool(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "fsync", 1, &do_fsync) < 0)
        return JS_EXCEPTION;
    path = docdb_dup_path_val(ctx, argv[0], "persist(path)");
    if (!path)
        return JS_EXCEPTION;
    c = docdb_coll_get(ctx, this_val, &d, 1);
    if (!c) {
        free(path);
        return JS_EXCEPTION;
    }
    r = docdb_persist(ctx, dc->dbobj, d, c, path, do_fsync);
    free(path);
    return r;
}

const JSCFunctionListEntry docdb_coll_funcs[] = {
    JS_CGETSET_DEF("name", coll_name, NULL),
    JS_CFUNC_DEF("insertOne", 1, coll_insert_one),
    JS_CFUNC_DEF("insertMany", 1, coll_insert_many),
    JS_CFUNC_DEF("find", 0, coll_find),
    JS_CFUNC_DEF("findOne", 0, coll_find_one),
    JS_CFUNC_DEF("countDocuments", 0, coll_count),
    JS_CFUNC_DEF("estimatedDocumentCount", 0, coll_estimated),
    JS_CFUNC_DEF("distinct", 1, coll_distinct),
    JS_CFUNC_MAGIC_DEF("updateOne", 2, coll_update, 0),
    JS_CFUNC_MAGIC_DEF("updateMany", 2, coll_update, 1),
    JS_CFUNC_MAGIC_DEF("replaceOne", 2, coll_update, 2),
    JS_CFUNC_MAGIC_DEF("deleteOne", 1, coll_delete, 0),
    JS_CFUNC_MAGIC_DEF("deleteMany", 1, coll_delete, 1),
    JS_CFUNC_MAGIC_DEF("findOneAndUpdate", 2, coll_find_one_and, 0),
    JS_CFUNC_MAGIC_DEF("findOneAndReplace", 2, coll_find_one_and, 1),
    JS_CFUNC_DEF("findOneAndDelete", 1, coll_find_one_and_delete),
    JS_CFUNC_DEF("bulkWrite", 1, coll_bulk_write),
    JS_CFUNC_DEF("createIndex", 1, docdb_create_index),
    JS_CFUNC_DEF("dropIndex", 1, docdb_drop_index),
    JS_CFUNC_DEF("listIndexes", 0, docdb_list_indexes),
    JS_CFUNC_DEF("explain", 0, docdb_explain),
    JS_CFUNC_DEF("aggregate", 1, docdb_aggregate),
    JS_CFUNC_MAGIC_DEF("watch", 0, docdb_watch, 0),
    JS_CFUNC_DEF("persist", 1, coll_persist),
    JS_CFUNC_DEF("compact", 0, coll_compact),
    JS_CFUNC_DEF("verify", 0, coll_verify),
    JS_CFUNC_DEF("mmapStats", 0, coll_mmap_stats),
    JS_CFUNC_DEF("drop", 0, coll_drop),
};

const int docdb_coll_nfuncs = (int)countof(docdb_coll_funcs);

#endif
