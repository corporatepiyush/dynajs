#include "dd-catalog.h"
#include "../bson/bson.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t cat_rd32(const uint8_t* p)
{
    uint32_t v = 0u;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void cat_wr32(uint8_t* p, uint32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static uint32_t cat_hdr_crc(const dd_cat_hdr_t* h)
{
    dd_cat_hdr_t tmp = *h;
    tmp.hdr_crc32c = 0u;
    return ddcat_crc32c(&tmp, sizeof(tmp));
}

static int cat_build_path(const char* dir, const char* file, char out[PATH_MAX])
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, file);
    if (n <= 0 || (size_t)n >= PATH_MAX)
        return DDCAT_ERR_INVALID;
    return DDCAT_OK;
}

static size_t cat_align4k(size_t n)
{
    return (n + (DDCAT_PAGE_SIZE - 1u)) & ~(size_t)(DDCAT_PAGE_SIZE - 1u);
}

static void cat_fill_hdr(const dd_catalog_t* cat, dd_cat_hdr_t* h, uint32_t ncoll, uint32_t body_bytes,
    uint32_t body_crc, int dirty)
{
    memset(h, 0, sizeof(*h));
    memcpy(h->magic, DD_CAT_MAGIC, 8);
    h->format_version = DD_CAT_VERSION;
    h->endian_tag = DDCAT_ENDIAN_TAG;
    h->flags = dirty ? DD_CAT_DIRTY : 0u;
    h->partition_size = cat->partition_size;
    h->meta_partition_size = cat->meta_partition_size;
    h->max_resident_bytes = cat->max_resident_bytes;
    h->ring_default = cat->ring_default;
    h->next_coll_id = cat->next_coll_id;
    h->ncoll = ncoll;
    h->body_bytes = body_bytes;
    h->body_crc32c = body_crc;
    h->clean_gen = cat->clean_gen;
    size_t nl = cat->db_name_len > DD_CAT_MAX_NAME ? DD_CAT_MAX_NAME : cat->db_name_len;
    h->name_len = (uint32_t)nl;
    if (nl > 0u && cat->db_name)
        memcpy(h->db_name, cat->db_name, nl);
    h->hdr_crc32c = cat_hdr_crc(h);
}

static int cat_write_atomic(dd_catalog_t* cat, const dd_cat_coll_t* colls, uint32_t ncoll, int clear_dirty,
    int persist_mode)
{
    size_t body_len = 0u;
    for (uint32_t i = 0u; i < ncoll; i++) {
        const dd_cat_coll_t* c = &colls[i];
        body_len += 32u + c->name_len + c->opts_len;
        for (uint32_t j = 0u; j < c->nix; j++)
            body_len += 8u + c->ix[j].spec_len;
        for (uint32_t j = 0u; j < c->nvec; j++)
            body_len += 12u + c->vec[j].path_len;
    }
    if (body_len > (60u * 1024u * 1024u))
        return DDCAT_ERR_FULL;
    size_t tail_len = body_len > 0u ? cat_align4k(body_len) : 0u;
    size_t total = (size_t)DDCAT_PAGE_SIZE + tail_len;

    char tpath[PATH_MAX], cpath[PATH_MAX];
    int rc = cat_build_path(cat->dir_path, "db.mds.tmp", tpath);
    if (rc != DDCAT_OK)
        return rc;
    rc = cat_build_path(cat->dir_path, "db.mds", cpath);
    if (rc != DDCAT_OK)
        return rc;
    int tfd = open(tpath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (tfd < 0)
        return DDCAT_ERR_IO;
    rc = ddcat_sys_prealloc_extend(tfd, 0u, total);
    void* mb = (rc == DDCAT_OK) ? mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, tfd, 0) : MAP_FAILED;
    if (rc == DDCAT_OK && mb == MAP_FAILED)
        rc = DDCAT_ERR_IO;
    if (rc == DDCAT_OK) {
        uint8_t* dst = (uint8_t*)mb;
        uint32_t bcrc = ddcat_crc32c(NULL, 0u);
        if (tail_len > 0u) {
            uint8_t* tail = dst + DDCAT_PAGE_SIZE;
            size_t pos = 0u;
            for (uint32_t i = 0u; i < ncoll; i++) {
                const dd_cat_coll_t* c = &colls[i];
                cat_wr32(tail + pos, c->coll_id);
                cat_wr32(tail + pos + 4u, c->next_ix_id);
                cat_wr32(tail + pos + 8u, c->next_vec_id);
                cat_wr32(tail + pos + 12u, c->ring_cap);
                cat_wr32(tail + pos + 16u, c->name_len);
                cat_wr32(tail + pos + 20u, c->opts_len);
                cat_wr32(tail + pos + 24u, c->nix);
                cat_wr32(tail + pos + 28u, c->nvec);
                pos += 32u;
                if (c->name_len > 0u) {
                    memcpy(tail + pos, c->name, c->name_len);
                    pos += c->name_len;
                }
                if (c->opts_len > 0u && c->opts) {
                    memcpy(tail + pos, c->opts, c->opts_len);
                    pos += c->opts_len;
                }
                for (uint32_t j = 0u; j < c->nix; j++) {
                    cat_wr32(tail + pos, c->ix[j].ix_id);
                    cat_wr32(tail + pos + 4u, c->ix[j].spec_len);
                    pos += 8u;
                    memcpy(tail + pos, c->ix[j].spec, c->ix[j].spec_len);
                    pos += c->ix[j].spec_len;
                }
                for (uint32_t j = 0u; j < c->nvec; j++) {
                    cat_wr32(tail + pos, c->vec[j].vec_id);
                    cat_wr32(tail + pos + 4u, c->vec[j].dim);
                    cat_wr32(tail + pos + 8u, c->vec[j].path_len);
                    pos += 12u;
                    memcpy(tail + pos, c->vec[j].path, c->vec[j].path_len);
                    pos += c->vec[j].path_len;
                }
            }
            if (tail_len > pos)
                memset(tail + pos, 0, tail_len - pos);
            bcrc = ddcat_crc32c(tail, tail_len);
        }
        uint64_t saved_gen = cat->clean_gen;
        if (clear_dirty)
            cat->clean_gen++;
        dd_cat_hdr_t hdr;
        cat_fill_hdr(cat, &hdr, ncoll, (uint32_t)body_len, bcrc, clear_dirty ? 0 : 1);
        memcpy(dst, &hdr, sizeof(hdr));
        if (persist_mode > 0) {
            rc = ddcat_sys_persist_range(tfd, mb, 0u, total);
            if (rc == DDCAT_OK)
                rc = ddcat_sys_barrier(tfd, persist_mode >= 2 ? 1 : 0);
        }
        if (munmap(mb, total) != 0 && rc == DDCAT_OK)
            rc = DDCAT_ERR_IO;
        if (rc != DDCAT_OK)
            cat->clean_gen = saved_gen;
    }
    if (close(tfd) != 0 && rc == DDCAT_OK)
        rc = DDCAT_ERR_IO;
    if (rc != DDCAT_OK) {
        (void)unlink(tpath);
        return rc;
    }
    if (rename(tpath, cpath) != 0) {
        (void)unlink(tpath);
        return DDCAT_ERR_IO;
    }
    if (persist_mode > 0) {
        int dfd = open(cat->dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            rc = ddcat_sys_barrier(dfd, persist_mode >= 2 ? 1 : 0);
            close(dfd);
        }
    }
    return rc;
}

int dd_cat_create(dd_catalog_t* cat, const char* dir_path, const char* db_name, size_t db_name_len,
    uint32_t partition_size, uint32_t meta_partition_size, uint64_t max_resident_bytes, uint32_t ring_default)
{
    memset(cat, 0, sizeof(*cat));
    cat->lock_fd = -1;
    if (!ddcat_is_pow2_u32(partition_size) || partition_size < DDCAT_MIN_PART_SIZE || partition_size > DDCAT_MAX_PART_SIZE)
        return DDCAT_ERR_INVALID;
    uint32_t mps = meta_partition_size ? meta_partition_size : DDCAT_DEFAULT_META_PART_SIZE;
    if (!ddcat_is_pow2_u32(mps) || mps < DDCAT_MIN_META_PART_SIZE || mps > DDCAT_MAX_META_PART_SIZE)
        return DDCAT_ERR_INVALID;
    cat->partition_size = partition_size;
    cat->meta_partition_size = mps;
    cat->max_resident_bytes = max_resident_bytes ? max_resident_bytes : DDCAT_DEFAULT_MAX_RESIDENT;
    if (cat->max_resident_bytes < partition_size)
        cat->max_resident_bytes = partition_size;
    cat->ring_default = ring_default ? ring_default : 4096u;
    cat->next_coll_id = 1u;
    const char* nm = (db_name && db_name_len > 0u) ? db_name : "test";
    size_t nl = (db_name && db_name_len > 0u) ? db_name_len : 4u;
    if (nl > DD_CAT_MAX_NAME || memchr(nm, '\0', nl) != NULL)
        return DDCAT_ERR_INVALID;
    cat->db_name = (char*)malloc(nl + 1u);
    if (!cat->db_name)
        return DDCAT_ERR_OOM;
    memcpy(cat->db_name, nm, nl);
    cat->db_name[nl] = '\0';
    cat->db_name_len = nl;

    if (!dir_path || !dir_path[0]) {
        cat->is_disk = 0u;
        return DDCAT_OK;
    }

    cat->dir_path = strdup(dir_path);
    if (!cat->dir_path) {
        free(cat->db_name);
        memset(cat, 0, sizeof(*cat));
        cat->lock_fd = -1;
        return DDCAT_ERR_OOM;
    }
    int rc = ddcat_sys_mkdir_p(cat->dir_path);
    if (rc != DDCAT_OK)
        goto fail;
    char lpath[PATH_MAX], cpath[PATH_MAX];
    rc = cat_build_path(cat->dir_path, "db.lock", lpath);
    if (rc != DDCAT_OK)
        goto fail;
    rc = cat_build_path(cat->dir_path, "db.mds", cpath);
    if (rc != DDCAT_OK)
        goto fail;
    // Acquire exclusive lock BEFORE checking or touching db.mds (never truncate a live locked DB)
    cat->lock_fd = open(lpath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (cat->lock_fd < 0) {
        rc = DDCAT_ERR_IO;
        goto fail;
    }
    rc = ddcat_sys_lock_fd(cat->lock_fd, 0);
    if (rc != DDCAT_OK)
        goto fail;
    struct stat exist;
    if (lstat(cpath, &exist) == 0) {
        rc = DDCAT_ERR_INVALID;
        goto fail;
    }
    cat->is_disk = 1u;
    cat->dirty = 1u;

    rc = cat_write_atomic(cat, NULL, 0u, 0, 0);
    if (rc != DDCAT_OK)
        goto fail;
    return DDCAT_OK;

fail:
    if (cat->lock_fd >= 0) {
        ddcat_sys_unlock_fd(cat->lock_fd);
        close(cat->lock_fd);
    }
    free(cat->dir_path);
    free(cat->db_name);
    memset(cat, 0, sizeof(*cat));
    cat->lock_fd = -1;
    return rc;
}

void dd_cat_colls_free(dd_cat_coll_t* colls, uint32_t ncoll)
{
    if (!colls)
        return;
    for (uint32_t i = 0u; i < ncoll; i++) {
        free(colls[i].name);
        free(colls[i].opts);
        if (colls[i].ix) {
            for (uint32_t j = 0u; j < colls[i].nix; j++)
                free(colls[i].ix[j].spec);
            free(colls[i].ix);
        }
        if (colls[i].vec) {
            for (uint32_t j = 0u; j < colls[i].nvec; j++)
                free(colls[i].vec[j].path);
            free(colls[i].vec);
        }
    }
    free(colls);
}

static int cat_verify_body(const uint8_t* buf, size_t len, uint32_t ncoll, uint32_t next_coll_id)
{
    if (ncoll == 0u)
        return len == 0u ? DDCAT_OK : DDCAT_ERR_CORRUPT;
    if (ncoll > DD_CAT_MAX_COLLS)
        return DDCAT_ERR_CORRUPT;
    typedef struct {
        uint32_t coll_id;
        uint32_t name_len;
        const uint8_t* name;
    } cat_seen_t;
    cat_seen_t seen_stk[32];
    cat_seen_t* seen = ncoll <= 32u ? seen_stk : (cat_seen_t*)malloc((size_t)ncoll * sizeof(*seen));
    if (!seen)
        return DDCAT_ERR_OOM;
    size_t pos = 0u;
    int rc = DDCAT_ERR_CORRUPT;
    for (uint32_t i = 0u; i < ncoll; i++) {
        if (len - pos < 32u)
            goto done;
        uint32_t coll_id = cat_rd32(buf + pos);
        uint32_t next_ix_id = cat_rd32(buf + pos + 4u);
        uint32_t next_vec_id = cat_rd32(buf + pos + 8u);
        uint32_t name_len = cat_rd32(buf + pos + 16u);
        uint32_t opts_len = cat_rd32(buf + pos + 20u);
        uint32_t nix = cat_rd32(buf + pos + 24u);
        uint32_t nvec = cat_rd32(buf + pos + 28u);
        pos += 32u;
        if (coll_id == 0u || coll_id >= next_coll_id || name_len == 0u || name_len > 200u
            || nix > DD_CAT_MAX_INDEXES || nvec > DD_CAT_MAX_VECS)
            goto done;
        if (name_len > len - pos || memchr(buf + pos, '\0', name_len) != NULL)
            goto done;
        const uint8_t* name = buf + pos;
        pos += name_len;
        for (uint32_t prev = 0u; prev < i; prev++) {
            if (seen[prev].coll_id == coll_id
                || (seen[prev].name_len == name_len && memcmp(seen[prev].name, name, name_len) == 0))
                goto done;
        }
        seen[i].coll_id = coll_id;
        seen[i].name_len = name_len;
        seen[i].name = name;
        if (opts_len > len - pos)
            goto done;
        if (opts_len > 0u) {
            dyn_bson_err be;
            if (dyn_bson_validate(buf + pos, opts_len, 200, &be) != 0)
                goto done;
            pos += opts_len;
        }
        uint32_t seen_ix[DD_CAT_MAX_INDEXES];
        for (uint32_t j = 0u; j < nix; j++) {
            if (len - pos < 8u)
                goto done;
            uint32_t ix_id = cat_rd32(buf + pos);
            uint32_t slen = cat_rd32(buf + pos + 4u);
            pos += 8u;
            if (ix_id == 0u || (next_ix_id != 0u && ix_id >= next_ix_id) || slen < 5u || slen > len - pos)
                goto done;
            for (uint32_t pj = 0u; pj < j; pj++)
                if (seen_ix[pj] == ix_id)
                    goto done;
            seen_ix[j] = ix_id;
            dyn_bson_err be;
            if (dyn_bson_validate(buf + pos, slen, 200, &be) != 0)
                goto done;
            pos += slen;
        }
        uint32_t seen_vec[DD_CAT_MAX_VECS];
        for (uint32_t j = 0u; j < nvec; j++) {
            if (len - pos < 12u)
                goto done;
            uint32_t vec_id = cat_rd32(buf + pos);
            uint32_t dim = cat_rd32(buf + pos + 4u);
            uint32_t plen = cat_rd32(buf + pos + 8u);
            pos += 12u;
            if (vec_id == 0u || (next_vec_id != 0u && vec_id >= next_vec_id) || dim == 0u || dim > 65536u
                || plen == 0u || plen > 1024u || plen > len - pos || memchr(buf + pos, '\0', plen) != NULL)
                goto done;
            for (uint32_t pj = 0u; pj < j; pj++)
                if (seen_vec[pj] == vec_id)
                    goto done;
            seen_vec[j] = vec_id;
            pos += plen;
        }
    }
    if (pos == len)
        rc = DDCAT_OK;
done:
    if (seen != seen_stk)
        free(seen);
    return rc;
}

static int cat_parse_body(const uint8_t* buf, size_t len, uint32_t ncoll, uint32_t next_coll_id,
    dd_cat_coll_t** out_colls)
{
    *out_colls = NULL;
    if (ncoll == 0u)
        return len == 0u ? DDCAT_OK : DDCAT_ERR_CORRUPT;
    if (ncoll > DD_CAT_MAX_COLLS)
        return DDCAT_ERR_CORRUPT;
    dd_cat_coll_t* colls = (dd_cat_coll_t*)calloc(ncoll, sizeof(*colls));
    if (!colls)
        return DDCAT_ERR_OOM;
    size_t pos = 0u;
    int rc = DDCAT_ERR_CORRUPT;
    for (uint32_t i = 0u; i < ncoll; i++) {
        if (len - pos < 32u)
            goto fail;
        dd_cat_coll_t* c = &colls[i];
        c->coll_id = cat_rd32(buf + pos);
        c->next_ix_id = cat_rd32(buf + pos + 4u);
        c->next_vec_id = cat_rd32(buf + pos + 8u);
        c->ring_cap = cat_rd32(buf + pos + 12u);
        c->name_len = cat_rd32(buf + pos + 16u);
        c->opts_len = cat_rd32(buf + pos + 20u);
        c->nix = cat_rd32(buf + pos + 24u);
        c->nvec = cat_rd32(buf + pos + 28u);
        pos += 32u;
        if (c->coll_id == 0u || c->coll_id >= next_coll_id || c->name_len == 0u || c->name_len > 200u
            || c->nix > DD_CAT_MAX_INDEXES || c->nvec > DD_CAT_MAX_VECS)
            goto fail;
        if (c->name_len > len - pos || memchr(buf + pos, '\0', c->name_len) != NULL)
            goto fail;
        c->name = (char*)malloc((size_t)c->name_len + 1u);
        if (!c->name) {
            rc = DDCAT_ERR_OOM;
            goto fail;
        }
        memcpy(c->name, buf + pos, c->name_len);
        c->name[c->name_len] = '\0';
        pos += c->name_len;
        for (uint32_t prev = 0u; prev < i; prev++) {
            if (colls[prev].coll_id == c->coll_id
                || (colls[prev].name_len == c->name_len && memcmp(colls[prev].name, c->name, c->name_len) == 0))
                goto fail;
        }
        if (c->opts_len > len - pos)
            goto fail;
        if (c->opts_len > 0u) {
            dyn_bson_err be;
            if (dyn_bson_validate(buf + pos, c->opts_len, 200, &be) != 0)
                goto fail;
            c->opts = (uint8_t*)malloc(c->opts_len);
            if (!c->opts) {
                rc = DDCAT_ERR_OOM;
                goto fail;
            }
            memcpy(c->opts, buf + pos, c->opts_len);
            pos += c->opts_len;
        }
        if (c->nix > 0u) {
            c->ix = (dd_cat_ix_t*)calloc(c->nix, sizeof(*c->ix));
            if (!c->ix) {
                rc = DDCAT_ERR_OOM;
                goto fail;
            }
            for (uint32_t j = 0u; j < c->nix; j++) {
                if (len - pos < 8u)
                    goto fail;
                uint32_t ix_id = cat_rd32(buf + pos);
                uint32_t slen = cat_rd32(buf + pos + 4u);
                pos += 8u;
                if (ix_id == 0u || (c->next_ix_id != 0u && ix_id >= c->next_ix_id) || slen < 5u || slen > len - pos)
                    goto fail;
                for (uint32_t pj = 0u; pj < j; pj++)
                    if (c->ix[pj].ix_id == ix_id)
                        goto fail;
                dyn_bson_err be;
                if (dyn_bson_validate(buf + pos, slen, 200, &be) != 0)
                    goto fail;
                c->ix[j].ix_id = ix_id;
                c->ix[j].spec_len = slen;
                c->ix[j].spec = (uint8_t*)malloc(slen);
                if (!c->ix[j].spec) {
                    rc = DDCAT_ERR_OOM;
                    goto fail;
                }
                memcpy(c->ix[j].spec, buf + pos, slen);
                pos += slen;
            }
        }
        if (c->nvec > 0u) {
            c->vec = (dd_cat_vec_t*)calloc(c->nvec, sizeof(*c->vec));
            if (!c->vec) {
                rc = DDCAT_ERR_OOM;
                goto fail;
            }
            for (uint32_t j = 0u; j < c->nvec; j++) {
                if (len - pos < 12u)
                    goto fail;
                uint32_t vec_id = cat_rd32(buf + pos);
                uint32_t dim = cat_rd32(buf + pos + 4u);
                uint32_t plen = cat_rd32(buf + pos + 8u);
                pos += 12u;
                if (vec_id == 0u || (c->next_vec_id != 0u && vec_id >= c->next_vec_id) || dim == 0u || dim > 65536u
                    || plen == 0u || plen > 1024u || plen > len - pos || memchr(buf + pos, '\0', plen) != NULL)
                    goto fail;
                for (uint32_t pj = 0u; pj < j; pj++)
                    if (c->vec[pj].vec_id == vec_id)
                        goto fail;
                c->vec[j].vec_id = vec_id;
                c->vec[j].dim = dim;
                c->vec[j].path_len = plen;
                c->vec[j].path = (char*)malloc((size_t)plen + 1u);
                if (!c->vec[j].path) {
                    rc = DDCAT_ERR_OOM;
                    goto fail;
                }
                memcpy(c->vec[j].path, buf + pos, plen);
                c->vec[j].path[plen] = '\0';
                pos += plen;
            }
        }
    }
    if (pos != len)
        goto fail;
    *out_colls = colls;
    return DDCAT_OK;

fail:
    dd_cat_colls_free(colls, ncoll);
    return rc;
}

static int cat_read_and_parse(const char* cpath, uint32_t expect_part_size, uint32_t expect_meta_part_size,
    int check_dirty, dd_cat_hdr_t* out_hdr, dd_cat_coll_t** out_colls)
{
    if (out_colls)
        *out_colls = NULL;
    int fd = open(cpath, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return (errno == ENOENT) ? DDCAT_ERR_NOTFOUND : DDCAT_ERR_IO;

    struct stat st;
    int rc = DDCAT_OK;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < (off_t)DDCAT_PAGE_SIZE
        || ((uint64_t)st.st_size & (DDCAT_PAGE_SIZE - 1u)) != 0u || (uint64_t)st.st_size > (64ull * 1024ull * 1024ull)) {
        close(fd);
        return DDCAT_ERR_CORRUPT;
    }

    size_t fsz = (size_t)st.st_size;
    void* mb = mmap(NULL, fsz, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (mb == MAP_FAILED)
        return DDCAT_ERR_IO;

    dd_cat_hdr_t hdr;
    memcpy(&hdr, mb, sizeof(hdr));
    if (memcmp(hdr.magic, DD_CAT_MAGIC, 8) != 0 || hdr.format_version != DD_CAT_VERSION
        || hdr.endian_tag != DDCAT_ENDIAN_TAG || cat_hdr_crc(&hdr) != hdr.hdr_crc32c) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_CORRUPT;
    }
    if (check_dirty && (hdr.flags & DD_CAT_DIRTY) != 0u) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_DIRTY;
    }
    if (!ddcat_is_pow2_u32(hdr.partition_size) || hdr.partition_size < DDCAT_MIN_PART_SIZE
        || hdr.partition_size > DDCAT_MAX_PART_SIZE) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_CORRUPT;
    }
    uint32_t hmps = hdr.meta_partition_size ? hdr.meta_partition_size : DDCAT_DEFAULT_META_PART_SIZE;
    if (!ddcat_is_pow2_u32(hmps) || hmps < DDCAT_MIN_META_PART_SIZE || hmps > DDCAT_MAX_META_PART_SIZE) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_CORRUPT;
    }
    if (expect_part_size != 0u && expect_part_size != hdr.partition_size) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_INVALID;
    }
    if (expect_meta_part_size != 0u && expect_meta_part_size != hmps) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_INVALID;
    }
    if (hdr.name_len == 0u || hdr.name_len > DD_CAT_MAX_NAME || hdr.ncoll > DD_CAT_MAX_COLLS
        || memchr(hdr.db_name, '\0', hdr.name_len) != NULL) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_CORRUPT;
    }

    size_t tail_len = fsz - DDCAT_PAGE_SIZE;
    if (hdr.body_bytes > tail_len) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_CORRUPT;
    }
    const uint8_t* tail = tail_len > 0u ? ((const uint8_t*)mb + DDCAT_PAGE_SIZE) : NULL;
    uint32_t bcrc = ddcat_crc32c(tail, tail_len);
    if (bcrc != hdr.body_crc32c) {
        (void)munmap(mb, fsz);
        return DDCAT_ERR_CORRUPT;
    }
    uint32_t ncid = hdr.next_coll_id ? hdr.next_coll_id : 1u;
    dd_cat_coll_t* colls = NULL;
    if (out_colls)
        rc = cat_parse_body(tail, hdr.body_bytes, hdr.ncoll, ncid, &colls);
    else
        rc = cat_verify_body(tail, hdr.body_bytes, hdr.ncoll, ncid);
    (void)munmap(mb, fsz);
    if (rc != DDCAT_OK)
        return rc;
    if (out_hdr)
        *out_hdr = hdr;
    if (out_colls)
        *out_colls = colls;
    return DDCAT_OK;
}

int dd_cat_open(dd_catalog_t* cat, const char* dir_path, uint32_t expect_part_size, uint32_t expect_meta_part_size,
    uint64_t max_resident_bytes, int read_only, dd_cat_coll_t** out_colls, uint32_t* out_ncoll)
{
    memset(cat, 0, sizeof(*cat));
    cat->lock_fd = -1;
    if (out_colls)
        *out_colls = NULL;
    if (out_ncoll)
        *out_ncoll = 0u;
    if (!dir_path || !dir_path[0])
        return DDCAT_ERR_INVALID;

    cat->dir_path = strdup(dir_path);
    if (!cat->dir_path)
        return DDCAT_ERR_OOM;

    char lpath[PATH_MAX], cpath[PATH_MAX];
    int rc = cat_build_path(cat->dir_path, "db.lock", lpath);
    if (rc != DDCAT_OK)
        goto fail;
    rc = cat_build_path(cat->dir_path, "db.mds", cpath);
    if (rc != DDCAT_OK)
        goto fail;

    // Verify db.mds exists before opening/creating lock file
    struct stat cst;
    if (stat(cpath, &cst) != 0) {
        rc = (errno == ENOENT) ? DDCAT_ERR_NOTFOUND : DDCAT_ERR_IO;
        goto fail;
    }
    cat->lock_fd = open(lpath, (read_only ? O_RDONLY : (O_RDWR | O_CREAT)) | O_CLOEXEC, 0644);
    if (cat->lock_fd < 0 && read_only && errno == ENOENT)
        cat->lock_fd = open(cpath, O_RDONLY | O_CLOEXEC);
    if (cat->lock_fd < 0) {
        rc = (errno == ENOENT) ? DDCAT_ERR_NOTFOUND : DDCAT_ERR_IO;
        goto fail;
    }
    rc = ddcat_sys_lock_fd(cat->lock_fd, read_only);
    if (rc != DDCAT_OK)
        goto fail;

    dd_cat_hdr_t hdr;
    dd_cat_coll_t* colls = NULL;
    rc = cat_read_and_parse(cpath, expect_part_size, expect_meta_part_size, 1, &hdr, &colls);
    if (rc != DDCAT_OK)
        goto fail;

    cat->db_name = (char*)malloc((size_t)hdr.name_len + 1u);
    if (!cat->db_name) {
        dd_cat_colls_free(colls, hdr.ncoll);
        rc = DDCAT_ERR_OOM;
        goto fail;
    }
    memcpy(cat->db_name, hdr.db_name, hdr.name_len);
    cat->db_name[hdr.name_len] = '\0';
    cat->db_name_len = hdr.name_len;

    cat->is_disk = 1u;
    cat->read_only = read_only ? 1u : 0u;
    cat->dirty = 0u;
    cat->partition_size = hdr.partition_size;
    cat->meta_partition_size = hdr.meta_partition_size ? hdr.meta_partition_size : DDCAT_DEFAULT_META_PART_SIZE;
    cat->max_resident_bytes = max_resident_bytes ? max_resident_bytes : hdr.max_resident_bytes;
    if (cat->max_resident_bytes < cat->partition_size)
        cat->max_resident_bytes = cat->partition_size;
    cat->ring_default = hdr.ring_default ? hdr.ring_default : 4096u;
    cat->next_coll_id = hdr.next_coll_id ? hdr.next_coll_id : 1u;
    cat->clean_gen = hdr.clean_gen;

    if (out_colls)
        *out_colls = colls;
    else
        dd_cat_colls_free(colls, hdr.ncoll);
    if (out_ncoll)
        *out_ncoll = hdr.ncoll;
    return DDCAT_OK;

fail:
    if (cat->lock_fd >= 0) {
        ddcat_sys_unlock_fd(cat->lock_fd);
        close(cat->lock_fd);
    }
    free(cat->dir_path);
    free(cat->db_name);
    memset(cat, 0, sizeof(*cat));
    cat->lock_fd = -1;
    return rc;
}

int dd_cat_set_name(dd_catalog_t* cat, const char* name, size_t len)
{
    if (!cat || !name || len == 0u || len > DD_CAT_MAX_NAME || memchr(name, '\0', len) != NULL)
        return DDCAT_ERR_INVALID;
    char* copy = (char*)malloc(len + 1u);
    if (!copy)
        return DDCAT_ERR_OOM;
    memcpy(copy, name, len);
    copy[len] = '\0';
    free(cat->db_name);
    cat->db_name = copy;
    cat->db_name_len = len;
    return DDCAT_OK;
}

int dd_cat_mark_dirty(dd_catalog_t* cat)
{
    if (!cat || !cat->is_disk)
        return DDCAT_OK;
    if (cat->read_only)
        return DDCAT_ERR_RDONLY;
    if (cat->dirty)
        return DDCAT_OK;
    char cpath[PATH_MAX];
    int rc = cat_build_path(cat->dir_path, "db.mds", cpath);
    if (rc != DDCAT_OK)
        return rc;
    int fd = open(cpath, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return DDCAT_ERR_IO;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)DDCAT_PAGE_SIZE) {
        close(fd);
        return DDCAT_ERR_CORRUPT;
    }
    void* mb = mmap(NULL, DDCAT_PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (mb == MAP_FAILED)
        return DDCAT_ERR_IO;
    dd_cat_hdr_t hdr;
    memcpy(&hdr, mb, sizeof(hdr));
    hdr.flags |= DD_CAT_DIRTY;
    hdr.hdr_crc32c = cat_hdr_crc(&hdr);
    memcpy(mb, &hdr, sizeof(hdr));
    (void)munmap(mb, DDCAT_PAGE_SIZE);
    cat->dirty = 1u;
    return DDCAT_OK;
}

int dd_cat_write(dd_catalog_t* cat, const dd_cat_coll_t* colls, uint32_t ncoll, int clear_dirty, int persist_mode)
{
    if (!cat || !cat->is_disk)
        return DDCAT_OK;
    if (cat->read_only)
        return DDCAT_ERR_RDONLY;
    int rc = cat_write_atomic(cat, colls, ncoll, clear_dirty, persist_mode);
    if (rc != DDCAT_OK)
        return rc;
    cat->dirty = clear_dirty ? 0u : 1u;
    if (persist_mode > 0)
        cat->persist_count++;
    return DDCAT_OK;
}

int dd_cat_verify(const dd_catalog_t* cat)
{
    if (!cat || !cat->is_disk || !cat->dir_path)
        return DDCAT_OK;
    char cpath[PATH_MAX];
    int rc = cat_build_path(cat->dir_path, "db.mds", cpath);
    if (rc != DDCAT_OK)
        return rc;
    return cat_read_and_parse(cpath, cat->partition_size, cat->meta_partition_size, 0, NULL, NULL);
}

void dd_cat_close(dd_catalog_t* cat)
{
    if (!cat)
        return;
    if (cat->lock_fd >= 0) {
        ddcat_sys_unlock_fd(cat->lock_fd);
        close(cat->lock_fd);
        cat->lock_fd = -1;
    }
    free(cat->dir_path);
    free(cat->db_name);
    memset(cat, 0, sizeof(*cat));
    cat->lock_fd = -1;
}

static int rmdir_rec(const char* path, int depth)
{
    if (depth > 4)
        return DDCAT_ERR_INVALID;
    struct stat root_st;
    if (lstat(path, &root_st) != 0)
        return (errno == ENOENT) ? DDCAT_OK : DDCAT_ERR_IO;
    if (S_ISLNK(root_st.st_mode))
        return (unlink(path) == 0 || errno == ENOENT) ? DDCAT_OK : DDCAT_ERR_IO;
    if (!S_ISDIR(root_st.st_mode))
        return (unlink(path) == 0 || errno == ENOENT) ? DDCAT_OK : DDCAT_ERR_IO;

    DIR* d = opendir(path);
    if (!d)
        return (errno == ENOENT) ? DDCAT_OK : DDCAT_ERR_IO;
    struct dirent* ent;
    int rc = DDCAT_OK;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        char child[PATH_MAX];
        int n = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) {
            rc = DDCAT_ERR_INVALID;
            break;
        }
        struct stat st;
        if (lstat(child, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode))
            rc = rmdir_rec(child, depth + 1);
        else if (unlink(child) != 0 && errno != ENOENT)
            rc = DDCAT_ERR_IO;
        if (rc != DDCAT_OK)
            break;
    }
    closedir(d);
    if (rc == DDCAT_OK && rmdir(path) != 0 && errno != ENOENT)
        rc = DDCAT_ERR_IO;
    return rc;
}

int dd_rmdir_rf(const char* path)
{
    if (!path || !path[0])
        return DDCAT_OK;
    return rmdir_rec(path, 0);
}
