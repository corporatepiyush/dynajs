#ifndef PR_INT_H
#define PR_INT_H

#include <stdlib.h>
#include <string.h>

#include "../dyn-prompt.h"
#include "../dyn-unicode-width.h"

#define PR_NEG (INT32_MIN / 2)
#define PR_B_START 8
#define PR_COPY_GROW ((size_t)1 << 18)
#define PR_B_PATH 8
#define PR_B_DELIM 7
#define PR_B_CAMEL 6
#define PR_B_DIGIT 5

enum { PR_K_OTHER, PR_K_WS, PR_K_PATH, PR_K_DELIM, PR_K_LOWER, PR_K_UPPER, PR_K_DIGIT };

struct pr_fz {
    pr_cfg_t c;
    size_t qn;
    int sensitive;
    uint32_t q[PR_FZ_QMAX];
    uint32_t cps[PR_FZ_SMAX];
    int8_t bon[PR_FZ_SMAX];
    int32_t prev[PR_FZ_SMAX], cur[PR_FZ_SMAX];
    int32_t* tab;
    size_t tabcap;
};

void* pr_mem(const pr_cfg_t* c, void* p, size_t n);
int pr_class(uint32_t cp);
int pr_grow(const pr_cfg_t* c, void** p, size_t* cap, size_t need, size_t esz);

#endif
