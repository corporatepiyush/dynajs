#ifndef DS_CELL_H
#define DS_CELL_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t w[2];
} dyn_cell_t;

/* Releases one stored cell; must not mutate the structure that calls it. */
typedef void (*dyn_cell_free_fn)(void* ud, const dyn_cell_t* cell);

/* Copies a cell taking a new reference (clone/copy); must not fail. */
typedef void (*dyn_cell_dup_fn)(void* ud, const dyn_cell_t* in,
    dyn_cell_t* out);

/* Visits one stored cell (each); must not mutate the structure. */
typedef void (*dyn_cell_visit_fn)(void* ud, const dyn_cell_t* cell);

/* Compares two cells: 1 equal, 0 not, <0 aborts the comparison and is returned. */
typedef int (*dyn_cell_eq_fn)(void* ud, const dyn_cell_t* a, const dyn_cell_t* b);

/* Reads a cell as a double: 1 ok, 0 not a number (batch ops reject before moving anything). */
typedef int (*dyn_cell_num_fn)(void* ud, const dyn_cell_t* cell, double* out);

#ifdef __cplusplus
}
#endif

#endif
