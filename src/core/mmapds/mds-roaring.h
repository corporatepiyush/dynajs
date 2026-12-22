#ifndef MDS_ROARING_H
#define MDS_ROARING_H

#include "roar-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_ROAR_MAGIC 0x4D445243u
#define MDS_ROAR_RT_MAGIC 0x4D445244u
#define MDS_ROAR_KIND_INLINE_ARR 0u
#define MDS_ROAR_KIND_INLINE_RUN 1u
#define MDS_ROAR_KIND_EXT_ARR 2u
#define MDS_ROAR_KIND_EXT_RUN 3u
#define MDS_ROAR_KIND_EXT_BITMAP 4u
#define MDS_ROAR_INLINE_ARR_MAX 8u
#define MDS_ROAR_INLINE_RUN_MAX 4u
#define MDS_ROAR_ARRAY_MAX 4096u
#define MDS_ROAR_RUN_MAX 2048u
#define MDS_ROAR_BITMAP_WORDS 1024u
#define MDS_ROAR_BITMAP_BYTES 8192u
#define MDS_ROAR_NUM_CLASSES 8u
#define MDS_ROAR_DPART_HDR_OFF 64u

// Directory entry in idx.mds routing (exact 24 bytes, sorted ascending by hi)
typedef struct {
    uint16_t hi;
    uint8_t kind;
    uint8_t cls;
    uint32_t card;
    union {
        uint16_t inl[8];
        struct {
            uint32_t part_id;
            uint32_t byte_off;
            uint32_t nruns;
            uint32_t pad0;
        } ext;
    } u;
} mds_roar_dir_t;

_Static_assert(sizeof(mds_roar_dir_t) == 24u, "mds_roar_dir_t must be 24 bytes");

typedef struct {
    uint32_t magic;
    uint32_t num_containers;
    uint32_t alloc_parts;
    uint32_t bump_pid;
    uint32_t bump_off;
    uint32_t pad0;
    uint64_t total_card;
    uint32_t free_pid[MDS_ROAR_NUM_CLASSES];
    uint32_t free_off[MDS_ROAR_NUM_CLASSES];
    uint64_t live_ext_bytes;
    uint64_t dead_ext_bytes;
} mds_roar_smeta_t;

_Static_assert(sizeof(mds_roar_smeta_t) <= 256u, "mds_roar_smeta_t must fit in smeta[256]");

int mds_roar_init(roar_store_t* st);
int mds_roar_validate_open(roar_store_t* st);
int mds_roar_compact(roar_store_t* st);
int mds_roar_add(roar_store_t* st, uint32_t x, int* out_added);
int mds_roar_remove(roar_store_t* st, uint32_t x, int* out_removed);
int mds_roar_has(roar_store_t* st, uint32_t x, int* out_has);
int mds_roar_add_range(roar_store_t* st, uint64_t lo, uint64_t hi);
int mds_roar_remove_range(roar_store_t* st, uint64_t lo, uint64_t hi);
int mds_roar_rank(roar_store_t* st, uint32_t x, uint64_t* out_rank);
int mds_roar_select(roar_store_t* st, uint64_t idx, uint32_t* out_val, int* out_found);
int mds_roar_range_card(roar_store_t* st, uint64_t lo, uint64_t hi, uint64_t* out_card);
int mds_roar_min(roar_store_t* st, uint32_t* out_val, int* out_found);
int mds_roar_max(roar_store_t* st, uint32_t* out_val, int* out_found);
int mds_roar_clear(roar_store_t* st);
int mds_roar_to_array(roar_store_t* st, uint32_t** out_arr, size_t* out_n);
int mds_roar_scan(roar_store_t* st, uint32_t lo, uint32_t hi, int has_after, uint32_t after, size_t limit,
    uint32_t* out_vals, size_t* out_n, int* out_has_more, uint32_t* out_next);

typedef enum {
    MDS_ROAR_OP_AND = 0,
    MDS_ROAR_OP_OR = 1,
    MDS_ROAR_OP_XOR = 2,
    MDS_ROAR_OP_ANDNOT = 3
} mds_roar_op_t;

int mds_roar_binop(roar_store_t* dst, roar_store_t* other, mds_roar_op_t op);
int mds_roar_binop_card(roar_store_t* a, roar_store_t* b, mds_roar_op_t op, uint64_t* out_card);
int mds_roar_intersects(roar_store_t* a, roar_store_t* b, int* out_yes);
int mds_roar_is_subset(roar_store_t* a, roar_store_t* b, int* out_yes);

#ifdef __cplusplus
}
#endif

#endif
