#ifndef DYN_FSYNC_H
#define DYN_FSYNC_H
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#ifdef DYN_FSYNC_COUNT
extern int dyn_fsync_fp_full, dyn_fsync_fp_errno;
#endif

/* Sync to stable storage: F_FULLFSYNC where the OS has it, fsync elsewhere or where it is unsupported.
   0, or -1 with errno (EIO etc. are never retried as fsync). Milliseconds on Darwin: once per durable step. */
static inline int dyn_full_fsync(int fd)
{
#ifdef F_FULLFSYNC
    int rc;
#ifdef DYN_FSYNC_COUNT
    if (dyn_fsync_fp_errno) {
        errno = dyn_fsync_fp_errno;
        rc = -1;
    } else
#endif
        rc = fcntl(fd, F_FULLFSYNC);
    if (rc == 0) {
#ifdef DYN_FSYNC_COUNT
        dyn_fsync_fp_full++;
#endif
        return 0;
    }
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY && errno != ENOSYS && errno != EOPNOTSUPP)
        return -1;
#endif
    return fsync(fd);
}

#endif
