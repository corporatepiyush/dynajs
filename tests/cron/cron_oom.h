#ifndef CRON_OOM_H
#define CRON_OOM_H
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdlib.h>
void* cron_t_malloc(size_t n);
void* cron_t_calloc(size_t a, size_t b);
#define malloc cron_t_malloc
#define calloc cron_t_calloc
#endif
