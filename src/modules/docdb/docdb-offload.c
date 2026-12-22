#include "docdb-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_DOCDB)

typedef struct {
    JSValue dbobj;
    DocDb* d;
    DynResource* res;
    char* path;
    int do_fsync;
    uint64_t epoch;
    dd_snap_coll* colls;
    dd_docstore_t** stores;
    dd_slot_t** snaps;
    dyn_bson_w* metas;
    int ncoll;
    dyn_bson_w catalog;
    uint64_t bytes;
    uint64_t docs;
    dd_err err;
    int rc;
    int fresh;
    int resolve_db;
    int has_lock;
    DynResLock lock;
    dd_db* scratch;
    dd_snap_loaded loaded;
} DocJob;

static void job_free(JSContext* ctx, DocJob* j)
{
    int i;
    for (i = 0; i < j->ncoll; i++) {
        free(j->colls[i].name);
        free(j->snaps[i]);
        if (j->stores[i])
            dd_docstore_unpin_async(j->stores[i]);
        dyn_bson_w_free(&j->metas[i]);
    }
    free(j->colls);
    free(j->stores);
    free(j->snaps);
    free(j->metas);
    dyn_bson_w_free(&j->catalog);
    dd_snap_loaded_free(&j->loaded);
    if (j->scratch)
        dd_db_free(j->scratch);
    free(j->path);
    if (j->d)
        j->d->async_jobs--;
    if (j->res && j->res->async_users > 0)
        j->res->async_users--;
    if (j->has_lock)
        dyn_res_unlock(ctx, &j->lock);
    JS_FreeValue(ctx, j->dbobj);
    free(j);
}

static DocJob* job_new(JSContext* ctx, JSValueConst dbobj, DocDb* d, const char* path, int track_reader)
{
    DocJob* j = calloc(1, sizeof *j);
    if (!j || !(j->path = strdup(path))) {
        free(j);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    j->dbobj = JS_DupValue(ctx, dbobj);
    j->d = d;
    if (track_reader) {
        j->res = dyn_res_get(ctx, dbobj, docdb_db_class_id);
        if (j->res)
            j->res->async_users++;
    }
    d->async_jobs++;
    dyn_bson_w_init(&j->catalog);
    return j;
}

static JSValue persist_entry(JSContext* ctx, void* arg)
{
    DocJob* j = arg;
    JSValue r;
    dyn_fiber_offload();
    j->rc = dd_snap_write(j->path, j->catalog.p, j->colls, j->ncoll, j->do_fsync, &j->bytes, &j->err);
    dyn_fiber_onjs();
    dd_db_unpin(j->d->db, j->epoch);
    if (j->rc < 0) {
        docdb_throw(ctx, &j->err);
        job_free(ctx, j);
        return JS_EXCEPTION;
    }
    r = JS_NewObject(ctx);
    if (!JS_IsException(r)) {
        JS_DefinePropertyValueStr(ctx, r, "path", JS_NewStringWtf8(ctx, j->path), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, r, "bytes", JS_NewFloat64(ctx, (double)j->bytes), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, r, "collections", JS_NewInt32(ctx, j->ncoll), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, r, "documents", JS_NewFloat64(ctx, (double)j->docs), JS_PROP_C_W_E);
    }
    job_free(ctx, j);
    if (JS_HasException(ctx)) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    return r;
}

static int snap_coll(DocJob* j, dd_coll* c)
{
    dd_snap_coll* sc = &j->colls[j->ncoll];
    dyn_bson_w* m = &j->metas[j->ncoll];
    dd_slot_t* slots = NULL;
    uint32_t nslots = 0u;
    dyn_bson_w_init(m);
    char* nm = (char*)malloc(c->name_n + 1);
    if (!nm || dd_snap_coll_meta(c, m) < 0 || dd_docstore_pin_async(c->store) != DDDS_OK) {
        free(nm);
        dyn_bson_w_free(m);
        return -1;
    }
    if (dd_docstore_snap_slots(c->store, &slots, &nslots) != DDDS_OK) {
        dd_docstore_unpin_async(c->store);
        free(nm);
        dyn_bson_w_free(m);
        return -1;
    }
    j->stores[j->ncoll] = c->store;
    j->snaps[j->ncoll] = slots;
    memcpy(nm, c->name, c->name_n + 1);
    sc->name = nm;
    sc->name_n = c->name_n;
    sc->view = dd_coll_view(c);
    sc->view.snap = slots;
    sc->view.ndocs = nslots;
    sc->view.use_rwlock = 1u;
    sc->meta = m->p;
    j->docs += c->count;
    j->ncoll++;
    return 0;
}

JSValue docdb_persist(JSContext* ctx, JSValueConst dbobj, DocDb* d, dd_coll* only, const char* path, int do_fsync)
{
    DocJob* j = job_new(ctx, dbobj, d, path, 1);
    int i, n = only ? 1 : d->db->ncoll;
    JSValue p;
    if (!j)
        return JS_EXCEPTION;
    j->do_fsync = do_fsync;
    j->colls = calloc((size_t)(n ? n : 1), sizeof *j->colls);
    j->metas = calloc((size_t)(n ? n : 1), sizeof *j->metas);
    j->stores = calloc((size_t)(n ? n : 1), sizeof *j->stores);
    j->snaps = calloc((size_t)(n ? n : 1), sizeof *j->snaps);
    if (!j->colls || !j->metas || !j->stores || !j->snaps)
        goto oom;
    dyn_bson_w_doc_begin(&j->catalog);
    if (d->db->name)
        dyn_bson_w_string(&j->catalog, "name", 4, d->db->name, strlen(d->db->name));
    dyn_bson_w_doc_end(&j->catalog);
    if (j->catalog.oom)
        goto oom;
    for (i = 0; i < n; i++)
        if (snap_coll(j, only ? only : d->db->coll[i]) < 0)
            goto oom;
    j->epoch = dd_db_pin(d->db);
    if (!j->epoch)
        goto oom;
    p = dyn_fiber_start(ctx, persist_entry, j);
    if (JS_IsException(p)) {
        dd_db_unpin(d->db, j->epoch);
        job_free(ctx, j);
    }
    return p;
oom:
    job_free(ctx, j);
    return JS_ThrowOutOfMemory(ctx);
}

static int install_loaded_disk(dd_db* db, dd_coll* src, dd_err* e)
{
    dd_coll* dst = dd_db_create(db, src->name, src->name_n, e);
    if (!dst)
        return -1;
    dst->ring_cap = src->ring_cap;
    if (src->options && src->options_n) {
        dst->options = malloc(src->options_n);
        if (!dst->options)
            return dd_fail(e, DD_E_OOM, "out of memory");
        memcpy(dst->options, src->options, src->options_n);
        dst->options_n = src->options_n;
    }
    dd_doc_rc_t drc;
    dd_doc_rc_init(&drc, src->store, 0);
    uint32_t ns = dd_docstore_nslots(src->store);
    for (uint32_t d = 0u; d < ns; d++) {
        uint32_t dlen = 0u;
        const uint8_t* doc = dd_doc_rc_get(&drc, d, &dlen);
        uint32_t dno = 0u;
        if (doc && dd_coll_insert(dst, doc, dlen, &dno, e) < 0) {
            dd_doc_rc_release(&drc);
            return -1;
        }
    }
    dd_doc_rc_release(&drc);
    for (int k = 0; k < src->nix; k++) {
        dyn_bson_val key;
        dd_index* ix = NULL;
        if (dyn_bson_find(src->ix[k]->spec, "key", 3, &key) && key.type == DYN_BSON_DOC) {
            if (dd_index_create(dst, key.val, src->ix[k]->spec, &ix, e) < 0)
                return -1;
        }
    }
    return 0;
}

static JSValue load_finish(JSContext* ctx, DocJob* j)
{
    DocDb* d = j->d;
    JSValue r;
    int i;
    if (d->db->read_only)
        return docdb_throw_code(ctx, DD_E_RDONLY, "load: database is read-only");
    if (j->fresh)
        while (d->db->ncoll)
            dd_db_drop(d->db, d->db->coll[0]->name, d->db->coll[0]->name_n);
    for (i = 0; i < j->loaded.ncoll; i++) {
        dd_coll* c = j->loaded.colls[i];
        if (dd_db_find(d->db, c->name, c->name_n))
            dd_db_drop(d->db, c->name, c->name_n);
        if (d->db->is_disk) {
            dd_err e = { 0 };
            int rc = install_loaded_disk(d->db, c, &e);
            dd_coll_free(c);
            j->loaded.colls[i] = NULL;
            if (rc < 0) {
                for (i++; i < j->loaded.ncoll; i++)
                    dd_coll_free(j->loaded.colls[i]);
                j->loaded.ncoll = 0;
                d->gen++;
                return docdb_throw(ctx, &e);
            }
        } else {
            c->db = d->db;
            if (dd_db_install(d->db, c) < 0) {
                while (i < j->loaded.ncoll)
                    dd_coll_free(j->loaded.colls[i++]);
                j->loaded.ncoll = 0;
                d->gen++;
                return JS_ThrowOutOfMemory(ctx);
            }
            j->loaded.colls[i] = NULL;
        }
    }
    if (j->resolve_db) {
        dyn_bson_val nm, user;
        if (dyn_bson_find(j->loaded.catalog, "user", 4, &user) && user.type == DYN_BSON_DOC
            && dyn_bson_find(user.val, "name", 4, &nm) && nm.type == DYN_BSON_STRING) {
            const char* ns = (const char*)nm.val + 4;
            size_t nlen = strlen(ns);
            char* s = strdup(ns);
            if (s) {
                free(d->db->name);
                d->db->name = s;
                if (d->db->is_disk)
                    (void)dd_cat_set_name(&d->db->cat, ns, nlen);
            }
        }
        r = JS_DupValue(ctx, j->dbobj);
    } else {
        r = JS_NewObject(ctx);
        if (!JS_IsException(r)) {
            JS_DefinePropertyValueStr(ctx, r, "path", JS_NewStringWtf8(ctx, j->path), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, r, "bytes", JS_NewFloat64(ctx, (double)j->loaded.bytes), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, r, "collections", JS_NewInt32(ctx, j->loaded.ncoll), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, r, "documents", JS_NewFloat64(ctx, (double)j->loaded.docs), JS_PROP_C_W_E);
        }
    }
    if (d->db->is_disk)
        (void)dd_db_sync_catalog(d->db, 0, 0);
    d->gen++;
    free(j->loaded.colls);
    j->loaded.colls = NULL;
    j->loaded.ncoll = 0;
    if (JS_HasException(ctx)) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    return r;
}

static JSValue load_entry(JSContext* ctx, void* arg)
{
    DocJob* j = arg;
    JSValue r;
    dyn_fiber_offload();
    j->rc = dd_snap_read(j->path, j->scratch, &j->loaded, &j->err);
    dyn_fiber_onjs();
    if (j->rc < 0) {
        docdb_throw(ctx, &j->err);
        job_free(ctx, j);
        return JS_EXCEPTION;
    }
    r = load_finish(ctx, j);
    job_free(ctx, j);
    return r;
}

JSValue docdb_load(JSContext* ctx, JSValueConst dbobj, DocDb* d, const char* path, int fresh)
{
    if (d->persist_active > 0)
        return JS_ThrowTypeError(ctx, "Database.load: persist in progress");
    DocJob* j = job_new(ctx, dbobj, d, path, 0);
    JSValue p;
    if (!j)
        return JS_EXCEPTION;
    j->fresh = fresh & 1;
    j->resolve_db = (fresh & 2) != 0;
    j->scratch = dd_db_new("load");
    if (!j->scratch) {
        job_free(ctx, j);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (dyn_res_lock(ctx, dbobj, docdb_db_class_id, 1, &j->lock) < 0) {
        job_free(ctx, j);
        return JS_EXCEPTION;
    }
    j->has_lock = 1;
    p = dyn_fiber_start(ctx, load_entry, j);
    if (JS_IsException(p))
        job_free(ctx, j);
    return p;
}

// ==================== Offloaded Mmap Maintenance (persist / compact / verify) ====================

typedef struct {
    DocDb* d;
    dd_coll* c;
    JSValue dbobj;
    DynResource* res;
    DynResLock lock;
    int has_lock;
    int op;
    int full;
    int rc;
    dd_err err;
} DocMaintJob;

static void maint_free(JSContext* ctx, DocMaintJob* j)
{
    if (j->d) {
        if (j->op == DOCDB_MAINT_PERSIST && j->d->persist_active > 0)
            j->d->persist_active--;
        j->d->async_jobs--;
    }
    if (j->res) {
        if (j->res->async_users > 0)
            j->res->async_users--;
        j->res = NULL;
    }
    if (j->has_lock) {
        dyn_res_unlock(ctx, &j->lock);
        j->has_lock = 0;
    }
    if (!JS_IsUndefined(j->dbobj)) {
        JS_FreeValue(ctx, j->dbobj);
        j->dbobj = JS_UNDEFINED;
    }
    free(j);
}

static JSValue maint_entry(JSContext* ctx, void* arg)
{
    DocMaintJob* j = arg;
    if (j->op == DOCDB_MAINT_PERSIST) {
        // Two-phase dup(fd) persist: prep & meta CRC on JS thread (~30us), fsync off-thread with ZERO db lock blackout!
        dd_db_persist_plan_t plan;
        dd_db_persist_plan_init(&plan);
        j->rc = dd_db_persist_prep(j->d->db, &plan, &j->err);
        if (j->rc == 0) {
            dyn_fiber_offload();
            j->rc = dd_db_persist_sync_data(&plan, j->full, &j->err);
            dyn_fiber_onjs();
        }
        if (j->rc == 0 && j->d->db) {
            j->rc = dd_db_persist_commit_meta(j->d->db, &plan, j->full, &j->err);
        }
        if (j->rc == 0) {
            dyn_fiber_offload();
            j->rc = dd_db_persist_sync_meta(&plan, j->full, &j->err);
            dyn_fiber_onjs();
            if (j->d && j->d->db)
                dd_db_persist_finish_meta(j->d->db, &plan, j->rc);
        }
        dd_db_persist_plan_free(&plan);
        if (j->rc < 0) {
            if (j->d && j->d->db) {
                for (int ci = 0; ci < j->d->db->ncoll; ci++)
                    dd_docstore_clear_dirty_large(j->d->db->coll[ci]->store, 0);
            }
            docdb_throw(ctx, &j->err);
            maint_free(ctx, j);
            return JS_EXCEPTION;
        }
        maint_free(ctx, j);
        return JS_UNDEFINED;
    }
    dyn_fiber_offload();
    switch (j->op) {
    case DOCDB_MAINT_DB_COMPACT:
        j->rc = dd_db_compact(j->d->db, &j->err);
        break;
    case DOCDB_MAINT_DB_VERIFY:
        j->rc = dd_db_verify(j->d->db, &j->err);
        break;
    case DOCDB_MAINT_COLL_COMPACT:
        j->rc = j->c ? dd_coll_compact(j->c, &j->err) : 0;
        break;
    case DOCDB_MAINT_COLL_VERIFY:
        j->rc = j->c ? dd_coll_verify(j->c, &j->err) : 0;
        break;
    default:
        j->rc = dd_fail(&j->err, DD_E_INTERNAL, "unknown maintenance op");
        break;
    }
    dyn_fiber_onjs();
    if (j->rc < 0) {
        docdb_throw(ctx, &j->err);
        maint_free(ctx, j);
        return JS_EXCEPTION;
    }
    maint_free(ctx, j);
    return JS_UNDEFINED;
}

JSValue docdb_maint_op(JSContext* ctx, JSValueConst dbobj, DocDb* d, const char* coll_name, size_t coll_name_n,
    int op, int full)
{
    DocMaintJob* j = calloc(1, sizeof *j);
    JSValue p;
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->dbobj = JS_UNDEFINED;
    if (op == DOCDB_MAINT_PERSIST) {
        DynResource* r = dyn_res_get(ctx, dbobj, docdb_db_class_id);
        if (!r || dyn_res_check_read(ctx, r, "Database.persist") < 0) {
            free(j);
            return JS_EXCEPTION;
        }
        j->res = r;
        j->res->async_users++;
        j->dbobj = JS_DupValue(ctx, dbobj);
        d->persist_active++;
    } else {
        if (d->persist_active > 0) {
            free(j);
            return JS_ThrowTypeError(ctx, "Database: persist in progress");
        }
        if (dyn_res_lock(ctx, dbobj, docdb_db_class_id, 1, &j->lock) < 0) {
            free(j);
            return JS_EXCEPTION;
        }
        j->has_lock = 1;
    }
    j->d = d;
    j->op = op;
    j->full = full;
    if (coll_name)
        j->c = dd_db_find(d->db, coll_name, coll_name_n);
    d->async_jobs++;
    p = dyn_fiber_start(ctx, maint_entry, j);
    if (JS_IsException(p))
        maint_free(ctx, j);
    return p;
}

#endif
