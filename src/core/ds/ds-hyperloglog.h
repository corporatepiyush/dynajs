#ifndef DS_HYPERLOGLOG_H
#define DS_HYPERLOGLOG_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dyn_hll dyn_hll_t;

#define DYN_HLL_MIN_PRECISION 4
#define DYN_HLL_MAX_PRECISION 18

/* Seed 0: keys hash with xxh64 seed 0 (the unseeded layout); NULL on a bad precision or allocation failure. */
dyn_hll_t* dyn_hll_new(uint32_t precision);

/* Keys hash with xxh64(key, seed); sketches merge only with an equal precision and seed. */
dyn_hll_t* dyn_hll_new_seeded(uint32_t precision, uint64_t seed);

void dyn_hll_free(dyn_hll_t* h);

void dyn_hll_add(dyn_hll_t* h, const char* k, size_t n);

/* Adds key i = buf[off[i]..off[i+1]) for i < n. */
void dyn_hll_add_many(dyn_hll_t* h, const uint8_t* buf, const uint32_t* off, uint32_t n);

void dyn_hll_add_hash(dyn_hll_t* h, uint64_t hash);

/* Ertl's improved estimator (no bias tables); cached until the registers change. */
double dyn_hll_count(dyn_hll_t* h);

uint32_t dyn_hll_precision(const dyn_hll_t* h);

uint32_t dyn_hll_registers(const dyn_hll_t* h);

uint64_t dyn_hll_seed(const dyn_hll_t* h);

/* Register-wise max of b into a; 0, -1 when the precisions differ, -2 when the seeds differ. */
int dyn_hll_merge(dyn_hll_t* a, const dyn_hll_t* b);

/* 1 when precision, seed and every register are equal. */
int dyn_hll_equals(const dyn_hll_t* a, const dyn_hll_t* b);

void dyn_hll_clear(dyn_hll_t* h);

/* An independent copy; NULL on allocation failure. */
dyn_hll_t* dyn_hll_clone(const dyn_hll_t* h);

/* Native bytes: the struct plus one byte per register. */
uint64_t dyn_hll_bytes(const dyn_hll_t* h);

/* Writes registers from start into t (JS typed-array conversion); returns the count written. */
uint32_t dyn_hll_copy_into(const dyn_hll_t* h, uint64_t start, const dyn_tview_t* t);

/* Record body: SEEDED marker, precision, seed, registers (raw or runs); 0, or -1 when the sink fails. */
int dyn_hll_encode(const dyn_hll_t* h, const dyn_ds_sink* s);

/* Reads a seeded or legacy body (legacy seed 0); 0, -1 malformed, -2 allocation failure. */
int dyn_hll_decode(dyn_hll_t** out, const dyn_ds_source* s);

const uint8_t* dyn_hll_data(const dyn_hll_t* h);

uint8_t* dyn_hll_data_mut(dyn_hll_t* h);

int dyn_hll_regs_valid(const dyn_hll_t* h);
uint8_t* dyn_hll_swap_regs(dyn_hll_t* h, uint8_t* reg);

#ifdef __cplusplus
}
#endif

#endif
