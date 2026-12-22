#include "dd-cat-sys.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#include <sys/vfs.h>
#if defined(__has_include)
#if __has_include(<linux/mman.h>)
#include <linux/mman.h>
#endif
#if __has_include(<linux/fs.h>)
#include <linux/fs.h>
#endif
#endif
#endif

#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#define DDCAT_HW_CRC32C 1
#elif (defined(__x86_64__) || defined(_M_X64)) && defined(__SSE4_2__)
#include <nmmintrin.h>
#define DDCAT_HW_CRC32C 1
#endif

#ifndef DDCAT_HW_CRC32C
// Software Castagnoli CRC32C table fallback (lazy-initialized once via atomic flag)
static uint32_t ddcat_crc32c_tab[256];
static _Atomic int ddcat_crc32c_ready;

static void ddcat_crc32c_init_tab(void)
{
    if (atomic_load_explicit(&ddcat_crc32c_ready, memory_order_acquire) == 2)
        return;
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(
            &ddcat_crc32c_ready, &expected, 1, memory_order_acq_rel, memory_order_acquire)) {
        for (uint32_t i = 0; i < 256u; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1u) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
            ddcat_crc32c_tab[i] = c;
        }
        atomic_store_explicit(&ddcat_crc32c_ready, 2, memory_order_release);
    } else {
        while (atomic_load_explicit(&ddcat_crc32c_ready, memory_order_acquire) != 2) {
#if defined(__aarch64__)
            __asm__ volatile("yield");
#elif defined(__x86_64__) || defined(_M_X64)
            __asm__ volatile("pause");
#else
            sched_yield();
#endif
        }
    }
}
#endif

uint32_t ddcat_crc32c_update(uint32_t crc, const void* data, size_t len)
{
    if (!data || len == 0)
        return crc;
    const uint8_t* p = (const uint8_t*)data;
    uint32_t c = ~crc;
#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        c = __crc32cd(c, w);
        p += 8;
        len -= 8;
    }
    while (len > 0) {
        c = __crc32cb(c, *p++);
        len--;
    }
#elif (defined(__x86_64__) || defined(_M_X64)) && defined(__SSE4_2__)
    uint64_t c64 = c;
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        c64 = _mm_crc32_u64(c64, w);
        p += 8;
        len -= 8;
    }
    c = (uint32_t)c64;
    while (len > 0) {
        c = _mm_crc32_u8(c, *p++);
        len--;
    }
#else
    ddcat_crc32c_init_tab();
    while (len > 0) {
        c = ddcat_crc32c_tab[(c ^ *p++) & 0xFFu] ^ (c >> 8);
        len--;
    }
#endif
    return ~c;
}

uint32_t ddcat_crc32c(const void* data, size_t len)
{
    return ddcat_crc32c_update(0u, data, len);
}

size_t ddcat_sys_pagesize(void)
{
    long ps = sysconf(_SC_PAGESIZE);
    return (ps > 0) ? (size_t)ps : 4096u;
}

int ddcat_sys_mkdir_p(const char* path)
{
    if (!path || !path[0])
        return DDCAT_ERR_INVALID;
    size_t len = strlen(path);
    if (len >= PATH_MAX)
        return DDCAT_ERR_INVALID;
    char buf[PATH_MAX];
    memcpy(buf, path, len + 1);
    while (len > 1 && buf[len - 1] == '/')
        buf[--len] = '\0';
    for (size_t i = 1; i < len; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST)
                return DDCAT_ERR_IO;
            buf[i] = '/';
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST)
        return DDCAT_ERR_IO;
    struct stat st;
    if (stat(buf, &st) != 0 || !S_ISDIR(st.st_mode))
        return DDCAT_ERR_IO;
    return DDCAT_OK;
}

int ddcat_sys_lock_fd(int fd, int read_only)
{
#ifdef F_OFD_SETLK
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = read_only ? F_RDLCK : F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    int rc;
    do {
        rc = fcntl(fd, F_OFD_SETLK, &fl);
    } while (rc < 0 && errno == EINTR);
    if (rc == 0)
        return DDCAT_OK;
    if (errno == EACCES || errno == EAGAIN)
        return DDCAT_ERR_LOCKED;
    if (errno != EINVAL && errno != ENOTSUP && errno != EOPNOTSUPP)
        return DDCAT_ERR_IO;
#endif
    int op = (read_only ? LOCK_SH : LOCK_EX) | LOCK_NB;
    int rc2;
    do {
        rc2 = flock(fd, op);
    } while (rc2 < 0 && errno == EINTR);
    if (rc2 == 0)
        return DDCAT_OK;
    if (errno == EWOULDBLOCK || errno == EAGAIN)
        return DDCAT_ERR_LOCKED;
    return DDCAT_ERR_IO;
}

void ddcat_sys_unlock_fd(int fd)
{
    if (fd < 0)
        return;
#ifdef F_OFD_SETLK
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_UNLCK;
    fl.l_whence = SEEK_SET;
    int rc;
    do {
        rc = fcntl(fd, F_OFD_SETLK, &fl);
    } while (rc < 0 && errno == EINTR);
    if (rc == 0)
        return;
#endif
    int rc2;
    do {
        rc2 = flock(fd, LOCK_UN);
    } while (rc2 < 0 && errno == EINTR);
}

int ddcat_sys_prealloc_extend(int fd, uint64_t cur_bytes, uint64_t new_bytes)
{
    if (new_bytes <= cur_bytes)
        return DDCAT_OK;
    uint64_t delta = new_bytes - cur_bytes;
#if defined(__APPLE__) && defined(F_PREALLOCATE)
    fstore_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.fst_flags = F_ALLOCATECONTIG;
    fs.fst_posmode = F_PEOFPOSMODE;
    fs.fst_offset = 0;
    fs.fst_length = (off_t)delta;
    if (fcntl(fd, F_PREALLOCATE, &fs) < 0) {
        fs.fst_flags = F_ALLOCATEALL;
        if (fcntl(fd, F_PREALLOCATE, &fs) < 0 && (errno == ENOSPC || errno == EDQUOT || errno == EFBIG))
            return DDCAT_ERR_IO;
    }
#elif defined(__linux__)
    struct statfs sfs;
    // Skip fallocate on tmpfs/ramfs (eagerly populates RAM) and avoid glibc posix_fallocate zero-write fallback
    if (fstatfs(fd, &sfs) == 0 && (unsigned long)sfs.f_type != 0x01021994ul
        && (unsigned long)sfs.f_type != 0x858458f6ul) {
        int frc;
        do {
            frc = fallocate(fd, 0, (off_t)cur_bytes, (off_t)delta);
        } while (frc < 0 && errno == EINTR);
        if (frc == 0)
            return DDCAT_OK;
        if (errno == ENOSPC || errno == EFBIG || errno == EDQUOT)
            return DDCAT_ERR_IO;
    }
#endif
    int rc;
    do {
        rc = ftruncate(fd, (off_t)new_bytes);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDCAT_OK : DDCAT_ERR_IO;
}

int ddcat_sys_persist_range(int fd, void* base, size_t off, size_t len)
{
    (void)fd;
    if (!base || len == 0)
        return DDCAT_OK;
    size_t pg = ddcat_sys_pagesize();
    size_t aoff = pg ? (off & ~(pg - 1u)) : off;
    size_t alen = len + (off - aoff);
    int rc;
    do {
        rc = msync((uint8_t*)base + aoff, alen, MS_SYNC);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDCAT_OK : DDCAT_ERR_IO;
}

int ddcat_sys_barrier(int fd, int full)
{
    if (fd < 0)
        return DDCAT_OK;
    int rc;
#if defined(__APPLE__)
    if (full) {
#ifdef F_FULLFSYNC
        do {
            rc = fcntl(fd, F_FULLFSYNC);
        } while (rc < 0 && errno == EINTR);
        if (rc == 0)
            return DDCAT_OK;
        if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY && errno != EOPNOTSUPP)
            return DDCAT_ERR_IO;
#endif
    } else {
#ifdef F_BARRIERFSYNC
        do {
            rc = fcntl(fd, F_BARRIERFSYNC);
        } while (rc < 0 && errno == EINTR);
        if (rc == 0)
            return DDCAT_OK;
        if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY && errno != EOPNOTSUPP)
            return DDCAT_ERR_IO;
#endif
    }
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDCAT_OK : DDCAT_ERR_IO;
#elif defined(__linux__)
    do {
        rc = full ? fsync(fd) : fdatasync(fd);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDCAT_OK : DDCAT_ERR_IO;
#else
    (void)full;
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDCAT_OK : DDCAT_ERR_IO;
#endif
}

