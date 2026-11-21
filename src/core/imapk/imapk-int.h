#ifndef IMAPK_INT_H
#define IMAPK_INT_H

#include "../dyn-imapk.h"

void* imapk__realloc_default(void* ud, void* p, size_t n);
int imapk__ci(const uint8_t* s, size_t n, const char* w);
int imapk__check_code(imapk_parser_t* p);
int imapk__check_data(imapk_parser_t* p);
int imapk__utf8_cp(const uint8_t* s, size_t n, uint32_t* cp);

#endif
