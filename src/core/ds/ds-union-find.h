#ifndef DS_UNION_FIND_H
#define DS_UNION_FIND_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t* parent;
    uint8_t* rank;
    uint32_t n;
    uint32_t sets;
    uint32_t* size;
} dyn_uf_t;

typedef enum {
    DYN_UF_REC_IDENTITY,
    DYN_UF_REC_DELTA,
    DYN_UF_REC_RAW
} dyn_uf_rec_kind;

typedef struct {
    void* ud;
    int (*put_u8)(void* ud, uint8_t v);
    int (*put_uvarint)(void* ud, uint64_t v);
} dyn_uf_sink;

typedef struct {
    void* ud;
    int (*get_u8)(void* ud, uint8_t* out);
    int (*get_u32)(void* ud, uint32_t* out);
    int (*get_uvarint)(void* ud, uint64_t* out);
} dyn_uf_source;

int dyn_uf_init(dyn_uf_t* u, uint32_t n);

void dyn_uf_free(dyn_uf_t* u);

int dyn_uf_union(dyn_uf_t* u, uint32_t x, uint32_t y);

int dyn_uf_validate(const dyn_uf_t* u, uint32_t* nroots);

/* Every element back to its own set; drops the size cache. */
void dyn_uf_clear(dyn_uf_t* u);

/* dst is uninitialised; 0, or -1 out of memory. The size cache is not copied. */
int dyn_uf_clone(dyn_uf_t* dst, const dyn_uf_t* src);

/* 1 when both hold the same n and the same partition, whatever the representatives. */
int dyn_uf_equal(dyn_uf_t* a, dyn_uf_t* b);

/* union(xs[i], ys[i]) in order; returns the merges. Indices must be < n. */
uint32_t dyn_uf_union_many(dyn_uf_t* u, const uint32_t* xs, const uint32_t* ys, uint32_t k);

/* out[i] = 1 when xs[i] and ys[i] share a set. Indices must be < n. */
void dyn_uf_connected_many(dyn_uf_t* u, const uint32_t* xs, const uint32_t* ys, uint32_t k, uint8_t* out);

/* out[i] = find(xs[i]). Indices must be < n. */
void dyn_uf_find_many(dyn_uf_t* u, const uint32_t* xs, uint32_t k, uint32_t* out);

/* out[i] = find(first + i); first + count <= n. */
void dyn_uf_labels(dyn_uf_t* u, uint32_t first, uint32_t count, uint32_t* out);

/* Stores find(start + i) into t; returns the count, min(t->n, n - start). */
uint32_t dyn_uf_copy_into(dyn_uf_t* u, uint32_t start, const dyn_tview_t* t);

/* union(i, labels[i]) for every i < n; labels must be < n. */
void dyn_uf_union_labels(dyn_uf_t* u, const uint32_t* labels);

/* Members of x's set, or 0 when the size cache cannot be allocated. First call O(n), later O(alpha). */
uint32_t dyn_uf_set_size(dyn_uf_t* u, uint32_t x);

/* order[0..n) lists members grouped by set (sets by smallest member, ascending inside); group g is
   order[off[g]..off[g+1]), off has sets + 1 slots. 0, or -1 out of memory. */
int dyn_uf_components(dyn_uf_t* u, uint32_t* order, uint32_t* off);

/* Frees the size cache. */
void dyn_uf_shrink(dyn_uf_t* u);

/* Bytes of the arrays. */
size_t dyn_uf_bytes(const dyn_uf_t* u);

/* IDENTITY when untouched and n <= identity_max, else DELTA. */
dyn_uf_rec_kind dyn_uf_record_kind(const dyn_uf_t* u, uint32_t identity_max);

/* Writes the record body of kind (nothing for IDENTITY); 0, or -1 when the sink fails. */
int dyn_uf_encode(const dyn_uf_t* u, dyn_uf_rec_kind kind, const dyn_uf_sink* s);

/* Reads a body into a fresh u (dyn_uf_init) and validates the forest; 0, -1 malformed, -2 out of memory. */
int dyn_uf_decode(dyn_uf_t* u, dyn_uf_rec_kind kind, uint32_t sets, const dyn_uf_source* s);

static inline uint32_t dyn_uf_find(dyn_uf_t* u, uint32_t x)
{
    while (u->parent[x] != x) {
        u->parent[x] = u->parent[u->parent[x]];
        x = u->parent[x];
    }
    return x;
}

#ifdef __cplusplus
}
#endif

#endif
