#ifndef DYN_KV_CACHE_H
#define DYN_KV_CACHE_H

#include "kv-sst.h"
#include <stdatomic.h>

/* refs counts the pins plus one while the cache holds the block; whoever drops the last one disposes of it. */
typedef struct {
    _Atomic uint32_t refs;
    uint32_t end, nrestart, cap;
    uint8_t data[];
} kv_blk_t;

/* A new table id, so a reopened or rewritten file never meets blocks of an earlier one. */
uint64_t kv_cache_id(kv_cache_t* c);
/* The block, pinned for the caller, or NULL. */
kv_blk_t* kv_cache_get(kv_cache_t* c, uint64_t id, uint32_t idx);
/* A block of at least n bytes, pinned and outside the cache, reusing the last one dropped; NULL without memory. */
kv_blk_t* kv_cache_blk(kv_cache_t* c, size_t n);
/* The cache takes its own reference; a block over the capacity stays outside. */
void kv_cache_add(kv_cache_t* c, kv_blk_t* b, uint64_t id, uint32_t idx);
void kv_cache_release(kv_cache_t* c, kv_blk_t* b);
void kv_cache_purge(kv_cache_t* c, uint64_t id);

#endif
