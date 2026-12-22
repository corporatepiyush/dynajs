#ifndef HD_ALLOC_H
#define HD_ALLOC_H

#include "hd-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

// Partition-local segregated size-class blob allocator (16B..4096B free lists + large block coalescing)
#define HD_ALLOC_CLASSES 9u
#define HD_ALLOC_MAGIC 0x4D444131u

typedef struct {
    uint32_t magic;
    uint32_t part_size;
    uint32_t bump_off;
    uint32_t live_bytes;
    uint32_t live_blocks;
    uint32_t large_free_head;
    uint32_t free_heads[HD_ALLOC_CLASSES];
    uint32_t reserved0;
} hd_palloc_hdr_t;

_Static_assert(sizeof(hd_palloc_hdr_t) == 64, "hd_palloc_hdr_t must be 64 bytes");

void hd_palloc_init(void* part_base, uint32_t part_size);
uint32_t hd_palloc_alloc(void* part_base, uint32_t len);
void hd_palloc_free(void* part_base, uint32_t off);
void* hd_palloc_ptr(void* part_base, uint32_t off, uint32_t* out_len);
const void* hd_palloc_ptr_const(const void* part_base, uint32_t off, uint32_t* out_len);
uint32_t hd_palloc_live_bytes(const void* part_base);
uint32_t hd_palloc_live_blocks(const void* part_base);

#ifdef __cplusplus
}
#endif

#endif
