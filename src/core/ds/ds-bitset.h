#ifndef DS_BITSET_H
#define DS_BITSET_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t* words;
    uint32_t nwords;
    uint32_t cc;
} dyn_bitset_t;

enum { DYN_BITSET_AND,
    DYN_BITSET_OR,
    DYN_BITSET_XOR };

#define DYN_BITSET_MAX_WORDS (1u << 24)
#define DYN_BITSET_MAX_BITS (DYN_BITSET_MAX_WORDS * 64u)
#define DYN_BITSET_MAX_CHUNKED_WORDS (1u << 22)

void dyn_bitset_init(dyn_bitset_t* b);

void dyn_bitset_free(dyn_bitset_t* b);

int dyn_bitset_reserve(dyn_bitset_t* b, uint32_t word_index);

uint64_t dyn_bitset_count(const dyn_bitset_t* b);

int64_t dyn_bitset_next_set(const dyn_bitset_t* b, uint32_t from);

/* The last set bit at position <= from (any from), or -1. */
int64_t dyn_bitset_prev_set(const dyn_bitset_t* b, uint32_t from);

int dyn_bitset_combine(dyn_bitset_t* a, const dyn_bitset_t* o, int op);

/* Clears every bit; the capacity stays. */
void dyn_bitset_reset(dyn_bitset_t* b);

/* dst is uninitialised; copies the words up to the last non-zero one and cc. 0, or -1 out of memory. */
int dyn_bitset_clone(dyn_bitset_t* dst, const dyn_bitset_t* src);

/* 1 when both hold the same set bits, whatever their capacities. */
int dyn_bitset_equal(const dyn_bitset_t* a, const dyn_bitset_t* b);

/* Index of the last non-zero word + 1 (0 when empty). */
uint32_t dyn_bitset_used_words(const dyn_bitset_t* b);

/* Frees the capacity past the last non-zero word (a failed realloc keeps it). */
void dyn_bitset_shrink(dyn_bitset_t* b);

/* Bytes of the word array. */
size_t dyn_bitset_bytes(const dyn_bitset_t* b);

/* Sets idx[0..k): newly set count, -1 out of memory or -2 an index >= DYN_BITSET_MAX_BITS (both change nothing). */
int64_t dyn_bitset_set_many(dyn_bitset_t* b, const uint32_t* idx, uint32_t k);

/* Clears idx[0..k) (any index); returns how many were set. */
uint32_t dyn_bitset_clear_many(dyn_bitset_t* b, const uint32_t* idx, uint32_t k);

/* out[i] = bit idx[i] (any index; 0 past the capacity). */
void dyn_bitset_get_many(const dyn_bitset_t* b, const uint32_t* idx, uint32_t k, uint8_t* out);

/* Ascending set-bit indices from the start-th set bit (0-based) into out; returns the count, at most max. */
uint32_t dyn_bitset_fill(const dyn_bitset_t* b, uint64_t start, uint32_t* out, uint32_t max);

/* As dyn_bitset_fill into a typed view (JS typed-array conversion); returns the count, at most t->n. */
uint32_t dyn_bitset_copy_into(const dyn_bitset_t* b, uint64_t start, const dyn_tview_t* t);

/* Writes the chunked record (EMPTY/ARRAY/RUN/BITMAP per 1024 words, trailing zero words trimmed) at any size;
   0, or -1 sink failed. */
int dyn_bitset_encode(const dyn_bitset_t* b, const dyn_ds_sink* s);

/* Reads a chunked (past DYN_BITSET_MAX_CHUNKED_WORDS the last word must be set) or raw record into a fresh b, charging
   8 bytes per declared word before allocating; 0, -1 malformed or over budget/max_words, -2 out of memory. */
int dyn_bitset_decode(dyn_bitset_t* b, const dyn_ds_source* s, uint32_t max_words);

static inline int dyn_bitset_set(dyn_bitset_t* b, uint32_t i)
{
    if ((i >> 6) >= b->nwords && dyn_bitset_reserve(b, i >> 6) < 0)
        return -1;
    b->words[i >> 6] |= (uint64_t)1 << (i & 63);
    return 0;
}

static inline int dyn_bitset_flip(dyn_bitset_t* b, uint32_t i)
{
    if ((i >> 6) >= b->nwords && dyn_bitset_reserve(b, i >> 6) < 0)
        return -1;
    b->words[i >> 6] ^= (uint64_t)1 << (i & 63);
    return 0;
}

static inline void dyn_bitset_clear(dyn_bitset_t* b, uint32_t i)
{
    if ((i >> 6) < b->nwords)
        b->words[i >> 6] &= ~((uint64_t)1 << (i & 63));
}

static inline int dyn_bitset_get(const dyn_bitset_t* b, uint32_t i)
{
    return (i >> 6) < b->nwords && (b->words[i >> 6] & ((uint64_t)1 << (i & 63))) != 0;
}

#ifdef __cplusplus
}
#endif

#endif
