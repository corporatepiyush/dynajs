#ifndef DYN_KV_VSLAB_H
#define DYN_KV_VSLAB_H

#include "kv.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KV_VREF_SIZE 20u

// 20-byte Value Separation handle stored inline in SSTable when value > valueThreshold
typedef struct {
    uint64_t slab_num;
    uint32_t off;
    uint32_t len;
    uint32_t crc32c;
} kv_vref_t;

// 64-byte per-value-slab metadata header at offset 0 of vNNNNNN.val
typedef struct {
    char magic[8];
    uint64_t slab_num;
    uint32_t partition_size;
    uint32_t flags;
    uint32_t total_count;
    uint32_t reserved0;
    uint64_t total_bytes;
    uint64_t file_bytes;
    uint8_t pad[12];
    uint32_t hdr_crc32c;
} kv_vpart_hdr_t;

_Static_assert(sizeof(kv_vpart_hdr_t) == 64u, "kv_vpart_hdr_t must be 64B");

typedef struct {
    uint64_t slab_num;
    uint64_t total_bytes;
    uint64_t file_bytes;
    uint32_t total_count;
} kv_vslab_info_t;

typedef struct kv_vslabw kv_vslabw_t;
typedef struct kv_vslab kv_vslab_t;

int kv_vslabw_open(const kv_env_t* env, const char* path, uint64_t slab_num, uint32_t part_size, kv_vslabw_t** out);
int kv_vslabw_add(kv_vslabw_t* w, const uint8_t* val, size_t vlen, kv_vref_t* out_ref);
uint64_t kv_vslabw_size(const kv_vslabw_t* w);
int kv_vslabw_finish(kv_vslabw_t* w, kv_vslab_info_t* out_info);
void kv_vslabw_abort(kv_vslabw_t* w);

int kv_vslab_open(const kv_env_t* env, const char* path, uint64_t expect_num, kv_vslab_t** out);
void kv_vslab_ref(kv_vslab_t* vs);
void kv_vslab_close(kv_vslab_t* vs);
void kv_vslab_info(const kv_vslab_t* vs, kv_vslab_info_t* out);
// Zero-copy mmap read (or scratch buffer copy if non-POSIX env); verifies exact salted record CRC32C
int kv_vslab_get(const kv_vslab_t* vs, const kv_vref_t* ref, uint8_t** scratch, size_t* scap,
    const uint8_t** out_ptr);
int kv_vslab_verify(const kv_vslab_t* vs);
void kv_vslab_evict_cold(kv_vslab_t* vs);
void kv_vslab_preload(kv_vslab_t* vs);
uint64_t kv_vslab_resident_bytes(const kv_vslab_t* vs);
uint64_t kv_vslab_mapped_bytes(const kv_vslab_t* vs);

#ifdef __cplusplus
}
#endif

#endif
