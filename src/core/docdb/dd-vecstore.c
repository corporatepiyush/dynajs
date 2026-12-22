#include "dd-vecstore.h"
#include "dd-catalog.h"
#include "../dyn-par.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    uint32_t magic;
    uint32_t level;
    uint32_t count;
    uint32_t rsv[5];
} vs_dir_hdr_t;

_Static_assert(sizeof(vs_dir_hdr_t) == 32, "vs_dir_hdr_t must be 32 bytes");

static inline dd_vs_smeta_t* vs_smeta(dd_vecstore_t* vs)
{
    return (dd_vs_smeta_t*)ddvs_store_smeta(vs->st);
}

static inline const dd_vs_smeta_t* vs_smeta_const(const dd_vecstore_t* vs)
{
    return (const dd_vs_smeta_t*)ddvs_store_smeta_const(vs->st);
}

static inline uint32_t vs_align8(uint32_t x)
{
    return (x + 7u) & ~7u;
}

static inline uint32_t vs_align64(uint32_t x)
{
    return (x + 63u) & ~63u;
}

static inline uint64_t vs_align64_u64(uint64_t x)
{
    return (x + 63ull) & ~63ull;
}

static inline uint32_t vs_div_u32(uint32_t x, uint32_t d, uint64_t inv)
{
    if (d <= 1u)
        return x;
#if defined(__SIZEOF_INT128__)
    return (uint32_t)(((__uint128_t)x * inv) >> 64);
#else
    return x / d;
#endif
}

static inline size_t vs_elem_size(uint8_t precision)
{
    return precision == DD_VEC_F32 ? sizeof(float) : sizeof(double);
}

static uint32_t vs_choose_part_size(uint32_t req_ps, uint32_t dim, uint8_t precision)
{
    uint32_t ps = req_ps ? req_ps : DDVS_DEFAULT_PART_SIZE;
    if (ps < DDVS_MIN_PART_SIZE)
        ps = DDVS_MIN_PART_SIZE;
    // Minimum needed for at least 1 row: 64 hdr + 64 tile header/align + dim*esz + 64 tail align
    uint64_t min_need = 192ull + (uint64_t)dim * vs_elem_size(precision);
    while ((uint64_t)ps < min_need && ps < DDVS_MAX_PART_SIZE)
        ps <<= 1;
    if (ps > DDVS_MAX_PART_SIZE)
        ps = DDVS_MAX_PART_SIZE;
    return ps;
}

static void vs_compute_layout(uint32_t part_size, uint32_t dim, uint8_t precision, uint32_t* out_rows,
    uint32_t* out_tile_rows, uint32_t* out_tile_bytes, uint32_t* out_docno_off, uint32_t* out_norm_off,
    uint32_t* out_vec_off)
{
    size_t esz = vs_elem_size(precision);
    uint32_t avail_part = part_size > 128u ? part_size - 64u : 64u;
    uint32_t tile_target = (part_size > DDVS_MIN_PART_SIZE) ? (DDVS_MIN_PART_SIZE - 64u) : avail_part;
    uint64_t row_bytes = (uint64_t)dim * esz + sizeof(double) + sizeof(uint32_t);
    uint32_t trows = (uint32_t)(tile_target / row_bytes);
    if (trows == 0u)
        trows = 1u;
    for (;;) {
        uint32_t doff = 0u;
        uint32_t noff = vs_align8(trows * 4u);
        uint32_t voff = vs_align64(noff + trows * 8u);
        uint64_t tbytes = vs_align64_u64((uint64_t)voff + (uint64_t)trows * (uint64_t)dim * esz);
        if ((tbytes <= tile_target && tbytes <= avail_part) || trows == 1u) {
            uint32_t ntiles = (tbytes > 0u && tbytes <= avail_part) ? (uint32_t)(avail_part / tbytes) : 1u;
            if (ntiles == 0u)
                ntiles = 1u;
            *out_tile_rows = trows;
            *out_tile_bytes = (uint32_t)tbytes;
            *out_rows = ntiles * trows;
            *out_docno_off = doff;
            *out_norm_off = noff;
            *out_vec_off = voff;
            return;
        }
        trows--;
    }
}

static inline void vs_write_row_vec(uint8_t* page, uint32_t vec_off, uint32_t row, uint32_t dim, uint8_t precision,
    const double* vec)
{
    if (precision == DD_VEC_F32) {
        float* dst = (float*)(void*)(page + vec_off) + (size_t)row * dim;
        for (uint32_t j = 0u; j < dim; j++)
            dst[j] = (float)vec[j];
    } else {
        double* dst = (double*)(void*)(page + vec_off) + (size_t)row * dim;
        memcpy(dst, vec, (size_t)dim * sizeof(double));
    }
}

static int vs_ensure_l2_cache(dd_vecstore_t* vs, uint32_t l2_idx)
{
    if (l2_idx < vs->l2_parts_cap)
        return DDVS_OK;
    if (l2_idx >= (1u << 26))
        return DDVS_ERR_OOM;
    uint32_t nc = vs->l2_parts_cap ? vs->l2_parts_cap : 16u;
    while (nc <= l2_idx)
        nc <<= 1;
    uint32_t* np = (uint32_t*)calloc((size_t)nc, sizeof(*np));
    if (!np)
        return DDVS_ERR_OOM;
    if (vs->l2_parts && vs->l2_parts_cap > 0u)
        memcpy(np, vs->l2_parts, (size_t)vs->l2_parts_cap * sizeof(*np));
    free(vs->l2_parts);
    vs->l2_parts = np;
    vs->l2_parts_cap = nc;
    return DDVS_OK;
}

static int vs_rebuild_l2_cache(dd_vecstore_t* vs)
{
    const dd_vs_smeta_t* sm = vs_smeta_const(vs);
    for (uint32_t r = 0u; r < DD_VS_L1_ROOTS; r++) {
        uint32_t l1_p1 = sm->l1_roots[r];
        if (l1_p1 == 0u)
            continue;
        const void* ptr = NULL;
        int rc = ddvs_part_acquire_ro(vs->st, l1_p1 - 1u, &ptr);
        if (rc != DDVS_OK)
            return rc;
        const vs_dir_hdr_t* dh = (const vs_dir_hdr_t*)ptr;
        if (dh->magic != DD_VDIR_MAGIC || dh->level != 1u) {
            ddvs_part_release_ro(vs->st, l1_p1 - 1u);
            return DDVS_ERR_CORRUPT;
        }
        const uint32_t* l2_arr = (const uint32_t*)(const void*)((const uint8_t*)ptr + sizeof(*dh));
        const ddvs_part_entry_t* pe = ddvs_store_part_entry_const(vs->st, l1_p1 - 1u);
        uint32_t scan_lim = vs->l1_cap;
        if (pe && pe->used_bytes >= sizeof(*dh) && pe->used_bytes < vs->part_size) {
            uint32_t ulim = (pe->used_bytes - (uint32_t)sizeof(*dh)) / (uint32_t)sizeof(uint32_t);
            if (ulim < scan_lim)
                scan_lim = ulim;
        }
        uint32_t target = dh->count;
        uint32_t seen = 0u;
        for (uint32_t i = 0u; i < scan_lim && seen < target; i++) {
            if (l2_arr[i] == 0u)
                continue;
            seen++;
            uint32_t l2_idx = r * vs->l1_cap + i;
            rc = vs_ensure_l2_cache(vs, l2_idx);
            if (rc != DDVS_OK) {
                ddvs_part_release_ro(vs->st, l1_p1 - 1u);
                return rc;
            }
            vs->l2_parts[l2_idx] = l2_arr[i];
        }
        ddvs_part_release_ro(vs->st, l1_p1 - 1u);
        if (seen != target)
            return DDVS_ERR_CORRUPT;
    }
    return DDVS_OK;
}

static int vs_ensure_l2_part(dd_vecstore_t* vs, uint32_t docno, uint32_t* out_l2_pid, uint32_t* out_l2_slot)
{
    uint32_t l2_idx = vs_div_u32(docno, vs->l2_cap, vs->l2_inv);
    uint32_t l2_slot = docno - l2_idx * vs->l2_cap;
    *out_l2_slot = l2_slot;
    if (l2_idx < vs->l2_parts_cap && vs->l2_parts[l2_idx] != 0u) {
        *out_l2_pid = vs->l2_parts[l2_idx] - 1u;
        return DDVS_OK;
    }
    uint32_t r = l2_idx / vs->l1_cap;
    uint32_t l1_slot = l2_idx % vs->l1_cap;
    if (r >= DD_VS_L1_ROOTS)
        return DDVS_ERR_FULL;
    int rc = vs_ensure_l2_cache(vs, l2_idx);
    if (rc != DDVS_OK)
        return rc;
    dd_vs_smeta_t* sm = vs_smeta(vs);
    uint32_t l1_p1 = sm->l1_roots[r];
    if (l1_p1 == 0u) {
        uint32_t l1_pid = 0u;
        rc = ddvs_part_alloc(vs->st, DDVS_PART_ACTIVE, &l1_pid);
        if (rc != DDVS_OK)
            return rc;
        void* ptr = NULL;
        rc = ddvs_part_acquire_rw(vs->st, l1_pid, &ptr);
        if (rc != DDVS_OK) {
            (void)ddvs_part_free(vs->st, l1_pid);
            return rc;
        }
        vs_dir_hdr_t* dh = (vs_dir_hdr_t*)ptr;
        dh->magic = DD_VDIR_MAGIC;
        dh->level = 1u;
        dh->count = 0u;
        ddvs_part_set_used(vs->st, l1_pid, (uint32_t)sizeof(vs_dir_hdr_t));
        ddvs_part_release_rw(vs->st, l1_pid, 1);
        l1_p1 = l1_pid + 1u;
        sm->l1_roots[r] = l1_p1;
        ddvs_store_mark_meta_dirty(vs->st);
    }
    uint32_t l2_pid = 0u;
    rc = ddvs_part_alloc(vs->st, DDVS_PART_ACTIVE, &l2_pid);
    if (rc != DDVS_OK)
        return rc;
    void* l2_ptr = NULL;
    rc = ddvs_part_acquire_rw(vs->st, l2_pid, &l2_ptr);
    if (rc != DDVS_OK) {
        (void)ddvs_part_free(vs->st, l2_pid);
        return rc;
    }
    vs_dir_hdr_t* dh2 = (vs_dir_hdr_t*)l2_ptr;
    dh2->magic = DD_VDIR_MAGIC;
    dh2->level = 2u;
    dh2->count = 0u;
    ddvs_part_set_used(vs->st, l2_pid, (uint32_t)sizeof(vs_dir_hdr_t));
    ddvs_part_release_rw(vs->st, l2_pid, 1);

    void* l1_ptr = NULL;
    rc = ddvs_part_acquire_rw(vs->st, l1_p1 - 1u, &l1_ptr);
    if (rc != DDVS_OK) {
        (void)ddvs_part_free(vs->st, l2_pid);
        return rc;
    }
    uint32_t* l2_arr = (uint32_t*)(void*)((uint8_t*)l1_ptr + sizeof(vs_dir_hdr_t));
    l2_arr[l1_slot] = l2_pid + 1u;
    ((vs_dir_hdr_t*)l1_ptr)->count++;
    ddvs_part_set_used(vs->st, l1_p1 - 1u, (uint32_t)sizeof(vs_dir_hdr_t) + (l1_slot + 1u) * (uint32_t)sizeof(uint32_t));
    ddvs_part_release_rw(vs->st, l1_p1 - 1u, 1);

    vs->l2_parts[l2_idx] = l2_pid + 1u;
    *out_l2_pid = l2_pid;
    return DDVS_OK;
}

static int vs_read_slot(dd_vecstore_t* vs, uint32_t docno, dd_vslot_t* out)
{
    uint32_t l2_idx = vs_div_u32(docno, vs->l2_cap, vs->l2_inv);
    uint32_t l2_slot = docno - l2_idx * vs->l2_cap;
    if (l2_idx >= vs->l2_parts_cap || vs->l2_parts[l2_idx] == 0u) {
        out->block_p1 = 0u;
        out->row_idx = 0u;
        return DDVS_OK;
    }
    const void* ptr = NULL;
    int rc = ddvs_part_acquire_ro(vs->st, vs->l2_parts[l2_idx] - 1u, &ptr);
    if (rc != DDVS_OK)
        return rc;
    const dd_vslot_t* slots = (const dd_vslot_t*)(const void*)((const uint8_t*)ptr + sizeof(vs_dir_hdr_t));
    *out = slots[l2_slot];
    ddvs_part_release_ro(vs->st, vs->l2_parts[l2_idx] - 1u);
    return DDVS_OK;
}

static int vs_write_slot(dd_vecstore_t* vs, uint32_t docno, dd_vslot_t val)
{
    uint32_t l2_pid = 0u, l2_slot = 0u;
    int rc = vs_ensure_l2_part(vs, docno, &l2_pid, &l2_slot);
    if (rc != DDVS_OK)
        return rc;
    void* ptr = NULL;
    rc = ddvs_part_acquire_rw(vs->st, l2_pid, &ptr);
    if (rc != DDVS_OK)
        return rc;
    dd_vslot_t* slots = (dd_vslot_t*)(void*)((uint8_t*)ptr + sizeof(vs_dir_hdr_t));
    slots[l2_slot] = val;
    ddvs_part_set_used(vs->st, l2_pid, (uint32_t)sizeof(vs_dir_hdr_t) + (l2_slot + 1u) * (uint32_t)sizeof(dd_vslot_t));
    ddvs_part_release_rw(vs->st, l2_pid, 1);
    return DDVS_OK;
}

static int vs_alloc_block(dd_vecstore_t* vs, uint32_t* out_pid)
{
    uint32_t pid = 0u;
    int rc = ddvs_part_alloc(vs->st, DDVS_PART_ACTIVE, &pid);
    if (rc != DDVS_OK)
        return rc;
    dd_vs_smeta_t* sm = vs_smeta(vs);
    uint32_t prev_p1 = sm->block_tail_p1;
    void* ptr = NULL;
    rc = ddvs_part_acquire_rw(vs->st, pid, &ptr);
    if (rc != DDVS_OK) {
        (void)ddvs_part_free(vs->st, pid);
        return rc;
    }
    dd_vblk_hdr_t* h = (dd_vblk_hdr_t*)ptr;
    memset(h, 0, sizeof(*h));
    h->magic = DD_VBLK_MAGIC;
    h->prev_p1 = prev_p1;
    h->next_p1 = 0u;
    h->used_rows = 0u;
    h->live_rows = 0u;
    h->cap_rows = vs->rows_per_block;
    h->docno_off = vs->docno_off;
    h->norm_off = vs->norm_off;
    h->vec_off = vs->vec_off;
    h->rsv[0] = vs->precision;
    h->rsv[1] = vs->tile_rows;
    h->rsv[2] = vs->tile_bytes;
    ddvs_part_set_used(vs->st, pid, (uint32_t)sizeof(dd_vblk_hdr_t));
    ddvs_part_release_rw(vs->st, pid, 1);

    if (prev_p1 != 0u) {
        void* pptr = NULL;
        rc = ddvs_part_acquire_rw(vs->st, prev_p1 - 1u, &pptr);
        if (rc != DDVS_OK) {
            (void)ddvs_part_free(vs->st, pid);
            return rc;
        }
        ((dd_vblk_hdr_t*)pptr)->next_p1 = pid + 1u;
        ddvs_part_release_rw(vs->st, prev_p1 - 1u, 1);
    } else {
        sm->block_head_p1 = pid + 1u;
    }
    sm->block_tail_p1 = pid + 1u;
    sm->block_count++;
    ddvs_store_mark_meta_dirty(vs->st);
    *out_pid = pid;
    return DDVS_OK;
}

static void vs_destroy_now(dd_vecstore_t* vs)
{
    if (!vs)
        return;
    free(vs->l2_parts);
    if (vs->st)
        ddvs_store_close(vs->st);
    if (vs->unlink_on_close && vs->dir_path) {
        (void)dd_rmdir_rf(vs->dir_path);
        if (vs->parent_dir)
            (void)rmdir(vs->parent_dir);
    }
    free(vs->parent_dir);
    free(vs->dir_path);
    free(vs->field_path);
    pthread_rwlock_destroy(&vs->rwlock);
    free(vs);
}

int dd_vecstore_create(dd_vecstore_t** out, const char* dir_path, uint32_t vec_id, const char* field_path,
    size_t field_path_len, uint32_t dim, uint8_t precision, const ddvs_opts_t* opts)
{
    *out = NULL;
    if (!field_path || field_path_len == 0u || field_path_len >= DD_VS_PATH_MAX || dim == 0u || dim > 65536u
        || precision > DD_VEC_F32)
        return DDVS_ERR_INVALID;
    dd_vecstore_t* vs = (dd_vecstore_t*)calloc(1, sizeof(*vs));
    if (!vs)
        return DDVS_ERR_OOM;
    if (pthread_rwlock_init(&vs->rwlock, NULL) != 0) {
        free(vs);
        return DDVS_ERR_IO;
    }
    atomic_init(&vs->refs, 1u);
    vs->vec_id = vec_id;
    vs->dim = dim;
    vs->precision = precision;
    vs->field_path = (char*)malloc(field_path_len + 1u);
    if (!vs->field_path) {
        pthread_rwlock_destroy(&vs->rwlock);
        free(vs);
        return DDVS_ERR_OOM;
    }
    memcpy(vs->field_path, field_path, field_path_len);
    vs->field_path[field_path_len] = '\0';
    vs->field_path_len = field_path_len;
    if (dir_path) {
        vs->dir_path = strdup(dir_path);
        if (!vs->dir_path) {
            free(vs->field_path);
            pthread_rwlock_destroy(&vs->rwlock);
            free(vs);
            return DDVS_ERR_OOM;
        }
    }
    ddvs_opts_t mopts = { 0 };
    if (opts)
        mopts = *opts;
    mopts.path = dir_path;
    mopts.partition_size = vs_choose_part_size(mopts.partition_size, dim, precision);

    int rc = ddvs_store_create(DDVS_KIND_DOC_VEC, &mopts, &vs->st);
    if (rc != DDVS_OK) {
        free(vs->dir_path);
        free(vs->field_path);
        pthread_rwlock_destroy(&vs->rwlock);
        free(vs);
        return rc;
    }
    // Keep directory and freshly allocated sparse slabs MADV_RANDOM to avoid 16 MiB Linux unwritten-extent readahead
    ddvs_store_set_sequential(vs->st, 0);
    vs->part_size = ddvs_store_part_size(vs->st);
    vs_compute_layout(vs->part_size, dim, precision, &vs->rows_per_block, &vs->tile_rows, &vs->tile_bytes,
        &vs->docno_off, &vs->norm_off, &vs->vec_off);
    vs->l2_cap = (vs->part_size - (uint32_t)sizeof(vs_dir_hdr_t)) / (uint32_t)sizeof(dd_vslot_t);
    vs->l1_cap = (vs->part_size - (uint32_t)sizeof(vs_dir_hdr_t)) / (uint32_t)sizeof(uint32_t);
    vs->l2_inv = vs->l2_cap > 1u ? (UINT64_MAX / (uint64_t)vs->l2_cap + 1u) : 0u;
    vs->tile_inv = vs->tile_rows > 1u ? (UINT64_MAX / (uint64_t)vs->tile_rows + 1u) : 0u;
    vs->is_disk = ddvs_store_is_disk(vs->st) ? 1u : 0u;
    vs->read_only = ddvs_store_is_readonly(vs->st) ? 1u : 0u;

    dd_vs_smeta_t* sm = vs_smeta(vs);
    memset(sm, 0, sizeof(*sm));
    sm->magic = DD_VS_MAGIC;
    sm->version = DD_VS_VERSION;
    sm->dim = dim;
    sm->precision = precision;
    sm->rows_per_block = vs->rows_per_block;
    sm->l2_cap = vs->l2_cap;
    sm->l1_cap = vs->l1_cap;
    sm->path_len = (uint32_t)(field_path_len < DD_VS_PATH_MAX - 1u ? field_path_len : DD_VS_PATH_MAX - 1u);
    memcpy(sm->path, field_path, sm->path_len);
    sm->path[sm->path_len] = '\0';
    ddvs_store_mark_meta_dirty(vs->st);

    *out = vs;
    return DDVS_OK;
}

int dd_vecstore_open(dd_vecstore_t** out, const char* dir_path, uint32_t vec_id, const ddvs_opts_t* opts)
{
    *out = NULL;
    if (!dir_path)
        return DDVS_ERR_INVALID;
    dd_vecstore_t* vs = (dd_vecstore_t*)calloc(1, sizeof(*vs));
    if (!vs)
        return DDVS_ERR_OOM;
    if (pthread_rwlock_init(&vs->rwlock, NULL) != 0) {
        free(vs);
        return DDVS_ERR_IO;
    }
    atomic_init(&vs->refs, 1u);
    vs->vec_id = vec_id;
    vs->dir_path = strdup(dir_path);
    if (!vs->dir_path) {
        pthread_rwlock_destroy(&vs->rwlock);
        free(vs);
        return DDVS_ERR_OOM;
    }
    ddvs_opts_t mopts = { 0 };
    if (opts)
        mopts = *opts;
    mopts.path = dir_path;
    // Accept stored partition size (may be scaled for large dim)
    mopts.partition_size = 0u;
    int rc = ddvs_store_open(DDVS_KIND_DOC_VEC, &mopts, &vs->st);
    if (rc != DDVS_OK) {
        free(vs->dir_path);
        pthread_rwlock_destroy(&vs->rwlock);
        free(vs);
        return rc;
    }
    const dd_vs_smeta_t* sm = vs_smeta_const(vs);
    if (sm->magic != DD_VS_MAGIC || sm->version != DD_VS_VERSION || sm->dim == 0u || sm->dim > 65536u
        || sm->precision > DD_VEC_F32 || sm->path_len == 0u || sm->path_len >= DD_VS_PATH_MAX) {
        rc = DDVS_ERR_CORRUPT;
        goto fail;
    }
    // Enable sequential slab readahead on reopen only when multi-block dense vector slabs exist on disk
    ddvs_store_set_sequential(vs->st, sm->block_count > 1u ? 1 : 0);
    vs->dim = sm->dim;
    vs->precision = (uint8_t)sm->precision;
    vs->part_size = ddvs_store_part_size(vs->st);
    vs_compute_layout(vs->part_size, vs->dim, vs->precision, &vs->rows_per_block, &vs->tile_rows, &vs->tile_bytes,
        &vs->docno_off, &vs->norm_off, &vs->vec_off);
    vs->l2_cap = (vs->part_size - (uint32_t)sizeof(vs_dir_hdr_t)) / (uint32_t)sizeof(dd_vslot_t);
    vs->l1_cap = (vs->part_size - (uint32_t)sizeof(vs_dir_hdr_t)) / (uint32_t)sizeof(uint32_t);
    vs->l2_inv = vs->l2_cap > 1u ? (UINT64_MAX / (uint64_t)vs->l2_cap + 1u) : 0u;
    vs->tile_inv = vs->tile_rows > 1u ? (UINT64_MAX / (uint64_t)vs->tile_rows + 1u) : 0u;
    if (sm->rows_per_block != vs->rows_per_block || sm->l2_cap != vs->l2_cap || sm->l1_cap != vs->l1_cap) {
        rc = DDVS_ERR_CORRUPT;
        goto fail;
    }
    vs->is_disk = 1u;
    vs->read_only = ddvs_store_is_readonly(vs->st) ? 1u : 0u;
    vs->field_path = (char*)malloc((size_t)sm->path_len + 1u);
    if (!vs->field_path) {
        rc = DDVS_ERR_OOM;
        goto fail;
    }
    memcpy(vs->field_path, sm->path, sm->path_len);
    vs->field_path[sm->path_len] = '\0';
    vs->field_path_len = sm->path_len;

    rc = vs_rebuild_l2_cache(vs);
    if (rc != DDVS_OK)
        goto fail;
    rc = dd_vecstore_verify(vs);
    if (rc != DDVS_OK)
        goto fail;
    *out = vs;
    return DDVS_OK;

fail:
    vs_destroy_now(vs);
    return rc;
}

void dd_vecstore_retain(dd_vecstore_t* vs)
{
    if (vs)
        atomic_fetch_add_explicit(&vs->refs, 1u, memory_order_relaxed);
}

void dd_vecstore_mark_unlink(dd_vecstore_t* vs)
{
    if (vs)
        vs->unlink_on_close = 1u;
}

void dd_vecstore_set_parent_dir(dd_vecstore_t* vs, const char* parent_dir)
{
    if (!vs || !parent_dir)
        return;
    free(vs->parent_dir);
    vs->parent_dir = strdup(parent_dir);
}

int dd_vecstore_promote_async(dd_vecstore_t* vs)
{
    if (!vs)
        return DDVS_ERR_INVALID;
    pthread_rwlock_wrlock(&vs->rwlock);
    int rc = ddvs_store_promote_if_heap(vs->st);
    pthread_rwlock_unlock(&vs->rwlock);
    return rc;
}

void dd_vecstore_release(dd_vecstore_t* vs)
{
    if (!vs)
        return;
    if (atomic_fetch_sub_explicit(&vs->refs, 1u, memory_order_acq_rel) != 1u)
        return;
    vs_destroy_now(vs);
}

uint64_t dd_vecstore_version(const dd_vecstore_t* vs)
{
    return vs ? vs_smeta_const(vs)->coll_version : 0u;
}

void dd_vecstore_set_version(dd_vecstore_t* vs, uint64_t ver)
{
    if (vs && !vs->read_only) {
        pthread_rwlock_wrlock(&vs->rwlock);
        vs_smeta(vs)->coll_version = ver;
        ddvs_store_mark_meta_dirty(vs->st);
        pthread_rwlock_unlock(&vs->rwlock);
    }
}

uint32_t dd_vecstore_live_count(const dd_vecstore_t* vs)
{
    return vs ? vs_smeta_const(vs)->live_count : 0u;
}

int dd_vecstore_upsert(dd_vecstore_t* vs, uint32_t docno, const double* vec, double inv_norm)
{
    if (!vs || !vec)
        return DDVS_ERR_INVALID;
    if (vs->read_only)
        return DDVS_ERR_RDONLY;
    if (vs->precision == DD_VEC_F32) {
        for (uint32_t j = 0u; j < vs->dim; j++) {
            if (!isfinite(vec[j]) || !isfinite((float)vec[j]))
                return DDVS_ERR_INVALID;
        }
    } else {
        for (uint32_t j = 0u; j < vs->dim; j++) {
            if (!isfinite(vec[j]))
                return DDVS_ERR_INVALID;
        }
    }
    pthread_rwlock_wrlock(&vs->rwlock);
    dd_vslot_t slot;
    int rc = vs_read_slot(vs, docno, &slot);
    if (rc != DDVS_OK) {
        pthread_rwlock_unlock(&vs->rwlock);
        return rc;
    }

    if (slot.block_p1 != 0u) {
        if (slot.row_idx >= vs->rows_per_block) {
            pthread_rwlock_unlock(&vs->rwlock);
            return DDVS_ERR_CORRUPT;
        }
        // In-place O(dim) overwrite of existing row!
        uint32_t bpid = slot.block_p1 - 1u;
        void* ptr = NULL;
        rc = ddvs_part_acquire_rw(vs->st, bpid, &ptr);
        if (rc == DDVS_OK) {
            uint32_t ti = vs_div_u32(slot.row_idx, vs->tile_rows, vs->tile_inv);
            uint32_t lr = slot.row_idx - ti * vs->tile_rows;
            uint8_t* tbase = (uint8_t*)ptr + sizeof(dd_vblk_hdr_t) + (size_t)ti * vs->tile_bytes;
            uint32_t* docnos = (uint32_t*)(void*)(tbase + vs->docno_off);
            double* norms = (double*)(void*)(tbase + vs->norm_off);
            docnos[lr] = docno;
            norms[lr] = inv_norm;
            vs_write_row_vec(tbase, vs->vec_off, lr, vs->dim, vs->precision, vec);
            ddvs_part_release_rw(vs->st, bpid, 1);
        }
        pthread_rwlock_unlock(&vs->rwlock);
        return rc;
    }

    // Append row to tail block (allocate new block if full)
    dd_vs_smeta_t* sm = vs_smeta(vs);
    uint32_t bpid = 0u;
    void* ptr = NULL;
    if (sm->block_tail_p1 != 0u) {
        bpid = sm->block_tail_p1 - 1u;
        if (ddvs_part_acquire_rw(vs->st, bpid, &ptr) == DDVS_OK) {
            dd_vblk_hdr_t* h = (dd_vblk_hdr_t*)ptr;
            if (h->used_rows >= h->cap_rows) {
                ddvs_part_release_rw(vs->st, bpid, 0);
                ptr = NULL;
            }
        } else {
            ptr = NULL;
        }
    }
    if (!ptr) {
        rc = vs_alloc_block(vs, &bpid);
        if (rc != DDVS_OK) {
            pthread_rwlock_unlock(&vs->rwlock);
            return rc;
        }
        rc = ddvs_part_acquire_rw(vs->st, bpid, &ptr);
        if (rc != DDVS_OK) {
            pthread_rwlock_unlock(&vs->rwlock);
            return rc;
        }
    }

    dd_vblk_hdr_t* h = (dd_vblk_hdr_t*)ptr;
    uint32_t row = h->used_rows;
    uint32_t ti = vs_div_u32(row, vs->tile_rows, vs->tile_inv);
    uint32_t lr = row - ti * vs->tile_rows;
    uint8_t* tbase = (uint8_t*)ptr + sizeof(dd_vblk_hdr_t) + (size_t)ti * vs->tile_bytes;
    uint32_t* docnos = (uint32_t*)(void*)(tbase + vs->docno_off);
    double* norms = (double*)(void*)(tbase + vs->norm_off);
    docnos[lr] = docno;
    norms[lr] = inv_norm;
    vs_write_row_vec(tbase, vs->vec_off, lr, vs->dim, vs->precision, vec);
    h->used_rows++;
    h->live_rows++;
    ddvs_part_set_used(vs->st, bpid, (uint32_t)sizeof(dd_vblk_hdr_t) + ti * vs->tile_bytes + vs->vec_off
            + (lr + 1u) * vs->dim * (uint32_t)vs_elem_size(vs->precision));
    ddvs_part_release_rw(vs->st, bpid, 1);

    dd_vslot_t nslot = { bpid + 1u, row };
    rc = vs_write_slot(vs, docno, nslot);
    if (rc != DDVS_OK) {
        // Roll back appended row cleanly
        if (ddvs_part_acquire_rw(vs->st, bpid, &ptr) == DDVS_OK) {
            dd_vblk_hdr_t* bh = (dd_vblk_hdr_t*)ptr;
            if (bh->used_rows > 0u)
                bh->used_rows--;
            if (bh->live_rows > 0u)
                bh->live_rows--;
            ddvs_part_release_rw(vs->st, bpid, 1);
        }
        pthread_rwlock_unlock(&vs->rwlock);
        return rc;
    }
    sm->live_count++;
    ddvs_store_mark_meta_dirty(vs->st);
    pthread_rwlock_unlock(&vs->rwlock);
    return DDVS_OK;
}

int dd_vecstore_remove(dd_vecstore_t* vs, uint32_t docno)
{
    if (!vs)
        return DDVS_ERR_INVALID;
    if (vs->read_only)
        return DDVS_ERR_RDONLY;
    pthread_rwlock_wrlock(&vs->rwlock);
    dd_vslot_t slot;
    int rc = vs_read_slot(vs, docno, &slot);
    if (rc != DDVS_OK || slot.block_p1 == 0u) {
        pthread_rwlock_unlock(&vs->rwlock);
        return rc;
    }
    if (slot.row_idx >= vs->rows_per_block) {
        pthread_rwlock_unlock(&vs->rwlock);
        return DDVS_ERR_CORRUPT;
    }
    uint32_t bpid = slot.block_p1 - 1u;
    void* ptr = NULL;
    rc = ddvs_part_acquire_rw(vs->st, bpid, &ptr);
    if (rc == DDVS_OK) {
        dd_vblk_hdr_t* h = (dd_vblk_hdr_t*)ptr;
        uint32_t ti = vs_div_u32(slot.row_idx, vs->tile_rows, vs->tile_inv);
        uint32_t lr = slot.row_idx - ti * vs->tile_rows;
        uint8_t* tbase = (uint8_t*)ptr + sizeof(dd_vblk_hdr_t) + (size_t)ti * vs->tile_bytes;
        uint32_t* docnos = (uint32_t*)(void*)(tbase + vs->docno_off);
        docnos[lr] = UINT32_MAX;
        if (h->live_rows > 0u)
            h->live_rows--;
        ddvs_part_release_rw(vs->st, bpid, 1);
    }
    dd_vslot_t zero = { 0u, 0u };
    (void)vs_write_slot(vs, docno, zero);
    dd_vs_smeta_t* sm = vs_smeta(vs);
    if (sm->live_count > 0u)
        sm->live_count--;
    sm->dead_count++;
    ddvs_store_mark_meta_dirty(vs->st);
    pthread_rwlock_unlock(&vs->rwlock);
    return DDVS_OK;
}

int dd_vecstore_clear(dd_vecstore_t* vs)
{
    if (!vs)
        return DDVS_ERR_INVALID;
    if (vs->read_only)
        return DDVS_ERR_RDONLY;
    pthread_rwlock_wrlock(&vs->rwlock);
    dd_vs_smeta_t* sm = vs_smeta(vs);
    uint32_t cur = sm->block_head_p1;
    uint32_t max_hops = ddvs_store_part_count(vs->st) + 1u;
    uint32_t hops = 0u;
    while (cur != 0u && hops++ < max_hops) {
        uint32_t pid = cur - 1u;
        uint32_t next_p1 = 0u;
        const void* ptr = NULL;
        if (ddvs_part_acquire_ro(vs->st, pid, &ptr) == DDVS_OK) {
            next_p1 = ((const dd_vblk_hdr_t*)ptr)->next_p1;
            ddvs_part_release_ro(vs->st, pid);
        }
        (void)ddvs_part_free(vs->st, pid);
        cur = next_p1;
    }
    for (uint32_t i = 0u; i < vs->l2_parts_cap; i++) {
        if (vs->l2_parts[i] != 0u) {
            (void)ddvs_part_free(vs->st, vs->l2_parts[i] - 1u);
            vs->l2_parts[i] = 0u;
        }
    }
    for (uint32_t r = 0u; r < DD_VS_L1_ROOTS; r++) {
        if (sm->l1_roots[r] != 0u) {
            (void)ddvs_part_free(vs->st, sm->l1_roots[r] - 1u);
            sm->l1_roots[r] = 0u;
        }
    }
    sm->block_head_p1 = 0u;
    sm->block_tail_p1 = 0u;
    sm->block_count = 0u;
    sm->live_count = 0u;
    sm->dead_count = 0u;
    ddvs_store_mark_meta_dirty(vs->st);
    pthread_rwlock_unlock(&vs->rwlock);
    return DDVS_OK;
}

// ==================== Parallel Partition-Streaming SIMD Search ====================

static inline int vs_hit_worse(dd_vec_hit_t a, dd_vec_hit_t b)
{
    if (a.score != b.score)
        return a.score < b.score;
    return a.docno > b.docno;
}

typedef struct {
    dd_vec_hit_t* a;
    uint32_t n;
    uint32_t cap;
} vs_heap_t;

static void vs_heap_push(vs_heap_t* h, dd_vec_hit_t x)
{
    if (h->cap == 0u)
        return;
    if (h->n < h->cap) {
        uint32_t i = h->n++;
        h->a[i] = x;
        while (i > 0u) {
            uint32_t p = (i - 1u) >> 1;
            if (!vs_hit_worse(h->a[i], h->a[p]))
                break;
            dd_vec_hit_t t = h->a[i];
            h->a[i] = h->a[p];
            h->a[p] = t;
            i = p;
        }
    } else if (vs_hit_worse(h->a[0], x)) {
        h->a[0] = x;
        uint32_t i = 0u;
        for (;;) {
            uint32_t l = i * 2u + 1u, r = l + 1u, w = i;
            if (l < h->n && vs_hit_worse(h->a[l], h->a[w]))
                w = l;
            if (r < h->n && vs_hit_worse(h->a[r], h->a[w]))
                w = r;
            if (w == i)
                break;
            dd_vec_hit_t t = h->a[i];
            h->a[i] = h->a[w];
            h->a[w] = t;
            i = w;
        }
    }
}

static void vs_heap_sort_desc(dd_vec_hit_t* a, uint32_t n)
{
    while (n > 1u) {
        dd_vec_hit_t worst = a[0];
        a[0] = a[--n];
        a[n] = worst;
        uint32_t i = 0u;
        for (;;) {
            uint32_t l = i * 2u + 1u, r = l + 1u, w = i;
            if (l < n && vs_hit_worse(a[l], a[w]))
                w = l;
            if (r < n && vs_hit_worse(a[r], a[w]))
                w = r;
            if (w == i)
                break;
            dd_vec_hit_t t = a[i];
            a[i] = a[w];
            a[w] = t;
            i = w;
        }
    }
}

static double vs_dot_scalar_f64(const double* restrict a, const double* restrict b, size_t n)
{
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    size_t j = 0u;
    for (; j + 4u <= n; j += 4u) {
        s0 += a[j] * b[j];
        s1 += a[j + 1u] * b[j + 1u];
        s2 += a[j + 2u] * b[j + 2u];
        s3 += a[j + 3u] * b[j + 3u];
    }
    for (; j < n; j++)
        s0 += a[j] * b[j];
    return (s0 + s1) + (s2 + s3);
}

static double vs_l2_sq_f64(const double* restrict a, const double* restrict b, uint32_t n)
{
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    uint32_t j = 0u;
    for (; j + 4u <= n; j += 4u) {
        double d0 = a[j] - b[j], d1 = a[j + 1u] - b[j + 1u];
        double d2 = a[j + 2u] - b[j + 2u], d3 = a[j + 3u] - b[j + 3u];
        s0 += d0 * d0;
        s1 += d1 * d1;
        s2 += d2 * d2;
        s3 += d3 * d3;
    }
    // Disable bogus remainder auto-vectorization on 0..3 tail elements
#if defined(__clang__)
#pragma clang loop vectorize(disable)
#endif
    for (; j < n; j++) {
        double d = a[j] - b[j];
        s0 += d * d;
    }
    return (s0 + s1) + (s2 + s3);
}

static __attribute__((noinline, cold)) double vs_l2_dist_overflow_slow(
    const double* restrict a, const double* restrict b, uint32_t n)
{
    double mx = 0.0;
    for (uint32_t j = 0u; j < n; j++) {
        double d = fabs(a[j] - b[j]);
        if (!isfinite(d))
            d = fabs(a[j] * 0.5 - b[j] * 0.5) * 2.0;
        if (d > mx)
            mx = d;
    }
    if (mx == 0.0 || !isfinite(mx))
        return mx;
    double sum = 0.0;
    for (uint32_t j = 0u; j < n; j++) {
        double ds = (a[j] / mx) - (b[j] / mx);
        sum += ds * ds;
    }
    return mx * sqrt(sum);
}

static inline double vs_l2_dist_f64(const double* restrict a, const double* restrict b, uint32_t n)
{
    double sq = vs_l2_sq_f64(a, b, n);
    if (__builtin_expect(isfinite(sq), 1))
        return sqrt(sq);
    return vs_l2_dist_overflow_slow(a, b, n);
}

static int vs_cosine_scaled_f64(const double* qscaled, double qnorm, const double* row, uint32_t dim, double* out_cs)
{
    double vmax = 0.0, dot = 0.0, vn2 = 0.0;
    for (uint32_t j = 0u; j < dim; j++) {
        double ax = fabs(row[j]);
        if (ax > vmax)
            vmax = ax;
    }
    if (vmax == 0.0 || !isfinite(vmax))
        return 0;
    if (vmax >= 1e-290 && vmax <= 1e290) {
        double inv = 1.0 / vmax;
        for (uint32_t j = 0u; j < dim; j++) {
            double xs = row[j] * inv;
            dot += qscaled[j] * xs;
            vn2 += xs * xs;
        }
    } else {
        for (uint32_t j = 0u; j < dim; j++) {
            double xs = row[j] / vmax;
            dot += qscaled[j] * xs;
            vn2 += xs * xs;
        }
    }
    *out_cs = dot / (qnorm * sqrt(vn2));
    return 1;
}

static float vs_dot_scalar_f32(const float* restrict a, const float* restrict b, size_t n)
{
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    size_t j = 0u;
    for (; j + 4u <= n; j += 4u) {
        s0 += a[j] * b[j];
        s1 += a[j + 1u] * b[j + 1u];
        s2 += a[j + 2u] * b[j + 2u];
        s3 += a[j + 3u] * b[j + 3u];
    }
    for (; j < n; j++)
        s0 += a[j] * b[j];
    return (s0 + s1) + (s2 + s3);
}

static double vs_dot_f32_f64(const double* restrict a, const float* restrict b, uint32_t n)
{
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    uint32_t j = 0u;
    for (; j + 4u <= n; j += 4u) {
        s0 += a[j] * (double)b[j];
        s1 += a[j + 1u] * (double)b[j + 1u];
        s2 += a[j + 2u] * (double)b[j + 2u];
        s3 += a[j + 3u] * (double)b[j + 3u];
    }
    for (; j < n; j++)
        s0 += a[j] * (double)b[j];
    return (s0 + s1) + (s2 + s3);
}

static float vs_l2_sq_f32(const float* restrict a, const float* restrict b, uint32_t n)
{
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    uint32_t j = 0u;
    for (; j + 4u <= n; j += 4u) {
        float d0 = a[j] - b[j], d1 = a[j + 1u] - b[j + 1u];
        float d2 = a[j + 2u] - b[j + 2u], d3 = a[j + 3u] - b[j + 3u];
        s0 += d0 * d0;
        s1 += d1 * d1;
        s2 += d2 * d2;
        s3 += d3 * d3;
    }
#if defined(__clang__)
#pragma clang loop vectorize(disable)
#endif
    for (; j < n; j++) {
        float d = a[j] - b[j];
        s0 += d * d;
    }
    return (s0 + s1) + (s2 + s3);
}

static __attribute__((noinline, cold)) double vs_l2_dist_f32_overflow_slow(
    const double* restrict a, const float* restrict b, uint32_t n)
{
    double mx = 0.0;
    for (uint32_t j = 0u; j < n; j++) {
        double bv = (double)b[j];
        double d = fabs(a[j] - bv);
        if (!isfinite(d))
            d = fabs(a[j] * 0.5 - bv * 0.5) * 2.0;
        if (d > mx)
            mx = d;
    }
    if (mx == 0.0 || !isfinite(mx))
        return mx;
    double sum = 0.0;
    for (uint32_t j = 0u; j < n; j++) {
        double ds = (a[j] / mx) - ((double)b[j] / mx);
        sum += ds * ds;
    }
    return mx * sqrt(sum);
}

static inline double vs_l2_dist_f32(const double* restrict q, const float* restrict qf, int q_fits_f32,
    const float* restrict row, uint32_t n)
{
    if (__builtin_expect(q_fits_f32 && qf != NULL, 1)) {
        float sq = vs_l2_sq_f32(qf, row, n);
        if (__builtin_expect(isfinite(sq), 1))
            return sqrt((double)sq);
    }
    return vs_l2_dist_f32_overflow_slow(q, row, n);
}

static int vs_cosine_scaled_f32(const double* qscaled, double qnorm, const float* row, uint32_t dim, double* out_cs)
{
    double vmax = 0.0, dot = 0.0, vn2 = 0.0;
    for (uint32_t j = 0u; j < dim; j++) {
        double ax = fabs((double)row[j]);
        if (ax > vmax)
            vmax = ax;
    }
    if (vmax == 0.0 || !isfinite(vmax))
        return 0;
    double inv = 1.0 / vmax;
    for (uint32_t j = 0u; j < dim; j++) {
        double xs = (double)row[j] * inv;
        dot += qscaled[j] * xs;
        vn2 += xs * xs;
    }
    *out_cs = dot / (qnorm * sqrt(vn2));
    return 1;
}

typedef struct {
    dd_vecstore_t* vs;
    const uint32_t* bpids;
    const double* q;
    const double* qscaled;
    const float* qf;
    const float* qf_scaled;
    double qnorm;
    double inv_qnorm;
    double (*dot_fn)(const double* restrict, const double* restrict, size_t);
    float (*dot_f32_fn)(const float* restrict, const float* restrict, size_t);
    dd_vec_filter_fn filter_fn;
    void* filter_ud;
    vs_heap_t* heaps;
    int* failed;
    uint32_t nblocks;
    int metric;
    int evict_cold;
    int q_fits_f32;
} vs_scan_job_t;

static void vs_scan_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    vs_scan_job_t* job = (vs_scan_job_t*)arg;
    dd_vecstore_t* vs = job->vs;
    uint32_t dim = vs->dim;
    uint8_t prec = vs->precision;
    uint32_t lo = (uint32_t)(((uint64_t)w * job->nblocks) / nw);
    uint32_t hi = (uint32_t)(((uint64_t)(w + 1u) * job->nblocks) / nw);
    vs_heap_t* hp = &job->heaps[w];
    int metric = job->metric;
    int evict_cold = job->evict_cold;
    int q_fits_f32 = job->q_fits_f32;
    const double* q = job->q;
    const double* qscaled = job->qscaled;
    const float* qf = job->qf;
    const float* qf_scaled = job->qf_scaled;
    double qnorm = job->qnorm;
    double inv_qnorm = job->inv_qnorm;
    double (*dot_fn)(const double* restrict, const double* restrict, size_t) = job->dot_fn;
    float (*dot_f32_fn)(const float* restrict, const float* restrict, size_t) = job->dot_f32_fn;
    dd_vec_filter_fn filter_fn = job->filter_fn;
    void* filter_ud = job->filter_ud;
    uint32_t prev_sid = DDVS_INVALID_ID;
    (void)par;

    for (uint32_t bi = lo; bi < hi; bi++) {
        uint32_t bpid = job->bpids[bi];
        uint32_t cur_sid = evict_cold ? ddvs_part_slab_id(vs->st, bpid) : DDVS_INVALID_ID;
        const void* ptr = NULL;
        if (ddvs_part_acquire_ro(vs->st, bpid, &ptr) != DDVS_OK) {
            job->failed[w] = 1;
            return;
        }
        const uint8_t* page = (const uint8_t*)ptr;
        const dd_vblk_hdr_t* h = (const dd_vblk_hdr_t*)ptr;
        if (h->magic != DD_VBLK_MAGIC || h->used_rows > vs->rows_per_block || h->docno_off != vs->docno_off
            || h->norm_off != vs->norm_off || h->vec_off != vs->vec_off || h->rsv[0] != prec
            || h->rsv[1] != vs->tile_rows || h->rsv[2] != vs->tile_bytes) {
            ddvs_part_release_ro(vs->st, bpid);
            job->failed[w] = 1;
            return;
        }
        uint32_t trows = vs->tile_rows;
        uint32_t tbytes = vs->tile_bytes;
        uint32_t rem = h->used_rows;

        // Unswitch precision, metric, AND filter_fn outside the hot row scan loops (DoD)
        if (prec == DD_VEC_F32) {
            for (uint32_t ti = 0u; rem > 0u; ti++) {
                uint32_t nrows = rem > trows ? trows : rem;
                rem -= nrows;
                const uint8_t* tbase = page + sizeof(dd_vblk_hdr_t) + (size_t)ti * tbytes;
                const uint32_t* docnos = (const uint32_t*)(const void*)(tbase + h->docno_off);
                const double* norms = (const double*)(const void*)(tbase + h->norm_off);
                const float* matf = (const float*)(const void*)(tbase + h->vec_off);
                if (metric == 0) {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        if (filter_fn) {
                            int mr = filter_fn(filter_ud, docno);
                            if (mr < 0) {
                                ddvs_part_release_ro(vs->st, bpid);
                                job->failed[w] = 1;
                                return;
                            }
                            if (mr == 0)
                                continue;
                        }
                        double inv_vn = norms[r], cs;
                        if (inv_vn == 0.0)
                            continue;
                        const float* row = matf + (size_t)r * dim;
                        if (__builtin_expect(inv_vn > 0.0 && qf_scaled != NULL, 1)) {
                            double dot = (double)dot_f32_fn(qf_scaled, row, dim);
                            cs = dot * (inv_qnorm * inv_vn);
                        } else if (!vs_cosine_scaled_f32(qscaled, qnorm, row, dim, &cs)) {
                            continue;
                        }
                        if (cs > 1.0)
                            cs = 1.0;
                        else if (cs < -1.0)
                            cs = -1.0;
                        double score = 0.5 * (1.0 + cs);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                } else if (metric == 1) {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        if (filter_fn) {
                            int mr = filter_fn(filter_ud, docno);
                            if (mr < 0) {
                                ddvs_part_release_ro(vs->st, bpid);
                                job->failed[w] = 1;
                                return;
                            }
                            if (mr == 0)
                                continue;
                        }
                        const float* row = matf + (size_t)r * dim;
                        double dist = vs_l2_dist_f32(q, qf, q_fits_f32, row, dim);
                        double score = 1.0 / (1.0 + dist);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                } else {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        if (filter_fn) {
                            int mr = filter_fn(filter_ud, docno);
                            if (mr < 0) {
                                ddvs_part_release_ro(vs->st, bpid);
                                job->failed[w] = 1;
                                return;
                            }
                            if (mr == 0)
                                continue;
                        }
                        const float* row = matf + (size_t)r * dim;
                        double score = (q_fits_f32 && qf != NULL) ? (double)dot_f32_fn(qf, row, dim)
                                                                  : vs_dot_f32_f64(q, row, dim);
                        if (!isfinite(score) && q_fits_f32 && qf != NULL)
                            score = vs_dot_f32_f64(q, row, dim);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                }
            }
            ddvs_part_release_ro(vs->st, bpid);
            if (evict_cold && prev_sid != DDVS_INVALID_ID && cur_sid != prev_sid)
                ddvs_store_evict_slab(vs->st, prev_sid);
            prev_sid = cur_sid;
            continue;
        }

        // Unswitch metric AND filter_fn outside the hot row scan loops (DoD)
        for (uint32_t ti = 0u; rem > 0u; ti++) {
            uint32_t nrows = rem > trows ? trows : rem;
            rem -= nrows;
            const uint8_t* tbase = page + sizeof(dd_vblk_hdr_t) + (size_t)ti * tbytes;
            const uint32_t* docnos = (const uint32_t*)(const void*)(tbase + h->docno_off);
            const double* norms = (const double*)(const void*)(tbase + h->norm_off);
            const double* mat = (const double*)(const void*)(tbase + h->vec_off);
            if (metric == 0) {
                if (!filter_fn) {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        double inv_vn = norms[r], cs;
                        if (inv_vn == 0.0)
                            continue;
                        const double* row = mat + (size_t)r * dim;
                        if (__builtin_expect(inv_vn > 0.0, 1)) {
                            double dot = dot_fn(qscaled, row, dim);
                            cs = dot * (inv_qnorm * inv_vn);
                        } else if (!vs_cosine_scaled_f64(qscaled, qnorm, row, dim, &cs)) {
                            continue;
                        }
                        if (cs > 1.0)
                            cs = 1.0;
                        else if (cs < -1.0)
                            cs = -1.0;
                        double score = 0.5 * (1.0 + cs);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                } else {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        int mr = filter_fn(filter_ud, docno);
                        if (mr < 0) {
                            ddvs_part_release_ro(vs->st, bpid);
                            job->failed[w] = 1;
                            return;
                        }
                        if (mr == 0)
                            continue;
                        double inv_vn = norms[r], cs;
                        if (inv_vn == 0.0)
                            continue;
                        const double* row = mat + (size_t)r * dim;
                        if (__builtin_expect(inv_vn > 0.0, 1)) {
                            double dot = dot_fn(qscaled, row, dim);
                            cs = dot * (inv_qnorm * inv_vn);
                        } else if (!vs_cosine_scaled_f64(qscaled, qnorm, row, dim, &cs)) {
                            continue;
                        }
                        if (cs > 1.0)
                            cs = 1.0;
                        else if (cs < -1.0)
                            cs = -1.0;
                        double score = 0.5 * (1.0 + cs);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                }
            } else if (metric == 1) {
                if (!filter_fn) {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        const double* row = mat + (size_t)r * dim;
                        double dist = vs_l2_dist_f64(q, row, dim);
                        double score = 1.0 / (1.0 + dist);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                } else {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        int mr = filter_fn(filter_ud, docno);
                        if (mr < 0) {
                            ddvs_part_release_ro(vs->st, bpid);
                            job->failed[w] = 1;
                            return;
                        }
                        if (mr == 0)
                            continue;
                        const double* row = mat + (size_t)r * dim;
                        double dist = vs_l2_dist_f64(q, row, dim);
                        double score = 1.0 / (1.0 + dist);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                }
            } else {
                if (!filter_fn) {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        const double* row = mat + (size_t)r * dim;
                        double score = dot_fn(q, row, dim);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                } else {
                    for (uint32_t r = 0u; r < nrows; r++) {
                        uint32_t docno = docnos[r];
                        if (docno == UINT32_MAX)
                            continue;
                        int mr = filter_fn(filter_ud, docno);
                        if (mr < 0) {
                            ddvs_part_release_ro(vs->st, bpid);
                            job->failed[w] = 1;
                            return;
                        }
                        if (mr == 0)
                            continue;
                        const double* row = mat + (size_t)r * dim;
                        double score = dot_fn(q, row, dim);
                        if (!isfinite(score))
                            continue;
                        dd_vec_hit_t hit = { docno, score };
                        vs_heap_push(hp, hit);
                    }
                }
            }
        }
        ddvs_part_release_ro(vs->st, bpid);
        if (evict_cold && prev_sid != DDVS_INVALID_ID && cur_sid != prev_sid)
            ddvs_store_evict_slab(vs->st, prev_sid);
        prev_sid = cur_sid;
    }
    if (evict_cold && prev_sid != DDVS_INVALID_ID)
        ddvs_store_evict_slab(vs->st, prev_sid);
}

int dd_vecstore_search(dd_vecstore_t* vs, int metric, const double* q, const double* qscaled, double qnorm,
    double inv_qnorm, double (*dot_fn)(const double* restrict, const double* restrict, size_t),
    float (*dot_f32_fn)(const float* restrict, const float* restrict, size_t), uint32_t limit,
    dd_vec_filter_fn filter_fn, void* filter_ud, int allow_parallel, int evict_cold, dd_vec_hit_t* out_hits,
    uint32_t* out_nhits)
{
    *out_nhits = 0u;
    if (!vs || limit == 0u)
        return DDVS_OK;
    pthread_rwlock_rdlock(&vs->rwlock);
    const dd_vs_smeta_t* sm = vs_smeta_const(vs);
    uint32_t nblocks = sm->block_count;
    if (nblocks == 0u || sm->live_count == 0u) {
        pthread_rwlock_unlock(&vs->rwlock);
        return DDVS_OK;
    }
    uint32_t* bpids = (uint32_t*)malloc((size_t)nblocks * sizeof(*bpids));
    if (!bpids) {
        pthread_rwlock_unlock(&vs->rwlock);
        return DDVS_ERR_OOM;
    }
    uint32_t got = 0u;
    uint32_t cur = sm->block_head_p1;
    while (cur != 0u && got < nblocks) {
        uint32_t pid = cur - 1u;
        bpids[got++] = pid;
        const void* ptr = NULL;
        if (ddvs_part_acquire_ro(vs->st, pid, &ptr) != DDVS_OK) {
            free(bpids);
            pthread_rwlock_unlock(&vs->rwlock);
            return DDVS_ERR_IO;
        }
        cur = ((const dd_vblk_hdr_t*)ptr)->next_p1;
        ddvs_part_release_ro(vs->st, pid);
    }

    float* qf = NULL;
    float* qf_scaled = NULL;
    int q_fits_f32 = 1;
    if (vs->precision == DD_VEC_F32) {
        qf = (float*)malloc((size_t)vs->dim * sizeof(float));
        if (!qf) {
            free(bpids);
            pthread_rwlock_unlock(&vs->rwlock);
            return DDVS_ERR_OOM;
        }
        for (uint32_t j = 0u; j < vs->dim; j++) {
            double a = fabs(q[j]);
            float v = (float)q[j];
            if (!isfinite(v) || (a != 0.0 && (a < 1e-18 || a > 1e18)))
                q_fits_f32 = 0;
            qf[j] = v;
        }
        if (qscaled) {
            qf_scaled = (float*)malloc((size_t)vs->dim * sizeof(float));
            if (!qf_scaled) {
                free(qf);
                free(bpids);
                pthread_rwlock_unlock(&vs->rwlock);
                return DDVS_ERR_OOM;
            }
            for (uint32_t j = 0u; j < vs->dim; j++)
                qf_scaled[j] = (float)qscaled[j];
        }
    }

    unsigned nw = (allow_parallel && got >= 4u) ? dyn_par_plan(got, 2u, 8u) : 1u;
    if ((size_t)limit > SIZE_MAX / (size_t)nw / sizeof(dd_vec_hit_t)) {
        free(qf_scaled);
        free(qf);
        free(bpids);
        pthread_rwlock_unlock(&vs->rwlock);
        return DDVS_ERR_OOM;
    }
    vs_heap_t* heaps = (vs_heap_t*)calloc(nw, sizeof(*heaps));
    int* failed = (int*)calloc(nw, sizeof(*failed));
    dd_vec_hit_t* heap_buf = (dd_vec_hit_t*)calloc((size_t)nw * (size_t)limit, sizeof(*heap_buf));
    if (!heaps || !failed || !heap_buf) {
        free(heap_buf);
        free(heaps);
        free(failed);
        free(qf_scaled);
        free(qf);
        free(bpids);
        pthread_rwlock_unlock(&vs->rwlock);
        return DDVS_ERR_OOM;
    }
    for (unsigned w = 0u; w < nw; w++) {
        heaps[w].a = heap_buf + (size_t)w * (size_t)limit;
        heaps[w].cap = limit;
    }

    vs_scan_job_t job;
    memset(&job, 0, sizeof(job));
    job.vs = vs;
    job.bpids = bpids;
    job.nblocks = got;
    job.metric = metric;
    job.q = q;
    job.qscaled = qscaled;
    job.qf = qf;
    job.qf_scaled = qf_scaled;
    job.qnorm = qnorm;
    job.inv_qnorm = inv_qnorm;
    job.dot_fn = dot_fn ? dot_fn : vs_dot_scalar_f64;
    job.dot_f32_fn = dot_f32_fn ? dot_f32_fn : vs_dot_scalar_f32;
    job.filter_fn = filter_fn;
    job.filter_ud = filter_ud;
    job.evict_cold = evict_cold;
    job.q_fits_f32 = q_fits_f32;
    job.heaps = heaps;
    job.failed = failed;

    if (nw > 1u)
        dyn_par_run(nw, vs_scan_worker, &job);
    else
        vs_scan_worker(&job, 0u, 1u, NULL);

    int any_fail = 0;
    for (unsigned w = 0u; w < nw; w++)
        if (failed[w])
            any_fail = 1;

    if (!any_fail) {
        vs_heap_t merged = { out_hits, 0u, limit };
        for (unsigned w = 0u; w < nw; w++) {
            for (uint32_t i = 0u; i < heaps[w].n; i++)
                vs_heap_push(&merged, heaps[w].a[i]);
        }
        vs_heap_sort_desc(merged.a, merged.n);
        *out_nhits = merged.n;
    }

    free(heap_buf);
    free(heaps);
    free(failed);
    free(qf_scaled);
    free(qf);
    free(bpids);
    pthread_rwlock_unlock(&vs->rwlock);
    return any_fail ? DDVS_ERR_IO : DDVS_OK;
}

int dd_vecstore_compact(dd_vecstore_t* vs)
{
    if (!vs)
        return DDVS_ERR_INVALID;
    if (vs->read_only)
        return DDVS_ERR_RDONLY;
    pthread_rwlock_wrlock(&vs->rwlock);
    dd_vs_smeta_t* sm = vs_smeta(vs);
    if (sm->dead_count == 0u) {
        int crc = ddvs_store_compact(vs->st);
        pthread_rwlock_unlock(&vs->rwlock);
        return crc;
    }
    uint32_t old_cnt = sm->block_count;
    uint32_t* old_pids = (uint32_t*)malloc((size_t)(old_cnt ? old_cnt : 1u) * sizeof(*old_pids));
    if (!old_pids) {
        pthread_rwlock_unlock(&vs->rwlock);
        return DDVS_ERR_OOM;
    }
    uint32_t got = 0u, cur = sm->block_head_p1;
    while (cur != 0u && got < old_cnt) {
        uint32_t pid = cur - 1u;
        old_pids[got++] = pid;
        const void* ptr = NULL;
        int wrc = ddvs_part_acquire_ro(vs->st, pid, &ptr);
        if (wrc != DDVS_OK) {
            free(old_pids);
            pthread_rwlock_unlock(&vs->rwlock);
            return wrc;
        }
        cur = ((const dd_vblk_hdr_t*)ptr)->next_p1;
        ddvs_part_release_ro(vs->st, pid);
    }

    typedef struct {
        uint32_t docno;
        dd_vslot_t old_slot;
    } vs_undo_t;
    vs_undo_t* undo = NULL;
    uint32_t nundo = 0u, capundo = 0u;

    uint32_t s_head = sm->block_head_p1, s_tail = sm->block_tail_p1, s_cnt = sm->block_count;
    sm->block_head_p1 = 0u;
    sm->block_tail_p1 = 0u;
    sm->block_count = 0u;

    int rc = DDVS_OK;
    for (uint32_t bi = 0u; bi < got && rc == DDVS_OK; bi++) {
        const void* ptr = NULL;
        rc = ddvs_part_acquire_ro(vs->st, old_pids[bi], &ptr);
        if (rc != DDVS_OK)
            break;
        const uint8_t* page = (const uint8_t*)ptr;
        const dd_vblk_hdr_t* h = (const dd_vblk_hdr_t*)ptr;
        size_t row_bytes = (size_t)vs->dim * vs_elem_size(vs->precision);
        for (uint32_t r = 0u; r < h->used_rows && rc == DDVS_OK; r++) {
            uint32_t sti = vs_div_u32(r, vs->tile_rows, vs->tile_inv);
            uint32_t slr = r - sti * vs->tile_rows;
            const uint8_t* stbase = page + sizeof(dd_vblk_hdr_t) + (size_t)sti * vs->tile_bytes;
            const uint32_t* docnos = (const uint32_t*)(const void*)(stbase + h->docno_off);
            const double* norms = (const double*)(const void*)(stbase + h->norm_off);
            const uint8_t* mat_bytes = stbase + h->vec_off;
            uint32_t d = docnos[slr];
            if (d == UINT32_MAX)
                continue;
            if (nundo == capundo) {
                uint32_t nc = capundo ? (capundo << 1) : 64u;
                vs_undo_t* nu = (vs_undo_t*)realloc(undo, (size_t)nc * sizeof(*nu));
                if (!nu) {
                    rc = DDVS_ERR_OOM;
                    break;
                }
                undo = nu;
                capundo = nc;
            }
            // Append into fresh packed tail block
            uint32_t dst_pid = 0u;
            void* dptr = NULL;
            if (sm->block_tail_p1 != 0u) {
                dst_pid = sm->block_tail_p1 - 1u;
                if (ddvs_part_acquire_rw(vs->st, dst_pid, &dptr) == DDVS_OK) {
                    if (((dd_vblk_hdr_t*)dptr)->used_rows >= ((dd_vblk_hdr_t*)dptr)->cap_rows) {
                        ddvs_part_release_rw(vs->st, dst_pid, 0);
                        dptr = NULL;
                    }
                } else {
                    dptr = NULL;
                }
            }
            if (!dptr) {
                rc = vs_alloc_block(vs, &dst_pid);
                if (rc == DDVS_OK)
                    rc = ddvs_part_acquire_rw(vs->st, dst_pid, &dptr);
            }
            if (rc == DDVS_OK) {
                dd_vblk_hdr_t* dh = (dd_vblk_hdr_t*)dptr;
                uint32_t nr = dh->used_rows;
                uint32_t dti = vs_div_u32(nr, vs->tile_rows, vs->tile_inv);
                uint32_t dlr = nr - dti * vs->tile_rows;
                uint8_t* dtbase = (uint8_t*)dptr + sizeof(dd_vblk_hdr_t) + (size_t)dti * vs->tile_bytes;
                ((uint32_t*)(void*)(dtbase + vs->docno_off))[dlr] = d;
                ((double*)(void*)(dtbase + vs->norm_off))[dlr] = norms[slr];
                memcpy(dtbase + vs->vec_off + (size_t)dlr * row_bytes, mat_bytes + (size_t)slr * row_bytes, row_bytes);
                dh->used_rows++;
                dh->live_rows++;
                ddvs_part_set_used(vs->st, dst_pid, (uint32_t)sizeof(dd_vblk_hdr_t) + dti * vs->tile_bytes + vs->vec_off
                        + (dlr + 1u) * (uint32_t)row_bytes);
                ddvs_part_release_rw(vs->st, dst_pid, 1);
                dd_vslot_t nslot = { dst_pid + 1u, nr };
                rc = vs_write_slot(vs, d, nslot);
                if (rc == DDVS_OK) {
                    undo[nundo].docno = d;
                    undo[nundo].old_slot.block_p1 = old_pids[bi] + 1u;
                    undo[nundo].old_slot.row_idx = r;
                    nundo++;
                }
            }
        }
        ddvs_part_release_ro(vs->st, old_pids[bi]);
    }
    if (rc != DDVS_OK) {
        for (uint32_t i = 0u; i < nundo; i++)
            (void)vs_write_slot(vs, undo[i].docno, undo[i].old_slot);
        uint32_t nc = sm->block_head_p1;
        while (nc != 0u) {
            uint32_t npid = nc - 1u;
            const void* ptr = NULL;
            uint32_t next_p1 = 0u;
            if (ddvs_part_acquire_ro(vs->st, npid, &ptr) == DDVS_OK) {
                next_p1 = ((const dd_vblk_hdr_t*)ptr)->next_p1;
                ddvs_part_release_ro(vs->st, npid);
            }
            (void)ddvs_part_free(vs->st, npid);
            nc = next_p1;
        }
        sm->block_head_p1 = s_head;
        sm->block_tail_p1 = s_tail;
        sm->block_count = s_cnt;
        free(undo);
        free(old_pids);
        pthread_rwlock_unlock(&vs->rwlock);
        return rc;
    }
    free(undo);
    for (uint32_t bi = 0u; bi < got; bi++)
        (void)ddvs_part_free(vs->st, old_pids[bi]);
    free(old_pids);
    sm->dead_count = 0u;
    ddvs_store_mark_meta_dirty(vs->st);
    rc = ddvs_store_compact(vs->st);
    pthread_rwlock_unlock(&vs->rwlock);
    return rc;
}

int dd_vecstore_persist(dd_vecstore_t* vs, int full)
{
    if (!vs)
        return DDVS_ERR_INVALID;
    if (!vs->is_disk)
        return DDVS_OK;
    if (vs->read_only)
        return DDVS_ERR_RDONLY;
    pthread_rwlock_wrlock(&vs->rwlock);
    int rc = ddvs_store_persist(vs->st, full);
    pthread_rwlock_unlock(&vs->rwlock);
    return rc;
}

ddvs_store_t* dd_vecstore_store(dd_vecstore_t* vs)
{
    return vs ? vs->st : NULL;
}

int dd_vecstore_verify(dd_vecstore_t* vs)
{
    if (!vs)
        return DDVS_ERR_INVALID;
    pthread_rwlock_rdlock(&vs->rwlock);
    int rc = ddvs_store_verify(vs->st);
    if (rc != DDVS_OK) {
        pthread_rwlock_unlock(&vs->rwlock);
        return rc;
    }
    const dd_vs_smeta_t* sm = vs_smeta_const(vs);
    if (sm->magic != DD_VS_MAGIC || sm->version != DD_VS_VERSION || sm->dim != vs->dim
        || sm->precision != vs->precision) {
        pthread_rwlock_unlock(&vs->rwlock);
        return DDVS_ERR_CORRUPT;
    }
    uint32_t max_hops = ddvs_store_part_count(vs->st) + 1u;
    uint32_t cur = sm->block_head_p1, seen_live = 0u, seen_blks = 0u;
    while (cur != 0u) {
        if (seen_blks >= max_hops) {
            pthread_rwlock_unlock(&vs->rwlock);
            return DDVS_ERR_CORRUPT;
        }
        uint32_t pid = cur - 1u;
        const void* ptr = NULL;
        rc = ddvs_part_acquire_ro(vs->st, pid, &ptr);
        if (rc != DDVS_OK) {
            pthread_rwlock_unlock(&vs->rwlock);
            return rc;
        }
        const dd_vblk_hdr_t* h = (const dd_vblk_hdr_t*)ptr;
        if (h->magic != DD_VBLK_MAGIC || h->cap_rows != vs->rows_per_block || h->used_rows > vs->rows_per_block
            || h->live_rows > h->used_rows || h->docno_off != vs->docno_off || h->norm_off != vs->norm_off
            || h->vec_off != vs->vec_off || h->rsv[0] != vs->precision || h->rsv[1] != vs->tile_rows
            || h->rsv[2] != vs->tile_bytes) {
            ddvs_part_release_ro(vs->st, pid);
            pthread_rwlock_unlock(&vs->rwlock);
            return DDVS_ERR_CORRUPT;
        }
        seen_live += h->live_rows;
        seen_blks++;
        cur = h->next_p1;
        ddvs_part_release_ro(vs->st, pid);
    }
    pthread_rwlock_unlock(&vs->rwlock);
    return (seen_live == sm->live_count && seen_blks == sm->block_count) ? DDVS_OK : DDVS_ERR_CORRUPT;
}

void dd_vecstore_evict_cold(dd_vecstore_t* vs)
{
    if (!vs || !vs->st)
        return;
    pthread_rwlock_rdlock(&vs->rwlock);
    ddvs_store_evict_cold(vs->st);
    pthread_rwlock_unlock(&vs->rwlock);
}

void dd_vecstore_stats(dd_vecstore_t* vs, ddvs_stats_t* out)
{
    if (!vs || !vs->st || !out)
        return;
    pthread_rwlock_rdlock(&vs->rwlock);
    ddvs_store_stats(vs->st, out);
    pthread_rwlock_unlock(&vs->rwlock);
}
