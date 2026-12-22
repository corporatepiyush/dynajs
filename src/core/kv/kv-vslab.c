#include "kv-int.h"
#include "kv-vslab.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define KV_VSLAB_BUF (256u << 10)
#define KV_VSLAB_HDR_SIZE 64u
#define KV_VSLAB_MAX_OFF (UINT32_MAX - 128u)

struct kv_vslabw {
    const kv_env_t* env;
    void* file;
    char* path;
    uint64_t slab_num;
    uint32_t part_size;
    uint64_t off;
    uint64_t total_bytes;
    uint32_t total_count;
    uint8_t* buf;
    size_t blen, bcap;
    int err;
};

struct kv_vslab {
    const kv_env_t* env;
    void* file;
    uint8_t* map;
    size_t map_size;
    uint64_t size;
    kv_vpart_hdr_t hdr;
    _Atomic uint32_t refs;
};

static uint32_t kv_vrec_crc(uint64_t slab_num, uint32_t off, const uint8_t* val, size_t vlen)
{
    uint8_t s[16];
    dyn_st64le(s, slab_num);
    dyn_st32le(s + 8, off);
    dyn_st32le(s + 12, (uint32_t)vlen);
    return dyn_crc32c_update(dyn_crc32c_update(0u, s, sizeof s), val, vlen);
}

static void kv_vhdr_encode(uint8_t dst[KV_VSLAB_HDR_SIZE], const kv_vpart_hdr_t* h)
{
    memset(dst, 0, KV_VSLAB_HDR_SIZE);
    memcpy(dst, KV_VSLAB_MAGIC, 8);
    dyn_st64le(dst + 8, h->slab_num);
    dyn_st32le(dst + 16, h->partition_size);
    dyn_st32le(dst + 20, h->flags);
    dyn_st32le(dst + 24, h->total_count);
    dyn_st32le(dst + 28, h->reserved0);
    dyn_st64le(dst + 32, h->total_bytes);
    dyn_st64le(dst + 40, h->file_bytes);
    dyn_st32le(dst + 60, dyn_crc32c_update(0u, dst, 60u));
}

static int kv_vhdr_decode(const uint8_t src[KV_VSLAB_HDR_SIZE], kv_vpart_hdr_t* h)
{
    if (memcmp(src, KV_VSLAB_MAGIC, 8) != 0)
        return KV_ECORRUPT;
    if (dyn_ld32le(src + 60) != dyn_crc32c_update(0u, src, 60u))
        return KV_ECORRUPT;
    for (size_t i = 48; i < 60; i++) {
        if (src[i] != 0)
            return KV_ECORRUPT;
    }
    memcpy(h->magic, src, 8);
    h->slab_num = dyn_ld64le(src + 8);
    h->partition_size = dyn_ld32le(src + 16);
    h->flags = dyn_ld32le(src + 20);
    h->total_count = dyn_ld32le(src + 24);
    h->reserved0 = dyn_ld32le(src + 28);
    h->total_bytes = dyn_ld64le(src + 32);
    h->file_bytes = dyn_ld64le(src + 40);
    memset(h->pad, 0, sizeof h->pad);
    h->hdr_crc32c = dyn_ld32le(src + 60);
    if (h->flags != 0 || h->reserved0 != 0 || h->file_bytes < KV_VSLAB_HDR_SIZE ||
        !kv_env_is_pow2_u32(h->partition_size) || h->partition_size < KV_MIN_PART_SIZE ||
        h->partition_size > KV_MAX_PART_SIZE)
        return KV_ECORRUPT;
    return KV_OK;
}

static int kv_vslabw_drain(kv_vslabw_t* w)
{
    int rc;
    if (!w->blen)
        return KV_OK;
    rc = kv_io_write(w->env, w->file, w->buf, w->blen, w->off);
    if (rc != KV_OK)
        return rc;
    w->off += w->blen;
    w->blen = 0;
    return KV_OK;
}

static void kv_vslabw_free(kv_vslabw_t* w)
{
    int err = errno;
    if (w->file)
        w->env->close(w->env->ud, w->file);
    free(w->buf);
    free(w->path);
    free(w);
    errno = err;
}

int kv_vslabw_open(const kv_env_t* env, const char* path, uint64_t slab_num, uint32_t part_size, kv_vslabw_t** out)
{
    kv_vslabw_t* w;
    size_t plen;
    if (!out || !path || !*path || !slab_num)
        return KV_EINVAL;
    *out = NULL;
    w = (kv_vslabw_t*)calloc(1, sizeof *w);
    if (!w)
        return KV_ENOMEM;
    w->env = env ? env : kv_env_posix();
    w->slab_num = slab_num;
    w->part_size = part_size ? part_size : KV_DEFAULT_PART_SIZE;
    plen = strlen(path) + 1;
    w->path = (char*)malloc(plen);
    w->buf = (uint8_t*)malloc(KV_VSLAB_BUF);
    if (!w->path || !w->buf) {
        kv_vslabw_free(w);
        return KV_ENOMEM;
    }
    memcpy(w->path, path, plen);
    w->bcap = KV_VSLAB_BUF;
    w->file = w->env->open(w->env->ud, path);
    if (!w->file) {
        int rc = errno == EWOULDBLOCK ? KV_EBUSY : errno == ENOMEM ? KV_ENOMEM : KV_EIO;
        kv_vslabw_free(w);
        return rc;
    }
    if (w->env->truncate(w->env->ud, w->file, 0) != 0) {
        kv_vslabw_free(w);
        return KV_EIO;
    }
    // Reserve 64-byte header at offset 0 (filled atomically in kv_vslabw_finish)
    memset(w->buf, 0, KV_VSLAB_HDR_SIZE);
    w->blen = KV_VSLAB_HDR_SIZE;
    *out = w;
    return KV_OK;
}

int kv_vslabw_add(kv_vslabw_t* w, const uint8_t* val, size_t vlen, kv_vref_t* out_ref)
{
    uint64_t rec_off;
    size_t pad, rec_size;
    uint32_t crc;
    uint8_t hdr[8];
    int rc;
    if (!w || !out_ref || (!val && vlen) || vlen > KV_VAL_MAX)
        return KV_EINVAL;
    if (w->err)
        return w->err;
    rec_off = w->off + w->blen;
    pad = (8u - (vlen & 7u)) & 7u;
    rec_size = 8u + vlen + pad;
    if (rec_off > KV_VSLAB_MAX_OFF || rec_size > (uint64_t)UINT32_MAX - rec_off)
        return KV_EINVAL;
    crc = kv_vrec_crc(w->slab_num, (uint32_t)rec_off, val, vlen);
    dyn_st32le(hdr, (uint32_t)vlen);
    dyn_st32le(hdr + 4, crc);
    if (rec_size <= w->bcap - w->blen) {
        memcpy(w->buf + w->blen, hdr, 8);
        w->blen += 8;
        if (vlen) {
            memcpy(w->buf + w->blen, val, vlen);
            w->blen += vlen;
        }
        if (pad) {
            memset(w->buf + w->blen, 0, pad);
            w->blen += pad;
        }
        if (w->blen >= KV_VSLAB_BUF / 2u) {
            rc = kv_vslabw_drain(w);
            if (rc != KV_OK) {
                w->err = rc;
                return rc;
            }
        }
    } else {
        uint8_t zeros[8] = { 0 };
        rc = kv_vslabw_drain(w);
        if (rc == KV_OK)
            rc = kv_io_write(w->env, w->file, hdr, 8, w->off);
        if (rc == KV_OK)
            w->off += 8;
        if (rc == KV_OK && vlen) {
            rc = kv_io_write(w->env, w->file, val, vlen, w->off);
            if (rc == KV_OK)
                w->off += vlen;
        }
        if (rc == KV_OK && pad) {
            rc = kv_io_write(w->env, w->file, zeros, pad, w->off);
            if (rc == KV_OK)
                w->off += pad;
        }
        if (rc != KV_OK) {
            w->err = rc;
            return rc;
        }
    }
    w->total_count++;
    w->total_bytes += vlen;
    out_ref->slab_num = w->slab_num;
    out_ref->off = (uint32_t)rec_off;
    out_ref->len = (uint32_t)vlen;
    out_ref->crc32c = crc;
    return KV_OK;
}

uint64_t kv_vslabw_size(const kv_vslabw_t* w)
{
    return w ? w->off + w->blen : 0;
}

int kv_vslabw_finish(kv_vslabw_t* w, kv_vslab_info_t* out_info)
{
    kv_vpart_hdr_t h;
    uint8_t raw[KV_VSLAB_HDR_SIZE];
    int rc;
    if (!w)
        return KV_EINVAL;
    rc = w->err ? w->err : kv_vslabw_drain(w);
    if (rc == KV_OK) {
        memset(&h, 0, sizeof h);
        h.slab_num = w->slab_num;
        h.partition_size = w->part_size;
        h.total_count = w->total_count;
        h.total_bytes = w->total_bytes;
        h.file_bytes = w->off;
        kv_vhdr_encode(raw, &h);
        rc = kv_io_write(w->env, w->file, raw, sizeof raw, 0);
    }
    if (rc != KV_OK) {
        w->err = rc;
        kv_vslabw_abort(w);
        return rc;
    }
    if (out_info) {
        out_info->slab_num = w->slab_num;
        out_info->total_bytes = w->total_bytes;
        out_info->file_bytes = w->off;
        out_info->total_count = w->total_count;
    }
    kv_vslabw_free(w);
    return KV_OK;
}

void kv_vslabw_abort(kv_vslabw_t* w)
{
    int err = errno;
    if (!w)
        return;
    if (w->file) {
        w->env->close(w->env->ud, w->file);
        w->file = NULL;
    }
    if (w->path && w->env->remove)
        (void)w->env->remove(w->env->ud, w->path);
    kv_vslabw_free(w);
    errno = err;
}

int kv_vslab_open(const kv_env_t* env, const char* path, uint64_t expect_num, kv_vslab_t** out)
{
    kv_vslab_t* vs;
    uint8_t raw[KV_VSLAB_HDR_SIZE];
    uint64_t msz = 0;
    void* map;
    int rc;
    if (!out)
        return KV_EINVAL;
    *out = NULL;
    if (!env)
        env = kv_env_posix();
    if (!path || !*path || !env->open_read)
        return KV_EINVAL;
    vs = (kv_vslab_t*)calloc(1, sizeof *vs);
    if (!vs)
        return KV_ENOMEM;
    vs->env = env;
    atomic_init(&vs->refs, 1u);
    vs->file = env->open_read(env->ud, path);
    if (!vs->file) {
        rc = errno == ENOMEM ? KV_ENOMEM : KV_EIO;
        free(vs);
        return rc;
    }
    map = kv_env_mmap_ro(env, vs->file, &msz);
    if (map) {
        vs->map = (uint8_t*)map;
        vs->map_size = (size_t)msz;
        vs->size = msz;
    } else if (env->size(env->ud, vs->file, &vs->size) != 0) {
        kv_vslab_close(vs);
        return KV_EIO;
    }
    if (vs->size < KV_VSLAB_HDR_SIZE) {
        kv_vslab_close(vs);
        return KV_ECORRUPT;
    }
    if (vs->map) {
        memcpy(raw, vs->map, sizeof raw);
    } else {
        rc = kv_io_read(env, vs->file, raw, sizeof raw, 0);
        if (rc != KV_OK) {
            kv_vslab_close(vs);
            return rc;
        }
    }
    rc = kv_vhdr_decode(raw, &vs->hdr);
    if (rc != KV_OK || vs->hdr.file_bytes != vs->size || (expect_num && vs->hdr.slab_num != expect_num)) {
        kv_vslab_close(vs);
        return KV_ECORRUPT;
    }
    *out = vs;
    return KV_OK;
}

void kv_vslab_ref(kv_vslab_t* vs)
{
    if (vs)
        atomic_fetch_add_explicit(&vs->refs, 1u, memory_order_relaxed);
}

void kv_vslab_close(kv_vslab_t* vs)
{
    if (!vs)
        return;
    if (atomic_fetch_sub_explicit(&vs->refs, 1u, memory_order_acq_rel) != 1u)
        return;
    if (vs->map)
        kv_env_munmap_ro(vs->map, vs->map_size);
    if (vs->file)
        vs->env->close(vs->env->ud, vs->file);
    free(vs);
}

void kv_vslab_info(const kv_vslab_t* vs, kv_vslab_info_t* out)
{
    if (!vs || !out)
        return;
    out->slab_num = vs->hdr.slab_num;
    out->total_bytes = vs->hdr.total_bytes;
    out->file_bytes = vs->hdr.file_bytes;
    out->total_count = vs->hdr.total_count;
}

int kv_vslab_get(const kv_vslab_t* vs, const kv_vref_t* ref, uint8_t** scratch, size_t* scap,
    const uint8_t** out_ptr)
{
    uint32_t rec_len, rec_crc;
    if (!vs || !ref || !out_ptr)
        return KV_EINVAL;
    if (ref->slab_num != vs->hdr.slab_num || ref->off < KV_VSLAB_HDR_SIZE || (ref->off & 7u) != 0 ||
        ref->len > KV_VAL_MAX || (uint64_t)ref->off + 8u > vs->size ||
        (uint64_t)ref->len > vs->size - (uint64_t)ref->off - 8u)
        return KV_ECORRUPT;
    if (vs->map) {
        const uint8_t* p = vs->map + ref->off;
        rec_len = dyn_ld32le(p);
        rec_crc = dyn_ld32le(p + 4);
        if (rec_len != ref->len || rec_crc != ref->crc32c)
            return KV_ECORRUPT;
        if (kv_vrec_crc(vs->hdr.slab_num, ref->off, p + 8, ref->len) != rec_crc)
            return KV_ECORRUPT;
        *out_ptr = p + 8;
        return KV_OK;
    }
    if (!scratch || !scap)
        return KV_EINVAL;
    {
        size_t need = 8u + (size_t)ref->len;
        int rc;
        if (need > *scap) {
            uint8_t* q = (uint8_t*)realloc(*scratch, need);
            if (!q)
                return KV_ENOMEM;
            *scratch = q;
            *scap = need;
        }
        rc = kv_io_read(vs->env, vs->file, *scratch, need, ref->off);
        if (rc != KV_OK)
            return rc;
        rec_len = dyn_ld32le(*scratch);
        rec_crc = dyn_ld32le(*scratch + 4);
        if (rec_len != ref->len || rec_crc != ref->crc32c)
            return KV_ECORRUPT;
        if (kv_vrec_crc(vs->hdr.slab_num, ref->off, *scratch + 8, ref->len) != rec_crc)
            return KV_ECORRUPT;
        *out_ptr = *scratch + 8;
        return KV_OK;
    }
}

int kv_vslab_verify(const kv_vslab_t* vs)
{
    uint8_t raw[KV_VSLAB_HDR_SIZE];
    kv_vpart_hdr_t h;
    uint64_t off = KV_VSLAB_HDR_SIZE, sum_bytes = 0;
    uint32_t count = 0;
    uint8_t* tmp = NULL;
    size_t tcap = 0;
    int rc;
    if (!vs)
        return KV_EINVAL;
    if (vs->map) {
        memcpy(raw, vs->map, sizeof raw);
    } else {
        rc = kv_io_read(vs->env, vs->file, raw, sizeof raw, 0);
        if (rc != KV_OK)
            return rc;
    }
    rc = kv_vhdr_decode(raw, &h);
    if (rc != KV_OK || h.file_bytes != vs->size || h.slab_num != vs->hdr.slab_num)
        return KV_ECORRUPT;
    while (off < vs->size) {
        uint32_t vlen, crc;
        size_t pad, rec_size;
        const uint8_t* rec;
        if (vs->size - off < 8u || off > UINT32_MAX) {
            free(tmp);
            return KV_ECORRUPT;
        }
        if (vs->map) {
            rec = vs->map + off;
            vlen = dyn_ld32le(rec);
            crc = dyn_ld32le(rec + 4);
        } else {
            uint8_t rh[8];
            rc = kv_io_read(vs->env, vs->file, rh, 8, off);
            if (rc != KV_OK) {
                free(tmp);
                return rc;
            }
            vlen = dyn_ld32le(rh);
            crc = dyn_ld32le(rh + 4);
            rec = NULL;
        }
        if (vlen > KV_VAL_MAX) {
            free(tmp);
            return KV_ECORRUPT;
        }
        pad = (8u - (vlen & 7u)) & 7u;
        rec_size = 8u + (size_t)vlen + pad;
        if ((uint64_t)rec_size > vs->size - off) {
            free(tmp);
            return KV_ECORRUPT;
        }
        if (vs->map) {
            if (kv_vrec_crc(h.slab_num, (uint32_t)off, rec + 8, vlen) != crc) {
                free(tmp);
                return KV_ECORRUPT;
            }
            for (size_t i = 0; i < pad; i++) {
                if (rec[8u + vlen + i] != 0) {
                    free(tmp);
                    return KV_ECORRUPT;
                }
            }
        } else {
            if (rec_size > tcap) {
                uint8_t* q = (uint8_t*)realloc(tmp, rec_size);
                if (!q) {
                    free(tmp);
                    return KV_ENOMEM;
                }
                tmp = q;
                tcap = rec_size;
            }
            rc = kv_io_read(vs->env, vs->file, tmp, rec_size, off);
            if (rc != KV_OK) {
                free(tmp);
                return rc;
            }
            if (kv_vrec_crc(h.slab_num, (uint32_t)off, tmp + 8, vlen) != crc) {
                free(tmp);
                return KV_ECORRUPT;
            }
            for (size_t i = 0; i < pad; i++) {
                if (tmp[8u + vlen + i] != 0) {
                    free(tmp);
                    return KV_ECORRUPT;
                }
            }
        }
        off += rec_size;
        sum_bytes += vlen;
        count++;
    }
    free(tmp);
    return (count == h.total_count && sum_bytes == h.total_bytes) ? KV_OK : KV_ECORRUPT;
}

void kv_vslab_evict_cold(kv_vslab_t* vs)
{
    if (vs && vs->map)
        kv_env_madvise_cold(vs->map, vs->map_size);
}

void kv_vslab_preload(kv_vslab_t* vs)
{
    if (vs && vs->map)
        kv_env_madvise_preload(vs->map, vs->map_size);
}

uint64_t kv_vslab_resident_bytes(const kv_vslab_t* vs)
{
    return (vs && vs->map) ? kv_env_resident_bytes(vs->map, vs->map_size) : 0;
}

uint64_t kv_vslab_mapped_bytes(const kv_vslab_t* vs)
{
    return (vs && vs->map) ? (uint64_t)vs->map_size : 0;
}
