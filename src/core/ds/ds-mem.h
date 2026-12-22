#ifndef DS_MEM_H
#define DS_MEM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef DYN_DS_MEM_DEFINED
#define DYN_DS_MEM_DEFINED
/* Allocator: p NULL allocates new_n, new_n 0 frees; old_n is the size last asked for p; NULL return keeps p. */
typedef struct {
    void* (*realloc)(void* ud, void* p, size_t old_n, size_t new_n);
    void* ud;
} dyn_ds_mem;
#endif

#ifdef __cplusplus
}
#endif

#endif
