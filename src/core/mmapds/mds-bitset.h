#ifndef MDS_BITSET_H
#define MDS_BITSET_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// Block-range partitioned sparse BitSet with O(1) popcount & 0-fault sparse nextSet via meta.mds
#define MDS_BITSET_MAGIC 0x4D444253u
#define MDS_BITSET_MAX_BITS (1ull << 30)

typedef struct {
    uint32_t magic;
    uint32_t num_blocks;
    uint64_t total_pop;
    uint64_t bits_per_part;
} mds_bitset_smeta_t;

_Static_assert(sizeof(mds_bitset_smeta_t) <= 256, "mds_bitset_smeta_t must fit in smeta[256]");

int mds_bitset_init(mds_store_t* st, uint64_t hint_bits);
uint64_t mds_bitset_count(const mds_store_t* st);

int mds_bitset_set(mds_store_t* st, uint64_t bit);
int mds_bitset_clear_bit(mds_store_t* st, uint64_t bit);
int mds_bitset_flip(mds_store_t* st, uint64_t bit);
int mds_bitset_get(mds_store_t* st, uint64_t bit, int* out);
int mds_bitset_next_set(mds_store_t* st, uint64_t from, int64_t* out);
int mds_bitset_clear_all(mds_store_t* st);

// In-place bitwise ops (0=AND, 1=OR, 2=XOR), skipping zero partitions and freeing emptied partitions
int mds_bitset_bitop(mds_store_t* dst, mds_store_t* src, int op);

// Stateless keyset-paginated scan of set bit indices in [lo, hi]
int mds_bitset_scan(mds_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_bit,
    size_t limit, uint64_t* out_bits, size_t* out_n, int* out_has_more, uint64_t* out_next);

#ifdef __cplusplus
}
#endif

#endif
