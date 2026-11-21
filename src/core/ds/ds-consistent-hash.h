#ifndef DS_CONSISTENT_HASH_H
#define DS_CONSISTENT_HASH_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_CHASH_MAX_REPLICAS 1000u
#define DYN_CHASH_MAX_WEIGHT 1000u
#define DYN_CHASH_MAX_POINTS (1u << 22)
#define DYN_CHASH_SEQ_MAX 0xFFFFFFFEu

/* Seed of the static jump hash (documented as XXH64(key, 0)): fixed so every process and language agrees. */
#define DYN_CHASH_JUMP_SEED 0u

typedef struct {
    char* name;
    uint32_t len;
    uint32_t weight;
    uint32_t seq;
} dyn_chash_node;

typedef struct {
    uint64_t h;
    uint32_t node;
} dyn_chash_pt;

typedef struct {
    dyn_chash_node* nodes;
    uint32_t nn, ncap;
    dyn_chash_pt* ring;
    uint32_t nr;
    uint32_t replicas;
    dyn_ds_smap idx;
    uint32_t* jt;
    uint32_t jbits;
    uint8_t jon, jdirty;
    uint64_t seed;
    uint32_t next_seq, gen;
} dyn_chash_t;

uint32_t dyn_chash_locate(const dyn_chash_t* c, uint64_t h);

uint32_t dyn_chash_find(dyn_chash_t* c, uint64_t h);

void dyn_chash_free(dyn_chash_t* c);

int dyn_chash_set_node(dyn_chash_t* c, const char* name, size_t n, uint32_t weight);

int dyn_chash_append_node(dyn_chash_t* c, const char* name, size_t n, uint32_t weight);

int dyn_chash_commit(dyn_chash_t* c);

int dyn_chash_remove_node(dyn_chash_t* c, const char* name, size_t n);

void dyn_chash_init(dyn_chash_t* c, uint32_t replicas);

/* Index of the first node (insertion order) whose seq is >= from, or with rev the last one <= from; -1 when none.
   Seqs only grow; at DYN_CHASH_SEQ_MAX they are renumbered and gen moves. */
int64_t dyn_chash_seq_find(const dyn_chash_t* c, uint32_t from, int rev);

/* Drops every node and point; gen moves. */
void dyn_chash_clear(dyn_chash_t* c);

/* dst (uninitialised) gets src's nodes, order, seed and ring; 0, or -1 out of memory with dst empty. */
int dyn_chash_clone(dyn_chash_t* dst, const dyn_chash_t* src);

/* Same replicas, seed and name -> weight set, so the same routing. */
int dyn_chash_equal(const dyn_chash_t* a, const dyn_chash_t* b);

uint64_t dyn_chash_mem(const dyn_chash_t* c);

/* out[i] = node index owning key buf[off[i]..off[i+1]) (XXH64 with the ring seed), UINT32_MAX on an empty ring. */
void dyn_chash_get_many(dyn_chash_t* c, const uint8_t* buf, const uint32_t* off, size_t n, uint32_t* out);

/* Record: u32 replicas (bit 31: a u64 seed follows), u32 count, then per node u32 length, name bytes, u32 weight. */
int dyn_chash_encode(const dyn_chash_t* c, const dyn_ds_sink* s);

/* Decodes into c: 0, -1 out of memory, -3 corrupt (limits, duplicate name, over budget); c is empty on failure. */
int dyn_chash_decode(dyn_chash_t* c, const dyn_ds_source* s);

#ifdef __cplusplus
}
#endif

#endif
