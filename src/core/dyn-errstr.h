#ifndef DYN_ERRSTR_H
#define DYN_ERRSTR_H

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* Message for errno value e, in a per-thread buffer valid until this thread's next call; errno is kept. */
static inline const char* dyn_errstr(int e)
{
    static _Thread_local char buf[128];
    const int saved = errno;
    const char* r;
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
    r = strerror_r(e, buf, sizeof buf);
#else
    if (strerror_r(e, buf, sizeof buf) != 0) {
        static const char unk[] = "Unknown error";
        memcpy(buf, unk, sizeof unk);
    }
    r = buf;
#endif
    errno = saved;
    return r;
}

#endif
