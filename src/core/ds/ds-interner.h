#ifndef DS_INTERNER_H
#define DS_INTERNER_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_INTERNER_CHUNK (64u * 1024u)
#define DYN_INTERNER_MAX_IDS 0x7FFFFFFFu

#define DYN_INTERNER_NONE (-1)
#define DYN_INTERNER_LIMIT (-2)
#define DYN_INTERNER_NOMEM (-3)

typedef struct dyn_interner_chunk {
    struct dyn_interner_chunk* next;
    size_t used, cap;
    char data[];
} dyn_interner_chunk;

/* Append-only byte arena: chunks from 256 B doubling to 64 KiB (a bigger string gets its own chunk); stored bytes never move. */
typedef struct {
    dyn_interner_chunk* chunks;
    uint64_t bytes;
} dyn_arena_t;

/* Arena state before a put; dyn_arena_rollback returns to it, freeing chunks added since. */
typedef struct {
    dyn_interner_chunk* head;
    dyn_interner_chunk* next;
    size_t used;
    uint64_t bytes;
} dyn_arena_mark;

void dyn_arena_init(dyn_arena_t* a);

void dyn_arena_free(dyn_arena_t* a);

/* Copies n bytes plus a NUL terminator; the copy, or NULL on allocation failure (arena unchanged). */
const char* dyn_arena_put(dyn_arena_t* a, const char* p, size_t n);

dyn_arena_mark dyn_arena_mark_at(const dyn_arena_t* a);

/* Drops every put made after m was taken; m must come from this arena with no rollback past it since. */
void dyn_arena_rollback(dyn_arena_t* a, dyn_arena_mark m);

/* Bytes held by the arena's chunks, headers included. */
uint64_t dyn_arena_mem(const dyn_arena_t* a);

typedef struct {
    const char* p;
    uint32_t len;
} dyn_interner_str;

typedef struct {
    dyn_arena_t a;
    dyn_interner_str* s;
    uint32_t n, cap;
    dyn_ds_smap idx;
    uint32_t gen;
} dyn_interner_t;

/* Id of p[0..n), adding it when create is set: the id, DYN_INTERNER_NONE when absent and not created, DYN_INTERNER_LIMIT
   past 2^31 - 1 ids or 4 GiB per string, DYN_INTERNER_NOMEM on allocation failure; a failed call changes nothing. */
int64_t dyn_interner_intern(dyn_interner_t* t, const char* p, size_t n, int create);

/* The string of an id (NUL-terminated), or NULL when id >= n. */
const char* dyn_interner_get(const dyn_interner_t* t, uint32_t id, uint32_t* len);

/* Looks up n keys buf[off[i]..off[i+1]) into out[i]: the id, or -1 when absent. */
void dyn_interner_lookup_many(const dyn_interner_t* t, const uint8_t* buf, const uint32_t* off, size_t n, int32_t* out);

/* Removes every string and bumps gen; storage is released. */
void dyn_interner_clear(dyn_interner_t* t);

void dyn_interner_shrink(dyn_interner_t* t);

/* dst (zeroed) gets the same ids and strings; 0, or DYN_INTERNER_NOMEM with dst left empty. */
int dyn_interner_clone(dyn_interner_t* dst, const dyn_interner_t* src);

int dyn_interner_equal(const dyn_interner_t* a, const dyn_interner_t* b);

/* Heap bytes held: arena, id table and index. */
uint64_t dyn_interner_mem(const dyn_interner_t* t);

/* Record: u32 count, then per id u32 length and the bytes (little-endian); 0, or -1 when the sink fails. */
int dyn_interner_encode(const dyn_interner_t* t, const dyn_ds_sink* s);

/* Decodes into a zeroed t: 0, -1 out of memory, -3 corrupt (short, over budget, duplicate string); t is empty on failure. */
int dyn_interner_decode(dyn_interner_t* t, const dyn_ds_source* s);

void dyn_interner_free(dyn_interner_t* t);

#ifdef __cplusplus
}
#endif

#endif
