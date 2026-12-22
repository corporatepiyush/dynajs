#ifndef DYN_MESHK_BASE_H
#define DYN_MESHK_BASE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../rtc/rtc.h"

enum {
    MK_KEY = 32,
    MK_TAG = 16,
    MK_NAME_MAX = 63,
    MK_USER_MAX = 63,
    MK_TAGNAME_MAX = 31,
    MK_NODE_TAGS = 8,
    MK_MAX_EPS = 16,
    MK_SIGNAL_PT_MAX = 1280,
    MK_RELAY_MAX = 2048,
    MK_MSG_MAX = 65000,
    MK_ERRMSG_MAX = 127
};

int mk_ct_eq(const uint8_t* a, const uint8_t* b, size_t n);
void mk_wipe(void* p, size_t n);
void* mk_realloc_arr(void* old, size_t n, size_t esz);
void* mk_calloc_arr(size_t n, size_t esz);
int mk_key_zero(const uint8_t k[32]);

#endif
