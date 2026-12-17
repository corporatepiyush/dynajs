// Shared prelude of the tests/fv/bounded harnesses (run by tools/fv.js --bounded with CBMC and ESBMC).
#ifndef FORMAL_H
#define FORMAL_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(FV_ESBMC)
#define ASSUME(c) __ESBMC_assume(c)
#else
#define ASSUME(c) __CPROVER_assume(c)
#endif

char nondet_char(void);
uint8_t nondet_uint8_t(void);
uint16_t nondet_uint16_t(void);
uint32_t nondet_uint32_t(void);
int32_t nondet_int32_t(void);
int64_t nondet_int64_t(void);
size_t nondet_size_t(void);
int nondet_int(void);
unsigned nondet_uint(void);
short nondet_short(void);

#endif
