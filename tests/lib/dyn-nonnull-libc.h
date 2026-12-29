// Force-include (clang -include) for sanitizer test builds: gives the libc functions the nonnull contract glibc declares, so that
// -fsanitize=nonnull-attribute (part of -fsanitize=undefined) reports memcpy(NULL, p, 0) on macOS exactly as UBSan does on Linux,
// where the macOS SDK declares no nonnull and stays silent. Pointer arguments only; the length may be 0, the pointers may not be NULL.
#ifndef DYN_NONNULL_LIBC_H
#define DYN_NONNULL_LIBC_H
#include <stdlib.h>
#include <string.h>
void* (memcpy)(void* __restrict, const void* __restrict, size_t) __attribute__((nonnull(1, 2)));
void* (memmove)(void*, const void*, size_t) __attribute__((nonnull(1, 2)));
int (memcmp)(const void*, const void*, size_t) __attribute__((nonnull(1, 2)));
void* (memset)(void*, int, size_t) __attribute__((nonnull(1)));
void (qsort)(void*, size_t, size_t, int (*)(const void*, const void*)) __attribute__((nonnull(1, 4)));
void* (bsearch)(const void*, const void*, size_t, size_t, int (*)(const void*, const void*)) __attribute__((nonnull(1, 2, 5)));
#endif
