#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../mmapds/mds-sys.h"
#include "dd.h"

int dd_coll_name_ok(const char* s, size_t n, dd_err* e)
{
    if (n == 0)
        return dd_fail(e, DD_E_INVALIDOPTIONS, "Invalid collection name: the name is empty");
    if (n > 200)
        return dd_fail(e, DD_E_INVALIDOPTIONS, "Invalid collection name: longer than 200 bytes");
    if (memchr(s, 0, n) || memchr(s, '$', n))
        return dd_fail(e, DD_E_INVALIDOPTIONS, "Invalid collection name: '$' and NUL are not allowed");
    if (n >= 7 && memcmp(s, "system.", 7) == 0)
        return dd_fail(e, DD_E_INVALIDOPTIONS, "Invalid collection name: the system. prefix is reserved");
    return 0;
}

static inline int coll_read_vec_num(const uint8_t** pp, const uint8_t* end, double* out)
{
    const uint8_t* p = *pp;
    uint8_t tp = *p++;
    double x;
    while (p < end && *p++) { }
    if (p == end)
        return 0;
    if (tp == DYN_BSON_DOUBLE && (size_t)(end - p) >= 8u) {
        x = dyn_bson_rdf64(p);
        p += 8u;
    } else if (tp == DYN_BSON_INT32 && (size_t)(end - p) >= 4u) {
        x = (double)(int32_t)dyn_bson_rd32(p);
        p += 4u;
    } else if (tp == DYN_BSON_INT64 && (size_t)(end - p) >= 8u) {
        x = (double)(int64_t)dyn_bson_rd64(p);
        p += 8u;
    } else {
        dyn_bson_val ev = { tp, p, (uint32_t)(end - p) };
        uint32_t vsz = 0u;
        if (!dyn_bson_is_number(tp) || dyn_bson_value_size(tp, p, (size_t)(end - p), &vsz) < 0)
            return 0;
        x = dyn_bson_num_f64(ev);
        p += vsz;
    }
    if (!isfinite(x))
        return 0;
    *pp = p;
    *out = x;
    return 1;
}

static int coll_extract_vec(const uint8_t* doc, const dd_path* path, uint32_t dim, double* dst, double* out_inv_norm)
{
    dyn_bson_val dv;
    if (!dd_path_get_exact(doc, path, &dv) || dv.type != DYN_BSON_ARRAY || dv.vlen < 5u)
        return 0;
    const uint8_t* p = dv.val + 4;
    const uint8_t* end = dv.val + dv.vlen - 1u;
    double vmax = 0.0, vnorm = 0.0;
    uint32_t j = 0u;
    while (p < end) {
        double x;
        if (j >= dim || !coll_read_vec_num(&p, end, &x))
            return 0;
        double ax = fabs(x);
        if (ax > vmax)
            vmax = ax;
        dst[j++] = x;
        vnorm += x * x;
    }
    if (j != dim)
        return 0;
    if (vmax == 0.0) {
        *out_inv_norm = 0.0;
    } else if (vmax > 1e150 || vmax < 1e-150) {
        *out_inv_norm = -1.0;
    } else {
        double inv = 1.0 / sqrt(vnorm);
        *out_inv_norm = isfinite(inv) ? inv : -1.0;
    }
    return 1;
}

static int coll_field_eq(const uint8_t* a, const uint8_t* b, const dd_path* p)
{
    dyn_bson_val va, vb;
    int fa = dd_path_get_exact(a, p, &va);
    int fb = dd_path_get_exact(b, p, &vb);
    if (fa != fb)
        return 0;
    if (!fa)
        return 1;
    if (va.type != vb.type || va.vlen != vb.vlen)
        return 0;
    return va.vlen == 0u || memcmp(va.val, vb.val, va.vlen) == 0;
}

static void coll_vec_drop_at(dd_coll* c, int idx)
{
    dd_vecstore_mark_unlink(c->vecs[idx]);
    dd_vecstore_release(c->vecs[idx]);
    dd_path_free(&c->vec_paths[idx]);
    int rem = c->nvec - idx - 1;
    if (rem > 0) {
        memmove(c->vecs + idx, c->vecs + idx + 1, (size_t)rem * sizeof(*c->vecs));
        memmove(c->vec_paths + idx, c->vec_paths + idx + 1, (size_t)rem * sizeof(*c->vec_paths));
    }
    c->nvec--;
    if (c->db && c->db->is_disk)
        (void)dd_db_sync_catalog(c->db, 0, 0);
}

static void coll_vecs_on_insert(dd_coll* c, uint32_t docno, const uint8_t* doc)
{
    double stk[64];
    for (int i = 0; i < c->nvec;) {
        dd_vecstore_t* vs = c->vecs[i];
        double* buf = vs->dim <= 64u ? stk : (double*)malloc((size_t)vs->dim * sizeof(double));
        if (!buf) {
            coll_vec_drop_at(c, i);
            continue;
        }
        double inv_norm = 0.0;
        int rc = MDS_OK;
        if (coll_extract_vec(doc, &c->vec_paths[i], vs->dim, buf, &inv_norm))
            rc = dd_vecstore_upsert(vs, docno, buf, inv_norm);
        if (buf != stk)
            free(buf);
        if (rc != MDS_OK) {
            coll_vec_drop_at(c, i);
            continue;
        }
        dd_vecstore_set_version(vs, c->version);
        i++;
    }
}

static void coll_vecs_on_replace(dd_coll* c, uint32_t docno, const uint8_t* old_doc, const uint8_t* new_doc)
{
    double stk[64];
    for (int i = 0; i < c->nvec;) {
        dd_vecstore_t* vs = c->vecs[i];
        int rc = MDS_OK;
        if (!coll_field_eq(old_doc, new_doc, &c->vec_paths[i])) {
            double* buf = vs->dim <= 64u ? stk : (double*)malloc((size_t)vs->dim * sizeof(double));
            if (!buf) {
                coll_vec_drop_at(c, i);
                continue;
            }
            double inv_norm = 0.0;
            if (coll_extract_vec(new_doc, &c->vec_paths[i], vs->dim, buf, &inv_norm))
                rc = dd_vecstore_upsert(vs, docno, buf, inv_norm);
            else
                rc = dd_vecstore_remove(vs, docno);
            if (buf != stk)
                free(buf);
        }
        if (rc != MDS_OK) {
            coll_vec_drop_at(c, i);
            continue;
        }
        dd_vecstore_set_version(vs, c->version);
        i++;
    }
}

static void coll_vecs_on_remove(dd_coll* c, uint32_t docno)
{
    for (int i = 0; i < c->nvec;) {
        if (dd_vecstore_remove(c->vecs[i], docno) != MDS_OK) {
            coll_vec_drop_at(c, i);
            continue;
        }
        dd_vecstore_set_version(c->vecs[i], c->version);
        i++;
    }
}

typedef struct {
    dd_vecstore_t* vs;
    const dd_path* path;
    double* buf;
    int err;
} vec_fill_ctx_t;

static int coll_vec_fill_cb(void* ud, uint32_t docno, const uint8_t* bson, uint32_t bson_len,
    const uint8_t* fidx, uint16_t bson_off)
{
    vec_fill_ctx_t* fc = (vec_fill_ctx_t*)ud;
    (void)bson_len;
    (void)fidx;
    (void)bson_off;
    double inv_norm = 0.0;
    if (coll_extract_vec(bson, fc->path, fc->vs->dim, fc->buf, &inv_norm)) {
        int rc = dd_vecstore_upsert(fc->vs, docno, fc->buf, inv_norm);
        if (rc != MDS_OK) {
            fc->err = rc;
            return 1;
        }
    }
    return 0;
}

dd_vecstore_t* dd_coll_find_vecstore(dd_coll* c, const char* path, size_t path_len, uint32_t dim)
{
    if (!c)
        return NULL;
    for (int i = 0; i < c->nvec; i++) {
        dd_vecstore_t* vs = c->vecs[i];
        if (vs->dim == dim && vs->field_path_len == path_len && memcmp(vs->field_path, path, path_len) == 0)
            return vs;
    }
    return NULL;
}

dd_vecstore_t* dd_coll_get_or_create_vecstore(dd_coll* c, const char* path, size_t path_len, uint32_t dim, dd_err* e)
{
    dd_vecstore_t* ex = dd_coll_find_vecstore(c, path, path_len, dim);
    if (ex)
        return ex;
    if (!c || (c->db && c->db->read_only) || path_len >= DD_VS_PATH_MAX - 1u || c->nvec >= (int)DD_CAT_MAX_VECS)
        return NULL;

    dd_path parsed;
    if (dd_path_parse(&parsed, path, path_len, e) < 0)
        return NULL;

    uint32_t vid = c->next_vec_id++;
    char vdir[PATH_MAX];
    const char* vpath = NULL;
    if (c->dir_path) {
        if (snprintf(vdir, sizeof(vdir), "%s/vec_%u", c->dir_path, vid) >= (int)sizeof(vdir)) {
            dd_path_free(&parsed);
            return NULL;
        }
        vpath = vdir;
    }
    const mds_opts_t* opts = c->db ? &c->db->store_opts : NULL;
    mds_budget_t* budget = c->db ? c->db->budget : NULL;
    dd_vecstore_t* vs = NULL;
    int rc = dd_vecstore_create(&vs, vpath, vid, path, path_len, dim, opts, budget);
    if (rc != MDS_OK) {
        dd_path_free(&parsed);
        return NULL;
    }

    double* buf = (double*)malloc((size_t)dim * sizeof(double));
    if (!buf) {
        dd_vecstore_mark_unlink(vs);
        dd_vecstore_release(vs);
        dd_path_free(&parsed);
        return NULL;
    }
    vec_fill_ctx_t fc = { vs, &parsed, buf, MDS_OK };
    int evict = (c->db && c->db->is_disk && c->db->store_opts.max_resident_bytes > 0u) ? 1 : 0;
    int scan_rc = dd_docstore_scan(c->store, evict, coll_vec_fill_cb, &fc);
    free(buf);
    if (scan_rc < 0 || fc.err != MDS_OK) {
        dd_vecstore_mark_unlink(vs);
        dd_vecstore_release(vs);
        dd_path_free(&parsed);
        return NULL;
    }
    dd_vecstore_set_version(vs, c->version);

    if (c->nvec == c->capvec) {
        int nc = c->capvec ? c->capvec * 2 : 4;
        dd_vecstore_t** nv = (dd_vecstore_t**)realloc(c->vecs, (size_t)nc * sizeof(*nv));
        dd_path* np = (dd_path*)realloc(c->vec_paths, (size_t)nc * sizeof(*np));
        if (!nv || !np) {
            if (nv)
                c->vecs = nv;
            if (np)
                c->vec_paths = np;
            dd_vecstore_mark_unlink(vs);
            dd_vecstore_release(vs);
            dd_path_free(&parsed);
            return NULL;
        }
        c->vecs = nv;
        c->vec_paths = np;
        c->capvec = nc;
    }
    c->vec_paths[c->nvec] = parsed;
    c->vecs[c->nvec++] = vs;
    if (c->db && c->db->is_disk)
        (void)dd_db_sync_catalog(c->db, 0, 0);
    return vs;
}

dd_coll* dd_coll_new(dd_db* db, const char* name, size_t n)
{
    dd_coll* c = (dd_coll*)calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->name = (char*)malloc(n + 1u);
    if (!c->name) {
        free(c);
        return NULL;
    }
    memcpy(c->name, name, n);
    c->name[n] = '\0';
    c->name_n = n;
    c->db = db;
    c->ring_cap = db ? (uint32_t)db->ring_default : 4096u;
    c->coll_id = db ? db->next_coll_id++ : 1u;
    c->next_ix_id = 1u;
    c->next_vec_id = 1u;

    const char* ddir = NULL;
    const char* idir = NULL;
    char dpath[PATH_MAX], ipath[PATH_MAX], cdir[PATH_MAX];
    if (db && db->is_disk && db->cat.dir_path) {
        if (snprintf(cdir, sizeof(cdir), "%s/c_%u", db->cat.dir_path, c->coll_id) >= (int)sizeof(cdir)
            || snprintf(dpath, sizeof(dpath), "%s/docs", cdir) >= (int)sizeof(dpath)
            || snprintf(ipath, sizeof(ipath), "%s/id", cdir) >= (int)sizeof(ipath)) {
            free(c->name);
            free(c);
            return NULL;
        }
        if (mds_sys_mkdir_p(cdir) != MDS_OK) {
            free(c->name);
            free(c);
            return NULL;
        }
        c->dir_path = strdup(cdir);
        if (!c->dir_path) {
            free(c->name);
            free(c);
            return NULL;
        }
        ddir = dpath;
        idir = ipath;
    }

    mds_opts_t opts = { 0 };
    if (db)
        opts = db->store_opts;
    else {
        opts.partition_size = MDS_DEFAULT_PART_SIZE;
        opts.max_resident_bytes = MDS_DEFAULT_MAX_RESIDENT;
    }
    mds_budget_t* budget = db ? db->budget : NULL;

    int rc = dd_docstore_create(&c->store, ddir, &opts, budget);
    if (rc != MDS_OK) {
        if (c->dir_path)
            (void)dd_rmdir_rf(c->dir_path);
        free(c->dir_path);
        free(c->name);
        free(c);
        return NULL;
    }
    mds_opts_t id_opts = opts;
    id_opts.path = idir;
    rc = mds_store_create(MDS_KIND_DOC_ID, &id_opts, &c->id_st);
    if (rc == MDS_OK && budget)
        rc = mds_store_attach_budget(c->id_st, budget);
    if (rc == MDS_OK)
        rc = mds_ehash_init(c->id_st);
    if (rc != MDS_OK) {
        if (c->id_st)
            mds_store_close(c->id_st);
        dd_docstore_mark_unlink(c->store);
        dd_docstore_release(c->store);
        if (c->dir_path)
            (void)dd_rmdir_rf(c->dir_path);
        free(c->dir_path);
        free(c->name);
        free(c);
        return NULL;
    }
    return c;
}

void dd_coll_mark_unlink(dd_coll* c)
{
    if (!c)
        return;
    if (c->store) {
        dd_docstore_mark_unlink(c->store);
        if (c->dir_path)
            dd_docstore_set_parent_dir(c->store, c->dir_path);
    }
    for (int i = 0; i < c->nix; i++) {
        dd_mix_mark_unlink(c->ix[i]->mix);
        if (c->dir_path)
            dd_mix_set_parent_dir(c->ix[i]->mix, c->dir_path);
    }
    for (int i = 0; i < c->nvec; i++) {
        dd_vecstore_mark_unlink(c->vecs[i]);
        if (c->dir_path)
            dd_vecstore_set_parent_dir(c->vecs[i], c->dir_path);
    }
}

void dd_coll_clear(dd_coll* c)
{
    for (int i = 0; i < c->nix; i++)
        dd_index_free(c->ix[i]);
    free(c->ix);
    c->ix = NULL;
    c->nix = c->capix = 0;
    for (int i = 0; i < c->nvec; i++) {
        dd_vecstore_release(c->vecs[i]);
        dd_path_free(&c->vec_paths[i]);
    }
    free(c->vecs);
    free(c->vec_paths);
    c->vecs = NULL;
    c->vec_paths = NULL;
    c->nvec = c->capvec = 0;
    if (c->store)
        (void)dd_docstore_clear(c->store);
    if (c->id_st)
        (void)mds_ehash_clear(c->id_st);
    c->count = 0u;
    dyn_ks_free(&c->idkb);
    if (c->search_cache && c->search_cache_free) {
        c->search_cache_free(c->search_cache);
        c->search_cache = NULL;
        c->search_cache_on_update = NULL;
    }
    if (c->col_cache) {
        dd_colcache_free(c->col_cache);
        c->col_cache = NULL;
    }
}

int dd_coll_reserve(dd_coll* c, uint32_t n)
{
    (void)c;
    (void)n;
    return 0;
}

uint32_t dd_coll_nslots(const dd_coll* c)
{
    return (c && c->store) ? dd_docstore_nslots(c->store) : 0u;
}

void dd_coll_free(dd_coll* c)
{
    if (!c)
        return;
    int unlink_dir = (c->store && c->store->unlink_on_close) ? 1 : 0;
    char* idir_copy = NULL;
    char* dir_copy = NULL;
    if (unlink_dir && c->dir_path) {
        dir_copy = strdup(c->dir_path);
        char ibuf[PATH_MAX];
        if (snprintf(ibuf, sizeof(ibuf), "%s/id", c->dir_path) < (int)sizeof(ibuf))
            idir_copy = strdup(ibuf);
    }
    for (int i = 0; i < c->nix; i++)
        dd_index_free(c->ix[i]);
    free(c->ix);
    for (int i = 0; i < c->nvec; i++) {
        dd_vecstore_release(c->vecs[i]);
        dd_path_free(&c->vec_paths[i]);
    }
    free(c->vecs);
    free(c->vec_paths);
    if (c->search_cache && c->search_cache_free)
        c->search_cache_free(c->search_cache);
    if (c->col_cache)
        dd_colcache_free(c->col_cache);
    if (c->id_st)
        mds_store_close(c->id_st);
    if (idir_copy) {
        (void)dd_rmdir_rf(idir_copy);
        free(idir_copy);
    }
    if (c->store)
        dd_docstore_release(c->store);
    dyn_ks_free(&c->idkb);
    dd_ring_free(&c->ring);
    free(c->options);
    free(c->dir_path);
    free(c->name);
    free(c);
    // Only remove empty c_<id> directory (never delete files held by retained async stores!)
    if (dir_copy) {
        (void)rmdir(dir_copy);
        free(dir_copy);
    }
}

int dd_coll_compact(dd_coll* c, dd_err* e)
{
    if (!c)
        return dd_fail(e, DD_E_INTERNAL, "invalid collection");
    if (c->db && c->db->read_only)
        return dd_fail(e, DD_E_RDONLY, "compact: database is read-only");
    int rc = dd_docstore_compact(c->store);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "compact(docs)");
    rc = mds_store_compact(c->id_st);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "compact(id)");
    for (int i = 0; i < c->nix; i++) {
        rc = dd_mix_compact(c->ix[i]->mix);
        if (rc != MDS_OK)
            return dd_mds_fail(e, rc, "compact(index)");
    }
    for (int i = 0; i < c->nvec; i++) {
        rc = dd_vecstore_compact(c->vecs[i]);
        if (rc != MDS_OK)
            return dd_mds_fail(e, rc, "compact(vec)");
    }
    return 0;
}

int dd_coll_verify(dd_coll* c, dd_err* e)
{
    if (!c)
        return dd_fail(e, DD_E_INTERNAL, "invalid collection");
    int rc = dd_docstore_verify(c->store);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "verify(docs)");
    rc = mds_store_verify(c->id_st);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "verify(id)");
    rc = mds_ehash_verify(c->id_st);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "verify(id structure)");
    for (int i = 0; i < c->nix; i++) {
        rc = dd_mix_verify(c->ix[i]->mix);
        if (rc != MDS_OK)
            return dd_mds_fail(e, rc, "verify(index)");
    }
    for (int i = 0; i < c->nvec; i++) {
        rc = dd_vecstore_verify(c->vecs[i]);
        if (rc != MDS_OK)
            return dd_mds_fail(e, rc, "verify(vec)");
    }
    return 0;
}

static void add_mds_stats(dd_mmap_stats_t* dst, const mds_stats_t* s)
{
    dst->disk_bytes += s->disk_bytes;
    dst->mapped_bytes += s->mapped_bytes;
    dst->resident_bytes += s->resident_bytes;
    dst->dirty_pages += s->dirty_parts;
    dst->partition_count += (uint32_t)s->live_parts;
    dst->slab_count += (uint32_t)s->slab_count;
}

void dd_coll_mmap_stats(dd_coll* c, dd_mmap_stats_t* out)
{
    memset(out, 0, sizeof(*out));
    if (!c)
        return;
    mds_stats_t s;
    if (c->store) {
        dd_docstore_stats(c->store, &s);
        add_mds_stats(out, &s);
        out->partition_size = (uint32_t)s.partition_size;
        out->is_disk = s.is_disk;
        out->read_only = s.read_only;
        out->persist_count = s.persist_count;
    }
    if (c->db)
        out->max_resident_bytes = c->db->store_opts.max_resident_bytes;
    if (c->id_st) {
        mds_store_stats(c->id_st, &s);
        add_mds_stats(out, &s);
    }
    for (int i = 0; i < c->nix; i++) {
        dd_mix_stats(c->ix[i]->mix, &s);
        add_mds_stats(out, &s);
    }
    for (int i = 0; i < c->nvec; i++) {
        dd_vecstore_stats(c->vecs[i], &s);
        add_mds_stats(out, &s);
    }
}

int dd_coll_check_doc(const uint8_t* doc, size_t n, int for_storage, dd_err* e)
{
    dyn_bson_iter it;
    int rc;
    if (n > DD_MAX_DOC)
        return dd_fail(e, DD_E_TOOLARGE, "object to insert too large: %zu bytes (the limit is %u)", n, DD_MAX_DOC);
    if (dyn_bson_iter_init(&it, doc, n) < 0)
        return dd_fail(e, DD_E_BADVALUE, "malformed document");
    while ((rc = dyn_bson_iter_next(&it)) > 0) {
        if (for_storage && it.klen > 0 && it.key[0] == '$')
            return dd_fail(e, DD_E_BADVALUE, "Document can't have $ prefixed field names: %.*s", (int)it.klen, it.key);
        if (it.klen == 3 && memcmp(it.key, "_id", 3) == 0) {
            if (it.type == DYN_BSON_ARRAY)
                return dd_fail(e, DD_E_BADVALUE, "can't use an array for _id");
            if (it.type == DYN_BSON_REGEX)
                return dd_fail(e, DD_E_BADVALUE, "can't use a regex for _id");
            if (it.type == DYN_BSON_UNDEFINED)
                return dd_fail(e, DD_E_BADVALUE, "can't use undefined for _id");
        }
    }
    if (rc < 0)
        return dd_fail(e, DD_E_BADVALUE, "malformed document: %s", dyn_bson_strerror(rc));
    return 0;
}

int dd_coll_id_key(const uint8_t* doc, dyn_ks_buf* kb, dd_err* e)
{
    dyn_bson_val id;
    if (!dyn_bson_find(doc, "_id", 3, &id))
        return dd_fail(e, DD_E_BADVALUE, "document has no _id");
    kb->n = 0;
    kb->oom = 0;
    dyn_ks_value(kb, id, 0);
    if (kb->oom)
        return dd_fail(e, DD_E_OOM, "out of memory");
    return 0;
}

int dd_coll_find_id(const dd_coll* c, dyn_bson_val id, uint32_t* docno)
{
    dyn_ks_buf kb;
    dyn_ks_init(&kb);
    dyn_ks_value(&kb, id, 0);
    if (kb.oom) {
        dyn_ks_free(&kb);
        return -1;
    }
    dval_t dv;
    int found = 0;
    int rc = mds_ehash_get_raw(c->id_st, (uint8_t)MDS_VAL_STR_REF, kb.p, kb.n, &dv, &found);
    dyn_ks_free(&kb);
    if (rc != MDS_OK)
        return -1;
    if (found && docno)
        *docno = (uint32_t)dval_as_i64(dv);
    return found ? 1 : 0;
}

static int coll_dup_id(dd_coll* c, const uint8_t* doc, dd_err* e)
{
    dyn_bson_val id;
    char r[200];
    dyn_bson_find(doc, "_id", 3, &id);
    return dd_fail(e, DD_E_DUPKEY, "E11000 duplicate key error collection: %s.%s index: _id_ dup key: { _id: %s }",
        c->db ? c->db->name : "test", c->name, dd_repr(id, r, sizeof r));
}

static void coll_maybe_init_colcache(dd_coll* c)
{
    if (c->col_cache) {
        dd_colcache_invalidate_all(c->col_cache);
    } else if (dd_docstore_nslots(c->store) >= DD_COL_MIN_DOCS) {
        uint64_t cap = (c->db && c->db->store_opts.max_resident_bytes)
            ? (c->db->store_opts.max_resident_bytes / 4u)
            : (64ull * 1024ull * 1024ull);
        c->col_cache = dd_colcache_new(cap);
    }
}

int dd_coll_load_insert(dd_coll* c, const uint8_t* doc, size_t n, const uint8_t* key, size_t kn, uint64_t h, dd_err* e)
{
    (void)h;
    if (c->db && c->db->read_only)
        return dd_fail(e, DD_E_RDONLY, "database is read-only");
    dval_t dv;
    int found = 0;
    int rc = mds_ehash_get_raw(c->id_st, (uint8_t)MDS_VAL_STR_REF, key, kn, &dv, &found);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "load_insert");
    if (found)
        return coll_dup_id(c, doc, e);
    uint32_t d = 0u;
    rc = dd_docstore_alloc_slot(c->store, &d);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "load_insert");
    rc = dd_docstore_put_at(c->store, d, doc, (uint32_t)n);
    if (rc != MDS_OK) {
        (void)dd_docstore_unslot(c->store, d);
        return dd_mds_fail(e, rc, "load_insert");
    }
    rc = mds_ehash_set_raw(c->id_st, (uint8_t)MDS_VAL_STR_REF, key, kn, dval_i64((int64_t)d), NULL);
    if (rc != MDS_OK) {
        (void)dd_docstore_remove(c->store, d);
        return dd_mds_fail(e, rc, "load_insert");
    }
    c->count = dd_docstore_count(c->store);
    c->version++;
    dd_docstore_set_version(c->store, c->version);
    coll_maybe_init_colcache(c);
    if (c->db && c->db->is_disk)
        (void)dd_cat_mark_dirty(&c->db->cat);
    return 0;
}

int dd_coll_insert(dd_coll* c, const uint8_t* doc, size_t n, uint32_t* docno, dd_err* e)
{
    dyn_ks_buf* kb = &c->idkb;
    uint32_t d = 0u;
    int i, j;
    if (c->db && c->db->read_only)
        return dd_fail(e, DD_E_RDONLY, "insert: database is read-only");
    if (c->broken)
        return dd_fail(e, DD_E_OOM, "collection inconsistent after a failed rollback");
    if (dd_coll_id_key(doc, kb, e) < 0)
        return -1;
    dval_t dv;
    int found = 0;
    int rc = mds_ehash_get_raw(c->id_st, (uint8_t)MDS_VAL_STR_REF, kb->p, kb->n, &dv, &found);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "insert");
    if (found)
        return coll_dup_id(c, doc, e);
    for (i = 0; i < c->nix; i++)
        if (dd_index_check_unique(c->ix[i], UINT32_MAX, doc, e) < 0)
            return -1;
    rc = dd_docstore_alloc_slot(c->store, &d);
    if (rc != MDS_OK)
        return dd_mds_fail(e, rc, "insert");
    rc = dd_docstore_put_at(c->store, d, doc, (uint32_t)n);
    if (rc != MDS_OK) {
        (void)dd_docstore_unslot(c->store, d);
        return dd_mds_fail(e, rc, "insert");
    }
    rc = mds_ehash_set_raw(c->id_st, (uint8_t)MDS_VAL_STR_REF, kb->p, kb->n, dval_i64((int64_t)d), NULL);
    if (rc != MDS_OK) {
        (void)dd_docstore_remove(c->store, d);
        return dd_mds_fail(e, rc, "insert");
    }
    for (i = 0; i < c->nix; i++) {
        if (dd_index_add(c->ix[i], d, doc, e) < 0) {
            for (j = 0; j < i; j++)
                c->broken |= dd_index_remove(c->ix[j], d, doc) < 0;
            (void)mds_ehash_del_raw(c->id_st, (uint8_t)MDS_VAL_STR_REF, kb->p, kb->n, NULL);
            (void)dd_docstore_remove(c->store, d);
            return -1;
        }
    }
    c->count = dd_docstore_count(c->store);
    c->version++;
    dd_docstore_set_version(c->store, c->version);
    coll_vecs_on_insert(c, d, doc);
    coll_maybe_init_colcache(c);
    if (c->db && c->db->is_disk)
        (void)dd_cat_mark_dirty(&c->db->cat);
    if (docno)
        *docno = d;
    return 0;
}

static int coll_ix_uses(const dd_index* ix, const char* k, uint32_t kl)
{
    for (int f = 0; f < ix->nf; f++)
        if (ix->f[f].path.plen[0] == kl && memcmp(ix->f[f].path.part[0], k, kl) == 0)
            return 1;
    return 0;
}

static int coll_ix_same_find(const dd_index* ix, const uint8_t* a, const uint8_t* b)
{
    for (int f = 0; f < ix->nf; f++) {
        const dd_path* p = &ix->f[f].path;
        dyn_bson_val va, vb;
        int fa = dyn_bson_find(a, p->part[0], p->plen[0], &va);
        if (fa != dyn_bson_find(b, p->part[0], p->plen[0], &vb))
            return 0;
        if (fa && (va.type != vb.type || va.vlen != vb.vlen || memcmp(va.val, vb.val, va.vlen) != 0))
            return 0;
    }
    return 1;
}

static uint64_t coll_same_mask(const dd_coll* c, const uint8_t* a, const uint8_t* b)
{
    dyn_bson_iter ia, ib;
    uint64_t cand = 0;
    int i, n = c->nix < 64 ? c->nix : 64;
    for (i = 0; i < n; i++)
        if (!c->ix[i]->partial)
            cand |= 1ULL << i;
    if (!cand)
        return 0;
    if (dyn_bson_iter_init(&ia, a, dyn_bson_rd32(a)) < 0 || dyn_bson_iter_init(&ib, b, dyn_bson_rd32(b)) < 0)
        goto lookup;
    for (;;) {
        int ra = dyn_bson_iter_next(&ia), rb = dyn_bson_iter_next(&ib);
        const dyn_bson_iter* src;
        if (ra < 0 || rb < 0)
            goto lookup;
        if (ra == 0 && rb == 0)
            return cand;
        if (ra > 0 && rb > 0) {
            if (ia.klen != ib.klen || memcmp(ia.key, ib.key, ia.klen) != 0)
                goto lookup;
            if (ia.type == ib.type && ia.vlen == ib.vlen && memcmp(ia.val, ib.val, ia.vlen) == 0)
                continue;
        }
        src = ra > 0 ? &ia : &ib;
        for (i = 0; i < n; i++)
            if ((cand >> i) & 1 && coll_ix_uses(c->ix[i], src->key, src->klen))
                cand &= ~(1ULL << i);
        if (!cand)
            return 0;
    }
lookup:
    for (i = 0; i < n; i++)
        if ((cand >> i) & 1 && !coll_ix_same_find(c->ix[i], a, b))
            cand &= ~(1ULL << i);
    return cand;
}

static int coll_replace(dd_coll* c, uint32_t docno, const uint8_t* doc, size_t n, int keep_same, dd_err* e)
{
    if (c->db && c->db->read_only)
        return dd_fail(e, DD_E_RDONLY, "update: database is read-only");
    if (c->broken)
        return dd_fail(e, DD_E_OOM, "collection inconsistent after a failed rollback");

    // Copy old BSON before releasing partition read-lock (in-place overwrite may mutate partition!)
    uint8_t old_stk[4096];
    uint8_t* old_copy = NULL;
    uint32_t old_len = 0u;
    {
        dd_doc_rc_t rc;
        dd_doc_rc_init(&rc, c->store, 0);
        const uint8_t* p = dd_doc_rc_get(&rc, docno, &old_len);
        if (!p) {
            dd_doc_rc_release(&rc);
            return dd_fail(e, DD_E_INTERNAL, "document not found");
        }
        if (old_len <= sizeof(old_stk)) {
            old_copy = old_stk;
        } else {
            old_copy = (uint8_t*)malloc(old_len);
            if (!old_copy) {
                dd_doc_rc_release(&rc);
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
        }
        memcpy(old_copy, p, old_len);
        dd_doc_rc_release(&rc);
    }

    uint64_t same = keep_same && c->nix ? coll_same_mask(c, old_copy, doc) : 0;
    int i, j, rm, lost = 0;
    for (i = 0; i < c->nix; i++) {
        if (i < 64 && (same >> i) & 1)
            continue;
        if (dd_index_check_unique(c->ix[i], docno, doc, e) < 0) {
            if (old_copy != old_stk)
                free(old_copy);
            return -1;
        }
    }

    int mrc = dd_docstore_replace(c->store, docno, doc, (uint32_t)n);
    if (mrc != MDS_OK) {
        if (old_copy != old_stk)
            free(old_copy);
        return dd_mds_fail(e, mrc, "replace");
    }

    for (i = 0; i < c->nix; i++) {
        if (i < 64 && (same >> i) & 1)
            continue;
        rm = dd_index_remove(c->ix[i], docno, old_copy);
        if (rm < 0 || dd_index_add(c->ix[i], docno, doc, e) < 0) {
            if (rm < 0)
                dd_fail(e, DD_E_OOM, "out of memory");
            else {
                lost |= dd_index_remove(c->ix[i], docno, doc) < 0;
                lost |= dd_index_add(c->ix[i], docno, old_copy, NULL) < 0;
            }
            for (j = 0; j < i; j++) {
                if (j < 64 && (same >> j) & 1)
                    continue;
                lost |= dd_index_remove(c->ix[j], docno, doc) < 0;
                lost |= dd_index_add(c->ix[j], docno, old_copy, NULL) < 0;
            }
            lost |= dd_docstore_replace(c->store, docno, old_copy, old_len) != MDS_OK;
            c->broken |= lost;
            if (old_copy != old_stk)
                free(old_copy);
            return -1;
        }
    }

    c->version++;
    dd_docstore_set_version(c->store, c->version);
    coll_vecs_on_replace(c, docno, old_copy, doc);
    if (c->col_cache)
        dd_colcache_on_update(c->col_cache, old_copy, doc);
    if (c->search_cache && c->search_cache_on_update)
        c->search_cache_on_update(c->search_cache, c->version, old_copy, doc);
    if (c->db && c->db->is_disk)
        (void)dd_cat_mark_dirty(&c->db->cat);
    if (old_copy != old_stk)
        free(old_copy);
    return 0;
}

int dd_coll_replace(dd_coll* c, uint32_t docno, const uint8_t* doc, size_t n, dd_err* e)
{
    return coll_replace(c, docno, doc, n, 0, e);
}

int dd_coll_update(dd_coll* c, uint32_t docno, const uint8_t* doc, size_t n, dd_err* e)
{
    return coll_replace(c, docno, doc, n, 1, e);
}

int dd_coll_remove(dd_coll* c, uint32_t docno)
{
    if (c->db && c->db->read_only)
        return -1;
    uint8_t old_stk[4096];
    uint8_t* old_copy = NULL;
    uint32_t old_len = 0u;
    {
        dd_doc_rc_t rc;
        dd_doc_rc_init(&rc, c->store, 0);
        const uint8_t* p = dd_doc_rc_get(&rc, docno, &old_len);
        if (!p) {
            dd_doc_rc_release(&rc);
            return 0;
        }
        if (old_len <= sizeof(old_stk)) {
            old_copy = old_stk;
        } else {
            old_copy = (uint8_t*)malloc(old_len);
            if (!old_copy) {
                dd_doc_rc_release(&rc);
                return -1;
            }
        }
        memcpy(old_copy, p, old_len);
        dd_doc_rc_release(&rc);
    }

    int i, j, lost = 0;
    if (dd_coll_id_key(old_copy, &c->idkb, NULL) < 0) {
        if (old_copy != old_stk)
            free(old_copy);
        return -1;
    }
    for (i = 0; i < c->nix; i++) {
        if (dd_index_remove(c->ix[i], docno, old_copy) < 0) {
            for (j = 0; j < i; j++)
                lost |= dd_index_add(c->ix[j], docno, old_copy, NULL) < 0;
            c->broken |= lost;
            if (old_copy != old_stk)
                free(old_copy);
            return -1;
        }
    }
    if (mds_ehash_del_raw(c->id_st, (uint8_t)MDS_VAL_STR_REF, c->idkb.p, c->idkb.n, NULL) != MDS_OK
        || dd_docstore_remove(c->store, docno) != MDS_OK) {
        c->broken = 1;
        if (old_copy != old_stk)
            free(old_copy);
        return -1;
    }
    c->count = dd_docstore_count(c->store);
    c->version++;
    dd_docstore_set_version(c->store, c->version);
    coll_vecs_on_remove(c, docno);
    if (c->col_cache)
        dd_colcache_invalidate_all(c->col_cache);
    if (c->db && c->db->is_disk)
        (void)dd_cat_mark_dirty(&c->db->cat);
    if (old_copy != old_stk)
        free(old_copy);
    return 1;
}
