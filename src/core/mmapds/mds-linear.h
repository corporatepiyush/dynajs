#ifndef MDS_LINEAR_H
#define MDS_LINEAR_H

#include "mds-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Family 6 Linear & Heap structures: Deque, RingBuffer, List, Heap, MinMaxHeap, IndexedHeap
#define MDS_DEQ_MAGIC 0x4D444451u
#define MDS_RING_MAGIC 0x4D445242u
#define MDS_LIST_MAGIC 0x4D444C53u
#define MDS_HEAP_MAGIC 0x4D444850u
#define MDS_MMH_MAGIC 0x4D444D48u
#define MDS_IXH_MAGIC 0x4D444948u

// Deque & RingBuffer share a partitioned circular dval_t array layout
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
} mds_circ_smeta_t;

_Static_assert(sizeof(mds_circ_smeta_t) <= 256, "mds_circ_smeta_t must fit in smeta[256]");

int mds_deq_init(mds_store_t* st, uint64_t init_cap, int fixed_ring);
uint32_t* mds_circ_blob_part_ptr(mds_store_t* st);
int mds_deq_push_back(mds_store_t* st, dval_t val);
int mds_deq_push_front(mds_store_t* st, dval_t val);
int mds_deq_pop_front(mds_store_t* st, dval_t* out_val, int* out_ok);
int mds_deq_pop_back(mds_store_t* st, dval_t* out_val, int* out_ok);
int mds_deq_get(mds_store_t* st, uint64_t idx, dval_t* out_val, int* out_ok);
int mds_deq_rotate(mds_store_t* st, int64_t k);
int mds_deq_clear(mds_store_t* st);
int mds_ring_push(mds_store_t* st, dval_t val);

// Doubly-linked List over partitioned 32-byte nodes
typedef struct {
    uint32_t magic;
    uint32_t head;
    uint32_t tail;
    uint32_t free_head;
    uint64_t len;
    uint32_t node_used;
    uint32_t node_parts;
    uint32_t node_epp;
    uint32_t active_blob_part;
} mds_list_smeta_t;

_Static_assert(sizeof(mds_list_smeta_t) <= 256, "mds_list_smeta_t must fit in smeta[256]");

typedef struct {
    dval_t val;
    uint32_t prev;
    uint32_t next;
    uint32_t state;
    uint32_t pad;
} mds_list_node_t;

_Static_assert(sizeof(mds_list_node_t) == 32, "mds_list_node_t must be 32 bytes");

int mds_list_init(mds_store_t* st);
uint32_t* mds_list_blob_part_ptr(mds_store_t* st);
int mds_list_push_front(mds_store_t* st, dval_t val);
int mds_list_push_back(mds_store_t* st, dval_t val);
int mds_list_pop_front(mds_store_t* st, dval_t* out_val, int* out_ok);
int mds_list_pop_back(mds_store_t* st, dval_t* out_val, int* out_ok);
int mds_list_front(mds_store_t* st, dval_t* out_val, int* out_ok);
int mds_list_back(mds_store_t* st, dval_t* out_val, int* out_ok);
int mds_list_reverse(mds_store_t* st);
int mds_list_clear(mds_store_t* st);
int mds_list_to_array(mds_store_t* st, int reverse, dval_t** out_vals, size_t* out_n);

// Partitioned binary Heap over dval_t (natural numeric/dval_cmp order)
typedef struct {
    uint32_t magic;
    uint32_t epp;
    uint64_t len;
    uint64_t cap;
    uint32_t num_parts;
    uint32_t active_blob_part;
    uint32_t flags;
    uint32_t reserved;
} mds_heap_smeta_t;

_Static_assert(sizeof(mds_heap_smeta_t) <= 256, "mds_heap_smeta_t must fit in smeta[256]");

int mds_heap_init(mds_store_t* st, uint64_t init_cap);
uint32_t* mds_heap_blob_part_ptr(mds_store_t* st);
int mds_heap_push(mds_store_t* st, dval_t val);
int mds_heap_push_many(mds_store_t* st, const dval_t* vals, size_t n);
int mds_heap_pop(mds_store_t* st, dval_t* out_val, int* out_ok);
int mds_heap_peek(mds_store_t* st, dval_t* out_val, int* out_ok);
int mds_heap_push_pop(mds_store_t* st, dval_t val, dval_t* out_val);
int mds_heap_replace(mds_store_t* st, dval_t val, dval_t* out_val, int* out_had);
int mds_heap_top_n(mds_store_t* st, size_t k, int reverse, dval_t** out_vals, size_t* out_n);
int mds_heap_clear(mds_store_t* st);
int mds_heap_raw_get(mds_store_t* st, uint64_t idx, dval_t* out_val);
int mds_heap_raw_set(mds_store_t* st, uint64_t idx, dval_t val);
int mds_heap_raw_push(mds_store_t* st, dval_t val);
int mds_heap_raw_pop(mds_store_t* st, dval_t* out_val);

// Partitioned Atkinson-Sack-Santoro-Strothotte MinMaxHeap
typedef struct {
    double prio;
    uint64_t pad;
    dval_t val;
} mds_mmh_entry_t;

_Static_assert(sizeof(mds_mmh_entry_t) == 32, "mds_mmh_entry_t must be 32 bytes");

int mds_mmh_init(mds_store_t* st, uint64_t init_cap);
uint32_t* mds_mmh_blob_part_ptr(mds_store_t* st);
int mds_mmh_push(mds_store_t* st, double prio, dval_t val);
int mds_mmh_push_many(mds_store_t* st, const double* prios, const dval_t* vals, size_t n);
int mds_mmh_pop_min(mds_store_t* st, double* out_prio, dval_t* out_val, int* out_ok);
int mds_mmh_pop_max(mds_store_t* st, double* out_prio, dval_t* out_val, int* out_ok);
int mds_mmh_peek_min(mds_store_t* st, double* out_prio, dval_t* out_val, int* out_ok);
int mds_mmh_peek_max(mds_store_t* st, double* out_prio, dval_t* out_val, int* out_ok);
int mds_mmh_sorted(mds_store_t* st, int reverse, mds_mmh_entry_t** out_items, size_t* out_n);
int mds_mmh_raw_entries(mds_store_t* st, mds_mmh_entry_t** out_items, size_t* out_n);
int mds_mmh_clear(mds_store_t* st);

// Partitioned IndexedHeap (uint32 id -> double priority with O(log N) decrease/update)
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
} mds_ixh_smeta_t;

_Static_assert(sizeof(mds_ixh_smeta_t) <= 256, "mds_ixh_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t id;
    uint32_t pad;
    double prio;
} mds_ixh_entry_t;

_Static_assert(sizeof(mds_ixh_entry_t) == 16, "mds_ixh_entry_t must be 16 bytes");

typedef struct {
    uint32_t id;
    uint32_t pos;
} mds_ixh_hslot_t;

_Static_assert(sizeof(mds_ixh_hslot_t) == 8, "mds_ixh_hslot_t must be 8 bytes");

int mds_ixh_init(mds_store_t* st, int is_max, uint32_t init_cap);
int mds_ixh_push(mds_store_t* st, uint32_t id, double prio);
int mds_ixh_push_many(mds_store_t* st, const uint32_t* ids, const double* prios, size_t n);
int mds_ixh_update_many(mds_store_t* st, const uint32_t* ids, const double* prios, size_t n, uint32_t* out_changed);
int mds_ixh_decrease_many(mds_store_t* st, const uint32_t* ids, const double* prios, size_t n, uint32_t* out_changed);
int mds_ixh_priority(mds_store_t* st, uint32_t id, double* out_prio, int* out_found);
int mds_ixh_priority_many(mds_store_t* st, const uint32_t* ids, size_t n, double* out_prios);
int mds_ixh_has_many(mds_store_t* st, const uint32_t* ids, size_t n, uint8_t* out_has);
int mds_ixh_del(mds_store_t* st, uint32_t id, int* out_existed);
int mds_ixh_del_many(mds_store_t* st, const uint32_t* ids, size_t n, uint32_t* out_removed);
int mds_ixh_pop(mds_store_t* st, uint32_t* out_id, double* out_prio, int* out_ok);
int mds_ixh_peek(mds_store_t* st, uint32_t* out_id, double* out_prio, int* out_ok);
int mds_ixh_pop_many(mds_store_t* st, size_t n, uint32_t** out_ids, double** out_prios, size_t* out_cnt);
int mds_ixh_pop_until(mds_store_t* st, double limit, size_t max_n, uint32_t** out_ids, size_t* out_cnt);
int mds_ixh_top_n(mds_store_t* st, size_t k, uint32_t** out_ids, size_t* out_cnt);
int mds_ixh_entries(mds_store_t* st, mds_ixh_entry_t** out_items, size_t* out_n);
int mds_ixh_clear(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
