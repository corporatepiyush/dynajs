#include "dd-docstore.h"
#include "dd-catalog.h"
#include "dd-ds-sys.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static inline uint32_t ds_align4(uint32_t x)
{
    return (x + 3u) & ~3u;
}

static inline dd_ds_smeta_t* ds_smeta(dd_docstore_t* ds)
{
    return (dd_ds_smeta_t*)ddds_store_smeta(ds->st);
}

static inline const dd_ds_smeta_t* ds_smeta_const(const dd_docstore_t* ds)
{
    return (const dd_ds_smeta_t*)ddds_store_smeta_const(ds->st);
}

static inline uint16_t ds_key_hash16(const char* k, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0u; i < n; i++)
        h = (h ^ (uint8_t)k[i]) * 16777619u;
    return (uint16_t)(h ^ (h >> 16));
}

static int ds_large_path(const char* dir_path, uint32_t large_id, char out[PATH_MAX])
{
    int n = snprintf(out, PATH_MAX, "%s/large_%u.mds", dir_path, large_id);
    return (n > 0 && (size_t)n < PATH_MAX) ? DDDS_OK : DDDS_ERR_INVALID;
}

static uint32_t ds_large_hdr_crc(const dd_large_hdr_t* h)
{
    return ddds_crc32c(h, offsetof(dd_large_hdr_t, hdr_crc32c));
}

static inline uint32_t ds_div_l2(const dd_docstore_t* ds, uint32_t docno)
{
#if defined(__SIZEOF_INT128__)
    return (uint32_t)(((__uint128_t)docno * ds->l2_inv) >> 64);
#else
    return docno / ds->l2_cap;
#endif
}

static int ds_part_alloc_locked(dd_docstore_t* ds, uint32_t flags, uint32_t* out_pid)
{
    int rc;
    if (ds->async_pins > 0u)
        pthread_rwlock_wrlock(&ds->rt_rwlock);
    rc = ddds_part_alloc(ds->st, flags, out_pid);
    if (ds->async_pins > 0u)
        pthread_rwlock_unlock(&ds->rt_rwlock);
    return rc;
}

static int ds_part_free_or_retire(dd_docstore_t* ds, uint32_t pid)
{
    if (ds->async_pins == 0u)
        return ddds_part_free(ds->st, pid);
    if (ds->nret_parts == ds->capret_parts) {
        uint32_t nc = ds->capret_parts ? ds->capret_parts * 2u : 16u;
        uint32_t* np = (uint32_t*)realloc(ds->retired_parts, (size_t)nc * sizeof(*np));
        if (!np)
            return DDDS_ERR_OOM;
        ds->retired_parts = np;
        ds->capret_parts = nc;
    }
    ds->retired_parts[ds->nret_parts++] = pid;
    return DDDS_OK;
}

static void ds_large_ent_release_mem(dd_large_ent_t* e)
{
    if (!e)
        return;
    if (e->map_base) {
        if ((e->flags & 1u) != 0u)
            munmap(e->map_base, e->map_len);
        else
            free(e->map_base);
    }
    if (e->fd >= 0)
        close(e->fd);
    e->map_base = NULL;
    e->ptr = NULL;
    e->map_len = 0u;
    e->fd = -1;
}

static dd_large_ent_t* ds_large_find(dd_docstore_t* ds, uint32_t large_id, uint32_t* out_idx)
{
    for (uint32_t i = 0u; i < ds->nlarge; i++) {
        if (ds->large[i].large_id == large_id) {
            if (out_idx)
                *out_idx = i;
            return &ds->large[i];
        }
    }
    return NULL;
}

static int ds_large_put(dd_docstore_t* ds, uint32_t docno, const uint8_t* bson, uint32_t len, uint32_t* out_id)
{
    dd_ds_smeta_t* sm = ds_smeta(ds);
    if (sm->next_large_id >= (uint64_t)UINT32_MAX - 1u)
        return DDDS_ERR_FULL;
    uint32_t lid = (uint32_t)(sm->next_large_id + 1u);
    dd_large_ent_t ent;
    memset(&ent, 0, sizeof(ent));
    ent.large_id = lid;
    ent.docno = docno;
    ent.bson_len = len;
    ent.fd = -1;

    if (ds->is_disk) {
        char lpath[PATH_MAX];
        int rc = ds_large_path(ds->dir_path, lid, lpath);
        if (rc != DDDS_OK)
            return rc;
        int fd = open(lpath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd < 0)
            return DDDS_ERR_IO;
        dd_large_hdr_t hdr;
        memset(&hdr, 0, sizeof(hdr));
        hdr.magic = DD_LARGE_MAGIC;
        hdr.version = 1u;
        hdr.large_id = lid;
        hdr.docno = docno;
        hdr.bson_len = len;
        hdr.data_crc32c = ddds_crc32c(bson, len);
        hdr.hdr_crc32c = ds_large_hdr_crc(&hdr);
        size_t total = sizeof(hdr) + (size_t)len;
        rc = ddds_sys_prealloc_extend(fd, 0u, total);
        if (rc != DDDS_OK) {
            close(fd);
            (void)unlink(lpath);
            return rc;
        }
        // Pure-mmap write directly into page cache, then downgrade to PROT_READ (zero pwrite)
        void* mb = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mb == MAP_FAILED) {
            close(fd);
            (void)unlink(lpath);
            return DDDS_ERR_IO;
        }
        memcpy(mb, &hdr, sizeof(hdr));
        memcpy((uint8_t*)mb + sizeof(hdr), bson, len);
        (void)mprotect(mb, total, PROT_READ);
        (void)madvise(mb, total, MADV_RANDOM);
        ent.fd = fd;
        ent.map_base = mb;
        ent.map_len = total;
        ent.ptr = (uint8_t*)mb + sizeof(hdr);
        // is_mmap | dirty_disk
        ent.flags = 1u | 2u;
    } else {
        if (len > 65536u) {
            void* mb = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (mb == MAP_FAILED)
                return DDDS_ERR_OOM;
            (void)madvise(mb, len, MADV_RANDOM);
            memcpy(mb, bson, len);
            ent.map_base = mb;
            ent.map_len = len;
            ent.ptr = (uint8_t*)mb;
            ent.flags = 1u;
        } else {
            uint8_t* buf = (uint8_t*)malloc(len);
            if (!buf)
                return DDDS_ERR_OOM;
            memcpy(buf, bson, len);
            ent.map_base = buf;
            ent.map_len = len;
            ent.ptr = buf;
            ent.flags = 0u;
        }
    }

    if (ds->async_pins > 0u)
        pthread_rwlock_wrlock(&ds->rt_rwlock);
    if (ds->nlarge == ds->caplarge) {
        uint32_t nc = ds->caplarge ? ds->caplarge * 2u : 8u;
        dd_large_ent_t* nl = (dd_large_ent_t*)realloc(ds->large, (size_t)nc * sizeof(*nl));
        if (!nl) {
            if (ds->async_pins > 0u)
                pthread_rwlock_unlock(&ds->rt_rwlock);
            ds_large_ent_release_mem(&ent);
            if (ds->is_disk) {
                char lpath[PATH_MAX];
                if (ds_large_path(ds->dir_path, lid, lpath) == DDDS_OK)
                    (void)unlink(lpath);
            }
            return DDDS_ERR_OOM;
        }
        ds->large = nl;
        ds->caplarge = nc;
    }
    ds->large[ds->nlarge++] = ent;
    if (ds->async_pins > 0u)
        pthread_rwlock_unlock(&ds->rt_rwlock);

    sm->next_large_id = lid;
    sm->large_count++;
    sm->large_bytes += len;
    ddds_store_mark_meta_dirty(ds->st);
    *out_id = lid;
    return DDDS_OK;
}

static void ds_large_delete_now(dd_docstore_t* ds, uint32_t large_id)
{
    uint32_t idx = 0u;
    dd_large_ent_t* e = ds_large_find(ds, large_id, &idx);
    if (!e)
        return;
    ds_large_ent_release_mem(e);
    if (ds->is_disk) {
        char lpath[PATH_MAX];
        if (ds_large_path(ds->dir_path, large_id, lpath) == DDDS_OK)
            (void)unlink(lpath);
    }
    ds->large[idx] = ds->large[--ds->nlarge];
}

static int ds_large_remove(dd_docstore_t* ds, uint32_t large_id)
{
    dd_ds_smeta_t* sm = ds_smeta(ds);
    uint32_t idx = 0u;
    dd_large_ent_t* e = ds_large_find(ds, large_id, &idx);
    if (!e)
        return DDDS_OK;
    uint32_t blen = e->bson_len;
    if (sm->large_count > 0u)
        sm->large_count--;
    if (sm->large_bytes >= blen)
        sm->large_bytes -= blen;
    else
        sm->large_bytes = 0u;
    ddds_store_mark_meta_dirty(ds->st);

    if (ds->async_pins == 0u) {
        ds_large_delete_now(ds, large_id);
        return DDDS_OK;
    }
    // Mark retired for deferred cleanup once async_pins reaches 0
    e->flags |= 4u;
    if (ds->nret_large == ds->capret_large) {
        uint32_t nc = ds->capret_large ? ds->capret_large * 2u : 8u;
        uint32_t* nl = (uint32_t*)realloc(ds->retired_large, (size_t)nc * sizeof(*nl));
        if (!nl)
            return DDDS_ERR_OOM;
        ds->retired_large = nl;
        ds->capret_large = nc;
    }
    ds->retired_large[ds->nret_large++] = large_id;
    return DDDS_OK;
}

static int ds_large_load_one(dd_docstore_t* ds, uint32_t large_id, uint32_t expect_docno)
{
    if (!ds->is_disk)
        return DDDS_ERR_CORRUPT;
    char lpath[PATH_MAX];
    int rc = ds_large_path(ds->dir_path, large_id, lpath);
    if (rc != DDDS_OK)
        return rc;
    int fd = open(lpath, (ds->read_only ? O_RDONLY : O_RDWR) | O_CLOEXEC);
    if (fd < 0)
        return DDDS_ERR_CORRUPT;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < (off_t)sizeof(dd_large_hdr_t) + 5
        || (uint64_t)st.st_size > (uint64_t)sizeof(dd_large_hdr_t) + (16ull * 1024ull * 1024ull)) {
        close(fd);
        return DDDS_ERR_CORRUPT;
    }
    size_t total = (size_t)st.st_size;
    void* mb = mmap(NULL, total, PROT_READ, MAP_SHARED, fd, 0);
    if (mb == MAP_FAILED) {
        close(fd);
        return DDDS_ERR_IO;
    }
    (void)madvise(mb, total, MADV_RANDOM);
    dd_large_hdr_t hdr;
    memcpy(&hdr, mb, sizeof(hdr));
    if (hdr.magic != DD_LARGE_MAGIC || hdr.version != 1u || hdr.large_id != large_id || hdr.docno != expect_docno
        || hdr.bson_len < 5u || (uint64_t)st.st_size != sizeof(hdr) + (uint64_t)hdr.bson_len
        || ds_large_hdr_crc(&hdr) != hdr.hdr_crc32c) {
        munmap(mb, total);
        close(fd);
        return DDDS_ERR_CORRUPT;
    }
    const uint8_t* bson = (const uint8_t*)mb + sizeof(hdr);
    dyn_bson_err be;
    if (ddds_crc32c(bson, hdr.bson_len) != hdr.data_crc32c || dyn_bson_rd32(bson) != hdr.bson_len
        || dyn_bson_validate(bson, hdr.bson_len, 200, &be) != 0) {
        munmap(mb, total);
        close(fd);
        return DDDS_ERR_CORRUPT;
    }
    if (ds->nlarge == ds->caplarge) {
        uint32_t nc = ds->caplarge ? ds->caplarge * 2u : 8u;
        dd_large_ent_t* nl = (dd_large_ent_t*)realloc(ds->large, (size_t)nc * sizeof(*nl));
        if (!nl) {
            munmap(mb, total);
            close(fd);
            return DDDS_ERR_OOM;
        }
        ds->large = nl;
        ds->caplarge = nc;
    }
    dd_large_ent_t* ent = &ds->large[ds->nlarge++];
    ent->large_id = large_id;
    ent->docno = expect_docno;
    ent->bson_len = hdr.bson_len;
    ent->flags = 1u;
    ent->map_base = mb;
    ent->map_len = total;
    ent->ptr = (uint8_t*)mb + sizeof(hdr);
    ent->fd = fd;
    return DDDS_OK;
}

static int ds_ensure_l2_cache(dd_docstore_t* ds, uint32_t l2_idx)
{
    if (l2_idx < ds->l2_parts_cap)
        return DDDS_OK;
    uint32_t nc = ds->l2_parts_cap ? ds->l2_parts_cap : 16u;
    while (nc <= l2_idx) {
        if (nc > UINT32_MAX / 2u)
            return DDDS_ERR_OOM;
        nc *= 2u;
    }
    if (ds->async_pins > 0u)
        pthread_rwlock_wrlock(&ds->rt_rwlock);
    uint32_t* np = (uint32_t*)realloc(ds->l2_parts, (size_t)nc * sizeof(*np));
    if (!np) {
        if (ds->async_pins > 0u)
            pthread_rwlock_unlock(&ds->rt_rwlock);
        return DDDS_ERR_OOM;
    }
    memset(np + ds->l2_parts_cap, 0, (size_t)(nc - ds->l2_parts_cap) * sizeof(*np));
    ds->l2_parts = np;
    ds->l2_parts_cap = nc;
    if (ds->async_pins > 0u)
        pthread_rwlock_unlock(&ds->rt_rwlock);
    return DDDS_OK;
}

static int ds_rebuild_l2_cache(dd_docstore_t* ds)
{
    const dd_ds_smeta_t* sm = ds_smeta_const(ds);
    uint32_t l1_cap = ds->l1_cap;
    for (uint32_t r = 0u; r < DD_DS_L1_ROOTS; r++) {
        uint32_t l1_p1 = sm->l1_roots[r];
        if (l1_p1 == 0u)
            continue;
        const void* ptr = NULL;
        int rc = ddds_part_acquire_ro(ds->st, l1_p1 - 1u, &ptr);
        if (rc != DDDS_OK)
            return rc;
        const dd_dir_hdr_t* dh = (const dd_dir_hdr_t*)ptr;
        if (dh->magic != DD_DIR_MAGIC || dh->level != 1u) {
            ddds_part_release_ro(ds->st, l1_p1 - 1u);
            return DDDS_ERR_CORRUPT;
        }
        const uint32_t* l2_arr = (const uint32_t*)(const void*)((const uint8_t*)ptr + sizeof(dd_dir_hdr_t));
        const ddds_part_entry_t* pe = ddds_store_part_entry_const(ds->st, l1_p1 - 1u);
        uint32_t scan_lim = l1_cap;
        if (pe && pe->used_bytes >= sizeof(dd_dir_hdr_t) && pe->used_bytes < ds->part_size) {
            uint32_t ulim = (pe->used_bytes - (uint32_t)sizeof(dd_dir_hdr_t)) / (uint32_t)sizeof(uint32_t);
            if (ulim < scan_lim)
                scan_lim = ulim;
        }
        uint32_t target = dh->count;
        uint32_t seen = 0u;
        for (uint32_t i = 0u; i < scan_lim && seen < target; i++) {
            if (l2_arr[i] == 0u)
                continue;
            seen++;
            uint32_t l2_idx = r * l1_cap + i;
            rc = ds_ensure_l2_cache(ds, l2_idx);
            if (rc != DDDS_OK) {
                ddds_part_release_ro(ds->st, l1_p1 - 1u);
                return rc;
            }
            ds->l2_parts[l2_idx] = l2_arr[i];
        }
        ddds_part_release_ro(ds->st, l1_p1 - 1u);
        if (seen != target)
            return DDDS_ERR_CORRUPT;
    }
    return DDDS_OK;
}

static int ds_ensure_l2_part(dd_docstore_t* ds, uint32_t docno, uint32_t* out_l2_pid, uint32_t* out_l2_slot)
{
    uint32_t l2_idx = ds_div_l2(ds, docno);
    uint32_t l2_slot = docno - l2_idx * ds->l2_cap;
    *out_l2_slot = l2_slot;
    if (l2_idx < ds->l2_parts_cap && ds->l2_parts[l2_idx] != 0u) {
        *out_l2_pid = ds->l2_parts[l2_idx] - 1u;
        return DDDS_OK;
    }
    uint32_t r = l2_idx / ds->l1_cap;
    uint32_t l1_slot = l2_idx % ds->l1_cap;
    if (r >= DD_DS_L1_ROOTS)
        return DDDS_ERR_FULL;
    int rc = ds_ensure_l2_cache(ds, l2_idx);
    if (rc != DDDS_OK)
        return rc;

    dd_ds_smeta_t* sm = ds_smeta(ds);
    uint32_t l1_p1 = sm->l1_roots[r];
    if (l1_p1 == 0u) {
        uint32_t l1_pid = 0u;
        rc = ds_part_alloc_locked(ds, DDDS_PART_ACTIVE, &l1_pid);
        if (rc != DDDS_OK)
            return rc;
        void* ptr = NULL;
        rc = ddds_part_acquire_rw(ds->st, l1_pid, &ptr);
        if (rc != DDDS_OK) {
            (void)ds_part_free_or_retire(ds, l1_pid);
            return rc;
        }
        dd_dir_hdr_t* dh = (dd_dir_hdr_t*)ptr;
        dh->magic = DD_DIR_MAGIC;
        dh->level = 1u;
        dh->count = 0u;
        ddds_part_set_used(ds->st, l1_pid, (uint32_t)sizeof(dd_dir_hdr_t));
        ddds_part_release_rw(ds->st, l1_pid, 1);
        l1_p1 = l1_pid + 1u;
        sm->l1_roots[r] = l1_p1;
        ddds_store_mark_meta_dirty(ds->st);
    }

    uint32_t l2_pid = 0u;
    rc = ds_part_alloc_locked(ds, DDDS_PART_ACTIVE, &l2_pid);
    if (rc != DDDS_OK)
        return rc;
    void* l2_ptr = NULL;
    rc = ddds_part_acquire_rw(ds->st, l2_pid, &l2_ptr);
    if (rc != DDDS_OK) {
        (void)ds_part_free_or_retire(ds, l2_pid);
        return rc;
    }
    dd_dir_hdr_t* dh2 = (dd_dir_hdr_t*)l2_ptr;
    dh2->magic = DD_DIR_MAGIC;
    dh2->level = 2u;
    dh2->count = 0u;
    ddds_part_set_used(ds->st, l2_pid, (uint32_t)sizeof(dd_dir_hdr_t));
    ddds_part_release_rw(ds->st, l2_pid, 1);

    void* l1_ptr = NULL;
    rc = ddds_part_acquire_rw(ds->st, l1_p1 - 1u, &l1_ptr);
    if (rc != DDDS_OK) {
        (void)ds_part_free_or_retire(ds, l2_pid);
        return rc;
    }
    uint32_t* l2_arr = (uint32_t*)(void*)((uint8_t*)l1_ptr + sizeof(dd_dir_hdr_t));
    l2_arr[l1_slot] = l2_pid + 1u;
    ((dd_dir_hdr_t*)l1_ptr)->count++;
    ddds_part_set_used(ds->st, l1_p1 - 1u, (uint32_t)sizeof(dd_dir_hdr_t) + (l1_slot + 1u) * (uint32_t)sizeof(uint32_t));
    ddds_part_release_rw(ds->st, l1_p1 - 1u, 1);

    ds->l2_parts[l2_idx] = l2_pid + 1u;
    *out_l2_pid = l2_pid;
    return DDDS_OK;
}

static int ds_read_slot(dd_docstore_t* ds, uint32_t docno, dd_slot_t* out)
{
    uint32_t l2_idx = ds_div_l2(ds, docno);
    uint32_t l2_slot = docno - l2_idx * ds->l2_cap;
    if (l2_idx >= ds->l2_parts_cap || ds->l2_parts[l2_idx] == 0u) {
        out->p1 = 0u;
        out->off = UINT32_MAX;
        return DDDS_OK;
    }
    uint32_t l2_pid = ds->l2_parts[l2_idx] - 1u;
    const void* ptr = NULL;
    int rc = ddds_part_acquire_ro(ds->st, l2_pid, &ptr);
    if (rc != DDDS_OK)
        return rc;
    const dd_slot_t* slots = (const dd_slot_t*)(const void*)((const uint8_t*)ptr + sizeof(dd_dir_hdr_t));
    *out = slots[l2_slot];
    ddds_part_release_ro(ds->st, l2_pid);
    return DDDS_OK;
}

static int ds_write_slot(dd_docstore_t* ds, uint32_t docno, dd_slot_t val)
{
    uint32_t l2_pid = 0u, l2_slot = 0u;
    int rc = ds_ensure_l2_part(ds, docno, &l2_pid, &l2_slot);
    if (rc != DDDS_OK)
        return rc;
    void* ptr = NULL;
    rc = ddds_part_acquire_rw(ds->st, l2_pid, &ptr);
    if (rc != DDDS_OK)
        return rc;
    dd_slot_t* slots = (dd_slot_t*)(void*)((uint8_t*)ptr + sizeof(dd_dir_hdr_t));
    slots[l2_slot] = val;
    ddds_part_set_used(ds->st, l2_pid, (uint32_t)sizeof(dd_dir_hdr_t) + (l2_slot + 1u) * (uint32_t)sizeof(dd_slot_t));
    ddds_part_release_rw(ds->st, l2_pid, 1);
    return DDDS_OK;
}

static void ds_sort_fidx(dd_fidx_ent_t* a, uint32_t n)
{
    for (uint32_t i = 1u; i < n; i++) {
        dd_fidx_ent_t key = a[i];
        uint32_t j = i;
        while (j > 0u && a[j - 1u].hash16 > key.hash16) {
            a[j] = a[j - 1u];
            j--;
        }
        a[j] = key;
    }
}

// Compute compact wide-doc field index if doc has >= DD_FIDX_MIN_FIELDS top-level fields
static uint16_t ds_build_fidx(const uint8_t* bson, uint32_t len, uint32_t max_inline,
    dd_fidx_ent_t* out_ents, uint32_t max_ents, uint16_t* out_nfields)
{
    *out_nfields = 0u;
    if (len > DD_FIDX_MAX_BSON || len < 5u)
        return 0u;
    dyn_bson_iter it;
    if (dyn_bson_iter_init(&it, bson, len) < 0)
        return 0u;
    uint32_t nf = 0u;
    uint32_t elem_off = 4u;
    while (dyn_bson_iter_next(&it) > 0) {
        if (nf < max_ents) {
            out_ents[nf].hash16 = ds_key_hash16(it.key, it.klen);
            out_ents[nf].off = (uint16_t)elem_off;
        }
        nf++;
        elem_off = it.off;
    }
    if (nf < DD_FIDX_MIN_FIELDS || nf > max_ents)
        return 0u;
    uint32_t hdr_bytes = 4u + nf * (uint32_t)sizeof(dd_fidx_ent_t);
    if (hdr_bytes > UINT16_MAX || hdr_bytes + len > max_inline)
        return 0u;
    ds_sort_fidx(out_ents, nf);
    *out_nfields = (uint16_t)nf;
    return (uint16_t)hdr_bytes;
}

int dd_doc_find_field_indexed(const uint8_t* bson, const uint8_t* fidx, uint16_t bson_off, const char* key, size_t klen,
    dyn_bson_val* out)
{
    if (!fidx || bson_off < 8u)
        return dyn_bson_find(bson, key, klen, out);
    uint16_t nf = 0u;
    memcpy(&nf, fidx, 2u);
    if (nf == 0u || (uint32_t)4u + (uint32_t)nf * 4u > (uint32_t)bson_off)
        return dyn_bson_find(bson, key, klen, out);
    const dd_fidx_ent_t* ents = (const dd_fidx_ent_t*)(const void*)(fidx + 4u);
    uint16_t target = ds_key_hash16(key, klen);
    uint32_t lo = 0u, hi = nf;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (ents[mid].hash16 < target)
            lo = mid + 1u;
        else
            hi = mid;
    }
    uint32_t doc_len = dyn_bson_rd32(bson);
    for (uint32_t i = lo; i < nf && ents[i].hash16 == target; i++) {
        uint32_t off = ents[i].off;
        if (off + 2u + klen >= doc_len)
            continue;
        uint8_t tp = bson[off];
        const char* kp = (const char*)(bson + off + 1u);
        if (memcmp(kp, key, klen) == 0 && kp[klen] == '\0') {
            uint32_t voff = off + 1u + (uint32_t)klen + 1u;
            uint32_t vlen = 0u;
            if (dyn_bson_value_size(tp, bson + voff, doc_len - voff, &vlen) < 0)
                return 0;
            out->type = tp;
            out->val = bson + voff;
            out->vlen = vlen;
            return 1;
        }
    }
    return 0;
}

static int ds_alloc_data_part(dd_docstore_t* ds, uint32_t* out_pid)
{
    uint32_t pid = 0u;
    int rc = ds_part_alloc_locked(ds, DDDS_PART_ACTIVE, &pid);
    if (rc != DDDS_OK)
        return rc;
    dd_ds_smeta_t* sm = ds_smeta(ds);
    uint32_t prev_p1 = sm->data_tail_p1;

    void* ptr = NULL;
    rc = ddds_part_acquire_rw(ds->st, pid, &ptr);
    if (rc != DDDS_OK) {
        (void)ds_part_free_or_retire(ds, pid);
        return rc;
    }
    dd_data_part_hdr_t* h = (dd_data_part_hdr_t*)ptr;
    h->magic = DD_DPART_MAGIC;
    h->prev_p1 = prev_p1;
    h->next_p1 = 0u;
    h->used = (uint32_t)sizeof(dd_data_part_hdr_t);
    h->live_count = 0u;
    h->live_bytes = 0u;
    h->dead_bytes = 0u;
    h->free_head_off = 0u;
    ddds_part_set_used(ds->st, pid, h->used);
    ddds_part_release_rw(ds->st, pid, 1);

    if (prev_p1 != 0u) {
        if (ds->async_pins > 0u)
            pthread_rwlock_wrlock(&ds->rt_rwlock);
        void* pptr = NULL;
        rc = ddds_part_acquire_rw(ds->st, prev_p1 - 1u, &pptr);
        if (rc == DDDS_OK) {
            ((dd_data_part_hdr_t*)pptr)->next_p1 = pid + 1u;
            ddds_part_release_rw(ds->st, prev_p1 - 1u, 1);
        }
        if (ds->async_pins > 0u)
            pthread_rwlock_unlock(&ds->rt_rwlock);
        if (rc != DDDS_OK) {
            (void)ds_part_free_or_retire(ds, pid);
            return rc;
        }
    } else {
        sm->data_head_p1 = pid + 1u;
    }
    sm->data_tail_p1 = pid + 1u;
    sm->data_part_count++;
    ds->append_p1 = pid + 1u;
    ddds_store_mark_meta_dirty(ds->st);
    *out_pid = pid;
    return DDDS_OK;
}

static void ds_unlink_data_part(dd_docstore_t* ds, uint32_t pid, uint32_t prev_p1, uint32_t next_p1)
{
    dd_ds_smeta_t* sm = ds_smeta(ds);
    if (prev_p1 != 0u) {
        void* pptr = NULL;
        if (ddds_part_acquire_rw(ds->st, prev_p1 - 1u, &pptr) == DDDS_OK) {
            ((dd_data_part_hdr_t*)pptr)->next_p1 = next_p1;
            ddds_part_release_rw(ds->st, prev_p1 - 1u, 1);
        }
    } else {
        sm->data_head_p1 = next_p1;
    }
    if (next_p1 != 0u) {
        void* nptr = NULL;
        if (ddds_part_acquire_rw(ds->st, next_p1 - 1u, &nptr) == DDDS_OK) {
            ((dd_data_part_hdr_t*)nptr)->prev_p1 = prev_p1;
            ddds_part_release_rw(ds->st, next_p1 - 1u, 1);
        }
    } else {
        sm->data_tail_p1 = prev_p1;
    }
    if (ds->append_p1 == pid + 1u)
        ds->append_p1 = 0u;
    for (uint32_t hi = 0u; hi < 8u; hi++) {
        if (ds->free_hint_p1[hi] == pid + 1u)
            ds->free_hint_p1[hi] = 0u;
    }
    if (sm->data_part_count > 0u)
        sm->data_part_count--;
    ddds_store_mark_meta_dirty(ds->st);
}

static void ds_clear_free_hint(dd_docstore_t* ds, uint32_t pid)
{
    uint32_t p1 = pid + 1u;
    for (uint32_t i = 0u; i < 8u; i++) {
        if (ds->free_hint_p1[i] == p1)
            ds->free_hint_p1[i] = 0u;
    }
}

static void ds_push_free_hint(dd_docstore_t* ds, uint32_t pid)
{
    uint32_t p1 = pid + 1u;
    for (uint32_t i = 0u; i < 8u; i++) {
        if (ds->free_hint_p1[i] == p1)
            return;
    }
    ds->free_hint_p1[ds->free_hint_pos & 7u] = p1;
    ds->free_hint_pos = (ds->free_hint_pos + 1u) & 7u;
}

static int ds_try_reuse_slot_in_part(dd_docstore_t* ds, uint32_t pid, uint32_t docno, const uint8_t* bson, uint32_t len,
    const dd_fidx_ent_t* fents, uint16_t nf, uint16_t bson_off, uint32_t payload, uint32_t alloc_cap,
    dd_slot_t* out_slot)
{
    if (ds->async_pins > 0u)
        return 0;
    const ddds_part_entry_t* pe = ddds_store_part_entry_const(ds->st, pid);
    if (!pe || (pe->flags & DDDS_PART_FREE) != 0u) {
        ds_clear_free_hint(ds, pid);
        return 0;
    }
    void* ptr = NULL;
    if (ddds_part_acquire_rw(ds->st, pid, &ptr) != DDDS_OK)
        return 0;
    dd_data_part_hdr_t* h = (dd_data_part_hdr_t*)ptr;
    uint32_t need = (uint32_t)sizeof(dd_rec_hdr_t) + alloc_cap;
    if (h->magic != DD_DPART_MAGIC || h->free_head_off == 0u) {
        ddds_part_release_rw(ds->st, pid, 0);
        ds_clear_free_hint(ds, pid);
        return 0;
    }
    if (h->dead_bytes < need) {
        ddds_part_release_rw(ds->st, pid, 0);
        return 0;
    }

    uint8_t* page = (uint8_t*)ptr;
    uint32_t prev_off = 0u;
    uint32_t cur_off = h->free_head_off;
    for (uint32_t step = 0u; cur_off != 0u && step < 16u; step++) {
        if (cur_off < sizeof(dd_data_part_hdr_t) || cur_off + sizeof(dd_rec_hdr_t) + 4u > h->used)
            break;
        dd_rec_hdr_t* rec = (dd_rec_hdr_t*)(void*)(page + cur_off);
        if (rec->docno != UINT32_MAX || rec->alloc_cap < 4u || cur_off + sizeof(dd_rec_hdr_t) + rec->alloc_cap > h->used)
            break;
        uint32_t next_off = 0u;
        memcpy(&next_off, page + cur_off + sizeof(dd_rec_hdr_t), sizeof(next_off));
        if (rec->alloc_cap >= payload) {
            uint32_t split_min = alloc_cap + (uint32_t)sizeof(dd_rec_hdr_t) + 32u;
            int can_split = rec->alloc_cap >= split_min;
            uint32_t reclaimed = 0u;
            if (can_split) {
                uint32_t orig_cap = rec->alloc_cap;
                uint32_t rem_off = cur_off + (uint32_t)sizeof(dd_rec_hdr_t) + alloc_cap;
                uint32_t rem_cap = orig_cap - alloc_cap - (uint32_t)sizeof(dd_rec_hdr_t);
                dd_rec_hdr_t* rem = (dd_rec_hdr_t*)(void*)(page + rem_off);
                rem->docno = UINT32_MAX;
                rem->alloc_cap = rem_cap;
                rem->flags = 0u;
                rem->bson_off = 0u;
                memcpy(page + rem_off + sizeof(dd_rec_hdr_t), &next_off, sizeof(next_off));
                if (prev_off == 0u)
                    h->free_head_off = rem_off;
                else
                    memcpy(page + prev_off + sizeof(dd_rec_hdr_t), &rem_off, sizeof(rem_off));
                rec->alloc_cap = alloc_cap;
                reclaimed = (uint32_t)sizeof(dd_rec_hdr_t) + alloc_cap;
            } else {
                if (prev_off == 0u)
                    h->free_head_off = next_off;
                else
                    memcpy(page + prev_off + sizeof(dd_rec_hdr_t), &next_off, sizeof(next_off));
                reclaimed = (uint32_t)sizeof(dd_rec_hdr_t) + rec->alloc_cap;
            }
            rec->docno = docno;
            rec->flags = bson_off > 0u ? DD_REC_FLAG_FIDX : 0u;
            rec->bson_off = bson_off;
            uint8_t* dst = page + cur_off + sizeof(dd_rec_hdr_t);
            if (bson_off > 0u) {
                uint16_t z = 0u;
                memcpy(dst, &nf, 2u);
                memcpy(dst + 2u, &z, 2u);
                memcpy(dst + 4u, fents, (size_t)nf * sizeof(dd_fidx_ent_t));
            }
            memcpy(dst + bson_off, bson, len);
            if (rec->alloc_cap > payload)
                memset(dst + payload, 0, rec->alloc_cap - payload);
            h->live_count++;
            h->live_bytes += len;
            h->dead_bytes = h->dead_bytes >= reclaimed ? (h->dead_bytes - reclaimed) : 0u;
            int list_empty = (h->free_head_off == 0u);
            ddds_part_release_rw(ds->st, pid, 1);
            if (list_empty)
                ds_clear_free_hint(ds, pid);

            dd_ds_smeta_t* sm = ds_smeta(ds);
            sm->dead_bytes = sm->dead_bytes >= reclaimed ? (sm->dead_bytes - reclaimed) : 0u;
            ddds_store_mark_meta_dirty(ds->st);
            out_slot->p1 = pid + 1u;
            out_slot->off = cur_off;
            return 1;
        }
        prev_off = cur_off;
        cur_off = next_off;
    }
    ddds_part_release_rw(ds->st, pid, 0);
    return 0;
}

static int ds_try_reuse_any_hint(dd_docstore_t* ds, uint32_t prefer_pid, uint32_t docno, const uint8_t* bson,
    uint32_t len, const dd_fidx_ent_t* fents, uint16_t nf, uint16_t bson_off, uint32_t payload, uint32_t alloc_cap,
    dd_slot_t* out_slot)
{
    if (ds->async_pins > 0u)
        return 0;
    if (prefer_pid != DDDS_INVALID_ID
        && ds_try_reuse_slot_in_part(
            ds, prefer_pid, docno, bson, len, fents, nf, bson_off, payload, alloc_cap, out_slot))
        return 1;
    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t hp1 = ds->free_hint_p1[i];
        if (hp1 == 0u || hp1 - 1u == prefer_pid)
            continue;
        if (ds_try_reuse_slot_in_part(
                ds, hp1 - 1u, docno, bson, len, fents, nf, bson_off, payload, alloc_cap, out_slot))
            return 1;
    }
    return 0;
}

static int ds_append_record(dd_docstore_t* ds, uint32_t docno, const uint8_t* bson, uint32_t len, dd_slot_t* out_slot)
{
    if (len > ds->max_inline) {
        uint32_t lid = 0u;
        int rc = ds_large_put(ds, docno, bson, len, &lid);
        if (rc != DDDS_OK)
            return rc;
        out_slot->p1 = DD_SLOT_LARGE_P1;
        out_slot->off = lid;
        return DDDS_OK;
    }

    dd_fidx_ent_t fents[512];
    uint16_t nf = 0u;
    uint16_t bson_off = ds_build_fidx(bson, len, ds->max_inline, fents, 512u, &nf);
    uint32_t payload = (uint32_t)bson_off + len;
    uint32_t alloc_cap = ds_align4(payload);
    uint32_t need = (uint32_t)sizeof(dd_rec_hdr_t) + alloc_cap;

    // Reuse an intra-partition freed slot when available (zero append bloat on churn)
    if (ds_try_reuse_any_hint(
            ds, DDDS_INVALID_ID, docno, bson, len, fents, nf, bson_off, payload, alloc_cap, out_slot))
        return DDDS_OK;

    uint32_t pid = 0u;
    void* ptr = NULL;
    int rc = DDDS_ERR_FULL;
    if (ds->append_p1 != 0u) {
        pid = ds->append_p1 - 1u;
        rc = ddds_part_acquire_rw(ds->st, pid, &ptr);
        if (rc == DDDS_OK) {
            dd_data_part_hdr_t* h = (dd_data_part_hdr_t*)ptr;
            if (h->used + need > ds->part_size) {
                ddds_part_release_rw(ds->st, pid, 0);
                ptr = NULL;
            }
        } else {
            ptr = NULL;
        }
    }
    if (!ptr) {
        rc = ds_alloc_data_part(ds, &pid);
        if (rc != DDDS_OK)
            return rc;
        rc = ddds_part_acquire_rw(ds->st, pid, &ptr);
        if (rc != DDDS_OK)
            return rc;
    }

    dd_data_part_hdr_t* h = (dd_data_part_hdr_t*)ptr;
    uint32_t off = h->used;
    dd_rec_hdr_t* rec = (dd_rec_hdr_t*)(void*)((uint8_t*)ptr + off);
    rec->docno = docno;
    rec->alloc_cap = alloc_cap;
    rec->flags = bson_off > 0u ? DD_REC_FLAG_FIDX : 0u;
    rec->bson_off = bson_off;
    uint8_t* dst = (uint8_t*)ptr + off + sizeof(dd_rec_hdr_t);
    if (bson_off > 0u) {
        uint16_t z = 0u;
        memcpy(dst, &nf, 2u);
        memcpy(dst + 2u, &z, 2u);
        memcpy(dst + 4u, fents, (size_t)nf * sizeof(dd_fidx_ent_t));
    }
    memcpy(dst + bson_off, bson, len);
    if (alloc_cap > payload)
        memset(dst + payload, 0, alloc_cap - payload);

    h->used = off + need;
    h->live_count++;
    h->live_bytes += len;
    ddds_part_set_used(ds->st, pid, h->used);
    ddds_part_release_rw(ds->st, pid, 1);

    out_slot->p1 = pid + 1u;
    out_slot->off = off;
    return DDDS_OK;
}

static int ds_queue_pend_del(dd_docstore_t* ds, uint32_t pid, uint32_t off)
{
    if (ds->npend_dels == ds->cappend_dels) {
        if (ds->cappend_dels > (UINT32_MAX >> 1))
            return DDDS_ERR_OOM;
        uint32_t nc = ds->cappend_dels ? (ds->cappend_dels << 1) : 16u;
        dd_pend_del_t* np = (dd_pend_del_t*)realloc(ds->pending_dels, (size_t)nc * sizeof(*np));
        if (!np)
            return DDDS_ERR_OOM;
        ds->pending_dels = np;
        ds->cappend_dels = nc;
    }
    ds->pending_dels[ds->npend_dels].pid = pid;
    ds->pending_dels[ds->npend_dels].off = off;
    ds->npend_dels++;
    return DDDS_OK;
}

static void ds_delete_in_part(dd_docstore_t* ds, uint32_t pid, uint32_t off, uint32_t* out_bson_len)
{
    *out_bson_len = 0u;
    if (ds->async_pins > 0u) {
        // Read length RO without contending with pinned async readers, defer actual in-page delete
        const void* rptr = NULL;
        if (ddds_part_acquire_ro(ds->st, pid, &rptr) == DDDS_OK) {
            const dd_rec_hdr_t* rec = (const dd_rec_hdr_t*)(const void*)((const uint8_t*)rptr + off);
            uint32_t blen = dyn_bson_rd32((const uint8_t*)rptr + off + sizeof(dd_rec_hdr_t) + rec->bson_off);
            *out_bson_len = blen;
            ddds_part_release_ro(ds->st, pid);
        }
        (void)ds_queue_pend_del(ds, pid, off);
        return;
    }
    void* ptr = NULL;
    if (ddds_part_acquire_rw(ds->st, pid, &ptr) != DDDS_OK)
        return;
    dd_data_part_hdr_t* h = (dd_data_part_hdr_t*)ptr;
    dd_rec_hdr_t* rec = (dd_rec_hdr_t*)(void*)((uint8_t*)ptr + off);
    if (rec->docno == UINT32_MAX) {
        ddds_part_release_rw(ds->st, pid, 0);
        return;
    }
    uint32_t blen = dyn_bson_rd32((const uint8_t*)ptr + off + sizeof(dd_rec_hdr_t) + rec->bson_off);
    *out_bson_len = blen;
    uint32_t rbytes = (uint32_t)sizeof(dd_rec_hdr_t) + rec->alloc_cap;
    rec->docno = UINT32_MAX;
    rec->flags = 0u;
    rec->bson_off = 0u;
    if (rec->alloc_cap >= 4u) {
        uint32_t prev_head = h->free_head_off;
        memcpy((uint8_t*)ptr + off + sizeof(dd_rec_hdr_t), &prev_head, sizeof(prev_head));
        h->free_head_off = off;
    }
    if (h->live_count > 0u)
        h->live_count--;
    if (h->live_bytes >= blen)
        h->live_bytes -= blen;
    else
        h->live_bytes = 0u;
    h->dead_bytes += rbytes;
    uint32_t live_left = h->live_count;
    uint32_t prev_p1 = h->prev_p1;
    uint32_t next_p1 = h->next_p1;
    uint32_t dead_b = h->dead_bytes;
    ddds_part_release_rw(ds->st, pid, 1);

    dd_ds_smeta_t* sm = ds_smeta(ds);
    if (live_left == 0u) {
        // Reclaim completely empty data partition immediately!
        ds_unlink_data_part(ds, pid, prev_p1, next_p1);
        if (sm->dead_bytes >= dead_b - rbytes)
            sm->dead_bytes -= (dead_b - rbytes);
        else
            sm->dead_bytes = 0u;
        (void)ds_part_free_or_retire(ds, pid);
    } else {
        sm->dead_bytes += rbytes;
        ds_push_free_hint(ds, pid);
    }
    ddds_store_mark_meta_dirty(ds->st);
}

int dd_docstore_create(dd_docstore_t** out, const char* dir_path, const ddds_opts_t* opts)
{
    *out = NULL;
    dd_docstore_t* ds = (dd_docstore_t*)calloc(1, sizeof(*ds));
    if (!ds)
        return DDDS_ERR_OOM;
    if (pthread_rwlock_init(&ds->rt_rwlock, NULL) != 0) {
        free(ds);
        return DDDS_ERR_IO;
    }
    atomic_init(&ds->refs, 1u);
    if (dir_path) {
        ds->dir_path = strdup(dir_path);
        if (!ds->dir_path) {
            pthread_rwlock_destroy(&ds->rt_rwlock);
            free(ds);
            return DDDS_ERR_OOM;
        }
    }
    ddds_opts_t mopts = { 0 };
    if (opts)
        mopts = *opts;
    mopts.path = dir_path;
    int rc = ddds_store_create(DDDS_KIND_DOC_STORE, &mopts, &ds->st);
    if (rc != DDDS_OK) {
        free(ds->dir_path);
        pthread_rwlock_destroy(&ds->rt_rwlock);
        free(ds);
        return rc;
    }
    ddds_store_set_sequential(ds->st, 0);
    ds->part_size = ddds_store_part_size(ds->st);
    ds->max_inline = ds->part_size - (uint32_t)sizeof(dd_data_part_hdr_t) - (uint32_t)sizeof(dd_rec_hdr_t);
    ds->l2_cap = (ds->part_size - (uint32_t)sizeof(dd_dir_hdr_t)) / (uint32_t)sizeof(dd_slot_t);
    ds->l1_cap = (ds->part_size - (uint32_t)sizeof(dd_dir_hdr_t)) / (uint32_t)sizeof(uint32_t);
    ds->l2_inv = UINT64_MAX / (uint64_t)ds->l2_cap + 1u;
    ds->is_disk = ddds_store_is_disk(ds->st) ? 1u : 0u;
    ds->read_only = ddds_store_is_readonly(ds->st) ? 1u : 0u;

    dd_ds_smeta_t* sm = ds_smeta(ds);
    memset(sm, 0, sizeof(*sm));
    sm->magic = DD_DS_MAGIC;
    sm->version = DD_DS_VERSION;
    sm->free_head = UINT32_MAX;
    sm->l2_cap = ds->l2_cap;
    sm->l1_cap = ds->l1_cap;
    ddds_store_mark_meta_dirty(ds->st);

    *out = ds;
    return DDDS_OK;
}

static int ds_verify_data_chain(dd_docstore_t* ds)
{
    const dd_ds_smeta_t* sm = ds_smeta_const(ds);
    uint32_t max_hops = ddds_store_part_count(ds->st) + 1u;
    uint32_t hops = 0u;
    uint32_t cur = sm->data_head_p1;
    uint32_t prev = 0u;
    uint64_t total_live_cnt = 0u;
    uint64_t total_live_bytes = 0u;
    uint64_t total_dead_bytes = 0u;
    while (cur != 0u) {
        if (++hops > max_hops)
            return DDDS_ERR_CORRUPT;
        uint32_t pid = cur - 1u;
        const void* ptr = NULL;
        int rc = ddds_part_acquire_ro(ds->st, pid, &ptr);
        if (rc != DDDS_OK)
            return rc;
        const dd_data_part_hdr_t* h = (const dd_data_part_hdr_t*)ptr;
        if (h->magic != DD_DPART_MAGIC || h->prev_p1 != prev || h->used < sizeof(dd_data_part_hdr_t)
            || h->used > ds->part_size) {
            ddds_part_release_ro(ds->st, pid);
            return DDDS_ERR_CORRUPT;
        }
        uint32_t off = (uint32_t)sizeof(dd_data_part_hdr_t);
        uint32_t p_live = 0u, p_live_b = 0u, p_dead_b = 0u;
        uint32_t* dead_offs = NULL;
        uint32_t ndead = 0u, capdead = 0u;
        int vrc = DDDS_OK;
        while (off < h->used) {
            if (h->used - off < sizeof(dd_rec_hdr_t)) {
                vrc = DDDS_ERR_CORRUPT;
                break;
            }
            const dd_rec_hdr_t* rec = (const dd_rec_hdr_t*)(const void*)((const uint8_t*)ptr + off);
            uint32_t rem = h->used - off - (uint32_t)sizeof(dd_rec_hdr_t);
            if (rec->alloc_cap > rem || rec->bson_off > rec->alloc_cap) {
                vrc = DDDS_ERR_CORRUPT;
                break;
            }
            if (rec->docno != UINT32_MAX) {
                uint32_t brem = rec->alloc_cap - rec->bson_off;
                if (brem < 5u) {
                    vrc = DDDS_ERR_CORRUPT;
                    break;
                }
                const uint8_t* bson = (const uint8_t*)ptr + off + sizeof(dd_rec_hdr_t) + rec->bson_off;
                uint32_t blen = dyn_bson_rd32(bson);
                dyn_bson_err be;
                if (blen < 5u || blen > brem || dyn_bson_validate(bson, blen, 200, &be) != 0) {
                    vrc = DDDS_ERR_CORRUPT;
                    break;
                }
                p_live++;
                p_live_b += blen;
            } else {
                p_dead_b += (uint32_t)sizeof(dd_rec_hdr_t) + rec->alloc_cap;
                if (h->free_head_off != 0u) {
                    if (ndead == capdead) {
                        uint32_t nc = capdead ? (capdead << 1) : 64u;
                        uint32_t* np = dead_offs ? (uint32_t*)realloc(dead_offs, (size_t)nc * sizeof(*np))
                                                 : (uint32_t*)malloc((size_t)nc * sizeof(*np));
                        if (!np) {
                            vrc = DDDS_ERR_OOM;
                            break;
                        }
                        dead_offs = np;
                        capdead = nc;
                    }
                    dead_offs[ndead++] = off;
                }
            }
            off += (uint32_t)sizeof(dd_rec_hdr_t) + rec->alloc_cap;
        }
        if (vrc == DDDS_OK && (p_live != h->live_count || p_live_b != h->live_bytes || p_dead_b != h->dead_bytes))
            vrc = DDDS_ERR_CORRUPT;
        if (vrc == DDDS_OK && h->free_head_off != 0u) {
            uint8_t* vis = ndead ? (uint8_t*)calloc(ndead, 1u) : NULL;
            if (ndead == 0u) {
                vrc = DDDS_ERR_CORRUPT;
            } else if (!vis) {
                vrc = DDDS_ERR_OOM;
            } else {
                uint32_t foff = h->free_head_off;
                uint32_t fsteps = 0u;
                while (foff != 0u) {
                    if (++fsteps > ndead) {
                        vrc = DDDS_ERR_CORRUPT;
                        break;
                    }
                    uint32_t lo = 0u, hi = ndead, hit = UINT32_MAX;
                    while (lo < hi) {
                        uint32_t mid = lo + ((hi - lo) >> 1);
                        if (dead_offs[mid] < foff)
                            lo = mid + 1u;
                        else if (dead_offs[mid] > foff)
                            hi = mid;
                        else {
                            hit = mid;
                            break;
                        }
                    }
                    if (hit == UINT32_MAX || vis[hit]) {
                        vrc = DDDS_ERR_CORRUPT;
                        break;
                    }
                    vis[hit] = 1u;
                    const dd_rec_hdr_t* frec = (const dd_rec_hdr_t*)(const void*)((const uint8_t*)ptr + foff);
                    if (frec->alloc_cap < 4u) {
                        vrc = DDDS_ERR_CORRUPT;
                        break;
                    }
                    memcpy(&foff, (const uint8_t*)ptr + foff + sizeof(dd_rec_hdr_t), sizeof(foff));
                }
                free(vis);
            }
        }
        free(dead_offs);
        if (vrc != DDDS_OK) {
            ddds_part_release_ro(ds->st, pid);
            return vrc;
        }
        total_live_cnt += p_live;
        total_live_bytes += p_live_b;
        total_dead_bytes += p_dead_b;
        if (h->free_head_off != 0u)
            ds_push_free_hint(ds, pid);
        prev = cur;
        cur = h->next_p1;
        ddds_part_release_ro(ds->st, pid);
    }
    if (prev != sm->data_tail_p1 || hops != sm->data_part_count)
        return DDDS_ERR_CORRUPT;
    if (ds->npend_dels == 0u
        && (total_dead_bytes != sm->dead_bytes || total_live_cnt + sm->large_count != sm->count
            || total_live_bytes + sm->large_bytes != sm->live_bytes))
        return DDDS_ERR_CORRUPT;
    return DDDS_OK;
}

static int ds_verify_and_load_large(dd_docstore_t* ds, int load_entries)
{
    const dd_ds_smeta_t* sm = ds_smeta_const(ds);
    uint32_t nslots = sm->nslots;
    uint32_t found_large = 0u;
    uint32_t n_l2 = nslots ? ((nslots - 1u) / ds->l2_cap + 1u) : 0u;
    for (uint32_t li = 0u; li < n_l2; li++) {
        if (li >= ds->l2_parts_cap || ds->l2_parts[li] == 0u)
            continue;
        uint32_t l2_pid = ds->l2_parts[li] - 1u;
        const void* ptr = NULL;
        int rc = ddds_part_acquire_ro(ds->st, l2_pid, &ptr);
        if (rc != DDDS_OK)
            return rc;
        const dd_dir_hdr_t* dh = (const dd_dir_hdr_t*)ptr;
        if (dh->magic != DD_DIR_MAGIC || dh->level != 2u) {
            ddds_part_release_ro(ds->st, l2_pid);
            return DDDS_ERR_CORRUPT;
        }
        const dd_slot_t* slots = (const dd_slot_t*)(const void*)((const uint8_t*)ptr + sizeof(dd_dir_hdr_t));
        uint32_t base_doc = li * ds->l2_cap;
        uint32_t lim = ds->l2_cap;
        if (base_doc + lim > nslots)
            lim = nslots - base_doc;
        for (uint32_t s = 0u; s < lim; s++) {
            if (slots[s].p1 != DD_SLOT_LARGE_P1)
                continue;
            uint32_t lid = slots[s].off;
            uint32_t docno = base_doc + s;
            found_large++;
            if (load_entries) {
                rc = ds_large_load_one(ds, lid, docno);
            } else if (ds->is_disk) {
                // Re-verify large file CRC + BSON via zero-copy mmap (zero pread, zero heap copy)
                char lpath[PATH_MAX];
                rc = ds_large_path(ds->dir_path, lid, lpath);
                if (rc == DDDS_OK) {
                    int fd = open(lpath, O_RDONLY | O_CLOEXEC);
                    if (fd < 0) {
                        rc = DDDS_ERR_CORRUPT;
                    } else {
                        struct stat st;
                        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < (off_t)sizeof(dd_large_hdr_t) + 5
                            || (uint64_t)st.st_size > (uint64_t)sizeof(dd_large_hdr_t) + (16ull * 1024ull * 1024ull)) {
                            rc = DDDS_ERR_CORRUPT;
                        } else {
                            size_t total = (size_t)st.st_size;
                            void* mb = mmap(NULL, total, PROT_READ, MAP_SHARED, fd, 0);
                            if (mb == MAP_FAILED) {
                                rc = DDDS_ERR_IO;
                            } else {
                                (void)madvise(mb, total, MADV_SEQUENTIAL);
                                dd_large_hdr_t hdr;
                                memcpy(&hdr, mb, sizeof(hdr));
                                const uint8_t* bson = (const uint8_t*)mb + sizeof(hdr);
                                dyn_bson_err be;
                                if (hdr.magic != DD_LARGE_MAGIC || hdr.large_id != lid || hdr.docno != docno
                                    || hdr.bson_len < 5u || hdr.bson_len > (16u * 1024u * 1024u)
                                    || (uint64_t)total != sizeof(hdr) + (uint64_t)hdr.bson_len
                                    || ds_large_hdr_crc(&hdr) != hdr.hdr_crc32c
                                    || ddds_crc32c(bson, hdr.bson_len) != hdr.data_crc32c
                                    || dyn_bson_rd32(bson) != hdr.bson_len
                                    || dyn_bson_validate(bson, hdr.bson_len, 200, &be) != 0)
                                    rc = DDDS_ERR_CORRUPT;
                                (void)munmap(mb, total);
                            }
                        }
                        close(fd);
                    }
                }
            }
            if (rc != DDDS_OK) {
                ddds_part_release_ro(ds->st, l2_pid);
                return rc;
            }
        }
        ddds_part_release_ro(ds->st, l2_pid);
    }
    if (found_large != sm->large_count)
        return DDDS_ERR_CORRUPT;
    return DDDS_OK;
}

int dd_docstore_open(dd_docstore_t** out, const char* dir_path, const ddds_opts_t* opts)
{
    *out = NULL;
    if (!dir_path)
        return DDDS_ERR_INVALID;
    dd_docstore_t* ds = (dd_docstore_t*)calloc(1, sizeof(*ds));
    if (!ds)
        return DDDS_ERR_OOM;
    if (pthread_rwlock_init(&ds->rt_rwlock, NULL) != 0) {
        free(ds);
        return DDDS_ERR_IO;
    }
    atomic_init(&ds->refs, 1u);
    ds->dir_path = strdup(dir_path);
    if (!ds->dir_path) {
        pthread_rwlock_destroy(&ds->rt_rwlock);
        free(ds);
        return DDDS_ERR_OOM;
    }
    ddds_opts_t mopts = { 0 };
    if (opts)
        mopts = *opts;
    mopts.path = dir_path;
    int rc = ddds_store_open(DDDS_KIND_DOC_STORE, &mopts, &ds->st);
    if (rc != DDDS_OK) {
        free(ds->dir_path);
        pthread_rwlock_destroy(&ds->rt_rwlock);
        free(ds);
        return rc;
    }
    ddds_store_set_sequential(ds->st, 0);
    ds->part_size = ddds_store_part_size(ds->st);
    ds->max_inline = ds->part_size - (uint32_t)sizeof(dd_data_part_hdr_t) - (uint32_t)sizeof(dd_rec_hdr_t);
    ds->l2_cap = (ds->part_size - (uint32_t)sizeof(dd_dir_hdr_t)) / (uint32_t)sizeof(dd_slot_t);
    ds->l1_cap = (ds->part_size - (uint32_t)sizeof(dd_dir_hdr_t)) / (uint32_t)sizeof(uint32_t);
    ds->l2_inv = UINT64_MAX / (uint64_t)ds->l2_cap + 1u;
    ds->is_disk = 1u;
    ds->read_only = ddds_store_is_readonly(ds->st) ? 1u : 0u;

    const dd_ds_smeta_t* sm = ds_smeta_const(ds);
    if (sm->magic != DD_DS_MAGIC || sm->version != DD_DS_VERSION || sm->l2_cap != ds->l2_cap
        || sm->l1_cap != ds->l1_cap) {
        rc = DDDS_ERR_CORRUPT;
        goto fail;
    }
    ds->append_p1 = sm->data_tail_p1;
    rc = ds_rebuild_l2_cache(ds);
    if (rc != DDDS_OK)
        goto fail;
    rc = ds_verify_data_chain(ds);
    if (rc != DDDS_OK)
        goto fail;
    rc = ds_verify_and_load_large(ds, 1);
    if (rc != DDDS_OK)
        goto fail;

    *out = ds;
    return DDDS_OK;

fail:
    dd_docstore_release(ds);
    return rc;
}

void dd_docstore_retain(dd_docstore_t* ds)
{
    if (ds)
        atomic_fetch_add_explicit(&ds->refs, 1u, memory_order_relaxed);
}

void dd_docstore_mark_unlink(dd_docstore_t* ds)
{
    if (ds)
        ds->unlink_on_close = 1u;
}

void dd_docstore_set_parent_dir(dd_docstore_t* ds, const char* parent_dir)
{
    if (!ds || !parent_dir)
        return;
    free(ds->parent_dir);
    ds->parent_dir = strdup(parent_dir);
}

void dd_docstore_release(dd_docstore_t* ds)
{
    if (!ds)
        return;
    if (atomic_fetch_sub_explicit(&ds->refs, 1u, memory_order_acq_rel) != 1u)
        return;
    for (uint32_t i = 0u; i < ds->nlarge; i++)
        ds_large_ent_release_mem(&ds->large[i]);
    free(ds->large);
    free(ds->l2_parts);
    free(ds->retired_parts);
    free(ds->retired_large);
    free(ds->pending_dels);
    if (ds->st)
        ddds_store_close(ds->st);
    if (ds->unlink_on_close && ds->dir_path) {
        (void)dd_rmdir_rf(ds->dir_path);
        if (ds->parent_dir)
            (void)rmdir(ds->parent_dir);
    }
    free(ds->parent_dir);
    free(ds->dir_path);
    pthread_rwlock_destroy(&ds->rt_rwlock);
    free(ds);
}

int dd_docstore_pin_async(dd_docstore_t* ds)
{
    if (!ds)
        return DDDS_ERR_INVALID;
    if (ds->async_pins == 0u) {
        int rc = ddds_store_promote_if_heap(ds->st);
        if (rc != DDDS_OK)
            return rc;
    }
    // Always seal active append partition so concurrent JS writes never mutate a reader-pinned partition
    ds->append_p1 = 0u;
    ds->async_pins++;
    dd_docstore_retain(ds);
    return DDDS_OK;
}

void dd_docstore_unpin_async(dd_docstore_t* ds)
{
    if (!ds)
        return;
    if (ds->async_pins > 0u) {
        ds->async_pins--;
        if (ds->async_pins == 0u) {
            for (uint32_t i = 0u; i < ds->npend_dels; i++) {
                uint32_t dummy = 0u;
                ds_delete_in_part(ds, ds->pending_dels[i].pid, ds->pending_dels[i].off, &dummy);
            }
            ds->npend_dels = 0u;
            for (uint32_t i = 0u; i < ds->nret_parts; i++)
                (void)ddds_part_free(ds->st, ds->retired_parts[i]);
            ds->nret_parts = 0u;
            for (uint32_t i = 0u; i < ds->nret_large; i++)
                ds_large_delete_now(ds, ds->retired_large[i]);
            ds->nret_large = 0u;
        }
    }
    dd_docstore_release(ds);
}

uint32_t dd_docstore_nslots(const dd_docstore_t* ds)
{
    return ds ? ds_smeta_const(ds)->nslots : 0u;
}

uint32_t dd_docstore_count(const dd_docstore_t* ds)
{
    return ds ? ds_smeta_const(ds)->count : 0u;
}

uint64_t dd_docstore_live_bytes(const dd_docstore_t* ds)
{
    return ds ? ds_smeta_const(ds)->live_bytes : 0u;
}

uint64_t dd_docstore_version(const dd_docstore_t* ds)
{
    return ds ? ds_smeta_const(ds)->coll_version : 0u;
}

void dd_docstore_set_version(dd_docstore_t* ds, uint64_t ver)
{
    if (ds && !ds->read_only) {
        ds_smeta(ds)->coll_version = ver;
        ddds_store_mark_meta_dirty(ds->st);
    }
}

int dd_docstore_alloc_slot(dd_docstore_t* ds, uint32_t* out_docno)
{
    if (ds->read_only)
        return DDDS_ERR_RDONLY;
    dd_ds_smeta_t* sm = ds_smeta(ds);
    if (sm->free_head != UINT32_MAX) {
        uint32_t d = sm->free_head;
        dd_slot_t s;
        int rc = ds_read_slot(ds, d, &s);
        if (rc != DDDS_OK)
            return rc;
        sm->free_head = s.off;
        if (sm->nfree > 0u)
            sm->nfree--;
        ddds_store_mark_meta_dirty(ds->st);
        *out_docno = d;
        return DDDS_OK;
    }
    uint32_t d = sm->nslots;
    uint32_t l2_pid = 0u, l2_slot = 0u;
    int rc = ds_ensure_l2_part(ds, d, &l2_pid, &l2_slot);
    if (rc != DDDS_OK)
        return rc;
    sm->nslots = d + 1u;
    ddds_store_mark_meta_dirty(ds->st);
    *out_docno = d;
    return DDDS_OK;
}

int dd_docstore_unslot(dd_docstore_t* ds, uint32_t docno)
{
    if (!ds || ds->read_only)
        return DDDS_ERR_RDONLY;
    dd_ds_smeta_t* sm = ds_smeta(ds);
    if (docno + 1u == sm->nslots) {
        dd_slot_t z = { 0u, UINT32_MAX };
        int rc = ds_write_slot(ds, docno, z);
        if (rc != DDDS_OK)
            return rc;
        sm->nslots--;
        ddds_store_mark_meta_dirty(ds->st);
        return DDDS_OK;
    }
    dd_slot_t f = { 0u, sm->free_head };
    int rc = ds_write_slot(ds, docno, f);
    if (rc != DDDS_OK)
        return rc;
    sm->free_head = docno;
    sm->nfree++;
    ddds_store_mark_meta_dirty(ds->st);
    return DDDS_OK;
}

int dd_docstore_put_at(dd_docstore_t* ds, uint32_t docno, const uint8_t* bson, uint32_t len)
{
    if (ds->read_only)
        return DDDS_ERR_RDONLY;
    dd_slot_t slot;
    int rc = ds_append_record(ds, docno, bson, len, &slot);
    if (rc != DDDS_OK)
        return rc;
    rc = ds_write_slot(ds, docno, slot);
    if (rc != DDDS_OK) {
        if (slot.p1 == DD_SLOT_LARGE_P1)
            (void)ds_large_remove(ds, slot.off);
        else {
            uint32_t dummy = 0u;
            ds_delete_in_part(ds, slot.p1 - 1u, slot.off, &dummy);
        }
        return rc;
    }
    dd_ds_smeta_t* sm = ds_smeta(ds);
    sm->count++;
    sm->live_bytes += len;
    ddds_store_mark_meta_dirty(ds->st);
    return DDDS_OK;
}

int dd_docstore_replace(dd_docstore_t* ds, uint32_t docno, const uint8_t* bson, uint32_t len)
{
    if (ds->read_only)
        return DDDS_ERR_RDONLY;
    dd_slot_t old_slot;
    int rc = ds_read_slot(ds, docno, &old_slot);
    if (rc != DDDS_OK)
        return rc;
    if (old_slot.p1 == 0u)
        return DDDS_ERR_NOTFOUND;

    dd_ds_smeta_t* sm = ds_smeta(ds);

    // Fast path: same-size in-place BSON overwrite or intra-partition free-slot reuse when no async readers!
    dd_slot_t new_slot;
    int have_new_slot = 0;
    if (ds->async_pins == 0u && old_slot.p1 != DD_SLOT_LARGE_P1 && len <= ds->max_inline) {
        dd_fidx_ent_t fents[512];
        uint16_t nf = 0u;
        uint16_t bson_off = ds_build_fidx(bson, len, ds->max_inline, fents, 512u, &nf);
        uint32_t payload = (uint32_t)bson_off + len;
        uint32_t alloc_cap = ds_align4(payload);

        uint32_t pid = old_slot.p1 - 1u;
        void* ptr = NULL;
        rc = ddds_part_acquire_rw(ds->st, pid, &ptr);
        if (rc == DDDS_OK) {
            dd_data_part_hdr_t* h = (dd_data_part_hdr_t*)ptr;
            dd_rec_hdr_t* rec = (dd_rec_hdr_t*)(void*)((uint8_t*)ptr + old_slot.off);
            if (payload <= rec->alloc_cap) {
                uint32_t old_blen = dyn_bson_rd32((const uint8_t*)ptr + old_slot.off + sizeof(dd_rec_hdr_t) + rec->bson_off);
                rec->flags = bson_off > 0u ? DD_REC_FLAG_FIDX : 0u;
                rec->bson_off = bson_off;
                uint8_t* dst = (uint8_t*)ptr + old_slot.off + sizeof(dd_rec_hdr_t);
                if (bson_off > 0u) {
                    uint16_t z = 0u;
                    memcpy(dst, &nf, 2u);
                    memcpy(dst + 2u, &z, 2u);
                    memcpy(dst + 4u, fents, (size_t)nf * sizeof(dd_fidx_ent_t));
                }
                memcpy(dst + bson_off, bson, len);
                if (rec->alloc_cap > payload)
                    memset(dst + payload, 0, rec->alloc_cap - payload);
                h->live_bytes = h->live_bytes - old_blen + len;
                ddds_part_release_rw(ds->st, pid, 1);
                sm->live_bytes = sm->live_bytes - old_blen + len;
                ddds_store_mark_meta_dirty(ds->st);
                return DDDS_OK;
            }
            ddds_part_release_rw(ds->st, pid, 0);
        }
        if (ds_try_reuse_any_hint(ds, pid, docno, bson, len, fents, nf, bson_off, payload, alloc_cap, &new_slot))
            have_new_slot = 1;
    }

    // Out-of-place append (or reused intra-partition slot) + atomic 8-byte slot swap
    if (!have_new_slot) {
        rc = ds_append_record(ds, docno, bson, len, &new_slot);
        if (rc != DDDS_OK)
            return rc;
    }
    rc = ds_write_slot(ds, docno, new_slot);
    if (rc != DDDS_OK) {
        if (new_slot.p1 == DD_SLOT_LARGE_P1)
            (void)ds_large_remove(ds, new_slot.off);
        else {
            uint32_t dummy = 0u;
            ds_delete_in_part(ds, new_slot.p1 - 1u, new_slot.off, &dummy);
        }
        return rc;
    }

    uint32_t old_blen = 0u;
    if (old_slot.p1 == DD_SLOT_LARGE_P1) {
        dd_large_ent_t* le = ds_large_find(ds, old_slot.off, NULL);
        if (le)
            old_blen = le->bson_len;
        (void)ds_large_remove(ds, old_slot.off);
    } else {
        ds_delete_in_part(ds, old_slot.p1 - 1u, old_slot.off, &old_blen);
    }
    sm->live_bytes = sm->live_bytes - old_blen + len;
    ddds_store_mark_meta_dirty(ds->st);
    return DDDS_OK;
}

int dd_docstore_remove(dd_docstore_t* ds, uint32_t docno)
{
    if (ds->read_only)
        return DDDS_ERR_RDONLY;
    dd_slot_t old_slot;
    int rc = ds_read_slot(ds, docno, &old_slot);
    if (rc != DDDS_OK)
        return rc;
    if (old_slot.p1 == 0u)
        return DDDS_OK;

    uint32_t old_blen = 0u;
    if (old_slot.p1 == DD_SLOT_LARGE_P1) {
        dd_large_ent_t* le = ds_large_find(ds, old_slot.off, NULL);
        if (le)
            old_blen = le->bson_len;
        (void)ds_large_remove(ds, old_slot.off);
    } else {
        ds_delete_in_part(ds, old_slot.p1 - 1u, old_slot.off, &old_blen);
    }
    dd_docstore_unslot(ds, docno);
    dd_ds_smeta_t* sm = ds_smeta(ds);
    if (sm->count > 0u)
        sm->count--;
    if (sm->live_bytes >= old_blen)
        sm->live_bytes -= old_blen;
    else
        sm->live_bytes = 0u;
    ddds_store_mark_meta_dirty(ds->st);
    return DDDS_OK;
}

int dd_docstore_clear(dd_docstore_t* ds)
{
    if (ds->read_only)
        return DDDS_ERR_RDONLY;
    dd_ds_smeta_t* sm = ds_smeta(ds);
    // Free all data partitions
    uint32_t cur = sm->data_head_p1;
    while (cur != 0u) {
        uint32_t pid = cur - 1u;
        uint32_t next_p1 = 0u;
        const void* ptr = NULL;
        if (ddds_part_acquire_ro(ds->st, pid, &ptr) == DDDS_OK) {
            next_p1 = ((const dd_data_part_hdr_t*)ptr)->next_p1;
            ddds_part_release_ro(ds->st, pid);
        }
        (void)ds_part_free_or_retire(ds, pid);
        cur = next_p1;
    }
    // Free all L2 and L1 directory partitions
    for (uint32_t i = 0u; i < ds->l2_parts_cap; i++) {
        if (ds->l2_parts[i] != 0u) {
            (void)ds_part_free_or_retire(ds, ds->l2_parts[i] - 1u);
            ds->l2_parts[i] = 0u;
        }
    }
    for (uint32_t r = 0u; r < DD_DS_L1_ROOTS; r++) {
        if (sm->l1_roots[r] != 0u) {
            (void)ds_part_free_or_retire(ds, sm->l1_roots[r] - 1u);
            sm->l1_roots[r] = 0u;
        }
    }
    // Remove all large docs (retire every entry when async_pins > 0)
    if (ds->async_pins == 0u) {
        while (ds->nlarge > 0u)
            ds_large_delete_now(ds, ds->large[ds->nlarge - 1u].large_id);
    } else {
        for (uint32_t i = 0u; i < ds->nlarge; i++) {
            if ((ds->large[i].flags & 4u) == 0u)
                (void)ds_large_remove(ds, ds->large[i].large_id);
        }
    }
    ds->npend_dels = 0u;
    sm->nslots = 0u;
    sm->count = 0u;
    sm->free_head = UINT32_MAX;
    sm->nfree = 0u;
    sm->data_head_p1 = 0u;
    sm->data_tail_p1 = 0u;
    sm->data_part_count = 0u;
    sm->large_count = 0u;
    sm->live_bytes = 0u;
    sm->dead_bytes = 0u;
    sm->large_bytes = 0u;
    ds->append_p1 = 0u;
    memset(ds->free_hint_p1, 0, sizeof(ds->free_hint_p1));
    ds->free_hint_pos = 0u;
    ddds_store_mark_meta_dirty(ds->st);
    return DDDS_OK;
}

void dd_doc_rc_init(dd_doc_rc_t* rc, dd_docstore_t* ds, int use_rwlock)
{
    rc->ds = ds;
    rc->dir_part = DDDS_INVALID_ID;
    rc->dir_ptr = NULL;
    rc->data_part = DDDS_INVALID_ID;
    rc->data_ptr = NULL;
    rc->use_rwlock = use_rwlock ? 1u : 0u;
    rc->rwlocked = 0u;
    rc->evict_cold = 0u;
    rc->pad = 0u;
}

void dd_doc_rc_release(dd_doc_rc_t* rc)
{
    if (!rc || !rc->ds)
        return;
    if (rc->data_part != DDDS_INVALID_ID) {
        ddds_part_release_ro(rc->ds->st, rc->data_part);
        rc->data_part = DDDS_INVALID_ID;
        rc->data_ptr = NULL;
    }
    if (rc->dir_part != DDDS_INVALID_ID) {
        ddds_part_release_ro(rc->ds->st, rc->dir_part);
        rc->dir_part = DDDS_INVALID_ID;
        rc->dir_ptr = NULL;
    }
    if (rc->rwlocked) {
        pthread_rwlock_unlock(&rc->ds->rt_rwlock);
        rc->rwlocked = 0u;
    }
}

static __attribute__((noinline, cold)) int ds_rc_slot_miss(dd_doc_rc_t* rc, uint32_t docno, dd_slot_t* out_slot)
{
    dd_docstore_t* ds = rc->ds;
    if (rc->use_rwlock && !rc->rwlocked) {
        pthread_rwlock_rdlock(&ds->rt_rwlock);
        rc->rwlocked = 1u;
    }
    uint32_t l2_idx = ds_div_l2(ds, docno);
    uint32_t l2_slot = docno - l2_idx * ds->l2_cap;
    if (l2_idx >= ds->l2_parts_cap || ds->l2_parts[l2_idx] == 0u) {
        out_slot->p1 = 0u;
        out_slot->off = UINT32_MAX;
        return 0;
    }
    uint32_t l2_pid = ds->l2_parts[l2_idx] - 1u;
    if (rc->dir_part != l2_pid || !rc->dir_ptr) {
        if (rc->dir_part != DDDS_INVALID_ID) {
            ddds_part_release_ro(ds->st, rc->dir_part);
            rc->dir_part = DDDS_INVALID_ID;
            rc->dir_ptr = NULL;
        }
        const void* ptr = NULL;
        if (ddds_part_acquire_ro(ds->st, l2_pid, &ptr) != DDDS_OK || !ptr) {
            out_slot->p1 = 0u;
            out_slot->off = UINT32_MAX;
            return 0;
        }
        rc->dir_part = l2_pid;
        rc->dir_ptr = (const uint8_t*)ptr;
    }
    const dd_slot_t* slots = (const dd_slot_t*)(const void*)(rc->dir_ptr + sizeof(dd_dir_hdr_t));
    *out_slot = slots[l2_slot];
    return out_slot->p1 != 0u ? 1 : 0;
}

int dd_doc_rc_slot(dd_doc_rc_t* rc, uint32_t docno, dd_slot_t* out_slot)
{
    if (__builtin_expect(rc->use_rwlock && !rc->rwlocked, 0))
        return ds_rc_slot_miss(rc, docno, out_slot);
    dd_docstore_t* ds = rc->ds;
    uint32_t l2_idx = ds_div_l2(ds, docno);
    uint32_t l2_slot = docno - l2_idx * ds->l2_cap;
    if (__builtin_expect(l2_idx >= ds->l2_parts_cap, 0)) {
        out_slot->p1 = 0u;
        out_slot->off = UINT32_MAX;
        return 0;
    }
    uint32_t l2_p1 = ds->l2_parts[l2_idx];
    if (__builtin_expect(l2_p1 == 0u, 0)) {
        out_slot->p1 = 0u;
        out_slot->off = UINT32_MAX;
        return 0;
    }
    uint32_t l2_pid = l2_p1 - 1u;
    if (__builtin_expect(rc->dir_part != l2_pid, 0))
        return ds_rc_slot_miss(rc, docno, out_slot);
    const dd_slot_t* slots = (const dd_slot_t*)(const void*)(rc->dir_ptr + sizeof(dd_dir_hdr_t));
    *out_slot = slots[l2_slot];
    return out_slot->p1 != 0u ? 1 : 0;
}

static __attribute__((noinline, cold)) const uint8_t* ds_rc_get_slot_miss(
    dd_doc_rc_t* rc, dd_slot_t slot, uint32_t* out_len)
{
    dd_docstore_t* ds = rc->ds;
    if (rc->use_rwlock && !rc->rwlocked) {
        pthread_rwlock_rdlock(&ds->rt_rwlock);
        rc->rwlocked = 1u;
    }
    if (slot.p1 == DD_SLOT_LARGE_P1) {
        dd_large_ent_t* e = ds_large_find(ds, slot.off, NULL);
        if (!e)
            return NULL;
        if (out_len)
            *out_len = e->bson_len;
        return e->ptr;
    }
    uint32_t pid = slot.p1 - 1u;
    uint32_t old_pid = rc->data_part;
    if (old_pid != DDDS_INVALID_ID) {
        ddds_part_release_ro(ds->st, old_pid);
        rc->data_part = DDDS_INVALID_ID;
        rc->data_ptr = NULL;
        if (rc->evict_cold) {
            uint32_t old_sid = ddds_part_slab_id(ds->st, old_pid);
            if (old_sid != ddds_part_slab_id(ds->st, pid))
                ddds_store_evict_slab(ds->st, old_sid);
        }
    }
    const void* ptr = NULL;
    if (ddds_part_acquire_ro(ds->st, pid, &ptr) != DDDS_OK)
        return NULL;
    rc->data_part = pid;
    rc->data_ptr = (const uint8_t*)ptr;
    if (slot.off < sizeof(dd_data_part_hdr_t) || slot.off + sizeof(dd_rec_hdr_t) > ds->part_size)
        return NULL;
    const dd_rec_hdr_t* rec = (const dd_rec_hdr_t*)(const void*)(rc->data_ptr + slot.off);
    if (rec->bson_off > rec->alloc_cap || slot.off + sizeof(dd_rec_hdr_t) + rec->alloc_cap > ds->part_size)
        return NULL;
    const uint8_t* bson = rc->data_ptr + slot.off + sizeof(dd_rec_hdr_t) + rec->bson_off;
    if (out_len)
        *out_len = dyn_bson_rd32(bson);
    return bson;
}

const uint8_t* dd_doc_rc_get_slot(dd_doc_rc_t* rc, dd_slot_t slot, uint32_t* out_len)
{
    if (__builtin_expect(slot.p1 == 0u, 0))
        return NULL;
    if (__builtin_expect(slot.p1 == DD_SLOT_LARGE_P1, 0))
        return ds_rc_get_slot_miss(rc, slot, out_len);
    uint32_t pid = slot.p1 - 1u;
    if (__builtin_expect(rc->data_part != pid, 0))
        return ds_rc_get_slot_miss(rc, slot, out_len);
    dd_docstore_t* ds = rc->ds;
    if (__builtin_expect(slot.off < sizeof(dd_data_part_hdr_t) || slot.off + sizeof(dd_rec_hdr_t) > ds->part_size, 0))
        return NULL;
    const dd_rec_hdr_t* rec = (const dd_rec_hdr_t*)(const void*)(rc->data_ptr + slot.off);
    if (__builtin_expect(rec->bson_off > rec->alloc_cap || slot.off + sizeof(dd_rec_hdr_t) + rec->alloc_cap > ds->part_size, 0))
        return NULL;
    const uint8_t* bson = rc->data_ptr + slot.off + sizeof(dd_rec_hdr_t) + rec->bson_off;
    if (out_len)
        *out_len = dyn_bson_rd32(bson);
    return bson;
}

const uint8_t* dd_doc_rc_get_slot_with_fidx(dd_doc_rc_t* rc, dd_slot_t slot, uint32_t* out_len,
    const uint8_t** out_fidx, uint16_t* out_bson_off)
{
    if (out_fidx)
        *out_fidx = NULL;
    if (out_bson_off)
        *out_bson_off = 0u;
    if (slot.p1 == 0u)
        return NULL;
    if (slot.p1 == DD_SLOT_LARGE_P1)
        return dd_doc_rc_get_slot(rc, slot, out_len);
    const uint8_t* bson = dd_doc_rc_get_slot(rc, slot, out_len);
    if (!bson)
        return NULL;
    const dd_rec_hdr_t* rec = (const dd_rec_hdr_t*)(const void*)(rc->data_ptr + slot.off);
    if ((rec->flags & DD_REC_FLAG_FIDX) != 0u && rec->bson_off > 0u) {
        if (out_fidx)
            *out_fidx = rc->data_ptr + slot.off + sizeof(dd_rec_hdr_t);
        if (out_bson_off)
            *out_bson_off = rec->bson_off;
    }
    return bson;
}

const uint8_t* dd_doc_rc_get(dd_doc_rc_t* rc, uint32_t docno, uint32_t* out_len)
{
    dd_slot_t slot;
    if (!dd_doc_rc_slot(rc, docno, &slot))
        return NULL;
    return dd_doc_rc_get_slot(rc, slot, out_len);
}

const uint8_t* dd_doc_rc_get_with_fidx(dd_doc_rc_t* rc, uint32_t docno, uint32_t* out_len,
    const uint8_t** out_fidx, uint16_t* out_bson_off)
{
    dd_slot_t slot;
    if (out_fidx)
        *out_fidx = NULL;
    if (out_bson_off)
        *out_bson_off = 0u;
    if (!dd_doc_rc_slot(rc, docno, &slot))
        return NULL;
    return dd_doc_rc_get_slot_with_fidx(rc, slot, out_len, out_fidx, out_bson_off);
}

int dd_docstore_snap_slots(dd_docstore_t* ds, dd_slot_t** out_slots, uint32_t* out_nslots)
{
    uint32_t nslots = dd_docstore_nslots(ds);
    *out_nslots = nslots;
    if (nslots == 0u) {
        *out_slots = NULL;
        return DDDS_OK;
    }
    dd_slot_t* arr = (dd_slot_t*)calloc(nslots, sizeof(*arr));
    if (!arr)
        return DDDS_ERR_OOM;
    uint32_t n_l2 = (nslots + ds->l2_cap - 1u) / ds->l2_cap;
    for (uint32_t li = 0u; li < n_l2; li++) {
        if (li >= ds->l2_parts_cap || ds->l2_parts[li] == 0u)
            continue;
        uint32_t l2_pid = ds->l2_parts[li] - 1u;
        const void* ptr = NULL;
        int rc = ddds_part_acquire_ro(ds->st, l2_pid, &ptr);
        if (rc != DDDS_OK) {
            free(arr);
            return rc;
        }
        uint32_t base = li * ds->l2_cap;
        uint32_t cnt = ds->l2_cap;
        if (base + cnt > nslots)
            cnt = nslots - base;
        memcpy(arr + base, (const uint8_t*)ptr + sizeof(dd_dir_hdr_t), (size_t)cnt * sizeof(dd_slot_t));
        ddds_part_release_ro(ds->st, l2_pid);
    }
    *out_slots = arr;
    return DDDS_OK;
}

void dd_docstore_prefetch_docs(dd_docstore_t* ds, const uint32_t* docnos, uint32_t n, int keep_hot)
{
    if (!ds || !ds->is_disk || !docnos || n < 8u)
        return;
    uint32_t cap = n > 256u ? 256u : n;
    uint32_t pids[256];
    uint32_t np = 0u;
    dd_doc_rc_t rc;
    dd_doc_rc_init(&rc, ds, 0);
    for (uint32_t i = 0u; i < cap; i++) {
        dd_slot_t sl;
        if (dd_doc_rc_slot(&rc, docnos[i], &sl) && sl.p1 != 0u && sl.p1 != DD_SLOT_LARGE_P1)
            pids[np++] = sl.p1 - 1u;
    }
    dd_doc_rc_release(&rc);
    if (np < 2u)
        return;
    for (uint32_t i = 1u; i < np; i++) {
        uint32_t key = pids[i];
        uint32_t j = i;
        while (j > 0u && pids[j - 1u] > key) {
            pids[j] = pids[j - 1u];
            j--;
        }
        pids[j] = key;
    }
    uint32_t uniq = 1u;
    for (uint32_t i = 1u; i < np; i++) {
        if (pids[i] != pids[uniq - 1u])
            pids[uniq++] = pids[i];
    }
    if (uniq >= 2u)
        ddds_part_prefetch(ds->st, pids, uniq, keep_hot);
}

int dd_docstore_scan(dd_docstore_t* ds, int evict_cold, dd_doc_scan_fn fn, void* ud)
{
    if (!ds || !fn)
        return DDDS_ERR_INVALID;
    const dd_ds_smeta_t* sm = ds_smeta_const(ds);
    uint32_t cur = sm->data_head_p1;
    uint32_t prev_sid = DDDS_INVALID_ID;
    int stopped = 0;
    int check_l2 = ds->npend_dels > 0u;
    dd_doc_rc_t l2rc;
    if (check_l2)
        dd_doc_rc_init(&l2rc, ds, 0);

    while (cur != 0u && !stopped) {
        uint32_t pid = cur - 1u;
        uint32_t cur_sid = evict_cold ? ddds_part_slab_id(ds->st, pid) : DDDS_INVALID_ID;
        const void* ptr = NULL;
        int rc = ddds_part_acquire_ro(ds->st, pid, &ptr);
        if (rc != DDDS_OK) {
            if (check_l2)
                dd_doc_rc_release(&l2rc);
            return rc;
        }
        const dd_data_part_hdr_t* h = (const dd_data_part_hdr_t*)ptr;
        uint32_t next_p1 = h->next_p1;
        uint32_t used = h->used;
        uint32_t off = (uint32_t)sizeof(dd_data_part_hdr_t);
        if (!check_l2) {
            while (off + (uint32_t)sizeof(dd_rec_hdr_t) <= used) {
                const dd_rec_hdr_t* rec = (const dd_rec_hdr_t*)(const void*)((const uint8_t*)ptr + off);
                uint32_t step = (uint32_t)sizeof(dd_rec_hdr_t) + rec->alloc_cap;
                if (off + step > used)
                    break;
                if (rec->docno != UINT32_MAX) {
                    const uint8_t* pay = (const uint8_t*)ptr + off + sizeof(dd_rec_hdr_t);
                    const uint8_t* bson = pay + rec->bson_off;
                    uint32_t blen = dyn_bson_rd32(bson);
                    const uint8_t* fidx = ((rec->flags & DD_REC_FLAG_FIDX) != 0u && rec->bson_off > 0u) ? pay : NULL;
                    int cbr = fn(ud, rec->docno, bson, blen, fidx, rec->bson_off);
                    if (cbr != 0) {
                        stopped = cbr;
                        break;
                    }
                }
                off += step;
            }
        } else {
            while (off + (uint32_t)sizeof(dd_rec_hdr_t) <= used) {
                const dd_rec_hdr_t* rec = (const dd_rec_hdr_t*)(const void*)((const uint8_t*)ptr + off);
                uint32_t step = (uint32_t)sizeof(dd_rec_hdr_t) + rec->alloc_cap;
                if (off + step > used)
                    break;
                if (rec->docno != UINT32_MAX && rec->docno < sm->nslots) {
                    dd_slot_t live_slot;
                    if (dd_doc_rc_slot(&l2rc, rec->docno, &live_slot) && live_slot.p1 == pid + 1u
                        && live_slot.off == off) {
                        const uint8_t* pay = (const uint8_t*)ptr + off + sizeof(dd_rec_hdr_t);
                        const uint8_t* bson = pay + rec->bson_off;
                        uint32_t blen = dyn_bson_rd32(bson);
                        const uint8_t* fidx = ((rec->flags & DD_REC_FLAG_FIDX) != 0u && rec->bson_off > 0u) ? pay : NULL;
                        int cbr = fn(ud, rec->docno, bson, blen, fidx, rec->bson_off);
                        if (cbr != 0) {
                            stopped = cbr;
                            break;
                        }
                    }
                }
                off += step;
            }
        }
        ddds_part_release_ro(ds->st, pid);
        if (evict_cold && prev_sid != DDDS_INVALID_ID && cur_sid != prev_sid)
            ddds_store_evict_slab(ds->st, prev_sid);
        prev_sid = cur_sid;
        cur = next_p1;
    }
    if (check_l2)
        dd_doc_rc_release(&l2rc);
    if (evict_cold && prev_sid != DDDS_INVALID_ID)
        ddds_store_evict_slab(ds->st, prev_sid);

    if (!stopped) {
        for (uint32_t i = 0u; i < ds->nlarge; i++) {
            const dd_large_ent_t* e = &ds->large[i];
            if ((e->flags & 4u) != 0u)
                continue;
            int cbr = fn(ud, e->docno, e->ptr, e->bson_len, NULL, 0u);
            if (cbr != 0)
                return cbr;
        }
    }
    return stopped;
}

int dd_docstore_compact(dd_docstore_t* ds)
{
    if (!ds)
        return DDDS_ERR_INVALID;
    if (ds->read_only)
        return DDDS_ERR_RDONLY;
    dd_ds_smeta_t* sm = ds_smeta(ds);
    if (sm->dead_bytes == 0u)
        return ddds_store_compact(ds->st);

    // Collect list of existing data partitions
    uint32_t old_cnt = 0u, old_cap = sm->data_part_count ? sm->data_part_count : 1u;
    uint32_t* old_pids = (uint32_t*)malloc((size_t)old_cap * sizeof(*old_pids));
    if (!old_pids)
        return DDDS_ERR_OOM;
    uint32_t cur = sm->data_head_p1;
    uint32_t max_hops = ddds_store_part_count(ds->st) + 1u;
    while (cur != 0u) {
        if (old_cnt >= max_hops) {
            free(old_pids);
            return DDDS_ERR_CORRUPT;
        }
        uint32_t pid = cur - 1u;
        if (old_cnt == old_cap) {
            if (old_cap > (UINT32_MAX >> 1)) {
                free(old_pids);
                return DDDS_ERR_OOM;
            }
            uint32_t nc = old_cap << 1;
            uint32_t* np = (uint32_t*)realloc(old_pids, (size_t)nc * sizeof(*np));
            if (!np) {
                free(old_pids);
                return DDDS_ERR_OOM;
            }
            old_pids = np;
            old_cap = nc;
        }
        old_pids[old_cnt++] = pid;
        const void* ptr = NULL;
        int wrc = ddds_part_acquire_ro(ds->st, pid, &ptr);
        if (wrc != DDDS_OK) {
            free(old_pids);
            return wrc;
        }
        cur = ((const dd_data_part_hdr_t*)ptr)->next_p1;
        ddds_part_release_ro(ds->st, pid);
    }

    // Track undo entries so mid-way failure restores every modified L2 slot cleanly
    typedef struct {
        uint32_t docno;
        dd_slot_t old_slot;
    } ds_undo_t;
    ds_undo_t* undo = NULL;
    uint32_t nundo = 0u, capundo = 0u;

    // Start a fresh packed data chain while keeping docno completely stable!
    uint32_t saved_head = sm->data_head_p1;
    uint32_t saved_tail = sm->data_tail_p1;
    uint32_t saved_cnt = sm->data_part_count;
    uint32_t saved_app = ds->append_p1;
    uint32_t saved_hints[8];
    uint32_t saved_hpos = ds->free_hint_pos;
    memcpy(saved_hints, ds->free_hint_p1, sizeof(saved_hints));
    sm->data_head_p1 = 0u;
    sm->data_tail_p1 = 0u;
    sm->data_part_count = 0u;
    ds->append_p1 = 0u;
    memset(ds->free_hint_p1, 0, sizeof(ds->free_hint_p1));
    ds->free_hint_pos = 0u;

    int rc = DDDS_OK;
    for (uint32_t i = 0u; i < old_cnt && rc == DDDS_OK; i++) {
        uint32_t pid = old_pids[i];
        const void* ptr = NULL;
        rc = ddds_part_acquire_ro(ds->st, pid, &ptr);
        if (rc != DDDS_OK)
            break;
        const dd_data_part_hdr_t* h = (const dd_data_part_hdr_t*)ptr;
        uint32_t used = h->used;
        uint32_t off = (uint32_t)sizeof(dd_data_part_hdr_t);
        while (off + (uint32_t)sizeof(dd_rec_hdr_t) <= used) {
            const dd_rec_hdr_t* rec = (const dd_rec_hdr_t*)(const void*)((const uint8_t*)ptr + off);
            uint32_t step = (uint32_t)sizeof(dd_rec_hdr_t) + rec->alloc_cap;
            if (off + step > used)
                break;
            if (rec->docno != UINT32_MAX) {
                dd_slot_t cur_slot;
                if (ds_read_slot(ds, rec->docno, &cur_slot) == DDDS_OK && cur_slot.p1 == pid + 1u
                    && cur_slot.off == off) {
                    if (nundo == capundo) {
                        uint32_t nc = capundo ? (capundo << 1) : 64u;
                        ds_undo_t* nu = (ds_undo_t*)realloc(undo, (size_t)nc * sizeof(*nu));
                        if (!nu) {
                            rc = DDDS_ERR_OOM;
                            break;
                        }
                        undo = nu;
                        capundo = nc;
                    }
                    const uint8_t* bson = (const uint8_t*)ptr + off + sizeof(dd_rec_hdr_t) + rec->bson_off;
                    uint32_t blen = dyn_bson_rd32(bson);
                    dd_slot_t new_slot;
                    rc = ds_append_record(ds, rec->docno, bson, blen, &new_slot);
                    if (rc != DDDS_OK)
                        break;
                    rc = ds_write_slot(ds, rec->docno, new_slot);
                    if (rc != DDDS_OK)
                        break;
                    undo[nundo].docno = rec->docno;
                    undo[nundo].old_slot = cur_slot;
                    nundo++;
                }
            }
            off += step;
        }
        ddds_part_release_ro(ds->st, pid);
    }

    if (rc != DDDS_OK) {
        // Roll back every modified L2 slot and free any newly allocated partitions
        for (uint32_t i = 0u; i < nundo; i++)
            (void)ds_write_slot(ds, undo[i].docno, undo[i].old_slot);
        uint32_t nc = sm->data_head_p1;
        while (nc != 0u) {
            uint32_t npid = nc - 1u;
            const void* ptr = NULL;
            uint32_t next_p1 = 0u;
            if (ddds_part_acquire_ro(ds->st, npid, &ptr) == DDDS_OK) {
                next_p1 = ((const dd_data_part_hdr_t*)ptr)->next_p1;
                ddds_part_release_ro(ds->st, npid);
            }
            (void)ddds_part_free(ds->st, npid);
            nc = next_p1;
        }
        sm->data_head_p1 = saved_head;
        sm->data_tail_p1 = saved_tail;
        sm->data_part_count = saved_cnt;
        ds->append_p1 = saved_app;
        memcpy(ds->free_hint_p1, saved_hints, sizeof(saved_hints));
        ds->free_hint_pos = saved_hpos;
        free(undo);
        free(old_pids);
        return rc;
    }

    free(undo);
    for (uint32_t i = 0u; i < old_cnt; i++)
        (void)ds_part_free_or_retire(ds, old_pids[i]);
    free(old_pids);
    sm->dead_bytes = 0u;
    ddds_store_mark_meta_dirty(ds->st);
    return ddds_store_compact(ds->st);
}

int dd_docstore_persist(dd_docstore_t* ds, int full)
{
    if (!ds)
        return DDDS_ERR_INVALID;
    if (!ds->is_disk)
        return DDDS_OK;
    if (ds->read_only)
        return DDDS_ERR_RDONLY;
    // Persist any dirty oversized doc files first (user-triggered ONLY!)
    int any_large = 0;
    for (uint32_t i = 0u; i < ds->nlarge; i++) {
        dd_large_ent_t* e = &ds->large[i];
        if ((e->flags & 2u) != 0u && e->fd >= 0) {
            int rc = ddds_sys_barrier(e->fd, full);
            if (rc != DDDS_OK)
                return rc;
            e->flags &= ~2u;
            any_large = 1;
        }
    }
    if (any_large && ds->dir_path) {
        int dfd = open(ds->dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            int rc = ddds_sys_barrier(dfd, full);
            close(dfd);
            if (rc != DDDS_OK)
                return rc;
        }
    }
    return ddds_store_persist(ds->st, full);
}

int dd_docstore_verify(dd_docstore_t* ds)
{
    if (!ds)
        return DDDS_ERR_INVALID;
    int rc = ddds_store_verify(ds->st);
    if (rc != DDDS_OK)
        return rc;
    const dd_ds_smeta_t* sm = ds_smeta_const(ds);
    if (sm->magic != DD_DS_MAGIC || sm->version != DD_DS_VERSION)
        return DDDS_ERR_CORRUPT;
    rc = ds_verify_data_chain(ds);
    if (rc != DDDS_OK)
        return rc;
    return ds_verify_and_load_large(ds, 0);
}

void dd_docstore_evict_cold(dd_docstore_t* ds)
{
    if (!ds || !ds->st)
        return;
    ddds_store_evict_cold(ds->st);
}

void dd_docstore_stats(dd_docstore_t* ds, ddds_stats_t* out)
{
    if (!ds || !out)
        return;
    ddds_store_stats(ds->st, out);
    out->disk_bytes += ds_smeta_const(ds)->large_bytes;
}

uint64_t dd_docstore_disk_bytes(const dd_docstore_t* ds)
{
    return (ds && ds->st) ? (ddds_store_disk_bytes(ds->st) + ds_smeta_const(ds)->large_bytes) : 0u;
}

ddds_store_t* dd_docstore_store(dd_docstore_t* ds)
{
    return ds ? ds->st : NULL;
}

int dd_docstore_dup_dirty_large_fds(dd_docstore_t* ds, int** out_fds, uint32_t* out_n, uint32_t* out_cap, int* out_dir_fd)
{
    if (!ds || !ds->is_disk)
        return DDDS_OK;
    int any = 0;
    for (uint32_t i = 0u; i < ds->nlarge; i++) {
        dd_large_ent_t* e = &ds->large[i];
        if ((e->flags & 2u) != 0u && e->fd >= 0) {
            if (*out_n == *out_cap) {
                uint32_t nc = *out_cap ? (*out_cap * 2u) : 8u;
                int* nf = (int*)realloc(*out_fds, (size_t)nc * sizeof(int));
                if (!nf)
                    return DDDS_ERR_OOM;
                *out_fds = nf;
                *out_cap = nc;
            }
            int dfd = fcntl(e->fd, F_DUPFD_CLOEXEC, 0);
            if (dfd < 0)
                return DDDS_ERR_IO;
            (*out_fds)[(*out_n)++] = dfd;
            e->flags = (uint8_t)((e->flags & ~2u) | 4u);
            any = 1;
        }
    }
    if (any && out_dir_fd && *out_dir_fd < 0 && ds->dir_path)
        *out_dir_fd = open(ds->dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    return DDDS_OK;
}

void dd_docstore_clear_dirty_large(dd_docstore_t* ds, int committed)
{
    if (!ds)
        return;
    for (uint32_t i = 0u; i < ds->nlarge; i++) {
        if ((ds->large[i].flags & 4u) != 0u) {
            ds->large[i].flags &= ~4u;
            if (!committed)
                ds->large[i].flags |= 2u;
        }
    }
}
