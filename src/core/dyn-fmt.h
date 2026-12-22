#ifndef DYN_FMT_H
#define DYN_FMT_H
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

/* Formats into buf and clips to n-1 bytes; a clipped diagnostic is a valid result. */
static inline void dyn_fmt_clip(char* buf, size_t n, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
static inline void dyn_fmt_clip(char* buf, size_t n, const char* fmt, ...)
{
    va_list ap;
    int r;
    va_start(ap, fmt);
    r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    if (r < 0 && n)
        buf[0] = '\0';
}

#endif
