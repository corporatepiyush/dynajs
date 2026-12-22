#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "dd.h"
#include "../dyn-hash.h"

int dd_fail_msg(dd_err* e, int code, const char* fmt, ...)
{
    va_list ap;
    if (!e)
        return -1;
    e->code = code;
    va_start(ap, fmt);
    vsnprintf(e->msg, sizeof e->msg, fmt, ap);
    va_end(ap);
    return -1;
}

const char* dd_code_name(int code)
{
    switch (code) {
    case DD_E_INTERNAL:
        return "InternalError";
    case DD_E_BADVALUE:
        return "BadValue";
    case DD_E_FAILEDTOPARSE:
        return "FailedToParse";
    case DD_E_TYPEMISMATCH:
        return "TypeMismatch";
    case DD_E_NAMESPACENOTFOUND:
        return "NamespaceNotFound";
    case DD_E_INDEXNOTFOUND:
        return "IndexNotFound";
    case DD_E_PATHNOTVIABLE:
        return "PathNotViable";
    case DD_E_CONFLICTINGUPDATE:
        return "ConflictingUpdateOperators";
    case DD_E_IMMUTABLEFIELD:
        return "ImmutableField";
    case DD_E_INVALIDOPTIONS:
        return "InvalidOptions";
    case DD_E_INDEXOPTIONSCONFLICT:
        return "IndexOptionsConflict";
    case DD_E_INDEXKEYSPECSCONFLICT:
        return "IndexKeySpecsConflict";
    case DD_E_DOCVALIDATION:
        return "DocumentValidationFailure";
    case DD_E_PARALLELARRAYS:
        return "CannotIndexParallelArrays";
    case DD_E_HISTORYLOST:
        return "ChangeStreamHistoryLost";
    case DD_E_DUPKEY:
        return "DuplicateKey";
    case DD_E_NSEXISTS:
        return "NamespaceExists";
    case 31250:
        return "PathCollision";
    case 31254:
        return "ProjectionMixed";
    case DD_E_OOM:
        return "ExceededMemoryLimit";
    case DD_E_BADSNAPSHOT:
        return "InvalidSnapshotFile";
    case DD_E_IO:
        return "SnapshotIOError";
    case DD_E_TOOLARGE:
        return "BSONObjectTooLarge";
    case DD_E_REGEXTIMEOUT:
        return "RegexTimeout";
    case DD_E_RDONLY:
        return "NotWritablePrimary";
    case DD_E_CORRUPT:
        return "DataCorruption";
    case DD_E_DIRTY:
        return "DirtyShutdown";
    case DD_E_LOCKED:
        return "LockFailed";
    }
    return "UnknownError";
}

uint64_t dd_hash_bytes(const uint8_t* p, size_t n)
{
    return dyn_xxh64(p, n, 0x9E3779B97F4A7C15ull);
}

int dd_idvec_push(dd_idvec* v, uint32_t x)
{
    if (v->n == v->cap) {
        uint32_t nc = v->cap ? v->cap * 2 : 64;
        uint32_t* np = realloc(v->ids, (size_t)nc * sizeof *np);
        if (!np)
            return -1;
        v->ids = np;
        v->cap = nc;
    }
    v->ids[v->n++] = x;
    return 0;
}

void dd_idvec_free(dd_idvec* v)
{
    free(v->ids);
    v->ids = NULL;
    v->n = v->cap = 0;
}

int dd_mds_fail(dd_err* e, int mrc, const char* what)
{
    switch (mrc) {
    case DDCAT_ERR_OOM:
        return dd_fail(e, DD_E_OOM, "out of memory");
    case DDCAT_ERR_RDONLY:
        return dd_fail(e, DD_E_RDONLY, "%s: database is read-only", what ? what : "docdb");
    case DDCAT_ERR_CORRUPT:
        return dd_fail(e, DD_E_CORRUPT, "%s: corrupted store or checksum mismatch", what ? what : "docdb");
    case DDCAT_ERR_DIRTY:
        return dd_fail(e, DD_E_DIRTY, "%s: store was not closed cleanly (dirty bit set)", what ? what : "docdb");
    case DDCAT_ERR_LOCKED:
        return dd_fail(e, DD_E_LOCKED, "%s: database directory is locked by another handle", what ? what : "docdb");
    case DDCAT_ERR_INVALID:
        return dd_fail(e, DD_E_INVALIDOPTIONS, "%s: invalid storage options", what ? what : "docdb");
    case DDCAT_ERR_NOTFOUND:
        return dd_fail(e, DD_E_IO, "%s: database path not found", what ? what : "docdb");
    default:
        return dd_fail(e, DD_E_IO, "%s: storage I/O error (%d)", what ? what : "docdb", mrc);
    }
}

static int db_build_cat_colls(const dd_db* db, dd_cat_coll_t** out_arr, uint32_t* out_n)
{
    *out_arr = NULL;
    *out_n = (uint32_t)db->ncoll;
    if (db->ncoll == 0)
        return DDCAT_OK;
    dd_cat_coll_t* arr = (dd_cat_coll_t*)calloc((size_t)db->ncoll, sizeof(*arr));
    if (!arr)
        return DDCAT_ERR_OOM;
    for (int i = 0; i < db->ncoll; i++) {
        const dd_coll* c = db->coll[i];
        arr[i].coll_id = c->coll_id;
        arr[i].next_ix_id = c->next_ix_id;
        arr[i].next_vec_id = c->next_vec_id;
        arr[i].ring_cap = c->ring_cap;
        arr[i].name_len = (uint32_t)c->name_n;
        arr[i].name = c->name;
        arr[i].opts_len = (uint32_t)c->options_n;
        arr[i].opts = c->options;
        arr[i].nix = (uint32_t)c->nix;
        if (c->nix > 0) {
            arr[i].ix = (dd_cat_ix_t*)calloc((size_t)c->nix, sizeof(*arr[i].ix));
            if (!arr[i].ix) {
                for (int k = 0; k < i; k++) {
                    free(arr[k].ix);
                    free(arr[k].vec);
                }
                free(arr);
                return DDCAT_ERR_OOM;
            }
            for (int j = 0; j < c->nix; j++) {
                arr[i].ix[j].ix_id = c->ix[j]->ix_id;
                arr[i].ix[j].spec_len = (uint32_t)c->ix[j]->spec_n;
                arr[i].ix[j].spec = c->ix[j]->spec;
            }
        }
        arr[i].nvec = (uint32_t)c->nvec;
        if (c->nvec > 0) {
            arr[i].vec = (dd_cat_vec_t*)calloc((size_t)c->nvec, sizeof(*arr[i].vec));
            if (!arr[i].vec) {
                free(arr[i].ix);
                for (int k = 0; k < i; k++) {
                    free(arr[k].ix);
                    free(arr[k].vec);
                }
                free(arr);
                return DDCAT_ERR_OOM;
            }
            for (int j = 0; j < c->nvec; j++) {
                arr[i].vec[j].vec_id = c->vecs[j]->vec_id;
                arr[i].vec[j].dim = c->vecs[j]->dim;
                arr[i].vec[j].path_len = (uint32_t)c->vecs[j]->field_path_len;
                arr[i].vec[j].path = c->vecs[j]->field_path;
            }
        }
    }
    *out_arr = arr;
    return DDCAT_OK;
}

static void db_free_cat_colls_shallow(dd_cat_coll_t* arr, uint32_t n)
{
    if (!arr)
        return;
    for (uint32_t i = 0u; i < n; i++) {
        free(arr[i].ix);
        free(arr[i].vec);
    }
    free(arr);
}

int dd_db_sync_catalog(dd_db* db, int clear_dirty, int persist_mode)
{
    if (!db || !db->is_disk || db->read_only)
        return DDCAT_OK;
    db->cat.next_coll_id = db->next_coll_id;
    dd_cat_coll_t* arr = NULL;
    uint32_t n = 0u;
    int rc = db_build_cat_colls(db, &arr, &n);
    if (rc != DDCAT_OK)
        return rc;
    rc = dd_cat_write(&db->cat, arr, n, clear_dirty, persist_mode);
    db_free_cat_colls_shallow(arr, n);
    return rc;
}

dd_db* dd_db_new_opts(const char* name, const dd_db_opts_t* opts, dd_err* e)
{
    dd_db* db = (dd_db*)calloc(1, sizeof(*db));
    if (!db) {
        dd_fail(e, DD_E_OOM, "out of memory");
        return NULL;
    }
    db->cat.lock_fd = -1;
    db->name = strdup(name ? name : "test");
    if (!db->name) {
        free(db);
        dd_fail(e, DD_E_OOM, "out of memory");
        return NULL;
    }
    db->ring_default = (opts && opts->ring_default) ? (int)opts->ring_default : 4096;
    db->next_coll_id = 1u;

    uint32_t ps = (opts && opts->partition_size) ? opts->partition_size : DDCAT_DEFAULT_PART_SIZE;
    uint32_t mps = (opts && opts->meta_partition_size) ? opts->meta_partition_size : DDCAT_DEFAULT_META_PART_SIZE;
    uint64_t mrb = (opts && opts->max_resident_bytes) ? opts->max_resident_bytes : DDCAT_DEFAULT_MAX_RESIDENT;
    if (mrb < ps)
        mrb = ps;
    db->store_opts.partition_size = ps;
    db->store_opts.meta_partition_size = mps;
    db->store_opts.max_resident_bytes = mrb;
    db->store_opts.read_only = (opts && opts->read_only) ? 1 : 0;
    db->store_opts.preload = (opts && opts->preload) ? 1 : 0;
    db->read_only = db->store_opts.read_only ? 1u : 0u;

    if (opts && opts->path) {
        int rc = dd_cat_create(
            &db->cat, opts->path, db->name, strlen(db->name), ps, mps, mrb, (uint32_t)db->ring_default);
        if (rc != DDCAT_OK) {
            free(db->name);
            free(db);
            dd_mds_fail(e, rc, "Database");
            return NULL;
        }
        db->is_disk = 1u;
    }
    return db;
}

dd_db* dd_db_new(const char* name)
{
    return dd_db_new_opts(name, NULL, NULL);
}

static dd_coll* db_open_coll_disk(dd_db* db, const dd_cat_coll_t* cc, dd_err* e)
{
    char cdir[PATH_MAX], ddir[PATH_MAX], idir[PATH_MAX], vdir[PATH_MAX];
    int n = snprintf(cdir, sizeof(cdir), "%s/c_%u", db->cat.dir_path, cc->coll_id);
    if (n <= 0 || (size_t)n >= sizeof(cdir)) {
        dd_fail(e, DD_E_IO, "collection directory path too long");
        return NULL;
    }
    dd_coll* c = (dd_coll*)calloc(1, sizeof(*c));
    if (!c) {
        dd_fail(e, DD_E_OOM, "out of memory");
        return NULL;
    }
    c->name = (char*)malloc((size_t)cc->name_len + 1u);
    c->dir_path = strdup(cdir);
    if (!c->name || !c->dir_path) {
        free(c->name);
        free(c->dir_path);
        free(c);
        dd_fail(e, DD_E_OOM, "out of memory");
        return NULL;
    }
    memcpy(c->name, cc->name, cc->name_len);
    c->name[cc->name_len] = '\0';
    c->name_n = cc->name_len;
    c->db = db;
    c->coll_id = cc->coll_id;
    c->next_ix_id = cc->next_ix_id ? cc->next_ix_id : 1u;
    c->next_vec_id = cc->next_vec_id ? cc->next_vec_id : 1u;
    c->ring_cap = cc->ring_cap ? cc->ring_cap : (uint32_t)db->ring_default;
    if (cc->opts_len > 0u && cc->opts) {
        c->options = (uint8_t*)malloc(cc->opts_len);
        if (!c->options) {
            dd_coll_free(c);
            dd_fail(e, DD_E_OOM, "out of memory");
            return NULL;
        }
        memcpy(c->options, cc->opts, cc->opts_len);
        c->options_n = cc->opts_len;
    }

    if (snprintf(ddir, sizeof(ddir), "%s/docs", cdir) >= (int)sizeof(ddir)
        || snprintf(idir, sizeof(idir), "%s/id", cdir) >= (int)sizeof(idir)) {
        dd_coll_free(c);
        dd_fail(e, DD_E_IO, "collection path too long");
        return NULL;
    }

    ddds_opts_t ds_opts = { 0 };
    ds_opts.partition_size = db->store_opts.partition_size;
    ds_opts.meta_partition_size = db->store_opts.meta_partition_size;
    ds_opts.max_resident_bytes = db->store_opts.max_resident_bytes;
    ds_opts.read_only = db->store_opts.read_only;
    ds_opts.preload = db->store_opts.preload;
    int rc = dd_docstore_open(&c->store, ddir, &ds_opts);
    if (rc != DDDS_OK) {
        dd_coll_free(c);
        dd_mds_fail(e, rc, "Database.open(docs)");
        return NULL;
    }
    ddid_opts_t id_opts = { 0 };
    id_opts.path = idir;
    id_opts.partition_size = db->store_opts.partition_size;
    id_opts.meta_partition_size = db->store_opts.meta_partition_size;
    id_opts.max_resident_bytes = db->store_opts.max_resident_bytes;
    id_opts.read_only = db->store_opts.read_only;
    id_opts.preload = db->store_opts.preload;
    rc = ddid_store_open(DDID_KIND_DOC_ID, &id_opts, &c->id_st);
    if (rc != DDID_OK) {
        dd_coll_free(c);
        dd_mds_fail(e, rc, "Database.open(id)");
        return NULL;
    }
    rc = dd_idhash_verify(c->id_st);
    if (rc != DDID_OK) {
        dd_coll_free(c);
        dd_mds_fail(e, rc, "Database.open(id verify)");
        return NULL;
    }
    c->count = dd_docstore_count(c->store);
    c->version = dd_docstore_version(c->store);
    if (dd_docstore_nslots(c->store) >= DD_COL_MIN_DOCS) {
        uint64_t cap = db->store_opts.max_resident_bytes / 4u;
        c->col_cache = dd_colcache_new(cap);
    }

    for (uint32_t j = 0u; j < cc->nix; j++) {
        if (dd_index_open_disk(c, cc->ix[j].ix_id, cc->ix[j].spec, cc->ix[j].spec_len, e) < 0) {
            dd_coll_free(c);
            return NULL;
        }
    }

    for (uint32_t j = 0u; j < cc->nvec; j++) {
        if (snprintf(vdir, sizeof(vdir), "%s/vec_%u", cdir, cc->vec[j].vec_id) >= (int)sizeof(vdir)) {
            dd_coll_free(c);
            dd_fail(e, DD_E_IO, "vector store path too long");
            return NULL;
        }
        dd_vecstore_t* vs = NULL;
        ddvs_opts_t vs_opts = { 0 };
        vs_opts.partition_size = db->store_opts.partition_size;
        vs_opts.meta_partition_size = db->store_opts.meta_partition_size;
        vs_opts.max_resident_bytes = db->store_opts.max_resident_bytes;
        vs_opts.read_only = db->store_opts.read_only;
        vs_opts.preload = db->store_opts.preload;
        rc = dd_vecstore_open(&vs, vdir, cc->vec[j].vec_id, &vs_opts);
        if (rc != DDVS_OK) {
            dd_coll_free(c);
            dd_mds_fail(e, rc, "Database.open(vec)");
            return NULL;
        }
        if (c->nvec == c->capvec) {
            int nc = c->capvec ? c->capvec * 2 : 4;
            dd_vecstore_t** nv = (dd_vecstore_t**)realloc(c->vecs, (size_t)nc * sizeof(*nv));
            dd_path* np = (dd_path*)realloc(c->vec_paths, (size_t)nc * sizeof(*np));
            if (!nv || !np) {
                if (nv)
                    c->vecs = nv;
                if (np)
                    c->vec_paths = np;
                dd_vecstore_release(vs);
                dd_coll_free(c);
                dd_fail(e, DD_E_OOM, "out of memory");
                return NULL;
            }
            c->vecs = nv;
            c->vec_paths = np;
            c->capvec = nc;
        }
        if (dd_path_parse(&c->vec_paths[c->nvec], vs->field_path, vs->field_path_len, e) < 0) {
            dd_vecstore_release(vs);
            dd_coll_free(c);
            return NULL;
        }
        c->vecs[c->nvec++] = vs;
    }
    return c;
}

static void dd_db_free_impl(dd_db* db, int sync_catalog);

dd_db* dd_db_open(const char* dir_path, const dd_db_opts_t* opts, dd_err* e)
{
    if (!dir_path || !dir_path[0]) {
        dd_fail(e, DD_E_INVALIDOPTIONS, "Database.open: path is required");
        return NULL;
    }
    dd_db* db = (dd_db*)calloc(1, sizeof(*db));
    if (!db) {
        dd_fail(e, DD_E_OOM, "out of memory");
        return NULL;
    }
    db->cat.lock_fd = -1;
    uint32_t expect_ps = opts ? opts->partition_size : 0u;
    uint32_t expect_mps = opts ? opts->meta_partition_size : 0u;
    uint64_t mrb = (opts && opts->max_resident_bytes) ? opts->max_resident_bytes : 0u;
    int ro = (opts && opts->read_only) ? 1 : 0;

    dd_cat_coll_t* colls = NULL;
    uint32_t ncoll = 0u;
    int rc = dd_cat_open(&db->cat, dir_path, expect_ps, expect_mps, mrb, ro, &colls, &ncoll);
    if (rc != DDCAT_OK) {
        free(db);
        dd_mds_fail(e, rc, "Database.open");
        return NULL;
    }

    db->name = strdup(db->cat.db_name ? db->cat.db_name : "test");
    if (!db->name) {
        dd_cat_colls_free(colls, ncoll);
        dd_cat_close(&db->cat);
        free(db);
        dd_fail(e, DD_E_OOM, "out of memory");
        return NULL;
    }
    db->is_disk = 1u;
    db->read_only = ro ? 1u : 0u;
    db->ring_default = (opts && opts->ring_default) ? (int)opts->ring_default : (int)db->cat.ring_default;
    db->next_coll_id = db->cat.next_coll_id ? db->cat.next_coll_id : 1u;
    db->store_opts.partition_size = db->cat.partition_size;
    db->store_opts.meta_partition_size = db->cat.meta_partition_size;
    db->store_opts.max_resident_bytes = db->cat.max_resident_bytes;
    db->store_opts.read_only = (uint8_t)(ro != 0);
    db->store_opts.preload = (opts && opts->preload) ? 1 : 0;

    for (uint32_t i = 0u; i < ncoll; i++) {
        dd_coll* c = db_open_coll_disk(db, &colls[i], e);
        if (!c || dd_db_install(db, c) < 0) {
            if (c)
                dd_coll_free(c);
            dd_cat_colls_free(colls, ncoll);
            dd_db_free_impl(db, 0);
            if (e && !e->code)
                dd_fail(e, DD_E_OOM, "out of memory");
            return NULL;
        }
    }
    dd_cat_colls_free(colls, ncoll);
    return db;
}

static void dd_chunk_free(dd_chunk* c)
{
    if (c->owns_data)
        free(c->data);
    free(c);
}

static void dd_db_free_impl(dd_db* db, int sync_catalog)
{
    if (!db)
        return;
    // Snapshot catalog metadata, close collections (flushing L0), then write clean catalog!
    dd_cat_coll_t* snap_arr = NULL;
    uint32_t snap_n = 0u;
    int do_sync = (sync_catalog && db->is_disk && !db->read_only) ? 1 : 0;
    if (do_sync) {
        db->cat.next_coll_id = db->next_coll_id;
        // Deep-copy shallow catalog strings/specs so they outlive dd_coll_free
        if (db->ncoll > 0) {
            snap_arr = (dd_cat_coll_t*)calloc((size_t)db->ncoll, sizeof(*snap_arr));
            if (snap_arr) {
                int ok = 1;
                snap_n = (uint32_t)db->ncoll;
                for (int i = 0; i < db->ncoll && ok; i++) {
                    const dd_coll* c = db->coll[i];
                    snap_arr[i].coll_id = c->coll_id;
                    snap_arr[i].next_ix_id = c->next_ix_id;
                    snap_arr[i].next_vec_id = c->next_vec_id;
                    snap_arr[i].ring_cap = c->ring_cap;
                    snap_arr[i].name_len = (uint32_t)c->name_n;
                    snap_arr[i].name = (char*)malloc(c->name_n + 1u);
                    if (!snap_arr[i].name) {
                        ok = 0;
                        break;
                    }
                    memcpy(snap_arr[i].name, c->name, c->name_n + 1u);
                    if (c->options_n > 0u && c->options) {
                        snap_arr[i].opts_len = (uint32_t)c->options_n;
                        snap_arr[i].opts = (uint8_t*)malloc(c->options_n);
                        if (!snap_arr[i].opts) {
                            ok = 0;
                            break;
                        }
                        memcpy(snap_arr[i].opts, c->options, c->options_n);
                    }
                    snap_arr[i].nix = (uint32_t)c->nix;
                    if (c->nix > 0) {
                        snap_arr[i].ix = (dd_cat_ix_t*)calloc((size_t)c->nix, sizeof(*snap_arr[i].ix));
                        if (!snap_arr[i].ix) {
                            ok = 0;
                            break;
                        }
                        for (int j = 0; j < c->nix; j++) {
                            snap_arr[i].ix[j].ix_id = c->ix[j]->ix_id;
                            snap_arr[i].ix[j].spec_len = (uint32_t)c->ix[j]->spec_n;
                            snap_arr[i].ix[j].spec = (uint8_t*)malloc(c->ix[j]->spec_n);
                            if (!snap_arr[i].ix[j].spec) {
                                ok = 0;
                                break;
                            }
                            memcpy(snap_arr[i].ix[j].spec, c->ix[j]->spec, c->ix[j]->spec_n);
                        }
                    }
                    snap_arr[i].nvec = (uint32_t)c->nvec;
                    if (c->nvec > 0 && ok) {
                        snap_arr[i].vec = (dd_cat_vec_t*)calloc((size_t)c->nvec, sizeof(*snap_arr[i].vec));
                        if (!snap_arr[i].vec) {
                            ok = 0;
                            break;
                        }
                        for (int j = 0; j < c->nvec; j++) {
                            snap_arr[i].vec[j].vec_id = c->vecs[j]->vec_id;
                            snap_arr[i].vec[j].dim = c->vecs[j]->dim;
                            snap_arr[i].vec[j].path_len = (uint32_t)c->vecs[j]->field_path_len;
                            snap_arr[i].vec[j].path = (char*)malloc(c->vecs[j]->field_path_len + 1u);
                            if (!snap_arr[i].vec[j].path) {
                                ok = 0;
                                break;
                            }
                            memcpy(snap_arr[i].vec[j].path, c->vecs[j]->field_path, c->vecs[j]->field_path_len + 1u);
                        }
                    }
                }
                if (!ok) {
                    dd_cat_colls_free(snap_arr, snap_n);
                    snap_arr = NULL;
                    snap_n = 0u;
                    do_sync = 0;
                }
            } else {
                do_sync = 0;
            }
        }
    }
    for (int i = 0; i < db->ncoll; i++)
        dd_coll_free(db->coll[i]);
    free(db->coll);
    db->coll = NULL;
    db->ncoll = 0;
    db->npins = 0;
    dd_db_sweep(db);
    free(db->pins);
    if (do_sync)
        (void)dd_cat_write(&db->cat, snap_arr, snap_n, 1, 0);
    dd_cat_colls_free(snap_arr, snap_n);
    if (db->is_disk)
        dd_cat_close(&db->cat);
    free(db->name);
    free(db);
}

void dd_db_free(dd_db* db)
{
    dd_db_free_impl(db, 1);
}

int dd_db_persist(dd_db* db, int full, dd_err* e)
{
    if (!db)
        return dd_fail(e, DD_E_INTERNAL, "invalid database");
    if (!db->is_disk)
        return 0;
    if (db->read_only)
        return dd_fail(e, DD_E_RDONLY, "persist: database is read-only");
    for (int i = 0; i < db->ncoll; i++) {
        dd_coll* c = db->coll[i];
        int rc = dd_docstore_persist(c->store, full);
        if (rc != DDDS_OK)
            return dd_mds_fail(e, rc, "persist(docs)");
        rc = ddid_store_persist(c->id_st, full);
        if (rc != DDID_OK)
            return dd_mds_fail(e, rc, "persist(id)");
        for (int j = 0; j < c->nix; j++) {
            rc = dd_mix_persist(c->ix[j]->mix, full);
            if (rc != DDMX_OK)
                return dd_mds_fail(e, rc, "persist(index)");
        }
        for (int j = 0; j < c->nvec; j++) {
            rc = dd_vecstore_persist(c->vecs[j], full);
            if (rc != DDVS_OK)
                return dd_mds_fail(e, rc, "persist(vec)");
        }
    }
    int rc = dd_db_sync_catalog(db, 1, full ? 2 : 1);
    if (rc != DDCAT_OK)
        return dd_mds_fail(e, rc, "persist(catalog)");
    return 0;
}

void dd_db_persist_plan_init(dd_db_persist_plan_t* p)
{
    if (!p)
        return;
    memset(p, 0, sizeof(*p));
    p->cat_fd = -1;
    p->cat_dir_fd = -1;
}

void dd_db_persist_plan_free(dd_db_persist_plan_t* p)
{
    if (!p)
        return;
    for (uint32_t i = 0; i < p->nds_plans; i++)
        ddds_persist_plan_free(&p->ds_plans[i]);
    free(p->ds_plans);
    for (uint32_t i = 0; i < p->nid_plans; i++)
        ddid_persist_plan_free(&p->id_plans[i]);
    free(p->id_plans);
    for (uint32_t i = 0; i < p->nmx_plans; i++)
        ddmx_persist_plan_free(&p->mx_plans[i]);
    free(p->mx_plans);
    for (uint32_t i = 0; i < p->nvs_plans; i++)
        ddvs_persist_plan_free(&p->vs_plans[i]);
    free(p->vs_plans);
    for (uint32_t i = 0; i < p->nlarge_fds; i++) {
        if (p->large_fds[i] >= 0)
            close(p->large_fds[i]);
    }
    free(p->large_fds);
    for (uint32_t i = 0; i < p->nlarge_dir_fds; i++) {
        if (p->large_dir_fds[i] >= 0)
            close(p->large_dir_fds[i]);
    }
    free(p->large_dir_fds);
    if (p->cat_fd >= 0)
        close(p->cat_fd);
    if (p->cat_dir_fd >= 0)
        close(p->cat_dir_fd);
    dd_db_persist_plan_init(p);
}

static int db_plan_add_ds(dd_db_persist_plan_t* p, ddds_store_t* st)
{
    if (!st)
        return DDDS_OK;
    if (p->nds_plans == p->cap_ds_plans) {
        uint32_t nc = p->cap_ds_plans ? (p->cap_ds_plans * 2u) : 8u;
        ddds_persist_plan_t* np = (ddds_persist_plan_t*)realloc(p->ds_plans, (size_t)nc * sizeof(*np));
        if (!np)
            return DDDS_ERR_OOM;
        p->ds_plans = np;
        p->cap_ds_plans = nc;
    }
    ddds_persist_plan_t* slot = &p->ds_plans[p->nds_plans];
    ddds_persist_plan_init(slot);
    int rc = ddds_store_persist_prep(st, slot);
    if (rc != DDDS_OK)
        return rc;
    p->nds_plans++;
    return DDDS_OK;
}

static int db_plan_add_id(dd_db_persist_plan_t* p, ddid_store_t* st)
{
    if (!st)
        return DDID_OK;
    if (p->nid_plans == p->cap_id_plans) {
        uint32_t nc = p->cap_id_plans ? (p->cap_id_plans * 2u) : 8u;
        ddid_persist_plan_t* np = (ddid_persist_plan_t*)realloc(p->id_plans, (size_t)nc * sizeof(*np));
        if (!np)
            return DDID_ERR_OOM;
        p->id_plans = np;
        p->cap_id_plans = nc;
    }
    ddid_persist_plan_t* slot = &p->id_plans[p->nid_plans];
    ddid_persist_plan_init(slot);
    int rc = ddid_store_persist_prep(st, slot);
    if (rc != DDID_OK)
        return rc;
    p->nid_plans++;
    return DDID_OK;
}

static int db_plan_add_mx(dd_db_persist_plan_t* p, ddmx_store_t* st)
{
    if (!st)
        return DDMX_OK;
    if (p->nmx_plans == p->cap_mx_plans) {
        uint32_t nc = p->cap_mx_plans ? (p->cap_mx_plans * 2u) : 16u;
        ddmx_persist_plan_t* np = (ddmx_persist_plan_t*)realloc(p->mx_plans, (size_t)nc * sizeof(*np));
        if (!np)
            return DDMX_ERR_OOM;
        p->mx_plans = np;
        p->cap_mx_plans = nc;
    }
    ddmx_persist_plan_t* slot = &p->mx_plans[p->nmx_plans];
    ddmx_persist_plan_init(slot);
    int rc = ddmx_store_persist_prep(st, slot);
    if (rc != DDMX_OK)
        return rc;
    p->nmx_plans++;
    return DDMX_OK;
}

static int db_plan_add_vs(dd_db_persist_plan_t* p, ddvs_store_t* st)
{
    if (!st)
        return DDVS_OK;
    if (p->nvs_plans == p->cap_vs_plans) {
        uint32_t nc = p->cap_vs_plans ? (p->cap_vs_plans * 2u) : 8u;
        ddvs_persist_plan_t* np = (ddvs_persist_plan_t*)realloc(p->vs_plans, (size_t)nc * sizeof(*np));
        if (!np)
            return DDVS_ERR_OOM;
        p->vs_plans = np;
        p->cap_vs_plans = nc;
    }
    ddvs_persist_plan_t* slot = &p->vs_plans[p->nvs_plans];
    ddvs_persist_plan_init(slot);
    int rc = ddvs_store_persist_prep(st, slot);
    if (rc != DDVS_OK)
        return rc;
    p->nvs_plans++;
    return DDVS_OK;
}

int dd_db_persist_prep(dd_db* db, dd_db_persist_plan_t* p, dd_err* e)
{
    if (!db || !p)
        return dd_fail(e, DD_E_INTERNAL, "invalid database");
    dd_db_persist_plan_init(p);
    if (!db->is_disk)
        return 0;
    if (db->read_only)
        return dd_fail(e, DD_E_RDONLY, "persist: database is read-only");
    for (int i = 0; i < db->ncoll; i++) {
        dd_coll* c = db->coll[i];
        int ldir = -1;
        int rc = dd_docstore_dup_dirty_large_fds(c->store, &p->large_fds, &p->nlarge_fds, &p->cap_large_fds, &ldir);
        if (rc != DDDS_OK) {
            if (ldir >= 0)
                close(ldir);
            dd_db_persist_plan_free(p);
            return dd_mds_fail(e, rc, "persist(large)");
        }
        if (ldir >= 0) {
            if (p->nlarge_dir_fds == p->cap_large_dir_fds) {
                uint32_t nc = p->cap_large_dir_fds ? (p->cap_large_dir_fds * 2u) : 4u;
                int* nf = (int*)realloc(p->large_dir_fds, (size_t)nc * sizeof(int));
                if (!nf) {
                    close(ldir);
                    dd_db_persist_plan_free(p);
                    return dd_mds_fail(e, DDDS_ERR_OOM, "persist(large)");
                }
                p->large_dir_fds = nf;
                p->cap_large_dir_fds = nc;
            }
            p->large_dir_fds[p->nlarge_dir_fds++] = ldir;
        }
        if (c->store->async_pins > 0u)
            pthread_rwlock_wrlock(&c->store->rt_rwlock);
        rc = db_plan_add_ds(p, dd_docstore_store(c->store));
        if (c->store->async_pins > 0u)
            pthread_rwlock_unlock(&c->store->rt_rwlock);
        if (rc != DDDS_OK) {
            dd_db_persist_plan_free(p);
            return dd_mds_fail(e, rc, "persist(docs)");
        }
        rc = db_plan_add_id(p, c->id_st);
        if (rc != DDID_OK) {
            dd_db_persist_plan_free(p);
            return dd_mds_fail(e, rc, "persist(id)");
        }
        for (int j = 0; j < c->nix; j++) {
            int frc = DDMX_OK;
            ddmx_store_t* mst = dd_mix_store_flushed(c->ix[j]->mix, &frc);
            if (frc != DDMX_OK) {
                dd_db_persist_plan_free(p);
                return dd_mds_fail(e, frc, "persist(index)");
            }
            rc = db_plan_add_mx(p, mst);
            if (rc != DDMX_OK) {
                dd_db_persist_plan_free(p);
                return dd_mds_fail(e, rc, "persist(index)");
            }
        }
        for (int j = 0; j < c->nvec; j++) {
            pthread_rwlock_wrlock(&c->vecs[j]->rwlock);
            rc = db_plan_add_vs(p, dd_vecstore_store(c->vecs[j]));
            pthread_rwlock_unlock(&c->vecs[j]->rwlock);
            if (rc != DDVS_OK) {
                dd_db_persist_plan_free(p);
                return dd_mds_fail(e, rc, "persist(vec)");
            }
        }
    }
    return 0;
}

int dd_db_persist_sync_data(dd_db_persist_plan_t* p, int full, dd_err* e)
{
    if (!p)
        return 0;
    int rc = DDCAT_OK;
    for (uint32_t i = 0; i < p->nlarge_fds; i++) {
        int fd = p->large_fds[i];
        if (fd < 0)
            continue;
        if (rc == DDCAT_OK)
            rc = ddcat_sys_barrier(fd, full);
        close(fd);
        p->large_fds[i] = -1;
    }
    for (uint32_t i = 0; i < p->nlarge_dir_fds; i++) {
        int fd = p->large_dir_fds[i];
        if (fd < 0)
            continue;
        if (rc == DDCAT_OK)
            rc = ddcat_sys_barrier(fd, full);
        close(fd);
        p->large_dir_fds[i] = -1;
    }
    for (uint32_t i = 0; i < p->nds_plans; i++) {
        int src = ddds_store_persist_sync_data(&p->ds_plans[i], full);
        if (rc == DDCAT_OK && src != DDDS_OK)
            rc = src;
    }
    for (uint32_t i = 0; i < p->nid_plans; i++) {
        int src = ddid_store_persist_sync_data(&p->id_plans[i], full);
        if (rc == DDCAT_OK && src != DDID_OK)
            rc = src;
    }
    for (uint32_t i = 0; i < p->nmx_plans; i++) {
        int src = ddmx_store_persist_sync_data(&p->mx_plans[i], full);
        if (rc == DDCAT_OK && src != DDMX_OK)
            rc = src;
    }
    for (uint32_t i = 0; i < p->nvs_plans; i++) {
        int src = ddvs_store_persist_sync_data(&p->vs_plans[i], full);
        if (rc == DDCAT_OK && src != DDVS_OK)
            rc = src;
    }
    return rc == DDCAT_OK ? 0 : dd_mds_fail(e, rc, "persist(data)");
}

static dd_docstore_t* db_find_ds(const dd_db* db, const ddds_store_t* st)
{
    if (!db || !st)
        return NULL;
    for (int i = 0; i < db->ncoll; i++) {
        if (dd_docstore_store(db->coll[i]->store) == st)
            return db->coll[i]->store;
    }
    return NULL;
}

static int db_has_id(const dd_db* db, const ddid_store_t* st)
{
    if (!db || !st)
        return 0;
    for (int i = 0; i < db->ncoll; i++) {
        if (db->coll[i]->id_st == st)
            return 1;
    }
    return 0;
}

static int db_has_mx(const dd_db* db, const ddmx_store_t* st)
{
    if (!db || !st)
        return 0;
    for (int i = 0; i < db->ncoll; i++) {
        dd_coll* c = db->coll[i];
        for (int j = 0; j < c->nix; j++) {
            if (c->ix[j]->mix && dd_mix_store_ptr(c->ix[j]->mix) == st)
                return 1;
        }
    }
    return 0;
}

static dd_vecstore_t* db_find_vs(const dd_db* db, const ddvs_store_t* st)
{
    if (!db || !st)
        return NULL;
    for (int i = 0; i < db->ncoll; i++) {
        dd_coll* c = db->coll[i];
        for (int j = 0; j < c->nvec; j++) {
            if (dd_vecstore_store(c->vecs[j]) == st)
                return c->vecs[j];
        }
    }
    return NULL;
}

int dd_db_persist_commit_meta(dd_db* db, dd_db_persist_plan_t* p, int full, dd_err* e)
{
    if (!db || !p || !db->is_disk)
        return 0;
    for (int i = 0; i < db->ncoll; i++)
        dd_docstore_clear_dirty_large(db->coll[i]->store, 1);
    int all_clean = 1;
    for (uint32_t i = 0; i < p->nds_plans; i++) {
        dd_docstore_t* ds = db_find_ds(db, p->ds_plans[i].st);
        if (!ds) {
            p->ds_plans[i].st = NULL;
            all_clean = 0;
            continue;
        }
        int sc = 1;
        if (ds->async_pins > 0u)
            pthread_rwlock_wrlock(&ds->rt_rwlock);
        int rc = ddds_store_persist_commit_meta(&p->ds_plans[i], full, &sc);
        if (ds->async_pins > 0u)
            pthread_rwlock_unlock(&ds->rt_rwlock);
        if (rc != DDDS_OK)
            return dd_mds_fail(e, rc, "persist(meta)");
        if (!sc)
            all_clean = 0;
    }
    for (uint32_t i = 0; i < p->nid_plans; i++) {
        if (!db_has_id(db, p->id_plans[i].st)) {
            p->id_plans[i].st = NULL;
            all_clean = 0;
            continue;
        }
        int sc = 1;
        int rc = ddid_store_persist_commit_meta(&p->id_plans[i], full, &sc);
        if (rc != DDID_OK)
            return dd_mds_fail(e, rc, "persist(meta)");
        if (!sc)
            all_clean = 0;
    }
    for (uint32_t i = 0; i < p->nmx_plans; i++) {
        if (!db_has_mx(db, p->mx_plans[i].st)) {
            p->mx_plans[i].st = NULL;
            all_clean = 0;
            continue;
        }
        int sc = 1;
        int rc = ddmx_store_persist_commit_meta(&p->mx_plans[i], full, &sc);
        if (rc != DDMX_OK)
            return dd_mds_fail(e, rc, "persist(meta)");
        if (!sc)
            all_clean = 0;
    }
    for (uint32_t i = 0; i < p->nvs_plans; i++) {
        dd_vecstore_t* vs = db_find_vs(db, p->vs_plans[i].st);
        if (!vs) {
            p->vs_plans[i].st = NULL;
            all_clean = 0;
            continue;
        }
        int sc = 1;
        pthread_rwlock_wrlock(&vs->rwlock);
        int rc = ddvs_store_persist_commit_meta(&p->vs_plans[i], full, &sc);
        pthread_rwlock_unlock(&vs->rwlock);
        if (rc != DDVS_OK)
            return dd_mds_fail(e, rc, "persist(meta)");
        if (!sc)
            all_clean = 0;
    }
    int rc = dd_db_sync_catalog(db, all_clean, 0);
    if (rc != DDCAT_OK)
        return dd_mds_fail(e, rc, "persist(catalog)");
    db->cat.persist_count++;
    if (db->cat.dir_path) {
        char cpath[PATH_MAX];
        if (snprintf(cpath, sizeof(cpath), "%s/db.mds", db->cat.dir_path) < (int)sizeof(cpath))
            p->cat_fd = open(cpath, O_RDONLY | O_CLOEXEC);
        p->cat_dir_fd = open(db->cat.dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }
    return 0;
}

int dd_db_persist_sync_meta(dd_db_persist_plan_t* p, int full, dd_err* e)
{
    if (!p)
        return 0;
    int rc = DDCAT_OK;
    for (uint32_t i = 0; i < p->nds_plans; i++) {
        int src = ddds_store_persist_sync_meta(&p->ds_plans[i], full);
        if (rc == DDCAT_OK && src != DDDS_OK)
            rc = src;
    }
    for (uint32_t i = 0; i < p->nid_plans; i++) {
        int src = ddid_store_persist_sync_meta(&p->id_plans[i], full);
        if (rc == DDCAT_OK && src != DDID_OK)
            rc = src;
    }
    for (uint32_t i = 0; i < p->nmx_plans; i++) {
        int src = ddmx_store_persist_sync_meta(&p->mx_plans[i], full);
        if (rc == DDCAT_OK && src != DDMX_OK)
            rc = src;
    }
    for (uint32_t i = 0; i < p->nvs_plans; i++) {
        int src = ddvs_store_persist_sync_meta(&p->vs_plans[i], full);
        if (rc == DDCAT_OK && src != DDVS_OK)
            rc = src;
    }
    if (p->cat_fd >= 0) {
        if (rc == DDCAT_OK)
            rc = ddcat_sys_barrier(p->cat_fd, full);
        close(p->cat_fd);
        p->cat_fd = -1;
    }
    if (p->cat_dir_fd >= 0) {
        if (rc == DDCAT_OK)
            rc = ddcat_sys_barrier(p->cat_dir_fd, full);
        close(p->cat_dir_fd);
        p->cat_dir_fd = -1;
    }
    return rc == DDCAT_OK ? 0 : dd_mds_fail(e, rc, "persist(sync)");
}

void dd_db_persist_finish_meta(dd_db* db, dd_db_persist_plan_t* p, int sync_rc)
{
    if (!db || !p)
        return;
    int mrc = (sync_rc == 0) ? DDCAT_OK : DDCAT_ERR_IO;
    for (uint32_t i = 0; i < p->nds_plans; i++) {
        dd_docstore_t* ds = db_find_ds(db, p->ds_plans[i].st);
        if (!ds) {
            p->ds_plans[i].st = NULL;
            continue;
        }
        if (ds->async_pins > 0u)
            pthread_rwlock_wrlock(&ds->rt_rwlock);
        ddds_store_persist_finish_meta(&p->ds_plans[i], mrc);
        if (ds->async_pins > 0u)
            pthread_rwlock_unlock(&ds->rt_rwlock);
    }
    for (uint32_t i = 0; i < p->nid_plans; i++) {
        if (!db_has_id(db, p->id_plans[i].st)) {
            p->id_plans[i].st = NULL;
            continue;
        }
        ddid_store_persist_finish_meta(&p->id_plans[i], mrc);
    }
    for (uint32_t i = 0; i < p->nmx_plans; i++) {
        if (!db_has_mx(db, p->mx_plans[i].st)) {
            p->mx_plans[i].st = NULL;
            continue;
        }
        ddmx_store_persist_finish_meta(&p->mx_plans[i], mrc);
    }
    for (uint32_t i = 0; i < p->nvs_plans; i++) {
        dd_vecstore_t* vs = db_find_vs(db, p->vs_plans[i].st);
        if (!vs) {
            p->vs_plans[i].st = NULL;
            continue;
        }
        pthread_rwlock_wrlock(&vs->rwlock);
        ddvs_store_persist_finish_meta(&p->vs_plans[i], mrc);
        pthread_rwlock_unlock(&vs->rwlock);
    }
}

int dd_db_compact(dd_db* db, dd_err* e)
{
    if (!db)
        return dd_fail(e, DD_E_INTERNAL, "invalid database");
    if (db->read_only)
        return dd_fail(e, DD_E_RDONLY, "compact: database is read-only");
    for (int i = 0; i < db->ncoll; i++) {
        if (dd_coll_compact(db->coll[i], e) < 0)
            return -1;
    }
    return 0;
}

int dd_db_verify(dd_db* db, dd_err* e)
{
    if (!db)
        return dd_fail(e, DD_E_INTERNAL, "invalid database");
    if (db->is_disk) {
        int rc = dd_cat_verify(&db->cat);
        if (rc != DDCAT_OK)
            return dd_mds_fail(e, rc, "verify(catalog)");
    }
    for (int i = 0; i < db->ncoll; i++) {
        if (dd_coll_verify(db->coll[i], e) < 0)
            return -1;
    }
    return 0;
}

void dd_db_evict_cold(dd_db* db)
{
    if (!db)
        return;
    for (int i = 0; i < db->ncoll; i++) {
        dd_coll* c = db->coll[i];
        dd_docstore_evict_cold(c->store);
        ddid_store_evict_cold(c->id_st);
        for (int j = 0; j < c->nix; j++)
            dd_mix_evict_cold(c->ix[j]->mix);
        for (int j = 0; j < c->nvec; j++)
            dd_vecstore_evict_cold(c->vecs[j]);
    }
}

void dd_db_mmap_stats(dd_db* db, dd_mmap_stats_t* out)
{
    memset(out, 0, sizeof(*out));
    if (!db)
        return;
    out->partition_size = db->store_opts.partition_size;
    out->meta_partition_size = db->store_opts.meta_partition_size ? db->store_opts.meta_partition_size
                                                                   : DDCAT_DEFAULT_META_PART_SIZE;
    out->max_resident_bytes = db->store_opts.max_resident_bytes;
    out->is_disk = db->is_disk;
    out->read_only = db->read_only;
    out->persist_count = db->cat.persist_count;
    for (int i = 0; i < db->ncoll; i++) {
        dd_mmap_stats_t cs;
        dd_coll_mmap_stats(db->coll[i], &cs);
        out->disk_bytes += cs.disk_bytes;
        out->mapped_bytes += cs.mapped_bytes;
        out->resident_bytes += cs.resident_bytes;
        out->dirty_pages += cs.dirty_pages;
        out->partition_count += cs.partition_count;
        out->slab_count += cs.slab_count;
    }
    if (db->is_disk)
        out->disk_bytes += DDCAT_PAGE_SIZE;
}

dd_coll* dd_db_find(dd_db* db, const char* name, size_t n)
{
    for (int i = 0; i < db->ncoll; i++)
        if (db->coll[i]->name_n == n && memcmp(db->coll[i]->name, name, n) == 0)
            return db->coll[i];
    return NULL;
}

int dd_db_install(dd_db* db, dd_coll* c)
{
    if (db->ncoll == db->capcoll) {
        int nc = db->capcoll ? db->capcoll * 2 : 8;
        dd_coll** np = (dd_coll**)realloc(db->coll, (size_t)nc * sizeof(*np));
        if (!np)
            return -1;
        db->coll = np;
        db->capcoll = nc;
    }
    c->db = db;
    db->coll[db->ncoll++] = c;
    return 0;
}

dd_coll* dd_db_create(dd_db* db, const char* name, size_t n, dd_err* e)
{
    if (db->read_only) {
        dd_fail(e, DD_E_RDONLY, "createCollection: database is read-only");
        return NULL;
    }
    if (db->ncoll >= (int)DD_CAT_MAX_COLLS) {
        dd_fail(e, DD_E_BADVALUE, "collection limit exceeded (%u)", DD_CAT_MAX_COLLS);
        return NULL;
    }
    if (dd_coll_name_ok(name, n, e) < 0)
        return NULL;
    dd_coll* c = dd_coll_new(db, name, n);
    if (!c || dd_db_install(db, c) < 0) {
        if (c) {
            dd_coll_mark_unlink(c);
            dd_coll_free(c);
        }
        dd_fail(e, DD_E_OOM, "out of memory");
        return NULL;
    }
    if (db->is_disk)
        (void)dd_db_sync_catalog(db, 0, 0);
    return c;
}

int dd_db_drop(dd_db* db, const char* name, size_t n)
{
    if (db->read_only)
        return 0;
    for (int i = 0; i < db->ncoll; i++) {
        if (db->coll[i]->name_n == n && memcmp(db->coll[i]->name, name, n) == 0) {
            dd_coll* c = db->coll[i];
            if (db->on_drop)
                db->on_drop(db, c, db->owner);
            dd_coll_mark_unlink(c);
            dd_coll_free(c);
            memmove(db->coll + i, db->coll + i + 1, (size_t)(db->ncoll - i - 1) * sizeof(*db->coll));
            db->ncoll--;
            if (db->is_disk)
                (void)dd_db_sync_catalog(db, 0, 0);
            return 1;
        }
    }
    return 0;
}

uint64_t dd_db_pin(dd_db* db)
{
    if (db->npins == db->cappins) {
        int nc = db->cappins ? db->cappins * 2 : 8;
        uint64_t* np = (uint64_t*)realloc(db->pins, (size_t)nc * sizeof(*np));
        if (!np)
            return 0;
        db->pins = np;
        db->cappins = nc;
    }
    uint64_t ep = ++db->epoch;
    db->pins[db->npins++] = ep;
    return ep;
}

void dd_db_unpin(dd_db* db, uint64_t epoch)
{
    for (int i = 0; i < db->npins; i++) {
        if (db->pins[i] == epoch) {
            db->pins[i] = db->pins[--db->npins];
            break;
        }
    }
    dd_db_sweep(db);
}

void dd_db_retire(dd_db* db, dd_chunk* c)
{
    if (!db || db->npins == 0) {
        dd_chunk_free(c);
        return;
    }
    c->retired_epoch = db->epoch;
    c->next = db->retired;
    c->prev = NULL;
    db->retired = c;
    db->retired_bytes += c->cap;
}

void dd_db_sweep(dd_db* db)
{
    uint64_t min = UINT64_MAX;
    dd_chunk **pp = &db->retired, *c;
    for (int i = 0; i < db->npins; i++)
        if (db->pins[i] < min)
            min = db->pins[i];
    while ((c = *pp)) {
        if (db->npins == 0 || c->retired_epoch < min) {
            *pp = c->next;
            db->retired_bytes -= c->cap;
            dd_chunk_free(c);
        } else {
            pp = &c->next;
        }
    }
}
