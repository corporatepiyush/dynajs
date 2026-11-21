#ifndef DYN_SKETCHK_H
#define DYN_SKETCHK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { DYN_SK_OK = 0, DYN_SK_STOP = 1, DYN_SK_E_NOMEM = -1, DYN_SK_E_ARG = -2 };

enum { DYN_SK_WORD = 0, DYN_SK_CHAR = 1 };

#define DYN_SK_MAX_SHINGLE 16u
#define DYN_SK_BATCH 128u
#define DYN_SK_HOLD 256u
#define DYN_SK_CHUNK 16384u

typedef struct {
    int unit;
    unsigned size;
    uint64_t seed;
    size_t chunk;
} dyn_sk_featopt_t;

typedef int (*dyn_sk_feat_fn)(void* ctx, const uint64_t* h, size_t n);

/* Features v1 of UTF-8 s[0..n) (ill-formed bytes separate): xxh64 shingles of 1..16 words or chars after NFKC + simple lowercase; chunk 0 = 16 KiB, no effect on results.
   fn gets <= DYN_SK_BATCH hashes about once per chunk (n 0: a poll; a stretch with no safe NFKC cut is one step); nonzero ends DYN_SK_STOP; else OK, E_NOMEM, E_ARG. */
int dyn_sk_features(const uint8_t* s, size_t n, const dyn_sk_featopt_t* o, dyn_sk_feat_fn fn, void* ctx);

typedef struct {
    const char* name;
    void (*count)(const uint64_t* h, size_t n, uint64_t count[64]);
} dyn_sk_kern_t;

/* The i-th bit-count kernel this CPU can run (count[b] += hashes with bit b), NULL past the last; 0 is scalar, the last is the default. */
const dyn_sk_kern_t* dyn_sk_kernel(unsigned i);

typedef struct {
    const dyn_sk_kern_t* kern;
    uint64_t n;
    uint64_t count[64];
    size_t held;
    uint64_t hold[DYN_SK_HOLD];
} dyn_sk_simhash_t;

/* kern NULL = default; the state owns nothing and needs no destructor. */
void dyn_sk_simhash_init(dyn_sk_simhash_t* s, const dyn_sk_kern_t* kern);

void dyn_sk_simhash_add(dyn_sk_simhash_t* s, const uint64_t* h, size_t n);

/* out[b] = added hashes with bit b set. */
void dyn_sk_simhash_counts(const dyn_sk_simhash_t* s, uint64_t out[64]);

/* Charikar SimHash: bit b is set when more than half of the added hashes have it (a tie or nothing added gives 0). */
uint64_t dyn_sk_simhash_value(const dyn_sk_simhash_t* s);

typedef struct {
    int64_t with[64];
    int64_t all;
} dyn_sk_wsimhash_t;

/* Streaming weighted SimHash (fewer than 2^32 hashes in all): bit b set when the weights of hashes with it exceed those without. */
void dyn_sk_wsimhash_init(dyn_sk_wsimhash_t* s);

void dyn_sk_wsimhash_add(dyn_sk_wsimhash_t* s, const uint64_t* h, const int32_t* w, size_t n);

uint64_t dyn_sk_wsimhash_value(const dyn_sk_wsimhash_t* s);

/* One-shot: bit b set when the weights of hashes with it exceed those without (w NULL: all 1); n < 2^32. */
uint64_t dyn_sk_simhash_of(const uint64_t* h, const int32_t* w, size_t n);

#define DYN_SK_MAX_HASHES 4096u
#define DYN_SK_EMPTY 0xFFFFFFFFu

typedef struct {
    unsigned k, top, held, streaming;
    uint64_t seed;
    uint64_t *key, *hold, *seen;
    uint32_t* print;
    uint16_t* hist;
} dyn_sk_minhash_t;

/* Bytes of 8-byte aligned workspace for a k-slot state, 0 when k is outside 1..DYN_SK_MAX_HASHES (at most 76 KiB). */
size_t dyn_sk_minhash_bytes(unsigned k);

/* MinHash v1 by Fast Similarity Sketching (arXiv 1704.04370 Alg. 1) over 64-bit element hashes, duplicates free; E_ARG for a bad k or NULL.
   work holds dyn_sk_minhash_bytes(k) bytes, stays owned by the caller and must outlive the state. */
int dyn_sk_minhash_init(dyn_sk_minhash_t* m, unsigned k, uint64_t seed, void* work);

void dyn_sk_minhash_add(dyn_sk_minhash_t* m, const uint64_t* h, size_t n);

/* out[0..k): fingerprint of each slot's winning element (never DYN_SK_EMPTY), or all DYN_SK_EMPTY after no element; add may follow. */
void dyn_sk_minhash_get(dyn_sk_minhash_t* m, uint32_t* out);

/* Estimated Jaccard similarity: slots equal and not empty over k; NaN when k is 0 or both signatures are empty. */
double dyn_sk_minhash_jaccard(const uint32_t* a, const uint32_t* b, size_t k);

#ifdef __cplusplus
}
#endif

#endif
