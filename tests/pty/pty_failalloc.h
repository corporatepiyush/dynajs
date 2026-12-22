#ifndef PTY_FAILALLOC_H
#define PTY_FAILALLOC_H
#include <stdlib.h>
extern long pty_alloc_calls, pty_fail_at;
void* pty_t_malloc(size_t n);
void* pty_t_realloc(void* p, size_t n);
void* pty_t_calloc(size_t a, size_t b);
#define malloc(n) pty_t_malloc(n)
#define realloc(p, n) pty_t_realloc(p, n)
#define calloc(a, b) pty_t_calloc(a, b)
#endif
