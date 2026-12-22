#ifndef MDS_LINEAR_H
#define MDS_LINEAR_H

#include "lin-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Family 6 Linear & Heap structures: Deque, RingBuffer, Unrolled List, 4-ary Heap, MinMaxHeap, IndexedHeap
#define MDS_DEQ_MAGIC 0x4D444452u
#define MDS_RING_MAGIC 0x4D445243u
#define MDS_LIST_MAGIC 0x4D444C54u
#define MDS_HEAP_MAGIC 0x4D444851u
#define MDS_MMH_MAGIC 0x4D444D49u
#define MDS_IXH_MAGIC 0x4D444949u
#define MDS_LIN_DPART_HDR_OFF 64u

// Deque & RingBuffer share a partitioned circular lin_dval_t array layout with 64B dpart_hdr
typedef struct {
    uint32_t magic;
    uint32_t fixed_cap;
    uint64_t head;
    uint64_t len;
    uint64_t cap;
    uint32_t epp;
    uint32_t num_parts;
    uint32_t active_blob_part;
    uint32_t reserved;
    uint64_t epp_inv;
} mds_circ_smeta_t;

_Static_assert(sizeof(mds_circ_smeta_t) <= 256u, "mds_circ_smeta_t must fit in smeta[256]");

int mds_deq_init(lin_store_t* st, uint64_t init_cap, int fixed_ring);
int mds_deq_validate_open(lin_store_t* st, int fixed_ring);
int mds_deq_compact(lin_store_t* st);
uint32_t* mds_circ_blob_part_ptr(lin_store_t* st);
int mds_deq_push_back(lin_store_t* st, lin_dval_t val);
int mds_deq_push_front(lin_store_t* st, lin_dval_t val);
int mds_deq_pop_front(lin_store_t* st, lin_dval_t* out_val, int* out_ok);
int mds_deq_pop_back(lin_store_t* st, lin_dval_t* out_val, int* out_ok);
int mds_deq_get(lin_store_t* st, uint64_t idx, lin_dval_t* out_val, int* out_ok);
int mds_deq_rotate(lin_store_t* st, int64_t k);
int mds_deq_clear(lin_store_t* st);
int mds_ring_push(lin_store_t* st, lin_dval_t val);

// Unrolled 62-slot doubly-linked List over partitioned 1024-byte blocks
#define MDS_LIST_BLK_CAP 62u

typedef struct {
    uint32_t magic;
    uint32_t head;
    uint32_t tail;
    uint32_t free_head;
    uint64_t len;
    uint32_t blk_used;
    uint32_t blk_parts;
    uint32_t blk_epp;
    uint32_t active_blob_part;
    uint64_t blk_epp_inv;
} mds_list_smeta_t;

_Static_assert(sizeof(mds_list_smeta_t) <= 256u, "mds_list_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t prev;
    uint32_t next;
    uint16_t head_off;
    uint16_t count;
    uint32_t flags;
    uint64_t pad0;
    uint64_t pad1;
    lin_dval_t vals[MDS_LIST_BLK_CAP];
} mds_list_blk_t;

_Static_assert(sizeof(mds_list_blk_t) == 1024u, "mds_list_blk_t must be 1024 bytes");

int mds_list_init(lin_store_t* st);
int mds_list_validate_open(lin_store_t* st);
int mds_list_compact(lin_store_t* st);
uint32_t* mds_list_blob_part_ptr(lin_store_t* st);
int mds_list_push_front(lin_store_t* st, lin_dval_t val);
int mds_list_push_back(lin_store_t* st, lin_dval_t val);
int mds_list_pop_front(lin_store_t* st, lin_dval_t* out_val, int* out_ok);
int mds_list_pop_back(lin_store_t* st, lin_dval_t* out_val, int* out_ok);
int mds_list_front(lin_store_t* st, lin_dval_t* out_val, int* out_ok);
int mds_list_back(lin_store_t* st, lin_dval_t* out_val, int* out_ok);
int mds_list_reverse(lin_store_t* st);
int mds_list_clear(lin_store_t* st);
int mds_list_to_array(lin_store_t* st, int reverse, lin_dval_t** out_vals, size_t* out_n);

// Partitioned 4-ary Heap & MinMaxHeap metadata
typedef struct {
    uint32_t magic;
    uint32_t epp;
    uint64_t len;
    uint64_t cap;
    uint32_t num_parts;
    uint32_t active_blob_part;
    uint32_t flags;
    uint32_t reserved;
    uint64_t epp_inv;
} mds_heap_smeta_t;

_Static_assert(sizeof(mds_heap_smeta_t) <= 256u, "mds_heap_smeta_t must fit in smeta[256]");

int mds_heap_init(lin_store_t* st, uint64_t init_cap);
int mds_heap_validate_open(lin_store_t* st);
int mds_heap_compact(lin_store_t* st);
uint32_t* mds_heap_blob_part_ptr(lin_store_t* st);
int mds_heap_push(lin_store_t* st, lin_dval_t val);
int mds_heap_push_many(lin_store_t* st, const lin_dval_t* vals, size_t n);
int mds_heap_pop(lin_store_t* st, lin_dval_t* out_val, int* out_ok);
int mds_heap_peek(lin_store_t* st, lin_dval_t* out_val, int* out_ok);
int mds_heap_push_pop(lin_store_t* st, lin_dval_t val, lin_dval_t* out_val);
int mds_heap_replace(lin_store_t* st, lin_dval_t val, lin_dval_t* out_val, int* out_had);
int mds_heap_top_n(lin_store_t* st, size_t k, int reverse, lin_dval_t** out_vals, size_t* out_n);
int mds_heap_clear(lin_store_t* st);
int mds_heap_raw_get(lin_store_t* st, uint64_t idx, lin_dval_t* out_val);
int mds_heap_raw_set(lin_store_t* st, uint64_t idx, lin_dval_t val);
int mds_heap_raw_push(lin_store_t* st, lin_dval_t val);
int mds_heap_raw_pop(lin_store_t* st, lin_dval_t* out_val);

// Partitioned Atkinson-Sack-Santoro-Strothotte MinMaxHeap
typedef struct {
    double prio;
    uint64_t pad;
    lin_dval_t val;
} mds_mmh_entry_t;

_Static_assert(sizeof(mds_mmh_entry_t) == 32u, "mds_mmh_entry_t must be 32 bytes");

int mds_mmh_init(lin_store_t* st, uint64_t init_cap);
int mds_mmh_validate_open(lin_store_t* st);
int mds_mmh_compact(lin_store_t* st);
uint32_t* mds_mmh_blob_part_ptr(lin_store_t* st);
int mds_mmh_push(lin_store_t* st, double prio, lin_dval_t val);
int mds_mmh_push_many(lin_store_t* st, const double* prios, const lin_dval_t* vals, size_t n);
int mds_mmh_pop_min(lin_store_t* st, double* out_prio, lin_dval_t* out_val, int* out_ok);
int mds_mmh_pop_max(lin_store_t* st, double* out_prio, lin_dval_t* out_val, int* out_ok);
int mds_mmh_peek_min(lin_store_t* st, double* out_prio, lin_dval_t* out_val, int* out_ok);
int mds_mmh_peek_max(lin_store_t* st, double* out_prio, lin_dval_t* out_val, int* out_ok);
int mds_mmh_sorted(lin_store_t* st, int reverse, mds_mmh_entry_t** out_items, size_t* out_n);
int mds_mmh_raw_entries(lin_store_t* st, mds_mmh_entry_t** out_items, size_t* out_n);
int mds_mmh_clear(lin_store_t* st);

// Partitioned IndexedHeap (uint32 id -> double priority with zero-is-empty hash map)
typedef struct {
    uint32_t magic;
    uint32_t is_max;
    uint32_t size;
    uint32_t heap_cap;
    uint32_t heap_parts;
    uint32_t heap_epp;
    uint32_t hash_cap;
    uint32_t hash_parts;
    uint32_t hash_epp;
    uint32_t hash_used;
    uint32_t hash_tombs;
    uint32_t reserved;
    uint64_t heap_inv;
    uint64_t hash_inv;
} mds_ixh_smeta_t;

_Static_assert(sizeof(mds_ixh_smeta_t) <= 256u, "mds_ixh_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t id;
    uint32_t pad;
    double prio;
} mds_ixh_entry_t;

_Static_assert(sizeof(mds_ixh_entry_t) == 16u, "mds_ixh_entry_t must be 16 bytes");

typedef struct {
    uint32_t id;
    uint32_t pos;
} mds_ixh_hslot_t;

_Static_assert(sizeof(mds_ixh_hslot_t) == 8u, "mds_ixh_hslot_t must be 8 bytes");

int mds_ixh_init(lin_store_t* st, int is_max, uint32_t init_cap);
int mds_ixh_validate_open(lin_store_t* st);
int mds_ixh_compact(lin_store_t* st);
int mds_ixh_push(lin_store_t* st, uint32_t id, double prio);
int mds_ixh_push_many(lin_store_t* st, const uint32_t* ids, const double* prios, size_t n);
int mds_ixh_update_many(lin_store_t* st, const uint32_t* ids, const double* prios, size_t n, uint32_t* out_changed);
int mds_ixh_decrease_many(lin_store_t* st, const uint32_t* ids, const double* prios, size_t n, uint32_t* out_changed);
int mds_ixh_priority(lin_store_t* st, uint32_t id, double* out_prio, int* out_found);
int mds_ixh_priority_many(lin_store_t* st, const uint32_t* ids, size_t n, double* out_prios);
int mds_ixh_has_many(lin_store_t* st, const uint32_t* ids, size_t n, uint8_t* out_has);
int mds_ixh_del(lin_store_t* st, uint32_t id, int* out_existed);
int mds_ixh_del_many(lin_store_t* st, const uint32_t* ids, size_t n, uint32_t* out_removed);
int mds_ixh_pop(lin_store_t* st, uint32_t* out_id, double* out_prio, int* out_ok);
int mds_ixh_peek(lin_store_t* st, uint32_t* out_id, double* out_prio, int* out_ok);
int mds_ixh_pop_many(lin_store_t* st, size_t n, uint32_t** out_ids, double** out_prios, size_t* out_cnt);
int mds_ixh_pop_until(lin_store_t* st, double limit, size_t max_n, uint32_t** out_ids, size_t* out_cnt);
int mds_ixh_top_n(lin_store_t* st, size_t k, uint32_t** out_ids, size_t* out_cnt);
int mds_ixh_entries(lin_store_t* st, mds_ixh_entry_t** out_items, size_t* out_n);
int mds_ixh_clear(lin_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
