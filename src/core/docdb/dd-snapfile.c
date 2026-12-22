#include <errno.h>
#include "../dyn-errstr.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "../dyn-fsync.h"
#include "../dyn-hash.h"
#include "../dyn-par.h"
#include "../mmapds/mds-sys.h"
#include "dd.h"

#define SNAP_MAGIC "DYNADOC"
#define SNAP_END "DYNAEND"
#define SNAP_VERSION 1u
#define SNAP_HDR 32u
#define SNAP_SEC_HDR 16u
#define SNAP_FTR 24u
#define SNAP_K_CATALOG 1u
#define SNAP_K_COLL 2u
#define SNAP_MAX_SECTIONS 65536u

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int dd_snap_coll_meta(const dd_coll* c, dyn_bson_w* w)
{
    int i;
    dyn_bson_w_doc_begin(w);
    if (c->options)
        dyn_bson_w_value(w, "options", 7, (dyn_bson_val) { DYN_BSON_DOC, c->options, (uint32_t)c->options_n });
    dyn_bson_w_int32(w, "ringCapacity", 12, (int32_t)c->ring_cap);
    dyn_bson_w_sub_begin(w, DYN_BSON_ARRAY, "indexes", 7);
    for (i = 0; i < c->nix; i++) {
        dyn_bson_w_index_key(w, DYN_BSON_DOC, (uint32_t)i);
        dyn_bson_w_bytes(w, c->ix[i]->spec, c->ix[i]->spec_n);
    }
    dyn_bson_w_sub_end(w);
    dyn_bson_w_doc_end(w);
    return w->oom ? -1 : 0;
}

static int build_catalog(dyn_bson_w* w, const uint8_t* user, const dd_snap_coll* colls, int ncoll)
{
    int i;
    dyn_bson_w_doc_begin(w);
    dyn_bson_w_int32(w, "v", 1, (int32_t)SNAP_VERSION);
    dyn_bson_w_sub_begin(w, DYN_BSON_ARRAY, "collections", 11);
    for (i = 0; i < ncoll; i++) {
        char k[12];
        int kl = snprintf(k, sizeof k, "%d", i);
        dyn_bson_w_string(w, k, (size_t)kl, colls[i].name, colls[i].name_n);
    }
    dyn_bson_w_sub_end(w);
    if (user)
        dyn_bson_w_value(w, "user", 4, (dyn_bson_val) { DYN_BSON_DOC, user, dyn_bson_rd32(user) });
    dyn_bson_w_doc_end(w);
    return w->oom ? -1 : 0;
}

static int build_coll_hdr(dyn_bson_w* w, const dd_snap_coll* sc, uint64_t* out_docs_bytes)
{
    uint32_t i, live = 0;
    uint64_t dbytes = 0u;
    dd_view_rc_t rc;
    dd_view_rc_init(&rc, sc->view);
    for (i = 0; i < sc->view.ndocs; i++) {
        uint32_t dlen = 0u;
        const uint8_t* doc = dd_view_rc_get(&rc, i, &dlen);
        if (doc) {
            live++;
            dbytes += dlen;
        }
    }
    dd_view_rc_release(&rc);
    dyn_bson_w_doc_begin(w);
    dyn_bson_w_string(w, "name", 4, sc->name, sc->name_n);
    dyn_bson_w_int64(w, "count", 5, live);
    if (sc->meta)
        dyn_bson_w_value(w, "meta", 4, (dyn_bson_val) { DYN_BSON_DOC, sc->meta, dyn_bson_rd32(sc->meta) });
    dyn_bson_w_doc_end(w);
    if (out_docs_bytes)
        *out_docs_bytes = dbytes;
    return w->oom ? -1 : 0;
}

static int fsync_dir(const char* path)
{
    char dir[4096];
    const char* slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 0;
    int fd, rc;
    if (!slash) {
        dir[0] = '.';
        n = 1;
    } else if (n == 0) {
        dir[0] = '/';
        n = 1;
    } else if (n < sizeof dir) {
        memcpy(dir, path, n);
    } else {
        return -1;
    }
    dir[n] = 0;
    fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    rc = dyn_full_fsync(fd);
    close(fd);
    return rc;
}

int dd_snap_write(const char* path, const uint8_t* catalog, const dd_snap_coll* colls, int ncoll, int do_fsync,
    uint64_t* bytes_out, dd_err* e)
{
    static unsigned seq;
    char tmp[4200];
    dyn_bson_w cat_w;
    dyn_bson_w* chdrs = NULL;
    uint64_t* doc_bytes = NULL;
    uint32_t* crcs = NULL;
    int fd = -1, i, rc = -1;
    void* mb = MAP_FAILED;
    uint64_t total = 0u;
    uint32_t nsec = (uint32_t)ncoll + 1u;
    if (strlen(path) > 4000)
        return dd_fail(e, DD_E_BADVALUE, "snapshot path too long");
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld.%u", path, (long)getpid(), __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED));
    dyn_bson_w_init(&cat_w);
    if (build_catalog(&cat_w, catalog, colls, ncoll) < 0) {
        dd_fail(e, DD_E_OOM, "out of memory building snapshot catalog");
        goto out;
    }
    chdrs = calloc((size_t)(ncoll ? ncoll : 1), sizeof(*chdrs));
    doc_bytes = calloc((size_t)(ncoll ? ncoll : 1), sizeof(*doc_bytes));
    crcs = calloc((size_t)nsec, sizeof(*crcs));
    if (!chdrs || !doc_bytes || !crcs) {
        dd_fail(e, DD_E_OOM, "out of memory");
        goto out;
    }
    total = SNAP_HDR + SNAP_SEC_HDR + cat_w.n + SNAP_FTR;
    for (i = 0; i < ncoll; i++) {
        dyn_bson_w_init(&chdrs[i]);
        if (build_coll_hdr(&chdrs[i], &colls[i], &doc_bytes[i]) < 0) {
            dd_fail(e, DD_E_OOM, "out of memory building snapshot section for '%s'", colls[i].name);
            goto out;
        }
        uint64_t slen = (uint64_t)chdrs[i].n + doc_bytes[i];
        if (slen > UINT64_MAX - SNAP_SEC_HDR || total > UINT64_MAX - (SNAP_SEC_HDR + slen)
            || total + SNAP_SEC_HDR + slen > (uint64_t)SIZE_MAX) {
            dd_fail(e, DD_E_OOM, "snapshot too large");
            goto out;
        }
        total += SNAP_SEC_HDR + slen;
    }

    // Pure-mmap single-pass snapshot write directly into page cache (zero write/writev, zero collection copy)
    fd = open(tmp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        dd_fail(e, DD_E_IO, "cannot create snapshot file '%s': %s", tmp, dyn_errstr(errno));
        goto out;
    }
    if (mds_sys_prealloc_extend(fd, 0u, (size_t)total) != MDS_OK) {
        dd_fail(e, DD_E_IO, "cannot allocate snapshot file '%s': %s", tmp, dyn_errstr(errno));
        goto fail;
    }
    mb = mmap(NULL, (size_t)total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mb == MAP_FAILED) {
        dd_fail(e, DD_E_IO, "cannot mmap snapshot file '%s': %s", tmp, dyn_errstr(errno));
        goto fail;
    }

    uint8_t* dst = (uint8_t*)mb;
    uint64_t off = 0u;
    memset(dst, 0, SNAP_HDR);
    memcpy(dst, SNAP_MAGIC, 8);
    dyn_bson_wr32(dst + 8, SNAP_VERSION);
    dyn_bson_wr32(dst + 12, 0);
    dyn_bson_wr64(dst + 16, (uint64_t)now_ms());
    dyn_bson_wr32(dst + 24, nsec);
    dyn_bson_wr32(dst + 28, dyn_crc32c(dst, 28));
    off += SNAP_HDR;

    // Catalog section
    uint32_t ccrc = dyn_crc32c(cat_w.p, cat_w.n);
    crcs[0] = ccrc;
    dyn_bson_wr32(dst + off, SNAP_K_CATALOG);
    dyn_bson_wr32(dst + off + 4, (uint32_t)cat_w.n);
    dyn_bson_wr32(dst + off + 8, (uint32_t)((uint64_t)cat_w.n >> 32));
    dyn_bson_wr32(dst + off + 12, ccrc);
    off += SNAP_SEC_HDR;
    if (cat_w.n) {
        memcpy(dst + off, cat_w.p, cat_w.n);
        off += cat_w.n;
    }

    // Collection sections: stream directly from docstore mmap into snapshot mmap
    for (i = 0; i < ncoll; i++) {
        uint64_t slen = (uint64_t)chdrs[i].n + doc_bytes[i];
        uint8_t* sh = dst + off;
        off += SNAP_SEC_HDR;
        uint8_t* sbody = dst + off;
        memcpy(dst + off, chdrs[i].p, chdrs[i].n);
        off += chdrs[i].n;
        dd_view_rc_t vrc;
        dd_view_rc_init(&vrc, colls[i].view);
        for (uint32_t k = 0; k < colls[i].view.ndocs; k++) {
            uint32_t dlen = 0u;
            const uint8_t* doc = dd_view_rc_get(&vrc, k, &dlen);
            if (doc) {
                memcpy(dst + off, doc, dlen);
                off += dlen;
            }
        }
        dd_view_rc_release(&vrc);
        uint32_t scrc = dyn_crc32c(sbody, (size_t)slen);
        crcs[(uint32_t)i + 1u] = scrc;
        dyn_bson_wr32(sh, SNAP_K_COLL);
        dyn_bson_wr32(sh + 4, (uint32_t)slen);
        dyn_bson_wr32(sh + 8, (uint32_t)(slen >> 32));
        dyn_bson_wr32(sh + 12, scrc);
    }

    // Footer
    uint8_t* ftr = dst + off;
    memcpy(ftr, SNAP_END, 8);
    dyn_bson_wr64(ftr + 8, off + SNAP_FTR);
    dyn_bson_wr32(ftr + 16, nsec);
    {
        uint8_t* cb = malloc((size_t)nsec * 4u + 1u);
        if (!cb) {
            dd_fail(e, DD_E_OOM, "out of memory");
            goto fail;
        }
        for (uint32_t k = 0u; k < nsec; k++)
            dyn_bson_wr32(cb + 4u * k, crcs[k]);
        dyn_bson_wr32(ftr + 20, dyn_crc32c(cb, (size_t)nsec * 4u));
        free(cb);
    }
    off += SNAP_FTR;

    if (do_fsync && msync(mb, (size_t)total, MS_SYNC) < 0) {
        dd_fail(e, DD_E_IO, "snapshot msync failed: %s", dyn_errstr(errno));
        goto fail;
    }
    if (munmap(mb, (size_t)total) < 0) {
        mb = MAP_FAILED;
        dd_fail(e, DD_E_IO, "snapshot munmap failed: %s", dyn_errstr(errno));
        goto fail;
    }
    mb = MAP_FAILED;
    if (do_fsync && dyn_full_fsync(fd) < 0) {
        dd_fail(e, DD_E_IO, "snapshot fsync failed: %s", dyn_errstr(errno));
        goto fail;
    }
    if (close(fd) < 0) {
        fd = -1;
        dd_fail(e, DD_E_IO, "snapshot close failed: %s", dyn_errstr(errno));
        goto fail;
    }
    fd = -1;
    if (rename(tmp, path) < 0) {
        dd_fail(e, DD_E_IO, "cannot rename snapshot into '%s': %s", path, dyn_errstr(errno));
        goto fail;
    }
    if (do_fsync)
        fsync_dir(path);
    if (bytes_out)
        *bytes_out = off;
    rc = 0;
    goto out;
fail:
    if (mb != MAP_FAILED)
        (void)munmap(mb, (size_t)total);
    if (fd >= 0)
        close(fd);
    unlink(tmp);
out:
    if (chdrs) {
        for (i = 0; i < ncoll; i++)
            dyn_bson_w_free(&chdrs[i]);
        free(chdrs);
    }
    free(doc_bytes);
    free(crcs);
    dyn_bson_w_free(&cat_w);
    return rc;
}

static int bad(dd_err* e, const char* path, const char* what, int sec)
{
    if (sec >= 0)
        return dd_fail(e, DD_E_BADSNAPSHOT, "invalid snapshot file '%s': %s (section %d)", path, what, sec);
    return dd_fail(e, DD_E_BADSNAPSHOT, "invalid snapshot file '%s': %s", path, what);
}

// Read-only view of an immutable snapshot file; snap_view_close unmaps or frees p.
typedef struct {
    uint8_t* p;
    size_t n;
    int mapped;
} snap_view;

static void snap_view_close(snap_view* v)
{
    if (v->p) {
        if (v->mapped)
            munmap(v->p, v->n);
        else
            free(v->p);
    }
    v->p = NULL;
    v->n = 0;
    v->mapped = 0;
}

static int snap_view_open(const char* path, snap_view* v, dd_err* e)
{
    struct stat st;
    size_t sz;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    memset(v, 0, sizeof *v);
    if (fd < 0)
        return dd_fail(e, DD_E_IO, "cannot open snapshot file '%s': %s", path, dyn_errstr(errno));
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return dd_fail(e, DD_E_IO, "snapshot '%s' is not a regular file", path);
    }
    if ((uint64_t)st.st_size > (uint64_t)SIZE_MAX - 1) {
        close(fd);
        return dd_fail(e, DD_E_OOM, "snapshot '%s' is too large", path);
    }
    sz = (size_t)st.st_size;
    if (sz == 0) {
        close(fd);
        return 0;
    }
    void* m = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED)
        return dd_fail(e, DD_E_IO, "cannot mmap snapshot file '%s': %s", path, dyn_errstr(errno));
    (void)madvise(m, sz, MADV_SEQUENTIAL);
    v->p = (uint8_t*)m;
    v->n = sz;
    v->mapped = 1;
    return 0;
}

static int valid_doc_at(const uint8_t* p, size_t avail, uint32_t* len)
{
    dyn_bson_err be;
    uint32_t l;
    if (avail < 5)
        return 0;
    l = dyn_bson_rd32(p);
    if (l < 5 || l > avail || l > DD_MAX_DOC)
        return 0;
    if (dyn_bson_validate(p, l, 100, &be) != 0)
        return 0;
    *len = l;
    return 1;
}

#define SNAP_PAR_MIN_DOCS 4096

typedef struct {
    dd_coll* c;
    int first, n;
    dd_err* err;
    int* rc;
} snap_fill;

static int bad_index(dd_err* e, const char* path, const dd_err* ie, int sec)
{
    char m[400];
    if (ie->code == DD_E_OOM)
        return dd_fail(e, DD_E_OOM, "out of memory");
    snprintf(m, sizeof m, "index rebuild failed: %s", ie->msg);
    return bad(e, path, m, sec);
}

typedef struct {
    const uint8_t* p;
    size_t* off;
    size_t n, cap;
    int oom;
    unsigned nw;
    size_t firstbad[64];
    dyn_ks_buf* kb;
    uint32_t* koff;
    uint32_t* klen;
    uint64_t* kh;
} snap_dv;

static void snap_validate_worker(void* arg, unsigned worker, unsigned nworkers, dyn_par_t* par)
{
    snap_dv* v = arg;
    size_t i, lo = v->n * worker / nworkers, hi = v->n * (worker + 1) / nworkers;
    dyn_ks_buf* kb = &v->kb[worker];
    (void)par;
    v->firstbad[worker] = SIZE_MAX;
    for (i = lo; i < hi; i++) {
        dyn_bson_err be;
        dyn_bson_val id;
        const uint8_t* d = v->p + v->off[i];
        size_t from = kb->n;
        if (dyn_bson_validate(d, dyn_bson_rd32(d), 100, &be) != 0) {
            v->firstbad[worker] = i;
            return;
        }
        v->klen[i] = UINT32_MAX;
        if (!dyn_bson_find(d, "_id", 3, &id))
            continue;
        dyn_ks_value(kb, id, 0);
        if (kb->oom || kb->n - from >= UINT32_MAX)
            continue;
        v->koff[i] = (uint32_t)from;
        v->klen[i] = (uint32_t)(kb->n - from);
        v->kh[i] = dd_hash_bytes(kb->p + from, kb->n - from);
    }
}

static void snap_dv_free(snap_dv* v)
{
    unsigned w;
    for (w = 0; w < 64 && v->kb; w++)
        dyn_ks_free(&v->kb[w]);
    free(v->kb);
    free(v->koff);
    free(v->klen);
    free(v->kh);
    free(v->off);
    memset(v, 0, sizeof *v);
}

static int snap_docs(const uint8_t* p, size_t from, size_t len, snap_dv* v)
{
    size_t q = from;
    unsigned w, nw;
    v->p = p;
    v->n = 0;
    v->oom = 0;
    while (q < len) {
        uint32_t l;
        if (len - q < 5)
            return -1;
        l = dyn_bson_rd32(p + q);
        if (l < 5 || l > len - q || l > DD_MAX_DOC)
            return -1;
        if (v->n == v->cap) {
            size_t nc = v->cap ? v->cap * 2 : 1024;
            size_t* no = realloc(v->off, nc * sizeof *no);
            if (!no) {
                v->oom = 1;
                return -1;
            }
            v->off = no;
            v->cap = nc;
        }
        v->off[v->n++] = q;
        q += l;
    }
    nw = v->n >= SNAP_PAR_MIN_DOCS ? dyn_par_plan(v->n, SNAP_PAR_MIN_DOCS / 4, 64) : 1;
    {
        size_t m = v->n ? v->n : 1;
        uint32_t* nk = realloc(v->koff, m * sizeof *nk);
        uint32_t* nl = nk ? realloc(v->klen, m * sizeof *nl) : NULL;
        uint64_t* nh = nl ? realloc(v->kh, m * sizeof *nh) : NULL;
        if (nk)
            v->koff = nk;
        if (nl)
            v->klen = nl;
        if (nh)
            v->kh = nh;
        if (!nh) {
            v->oom = 1;
            return -1;
        }
    }
    if (!v->kb)
        v->kb = calloc(64, sizeof *v->kb);
    if (!v->koff || !v->klen || !v->kh || !v->kb) {
        v->oom = 1;
        return -1;
    }
    for (w = 0; w < 64; w++) {
        v->kb[w].n = 0;
        v->kb[w].oom = 0;
    }
    nw = dyn_par_run(nw, snap_validate_worker, v);
    v->nw = nw;
    for (w = 0; w < nw; w++)
        if (v->firstbad[w] != SIZE_MAX)
            return -1;
    return 0;
}

static int load_indexes(dd_coll* c, const uint8_t* meta, const char* path, int sec, dd_err* e)
{
    dyn_bson_val v, ixs;
    dyn_bson_iter it;
    if (!dyn_bson_find(meta, "options", 7, &v) || v.type != DYN_BSON_DOC)
        v.type = 0;
    if (v.type) {
        c->options = malloc(v.vlen);
        if (!c->options)
            return dd_fail(e, DD_E_OOM, "out of memory");
        memcpy(c->options, v.val, v.vlen);
        c->options_n = v.vlen;
    }
    if (dyn_bson_find(meta, "ringCapacity", 12, &v) && v.type == DYN_BSON_INT32) {
        int32_t rc = (int32_t)dyn_bson_rd32(v.val);
        if (rc > 0)
            c->ring_cap = (uint32_t)rc;
    }
    if (!dyn_bson_find(meta, "indexes", 7, &ixs))
        return 0;
    if (ixs.type != DYN_BSON_ARRAY)
        return bad(e, path, "index list is not an array", sec);
    {
        snap_fill f;
        int first = c->nix, rc = 0, i;
        dyn_bson_iter_init(&it, ixs.val, ixs.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            dyn_bson_val key;
            dd_index* ix;
            dd_err ie;
            if (it.type != DYN_BSON_DOC || !dyn_bson_find(it.val, "key", 3, &key) || key.type != DYN_BSON_DOC)
                return bad(e, path, "index spec without a key document", sec);
            ie.code = 0;
            if (dd_index_create_unfilled(c, key.val, it.val, &ix, &ie) < 0)
                return bad_index(e, path, &ie, sec);
        }
        f.c = c;
        f.first = first;
        f.n = c->nix - first;
        if (f.n == 0)
            return 0;
        f.err = calloc((size_t)f.n, sizeof *f.err);
        f.rc = calloc((size_t)f.n, sizeof *f.rc);
        if (!f.err || !f.rc) {
            free(f.err);
            free(f.rc);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
        dd_index_fill_many(c, c->ix + first, f.n, f.err, f.rc);
        for (i = 0; i < f.n && rc == 0; i++)
            if (f.rc[i] < 0)
                rc = bad_index(e, path, &f.err[i], sec);
        free(f.err);
        free(f.rc);
        return rc;
    }
}

static void free_loaded(dd_snap_loaded* out)
{
    int i;
    for (i = 0; i < out->ncoll; i++)
        dd_coll_free(out->colls[i]);
    free(out->colls);
    free(out->catalog);
    memset(out, 0, sizeof *out);
}

int dd_snap_read(const char* path, dd_db* owner, dd_snap_loaded* out, dd_err* e)
{
    snap_view sv;
    const uint8_t* buf = NULL;
    size_t n = 0, pos;
    uint32_t nsec, s, *crcs = NULL;
    const uint8_t* cat = NULL;
    size_t cat_n = 0;
    int rc = -1;
    uint32_t ncat_names = 0;
    snap_dv dv;
    memset(&sv, 0, sizeof sv);
    memset(&dv, 0, sizeof dv);
    memset(out, 0, sizeof *out);
    if (snap_view_open(path, &sv, e) < 0)
        return -1;
    buf = sv.p;
    n = sv.n;
    if (n < SNAP_HDR + SNAP_FTR) {
        bad(e, path, "file is truncated (shorter than header + footer)", -1);
        goto done;
    }
    if (memcmp(buf, SNAP_MAGIC, 8) != 0) {
        bad(e, path, "bad header magic", -1);
        goto done;
    }
    if (dyn_bson_rd32(buf + 28) != dyn_crc32c(buf, 28)) {
        bad(e, path, "header checksum mismatch", -1);
        goto done;
    }
    if (dyn_bson_rd32(buf + 8) != SNAP_VERSION) {
        bad(e, path, "unsupported version", -1);
        goto done;
    }
    nsec = dyn_bson_rd32(buf + 24);
    if (nsec == 0 || nsec > SNAP_MAX_SECTIONS) {
        bad(e, path, "bad section count", -1);
        goto done;
    }
    if (memcmp(buf + n - SNAP_FTR, SNAP_END, 8) != 0) {
        bad(e, path, "missing footer (file truncated?)", -1);
        goto done;
    }
    if (dyn_bson_rd64(buf + n - SNAP_FTR + 8) != n) {
        bad(e, path, "length mismatch (file truncated or extended)", -1);
        goto done;
    }
    if (dyn_bson_rd32(buf + n - SNAP_FTR + 16) != nsec) {
        bad(e, path, "footer section count mismatch", -1);
        goto done;
    }
    crcs = calloc(nsec, 4);
    out->colls = calloc(nsec, sizeof *out->colls);
    if (!crcs || !out->colls) {
        dd_fail(e, DD_E_OOM, "out of memory");
        goto done;
    }
    pos = SNAP_HDR;
    for (s = 0; s < nsec; s++) {
        uint32_t kind, crc;
        uint64_t len;
        const uint8_t* p;
        if (n - SNAP_FTR - pos < SNAP_SEC_HDR) {
            bad(e, path, "section header truncated", (int)s);
            goto done;
        }
        kind = dyn_bson_rd32(buf + pos);
        len = (uint64_t)dyn_bson_rd32(buf + pos + 4) | ((uint64_t)dyn_bson_rd32(buf + pos + 8) << 32);
        crc = dyn_bson_rd32(buf + pos + 12);
        pos += SNAP_SEC_HDR;
        if (len > n - SNAP_FTR - pos) {
            bad(e, path, "section payload truncated", (int)s);
            goto done;
        }
        p = buf + pos;
        if (dyn_crc32c(p, (size_t)len) != crc) {
            bad(e, path, "section checksum mismatch", (int)s);
            goto done;
        }
        crcs[s] = crc;
        pos += (size_t)len;
        if ((s == 0) != (kind == SNAP_K_CATALOG) || (kind != SNAP_K_CATALOG && kind != SNAP_K_COLL)) {
            bad(e, path, "unexpected section kind", (int)s);
            goto done;
        }
        if (kind == SNAP_K_CATALOG) {
            uint32_t l;
            dyn_bson_val v;
            if (!valid_doc_at(p, (size_t)len, &l) || l != len) {
                bad(e, path, "catalog is not a valid BSON document", (int)s);
                goto done;
            }
            cat = p;
            cat_n = l;
            if (!dyn_bson_find(cat, "collections", 11, &v) || v.type != DYN_BSON_ARRAY) {
                bad(e, path, "catalog has no collection list", (int)s);
                goto done;
            }
            {
                dyn_bson_iter it;
                dyn_bson_iter_init(&it, v.val, v.vlen);
                while (dyn_bson_iter_next(&it) > 0)
                    ncat_names++;
            }
            continue;
        }
        {
            uint32_t ml, dl;
            size_t q;
            dyn_bson_val nm, cnt, meta;
            dd_coll* c;
            uint64_t docs = 0;
            dd_err ce;
            unsigned w;
            int k;
            if (!valid_doc_at(p, (size_t)len, &ml)) {
                bad(e, path, "collection header is not a valid BSON document", (int)s);
                goto done;
            }
            if (!dyn_bson_find(p, "name", 4, &nm) || nm.type != DYN_BSON_STRING
                || !dyn_bson_find(p, "count", 5, &cnt) || cnt.type != DYN_BSON_INT64) {
                bad(e, path, "collection header lacks name/count", (int)s);
                goto done;
            }
            ce.code = 0;
            if (dd_coll_name_ok((const char*)nm.val + 4, dyn_bson_rd32(nm.val) - 1, &ce) < 0) {
                bad(e, path, "invalid collection name", (int)s);
                goto done;
            }
            if (!out->colls) {
                bad(e, path, "missing collection table", (int)s);
                goto done;
            }
            for (k = 0; k < out->ncoll; k++)
                if (out->colls[k] && out->colls[k]->name_n == dyn_bson_rd32(nm.val) - 1
                    && memcmp(out->colls[k]->name, nm.val + 4, out->colls[k]->name_n) == 0) {
                    bad(e, path, "duplicate collection", (int)s);
                    goto done;
                }
            c = dd_coll_new(owner, (const char*)nm.val + 4, dyn_bson_rd32(nm.val) - 1);
            if (!c) {
                dd_fail(e, DD_E_OOM, "out of memory");
                goto done;
            }
            out->colls[out->ncoll++] = c;
            if (snap_docs(p, ml, (size_t)len, &dv) < 0) {
                if (dv.oom)
                    dd_fail(e, DD_E_OOM, "out of memory");
                else
                    bad(e, path, "document is not valid BSON", (int)s);
                goto done;
            }
            if (dv.n > UINT32_MAX / 8 || dd_coll_reserve(c, (uint32_t)dv.n) < 0) {
                dd_fail(e, DD_E_OOM, "out of memory");
                goto done;
            }
            for (q = 0, w = 0; q < dv.n; q++) {
                uint32_t dno;
                int r;
                while (q >= dv.n * (w + 1) / dv.nw)
                    w++;
                dl = dyn_bson_rd32(p + dv.off[q]);
                ce.code = 0;
                r = dv.klen[q] == UINT32_MAX
                    ? dd_coll_insert(c, p + dv.off[q], dl, &dno, &ce)
                    : dd_coll_load_insert(c, p + dv.off[q], dl, dv.kb[w].p + dv.koff[q], dv.klen[q], dv.kh[q], &ce);
                if (r < 0) {
                    char m[400];
                    snprintf(m, sizeof m, "document rejected: %s", ce.msg);
                    if (ce.code == DD_E_OOM)
                        dd_fail(e, DD_E_OOM, "out of memory");
                    else
                        bad(e, path, m, (int)s);
                    goto done;
                }
                docs++;
            }
            if (docs != dyn_bson_rd64(cnt.val)) {
                bad(e, path, "document count does not match the collection header", (int)s);
                goto done;
            }
            out->docs += docs;
            if (dyn_bson_find(p, "meta", 4, &meta) && meta.type == DYN_BSON_DOC
                && load_indexes(c, meta.val, path, (int)s, e) < 0)
                goto done;
        }
    }
    if (pos != n - SNAP_FTR) {
        bad(e, path, "trailing bytes before the footer", -1);
        goto done;
    }
    {
        uint32_t k;
        for (k = 0; k < nsec; k++)
            dyn_bson_wr32((uint8_t*)crcs + 4 * k, crcs[k]);
        if (dyn_crc32c((const uint8_t*)crcs, (size_t)nsec * 4) != dyn_bson_rd32(buf + n - SNAP_FTR + 20)) {
            bad(e, path, "footer checksum mismatch", -1);
            goto done;
        }
    }
    if (ncat_names != (uint32_t)out->ncoll) {
        bad(e, path, "catalog lists a different number of collections than the file holds", -1);
        goto done;
    }
    out->catalog = malloc(cat_n);
    if (!out->catalog) {
        dd_fail(e, DD_E_OOM, "out of memory");
        goto done;
    }
    memcpy(out->catalog, cat, cat_n);
    out->catalog_n = cat_n;
    out->bytes = n;
    rc = 0;
done:
    if (rc < 0)
        free_loaded(out);
    snap_dv_free(&dv);
    free(crcs);
    snap_view_close(&sv);
    return rc;
}

void dd_snap_loaded_free(dd_snap_loaded* out)
{
    free_loaded(out);
}
