#ifndef DS_LRU_H
#define DS_LRU_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-cell.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_LRU_MAX_BUCKETS (1u << 24)

typedef struct dyn_lru_node {
    struct dyn_lru_node *prev, *next;
    struct dyn_lru_node* hnext;
    dyn_cell_t value;
    uint64_t hash;
    uint64_t expires;
    uint64_t ttl;
    uint64_t size;
    size_t klen;
    uint8_t kind;
    char key[];
} dyn_lru_node_t;

typedef struct {
    dyn_lru_node_t** buckets;
    dyn_lru_node_t *head, *tail;
    uint64_t default_ttl;
    uint64_t hits, misses, evictions, expired;
    uint64_t total, max_size;
    size_t node_bytes;
    uint32_t n_buckets;
    uint32_t count;
    uint32_t cap;
    uint8_t allow_stale;
    uint8_t update_age;
    dyn_cell_free_fn release;
    void* ud;
} dyn_lru_t;

/* Empty LRU of at most cap entries; release drops values. 0 or -1 OOM. */
int dyn_lru_init(dyn_lru_t* L, uint32_t cap, dyn_cell_free_fn release, void* ud);

/* Detaches everything first, then releases every value and node: release sees an empty, valid LRU. */
void dyn_lru_free(dyn_lru_t* L);

/* 1 when the node has a ttl and now (ms) has reached its expiry. */
int dyn_lru_expired(const dyn_lru_node_t* n, uint64_t now);

/* The string-keyed node or NULL; no recency or ttl effect. */
dyn_lru_node_t* dyn_lru_find(const dyn_lru_t* L, const char* key, size_t klen);

/* Moves n to the MRU end. */
void dyn_lru_touch(dyn_lru_t* L, dyn_lru_node_t* n);

/* Unlinks n from list and hash; the caller owns n afterwards. */
void dyn_lru_detach(dyn_lru_t* L, dyn_lru_node_t* n);

/* Releases n's value and frees n (n must be detached). */
void dyn_lru_node_free(dyn_lru_t* L, dyn_lru_node_t* n);

/* Frees detached n and returns its value, now owned by the caller. */
dyn_cell_t dyn_lru_node_take(dyn_lru_node_t* n);

#define DYN_LRU_KSTR 0u
#define DYN_LRU_KNUM 1u
#define DYN_LRU_KBIG 2u

/* Absolute expiry for ttl ms at now ms (0 = never). */
uint64_t dyn_lru_expiry_at(uint64_t ttl, uint64_t now);

/* The node for (kind, key) or NULL; no recency or ttl effect. */
dyn_lru_node_t* dyn_lru_find_k(const dyn_lru_t* L, unsigned kind, const char* key, size_t klen);

/* Inserts or replaces (kind, key) at MRU, then evicts LRU-first over cap or max_size into *evicted (a chain): 0
   or -1 OOM. */
int dyn_lru_set_k(dyn_lru_t* L, unsigned kind, const char* key, size_t klen, const dyn_cell_t* v, uint64_t ttl, uint64_t size, uint64_t now, dyn_lru_node_t** evicted);

/* Shrinks the bucket array toward count; OOM keeps it. */
void dyn_lru_shrink(dyn_lru_t* L);

/* Exact heap bytes owned (buckets and nodes). */
size_t dyn_lru_bytes(const dyn_lru_t* L);

/* Current time in ms; core calls it lazily, only when an entry has a ttl. */
typedef uint64_t (*dyn_lru_clock_fn)(void* ud);

typedef struct {
    unsigned kind;
    const char* p;
    size_t n;
} dyn_lru_key;

#define DYN_LRU_GET 0
#define DYN_LRU_PEEK 1
#define DYN_LRU_HAS 2
#define DYN_LRU_REJECTED 1

/* Unlinks and returns the first node of a victim chain, NULL at the end. */
dyn_lru_node_t* dyn_lru_chain_pop(dyn_lru_node_t** chain);

/* Takes ownership of one victim node (free with dyn_lru_node_free or dyn_lru_node_take). */
typedef void (*dyn_lru_node_fn)(void* ud, dyn_lru_node_t* n);

/* Hands every node of a victim chain to fn in order. */
void dyn_lru_chain_drain(dyn_lru_node_t* chain, dyn_lru_node_fn fn, void* ud);

/* GET (counts, promotes, update_age), PEEK or HAS: 1 with *val, 0 miss. An expired GET detaches into *dropped
   (stale value returned once when allow_stale). */
int dyn_lru_lookup(dyn_lru_t* L, const dyn_lru_key* k, int mode, dyn_lru_clock_fn clock, void* cud,
    const dyn_cell_t** val, dyn_lru_node_t** dropped);

/* dyn_lru_lookup GET over n keys (vals[i] NULL on a miss); dropped nodes chained into *dropped. Returns hits. */
uint32_t dyn_lru_get_many(dyn_lru_t* L, const dyn_lru_key* keys, uint32_t n, dyn_lru_clock_fn clock, void* cud,
    const dyn_cell_t** vals, dyn_lru_node_t** dropped);

/* out[i] = 1 when keys[i] is present and fresh; no recency effect. */
void dyn_lru_has_many(dyn_lru_t* L, const dyn_lru_key* keys, uint32_t n, dyn_lru_clock_fn clock, void* cud, uint8_t* out);

/* 1 when the key was present and released, else 0. */
int dyn_lru_remove(dyn_lru_t* L, const dyn_lru_key* k);

/* Cancels each key's flight in F (may be NULL) and removes it from L; returns how many were present. */
uint32_t dyn_lru_delete_many(dyn_lru_t* L, dyn_lru_t* F, const dyn_lru_key* keys, uint32_t n);

/* Sets k (ttl<0: default) after cancelling its flight: 0, DYN_LRU_REJECTED (size > max_size; old entry removed,
   v still the caller's), -1 OOM. */
int dyn_lru_put(dyn_lru_t* L, dyn_lru_t* F, const dyn_lru_key* k, const dyn_cell_t* v, int64_t ttl, uint64_t size,
    dyn_lru_clock_fn clock, void* cud, dyn_lru_node_t** evicted);

/* dyn_lru_put over n keys; consumes every value (rejected or after an OOM: released). Victims chained into
   *evicted. 0 or -1. */
int dyn_lru_put_many(dyn_lru_t* L, dyn_lru_t* F, const dyn_lru_key* keys, const dyn_cell_t* vals, const uint64_t* sizes,
    uint32_t n, dyn_lru_clock_fn clock, void* cud, dyn_lru_node_t** evicted);

/* 0 absent, 1 no ttl, 2 with *ms left (0 when expired). */
int dyn_lru_remaining(const dyn_lru_t* L, const dyn_lru_key* k, dyn_lru_clock_fn clock, void* cud, uint64_t* ms);

/* Detaches every entry expired at now into *chain (counted in expired); returns how many. */
uint32_t dyn_lru_purge(dyn_lru_t* L, uint64_t now, dyn_lru_node_t** chain);

/* Releases every entry; capacity, ttl, flags and stats are kept. 0 or -1 OOM (unchanged). */
int dyn_lru_reset(dyn_lru_t* L);

/* Nodes MRU first (reverse: LRU first) skipping those expired at now (0: none skipped); out holds count. Returns
   how many. */
uint32_t dyn_lru_collect(const dyn_lru_t* L, uint64_t now, int reverse, const dyn_lru_node_t** out);

/* Calls fn on every value MRU first. */
void dyn_lru_each(const dyn_lru_t* L, dyn_cell_visit_fn fn, void* ud);

/* Bitmask of key kinds present (bit DYN_LRU_KSTR/KNUM/KBIG). */
unsigned dyn_lru_key_kinds(const dyn_lru_t* L);

/* dst (initialised, empty) gets config, flags and dup copies in the same order: 0 or -1 OOM. */
int dyn_lru_clone(dyn_lru_t* dst, const dyn_lru_t* src, dyn_cell_dup_fn dup, void* ud);

/* 1 when both hold the same keys in the same order with eq values, 0 if not, or eq's negative result. */
int dyn_lru_equal(const dyn_lru_t* a, const dyn_lru_t* b, dyn_cell_eq_fn eq, void* ud);

/* The token of k's in-flight load in F, or NULL. */
const dyn_cell_t* dyn_lru_flight_find(const dyn_lru_t* F, const dyn_lru_key* k);

/* Records token for k in F (replacing an older one): 0 or -1 OOM. */
int dyn_lru_flight_begin(dyn_lru_t* F, const dyn_lru_key* k, const dyn_cell_t* token);

/* 1 and removed when F still holds this exact token for k, else 0. */
int dyn_lru_flight_end(dyn_lru_t* F, const dyn_lru_key* k, const dyn_cell_t* token);

/* Drops k's flight from F (F may be NULL). */
void dyn_lru_flight_cancel(dyn_lru_t* F, const dyn_lru_key* k);

/* Drops every flight in F. */
void dyn_lru_flight_clear(dyn_lru_t* F);

#ifdef __cplusplus
}
#endif

#endif
