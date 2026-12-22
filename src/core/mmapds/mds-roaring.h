#ifndef MDS_ROARING_H
#define MDS_ROARING_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_ROAR_MAGIC 0x4D445242u
#define MDS_ROAR_KIND_ARRAY 0u
#define MDS_ROAR_KIND_BITMAP 1u
#define MDS_ROAR_ARRAY_MAX 4096u
#define MDS_ROAR_BITMAP_WORDS 1024u
#define MDS_ROAR_BITMAP_BYTES 8192u

// Directory entry in meta.mds routing (exact 16 bytes, sorted ascending by hi)
typedef struct {
    uint16_t hi;
    uint16_t kind;
    uint32_t card;
    uint32_t part_id;
    uint32_t slot_idx;
} mds_roar_dir_t;

_Static_assert(sizeof(mds_roar_dir_t) == 16, "mds_roar_dir_t must be 16 bytes");

typedef struct {
    uint32_t magic;
    uint32_t num_containers;
    uint32_t slots_per_part;
    uint32_t free_slot_head;
    uint32_t alloc_parts;
    uint32_t next_slot_part;
    uint32_t next_slot_idx;
    uint32_t free_slot_idx;
    uint64_t total_card;
} mds_roar_smeta_t;

_Static_assert(sizeof(mds_roar_smeta_t) <= 256, "mds_roar_smeta_t must fit in smeta[256]");

int mds_roar_init(mds_store_t* st);
int mds_roar_add(mds_store_t* st, uint32_t x, int* out_added);
int mds_roar_remove(mds_store_t* st, uint32_t x, int* out_removed);
int mds_roar_has(mds_store_t* st, uint32_t x, int* out_has);
int mds_roar_add_range(mds_store_t* st, uint64_t lo, uint64_t hi);
int mds_roar_remove_range(mds_store_t* st, uint64_t lo, uint64_t hi);
int mds_roar_rank(mds_store_t* st, uint32_t x, uint64_t* out_rank);
int mds_roar_select(mds_store_t* st, uint64_t idx, uint32_t* out_val, int* out_found);
int mds_roar_range_card(mds_store_t* st, uint64_t lo, uint64_t hi, uint64_t* out_card);
int mds_roar_min(mds_store_t* st, uint32_t* out_val, int* out_found);
int mds_roar_max(mds_store_t* st, uint32_t* out_val, int* out_found);
int mds_roar_clear(mds_store_t* st);
int mds_roar_to_array(mds_store_t* st, uint32_t** out_arr, size_t* out_n);
int mds_roar_scan(mds_store_t* st, uint32_t lo, uint32_t hi, int has_after, uint32_t after, size_t limit,
    uint32_t* out_vals, size_t* out_n, int* out_has_more, uint32_t* out_next);

typedef enum {
    MDS_ROAR_OP_AND = 0,
    MDS_ROAR_OP_OR = 1,
    MDS_ROAR_OP_XOR = 2,
    MDS_ROAR_OP_ANDNOT = 3
} mds_roar_op_t;

int mds_roar_binop(mds_store_t* dst, mds_store_t* other, mds_roar_op_t op);
int mds_roar_binop_card(mds_store_t* a, mds_store_t* b, mds_roar_op_t op, uint64_t* out_card);
int mds_roar_intersects(mds_store_t* a, mds_store_t* b, int* out_yes);
int mds_roar_is_subset(mds_store_t* a, mds_store_t* b, int* out_yes);

#ifdef __cplusplus
}
#endif

#endif
