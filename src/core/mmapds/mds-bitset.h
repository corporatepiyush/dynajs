#ifndef MDS_BITSET_H
#define MDS_BITSET_H

#include "bs-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// Block-range partitioned sparse BitSet with 64B data headers + super-bitmap nextSet in idx.mds
#define MDS_BITSET_MAGIC 0x4D444254u
#define MDS_BITSET_RT_MAGIC 0x4D444255u
#define MDS_BITSET_DPART_HDR_OFF 64u
#define MDS_BITSET_MAX_BITS (1ull << 30)

typedef struct {
    uint32_t magic;
    uint32_t num_blocks;
    uint32_t words_per_part;
    uint32_t pad0;
    uint64_t total_pop;
    uint64_t bits_per_part;
    uint64_t bpp_inv;
} mds_bitset_smeta_t;

_Static_assert(sizeof(mds_bitset_smeta_t) <= 256u, "mds_bitset_smeta_t must fit in smeta[256]");

int mds_bitset_init(bs_store_t* st, uint64_t hint_bits);
int mds_bitset_validate_open(bs_store_t* st);
int mds_bitset_compact(bs_store_t* st);
uint64_t mds_bitset_count(const bs_store_t* st);

int mds_bitset_set(bs_store_t* st, uint64_t bit);
int mds_bitset_clear_bit(bs_store_t* st, uint64_t bit);
int mds_bitset_flip(bs_store_t* st, uint64_t bit);
int mds_bitset_get(bs_store_t* st, uint64_t bit, int* out);
int mds_bitset_next_set(bs_store_t* st, uint64_t from, int64_t* out);
int mds_bitset_clear_all(bs_store_t* st);

// In-place bitwise ops (0=AND, 1=OR, 2=XOR), skipping zero partitions and freeing emptied partitions
int mds_bitset_bitop(bs_store_t* dst, bs_store_t* src, int op);

// Stateless keyset-paginated scan of set bit indices in [lo, hi]
int mds_bitset_scan(bs_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_bit,
    size_t limit, uint64_t* out_bits, size_t* out_n, int* out_has_more, uint64_t* out_next);

#ifdef __cplusplus
}
#endif

#endif
