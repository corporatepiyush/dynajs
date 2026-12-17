#ifndef DS_TOPK_H
#define DS_TOPK_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char* key;
    uint32_t klen;
    uint32_t hpos;
    double count;
    double err;
} dyn_topk_slot;

typedef struct {
    uint32_t k, n;
    dyn_topk_slot* s;
    uint32_t* heap;
    dyn_ds_smap idx;
    double total;
    uint64_t seed;
} dyn_topk_t;

#define DYN_TOPK_MAX_K (1u << 20)

enum { DYN_TOPK_OK = 0,
    DYN_TOPK_ENOMEM = -1,
    DYN_TOPK_EINVAL = -2,
    DYN_TOPK_EOVERFLOW = -3,
    DYN_TOPK_ESELF = -4,
    DYN_TOPK_EK = -5 };

/* k in 1..DYN_TOPK_MAX_K; keys hash with xxh64(key, seed), which only steers the index (never a result). */
int dyn_topk_init(dyn_topk_t* t, uint32_t k, uint64_t seed);

void dyn_topk_free(dyn_topk_t* t);

/* Counts c (> 0, finite) for the key; *evicted gets the evicted key (caller frees with dyn_ds_free) or NULL.
   ENOMEM, EINVAL or EOVERFLOW (total would leave the doubles) leave t unchanged. */
int dyn_topk_add(dyn_topk_t* t, const char* k, size_t n, double c, char** evicted, size_t* evn);

/* add() for key i = buf[off[i]..off[i+1]) with counts[i] (NULL: 1); counts and the total are checked first
   (*done = failing index); on ENOMEM the first *done keys stay added. */
int dyn_topk_add_many(dyn_topk_t* t, const uint8_t* buf, const uint32_t* off, const double* counts, uint32_t n, uint32_t* done);

/* The slot holding the key, or NULL. */
const dyn_topk_slot* dyn_topk_find(const dyn_topk_t* t, const char* k, size_t n);

/* The index hash of a key; pass it to victim() and add_hashed() to hash once. */
uint64_t dyn_topk_key_hash(const dyn_topk_t* t, const char* k, size_t n);

/* The slot add(k) would evict (summary full, key untracked), or NULL; h = dyn_topk_key_hash(t, k, n).
   Lets a caller build its result before committing; valid until the next change. */
const dyn_topk_slot* dyn_topk_victim(const dyn_topk_t* t, const char* k, size_t n, uint64_t h);

/* add() with h = dyn_topk_key_hash(t, k, n) (any other h corrupts the index). */
int dyn_topk_add_hashed(dyn_topk_t* t, const char* k, size_t n, uint64_t h, double c, char** evicted, size_t* evn);

/* out[i] = count of key i (0 when untracked); has[i] = 1 when tracked. Either may be NULL. */
void dyn_topk_query_many(const dyn_topk_t* t, const uint8_t* buf, const uint32_t* off, uint32_t n, double* out, uint8_t* has);

/* The smallest count when all k counters are in use, else 0: an upper bound for every untracked key. */
double dyn_topk_floor(const dyn_topk_t* t);

/* ord = slot indexes by count descending, ties by key bytes; 0 or ENOMEM. */
int dyn_topk_sorted(const dyn_topk_t* t, uint32_t* ord);

/* Parallel Space-Saving merge of b into a: equal k required (EK), a != b (ESELF); ENOMEM/EOVERFLOW leave a unchanged. */
int dyn_topk_merge(dyn_topk_t* a, const dyn_topk_t* b);

/* Deep copy into the uninitialised dst with its own seed; 0 or ENOMEM. */
int dyn_topk_clone(dyn_topk_t* dst, const dyn_topk_t* src, uint64_t seed);

/* 1 when k, total and every key's count and error are equal. */
int dyn_topk_equals(const dyn_topk_t* a, const dyn_topk_t* b);

void dyn_topk_clear(dyn_topk_t* t);

/* Native bytes: struct, k slots, heap, index and key bytes. */
uint64_t dyn_topk_bytes(const dyn_topk_t* t);

/* Writes counts in sorted order from the start-th into d; 0 or ENOMEM, *written = cells written. */
int dyn_topk_copy_into(const dyn_topk_t* t, uint64_t start, const dyn_tview_t* d, uint32_t* written);

/* Record body: k, n (u32), total (f64), then per counter key (u32 length + bytes), count, error (f64). */
int dyn_topk_encode(const dyn_topk_t* t, const dyn_ds_sink* s);

/* Reads a body; k slots charged and key lengths checked against what is left before allocation.
   0, -1 malformed, -2 allocation failure. */
int dyn_topk_decode(dyn_topk_t* t, const dyn_ds_source* s, uint64_t seed);

#ifdef __cplusplus
}
#endif

#endif
