#ifndef DS_INDEXED_HEAP_H
#define DS_INDEXED_HEAP_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double p;
    uint32_t id;
} dyn_iheap_ent;

typedef struct {
    dyn_iheap_ent* h;
    uint32_t n, cap;
    int max;
    dyn_ds_imap pos;
} dyn_iheap_t;

/* Inserts id or moves it to priority p: 0 or -1 OOM/limit. */
int dyn_iheap_push(dyn_iheap_t* q, uint32_t id, double p);

/* Removes the entry at array index i (< n). */
void dyn_iheap_remove_at(dyn_iheap_t* q, uint32_t i);

/* Empty indexed heap of uint32 ids; max selects a max-heap. */
void dyn_iheap_init(dyn_iheap_t* q, int max);

/* Frees the array and the id map. */
void dyn_iheap_free(dyn_iheap_t* q);

#define DYN_IHEAP_UPDATE 0
#define DYN_IHEAP_DECREASE 1

/* Capacity for need entries: 0 or -1 OOM. */
int dyn_iheap_reserve(dyn_iheap_t* q, uint32_t need);

/* Bulk insert or update of n (id, p) pairs: 0 or -1 OOM/limit. */
int dyn_iheap_build(dyn_iheap_t* q, const uint32_t* ids, const double* ps, uint32_t n);

/* DYN_IHEAP_UPDATE changes a present id; DYN_IHEAP_DECREASE inserts or only improves: 1 changed, 0 not, -1 OOM. */
int dyn_iheap_update(dyn_iheap_t* q, uint32_t id, double p, int mode);

/* Removes every entry; capacity is kept. */
void dyn_iheap_clear(dyn_iheap_t* q);

/* Shrinks the array and map toward n; OOM keeps them. */
void dyn_iheap_shrink(dyn_iheap_t* q);

/* Exact heap bytes owned (array and id map). */
size_t dyn_iheap_bytes(const dyn_iheap_t* q);

/* The k best (id, p) in order without popping; scratch holds k+1 entries. Returns the count. */
uint32_t dyn_iheap_top_n(const dyn_iheap_t* q, uint32_t k, uint32_t* ids, double* ps, uint32_t* scratch);

/* 1 with *p for a present id, else 0. */
int dyn_iheap_priority(const dyn_iheap_t* q, uint32_t id, double* p);

/* 1 when id was present and removed, else 0. */
int dyn_iheap_delete(dyn_iheap_t* q, uint32_t id);

/* 1 with the best (id, p), 0 when empty. */
int dyn_iheap_peek(const dyn_iheap_t* q, uint32_t* id, double* p);

/* 1 with the best (id, p) removed, 0 when empty. */
int dyn_iheap_pop(dyn_iheap_t* q, uint32_t* id, double* p);

/* Pops up to want entries in order into ids/ps (ps may be NULL); returns the count. */
uint32_t dyn_iheap_pop_many(dyn_iheap_t* q, uint32_t want, uint32_t* ids, double* ps);

/* Pops ids while the best priority is within lim (<= min-heap, >= max-heap), at most max, into a core buffer
   (*out, free with dyn_ds_free). */
int64_t dyn_iheap_pop_until(dyn_iheap_t* q, double lim, uint32_t max, uint32_t** out);

/* Pops up to min(ids->n, ps->n) entries into typed views (ps may be NULL); returns the count. */
size_t dyn_iheap_drain_typed(dyn_iheap_t* q, const dyn_tview_t* ids, const dyn_tview_t* ps);

/* dyn_iheap_update over n pairs: changed count or -1 OOM (earlier pairs stay applied). */
int64_t dyn_iheap_update_many(dyn_iheap_t* q, const uint32_t* ids, const double* ps, uint32_t n, int mode);

/* out[i] = 1 when ids[i] is present. */
void dyn_iheap_has_many(const dyn_iheap_t* q, const uint32_t* ids, uint32_t n, uint8_t* out);

/* out[i] = priority of ids[i], NaN when absent. */
void dyn_iheap_priority_many(const dyn_iheap_t* q, const uint32_t* ids, uint32_t n, double* out);

/* Removes each present id; returns how many were removed. */
uint32_t dyn_iheap_delete_many(dyn_iheap_t* q, const uint32_t* ids, uint32_t n);

/* Copies (id, p) in array order (either may be NULL); returns n. */
uint32_t dyn_iheap_copy(const dyn_iheap_t* q, uint32_t* ids, double* ps);

/* dst (empty) gets src's entries in the same array order: 0 or -1 OOM. */
int dyn_iheap_clone(dyn_iheap_t* dst, const dyn_iheap_t* src);

/* 1 when both hold the same (id, p) set and kind, else 0. */
int dyn_iheap_equal(const dyn_iheap_t* a, const dyn_iheap_t* b);

/* Inserts n pairs one by one: 0, -1 OOM/limit, -2 on NaN or an id already present (pairs before stay). */
int dyn_iheap_load(dyn_iheap_t* q, const uint32_t* ids, const double* ps, uint32_t n);

#ifdef __cplusplus
}
#endif

#endif
