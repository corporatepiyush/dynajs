#ifndef DS_PATRICIA_H
#define DS_PATRICIA_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Longest key in bytes and in bits; put returns -2 past it and decode rejects it. */
#define DYN_PATRICIA_MAX_BYTES 0x1FFFFFFFu
#define DYN_PATRICIA_MAX_BITS (DYN_PATRICIA_MAX_BYTES * 8u)

typedef struct dyn_patricia dyn_patricia_t;

typedef int (*dyn_patricia_visit)(const uint8_t* key, uint32_t bits, void* val, void* ud);

dyn_patricia_t* dyn_patricia_new(const dyn_ds_ops* val);

/* dyn_patricia_new that also keeps a key count per node (+4 bytes a node, an update per level on put and remove), so
   that dyn_patricia_count_prefix is O(prefix). */
dyn_patricia_t* dyn_patricia_new_counted(const dyn_ds_ops* val);

void dyn_patricia_free(dyn_patricia_t* t);

size_t dyn_patricia_size(const dyn_patricia_t* t);

/* The first bits of key, MSB first (NULL when bits is 0): 1 added, 0 replaced, -1 no memory, -2 too long; negative
   changes nothing. val must not point into t except at that key's own cell (a put may move cells). */
int dyn_patricia_put(dyn_patricia_t* t, const uint8_t* key, uint32_t bits, const void* val);

/* Zero before use. Last put's path; a remove, a clear or another live trie resets it. Free it (or zero n) before
   that trie is freed: a new trie at the same address is not detected. */
typedef struct {
    void** path;
    uint32_t n, cap;
    uint8_t* key;
    uint32_t kbits, kcap;
    const dyn_patricia_t* owner;
    uint64_t gen;
} dyn_patricia_cursor;

/* dyn_patricia_put resuming from the previous key's path: near-constant descent for sorted input (a counted trie
   still updates every ancestor's count). */
int dyn_patricia_put_cursor(dyn_patricia_t* t, dyn_patricia_cursor* cur, const uint8_t* key, uint32_t bits, const void* val);

void dyn_patricia_cursor_free(dyn_patricia_cursor* cur);

void* dyn_patricia_get(const dyn_patricia_t* t, const uint8_t* key, uint32_t bits);

void* dyn_patricia_longest_prefix(const dyn_patricia_t* t, const uint8_t* key, uint32_t bits, uint32_t* matched_bits);

int dyn_patricia_remove(dyn_patricia_t* t, const uint8_t* key, uint32_t bits);

/* Visits keys under the prefix in bit order, shorter first, in constant stack without allocating; fn must not change
   the trie, and a non-zero return from it stops the walk and is returned. */
int dyn_patricia_walk(const dyn_patricia_t* t, const uint8_t* prefix, uint32_t bits, dyn_patricia_visit fn, void* ud);

/* Whether any key starts with the prefix: O(prefix). */
int dyn_patricia_has_prefix(const dyn_patricia_t* t, const uint8_t* prefix, uint32_t bits);

/* Keys that start with the prefix: O(prefix) from a counted trie, else a walk of the matches. */
size_t dyn_patricia_count_prefix(const dyn_patricia_t* t, const uint8_t* prefix, uint32_t bits);

void dyn_patricia_clear(dyn_patricia_t* t);

/* Heap bytes asked for: struct, node and value chunks and keys over 16 bytes (not what the values point to). */
uint64_t dyn_patricia_mem(const dyn_patricia_t* t);

/* Independent copy, values through ops.copy; NULL when out of memory or ops has release without copy. */
dyn_patricia_t* dyn_patricia_clone(const dyn_patricia_t* t);

/* Same keys and values (ops.eq, else ops.cmp, else the value bytes; a's ops decide). */
int dyn_patricia_equal(const dyn_patricia_t* a, const dyn_patricia_t* b);

/* LE record: u32 count, then per key in walk order u32 bits, the key bytes and, if values, ops.size bytes verbatim.
   0, -1 sink failed, -4 values asked of ops with copy or release. */
int dyn_patricia_encode(const dyn_patricia_t* t, const dyn_ds_sink* s, int values);

/* Into an empty t, which stays empty on failure: 0, -1 out of memory, -3 corrupt (unordered, repeated, padding bits,
   short, over budget), -4 shape. Without values each key gets a zeroed cell (through ops.copy). */
int dyn_patricia_decode(dyn_patricia_t* t, const dyn_ds_source* s, int values);

/* Walks every structural invariant: 0 sound, -1 out of memory, -3 broken. */
int dyn_patricia_check(const dyn_patricia_t* t);

/* Byte-key forms (bits = 8n) with the same returns; n over DYN_PATRICIA_MAX_BYTES is -2 for put and absent elsewhere. */
static inline int dyn_patricia_put_bytes(dyn_patricia_t* t, const uint8_t* key, size_t n, const void* val)
{
    return n > DYN_PATRICIA_MAX_BYTES ? -2 : dyn_patricia_put(t, key, (uint32_t)n * 8u, val);
}

static inline void* dyn_patricia_get_bytes(const dyn_patricia_t* t, const uint8_t* key, size_t n)
{
    return n > DYN_PATRICIA_MAX_BYTES ? NULL : dyn_patricia_get(t, key, (uint32_t)n * 8u);
}

static inline int dyn_patricia_remove_bytes(dyn_patricia_t* t, const uint8_t* key, size_t n)
{
    return n > DYN_PATRICIA_MAX_BYTES ? 0 : dyn_patricia_remove(t, key, (uint32_t)n * 8u);
}

/* For tries whose keys are all whole bytes: *matched is the length of the longest stored key that prefixes key. */
static inline void* dyn_patricia_longest_prefix_bytes(const dyn_patricia_t* t, const uint8_t* key, size_t n, size_t* matched)
{
    uint32_t bits = 0;
    void* v = dyn_patricia_longest_prefix(t, key, n > DYN_PATRICIA_MAX_BYTES ? DYN_PATRICIA_MAX_BITS : (uint32_t)n * 8u, &bits);
    if (v && matched)
        *matched = bits / 8u;
    return v;
}

static inline int dyn_patricia_has_prefix_bytes(const dyn_patricia_t* t, const uint8_t* prefix, size_t n)
{
    return n > DYN_PATRICIA_MAX_BYTES ? 0 : dyn_patricia_has_prefix(t, prefix, (uint32_t)n * 8u);
}

static inline size_t dyn_patricia_count_prefix_bytes(const dyn_patricia_t* t, const uint8_t* prefix, size_t n)
{
    return n > DYN_PATRICIA_MAX_BYTES ? 0 : dyn_patricia_count_prefix(t, prefix, (uint32_t)n * 8u);
}

static inline int dyn_patricia_walk_bytes(const dyn_patricia_t* t, const uint8_t* prefix, size_t n, dyn_patricia_visit fn, void* ud)
{
    return n > DYN_PATRICIA_MAX_BYTES ? 0 : dyn_patricia_walk(t, prefix, (uint32_t)n * 8u, fn, ud);
}

#ifdef __cplusplus
}
#endif

#endif
