#ifndef IMAP_SET_H
#define IMAP_SET_H

#include <stddef.h>
#include <stdint.h>

int imap_set_expand(const char* s, size_t n, uint32_t** out, size_t* cnt, size_t cap);
int imap_u32_append(uint32_t** v, size_t* n, size_t* capn, const uint32_t* add, size_t k, size_t cap);

#endif
