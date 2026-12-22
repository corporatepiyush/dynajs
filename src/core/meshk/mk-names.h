#ifndef DYN_MESHK_NAMES_H
#define DYN_MESHK_NAMES_H

#include "mk-base.h"

enum { MK_DNS_TTL = 60 };

typedef struct mk_names mk_names_t;

mk_names_t* mk_names_new(const char* domain);
void mk_names_free(mk_names_t* t);
size_t mk_names_count(const mk_names_t* t);
const char* mk_names_domain(const mk_names_t* t);
int mk_names_set(mk_names_t* t, uint32_t id, const char* name, const uint8_t ip4[4], const uint8_t ip6[16]);
int mk_names_del(mk_names_t* t, uint32_t id);
int mk_names_find(const mk_names_t* t, const char* name, size_t n, uint32_t* id, uint8_t ip4[4], uint8_t ip6[16]);
int mk_names_answer(const mk_names_t* t, const uint8_t* q, size_t qn, uint8_t* out, size_t cap);
size_t mk_name_sanitize(const char* in, size_t n, char out[MK_NAME_MAX + 1]);
int mk_domain_ok(const char* d);

#endif
