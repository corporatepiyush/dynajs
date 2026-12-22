#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
size_t nondet_size(void);
uint8_t nondet_u8(void);
int64_t nondet_i64(void);
uint64_t nondet_u64(void);
uint32_t nondet_u32(void);
int nondet_int(void);
#define FV_BUF(name, lenv, maxn) \
    size_t lenv = nondet_size(); \
    __CPROVER_assume(lenv <= (maxn)); \
    uint8_t name[(maxn) + 1]; \
    for (size_t fv_i = 0; fv_i < lenv; fv_i++) name[fv_i] = nondet_u8()
#ifdef FV_ARENA
static char fv_arena[512];
static size_t fv_used;
void* fv_malloc(size_t n)
{
    void* p = fv_arena + fv_used;
    __CPROVER_assume(n <= 128);
    fv_used += (n + 7u) & ~(size_t)7u;
    __CPROVER_assume(fv_used <= sizeof fv_arena);
    return p;
}
void fv_free(void* p)
{
    (void)p;
}
#endif
