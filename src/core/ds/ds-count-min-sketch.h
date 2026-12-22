#ifndef DS_COUNT_MIN_SKETCH_H
#define DS_COUNT_MIN_SKETCH_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dyn_cms dyn_cms_t;

#define DYN_CMS_MAX_DEPTH 64
#define DYN_CMS_MAX_COUNTERS (1u << 24)

/* Seed 0 (the unseeded layout); NULL when width or depth is 0, width * depth > 2^24, or allocation fails. */
dyn_cms_t* dyn_cms_new(uint32_t width, uint32_t depth);

/* Row i probes column (h1 + i * h2) % width, h1 = xxh64(key, seed); sketches merge only with an equal shape and seed. */
dyn_cms_t* dyn_cms_new_seeded(uint32_t width, uint32_t depth, uint64_t seed);

void dyn_cms_free(dyn_cms_t* s);

/* Saturating add of count to the key's counters and to the total. */
void dyn_cms_add(dyn_cms_t* s, const char* k, size_t n, uint64_t count);

uint64_t dyn_cms_count(const dyn_cms_t* s, const char* k, size_t n);

/* Key i = buf[off[i]..off[i+1]); counts NULL adds 1 per key. */
void dyn_cms_add_many(dyn_cms_t* s, const uint8_t* buf, const uint32_t* off, const uint64_t* counts, uint32_t n);
void dyn_cms_count_many(const dyn_cms_t* s, const uint8_t* buf, const uint32_t* off, uint32_t n, uint64_t* out);

uint64_t dyn_cms_total(const dyn_cms_t* s);

uint32_t dyn_cms_width(const dyn_cms_t* s);

uint32_t dyn_cms_depth(const dyn_cms_t* s);

uint64_t dyn_cms_seed(const dyn_cms_t* s);

/* Saturating counter-wise sum of b into a; 0, -1 when width or depth differ, -2 when the seeds differ. */
int dyn_cms_merge(dyn_cms_t* a, const dyn_cms_t* b);

/* 1 when shape, seed, total and every counter are equal. */
int dyn_cms_equals(const dyn_cms_t* a, const dyn_cms_t* b);

void dyn_cms_clear(dyn_cms_t* s);

/* An independent copy; NULL on allocation failure. */
dyn_cms_t* dyn_cms_clone(const dyn_cms_t* s);

/* Native bytes: the struct plus 8 per counter. */
uint64_t dyn_cms_bytes(const dyn_cms_t* s);

/* Writes counters (row-major) from start into t (JS typed-array conversion); returns the count written. */
uint32_t dyn_cms_copy_into(const dyn_cms_t* s, uint64_t start, const dyn_tview_t* t);

/* Record body: SEEDED marker, width, depth, total, seed, counters (raw or sparse); 0, or -1 when the sink fails. */
int dyn_cms_encode(const dyn_cms_t* s, const dyn_ds_sink* sink);

/* Reads a seeded or legacy body (legacy seed 0); 0, -1 malformed, -2 allocation failure. */
int dyn_cms_decode(dyn_cms_t** out, const dyn_ds_source* src);

const uint64_t* dyn_cms_counters(const dyn_cms_t* s);

uint64_t* dyn_cms_counters_mut(dyn_cms_t* s);

void dyn_cms_set_total(dyn_cms_t* s, uint64_t total);
uint64_t* dyn_cms_swap_counters(dyn_cms_t* s, uint64_t* c);

#ifdef __cplusplus
}
#endif

#endif
